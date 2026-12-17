#include "common.hlsli"
#include "lyricfx.hlsli"
#include "ice.hlsli"
#include "sky.hlsli"

// The glass between you and the desktop. Each pixel is traced through the pane and the water on it.
Texture2D<float4> gDesk : register(t0);    // desktop behind the overlay, linear scRGB, mipmapped
Texture2D<float4> gField : register(t1);   // F, dF/dx, dF/dy, F * local radius
Texture2D<float4> gFogState : register(t2);// outer clear, wet film, ridge, inner clear (half resolution)
Texture2D<float4> gLyrics : register(t3);  // lyrics layer (premultiplied)
Texture2D<float4> gBloom : register(t4);   // blurred lyrics, quarter resolution
Texture2D<float4> gShaft : register(t5);   // light shafts of the words, quarter resolution (lyricfx.hlsl)
Texture2D<float4> gFrostA : register(t13); // baked frost (PS_FrostBake, half res): fern, haze, refraction offset
Texture2D<float4> gFrostB : register(t14); // baked frost: crystal facet
Texture2D<float4> gBoltTex : register(t6); // this frame's lightning bolt, quarter resolution, so water can reflect it
SamplerState gLinear : register(s0);
SamplerState gPoint : register(s1);

// Snowball splats stuck to the glass pane (mirrors SplatCB in src/weather.h)
cbuffer Splat : register(b7) {
    uint gSplatCount; float3 gSplatPad;
    float4 gSplatPos[8];   // x, y, radius (px), age (s)
    float4 gSplatMeta[8];  // seed, life (s), aspect, angle
};

struct VOut { float4 pos : SV_Position; float2 uv : TEXCOORD0; };

// screen direction pointing away from the room light (which sits above and to the left)
static const float2 kLightAway = float2(0.545, 0.838);

float VN(float2 p) { return ValueNoise2D(p); }

float2 Fisheye(float3 d) {
    float s = length(d.xy);
    return d.xy * (s > 1e-6 ? atan2(s, d.z) / s : 1 / max(d.z, 1e-3));
}

// Edge-aware upsample of a half-resolution clear mask so fresh trail edges stay crisp.
float4 FogStateAt(float2 uv) {
    float4 c = gFogState.SampleLevel(gLinear, uv, 0);
    float2 sz;
    gFogState.GetDimensions(sz.x, sz.y);
    int2 i0 = int2(floor(uv * sz - 0.5));
    int2 mx = int2(sz) - 1;
    float4 a00 = gFogState.Load(int3(clamp(i0, 0, mx), 0));
    float4 a10 = gFogState.Load(int3(clamp(i0 + int2(1, 0), 0, mx), 0));
    float4 a01 = gFogState.Load(int3(clamp(i0 + int2(0, 1), 0, mx), 0));
    float4 a11 = gFogState.Load(int3(clamp(i0 + int2(1, 1), 0, mx), 0));
    float4 mn = min(min(a00, a10), min(a01, a11)), mxv = max(max(a00, a10), max(a01, a11));
    float4 tt = (c - mn) / max(mxv - mn, 1e-4);
    float4 sharp = mn + (mxv - mn) * smoothstep(0.3, 0.7, tt);
    return float4(mxv.r - mn.r > 0.05 ? sharp.r : c.r, c.g, c.b, mxv.a - mn.a > 0.05 ? sharp.a : c.a);
}

float3 Desk(float2 uv, float lod) { return gDesk.SampleLevel(gLinear, uv, lod).rgb; }

float2 Hash2(float2 cell) {
    int2 ic = (int2)floor(cell);
    uint h = Hash((uint)ic.x * 73856093u ^ (uint)ic.y * 19349663u);
    return float2(h & 0xffffu, h >> 16) / 65535.0;
}

// Slope of the water film on the sill: expanding rings where raindrops land, plus wind wavelets.
// p is a point on the sill in ripple cells.
float2 SillSlope(float2 p, float rain, out float crest) {
    float2 cell = floor(p), n = 0;
    crest = 0;
    [unroll] for (int y = -1; y <= 1; y++)
    [unroll] for (int x = -1; x <= 1; x++) {
        float2 c = cell + float2(x, y);
        float2 h = Hash2(c), h2 = Hash2(c + 37.0);
        if (h2.x > rain * 1.4 + 0.08) continue;                  // heavier rain, more cells alive
        float period = 0.9 + 1.3 * h2.y;
        float ph = frac(gTime / period + h.x * 7.0);
        float2 d = p - (c + 0.2 + 0.6 * h);
        float dist = length(d), radius = ph * 1.25;
        float env = exp(-abs(dist - radius) * 5.0) * (1 - ph) * (1 - ph);
        float wave = sin((dist - radius) * 15.0) * env;
        n += d / max(dist, 1e-3) * wave;
        crest += max(wave, 0);
    }
    float t = gTime * (0.5 + abs(gWind));
    n += float2(VN(p * 2.3 + float2(t, 0)) - 0.5, VN(p * 2.9 + float2(3.1, t * 0.8)) - 0.5) * (0.25 + 0.5 * abs(gWind));
    return n;
}

// Organic window frost: curved dendritic ice plumes, asymmetric feather needles, Voronoi crystal facets,
// and an irregular cold-edge rime haze that creeps in from corners and frame borders.
float FbmFrost(float2 p) {
    float v = 0, a = 0.56;
    [loop] for (int i = 0; i < 3; i++) {
        v += a * VN(p);
        p = float2(p.x * 1.68 - p.y * 1.18, p.x * 1.18 + p.y * 1.68) + float2(7.3, 13.1);
        a *= 0.48;
    }
    return v;
}

// Fast 2D Voronoi crystal facet distance & facet normal for frosted glass micro-refraction.
float3 IceFacets(float2 p) {
    float2 n = floor(p), f = frac(p);
    float d1 = 8.0, d2 = 8.0;
    float2 bestDiff = 0;
    [loop] for (int j = -1; j <= 1; j++)
    [loop] for (int i = -1; i <= 1; i++) {
        float2 g = float2(i, j);
        float2 o = Hash2(n + g);
        float2 r = g + (0.15 + 0.7 * o) - f;
        float d = dot(r, r);
        if (d < d1) { d2 = d1; d1 = d; bestDiff = r; }
        else if (d < d2) { d2 = d; }
    }
    float edge = sqrt(d2) - sqrt(d1);
    return float3(bestDiff, edge);
}

// A single curved, asymmetric dendritic frost plume growing inward from `root` along `ang`.
// Uses domain warping so stems curl organically instead of looking like straight vector clip-art.
float FrostPlume(float2 p, float2 root, float ang, float L, float gr, float seed) {
    if (gr <= 0.01) return 0;
    float2 dir = float2(cos(ang), sin(ang));
    float2 r = p - root;
    float u = dot(r, dir), v = dot(r, float2(-dir.y, dir.x));
    float Ln = L * gr;
    if (u < -8 * gDpi || u > Ln + 18 * gDpi || abs(v) > 0.48 * L) return 0;

    float along = saturate(u / max(Ln, 1.0));
    float invDpi = 1.0 / max(gDpi, 0.5);

    // Organic curved stem: smooth low-freq bend + slight cubic sweep so every plume arcs differently
    float bendDir = (frac(seed * 17.31) - 0.5) * 2.0;
    float curve = bendDir * (along * along * 0.22 * L)
                + (VN(float2(u * 0.0085 * invDpi + seed * 11.7, seed * 3.1)) - 0.5) * 24.0 * gDpi * smoothstep(0.0, 0.25, along);
    float vc = v - curve;
    float av = abs(vc);
    float side = vc >= 0 ? 1.0 : -1.0;

    // Fine organic jitter along needle edges so crystals look icy/crystalline, not smooth anti-aliased strokes
    float2 qn = p * 0.055 * invDpi;
    float grit = (VN(qn * 1.9 + seed * 5.0) - 0.5) * 1.4 + (VN(qn * 5.3 + 11.1) - 0.5) * 0.7;

    // Tapered central vein (softly fades into feathery frost near tip)
    float wSpine = (2.4 - 1.4 * along) * gDpi;
    float spine = smoothstep(wSpine + 1.3 * gDpi, 0.25 * gDpi, av + grit * 0.35 * gDpi)
                * smoothstep(-6 * gDpi, 4 * gDpi, u)
                * (1 - smoothstep(0.78, 1.0, along));

    // Asymmetric side feathers: left & right sides have different spacing, angle, and stochastic presence
    float sideSeed = seed + side * 4.37;
    float P = (11.0 + 8.0 * frac(sideSeed * 7.13)) * gDpi;
    float slant = 0.50 + 0.34 * frac(sideSeed * 3.91) + 0.16 * along;   // curves forward toward the tip
    // Gently curl side branches outward as they leave the spine
    float brWarp = (VN(float2(u * 0.015 * invDpi, av * 0.015 * invDpi + sideSeed)) - 0.5) * 8.0 * gDpi;
    float t = (u - av * slant + brWarp * 0.45) / P;
    float bid = floor(t);
    float bh = frac(sin(bid * 127.1 + sideSeed * 311.7) * 43758.5453);
    float u0 = (bid + 0.5) * P;
    float a0 = saturate(u0 / max(Ln, 1.0));

    // Stochastic feather envelope: some branches grow longer, some stay tiny tufts
    float brLen = (0.16 + 0.28 * bh) * L * pow(max(1 - a0, 0.0), 0.70) * smoothstep(0.0, 0.15, a0);
    float distAlongBr = av / max(0.72, 0.92 - 0.15 * slant);
    float inBr = smoothstep(brLen, brLen - 9.0 * gDpi, distAlongBr)
               * smoothstep(-2 * gDpi, 6 * gDpi, u0) * smoothstep(Ln + 3 * gDpi, Ln - 10 * gDpi, u0);

    float dl = abs(frac(t) - 0.5) * P * 0.84;
    float wBr = lerp(1.65, 0.70, saturate(distAlongBr / max(brLen, 1.0))) * gDpi;
    float branch = smoothstep(wBr + 1.2 * gDpi, 0.15 * gDpi, dl + grit * 0.45 * gDpi) * inBr * (0.62 + 0.38 * bh);

    // Delicate frost frost-web / secondary needles radiating off each feather
    float P2 = P * 0.38;
    float t2 = (u + av * (0.48 + 0.22 * bh) + brWarp * 0.25) / P2;
    float dl2 = abs(frac(t2) - 0.5) * P2 * 0.85;
    float fineNeedles = smoothstep(1.15 * gDpi, 0.15 * gDpi, dl2 + grit * 0.3 * gDpi)
                      * inBr * smoothstep(P * 0.48, P * 0.06, dl) * 0.62;

    // Soft feathery frost halo hugging the plume body so branches fuse into icy frost film
    float envW = (0.14 + 0.26 * pow(1 - along, 0.62) * smoothstep(0.0, 0.2, along)) * L;
    float veilN = VN(p * 0.032 * invDpi + seed * 9.1) * 0.65 + VN(p * 0.085 * invDpi + seed * 3.7) * 0.35;
    float featherVeil = smoothstep(envW, 0.0, av + brWarp) * smoothstep(Ln, Ln * 0.2, u)
                      * smoothstep(-4 * gDpi, 10 * gDpi, u)
                      * saturate(veilN * 1.55 - 0.28) * 0.52;

    float tipFade = 1 - smoothstep(0.84, 1.02, along);
    return saturate(max(max(spine * 0.92, branch * 0.88), max(fineNeedles, featherVeil))) * tipFade;
}

// Hexagonal ice grains: every grain has a nucleus and its own crystal axis, and grows a six-armed stellar dendrite
// (arms every 60 degrees, side branches leaving them at 60 degrees, as real ice does). A pixel belongs to its nearest
// nucleus only, so neighbouring grains meet at sharp boundaries instead of blending. Returns (needles, grain angle,
// sector angle, boundary closeness).
float4 HexGrains(float2 px, float grow) {
    float S = 92 * gDpi;
    float2 p = px / S, n = floor(p), f = frac(p);
    float d1 = 9, d2 = 9; float2 best = 0, bestCell = 0;
    [unroll] for (int j = -1; j <= 1; j++)
    [unroll] for (int i = -1; i <= 1; i++) {
        float2 g = float2(i, j), o = Hash2(n + g + 71.0);
        float2 r = g + 0.1 + 0.8 * o - f;
        float d = dot(r, r);
        if (d < d1) { d2 = d1; d1 = d; best = r; bestCell = n + g; }
        else if (d < d2) d2 = d;
    }
    float2 h = Hash2(bestCell + 13.7);
    float grain = h.x * 1.0472;                           // axis within one sixth turn (the rest repeats)
    float2 dv = -best * S;                                // from the nucleus to this pixel, in px
    float r = length(dv);
    float th = atan2(dv.y, dv.x);
    float a = th - grain; a -= 1.0472 * round(a / 1.0472);   // fold into the nearest arm's sector
    float along = r * cos(a), perp = r * abs(sin(a));
    float R = S * (0.35 + 0.5 * h.y) * grow;              // how far this grain has grown
    float wA = (1.6 - 0.9 * saturate(along / max(R, 1))) * gDpi;
    float arm = smoothstep(wA + 1.1 * gDpi, 0.2 * gDpi, perp) * smoothstep(R, R * 0.8, along);
    // side branches at 60 degrees from the arm, shorter toward the tip, spaced by grain
    float P = (7.0 + 5.0 * h.y) * gDpi;
    float t = (along - perp * 0.57735) / P;
    float dl = abs(frac(t) - 0.5) * P * 0.866;
    float u0 = (floor(t) + 0.5) * P;
    float brLen = max(R - u0, 0) * 0.42;
    float br = smoothstep(0.95 * gDpi, 0.15 * gDpi, dl) * smoothstep(brLen, brLen * 0.7, perp * 1.1547) * step(2 * gDpi, u0)
             * (0.55 + 0.45 * frac(sin(floor(t) * 91.7 + h.x * 311.0) * 4375.5));
    float plate = smoothstep(R * 0.22, R * 0.05, r) * 0.55;   // the small hexagonal plate at the centre
    float edge = smoothstep(0.09, 0.0, sqrt(d2) - sqrt(d1));
    return float4(saturate(max(max(arm * 0.9, br * 0.7), plate)), grain, a, edge);
}

struct FrostLook { float fern; float haze; float2 off; float edgeD; float facet; };
FrostLook FrostShade(float2 px, float2 pp, float aspect) {
    FrostLook o = (FrostLook)0;
    float ex = min(pp.x, aspect - pp.x), ey = min(pp.y, 1 - pp.y);
    float corner = smoothstep(0.58, 0.0, length(float2(ex, ey)));
    float e = min(ex, ey) * lerp(1.0, 0.38, corner);
    float prog = saturate((gIceReach - 0.02) / 0.075);

    // Multi-scale domain-warped organic rime haze creeping from frame edges & deep into corners
    float2 wp = pp * 2.8 + float2(VN(pp * 2.1 + 1.3), VN(pp * 2.1 + 6.7)) * 0.55;
    float fbm = FbmFrost(wp * 2.4 + 3.1);
    float fineIce = FbmFrost(pp * 24.0 + float2(fbm * 1.4, -fbm * 1.1));
    float reachH = 0.035 + 0.125 * prog + 0.085 * corner * (0.45 + 0.55 * prog);
    float warp = (fbm - 0.5) * (0.085 + 0.045 * prog) + (fineIce - 0.5) * 0.022;
    float rawHaze = saturate(1 - (e + warp) / max(reachH, 0.01));
    o.haze = pow(rawHaze, 1.55) * (0.72 + 0.48 * fineIce);
    o.edgeD = e;

    float2 dpx = float2(min(px.x, gScreen.x - px.x), min(px.y, gScreen.y - px.y));
    float maxL = 440 * gDpi;
    float f = 0;

    // 1) Organic dendritic plumes creeping inward along all 4 frame borders (varying scales & density)
    if (min(dpx.x, dpx.y) < maxL) {
        float Cs = 210 * gDpi;
        [loop] for (int ax = 0; ax < 2; ax++) {
            float dEdge = ax == 0 ? dpx.x : dpx.y;
            if (dEdge > maxL) continue;
            float s = ax == 0 ? px.y : px.x;
            float sideId = ax == 0 ? (px.x < gScreen.x * 0.5 ? 0.0 : 1.0) : (px.y < gScreen.y * 0.5 ? 2.0 : 3.0);
            float2 q = float2(s, dEdge);
            float cs = floor(s / Cs);
            [loop] for (int k = -1; k <= 1; k++) {
                float c = cs + k;
                float2 h1 = Hash2(float2(c, 17.0 + sideId * 31.0));
                float2 h2 = Hash2(float2(c + 5.3, 3.0 + sideId * 13.0));
                float s0 = (c + 0.12 + 0.76 * h1.x) * Cs;
                float ang = 1.5708 + (h1.y - 0.5) * 1.15;
                float L = Cs * (0.75 + 1.05 * h2.x) * (ax == 1 ? 0.78 : 0.95);
                float gr = saturate(prog * 1.45 - h2.y * 0.42 + 0.06);
                f = max(f, FrostPlume(q, float2(s0, -10 * gDpi), ang, L, gr, h1.x * 13.0 + h2.y * 7.0 + sideId));
            }
        }
    }

    // 2) Cold corner frost fans (real window frost always blooms fastest out of the 4 corners)
    float cornerR = length(dpx);
    if (cornerR < maxL * 1.25) {
        float cid = (px.x > gScreen.x * 0.5 ? 1.0 : 0.0) + (px.y > gScreen.y * 0.5 ? 2.0 : 0.0);
        [loop] for (int j = 0; j < 3; j++) {
            float2 hc = Hash2(float2(cid * 7.0 + j, 53.0));
            float ang = 0.28 + 0.50 * j + (hc.x - 0.5) * 0.24;    // fans from 16 deg to 74 deg diagonally inward
            float L = (230 + 180 * hc.y) * gDpi;
            float gr = saturate(prog * 1.55 - j * 0.12 + 0.15);
            f = max(f, FrostPlume(dpx, float2(-8 * gDpi, -8 * gDpi), ang, L, gr, cid * 5.7 + j * 3.1 + hc.x));
        }
    }

    // 3) hexagonal grains in the frosted band: they grow where the rime is, first near the cold edges
    float hexW = saturate(o.haze * 1.7) * smoothstep(0.0, 0.35, prog);
    float4 hx = 0;
    if (hexW > 0.01) {
        hx = HexGrains(px, saturate(prog * 1.3) * (0.4 + 0.6 * saturate(o.haze * 1.5)));
        f = max(f, hx.x * hexW * 0.85);
        o.haze *= 1 - 0.14 * hx.w * hexW;   // a faint clear seam where two grains meet
    }

    // 4) Voronoi crystalline ice micro-facets inside the frosted region (gives real crystalline texture & refraction)
    float frostPresence = saturate(max(o.haze, f));
    if (frostPresence > 0.01) {
        float3 fc = IceFacets(px / (10.5 * gDpi) + float2(fbm, fineIce) * 1.2);
        float ridge = smoothstep(0.24, 0.02, fc.z);
        o.off = fc.xy * (0.0045 * frostPresence + 0.0035 * f);
        o.facet = saturate(ridge * 0.65 + (1 - fc.z) * 0.35);
        // anisotropic glint: each grain's facets catch the light along its own crystal axis (six-fold)
        if (hexW > 0.01) {
            float2 dir = float2(cos(hx.y), sin(hx.y));
            o.facet = saturate(o.facet * (0.7 + 0.45 * hexW * pow(saturate(cos(6 * (hx.z + hx.y))), 4)));
            o.off += dir * 0.002 * hexW * hx.x;
        }
        // Subtly break up the dendritic stems with the crystal grain so nothing looks smooth/plastic
        f = saturate(f * (0.78 + 0.42 * ridge + 0.22 * fineIce));
    }
    o.fern = f;
    return o;
}

// What the pane reflects: the dim room with a lamp up on the left. R points into the room (z < 0).
float3 RoomEnv(float3 R) {
    float up = -R.y;
    float3 wall = gPaperWhite * lerp(float3(0.008, 0.0075, 0.007), float3(0.024, 0.023, 0.021), smoothstep(-0.6, 0.8, up));
    float lamp = pow(saturate(dot(normalize(R), normalize(float3(-0.35, -0.55, -0.76)))), 12.0);
    return wall * (1 + 5 * gFlash) + gPaperWhite * float3(1.0, 0.93, 0.82) * lamp * 0.07;
}

// The frost pattern only changes as it grows (gIceReach), so it is baked here at half resolution when that moves
// and PS_Composite reads it back instead of running ~50 noise taps a pixel every frame.
struct FrostOut { float4 a : SV_Target0; float4 b : SV_Target1; };
FrostOut PS_FrostBake(VOut i) {
    float2 px = i.uv * gScreen;
    float aspect = gScreen.x / gScreen.y;
    FrostLook fl = FrostShade(px, px / gScreen.y, aspect);
    FrostOut o;
    o.a = float4(fl.fern, fl.haze, fl.off);
    o.b = float4(fl.facet, 0, 0, 0);
    return o;
}

float4 PS_Composite(VOut i) : SV_Target {
    float2 uv = i.uv;
    float aspect = gScreen.x / gScreen.y;
    bool cap = gCaptureValid > 0.5;
    float pw = gPaperWhite;
    float focusLod = gFocus * 6.0;

    // ---- windows as layers: depth (0 front window .. 1 desktop) and the lightning they shadow each other with
    uint wl = gWinCount;
    if (gWinCount > 0 && (gWinDepth > 0.001 || (gWinShadow > 0.001 && gFlash > 0.001))) wl = WinLayer(i.pos.xy);
    float wdep = LayerDepth(wl);
    float flashK = gFlash;   // lightning that reaches this pixel
    if (gWinCount > 0 && gFlash > 0.001) {
        if (gWinShadow > 0.001) {
            float2 Lw = gBoltOn > 0.1 ? gBoltPos : float2(gScreen.x * 0.5, -gScreen.y * 1.2);
            flashK *= 1 - 0.9 * gWinShadow * WindowShadow(i.pos.xy, wl, Lw);
        }
        flashK *= lerp(1, lerp(1, 0.55, wdep), gWinDepth);
    }
    focusLod *= lerp(1, lerp(0.35, 1, wdep), gWinDepth);

    // ---- static glass detail (water spots, smudges), gated when dry & clean
    float2 pp = i.pos.xy / gScreen.y;
    bool needGlassNoise = (gDirt > 0.003 || gMist > 0.003 || gInnerFog > 0.003 || gLyricsMode > 0.5);
    float ring = 0, m1 = 0.5, m2 = 0.5, low = 0.5;
    if (needGlassNoise) {
        if (gDirt > 0.003) {
            float ringN = VN(pp * 38 + 7.1);
            ring = smoothstep(0.47, 0.5, ringN) * (1 - smoothstep(0.5, 0.53, ringN)) * smoothstep(0.55, 0.8, VN(pp * 6 + 2));
        }
        m1 = VN(i.pos.xy * 0.18 / gDpi + 13.7);
        m2 = VN(i.pos.xy * 0.07 / gDpi + 3.3);
        low = VN(pp * 3.0 + 1.7);
    }

    // ---- outer mist & inner condensation state (skip 5-tap edge upsample if glass/fog/mist/frost are all off)
    bool needFog = (gMist > 0.003 || gInnerFog > 0.003 || gGlass > 0.003 || gFrost > 0.003);
    float4 fs = needFog ? FogStateAt(uv) : float4(0, 0, 0, 0);
    float clear = saturate(fs.r), wet = saturate(fs.g), ridge = saturate(fs.b), innerClear = saturate(fs.a);

    float4 lyrRaw = gLyricsMode > 0.5 ? gLyrics.SampleLevel(gPoint, uv, 0) : 0;
    // Behind-glass lyrics were already dressed by PS_Flatten; only run DressLyric here when lyrics are in front (mode 2)!
    float4 lyr = gLyricsMode > 1.5 ? DressLyric(i.pos.xy, lyrRaw) : lyrRaw;
    float letterA = gLyricsMode > 0.5 ? saturate(FxA(i.pos.xy)) : 0;
    float written = 0;
    float foggedStyleHalo = 0;
    if (gLyricsMode > 0.5 && gLyricsMode < 1.5 && gFx > 0.001) {
        float lyrHalo = gFxMask.SampleLevel(gFxLin, uv, 1.0).a * 0.8;
        written = saturate(max(letterA, lyrHalo * (1.3 + 0.8 * (m1 - 0.5))));
        innerClear = max(innerClear, written * 0.92 * (1 - gFrost));
        clear = max(clear, written * 0.7);
    }
    if (gFoggedLyrics > 0.5 && gLyricsMode > 0.5) {
        // Fogged Glass lyric style: soft breath-fogged window cloud around the words, with letters finger-traced clear through it
        float wideCloud = gFxMask.SampleLevel(gFxLin, uv, 4.2).a;
        foggedStyleHalo = saturate(wideCloud * 2.4) * (1 - saturate(letterA * 1.45));
        innerClear = max(innerClear, letterA * 0.96);
        clear = max(clear, letterA * 0.88);
    }
    float fogOut = gMist;
    float dens = 0;
    if (fogOut > 0.003) {
        float micro = (m1 - 0.5) * 0.25 + (m2 - 0.5) * 0.3;
        float cpart = clear * (1 - clear) * 4;
        float clearEff = saturate(clear + (VN(i.pos.xy * 0.12 / gDpi) - 0.5) * 0.7 * cpart);
        dens = fogOut * (1 - clearEff) * (0.7 + 0.6 * low) * (1 + micro);
        dens += fogOut * 0.12 * cpart;
        dens *= 1 - 0.6 * wet;
    }

    // ---- water field -> spherical-cap drop surface
    float4 fld = gField.SampleLevel(gPoint, uv, 0);
    float F = max(fld.r, 0);
    float2 gF = fld.gb;
    float S = max(gSupport, 1.05);
    float T13 = 1 - 1 / (S * S);
    float T = T13 * T13 * T13;
    float invEdge = S * S;
    float cbRaw = pow(max(F, 1e-8), 1.0 / 3.0);
    float cbF = max(cbRaw, T13);
    float rLoc = max(fld.a, 0) / max(F, 1e-4);                 // local drop radius in px
    float rho2 = clamp((1 - cbF) * invEdge, 0, 1);   // overlapping drops push F past 1: never below 0 (NaN in the lens)
    float th = clamp(gContact, 0.05, 1.53);
    float sTh = sin(th);
    float Rs = 1 / sTh;
    float rad = sqrt(max(Rs * Rs - rho2, 1e-6));
    float dhdF = rLoc * invEdge / (6 * cbF * cbF * rad);
    float2 slope = gF * dhdF * smoothstep(0.3 * T, 0.8 * T, F);
    float sl = length(slope);
    slope *= sl > 30 ? 30 / sl : 1;
    float w = clamp(max(length(gF), 0.5 * fwidth(F)), 1e-4, 1.2 * T);
    float cov = smoothstep(T - 0.75 * w, T + 0.75 * w, F);
    // High quality 4x SSAA strictly on drop edges only (skips dry background & drop interiors!)
    if (gQuality > 0.5 && F > 0.001 && abs(F - T) < 2.2 * w) {
        static const float2 kSub[4] = {float2(-0.125, -0.375), float2(0.375, -0.125), float2(0.125, 0.375), float2(-0.375, 0.125)};
        float c4 = 0;
        [unroll] for (int k = 0; k < 4; k++) {
            float Fk = gField.SampleLevel(gLinear, uv + kSub[k] / gScreen, 0).r;
            c4 += smoothstep(T - 0.3 * w, T + 0.3 * w, Fk);
        }
        cov = c4 * 0.25;
    }

    // depletion halo: a drop swallowed the mist around it
    if (dens > 0.001) {
        float rhoN = S * sqrt(max(1 - cbRaw, 0));
        dens *= 1 - 0.75 * (1 - smoothstep(1.0, 1.3, rhoN)) * smoothstep(2.0 * gDpi, 4.0 * gDpi, rLoc);
        dens = saturate(dens);
    }

    // thin film in fresh trails + meniscus ridge refraction
    float2 wetOff = 0;
    float streak = 0.5;
    if (wet > 0.003 || ridge > 0.003) {
        float2 fsz;
        gFogState.GetDimensions(fsz.x, fsz.y);
        float wgx = gFogState.SampleLevel(gLinear, uv + float2(1 / fsz.x, 0), 0).g;
        float wgy = gFogState.SampleLevel(gLinear, uv + float2(0, 1 / fsz.y), 0).g;
        streak = VN(float2(i.pos.x * 0.35 / gDpi, i.pos.y * 0.012 / gDpi));
        wetOff = -(float2(wgx, wgy) - fs.g) * (0.6 + 0.8 * streak) * 3.5 * gRefraction / gScreen;
        wetOff += (float2(m1, m2) - 0.5) * ridge * 2.0 * gDpi * gRefraction / gScreen;
    }
    // pressure wave through the pane on a music drop or a hard kick
    float pulseEnv = 0, pulseWave = 0;
    if (gPulse.w > 0.002 && gPulse.z >= 0 && gPulse.z < 1.4) {
        float2 pd = i.pos.xy - gPulse.xy;
        float pr = length(pd);
        float R = gPulse.z * 1700 * gDpi;
        float wd = (60 + 90 * gPulse.z) * gDpi;
        float x = (pr - R) / wd;
        pulseEnv = exp(-x * x) * pow(saturate(1 - gPulse.z / 1.4), 1.5) * gPulse.w;
        pulseWave = sin(x * 3.2) * pulseEnv;
        wetOff += pd / max(pr, 1) * pulseWave * 10 * gDpi / gScreen;
    }
    float3 bok = Desk(uv + wetOff, focusLod) * (1 + (streak - 0.5) * 0.12 * wet);

    // ---- haze in the air behind the pane: coherent domain-warped wind advection (uses CPU-integrated gHazeOff -> never jumps at wind == 0)
    float hz = 0;
    float3 hazeCol = 0;
    if (gHaze > 0.003) {
        float2 hp = pp + float2(gHazeOff, 0) - gParallax * 0.35 / gScreen.y;
        float2 warpH = float2(VN(hp * 1.4 + float2(gTime * 0.015, 0)), VN(hp * 1.4 + float2(5.1, gTime * 0.012))) - 0.5;
        float2 hw = hp + warpH * 0.35;
        float bank = VN(hw * 1.15 + float2(0, gTime * 0.004)) * 0.52 +
                     VN(hw * 2.6 + float2(5.2, gTime * 0.009)) * 0.30 +
                     VN(hw * 5.8 + float2(9.1, -gTime * 0.011)) * 0.18;
        hz = saturate(gHaze * (0.35 + 1.15 * smoothstep(0.2, 0.8, bank)) * lerp(0.8, 1.2, uv.y) * lerp(1, lerp(0.55, 1.25, wdep), gWinDepth));
        hz = 1 - exp(-1.9 * hz);
        float3 scat = Desk(uv, 6.0);
        // Forward-scattering boost near lightning bolt
        float boltScat = gBoltOn > 0.5 ? exp(-length((i.pos.xy - gBoltPos) / gScreen.y) * 2.4) * 1.6 : 0.4;
        hazeCol = lerp(scat, Lum(scat).xxx, 0.35) * 0.62 + pw * float3(0.20, 0.215, 0.235) * gLookTint * (1 - 0.5 * gDarkness) * (1 + gFlash * (2.6 + boltScat));
        bok = lerp(lerp(bok, Desk(uv, 2.5 + 2 * hz), hz * 0.85), hazeCol, hz * 0.8);
    }

    // ---- the wet sill: smooth Fresnel blend into scene (guarded by cap, no double lightning multiply)
    float sillK = 0;
    if (cap && gReflect > 0.003 && gGroundY > 1) {
        float Hs = gScreen.y * 0.095;
        float yFar = gGroundY - Hs;
        float t = (gGroundY - i.pos.y) / Hs;
        if (t > 0 && t < 1) {
            float depth = 0.35 + 2.4 * t / (1.08 - t);
            float2 sp = float2((i.pos.x - gScreen.x * 0.5) * (0.6 + 0.4 * depth) / (46 * gDpi), depth * 3.2);
            float crest;
            float2 sslope = SillSlope(sp, gRain, crest) * (1 - 0.85 * t);
            sslope *= (1 + 1.6 * gMusicSill) * lerp(1.0, 0.45, saturate(gReflectK * 0.5));   // a stronger mirror is a calmer one
            crest *= (1 + 1.6 * gMusicSill) * (1 - t);
            float ripK = 0.35 * lerp(1.0, 0.55, saturate(gReflectK * 0.5));
            float3 Ns = normalize(float3(sslope.x * ripK, 1, sslope.y * ripK));
            float3 Ve = normalize(float3(0, -lerp(0.55, 0.12, t), 1));
            float3 Rr = reflect(Ve, Ns);
            float cosV = saturate(dot(-Ve, Ns));
            float fres = 0.02 + 0.98 * pow(1 - cosV, 5);
            float rise = (i.pos.y - yFar) * lerp(3.4, 1.6, t);
            float2 hit = float2(i.pos.x + Rr.x / max(Rr.z, 0.2) * (60 + rise) * 1.2, yFar - rise * (1 + (Rr.y - (-Ve.y)) * 2.2));
            float2 huv = saturate(hit / gScreen);
            float rk = saturate(gReflectK * 0.5);   // stronger reflection = a sharper mirror
            float rough = (0.6 + 1.4 * (1 - t) + 1.8 * saturate(length(sslope))) * lerp(1.0, 0.4, rk);   // a crisp mirror
            float3 mirror = Desk(huv, rough) * float3(0.93, 0.96, 1.0) * (1 + gFlash * 1.4);
            mirror += gBoltTex.SampleLevel(gLinear, huv, 0).rgb * 2.5;
            if (gLyricsMode > 1.5) {
                mirror += gFxMask.SampleLevel(gFxLin, huv, max(rough - 2.0, 0.0)).rgb * 1.3 * gFx;
                mirror += gLyrics.SampleLevel(gLinear, huv, 0).rgb * 0.9 * min(gReflectK, 2.0);   // the lyrics in front mirror too
            }
            // bright glow and lightning streak straight down the wet surface, like city lights on asphalt
            float3 streak = 0;
            float spread = (6 + 0.05 * rise) * gDpi / gScreen.y;
            [unroll] for (int ks = 1; ks <= 6; ks++) {
                float3 sc = Desk(float2(huv.x, saturate(huv.y - ks * spread)), 2.0 + ks * 0.5);
                streak += max(sc - pw * 0.55, 0) * (1 - ks / 7.0);
            }
            streak += gBoltTex.SampleLevel(gLinear, float2(huv.x, saturate(huv.y - 3 * spread)), 1).rgb * 1.5;
            mirror += streak * 0.32 * gReflectK * (0.6 + 0.8 * t) * (1 + gFlash);
            float3 wetStone = bok * lerp(0.35, 0.8, t * t);   // dark wet water, no grey haze wash
            float3 sky = pw * float3(0.10, 0.11, 0.13) * lerp(gLookTint, gBoltTint, saturate(gFlash)) * (1 + gFlash * 5);
            float3 sill = lerp(wetStone, mirror * (1.2 + 0.25 * (gReflectK - 1)), saturate(fres * 2.6 + 0.5 + 0.2 * (gReflectK - 1))) + sky * crest * 0.35 * gFlash;   // the grey crest sheen only in lightning
            sillK = saturate(gReflect * min(gReflectK, 2.2) * smoothstep(0.0, 0.06, t) * smoothstep(1.0, 0.58, t) * 1.12);
            bok = lerp(bok, sill, sillK);

        }
    }

    // light through the mist (only sample core/wide when mist or dirt is active)
    float3 fogScat = 0;
    float3 veil = pw * float3(0.05, 0.055, 0.065) * gLookTint * (0.6 + 0.8 * (1 - uv.y)) * (1 + gFlash * 4);
    float3 col = bok;
    if (dens > 0.001 || (gDirt > 0.003 && ring > 0.001) || ridge > 0.003) {
        float3 core = Desk(uv, 3.5), wide = Desk(uv, 6.5);
        fogScat = lerp(core, wide, 0.45) * float3(0.97, 0.99, 1.02);
        if (dens > 0.001) {
            float tau = exp(-1.4 * dens);
            col = bok * tau + fogScat * (1 - tau) * (0.6 + gFogGlow) + veil * dens;
            col = lerp(col, Lum(col).xxx, 0.12 * dens);
        }
        if (ridge > 0.003) col += (veil * 0.6 + fogScat * 0.15) * ridge * (1 - clear) * fogOut;
        if (gDirt > 0.003 && ring > 0.001) col += (core * 0.35 + pw * 0.04) * gDirt * ring;
    }

    // ---- drops: trace the view ray through the water (analytical derivatives -> zero non-uniform quad-lane artifacts!)
    if (cov > 0) {
        float3 V = normalize(float3((uv - 0.5) * float2(aspect, 1) * 0.6, 1));
        float3 N = normalize(float3(-slope, 1));
        float eta = clamp(gIor, 1.01, 2.0);
        float3 Vw = refract(V, float3(0, 0, -1), 1 / eta);
        float cosI = saturate(dot(Vw, N));
        float kk = 1 - eta * eta * (1 - cosI * cosI);
        float cosO = sqrt(max(kk, 0));
        float3 Td = normalize(eta * Vw - (eta * cosI - cosO) * N);
        float rPx = rLoc;
        float tirW = clamp(0.18 / max(rPx, 1.0), 0.012, 0.14);
        float tir = 1 - smoothstep(-tirW, tirW, kk);

        float2 dev = (Fisheye(Td) - Fisheye(V)) * (gLensK * gRefraction);
        float lookY = uv.y + dev.y;
        float dm = length(dev);
        dev *= dm > 1e-6 ? 0.9 * tanh(dm / 0.9) / dm : 1;
        float2 bgOff = dev * float2(1 / aspect, 1);
        float2 bgUV = uv + bgOff;
        float footMin = (eta - 1) * sTh * abs(gLensK * gRefraction) * gScreen.y / max(rPx, 0.5);
        float lodD = clamp(log2(max(footMin * (gQuality > 0.5 ? 0.5 : 1.0), 1e-4)) + gDropLod, 0, 10);

        float big = smoothstep(6 * gDpi, 24 * gDpi, rPx);
        float band = (1 - tir) * (1 - smoothstep(0.05, 0.45, cosO));
        float disp = 0.006 * gDispersion * 2 * big * (1 - band);   // halved: strong fringes read as pink/blue paint, not water
        float2 vuv = float2(bgUV.x, saturate(bgUV.y));
        float3 img;
        if (disp > 1e-4) {
            img.r = gDesk.SampleLevel(gLinear, float2(uv.x + bgOff.x * (1 - disp), saturate(uv.y + bgOff.y * (1 - disp))), lodD).r;
            img.g = gDesk.SampleLevel(gLinear, vuv, lodD).g;
            img.b = gDesk.SampleLevel(gLinear, float2(uv.x + bgOff.x * (1 + disp), saturate(uv.y + bgOff.y * (1 + disp))), lodD).b;
        } else {
            img = gDesk.SampleLevel(gLinear, vuv, lodD).rgb;
        }
        float upW = smoothstep(0.0, -0.15, lookY), dnW = smoothstep(1.0, 1.15, lookY);
        float3 above = 0, below = 0;
        if (upW > 0.001 || band > 0.001) above = Desk(float2(bgUV.x, 0.01), 5.5) * 1.15 + pw * float3(0.03, 0.035, 0.05) * (1 + gFlash * 6);
        if (dnW > 0.001 || band > 0.001) below = Desk(float2(bgUV.x, 0.99), 5.5) * 0.8;
        float fineW = 0.7 * smoothstep(3 * gDpi, 9 * gDpi, rPx) * (1 - max(upW, dnW));
        if (fineW > 0.001) {
            float3 fine = Desk(vuv, max(lodD - 2.5, 0));
            img += max(fine - max(img, 0.35 * pw), 0) * fineW;
        }
        // a big drop is a lens: the desktop seen through its middle is small and upside down
        float lensBig = smoothstep(5 * gDpi, 14 * gDpi, rPx) * (1 - tir) * saturate(gRefraction * 1.5);
        if (lensBig > 0.001 && cap) {
            float rhoN = sqrt(rho2);
            float2 outward = -slope / max(length(slope), 1e-4);
            float2 relPx = outward * rhoN * rPx;
            float Mg = lerp(2.5, 7.0, saturate(gRefraction)) * (0.75 + 0.5 * smoothstep(10 * gDpi, 30 * gDpi, rPx));
            float2 invUV = saturate(uv - relPx * (1 + Mg) / gScreen);
            float3 invImg = gDesk.SampleLevel(gLinear, invUV, lodD + 1.2).rgb;
            img = lerp(img, invImg, lensBig * 0.85 * (1 - smoothstep(0.5, 0.82, rhoN)));
            if (gLyricsMode > 1.5) {   // the words behind the glass show in the lens too: small, upside down, glowing
                float3 lyrInv = gLyrics.SampleLevel(gLinear, invUV, 0.5).rgb + gFxMask.SampleLevel(gFxLin, invUV, 1).rgb * 0.8 * gFx;
                img += lyrInv * lensBig * 1.4 * (1 - smoothstep(0.55, 0.85, rhoN));
            }
        }
        if (gLyricsMode > 1.5 && cap) {   // every drop bends the lyrics it sits on, not only the desktop
            float3 lyrR = gLyrics.SampleLevel(gLinear, saturate(bgUV), lodD * 0.5).rgb;
            img += lyrR * 0.9 * smoothstep(2 * gDpi, 6 * gDpi, rPx);
        }
        if (upW > 0.001) img = lerp(img, above, upW);
        if (dnW > 0.001) img = lerp(img, below, dnW);
        if (gFlash > 0.001) img += gBoltTex.SampleLevel(gLinear, saturate(bgUV), 0).rgb * 1.3;
        if (!cap) img = pw * float3(0.08, 0.09, 0.11);
        img = lerp(img, hazeCol, hz * 0.7);
        // Beer-Lambert thickness absorption: thick drops tint subtly deeper blue-green than thin tails
        float dropThick = clamp(rLoc * (rad - cos(th) * Rs) / (12.0 * gDpi), 0.15, 2.5);
        float3 absorb = exp(-float3(0.048, 0.029, 0.018) * dropThick);

        float f0 = (eta - 1) / (eta + 1); f0 *= f0;
        float om = 1 - cosO, om2 = om * om;
        float Fx = lerp(f0 + (1 - f0) * om2 * om2 * om, 1, tir);
        float edgeGlow = gEdgeGlow;
        float3 trans = img * absorb * (1 - Fx) * (1 + 1.2 * edgeGlow * band * smoothstep(1.5 * gDpi, 4 * gDpi, rPx));
        // rays that leave near the critical angle have crossed more water and lost light to the trapped reflection
        trans *= 1 - 0.55 * saturate(gRimDark) * band * smoothstep(2 * gDpi, 6 * gDpi, rPx);
        if (band > 0.001) {
            float3 bandSrc = lerp(lerp(Desk(vuv, 4), above, upW), below, dnW);
            trans += band * (1 - 0.5 * Fx) * (edgeGlow * 0.6) * bandSrc * absorb * smoothstep(3 * gDpi, 8 * gDpi, rPx);
        }

        // internal reflection: clamp rimDark to [0, 1] so high slider values never produce negative RGBs!
        float3 Rw = reflect(Vw, N);
        float2 rxy = Rw.xy * eta;
        float rs = length(rxy);
        float trapped = max(smoothstep(0.9, 1.05, rs), smoothstep(-0.05, 0.12, Rw.z));
        float3 Rroom = float3(rxy / max(rs, 1), -sqrt(max(1 - rs * rs, 0)));
        float3 room = RoomEnv(Rroom) + pw * float3(0.004, 0.004, 0.004);
        float rimK = saturate(gRimDark);
        float3 traced = room;
        if (rimK < 0.99 && Fx > 0.01) {
            float2 rdir = Rw.xy / max(length(Rw.xy), 1e-4);
            float stepPx = max(rPx, 2.0) * 0.42;
            float2 q = i.pos.xy;
            float path = 0;
            [unroll] for (int k = 0; k < 6; k++) {
                q += rdir * stepPx;
                path += 1;
                if (gField.SampleLevel(gLinear, q / gScreen, 0).r < T) break;
            }
            float3 through = pow(absorb, 1 + path * 0.6);
            traced = Desk(saturate((q + rdir * stepPx * 1.5) / gScreen), 2.0 + 0.4 * path) * through;
            traced = lerp(traced, hazeCol, hz * 0.7);
        }
        float3 refl = lerp(traced, lerp(room * 2, room * 0.7 + fogScat * 0.03, trapped), rimK);
        // the drop surface mirrors the room, and bright screen content (lyrics, lamps) glints in big drops
        float3 screenRefl = 0;
        const float kR = gReflectK;
        if (kR > 0.01 && Fx > 0.005 && cap) {
            // the whole screen mirrors in the drop (not only its brightest parts), sharper the stronger the setting
            float2 ruv = saturate(uv + Rw.xy * 0.35 * float2(1 / aspect, 1));
            float lodR = lerp(3.0, 1.0, saturate(kR / 3)) + (1 - smoothstep(4 * gDpi, 14 * gDpi, rPx)) * 1.5;
            float3 sr = Desk(ruv, lodR);
            screenRefl = sr * 0.45 + max(sr - pw * 0.3, 0) * 1.4;
            if (gLyricsMode > 1.5) screenRefl += gLyrics.SampleLevel(gLinear, ruv, 0).rgb * 0.9;
            screenRefl *= smoothstep(2 * gDpi, 7 * gDpi, rPx);
        }
        // how much of the drop is mirror: Fresnel, pushed up by the setting (at the top, the rim is nearly all mirror)
        float mirrorW = saturate(Fx * (0.6 + 1.6 * kR) + smoothstep(0.55, 0.95, sqrt(rho2)) * 0.12 * kR);
        float3 dc = trans * (1 - 0.45 * mirrorW * saturate(kR - 1)) + Fx * refl * (1 + 0.6 * (kR - 1)) + mirrorW * screenRefl * (0.35 + 0.3 * kR);

        // the drop as a lens for the light behind and above it: a bright window line along the upper rim and,
        // opposite, a crescent of focused light low inside the drop (the brightest thing on a real wet pane)
        if (kR > 0.01 && cap) {
            float2 o2 = -slope / max(length(slope), 1e-4);          // outward from the drop centre (y down)
            float rN = sqrt(rho2);
            float sizeK = smoothstep(4 * gDpi, 12 * gDpi, rPx);
            float upRim = smoothstep(0.62, 0.9, rN) * smoothstep(1.0, 0.92, rN) * pow(saturate(-o2.y * 0.85 + 0.15 - o2.x * 0.25), 2);
            float3 skyL = Desk(saturate(uv - float2(0, 0.12)), 5) * 0.6 + pw * float3(0.10, 0.115, 0.14);
            dc += skyL * upRim * 0.8 * kR * sizeK;
            float caus = smoothstep(0.2, 0.55, rN) * smoothstep(0.93, 0.7, rN) * pow(saturate(o2.y * 0.9 + o2.x * 0.2), 3);
            float3 behind = Desk(saturate(uv - float2(0, rPx * 2.5 / gScreen.y)), 3);
            dc += (behind * 1.3 + pw * 0.05) * absorb * caus * 0.85 * kR * sizeK * max(1.0, gHdrPeak * 0.5) * (1 + 2 * gFlash);
        }

        // glint: analytical normal variance (zero non-uniform fwidth artifacts!)
        float3 L = normalize(float3(-0.35, -0.55, -0.76));
        float nVar = 0.65 / max(rPx * rPx, 0.25);
        float gRes = smoothstep(4 * gDpi, 10 * gDpi, rPx);
        float3 Lx = normalize(cross(L, float3(0, 1, 0))), Ly = cross(Lx, L);
        float cl = dot(Rroom, L);
        float2 wq = float2(dot(Rroom, Lx), dot(Rroom, Ly)) / max(cl, 1e-3);
        float ew = clamp(sqrt(nVar) * 1.6, 0.014, 0.25);
        float2 dq = abs(wq) - float2(0.17, 0.12) + 0.03;
        float box = 1 - smoothstep(-ew, ew, length(max(dq, 0)) + min(max(dq.x, dq.y), 0) - 0.03);
        float bars = max(smoothstep(0.012 + ew, 0.012 - ew * 0.5, abs(wq.x)), smoothstep(0.012 + ew, 0.012 - ew * 0.5, abs(wq.y)));
        float glint = box * (1 - 0.8 * bars * gRes) * step(0, cl) * (1 - trapped);
        glint *= lerp(0.3, 1.0, smoothstep(2.5 * gDpi, 8 * gDpi, rPx));   // a speck of a drop has a speck of a highlight, not a white dot
        dc += pw * float3(1.0, 0.97, 0.92) * gSpecular * glint * lerp(2.2, 2.4, gRes) * (1.0 + 0.4 * saturate(gReflectK - 0.5)) * max(1.0, gHdrPeak * 0.85);
        dc += pw * float3(0.6, 0.66, 0.9) * gBoltTint * gFlash * upW * 0.6;

        if (gHasLyrics > 0.5 && gFx > 0.001) {
            float3 wl = FxLight(uv);
            float wlLum = Lum(wl);
            if (wlLum > 1e-3 * pw) {
                float2 e = 10 * gDpi / gScreen;
                float2 gw = float2(Lum(FxLight(uv + float2(e.x, 0))) - wlLum,
                                   Lum(FxLight(uv + float2(0, e.y))) - wlLum);
                float2 toW = gw / max(length(gw), 1e-6);
                float2 nd = N.xy / max(length(N.xy), 1e-4);
                float tl = saturate(length(N.xy) * 1.8);
                float face = dot(nd, toW);
                float rimG = pow(saturate(face), 4) * tl * tl;
                float hot = pow(saturate(-face), 6) * smoothstep(0.2, 0.7, tl) * (1 - tir);
                dc += wl * (rimG * 1.5 + hot * 2.6) * gSparkle * smoothstep(2 * gDpi, 6 * gDpi, rPx);
            }
        }

        // depth: caustic crescent with subtle prismatic dispersion on big drops
        float2 nxy = N.xy;
        float tilt = saturate(length(nxy) * 1.6);
        float away = dot(nxy / max(length(nxy), 1e-4), kLightAway);
        float crescent = pow(saturate(away), 2.2) * smoothstep(0.25, 0.85, tilt) * (1 - tir) * smoothstep(2.5 * gDpi, 7 * gDpi, rPx);
        float3 gathered = max(Desk(float2(vuv.x, saturate(vuv.y - 0.06)), 4.5), img) * absorb;
        float crisp = pow(saturate(away), 3.5) * smoothstep(0.55, 0.92, rho2) * (1 - smoothstep(0.96, 1.0, rho2)) * (1 - tir) * smoothstep(4 * gDpi, 12 * gDpi, rPx);
        float3 prismTint = lerp(float3(1, 1, 1), lerp(float3(1.08, 0.98, 0.88), float3(0.88, 0.97, 1.12), smoothstep(0.65, 0.94, rho2)), gDispersion * big * 0.45);
        dc += gShade * crescent * (gathered * 0.75 + pw * float3(0.035, 0.034, 0.03) * (1 + 4 * gFlash));
        dc += gShade * crisp * prismTint * (gathered * 0.9 + pw * float3(0.20, 0.195, 0.18) * gLookTint) * (1 + 3 * gFlash);
        float rimLine = smoothstep(0.86, 0.985, rho2) * smoothstep(3 * gDpi, 8 * gDpi, rPx);
        dc *= 1 - 0.45 * rimLine * (0.4 + 0.6 * rimK);
        dc *= 1 - gShade * 0.22 * saturate(-away) * tilt * smoothstep(2.5 * gDpi, 7 * gDpi, rPx);

        col = lerp(col, dc, cov * lerp(0.5, 1, smoothstep(1 * gDpi, 2.2 * gDpi, rPx)) * gDropAlpha);
    }

    // ---- drop cast shadows & focused caustic spot (skip when inside an opaque drop!)
    float shadow = 0, causticSpot = 0;
    if (gShade > 0.003 && gGlass > 0.003 && cov < 0.999) {
        float2 off = kLightAway / gScreen * gDpi;
        float4 f1 = gField.SampleLevel(gLinear, uv - off * 2.5, 0);
        float4 f2 = gField.SampleLevel(gLinear, uv - off * 6.0, 0);
        float r1 = max(f1.a, 0) / max(f1.r, 1e-4), r2 = max(f2.a, 0) / max(f2.r, 1e-4);
        float s1 = smoothstep(0.35 * T, 1.1 * T, f1.r) * smoothstep(1.5 * gDpi, 4.0 * gDpi, r1);
        float s2 = smoothstep(0.35 * T, 1.3 * T, f2.r) * smoothstep(5.0 * gDpi, 12.0 * gDpi, r2);
        shadow = gShade * (0.30 * s1 + 0.22 * s2) * (1 - cov) * gDropAlpha;
        float4 f3 = gField.SampleLevel(gLinear, uv - off * 11.0, 0);
        float r3 = max(f3.a, 0) / max(f3.r, 1e-4);
        float big = smoothstep(9.0 * gDpi, 18.0 * gDpi, r3) * (1 - cov) * gDropAlpha * gShade;
        shadow = max(shadow, big * 0.22 * smoothstep(0.3 * T, 1.2 * T, f3.r));
        causticSpot = saturate(big * smoothstep(0.80, 0.97, f3.r) * 1.4);
    }

    // ---- inner condensation (gated fetch; boosted softly around words when Fogged Glass lyric style is active)
    float innerBase = max(gInnerFog, foggedStyleHalo * 0.68);
    float inner = innerBase * (1 - innerClear) * (0.75 + 0.5 * low) * (1 + (m1 - 0.5) * 0.3);
    inner = saturate(inner * (1 - 0.65 * gFrost));
    if (inner > 0.001) {
        float tauIn = exp(-1.6 * inner);
        float3 scatIn = lerp(Desk(uv, 4.5), Desk(uv, 7), 0.4);
        col = col * tauIn + scatIn * (1 - tauIn) * (0.65 + gFogGlow * 0.6) + veil * inner * 1.4;
    }
    if (gFoggedLyrics > 0.5 && gLyricsMode > 0.5 && letterA > 0.05) {
        // Subtle wet finger-traced meniscus highlight hugging the carved edges of the letters
        float edgeRim = saturate((gFxMask.SampleLevel(gFxLin, uv, 0.7).a - letterA * 0.65) * 2.2);
        col += pw * float3(0.86, 0.92, 1.0) * edgeRim * 0.22;
    }

    // ---- breath fog: a soft patch where you breathed on the glass (extra condensation the cursor can draw into)
    if (gIceBreathVis > 0.5) {
        float br = gIceTex.SampleLevel(gLinear, uv, 0).g;
        if (br > 0.004) {
            float fineN = VN(i.pos.xy * 0.9 / gDpi + 5.5);
            float bk = saturate(br * (0.85 + 0.3 * fineN) * (0.8 + 0.4 * low));
            float tauB = exp(-1.9 * bk);
            float3 scatB = lerp(Desk(uv, 4.5), Desk(uv, 7), 0.4);
            col = col * tauB + scatB * (1 - tauB) * (0.65 + gFogGlow * 0.6) + veil * bk * 1.4;
            inner = saturate(1 - (1 - inner) * (1 - bk));
        }
    }

    // ---- frost: organic dendritic ice plumes + Voronoi frost crystals over cold-edge rime haze
    float frostD = 0;
    if (gIceVis > 0.003) {
        float meltAmt = gIceTex.SampleLevel(gLinear, uv, 0).r;
        float intact = (1 - smoothstep(0.1, 0.7, meltAmt)) * (1 - smoothstep(0.25, 0.75, innerClear)) * gIceVis;
        FrostLook fl = (FrostLook)0;
        float4 fA = gFrostA.SampleLevel(gLinear, uv, 0);
        fl.fern = fA.x; fl.haze = fA.y; fl.off = fA.zw; fl.facet = gFrostB.SampleLevel(gLinear, uv, 0).r;
        float hz2 = fl.haze * intact;
        float fe = fl.fern * intact;
        if (hz2 > 0.002 || fe > 0.002) {
            // Refract the desktop slightly through the crystalline facets for authentic frozen glass depth
            float3 blurD = Desk(saturate(uv + fl.off), 3.2 + hz2 * 2.2);
            float3 hazeTint = pw * float3(0.82, 0.89, 1.0) * lerp(1, gLookTint, 0.45) * (1 + 2.0 * gFlash * gBoltTint);
            float3 hazeCol = lerp(blurD, hazeTint, 0.28 + 0.18 * fl.facet);
            if (gHasLyrics > 0.5) hazeCol += FxLight(uv) * 0.75 * gFx;
            col = lerp(col, hazeCol, saturate(hz2 * 0.82));

            uint fs2 = Hash((uint)(i.pos.x * 0.5) * 7919u ^ (uint)(i.pos.y * 0.5) * 104729u);
            float fph = ((fs2 >> 13) & 1023u) / 1023.0 * 6.2831853;
            float tw = (fs2 & 1023u) < 42u ? pow(saturate(0.5 + 0.5 * sin(gTime * (1.4 + ((fs2 >> 10) & 7u) * 0.35) + fph)), 9) : 0;
            float3 refD = Desk(saturate(uv + fl.off * 1.6), 1.4);
            float3 crystal = pw * float3(0.84, 0.92, 1.0) * (0.72 + 0.36 * fl.facet) * lerp(1, gLookTint, 0.4) * (1 + 2.4 * gFlash * gBoltTint)
                           + refD * 0.38;
            if (gHasLyrics > 0.5) crystal += FxLight(uv) * 1.15 * gFx;
            crystal += pw * float3(0.95, 0.98, 1.0) * tw * (2.5 + 1.5 * fl.facet);
            col = lerp(col, crystal, saturate(fe * 0.92));
            frostD = max(frostD, max(hz2 * 0.64, fe * 0.82));
        }
    }

    // ---- snowball splats stuck on the glass pane (melting slowly from an icy wet rim inward)
    float splatD = 0;
    if (gSplatCount > 0) {
        [loop] for (uint si = 0; si < gSplatCount && si < 8u; si++) {
            float4 sp = gSplatPos[si];
            float4 sm = gSplatMeta[si];
            float2 d = i.pos.xy - sp.xy;
            float rad = sp.z;
            if (abs(d.x) > rad * 2.4 || abs(d.y) > rad * 2.4) continue;
            float life = saturate(sp.w / max(sm.y, 1.0));
            float melt = smoothstep(0.15, 1.0, life);
            d.x /= max(sm.z, 0.5);   // each splat is a little wider or taller (SplatCB aspect)
            // Slight downward sag as it melts
            d.y -= life * life * rad * 0.22;
            float dist = length(d) / max(rad, 1.0);
            float ang = atan2(d.y, d.x) + sm.w;
            float lobes = 1.0 + 0.24 * sin(ang * 5.0 + sm.x) + 0.16 * cos(ang * 9.0 - sm.x * 2.3)
                        + 0.12 * sin(ang * 14.0 + sm.x * 4.1);
            float grain = VN(d / (5.0 * gDpi) + sm.x * 3.7) * 0.25 + VN(d / (14.0 * gDpi) + sm.x) * 0.2;
            float effR = dist / max(lobes + grain - 0.15, 0.35);
            // Core shrinks as it melts; icy wet halo remains a bit wider
            float coreEdge = lerp(1.05, 0.15, melt);
            float snowCore = smoothstep(coreEdge + 0.18, coreEdge - 0.18, effR) * (1 - smoothstep(0.78, 1.0, life));
            // Radiating splatter chunks around the main impact
            float rayN = VN(float2(ang * 4.5 + sm.x, dist * 2.5));
            float flecks = smoothstep(0.72, 0.90, rayN) * smoothstep(1.95, 0.75, dist) * smoothstep(0.55, 0.9, dist) * (1 - melt * 0.85);
            float wetRim = smoothstep(1.22, 0.72, effR) * (1 - snowCore * 0.7) * (1 - smoothstep(0.85, 1.0, life)) * 0.45;
            float covS = saturate(max(snowCore, flecks * 0.85));
            if (covS > 0.005 || wetRim > 0.005) {
                float2 n2 = d / max(length(d), 1.0);
                float lit = dot(n2, float2(-0.545, -0.838));
                float lump = VN(d / (7.5 * gDpi) + sm.x * 7.1) - 0.5;
                float3 snowCol = pw * lerp(float3(0.74, 0.83, 0.96), float3(0.98, 0.99, 1.0), saturate(0.55 + 0.4 * lit + lump * 0.45))
                               * lerp(1.0, 0.82, melt) * (1 - gDarkness * 0.35) * lerp(1, gLookTint, 0.5) * (1 + 2.2 * gFlash * gBoltTint);
                float3 refrD = Desk(saturate(uv + n2 * 0.008 * (1 - melt * 0.5)), 2.2);
                snowCol = lerp(snowCol, refrD * 0.85 + snowCol * 0.45, 0.2 + 0.45 * melt);
                col = lerp(col, refrD * 1.06 + pw * float3(0.06, 0.07, 0.09), wetRim * 0.55);
                col = lerp(col, snowCol, covS * (0.92 - 0.35 * melt));
                splatD = max(splatD, saturate(max(covS * 0.92, wetRim * 0.55)));
            }
        }
    }

    // ---- letters behind glass stay sharp wherever no drop is in front of them (gated on keep > 0.001)
    float keep = (gLyricsMode > 0.5 && gLyricsMode < 1.5) ? letterA * (1 - saturate(cov * gDropAlpha * 2)) : 0;
    if (keep > 0.001) col = lerp(col, Desk(uv, 0), keep);

    // ---- windows get wet: damp top bezel specular sheen + subtle rain rivulets on visible window frames
    float wetWinA = 0;
    if (gRain > 0.08 && gRoofs > 0.5 && gWinCount > 0) {
        float2 px = i.pos.xy;
        [loop] for (uint wi = 0; wi < gWinCount; wi++) {
            float4 r = gWin[wi];
            // Skip if outside this window's slightly expanded bezel band
            if (px.x < r.x - 4 * gDpi || px.x > r.z + 4 * gDpi || px.y < r.y - 3 * gDpi || px.y > r.w + 4 * gDpi) continue;
            // Ensure no window in front occludes this pixel
            bool hidden = false;
            for (uint front = 0; front < wi; front++) {
                float4 fr = gWin[front];
                if (px.x >= fr.x && px.x <= fr.z && px.y >= fr.y && px.y <= fr.w) { hidden = true; break; }
            }
            if (hidden) continue;
            float rainK = saturate((gRain - 0.08) * 1.45) * gOpacity;
            // 1) Wet glistening top edge + dark damp underside strip
            float dyTop = px.y - r.y;
            if (px.x >= r.x && px.x <= r.z && abs(dyTop) < 3.5 * gDpi) {
                float bead = 0.55 + 0.45 * VN(float2(px.x / (18 * gDpi) + wi * 7.3, gTime * 0.35));
                float sheen = exp(-pow(dyTop / (1.35 * gDpi), 2.0)) * bead * rainK;
                float3 specC = pw * float3(0.82, 0.90, 1.0) * (0.28 + 0.85 * gFlash * gBoltTint) * lerp(1, gLookTint, 0.5)
                             + Desk(uv, 2.0) * 0.45;
                col = lerp(col, specC, saturate(sheen * 0.65));
                wetWinA = max(wetWinA, sheen * 0.48);
            }
            // 2) Occasional thin water trickles running down the top portion of window side/top edges
            float dxSide = min(abs(px.x - r.x), abs(px.x - r.z));
            if (dxSide < 2.2 * gDpi && dyTop >= 0 && dyTop < min(r.w - r.y, 140 * gDpi)) {
                float sid = abs(px.x - r.x) < abs(px.x - r.z) ? 1.0 : 2.0;
                float flow = VN(float2(wi * 11.3 + sid * 5.7, (dyTop / (26 * gDpi)) - gTime * (0.8 + 0.5 * gRain)));
                float riv = smoothstep(0.68, 0.92, flow) * exp(-dxSide / (1.0 * gDpi)) * smoothstep(140 * gDpi, 10 * gDpi, dyTop) * rainK;
                if (riv > 0.01) {
                    float3 rCol = pw * float3(0.86, 0.93, 1.0) * (0.35 + 1.1 * gFlash * gBoltTint) + Desk(uv, 1.5) * 0.5;
                    col = lerp(col, rCol, saturate(riv * 0.72));
                    wetWinA = max(wetWinA, riv * 0.55);
                }
            }
            // inside this window: the ones behind are hidden. In its outer margin a lower window's bezel still shows.
            if (px.x >= r.x && px.x <= r.z && px.y >= r.y && px.y <= r.w) break;
        }
    }

    // ---- glass coverage & soft focused-window clearing (leaves lyrics intact!)
    float a = saturate(max(max(cov * gDropAlpha, dens * 1.8), max(inner * 1.6, wet * 0.45 * gRefraction)));   // a wet trail is a faint lens, not a painted stripe
    a = max(a, saturate(hz * 1.6));
    a = max(a, saturate(pulseEnv * 2.2));
    if (pulseEnv > 0.001) col += pw * float3(0.05, 0.055, 0.065) * max(pulseWave, 0) * (1 + 2 * gFlash);
    a = max(a, sillK);
    a = max(a, frostD);
    a = max(a, splatD);
    a = max(a, wetWinA);
    a = max(a, causticSpot);
    a = max(a, saturate(ring * gDirt * (0.22 + dens * 3.5)));   // water spots visible even without mist!
    if (!cap) a *= 0.6;
    // Out-of-focus background: keep below uncomposite's maxA when showInCapture is on so desktop capture never freezes!
    if (gFocus > 0.01 && cap) a = max(a, gShowInCap > 0.5 ? 0.78 : 1.0);

    float fcm = lerp(0.12, 1.0, FocusClearMask(i.pos.xy));
    a *= fcm;
    if (gLyricsMode > 0.5 && gLyricsMode < 1.5) a = max(a, lyr.a);   // keep lyrics visible even over the focused window

    // ---- overcast light: dim and vignette, lifted by lightning (also cleared smoothly over focused window)
    float2 vc = (uv - 0.5) * float2(1.25, 1.0);
    float vig = smoothstep(0.3, 1.0, length(vc)) * gVignette;
    float dim = saturate(gDarkness + vig * 0.9) * (1 - saturate(flashK * 1.3)) * fcm;
    dim = 1 - (1 - dim) * (1 - shadow * fcm);
    dim *= 1 - max(keep, frostD * 0.85);
    col *= 1 - dim;
    if (causticSpot > 0.001) col += (Desk(uv, 1.5) * 0.5 + pw * float3(0.10, 0.097, 0.09) * gLookTint) * causticSpot;
    float4 o = float4(col * a, a + dim * (1 - a));
    // subtle RGB + alpha dithering hides 8-bit vignette/fog banding
    uint dn = Hash((uint)i.pos.x * 1973u ^ (uint)i.pos.y * 9277u ^ gFrame * 26699u);
    float dVal = ((dn & 0xffffu) / 65535.0 - 0.5) / 255.0;
    o.a = saturate(o.a + dVal * step(0.004, o.a) * step(o.a, 0.996));
    // the dither breaks 8-bit banding; HDR outputs are 10-bit or float, so a quarter of it, and never on a pixel that is
    // black (an OLED's true 0 nits stays 0)
    float lit0 = step(1e-5, max(o.r, max(o.g, o.b)));
    o.rgb = max(0, o.rgb + dVal * pw * (gHdrOn > 0.5 ? 0.125 : 0.5) * step(0.004, o.a) * lit0);

    // ---- legibility scrim
    float scrimK = 0;
    if (gLyricsMode > 0.5 && gScrim > 0.001) {
        float nearW = smoothstep(0.05, 0.9, gShaft.SampleLevel(gLinear, uv, 0).a);
        if (nearW > 0.001) {
            float lumHere = Lum(Desk(uv, 5.5)) / max(pw, 1e-3);
            float k = gScrim * nearW * smoothstep(0.4, 0.95, lumHere) * 0.55;
            if (gLyricsMode < 1.5) k *= 1 - letterA;
            k = min(k, 0.3);
            scrimK = k;
            o.rgb *= 1 - k;
            o.a = 1 - (1 - o.a) * (1 - k);
        }
    }

    // ---- lyrics in front of the weather, and their glow
    if (gLyricsMode > 1.5) o = lyr + o * (1 - lyr.a);
    if (gLyricsMode > 0.5) {
        float bloomW = (0.3 * hz * hz + gFlash * 0.8) * (1 - 0.8 * scrimK) * (1 - letterA);
        if (bloomW > 0.001) o.rgb += gBloom.SampleLevel(gLinear, uv, 0).rgb * gGlow * bloomW;
        if (gLyricsMode > 1.5 && gFlash > 0.001) o.rgb += lyr.rgb * gFlash * 0.8;
    }
    if (gHasLyrics > 0.5 && gFx > 0.001) {
        float haze = smoothstep(0.45, 0.95, hz * 1.4 + inner * 0.3);
        if (haze > 0.001) o.rgb += gShaft.SampleLevel(gLinear, uv, 0).rgb * gFx * haze * 0.25 * (1 - letterA) * (1 - 0.7 * scrimK);
        if (gLyricsMode > 1.5 && gGhost > 0.001) {
            float2 c = uv - 0.5;
            float3 g1 = gFxMask.SampleLevel(gFxLin, 0.5 + c * 1.035, 1.0).rgb;
            float3 g2 = gFxMask.SampleLevel(gFxLin, 0.5 + c * 1.05 + float2(0, 0.004), 1.5).rgb;
            float fres = 0.04 + 0.2 * pow(saturate(length(c * float2(aspect, 1)) * 0.9), 3);
            o.rgb += (g1 + g2 * 0.8) * fres * gGhost * (1 - saturate(lyr.a));
        }
    }

    // ---- lightning: volumetric cloud-top sheet glow + room illumination + lyric shadows
    // caustics: every drop on the glass is a little lens. Light from the sun (or a flash) passes it at an angle and is
    // focused into a bright spot on whatever is behind, a little way off toward the light's far side; the spots crawl
    // along as the drops run. Where the field curves down hardest (a drop's crown) the focus is tightest.
    {
        float lightK = saturate(gSun) * saturate(1 - gDarkness * 1.2) + saturate(gFlash) * 1.6;
        if (lightK > 0.01 && gGlass > 0.01 && cap) {
            float2 toL = gSun > 0.01 ? normalize(gSunPx - i.pos.xy) : float2(0, -1);
            float layerDepth = 14 * gDpi * (1 + 1.5 * gWinDepth * saturate(WinLayer(i.pos.xy) / 3.0));
            float3 cc = 0;
            [unroll] for (int ch = 0; ch < 3; ch++) {
                // a slightly different reach for red, green and blue: thin coloured fringes at the edges of each spot
                float2 q = uv + toL * layerDepth * (1 + (ch - 1) * 0.08) / gScreen;
                float2 e = 3.0 * gDpi / gScreen;
                float c0 = gField.SampleLevel(gLinear, q, 0).r;
                float lap = gField.SampleLevel(gLinear, q + float2(e.x, 0), 0).r + gField.SampleLevel(gLinear, q - float2(e.x, 0), 0).r +
                            gField.SampleLevel(gLinear, q + float2(0, e.y), 0).r + gField.SampleLevel(gLinear, q - float2(0, e.y), 0).r - 4 * c0;
                float k = saturate(-lap * 3.5) * smoothstep(0.25, 0.7, c0);
                cc[ch] = k * k;
            }
            float3 lightCol = gSun > 0.01 ? gSunCol : float3(0.85, 0.9, 1.0) * gBoltTint;
            o.rgb += cc * lightCol * pw * lightK * gGlass * 0.9 * (1 - letterA) * max(1.0, gHdrPeak * 0.5);
        }
    }
    if (gFlash > 0.001) {
        float bx = gBoltOn > 0.1 ? gBoltPos.x / gScreen.x : 0.5;   // 0.25: the bolt is on the neighbouring screen (off this edge)
        float cloud = exp(-pow((uv.x - bx) * 1.9, 2.0)) * smoothstep(0.62, 0.0, uv.y) * (0.65 + 0.55 * VN(pp * 4.5 + float2(gHazeOff * 1.5, 0)));
        float sky = (1.15 - uv.y * 0.45) + cloud * 0.85;
        float3 lit = cap ? Desk(uv, 0) * 0.85 : 0;
        float shade = 0;
        if (gHasLyrics > 0.5 && gFx > 0.001 && letterA < 0.98) {
            float2 Lp = gBoltOn > 0.1 ? float2(gBoltPos.x, -gScreen.y * 0.5) : float2(i.pos.x + (gWind * 0.3) * gScreen.y, -gScreen.y * 3);
            float2 dir = normalize(Lp - i.pos.xy);
            float stepPx = 22 * gDpi;
            [loop] for (int k = 1; k <= 18; k++) {
                float2 q = i.pos.xy + dir * stepPx * k;
                float occ = saturate(gFxMask.SampleLevel(gFxLin, q / gScreen, k * 0.08).a * 1.8);
                shade = max(shade, occ * (1 - k / 22.0));
                if (shade > 0.96) break;
            }
            shade *= (1 - letterA) * 0.9 * gFx;
        }
        float3 flashAdd = flashK * sky * (lit * lerp(1, gBoltTint, 0.25) + pw * float3(0.72, 0.78, 1.0) * gBoltTint * (0.14 + 0.12 * cloud) * max(1.0, gHdrPeak * 0.7)) * (1 - shade) * fcm;
        o.rgb += flashAdd;
    }
    // SDR soft-knee highlight roll-off: preserves hue & prevents harsh clipping on SDR monitors while leaving full HDR headroom intact
    if (gHdrPeak <= 1.05 && o.a > 0.001) {
        float knee = pw * 0.92;
        float mx = max(o.r, max(o.g, o.b));
        if (mx > knee) {
            float over = (mx - knee) / max(pw * 0.6, 0.01);
            float comp = knee + pw * 0.22 * (over / (1.0 + over));
            o.rgb *= comp / mx;
        }
    }
    return o;
}
