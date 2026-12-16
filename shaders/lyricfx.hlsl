#include "common.hlsli"
#include "lyricfx.hlsli"

// Per-frame passes that turn the lyric layer into something the weather can touch.

struct FsV { float4 pos : SV_Position; float2 uv : TEXCOORD0; };
Texture2D<float4> gSrcLyr : register(t0);
Texture2D<float4> gBloomQ : register(t1);   // the lyric post's quarter resolution bloom (black when "words light the weather" is off)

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
    return float4(sum.rgb / 16 + gBloomQ.Load(int3(i.pos.xy, 0)).rgb * 0.5, mx);   // the bloom is light too, not only the letters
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
    if (gFx <= 0.001) { gCapOut[c] = 0; return; }   // lyricWeather == 0: never grow caps or spawn falling debris
    bool occ = Occ(c);
    bool top = occ && !Occ(c + int2(0, -1));
    float prev = gFxCap.Load(int3(c, 0)).r;
    uint s = Hash(idx * 7919u + gFrame * 104729u + 11u);
    float2 cpx = float2(c) * 4 + 2;
    float h = 0;
    if (top && gCapMax > 0.1) {
        float toll = max(0.35, 8.0 * gDt);   // bounded toll avoids FPS-dependent runaway lateral teleportation
        [unroll] for (int dy = -2; dy <= 2; dy++)
        [unroll] for (int dx = -2; dx <= 2; dx++)
            h = max(h, gFxCap.Load(int3(c + int2(dx, dy), 0)).r - toll * (abs(dx) + abs(dy)));
        float hMax = gCapMax * (0.7 + 0.6 * ((Hash((uint)c.x / 3u * 31u + 5u) & 255u) / 255.0));
        h = min(max(h, 0), hMax) + dep;
        h += gSnow * gDt * 3.5;
        if (gSnow < 0.01 || gRain > 0.02) h -= gDt * (1.0 + gRain * 6.0);    // melt letter caps quickly in rain
        if (h > hMax) {
            if (Rand(s) < saturate((h - hMax) / 2.25) * 0.2) SpawnDebris(cpx - float2(0, h * 0.6), float2(gWind * 40 + (Rand(s) - 0.5) * 50, -Rand(s) * 30), 2, s);
            h = hMax;
        }
        h = max(h, 0);
    } else if (prev > 0.01) {
        h = max(prev - gDt * 35, 0);
        bool held = false;
        [unroll] for (int dy = -2; dy <= 2; dy++)
        [unroll] for (int dx = -2; dx <= 2; dx++) held = held || Top(c + int2(dx, dy));
        if (!held && prev > 0.8 && Rand(s) < saturate(prev / 3.5) * saturate(gDt * 10)) {
            SpawnDebris(cpx - float2(0, prev * 0.5), float2(gWind * 40 + (Rand(s) - 0.5) * 70, -Rand(s) * 50), 2, s);
            if (prev > 4 && Rand(s) < 0.5) SpawnDebris(cpx + float2(Rand(s) * 3 - 1.5, -prev), float2((Rand(s) - 0.5) * 60, -Rand(s) * 30), 2, Hash(s));
        }
    }

    // a bead on the underside of a letter lets go: spawn its drip right where it was drawn
    if (gWetBeads > 0.001 && occ && !Occ(c + int2(0, 1))) {
        float S = BeadSpacing();
        int j0 = (int)floor((c.x * 4) / S);
        float dPhase = gDt * (0.45 + gRain);
        [unroll] for (int jj = 0; jj < 2; jj++) {
            int j = j0 + jj;
            float xc, per, off, rMax;
            if (!Bead(j, xc, per, off, rMax) || xc < c.x * 4 || xc >= c.x * 4 + 4) continue;
            if (BeadPhase(per, off, gRainPhase) >= BeadPhase(per, off, gRainPhase - dPhase)) continue;
            float e = -1;
            bool hadSolid = false;
            [loop] for (int k = 0; k < 10; k++) {
                bool sol = FxA(float2(xc, c.y * 4 + k)) >= kSolid;
                if (sol) hadSolid = true;
                else if (hadSolid) { e = c.y * 4 + k; break; }
            }
            if (e < 0) continue;
            SpawnDebris(float2(xc, e + rMax * 1.2), float2(gWind * 20, 60), 3, s ^ (uint)j);
        }
    }

    // nearby cap for the renderer's early out (scaled for HiDPI)
    float nearV = h;
    int nyMax = min((int)ceil(gCapMax * 0.25) + 1, 6);
    [loop] for (int ny = 0; ny <= nyMax; ny++)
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
    if (gScrim > 0.001) {
        const float3 kL = float3(0.2126, 0.7152, 0.0722) / max(0.35 * gPaperWhite, 1e-3);
        [unroll] for (int t = 0; t < 8; t++) {
            float ang = t * 0.785398 + 0.39;
            float2 o = float2(cos(ang), sin(ang)) / gScreen;
            field += dot(gFxMask.SampleLevel(gFxLin, i.uv + o * 52 * gDpi, 3.0).rgb, kL) + dot(gFxMask.SampleLevel(gFxLin, i.uv + o * 130 * gDpi, 4.0).rgb, kL) * 0.7;
        }
        field = field / 8 + dot(gFxMask.SampleLevel(gFxLin, i.uv, 2.5).rgb, kL) * 0.3;
    }
    float4 cg = gCentroid[0];
    if (cg.w < 1e-5 || gFx <= 0.001 || gHaze + gMist + gInnerFog + gFrost < 0.02) return float4(0, 0, 0, field);
    float2 p = i.uv * gScreen;
    const int N = 24;
    float2 d = (cg.xy - p) * (0.85 / N);
    float3 acc = 0;
    float w = 1;
    // Per-pixel jitter removes radial 24-step banding rings in light shafts
    uint js = Hash((uint)i.pos.x * 1973u ^ (uint)i.pos.y * 9277u ^ gFrame * 26699u);
    float2 q = p + d * Rand(js);
    [unroll] for (int k = 0; k < N; k++) {
        float2 hp = q / gScreen.y;
        float dens = 0.55 + 0.9 * FxVN(hp * 7 + float2(gTime * 0.05, 0));
        acc += gFxMask.SampleLevel(gFxLin, q / gScreen, 1.0).rgb * w * dens;
        q += d;
        w *= 0.94;
    }
    return float4(acc * (1.6 / N), field);
}


// ---- letters to dust: fine particles that come off the letters on drops and strong exits.
// Spawned from sampled letter pixels (colour from the letter), then pushed by the wind and gravity, never exploded:
// in snow they become small flakes that drift down, in rain drops that fall, otherwise faint embers. Short life, eased out.
struct Frag { float4 p; float4 v; float4 c; };   // p: x, y, age, life (0 = dead)   v: vx, vy, kind, seed   c: rgb, radius px
cbuffer FragCB : register(b1) {
    uint gFragBase; uint gFragMax; uint2 gFragPad;
    float4 gEv[16];      // per event: (x0, y0, x1, y1), (count, u0, u1, 0), in px
};
RWStructuredBuffer<Frag> gFragRW : register(u0);
StructuredBuffer<Frag> gFragRO : register(t0);

[numthreads(64, 1, 1)]
void CS_FragSpawn(uint3 t : SV_DispatchThreadID) {
    float4 a = gEv[t.y * 2], b = gEv[t.y * 2 + 1];
    uint s = Hash(t.x * 7919u + t.y * 104729u + gFrame * 2654435761u + 17u);
    float n = ceil(min(b.x, 64.0));
    if (n < 1 || t.x >= (uint)n || Rand(s) > min(b.x, 64.0) / n || gFx <= 0.001) return;
    bool flip = gWind < 0;                       // the wind comes from the right: the line comes apart from its right edge
    [loop] for (int k = 0; k < 12; k++) {
        float u = lerp(b.y, b.z, Rand(s));
        float2 p = float2(lerp(a.x, a.z, flip ? 1 - u : u), lerp(a.y, a.w, Rand(s)));
        if (FxOcc(p) < kSolid) continue;
        float4 L = gFxLyr.Load(int3(p, 0));
        if (L.a < 0.5) continue;
        float sn = saturate(gSnow * 2), rn = saturate(gRain * 2) * (1 - sn), r = Rand(s);
        float kind = r < sn ? 1 : r < sn + rn ? 2 : 0;
        Frag q;
        q.p = float4(p, 0, 0.45 + 0.5 * Rand(s));
        float wnd = gWind * (60 + 80 * Rand(s)) * gDpi;
        q.v = float4(wnd * (kind == 2 ? 0.5 : 1) + (Rand(s) - 0.5) * 24 * gDpi, (Rand(s) * 0.6 - 0.45) * 30 * gDpi, kind, asfloat(s));
        q.c = float4(L.rgb / L.a, (0.7 + 0.6 * Rand(s)) * gDpi);
        gFragRW[(gFragBase + t.y * 64u + t.x) % gFragMax] = q;
        return;
    }
}

[numthreads(256, 1, 1)]
void CS_FragSim(uint id : SV_DispatchThreadID) {
    if (id >= gFragMax) return;
    Frag q = gFragRW[id];
    if (q.p.w <= 0) return;
    q.p.z += gDt;
    if (q.p.z >= q.p.w) { q.p.w = 0; q.p.y = -1e5; gFragRW[id] = q; return; }
    uint s = asuint(q.v.w);
    float2 v = q.v.xy;
    if (q.v.z > 1.5) {                           // drop: gravity, a little drag
        v.y += 1100 * gDpi * gDt; v.x *= exp(-0.8 * gDt);
    } else if (q.v.z > 0.5) {                    // flake: settles to a slow fall with the wind, swaying
        float sway = sin(gTime * (2.0 + (s & 7u) * 0.3) + (s >> 8 & 1023u) * 0.006) * 16 * gDpi;
        v = lerp(v, float2(gWind * 90 * gDpi + sway, (34 + (s & 15u)) * gDpi), saturate(gDt * 3.5));
    } else {                                     // ember: carried by the wind, rising a little before it gives up
        v.x = lerp(v.x, gWind * 110 * gDpi, saturate(gDt * 2.0));
        v.y += (70 * gDpi - v.y * 2.5) * gDt;
    }
    q.v.xy = v;
    q.p.xy += v * gDt;
    if (q.p.y > gScreen.y + 20) { q.p.w = 0; q.p.y = -1e5; }
    gFragRW[id] = q;
}

struct FragOut { float4 pos : SV_Position; float2 uv : TEXCOORD0; float4 col : TEXCOORD1; };
FragOut VS_Frag(uint vid : SV_VertexID, uint iid : SV_InstanceID) {
    FragOut o = (FragOut)0;
    Frag q = gFragRO[iid];
    if (q.p.w <= 0) { o.pos = float4(2, 2, 2, 1); return o; }
    float u = q.p.z / q.p.w;
    float a = saturate(q.p.z * 25) * pow(saturate(1 - u), 1.8);     // quick in, long ease out
    float2 corner = float2(vid & 1, vid >> 1) * 2 - 1;
    float2 vel = q.v.xy;
    float sp = length(vel);
    float2 dir = sp > 1 ? vel / sp : float2(0, 1);
    float stretch = q.v.z > 1.5 ? 1 + min(sp / (500 * gDpi), 2.5) : 1 + min(sp / (900 * gDpi), 0.8);
    float rad = q.c.w * 2.2;
    float2 px = q.p.xy + dir * rad * stretch * corner.y + float2(-dir.y, dir.x) * rad * corner.x;
    o.pos = PxToNdc(px);
    o.uv = corner;
    o.col = float4(q.c.rgb * (q.v.z > 0.5 ? 1.0 : 1.5), a);
    return o;
}
float4 PS_Frag(FragOut i) : SV_Target {
    float a = exp(-dot(i.uv, i.uv) * 3.2) * i.col.a * gOpacity;
    return float4(i.col.rgb * a, a * 0.85);
}
