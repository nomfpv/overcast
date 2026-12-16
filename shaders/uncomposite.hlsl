// Takes the weather back out of a desktop capture that includes it (the overlay is visible to screen sharing).
// Windows composites our premultiplied output over the desktop: C = O.rgb + D * (1 - O.a). We keep our last
// few outputs, find which one this capture shows from the frame number we wrote into pixel (0,0), and solve
// D = (C - O.rgb) / (1 - O.a). Where our output was nearly opaque the desktop cannot be recovered: those pixels
// keep the last good value (discard).
Texture2D<float4> gRaw : register(t0);
Texture2D<float4> gRing0 : register(t1);
Texture2D<float4> gRing1 : register(t2);
Texture2D<float4> gRing2 : register(t3);
Texture2D<float4> gRing3 : register(t4);
cbuffer Un : register(b0) {
    float gScale;      // capture units -> our scRGB units (paper white for 8-bit sources)
    float gSrgb;       // 1: the capture is 8-bit sRGB
    float gMaxA;       // above this coverage the desktop is not recovered
    float gClean;      // 1: the capture cannot contain the overlay yet (just shown): take it as it is
    int4 gSlot;        // frame number (mod 8) held by each ring slot, -1 if empty
    float gStep;       // marker brightness per frame number
    float3 gPad;
};

struct VOut { float4 pos : SV_Position; float2 uv : TEXCOORD0; };

float3 SrgbToLinear(float3 c) { return c <= 0.04045 ? c / 12.92 : pow(max((c + 0.055) / 1.055, 0.0), 2.4); }
float3 Raw(int2 p) {
    float3 c = gRaw.Load(int3(p, 0)).rgb;
    return (gSrgb > 0.5 ? SrgbToLinear(c) : c) * gScale;
}

float4 PS_Uncomposite(VOut i) : SV_Target {
    int2 p = int2(i.pos.xy);
    float3 c = Raw(p);
    if (gClean > 0.5) return float4(c, 1);
    int k = (int)round(Raw(int2(0, 0)).g / max(gStep, 1e-6)) - 1;   // which of our frames Windows composited into this capture
    float4 o;
    if (k == gSlot.x) o = gRing0.Load(int3(p, 0));
    else if (k == gSlot.y) o = gRing1.Load(int3(p, 0));
    else if (k == gSlot.z) o = gRing2.Load(int3(p, 0));
    else if (k == gSlot.w) o = gRing3.Load(int3(p, 0));
    else discard;                                        // unknown frame: keep the last good desktop
    if (o.a > gMaxA) discard;
    // On 8-bit SDR captures, bright additive lightning/bloom saturates c at gScale: uncompositing would darken bright windows.
    if (gSrgb > 0.5 && any(c >= gScale * 0.992) && any(o.rgb > 0.02 * gScale)) discard;
    return float4(max((c - o.rgb) / max(1 - o.a, 1e-3), 0), 1);
}