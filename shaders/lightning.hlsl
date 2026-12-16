#include "common.hlsli"
#include "lyricfx.hlsli"

struct Segment { float ax, ay, bx, by; float width, glow, pad0, pad1; };
StructuredBuffer<Segment> gSegs : register(t0);

struct VOut {
    float4 pos : SV_Position;
    nointerpolation float4 ab : TEXCOORD0;
    nointerpolation float2 wg : TEXCOORD1;
};

VOut VS_Bolt(uint vid : SV_VertexID, uint iid : SV_InstanceID) {
    VOut o;
    Segment s = gSegs[iid];
    float2 a = float2(s.ax, s.ay), b = float2(s.bx, s.by);
    // Progressive leader propagation: bolt zips down over the first 45 ms
    float leaderY = saturate(gBoltAge / 0.045) * gScreen.y * 1.15;
    if (min(a.y, b.y) > leaderY && gBoltAge < 0.06) {
        o.pos = float4(2, 2, 2, 1); o.ab = 0; o.wg = 0; return o;
    }
    float w = max(s.width, 0.25);
    float r = w * 14;
    float2 ab = b - a;
    float L = length(ab);
    float2 ax = L > 1e-4 ? ab / L : float2(0, 1);
    float2 pe = float2(-ax.y, ax.x);
    float2 corner = float2(vid & 1, vid >> 1) * 2 - 1;
    float2 px = 0.5 * (a + b) + ax * (corner.x * (0.5 * L + r)) + pe * (corner.y * r);
    o.pos = PxToNdc(px);
    o.ab = float4(a, b);
    o.wg = float2(w, s.glow);
    return o;
}

float4 PS_Bolt(VOut i) : SV_Target {
    float2 a = i.ab.xy, b = i.ab.zw, p = i.pos.xy;
    float2 ab = b - a;
    float t = saturate(dot(p - a, ab) / max(dot(ab, ab), 1e-4));
    float d = length(p - (a + ab * t));
    float w = max(i.wg.x, 0.25);
    float core = exp(-(d * d) / (w * w) * 1.6);
    float glow = exp(-d / (w * 2.5)) * 0.22 + exp(-d / (w * 10)) * 0.05;
    // Soft endcap taper prevents bright additive dots where segments meet at joints
    float endTaper = smoothstep(0.0, 0.12, t) * smoothstep(1.0, 0.88, t) * 0.35 + 0.65;
    // Visible during return strokes plus a brief ionized violet afterglow channel
    float env = saturate(gFlash * 1.6) * saturate(1.2 - gBoltAge);
    float ion = exp(-max(gBoltAge - 0.08, 0) * 6.5) * smoothstep(0.03, 0.10, gBoltAge) * 0.35;
    float3 hot = float3(0.84, 0.90, 1.0) * lerp(1, gBoltTint, 0.55 * saturate(1 - core)) * (core * 4.5 + glow) * env;
    float3 after = float3(0.55, 0.36, 0.95) * gBoltTint * (core * 0.9 + glow * 0.7) * ion;
    float3 c = gPaperWhite * (hot + after) * i.wg.y * endTaper;
    c *= 1 - saturate(FxA(p)) * 0.9;                     // the bolt is far away: the words stand in front of it
    c *= lerp(0.15, 1.0, FocusClearMask(p));
    return float4(c, 0);
}

// The same bolt drawn into the quarter-resolution texture that water reflects.
float4 PS_BoltTex(VOut i) : SV_Target {
    float2 a = i.ab.xy, b = i.ab.zw;
    float2 p = i.pos.xy * (gScreen / max(floor(gScreen / 4), 1.0));
    float2 ab = b - a;
    float t = saturate(dot(p - a, ab) / max(dot(ab, ab), 1e-4));
    float d = length(p - (a + ab * t));
    float w0 = max(i.wg.x, 0.25), w = max(w0, 4.5);
    float core = exp(-(d * d) / (w * w) * 1.6) * (w0 / w);
    float glow = exp(-d / (w * 2.5)) * 0.22 * (w0 / w) + exp(-d / (w0 * 10)) * 0.05;
    float env = saturate(gFlash * 1.6) * saturate(1.2 - gBoltAge);
    return float4(gPaperWhite * float3(0.82, 0.88, 1.0) * gBoltTint * (core * 4.5 + glow) * env * i.wg.y, 0);
}
