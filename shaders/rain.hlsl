#include "common.hlsli"
#include "lyricfx.hlsli"

RWStructuredBuffer<Particle> gRainRW : register(u0);
StructuredBuffer<Span> gSpans : register(t0);
StructuredBuffer<Particle> gRainRO : register(t0);
Texture2D<float4> gDesk : register(t1);
SamplerState gLinear : register(s0);

static const float kSplashLife = 0.32;

void Spawn(uint id, inout Particle q, bool fresh) {
    uint s = Hash(id * 9781u + gFrame * 6271u + 17u);
    float z = pow(Rand(s), 0.65);                       // depth: more far drops than near
    float spread = abs(gWind) * gScreen.y * 0.5 + 40;
    q.p.x = Rand(s) * (gScreen.x + spread) - (gWind > 0 ? spread : 0);
    q.p.y = fresh ? Rand(s) * gScreen.y : -20 - Rand(s) * gScreen.y * 0.25;
    q.p.z = z;
    q.p.w = 0;
    float speed = lerp(900, 2500, gRainSpeed) * gDpi * lerp(1.0, 0.42, z) * (0.88 + 0.24 * Rand(s));
    q.v = float4(gWind * speed * 0.42, speed, 0, asfloat(s));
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
    q.v.x = lerp(q.v.x, gWind * speed * 0.42, saturate(gDt * 2.5));
    if (gCursorActive > 0.5) {
        float2 d = q.p.xy - gCursor;
        float r = 150 * gDpi, len = length(d);
        if (len < r && len > 1) {
            float fall = 1 - len / r;
            q.v.x += (d.x / len) * fall * fall * 5200 * gDt + gCursorVel.x * fall * 2.0 * gDt;
        }
    }
    float2 np = q.p.xy + q.v.xy * gDt;

    // the words are solid: a drop in the middle layers that crosses the top of a letter splashes on it
    // (near drops pass in front of the words, far ones behind). The quarter-res occupancy finds candidates,
    // the full-res alpha places the hit on the actual edge.
    if (gHasLyrics > 0.5 && gFx > 0.001 && q.p.z > 0.06 && q.p.z < 0.5 && FxA(q.p.xy) < kSolid) {
        float len = length(np - q.p.xy);
        int n = clamp((int)ceil(len / 3.0), 1, 16);
        float2 prev = q.p.xy;
        [loop] for (int k = 1; k <= n; k++) {
            float2 cur = lerp(q.p.xy, np, k / (float)n);
            if (FxOcc(cur) > kSolid && FxA(cur) > kSolid) {
                float2 a = prev, b = cur;
                [unroll] for (int it = 0; it < 4; it++) { float2 m = (a + b) * 0.5; if (FxA(m) > kSolid) b = m; else a = m; }
                // half the drops just burst into fine spray (no crown), so thin type stays readable
                // thin strokes (outlines, small type) only take spray, crowns would dissolve them
                bool thin = FxA(b + float2(0, 7 * gDpi)) < kSolid;
                if (gSplashes < 0.01 || thin || (Hash(asuint(q.v.w)) & 1)) {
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

    // land on the closest ledge crossed this frame (the taskbar is span 0)
    float hitY = 1e9;
    for (uint k = 0; k < gSpanCount; k++) {
        Span sp = gSpans[k];
        if (k > 0 && gRoofs < 0.5) break;
        // with lyrics up, the nearer drops fall in front of the windows (at the depth of the words)
        if (k > 0 && gHasLyrics > 0.5 && q.p.z < 0.35) continue;
        if (q.p.y <= sp.y && np.y >= sp.y && np.x >= sp.x0 && np.x <= sp.x1 && sp.y < hitY) hitY = sp.y;
    }
    if (hitY < 1e8 && (q.p.z > 0.55 || gSplashes < 0.01)) {
        if (active) Spawn(id, q, false); else { q.v.z = -1; q.p.y = -1e5; }
        gRainRW[id] = q;
        return;
    }
    if (hitY < 1e8) {
        q.p.y = hitY;
        q.p.x = np.x;
        q.v.z = 1e-4;                                   // start the splash
        gRainRW[id] = q;
        return;
    }
    q.p.xy = np;
    q.p.w += gDt;
    if (q.p.y > gScreen.y + 40 || q.p.x < -400 || q.p.x > gScreen.x + 400) {
        if (active) Spawn(id, q, false); else { q.v.z = -1; q.p.y = -1e5; }
    }
    gRainRW[id] = q;
}

struct VOut {
    float4 pos : SV_Position;
    float2 uv : TEXCOORD0;      // falling: x across (-1..1), y along (0 tail .. 1 head)
    float4 info : TEXCOORD1;    // depth, kind (0 streak, 1 splash), age, seed
    float2 origin : TEXCOORD2;
    float size : TEXCOORD3;
};

VOut VS_Rain(uint vid : SV_VertexID, uint iid : SV_InstanceID) {
    VOut o = (VOut)0;
    Particle q = gRainRO[iid];
    float2 corner = float2(vid & 1, vid >> 1);         // 0..1
    if (q.v.z < 0 || q.p.y < -1e4) { o.pos = float4(0, 0, 0, 0); return o; }
    float z = q.p.z;
    float2 px;
    if (q.v.z == 0) {
        float2 dir = normalize(q.v.xy);
        float2 side = float2(-dir.y, dir.x);
        uint sd = asuint(q.v.w);
        float jitter = 0.6 + 0.8 * Rand(sd);
        float len = length(q.v.xy) * lerp(0.008, 0.038, gRainLength) * lerp(1.0, 0.45, z) * jitter;
        float width = lerp(2.0, 0.6, z) * gDpi * (z < 0.12 ? 2.2 : 1.0);
        px = q.p.xy - dir * len * (1 - corner.y) + side * width * (corner.x * 2 - 1);
        o.uv = float2(corner.x * 2 - 1, corner.y);
        o.info = float4(z, 0, 0, q.v.w);
    } else {
        float size = lerp(22, 8, z) * gDpi * (0.3 + gSplashes * 0.7) * (q.p.w < 0 ? 0.6 : 1.0);   // letters are narrow: a smaller crown
        px = q.p.xy + (corner * 2 - 1) * size * float2(1, 0.7) - float2(0, size * 0.55);
        o.uv = corner * 2 - 1;
        o.info = float4(z, q.p.w < 0 ? 2 : 1, q.v.z, q.v.w);
        o.size = size;
        o.origin = q.p.xy;
    }
    o.pos = float4(px / gScreen * float2(2, -2) + float2(-1, 1), 0, 1);
    return o;
}

float Lum(float3 c) { return dot(c, float3(0.2126, 0.7152, 0.0722)); }

float4 PS_Rain(VOut i) : SV_Target {
    float z = i.info.x;
    float2 uv = i.pos.xy / gScreen;
    // a falling drop is a tiny lens: it shows light gathered from the sky above, so streaks read
    // bright against dark scenes and almost vanish against a bright sky, like in a photograph
    float3 bg = gDesk.SampleLevel(gLinear, uv, 3).rgb;
    float3 sky = gDesk.SampleLevel(gLinear, float2(uv.x, 0.12), 7).rgb;
    float3 c = lerp(bg, max(sky, bg), 0.5) * 1.25 + gPaperWhite * 0.06 * gLookTint;
    c *= 1 + gFlash * 5 * gBoltTint;                                // rain glows when lightning strikes
    if (gCaptureValid < 0.5) c = gPaperWhite * 0.6;
    // drops passing the words catch their light (each streak is a tiny lens lit by the glowing letters)
    float3 wordLight = gHasLyrics > 0.5 ? FxLight(uv) * gFx : 0;
    c += wordLight * (i.info.y > 1.5 ? 1.2 : 2.2);
    // anything behind the middle layer is hidden by the letters
    float hide = z > 0.06 ? 1 - saturate(FxA(i.pos.xy)) : 1;
    if (i.info.y < 0.5) {
        float across = exp(-i.uv.x * i.uv.x * 2.5);
        float along = smoothstep(0.0, 0.8, i.uv.y) * (1 - smoothstep(0.9, 1.0, i.uv.y) * 0.6);
        // near streaks are thick and soft (out of focus), far ones thin and faint
        float a = lerp(0.20, 0.06, z) * across * along * gOpacity * hide;
        c *= 1 + 0.35 * smoothstep(0.75, 1.0, i.uv.y) * (1 - z);   // the head of the drop catches the light
        return float4(c * a, a);
    }
    // splash: a crown of droplets thrown up and falling back, plus a quick flat ring
    float age = i.info.z;
    float t = age;
    uint s = asuint(i.info.w);
    float2 local = i.pos.xy - i.origin;
    float a = 0;
    float scale = i.size / 34.0;
    [unroll] for (int k = 0; k < 6; k++) {
        float ang = (Rand(s) - 0.5) * 2.4;
        float v0 = (80 + Rand(s) * 150) * scale;
        float2 vel = float2(sin(ang), -cos(ang)) * v0;
        float2 p = vel * t + float2(0, 0.5 * 1800 * scale * t * t);
        if (p.y > 1) continue;
        float r = (0.7 + Rand(s) * 0.7) * gDpi;
        a += saturate(r - length(local - p) + 0.5);
    }
    float ring = abs(length(local * float2(1, 3.2)) - t * 220 * scale);
    a += saturate(1.2 - ring) * saturate(1 - t * 10) * 0.5;
    a = saturate(a) * (1 - age / kSplashLife) * 0.35 * lerp(gOpacity, 1, 0.3);
    if (i.info.y > 1.5) {
        // a splash on a glowing letter: the crown is lit from below by the word it hit and flashes
        // brighter than paper white for an instant (HDR), like spray over a neon sign
        float3 lit = gFxMask.SampleLevel(gFxLin, i.origin / gScreen + float2(0, 3 / gScreen.y), 1.0).rgb;
        c = c * 0.5 + lit * 2.2 * gLyricLight + gPaperWhite * 0.15;
        a = saturate(a) * (1 - saturate(FxA(i.pos.xy)) * 0.8);    }
    return float4(c * a, a);
}
