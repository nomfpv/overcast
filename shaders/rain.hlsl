#include "common.hlsli"
#include "sky.hlsli"
#include "lyricfx.hlsli"

RWStructuredBuffer<Particle> gRainRW : register(u0);
RWStructuredBuffer<int> gHeights : register(u1);       // snow piles on ledges (px * 256)
StructuredBuffer<Span> gSpans : register(t0);
StructuredBuffer<Particle> gRainRO : register(t0);
Texture2D<float4> gDesk : register(t1);
SamplerState gLinear : register(s0);

static const float kSplashLife = 0.32;

float RainPileAt(uint slot, int col) {
    if (col < 0 || col >= (int)gCols) return 0;
    return max(gHeights[slot * gCols + col], 0) / (float)kPileScale;
}

void MeltSnowAt(uint slot, int col, float amount) {
    // Each raindrop impact carves a small organic melt dimple into the snow pile
    [unroll] for (int k = -2; k <= 2; k++) {
        int c = col + k;
        if (c < 0 || c >= (int)gCols) continue;
        float w = (3 - abs(k)) / 9.0;
        int idx = (int)(slot * gCols + c);
        int cur = gHeights[idx];
        if (cur <= 0) continue;
        int take = min(cur, max(1, (int)(amount * w * kPileScale)));
        InterlockedAdd(gHeights[idx], -take);
    }
}

void Spawn(uint id, inout Particle q, bool fresh) {
    uint s = Hash(id * 9781u + gFrame * 6271u + 17u);
    float z = pow(Rand(s), 0.65);                       // depth: more far drops than near
    float spread = abs(gWind) * gScreen.y * 0.55 + 60;
    q.p.x = Rand(s) * (gScreen.x + spread) - (gWind > 0 ? spread : 0);
    q.p.y = fresh ? Rand(s) * gScreen.y : -20 - Rand(s) * gScreen.y * 0.25;
    q.p.z = z;
    q.p.w = 0;
    float speed = lerp(900, 2500, gRainSpeed) * gDpi * lerp(1.0, 0.42, z) * (0.88 + 0.24 * Rand(s));
    q.v = float4(gWind * speed * 0.42, speed, 0, asfloat(s));
    // window-corner waterfalls: in steady rain the water gathering on a window's top runs off its ends, so a few
    // drops start at a corner instead of the sky; one after another they draw a thin falling stream
    if (!fresh && gRoofs > 0.5 && gSpanCount > 1 && gRain > 0.3 && Rand(s) < 0.035 * saturate((gRain - 0.3) * 2.5)) {
        uint k = 1 + Hash(s) % (gSpanCount - 1);
        Span sp = gSpans[k];
        if (sp.slot > 0 && sp.slot < 56 && sp.x1 - sp.x0 > 80 * gDpi && sp.y > 40 * gDpi) {
            // the downwind end gets most of it
            bool right = Rand(s) < (gWind >= 0 ? 0.7 : 0.3);
            q.p.x = right ? sp.x1 + 1.5 * gDpi : sp.x0 - 1.5 * gDpi;
            q.p.y = sp.y + 1;
            q.p.z = 0.3;
            float sp0 = lerp(380, 620, Rand(s)) * gDpi;
            q.v = float4((right ? 1 : -1) * 22 * gDpi + gWind * 40 * gDpi, sp0, 0, asfloat(s));
        }
    }
}

[numthreads(256, 1, 1)]
void CS_Rain(uint id : SV_DispatchThreadID) {
    if (id >= 40000) return;
    Particle q = gRainRW[id];
    bool active = id < gRainActive;

    if (q.v.z < 0) {                                    // dead
        if (active) Spawn(id, q, true);
        gRainRW[id] = q;
        return;
    }
    if (q.v.z > 0) {                                    // splashing
        q.v.z += gDt;
        if (q.v.z > kSplashLife) {
            if (active) Spawn(id, q, false); else { q.v.z = -1; q.p.y = -1e5; }
        }
        gRainRW[id] = q;
        return;
    }

    float speed = q.v.y;
    // gusts travel across the screen as swirling curtains: divergence-free curl noise drifting with the wind
    float2 gq = float2(q.p.x / (560 * gDpi) - gTime * 0.30 * (gWind >= 0 ? 1 : -1), q.p.y / (420 * gDpi) - gTime * 0.18);
    float swirl = CurlNoise2D(gq).x + 0.5 * CurlNoise2D(gq * 2.3 + 5.1).x;
    float gustX = swirl * (0.12 + abs(gWind) * 0.6) * speed * 0.16;
    q.v.x = lerp(q.v.x, gWind * speed * 0.42 + gustX + FluidVel(q.p.xy).x * lerp(1.0, 0.4, q.p.z), saturate(gDt * 2.5));
    if (gCursorActive > 0.5) {
        float2 d = q.p.xy - gCursor;
        float r = 150 * gDpi, len = length(d);
        if (len < r && len > 1) {
            float fall = 1 - len / r;
            q.v.x += (d.x / len) * fall * fall * 5200 * gDt + gCursorVel.x * fall * 2.0 * gDt;
        }
    }
    float2 np = q.p.xy + q.v.xy * gDt;

    // the words are solid: only march when inside the monitor bounds
    if (gHasLyrics > 0.5 && gFx > 0.001 && q.p.z > 0.06 && q.p.z < 0.5 && np.y >= 0 && q.p.y < gScreen.y && FxA(q.p.xy) < kSolid) {
        float len = length(np - q.p.xy);
        int n = clamp((int)ceil(len / 3.0), 1, 16);
        float2 prev = q.p.xy;
        [loop] for (int k = 1; k <= n; k++) {
            float2 cur = lerp(q.p.xy, np, k / (float)n);
            if (FxOcc(cur) > kSolid && FxA(cur) > kSolid) {
                float2 a = prev, b = cur;
                [unroll] for (int it = 0; it < 4; it++) { float2 m = (a + b) * 0.5; if (FxA(m) > kSolid) b = m; else a = m; }
                // a thin stroke lets the drop fall on past it (it used to vanish there, and half of all hits vanished
                // too: rain looked cut off by an invisible line); everything else lands and splashes on the word
                bool thin = FxA(b + float2(0, 7 * gDpi)) < kSolid;
                if (thin) { prev = cur; continue; }
                if (gSplashes < 0.01) {
                    if (active) Spawn(id, q, false); else { q.v.z = -1; q.p.y = -1e5; }
                } else {
                    q.p.xy = a;
                    q.p.w = -1;                                 // marks a splash on a word (lit by it)
                    q.v.z = 1e-4;
                }
                gRainRW[id] = q;
                return;
            }
            prev = cur;
        }
    }

    // land on the closest ledge (or snow pile sitting on it) crossed this frame (the taskbar is span 0)
    float hitY = 1e9, hitX = np.x;
    bool hitSnow = false;
    uint hitSlot = 0;
    int hitCol = 0;
    for (uint k = 0; k < gSpanCount; k++) {
        Span sp = gSpans[k];
        if (k > 0 && gRoofs < 0.5) break;
        if (k > 0 && gHasLyrics > 0.5 && q.p.z < 0.35) continue;
        if (k > 0 && q.p.z > 0.55) continue;   // near drops fall in front of the windows: they pass by instead of vanishing on a ledge they are not near
        float dy = max(np.y - q.p.y, 1e-3);
        int col = (int)((np.x - sp.originX) * 0.5);
        float sh = RainPileAt(sp.slot, col);
        float surfY = sp.y - sh;
        if (q.p.y <= surfY + 1 && np.y >= surfY) {
            float tHit = saturate((surfY - q.p.y) / dy);
            float hx = lerp(q.p.x, np.x, tHit);
            if (hx >= sp.x0 && hx <= sp.x1 && surfY < hitY) {
                hitY = surfY;
                hitX = hx;
                hitSnow = sh > 0.4;
                hitSlot = sp.slot;
                hitCol = (int)((hx - sp.originX) * 0.5);
            }
        }
    }
    if (hitY < 1e8) {
        if (hitSnow) {
            // Rain actively melts snow piles where drops hit, carving subtle craters & slush spray
            MeltSnowAt(hitSlot, hitCol, lerp(0.85, 0.25, q.p.z) * gDpi);
        }
        if (gSplashes < 0.01) {
            if (active) Spawn(id, q, false); else { q.v.z = -1; q.p.y = -1e5; }
            gRainRW[id] = q;
            return;
        }
        q.p.y = hitY;
        q.p.x = hitX;
        q.p.w = hitSnow ? -2.0 : 0.0;                     // -2: slush splash on snow
        q.v.z = 1e-4;                                     // start the splash
        gRainRW[id] = q;
        return;
    }
    q.p.xy = np;
    q.p.w += gDt;
    float spread = abs(gWind) * gScreen.y * 0.55 + 140;
    if (q.p.y > gScreen.y + 40 || q.p.x < -spread || q.p.x > gScreen.x + spread) {
        if (active) Spawn(id, q, false); else { q.v.z = -1; q.p.y = -1e5; }
    }
    gRainRW[id] = q;
}

struct VOut {
    float4 pos : SV_Position;
    float2 uv : TEXCOORD0;      // falling: x across (-1..1), y along (0 tail .. 1 head)
    float4 info : TEXCOORD1;    // depth, kind (0 streak, 1 splash, 2 word splash, 3 snow slush), age, unused
    float2 origin : TEXCOORD2;
    float size : TEXCOORD3;
    nointerpolation uint seed : TEXCOORD4;
};

VOut VS_Rain(uint vid : SV_VertexID, uint iid : SV_InstanceID) {
    VOut o = (VOut)0;
    Particle q = gRainRO[iid];
    float2 corner = float2(vid & 1, vid >> 1);         // 0..1
    if (q.v.z < 0 || q.p.y < -1e4) { o.pos = float4(2, 2, 2, 1); return o; }
    float z = q.p.z;
    uint sd = asuint(q.v.w);
    float2 px;
    if (q.v.z == 0) {
        float2 dir = normalize(q.v.xy);
        float2 side = float2(-dir.y, dir.x);
        uint s2 = sd;
        float jitter = 0.6 + 0.8 * Rand(s2);
        float len = length(q.v.xy) * lerp(0.008, 0.038, gRainLength) * lerp(1.0, 0.45, z) * jitter;
        float width = lerp(2.0, 0.6, z) * gDpi * (z < 0.12 ? 2.2 : 1.0);
        px = q.p.xy - dir * len * (1 - corner.y) + side * width * (corner.x * 2 - 1);
        o.uv = float2(corner.x * 2 - 1, corner.y);
        o.info = float4(z, 0, 0, 0);
    } else {
        float kind = q.p.w < -1.5 ? 3 : (q.p.w < -0.5 ? 2 : 1);
        float size = lerp(22, 8, z) * gDpi * (0.3 + gSplashes * 0.7) * (kind == 2 ? 0.6 : kind == 3 ? 0.85 : 1.0);
        px = q.p.xy + (corner * 2 - 1) * size * float2(1, 0.7) - float2(0, size * 0.55);
        o.uv = corner * 2 - 1;
        o.info = float4(z, kind, q.v.z, 0);
        o.size = size;
        o.origin = q.p.xy;
    }
    o.seed = sd;
    px += gParallax * (0.45 - z);
    o.pos = PxToNdc(px);
    return o;
}

float4 RainBody(VOut i) {
    float z = i.info.x;
    float2 uv = i.pos.xy / gScreen;
    float3 c;
    if (gCaptureValid > 0.5) {
        // Close foreground streaks refract the desktop slightly along their curved water cylinder!
        float nearRef = (i.info.y < 0.5 && z < 0.28) ? saturate(1.0 - z / 0.28) * saturate(gRefraction) : 0.0;
        float2 refOff = nearRef > 0.01 ? float2(i.uv.x * 0.0055, 0.0022) * nearRef : float2(0, 0);
        float3 bg = gDesk.SampleLevel(gLinear, saturate(uv + refOff), lerp(3.0, 0.8, nearRef)).rgb;
        float3 sky = gDesk.SampleLevel(gLinear, float2(uv.x, 0.12), 7).rgb;
        c = lerp(bg, max(sky, bg), lerp(0.3, 0.15, nearRef)) * lerp(1.2, 1.4, nearRef) + gPaperWhite * (0.035 + 0.08 * nearRef * abs(i.uv.x)) * gLookTint;   // less grey wash: the streak is the scene behind, brightened
    } else {
        c = gPaperWhite * 0.6 * gLookTint;
    }
    c *= 1 + gFlash * 5 * gBoltTint;                                // rain glows when lightning strikes
    float3 wordLight = gHasLyrics > 0.5 ? FxLight(uv) * gFx : 0;
    c += wordLight * (i.info.y > 1.5 && i.info.y < 2.5 ? 1.2 : 2.2);
    float hide = z > 0.06 ? 1 - saturate(FxA(i.pos.xy)) : 1;
    hide *= lerp(0.15, 1.0, FocusClearMask(i.pos.xy));
    if (i.info.y < 0.5) {
        // a falling drop photographed over a frame: a thin water cylinder (bright rims where it refracts the light,
        // a clearer core), soft at both ends, flickering along its length because the drop wobbles as it falls;
        // not a painted gradient with a glowing head
        float x2 = i.uv.x * i.uv.x;
        float body = pow(saturate(1 - x2), 1.5);
        float rim = smoothstep(0.15, 0.6, x2) * body;
        float along = smoothstep(0.0, 0.35, i.uv.y) * smoothstep(1.0, 0.82, i.uv.y);
        float wob = 0.75 + 0.25 * sin(i.uv.y * (9 + (i.seed & 7)) + (i.seed >> 3) * 0.37);
        float a = lerp(0.22, 0.05, z) * (0.55 * body + 0.6 * rim) * along * wob * gOpacity * hide;
        c *= 0.9 + 0.5 * rim;
        if (gSun > 0.003) {
            float sunLit = SampleSunPolar(i.pos.xy).penumbra;
            c += lerp(gSunCol, float3(1.0, 0.98, 0.92), 0.35) * gPaperWhite * sunLit * gSun * lerp(0.95, 0.28, z) * (0.55 + 0.85 * rim);
        }
        return float4(c * a, a);
    }
    // splash: a crown of droplets thrown up and falling back, plus a quick flat ring
    float age = i.info.z;
    float t = age;
    uint s = i.seed;
    float2 local = i.pos.xy - i.origin;
    float a = 0;
    float scale = i.size / 34.0;
    bool slush = i.info.y > 2.5;
    [unroll] for (int k = 0; k < 6; k++) {
        float ang = (Rand(s) - 0.5) * (slush ? 2.1 : 2.4);
        float v0 = (slush ? 55 + Rand(s) * 95 : 80 + Rand(s) * 150) * scale;
        float r = (slush ? 1.0 + Rand(s) * 1.0 : 0.7 + Rand(s) * 0.7) * gDpi;   // draw RNG before branch so droplets never teleport
        float2 vel = float2(sin(ang), -cos(ang)) * v0;
        float2 p = vel * t + float2(0, 0.5 * 1800 * scale * t * t);
        if (p.y > 1) continue;
        a += saturate(r - length(local - p) + 0.5);
    }
    float ring = abs(length(local * float2(1, 3.2)) - t * (slush ? 140 : 220) * scale);
    a += saturate(1.2 - ring) * saturate(1 - t * 10) * (slush ? 0.35 : 0.5);
    a = saturate(a) * (1 - age / kSplashLife) * (slush ? 0.55 : 0.35) * lerp(gOpacity, 1, 0.3) * lerp(0.15, 1.0, FocusClearMask(i.pos.xy));
    if (slush) {
        // wet slush spray: pale snow-blue lit by the desktop and weather
        c = lerp(c, gPaperWhite * float3(0.76, 0.84, 0.96) * (1 - gDarkness * 0.4) * gLookTint * (1 + gFlash * 2.5 * gBoltTint), 0.7);
    } else if (i.info.y > 1.5) {
        float3 lit = gFxMask.SampleLevel(gFxLin, i.origin / gScreen + float2(0, 3 / gScreen.y), 1.0).rgb;
        c = c * 0.5 + lit * 2.2 * gLyricLight + gPaperWhite * 0.15;
        a = saturate(a) * (1 - saturate(FxA(i.pos.xy)) * 0.8);
    }
    return float4(c * a, a);
}

float4 PS_Rain(VOut i) : SV_Target { return RainBody(i) * DepthSandwich(i.pos.xy, i.info.x); }
