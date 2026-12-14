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
    float r = s.width * 14;
    float2 corner = float2(vid & 1, vid >> 1);
    float2 px = lerp(min(a, b) - r, max(a, b) + r, corner);
    o.pos = float4(px / gScreen * float2(2, -2) + float2(-1, 1), 0, 1);
    o.ab = float4(a, b);
    o.wg = float2(s.width, s.glow);
    return o;
}

float4 PS_Bolt(VOut i) : SV_Target {
    float2 a = i.ab.xy, b = i.ab.zw, p = i.pos.xy;
    float2 ab = b - a;
    float t = saturate(dot(p - a, ab) / max(dot(ab, ab), 1e-4));
    float d = length(p - (a + ab * t));
    float w = i.wg.x;
    float core = exp(-(d * d) / (w * w) * 1.6);
    float glow = exp(-d / (w * 2.5)) * 0.22 + exp(-d / (w * 10)) * 0.05;
    // visible only during the bright parts of the flash, fading out with return strokes
    float env = saturate(gFlash * 1.6) * saturate(1.2 - gBoltAge);
    float3 c = gPaperWhite * float3(0.82, 0.88, 1.0) * lerp(1, gBoltTint, 0.6 * saturate(1 - core)) * (core * 4.5 + glow) * env * i.wg.y;   // the white-hot core stays white, the glow takes the song's colour
    c *= 1 - saturate(FxA(p)) * 0.9;                     // the bolt is far away: the words stand in front of it
    return float4(c, 0);
}

// The same bolt drawn into the quarter-resolution texture that water reflects. The channel is widened to at
// least a texel there (keeping its total light), or the thin core would fall between the samples.
float4 PS_BoltTex(VOut i) : SV_Target {
    float2 a = i.ab.xy, b = i.ab.zw, p = i.pos.xy * 4;
    float2 ab = b - a;
    float t = saturate(dot(p - a, ab) / max(dot(ab, ab), 1e-4));
    float d = length(p - (a + ab * t));
    float w0 = i.wg.x, w = max(w0, 4.5);
    float core = exp(-(d * d) / (w * w) * 1.6) * (w0 / w);
    float glow = exp(-d / (w * 2.5)) * 0.22 * (w0 / w) + exp(-d / (w0 * 10)) * 0.05;
    float env = saturate(gFlash * 1.6) * saturate(1.2 - gBoltAge);
    return float4(gPaperWhite * float3(0.82, 0.88, 1.0) * gBoltTint * (core * 4.5 + glow) * env * i.wg.y, 0);
}
