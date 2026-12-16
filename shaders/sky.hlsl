#include "common.hlsli"
#include "sky.hlsli"

// The sun breaking through (god rays from an off-screen sun, a rainbow opposite it, glints on drops and window
// edges, a faint lens flare), low ground fog, and the time-of-day grade. All drawn into the overlay on top of
// the weather; every pass is skipped on the CPU when its amount is zero.

Texture2D<float4> gField : register(t1);       // water on the glass: R field, GB its gradient
Texture2D<float4> gAtmoCur : register(t2);     // half-res atmosphere: current frame
Texture2D<float4> gAtmoPrev : register(t3);    // half-res atmosphere: previous accumulated frame
SamplerState gLin : register(s0);

struct FsV { float4 pos : SV_Position; float2 uv : TEXCOORD0; };

float3 Spectrum(float t) {                     // 0 red .. 1 violet
    float h = saturate(t) * 0.78;
    float3 k = saturate(abs(frac(h + float3(1, 2.0 / 3, 1.0 / 3)) * 6 - 3) - 1);
    return k * k * (3 - 2 * k);
}

// ---------------------------------------------------------------- the sun

float4 PS_Sun(FsV i) : SV_Target {
    float2 p = i.pos.xy;
    float pw = gPaperWhite;
    float h = gScreen.y;
    float t = gTime;
    float3 sc = gSunCol;
    float3 add = 0;

    // light shafts: beams fanning out from the sun, drifting slowly, thinned by moving dust
    float2 d = (p - gParallax * 0.45) - gSunPx;
    float r = length(d) + 1;
    float ang = atan2(d.y, d.x);
    float a1 = sin(ang * 31 + sin(ang * 9.3 + t * 0.11) * 2.0 + t * 0.05) * 0.5 + 0.5;
    float a2 = sin(ang * 77 - t * 0.07 + sin(ang * 19.7) * 1.5) * 0.5 + 0.5;
    float a3 = ValueNoise2D(float2(ang * 13.0 + t * 0.03, t * 0.02));
    float beams = pow(saturate(a1 * 0.4 + a2 * 0.2 + a3 * 0.7 - 0.28), 2.0);
    float dust = 0.55 + 0.45 * ValueNoise2D(p / (h * 0.45) + float2(t * 0.012, -t * 0.007));
    float fall = exp(-r / (h * 1.5));
    add += sc * beams * dust * fall * 1.3;
    add += sc * (exp(-r / (h * 0.6)) * 0.4 + exp(-r / (h * 0.16)) * 0.9);           // the glare around the sun
    add += sc * fall * 0.06;                                                           // a warm veil over the whole pane
    add *= gSun;

    // rainbow: opposite the sun, a faint second bow outside it with the colours reversed
    if (gRainbow > 0.002) {
        float2 C = float2(gScreen.x * 0.5 - (gSunPx.x - gScreen.x * 0.5) * 0.45, h * 1.12);
        float R = h * 0.78, wb = R * 0.05;
        float dc = length(p - C);
        float u = (dc - R) / wb;
        float band = saturate(1 - abs(u));
        band = band * band * (3 - 2 * band);
        float3 bow = Spectrum(0.5 - u * 0.5) * band;
        float u2 = (dc - R * 1.28) / (wb * 1.25);
        float band2 = saturate(1 - abs(u2));
        bow += Spectrum(0.5 + u2 * 0.5) * band2 * band2 * 0.28;
        float airy = 0.7 + 0.3 * ValueNoise2D(float2(atan2(p.y - C.y, p.x - C.x) * 9.0, t * 0.04));
        add += bow * airy * gRainbow * 0.5;
    }

    // glints on what is left of the drops: warm light where a drop's edge faces the sun, and its caustic opposite
    if (gGlint > 0.002 && gGlass > 0.01) {
        float4 f = gField.SampleLevel(gLin, p / gScreen, 0);
        float F = max(f.x, 0);
        float S = max(gSupport, 1.05);
        float T13 = 1 - 1 / (S * S);
        float T = T13 * T13 * T13;
        if (F > T * 0.6) {
            float gm = length(f.yz);
            float2 out2 = gm > 1e-5 ? -f.yz / gm : float2(0, 0);          // F grows towards the middle of a drop
            float2 toSun = normalize(gSunPx - p);
            float rim = smoothstep(T * 0.7, T * 1.2, F) * (1 - smoothstep(T * 2.0, T * 7.0, F));
            float facing = saturate(dot(out2, toSun));
            float glint = pow(facing, 3) * rim;
            float inner = smoothstep(T * 1.6, T * 6.0, F) * pow(saturate(dot(-out2, toSun)), 3) * 0.35 * smoothstep(0.0, 0.3 * T, gm);
            float tw = 0.75 + 0.25 * sin(t * 1.3 + dot(floor(p / (9 * gDpi)), float2(12.9, 78.2)));
            add += sc * (glint * 9.0 + inner * 3.0) * tw * gGlint * (0.8 + 0.2 * gSpecular);
        }
    }

    // lens flare: ghosts along the line from the sun through the middle of the screen, strongest when the sun is near
    if (gFlare > 0.002) {
        float2 mid = gScreen * 0.5;
        float2 ax = mid - gSunPx;
        float2 off = max(max(-gSunPx, gSunPx - gScreen), 0);
        float prox = exp(-length(off) / (h * 0.7));
        static const float kT[4] = {0.55, 1.0, 1.45, 1.9};
        static const float kR[4] = {0.06, 0.12, 0.05, 0.09};
        static const float3 kC[4] = {float3(1.0, 0.7, 0.35), float3(0.5, 0.8, 1.0), float3(1.0, 0.45, 0.7), float3(0.5, 1.0, 0.7)};
        float3 fl = 0;
        [unroll] for (int k = 0; k < 4; k++) {
            float2 c = gSunPx + ax * kT[k];
            float rad = kR[k] * h;
            float dd = length(p - c) / rad;
            float ringv = exp(-pow((dd - 0.9) * 5.0, 2)) * 0.55 + smoothstep(1.0, 0.0, dd) * 0.12;
            fl += kC[k] * ringv * (k == 1 ? 1.0 : 0.6);
        }
        add += fl * prox * gFlare * 0.3;
    }
    add *= pw * max(1.0, gHdrPeak * 0.78);
    return float4(add, 0);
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
    float across = exp(-i.q.y * i.q.y * 2.5);
    float n = ValueNoise2D(float2(i.q.x / (70 * gDpi), (float)w * 7.3 + i.e.x * 3.1 + gTime * 0.12));
    float spark = 0.12 + 0.88 * smoothstep(0.45, 0.85, n);
    float3 c = gSunCol * gPaperWhite * 1.1 * across * spark * gSun * gGlint;
    return float4(c, 0);
}

// ---------------------------------------------------------------- low fog

float Fbm(float2 p) {
    return ValueNoise2D(p) * 0.55 + ValueNoise2D(p * 2.1 + 7.3) * 0.3 + ValueNoise2D(p * 4.4 + 2.9) * 0.15;
}

float4 PS_Fog(FsV i) : SV_Target {
    float2 p = i.pos.xy;
    float h = gScreen.y;
    float y = p.y / h;
    if (y < 0.38) discard;
    float t = gTime;
    float2 q = float2((p.x - gParallax.x * 0.5) / (h * 0.9) + gFogOff, (p.y - gParallax.y * 0.35) / (h * 0.5));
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
    // lit by the low sun on its side, grey-blue in the shade
    float side = gMorning > 0.5 ? 1 - p.x / gScreen.x : p.x / gScreen.x;
    float3 cool = pw * float3(0.60, 0.67, 0.76);
    float3 warm = gSunCol * pw * 0.95;
    float3 col = lerp(cool, warm, saturate(gFogWarm * (0.35 + 0.9 * side * side) * (0.55 + 0.5 * fine)));
    col *= (1 - 0.3 * gDarkness) * gLookTint * (1 + gFlash * 2.5 * gBoltTint);
    return float4(col * a, a);
}

// ---------------------------------------------------------------- time of day

float4 PS_Grade(FsV i) : SV_Target {
    float2 p = i.pos.xy;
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
    float2 p = i.pos.xy - gParallax * 0.65;
    float h = gScreen.y;
    float y = p.y / h;
    if (y > 0.36) discard;
    float t = gTime;
    float2 q = float2(p.x / (h * 0.72) + gFogOff * 1.15, p.y / (h * 0.24));
    float2 warp = float2(ValueNoise2D(q * 1.4 + float2(t * 0.015, 0.7)), ValueNoise2D(q * 1.4 + float2(5.3, t * 0.011))) - 0.5;
    q += warp * 0.55;
    float billow = Fbm(q * float2(1.15, 1.8) + float2(t * 0.008, 0));
    float tuft = Fbm(q * 3.4 + float2(-t * 0.016, 2.1));
    // Thick, brooding ceiling along top edge breaking into ragged cloud bellies downward
    float bottomEdge = 0.14 + 0.17 * billow + 0.05 * tuft;
    float profile = smoothstep(bottomEdge, 0.0, y);
    float dens = profile * (0.55 + 0.75 * smoothstep(0.25, 0.78, billow)) * (0.78 + 0.42 * tuft) * gClouds;
    float a = min(0.84, 1.0 - exp(-dens * 1.65));
    if (a < 0.003) discard;

    float pw = gPaperWhite;
    float shade = saturate(0.25 + 0.75 * smoothstep(0.18, 0.85, tuft) * (1.0 - profile * 0.55));
    float3 base = pw * lerp(float3(0.032, 0.038, 0.052), float3(0.10, 0.115, 0.14), shade);
    base *= (1.0 - 0.35 * gDarkness) * lerp(1.0, gLookTint, 0.55);

    // Internal sheet-lightning illumination inside the storm deck
    if (gFlash > 0.001) {
        float bx = gBoltOn > 0.5 ? gBoltPos.x : gScreen.x * 0.5;
        float distX = abs(i.pos.x - bx) / max(h * 0.75, 1.0);
        float sheet = exp(-distX * distX * 1.4) * (0.55 + 0.75 * billow);
        base += pw * float3(0.75, 0.83, 1.0) * gBoltTint * gFlash * (0.35 + 1.35 * sheet);
    }
    // Warm sunlit silver-lining rim along the ragged underside when the sun breaks through
    if (gSun > 0.01) {
        float rim = smoothstep(bottomEdge * 0.2, bottomEdge, y) * smoothstep(bottomEdge + 0.04, bottomEdge * 0.75, y);
        base += gSunCol * pw * rim * gSun * 0.45;
    }
    return float4(base * a, a);
}

// Temporal accumulation for half-resolution atmosphere (clouds + ground fog + grade)
float4 PS_AtmoTemporal(FsV i) : SV_Target {
    float4 cur = gAtmoCur.SampleLevel(gLin, i.uv, 0);
    float4 prev = gAtmoPrev.SampleLevel(gLin, i.uv, 0);
    return lerp(prev, cur, 0.35);
}
