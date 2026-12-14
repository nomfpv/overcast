#include "common.hlsli"
#include "lyricfx.hlsli"

RWStructuredBuffer<Particle> gSnowRW : register(u0);
RWStructuredBuffer<int> gHeights : register(u1);
RWStructuredBuffer<Particle> gDebrisRW : register(u2);
RWStructuredBuffer<int> gCapDeposit : register(u3);   // snow landed on letter tops this frame (quarter grid, px * 256)
StructuredBuffer<Span> gSpans : register(t0);
StructuredBuffer<int> gHeightsRO : register(t1);
StructuredBuffer<Particle> gFlakes : register(t0);

cbuffer Shed : register(b1) { uint gShedSlot; float gShedOrigin; float gShedY; float gShedVx; };

float PileAt(uint slot, int col) {
    if (col < 0 || col >= (int)gCols) return 0;
    return max(gHeights[slot * gCols + col], 0) / (float)kPileScale;
}

void Deposit(uint slot, int col, float amount) {
    [unroll] for (int k = -4; k <= 4; k++) {
        int c = col + k;
        if (c < 0 || c >= (int)gCols) continue;
        float w = (5 - abs(k)) / 25.0;
        InterlockedAdd(gHeights[slot * gCols + c], (int)(amount * w * kPileScale));
    }
}

// Returns true if the point moving from p0 to p1 lands on a ledge (or the pile on it).
bool Land(float2 p0, float2 p1, float amount, bool deposit) {
    for (uint k = 0; k < gSpanCount; k++) {
        Span sp = gSpans[k];
        if (p1.x < sp.x0 || p1.x > sp.x1) continue;
        int col = (int)((p1.x - sp.originX) * 0.5);
        float top = sp.y - PileAt(sp.slot, col);
        if (p0.y <= top + 1 && p1.y >= top) {
            if (deposit && PileAt(sp.slot, col) < gPileMax) Deposit(sp.slot, col, amount);
            return true;
        }
    }
    return false;
}

float FlakeSize(float z, uint seed) {
    uint s = seed;
    return lerp(5.2, 1.5, z) * lerp(0.55, 1.5, gSnowSize) * (0.65 + 0.9 * Rand(s) * Rand(s)) * gDpi;
}

void SpawnFlake(uint id, inout Particle q, bool fresh) {
    uint s = Hash(id * 7919u + gFrame * 104729u + 3u);
    float z = pow(Rand(s), 0.8);                          // more flakes far away than near
    float spread = abs(gWind) * gScreen.y * 0.9 + 60;
    q.p = float4(Rand(s) * (gScreen.x + spread) - (gWind > 0 ? spread : 0),
                 fresh ? Rand(s) * gScreen.y : -10 - Rand(s) * 80, z, 0);
    q.v = float4(0, lerp(110, 45, z) * gDpi * (0.7 + 0.6 * Rand(s)), 0, asfloat(s));
}

[numthreads(256, 1, 1)]
void CS_Snow(uint id : SV_DispatchThreadID) {
    if (id >= 24000) return;
    Particle q = gSnowRW[id];
    bool active = id < gSnowActive;
    if (q.v.z < 0) {
        if (active) SpawnFlake(id, q, true);
        gSnowRW[id] = q;
        return;
    }
    uint seed = asuint(q.v.w);
    float z = q.p.z;
    float near = 1 - z;
    // wind, turbulence and a gentle personal sway
    float2 flow = ValueGrad(q.p.xy / (520 * gDpi) + float2(gTime * 0.07, gTime * 0.03) + seed % 7) * 1.2;
    float sway = sin(gTime * (0.8 + (seed & 255) / 255.0 * 1.4) + (seed >> 8)) * 22;
    float2 target = float2(gWind * 260 * (0.45 + near) + flow.x * 45 * (0.5 + near) + sway,
                           lerp(110, 45, z) * gDpi * (0.85 + 0.3 * ((seed >> 16) & 255) / 255.0) + flow.y * 30) * float2(gDpi, 1);
    target.y *= 1 + abs(gWind) * 0.6;
    q.v.xy = lerp(q.v.xy, target, saturate(gDt * 1.8));
    if (gCursorActive > 0.5) {
        float2 d = q.p.xy - gCursor;
        float r = 170 * gDpi, len = length(d);
        if (len < r) {
            float f = 1 - len / r;
            q.v.xy += gCursorVel * f * f * 2.2 * gDt * 6 + float2(-d.y, d.x) / max(len, 1) * f * 300 * gDt;
        }
    }
    // the music: a kick stirs the air into a brief swirl
    if (gSwirl > 0.001) {
        float2 c = q.p.xy - gScreen * 0.5;
        q.v.xy += (float2(-c.y, c.x) / max(length(c), 1) * 160 + flow * 220) * gSwirl * gDt * (0.4 + near);
    }
    float2 np = q.p.xy + q.v.xy * gDt;
    // only the middle layers touch the ledges; near flakes pass in front, far ones behind
    bool lands = z > 0.08 && z < 0.85 && Land(q.p.xy, np, FlakeSize(z, seed) * 1.6, true);
    // ... and the tops of the letters: the flake settles there and feeds the cap
    if (!lands && gHasLyrics > 0.5 && gFx > 0.001 && z > 0.08 && z < 0.7 && FxOcc(np) > kSolid && FxA(np) > kSolid && FxA(q.p.xy) < kSolid) {
        int2 cell = int2(np) >> 2;
        [unroll] for (int up = 0; up < 2; up++)                   // the cap lives on the topmost occupied cell
            if (gFxMask.Load(int3(cell - int2(0, 1), 0)).a > kSolid) cell.y -= 1;
        if (cell.x >= 0 && cell.y >= 0 && cell.x < (int)gMaskSize.x && cell.y < (int)gMaskSize.y) {
            // letters catch snow faster than real ledges would, so a cap shows within a line's few seconds
            InterlockedAdd(gCapDeposit[cell.y * (uint)gMaskSize.x + cell.x], (int)(FlakeSize(z, seed) * 2.2 * kPileScale));
        }
        lands = true;
    }
    q.p.xy = np;
    q.p.w += gDt;
    if (lands || q.p.y > gScreen.y + 30 || q.p.x < -500 || q.p.x > gScreen.x + 500) {
        if (active) SpawnFlake(id, q, false); else { q.v.z = -1; q.p.y = -1e5; }
    }
    gSnowRW[id] = q;
}

[numthreads(256, 1, 1)]
void CS_Debris(uint id : SV_DispatchThreadID) {
    if (id >= 4096) return;
    Particle q = gDebrisRW[id];
    if (q.v.z <= 0) return;
    q.v.y += 1500 * gDpi * gDt;
    q.v.x *= exp(-gDt * 0.8);
    float2 np = q.p.xy + q.v.xy * gDt;
    q.p.w += gDt;
    // kind 3 is a water drip off a letter: it lands but leaves no snow
    bool lands = q.p.w > 0.08 && q.v.y > 0 && Land(q.p.xy, np, 2.2 * gDpi, q.v.z < 2.5);
    q.p.xy = np;
    if (lands || q.p.y > gScreen.y + 30 || q.p.w > 4) { q.v.z = 0; q.p.y = -1e5; }
    gDebrisRW[id] = q;
}

[numthreads(64, 1, 1)]
void CS_Shed(uint col : SV_DispatchThreadID) {
    if (col >= gCols) return;
    uint idx = gShedSlot * gCols + col;
    float h = max(gHeights[idx], 0) / (float)kPileScale;
    gHeights[idx] = 0;
    if (h < 0.5 || (col & 1)) return;
    uint s = Hash(col * 131u + gFrame * 977u + gShedSlot * 7u);
    int n = (int)min(h / 3 + 1, 3);
    for (int k = 0; k < n; k++) {
        uint slot = Hash(s + k * 31u) % 4096u;
        Particle q;
        q.p = float4(gShedOrigin + col * 2 + Rand(s) * 2, gShedY - Rand(s) * h, 0.4, 0);
        q.v = float4(gShedVx * 0.25 + (Rand(s) - 0.5) * 140, -Rand(s) * 160 - 20, 2, asfloat(s));
        gDebrisRW[slot] = q;
    }
}

// Angle of repose, melting and the cursor brushing snow off.
[numthreads(64, 1, 1)]
void CS_Settle(uint3 t : SV_DispatchThreadID) {
    uint slot = t.y, col = t.x;
    if (col >= gCols) return;
    uint idx = slot * gCols + col;
    int h = gHeights[idx];
    if (h <= 0) { if (h < 0) gHeights[idx] = 0; return; }
    int maxStep = (int)(0.8 * kPileScale);
    [unroll] for (int dir = -1; dir <= 1; dir += 2) {
        int c = (int)col + dir;
        if (c < 0 || c >= (int)gCols) continue;
        int n = gHeights[slot * gCols + c];
        int diff = h - n - maxStep;
        if (diff > 0) {
            int move = diff / 4;
            InterlockedAdd(gHeights[slot * gCols + c], move);
            InterlockedAdd(gHeights[idx], -move);
            h -= move;
        }
    }
    // melt when it is no longer snowing; quicker on window tops than on the ground
    if (gSnow < 0.01) InterlockedAdd(gHeights[idx], -(int)(gDt * kPileScale * (slot == 0 ? 0.25 : 0.6)));
    if (h > (int)(gPileMax * 1.4 * kPileScale)) InterlockedAdd(gHeights[idx], -(int)(kPileScale * 0.5));

    if (gCursorActive > 0.5 && length(gCursorVel) > 250) {
        for (uint k = 0; k < gSpanCount; k++) {
            Span sp = gSpans[k];
            if (sp.slot != slot) continue;
            float x = sp.originX + col * 2;
            if (x < sp.x0 || x > sp.x1) continue;
            float top = sp.y - h / (float)kPileScale;
            if (abs(x - gCursor.x) < 18 * gDpi && gCursor.y > top - 14 * gDpi && gCursor.y < sp.y + 4) {
                int take = min(h, (int)(4 * kPileScale));
                InterlockedAdd(gHeights[idx], -take);
                if ((col & 3) == 0) {
                    uint s = Hash(idx + gFrame * 7u);
                    Particle q;
                    q.p = float4(x, top, 0.4, 0);
                    q.v = float4(gCursorVel.x * 0.35 + (Rand(s) - 0.5) * 80, -abs(gCursorVel.y) * 0.2 - 120 * Rand(s), 2, asfloat(s));
                    gDebrisRW[Hash(s) % 4096u] = q;
                }
            }
            break;
        }
    }
}

// ---------------------------------------------------------------- drawing

struct VOut {
    float4 pos : SV_Position;
    float2 uv : TEXCOORD0;
    float4 info : TEXCOORD1;   // depth, bokeh, alpha, kind
    nointerpolation uint seed : TEXCOORD2;
};

VOut VS_Flake(uint vid : SV_VertexID, uint iid : SV_InstanceID) {
    VOut o = (VOut)0;
    Particle q = gFlakes[iid];
    if (q.v.z < 0 || q.p.y < -1e4 || (q.v.z == 0 && q.p.z == 0 && q.p.w == 0 && q.v.y == 0)) { o.pos = 0; return o; }
    float2 corner = float2(vid & 1, vid >> 1) * 2 - 1;
    float z = q.p.z;
    bool debris = q.v.z > 1.5;
    bool drip = q.v.z > 2.5;
    float size = drip ? 1.3 * gDpi : debris ? (2.2 + (asuint(q.v.w) & 3)) * gDpi : FlakeSize(z, asuint(q.v.w));
    float bokeh = debris ? 0 : saturate((0.07 - z) / 0.07) * gBokeh;
    size *= 1 + bokeh * 2.8;
    float fade = saturate(q.p.w * 2);                  // fade in after spawning
    float alpha = debris ? 0.95 : lerp(1.0, 0.45, z) * lerp(1, 0.13, bokeh) * fade;
    // stretch along the motion when the wind is fierce (blizzard streaks)
    float2 vel = q.v.xy;
    float speed = length(vel);
    float2 dir = speed > 1 ? vel / speed : float2(0, 1);
    float stretch = 1 + saturate(speed / (900 * gDpi)) * 2.5;
    float2 axisA = dir * size * stretch, axisB = float2(-dir.y, dir.x) * size;
    float2 px = q.p.xy + axisA * corner.y + axisB * corner.x;
    o.pos = float4(px / gScreen * float2(2, -2) + float2(-1, 1), 0, 1);
    o.uv = corner;
    o.info = float4(z, bokeh, alpha, drip ? 2 : debris ? 1 : 0);    o.seed = asuint(q.v.w);
    return o;
}

float4 PS_Flake(VOut i) : SV_Target {
    float r = length(i.uv);
    float z = i.info.x, bokeh = i.info.y, near = 1 - z;
    uint s = i.seed;
    float ph = (s & 1023) / 1023.0 * 6.2831853;
    float3 air = (1 - gDarkness * 0.45) * lerp(1, gLookTint, 0.6) * (1 + gFlash * 2.5 * gBoltTint);
    float2 suv = i.pos.xy / gScreen;
    float3 wordLight = gHasLyrics > 0.5 ? FxLight(suv) * gFx : 0;    if (i.info.w > 1.5) {                               // a water drip falling off a letter, lit by the words
        float a = saturate(exp(-r * r * 2.6) * 1.4) * 0.85;
        float g = saturate(1 - length(i.uv - float2(-0.3, -0.5)) * 2.2);
        float3 c = wordLight * 2.5 + gPaperWhite * (0.12 + 1.4 * g * g * gSparkle) * air;
        return float4(c * a, a);
    }
    if (i.info.w > 0.5) {                               // clumps knocked off a ledge
        float a = saturate(exp(-r * r * 3.0) * 1.3) * i.info.z;
        float lit = dot(i.uv, float2(-0.545, -0.838));
        float3 c = gPaperWhite * lerp(float3(0.80, 0.87, 1.0), float3(0.98, 0.98, 0.97), saturate(0.55 + 0.45 * lit)) * air;
        c += wordLight * 1.2;
        return float4(c * a, a);
    }
    // close flakes are clumps of crystals, never perfect discs: a few slow lobes that tumble as they fall
    float ang = atan2(i.uv.y, i.uv.x) + gTime * (0.3 + ((s >> 10) & 7) * 0.12) * (((s >> 13) & 1) ? 1.0 : -1.0);
    float detail = smoothstep(0.3, 0.85, near) * (1 - bokeh);
    float rr = r * (1 + (0.17 * cos(6 * ang + ph) + 0.10 * cos(3 * ang - 2 * ph) + 0.07 * cos(2 * ang + ph * 3)) * detail);
    // a dense core in a soft, airy halo; far flakes melt into the air
    float core = exp(-rr * rr * lerp(3.2, 5.5, detail)) * 1.15;
    float halo = exp(-r * r * 1.7) * 0.22 * near;
    // near the lens they turn into out-of-focus discs with a slightly brighter rim
    float disc = smoothstep(1.0, 0.72, r) * (0.6 + 0.4 * smoothstep(0.4, 0.9, r));
    float soft = lerp(saturate(core + halo), disc, bokeh);
    // lit from the upper left: the lit side is warm white, the other side takes the blue of the sky
    float lit = dot(i.uv, float2(-0.545, -0.838)) * (1 - 0.7 * bokeh);
    float3 tint = lerp(float3(0.74, 0.83, 1.0), float3(1.0, 0.99, 0.96), saturate(0.55 + 0.6 * lit));
    tint = lerp(tint, float3(0.80, 0.86, 0.96) * 0.78, z * z);                // aerial perspective
    float glint = 1 + 0.22 * near * sin(gTime * (1.5 + ((s >> 14) & 15) * 0.25) + ph);   // facets catch the light
    float a = soft * i.info.z * gOpacity;
    if (z > 0.08) a *= 1 - saturate(FxA(i.pos.xy));      // behind the letters
    // flakes near the words take their colour: white crystals scatter whatever light reaches them
    float3 c = gPaperWhite * tint * glint * air + wordLight * (1.6 + 0.8 * near) * glint;
    return float4(c * a, a);
}

struct PileOut {
    float4 pos : SV_Position;
    nointerpolation uint span : TEXCOORD0;
};

PileOut VS_Pile(uint vid : SV_VertexID, uint iid : SV_InstanceID) {
    PileOut o;
    Span sp = gSpans[iid];
    float2 corner = float2(vid & 1, vid >> 1);
    float top = sp.y - gPileMax * 1.5 - 8;
    float2 px = float2(lerp(sp.x0, sp.x1, corner.x), lerp(top, sp.y + 1, corner.y));
    o.pos = float4(px / gScreen * float2(2, -2) + float2(-1, 1), 0, 1);
    o.span = iid;
    return o;
}

float PileRO(uint slot, int col) {
    col = clamp(col, 0, (int)gCols - 1);
    return max(gHeightsRO[slot * gCols + col], 0) / (float)kPileScale;
}

// Smoothed pile height at a pixel column, tapered to nothing at the ends of the ledge.
float PileSmooth(Span sp, float x) {
    int c = (int)floor((x - sp.originX) * 0.5);
    float h = 0, wsum = 0;
    [unroll] for (int k = -6; k <= 6; k++) { float wk = exp(-k * k / 18.0); h += PileRO(sp.slot, c + k) * wk; wsum += wk; }
    h /= wsum;
    float edge = min(x - sp.x0, sp.x1 - x);
    h *= smoothstep(0, 10 * gDpi, edge);
    return h + (Noise1(x * 0.05 + sp.slot * 13.0) - 0.5) * min(h * 0.25, 1.2);
}

float4 PS_Pile(PileOut i) : SV_Target {
    Span sp = gSpans[i.span];
    float x = i.pos.x;
    float h = PileSmooth(sp, x);
    if (h < 0.35) return 0;
    float top = sp.y - h;
    float d = i.pos.y - top;
    float a = saturate(d + 0.5) * step(i.pos.y, sp.y + 0.5);
    if (a <= 0) return 0;
    // the drift is lit from the upper left: slopes that face the light glow, the others fall into blue shade
    float e = 5 * gDpi;
    float dh = (PileSmooth(sp, x + e) - PileSmooth(sp, x - e)) / (2 * e);
    float lit = dot(normalize(float2(-dh, 1)), float2(-0.545, 0.838));
    float facing = smoothstep(0.55, 1.0, lit);
    float depth = saturate(d / max(h, 1));
    float3 sun = float3(1.0, 0.985, 0.95), shade = float3(0.74, 0.82, 0.98);
    float3 base = lerp(shade * 0.86, sun, facing) * lerp(1.03, 0.84, depth * depth);
    base = lerp(base, shade * 0.9, depth * 0.3);                    // light scattered inside the snow turns blue
    base *= 1 + 0.10 * smoothstep(2.2, 0.0, d) * (0.5 + 0.5 * facing);  // crest
    base *= 1 - 0.18 * smoothstep(3.0, 0.0, sp.y - i.pos.y) * smoothstep(3.0, 8.0, h);   // contact shade on the ledge
    // fine grain, and crystals that flash for a moment
    uint s = Hash((uint)x * 92837u ^ (uint)i.pos.y * 689287u);
    base *= 0.985 + 0.03 * ((s >> 4) & 255) / 255.0;
    float sparkle = (s & 1023) < 4 ? pow(saturate(0.5 + 0.5 * sin(gTime * (2.0 + ((s >> 12) & 7) * 0.4) + (s >> 10))), 6) : 0;
    float3 col = gPaperWhite * (base + sparkle * 1.1 * facing) * (1 - gDarkness * 0.45) * (1 + gFlash * 2.0);
    return float4(col * a, a);
}
