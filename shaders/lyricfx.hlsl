#include "common.hlsli"
#include "lyricfx.hlsli"

// Per-frame passes that turn the lyric layer into something the weather can touch.

struct FsV { float4 pos : SV_Position; float2 uv : TEXCOORD0; };
Texture2D<float4> gSrcLyr : register(t0);

// ---- quarter resolution mask: average light (for lighting rain, snow, fog) and occupancy (for collisions)
float4 PS_Mask(FsV i) : SV_Target {
    int2 base = int2(i.pos.xy) * 4;
    float4 sum = 0;
    float mx = 0;
    [unroll] for (int y = 0; y < 4; y++)
    [unroll] for (int x = 0; x < 4; x++) {
        float4 c = gSrcLyr.Load(int3(base + int2(x, y), 0));
        sum += c;
        mx = max(mx, c.a);
    }
    return float4(sum.rgb / 16, mx);
}

// ---- flatten the dressed lyrics onto the desktop copy (lyrics behind the glass)
float4 PS_Flatten(FsV i) : SV_Target { return DressLyric(i.pos.xy, gSrcLyr.Load(int3(i.pos.xy, 0))); }

// ---- where the light of the words comes from on average (light shafts radiate from here)
RWStructuredBuffer<float4> gCentroidRW : register(u0);
groupshared float4 gsAcc[64];
[numthreads(64, 1, 1)]
void CS_Centroid(uint t : SV_GroupThreadID) {
    uint w, h, lv;
    gFxMask.GetDimensions(3, w, h, lv);
    float4 acc = 0;
    for (uint k = t; k < w * h; k += 64) {
        uint x = k % w, y = k / w;
        float4 m = gFxMask.Load(int3(x, y, 3));
        float a = dot(m.rgb, float3(0.2126, 0.7152, 0.0722));
        acc += float4((x + 0.5) / w * a, (y + 0.5) / h * a, a, 0);
    }
    gsAcc[t] = acc;
    GroupMemoryBarrierWithGroupSync();
    [unroll] for (uint s = 32; s > 0; s >>= 1) {
        if (t < s) gsAcc[t] += gsAcc[t + s];
        GroupMemoryBarrierWithGroupSync();
    }
    if (t == 0) {
        float4 a = gsAcc[0];
        gCentroidRW[0] = a.z > 1e-5 ? float4(a.x / a.z * gScreen.x, a.y / a.z * gScreen.y, 0, a.z) : float4(gScreen * 0.5, 0, 0);
    }
}

// ---- snow caps on the letters, the debris when they fall, and the drips under wet letters
// Caps live on the quarter grid, on "top edge" cells (occupied, with nothing directly above). The words move,
// so each frame a top-edge cell takes the deepest cap within two cells of last frame, minus a small toll per
// cell of travel: the cap rides along with a word that drifts and spreads evenly along a flat letter top.
// Snow that loses the letter under it (the line left, or jumped away) breaks off as falling clumps.
RWTexture2D<float2> gCapOut : register(u0);
RWStructuredBuffer<int> gDeposit : register(u1);
RWStructuredBuffer<Particle> gDebrisRW : register(u2);

bool Occ(int2 c) { return gFxMask.Load(int3(c, 0)).a > kSolid; }
bool Top(int2 c) { return Occ(c) && !Occ(c + int2(0, -1)); }

void SpawnDebris(float2 p, float2 v, float kind, uint s) {
    Particle q;
    q.p = float4(p, 0.4, 0);
    q.v = float4(v, kind, asfloat(s));
    gDebrisRW[Hash(s) % 4096u] = q;
}

[numthreads(8, 8, 1)]
void CS_Caps(uint3 t : SV_DispatchThreadID) {
    int2 c = int2(t.xy);
    if (c.x >= (int)gMaskSize.x || c.y >= (int)gMaskSize.y) return;
    uint idx = (uint)c.y * (uint)gMaskSize.x + (uint)c.x;
    float dep = gDeposit[idx] / 256.0;
    gDeposit[idx] = 0;
    bool occ = Occ(c);
    bool top = occ && !Occ(c + int2(0, -1));
    float prev = gFxCap.Load(int3(c, 0)).r;
    uint s = Hash(idx * 7919u + gFrame * 104729u + 11u);
    float2 cpx = float2(c) * 4 + 2;
    float h = 0;
    if (top) {
        // the toll is per second of travel, not per frame: at 240 Hz a drifting word moves a cell every few
        // frames and must keep its snow
        float toll = 6.0 * gDt;
        [unroll] for (int dy = -2; dy <= 2; dy++)
        [unroll] for (int dx = -2; dx <= 2; dx++)
            h = max(h, gFxCap.Load(int3(c + int2(dx, dy), 0)).r - toll * (abs(dx) + abs(dy)));
        float hMax = gCapMax * (0.7 + 0.6 * ((Hash((uint)c.x / 3u * 31u + 5u) & 255) / 255.0));
        h = min(max(h, 0), hMax) + dep;                                      // carried snow never exceeds what this spot holds
        // plus fine powder settling between the visible flakes; lyric lines only live a few seconds, so the
        // caps grow faster than real snow would (about 2 px a second in Snowfall)
        h += gSnow * gDt * 3.5;
        if (gSnow < 0.01) h -= gDt * 0.9;                                    // the warm words melt their caps once it stops
        if (h > hMax) {
            // fresh snow on a full cap: most of the overflow blows off as powder, now and then a clump breaks
            // away (a fifth of the overflow, one clump holds about 2 px on this 4 px cell)
            if (Rand(s) < saturate((h - hMax) / 2.25) * 0.2) SpawnDebris(cpx - float2(0, h * 0.6), float2(gWind * 40 + (Rand(s) - 0.5) * 50, -Rand(s) * 30), 2, s);
            h = hMax;
        }
        h = max(h, 0);
    } else if (prev > 0.01) {
        // no letter top here this frame: the snow lingers a moment (animated words wobble and blink by a cell
        // or two, and a cap must survive that), then it is gone
        h = max(prev - gDt * 35, 0);
        bool held = false;
        [unroll] for (int dy = -2; dy <= 2; dy++)
        [unroll] for (int dx = -2; dx <= 2; dx++) held = held || Top(c + int2(dx, dy));
        // nothing under it any more: the snow falls as clumps while it fades, more of them for a deeper cap
        if (!held && prev > 0.8 && Rand(s) < saturate(prev / 3.5) * saturate(gDt * 10)) {
            SpawnDebris(cpx - float2(0, prev * 0.5), float2(gWind * 40 + (Rand(s) - 0.5) * 70, -Rand(s) * 50), 2, s);
            if (prev > 4 && Rand(s) < 0.5) SpawnDebris(cpx + float2(Rand(s) * 3 - 1.5, -prev), float2((Rand(s) - 0.5) * 60, -Rand(s) * 30), 2, Hash(s));
        }
    }

    // a bead on the underside of a letter lets go: spawn its drip right where it was drawn
    if (gWetBeads > 0.001 && occ && !Occ(c + int2(0, 1))) {
        float S = BeadSpacing();
        int j0 = (int)floor((c.x * 4) / S);
        [unroll] for (int jj = 0; jj < 2; jj++) {
            int j = j0 + jj;
            float xc, per, off, rMax;
            if (!Bead(j, xc, per, off, rMax) || xc < c.x * 4 || xc >= c.x * 4 + 4) continue;
            if (BeadPhase(per, off, gTime) >= BeadPhase(per, off, gTime - gDt)) continue;
            float e = -1;
            [loop] for (int k = 0; k < 10; k++) if (FxA(float2(xc, c.y * 4 + k)) < kSolid) { e = c.y * 4 + k; break; }
            if (e < 0) continue;
            SpawnDebris(float2(xc, e + rMax * 1.2), float2(gWind * 20, 60), 3, s ^ (uint)j);
        }
    }

    // nearby cap for the renderer's early out (last frame's caps, a cell either side, three cells down)
    float nearV = h;
    [unroll] for (int ny = 0; ny <= 3; ny++)
    [unroll] for (int nx = -1; nx <= 1; nx++) nearV = max(nearV, gFxCap.Load(int3(c + int2(nx, ny), 0)).r);
    gCapOut[c] = float2(h, nearV);
}

// ---- light shafts: the glow of the words marched towards their light centre, so the gaps between
// letters and words leave dark rays in the haze. Quarter resolution; the composite scales it by the fog density.
StructuredBuffer<float4> gCentroid : register(t0);
float4 PS_Shafts(FsV i) : SV_Target {
    // alpha: a soft field around the words for the legibility shade, from two rings of taps on the mips, so
    // it has no blocky mip edges (it must never read as a box)
    // (weighted by how bright the words are: faint decorative words need no shade to be read)
    float field = 0;
    const float3 kL = float3(0.2126, 0.7152, 0.0722) / (0.35 * gPaperWhite);
    [unroll] for (int t = 0; t < 8; t++) {
        float ang = t * 0.785398 + 0.39;
        float2 o = float2(cos(ang), sin(ang)) / gScreen;
        field += dot(gFxMask.SampleLevel(gFxLin, i.uv + o * 52 * gDpi, 3.0).rgb, kL) + dot(gFxMask.SampleLevel(gFxLin, i.uv + o * 130 * gDpi, 4.0).rgb, kL) * 0.7;
    }
    field = field / 8 + dot(gFxMask.SampleLevel(gFxLin, i.uv, 2.5).rgb, kL) * 0.3;
    float4 cg = gCentroid[0];
    if (cg.w < 1e-5 || gHaze + gMist + gInnerFog + gFrost < 0.02) return float4(0, 0, 0, field);
    float2 p = i.uv * gScreen;
    const int N = 24;
    float2 d = (cg.xy - p) * (0.85 / N);
    float3 acc = 0;
    float w = 1;
    float2 q = p;
    [unroll] for (int k = 0; k < N; k++) {
        // the haze the ray passes through is uneven, which breaks the glow into shafts
        float2 hp = q / gScreen.y;
        float dens = 0.55 + 0.9 * FxVN(hp * 7 + float2(gTime * 0.05, 0));
        acc += gFxMask.SampleLevel(gFxLin, q / gScreen, 1.0).rgb * w * dens;
        q += d;
        w *= 0.94;
    }
    return float4(acc * (1.6 / N), field);
}
