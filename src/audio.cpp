#define MINIAUDIO_IMPLEMENTATION
#define MA_NO_ENCODING
#define MA_NO_GENERATION
#include "miniaudio.h"
#include "audio.h"
#include "lyric_sfx.h"
#include "common.h"
#include <filesystem>
#include <map>
#include <future>

namespace audio {
namespace {
namespace fs = std::filesystem;

ma_engine g_engine;
bool g_ok = false;
Rng g_rng;
std::map<std::string, std::vector<std::string>> g_files; // category -> files

// Opening a stream reads and decodes the file's start (and seeks into long takes): tens of ms of disk work. It runs
// on a worker; the sound starts on the frame after it is ready.
struct Loaded { ma_sound* snd = nullptr; float len = 0, offset = 0; };
Loaded LoadStream(const std::string& file, float frac, float minLen, float keepTail) {
    Loaded r;
    auto* snd = new ma_sound;
    if (ma_sound_init_from_file(&g_engine, file.c_str(), MA_SOUND_FLAG_STREAM | MA_SOUND_FLAG_NO_SPATIALIZATION, nullptr, nullptr, snd) != MA_SUCCESS) {
        delete snd;
        return r;
    }
    ma_sound_get_length_in_seconds(snd, &r.len);
    if (r.len > minLen) {
        r.offset = frac * (r.len - keepTail);
        ma_uint32 sr = 0;
        if (ma_sound_get_data_format(snd, nullptr, nullptr, &sr, nullptr, 0) != MA_SUCCESS || sr == 0) sr = ma_engine_get_sample_rate(&g_engine);
        ma_sound_seek_to_pcm_frame(snd, (ma_uint64)(r.offset * sr));
    }
    r.snd = snd;
    return r;
}
void FreeSound(ma_sound* s) { if (s) { ma_sound_uninit(s); delete s; } }

// A bed plays one recording on loop and crossfades into another (or another spot) before it ends,
// so a few minutes of material never audibly repeat.
struct Bed {
    std::string category;
    ma_sound* voices[2]{};
    float gain[2] = {0, 0};
    int cur = -1;
    float level = 0;        // target loudness 0..1 from the weather
    float mix = 1;          // the rain / wind volume slider: applied at once, not smoothed
    float smooth = 0;
    double startedAt = 0, length = 0;
    std::future<Loaded> pend;   // a take being opened on a worker
    int pendSlot = -1;
    double retryAt = 0;         // a take that would not open is not tried again every frame

    bool live(int i) const { return voices[i] != nullptr; }
    void Request(int slot) {
        if (pend.valid() || NowSeconds() < retryAt) return;
        auto it = g_files.find(category);
        if (it == g_files.end() || it->second.empty()) { retryAt = NowSeconds() + 5.0; return; }
        std::string f = it->second[g_rng.Next() % it->second.size()];
        float frac = g_rng.F();
        pend = std::async(std::launch::async, [f, frac] { return LoadStream(f, frac, 60, 40); });
        pendSlot = slot;
    }
    void Poll(bool audible) {
        if (!pend.valid() || pend.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return;
        Loaded r = pend.get();
        if (!r.snd) { retryAt = NowSeconds() + 5.0; if (cur < 0) startedAt = NowSeconds(); return; }
        if (!audible) { FreeSound(r.snd); return; }
        int slot = pendSlot;
        FreeSound(voices[slot]);
        voices[slot] = r.snd;
        ma_sound_set_looping(r.snd, MA_TRUE);
        ma_sound_set_volume(r.snd, 0);
        ma_sound_start(r.snd);
        gain[slot] = 0;
        cur = slot;
        startedAt = NowSeconds();
        length = std::max(20.0, (double)(r.len - r.offset) - 6.0);
    }
    void Stop() {
        if (pend.valid()) { Loaded r = pend.get(); FreeSound(r.snd); }
        for (int i = 0; i < 2; i++) { FreeSound(voices[i]); voices[i] = nullptr; }
        cur = -1;
    }

    void Update(float master, double dt) {
        smooth = Approach(smooth, level, 0.8f, (float)dt);
        bool audible = smooth * mix * master > 0.002f;
        Poll(audible);
        if (!audible) {
            for (int i = 0; i < 2; i++) { FreeSound(voices[i]); voices[i] = nullptr; }
            cur = -1;
            return;
        }
        if (cur < 0) { Request(0); return; }
        // begin a crossfade before the current take runs out
        if (NowSeconds() - startedAt > length) Request(1 - cur);
        for (int i = 0; i < 2; i++) {
            if (!live(i)) continue;
            float target = i == cur ? 1.0f : 0.0f;
            gain[i] = Approach(gain[i], target, 0.5f, (float)dt);
            ma_sound_set_volume(voices[i], gain[i] * smooth * mix * master);
            if (i != cur && gain[i] < 0.002f) { FreeSound(voices[i]); voices[i] = nullptr; }
        }
    }
};

std::vector<Bed> g_beds;
Bed* BedFor(const char* cat) { for (auto& b : g_beds) if (b.category == cat) return &b; return nullptr; }

struct PendingThunder { double at; float distance, x, strength; bool tailOnly = false; };
std::vector<PendingThunder> g_pending;
std::vector<ma_sound*> g_oneShots;
struct SynthShot {
    ma_sound snd{};
    ma_audio_buffer buf{};
    std::vector<float> pcm;
    float vol = 1;          // before the master volume (applied live, so muting silences shots already playing)
    bool active = false;
};
struct ThunderPrep { std::future<Loaded> f; PendingThunder pt; };
std::vector<ThunderPrep> g_thunderPrep;
std::vector<std::unique_ptr<SynthShot>> g_synthShots;
struct ShotInfo { double start = 0; double cutAfter = 0; float baseScale = 1.0f; bool fading = false; };
std::map<ma_sound*, ShotInfo> g_shotStart;
float g_thunderGain = 1, g_master = 1;
double g_lastIcicleAt = -10.0;

std::wstring SoundDir() {
    std::wstring dev = Widen(OVERCAST_SOURCE_DIR) + L"\\sounds";
    if (fs::exists(dev)) return dev;
    return ExeDir() + L"\\sounds";
}
}

bool Init() {
    if (ma_engine_init(nullptr, &g_engine) != MA_SUCCESS) { LOG("audio: no output device"); return false; }
    g_ok = true;
    lyricsfx::Attach(&g_engine);   // the lyric effects are one more sound in this engine's mix
    g_rng.s = (uint32_t)GetTickCount() | 1;
    std::error_code ec;
    for (auto& e : fs::directory_iterator(SoundDir(), ec)) {
        auto ext = e.path().extension().wstring();
        for (wchar_t& ch : ext) if (ch >= L'A' && ch <= L'Z') ch += 32;
        if (ext != L".flac" && ext != L".wav" && ext != L".mp3" && ext != L".ogg") continue;
        std::string name = Narrow(e.path().stem().wstring());
        // category is the file name up to the last underscore: rain_heavy_07005211 -> rain_heavy
        auto us = name.find_last_of('_');
        std::string cat = us == std::string::npos ? name : name.substr(0, us);
        g_files[cat].push_back(Narrow(e.path().wstring()));
    }
    for (const char* c : {"rain_soft", "rain_heavy", "rain_window", "rain_roof", "storm", "wind_soft", "wind_strong", "wind_indoor", "blizzard", "hail"})
        g_beds.push_back(Bed{c});
    LOG("audio: %zu sound categories", g_files.size());
    return true;
}

void Thunder(const Strike& s) {
    if (!g_ok) return;
    // sound travels about 340 m/s: far strikes rumble in seconds later, panned toward the bolt
    double arrive = NowSeconds() + 0.08 + s.distance * s.distance * 7.0;
    g_pending.push_back({arrive, s.distance, s.x, s.strength, false});
    // Dual-layer close thunder: sharp crack immediately followed by a wide rolling tail
    if (s.distance < 0.28f)
        g_pending.push_back({arrive + 0.22, std::min(0.55f, s.distance + 0.25f), s.x, s.strength * 0.72f, true});
}

static void PlaySynthPcm(std::vector<float>&& pcm, float vol, float pan) {
    if (!g_ok || g_master <= 0.002f || vol <= 0.002f || pcm.empty() || g_synthShots.size() >= 12) return;
    auto sh = std::make_unique<SynthShot>();
    sh->pcm = std::move(pcm);
    ma_audio_buffer_config cfg = ma_audio_buffer_config_init(ma_format_f32, 1, (ma_uint64)sh->pcm.size(), sh->pcm.data(), nullptr);
    cfg.sampleRate = 48000;
    if (ma_audio_buffer_init(&cfg, &sh->buf) != MA_SUCCESS) return;
    if (ma_sound_init_from_data_source(&g_engine, &sh->buf, MA_SOUND_FLAG_NO_SPATIALIZATION, nullptr, &sh->snd) != MA_SUCCESS) {
        ma_audio_buffer_uninit(&sh->buf);
        return;
    }
    sh->vol = vol;
    ma_sound_set_volume(&sh->snd, vol * g_master);
    ma_sound_set_pan(&sh->snd, std::clamp(pan, -0.85f, 0.85f));
    ma_sound_start(&sh->snd);
    sh->active = true;
    g_synthShots.push_back(std::move(sh));
}

void SnowSplat(float pan) {
    if (!g_ok || g_master <= 0.002f) return;
    constexpr int sr = 48000, n = sr / 6;   // ~167 ms soft thump + wet slush burst
    std::vector<float> pcm(n);
    float lp = 0;
    for (int i = 0; i < n; i++) {
        float t = (float)i / sr;
        float thud = std::sin(6.2831853f * (95.0f * std::exp(-t * 14.0f) + 38.0f) * t) * std::exp(-t * 28.0f) * 0.52f;
        float white = g_rng.Range(-1.0f, 1.0f);
        lp += (white - lp) * 0.16f;
        float slush = lp * std::exp(-t * 18.0f) * (1.0f - std::exp(-t * 140.0f)) * 0.65f;
        pcm[i] = std::clamp(thud + slush, -1.0f, 1.0f);
    }
    PlaySynthPcm(std::move(pcm), 0.55f, pan);
}

void IcicleSnap(float pan) {
    if (!g_ok || g_master <= 0.002f) return;
    double now = NowSeconds();
    if (now - g_lastIcicleAt < 0.14) return;
    g_lastIcicleAt = now;
    constexpr int sr = 48000, n = sr / 4;   // 250 ms delicate crystalline ice chime
    std::vector<float> pcm(n);
    float f0 = g_rng.Range(2200.0f, 3200.0f);
    float f1 = f0 * g_rng.Range(1.58f, 1.76f);
    float f2 = f0 * g_rng.Range(2.42f, 2.75f);
    for (int i = 0; i < n; i++) {
        float t = (float)i / sr;
        float env = (1.0f - std::exp(-t * 500.0f)) * std::exp(-t * 19.0f);
        float click = g_rng.Range(-1.0f, 1.0f) * std::exp(-t * 180.0f) * 0.35f;
        float ring = (std::sin(6.2831853f * f0 * t) * 0.55f + std::sin(6.2831853f * f1 * t) * 0.30f + std::sin(6.2831853f * f2 * t) * 0.15f) * env * 0.38f;
        pcm[i] = std::clamp(click + ring, -1.0f, 1.0f);
    }
    PlaySynthPcm(std::move(pcm), 0.35f, pan);
}

static void PlayThunder(const PendingThunder& pt) {
    float distance = pt.distance;
    const char* cat = pt.tailOnly ? "thunder_roll" : (distance < 0.25f ? "thunder_near" : (distance < 0.6f ? "thunder_roll" : "thunder_far"));
    auto it = g_files.find(cat);
    if (it == g_files.end() || it->second.empty()) it = g_files.find("thunder_roll");
    if (it == g_files.end() || it->second.empty()) return;
    std::string f = it->second[g_rng.Next() % it->second.size()];
    float frac = g_rng.F();
    // long takes ("thunder claps" recordings) start at a random point; opened on a worker
    g_thunderPrep.push_back({std::async(std::launch::async, [f, frac] { return LoadStream(f, frac, 40, 25); }), pt});
}

static void StartThunder(const Loaded& r, const PendingThunder& pt) {
    ma_sound* snd = r.snd;
    float distance = pt.distance, len = r.len;
    float baseScale = (1.0f - distance * 0.55f) * std::clamp(0.75f + pt.strength * 0.35f, 0.6f, 1.15f);
    float vol = g_master * g_thunderGain * baseScale;
    ma_sound_set_volume(snd, vol);
    // pan toward the lightning bolt horizontally (softened for distant rumbles)
    float pan = std::clamp((pt.x - 0.5f) * 1.4f * (1.0f - distance * 0.45f), -0.85f, 0.85f);
    ma_sound_set_pan(snd, pan);
    if (len > 40) ma_sound_set_fade_in_milliseconds(snd, 0, vol, 400);
    ma_sound_start(snd);
    g_oneShots.push_back(snd);
    g_shotStart[snd] = {NowSeconds(), len > 40 ? g_rng.Range(12.0f, 20.0f) : 0.0, baseScale, false};
}

void Update(const Settings& user, const Settings& e, double dt, bool paused) {
    if (!g_ok) return;
    g_master = (user.sound && !paused) ? user.volume : 0.0f;
    g_thunderGain = user.thunderVolume;
    float rain = e.rain, wind = std::min(1.0f, std::fabs(e.wind) * (1 + e.gusts * 0.5f)), snow = e.snow;
    auto ss = [](float a, float b, float x) { float t = Clamp01((x - a) / (b - a)); return t * t * (3 - 2 * t); };
    auto set = [](const char* c, float v, float mix) { if (auto* b = BedFor(c)) { b->level = Clamp01(v); b->mix = mix; } };
    float rv = user.rainVolume, wv = user.windVolume;
    set("rain_soft", ss(0.0f, 0.25f, rain) * (1 - ss(0.45f, 0.85f, rain)) * 0.9f, rv);
    set("rain_roof", ss(0.2f, 0.5f, rain) * (1 - ss(0.7f, 1.0f, rain)) * 0.55f, rv);
    set("rain_heavy", ss(0.4f, 0.9f, rain), rv);
    set("rain_window", Clamp01(e.glass * 1.1f) * ss(0.02f, 0.4f, rain + e.glass * 0.2f) * 0.75f, rv);
    set("storm", ss(0.1f, 0.7f, e.storm) * ss(0.2f, 0.6f, rain) * 0.8f, rv);
    set("wind_soft", ss(0.02f, 0.3f, wind + snow * 0.3f) * (1 - ss(0.55f, 0.9f, wind)) * 0.7f, wv);
    set("wind_strong", ss(0.5f, 0.95f, wind) * (1 - snow * 0.6f), wv);
    set("blizzard", snow * ss(0.35f, 0.85f, wind), wv);
    set("hail", ss(0.02f, 0.5f, e.hail) * 0.9f, rv);
    set("wind_indoor", ss(0.6f, 1.0f, wind) * 0.35f, wv);
    // Subtle pitch & howl modulation tied to live wind gusts
    float gustPitch = std::clamp(0.94f + std::fabs(g_sky.windNow) * 0.12f, 0.92f, 1.12f);
    for (auto& b : g_beds) {
        b.Update(g_master, dt);
        if (b.category.rfind("wind_", 0) == 0 || b.category == "blizzard") {
            for (int vi = 0; vi < 2; vi++) if (b.live(vi)) ma_sound_set_pitch(b.voices[vi], gustPitch);
        }
    }
    for (size_t i = 0; i < g_synthShots.size();) {
        auto& sh = g_synthShots[i];
        if (!sh->active || !ma_sound_is_playing(&sh->snd) || ma_sound_at_end(&sh->snd)) {
            if (sh->active) { ma_sound_uninit(&sh->snd); ma_audio_buffer_uninit(&sh->buf); }
            g_synthShots.erase(g_synthShots.begin() + i);
        } else { ma_sound_set_volume(&sh->snd, sh->vol * g_master); i++; }
    }
    for (size_t i = 0; i < g_thunderPrep.size();) {
        auto& tp = g_thunderPrep[i];
        if (tp.f.wait_for(std::chrono::seconds(0)) != std::future_status::ready) { i++; continue; }
        Loaded r = tp.f.get();
        if (r.snd) { if (g_master > 0 && g_thunderGain > 0.002f) StartThunder(r, tp.pt); else FreeSound(r.snd); }
        g_thunderPrep.erase(g_thunderPrep.begin() + i);
    }

    double now = NowSeconds();
    for (size_t i = 0; i < g_pending.size();) {
        if (now >= g_pending[i].at) {
            if (g_master > 0 && g_thunderGain > 0.002f) PlayThunder(g_pending[i]);
            g_pending.erase(g_pending.begin() + i);
        } else i++;
    }
    for (size_t i = 0; i < g_oneShots.size();) {
        if (!ma_sound_is_playing(g_oneShots[i]) || ma_sound_at_end(g_oneShots[i])) {
            g_shotStart.erase(g_oneShots[i]);
            ma_sound_uninit(g_oneShots[i]); delete g_oneShots[i];
            g_oneShots.erase(g_oneShots.begin() + i);
        } else {
            auto& st = g_shotStart[g_oneShots[i]];
            // live mute/volume changes apply immediately to active thunder rumbles
            if (g_master <= 0.001f || g_thunderGain <= 0.001f) {
                ma_sound_set_volume(g_oneShots[i], 0);
            } else if (!st.fading && now - st.start > 0.45) {
                ma_sound_set_volume(g_oneShots[i], g_master * g_thunderGain * st.baseScale);
            }
            // long thunder takes are cut after one rumble with a fade
            if (st.cutAfter > 0 && now - st.start > st.cutAfter) {
                ma_sound_stop_with_fade_in_milliseconds(g_oneShots[i], 2500);
                st.cutAfter = 0;
                st.fading = true;
            }
            i++;
        }
    }
}

void Shutdown() {
    if (!g_ok) return;
    for (auto& b : g_beds) b.Stop();
    for (auto& tp : g_thunderPrep) { Loaded r = tp.f.get(); FreeSound(r.snd); }
    g_thunderPrep.clear();
    for (auto* s : g_oneShots) { ma_sound_uninit(s); delete s; }
    for (auto& sh : g_synthShots) if (sh->active) { ma_sound_uninit(&sh->snd); ma_audio_buffer_uninit(&sh->buf); }
    g_synthShots.clear();
    g_beds.clear();
    g_oneShots.clear();
    g_shotStart.clear();
    g_pending.clear();
    g_files.clear();
    lyricsfx::Detach();
    ma_engine_uninit(&g_engine);
    g_ok = false;
}
}
