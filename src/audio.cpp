#define MINIAUDIO_IMPLEMENTATION
#define MA_NO_ENCODING
#define MA_NO_GENERATION
#include "miniaudio.h"
#include "audio.h"
#include "lyric_sfx.h"
#include "common.h"
#include <filesystem>
#include <map>

namespace audio {
namespace {
namespace fs = std::filesystem;

ma_engine g_engine;
bool g_ok = false;
Rng g_rng;
std::map<std::string, std::vector<std::string>> g_files; // category -> files

// A bed plays one recording on loop and crossfades into another (or another spot) before it ends,
// so a few minutes of material never audibly repeat.
struct Bed {
    std::string category;
    ma_sound voices[2]{};
    bool live[2] = {false, false};
    float gain[2] = {0, 0};
    int cur = -1;
    float level = 0;        // target loudness 0..1 from the weather
    float mix = 1;          // the rain / wind volume slider: applied at once, not smoothed
    float smooth = 0;
    double startedAt = 0, length = 0;

    bool Start(int slot) {
        auto it = g_files.find(category);
        if (it == g_files.end() || it->second.empty()) return false;
        if (live[slot]) { ma_sound_uninit(&voices[slot]); live[slot] = false; }
        const std::string& f = it->second[g_rng.Next() % it->second.size()];
        if (ma_sound_init_from_file(&g_engine, f.c_str(), MA_SOUND_FLAG_STREAM | MA_SOUND_FLAG_NO_SPATIALIZATION, nullptr, nullptr, &voices[slot]) != MA_SUCCESS)
            return false;
        float len = 0;
        ma_sound_get_length_in_seconds(&voices[slot], &len);
        float offset = len > 60 ? g_rng.Range(0, len - 40) : 0;
        ma_sound_seek_to_pcm_frame(&voices[slot], (ma_uint64)(offset * ma_engine_get_sample_rate(&g_engine)));
        ma_sound_set_looping(&voices[slot], MA_TRUE);
        ma_sound_set_volume(&voices[slot], 0);
        ma_sound_start(&voices[slot]);
        live[slot] = true;
        gain[slot] = 0;
        startedAt = NowSeconds();
        length = std::max(20.0, (double)(len - offset) - 6.0);
        return true;
    }

    void Update(float master, double dt) {
        smooth = Approach(smooth, level, 0.8f, (float)dt);
        bool audible = smooth * master > 0.002f;
        if (!audible) {
            for (int i = 0; i < 2; i++) if (live[i]) { ma_sound_uninit(&voices[i]); live[i] = false; }
            cur = -1;
            return;
        }
        if (cur < 0) { cur = 0; if (!Start(0)) return; gain[0] = 0; }
        // begin a crossfade before the current take runs out
        if (NowSeconds() - startedAt > length) {
            int nxt = 1 - cur;
            if (Start(nxt)) cur = nxt;
            else startedAt = NowSeconds();
        }
        for (int i = 0; i < 2; i++) {
            if (!live[i]) continue;
            float target = i == cur ? 1.0f : 0.0f;
            gain[i] = Approach(gain[i], target, 0.5f, (float)dt);
            ma_sound_set_volume(&voices[i], gain[i] * smooth * mix * master);
            if (i != cur && gain[i] < 0.002f) { ma_sound_uninit(&voices[i]); live[i] = false; }
        }
    }
};

std::vector<Bed> g_beds;
Bed* BedFor(const char* cat) { for (auto& b : g_beds) if (b.category == cat) return &b; return nullptr; }

struct PendingThunder { double at; float distance; };
std::vector<PendingThunder> g_pending;
std::vector<ma_sound*> g_oneShots;
struct ShotInfo { double start = 0; double cutAfter = 0; };
std::map<ma_sound*, ShotInfo> g_shotStart;
float g_thunderGain = 1, g_master = 1;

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
    // sound travels about 340 m/s: far strikes rumble in seconds later
    g_pending.push_back({NowSeconds() + 0.08 + s.distance * s.distance * 7.0, s.distance});
}

static void PlayThunder(float distance) {
    const char* cat = distance < 0.25f ? "thunder_near" : (distance < 0.6f ? "thunder_roll" : "thunder_far");
    auto it = g_files.find(cat);
    if (it == g_files.end() || it->second.empty()) it = g_files.find("thunder_roll");
    if (it == g_files.end() || it->second.empty()) return;
    auto* snd = new ma_sound;
    if (ma_sound_init_from_file(&g_engine, it->second[g_rng.Next() % it->second.size()].c_str(),
                                MA_SOUND_FLAG_STREAM | MA_SOUND_FLAG_NO_SPATIALIZATION, nullptr, nullptr, snd) != MA_SUCCESS) {
        delete snd;
        return;
    }
    float len = 0;
    ma_sound_get_length_in_seconds(snd, &len);
    // long takes ("thunder claps" recordings) start at a random point
    if (len > 40) ma_sound_seek_to_pcm_frame(snd, (ma_uint64)(g_rng.Range(0, len - 25) * ma_engine_get_sample_rate(&g_engine)));
    ma_sound_set_volume(snd, g_master * g_thunderGain * (1.0f - distance * 0.55f));
    ma_sound_set_pan(snd, g_rng.Range(-0.5f, 0.5f));
    if (len > 40) ma_sound_set_fade_in_milliseconds(snd, 0, g_master * g_thunderGain, 400);
    ma_sound_start(snd);
    g_oneShots.push_back(snd);
    g_shotStart[snd] = {NowSeconds(), len > 40 ? g_rng.Range(12.0f, 20.0f) : 0.0};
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
    set("wind_indoor", ss(0.6f, 1.0f, wind) * 0.35f, wv);
    for (auto& b : g_beds) b.Update(g_master, dt);

    double now = NowSeconds();
    for (size_t i = 0; i < g_pending.size();) {
        if (now >= g_pending[i].at) {
            if (g_master > 0) PlayThunder(g_pending[i].distance);
            g_pending.erase(g_pending.begin() + i);
        } else i++;
    }
    for (size_t i = 0; i < g_oneShots.size();) {
        if (!ma_sound_is_playing(g_oneShots[i]) || ma_sound_at_end(g_oneShots[i])) {
            g_shotStart.erase(g_oneShots[i]);
            ma_sound_uninit(g_oneShots[i]); delete g_oneShots[i];
            g_oneShots.erase(g_oneShots.begin() + i);
        } else {
            // long thunder takes are cut after one rumble with a fade
            auto& st = g_shotStart[g_oneShots[i]];
            if (st.cutAfter > 0 && now - st.start > st.cutAfter) {
                ma_sound_stop_with_fade_in_milliseconds(g_oneShots[i], 2500);
                st.cutAfter = 0;
            }
            i++;
        }
    }
}

void Shutdown() {
    if (!g_ok) return;
    for (auto& b : g_beds) for (int i = 0; i < 2; i++) if (b.live[i]) ma_sound_uninit(&b.voices[i]);
    for (auto* s : g_oneShots) { ma_sound_uninit(s); delete s; }
    lyricsfx::Detach();
    ma_engine_uninit(&g_engine);
    g_ok = false;
}
}
