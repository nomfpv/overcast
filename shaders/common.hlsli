// Shared constants and helpers. Must match FrameCB in src/weather.h.
cbuffer Frame : register(b0) {
    float2 gScreen; float gTime; float gDt;
    float2 gCursor; float2 gCursorVel;
    float gPaperWhite; float gWind; float gFlash; float gDarkness;
    float gRain; float gRainSpeed; float gRainLength; float gSplashes;
    float gSnow; float gSnowSize; float gBokeh; float gPileMax;
    float gGlass; float gRefraction; float gFog; float gFogRegrow;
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
    float gLyricsMode; float gGlow; float gQuality; float gPadL1;   // gQuality: drop quality 0 standard, 1 high
    float gOpacity; float gShade; float gHaze; float gDropAlpha;
    float gGroundY; float gReflect; float gPadR0; float gPadR1;
};

// How the weather and the lyric layer touch each other (mirrors FxCB in src/weather.h)
cbuffer Fx : register(b3) {
    float2 gBoltPos; float gBoltOn; float gFx;        // bolt light in px, 1 if this monitor shows the bolt, lyric weather amount
    float gScrim; float gSwirl; float gCapMax; float gFrost;
    float gSparkle; float gGhost; float gWetBeads; float gMelt;
    float2 gMaskSize; float gHasLyrics; float gLyricLight;
    float gMusicSill; float3 gLookTint;          // music: kick pulse on the sill ripples; song colour on weather light
    float3 gBoltTint; float gLookPad;            // the song's colour on lightning
    float4 gPulse;                                // music pressure wave: centre px, age s, strength
};

struct Particle { float4 p; float4 v; };   // p: x, y, depth, age   v: vx, vy, state, seed
struct Span { float x0; float x1; float y; uint slot; float originX; float3 pad; };

uint Hash(uint x) {
    x ^= x >> 16; x *= 0x7feb352d; x ^= x >> 15; x *= 0x846ca68b; x ^= x >> 16;
    return x;
}
float Rand(inout uint s) { s = Hash(s); return (s & 0xffffff) / 16777216.0; }

float Noise1(float x) {
    float i = floor(x), f = frac(x);
    float a = (Hash(asuint(i)) & 0xffff) / 65535.0;
    float b = (Hash(asuint(i + 1)) & 0xffff) / 65535.0;
    return lerp(a, b, f * f * (3 - 2 * f));
}

float2 ValueGrad(float2 p) {
    float2 i = floor(p), f = frac(p);
    float2 u = f * f * (3 - 2 * f);
    float a = (Hash(asuint(i.x) * 73856093u ^ asuint(i.y) * 19349663u) & 0xffff) / 65535.0;
    float b = (Hash(asuint(i.x + 1) * 73856093u ^ asuint(i.y) * 19349663u) & 0xffff) / 65535.0;
    float c = (Hash(asuint(i.x) * 73856093u ^ asuint(i.y + 1) * 19349663u) & 0xffff) / 65535.0;
    float d = (Hash(asuint(i.x + 1) * 73856093u ^ asuint(i.y + 1) * 19349663u) & 0xffff) / 65535.0;
    return float2(lerp(a, b, u.x) + (c - a) * u.y * (1 - u.x) + (d - b) * u.x * u.y - 0.5,
                  lerp(a, c, u.y) - 0.5);
}

static const uint kPileScale = 256; // heights buffer stores pixels * 256
