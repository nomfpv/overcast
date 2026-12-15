#include "weather.h"
#include "gpu.h"
#include "capture.h"
#include "analyzer.h"
#include "kinetic.h"
#include <shellapi.h>

Sky g_sky;
extern bool g_snapshotMode;

float TestArg(const wchar_t* name, float def) {
    int argc = 0;
    wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    float v = def;
    for (int i = 1; i < argc; i++) {
        if (wcscmp(argv[i], name) != 0) continue;
        v = (i + 1 < argc && argv[i + 1][0] != L'-') ? (float)_wtof(argv[i + 1]) : 1.0f;
        break;
    }
    LocalFree(argv);
    return v;
}

// ---------------------------------------------------------------- sky

void Sky::Update(const Settings& s, double dt, int monitorCount) {
    time += (float)dt;
    // Crossfade every parameter so preset changes roll in like real weather.
    eff.EaseWeather(s, (float)dt);
    eff.windowsAreRoofs = s.windowsAreRoofs; eff.keepFocusClear = s.keepFocusClear; eff.cursorInteracts = s.cursorInteracts;
    eff.lyricWeather = s.lyricWeather; eff.lyricScrim = s.lyricScrim; eff.musicWeather = s.musicWeather;
    // snapshot test overrides
    static const float lwArg = TestArg(L"--lyric-weather", -1), scArg = TestArg(L"--lyric-scrim", -1);
    static const bool fakeMusic = TestArg(L"--fake-music", 0) > 0;
    static const float mwArg = TestArg(L"--music-weather", fakeMusic ? 1.0f : -1.0f);
    if (lwArg >= 0) eff.lyricWeather = lwArg;
    if (scArg >= 0) eff.lyricScrim = scArg;
    if (mwArg >= 0) eff.musicWeather = mwArg;

    // The music. Everything is a small, smoothed modulation of what the weather already does, scaled by the
    // master, each effect's own amount and viewability, and it is still when nothing plays (silence -> 0).
    // Loud parts are judged in absolute terms (the song's level and its ~3 s section energy together), so a
    // calm song stays nearly still and a hard chorus is clearly alive.
    eff.mwRain = s.mwRain; eff.mwWind = s.mwWind; eff.mwLightning = s.mwLightning; eff.mwSnow = s.mwSnow;
    eff.mwDrops = s.mwDrops; eff.mwFog = s.mwFog; eff.mwSill = s.mwSill; eff.mwLight = s.mwLight;
    eff.dropQuality = s.dropQuality; eff.mwLook = s.mwLook;
    static const float lkArg = TestArg(L"--song-look", -1);
    if (lkArg >= 0) eff.mwLook = lkArg;
    static const float dqArg = TestArg(L"--drop-quality", -1);
    if (dqArg >= 0) eff.dropQuality = (int)dqArg;
    static const float mpArg = TestArg(L"--music-preset", -1);
    if (mpArg >= 0) eff.MusicPreset((int)mpArg);
    const float fdt = (float)dt;
    musicSwirl *= std::exp(-fdt * 2.5f);
    musicSill *= std::exp(-fdt * 5.0f);
    musicBass *= std::exp(-fdt * 3.0f);
    MusicState ms;
    bool have = false;
    if (eff.musicWeather > 0.01f || eff.mwLook > 0.01f) {
        if (fakeMusic) {   // a steady 120 bpm beat, an energy wave and a drop every 12 s, for snapshot tests
            ms.kicks = (int)(time * 2); ms.kick = std::exp(-(time * 2 - std::floor(time * 2)) * 7);
            ms.sectionEnergy = 0.5f + 0.45f * std::sin(time * 0.5f); ms.total = 0.6f + 0.3f * std::sin(time * 0.5f); ms.silence = 0;
            ms.low = ms.kick; ms.vocal = 0.5f + 0.5f * std::sin(time * 3.1f); ms.drops = (int)(time / 12);
        } else if (kinetic::demo::Active()) {
            ms = kinetic::demo::Music();           // --demo: the built-in song's own music
        } else {
            ms = analyzer::State(NowSeconds());   // a second call in the same frame only re-reads (dt ~ 0)
        }
        have = true;
    }
    const float m = have ? eff.musicWeather * (1 - ms.silence) * (1 - 0.8f * Clamp01(eff.clarity)) : 0.0f;
    // loudness on an absolute-ish scale: 0 in a quiet verse, ~1 in a full chorus
    float level = Clamp01(ms.total * 0.6f + ms.sectionEnergy * 0.6f - 0.35f);
    musicLevel_ = Approach(musicLevel_, have ? level : 0.0f, 1.0f, fdt);          // ~1 s: swells, not beats
    musicSlow_ = Approach(musicSlow_, have ? level : 0.0f, 0.25f, fdt);           // ~4 s: fog breathing
    // a touch drier in a quiet verse and heavier in the chorus at low amounts; at full show a breakdown almost
    // stops the rain and a chorus pours
    const float rw = m * eff.mwRain;
    musicRain = 1 + rw * (musicLevel_ - 0.25f) * Lerp(1.0f, 2.6f, Clamp01(eff.mwRain));
    musicRain = std::clamp(musicRain, Lerp(0.85f, 0.3f, Clamp01(rw)), Lerp(1.6f, 2.4f, Clamp01(rw)));
    musicGust_ = Approach(musicGust_, m * eff.mwWind * (musicLevel_ * 1.5f + ms.drop * 1.2f), 1.5f, fdt);
    musicFog = std::clamp(1 + m * eff.mwFog * (musicSlow_ - 0.15f) * 1.2f, 0.85f, 1.8f);
    musicVocal_ = Approach(musicVocal_, have ? ms.vocal * level : 0.0f, 6.0f, fdt);
    musicLight = 1 + m * eff.mwLight * musicVocal_ * 0.9f;                         // the sung word brightens its own light
    if (have && ms.kicks != lastKicks_) {
        if (lastKicks_ >= 0) {
            float hit = ms.kick * (0.3f + 0.7f * level);                             // a soft kick in a calm song barely counts
            musicSwirl = std::max(musicSwirl, hit * m * eff.mwSnow);
            musicSill = std::max(musicSill, hit * m * eff.mwSill);
            musicBass = std::max(musicBass, hit * m * eff.mwDrops);
            // a hard kick in a loud part sends a small wave through the pane (musical and up, never faster than ~2/s)
            if (hit > 0.7f && level > 0.6f && eff.mwDrops >= 0.45f && time - pulseAt > 0.45) {
                pulseAt = time; pulseStr = hit * m * (eff.mwDrops - 0.35f) * 0.7f;
            }
            // a hard hit in a loud part can bring a strike, but never closer than the minimum spacing
            if (hit > 0.8f && level > 0.75f && eff.mwLightning > 0.5f && eff.storm > 0.02f && time > musicStrikeAfter_) {
                musicStrikeAt_ = time; musicStrikeStrength_ = hit;
            }
        }
        lastKicks_ = ms.kicks;
    }
    if (have && lastDrops_ >= 0 && ms.drops > lastDrops_) {
        // the drop: a big pressure wave, the pane shudders, a gust drives the rain sideways
        float dropFx = m * std::max(eff.mwDrops, eff.mwSill);
        if (dropFx > 0.05f) {
            pulseAt = time; pulseStr = std::min(1.0f, dropFx * 1.2f);
            shake = dropFx; shakeSerial++;
            musicGust_ += m * eff.mwWind * 1.6f;
            LOG("music: drop wave %.2f", pulseStr);
        }
    }
    if (have && ms.drops != lastDrops_) {
        if (lastDrops_ >= 0 && eff.storm > 0.02f && eff.mwLightning > 0.01f && time > musicStrikeAfter_ && m > 0.05f) {
            musicStrikeAt_ = time; musicStrikeStrength_ = 0.6f + 0.4f * level;
        }
        lastDrops_ = ms.drops;
    }
    if (musicStrikeAt_ >= 0 && m * eff.mwLightning > 0.01f) {
        forceStrikeAt = musicStrikeAt_;
        forcedStrength_ = musicStrikeStrength_ * Clamp01(0.4f + eff.mwLightning);
        musicStrikeAfter_ = time + Lerp(25.0f, 6.0f, eff.mwLightning);   // never a strobe: at least 6 s apart
        LOG("music: strike at %.2f s, strength %.2f", time, forcedStrength_);
    }
    musicStrikeAt_ = -1;
    // The song's look: its palette, warmth and darkness grade the weather's own light (lightning, the glow in
    // fog banks, the sky in the sill, rim light on rain and snow). Only weather light is tinted, never the
    // desktop; it eases over seconds at a song change and fades out when nothing plays.
    {
        kinetic::SongLook lk = kinetic::CurrentLook();
        float playing = have ? (1 - ms.silence) : 0.0f;
        float a = Clamp01(eff.mwLook) * playing * (1 - 0.8f * Clamp01(eff.clarity));
        // the accent at equal brightness, its saturation held back so it reads as a grade, not a gel
        float ac[3] = {lk.accent[0], lk.accent[1], lk.accent[2]};
        float lum = std::max(0.2126f * ac[0] + 0.7152f * ac[1] + 0.0722f * ac[2], 1e-3f);
        float warm = (lk.warmth - 0.5f) * 2;   // -1 cool .. 1 warm
        float temp[3] = {1 + 0.08f * warm, 1.0f, 1 - 0.10f * warm};
        float k = 1 - std::exp(-fdt * 0.6f);  // a song change rolls in over a few seconds
        for (int i = 0; i < 3; i++) {
            float hue = std::clamp(ac[i] / lum, 0.3f, 2.0f);
            float t = Lerp(1.0f, Lerp(1.0f, hue, 0.3f) * temp[i], a);
            float b = Lerp(1.0f, Lerp(1.0f, hue, 0.55f) * temp[i], a);
            lookTint[i] += (t - lookTint[i]) * k;
            boltTint[i] += (b - boltTint[i]) * k;
        }
        float dark = (lk.darkness - 0.5f) * 2;  // -1 bright cover .. 1 dark cover
        lookHaze += (1 + 0.35f * dark * a - lookHaze) * k;
        lookDark += (1 + 0.30f * dark * a - lookDark) * k;
    }
    static double logAt = 0;
    if (g_snapshotMode && have && time >= logAt) {
        logAt = time + 0.5;
        LOG("music: level %.2f slow %.2f | rain x%.2f gust %.2f fog x%.2f swirl %.2f sill %.2f bass %.2f light x%.2f | m %.2f",
            musicLevel_, musicSlow_, musicRain, musicGust_, musicFog, musicSwirl, musicSill, musicBass, musicLight, m);
        LOG("look: tint %.2f %.2f %.2f bolt %.2f %.2f %.2f haze x%.2f dark x%.2f (%s)", lookTint[0], lookTint[1], lookTint[2], boltTint[0], boltTint[1], boltTint[2], lookHaze, lookDark, kinetic::CurrentLook().direction);
    }
    // Gusts: layered slow noise, stronger with the gust setting.
    auto n = [](float x) { return std::sin(x) * 0.5f + std::sin(x * 2.31f + 1.7f) * 0.3f + std::sin(x * 5.13f + 0.3f) * 0.2f; };
    float gust = std::max(0.0f, n(time * 0.23f)) * eff.gusts;
    windNow = eff.wind * (1.0f + gust * 1.6f + musicGust_) + n(time * 0.7f + 11) * 0.08f * eff.gusts;

    // Lightning: random strikes, more frequent with the storm setting.
    bool forced = forceStrikeAt > 0 && time >= forceStrikeAt;
    if (forced) { forceStrikeAt = -1; nextStrike_ = time; }
    if ((eff.storm > 0.02f || forced) && time >= nextStrike_) {
        strike.time = time;
        strike.monitor = monitorCount > 0 ? (int)(rng_.Next() % (uint32_t)monitorCount) : 0;
        strike.x = rng_.Range(0.1f, 0.9f);
        strike.distance = forced ? 0.15f : std::pow(rng_.F(), 0.8f);
        if (forced) strike.monitor = 0;
        strike.seed = rng_.Next();
        strike.strength = 1;
        if (forced && forcedStrength_ > 0) { strike.strength = forcedStrength_; strike.distance = Lerp(0.6f, 0.1f, forcedStrength_); }
        forcedStrength_ = 0;
        if (onStrike) onStrike(strike);
        float mean = Lerp(45.0f, 5.0f, eff.storm);
        nextStrike_ = time + mean * (0.35f + rng_.F() * 1.3f);
    } else if (eff.storm <= 0.02f) {
        nextStrike_ = std::max(nextStrike_, (double)time + 2);
    }
}

float Sky::Flash(double now) const {
    float t = (float)(now - strike.time);
    if (t < 0 || t > 2.0f) return 0;
    // A real strike flickers: a main flash, then return strokes.
    uint32_t s = strike.seed;
    auto pulse = [](float t, float at, float len) { float x = (t - at) / len; return x < 0 || x > 1 ? 0.0f : std::exp(-x * 5.0f) * (1 - x); };
    float f = pulse(t, 0.0f, 0.35f) + 0.7f * pulse(t, 0.09f + (s & 7) * 0.012f, 0.25f) +
              0.5f * pulse(t, 0.25f + ((s >> 3) & 7) * 0.03f, 0.5f) + ((s >> 6) & 1) * 0.35f * pulse(t, 0.6f, 0.8f);
    float closeness = 1.0f - strike.distance * 0.75f;
    return f * closeness * strike.strength * eff.lightning * Lerp(1.0f, 0.45f, eff.clarity);
}

// ---------------------------------------------------------------- per monitor

bool Weather::Init(int width, int height, RECT mon, RECT work, float dpiScale, int idx) {
    w_ = width; h_ = height; monitorRect = mon; workRect = work; dpi_ = dpiScale; index = idx;
    rng_.s = 0x1234567u + idx * 7919u;
    cols_ = (width + 1) / 2;
    qw_ = width / 4; qh_ = height / 4;
    if (!MakeConstant(sizeof(FrameCB), cb_)) return false;
    if (!MakeConstant(sizeof(FxCB), fxCb_)) return false;

    std::vector<GpuParticle> init(std::max(kMaxRain, kMaxSnow));
    for (auto& p : init) { p.p[1] = -100000; p.v[2] = -1; }
    if (!MakeStructured(sizeof(GpuParticle), kMaxRain, true, rainBuf_, &rainSrv_, &rainUav_, init.data())) return false;
    if (!MakeStructured(sizeof(GpuParticle), kMaxSnow, true, snowBuf_, &snowSrv_, &snowUav_, init.data())) return false;
    if (!MakeStructured(sizeof(GpuParticle), kMaxDebris, true, debrisBuf_, &debrisSrv_, &debrisUav_, init.data())) return false;
    std::vector<uint32_t> zeros((size_t)kMaxSlots * cols_, 0);
    if (!MakeStructured(4, kMaxSlots * cols_, true, heightBuf_, &heightSrv_, &heightUav_, zeros.data())) return false;
    if (!MakeStructured(sizeof(GpuSpan), kMaxSpans + 1, false, spanBuf_, &spanSrv_, nullptr, nullptr, true)) return false;
    if (!MakeStructured(sizeof(DropInstance), kMaxDropInst, false, dropBuf_, &dropSrv_, nullptr, nullptr, true)) return false;
    if (!MakeStructured(sizeof(StampInstance), kMaxStamps, false, stampBuf_, &stampSrv_, nullptr, nullptr, true)) return false;
    if (!MakeStructured(sizeof(GpuSegment), kMaxBolt, false, boltBuf_, &boltSrv_, nullptr, nullptr, true)) return false;
    if (!MakeConstant(sizeof(GlassCB), glassCb_)) return false;

    const UINT rt = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
    if (!MakeTexture(DXGI_FORMAT_R16G16B16A16_FLOAT, width, height, rt, fieldTex_, &fieldSrv_, nullptr, &fieldRtv_)) return false;
    float zero[4] = {};
    for (int i = 0; i < 2; i++) {
        if (!MakeTexture(DXGI_FORMAT_R16G16B16A16_FLOAT, width / 2, height / 2, rt, fogTex_[i], &fogSrv_[i], nullptr, &fogRtv_[i])) return false;
        g_gpu.ctx->ClearRenderTargetView(fogRtv_[i].Get(), zero);
    }
    // the bolt at quarter resolution, so the sill and the drops can reflect it
    if (!MakeTexture(DXGI_FORMAT_R16G16B16A16_FLOAT, qw_, qh_, rt, boltTex_, &boltTexSrv_, nullptr, &boltRtv_)) return false;
    g_gpu.ctx->ClearRenderTargetView(boltRtv_.Get(), zero);
    glass_.Init(width, height, 0xC0FFEEu + idx * 977u);
    MakeTexture(DXGI_FORMAT_R16G16B16A16_FLOAT, 4, 4, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET, blackTex_, &blackSrv_, nullptr, nullptr);

    D3D11_BLEND_DESC bd{};
    auto& r = bd.RenderTarget[0];
    r.BlendEnable = TRUE; r.SrcBlend = r.DestBlend = D3D11_BLEND_ONE; r.BlendOp = D3D11_BLEND_OP_MIN;
    r.SrcBlendAlpha = r.DestBlendAlpha = D3D11_BLEND_ONE; r.BlendOpAlpha = D3D11_BLEND_OP_MIN;
    r.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    g_gpu.device->CreateBlendState(&bd, &blendMin_);
    return true;
}

// Resources for the lyric layer as a physical object; made the first time lyrics show on this monitor.
bool Weather::FxInit() {
    UINT mips = 1;
    for (int sz = std::max(qw_, qh_); sz > 1; sz >>= 1) mips++;
    const UINT rt = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
    if (!MakeTexture(DXGI_FORMAT_R16G16B16A16_FLOAT, qw_, qh_, rt, maskTex_, &maskSrv_, nullptr, &maskRtv_, mips, D3D11_RESOURCE_MISC_GENERATE_MIPS)) return false;
    float zero[4] = {};
    for (int i = 0; i < 2; i++) {
        if (!MakeTexture(DXGI_FORMAT_R16G16_FLOAT, qw_, qh_, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS, capTex_[i], &capSrv_[i], &capUav_[i], nullptr)) return false;
        g_gpu.ctx->ClearUnorderedAccessViewFloat(capUav_[i].Get(), zero);
    }
    std::vector<int> z((size_t)qw_ * qh_, 0);
    if (!MakeStructured(4, qw_ * qh_, true, depositBuf_, &depositSrv_, &depositUav_, z.data())) return false;
    float c0[4] = {w_ * 0.5f, h_ * 0.5f, 0, 0};
    if (!MakeStructured(16, 1, true, centroidBuf_, &centroidSrv_, &centroidUav_, c0)) return false;
    if (!MakeTexture(DXGI_FORMAT_R16G16B16A16_FLOAT, qw_, qh_, rt, shaftTex_, &shaftSrv_, nullptr, &shaftRtv_)) return false;
    g_gpu.ctx->ClearRenderTargetView(shaftRtv_.Get(), zero);
    LOG("lyric weather: %dx%d grid ready", qw_, qh_);
    return true;
}

static void BoltRecurse(std::vector<GpuSegment>& out, Rng& rng, float ax, float ay, float bx, float by, float width, float glow, int depth) {
    if (out.size() >= (size_t)kMaxBolt - 1) return;
    float len = std::hypot(bx - ax, by - ay);
    if (depth == 0 || len < 6) { out.push_back({ax, ay, bx, by, width, glow, 0, 0}); return; }
    float mx = (ax + bx) * 0.5f + rng.Range(-0.5f, 0.5f) * len * 0.35f;
    float my = (ay + by) * 0.5f + rng.Range(-0.5f, 0.5f) * len * 0.08f;
    BoltRecurse(out, rng, ax, ay, mx, my, width, glow, depth - 1);
    BoltRecurse(out, rng, mx, my, bx, by, width, glow, depth - 1);
    if (depth >= 3 && rng.F() < 0.32f) {
        float ang = std::atan2(by - ay, bx - ax) + rng.Range(-0.9f, 0.9f);
        float bl = len * rng.Range(0.4f, 0.9f);
        BoltRecurse(out, rng, mx, my, mx + std::cos(ang) * bl, my + std::sin(ang) * bl, width * 0.55f, glow * 0.6f, depth - 2);
    }
}

void Weather::BuildBolt() {
    bolt_.clear();
    const Strike& s = g_sky.strike;
    if (s.monitor != index || s.distance > 0.7f) return;
    Rng r; r.s = s.seed | 1;
    float x0 = s.x * w_, x1 = x0 + r.Range(-0.25f, 0.25f) * w_;
    float y1 = h_ * r.Range(0.55f, 1.0f);
    float width = Lerp(2.6f, 1.0f, s.distance) * dpi_;
    BoltRecurse(bolt_, r, x0, -20, x1, y1, width, 1.0f, 9);
    // the light comes from the whole channel; shadows point away from its weighted middle
    double sx = 0, sy = 0, sw = 0;
    for (auto& g : bolt_) { double wgt = g.width * g.glow * std::hypot(g.bx - g.ax, g.by - g.ay); sx += (g.ax + g.bx) * 0.5 * wgt; sy += (g.ay + g.by) * 0.5 * wgt; sw += wgt; }
    if (sw > 0) { boltLight_[0] = (float)(sx / sw); boltLight_[1] = (float)(sy / sw); }
}

static double g_wfStart = 0;
// GPU time per pass: timestamps at the pass borders, read back four frames late (the queries are cheap)
void Weather::ProfBegin() {
    auto* ctx = g_gpu.ctx.Get();
    tk_ = tFrame_ % 4;
    if (!tDisjoint_[0]) {
        D3D11_QUERY_DESC qd{D3D11_QUERY_TIMESTAMP_DISJOINT, 0}, qt{D3D11_QUERY_TIMESTAMP, 0};
        for (int i = 0; i < 4; i++) { g_gpu.device->CreateQuery(&qd, &tDisjoint_[i]); for (auto& q : tStamp_[i]) g_gpu.device->CreateQuery(&qt, &q); }
    }
    ctx->Begin(tDisjoint_[tk_].Get());
    ctx->End(tStamp_[tk_][0].Get());
}
void Weather::ProfMark(int pass) { g_gpu.ctx->End(tStamp_[tk_][pass + 1].Get()); }

void Weather::Frame(ID3D11RenderTargetView* target, DesktopCapture* cap, WindowTracker& tracker,
                    float paperWhite, double dt, POINT cursor, ID3D11ShaderResourceView* lyrics, float glow, bool behindGlass,
                    ID3D11ShaderResourceView* letters) {
    if (lyrics && !letters) letters = lyrics;   // older layer without a separate letters target
    auto* ctx = g_gpu.ctx.Get();
    const Settings& s = g_sky.eff;
    frame_++;
    float fdt = (float)std::min(dt, 0.05);

    const float rainNow = Clamp01(s.rain * g_sky.musicRain);
    GlassParams gp;
    gp.rain = rainNow; gp.amount = s.glass; gp.dropSize = Lerp(0.5f, 1.8f, s.dropSize);
    gp.stickiness = s.stickiness * (1 - 0.6f * g_sky.musicBass); gp.slideSpeed = s.slideSpeed * (1 + g_sky.musicBass);   // bass shakes drops loose
    gp.beads = s.beads; gp.wind = g_sky.windNow;
    if (frame_ == 1 && s.glass > 0.01f)
        for (int i = 0; i < 360; i++) glass_.Step(1.0f / 15.0f, gp);   // start with a pane that has been in the rain a while
    // --fixed-step: the glass sim advances in fixed 1/60 s steps locked to sky time with a constant wind, so two
    // snapshot runs show the very same drops (before/after comparisons)
    static const bool fixedStep = TestArg(L"--fixed-step", 0) > 0;
    if (fixedStep) {
        gp.wind = s.wind;
        while (simTime_ + 1.0 / 60 <= g_sky.time) { glass_.Step(1.0f / 60, gp); simTime_ += 1.0 / 60; }
    } else if (stepJob_.valid()) {
        double w0 = NowSeconds();
        stepJob_.get();               // the step started at the end of the last frame ran beside the GPU work
        double waited = (NowSeconds() - w0) * 1000;
        if (waited > 3) LOG("weather %d: waited %.1f ms for the glass step (%zu drops)", index, waited, glass_.Count());
    } else {
        glass_.Step(fdt, gp);
    }
    if (g_sky.shakeSerial != shakeSeen_) { shakeSeen_ = g_sky.shakeSerial; glass_.Shake(g_sky.shake); }
    if (lastWater_ > 0.01f && gp.amount < lastWater_ - 0.001f) glass_.Thin(gp.amount / lastWater_);
    lastWater_ = gp.amount;

    // window ledges on this monitor, plus the ground (top of the taskbar)
    std::vector<GpuSpan> spans;
    spans.push_back({0, (float)w_, (float)(workRect.bottom - monitorRect.top), 0, 0});
    if (s.windowsAreRoofs || s.snow > 0.001f) {
        for (auto& sp : tracker.Spans()) {
            float x0 = (float)(sp.x0 - monitorRect.left), x1 = (float)(sp.x1 - monitorRect.left), y = (float)(sp.y - monitorRect.top);
            if (x1 <= 0 || x0 >= w_ || y <= 0 || y >= h_) continue;
            spans.push_back({std::max(x0, 0.0f), std::min(x1, (float)w_), y, (uint32_t)sp.slot, (float)(sp.originX - monitorRect.left)});
            if (spans.size() >= kMaxSpans) break;
        }
    }
    Upload(spanBuf_.Get(), spans.data(), spans.size() * sizeof(GpuSpan));

    double now = g_sky.time;
    float flash = g_sky.Flash(now);
    if (g_sky.strike.time != boltBuiltFor_) { boltBuiltFor_ = g_sky.strike.time; BuildBolt(); }

    POINT cur{cursor.x - monitorRect.left, cursor.y - monitorRect.top};
    bool onThis = cur.x >= 0 && cur.y >= 0 && cur.x < w_ && cur.y < h_;
    float cvx = (float)(cur.x - lastCursor_.x) / std::max(fdt, 1e-3f), cvy = (float)(cur.y - lastCursor_.y) / std::max(fdt, 1e-3f);
    if (s.cursorInteracts && onThis && (cur.x != lastCursor_.x || cur.y != lastCursor_.y) && s.fog > 0.01f)
        glass_.Finger((float)lastCursor_.x, (float)lastCursor_.y, (float)cur.x, (float)cur.y, 34.0f * dpi_);
    lastCursor_ = cur;

    FrameCB c{};
    c.screen[0] = (float)w_; c.screen[1] = (float)h_; c.time = g_sky.time; c.dt = fdt;
    c.cursor[0] = (float)cur.x; c.cursor[1] = (float)cur.y; c.cursorVel[0] = cvx; c.cursorVel[1] = cvy;
    // Viewability: one control that keeps the weather but takes it out of the way of reading.
    // It thins everything that hides the desktop (dimming, fog, blur, distortion) and leaves the motion.
    const float v = Clamp01(s.clarity);
    const float veil = 1.0f - 0.92f * v;                 // fog, mist, haze
    c.paperWhite = paperWhite; c.wind = g_sky.windNow; c.flash = flash; c.darkness = s.darkness * (1.0f - 0.85f * v) * g_sky.lookDark;
    c.rainAmount = rainNow; c.rainSpeed = s.rainSpeed; c.rainLength = s.rainLength; c.splashes = s.splashes;
    c.snowAmount = s.snow; c.snowSize = s.snowSize; c.bokeh = s.bokeh; c.pileMax = Lerp(6.0f, 46.0f, s.snowPile) * dpi_;
    c.glassAmount = s.glass; c.refraction = s.refraction * Lerp(1.0f, 0.4f, v) * (1 + 0.2f * g_sky.musicBass); c.fog = s.fog * veil; c.fogRegrow = s.fogRegrow;
    c.vignette = s.vignette * (1.0f - 0.75f * v); c.spanCount = (uint32_t)spans.size();
    c.rainActive = (uint32_t)(std::pow(rainNow, 1.3f) * kMaxRain * std::min(1.0f, (float)w_ * h_ / (2560.0f * 1440.0f) + 0.25f));
    c.snowActive = (uint32_t)(std::pow(s.snow, 1.2f) * kMaxSnow * std::min(1.0f, (float)w_ * h_ / (2560.0f * 1440.0f) + 0.25f));
    if (s.keepFocusClear && tracker.foreground.right > tracker.foreground.left) {
        c.focusRect[0] = (float)(tracker.foreground.left - monitorRect.left); c.focusRect[1] = (float)(tracker.foreground.top - monitorRect.top);
        c.focusRect[2] = (float)(tracker.foreground.right - monitorRect.left); c.focusRect[3] = (float)(tracker.foreground.bottom - monitorRect.top);
    }
    c.cursorActive = (s.cursorInteracts && onThis) ? 1.0f : 0.0f;
    c.roofs = s.windowsAreRoofs ? 1.0f : 0.0f;
    c.boltAge = (float)(now - g_sky.strike.time);
    c.boltDist = g_sky.strike.distance;
    c.frame = frame_; c.cols = (uint32_t)cols_;
    c.captureValid = (cap && cap->available) ? 1.0f : 0.0f;
    c.dpi = dpi_;
    Upload(cb_.Get(), &c, sizeof c);
    GlassCB gc{};
    gc.contact = Lerp(0.35f, 1.2f, s.roundness); gc.ior = 1.26f; gc.lensK = 0.9f; gc.specular = s.specular * 2;
    gc.rimDark = s.rimDark * (1.0f - 0.5f * v); gc.dispersion = s.dispersion; gc.dropLod = s.dropBlur * 3 * (1.0f - v); gc.mist = s.mist * veil;
    gc.innerFog = s.fog * veil; gc.fogGlow = s.fogGlow; gc.dirt = s.dirt * (1.0f - 0.8f * v); gc.focus = s.focus * (1.0f - v) * (1.0f - v);
    gc.opacity = Lerp(1.0f, 0.4f, v); gc.shade = s.shading; gc.haze = s.haze * veil * g_sky.musicFog * g_sky.lookHaze; gc.dropAlpha = Lerp(1.0f, 0.62f, v * v);
    gc.groundY = (float)(workRect.bottom - monitorRect.top); gc.reflect = s.reflect * (1.0f - v) * (1.0f - 0.6f * v) * (1.0f - Clamp01(s.snow * 2.5f));
    gc.refog = Lerp(0.05f, 1.6f, s.fogRegrow); gc.edgeGlow = 1.0f; gc.support = 1.35f; gc.irregular = 1.0f;
    gc.lyricsMode = lyrics ? (behindGlass ? 1.0f : 2.0f) : 0.0f; gc.glow = glow; gc.quality = s.dropQuality > 0 ? 1.0f : 0.0f;
    Upload(glassCb_.Get(), &gc, sizeof gc);

    // the words in the weather: everything here is scaled by "weather on the words" and thinned by viewability
    if (lyrics && !fxReady_) fxReady_ = FxInit();
    const bool fxOn = lyrics && fxReady_;
    const float lw = Clamp01(s.lyricWeather);
    FxCB fx{};
    fx.boltOn = (g_sky.strike.monitor == index && !bolt_.empty()) ? 1.0f : 0.0f;
    fx.boltPos[0] = boltLight_[0]; fx.boltPos[1] = boltLight_[1];
    fx.fx = fxOn ? lw : 0.0f;
    fx.hasLyrics = fxOn ? 1.0f : 0.0f;
    fx.scrim = fxOn ? Clamp01(s.lyricScrim) * (1.0f - 0.3f * v) : 0.0f;
    fx.swirl = g_sky.musicSwirl;
    fx.capMax = Lerp(4.0f, 11.0f, s.snowPile) * dpi_ * (1.0f - 0.5f * v);
    // frost needs cold (snow) and moisture on the inside of the pane (condensation); it is weather, so it
    // shows with or without lyrics; the words only melt it
    fx.frost = Clamp01((s.snow - 0.02f) * 4.0f) * Clamp01(0.3f + s.fog * 2.5f) * (1.0f - v) * (1.0f - v);
    fx.sparkle = 1.0f - 0.6f * v;
    fx.ghost = lw * (1.0f - v);
    fx.wetBeads = fxOn ? lw * Clamp01(rainNow * 2.5f) * 0.6f : 0.0f;
    fx.melt = fxOn ? 1.6f * lw : 0.0f;
    fx.maskSize[0] = (float)qw_; fx.maskSize[1] = (float)qh_;
    fx.lyricLight = lw * (1.0f - 0.4f * v) * g_sky.musicLight;
    fx.musicSill = g_sky.musicSill;
    fx.pulse[0] = w_ * 0.5f; fx.pulse[1] = h_ * 0.45f;
    fx.pulse[2] = (float)(g_sky.time - g_sky.pulseAt); fx.pulse[3] = g_sky.pulseStr;
    for (int i = 0; i < 3; i++) { fx.lookTint[i] = g_sky.lookTint[i]; fx.boltTint[i] = g_sky.boltTint[i]; }
    Upload(fxCb_.Get(), &fx, sizeof fx);

    ID3D11Buffer* cbs[] = {cb_.Get()};
    ID3D11Buffer* glassCbs[] = {glassCb_.Get()};
    ID3D11Buffer* fxCbs[] = {fxCb_.Get()};
    ctx->VSSetConstantBuffers(2, 1, glassCbs);
    ctx->PSSetConstantBuffers(2, 1, glassCbs);
    ctx->CSSetConstantBuffers(3, 1, fxCbs);
    ctx->VSSetConstantBuffers(3, 1, fxCbs);
    ctx->PSSetConstantBuffers(3, 1, fxCbs);
    ID3D11ShaderResourceView* nullSrv[16] = {};
    ID3D11UnorderedAccessView* nullUav[4] = {};
    ctx->CSSetConstantBuffers(0, 1, cbs);
    ctx->VSSetConstantBuffers(0, 1, cbs);
    ctx->PSSetConstantBuffers(0, 1, cbs);
    ID3D11SamplerState* samps[] = {g_gpu.linearClamp.Get(), g_gpu.pointClamp.Get(), g_gpu.linearWrap.Get(), g_gpu.linearClamp.Get()};
    ctx->PSSetSamplers(0, 4, samps);
    ctx->VSSetSamplers(0, 4, samps);
    ctx->CSSetSamplers(0, 4, samps);
    D3D11_VIEWPORT vp{0, 0, (float)w_, (float)h_, 0, 1};
    D3D11_VIEWPORT qv{0, 0, (float)qw_, (float)qh_, 0, 1};
    ctx->RSSetState(g_gpu.raster.Get());
    ctx->IASetInputLayout(nullptr);

    // --- the lyric layer at quarter resolution: light (mipped, for lighting and shafts) and occupancy
    // (for collisions), then where its light comes from on average
    if (fxOn) {
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ctx->RSSetViewports(1, &qv);
        ctx->OMSetRenderTargets(1, maskRtv_.GetAddressOf(), nullptr);
        ctx->OMSetBlendState(g_gpu.blendOpaque.Get(), nullptr, 0xffffffff);
        ctx->VSSetShader(g_gpu.VS("fullscreen.hlsl", "VS"), nullptr, 0);
        ctx->PSSetShader(g_gpu.PS("lyricfx.hlsl", "PS_Mask"), nullptr, 0);
        ctx->PSSetShaderResources(0, 1, &letters);   // occupancy from the sharp letters, not the bloomed layer
        ctx->Draw(3, 0);
        ctx->PSSetShaderResources(0, 1, nullSrv);
        ctx->OMSetRenderTargets(0, nullptr, nullptr);
        ctx->GenerateMips(maskSrv_.Get());
        ctx->CSSetShaderResources(9, 1, maskSrv_.GetAddressOf());
        ctx->CSSetUnorderedAccessViews(0, 1, centroidUav_.GetAddressOf(), nullptr);
        ctx->CSSetShader(g_gpu.CS("lyricfx.hlsl", "CS_Centroid"), nullptr, 0);
        ctx->Dispatch(1, 1, 1);
        ctx->CSSetUnorderedAccessViews(0, 1, nullUav, nullptr);
    }
    // t8..t10 for every weather shader: lyric layer, mask, snow caps (black when there are no lyrics)
    auto bindFx = [&]() {
        ID3D11ShaderResourceView* f[3] = {lyrics ? letters : blackSrv_.Get(), fxOn ? maskSrv_.Get() : blackSrv_.Get(),
                                          fxOn ? capSrv_[capCur_].Get() : blackSrv_.Get()};
        ctx->CSSetShaderResources(8, 3, f);
        ctx->PSSetShaderResources(8, 3, f);
    };
    bindFx();

    // --- snow shed from windows that moved fast, closed or resized: turn their pile into falling clumps
    for (auto& e : tracker.TakeSheds()) pendingSheds_.push_back(e);
    if (!pendingSheds_.empty()) {
        // handled by one compute dispatch per slot; the shader reads the slot's heights, spawns debris, clears them
        for (auto& e : pendingSheds_) {
            struct { uint32_t slot; float originX; float y; float vx; } shed{(uint32_t)e.slot, (float)(e.rect.left - monitorRect.left),
                                                                          (float)(e.rect.top - monitorRect.top), e.vx};
            static ComPtr<ID3D11Buffer> shedCb;
            if (!shedCb) MakeConstant(16, shedCb);
            Upload(shedCb.Get(), &shed, sizeof shed);
            ID3D11Buffer* both[] = {cb_.Get(), shedCb.Get()};
            ctx->CSSetConstantBuffers(0, 2, both);
            ID3D11UnorderedAccessView* u[] = {heightUav_.Get(), debrisUav_.Get()};
            ctx->CSSetUnorderedAccessViews(0, 2, u, nullptr);
            ctx->CSSetShader(g_gpu.CS("snow.hlsl", "CS_Shed"), nullptr, 0);
            ctx->Dispatch((cols_ + 63) / 64, 1, 1);
        }
        pendingSheds_.clear();
        ctx->CSSetUnorderedAccessViews(0, 2, nullUav, nullptr);
        ctx->CSSetConstantBuffers(0, 1, cbs);
    }

    // --- simulation (compute)
    {
        ID3D11ShaderResourceView* srvs[] = {spanSrv_.Get()};
        ctx->CSSetShaderResources(0, 1, srvs);
        ID3D11UnorderedAccessView* u[] = {rainUav_.Get(), heightUav_.Get()};
        ctx->CSSetUnorderedAccessViews(0, 2, u, nullptr);
        ctx->CSSetShader(g_gpu.CS("rain.hlsl", "CS_Rain"), nullptr, 0);
        ctx->Dispatch((kMaxRain + 255) / 256, 1, 1);

        ID3D11UnorderedAccessView* u2[] = {snowUav_.Get(), heightUav_.Get(), debrisUav_.Get(), fxOn ? depositUav_.Get() : nullptr};
        ctx->CSSetUnorderedAccessViews(0, 4, u2, nullptr);
        ctx->CSSetShader(g_gpu.CS("snow.hlsl", "CS_Snow"), nullptr, 0);
        ctx->Dispatch((kMaxSnow + 255) / 256, 1, 1);
        ctx->CSSetShader(g_gpu.CS("snow.hlsl", "CS_Debris"), nullptr, 0);
        ctx->Dispatch((kMaxDebris + 255) / 256, 1, 1);
        ctx->CSSetUnorderedAccessViews(0, 4, nullUav, nullptr);

        // piles settle (angle of repose), melt when it stops snowing, the cursor brushes them
        ID3D11UnorderedAccessView* u3[] = {heightUav_.Get(), debrisUav_.Get()};
        ctx->CSSetUnorderedAccessViews(0, 2, u3, nullptr);
        ctx->CSSetShader(g_gpu.CS("snow.hlsl", "CS_Settle"), nullptr, 0);
        ctx->Dispatch((cols_ + 63) / 64, kMaxSlots, 1);
        ctx->CSSetUnorderedAccessViews(0, 2, nullUav, nullptr);
        ctx->CSSetShaderResources(0, 1, nullSrv);

        // snow caps ride on the letters (last frame's caps in t10, this frame's into the other texture),
        // drips let go under wet letters
        if (fxOn) {
            ID3D11UnorderedAccessView* u4[] = {capUav_[1 - capCur_].Get(), depositUav_.Get(), debrisUav_.Get()};
            ctx->CSSetUnorderedAccessViews(0, 3, u4, nullptr);
            ctx->CSSetShader(g_gpu.CS("lyricfx.hlsl", "CS_Caps"), nullptr, 0);
            ctx->Dispatch((qw_ + 7) / 8, (qh_ + 7) / 8, 1);
            ctx->CSSetUnorderedAccessViews(0, 3, nullUav, nullptr);
            capCur_ = 1 - capCur_;
            bindFx();
        }
    }

    ProfMark(2);
    // high drop quality keeps the water field in 32-bit floats: smooth normals on big drops, no banding
    if (s.dropQuality != fieldQuality_) {
        fieldQuality_ = s.dropQuality;
        MakeTexture(fieldQuality_ > 0 ? DXGI_FORMAT_R32G32B32A32_FLOAT : DXGI_FORMAT_R16G16B16A16_FLOAT, w_, h_,
                    D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET, fieldTex_, &fieldSrv_, nullptr, &fieldRtv_);
    }
    // --- water on the glass: metaball field, then the mist/condensation state
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    {
        size_t nd = std::min(glass_.drops.size(), (size_t)kMaxDropInst);
        size_t ns = std::min(glass_.stamps.size(), (size_t)kMaxStamps);
        if (nd) Upload(dropBuf_.Get(), glass_.drops.data(), nd * sizeof(DropInstance));
        if (ns) Upload(stampBuf_.Get(), glass_.stamps.data(), ns * sizeof(StampInstance));

        float zero[4] = {};
        ctx->ClearRenderTargetView(fieldRtv_.Get(), zero);
        ctx->RSSetViewports(1, &vp);
        ctx->OMSetRenderTargets(1, fieldRtv_.GetAddressOf(), nullptr);
        ctx->OMSetBlendState(g_gpu.blendAdd.Get(), nullptr, 0xffffffff);
        ctx->VSSetShaderResources(0, 1, dropSrv_.GetAddressOf());
        ctx->VSSetShader(g_gpu.VS("glass.hlsl", "VS_Field"), nullptr, 0);
        ctx->PSSetShader(g_gpu.PS("glass.hlsl", "PS_Field"), nullptr, 0);
        if (nd) ctx->DrawInstanced(4, (UINT)nd, 0, 0);

        // fog state: creep back over cleared areas, then stamp this frame's trails and wipes
        int nxt = 1 - fogCur_;
        D3D11_VIEWPORT hv{0, 0, (float)(w_ / 2), (float)(h_ / 2), 0, 1};
        ctx->RSSetViewports(1, &hv);
        ctx->OMSetRenderTargets(1, fogRtv_[nxt].GetAddressOf(), nullptr);
        ctx->OMSetBlendState(g_gpu.blendOpaque.Get(), nullptr, 0xffffffff);
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ctx->VSSetShader(g_gpu.VS("fullscreen.hlsl", "VS"), nullptr, 0);
        ctx->PSSetShader(g_gpu.PS("glass.hlsl", "PS_FogUpdate"), nullptr, 0);
        ctx->PSSetShaderResources(0, 1, fogSrv_[fogCur_].GetAddressOf());
        ctx->Draw(3, 0);
        ctx->PSSetShaderResources(0, 1, nullSrv);
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
        ctx->OMSetBlendState(g_gpu.blendMax.Get(), nullptr, 0xffffffff);
        ctx->VSSetShaderResources(0, 1, stampSrv_.GetAddressOf());
        ctx->VSSetShader(g_gpu.VS("glass.hlsl", "VS_Stamp"), nullptr, 0);
        ctx->PSSetShader(g_gpu.PS("glass.hlsl", "PS_Stamp"), nullptr, 0);
        if (ns) ctx->DrawInstanced(4, (UINT)ns, 0, 0);
        ctx->VSSetShaderResources(0, 1, nullSrv);
        ctx->OMSetRenderTargets(0, nullptr, nullptr);
        fogCur_ = nxt;
    }

    ProfMark(3);
    // --- lyrics: flatten them (with their snow and water) onto the desktop copy, so the glass refracts them,
    // and build their bloom
    ID3D11ShaderResourceView* scene = cap && cap->srv ? cap->srv.Get() : blackSrv_.Get();
    ID3D11ShaderResourceView* bloom = blackSrv_.Get();
    if (lyrics) {
        if (!sceneTex_) {
            UINT mips = 1; for (int sz = std::max(w_, h_); sz > 1; sz >>= 1) mips++;
            MakeTexture(DXGI_FORMAT_R16G16B16A16_FLOAT, w_, h_, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET, sceneTex_, &sceneSrv_, nullptr, nullptr, mips, D3D11_RESOURCE_MISC_GENERATE_MIPS);
            D3D11_RENDER_TARGET_VIEW_DESC rd{}; rd.Format = DXGI_FORMAT_R16G16B16A16_FLOAT; rd.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
            g_gpu.device->CreateRenderTargetView(sceneTex_.Get(), &rd, &sceneRtv_);
            for (int i = 0; i < 2; i++) MakeTexture(DXGI_FORMAT_R16G16B16A16_FLOAT, w_ / 4, h_ / 4, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET, bloomTex_[i], &bloomSrv_[i], nullptr, &bloomRtv_[i]);
            MakeConstant(16, blurCb_);
        }
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ctx->VSSetShader(g_gpu.VS("fullscreen.hlsl", "VS"), nullptr, 0);
        if (behindGlass) {
            if (cap && cap->tex) ctx->CopySubresourceRegion(sceneTex_.Get(), 0, 0, 0, 0, cap->tex.Get(), 0, nullptr);
            else { float black[4] = {0, 0, 0, 1}; ctx->ClearRenderTargetView(sceneRtv_.Get(), black); }
            ctx->RSSetViewports(1, &vp);
            ctx->OMSetRenderTargets(1, sceneRtv_.GetAddressOf(), nullptr);
            ctx->OMSetBlendState(g_gpu.blendPremul.Get(), nullptr, 0xffffffff);
            // if the dressing shader ever fails to compile, the words must still arrive: plain copy instead
            ID3D11PixelShader* flatten = fxOn ? g_gpu.PS("lyricfx.hlsl", "PS_Flatten") : nullptr;
            if (flatten) {
                ctx->PSSetShader(flatten, nullptr, 0);
                ctx->PSSetShaderResources(0, 1, &lyrics);
            } else {
                ctx->PSSetShader(g_gpu.PS("fullscreen.hlsl", "PS_Copy"), nullptr, 0);
                ctx->PSSetShaderResources(0, 1, &lyrics);
                ctx->PSSetSamplers(0, 1, g_gpu.pointClamp.GetAddressOf());
            }
            ctx->Draw(3, 0);
            ctx->PSSetShaderResources(0, 1, nullSrv);
            ctx->OMSetRenderTargets(0, nullptr, nullptr);
            ctx->GenerateMips(sceneSrv_.Get());
            scene = sceneSrv_.Get();
        }
        // bloom: quarter resolution, two blur passes
        ctx->RSSetViewports(1, &qv);
        ctx->OMSetBlendState(g_gpu.blendOpaque.Get(), nullptr, 0xffffffff);
        ctx->PSSetSamplers(0, 1, g_gpu.linearClamp.GetAddressOf());
        ctx->OMSetRenderTargets(1, bloomRtv_[0].GetAddressOf(), nullptr);
        ctx->PSSetShader(g_gpu.PS("bloom.hlsl", "PS_Down"), nullptr, 0);
        ctx->PSSetShaderResources(0, 1, &lyrics);
        ctx->Draw(3, 0);
        for (int pass = 0; pass < 2; pass++) {
            float dir[4] = {pass == 0 ? 1.0f : 0.0f, pass == 0 ? 0.0f : 1.0f, 0, 0};
            Upload(blurCb_.Get(), dir, sizeof dir);
            ctx->PSSetConstantBuffers(1, 1, blurCb_.GetAddressOf());
            ctx->PSSetShaderResources(0, 1, nullSrv);
            ctx->OMSetRenderTargets(1, bloomRtv_[1 - pass].GetAddressOf(), nullptr);
            ctx->PSSetShaderResources(0, 1, bloomSrv_[pass].GetAddressOf());
            ctx->PSSetShader(g_gpu.PS("bloom.hlsl", "PS_Blur"), nullptr, 0);
            ctx->Draw(3, 0);
        }
        ctx->PSSetShaderResources(0, 1, nullSrv);
        ctx->OMSetRenderTargets(0, nullptr, nullptr);
        bloom = bloomSrv_[0].Get();
        ctx->PSSetSamplers(0, 4, samps);
    }

    ProfMark(4);
    // --- light shafts of the words through haze, mist and condensation (only when there is something to light)
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx->VSSetShader(g_gpu.VS("fullscreen.hlsl", "VS"), nullptr, 0);
    // (the same quarter-res pass also builds the soft field for the legibility shade, in alpha)
    const bool shafts = fxOn;
    if (shafts) {
        ctx->RSSetViewports(1, &qv);
        ctx->OMSetRenderTargets(1, shaftRtv_.GetAddressOf(), nullptr);
        ctx->OMSetBlendState(g_gpu.blendOpaque.Get(), nullptr, 0xffffffff);
        ctx->PSSetShaderResources(0, 1, centroidSrv_.GetAddressOf());
        ctx->PSSetShader(g_gpu.PS("lyricfx.hlsl", "PS_Shafts"), nullptr, 0);
        ctx->Draw(3, 0);
        ctx->PSSetShaderResources(0, 1, nullSrv);
        ctx->OMSetRenderTargets(0, nullptr, nullptr);
    }
    // --- the bolt at quarter resolution, for everything that reflects it
    const bool boltLive = !bolt_.empty() && c.boltAge < 1.2f;
    if (boltLive) Upload(boltBuf_.Get(), bolt_.data(), bolt_.size() * sizeof(GpuSegment));
    if (boltLive || boltDrawn_) {
        float zero[4] = {};
        ctx->ClearRenderTargetView(boltRtv_.Get(), zero);
        boltDrawn_ = boltLive;
        if (boltLive) {
            ctx->RSSetViewports(1, &qv);
            ctx->OMSetRenderTargets(1, boltRtv_.GetAddressOf(), nullptr);
            ctx->OMSetBlendState(g_gpu.blendAdd.Get(), nullptr, 0xffffffff);
            ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
            ctx->VSSetShaderResources(0, 1, boltSrv_.GetAddressOf());
            ctx->VSSetShader(g_gpu.VS("lightning.hlsl", "VS_Bolt"), nullptr, 0);
            ctx->PSSetShader(g_gpu.PS("lightning.hlsl", "PS_BoltTex"), nullptr, 0);
            ctx->DrawInstanced(4, (UINT)bolt_.size(), 0, 0);
            ctx->VSSetShaderResources(0, 1, nullSrv);
            ctx->OMSetRenderTargets(0, nullptr, nullptr);
        }
    }

    ProfMark(5);
    // --- composite: glass, fog, overcast light, lightning illumination
    ctx->OMSetRenderTargets(1, &target, nullptr);
    ctx->RSSetViewports(1, &vp);
    float clear[4] = {0, 0, 0, 0};
    ctx->ClearRenderTargetView(target, clear);
    {
        ID3D11ShaderResourceView* srvs[] = {scene, fieldSrv_.Get(), fogSrv_[fogCur_].Get(), lyrics ? lyrics : blackSrv_.Get(), bloom,
                                            shafts ? shaftSrv_.Get() : blackSrv_.Get(), boltTexSrv_.Get()};
        ctx->PSSetShaderResources(0, 7, srvs);
        ctx->OMSetBlendState(g_gpu.blendOpaque.Get(), nullptr, 0xffffffff);
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ctx->VSSetShader(g_gpu.VS("fullscreen.hlsl", "VS"), nullptr, 0);
        ctx->PSSetShader(g_gpu.PS("composite.hlsl", "PS_Composite"), nullptr, 0);
        ctx->Draw(3, 0);
        ctx->PSSetShaderResources(0, 7, nullSrv);
    }

    ProfMark(6);
    // --- particles and lightning, blended over the composite
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    ID3D11ShaderResourceView* desk = scene;
    if (boltLive) {
        ctx->VSSetShaderResources(0, 1, boltSrv_.GetAddressOf());
        ctx->OMSetBlendState(g_gpu.blendAdd.Get(), nullptr, 0xffffffff);
        ctx->VSSetShader(g_gpu.VS("lightning.hlsl", "VS_Bolt"), nullptr, 0);
        ctx->PSSetShader(g_gpu.PS("lightning.hlsl", "PS_Bolt"), nullptr, 0);
        ctx->DrawInstanced(4, (UINT)bolt_.size(), 0, 0);
    }
    ctx->OMSetBlendState(g_gpu.blendPremul.Get(), nullptr, 0xffffffff);
    {
        // snow piles on ledges
        ID3D11ShaderResourceView* v[] = {spanSrv_.Get(), heightSrv_.Get()};
        ctx->VSSetShaderResources(0, 2, v);
        ctx->PSSetShaderResources(0, 2, v);
        ctx->VSSetShader(g_gpu.VS("snow.hlsl", "VS_Pile"), nullptr, 0);
        ctx->PSSetShader(g_gpu.PS("snow.hlsl", "PS_Pile"), nullptr, 0);
        ctx->DrawInstanced(4, (UINT)spans.size(), 0, 0);
        ctx->PSSetShaderResources(0, 2, nullSrv);
    }
    ProfMark(7);
    if (c.rainActive > 0) {
        ID3D11ShaderResourceView* v[] = {rainSrv_.Get()};
        ctx->VSSetShaderResources(0, 1, v);
        ctx->PSSetShaderResources(1, 1, &desk);
        ctx->VSSetShader(g_gpu.VS("rain.hlsl", "VS_Rain"), nullptr, 0);
        ctx->PSSetShader(g_gpu.PS("rain.hlsl", "PS_Rain"), nullptr, 0);
        ctx->DrawInstanced(4, kMaxRain, 0, 0);
    }
    ProfMark(8);
    {
        ID3D11ShaderResourceView* v[] = {snowSrv_.Get()};
        ctx->VSSetShaderResources(0, 1, v);
        ctx->VSSetShader(g_gpu.VS("snow.hlsl", "VS_Flake"), nullptr, 0);
        ctx->PSSetShader(g_gpu.PS("snow.hlsl", "PS_Flake"), nullptr, 0);
        if (c.snowActive > 0) ctx->DrawInstanced(4, kMaxSnow, 0, 0);
        ID3D11ShaderResourceView* d[] = {debrisSrv_.Get()};
        ctx->VSSetShaderResources(0, 1, d);
        ctx->DrawInstanced(4, kMaxDebris, 0, 0);
    }
    ctx->VSSetShaderResources(0, 2, nullSrv);
    ctx->PSSetShaderResources(0, 11, nullSrv);
    ctx->CSSetShaderResources(8, 3, nullSrv);
    ctx->OMSetRenderTargets(0, nullptr, nullptr);

    // the next glass step runs on a worker thread while this frame finishes and the other monitors draw;
    // the drops it computes are drawn next frame (a frame of delay is invisible on water)
    if (!fixedStep) {
        GlassParams next = gp;
        float sdt = fdt;
        stepJob_ = std::async(std::launch::async, [this, next, sdt] {
            double t0 = NowSeconds();
            glass_.Step(sdt, next);
            stepMs_ += (NowSeconds() - t0) * 1000;
            if (++stepN_ == 2400) { LOG("glass sim %d: %.3f ms per step (worker thread), %zu drops", index, stepMs_ / stepN_, glass_.Count()); stepMs_ = 0; stepN_ = 0; }
        });
    }

    profLyrics_ = lyrics != nullptr; profLw_ = lw;
    ProfMark(9);
}

void Weather::ProfEnd() {
    auto* ctx = g_gpu.ctx.Get();
    ProfMark(10);
    ctx->End(tDisjoint_[tk_].Get());
    extern bool g_snapshotMode;
    if (g_snapshotMode) ctx->Flush();   // offscreen runs never present, so nothing would send the queries out
    tFrame_++;
    if (tFrame_ >= 4) {
        int r = tFrame_ % 4;
        D3D11_QUERY_DATA_TIMESTAMP_DISJOINT dj{};
        UINT64 st[kProf + 1];
        bool ok = ctx->GetData(tDisjoint_[r].Get(), &dj, sizeof dj, 0) == S_OK && !dj.Disjoint;
        for (int i = 0; ok && i <= kProf; i++) ok = ctx->GetData(tStamp_[r][i].Get(), &st[i], sizeof(UINT64), 0) == S_OK;
        for (int i = 0; ok && i < kProf; i++) ok = st[i + 1] >= st[i];
        if (ok && double(st[kProf] - st[0]) < double(dj.Frequency) * 0.1) {
            for (int i = 0; i < kProf; i++) tPass_[i] += double(st[i + 1] - st[i]) / double(dj.Frequency) * 1000.0;
            tSum_ += double(st[kProf] - st[2]) / double(dj.Frequency) * 1000.0;   // the weather alone: without capture and lyric layer
            if (++tCount_ == 1200) {
                LOG("gpu weather %d: %.3f ms per frame (avg of %d, lyrics %s, lyric weather %.2f)", index, tSum_ / tCount_, tCount_, profLyrics_ ? "on" : "off", profLw_);
                static const char* nm[kProf] = {"capture", "lyrics", "sim", "field+fog", "lyric scene", "shafts+bolt", "composite", "piles", "rain", "snow+debris", "ring copy"};
                char line[300]; int n = snprintf(line, sizeof line, "gpu passes %d:", index);
                for (int i = 0; i < kProf; i++) { n += snprintf(line + n, sizeof line - n, " %s %.3f", nm[i], tPass_[i] / tCount_); tPass_[i] = 0; }
                LOG("%s", line);
                tSum_ = 0; tCount_ = 0;
            }
        }
    }
}
