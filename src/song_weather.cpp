#include "song_weather.h"
#include "kinetic.h"
#include <algorithm>
#include <cmath>

namespace songweather {
namespace {
struct Target { float rain, snow, storm, lightning, wind, gusts, darkness, fog, glass, haze; };
// soft rain, a thunderstorm, snowfall, a clear bright sky (values of the matching presets)
constexpr Target kRain  {0.30f, 0.0f, 0.0f, 0.0f, 0.08f, 0.15f, 0.16f, 0.15f, 0.60f, 0.05f};
constexpr Target kStorm {0.85f, 0.0f, 0.85f, 1.0f, 0.45f, 0.90f, 0.42f, 0.15f, 0.70f, 0.12f};
constexpr Target kSnow  {0.0f, 0.55f, 0.0f, 0.0f, 0.12f, 0.30f, 0.12f, 0.20f, 0.08f, 0.15f};
constexpr Target kClear {0.0f, 0.0f, 0.0f, 0.0f, 0.04f, 0.08f, 0.0f, 0.02f, 0.05f, 0.04f};
// a wintry song that gets loud: driven snow; a calm, dreamy one: still mist
constexpr Target kBlizzard {0.0f, 1.0f, 0.0f, 0.0f, 0.75f, 1.0f, 0.30f, 0.35f, 0.05f, 0.30f};
constexpr Target kMist     {0.05f, 0.0f, 0.0f, 0.0f, 0.03f, 0.05f, 0.12f, 0.0f, 0.30f, 0.20f};   // still and soft, but no condensation over the screen
constexpr int kTargets = 6;
const Target* kAll[kTargets] = {&kRain, &kStorm, &kSnow, &kClear, &kBlizzard, &kMist};

struct Field { float Settings::* f; float Target::* t; bool sign; };
constexpr Field kFields[] = {
    {&Settings::rain, &Target::rain, false}, {&Settings::snow, &Target::snow, false}, {&Settings::storm, &Target::storm, false},
    {&Settings::lightning, &Target::lightning, false}, {&Settings::wind, &Target::wind, true}, {&Settings::gusts, &Target::gusts, false},
    {&Settings::darkness, &Target::darkness, false}, {&Settings::fog, &Target::fog, false}, {&Settings::glass, &Target::glass, false},
    {&Settings::haze, &Target::haze, false},
};
constexpr int N = (int)(sizeof kFields / sizeof kFields[0]);
float g_delta[N], g_out[N];      // what was added, and the value written (to see whether someone else changed the field since)
float wRain, wStorm, wSnow, wClear, wBliz, wMist;
int lastSection = 0, lastDrop = 0; bool seen = false;
double clockT = 0, strikeAfter = 0;
}

void Undo(Settings& eff) {
    for (int i = 0; i < N; i++) {
        if (g_delta[i] != 0 && eff.*(kFields[i].f) == g_out[i]) eff.*(kFields[i].f) -= g_delta[i];
        g_delta[i] = 0;
    }
}

Moments Apply(Settings& eff, bool on, bool playing, const MusicState& ms, float level, float amount, bool choreo, float dt) {
    Moments mo;
    clockT += dt;
    const kinetic::SongMood sm = kinetic::CurrentMood();
    const bool live = on && playing && ms.silence < 0.9f && amount > 0.01f;
    float tRain = 0, tStorm = 0, tSnow = 0, tClear = 0, tBliz = 0, tMist = 0;
    if (live) {
        const float calm = 1 - Clamp01(level * 1.6f);
        const float loud = Clamp01((level - 0.5f) * 3.0f + ms.drop * 0.5f + ms.build * 0.4f);
        tSnow = sm.valid ? Clamp01(sm.winter * 2.5f) : 0.0f;
        tClear = sm.valid ? Clamp01(sm.sunny * 2.0f + std::max(0.0f, sm.warmth - 0.6f) + std::max(0.0f, 0.4f - sm.darkness) * 0.8f) * (1 - sm.sad) * (0.4f + 0.6f * Clamp01(level * 1.5f)) : 0.0f;
        tStorm = loud * (1 - tSnow) * (1 - 0.7f * tClear);
        tRain = Clamp01((sm.valid ? sm.sad : 0.0f) * 0.9f + calm * 0.55f * (sm.valid ? 1.0f : 0.6f)) * (1 - tSnow) * (1 - tClear) * (1 - tStorm);
        tBliz = tSnow * loud; tSnow *= 1 - loud;
        // dreamy: very calm and not sad, neither wintry nor sunny
        tMist = sm.valid ? Clamp01(calm * 1.4f - 0.5f) * (1 - sm.sad) * (1 - tSnow - tBliz) * (1 - tClear) * 0.8f : 0.0f;
        tRain *= 1 - tMist;
        // a rain preset stays rain: a wintry song deepens it (soft rain, or a storm when loud) instead of mixing in snow
        const float rainy = Clamp01((eff.rain - 0.2f) * 3.0f);
        tRain += tSnow * rainy; tStorm += tBliz * rainy;
        tSnow *= 1 - rainy; tBliz *= 1 - rainy;
        float sum = tRain + tStorm + tSnow + tClear + tBliz + tMist;
        if (sum > 1) { tRain /= sum; tStorm /= sum; tSnow /= sum; tClear /= sum; tBliz /= sum; tMist /= sum; }
    }
    // a few seconds to settle, so a song change or a drop rolls in like weather
    wRain = Approach(wRain, tRain, 0.45f, dt); wStorm = Approach(wStorm, tStorm, 0.7f, dt);
    wSnow = Approach(wSnow, tSnow, 0.35f, dt);  wClear = Approach(wClear, tClear, 0.35f, dt);
    wBliz = Approach(wBliz, tBliz, 0.5f, dt);    wMist = Approach(wMist, tMist, 0.25f, dt);
    const float ws[kTargets] = {wRain, wStorm, wSnow, wClear, wBliz, wMist};
    const float k = std::min(1.0f, amount) * 0.85f;
    if (wRain + wStorm + wSnow + wClear + wBliz + wMist > 0.002f) {
        for (int i = 0; i < N; i++) {
            const Field& fd = kFields[i];
            float base = eff.*(fd.f), d = 0;
            for (int m = 0; m < kTargets; m++) {
                const Target& tg = *kAll[m];
                float w = ws[m] * k;
                float want = tg.*(fd.t);
                if (fd.sign && base < 0) want = -want;
                d += w * (want - base);
            }
            float v = std::clamp(base + d, fd.sign ? -1.0f : 0.0f, 2.0f);
            g_delta[i] = v - base; g_out[i] = v; eff.*(fd.f) = v;
        }
    }
    // director moments: a lyric drop strikes lightning, a chorus (or a build) swells the wind. Gated by the choreography
    // setting and the music amounts, never closer than ~8 s apart.
    const kinetic::Director dr = kinetic::CurrentDirector();
    if (!seen) { lastSection = dr.sectionSerial; lastDrop = dr.dropSerial; seen = true; }
    if (live && choreo && eff.musicWeather > 0.01f) {
        if (dr.dropSerial != lastDrop && eff.mwLightning > 0.05f && clockT > strikeAfter) { mo.strike = 0.6f + 0.4f * dr.strength; strikeAfter = clockT + 8; }
        if (dr.sectionSerial != lastSection && (dr.section == 2 || dr.section == 1)) mo.gust += eff.mwWind * (dr.section == 2 ? 1.0f : 0.5f) * (0.5f + 0.5f * dr.strength);
        mo.gust += eff.mwWind * ms.build * 1.5f * dt;
    }
    lastSection = dr.sectionSerial; lastDrop = dr.dropSerial;
    return mo;
}
}
