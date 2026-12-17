// Hail, the sun after a storm, ground fog and the time of day (mirrors SkyCB in src/weather.h).
cbuffer Sky : register(b6) {
    float2 gSunPx; float gSun; float gSunHeight;          // sun position in px (off screen), strength, height 0..1
    float gRainbow; float gGlint; float gFlare; float gFogAmt;
    float gFogWarm; float gNight; float gTwilight; float gFogOff;
    float3 gNightCol; float gMorning;                      // gMorning: 1 sun on the left (morning), 0 on the right
    float gHailAmt; float gHailSize; uint gHailActive; float gClouds;
    float3 gSunCol; float gAurora;
    float gAmbilight; float gMonX; float gMonY; float gSunPulse;
    float4 gAmbiRect;                                     // the front window on this monitor, px (ambilight)
    float4 gOccRect;                                      // px rect the sun's occlusion map covers (screen + the way to the sun)
    float gRayDark; float gMotes; float gBurst; float gAntisolar;
    float gSunThetaCenter; float gSunHalfSpan; float gSunRMax; float gPenumbraScale;
    float gCloudSigma; float gNearSigma; float gNearDecay; float gSunBreak;
};

// Polar transmittance map (1024 x 128, bound globally for the whole frame when the sun is on, black when off):
// R = sharp (sigma=0), G = mid (sigma=2.5), B = wide (sigma=9), A = blocker distance rOcc / rMax.
Texture2D<float4> gSunPolar : register(t15);
SamplerState gSunLin : register(s4);

struct SunSample { float sharp; float mid; float wide; float penumbra; };

SunSample SampleSunPolar(float2 px) {
    SunSample o = { 0, 0, 0, 0 };
    if (gSun <= 0.003 || gSunRMax <= 1.0) return o;
    float2 d = px - gSunPx;
    float r = length(d);
    float ang = r > 1e-3 ? (atan2(d.y, d.x) - gSunThetaCenter) : 0.0;
    ang = atan2(sin(ang), cos(ang));
    float u = ang / (2.0 * max(gSunHalfSpan, 1e-4)) + 0.5;
    float rNorm = saturate(r / gSunRMax);
    float v = pow(rNorm, 1.0 / 1.45);
    float4 s = gSunPolar.SampleLevel(gSunLin, float2(u, v), 0);
    // PCSS penumbra grows with distance past the blocker
    float distFromOcc = max(0.0, rNorm - s.a);
    float pen = saturate(distFromOcc * gPenumbraScale);
    float blended = pen < 0.5 ? lerp(s.r, s.g, pen * 2.0) : lerp(s.g, s.b, (pen - 0.5) * 2.0);
    o.sharp = s.r; o.mid = s.g; o.wide = s.b; o.penumbra = blended;
    return o;
}

