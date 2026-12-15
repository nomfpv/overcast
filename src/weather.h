#pragma once
#include "common.h"
#include "settings.h"
#include "tracker.h"
#include <functional>
#include <future>
#include "glass_sim.h"

// Shared sky state for all monitors: wind, gusts, lightning and smoothed parameters.
struct Strike {
    double time = -100;      // when it began
    int monitor = 0;         // which monitor shows the bolt
    float x = 0.5f;          // horizontal position on that monitor (0..1)
    float distance = 0.5f;   // 0 = overhead, 1 = far away
    uint32_t seed = 1;
    float strength = 1;      // music strikes: tied to how hard the hit was
};

class Sky {
public:
    void Update(const Settings& s, double dt, int monitorCount);
    float Flash(double now) const;            // current lightning illumination
    Settings eff;                              // smoothed settings (presets crossfade)
    float windNow = 0;                         // signed, includes gusts
    float time = 0;
    Strike strike;
    std::function<void(const Strike&)> onStrike;
    double forceStrikeAt = -1;                 // testing: strike at this sky time
    // weather that follows the music (opt-in, Settings::musicWeather)
    float musicRain = 1;                       // rain intensity multiplier
    float musicSwirl = 0;                      // snow swirl pulse on kicks, decays
    float musicSill = 0, musicBass = 0;        // sill ripple and glass-drop pulses on kicks, decay
    float musicFog = 1, musicLight = 1;        // fog-bank density and lyric-light multipliers
    double pulseAt = -100; float pulseStr = 0; // a pressure wave across the pane (drops, hard kicks)
    float shake = 0; int shakeSerial = 0;      // the pane shudders on drops (each monitor applies it once)
    float lookTint[3] = {1, 1, 1}, boltTint[3] = {1, 1, 1};   // the song's colours on the weather's light (eased)
    float lookHaze = 1, lookDark = 1;          // haze and overcast nudged by the song's darkness
private:
    double nextStrike_ = 3;
    Rng rng_;
    float musicEnergy_ = 0, musicGust_ = 0, musicLevel_ = 0, musicSlow_ = 0, musicVocal_ = 0;
    double musicStrikeAt_ = -1; float musicStrikeStrength_ = 0, forcedStrength_ = 0;
    int lastKicks_ = -1, lastDrops_ = -1;
    double musicStrikeAfter_ = 0;
};
extern Sky g_sky;

// Test switches from the command line (snapshot runs): returns def when the flag is absent, 1 for a bare flag.
float TestArg(const wchar_t* name, float def);

// Constant buffer shared by every weather shader (mirrors shaders/common.hlsli).
struct FrameCB {
    float screen[2]; float time; float dt;
    float cursor[2]; float cursorVel[2];
    float paperWhite; float wind; float flash; float darkness;
    float rainAmount; float rainSpeed; float rainLength; float splashes;
    float snowAmount; float snowSize; float bokeh; float pileMax;
    float glassAmount; float refraction; float fog; float fogRegrow;
    float vignette; uint32_t spanCount; uint32_t rainActive; uint32_t snowActive;
    float focusRect[4];
    float cursorActive; float roofs; float boltAge; float boltDist;
    uint32_t frame; uint32_t cols; float captureValid; float dpi;
};

struct GlassCB {
    float contact, ior, lensK, specular;
    float rimDark, dispersion, dropLod, mist;
    float innerFog, fogGlow, dirt, focus;
    float refog, edgeGlow, support, irregular;
    float lyricsMode, glow, quality, pad1;   // lyricsMode: 0 none, 1 behind the glass, 2 in front
    float opacity, shade, haze, dropAlpha; // particle opacity, drop depth shading, air haze, drop coverage
    float groundY, reflect, pad2, pad3;    // wet sill: its near edge (top of the taskbar) and strength
};

// How the weather and the lyric layer touch each other (mirrors cbuffer Fx in shaders/common.hlsli).
struct FxCB {
    float boltPos[2]; float boltOn; float fx;
    float scrim, swirl, capMax, frost;
    float sparkle, ghost, wetBeads, melt;
    float maskSize[2]; float hasLyrics; float lyricLight;
    float musicSill, lookTint[3];     // song look: tint of the weather's own light
    float boltTint[3], lookPad;        // and a stronger one for lightning
    float pulse[4];                    // pressure wave: centre x, y in px, age in s, strength
};

struct GpuParticle { float p[4]; float v[4]; };
struct GpuSpan { float x0, x1, y; uint32_t slot; float originX; float pad[3]; };
struct GpuDrop { float x, y, r, stretch; float vx, vy, kind, pad; }; // kind: 0 dome, 1 erase capsule
struct GpuSegment { float ax, ay, bx, by; float width, glow, pad0, pad1; };

struct DesktopCapture;

// Weather renderer for one monitor.
class Weather {
public:
    bool Init(int width, int height, RECT monitorRect, RECT workRect, float dpiScale, int index);
    void Frame(ID3D11RenderTargetView* target, DesktopCapture* cap, WindowTracker& tracker,
               float paperWhite, double dt, POINT cursor, ID3D11ShaderResourceView* lyrics = nullptr,
               float glow = 0.6f, bool lyricsBehindGlass = true,
               ID3D11ShaderResourceView* letters = nullptr);   // letters: the sharp letters alone (collisions, caps)
    RECT monitorRect{}, workRect{};
    int index = 0;
    void ProfBegin();                 // GPU timestamps: call before the desktop capture, then ProfMark(0) after it
    void ProfMark(int pass);
    void ProfEnd();                   // after the last GPU work of the frame (ring copy), before Present
private:
    void BuildBolt();
    int w_ = 0, h_ = 0;
    float dpi_ = 1;
    uint32_t frame_ = 0;
    Rng rng_;

    ComPtr<ID3D11Buffer> cb_, glassCb_;
    ComPtr<ID3D11Buffer> rainBuf_, snowBuf_, debrisBuf_, heightBuf_, spanBuf_, dropBuf_, stampBuf_, boltBuf_;
    ComPtr<ID3D11UnorderedAccessView> rainUav_, snowUav_, debrisUav_, heightUav_;
    ComPtr<ID3D11ShaderResourceView> rainSrv_, snowSrv_, debrisSrv_, heightSrv_, spanSrv_, dropSrv_, stampSrv_, boltSrv_;
    ComPtr<ID3D11Texture2D> fieldTex_, fogTex_[2];
    ComPtr<ID3D11ShaderResourceView> fieldSrv_, fogSrv_[2];
    ComPtr<ID3D11RenderTargetView> fieldRtv_, fogRtv_[2];
    int fogCur_ = 0;
    int fieldQuality_ = -1;
    double simTime_ = 0;              // --fixed-step: glass sim time           // drop quality the water field texture was made for
    // lyrics: desktop + lyrics flattened (so the glass refracts them), and a soft bloom of the lyrics
    ComPtr<ID3D11Texture2D> sceneTex_, bloomTex_[2];
    ComPtr<ID3D11ShaderResourceView> sceneSrv_, bloomSrv_[2];
    ComPtr<ID3D11RenderTargetView> sceneRtv_, bloomRtv_[2];
    ComPtr<ID3D11Buffer> blurCb_;
    // lyrics as a physical object: quarter-res light/occupancy mask (mipped), snow caps (ping-pong),
    // snow deposits, light shafts, the bolt for reflections, the light centre of the words
    bool FxInit();
    ComPtr<ID3D11Texture2D> maskTex_, capTex_[2], shaftTex_, boltTex_;
    ComPtr<ID3D11ShaderResourceView> maskSrv_, capSrv_[2], shaftSrv_, boltTexSrv_, depositSrv_, centroidSrv_;
    ComPtr<ID3D11RenderTargetView> maskRtv_, shaftRtv_, boltRtv_;
    ComPtr<ID3D11UnorderedAccessView> capUav_[2], depositUav_, centroidUav_;
    ComPtr<ID3D11Buffer> depositBuf_, centroidBuf_, fxCb_;
    int capCur_ = 0, qw_ = 0, qh_ = 0;
    bool fxReady_ = false, boltDrawn_ = false;
    // GPU timing for snapshot runs (timestamp queries, read a few frames late)
    static constexpr int kProf = 11;   // per-pass GPU timing: capture, lyric layer, sim, field+fog, lyric scene, shafts+bolt, composite, piles, rain, snow
    ComPtr<ID3D11Query> tDisjoint_[4], tStamp_[4][kProf + 1];
    int tFrame_ = 0, tCount_ = 0, tk_ = 0;
    bool profLyrics_ = false; float profLw_ = 0;
    double tSum_ = 0, tPass_[kProf] = {};
    GlassSim glass_;
    int shakeSeen_ = 0;
    float lastWater_ = -1;            // water-on-glass amount last frame, to thin the pane when it goes down
    std::future<void> stepJob_;       // declared after glass_: destroyed first, so it waits for a running step
    double stepMs_ = 0;
    int stepN_ = 0;
    ComPtr<ID3D11ShaderResourceView> blackSrv_;
    ComPtr<ID3D11Texture2D> blackTex_;
    ComPtr<ID3D11BlendState> blendMin_;

    std::vector<GpuSegment> bolt_;
    double boltBuiltFor_ = -1;
    float boltLight_[2] = {};       // where the bolt's light comes from (weighted middle of its segments), px
    int cols_ = 0;
    POINT lastCursor_{};
    std::vector<ShedEvent> pendingSheds_;
};

constexpr int kMaxRain = 40000;
constexpr int kMaxSnow = 24000;
constexpr int kMaxDebris = 4096;
constexpr int kMaxDropInst = 16384;
constexpr int kMaxStamps = 8192;
constexpr int kMaxBolt = 512;
