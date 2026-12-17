#include "common.hlsli"
#include "lyricfx.hlsli"

// Segments from Weather::BuildBolt (a stepped-leader race). pad0: when the leader reached b, pad1: when it reached a,
// plus flags * 10 (1 main channel, 2 inside the cloud, 4 spark, 8 the cloud base hides its top).
struct Segment { float ax, ay, bx, by; float width, glow, pad0, pad1; };
StructuredBuffer<Segment> gSegs : register(t0);

static const float kLead = 0.045;   // mirrors kBoltLead in weather.cpp: the leader grows, then the return stroke

struct VOut {
    float4 pos : SV_Position;
    nointerpolation float4 ab : TEXCOORD0;
    nointerpolation float2 wg : TEXCOORD1;
    nointerpolation float4 info : TEXCOORD2;   // reached a, reached b, flags, growth (0..1 of the segment drawn)
};

uint Flags(Segment s) { return (uint)floor(s.pad1 / 10.0); }

VOut VS_Bolt(uint vid : SV_VertexID, uint iid : SV_InstanceID) {
    VOut o = (VOut)0;
    Segment s = gSegs[iid];
    uint fl = Flags(s);
    float tA = s.pad1 - fl * 10.0, tB = s.pad0;
    float age = gBoltAge;
    float2 a = float2(s.ax, s.ay), b = float2(s.bx, s.by);
    // the leader has not got here yet
    if (age < tA) { o.pos = float4(2, 2, 2, 1); return o; }
    float grow = saturate((age - tA) / max(tB - tA, 1e-4));
    if (fl & 4) grow = saturate((age - kLead) / 0.05);           // sparks fly out from the strike point
    b = lerp(a, b, grow);
    // between strokes the wind pushes the channel sideways; the strike point stays where it hit
    if (fl & 1) {
        float drift = (gWind * 10 + 5) * gDpi * max(age - kLead, 0);
        a.x += drift * saturate(1 - a.y / gScreen.y);
        b.x += drift * saturate(1 - b.y / gScreen.y);
    }
    float w = max(s.width, 0.25);
    float r = w * ((fl & 2) ? 26 : 14);
    float2 ab = b - a;
    float L = length(ab);
    float2 ax = L > 1e-4 ? ab / L : float2(0, 1);
    float2 pe = float2(-ax.y, ax.x);
    float2 corner = float2(vid & 1, vid >> 1) * 2 - 1;
    float2 px = 0.5 * (a + b) + ax * (corner.x * (0.5 * L + r)) + pe * (corner.y * r);
    o.pos = PxToNdc(px);
    o.ab = float4(a, b);
    o.wg = float2(w, s.glow);
    o.info = float4(tA, tB, fl, grow);
    return o;
}

struct BoltLight { float3 core; float3 glow; };

BoltLight Shade(VOut i, float2 p) {
    BoltLight o = (BoltLight)0;
    float2 a = i.ab.xy, b = i.ab.zw;
    float2 ab = b - a;
    float t = saturate(dot(p - a, ab) / max(dot(ab, ab), 1e-4));
    float d = length(p - (a + ab * t));
    float w = max(i.wg.x, 0.25);
    uint fl = (uint)i.info.z;
    float age = gBoltAge;
    float core = exp(-(d * d) / (w * w) * 1.6);
    float glow = exp(-d / (w * 2.5)) * 0.22 + exp(-d / (w * 10)) * 0.05;
    float strokes = saturate(gFlash * 1.6) * saturate(1.2 - age);     // return stroke and restrikes (main channel)
    float since = max(age - kLead, 0);
    float3 hotC = float3(0.84, 0.90, 1.0), leadC = float3(0.62, 0.62, 1.0), ionC = float3(0.55, 0.36, 0.95);

    if (fl & 4) {   // spark: white hot, cooling to orange
        float k = exp(-since * 14) * step(kLead, age);
        float3 c = lerp(float3(1.0, 0.55, 0.2), float3(1.0, 0.95, 0.85), exp(-since * 30));
        o.core = c * core * 3.0 * k;
        o.glow = c * glow * 1.5 * k;
        return o;
    }
    float bright;
    if (age < kLead) {
        // the stepped leader: dim, with each new step flashing at its tip
        float tipD = length(p - b);
        float tip = (i.info.w < 1 ? 1.0 : exp(-(age - i.info.y) / 0.006)) * exp(-tipD / (w * 4));
        bright = 0.10 + 0.9 * tip;
        o.core = leadC * core * bright * 1.6;
        o.glow = leadC * glow * bright;
    } else {
        // main channel: every stroke; forks: only the first stroke, briefly
        // (inside the cloud the whole web flickers with every stroke; far away it is dim anyway)
        bright = (fl & 2) ? max(strokes, 0.25 * saturate(1.2 - age)) * 1.6 : (fl & 1) ? strokes : strokes * 0.45 * exp(-since * 11);
        float3 tint = lerp(1, gBoltTint, 0.55 * saturate(1 - core));
        o.core = hotC * tint * core * 4.5 * bright;
        o.glow = hotC * tint * glow * bright;
        if (fl & 1) {
            // ionised afterglow: violet, breaking into beads as it cools
            float ion = exp(-max(age - 0.12, 0) * 6.0) * smoothstep(kLead, kLead + 0.06, age) * 0.35;
            float bead = lerp(1.0, 0.25 + 1.1 * smoothstep(0.35, 0.75, ValueNoise2D(p * 0.045 / gDpi + gBoltPos * 0.01)), saturate(since * 2.5));
            o.core += ionC * gBoltTint * core * 0.9 * ion * bead;
            o.glow += ionC * gBoltTint * glow * 0.7 * ion;
        }
    }
    if (fl & 2) {
        // inside the cloud: the channel itself is blurred away, the cloud around it lights up
        float wide = exp(-d / (w * 22)) * 0.30;
        o.glow = o.glow * 1.2 + hotC * wide * bright * (age < kLead ? 0.3 : 1.0);
        o.core *= 0.22;
    }
    if (fl & 8) {
        // middle distance: the cloud base hides the top of the channel, which then only glows through
        float base = gScreen.y * (0.12 + 0.3 * saturate((gBoltDist - 0.35) / 0.35));
        float vis = smoothstep(base - 40 * gDpi, base + 40 * gDpi, p.y);
        o.core *= vis;
        o.glow = o.glow * lerp(1.6, 1.0, vis) + hotC * exp(-d / (w * 18)) * 0.08 * bright * (1 - vis);
    }
    float k = gPaperWhite * i.wg.y;
    k *= 1 - saturate(FxA(p)) * 0.9;                     // the bolt is far away: the words stand in front of it
    k *= lerp(0.15, 1.0, FocusClearMask(p));
    o.core *= k; o.glow *= k;
    return o;
}

// The glow adds up; the cores are drawn with max blending, so joints and overlapping forks never stack into hot dots.
float4 PS_BoltGlow(VOut i) : SV_Target { return float4(Shade(i, i.pos.xy).glow, 0); }
float4 PS_BoltCore(VOut i) : SV_Target { return float4(Shade(i, i.pos.xy).core, 0); }
float4 PS_Bolt(VOut i) : SV_Target { BoltLight l = Shade(i, i.pos.xy); return float4(l.core + l.glow, 0); }

// The same bolt drawn into the quarter-resolution texture that water reflects.
float4 PS_BoltTex(VOut i) : SV_Target {
    float2 p = i.pos.xy * (gScreen / max(floor(gScreen / 4), 1.0));
    float w0 = max(i.wg.x, 0.25);
    i.wg.x = max(w0, 4.5);
    BoltLight l = Shade(i, p);
    return float4((l.core + l.glow) * (w0 / i.wg.x), 0);
}
