Texture2D<float4> gSrc : register(t0);
SamplerState gSamp : register(s0);
cbuffer Conv : register(b0) { float gScale; float gRotation; float2 _pad; };

struct VOut { float4 pos : SV_Position; float2 uv : TEXCOORD0; };

VOut VS(uint id : SV_VertexID) {
    VOut o;
    o.uv = float2((id << 1) & 2, id & 2);
    o.pos = float4(o.uv * float2(2, -2) + float2(-1, 1), 0, 1);
    return o;
}

float3 SrgbToLinear(float3 c) { return c <= 0.04045 ? c / 12.92 : pow(max((c + 0.055) / 1.055, 0.0), 2.4); }

float4 PS_SrgbToLinear(VOut i) : SV_Target {
    float4 c = gSrc.SampleLevel(gSamp, i.uv, 0);
    return float4(SrgbToLinear(c.rgb) * gScale, 1);
}

float4 PS_Copy(VOut i) : SV_Target { return gSrc.SampleLevel(gSamp, i.uv, 0); }

float3 LinearToSrgb(float3 c) { c = saturate(c); return c <= 0.0031308 ? c * 12.92 : 1.055 * pow(c, 1 / 2.4) - 0.055; }

float4 PS_ToSrgb(VOut i) : SV_Target {
    float3 c = gSrc.SampleLevel(gSamp, i.uv, 0).rgb * gScale;
    return float4(LinearToSrgb(c), 1);
}

// Desktop capture: duplication hands a rotated monitor's frame in scan-out orientation; gRotation is the
// DXGI_MODE_ROTATION minus one (0 none, 1 = 90, 2 = 180, 3 = 270). uv is in desktop orientation.
float2 CaptureUV(float2 uv) {
    if (gRotation > 2.5) return float2(1 - uv.y, uv.x);
    if (gRotation > 1.5) return 1 - uv;
    if (gRotation > 0.5) return float2(uv.y, 1 - uv.x);
    return uv;
}
float4 PS_CaptureCopy(VOut i) : SV_Target { return float4(gSrc.SampleLevel(gSamp, CaptureUV(i.uv), 0).rgb, 1); }
float4 PS_CaptureSrgb(VOut i) : SV_Target {
    float4 c = gSrc.SampleLevel(gSamp, CaptureUV(i.uv), 0);
    return float4(SrgbToLinear(c.rgb) * gScale, 1);
}
