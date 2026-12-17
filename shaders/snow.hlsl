#include "common.hlsli"
#include "sky.hlsli"
#include "lyricfx.hlsli"

RWStructuredBuffer<Particle> gSnowRW : register(u0);
RWStructuredBuffer<int> gHeights : register(u1);
RWStructuredBuffer<Particle> gDebrisRW : register(u2);
RWStructuredBuffer<int> gCapDeposit : register(u3);   // snow landed on letter tops this frame (quarter grid, px * 256)
RWStructuredBuffer<float2> gSmoothRW : register(u0);  // CS_PileSmooth output: (smoothed height px, dh/dx)

StructuredBuffer<Span> gSpans : register(t0);
StructuredBuffer<int> gHeightsRO : register(t0);      // CS_PileSmooth input
StructuredBuffer<float2> gSmoothRO : register(t1);    // PS_Pile input: (h, dh/dx)
StructuredBuffer<Particle> gFlakes : register(t0);
Texture2D<float4> gDeskFlake : register(t1);          // PS_Flake desktop environment light
Texture2D<float4> gDeskPile : register(t2);           // PS_Pile desktop light + icicle refraction
SamplerState gLinear : register(s0);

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
    float bestTop = 1e9;
    int bestIdx = -1;
    uint bestSlot = 0;
    int bestCol = 0;
    for (uint k = 0; k < gSpanCount; k++) {
        if (k > 0 && gRoofs < 0.5) break;   // respect "windows are roofs" toggle (slot 0 = taskbar always stays)
        Span sp = gSpans[k];
        if (p1.x < sp.x0 || p1.x > sp.x1) continue;
        int col = (int)((p1.x - sp.originX) * 0.5);
        float top = sp.y - PileAt(sp.slot, col);
        if (p0.y <= top + 1 && p1.y >= top && top < bestTop) {
            bestTop = top;
            bestIdx = (int)k;
            bestSlot = sp.slot;
            bestCol = col;
        }
    }
    if (bestIdx >= 0) {
        if (deposit && gPileMax > 0.1 && PileAt(bestSlot, bestCol) < gPileMax) Deposit(bestSlot, bestCol, amount);
        return true;
    }
    return false;
}

// 3 physical flake classes per seed: 0 = fine powder/ice dust (35%), 1 = fluttering dendrite (50%), 2 = heavy wet clump (15%)
uint FlakeClass(uint seed) {
    uint r = (seed >> 24) & 255u;
    return r < 90u ? 0u : (r < 218u ? 1u : 2u);
}

float FlakeSize(float z, uint seed) {
    uint s = seed;
    uint cls = FlakeClass(seed);
    float clsMul = cls == 0u ? 0.58 : (cls == 1u ? 1.0 : 1.48);
    return lerp(5.4, 1.4, z) * clsMul * lerp(0.55, 1.5, gSnowSize) * (0.70 + 0.8 * Rand(s) * Rand(s)) * gDpi;
}

void SpawnFlake(uint id, inout Particle q, bool fresh) {
    uint s = Hash(id * 7919u + gFrame * 104729u + 3u);
    float z = pow(Rand(s), 0.78);                         // depth stratification: dense far veil + crisp mid + rare near bokeh
    float spread = abs(gWind) * gScreen.y * 0.95 + 80;
    q.p = float4(Rand(s) * (gScreen.x + spread) - (gWind > 0 ? spread : 0),
                 fresh ? Rand(s) * gScreen.y : -10 - Rand(s) * 90, z, 0);
    uint cls = FlakeClass(s);
    float fallMul = cls == 0u ? 0.62 : (cls == 1u ? 1.0 : 1.42);
    q.v = float4(gWind * 140 * gDpi, lerp(112, 42, z) * fallMul * gDpi * (0.75 + 0.5 * Rand(s)), 0, asfloat(s));
}

[numthreads(256, 1, 1)]
void CS_Snow(uint id : SV_DispatchThreadID) {
    if (id >= 24000) return;
    Particle q = gSnowRW[id];
    bool active = id < gSnowActive;
    if (!active && q.v.z >= 0) {
        // the snow stopped (or thinned): flakes no longer wanted melt away within a few seconds, not a whole fall
        uint ks = id * 747796405u + asuint(gTime) * 2891336453u;
        if (Rand(ks) < gDt * 1.6) { q.v.z = -1; q.p.y = -1e5; gSnowRW[id] = q; return; }
    }
    if (q.v.z < 0) {
        if (active) SpawnFlake(id, q, true);
        gSnowRW[id] = q;
        return;
    }
    uint seed = asuint(q.v.w);
    uint cls = FlakeClass(seed);
    float z = q.p.z;
    float near = 1 - z;
    // Two-octave divergence-free 2D curl wind field (travelling gust waves + fine local eddies)
    float2 gustAdv = float2(-gWind * gTime * 0.18, gTime * 0.04);
    float2 pBig = q.p.xy / (640 * gDpi) + gustAdv;
    float2 pEd = q.p.xy / (180 * gDpi) + gustAdv * 1.8 + float2((seed & 15) * 0.37, ((seed >> 4) & 15) * 0.29);
    float2 flow = CurlNoise2D(pBig) * 1.35 + CurlNoise2D(pEd) * 0.55;
    // Masked phase prevents FP32 precision freeze on long uptime
    float ph1 = ((seed >> 8) & 1023u) / 1023.0 * 6.2831853;
    float ph2 = ((seed >> 18) & 63u) / 63.0 * 6.2831853;
    float freq = (cls == 0u ? 1.4 : cls == 1u ? 1.05 : 0.65) + (seed & 255u) / 255.0 * 0.9;
    float flutterAmp = cls == 0u ? 16.0 : (cls == 1u ? 32.0 : 11.0);
    // Asymmetric side-slipping flutter (dendrites glide side-to-side, dipping slightly at the apex of each swing)
    float swing = sin(gTime * freq + ph1) + 0.35 * sin(gTime * freq * 2.13 + ph2);
    float lift = -abs(cos(gTime * freq + ph1)) * (cls == 1u ? 18.0 : 6.0);
    float fallMul = cls == 0u ? 0.58 : (cls == 1u ? 1.0 : 1.48);
    float windResp = cls == 0u ? 1.25 : (cls == 1u ? 1.0 : 0.78);
    float2 target = float2(
        (gWind * 270 * windResp * (0.42 + near) + flow.x * 78 * windResp * (0.45 + near) + swing * flutterAmp * (0.4 + 0.6 * near)) * gDpi,
        (lerp(112, 42, z) * fallMul * (0.84 + 0.32 * ((seed >> 16) & 255u) / 255.0) + flow.y * 44 * windResp + lift) * gDpi
    );
    target.y *= 1 + abs(gWind) * 0.52;
    target += FluidVel(q.p.xy) * windResp * (0.4 + near);   // the stirred air (cursor, strikes, drops)
    // True aerodynamic drag: light powder responds rapidly to eddies, heavy wet clumps keep momentum
    float dragRate = cls == 0u ? 3.4 : (cls == 1u ? 2.1 : 1.25);
    q.v.xy = lerp(q.v.xy, target, 1 - exp(-gDt * dragRate));

    if (gCursorActive > 0.5) {
        float2 d = q.p.xy - gCursor;
        float r = 185 * gDpi, len = length(d);
        if (len < r) {
            float f = 1 - len / r;
            float wake = cls == 0u ? 1.35 : (cls == 1u ? 1.0 : 0.65);
            q.v.xy += (gCursorVel * f * f * 2.4 * 6 + float2(-d.y, d.x) / max(len, 1) * f * 320) * wake * gDt;
        }
    }
    if (gSwirl > 0.001) {
        float2 c = q.p.xy - gScreen * 0.5;
        q.v.xy += (float2(-c.y, c.x) / max(length(c), 1) * 165 + flow * 240) * gSwirl * gDt * (0.4 + near);
    }
    float2 np = q.p.xy + q.v.xy * gDt;
    float depAmt = FlakeSize(z, seed) * (cls == 2u ? 2.1 : 1.5);
    bool lands = z > 0.08 && z < 0.85 && Land(q.p.xy, np, depAmt, true);
    if (!lands && gHasLyrics > 0.5 && gFx > 0.001 && gCapMax > 0.1 && z > 0.08 && z < 0.7 && FxOcc(np) > kSolid && FxA(np) > kSolid && FxA(q.p.xy) < kSolid) {
        int2 cell = int2(np) >> 2;
        [unroll] for (int up = 0; up < 2; up++)
            if (gFxMask.Load(int3(cell - int2(0, 1), 0)).a > kSolid) cell.y -= 1;
        if (cell.x >= 0 && cell.y >= 0 && cell.x < (int)gMaskSize.x && cell.y < (int)gMaskSize.y) {
            InterlockedAdd(gCapDeposit[cell.y * (uint)gMaskSize.x + cell.x], (int)(FlakeSize(z, seed) * 2.2 * kPileScale));
        }
        lands = true;
    }
    q.p.xy = np;
    q.p.w += gDt;
    float spread = abs(gWind) * gScreen.y * 0.95 + 160;
    if (lands || q.p.y > gScreen.y + 30 || q.p.x < -spread || q.p.x > gScreen.x + spread) {
        if (active) SpawnFlake(id, q, false); else { q.v.z = -1; q.p.y = -1e5; }
    }
    gSnowRW[id] = q;
}

[numthreads(256, 1, 1)]
void CS_Debris(uint id : SV_DispatchThreadID) {
    if (id >= 4096) return;
    Particle q = gDebrisRW[id];
    if (q.v.z <= 0) return;
    bool icicle = q.v.z > 4.5;        // kind 5: broken icicle shard tumbling down
    bool spindrift = q.v.z > 3.5 && !icicle;     // kind 4: wind-blown spindrift wisps skimming off pile crests
    bool drip = q.v.z > 2.5 && q.v.z <= 3.5;
    if (spindrift) {
        q.v.x = lerp(q.v.x, gWind * 360 * gDpi, saturate(gDt * 2.5));
        q.v.y += 140 * gDpi * gDt;
        q.p.xy += q.v.xy * gDt;
        q.p.w += gDt;
        if (q.p.w > 1.4 || q.p.y > gScreen.y + 20 || q.p.x < -100 || q.p.x > gScreen.x + 100) { q.v.z = 0; q.p.y = -1e5; }
        gDebrisRW[id] = q;
        return;
    }
    q.v.y += (icicle ? 2100 : (drip ? 1850 : 1500)) * gDpi * gDt;
    q.v.x *= exp(-gDt * (icicle ? 0.2 : (drip ? 0.35 : 0.8)));
    float2 np = q.p.xy + q.v.xy * gDt;
    q.p.w += gDt;
    // kind 3 is a water drip, kind 5 is a broken icicle shard (shatters on impact without depositing snow)
    bool lands = q.p.w > 0.08 && q.v.y > 0 && Land(q.p.xy, np, 2.2 * gDpi, !drip && !icicle && gSnowWet < 0.65);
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
    // Snap hanging icicles off thick window-top snow piles when shaken/closed!
    if (gShedSlot > 0 && gShedSlot < 56 && h > 6.5 * gDpi && gSnowWet < 0.85 && (col & 7u) == 0u && Rand(s) < 0.65) {
        uint slot = Hash(s ^ 0x45d9f3bu) % 4096u;
        Particle ic;
        ic.p = float4(gShedOrigin + col * 2 + Rand(s) * 4, gShedY + (4.0 + Rand(s) * 8.0) * gDpi, 0.25, 0);
        ic.v = float4(gShedVx * 0.35 + (Rand(s) - 0.5) * 90 * gDpi, 35 * gDpi + Rand(s) * 60 * gDpi, 5, asfloat(s ^ 0x1337u));
        gDebrisRW[slot] = ic;
    }
}

struct SnowEdit { uint slot; float originX, x0, x1; float amount; float3 pad; };
struct SnowBurst { float x, y, vx, vy; float count, spread, up, pad; };
StructuredBuffer<SnowEdit> gEdits : register(t2);
StructuredBuffer<SnowBurst> gBursts : register(t3);

float EditWeight(SnowEdit e, float x) {
    if (x < e.x0 || x > e.x1 || e.x1 <= e.x0) return 0;
    float u = (x - e.x0) / (e.x1 - e.x0);
    return smoothstep(0.0, 0.2, u) * smoothstep(1.0, 0.8, u);
}

[numthreads(64, 1, 1)]
void CS_Carve(uint3 t : SV_DispatchThreadID) {
    if (t.x >= gCols) return;
    SnowEdit e = gEdits[t.y];
    if (e.slot >= 64) return;
    float w = EditWeight(e, e.originX + t.x * 2 + 1);
    if (w <= 0) return;
    uint idx = e.slot * gCols + t.x;
    int take = (int)(e.amount * w * kPileScale);
    if (take > 0) take = min(take, max(gHeights[idx], 0));
    InterlockedAdd(gHeights[idx], -take);
}

[numthreads(64, 1, 1)]
void CS_Burst(uint3 t : SV_DispatchThreadID) {
    SnowBurst b = gBursts[t.y];
    if (t.x >= (uint)b.count) return;
    uint s = Hash(t.x * 7919u + t.y * 104729u + gFrame * 2654435761u);
    float a = Rand(s) * 6.2831853, r = sqrt(Rand(s)) * b.spread;
    Particle q;
    q.p = float4(b.x + cos(a) * r, b.y + sin(a) * r * 0.7, 0.4, 0);
    float sp = (0.35 + 0.65 * Rand(s));
    float kind = b.pad > 4.5 ? 5.0 : 2.0;   // pad == 5 spawns breaking icicle shards (thunder shake)
    q.v = float4(b.vx * (0.3 + 0.5 * Rand(s)) + cos(a) * sp * b.up * 0.8,
                 b.vy * (0.3 + 0.5 * Rand(s)) - (0.4 + 0.6 * Rand(s)) * b.up, kind, asfloat(s));
    gDebrisRW[Hash(s ^ 0x5bd1e995u) % 4096u] = q;
}

// Angle of repose, physically-motivated snow->rain melting, spindrift, meltwater drips, and cursor brushing.
[numthreads(64, 1, 1)]
void CS_Settle(uint3 t : SV_DispatchThreadID) {
    uint slot = t.y, col = t.x;
    if (col >= gCols) return;
    uint idx = slot * gCols + col;
    int h = gHeights[idx];
    if (h <= 0) { if (h < 0) InterlockedMax(gHeights[idx], 0); return; }

    uint s = Hash(idx * 2654435761u ^ gFrame * 7919u + 13u);
    // Wet/slushy snow loses its angle of repose and slumps/flattens out organically
    int maxStep = (int)(lerp(0.80, 0.22, gSnowWet) * kPileScale);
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

    // ---- FPS-independent stochastic melting (works identically at 60, 144, 240, 280+ Hz)
    // Melts gently when snow stops, dramatically faster in rain (with organic patchy melt islands),
    // and quickly if "windows are roofs" was turned off on window slots.
    bool roofOff = (slot > 0 && gRoofs < 0.5);
    bool melting = (gSnow < 0.02 || gRain > 0.02 || gPileMax < 0.1 || roofOff);
    if (melting) {
        float patch = 0.55 + 0.90 * Noise1(col * 0.035 + slot * 11.7);
        // the snow has stopped (another weather was chosen): the piles thaw within ~8 s, not a minute
        float baseRate = gSnow < 0.02 ? (slot == 0 ? 6.0 : 8.0) : (slot == 0 ? 0.14 : 0.24);
        float rainMelt = gRain * (slot == 0 ? 4.8 : 6.4) * (0.65 + 0.7 * gSnowWet);
        float windMelt = abs(gWind) * 0.65 * (gSnow < 0.02 ? 1.0 : 0.0);
        float offRate = (gPileMax < 0.1 || roofOff) ? 14.0 : 0.0;
        float meltPx = (baseRate + rainMelt + windMelt + offRate) * patch * gDpi * gDt;
        float exact = meltPx * kPileScale;
        int drop = min(h, (int)floor(exact + Rand(s)));
        if (drop > 0) {
            InterlockedAdd(gHeights[idx], -drop);
            h -= drop;
        }
    }

    // Clamp excess height frame-rate independently
    int capH = (int)(max(gPileMax * 1.4, 0.0) * kPileScale);
    if (gPileMax > 0.1 && h > capH) {
        int trim = min(h - capH, max(1, (int)floor(18.0 * gDpi * gDt * kPileScale + Rand(s))));
        InterlockedAdd(gHeights[idx], -trim);
        h -= trim;
    }

    // ---- Find this slot's visible span (for meltwater drips, slush slides, spindrift, and cursor brushing)
    float hPx = h / (float)kPileScale;
    bool needSpan = (melting && gSnowWet > 0.12 && hPx > 1.2) ||
                    (abs(gWind) > 0.52 && gSnow > 0.15 && hPx > max(gPileMax * 0.45, 8.0 * gDpi)) ||
                    (gCursorActive > 0.5 && gKeepPiles < 0.5 && length(gCursorVel) > 250);
    if (needSpan) {
        for (uint k = 0; k < gSpanCount; k++) {
            Span sp = gSpans[k];
            if (sp.slot != slot) continue;
            float x = sp.originX + col * 2;
            if (x < sp.x0 || x > sp.x1) continue;
            float top = sp.y - hPx;

            // 1) Melting snow drips glistening meltwater off the ledge (and occasional wet slush clumps slip off window roofs)
            if (melting && gSnowWet > 0.12 && hPx > 1.2) {
                float dripProb = saturate((0.08 + gRain * 0.55) * gSnowWet * gDt * 2.2);
                if ((col & 3u) == 0u && Rand(s) < dripProb) {
                    Particle q;
                    q.p = float4(x + Rand(s) * 2, sp.y + 1.5 * gDpi, 0.35, 0);
                    q.v = float4(gWind * 30 * gDpi + (Rand(s) - 0.5) * 18, 45 * gDpi + Rand(s) * 55, 3, asfloat(s));
                    gDebrisRW[Hash(s) % 4096u] = q;
                }
                // Wet rooftop mini-slump: saturated clumps occasionally break free and drop off window tops
                if (slot > 0 && gSnowWet > 0.45 && hPx > 4.0 * gDpi && Rand(s) < gRain * gDt * 0.14) {
                    int slump = min(h, (int)(3.5 * gDpi * kPileScale));
                    InterlockedAdd(gHeights[idx], -slump);
                    Particle q;
                    q.p = float4(x, top + 1.0, 0.35, 0);
                    q.v = float4(gWind * 50 * gDpi + (Rand(s) - 0.5) * 45, 25 * gDpi, 2, asfloat(s ^ 0x9e3779b9u));
                    gDebrisRW[Hash(s ^ 0x12345u) % 4096u] = q;
                }
            }

            // 2) Wind-blown spindrift wisps skimming off tall snow drifts during blizzards
            if (abs(gWind) > 0.52 && gSnow > 0.15 && hPx > max(gPileMax * 0.45, 8.0 * gDpi)) {
                if ((col & 7u) == 0u && Rand(s) < abs(gWind) * gDt * 0.35) {
                    Particle q;
                    q.p = float4(x, top + 1.5, 0.35, 0);
                    q.v = float4(gWind * (240 + Rand(s) * 160) * gDpi, -25 * gDpi - Rand(s) * 35 * gDpi, 4, asfloat(s));
                    gDebrisRW[Hash(s ^ 0x7f4a7c15u) % 4096u] = q;
                }
            }

            // 3) Cursor brushing snow off drifts (when snowmen scooping is off)
            if (gCursorActive > 0.5 && gKeepPiles < 0.5 && length(gCursorVel) > 250) {
                if (abs(x - gCursor.x) < 18 * gDpi && gCursor.y > top - 14 * gDpi && gCursor.y < sp.y + 4) {
                    int take = min(h, max(1, (int)(90.0 * gDpi * gDt * kPileScale)));
                    InterlockedAdd(gHeights[idx], -take);
                    if ((col & 3u) == 0u) {
                        Particle q;
                        q.p = float4(x, top, 0.4, 0);
                        q.v = float4(gCursorVel.x * 0.35 + (Rand(s) - 0.5) * 80, -abs(gCursorVel.y) * 0.2 - 120 * Rand(s), 2, asfloat(s));
                        gDebrisRW[Hash(s) % 4096u] = q;
                    }
                }
            }
            break;
        }
    }
}

// ---- 1D pre-smoothing of snow piles: replaces 63 buffer reads + 63 exp() per pixel in PS_Pile (~50x faster!)
float PileRaw(uint slot, int col) {
    col = clamp(col, 0, (int)gCols - 1);
    return max(gHeightsRO[slot * gCols + col], 0) / (float)kPileScale;
}

[numthreads(64, 1, 1)]
void CS_PileSmooth(uint3 t : SV_DispatchThreadID) {
    uint slot = t.y, col = t.x;
    if (col >= gCols) return;
    float h = 0, wsum = 0, dh = 0;
    [unroll] for (int k = -10; k <= 10; k++) {
        float wk = exp(-(float)(k * k) / 40.0);
        float v = PileRaw(slot, (int)col + k);
        h += v * wk;
        dh += v * wk * (float)k;   // derivative of Gaussian kernel: d/dx exp(-x^2/2s^2) ~ -x/s^2 * exp
        wsum += wk;
    }
    h /= wsum;
    // dh/d(px) since each column is 2 px wide and 2*sigma^2 = 40 -> sigma^2 = 20
    float slope = (dh / (wsum * 20.0)) * 0.5;
    gSmoothRW[slot * gCols + col] = float2(h, slope);
}

// ---------------------------------------------------------------- drawing

struct VOut {
    float4 pos : SV_Position;
    float2 uv : TEXCOORD0;
    float4 info : TEXCOORD1;   // depth, bokeh, alpha, kind (0 flake, 1 debris clump, 2 melt/letter drip, 3 spindrift)
    nointerpolation uint seed : TEXCOORD2;
};

VOut VS_Flake(uint vid : SV_VertexID, uint iid : SV_InstanceID) {
    VOut o = (VOut)0;
    Particle q = gFlakes[iid];
    if (q.v.z < 0 || q.p.y < -1e4 || (q.v.z == 0 && q.p.z == 0 && q.p.w == 0 && q.v.y == 0)) { o.pos = float4(2, 2, 2, 1); return o; }
    float2 corner = float2(vid & 1, vid >> 1) * 2 - 1;
    float z = q.p.z;
    uint sd = asuint(q.v.w);
    bool icicle = q.v.z > 4.5;
    bool spindrift = q.v.z > 3.5 && !icicle;
    bool drip = q.v.z > 2.5 && !spindrift && !icicle;
    bool debris = q.v.z > 1.5 && !drip && !spindrift && !icicle;
    float size = icicle ? (2.2 + (sd & 3u) * 0.65) * gDpi
               : spindrift ? (4.0 + (sd & 3u) * 1.5) * gDpi
               : drip ? 1.5 * gDpi
               : debris ? (2.2 + (sd & 3u)) * gDpi
               : FlakeSize(z, sd);
    float bokeh = (debris || drip || spindrift || icicle) ? 0 : saturate((0.085 - z) / 0.085) * gBokeh;
    size *= 1 + bokeh * 2.15;
    float fade = spindrift ? saturate(q.p.w * 4) * saturate(1.4 - q.p.w) : saturate(q.p.w * 2);
    float alpha = icicle ? 0.92
                : spindrift ? 0.32 * fade
                : drip ? 0.92
                : debris ? 0.95
                : lerp(1.0, 0.42, z) * lerp(1, 0.13, bokeh) * fade;
    float2 vel = q.v.xy;
    float speed = length(vel);
    float2 dir = speed > 1 ? vel / speed : float2(0, 1);
    if (icicle) {
        float tumble = q.p.w * (6.0 + (sd & 7u) * 1.4) * ((sd & 8u) ? 1.0 : -1.0) + (sd & 255u) * 0.024;
        dir = float2(cos(tumble), sin(tumble));
    }
    float stretch = icicle ? (3.2 + ((sd >> 4) & 3u) * 0.7)
                  : spindrift ? 4.5
                  : drip ? (1.4 + saturate(speed / (700 * gDpi)) * 2.2)
                  : (1 + saturate(speed / (950 * gDpi)) * 1.9 * (1 - bokeh));
    float2 axisA = dir * size * stretch, axisB = float2(-dir.y, dir.x) * size;
    float2 px = q.p.xy + axisA * corner.y + axisB * corner.x + gParallax * (0.55 - z);
    o.pos = PxToNdc(px);
    o.uv = corner;
    float kind = icicle ? 4 : spindrift ? 3 : drip ? 2 : debris ? 1 : 0;
    o.info = float4(z, bokeh, alpha, kind);
    o.seed = sd;
    return o;
}

float4 FlakeBody(VOut i) {
    float r = length(i.uv);
    float z = i.info.x, bokeh = i.info.y, near = 1 - z;
    uint s = i.seed;
    float ph = (s & 1023u) / 1023.0 * 6.2831853;
    float3 air = (1 - gDarkness * 0.42) * lerp(1, gLookTint, 0.6) * (1 + gFlash * 2.6 * gBoltTint);
    float2 suv = i.pos.xy / gScreen;
    float fcm = lerp(0.15, 1.0, FocusClearMask(i.pos.xy));
    // Scene ambient light from desktop behind the flake (makes snow live in the desktop lighting, just like rain!)
    float3 deskEnv = gCaptureValid > 0.5 ? gDeskFlake.SampleLevel(gLinear, suv, 5.5).rgb : 0;
    float3 wordLight = gHasLyrics > 0.5 ? FxLight(suv) * gFx : 0;

    if (i.info.w > 3.5) {                               // tumbling broken icicle shard
        // Sharp tapered crystalline prism: wide at base (uv.y = -1), pointed tip at uv.y = +1
        float u = saturate((i.uv.y + 1.0) * 0.5);
        float halfW = pow(max(1.0 - u, 0.0), 0.72) * 0.85;
        float shape = smoothstep(halfW + 0.12, halfW - 0.12, abs(i.uv.x)) * smoothstep(-1.0, -0.82, i.uv.y) * smoothstep(1.0, 0.85, i.uv.y);
        float a = shape * i.info.z * fcm;
        if (a <= 0.005) return 0;
        float nx = clamp(i.uv.x / max(halfW, 0.15), -1.0, 1.0);
        float nz = sqrt(max(1.0 - nx * nx, 0.08));
        float glint = pow(saturate(0.5 + 0.5 * sin(gTime * 18.0 + ph + nx * 2.5)), 8.0);
        float3 iceC = deskEnv * float3(0.84, 0.93, 1.04) * 0.72
                    + gPaperWhite * (float3(0.76, 0.89, 1.0) * (0.35 + 0.55 * (1 - nz)) + float3(1.0, 0.99, 0.97) * glint * 1.9) * air
                    + wordLight * 1.8;
        return float4(iceC * a, a);
    }

    if (i.info.w > 2.5) {                               // wind-blown spindrift wisp
        float a = exp(-i.uv.x * i.uv.x * 2.8 - i.uv.y * i.uv.y * 1.4) * i.info.z * gOpacity * fcm;
        float3 c = gPaperWhite * float3(0.88, 0.93, 1.0) * air + deskEnv * 0.25 + wordLight * 0.8;
        return float4(c * a, a);
    }
    if (i.info.w > 1.5) {                               // glistening water drip (off letter or melting snow pile)
        float a = saturate(exp(-r * r * 2.6) * 1.4) * i.info.z * fcm;
        float g = saturate(1 - length(i.uv - float2(-0.28, -0.45)) * 2.3);
        float3 c = deskEnv * 0.65 + wordLight * 2.5 + gPaperWhite * (0.18 + 1.55 * g * g * gSparkle) * air;
        return float4(c * a, a);
    }
    if (i.info.w > 0.5) {                               // snow/slush clumps knocked or slumped off a ledge
        float a = saturate(exp(-r * r * 3.0) * 1.3) * i.info.z * fcm;
        float lit = dot(i.uv, float2(-0.545, -0.838));
        float3 base = lerp(float3(0.78, 0.86, 1.0), float3(0.98, 0.98, 0.97), saturate(0.55 + 0.45 * lit));
        base *= lerp(1.0, 0.84, gSnowWet);
        float3 c = gPaperWhite * base * air + deskEnv * 0.25 + wordLight * 1.2;
        return float4(c * a, a);
    }

    uint cls = FlakeClass(s);
    float baseAng = atan2(i.uv.y, i.uv.x);
    float spinRate = (0.35 + ((s >> 10) & 7u) * 0.14) * (((s >> 13) & 1u) ? 1.0 : -1.0);
    float ang = baseAng + gTime * spinRate;
    float detail = smoothstep(0.22, 0.85, near) * (1 - bokeh);
    // Distinct snowflake silhouettes: fine crystalline stars for dendrites, lumpy clusters for wet clumps
    float star = (cls == 1u) ? (0.24 * cos(6 * ang + ph) + 0.09 * cos(12 * ang + 2 * ph) + 0.07 * cos(3 * ang - ph))
                             : (0.16 * cos(5 * ang + ph) + 0.11 * cos(3 * ang - 2 * ph) + 0.08 * cos(2 * ang + ph * 3));
    float rr = r * (1 + star * detail);
    float core = exp(-rr * rr * lerp(3.0, 5.8, detail)) * 1.18;
    // Delicate crystalline branches inside larger mid-ground dendrite flakes
    float branches = (cls == 1u && detail > 0.25) ? exp(-abs(sin(3 * ang + ph * 0.5)) * 7.5) * exp(-r * r * 2.8) * 0.42 * detail : 0;
    float halo = exp(-r * r * 1.65) * 0.24 * near;
    float soft = saturate(core + branches + halo);
    // Gated hexagonal aperture bokeh (only computed for the ~8% near-camera flakes)
    if (bokeh > 0.001) {
        float ap = baseAng + (s & 63u) * 0.1;
        float hexr = r * cos(fmod(abs(ap), 1.0471976) - 0.5235988) / 0.8660254;
        hexr = lerp(r, hexr, 0.28);
        float disc = smoothstep(1.0, 0.66, hexr) * (0.50 + 0.50 * smoothstep(0.45, 0.92, hexr)) * (0.9 + 0.1 * Noise1(ap * 3 + (s & 255u)));
        soft = lerp(soft, disc, bokeh);
    }

    float lit = dot(i.uv, float2(-0.545, -0.838)) * (1 - 0.7 * bokeh);
    float3 tint = lerp(float3(0.74, 0.84, 1.0), float3(1.0, 0.99, 0.96), saturate(0.55 + 0.6 * lit));
    if (bokeh > 0.001) tint = lerp(tint, lerp(float3(1.0, 0.98, 0.95), float3(0.84, 0.91, 1.06), smoothstep(0.68, 1.0, r)), bokeh);
    tint = lerp(tint, float3(0.78, 0.85, 0.96) * 0.76, z * z);                // aerial perspective
    // Crystalline facet glint (powder & dendrites sparkle crisply as they tumble)
    float glintAmp = cls == 0u ? 0.35 : (cls == 1u ? 0.26 : 0.12);
    float glint = 1 + glintAmp * near * pow(saturate(0.5 + 0.5 * sin(gTime * (1.8 + ((s >> 14) & 15u) * 0.25) + ph)), 3);
    float a = soft * i.info.z * gOpacity * fcm;
    if (z > 0.08) a *= 1 - saturate(FxA(i.pos.xy));      // behind the letters
    // Flakes scatter ambient desktop light + weather light + glowing lyrics + backlit sunbeams
    float3 c = gPaperWhite * tint * glint * air * 0.88 + deskEnv * (0.28 + 0.22 * near) * glint + wordLight * (1.6 + 0.8 * near) * glint;
    if (gSun > 0.003) {
        float sunLit = SampleSunPolar(i.pos.xy).penumbra;
        c += lerp(gSunCol, float3(1.0, 0.98, 0.94), 0.35) * gPaperWhite * sunLit * gSun * (0.45 + 0.55 * near) * glint * 0.78;
    }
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
    float top = sp.y - max(gPileMax, 24.0 * gDpi) * 1.55 - 8 * gDpi;
    // Extend below sp.y to hold the overhanging snow lip, soft contact drop-shadow, and window icicles!
    float bot = sp.y + ((sp.slot > 0 && sp.slot < 56) ? 34.0 * gDpi : 10.0 * gDpi);   // icons have no icicles
    float2 px = float2(lerp(sp.x0, sp.x1, corner.x), lerp(top, bot, corner.y));
    o.pos = PxToNdc(px);
    o.span = iid;
    return o;
}

float2 SampleSmoothPile(Span sp, float x) {
    float fc = (x - sp.originX) * 0.5;
    int c0 = clamp((int)floor(fc), 0, (int)gCols - 1);
    int c1 = min(c0 + 1, (int)gCols - 1);
    float2 s = lerp(gSmoothRO[sp.slot * gCols + c0], gSmoothRO[sp.slot * gCols + c1], frac(max(fc, 0)));
    float edge = min(x - sp.x0, sp.x1 - x);
    float taper = smoothstep(0, 12 * gDpi, edge);
    float swell = (Noise1(x / (90 * gDpi) + sp.slot * 13.0) - 0.5) * 0.28 + (Noise1(x / (23 * gDpi) + sp.slot * 5.0) - 0.5) * 0.10;
    // Wet snow smooths out wind swells as it slumps
    float sw = swell * smoothstep(2.0, 12.0, s.x) * (1 - 0.55 * gSnowWet);
    return float2(s.x * taper * (1 + sw), s.y * taper);
}

// Snow drift with overhanging lip, contact shadow below, procedural melting icicles on window tops,
// desktop color bounce, multi-hue subsurface scatter, and wet slush transformation during rain!
float4 PS_Pile(PileOut i) : SV_Target {
    Span sp = gSpans[i.span];
    float x = i.pos.x, y = i.pos.y;
    float2 hs = SampleSmoothPile(sp, x);
    float h = hs.x;
    if (h < 0.25) discard;   // no FP16 blend for the empty part of the quad

    float2 suv = i.pos.xy / gScreen;
    float fcm = lerp(0.15, 1.0, FocusClearMask(i.pos.xy));
    float3 air = (1 - gDarkness * 0.42) * lerp(1, gLookTint, 0.6) * (1 + gFlash * 2.2 * gBoltTint);
    float3 deskEnv = gCaptureValid > 0.5 ? gDeskPile.SampleLevel(gLinear, suv, 5.0).rgb / max(gPaperWhite, 0.1) : 0.0;

    // Organic overhanging snow lip (cornice) extending slightly below sp.y so the drift never looks cut off with a ruler
    float lipNoise = Noise1(x / (14 * gDpi) + sp.slot * 19.3) * 0.65 + Noise1(x / (5.5 * gDpi) + sp.slot * 3.7) * 0.35;
    float overhang = smoothstep(2.0 * gDpi, 14.0 * gDpi, h) * (1.4 + 3.2 * lipNoise) * gDpi * (1 - 0.35 * gSnowWet);
    float botY = sp.y + overhang;

    // ---- 1) Below the snow lip: soft contact shadow + translucent refracting icicles on window roofs!
    if (y > botY + 0.5) {
        float dy = y - botY;
        float shA = exp(-dy / (3.2 * gDpi)) * smoothstep(1.5 * gDpi, 10.0 * gDpi, h) * 0.32 * fcm;
        float4 outCol = float4(0, 0, 0, shA);

        // Procedural icicles hang under thick window-top snow piles (not desktop icons, slots 56..63) and visibly melt away in rain
        float icicleGrow = smoothstep(6.5 * gDpi, 18.0 * gDpi, h) * (1 - saturate(gSnowWet * 1.15));
        if (sp.slot > 0 && sp.slot < 56 && icicleGrow > 0.02) {
            float cellW = 13.0 * gDpi;
            float fx = (x - sp.originX) / cellW;
            int cid = (int)floor(fx);
            uint ih = Hash((uint)cid * 2654435761u ^ sp.slot * 977u);
            if ((ih & 7u) < 4u) {   // ~50% of cells grow an icicle
                float cx = (cid + 0.25 + 0.5 * ((ih >> 4) & 255u) / 255.0) * cellW + sp.originX;
                float iLen = (7.0 + 19.0 * pow(((ih >> 12) & 255u) / 255.0, 1.3)) * gDpi * icicleGrow;
                float iW = (1.6 + 1.8 * (((ih >> 20) & 255u) / 255.0)) * gDpi;
                float u = saturate(dy / max(iLen, 1.0));
                if (dy < iLen) {
                    float rib = 1 + 0.14 * sin(dy / (2.2 * gDpi) + (ih & 15u));
                    float halfW = iW * pow(max(1 - u, 0.0), 0.78) * rib;
                    float dx = x - cx;
                    float icA = saturate(halfW - abs(dx) + 0.5) * smoothstep(iLen, iLen - 1.5 * gDpi, dy) * 0.86 * fcm;
                    if (icA > 0.01) {
                        float nx = clamp(dx / max(halfW, 0.5), -1.0, 1.0);
                        float nz = sqrt(max(1 - nx * nx, 0.05));
                        float2 refUv = saturate(suv + float2(nx * 0.012, 0.004));
                        float3 bg = gCaptureValid > 0.5 ? gDeskPile.SampleLevel(gLinear, refUv, 1.2).rgb : gPaperWhite * 0.15;
                        float fres = pow(1 - nz, 3.0);
                        float glint = pow(saturate(dot(normalize(float3(nx, -0.25, nz)), normalize(float3(-0.5, 0.74, 0.65)))), 28);
                        float3 iceC = bg * float3(0.86, 0.94, 1.02) * 0.85
                                    + gPaperWhite * (float3(0.75, 0.88, 1.0) * (0.28 + 0.55 * fres) + float3(1.0, 0.99, 0.97) * glint * 1.6) * air;
                        outCol = float4(iceC * icA, icA) + outCol * (1 - icA);
                    }
                }
            }
        }
        return outCol;
    }

    // ---- 2) Inside the snow drift itself
    float top = sp.y - h;
    float d = y - top;
    float a = saturate(d + 0.5) * saturate(botY - y + 0.5) * fcm;
    if (a <= 0.001) discard;

    float dh = hs.y;
    float wet = saturate(gSnowWet);
    // Crest roundness + overhanging underside curl
    float rc = clamp(h * 0.6, 1.5, 10 * gDpi);
    float ang = saturate(d / rc) * 1.25;
    float underCurl = smoothstep(sp.y - 2.0 * gDpi, botY, y) * 0.65;
    float3 n = float3(-dh * 1.4 * cos(ang), cos(ang) - underCurl, sin(ang) + 0.18);
    // Wind ripples and fine crystalline pits (smoothed out as snow turns to wet slush)
    float2 rp = float2(x, y * 2.2) / (12 * gDpi) + sp.slot * 7.0, fp = float2(x, y) / (3.5 * gDpi);
    float2 g = float2(ValueNoise2D(rp + float2(0.5, 0)) - ValueNoise2D(rp - float2(0.5, 0)), ValueNoise2D(rp + float2(0, 0.5)) - ValueNoise2D(rp - float2(0, 0.5)))
             + float2(ValueNoise2D(fp + float2(0.5, 0)) - ValueNoise2D(fp - float2(0.5, 0)), ValueNoise2D(fp + float2(0, 0.5)) - ValueNoise2D(fp - float2(0, 0.5))) * 0.32;
    n.xy += g * float2(0.68, 0.42) * (1 - 0.55 * wet);
    n = normalize(n);

    const float3 L = normalize(float3(-0.50, 0.74, 0.46));
    float ndl = dot(n, L);
    float diff = saturate((ndl + 0.4) / 1.4);
    float depth = saturate(d / max(h + overhang, 1.0));
    float3 sun = float3(1.0, 0.975, 0.93), sky = float3(0.56, 0.68, 0.94);

    // Dry fluffy snow -> dark, glossy translucent slush when rain hits
    float3 dryAlb = float3(1.0, 1.0, 1.0);
    float3 slushAlb = float3(0.76, 0.83, 0.92);
    float3 alb = lerp(dryAlb, slushAlb, wet * (0.55 + 0.45 * depth));
    float3 c = alb * (sun * diff * 0.80 + sky * (0.36 + 0.22 * n.y));

    // Thickness-dependent multi-hue SSS: thin crests stay warm white, deep drift shifts ice-blue
    float thick = saturate((h - d) / (16.0 * gDpi));
    c = lerp(c, c * float3(0.78, 0.87, 1.04), depth * (0.45 + 0.25 * thick));
    c += float3(0.18, 0.34, 0.62) * saturate(1 - abs(ndl) * 2) * (0.22 + 0.16 * thick);
    // Desktop ambient light bounce (makes drifts glow with neon/warm window colors underneath!)
    c += alb * deskEnv * (0.18 + 0.22 * depth);
    // Crest rim catchlight + soft underside contact shade
    c *= 1 + 0.12 * smoothstep(2.2 * gDpi, 0.0, d);
    c *= lerp(0.68, 1.0, smoothstep(0.0, 4.5 * gDpi, botY - y) * 0.78 + 0.22 * (1 - depth));

    // Specular: crisp ice sheen when dry -> strong glossy water film reflection when melting in rain!
    float3 hv = normalize(L + float3(0, 0, 1));
    float specPow = lerp(38.0, 96.0, wet);
    float specAmt = lerp(0.24, 0.85, wet);
    c += sun * pow(saturate(dot(n, hv)), specPow) * specAmt;
    if (wet > 0.02) {
        float fres = pow(1 - saturate(n.z), 3.0);
        c += (deskEnv * 0.55 + sky * 0.35) * fres * wet * 0.65;
    }

    // View/facet-dependent crystal sparkles (masked phase -> zero stutter; fade out as snow turns slushy)
    uint s = Hash((uint)x * 92837u ^ (uint)y * 689287u ^ sp.slot * 31u);
    if ((s & 1023u) < 7u && wet < 0.85) {
        float ph = ((s >> 10) & 1023u) / 1023.0 * 6.2831853;
        float3 microN = normalize(n + float3(((s >> 20) & 15u) / 15.0 - 0.5, ((s >> 24) & 15u) / 15.0 - 0.5, 0.2) * 0.7);
        float facet = pow(saturate(dot(microN, hv)), 10);
        float tw = pow(saturate(0.5 + 0.5 * sin(gTime * (1.8 + ((s >> 12) & 7u) * 0.4) + ph)), 6);
        c += facet * tw * (0.6 + 1.4 * saturate(n.y)) * gSparkle * (1 - wet);
    }

    // Snow you could scoop up (snowmen): soft glow + waking crystals under the cursor
    if (gScoopHover > 0.5) {
        float2 dc = (float2(x, y) - gCursor) / (70 * gDpi);
        float gl = exp(-dot(dc, dc) * 2.0);
        float ph = ((s >> 8) & 1023u) / 1023.0 * 6.2831853;
        c *= 1 + 0.18 * gl;
        c += sun * gl * ((s & 255u) < 10u ? 0.9 : 0.0) * (0.6 + 0.4 * sin(gTime * 9 + ph));
    }

    float3 col = gPaperWhite * c * air;
    // Transparent wet edges as pile thins out during melting
    float thinFade = lerp(1.0, smoothstep(0.25, 2.0 * gDpi, h), wet * 0.65);
    a *= thinFade;
    return float4(col * a, a);
}

float4 PS_Flake(VOut i) : SV_Target { return FlakeBody(i) * DepthSandwich(i.pos.xy, i.info.x); }
