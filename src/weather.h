#pragma once
#include "common.h"
#include "settings.h"
#include "tracker.h"
#include <functional>
#include <future>
#include "glass_sim.h"
#include "fluid.h"
#include <array>
#include "snowman.h"

// Shared sky state for all monitors: wind, gusts, lightning and smoothed parameters.
struct Strike {
    double time = -100;      // when it began
    int monitor = 0;         // which monitor shows the bolt
    float x = 0.5f;          // horizontal position on that monitor (0..1)
    float distance = 0.5f;   // 0 = overhead, 1 = far away
    uint32_t seed = 1;
    float strength = 1;      // music strikes: tied to how hard the hit was
    double vx = 0, vy = 0, vAt = -100;   // where its light is, in virtual-desktop px (set by the monitor that draws it)
};

class Sky {
public:
    void Update(const Settings& s, double dt, int monitorCount);
    float Flash(double now) const;            // current lightning illumination
    Settings eff;                              // smoothed settings (presets crossfade)
    float windNow = 0;                         // signed, includes gusts
    double time = 0;                           // double: never freezes after 18 hours at 280 Hz
    bool hasSnowLedges = false;                // snow is falling or still lies on the ledges: gates icon scans, icicles, snow bursts
    float snowWet = 0;                         // 0 = dry snow, 1 = rain-soaked slush (drives snow->rain melt animation)
    double rainPhase = 0;                      // integrated phase for letter beads (no strobe on rain changes)
    double hazeOff = 0;                        // integrated wind advection for haze banks (no jump at wind == 0)
    float frostPrev = 0, frostMelt = 0;        // frost thawing pulse -> spawns meltwater runners on the glass
    Strike strike;
    std::function<void(const Strike&)> onStrike;
    double forceStrikeAt = -1;                 // testing: strike at this sky time
    // weather that follows the music (opt-in, Settings::musicWeather)
    float musicRain = 1;                       // rain intensity multiplier
    float musicSwirl = 0;                      // snow swirl pulse on kicks, decays
    float musicSill = 0, musicBass = 0;        // sill ripple and glass-drop pulses on kicks, decay
    float musicFog = 1, musicLight = 1;        // fog-bank density and lyric-light multipliers
    double pulseAt = -100; float pulseStr = 0; // a pressure wave across the pane (drops, hard kicks)
    int squeegeeSerial = 0;                    // hotkey: a blade sweeps the pane clear, left to right
    double stormUntil = -1;                    // hotkey: a summoned thunderstorm rolls over the preset until then
    int clearSerial = 0;                       // hotkey: wipe the drops and fog off the glass (each monitor applies it once)
    float shake = 0; int shakeSerial = 0;      // the pane shudders on drops (each monitor applies it once)
    float lookTint[3] = {1, 1, 1}, boltTint[3] = {1, 1, 1};   // the song's colours on the weather's light (eased)
    float lookHaze = 1, lookDark = 1;          // haze and overcast nudged by the song's darkness
    // the sun after a storm, fog that burns off, time of day
    float sunBreak = 0;                        // 0..1: the sun breaking through when a steady rain has stopped (Settings::sunAuto)
    float fogLift = 0;                         // 0..1: how far the ground fog has burnt off
    float dayElev = 45;                        // degrees: the sun's height at the user's place and time
    float daylight = 1;                        // 1 by day .. 0 at night (always 1 while the time of day is off)
    float nightK = 0, twilightK = 0;           // how dark it is, how much of a sunrise or sunset it is
    bool morning = true;                       // before solar noon
    float dayTint[3] = {1, 1, 1};              // colour of the weather's light by time of day (eased)
    float beat = 0; int beatCount = 0;         // the kick drum for the snowmen: jumps on each kick, decays (any music)
private:
    double lastSnowAt_ = -1e9;
    double nextStrike_ = 3;
    Rng rng_;
    float musicEnergy_ = 0, musicGust_ = 0, musicLevel_ = 0, musicSlow_ = 0, musicVocal_ = 0;
    double musicStrikeAt_ = -1; float musicStrikeStrength_ = 0, forcedStrength_ = 0;
    int lastKicks_ = -1, lastDrops_ = -1;
    double musicStrikeAfter_ = 0;
    float wetMemory_ = 0;                      // how hard it rained lately (fades over minutes once dry)
    double nextSolar_ = 0; float solarElev_ = 45; bool solarMorning_ = true;
    double frontPhase_ = 0;                    // rolling storm front cycle (0..1)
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
    float glassAmount; float refraction; float snowWet; float rainPhase;
    float vignette; uint32_t spanCount; uint32_t rainActive; uint32_t snowActive;
    float focusRect[4];
    float cursorActive; float roofs; float boltAge; float boltDist;
    uint32_t frame; uint32_t cols; float captureValid; float dpi;
};
static_assert(sizeof(FrameCB) % 16 == 0);

// Growing frost and breath fog (mirrors cbuffer Ice in shaders/ice.hlsli).
struct IceCB {
    float seg[4];
    float radius, breathOn, frost, tick;
    float dt, reach, wipe, vis;
    uint32_t step; float breathVis, cursorOn, pad;
};
static_assert(sizeof(IceCB) % 16 == 0);

struct GlassCB {
    float contact, ior, lensK, specular;
    float rimDark, dispersion, dropLod, mist;
    float innerFog, fogGlow, dirt, focus;
    float refog, edgeGlow, support, irregular;
    float lyricsMode, glow, quality, hazeOff;  // lyricsMode: 0 none, 1 behind the glass, 2 in front
    float opacity, shade, haze, dropAlpha;     // particle opacity, drop depth shading, air haze, drop coverage
    float groundY, reflect, scoopHover, showInCap;   // wet sill, snow scoop hover, show-in-capture guard
    float reflectK, parallax[2], hdrPeak;            // reflection strength, cursor depth parallax & HDR peak headroom
    float hdrPeakAbs, hdrFullAbs, hdrOn, oled;       // the panel's peak and full-frame white in scRGB units (0 = unknown)
};
static_assert(sizeof(GlassCB) % 16 == 0);

// How the weather and the lyric layer touch each other (mirrors cbuffer Fx in shaders/common.hlsli).
struct FxCB {
    float boltPos[2]; float boltOn; float fx;
    float scrim, swirl, capMax, frost;
    float sparkle, ghost, wetBeads, melt;
    float maskSize[2]; float hasLyrics; float lyricLight;
    float musicSill, lookTint[3];     // song look: tint of the weather's own light
    float boltTint[3], keepPiles;      // and a stronger one for lightning; keepPiles: the cursor leaves drifts alone (snowmen)
    float pulse[4];                    // pressure wave: centre x, y in px, age in s, strength
};
static_assert(sizeof(FxCB) % 16 == 0);

constexpr int kMaxWinRects = 32;
// Visible windows on a monitor, front to back (mirrors cbuffer Win in shaders/common.hlsli).
struct WinCB {
    uint32_t count = 0; float shadow = 0, depth = 0, foggedLyrics = 0;
    float rect[kMaxWinRects][4];
    float sandwich, pad[3];   // 3D storm depth: far rain and snow go behind the front window
};
static_assert(sizeof(WinCB) % 16 == 0);

// Hail, sun after a storm, ground fog, time of day (mirrors cbuffer Sky in shaders/sky.hlsli).
struct SkyCB {
    float sunPx[2]; float sun, sunHeight;
    float rainbow, glint, flare, fog;
    float fogWarm, night, twilight, fogOff;
    float nightCol[3]; float morning;
    float hailAmt, hailSize; uint32_t hailActive; float clouds;
    float sunCol[3]; float aurora;
    float ambilight, monX, monY, sunPulse;   // monX/Y: this monitor's place on the virtual desktop (clouds, fog and aurora run across bezels); sunPulse: the music in the light
    float ambiRect[4];
    float occRect[4];                        // the sun's occlusion map covers this px rect (x0, y0, x1, y1): the screen and the way to the sun
    float rayDark, motes, burst, antisolar;  // god rays: shade between the beams, dust in them, the sun's star, the beams meeting opposite
    float sunThetaCenter, sunHalfSpan, sunRMax, penumbraScale;   // polar transmittance sector & PCSS penumbra scale
    float cloudSigma, nearSigma, nearDecay, sunBreak;            // Beer-Lambert optical depths & dense-cloud gap carve
};
static_assert(sizeof(SkyCB) % 16 == 0);

// Snowball splats stuck to the glass pane (mirrors cbuffer Splat in shaders/composite.hlsl).
struct SnowSplat { float x, y, r, age, life, aspect, angle; uint32_t seed; };
struct SplatCB {
    uint32_t count; float pad[3];
    float pos[8][4];
    float meta[8][4];
};
static_assert(sizeof(SplatCB) % 16 == 0);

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
               ID3D11ShaderResourceView* letters = nullptr, const Settings* overrideSettings = nullptr, bool hdrActive = false);   // letters: the sharp letters alone (collisions, caps)
    void AddSplat(float x, float y, float r);   // snowball splat on this monitor's glass pane (monitor px)
    RECT monitorRect{}, workRect{};
    int index = 0;
    void ProfBegin();                 // GPU timestamps: call before the desktop capture, then ProfMark(0) after it
    void ProfMark(int pass);
    void ProfEnd();                   // after the last GPU work of the frame (ring copy), before Present
    // snow piles for the snowmen: a CPU copy read back a few frames late (with our own later edits re-applied),
    // and the edits and bursts to apply next frame (monitor px)
    float PileAt(uint32_t slot, float originX, float x) const;
    bool PilesKnown() const { return !pileCpu_.empty(); }
    bool wantPiles = false;           // set by the snowmen while there is anything to read the piles for
    std::vector<SnowEdit> edits;
    std::vector<SnowBurst> bursts;
    int Width() const { return w_; }
    int Height() const { return h_; }
private:
    void ApplyEditCpu(const SnowEdit& e);
    void ReadPiles();
    ComPtr<ID3D11Buffer> pileStage_[3];
    uint32_t pileStageFrame_[3] = {};
    bool pileStageBusy_[3] = {};
    int pileStageNext_ = 0;
    std::vector<int> pileCpu_;
    uint32_t pileCpuFrame_ = 0;
    struct AppliedEdit { uint32_t frame; SnowEdit e; };
    std::vector<AppliedEdit> recentEdits_;
    ComPtr<ID3D11Buffer> editBuf_, burstBuf_, smBuf_;
    ComPtr<ID3D11ShaderResourceView> editSrv_, burstSrv_, smSrv_;
    std::vector<GpuSnowman> smInst_;
    void BuildBolt();
    int w_ = 0, h_ = 0;
    float dpi_ = 1;
    uint32_t frame_ = 0;
    Rng rng_;

    ComPtr<ID3D11Buffer> winCb_, splatCb_;
    std::vector<SnowSplat> splats_;
    std::vector<std::array<float, 4>> pendingSplash_;
    bool pileWork_ = true;
    int squeegeeSeen_ = 0; double squeegeeAt_ = -1; float squeegeeX_ = 0;
    ComPtr<ID3D11Texture2D> frostTex_[2]; ComPtr<ID3D11ShaderResourceView> frostSrv_[2]; ComPtr<ID3D11RenderTargetView> frostRtv_[2];
    float frostBakedReach_ = -1;
    // god rays: half-res 2-channel occlusion (R clouds, G lyrics+leaves) and 1024x128 polar transmittance
    ComPtr<ID3D11Texture2D> sunOccTex_, sunPolarRaw_, sunPolarTex_;
    ComPtr<ID3D11ShaderResourceView> sunOccSrv_, sunPolarRawSrv_, sunPolarSrv_;
    ComPtr<ID3D11UnorderedAccessView> sunPolarRawUav_, sunPolarUav_;
    ComPtr<ID3D11RenderTargetView> sunOccRtv_;
    int sunOccW_ = 0, sunOccH_ = 0;
    FluidWind fluid_; ComPtr<ID3D11Texture2D> fluidTex_; ComPtr<ID3D11ShaderResourceView> fluidSrv_;
    double fluidBolt_ = -1, fluidPulse_ = -1; bool fluidZeroed_ = false;
    RECT fluidFg_{}; bool fluidFgInit_ = false;
    uint32_t sungSeen_ = 0;   // Fogged Glass: words sung onto the pane shed drops   // the front window last frame: dragging it pushes the air
    float panelPeakNits_ = 0, panelFullNits_ = 0; bool panelOled_ = false;
public:
    void SetPanel(float peak, float full, bool oled) { panelPeakNits_ = peak; panelFullNits_ = full; panelOled_ = oled; }
private:          // piles to settle and draw this frame
    double debrisUntil_ = 0;        // the debris pass runs until this sky time after the last burst   // AddSplat splashes, applied after the glass step joins
    double thunderFor_ = -1, thunderAt_ = -1;   // thunder shaking the pane: which strike was seen, when its sound arrives
    float thunderStr_ = 0, thunderKick_ = 0;
    ComPtr<ID3D11Buffer> cb_, glassCb_, shedCb_;
    ComPtr<ID3D11Buffer> skyCb_, hailBuf_;
    ComPtr<ID3D11Buffer> leafBuf_, leafCb_; ComPtr<ID3D11ShaderResourceView> leafSrv_; ComPtr<ID3D11UnorderedAccessView> leafUav_; int leafDrain_ = 0;                    // hail, sun, fog, time of day
    ComPtr<ID3D11ShaderResourceView> hailSrv_;
    ComPtr<ID3D11UnorderedAccessView> hailUav_;
    float hailDrain_ = 0;                                     // seconds left to let the last hail fall and melt after it stops
    ComPtr<ID3D11Buffer> rainBuf_, snowBuf_, debrisBuf_, heightBuf_, pileSmoothBuf_, spanBuf_, dropBuf_, stampBuf_, boltBuf_;
    ComPtr<ID3D11UnorderedAccessView> rainUav_, snowUav_, debrisUav_, heightUav_, pileSmoothUav_;
    ComPtr<ID3D11ShaderResourceView> rainSrv_, snowSrv_, debrisSrv_, heightSrv_, pileSmoothSrv_, spanSrv_, dropSrv_, stampSrv_, boltSrv_;
    ComPtr<ID3D11Texture2D> fieldTex_, fogTex_[2];
    ComPtr<ID3D11ShaderResourceView> fieldSrv_, fogSrv_[2];
    ComPtr<ID3D11RenderTargetView> fieldRtv_, fogRtv_[2];
    int fogCur_ = 0;
    // half-res + temporal atmosphere buffers (lazily created when halfResAtmo is on)
    ComPtr<ID3D11Texture2D> atmoTex_[2], atmoScratchTex_;
    ComPtr<ID3D11ShaderResourceView> atmoSrv_[2], atmoScratchSrv_;
    ComPtr<ID3D11RenderTargetView> atmoRtv_[2], atmoScratchRtv_;
    int atmoCur_ = 0;
    bool atmoWarm_ = false;
    // frost that grows in and breath fog: a coarse grid, stepped a few times a second (see shaders/ice.hlsli)
    ComPtr<ID3D11Texture2D> iceTex_[2];
    ComPtr<ID3D11ShaderResourceView> iceSrv_[2];
    ComPtr<ID3D11RenderTargetView> iceRtv_[2];
    ComPtr<ID3D11Buffer> iceCb_;
    int iceCur_ = 0, iceW_ = 0, iceH_ = 0;
    uint32_t iceStep_ = 0;
    float iceTail_ = 0, coldTime_ = 0, iceAcc_ = 0, breathT_ = 0;   // s of ice still on the pane after the cold ends, s of cold so far, growth timer, s of breath left
    bool iceFresh_ = true;
    int fieldQuality_ = 0;
    double simTime_ = 0;              // --fixed-step: glass sim time
    int rainDrain_ = 0, snowDrain_ = 0;
    bool lastCursorInit_ = false;
    float parallax_[2] = {0, 0};      // smoothly damped depth-parallax offset in px
    double nextPileRead_ = 0;
    std::vector<GpuSpan> spans_;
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
    static constexpr int kProf = 14;   // per-pass GPU timing: capture, lyric layer, sim, field+fog, lyric scene, shafts+bolt, composite, piles, rain, snow, hail, sky
    static constexpr int kProfRing = 4;   // frames of timestamp queries in flight
    ComPtr<ID3D11Query> tDisjoint_[kProfRing], tStamp_[kProfRing][kProf + 1];
    int tFrame_ = 0, tCount_ = 0, tk_ = 0;
    bool profLyrics_ = false; float profLw_ = 0;
    double tSum_ = 0, tPass_[kProf] = {};
    GlassSim glass_;
    int shakeSeen_ = 0, clearSeen_ = 0;
    float lastWater_ = -1;            // water-on-glass amount last frame, to thin the pane when it goes down
    std::future<void> stepJob_;       // declared after glass_: destroyed first, so it waits for a running step
    double stepMs_ = 0;
    int stepN_ = 0;
    ComPtr<ID3D11ShaderResourceView> blackSrv_;
    // letters to dust: a ring of fine particles (kinetic::Shatter events spawn them from the letter pixels)
    ComPtr<ID3D11Buffer> fragBuf_, fragCb_;
    ComPtr<ID3D11ShaderResourceView> fragSrv_;
    ComPtr<ID3D11UnorderedAccessView> fragUav_;
    uint32_t fragCursor_ = 0;
    int fragLive_ = 0;                // frames the particles can still be alive for (0 = skip the passes)
    ComPtr<ID3D11Texture2D> blackTex_;
    ComPtr<ID3D11BlendState> blendMin_;

    std::vector<GpuSegment> bolt_;
    double boltBuiltFor_ = -1;
    float boltLight_[2] = {};       // where the bolt's light comes from (weighted middle of its segments), px
    int cols_ = 0;
    POINT lastCursor_{};
    std::vector<ShedEvent> pendingSheds_;
};

constexpr int kMaxHail = 8192;
constexpr int kMaxLeaves = 1024;
constexpr int kMaxRain = 40000;
constexpr int kMaxSnow = 24000;
constexpr int kMaxDebris = 4096;
constexpr int kMaxFrag = 4096;       // letters-to-dust particles
constexpr int kMaxDropInst = 16384;
constexpr int kMaxStamps = 8192;
constexpr int kMaxBolt = 2048;
constexpr int kMaxSnowEdits = 64;
constexpr int kMaxSnowBursts = 64;
constexpr int kMaxSnowmen = 32;
