// Kinetic lyrics post: multi-scale bloom, soft shadow, chromatic split, defocused back layer, grain.
// Everything is premultiplied linear scRGB; paper white = gPw.
Texture2D<float4> gA : register(t0);
Texture2D<float4> gB : register(t1);
Texture2D<float4> gC : register(t2);
Texture2D<float4> gD : register(t3);
Texture2D<float4> gE : register(t4);   // the afterglow (half resolution)
Texture2D<float4> gV : register(t5);   // per-letter velocity (half resolution): rg = 0.5 + v / (2 * gVmax) in layer px per exposure, premultiplied
SamplerState gLin : register(s0);
cbuffer Post : register(b0) {
    float2 gTexel; float gThreshold; float gKnee;
    float gGlow; float gChroma; float gFlash; float gShadow;
    float2 gShadowOff; float gPw; float gTime;
    float gWeight; float gGrain; float gScan; float _pad;
    float2 gCenter; float2 gRes;
    float gStreak; float gHeat; float gTear; float gTrail;
    float gDepth; float gBoltFlash; float gBoltX; float gBoltY;   // 3D letters: extrusion px, lightning, bolt position (uv)
    float gMotion; float gVmax; float2 gDepthDir;
    float4 gFlat[6];   // uv rects (left, top, right, bottom) that stay flat: the song card, labels, translation line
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
    // chromatic split: true aspect-corrected radial separation, scaled per channel so saturated letters never cast black ghosts
    float aspect = gRes.x / max(gRes.y, 1.0);
    float2 dir = (uv - gCenter) * float2(aspect, 1);
    float rDist = length(dir);
    float2 off = (dir / max(rDist, 1e-4)) * (rDist * gChroma * 0.010) * float2(1.0 / aspect, 1) + float2(gChroma * 0.0012, 0);
    float4 core = gA.SampleLevel(gLin, uv, 0);
    if (gChroma > 0.001) {
        // spectral split: five taps across the offset, each weighted by its own slice of the spectrum (red outward,
        // through yellow and green, to blue inward), so the fringe is a smooth rainbow edge instead of three clones
        static const float3 kW[5] = {float3(0.62, 0.0, 0.0), float3(0.38, 0.30, 0.0), float3(0.0, 0.40, 0.0), float3(0.0, 0.30, 0.38), float3(0.0, 0.0, 0.62)};
        float3 rgb = 0; float aa = core.a;
        [unroll] for (int c = 0; c < 5; c++) {
            float4 s5 = gA.SampleLevel(gLin, uv + off * (1 - c * 0.5), 0);
            rgb += s5.rgb * kW[c];
            float share = dot(s5.rgb, kW[c]) / max(dot(s5.rgb, 1.0) * 0.62, 1e-4);
            aa = max(aa, s5.a * saturate(share) * 0.85);
        }
        core = float4(rgb, aa);
    }
    // per-letter motion blur: a few taps along the letter's own velocity, only where it moves fast. The sub-frame draws
    // already smear a word; this closes the gaps between their copies and blurs each letter by how fast it really goes.
    if (gMotion > 0.001) {
        float4 vl = gV.SampleLevel(gLin, uv, 0);
        if (vl.a > 0.03) {
            float2 v = (vl.rg / vl.a - 0.5) * 2 * gVmax * gMotion;
            float len = length(v);
            if (len > 1.5) {
                float2 vuv = v * (min(len, 48.0) / len) * 0.5 / gRes;
                float4 sum = core;
                [unroll] for (int m = 0; m < 8; m++) sum += gA.SampleLevel(gLin, uv + vuv * ((m + 0.5) / 8 - 0.5), 0);
                core = sum / 9;
            }
        }
    }
    // 3D letters: a thin bright bevel on the lit top edge of the face, and extruded sides behind it in a darker shade of the
    // letter's own colour. The face itself keeps its colour and glow. Small text (song card, labels) stays flat.
    float4 wall = 0;
    if (gDepth > 0.5) {
        bool flat = false;
        float2 padUv = gDepth / gRes;
        [unroll] for (int fi = 0; fi < 6; fi++) {
            float4 r = gFlat[fi];
            flat = flat || (r.z > r.x && uv.x > r.x - padUv.x && uv.x < r.z + padUv.x && uv.y > r.y - padUv.y && uv.y < r.w + padUv.y);
        }
        if (!flat) {
            float2 rpx = 1.5 / gRes;
            float2 g = float2(gA.SampleLevel(gLin, uv + float2(rpx.x, 0), 0).a - gA.SampleLevel(gLin, uv - float2(rpx.x, 0), 0).a,
                              gA.SampleLevel(gLin, uv + float2(0, rpx.y), 0).a - gA.SampleLevel(gLin, uv - float2(0, rpx.y), 0).a);
            float gl = length(g);
            if (gl > 0.03 && core.a > 0.3) {
                float2 n = -g / gl;
                float2 bolt = float2(gBoltX * gRes.x, gBoltY * gRes.y) - uv * gRes;
                float hl = saturate(dot(n, float2(-0.35, -0.94))) + gBoltFlash * 1.5 * max(0, dot(n, bolt / max(length(bolt), 1.0)));
                core.rgb += (core.rgb + gPw * 0.3 * core.a) * saturate(gl * 1.6) * hl * 0.55;
            }
            if (core.a < 0.98) {
                float2 duv = gDepthDir * gDepth / gRes;
                float cov = gC.SampleLevel(gLin, uv, 0).a + gC.SampleLevel(gLin, uv - duv * 0.5, 0).a;
                if (cov > 0.002) {
                    float fPrev = 0;
                    [loop] for (int k = 1; k <= 12; k++) {
                        float f = k / 12.0;
                        float4 sp = gA.SampleLevel(gLin, uv - duv * f, 0);
                        if (sp.a > 0.4) {
                            // refine where the face edge really is between the last two steps (no stair-steps on the sides)
                            float lo = fPrev, hi = f;
                            [unroll] for (int it = 0; it < 4; it++) {
                                float mid = (lo + hi) * 0.5;
                                if (gA.SampleLevel(gLin, uv - duv * mid, 0).a > 0.4) hi = mid; else lo = mid;
                            }
                            f = hi;
                            sp = gA.SampleLevel(gLin, uv - duv * f, 0);
                            float wa = saturate((sp.a - 0.3) * 2.0);
                            float3 base = sp.rgb / sp.a;
                            float lum = dot(base, float3(0.2126, 0.7152, 0.0722));
                            base = max(0, lerp(lum.xxx, base, 1.2));              // keep the hue, a touch richer
                            wa *= lerp(0.4, 1.0, saturate(lum / (0.8 * gPw)));   // unlit outlines get a light touch
                            float shade = lerp(0.55, 0.22, f) * (1 - gBoltFlash * 0.0) + gBoltFlash * 1.6 * (1 - f) * (1 - f);
                            wall = float4(base * shade * wa, wa);
                            break;
                        }
                        fPrev = f;
                    }
                }
            }
        }
    }
    // back layer: half resolution, softened further into a shallow depth of field
    float2 bt = gTexel * 2.5;
    float4 back = gB.SampleLevel(gLin, uv, 0) * 0.36 +
                  (gB.SampleLevel(gLin, uv + float2(bt.x, bt.y), 0) + gB.SampleLevel(gLin, uv + float2(-bt.x, bt.y), 0) +
                   gB.SampleLevel(gLin, uv + float2(bt.x, -bt.y), 0) + gB.SampleLevel(gLin, uv + float2(-bt.x, -bt.y), 0)) * 0.16;
    // shadow in two parts: tight contact shadow (using gShadowOff) + wide ambient shadow
    float2 shOff = (dot(gShadowOff, gShadowOff) > 1e-8) ? gShadowOff : float2(0, 1.5 / max(gRes.y, 1.0));
    float4 half0 = gD.SampleLevel(gLin, uv - shOff, 0);
    float contact = saturate(half0.a * 1.25);
    float ambient = saturate(gC.SampleLevel(gLin, uv, 0).a * 2.2);
    float sh = saturate(max(contact * 0.85, ambient * 0.55)) * gShadow;
    float3 gDVal = gD.SampleLevel(gLin, uv, 0).rgb;
    float3 bloom = gDVal * gGlow * (1 + gFlash * 2.5);
    // light streaks: the bloom of the bright parts smeared sideways (anamorphic), 7 taps a side that widen
    if (gStreak > 0.004) {
        // twelve taps a side, spaced evenly in a growing curve and shifted per pixel by a hash, so the streak reads as one
        // smooth smear (the old wide fixed steps left a row of beads); the wide blur level keeps it soft
        float3 sk = 0;
        float jit = Hash(floor(uv * gRes)) ;
        [unroll] for (int k = 0; k < 12; k++) {
            float u = (k + jit) / 12.0;
            float o = 0.085 * u * u + 0.002, w = exp(-3.2 * u);
            sk += (gC.SampleLevel(gLin, uv + float2(o, 0), 0).rgb + gC.SampleLevel(gLin, uv - float2(o, 0), 0).rgb) * w;
        }
        bloom += sk * 0.13 * gStreak * gGlow;
    }
    // afterglow: what is left in the trail beyond this frame's own glow (reuses gDVal)
    if (gTrail > 0.01) bloom += max(0, gE.SampleLevel(gLin, uv, 0).rgb - gDVal) * gTrail * 1.1;
    // Perceptually scaled triangular dither in linear scRGB (~1 sRGB 8-bit step, without noisy dark glow halos)
    float2 px = uv * gRes;
    float pw = max(gPw, 1e-3);
    float tri = Hash(px + frac(gTime * 3.17) * 61.0) + Hash(px.yx + 17.3 + frac(gTime * 5.71) * 43.0) - 1.0;
    float bPeak = max(bloom.r, max(bloom.g, bloom.b));
    float glowAmt = saturate(bPeak / (0.004 * pw));
    float srgbStep = pw * max(1.0 / 2048.0, 2.2 * pow(saturate(bPeak / pw), 0.58) / 255.0);
    bloom = max(0, bloom + tri * srgbStep * glowAmt);
    float4 acc = back;
    acc = float4(0, 0, 0, sh) + acc * (1 - sh);
    acc = wall + acc * (1 - wall.a);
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
