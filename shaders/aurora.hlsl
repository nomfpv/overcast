#include "common.hlsli"
#include "sky.hlsli"

// Northern lights and ambilight, one fullscreen pass drawn under the clouds.
//  Aurora: three curtains of light folding slowly across the upper sky, each a wavy lower edge with fine vertical rays
//  drawn up from it, green at the foot turning violet-red high up. Emissive: on an HDR screen the brightest folds rise
//  above paper white.
//  Ambilight: the front window spills the colours of its own content onto the desktop around it, as a TV does on
//  the wall behind it.
Texture2D<float4> gDeskA : register(t0);
SamplerState gLinA : register(s0);

float Curtain(float2 uv, float t, float seed, float baseY, float amp, out float rays, out float height) {
    // the curtain's lower edge: slow large folds plus faster ripples travelling along it
    float x = uv.x * 2.2 + seed * 7.0;
    float edge = baseY + amp * (0.55 * sin(x * 1.3 + t * 0.07 + seed) + 0.3 * sin(x * 3.1 - t * 0.11 + seed * 2.0) + 0.15 * sin(x * 7.3 + t * 0.23));
    float above = edge - uv.y;                       // > 0 above the lower edge
    // rays: thin vertical streaks whose brightness drifts sideways along the curtain
    float r = ValueNoise2D(float2(uv.x * 140 + t * 1.4 + seed * 31, t * 0.35)) * 0.6 + ValueNoise2D(float2(uv.x * 46 - t * 0.6 + seed * 13, t * 0.2)) * 0.6;
    rays = saturate(r * r * 1.4);
    height = saturate(above / max(0.32 + 0.1 * sin(x * 0.7 + seed), 0.1));
    float foot = smoothstep(-0.006, 0.012, above);             // a sharp lower edge...
    float fade = exp(-max(above, 0) / (0.16 + 0.08 * rays));   // ...and a long fade upward
    return foot * fade;
}

float4 PS_Aurora(float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target {
    float pw = gPaperWhite;
    float3 c = 0;
    if (gAurora > 0.001) {
        float t = gTime;
        float3 green = float3(0.15, 1.0, 0.45), violet = float3(0.55, 0.2, 0.9), red = float3(0.9, 0.15, 0.35);
        [unroll] for (int k = 0; k < 3; k++) {
            float rays, hgt;
            float seed = k * 1.7 + 0.3;
            float base = 0.30 + k * 0.07;
            float2 vuv = float2((pos.x + gMonX) / gScreen.x, uv.y);   // across monitors: one sky
            float a = Curtain(vuv + float2(gWind * 0.002 * t * (k + 1), 0), t * (1 + k * 0.3), seed, base, 0.07 + k * 0.02, rays, hgt);
            float3 col = lerp(green, violet, smoothstep(0.25, 0.85, hgt));
            col = lerp(col, red, smoothstep(0.75, 1.0, hgt) * 0.5);
            float pulse = 0.75 + 0.25 * sin(t * (0.3 + k * 0.17) + seed * 3);
            c += col * a * (0.35 + 0.9 * rays) * pulse * (k == 0 ? 1.0 : 0.6);
        }
        // only where the sky is: fades out toward the middle of the screen and behind the windows
        c *= smoothstep(0.62, 0.2, uv.y) * gAurora * (0.35 + 0.65 * gNight);
        uint layer = WinLayer(pos.xy);
        if (layer < gWinCount) c *= 0.12;
        c *= pw * max(1.0, gHdrPeak * 0.5);
    }
    float a = 0;
    if (gAmbilight > 0.001 && gAmbiRect.z > gAmbiRect.x) {
        // outside the window: the colour of the window's nearest inside edge, glowing out and fading with distance
        float2 p = pos.xy;
        float2 q = clamp(p, gAmbiRect.xy + 24, gAmbiRect.zw - 24);
        float2 d2 = max(gAmbiRect.xy - p, p - gAmbiRect.zw);
        float dist = max(max(d2.x, d2.y), 0);
        if (dist > 0 && WinLayer(p) >= gWinCount) {
            float3 edgeCol = gDeskA.SampleLevel(gLinA, q / gScreen, 6.5).rgb;
            float sat = max(edgeCol.r, max(edgeCol.g, edgeCol.b)) - min(edgeCol.r, min(edgeCol.g, edgeCol.b));
            edgeCol = lerp(Lum(edgeCol).xxx, edgeCol, 1.6);             // a little richer than the content
            float fall = exp(-dist / (120 * gDpi)) * smoothstep(0, 10 * gDpi, dist);
            c += max(edgeCol, 0) * fall * gAmbilight * 0.55 * (0.5 + 0.5 * saturate(sat / max(pw, 1e-3) * 3));
        }
    }
    return float4(c, a);
}
