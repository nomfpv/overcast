Texture2D<float4> gSrc : register(t0);
SamplerState gLin : register(s0);
cbuffer Blur : register(b1) { float2 gDir; float2 _pad; };
struct VOut { float4 pos : SV_Position; float2 uv : TEXCOORD0; };

// 4x downsample with a soft 4-tap box (each tap is bilinear over 2x2)
float4 PS_Down(VOut i) : SV_Target {
    float2 sz; gSrc.GetDimensions(sz.x, sz.y);
    float2 t = 1 / sz;
    float4 c = gSrc.SampleLevel(gLin, i.uv + t * float2(-1, -1), 0) + gSrc.SampleLevel(gLin, i.uv + t * float2(1, -1), 0) +
               gSrc.SampleLevel(gLin, i.uv + t * float2(-1, 1), 0) + gSrc.SampleLevel(gLin, i.uv + t * float2(1, 1), 0);
    return c * 0.25;
}

// 13-tap gaussian along gDir
float4 PS_Blur(VOut i) : SV_Target {
    float2 sz; gSrc.GetDimensions(sz.x, sz.y);
    float2 d = gDir / sz * 1.6;
    static const float w[7] = {0.1996, 0.1760, 0.1210, 0.0648, 0.0270, 0.0088, 0.0022};
    float4 c = gSrc.SampleLevel(gLin, i.uv, 0) * w[0];
    [unroll] for (int k = 1; k < 7; k++) c += (gSrc.SampleLevel(gLin, i.uv + d * k, 0) + gSrc.SampleLevel(gLin, i.uv - d * k, 0)) * w[k];
    return c;
}
