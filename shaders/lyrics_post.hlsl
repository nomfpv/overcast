// Kinetic lyrics post: multi-scale bloom, soft shadow, chromatic split, defocused back layer, grain.
// Everything is premultiplied linear scRGB; paper white = gPw.
Texture2D<float4> gA : register(t0);
Texture2D<float4> gB : register(t1);
Texture2D<float4> gC : register(t2);
Texture2D<float4> gD : register(t3);
Texture2D<float4> gE : register(t4);   // the afterglow (half resolution)
SamplerState gLin : register(s0);
cbuffer Post : register(b0) {
    float2 gTexel; float gThreshold; float gKnee;
    float gGlow; float gChroma; float gFlash; float gShadow;
    float2 gShadowOff; float gPw; float gTime;
    float gWeight; float gGrain; float gScan; float _pad;
    float2 gCenter; float2 gRes;
    float gStreak; float gHeat; float gTear; float gTrail;
};
struct VOut { float4 pos : SV_Position; float2 uv : TEXCOORD0; };

// 13-tap downsample (two box rings + centre), smooth and without pulsing on moving text
float4 Down13(Texture2D<float4> t, float2 uv, float2 d) {
    float4 a = t.SampleLevel(gLin, uv + d * float2(-2, -2), 0), b = t.SampleLevel(gLin, uv + d * float2(0, -2), 0), c = t.SampleLevel(gLin, uv + d * float2(2, -2), 0);
    float4 e = t.SampleLevel(gLin, uv + d * float2(-2, 0), 0), f = t.SampleLevel(gLin, uv, 0), g = t.SampleLevel(gLin, uv + d * float2(2, 0), 0);
    float4 h = t.SampleLevel(gLin, uv + d * float2(-2, 2), 0), i = t.SampleLevel(gLin, uv + d * float2(0, 2), 0), j = t.SampleLevel(gLin, uv + d * float2(2, 2), 0);
    float4 k = t.SampleLevel(gLin, uv + d * float2(-1, -1), 0), l = t.SampleLevel(gLin, uv + d * float2(1, -1), 0);
    float4 m = t.SampleLevel(gLin, uv + d * float2(-1, 1), 0), n = t.SampleLevel(gLin, uv + d * float2(1, 1), 0);
    return f * 0.125 + (a + c + h + j) * 0.03125 + (b + e + g + i) * 0.0625 + (k + l + m + n) * 0.125;
}

float4 PS_Prefilter(VOut i) : SV_Target {
    float4 c = Down13(gA, i.uv, gTexel);
    // soft knee on the brightest channel: saturated accent colours glow as much as white does
    float m = max(c.r, max(c.g, c.b)) / max(gPw, 1e-3);
    float s = clamp(m - gThreshold + gKnee, 0, 2 * gKnee);
    s = s * s / (4 * gKnee + 1e-4);
    float k = max(s, m - gThreshold) / max(m, 1e-4);
    return float4(c.rgb * k, c.a);   // alpha keeps the plain coverage (the shadow is built from it)
}

float4 PS_Down(VOut i) : SV_Target { return Down13(gA, i.uv, gTexel); }

// 9-tap tent from the smaller level, added on top of the bigger one (alpha untouched)
float4 PS_Up(VOut i) : SV_Target {
    float2 d = gTexel;
    float3 c = gA.SampleLevel(gLin, i.uv, 0).rgb * 4;
    c += (gA.SampleLevel(gLin, i.uv + float2(d.x, 0), 0).rgb + gA.SampleLevel(gLin, i.uv - float2(d.x, 0), 0).rgb +
          gA.SampleLevel(gLin, i.uv + float2(0, d.y), 0).rgb + gA.SampleLevel(gLin, i.uv - float2(0, d.y), 0).rgb) * 2;
    c += gA.SampleLevel(gLin, i.uv + d, 0).rgb + gA.SampleLevel(gLin, i.uv - d, 0).rgb +
         gA.SampleLevel(gLin, i.uv + float2(d.x, -d.y), 0).rgb + gA.SampleLevel(gLin, i.uv + float2(-d.x, d.y), 0).rgb;
    return float4(c / 16 * gWeight, 0);
}

// afterglow: blended into the half-res trail buffer with dst = src + dst * decay (the blend factor); weight = 1 - decay
float4 PS_Trail(VOut i) : SV_Target { return float4(gA.SampleLevel(gLin, i.uv, 0).rgb * gWeight, 0); }

float Hash(float2 p) { p = frac(p * float2(443.897, 441.423)); p += dot(p, p.yx + 19.19); return frac((p.x + p.y) * p.x); }

float4 PS_Composite(VOut i) : SV_Target {
    float2 uv = i.uv;
    // heat shimmer (a build): slow vertical waves that push the picture sideways a few pixels
    if (gHeat > 0.001) {
        uv.x += gHeat * 0.0024 * sin(uv.y * 130 + gTime * 11 + sin(uv.x * 7 + gTime) * 2.0);
        uv.y += gHeat * 0.0010 * sin(uv.x * 95 - gTime * 8);
    }
    // scan tear (a drop): some horizontal bands slip sideways for a few frames
    if (gTear > 0.001) {
        float st = floor(gTime * 24);
        float b1 = floor(i.uv.y * 22), b2 = floor(i.uv.y * 90);
        float h1 = Hash(float2(b1, st)), h2 = Hash(float2(b2 + 31, st));
        uv.x += gTear * ((h1 > 0.7 ? (Hash(float2(b1 + 7, st)) - 0.5) * 0.07 : 0) + (h2 > 0.9 ? (Hash(float2(b2 + 3, st)) - 0.5) * 0.12 : 0));
    }
    // chromatic split: red and blue pulled apart along the line from the centre of the action
    float2 dir = (uv - gCenter) * float2(gRes.x / gRes.y, 1);
    float2 off = dir * gChroma * 0.010 * float2(gRes.y / gRes.x, 1) + float2(gChroma * 0.0012, 0);
    float4 core = gA.SampleLevel(gLin, uv, 0);
    if (gChroma > 0.001) {
        float4 r = gA.SampleLevel(gLin, uv + off, 0), b = gA.SampleLevel(gLin, uv - off, 0);
        core = float4(r.r, core.g, b.b, max(core.a, max(r.a, b.a) * 0.85));
    }
    // back layer: half resolution, softened further into a shallow depth of field
    float2 bt = gTexel * 2.5;
    float4 back = gB.SampleLevel(gLin, uv, 0) * 0.36 +
                  (gB.SampleLevel(gLin, uv + float2(bt.x, bt.y), 0) + gB.SampleLevel(gLin, uv + float2(-bt.x, bt.y), 0) +
                   gB.SampleLevel(gLin, uv + float2(bt.x, -bt.y), 0) + gB.SampleLevel(gLin, uv + float2(-bt.x, -bt.y), 0)) * 0.16;
    // shadow in two parts: a tight contact shadow hugging the letters (half-res coverage, nudged ~1.5 px down) and
    // a wide, centred ambient one; together they lift the words off any desktop without a doubled, offset edge
    float4 half0 = gD.SampleLevel(gLin, uv - float2(0, 1.5 / gRes.y), 0);
    float contact = saturate(half0.a * 1.25);
    float ambient = saturate(gC.SampleLevel(gLin, uv, 0).a * 2.2);
    float sh = saturate(max(contact * 0.85, ambient * 0.55)) * gShadow;
    float3 bloom = gD.SampleLevel(gLin, uv, 0).rgb * gGlow * (1 + gFlash * 2.5);
    // light streaks: the bloom of the bright parts smeared sideways (anamorphic), 7 taps a side that widen
    if (gStreak > 0.004) {
        float3 sk = 0;
        [unroll] for (int k = 0; k < 7; k++) {
            float o = 0.006 * pow(1.55, k), w = exp(-0.42 * k);
            sk += (gC.SampleLevel(gLin, uv + float2(o, 0), 0).rgb + gC.SampleLevel(gLin, uv - float2(o, 0), 0).rgb) * w;
        }
        bloom += sk * 0.22 * gStreak * gGlow;
    }
    // afterglow: what is left in the trail beyond this frame's own glow
    if (gTrail > 0.01) bloom += max(0, gE.SampleLevel(gLin, uv, 0).rgb - gD.SampleLevel(gLin, uv, 0).rgb) * gTrail * 1.1;
    // long, faint halo gradients would band once the compositor quantises them: add triangular dither of about one
    // 8-bit step, only where there is glow
    float2 px = uv * gRes;
    float tri = Hash(px + frac(gTime * 3.17) * 61.0) + Hash(px.yx + 17.3 + frac(gTime * 5.71) * 43.0) - 1.0;
    float glowAmt = saturate(max(bloom.r, max(bloom.g, bloom.b)) / (0.004 * gPw));
    bloom = max(0, bloom + tri * (gPw / 255.0) * glowAmt);
    float4 acc = float4(0, 0, 0, sh);
    acc = back + acc * (1 - back.a);
    acc = core + acc * (1 - core.a);
    acc.rgb += bloom;
    // very fine grain on the letters only, so flat fills read as light rather than paint (never coarse enough to
    // look like compression)
    float n = Hash(px + frac(gTime * 7.31) * 97.0) - 0.5;
    acc.rgb *= 1 + n * gGrain * 2 * saturate(core.a);
    // scanlines: every third pixel row a little darker, on the letters only (a phosphor screen, not a filter)
    if (gScan > 0) acc.rgb *= 1 - gScan * 0.38 * step(frac(px.y / 3.0), 0.34) * saturate(core.a);
    return acc;
}
