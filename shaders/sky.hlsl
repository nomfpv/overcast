#include "common.hlsli"
#include "sky.hlsli"
#include "lyricfx.hlsli"

// Volumetric sunbeams (half-res 2-channel occlusion -> 1024x128 polar Beer-Lambert transmittance -> 1D angular
// penumbra blur -> full-res multi-scale shafts with analytic window shadows), storm clouds, ground fog, and
// time-of-day grade. Every pass is skipped on the CPU when its amount is zero.

Texture2D<float4> gField : register(t1);       // water on the glass: R field, GB its gradient
Texture2D<float4> gAtmoCur : register(t2);     // half-res atmosphere: current frame
Texture2D<float4> gAtmoPrev : register(t3);    // half-res atmosphere: previous accumulated frame
SamplerState gLin : register(s0);
Texture2D<float2> gSunOcc : register(t4);      // half-res optical density over gOccRect: R clouds, G near (lyrics+leaves)
Texture2D<float2> gPolarRawIn : register(t5);  // CS_PolarBlurX input: R transmittance, G blocker rOcc/rMax
RWTexture2D<float2> gPolarRawOut : register(u0);
RWTexture2D<float4> gPolarOut : register(u0);

struct FsV { float4 pos : SV_Position; float2 uv : TEXCOORD0; };

float3 Spectrum(float t) {                     // 0 red .. 1 violet
    float h = saturate(t) * 0.78;
    float3 k = saturate(abs(frac(h + float3(1, 2.0 / 3, 1.0 / 3)) * 6 - 3) - 1);
    return k * k * (3 - 2 * k);
}

// ---------------------------------------------------------------- shared cloud noise (used by PS_SunOcc and PS_Clouds)

float VN3(float3 p) {
    int3 i = (int3)floor(p); float3 f = frac(p); float3 u = f * f * (3 - 2 * f);
    uint3 c = (uint3)i;
    #define H3(DX, DY, DZ) ((Hash((c.x + DX) * 73856093u ^ (c.y + DY) * 19349663u ^ (c.z + DZ) * 83492791u) & 0xffff) / 65535.0)
    float v = lerp(lerp(lerp(H3(0, 0, 0), H3(1, 0, 0), u.x), lerp(H3(0, 1, 0), H3(1, 1, 0), u.x), u.y),
                   lerp(lerp(H3(0, 0, 1), H3(1, 0, 1), u.x), lerp(H3(0, 1, 1), H3(1, 1, 1), u.x), u.y), u.z);
    #undef H3
    return v;
}
float Fbm3(float3 p, int oct) {
    float v = 0, a = 0.5, n = 0;
    [unroll] for (int k = 0; k < 4; k++) { if (k < oct) { v += a * VN3(p); n += a; } p = p * 2.03 + float3(1.7, 9.2, 3.1); a *= 0.5; }
    return v / n;
}
// distance to the nearest wandering seed (0 at a seed): 1 - this is a round billow
float WorleyT(float2 p, float t) {
    float2 n = floor(p), f = frac(p); float d = 8;
    [unroll] for (int j = -1; j <= 1; j++) [unroll] for (int i = -1; i <= 1; i++) {
        float2 g = float2(i, j);
        uint hs = Hash((uint)(int)(n.x + g.x) * 1597334677u ^ (uint)(int)(n.y + g.y) * 3812015801u);   // via int: a negative float cast straight to uint is 0
        float2 h = float2(hs & 0xffff, hs >> 16) / 65535.0;
        float2 o = 0.5 + 0.38 * sin(t * (0.35 + 0.3 * h.yx) + 6.2832 * h);
        float2 r = g + o - f; d = min(d, dot(r, r));
    }
    return sqrt(d);
}
float Remap(float v, float a, float b, float c, float d) { return c + (v - a) / max(b - a, 1e-4) * (d - c); }

// the low-frequency shape only (cheap): used by PS_SunOcc and PS_Clouds so beams come out of the visible cloud gaps
float CloudShape(float2 q, float t, float down, float cov) {
    float base = saturate((Fbm3(float3(q * 0.9, t * 0.018), 3) - 0.5) * 2.4 + 0.5);   // value noise is flat: spread it
    float wor = 1 - WorleyT(q * 1.7 + float2(0.0, 3.3), t * 0.22);                     // wandering billows
    float wor2 = 1 - WorleyT(q * 3.6 + float2(7.1, 1.3), t * 0.35);                    // smaller billows on the big ones
    float m = base * 0.5 + wor * wor * 0.3 + wor2 * wor2 * 0.2;
    float thr = lerp(0.30, 0.74, down * down) - 0.2 * (cov - 0.5);                     // solid overhead, broken far off
    return saturate((m - thr) * 2.6);
}

// ---------------------------------------------------------------- Pass 1: half-res 2-channel occlusion (R clouds, G lyrics+leaves)

float2 OccUV(float2 px) { return (px - gOccRect.xy) / (gOccRect.zw - gOccRect.xy); }

float4 PS_SunOcc(FsV i) : SV_Target {
    float2 px = lerp(gOccRect.xy, gOccRect.zw, i.uv);
    float h = gScreen.y, t = gTime;
    float2 ds = px - gSunPx;
    float distS = length(ds);
    float cloudDens = 0.0;

    // real Nubis storm deck in the exact same coordinates as PS_Clouds
    if (gClouds > 0.005) {
        float2 pc = px - gParallax * 0.65 + float2(gMonX, 0);
        float y = pc.y / h;
        float edgeN = Fbm3(float3(pc.x / (h * 0.5) + gFogOff * 0.3, 2.3, t * 0.01), 2);
        float deck = 0.16 + 0.2 * edgeN + 0.07 * gClouds;
        float down = saturate(max(y, 0.0) / max(deck, 0.05));
        float persp = lerp(0.92, 1.3, down);
        float drift = gFogOff * 0.55;
        float2 q = float2(pc.x / (h * 0.26) + drift * 2.0, pc.y / (h * 0.2) * persp);
        float cov = saturate(0.55 + 0.45 * gClouds);
        float shape = CloudShape(q, t, down, cov);
        float inDeck = smoothstep(deck * 1.15, deck * 0.85, y);
        cloudDens = shape * inDeck * saturate(gClouds * 1.4);
        // sun-break carve: slowly drifting Worley rifts near the sun so dense clouds still let 2-4 dramatic shafts through
        if (gSunBreak > 0.01) {
            float2 cq = (px + float2(gMonX, 0)) / (h * 0.15) + float2(-gFogOff * 1.8, t * 0.012);
            float wCarve = 1.0 - WorleyT(cq, t * 0.18);
            float carveGap = smoothstep(0.62 - gSunBreak * 0.18, 0.86, wCarve) * exp(-distS / (h * 0.65));
            cloudDens *= (1.0 - carveGap * gSunBreak * 0.92);
        }
    }

    // off-screen gobo band when clouds are low: thin radial band around the sun so shafts stay crisp across the screen
    float goboW = 1.0 - saturate(gClouds * 1.2);
    if (goboW > 0.01) {
        float band = smoothstep(0.08 * h, 0.14 * h, distS) * smoothstep(0.32 * h, 0.24 * h, distS);
        if (band > 0.001) {
            float2 gq = (px + float2(gMonX, 0)) / (h * 0.115) + float2(-gFogOff * 2.0, t * 0.014);
            float2 gw = float2(ValueNoise2D(gq * 1.3 + 2.3), ValueNoise2D(gq * 1.3 + float2(7.1, 4.9))) - 0.5;
            float2 gqw = gq + gw * 0.6;
            // clumped openings: 1-2 hero breaks + medium gaps + fine needle cracks (~75% blocked, ~25% open)
            float macro = 1.0 - WorleyT(gqw * 0.72, t * 0.12);
            float mid   = 1.0 - WorleyT(gqw * 1.85 + 3.7, t * 0.18);
            float ridge = 1.0 - abs(ValueNoise2D(gqw * 4.2 + 1.9) * 2.0 - 1.0);
            float openF = saturate(pow(saturate(macro), 2.1) * 0.72 + pow(saturate(mid), 2.5) * 0.42 + pow(saturate(ridge), 5.0) * 0.34);
            float goboDens = (1.0 - smoothstep(0.38, 0.62, openF)) * band;
            cloudDens = max(cloudDens, goboDens * goboW);
        }
    }

    // channel G: near occluders (lyrics here; leaves blendMax into G in the next draw; windows are analytic in PS_Sun)
    float nearDens = 0.0;
    if (all(px >= 0) && all(px < gScreen)) {
        nearDens = saturate(FxOcc(px) * 1.6);
    }
    return float4(saturate(cloudDens), nearDens, 0, 0);
}

// ---------------------------------------------------------------- Pass 2: polar Beer-Lambert prefix scan (1024 x 128)

[numthreads(64, 1, 1)]
void CS_SunPolar(uint3 tid : SV_DispatchThreadID) {
    if (tid.x >= 1024) return;
    float u = (tid.x + 0.5) / 1024.0;
    float theta = gSunThetaCenter + (u - 0.5) * 2.0 * gSunHalfSpan;
    float2 dir = float2(cos(theta), sin(theta));
    float h = max(gScreen.y, 1.0);
    float rMax = max(gSunRMax, 1.0);

    float tauCloud = 0.0;
    float tauNear = 0.0;
    float lastOccR = 0.0;

    [loop] for (uint k = 0; k < 128; k++) {
        float t0 = (float)k / 128.0;
        float t1 = (float)(k + 1) / 128.0;
        float r  = rMax * pow(0.5 * (t0 + t1), 1.45);
        float dr = rMax * (pow(t1, 1.45) - pow(t0, 1.45)) / h;

        float2 px = gSunPx + dir * r;
        float2 uv = OccUV(px);
        float2 occ = (all(uv >= 0.0) && all(uv <= 1.0)) ? gSunOcc.SampleLevel(gSunLin, uv, 0).rg : float2(0.0, 0.0);

        // multiplicative Beer-Lambert transmittance for clouds
        tauCloud += occ.r * dr * gCloudSigma;
        // near blockers (lyrics/leaves): strong shadow with 2.5D decay so they don't black out the whole desktop
        tauNear = tauNear * exp(-dr * gNearDecay) + occ.g * dr * gNearSigma;

        float hit = saturate((occ.r + occ.g * 1.5) * 3.0);
        lastOccR = lerp(lastOccR, r / rMax, hit * 0.35);

        float T = exp(-(tauCloud + tauNear));
        gPolarRawOut[uint2(tid.x, k)] = float2(T, lastOccR);
    }
}

// ---------------------------------------------------------------- Pass 3: 1D angular blur along theta (R sharp, G mid, B wide, A rOcc)

static const int kBlurPad = 24;
groupshared float sPolarRow[128 + 2 * kBlurPad];

int PolarIdx(int x) {
    return gSunHalfSpan >= 3.13 ? (x & 1023) : clamp(x, 0, 1023);
}

[numthreads(128, 1, 1)]
void CS_PolarBlurX(uint3 gid : SV_GroupID, uint3 gtid : SV_GroupThreadID, uint3 tid : SV_DispatchThreadID) {
    uint y = min(gid.y, 127u);
    int gx = (int)gtid.x;
    int baseX = (int)(gid.x * 128) - kBlurPad;

    float2 center = gPolarRawIn[uint2(PolarIdx((int)tid.x), y)];
    sPolarRow[gx + kBlurPad] = center.x;
    if (gx < kBlurPad) {
        sPolarRow[gx] = gPolarRawIn[uint2(PolarIdx(baseX + gx), y)].x;
    }
    if (gx >= 128 - kBlurPad) {
        int dst = gx + 2 * kBlurPad;
        sPolarRow[dst] = gPolarRawIn[uint2(PolarIdx(baseX + dst), y)].x;
    }
    GroupMemoryBarrierWithGroupSync();
    if (gid.y >= 128u || tid.x >= 1024u) return;

    int c = gx + kBlurPad;
    // mid penumbra: sigma = 2.5 (radius 6)
    float midSum = 0.0, midW = 0.0;
    [unroll] for (int o = -6; o <= 6; o++) {
        float w = exp(-(float)(o * o) / (2.0 * 2.5 * 2.5));
        midSum += sPolarRow[c + o] * w;
        midW += w;
    }
    // wide atmosphere cone: sigma = 9.0 (radius 22)
    float wideSum = 0.0, wideW = 0.0;
    [unroll] for (int o2 = -22; o2 <= 22; o2++) {
        float w = exp(-(float)(o2 * o2) / (2.0 * 9.0 * 9.0));
        wideSum += sPolarRow[c + o2] * w;
        wideW += w;
    }

    gPolarOut[uint2(tid.x, y)] = float4(center.x, midSum / midW, wideSum / wideW, center.y);
}

// ---------------------------------------------------------------- Pass 4: full-res sunbeams, optics & polish

float HG(float cosT, float g) {
    float g2 = g * g;
    return (1.0 - g2) / (4.0 * 3.14159265 * pow(max(1.0 + g2 - 2.0 * g * cosT, 1e-4), 1.5));
}

float Fbm(float2 p) {
    return ValueNoise2D(p) * 0.55 + ValueNoise2D(p * 2.1 + 7.3) * 0.3 + ValueNoise2D(p * 4.4 + 2.9) * 0.15;
}

// 3 depth layers of drifting dust motes with parallax: nearest layer as soft bokeh discs, deeper layers as crisp sparks
float Motes(float2 p, float t) {
    float m = 0;
    [unroll] for (int L = 0; L < 3; L++) {
        float cell = (42.0 + L * 28.0) * gDpi;
        float2 par = gParallax * (0.25 + 0.25 * (2 - L));
        float2 drift = float2(gWind * (20.0 + L * 16.0) + 5.0, -(2.5 + L * 2.0)) * gDpi * t;
        float2 g = (p - par - drift) / cell;
        int2 c = (int2)floor(g);
        float2 f = frac(g);
        uint hs = Hash(asuint(c.x) * 73856093u ^ asuint(c.y) * 19349663u ^ (uint)L * 83492791u);
        if (Rand(hs) > (L == 0 ? 0.11 : 0.16)) continue;
        float2 pos = 0.2 + 0.6 * float2(Rand(hs), Rand(hs));
        pos += 0.10 * float2(sin(t * (0.3 + Rand(hs) * 0.4) + Rand(hs) * 6.28), cos(t * (0.25 + Rand(hs) * 0.3) + Rand(hs) * 6.28));
        float tw = 0.55 + 0.45 * sin(t * (1.4 + Rand(hs) * 2.4) + Rand(hs) * 6.28);
        if (L == 0) {
            // foreground bokeh disc with a subtly brighter outer ring
            float rad = (0.048 + 0.042 * Rand(hs));
            float dd = length(f - pos) / rad;
            float disc = smoothstep(1.0, 0.72, dd) * (0.58 + 0.42 * smoothstep(0.45, 0.90, dd));
            m += disc * tw * 0.55;
        } else {
            float size = (0.015 + 0.018 * Rand(hs)) * (1.0 + L * 0.2);
            float dd = length(f - pos) / size;
            m += exp(-dd * dd * 1.9) * tw * (0.65 + 0.25 * L);
        }
    }
    return m;
}

float4 PS_Sun(FsV i) : SV_Target {
    float2 p = i.pos.xy;
    float pw = gPaperWhite;
    float h = gScreen.y;
    float t = gTime;
    float3 sc = gSunCol;
    float3 add = 0;
    float shade = 0;

    // sun visibility: clouds drifting past the sun dim the whole show
    float sunOccAvg = 0.0;
    [unroll] for (int k = 0; k < 5; k++) {
        float2 o = float2(k == 1 ? 1 : k == 2 ? -1 : 0, k == 3 ? 1 : k == 4 ? -1 : 0) * h * 0.04;
        float2 uvO = OccUV(gSunPx + o);
        if (all(uvO >= 0.0) && all(uvO <= 1.0)) sunOccAvg += gSunOcc.SampleLevel(gLin, uvO, 0).r * 0.2;
    }
    float sunVis = 0.35 + 0.65 * (1.0 - sunOccAvg);
    float pulse = gSunPulse;

    float2 pPar = p - gParallax * 0.45;
    float2 d = pPar - gSunPx;
    float r = length(d) + 1.0;

    // Polar transmittance (clouds, words, leaves). Desktop windows cast no shadow: they are not objects in the sky,
    // and hard wedges behind every window read as geometry, not light.
    SunSample sp = SampleSunPolar(pPar);
    float wide = sp.wide;
    float crisp = saturate(gClouds * 1.5);
    float pen = lerp(lerp(sp.mid, sp.wide, 0.6), sp.penumbra, crisp);
    float micro = max(0.0, sp.sharp - sp.mid) * 2.0 * crisp * exp(-r / (h * 0.95));
    float beam = saturate(pow(saturate(pen), 1.6) * 0.8 + micro * 0.2);

    // Dual-lobe Henyey-Greenstein + Rayleigh + 2-octave multi-scattering
    float cosT = dot(normalize(float3(d, h * 0.9)), float3(0, 0, 1));
    float rayleigh = (3.0 / (16.0 * 3.14159265)) * (1.0 + cosT * cosT);
    float phase1 = HG(cosT, 0.86) * 0.58 + HG(cosT, 0.42) * 0.34 + rayleigh * 0.08;
    float phase2 = HG(cosT, 0.43) * 0.58 + HG(cosT, 0.21) * 0.34 + rayleigh * 0.08;
    float fall1 = exp(-r / (h * 1.28));
    float fall2 = exp(-r / (h * 2.2));
    float scatter = min(phase1 * 1.6, 2.4) * fall1 + min(phase2 * 2.0, 1.0) * fall2 * 0.18;

    // Decoupled 2-layer haze medium drifting across rigid beam edges + ground height profile
    float2 m1 = (p + float2(gMonX, 0)) / (h * 0.55) + float2(-gFogOff * 0.65 - t * 0.008, t * 0.005);
    float2 m1w = m1 + (float2(ValueNoise2D(m1 * 1.4 + 1.7), ValueNoise2D(m1 * 1.4 + 6.3)) - 0.5) * 0.45;
    float haze1 = Fbm(m1w);
    float2 m2 = (p - gParallax * 0.35 + float2(gMonX, 0)) / (h * 0.28) + float2(-gFogOff * 1.15 - t * 0.014, -t * 0.009);
    float haze2 = Fbm(m2);
    float heightProf = (0.72 + 0.48 * smoothstep(0.35, 1.0, p.y / h)) * (1.0 + gFogAmt * 0.35 * smoothstep(0.45, 1.0, p.y / h));
    float medium = (0.58 + 0.32 * haze1 + 0.22 * haze2) * heightProf;

    // Spectral color: hot white-gold near the sun / high cosT, warm gold/amber further out
    float3 hotWhite = float3(1.0, 0.98, 0.94);
    float3 rayCol = lerp(sc, hotWhite, saturate(pow(cosT, 3.0) * 0.72 + micro * 0.42));
    float hdr = lerp(1.0, 1.65, gHdrOn);

    float3 beamLight = rayCol * beam * scatter * medium * 1.65 * hdr * pulse * sunVis;
    // Glare around the sun gated by wide transmittance (no blind veil across the screen)
    float glare = exp(-r / (h * 0.12)) * 0.8 * (0.15 + 0.85 * pen);
    beamLight += lerp(sc, hotWhite, 0.5) * glare * sunVis * pulse * hdr;

    // AgX-like luminance desaturation: bright cores burn cleanly toward white instead of clipping yellow
    float lum = Lum(beamLight);
    float desat = saturate((lum - 0.85) / 1.8);
    beamLight = lerp(beamLight, float3(lum, lum, lum), desat * desat * 0.75);
    if (gHdrOn < 0.5) beamLight = beamLight / (1.0 + beamLight * 0.20);   // SDR soft-shoulder keeps desktop readable
    add += beamLight;

    // Cool blue-slate shadows in the gaps between beams (linear scRGB values so blacks stay deep, not grey)
    float shadowMask = saturate(1.0 - pen * 1.25) * saturate(0.35 + 0.65 * wide + exp(-r / (h * 1.3)) * 0.35);
    shade = gRayDark * shadowMask * exp(-r / (h * 0.9)) * 0.3 * sunVis;
    float3 shadowCol = lerp(float3(0.012, 0.026, 0.070), float3(0.022, 0.022, 0.068), saturate(1.0 - gSunHeight * 2.0));
    add += shadowCol * shade * 0.42;

    // Bokeh dust motes lit cleanly inside the crisp penumbra shafts
    if (gMotes > 0.002) {
        add += lerp(sc, hotWhite, 0.45) * Motes(p, t) * pen * fall1 * gMotes * 2.8 * hdr;
    }

    // Fixed-aperture chromatic starburst (no rotation; R/G/B slightly different spike lengths; pops when sunVis is high)
    if (gBurst > 0.002) {
        float ang = atan2(d.y, d.x);
        float sp6 = pow(abs(cos(ang * 3.0 + 0.22)), 110.0);
        float sp6b = 0.45 * pow(abs(cos(ang * 3.0 + 0.22 + 0.5236)), 180.0);
        float spikes = sp6 + sp6b;
        float3 dispFall = float3(exp(-r / (h * 0.44)), exp(-r / (h * 0.40)), exp(-r / (h * 0.36)));
        float burstVis = smoothstep(0.45, 0.95, sunVis) * (0.35 + 0.65 * wide);
        add += sc * dispFall * spikes * gBurst * 1.45 * burstVis * hdr;
    }

    // Mirrored anticrepuscular rays: mirror SampleSunPolar across the screen so they match the real cloud gaps
    if (gAntisolar > 0.002) {
        float2 A = float2(gScreen.x - gSunPx.x, gScreen.y * 1.12 - gSunPx.y * 0.25);
        float2 da = p - A;
        float2 mirroredPx = gScreen - p;
        float antiPat = SampleSunPolar(mirroredPx).wide;
        add += lerp(sc, float3(0.95, 0.85, 0.78), 0.35) * antiPat * exp(-length(da) / (h * 1.05)) * gAntisolar * 0.32 * sunVis;
    }

    add *= gSun;
    shade *= gSun;
    float beamGlint = 0.22 + 1.75 * pen;

    // rainbow: centred on the antisolar point, so a low sun gives a tall bow and a high sun a low one. Primary at
    // 42 degrees (red outside), secondary at 51 degrees = 1.214 R (colours reversed, dimmer), the sky inside the primary
    // brighter, Alexander's dark band between the bows darker, and faint supernumerary fringes inside the primary.
    if (gRainbow > 0.002) {
        float elev = saturate(gSunHeight);
        float2 C = float2(gScreen.x * 0.5 - (gSunPx.x - gScreen.x * 0.5) * 0.45, h * (0.95 + 0.55 * elev));
        float R = h * 0.78, wb = R * 0.05;
        float dc = length(p - C);
        float u = (dc - R) / wb;
        float band = saturate(1 - abs(u));
        band = band * band * (3 - 2 * band);
        float3 bow = Spectrum(0.5 - u * 0.5) * band;
        float R2 = R * 1.214;
        float u2 = (dc - R2) / (wb * 1.3);
        float band2 = saturate(1 - abs(u2));
        bow += Spectrum(0.5 + u2 * 0.5) * band2 * band2 * 0.3;
        // supernumeraries: two thin violet-green fringes just inside the primary
        float us = (R - wb - dc) / (wb * 0.55);
        bow += float3(0.35, 0.3, 0.7) * saturate(1 - abs(us - 1.0)) * 0.18 + float3(0.3, 0.55, 0.4) * saturate(1 - abs(us - 2.2)) * 0.1;
        float inside = smoothstep(R - wb, R - wb * 4, dc) * smoothstep(R * 0.3, R * 0.7, dc);
        float darkBand = smoothstep(R + wb, R + wb * 1.6, dc) * smoothstep(R2 - wb * 0.6, R2 - wb * 1.4, dc);
        float airy = 0.7 + 0.3 * ValueNoise2D(float2(atan2(p.y - C.y, p.x - C.x) * 9.0, t * 0.04));
        bow = lerp(Lum(bow).xxx, bow, 0.7);
        add += (bow * airy + float3(0.9, 0.92, 1.0) * inside * 0.05) * gRainbow * 0.2;
        add *= 1 - darkBand * gRainbow * 0.12;
    }

    // glints & chromatic caustics on water drops (gated by penumbra)
    float dropField = 0.0;
    if ((gGlint > 0.002 || gFlare > 0.002) && gGlass > 0.01) {
        float4 f = gField.SampleLevel(gLin, p / gScreen, 0);
        float F = max(f.x, 0);
        float S = max(gSupport, 1.05);
        float T13 = 1 - 1 / (S * S);
        float T = T13 * T13 * T13;
        dropField = smoothstep(T * 0.7, T * 3.0, F);
        if (gGlint > 0.002 && F > T * 0.6) {
            float gm = length(f.yz);
            float2 out2 = gm > 1e-5 ? -f.yz / gm : float2(0, 0);          // F grows towards the middle of a drop
            float2 toSun = normalize(gSunPx - p);
            float rim = smoothstep(T * 0.7, T * 1.2, F) * (1 - smoothstep(T * 2.0, T * 7.0, F));
            float facing = saturate(dot(out2, toSun));
            float glint = pow(facing, 3) * rim;
            // chromatic aberration in the inner caustic of larger drops (R/G/B slightly offset along toSun)
            float2 caustStep = toSun * (1.8 * gDpi) / gScreen;
            float F_r = max(gField.SampleLevel(gLin, saturate(p / gScreen + caustStep), 0).x, 0);
            float F_b = max(gField.SampleLevel(gLin, saturate(p / gScreen - caustStep), 0).x, 0);
            float innerDir = pow(saturate(dot(-out2, toSun)), 3) * 0.38 * smoothstep(0.0, 0.3 * T, gm);
            float3 innerCol = float3(smoothstep(T * 1.6, T * 6.0, F_r), smoothstep(T * 1.6, T * 6.0, F), smoothstep(T * 1.6, T * 6.0, F_b)) * innerDir;
            float tw = 0.75 + 0.25 * sin(t * 1.3 + dot(floor(p / (9 * gDpi)), float2(12.9, 78.2)));
            add += (sc * glint * 9.0 + sc * innerCol * 3.2) * tw * gGlint * (0.8 + 0.2 * gSpecular) * beamGlint * sunVis;
            add += sc * smoothstep(T, T * 3.0, F) * pen * 0.38 * gGlint * sunVis;   // water glows where a beam crosses it
        }
    }

    // backlit water on the pane glows warmly in strong light (no lens-flare ghost discs: they read as a game camera)
    if (gFlare > 0.002) {
        // dirty-lens bloom: water/condensation on the pane glows warmly in strong backlight
        float dirtyBloom = dropField * exp(-r / (h * 0.75)) * (0.35 + 0.65 * pen) * 0.42;
        add += lerp(sc, hotWhite, 0.4) * dirtyBloom * gFlare * gSun * sunVis * pulse;
    }

    add *= pw * max(1.0, gHdrPeak * 0.78);
    return float4(add, saturate(shade));   // premultiplied: warm light added, cool-tinted gaps shaded
}

// ---------------------------------------------------------------- sun on window edges

struct EdgeV { float4 pos : SV_Position; float2 q : TEXCOORD0; float2 e : TEXCOORD1; nointerpolation uint id : TEXCOORD2; };

EdgeV VS_Edge(uint vid : SV_VertexID, uint iid : SV_InstanceID) {
    EdgeV o = (EdgeV)0;
    uint w = iid >> 1, edge = iid & 1;
    if (w >= gWinCount) { o.pos = float4(2, 2, 2, 1); return o; }
    float4 r = gWin[w];
    bool left = gSunPx.x < gScreen.x * 0.5;
    float2 a, b;
    if (edge == 0) { a = float2(r.x, r.y); b = float2(r.z, r.y); }                     // the top edge catches the light
    else if (left) { a = float2(r.x, r.y); b = float2(r.x, r.w); }                     // and the edge facing the sun
    else { a = float2(r.z, r.y); b = float2(r.z, r.w); }
    float2 dir = normalize(b - a + 1e-4);
    float2 side = float2(-dir.y, dir.x);
    float2 corner = float2(vid & 1, vid >> 1);
    float th = 2.5 * gDpi;
    float2 px = lerp(a, b, corner.x) + side * (corner.y * 2 - 1) * th;
    o.pos = PxToNdc(px);
    o.q = float2(corner.x * length(b - a), corner.y * 2 - 1);                          // along in px, across -1..1
    o.e = float2(edge, 0);
    o.id = iid;
    return o;
}

float4 PS_Edge(EdgeV i) : SV_Target {
    uint w = i.id >> 1;
    float2 p = i.pos.xy;
    // hidden under a window in front
    for (uint k = 0; k < w; k++) {
        float4 r = gWin[k];
        if (p.x > r.x + 1 && p.x < r.z - 1 && p.y > r.y + 1 && p.y < r.w - 1) discard;
    }
    // gated by actual sunbeam transmittance and other windows' analytic shadows
    float gate = SampleSunPolar(p).penumbra;
    if (gate < 0.01) discard;
    float across = exp(-i.q.y * i.q.y * 2.5);
    float n = ValueNoise2D(float2(i.q.x / (70 * gDpi), (float)w * 7.3 + i.e.x * 3.1 + gTime * 0.12));
    float spark = 0.12 + 0.88 * smoothstep(0.45, 0.85, n);
    float3 c = gSunCol * gPaperWhite * 1.25 * across * spark * gate * gSun * gGlint;
    return float4(c, 0);
}

// ---------------------------------------------------------------- low fog

float4 PS_Fog(FsV i) : SV_Target {
    float2 p = i.uv * gScreen;   // not i.pos: the half-resolution atmosphere target draws this too
    float h = gScreen.y;
    float y = p.y / h;
    if (y < 0.38) discard;
    float t = gTime;
    float2 q = float2((p.x + gMonX - gParallax.x * 0.5) / (h * 0.9) + gFogOff, (p.y - gParallax.y * 0.35) / (h * 0.5));
    float2 warp = float2(ValueNoise2D(q * 1.3 + float2(t * 0.012, 0)), ValueNoise2D(q * 1.3 + float2(4.1, t * 0.01))) - 0.5;
    q += warp * 0.5;
    float banks = Fbm(q * float2(1.0, 1.6) + float2(t * 0.006, 0));
    banks = saturate((banks - 0.5) * 1.7 + 0.5);
    float fine = Fbm(q * 3.1 + float2(-t * 0.01, 3.3));
    // dense along the ground, thinning upwards in separate banks
    float profile = smoothstep(0.4, 1.0, y);
    float density = profile * (0.35 + 1.15 * smoothstep(0.28, 0.72, banks)) * (0.8 + 0.4 * fine);
    density *= gFogAmt * 3.2;
    float a = min(0.9, 1 - exp(-density * 1.7));
    if (a < 0.002) discard;
    float pw = gPaperWhite;
    // lit by the low sun on its side, grey-blue in the shade, and brighter where a beam crosses the bank
    float side = gMorning > 0.5 ? 1 - p.x / gScreen.x : p.x / gScreen.x;
    float3 cool = pw * float3(0.60, 0.67, 0.76);
    float3 warm = gSunCol * pw * 0.95;
    float sunLit = gSun > 0.003 ? SampleSunPolar(p).wide : 0.0;
    float3 col = lerp(cool, warm, saturate(gFogWarm * (0.35 + 0.9 * side * side + 0.5 * sunLit) * (0.55 + 0.5 * fine)));
    col *= (1 - 0.3 * gDarkness) * gLookTint * (1 + gFlash * 2.5 * gBoltTint);
    return float4(col * a, a);
}

// ---------------------------------------------------------------- time of day

float4 PS_Grade(FsV i) : SV_Target {
    float2 p = i.uv * gScreen;
    float pw = gPaperWhite;
    float y = p.y / gScreen.y;
    // night: a cool blue wash that deepens towards the top
    float na = gNight * lerp(0.38, 0.22, y);
    float3 rgb = gNightCol * pw * na;
    // sunrise and sunset: a warm glow rising from the horizon on the side the sun is on
    float side = gMorning > 0.5 ? 1 - p.x / gScreen.x : p.x / gScreen.x;
    float glow = gTwilight * pow(saturate((y - 0.25) / 0.75), 2.0) * (0.35 + 0.65 * side);
    rgb += pw * float3(1.0, 0.55, 0.28) * glow * 0.11;
    return float4(rgb, na);
}

// ---------------------------------------------------------------- storm cloud bank (top edge)

float4 PS_Clouds(FsV i) : SV_Target {
    float2 px = i.uv * gScreen;
    float2 p = px - gParallax * 0.65 + float2(gMonX, 0);   // virtual-desktop x: the cloud deck runs on across the bezel
    float h = gScreen.y;
    float y = p.y / h;
    if (y > 0.46 || gClouds < 0.005) discard;
    float t = gTime;

    // the deck's ragged lower edge and how far into it this pixel is (0 overhead, 1 at the far bottom of the deck)
    float edgeN = Fbm3(float3(p.x / (h * 0.5) + gFogOff * 0.3, 2.3, t * 0.01), 2);
    float deck = 0.16 + 0.2 * edgeN + 0.07 * gClouds;
    float down = saturate(y / max(deck, 0.05));
    if (down >= 1.0 && y > deck * 1.15) discard;
    // perspective: overhead clouds are near (big, quick), the far ones small and slow; detail layers drift faster
    float persp = lerp(0.92, 1.3, down);   // gentle, about the screen centre (strong or one-sided scaling shears the noise)
    float drift = gFogOff * 0.55;   // one world offset for the whole deck: the perspective alone makes far clouds slower on screen (a per-row speed would shear them into strands)
    float2 q = float2(p.x / (h * 0.26) + drift * 2.0, p.y / (h * 0.2) * persp);   // several cloud bodies across the deck's height; perspective only stretches depth (scaling x by it would shear the noise)
    float cov = saturate(0.55 + 0.45 * gClouds);

    float shape = CloudShape(q, t, down, cov);
    // behind the cumulus: a closed, darker stratus sheet overhead that thins toward the deck's edge
    float sheetN = Fbm3(float3(q * 0.45 + float2(drift * 0.3, 0), t * 0.01), 3);
    float sheetA = smoothstep(1.15, 0.05, down) * (0.3 + 0.4 * gClouds) * saturate(0.55 + 0.9 * (sheetN - 0.5));
    float3 sheetC = gPaperWhite * lerp(float3(0.05, 0.056, 0.07), float3(0.028, 0.031, 0.04), down) * (1.0 - 0.35 * gDarkness) * lerp(1.0, gLookTint, 0.55);
    if (gFlash > 0.001) sheetC += gPaperWhite * float3(0.72, 0.80, 1.0) * gBoltTint * gFlash * 0.5;
    if (shape < 0.003) { if (sheetA < 0.004) discard; return float4(sheetC * sheetA, sheetA); }
    // erosion by fine wandering billows: round and puffy overhead, torn and wispy toward the far edge
    float2 qd = q * 3.6 + float2(drift * 1.6, 0);
    float w1 = 1 - WorleyT(qd, t * 0.5), w2 = 1 - WorleyT(qd * 2.3 + 5.1, t * 0.8);
    float fineN = Fbm3(float3(qd * 2.6, t * 0.05), 4);                // fractal down to a few pixels
    float hf = w1 * 0.4 + w2 * 0.3 + fineN * 0.3;
    hf = lerp(hf, 1 - hf, smoothstep(0.35, 1.0, down) * 0.7);
    float dens = saturate(Remap(shape, hf * 0.55, 1, 0, 1) * 1.7);
    if (dens < 0.004) { if (sheetA < 0.004) discard; return float4(sheetC * sheetA, sheetA); }

    // light from the sky above (toward the sun's side): Beer over what lies on the way, the powder term darkening the
    // edges that face it, and a Henyey-Greenstein lobe that gives the silver lining toward the sun
    float2 Ld = normalize(float2(gSun > 0.01 ? clamp((gSunPx.x - px.x) / h, -0.8, 0.8) : 0.2, -1));
    float sh = 0;
    [unroll] for (int k = 1; k <= 3; k++) {
        float2 off = Ld * (0.045 * k * k);
        float dk = saturate(down + off.y * 2.2);
        sh += CloudShape(q + off * float2(1, 1.4), t, dk, cov) * (0.6 + 0.25 * k);
    }
    float beer = exp(-sh * 2.2);
    float powder = 1 - exp(-dens * 3.0);
    float bp = 2 * beer * powder;                                    // Beer-powder
    float cosT = gSun > 0.01 ? 1 - saturate(length(px - gSunPx) / (h * 1.4)) * 2 : -0.2;
    const float g1 = 0.6, g2 = -0.25;
    float hg1 = (1 - g1 * g1) / pow(1 + g1 * g1 - 2 * g1 * cosT, 1.5), hg2 = (1 - g2 * g2) / pow(1 + g2 * g2 - 2 * g2 * cosT, 1.5);
    float phase = lerp(hg1, hg2, 0.5) * 0.35;
    // relief from the shape's slope, so the bellies read as round forms
    const float e = 0.03;
    float sx = CloudShape(q + float2(e, 0), t, down, cov) - shape, sy = CloudShape(q + float2(0, e), t, saturate(down + 0.02), cov) - shape;
    float3 nrm = normalize(float3(-sx / e * 0.06, -sy / e * 0.06, 1));
    float relief = saturate(dot(nrm, normalize(float3(Ld.x, Ld.y, 0.9))));

    float pw = gPaperWhite;
    float tint = 1.0 - 0.35 * gDarkness;
    float3 skyAmb = lerp(float3(0.12, 0.13, 0.16), float3(0.035, 0.04, 0.052), down);   // sky light: bright overhead, dim far off
    float3 sunL = gSun > 0.01 ? gSunCol * (0.6 + 0.6 * gSun) : float3(0.24, 0.25, 0.29);
    float3 col = skyAmb * (0.45 + 0.75 * relief) * (0.55 + 0.45 * beer)
               + sunL * (bp * 0.55 + phase * beer) * (0.35 + 0.65 * relief);
    col *= lerp(1.0, 0.55, smoothstep(0.5, 1.0, down) * (1 - beer));   // thick far bellies are the darkest
    col = pw * col * tint * lerp(1.0, gLookTint, 0.55);

    // synchronized silver lining: thin cloud rims punch into HDR white-gold where a shaft breaks through
    if (gSun > 0.003) {
        SunSample sp = SampleSunPolar(px);
        float rimBand = smoothstep(0.06, 0.24, dens) * (1.0 - smoothstep(0.32, 0.68, dens));
        float3 silverCol = lerp(gSunCol, float3(1.0, 0.98, 0.94), 0.55);
        col += silverCol * pw * rimBand * sp.sharp * gSun * (1.8 + 0.9 * gHdrOn) * tint;
    }

    // the bolt lights the cloud from inside: thick, shaded cores near it glow, scattering lights the rest faintly
    if (gFlash > 0.001) {
        float bx = gBoltOn > 0.1 ? gBoltPos.x : gScreen.x * 0.5;
        float dx = (px.x - bx) / max(h * 0.55, 1.0);
        float near = exp(-dx * dx * 2.4);
        float inner = near * (0.3 + 1.4 * dens) * (0.5 + 0.9 * (1 - beer)) * (0.6 + 0.6 * hf) + 0.14;
        col += pw * float3(0.72, 0.80, 1.0) * gBoltTint * gFlash * inner * 1.7;
    }

    float a = smoothstep(0.0, 0.6, dens) * 0.97;
    // over the sheet
    float aOut = a + sheetA * (1 - a);
    return float4(col * a + sheetC * sheetA * (1 - a), aOut);
}

// Temporal accumulation for half-resolution atmosphere (clouds + ground fog + grade)
float4 PS_AtmoTemporal(FsV i) : SV_Target {
    float4 cur = gAtmoCur.SampleLevel(gLin, i.uv, 0);
    float4 prev = gAtmoPrev.SampleLevel(gLin, i.uv, 0);
    return lerp(prev, cur, 1 - exp(-max(gDt, 1e-4) * 18.0));   // same settling time at any refresh rate
}
