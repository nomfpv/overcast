// Hail, the sun after a storm, ground fog and the time of day (mirrors SkyCB in src/weather.h).
cbuffer Sky : register(b6) {
    float2 gSunPx; float gSun; float gSunHeight;          // sun position in px (off screen), strength, height 0..1
    float gRainbow; float gGlint; float gFlare; float gFogAmt;
    float gFogWarm; float gNight; float gTwilight; float gFogOff;
    float3 gNightCol; float gMorning;                      // gMorning: 1 sun on the left (morning), 0 on the right
    float gHailAmt; float gHailSize; uint gHailActive; float gClouds;
    float3 gSunCol; float gSkyPad2;
};
