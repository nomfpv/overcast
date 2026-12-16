// Shared constants and helpers. Must match FrameCB / GlassCB / FxCB in src/weather.h.
cbuffer Frame : register(b0) {
    float2 gScreen; float gTime; float gDt;
    float2 gCursor; float2 gCursorVel;
    float gPaperWhite; float gWind; float gFlash; float gDarkness;
    float gRain; float gRainSpeed; float gRainLength; float gSplashes;
    float gSnow; float gSnowSize; float gBokeh; float gPileMax;
    float gGlass; float gRefraction; float gSnowWet; float gRainPhase;
    float gVignette; uint gSpanCount; uint gRainActive; uint gSnowActive;
    float4 gFocusRect;
    float gCursorActive; float gRoofs; float gBoltAge; float gBoltDist;
    uint gFrame; uint gCols; float gCaptureValid; float gDpi;
};

// Glass optics (mirrors GlassCB in src/weather.h)
cbuffer Glass : register(b2) {
    float gContact; float gIor; float gLensK; float gSpecular;
    float gRimDark; float gDispersion; float gDropLod; float gMist;
    float gInnerFog; float gFogGlow; float gDirt; float gFocus;
    float gRefog; float gEdgeGlow; float gSupport; float gIrregular;
    float gLyricsMode; float gGlow; float gQuality; float gHazeOff;
    float gOpacity; float gShade; float gHaze; float gDropAlpha;
    float gGroundY; float gReflect; float gScoopHover; float gShowInCap;
    float gReflectK; float2 gParallax; float gHdrPeak;
};

// How the weather and the lyric layer touch each other (mirrors FxCB in src/weather.h)
cbuffer Fx : register(b3) {
    float2 gBoltPos; float gBoltOn; float gFx;        // bolt light in px, 1 if this monitor shows the bolt, lyric weather amount
    float gScrim; float gSwirl; float gCapMax; float gFrost;
    float gSparkle; float gGhost; float gWetBeads; float gMelt;
    float2 gMaskSize; float gHasLyrics; float gLyricLight;
    float gMusicSill; float3 gLookTint;          // music: kick pulse on the sill ripples; song colour on weather light
    float3 gBoltTint; float gKeepPiles;          // the song's colour on lightning; 1: the cursor must not brush drifts away (snowmen)
    float4 gPulse;                                // music pressure wave: centre px, age s, strength
};

// Visible windows on this monitor, front to back (mirrors WinCB in src/weather.h)
cbuffer Win : register(b4) {
    uint gWinCount; float gWinShadow; float gWinDepth; float gFoggedLyrics;
    float4 gWin[32];          // left, top, right, bottom in px
};

struct Particle { float4 p; float4 v; };   // p: x, y, depth, age   v: vx, vy, state, seed
struct Span { float x0; float x1; float y; uint slot; float originX; float3 pad; };

uint Hash(uint x) {
    x ^= x >> 16; x *= 0x7feb352d; x ^= x >> 15; x *= 0x846ca68b; x ^= x >> 16;
    return x;
}
float Rand(inout uint s) { s = Hash(s); return (s & 0xffffff) / 16777216.0; }

float Lum(float3 c) { return dot(c, float3(0.2126, 0.7152, 0.0722)); }
float4 PxToNdc(float2 px) { return float4(px / gScreen * float2(2, -2) + float2(-1, 1), 0, 1); }
float3 SrgbToLinear(float3 c) { return c <= 0.04045 ? c / 12.92 : pow(max((c + 0.055) / 1.055, 0.0), 2.4); }

float Noise1(float x) {
    int i = (int)floor(x);
    float f = frac(x);
    float a = (Hash((uint)i) & 0xffff) / 65535.0;
    float b = (Hash((uint)(i + 1)) & 0xffff) / 65535.0;
    return lerp(a, b, f * f * (3 - 2 * f));
}

float ValueNoise2D(float2 p) {
    int2 i = (int2)floor(p);
    float2 f = frac(p);
    float2 u = f * f * (3 - 2 * f);
    float a = (Hash((uint)i.x * 73856093u ^ (uint)i.y * 19349663u) & 0xffff) / 65535.0;
    float b = (Hash((uint)(i.x + 1) * 73856093u ^ (uint)i.y * 19349663u) & 0xffff) / 65535.0;
    float c = (Hash((uint)i.x * 73856093u ^ (uint)(i.y + 1) * 19349663u) & 0xffff) / 65535.0;
    float d = (Hash((uint)(i.x + 1) * 73856093u ^ (uint)(i.y + 1) * 19349663u) & 0xffff) / 65535.0;
    return lerp(lerp(a, b, u.x), lerp(c, d, u.x), u.y);
}

// Analytical 2D gradient of smooth value noise -> rotated 90 deg gives divergence-free 2D curl turbulence.
float2 CurlNoise2D(float2 p) {
    int2 i = (int2)floor(p);
    float2 f = frac(p);
    float2 u = f * f * (3 - 2 * f);
    float2 du = 6 * f * (1 - f);
    float a = (Hash((uint)i.x * 73856093u ^ (uint)i.y * 19349663u) & 0xffff) / 65535.0;
    float b = (Hash((uint)(i.x + 1) * 73856093u ^ (uint)i.y * 19349663u) & 0xffff) / 65535.0;
    float c = (Hash((uint)i.x * 73856093u ^ (uint)(i.y + 1) * 19349663u) & 0xffff) / 65535.0;
    float d = (Hash((uint)(i.x + 1) * 73856093u ^ (uint)(i.y + 1) * 19349663u) & 0xffff) / 65535.0;
    float dndx = du.x * ((b - a) + (a - b - c + d) * u.y);
    float dndy = du.y * ((c - a) + (a - b - c + d) * u.x);
    return float2(dndy, -dndx);
}

// Soft focus-window mask: 1 outside focused window, smooth fade to 0 inside (12 px feathered border).
float FocusClearMask(float2 px) {
    if (gFocusRect.z <= gFocusRect.x) return 1.0;
    float2 d = max(gFocusRect.xy - px, px - gFocusRect.zw);
    float edge = max(d.x, d.y);
    return smoothstep(-10.0 * gDpi, 6.0 * gDpi, edge);
}

static const uint kPileScale = 256; // heights buffer stores pixels * 256

// Windows as depth layers. Layer = how many windows are in front of the pixel (0 = the front window, gWinCount = bare desktop).
uint WinLayer(float2 px) {
    uint k = 0;
    [loop] for (; k < gWinCount; k++) {
        float4 r = gWin[k];
        if (px.x >= r.x && px.x < r.z && px.y >= r.y && px.y < r.w) break;
    }
    return k;
}
// 0 at the front window, 1 at the desktop
float LayerDepth(uint k) { return k >= gWinCount ? 1.0 : 1.0 - pow(0.72, (float)k); }

float BoxSdf(float2 p, float4 r) {
    float2 c = (r.xy + r.zw) * 0.5, h = (r.zw - r.xy) * 0.5;
    float2 q = abs(p - c) - h;
    return length(max(q, 0)) + min(max(q.x, q.y), 0);
}

// Shadow of the windows in front of this pixel, cast away from the light at L. The further a window is
// in front of what it shadows, the longer and softer the shadow.
float WindowShadow(float2 px, uint layer, float2 L) {
    float sh = 0;
    float reach = gScreen.y * (0.04 + 0.05 * (1 - saturate(gBoltDist)));
    [loop] for (uint j = 0; j < layer && j < gWinCount; j++) {
        float4 r = gWin[j];
        float2 away = (r.xy + r.zw) * 0.5 - L;
        away /= max(length(away), 1.0);
        float gap = (float)min(layer - j, 4u);
        float off = reach * (0.7 + 0.3 * gap);
        float w = (6.0 + 9.0 * gap) * gDpi + off * 0.12;
        float s1 = 1 - smoothstep(-w, w, BoxSdf(px - away * off * 0.5, r));
        float s2 = 1 - smoothstep(-w, w, BoxSdf(px - away * off, r));
        sh = max(sh, max(s1 * 0.85, s2));
    }
    return sh;
}
