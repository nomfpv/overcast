#include "common.hlsli"
#include "lyricfx.hlsli"

// The glass between you and the desktop. Each pixel is traced through the pane and the water on it.
Texture2D<float4> gDesk : register(t0);    // desktop behind the overlay, linear scRGB, mipmapped
Texture2D<float4> gField : register(t1);   // F, dF/dx, dF/dy, F * local radius
Texture2D<float4> gFogState : register(t2);// outer clear, wet film, ridge, inner clear (half resolution)
Texture2D<float4> gLyrics : register(t3);  // lyrics layer (premultiplied)
Texture2D<float4> gBloom : register(t4);   // blurred lyrics, quarter resolution
Texture2D<float4> gShaft : register(t5);   // light shafts of the words, quarter resolution (lyricfx.hlsl)
Texture2D<float4> gBoltTex : register(t6); // this frame's lightning bolt, quarter resolution, so water can reflect it
SamplerState gLinear : register(s0);
SamplerState gPoint : register(s1);

struct VOut { float4 pos : SV_Position; float2 uv : TEXCOORD0; };

float Lum(float3 c) { return dot(c, float3(0.2126, 0.7152, 0.0722)); }

// screen direction pointing away from the room light (which sits above and to the left)
static const float2 kLightAway = float2(0.545, 0.838);

float VN(float2 p) {
    float2 i = floor(p), f = frac(p);
    float2 u = f * f * (3 - 2 * f);
    float a = (Hash(asuint(i.x) * 73856093u ^ asuint(i.y) * 19349663u) & 0xffff) / 65535.0;
    float b = (Hash(asuint(i.x + 1) * 73856093u ^ asuint(i.y) * 19349663u) & 0xffff) / 65535.0;
    float c = (Hash(asuint(i.x) * 73856093u ^ asuint(i.y + 1) * 19349663u) & 0xffff) / 65535.0;
    float d = (Hash(asuint(i.x + 1) * 73856093u ^ asuint(i.y + 1) * 19349663u) & 0xffff) / 65535.0;
    return lerp(lerp(a, b, u.x), lerp(c, d, u.x), u.y);
}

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
    uint h = Hash(asuint(cell.x) * 73856093u ^ asuint(cell.y) * 19349663u);
    return float2(h & 0xffff, h >> 16) / 65535.0;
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

// Frost on the cold pane: it creeps in from the frame (the edges lose heat first), solid behind its front,
// with feathery crystal ridges running out ahead of it. pp is in screen heights.
// One frost fern per cell of a jittered grid: a straight spine with needles leaving it at 60 degrees
// (the hexagonal habit of ice) that shorten towards the tip. Spines lean inward, away from the frame.
float Ferns(float2 px, float2 inward, float scale) {
    float2 q = px / scale;
    float2 cell = floor(q);
    float best = 0;
    float base = atan2(inward.y, inward.x);
    [unroll] for (int y = -1; y <= 1; y++)
    [unroll] for (int x = -1; x <= 1; x++) {
        float2 cc = cell + float2(x, y);
        float2 h = Hash2(cc + scale * 0.37);
        float2 c = cc + 0.15 + 0.7 * h;
        float ang = base + (h.x - 0.5) * 2.4;
        float2 d = float2(cos(ang), sin(ang));
        float2 r = q - c;
        float u = dot(r, d), v = dot(r, float2(-d.y, d.x));
        float len = 0.8 + 0.6 * h.y;
        if (u < -0.1 || u > len) continue;
        float along = saturate(u / len);
        float w = 0.9 / scale;                                   // lines about 1 px wide at any scale
        float spine = exp(-v * v / (w * w));
        float P = 5.5 * gDpi / scale;                            // needles about 5 px apart at any scale
        float t = (u - abs(v) * 0.577) / P;                      // 60 degree needles towards the tip
        float du = (frac(t) - 0.5) * P * 0.866;
        float needle = exp(-du * du / (w * w)) * step(abs(v), 0.32 * (1 - along) + 0.02);
        float val = max(spine, needle * 0.75) * smoothstep(-0.1, 0.05, u) * (1 - 0.6 * along);
        best = max(best, val);
    }
    return best;
}

// Frost on the cold pane: it creeps in from the frame (the edges lose heat first), a dense crystalline
// rime behind its front, ferns running out ahead of it. pp is in screen heights.
// Only the fern lines carry ice; between them the glass stays clear, and only a thin rime hugs the frame.
float FrostDensity(float2 pp, float2 px, float aspect) {
    float ex = min(pp.x, aspect - pp.x), ey = min(pp.y, 1 - pp.y);
    // corners lose heat on two sides: the frost reaches further into them
    float e = min(ex, ey) * lerp(0.55, 1.0, saturate(max(ex, ey) / 0.45));
    // fast at first, then slowly over minutes, but it stays a frame: the middle of the pane never frosts
    float reach = 0.03 + 0.07 * (1 - exp(-gTime / 30)) + 0.05 * (1 - exp(-gTime / 150));
    float warp = (VN(pp * 4.0 + 3.3) - 0.5) * 0.08 + (VN(pp * 11 + 7.7) - 0.5) * 0.03;
    float front = reach - e + warp;
    if (front < -0.07) return 0;
    float2 inward = ex < ey ? float2(pp.x < aspect * 0.5 ? 1 : -1, 0) : float2(0, pp.y < 0.5 ? 1 : -1);
    float ferns = max(Ferns(px, inward, 44 * gDpi), Ferns(px + 17, inward, 17 * gDpi) * 0.75);
    float tips = smoothstep(-0.07, 0.02, front);
    float rime = smoothstep(0.03, 0.0, e - 0.004) * (0.25 + 0.35 * VN(px * 0.5));   // the frame itself
    return saturate(tips * ferns + rime);
}

float4 PS_Composite(VOut i) : SV_Target {
    float2 uv = i.uv;
    float aspect = gScreen.x / gScreen.y;
    bool cap = gCaptureValid > 0.5;
    float pw = gPaperWhite;

    // what sits behind the glass: the desktop, optionally out of focus
    float focusLod = gFocus * 6.0;
    float3 bok = Desk(uv, focusLod);

    // ---- static glass detail (water spots, smudges), only shown where there is water or mist
    float2 pp = i.pos.xy / gScreen.y;
    float ringN = VN(pp * 38 + 7.1);
    float ring = smoothstep(0.47, 0.5, ringN) * (1 - smoothstep(0.5, 0.53, ringN)) * smoothstep(0.55, 0.8, VN(pp * 6 + 2));
    float m1 = VN(i.pos.xy * 0.18 + 13.7), m2 = VN(i.pos.xy * 0.07 + 3.3);
    float low = VN(pp * 3.0 + 1.7);

    // ---- outer mist (rain spray micro-droplets), cleared by runners
    float4 fs = FogStateAt(uv);
    float clear = saturate(fs.r), wet = saturate(fs.g), ridge = saturate(fs.b), innerClear = saturate(fs.a);
    // lyrics behind the pane read as if a finger had just written them into the fog: the condensation
    // is wiped along the strokes, with a soft, uneven edge where it is already creeping back
    float4 lyrRaw = gLyrics.SampleLevel(gPoint, uv, 0);
    // the words as the weather left them (snow caps, water beads); the same function flattened them into the scene
    float4 lyr = gLyricsMode > 0.5 ? DressLyric(i.pos.xy, lyrRaw) : lyrRaw;
    // the sharp letters alone (the layer's alpha also carries its soft drop shadow, which writes nothing)
    float letterA = gLyricsMode > 0.5 ? saturate(FxA(i.pos.xy)) : 0;
    float lyrHalo = gFxMask.SampleLevel(gFxLin, uv, 1.0).a * 0.8;
    float written = 0;
    if (gLyricsMode > 0.5 && gLyricsMode < 1.5) {
        written = saturate(max(letterA, lyrHalo * (1.3 + 0.8 * (m1 - 0.5))));
        innerClear = max(innerClear, written * 0.92 * (1 - gFrost));   // frost melts slowly instead (fog state)
        clear = max(clear, written * 0.7);
    }
    float fogOut = gMist;
    float micro = (m1 - 0.5) * 0.25 + (m2 - 0.5) * 0.3;
    float cpart = clear * (1 - clear) * 4;
    float clearEff = saturate(clear + (VN(i.pos.xy * 0.12) - 0.5) * 0.7 * cpart);
    float dens = fogOut * (1 - clearEff) * (0.7 + 0.6 * low) * (1 + micro);
    dens += fogOut * 0.12 * cpart;
    dens *= 1 - 0.6 * wet;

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
    float rho2 = min((1 - cbF) * invEdge, 1);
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
    if (gQuality > 0.5) {
        // high quality: the silhouette is resolved from four rotated-grid sub-samples of the field (4x SSAA on
        // the edge only), with a narrower ramp each, so slow runners do not shimmer and curves stay round
        static const float2 kSub[4] = {float2(-0.125, -0.375), float2(0.375, -0.125), float2(0.125, 0.375), float2(-0.375, 0.125)};
        float c4 = 0;
        [unroll] for (int k = 0; k < 4; k++) {
            float Fk = gField.SampleLevel(gLinear, uv + kSub[k] / gScreen, 0).r;
            c4 += smoothstep(T - 0.3 * w, T + 0.3 * w, Fk);
        }
        cov = c4 * 0.25;
    }

    // depletion halo: a drop swallowed the mist around it
    float rhoN = S * sqrt(max(1 - cbRaw, 0));
    dens *= 1 - 0.75 * (1 - smoothstep(1.0, 1.3, rhoN)) * smoothstep(2.0, 4.0, rLoc);
    dens = saturate(dens);

    // thin film in fresh trails acts as a weak prism (shimmering run-down streaks)
    float2 fsz;
    gFogState.GetDimensions(fsz.x, fsz.y);
    float wgx = gFogState.SampleLevel(gLinear, uv + float2(1 / fsz.x, 0), 0).g;
    float wgy = gFogState.SampleLevel(gLinear, uv + float2(0, 1 / fsz.y), 0).g;
    float streak = VN(float2(i.pos.x * 0.35, i.pos.y * 0.012));
    float2 wetOff = -(float2(wgx, wgy) - fs.g) * (0.6 + 0.8 * streak) * 3.5 * gRefraction / gScreen;
    // a pressure wave through the pane on a music drop or a hard kick: a ring of refraction that runs outwards
    // from the middle and fades as it goes. The glass bends the desktop behind it like a ripple on water.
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
    bok = Desk(uv + wetOff, focusLod) * (1 + (streak - 0.5) * 0.12 * wet);

    // ---- haze in the air behind the pane: slow banks of fog that drift with the wind and pool low
    float hz = 0;
    float3 hazeCol = 0;
    if (gHaze > 0.003) {
        float2 hp = pp + float2(gTime * 0.011 * (gWind >= 0 ? 1 : -1), 0);
        float bank = VN(hp * 1.15 + float2(gTime * 0.017, gTime * 0.004)) * 0.5 +
                     VN(hp * 2.7 + float2(-gTime * 0.026, gTime * 0.009) + 5.2) * 0.32 +
                     VN(hp * 6.3 + float2(gTime * 0.041, -gTime * 0.013) + 9.1) * 0.18;
        hz = saturate(gHaze * (0.35 + 1.15 * smoothstep(0.2, 0.8, bank)) * lerp(0.8, 1.2, uv.y));
        hz = 1 - exp(-1.9 * hz);
        // fog carries the light of the scene behind it, washed out, plus the grey of the sky
        float3 scat = Desk(uv, 6.0);
        hazeCol = lerp(scat, Lum(scat).xxx, 0.35) * 0.62 + pw * float3(0.20, 0.215, 0.235) * gLookTint * (1 - 0.5 * gDarkness) * (1 + gFlash * 3.5);
        bok = lerp(lerp(bok, Desk(uv, 2.5 + 2 * hz), hz * 0.85), hazeCol, hz * 0.8);
    }

    // ---- the wet sill: the bottom of the view is a film of water, and every pixel of it traces a ray
    // that bounces off the rippled surface into the scene above (mirror direction, Fresnel weight)
    float sillK = 0;
    if (gReflect > 0.003 && gGroundY > 1) {
        float Hs = gScreen.y * 0.095;
        float yFar = gGroundY - Hs;
        float t = (gGroundY - i.pos.y) / Hs;                     // 0 at the near edge, 1 where the sill meets the scene
        if (t > 0 && t < 1) {
            // perspective: equal steps on screen are longer and longer steps on the sill towards the far edge
            float depth = 0.35 + 2.4 * t / (1.08 - t);
            float2 sp = float2((i.pos.x - gScreen.x * 0.5) * (0.6 + 0.4 * depth) / (46 * gDpi), depth * 3.2);
            float crest;
            float2 sslope = SillSlope(sp, gRain, crest) * (1 - 0.85 * t);   // ripples flatten out with distance
            sslope *= 1 + 1.6 * gMusicSill;                   // a kick shivers the water film
            crest *= 1 + 1.6 * gMusicSill;
            crest *= 1 - t;
            float3 Ns = normalize(float3(sslope.x * 0.35, 1, sslope.y * 0.35));
            // the eye looks down at the sill at a shallow angle that gets shallower with distance
            float3 Ve = normalize(float3(0, -lerp(0.55, 0.12, t), 1));
            float3 Rr = reflect(Ve, Ns);
            float cosV = saturate(dot(-Ve, Ns));
            float fres = 0.02 + 0.98 * pow(1 - cosV, 5);
            // where the bounced ray meets the scene: the mirror image about the far edge, bent by the ripples
            float rise = (i.pos.y - yFar) * lerp(3.4, 1.6, t);
            float2 hit = float2(i.pos.x + Rr.x / max(Rr.z, 0.2) * (60 + rise) * 1.2, yFar - rise * (1 + (Rr.y - (-Ve.y)) * 2.2));
            float2 huv = saturate(hit / gScreen);
            float rough = 1.2 + 2.2 * (1 - t) + 2.5 * saturate(length(sslope));
            float3 mirror = Desk(huv, rough) * float3(0.93, 0.96, 1.0);
            // the same ray also finds what is not in the desktop copy: the bolt, and the words when they float
            // in front of the glass (behind it they are already part of the scene being traced)
            mirror += gBoltTex.SampleLevel(gLinear, huv, 0).rgb * 2.5;
            if (gLyricsMode > 1.5) mirror += gFxMask.SampleLevel(gFxLin, huv, max(rough - 2.0, 0.0)).rgb * 1.3 * gFx;
            mirror = lerp(mirror, hazeCol, hz * 0.6) * (1 + gFlash * 2.5);
            float3 wetStone = bok * lerp(0.45, 1.0, t * t);         // the dark, wet surface under the film
            float3 sky = pw * float3(0.10, 0.11, 0.13) * lerp(gLookTint, gBoltTint, saturate(gFlash)) * (1 + gFlash * 6);
            float3 sill = lerp(wetStone, mirror * 1.1, saturate(fres * 2.6 + 0.38)) + sky * crest * 0.35;
            sillK = gReflect * smoothstep(0.0, 0.05, t) * smoothstep(1.0, 0.72, t);
            sillK = saturate(sillK * 1.15);
            bok = lerp(bok, sill, sillK);
        }
    }

    // light through the mist: part passes crisp, the rest scatters into a soft core and a wide glow
    float3 core = Desk(uv, 3.5), wide = Desk(uv, 6.5);
    float3 fogScat = lerp(core, wide, 0.45) * float3(0.97, 0.99, 1.02);
    float tau = exp(-1.4 * dens);
    float3 veil = pw * float3(0.05, 0.055, 0.065) * gLookTint * (0.6 + 0.8 * (1 - uv.y)) * (1 + gFlash * 4);
    float3 col = bok * tau + fogScat * (1 - tau) * (0.6 + gFogGlow) + veil * dens;
    col += (veil * 0.6 + fogScat * 0.15) * ridge * (1 - clear) * fogOut;
    col = lerp(col, Lum(col).xxx, 0.12 * dens);
    col += core * gDirt * 0.35 * ring;

    // ---- drops: trace the view ray through the water (Snell, total internal reflection, Fresnel)
    if (cov > 0) {
        float3 V = normalize(float3((uv - 0.5) * float2(aspect, 1) * 0.6, 1));
        float3 N = normalize(float3(-slope, 1));
        float eta = clamp(gIor, 1.01, 2.0);
        float3 Vw = refract(V, float3(0, 0, -1), 1 / eta);
        float cosI = saturate(dot(Vw, N));
        float kk = 1 - eta * eta * (1 - cosI * cosI);
        float cosO = sqrt(max(kk, 0));
        float3 Td = normalize(eta * Vw - (eta * cosI - cosO) * N);
        float tirW = max(fwidth(kk), 2e-3);
        float tir = 1 - smoothstep(-tirW, tirW, kk);

        float2 dev = (Fisheye(Td) - Fisheye(V)) * (gLensK * gRefraction);
        float lookY = uv.y + dev.y;
        float dm = length(dev);
        dev *= dm > 1e-6 ? 0.9 * tanh(dm / 0.9) / dm : 1;
        float2 bgOff = dev * float2(1 / aspect, 1);
        float2 bgUV = uv + bgOff;
        float2 bgPx = bgUV * gScreen;
        float2 ddx_ = ddx(bgPx), ddy_ = ddy(bgPx);
        float lod = clamp(0.5 * log2(max(max(dot(ddx_, ddx_), dot(ddy_, ddy_)), 1e-8)) + gDropLod, 0, 10);
        float rPx = rLoc;
        float footMin = (eta - 1) * sTh * abs(gLensK * gRefraction) * gScreen.y / max(rPx, 0.5);
        // high quality keeps more of the miniature image inside big drops (half the optical footprint blur)
        float lodD = clamp(max(lod, log2(max(footMin * (gQuality > 0.5 ? 0.5 : 1.0), 1e-4)) + gDropLod), 0, 10);

        float big = smoothstep(6, 24, rPx);
        float band = (1 - tir) * (1 - smoothstep(0.05, 0.45, cosO));
        float disp = 0.006 * gDispersion * 4 * big * (1 - band);
        float2 vuv = float2(bgUV.x, saturate(bgUV.y));
        float3 img;
        img.r = gDesk.SampleLevel(gLinear, float2(uv.x + bgOff.x * (1 - disp), saturate(uv.y + bgOff.y * (1 - disp))), lodD).r;
        img.g = gDesk.SampleLevel(gLinear, vuv, lodD).g;
        img.b = gDesk.SampleLevel(gLinear, float2(uv.x + bgOff.x * (1 + disp), saturate(uv.y + bgOff.y * (1 + disp))), lodD).b;
        // beyond the screen edge the drop sees the blurred continuation of the top or bottom rows
        float upW = smoothstep(0.0, -0.15, lookY), dnW = smoothstep(1.0, 1.15, lookY);
        float3 above = Desk(float2(bgUV.x, 0.01), 5.5) * 1.15 + pw * float3(0.03, 0.035, 0.05) * (1 + gFlash * 6);
        float3 below = Desk(float2(bgUV.x, 0.99), 5.5) * 0.8;
        float3 fine = Desk(vuv, max(lodD - 2.5, 0));
        img += max(fine - max(img, 0.35 * pw), 0) * (0.7 * smoothstep(3, 9, rPx) * (1 - max(upW, dnW)));
        img = lerp(lerp(img, above, upW), below, dnW);
        img += gBoltTex.SampleLevel(gLinear, saturate(bgUV), 0).rgb * 1.3;   // each drop shows the bolt, bent and flipped
        if (!cap) img = pw * float3(0.08, 0.09, 0.11);
        img = lerp(img, hazeCol, hz * 0.7);                  // the drop looks into the same fog
        float3 absorb = float3(0.955, 0.972, 0.982);

        float f0 = (eta - 1) / (eta + 1); f0 *= f0;
        float om = 1 - cosO, om2 = om * om;
        float Fx = lerp(f0 + (1 - f0) * om2 * om2 * om, 1, tir);
        float edgeGlow = gEdgeGlow;
        float3 trans = img * absorb * (1 - Fx) * (1 + 1.2 * edgeGlow * band * smoothstep(1.5, 4, rPx));
        float3 bandSrc = lerp(lerp(Desk(vuv, 4), above, upW), below, dnW);
        trans += band * (1 - 0.5 * Fx) * (edgeGlow * 0.6) * bandSrc * absorb * smoothstep(3, 8, rPx);

        // internal reflection: back out into the room (dim) or trapped in the rim (dark)
        float3 Rw = reflect(Vw, N);
        float2 rxy = Rw.xy * eta;
        float rs = length(rxy);
        float trapped = max(smoothstep(0.9, 1.05, rs), smoothstep(-0.05, 0.12, Rw.z));
        float3 room = pw * float3(0.012, 0.011, 0.010) * (1 + 5 * gFlash);
        // trace the reflected ray on through the water: march across the drop until it leaves the
        // footprint, and see what it finds there. This is what lights the far rim of a real drop.
        float2 rdir = Rw.xy / max(length(Rw.xy), 1e-4);
        float stepPx = max(rPx, 2.0) * 0.42;
        float2 q = i.pos.xy;
        float path = 0;
        [unroll] for (int k = 0; k < 6; k++) {
            q += rdir * stepPx;
            path += 1;
            if (gField.SampleLevel(gLinear, q / gScreen, 0).r < T) break;
        }
        float3 through = pow(absorb, 1 + path * 0.6);            // longer paths through water take more colour
        float3 traced = Desk(saturate((q + rdir * stepPx * 1.5) / gScreen), 2.0 + 0.4 * path) * through;
        traced = lerp(traced, hazeCol, hz * 0.7);
        float3 refl = lerp(traced, lerp(room * 2, room * 0.7 + fogScat * 0.03, trapped), gRimDark);
        float3 dc = trans + Fx * refl;

        // glint: the reflection of a soft light above and behind you, on the side of the drop away from it
        float3 Rroom = float3(rxy / max(rs, 1), -sqrt(max(1 - rs * rs, 0)));
        float3 L = normalize(float3(-0.35, -0.55, -0.76));
        float dN = length(fwidth(N));
        float nVar = max(dN * dN, 0.6 / max(rPx * rPx, 0.25));
        float gRes = smoothstep(4, 10, rPx);
        // the light is a window (a softbox), not a point: its reflection is a small rounded rectangle with a
        // cross bar, blurred by how fast the normal changes across the pixel (antialiased at any drop size)
        float3 Lx = normalize(cross(L, float3(0, 1, 0))), Ly = cross(Lx, L);
        float cl = dot(Rroom, L);
        float2 wq = float2(dot(Rroom, Lx), dot(Rroom, Ly)) / max(cl, 1e-3);
        float ew = clamp(sqrt(nVar) * 1.6, 0.012, 0.25);
        float2 dq = abs(wq) - float2(0.17, 0.12) + 0.03;
        float box = 1 - smoothstep(-ew, ew, length(max(dq, 0)) + min(max(dq.x, dq.y), 0) - 0.03);
        float bars = max(smoothstep(0.012 + ew, 0.012 - ew * 0.5, abs(wq.x)), smoothstep(0.012 + ew, 0.012 - ew * 0.5, abs(wq.y)));
        float glint = box * (1 - 0.8 * bars * gRes) * step(0, cl) * (1 - trapped);
        dc += pw * float3(1.0, 0.97, 0.92) * gSpecular * glint * lerp(2.2, 2.4, gRes);
        // lightning shows in drops as a bright sky in their lower part
        dc += pw * float3(0.6, 0.66, 0.9) * gBoltTint * gFlash * upW * 0.6;

        // the glowing words are a light source as well. Approximation, not a trace: the direction to the
        // light is the gradient of the blurred lyric light. The rim facing the words reflects them at a grazing
        // angle (Fresnel is high there) and the lens focuses their light into a hot spot on the far side.
        if (gHasLyrics > 0.5 && gFx > 0.001) {
            float3 wl = FxLight(uv);
            if (Lum(wl) > 1e-3 * pw) {
                float2 e = 10 * gDpi / gScreen;
                float2 gw = float2(Lum(FxLight(uv + float2(e.x, 0))) - Lum(FxLight(uv - float2(e.x, 0))),
                                   Lum(FxLight(uv + float2(0, e.y))) - Lum(FxLight(uv - float2(0, e.y))));
                float2 toW = gw / max(length(gw), 1e-6);
                float2 nd = N.xy / max(length(N.xy), 1e-4);
                float tl = saturate(length(N.xy) * 1.8);
                float face = dot(nd, toW);
                float rimG = pow(saturate(face), 4) * tl * tl;
                float hot = pow(saturate(-face), 6) * smoothstep(0.2, 0.7, tl) * (1 - tir);
                dc += wl * (rimG * 1.5 + hot * 2.6) * gSparkle * smoothstep(2, 6, rPx);
            }
        }

        // depth: the drop is a lens, so the light that enters on the lit side piles up as a bright
        // crescent inside the far rim, and the side facing the light is a touch darker
        float2 nxy = N.xy;
        float tilt = saturate(length(nxy) * 1.6);
        float away = dot(nxy / max(length(nxy), 1e-4), kLightAway);
        float crescent = pow(saturate(away), 2.2) * smoothstep(0.25, 0.85, tilt) * (1 - tir) * smoothstep(2.5, 7, rPx);
        float3 gathered = max(Desk(float2(vuv.x, saturate(vuv.y - 0.06)), 4.5), img) * absorb;
        // the caustic: the lens focuses the light from above into a tight bright crescent just inside the rim
        // on the side away from the light (opposite the glint), sharper on big drops
        float crisp = pow(saturate(away), 3.5) * smoothstep(0.55, 0.92, rho2) * (1 - smoothstep(0.96, 1.0, rho2)) * (1 - tir) * smoothstep(4, 12, rPx);
        dc += gShade * crescent * (gathered * 0.75 + pw * float3(0.035, 0.034, 0.03) * (1 + 4 * gFlash));
        dc += gShade * crisp * (gathered * 0.9 + pw * float3(0.20, 0.195, 0.18) * gLookTint) * (1 + 3 * gFlash);
        // a thin dark Fresnel rim right at the contact line, where the surface turns steep and reflects the dim room
        float rimLine = smoothstep(0.86, 0.985, rho2) * smoothstep(3, 8, rPx);
        dc *= 1 - 0.45 * rimLine * (0.4 + 0.6 * gRimDark);
        dc *= 1 - gShade * 0.22 * saturate(-away) * tilt * smoothstep(2.5, 7, rPx);

        col = lerp(col, dc, cov * lerp(0.5, 1, smoothstep(1, 2.2, rPx)) * gDropAlpha);
    }

    // ---- each drop throws a soft shadow onto what is behind the pane, with the light it focused inside it
    float shadow = 0, causticSpot = 0;
    if (gShade > 0.003 && gGlass > 0.003) {
        float2 off = kLightAway / gScreen * gDpi;
        float4 f1 = gField.SampleLevel(gLinear, uv - off * 2.5, 0);
        float4 f2 = gField.SampleLevel(gLinear, uv - off * 6.0, 0);
        float r1 = max(f1.a, 0) / max(f1.r, 1e-4), r2 = max(f2.a, 0) / max(f2.r, 1e-4);
        float s1 = smoothstep(0.35 * T, 1.1 * T, f1.r) * smoothstep(1.5, 4.0, r1);
        float s2 = smoothstep(0.35 * T, 1.3 * T, f2.r) * smoothstep(5.0, 12.0, r2);
        shadow = gShade * (0.30 * s1 + 0.22 * s2) * (1 - cov) * gDropAlpha;
        // the drop is a lens: inside its shadow sits a small bright spot where it focuses the light
        float4 f3 = gField.SampleLevel(gLinear, uv - off * 11.0, 0);
        float r3 = max(f3.a, 0) / max(f3.r, 1e-4);
        float big = smoothstep(9.0, 18.0, r3) * (1 - cov) * gDropAlpha * gShade;
        shadow = max(shadow, big * 0.22 * smoothstep(0.3 * T, 1.2 * T, f3.r));   // big drops throw their shadow further
        causticSpot = big * smoothstep(0.80, 0.97, f3.r) * 1.4;
    }

    // ---- inner condensation (warm room side), cleared by the cursor; veils drops and desktop alike
    float inner = gInnerFog * (1 - innerClear) * (0.75 + 0.5 * low) * (1 + (m1 - 0.5) * 0.3);
    inner = saturate(inner * (1 - 0.65 * gFrost));        // in the cold the condensation has turned to frost
    float tauIn = exp(-1.6 * inner);
    float3 scatIn = lerp(Desk(uv, 4.5), Desk(uv, 7), 0.4);
    col = col * tauIn + scatIn * (1 - tauIn) * (0.65 + gFogGlow * 0.6) + veil * inner * 1.4;

    // ---- frost (snow weather): ice crystals on the inside of the pane. The words melt through it slowly
    // (fog state A); along the melt line a thin band of meltwater bends the light.
    float frostD = 0;
    if (gFrost > 0.003) {
        float fd = FrostDensity(pp, i.pos.xy, aspect);
        frostD = saturate(fd * (1 - smoothstep(0.25, 0.75, innerClear)) * gFrost);
        uint fs2 = Hash(asuint(floor(i.pos.x * 0.5)) * 7919u ^ asuint(floor(i.pos.y * 0.5)) * 104729u);
        float tw = (fs2 & 1023) < 6 ? pow(saturate(0.5 + 0.5 * sin(gTime * (1.5 + ((fs2 >> 10) & 7) * 0.4) + (fs2 >> 13))), 10) : 0;
        // ice scatters light: the crystals are white-blue and add light, they never grey out the glass
        float3 ice = pw * float3(0.80, 0.88, 1.0) * 0.75 * (1 + 2.5 * gFlash) + Desk(uv, 2.5) * 0.35;
        ice += FxLight(uv) * 1.4 * gFx;                    // frost scatters the light of the words near it
        ice += pw * float3(0.9, 0.95, 1.0) * tw * 2.2 * fd;  // single crystals catch the light (HDR)
        col = col * (1 - 0.2 * frostD) + ice * frostD;
        float melt = smoothstep(0.15, 0.45, innerClear) * (1 - smoothstep(0.5, 0.85, innerClear)) * fd * gFrost;
        col += pw * float3(0.5, 0.55, 0.6) * 0.15 * melt;   // a wet glint where the ice has just melted
        frostD = max(frostD, melt * 0.25);
    }

    // ---- the letters come through mist, haze and condensation exactly as sharp as the bare layer wherever
    // no drop is in front of them (the drops above already bent them; everything else only veiled them)
    float keep = (gLyricsMode > 0.5 && gLyricsMode < 1.5) ? letterA * (1 - saturate(cov * gDropAlpha * 2)) : 0;
    col = lerp(col, Desk(uv, 0), keep);

    // ---- how much of this pixel the glass replaces (dry, clean glass shows the real desktop)
    float a = saturate(max(max(cov * gDropAlpha, dens * 1.8), max(inner * 1.6, wet * 0.9 * gRefraction)));
    a = max(a, saturate(hz * 1.6));
    a = max(a, saturate(pulseEnv * 2.2));   // the ripple shows the bent desktop even on dry glass
    col += pw * float3(0.05, 0.055, 0.065) * max(pulseWave, 0) * (1 + 2 * gFlash);
    a = max(a, sillK);
    a = max(a, frostD);
    a = max(a, causticSpot);
    if (gLyricsMode > 0.5 && gLyricsMode < 1.5) a = max(a, lyr.a);   // the scene already holds the lyrics
    a = max(a, saturate(ring * gDirt * dens * 4));
    if (!cap) a *= 0.6;
    if (gFocus > 0.01) a = 1;   // an out-of-focus desktop replaces everything

    if (gFocusRect.z > gFocusRect.x && all(i.pos.xy > gFocusRect.xy) && all(i.pos.xy < gFocusRect.zw)) a *= 0.12;

    // ---- overcast light: dim and vignette, lifted by lightning
    float2 vc = (uv - 0.5) * float2(1.25, 1.0);
    float vig = smoothstep(0.3, 1.0, length(vc)) * gVignette;
    float dim = saturate(gDarkness + vig * 0.9) * (1 - saturate(gFlash * 1.3));
    dim = 1 - (1 - dim) * (1 - shadow);
    dim *= 1 - keep;                                      // glowing letters are not dimmed by the overcast
    col *= 1 - dim;
    col += (Desk(uv, 1.5) * 0.5 + pw * float3(0.10, 0.097, 0.09) * gLookTint) * causticSpot;
    float4 o = float4(col * a, a + dim * (1 - a));
    // a breath of noise in the dimming hides banding in the vignette on 8-bit screens
    uint dn = Hash(asuint(i.pos.x) * 1973u ^ asuint(i.pos.y) * 9277u ^ gFrame * 26699u);
    o.a = saturate(o.a + ((dn & 0xffff) / 65535.0 - 0.5) / 255.0 * step(0.004, o.a) * step(o.a, 0.996));

    // ---- legibility: a soft local shade behind the words, only as strong as the desktop there is bright
    // and busy, so a white web page gets a dusk around the lyrics and a dark desktop gets nothing
    float scrimK = 0;
    if (gLyricsMode > 0.5 && gScrim > 0.001) {
        // (the layer brings its own drop shadow; this only helps on really bright pages and stays shapeless)
        float nearW = smoothstep(0.05, 0.9, gShaft.SampleLevel(gLinear, uv, 0).a);
        if (nearW > 0.001) {
            float lumHere = Lum(Desk(uv, 5.5)) / pw;
            float k = gScrim * nearW * smoothstep(0.4, 0.95, lumHere) * 0.55;
            if (gLyricsMode < 1.5) k *= 1 - letterA;                   // shade the desktop, not the words in the scene
            k = min(k, 0.3);
            scrimK = k;
            o.rgb *= 1 - k;
            o.a = 1 - (1 - o.a) * (1 - k);
        }
    }

    // ---- lyrics in front of the weather, and their glow
    if (gLyricsMode > 1.5) o = lyr + o * (1 - lyr.a);
    float thick = saturate(dens + inner * 0.8 + hz + frostD * 0.6);
    if (gLyricsMode > 0.5) {
        // the layer already carries its own bloom; the weather only adds the extra light that real fog and
        // mist scatter around the words, and the flare of a strike
        float3 glow = gBloom.SampleLevel(gLinear, uv, 0).rgb * gGlow;
        o.rgb += glow * (0.3 * hz * hz + gFlash * 0.8) * (1 - 0.8 * scrimK) * (1 - letterA);
        if (gLyricsMode > 1.5) o.rgb += lyr.rgb * gFlash * 0.8;          // the strike lights the words in the room too
    }
    if (gHasLyrics > 0.5 && gFx > 0.001) {
        // light shafts: the words shine through the haze and mist, the gaps between letters leave dark rays
        // only where there is real density in the air (fog banks, condensation), never as a flat slab
        float haze = smoothstep(0.45, 0.95, hz * 1.4 + inner * 0.3);
        o.rgb += gShaft.SampleLevel(gLinear, uv, 0).rgb * gFx * haze * 0.25 * (1 - letterA) * (1 - 0.7 * scrimK);
        // a pane reflects what is in front of it twice, once from each face, a little smaller towards the
        // vanishing point (the image sits behind the glass). Traced for a flat pane square to the view.
        if (gLyricsMode > 1.5 && gGhost > 0.001) {
            float2 c = uv - 0.5;
            float3 g1 = gFxMask.SampleLevel(gFxLin, 0.5 + c * 1.035, 1.0).rgb;
            float3 g2 = gFxMask.SampleLevel(gFxLin, 0.5 + c * 1.05 + float2(0, 0.004), 1.5).rgb;
            float fres = 0.04 + 0.2 * pow(saturate(length(c * float2(aspect, 1)) * 0.9), 3);
            o.rgb += (g1 + g2 * 0.8) * fres * gGhost * (1 - saturate(lyr.a));
        }
    }

    // ---- lightning lights up the whole room, brighter than paper white on HDR screens
    if (gFlash > 0.001) {
        float sky = 1.25 - uv.y * 0.5;
        float3 lit = cap ? Desk(uv, 0) * 0.85 : 0;
        // the words stand between the strike and everything behind them: long hard shadows thrown away from
        // the bolt (or straight down when it struck elsewhere). Marched over the occupancy, softer with distance.
        float shade = 0;
        if (gHasLyrics > 0.5 && gFx > 0.001) {
            // the bolt is far behind the words, so its light arrives from the sky above it, not from the screen plane
            float2 Lp = gBoltOn > 0.5 ? float2(gBoltPos.x, -gScreen.y * 0.5) : float2(i.pos.x + (gWind * 0.3) * gScreen.y, -gScreen.y * 3);
            float2 dir = normalize(Lp - i.pos.xy);
            float stepPx = 20 * gDpi;
            [unroll] for (int k = 1; k <= 22; k++) {
                float2 q = i.pos.xy + dir * stepPx * k;
                float occ = saturate(gFxMask.SampleLevel(gFxLin, q / gScreen, k * 0.07).a * 1.8);
                shade = max(shade, occ * (1 - k / 28.0));
            }
            shade *= (1 - letterA) * 0.9 * gFx;
        }
        o.rgb += gFlash * sky * (lit * lerp(1, gBoltTint, 0.25) +pw * float3(0.72, 0.78, 1.0) * gBoltTint * 0.14) * (1 - shade);
    }
    return o;
}
