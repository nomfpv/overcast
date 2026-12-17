#include "settings.h"
#include "common.h"
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <cctype>
#include <filesystem>

namespace {
// rate > 0 marks a weather value: it belongs to presets and eases at that rate (1/s) when it changes
struct FieldSpec {
    const char* key;
    float Settings::*f = nullptr;
    bool Settings::*b = nullptr;
    int Settings::*i = nullptr;
    float rate = 0;
    float lo = -1e9f, hi = 1e9f;
};

constexpr FieldSpec W(const char* key, float Settings::*f, float rate = 2.0f, float lo = 0.0f, float hi = 1.0f) { return FieldSpec{key, f, nullptr, nullptr, rate, lo, hi}; }
constexpr FieldSpec F(const char* key, float Settings::*f, float lo = 0.0f, float hi = 1.0f) { return FieldSpec{key, f, nullptr, nullptr, 0, lo, hi}; }
constexpr FieldSpec B(const char* key, bool Settings::*b) { return FieldSpec{key, nullptr, b, nullptr, 0}; }
constexpr FieldSpec I(const char* key, int Settings::*i, int lo = -1000000, int hi = 1000000) { return FieldSpec{key, nullptr, nullptr, i, 0, (float)lo, (float)hi}; }

// Sub-struct lyric fields need a small helper table because pointer-to-member cannot traverse through `Settings::ly`.
struct LyFieldSpec {
    const char* key;
    float LyricSettings::*f = nullptr;
    bool LyricSettings::*b = nullptr;
    int LyricSettings::*i = nullptr;
    int accentIdx = -1;
    float lo = -1e9f, hi = 1e9f;
};
constexpr LyFieldSpec LF(const char* key, float LyricSettings::*f, float lo = 0.0f, float hi = 1.0f) { return LyFieldSpec{key, f, nullptr, nullptr, -1, lo, hi}; }
constexpr LyFieldSpec LB(const char* key, bool LyricSettings::*b) { return LyFieldSpec{key, nullptr, b, nullptr, -1}; }
constexpr LyFieldSpec LI(const char* key, int LyricSettings::*i, int lo = 0, int hi = 1000) { return LyFieldSpec{key, nullptr, nullptr, i, -1, (float)lo, (float)hi}; }
constexpr LyFieldSpec LA(const char* key, int idx) { return LyFieldSpec{key, nullptr, nullptr, nullptr, idx, 0.0f, 1.0f}; }

constexpr FieldSpec kFields[] = {
    W("rain", &Settings::rain, 0.6f), W("rainSpeed", &Settings::rainSpeed), W("rainLength", &Settings::rainLength), W("splashes", &Settings::splashes),
    W("glass", &Settings::glass, 0.6f), W("dropSize", &Settings::dropSize), W("refraction", &Settings::refraction, 3.0f, 0.0f, 2.0f),
    W("fog", &Settings::fog, 0.4f), W("fogRegrow", &Settings::fogRegrow),
    W("stickiness", &Settings::stickiness, 2.0f, 0.1f, 3.0f), W("slideSpeed", &Settings::slideSpeed, 2.0f, 0.1f, 3.0f), W("beads", &Settings::beads, 2.0f, 0.0f, 3.0f),
    W("roundness", &Settings::roundness, 3.0f), W("specular", &Settings::specular, 3.0f, 0.0f, 2.0f), W("rimDark", &Settings::rimDark, 3.0f, 0.0f, 1.5f),
    W("dispersion", &Settings::dispersion, 3.0f, 0.0f, 2.0f), W("dropBlur", &Settings::dropBlur, 3.0f), W("mist", &Settings::mist, 0.5f),
    W("fogGlow", &Settings::fogGlow, 2.0f, 0.0f, 2.0f), W("dirt", &Settings::dirt), W("focus", &Settings::focus, 1.5f),
    W("storm", &Settings::storm, 1.0f), W("lightning", &Settings::lightning, 3.0f, 0.0f, 2.0f),
    W("snow", &Settings::snow, 0.6f), W("snowSize", &Settings::snowSize), W("snowPile", &Settings::snowPile), W("bokeh", &Settings::bokeh),
    W("wind", &Settings::wind, 0.8f, -1.0f, 1.0f), W("gusts", &Settings::gusts, 1.0f), W("darkness", &Settings::darkness, 0.5f), W("vignette", &Settings::vignette, 1.0f),
    W("haze", &Settings::haze, 0.35f), W("shading", &Settings::shading, 3.0f, 0.0f, 2.0f), W("reflectStrength", &Settings::reflectStrength, 2.0f, 0.0f, 3.0f), W("reflect", &Settings::reflect, 0.8f),
    F("clarity", &Settings::clarity), I("preset", &Settings::preset, -1, 64),
    B("windowsAreRoofs", &Settings::windowsAreRoofs), B("iconSnow", &Settings::iconSnow), B("wallpaperMode", &Settings::wallpaperMode), B("keepFocusClear", &Settings::keepFocusClear),
    B("cursorInteracts", &Settings::cursorInteracts), B("cursorAttract", &Settings::cursorAttract), B("breath", &Settings::breath), B("pauseFullscreen", &Settings::pauseFullscreen), B("showInCapture", &Settings::showInCapture), B("snowmen", &Settings::snowmen),
    I("fpsCap", &Settings::fpsCap, 0, 1000), B("halfResAtmo", &Settings::halfResAtmo),
    B("sound", &Settings::sound), F("volume", &Settings::volume), F("rainVolume", &Settings::rainVolume),
    F("windVolume", &Settings::windVolume), F("thunderVolume", &Settings::thunderVolume),
    B("lyricsBehindGlass", &Settings::lyricsBehindGlass),
    F("lyricWeather", &Settings::lyricWeather), F("lyricScrim", &Settings::lyricScrim), F("music.master", &Settings::musicWeather),
    F("music.rain", &Settings::mwRain), F("music.wind", &Settings::mwWind), F("music.lightning", &Settings::mwLightning), F("music.snow", &Settings::mwSnow),
    F("music.drops", &Settings::mwDrops), F("music.fog", &Settings::mwFog), F("music.sill", &Settings::mwSill), F("music.light", &Settings::mwLight),
    I("dropQuality", &Settings::dropQuality, 0, 1), I("ui.page", &Settings::uiPage, 0, 16), I("ui.adv", &Settings::uiAdv, 0, 1023), F("music.look", &Settings::mwLook), B("music.songWeather", &Settings::songWeather),
    F("windowShadows", &Settings::windowShadows), F("windowDepth", &Settings::windowDepth), F("thunderShake", &Settings::thunderShake),
    W("leaves", &Settings::leaves, 0.4f), W("aurora", &Settings::aurora, 0.25f), F("ambilight", &Settings::ambilight), F("stormDepth", &Settings::stormDepth), F("fluidWind", &Settings::fluidWind),
    W("hail", &Settings::hail, 0.6f), W("hailSize", &Settings::hailSize, 2.0f), W("sun", &Settings::sun, 0.4f), W("sunHeight", &Settings::sunHeight, 0.5f),
    W("groundFog", &Settings::groundFog, 0.4f), W("fogClearing", &Settings::fogClearing, 1.0f),
    W("stormClouds", &Settings::stormClouds, 0.45f), F("parallax", &Settings::parallax),
    B("sunAuto", &Settings::sunAuto), B("stormFronts", &Settings::stormFronts), F("sunSide", &Settings::sunSide, -1.0f, 1.0f), B("dayNight", &Settings::dayNight), F("latitude", &Settings::latitude, -90.0f, 90.0f),
    I("season", &Settings::season, 0, 5), B("liveWeather", &Settings::liveWeather),
};

constexpr LyFieldSpec kLyFields[] = {
    LB("ly.enabled", &LyricSettings::enabled), LI("ly.layout", &LyricSettings::layout, 0, 16), LI("ly.themeSet", &LyricSettings::themeSet, 0, 8),
    LF("ly.chaos", &LyricSettings::chaos), LF("ly.react", &LyricSettings::react), LF("ly.camera", &LyricSettings::camera), LI("ly.background", &LyricSettings::background, 0, 8),
    LF("ly.bgOpacity", &LyricSettings::bgOpacity), LF("ly.dim", &LyricSettings::dim), LB("ly.autoAccent", &LyricSettings::autoAccent),
    LA("ly.accentR", 0), LA("ly.accentG", 1), LA("ly.accentB", 2), LF("ly.offset", &LyricSettings::offset, -5.0f, 5.0f),
    LB("ly.showInfo", &LyricSettings::showInfo), LB("ly.idleClock", &LyricSettings::idleClock), LB("ly.autoSync", &LyricSettings::autoSync),
    LF("ly.glow", &LyricSettings::glow, 0.0f, 2.0f), LF("ly.hdrBoost", &LyricSettings::hdrBoost, 1.0f, 4.0f),
    LF("ly.scale", &LyricSettings::scale, 0.4f, 2.5f), LI("ly.area", &LyricSettings::area, 0, 4), LB("ly.carry", &LyricSettings::carry), LB("ly.choreo", &LyricSettings::choreo), LB("ly.translation", &LyricSettings::translation), LB("ly.fontMatch", &LyricSettings::fontMatch),
    LI("ly.monitor", &LyricSettings::monitor, 0, 16), LI("ly.look2", &LyricSettings::look, 0, 32), LF("ly.variety", &LyricSettings::variety),
    LB("ly.sfx", &LyricSettings::sfx), LF("ly.sfxVolume", &LyricSettings::sfxVolume, 0.0f, 2.0f), LI("ly.sfxLook", &LyricSettings::sfxLook, 0, 32),
    LF("ly.letterBlur", &LyricSettings::letterBlur), LF("ly.depth3d", &LyricSettings::depth3d), LF("ly.shatter", &LyricSettings::shatter), LB("ly.lightSpill", &LyricSettings::lightSpill),
};

// App features & per-monitor overrides live in sub-structs / arrays, so they get their own small table
struct AfSpec {
    const char* key;
    int* (*i)(Settings&) = nullptr;
    bool* (*b)(Settings&) = nullptr;
    float* (*f)(Settings&) = nullptr;
    float lo = 0, hi = 1;
};
#define AF_I(k, expr, lo, hi) AfSpec{k, [](Settings& s) -> int* { return &(expr); }, nullptr, nullptr, (float)(lo), (float)(hi)}
#define AF_B(k, expr) AfSpec{k, nullptr, [](Settings& s) -> bool* { return &(expr); }, nullptr, 0, 1}
#define AF_F(k, expr, lo, hi) AfSpec{k, nullptr, nullptr, [](Settings& s) -> float* { return &(expr); }, (lo), (hi)}
const AfSpec kAfFields[] = {
    AF_B("af.hotkeys", s.af.hotkeys),
    AF_I("af.hk0", s.af.hotkey[0], 0, 0x7fffffff), AF_I("af.hk1", s.af.hotkey[1], 0, 0x7fffffff), AF_I("af.hk2", s.af.hotkey[2], 0, 0x7fffffff),
    AF_I("af.hk3", s.af.hotkey[3], 0, 0x7fffffff), AF_I("af.hk4", s.af.hotkey[4], 0, 0x7fffffff), AF_I("af.hk5", s.af.hotkey[5], 0, 0x7fffffff),
    AF_I("af.hk6", s.af.hotkey[6], 0, 0x7fffffff), AF_I("af.hk7", s.af.hotkey[7], 0, 0x7fffffff),
    AF_I("af.batteryMode", s.af.batteryMode, 0, 2), AF_I("af.batteryFps", s.af.batteryFps, 15, 240), AF_B("af.batteryQuality", s.af.batteryQuality),
    AF_B("af.schedule", s.af.schedule),
    AF_I("af.st0", s.af.schedTime[0], 0, 1439), AF_I("af.st1", s.af.schedTime[1], 0, 1439), AF_I("af.st2", s.af.schedTime[2], 0, 1439), AF_I("af.st3", s.af.schedTime[3], 0, 1439),
    AF_I("af.sp0", s.af.schedPreset[0], -1, kPresetCount - 1), AF_I("af.sp1", s.af.schedPreset[1], -1, kPresetCount - 1), AF_I("af.sp2", s.af.schedPreset[2], -1, kPresetCount - 1), AF_I("af.sp3", s.af.schedPreset[3], -1, kPresetCount - 1),
    AF_I("af.focusRain", s.af.focusRain, 10, 100),
    AF_B("mon0.en", s.monEnabled[0]), AF_B("mon1.en", s.monEnabled[1]), AF_B("mon2.en", s.monEnabled[2]), AF_B("mon3.en", s.monEnabled[3]),
    AF_F("mon0.scale", s.monScale[0], 0.0f, 1.5f), AF_F("mon1.scale", s.monScale[1], 0.0f, 1.5f), AF_F("mon2.scale", s.monScale[2], 0.0f, 1.5f), AF_F("mon3.scale", s.monScale[3], 0.0f, 1.5f),
    AF_I("mon0.preset", s.monPreset[0], -1, 63), AF_I("mon1.preset", s.monPreset[1], -1, 63), AF_I("mon2.preset", s.monPreset[2], -1, 63), AF_I("mon3.preset", s.monPreset[3], -1, 63),
};

std::wstring Path() { return AppDataDir() + L"\\settings.ini"; }
std::wstring PresetDir() {
    std::wstring d = AppDataDir() + L"\\presets";
    CreateDirectoryW(d.c_str(), nullptr);
    return d;
}
// names become file names: keep letters, digits, spaces and a few safe marks; never split a UTF-8 sequence or hit Windows reserved names
std::string CleanName(const std::string& n) {
    std::string o;
    for (unsigned char c : n)
        if (c >= 0x80 || isalnum(c) || c == ' ' || c == '-' || c == '_' || c == '+' || c == '&' || c == '\'') o += (char)c;
    while (!o.empty() && (o.back() == ' ' || o.back() == '.')) o.pop_back();
    while (!o.empty() && o.front() == ' ') o.erase(o.begin());
    if (o.size() > 40) {
        size_t cut = 40;
        while (cut > 0 && ((unsigned char)o[cut] & 0xC0) == 0x80) cut--;   // keep UTF-8 codepoints intact
        o.resize(cut);
        while (!o.empty() && (o.back() == ' ' || o.back() == '.')) o.pop_back();
    }
    std::string up;
    for (unsigned char c : o) up += (char)toupper(c);
    static const char* kBad[] = {"CON", "PRN", "AUX", "NUL", "COM1", "COM2", "COM3", "COM4", "COM5", "COM6", "COM7", "COM8", "COM9",
                                 "LPT1", "LPT2", "LPT3", "LPT4", "LPT5", "LPT6", "LPT7", "LPT8", "LPT9"};
    for (const char* b : kBad) if (up == b) { o += "_"; break; }
    return o;
}
std::wstring PresetPath(const std::string& name) { return PresetDir() + L"\\" + Widen(CleanName(name)) + L".ini"; }

bool LoadIni(const std::wstring& path, Settings& s, bool weatherOnly) {
    FILE* f = _wfopen(path.c_str(), L"r");
    if (!f) return false;
    char line[256];
    auto parseFloat = [](const char* val, float& dst, float lo, float hi) {
        char* end = nullptr;
        float v = strtof(val, &end);
        if (end != val && std::isfinite(v)) dst = std::clamp(v, lo, hi);
    };
    while (fgets(line, sizeof line, f)) {
        char* eq = strchr(line, '=');
        if (!eq) continue;
        *eq = 0;
        char* val = eq + 1;
        val[strcspn(val, "\r\n")] = 0;
        if (!weatherOnly && strcmp(line, "userPreset") == 0) { s.userPreset = CleanName(val); continue; }
        if (!weatherOnly && strcmp(line, "liveCity") == 0) { s.liveCity = val; if (s.liveCity.size() > 64) s.liveCity.resize(64); continue; }
        if (!weatherOnly && strncmp(line, "af.rule", 7) == 0 && s.af.appRules.size() < 16) {
            // format: exe|action|clarity|preset
            std::string raw(val);
            size_t p1 = raw.find('|'), p2 = p1 != std::string::npos ? raw.find('|', p1 + 1) : std::string::npos;
            size_t p3 = p2 != std::string::npos ? raw.find('|', p2 + 1) : std::string::npos;
            if (p1 != std::string::npos && p1 > 0) {
                AppFeatures::AppRule r;
                r.exe = raw.substr(0, p1);
                for (char& ch : r.exe) ch = (char)tolower((unsigned char)ch);
                bool dup = false;   // one rule per app: the first one wins, as it does when the rules are applied
                for (const auto& q : s.af.appRules) if (q.exe == r.exe) dup = true;
                if (dup) continue;
                if (p2 != std::string::npos) r.action = std::clamp(atoi(raw.c_str() + p1 + 1), 0, 2);
                if (p3 != std::string::npos) {
                    parseFloat(raw.c_str() + p2 + 1, r.clarity, 0.0f, 1.0f);
                    r.preset = std::clamp(atoi(raw.c_str() + p3 + 1), 0, kPresetCount - 1);
                }
                s.af.appRules.push_back(std::move(r));
            }
            continue;
        }
        bool matched = false;
        for (const auto& fd : kFields) {
            if (strcmp(fd.key, line) != 0) continue;
            matched = true;
            if (weatherOnly && fd.rate <= 0) break;
            if (fd.f) parseFloat(val, s.*(fd.f), fd.lo, fd.hi);
            if (fd.b) s.*(fd.b) = atoi(val) != 0;
            if (fd.i) s.*(fd.i) = std::clamp(atoi(val), (int)fd.lo, (int)fd.hi);
            break;
        }
        if (matched || weatherOnly) continue;
        for (const auto& fd : kAfFields) {
            if (strcmp(fd.key, line) != 0) continue;
            matched = true;
            if (fd.i) *fd.i(s) = std::clamp(atoi(val), (int)fd.lo, (int)fd.hi);
            if (fd.b) *fd.b(s) = atoi(val) != 0;
            if (fd.f) parseFloat(val, *fd.f(s), fd.lo, fd.hi);
            break;
        }
        if (matched) continue;
        for (const auto& fd : kLyFields) {
            if (strcmp(fd.key, line) != 0) continue;
            if (fd.f) parseFloat(val, s.ly.*(fd.f), fd.lo, fd.hi);
            if (fd.b) s.ly.*(fd.b) = atoi(val) != 0;
            if (fd.i) s.ly.*(fd.i) = std::clamp(atoi(val), (int)fd.lo, (int)fd.hi);
            if (fd.accentIdx >= 0) parseFloat(val, s.ly.accent[fd.accentIdx], 0.0f, 1.0f);
            break;
        }
    }
    fclose(f);
    if (s.preset >= kPresetCount) s.preset = -1;
    return true;
}

bool SaveIni(const std::wstring& path, const Settings& s, bool weatherOnly) {
    // write to a temporary file first so a crash never leaves half a settings file behind
    std::wstring tmp = path + L".tmp";
    FILE* f = _wfopen(tmp.c_str(), L"w");
    if (!f) return false;
    for (const auto& fd : kFields) {
        if (weatherOnly && fd.rate <= 0) continue;
        if (fd.f) fprintf(f, "%s=%.4f\n", fd.key, s.*(fd.f));
        if (fd.b) fprintf(f, "%s=%d\n", fd.key, (s.*(fd.b)) ? 1 : 0);
        if (fd.i) fprintf(f, "%s=%d\n", fd.key, s.*(fd.i));
    }
    if (!weatherOnly) {
        for (const auto& fd : kLyFields) {
            if (fd.f) fprintf(f, "%s=%.4f\n", fd.key, s.ly.*(fd.f));
            if (fd.b) fprintf(f, "%s=%d\n", fd.key, (s.ly.*(fd.b)) ? 1 : 0);
            if (fd.i) fprintf(f, "%s=%d\n", fd.key, s.ly.*(fd.i));
            if (fd.accentIdx >= 0) fprintf(f, "%s=%.4f\n", fd.key, s.ly.accent[fd.accentIdx]);
        }
        for (const auto& fd : kAfFields) {
            Settings& m = const_cast<Settings&>(s);   // the getters only take a reference to a member
            if (fd.i) fprintf(f, "%s=%d\n", fd.key, *fd.i(m));
            if (fd.b) fprintf(f, "%s=%d\n", fd.key, *fd.b(m) ? 1 : 0);
            if (fd.f) fprintf(f, "%s=%.4f\n", fd.key, *fd.f(m));
        }
        for (size_t ri = 0; ri < s.af.appRules.size() && ri < 16; ri++) {
            const auto& r = s.af.appRules[ri];
            if (!r.exe.empty())
                fprintf(f, "af.rule%zu=%s|%d|%.3f|%d\n", ri, r.exe.c_str(), r.action, r.clarity, r.preset);
        }
        fprintf(f, "userPreset=%s\n", s.userPreset.c_str());
        fprintf(f, "liveCity=%s\n", s.liveCity.c_str());
    }
    fclose(f);
    return MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING) != 0;
}
}

bool Settings::Exists() { return GetFileAttributesW(Path().c_str()) != INVALID_FILE_ATTRIBUTES; }
void Settings::Load() { LoadIni(Path(), *this, false); }
void Settings::Save() const { SaveIni(Path(), *this, false); }

// Takes the eased (smoothly crossfading) values from prev and keeps everything else as it is: a per-monitor copy that
// is rebuilt from the user's settings each frame still crossfades, while every switch and new field follows at once.
void Settings::KeepEasedFrom(const Settings& prev) {
    for (const auto& fd : kFields)
        if (fd.f && fd.rate > 0) this->*(fd.f) = prev.*(fd.f);
    clarity = prev.clarity;
}

void Settings::EaseWeather(const Settings& target, float dt) {
    // Each value eases at its own rate but never slower than ~2 s per e-fold, and a linear step finishes the
    // exponential tail: a change of weather is complete after 6-8 s instead of lingering faintly for half a minute.
    for (const auto& fd : kFields)
        if (fd.f && fd.rate > 0) {
            float& v = this->*(fd.f);
            const float t = target.*(fd.f);
            v = Approach(v, t, std::max(fd.rate, 0.55f), dt);
            // snow clears quickly when it stops (it lingered for ages); everything else keeps its pace
            const bool fastOut = (fd.f == &Settings::snow || fd.f == &Settings::snowPile) && t < v;
            if (fastOut) v = Approach(v, t, 1.8f, dt);
            const float step = (fastOut ? 0.25f : 0.06f) * (fd.hi - fd.lo) * dt;
            v = std::abs(t - v) <= step ? t : v + (t > v ? step : -step);
        }
    clarity = Approach(clarity, target.clarity, 4.0f, dt);
}

bool Settings::SaveUserPreset(const std::string& name) const {
    if (CleanName(name).empty()) return false;
    return SaveIni(PresetPath(name), *this, true);
}

bool Settings::ApplyUserPreset(const std::string& name) {
    if (!LoadIni(PresetPath(name), *this, true)) return false;
    preset = -1;
    userPreset = CleanName(name);
    return true;
}

void Settings::DeleteUserPreset(const std::string& name) { DeleteFileW(PresetPath(name).c_str()); }

std::vector<std::string> Settings::UserPresets() {
    std::vector<std::string> out;
    std::error_code ec;
    for (auto& e : std::filesystem::directory_iterator(PresetDir(), ec))
        if (e.path().extension() == L".ini") out.push_back(Narrow(e.path().stem().wstring()));
    std::sort(out.begin(), out.end());
    return out;
}

// ---- share codes: "OC1-" + base64url of [version][count][one byte per weather value][crc16]
namespace {
const char* kB64 = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
uint16_t Crc16(const unsigned char* p, size_t n) {
    uint16_t c = 0xFFFF;
    for (size_t i = 0; i < n; i++) {
        c ^= (uint16_t)(p[i] << 8);
        for (int k = 0; k < 8; k++) c = (c & 0x8000) ? (uint16_t)((c << 1) ^ 0x1021) : (uint16_t)(c << 1);
    }
    return c;
}
int WeatherFieldCount() { int n = 0; for (const auto& fd : kFields) if (fd.f && fd.rate > 0) n++; return n; }
}

std::string Settings::ShareCode() const {
    std::vector<unsigned char> b{1, (unsigned char)WeatherFieldCount()};
    for (const auto& fd : kFields) {
        if (!(fd.f && fd.rate > 0)) continue;
        float t = (std::clamp(this->*(fd.f), fd.lo, fd.hi) - fd.lo) / (fd.hi - fd.lo);
        b.push_back((unsigned char)std::lround(t * 255.0f));
    }
    uint16_t c = Crc16(b.data(), b.size());
    b.push_back((unsigned char)(c >> 8)); b.push_back((unsigned char)(c & 0xFF));
    std::string o = "OC1-";
    for (size_t i = 0; i < b.size(); i += 3) {
        uint32_t v = b[i] << 16 | (i + 1 < b.size() ? b[i + 1] << 8 : 0) | (i + 2 < b.size() ? b[i + 2] : 0);
        o += kB64[v >> 18 & 63]; o += kB64[v >> 12 & 63];
        if (i + 1 < b.size()) o += kB64[v >> 6 & 63];
        if (i + 2 < b.size()) o += kB64[v & 63];
    }
    return o;
}

bool Settings::ApplyShareCode(const std::string& in, std::string* err) {
    auto fail = [&](const char* m) { if (err) *err = m; return false; };
    std::string code;
    for (char ch : in) if (!isspace((unsigned char)ch)) code += ch;     // pasted text often carries line breaks and spaces
    if (code.size() < 4 || strncmp(code.c_str(), "OC1-", 4) != 0) return fail("That is not an overcast code (it starts with OC1-).");
    std::vector<unsigned char> b;
    uint32_t acc = 0; int bits = 0;
    for (size_t i = 4; i < code.size(); i++) {
        const char* p = strchr(kB64, code[i]);
        if (!p || !code[i]) return fail("The code has characters that do not belong in it.");
        acc = acc << 6 | (uint32_t)(p - kB64); bits += 6;
        if (bits >= 8) { bits -= 8; b.push_back((unsigned char)(acc >> bits & 0xFF)); }
        if (b.size() > 512) return fail("The code is too long.");
    }
    const int n = WeatherFieldCount();
    const int cn = b.size() >= 2 ? b[1] : 0;   // the number of values in the code: older codes carry fewer than this version has
    if (cn > n || b.size() != (size_t)cn + 4) return fail("The code is cut short, or from a different version of overcast.");
    if (b[0] != 1) return fail("The code is from a different version of overcast.");
    if (Crc16(b.data(), b.size() - 2) != (uint16_t)(b[b.size() - 2] << 8 | b[b.size() - 1])) return fail("The code is damaged (a character is wrong or missing).");
    int k = 2, idx = 0;
    const Settings defaults;
    for (const auto& fd : kFields) {
        if (!(fd.f && fd.rate > 0)) continue;
        if (idx++ >= cn) { this->*(fd.f) = defaults.*(fd.f); continue; }   // newer than the code: its default
        float v = fd.lo + b[k++] / 255.0f * (fd.hi - fd.lo);
        if (fd.lo < 0 && std::fabs(v) < 0.006f) v = 0;
        this->*(fd.f) = std::clamp(v, fd.lo, fd.hi);
    }
    preset = -1;
    userPreset.clear();
    return true;
}

void Settings::MusicPreset(int level) {
    // subtle: you notice it in a chorus; musical: the weather plays along; full show: storm on the drop
    static const float v[3][8] = {{0.3f, 0.3f, 0.15f, 0.35f, 0.25f, 0.3f, 0.35f, 0.35f},
                                  {0.6f, 0.55f, 0.4f, 0.65f, 0.5f, 0.55f, 0.65f, 0.6f},
                                  {1.0f, 0.9f, 0.8f, 1.0f, 0.85f, 0.9f, 1.0f, 1.0f}};
    const float* p = v[level < 0 ? 0 : (level > 2 ? 2 : level)];
    musicWeather = 1.0f;
    mwRain = p[0]; mwWind = p[1]; mwLightning = p[2]; mwSnow = p[3]; mwDrops = p[4]; mwFog = p[5]; mwSill = p[6]; mwLight = p[7];
}

const char* kPresetNames[] = {"Drizzle", "Study rain", "Rain on glass", "Downpour", "Thunderstorm",
                              "Window seat", "Foggy morning", "Snowfall", "Blizzard", "Lyrics only", "Hail", "After the storm", "Misty sunrise",
                              "Midnight rain", "Neon drizzle", "Winter night", "Autumn storm", "Northern lights"};
const int kPresetCount = 18;

void Settings::ApplyPreset(int i) {
    Settings keep = *this;
    *this = Settings{};
    // keep behaviour, audio, lyrics and the viewability choice
    windowsAreRoofs = keep.windowsAreRoofs; iconSnow = keep.iconSnow; wallpaperMode = keep.wallpaperMode; keepFocusClear = keep.keepFocusClear;
    cursorInteracts = keep.cursorInteracts; cursorAttract = keep.cursorAttract; breath = keep.breath; pauseFullscreen = keep.pauseFullscreen; showInCapture = keep.showInCapture; snowmen = keep.snowmen; fpsCap = keep.fpsCap; halfResAtmo = keep.halfResAtmo;
    parallax = keep.parallax; stormFronts = keep.stormFronts; stormDepth = keep.stormDepth; fluidWind = keep.fluidWind; ambilight = keep.ambilight;
    ly = keep.ly; lyricsBehindGlass = keep.lyricsBehindGlass; clarity = keep.clarity; reflectStrength = keep.reflectStrength;
    lyricWeather = keep.lyricWeather; lyricScrim = keep.lyricScrim; musicWeather = keep.musicWeather;
    mwRain = keep.mwRain; mwWind = keep.mwWind; mwLightning = keep.mwLightning; mwSnow = keep.mwSnow;
    mwDrops = keep.mwDrops; mwFog = keep.mwFog; mwSill = keep.mwSill; mwLight = keep.mwLight; dropQuality = keep.dropQuality; mwLook = keep.mwLook; songWeather = keep.songWeather; windowShadows = keep.windowShadows; windowDepth = keep.windowDepth; thunderShake = keep.thunderShake; uiPage = keep.uiPage; uiAdv = keep.uiAdv;
    af = keep.af;
    sunAuto = keep.sunAuto; sunSide = keep.sunSide; dayNight = keep.dayNight; latitude = keep.latitude;
    season = keep.season; liveWeather = keep.liveWeather; liveCity = keep.liveCity;
    for (int m = 0; m < 4; m++) { monEnabled[m] = keep.monEnabled[m]; monScale[m] = keep.monScale[m]; monPreset[m] = keep.monPreset[m]; }
    sound = keep.sound; volume = keep.volume; rainVolume = keep.rainVolume; windVolume = keep.windVolume; thunderVolume = keep.thunderVolume;
    preset = i;
    switch (i) {
    case 0: // Drizzle: a few thin streaks, a lightly speckled pane
        reflect = 0.25f; rain = 0.14f; rainSpeed = 0.4f; rainLength = 0.35f; splashes = 0.4f; glass = 0.3f; dropSize = 0.35f; mist = 0.15f; fog = 0.05f;
        storm = 0; wind = 0.06f; gusts = 0.15f; darkness = 0.06f; vignette = 0.15f; break;
    case 1: // Study rain: steady and calm
        rain = 0.3f; rainSpeed = 0.5f; glass = 0.5f; fog = 0.1f; storm = 0; wind = 0.1f; gusts = 0.2f; darkness = 0.1f; vignette = 0.25f; break;
    case 2: // Rain on glass: little in the air, a pane full of fat drops
        reflect = 0.5f; rain = 0.15f; glass = 0.9f; dropSize = 0.65f; roundness = 0.3f; shading = 0.8f; fog = 0; mist = 0; storm = 0; wind = 0.05f;
        darkness = 0.12f; break;
    case 3: // Downpour
        reflect = 0.7f; rain = 0.95f; rainSpeed = 0.8f; rainLength = 0.7f; splashes = 1; glass = 0.8f; fog = 0; mist = 0; haze = 0.18f; storm = 0; stormClouds = 0;
        wind = 0.35f; gusts = 0.7f; darkness = 0.3f; vignette = 0.45f; break;
    case 4: // Thunderstorm
        reflect = 0.75f; rain = 0.85f; rainSpeed = 0.85f; rainLength = 0.75f; glass = 0.7f; fog = 0; mist = 0; haze = 0.12f; storm = 0.85f; stormClouds = 0.9f; lightning = 1;
        wind = 0.45f; gusts = 0.9f; darkness = 0.42f; vignette = 0.55f; break;
    case 5: // Window seat: the world goes soft behind a wet pane
        reflect = 0.6f; rain = 0.3f; rainSpeed = 0.5f; glass = 0.9f; dropSize = 0.7f; roundness = 0.35f; shading = 0.85f; specular = 0.65f; fog = 0.3f; mist = 0.35f;
        focus = 0.3f; storm = 0; wind = 0.08f; darkness = 0.24f; vignette = 0.5f; break;
    case 6: // Foggy morning
        reflect = 0.3f; rain = 0.04f; glass = 0.3f; dropSize = 0.4f; fog = 0.6f; fogRegrow = 0.6f; mist = 0.45f; haze = 0.75f; storm = 0; wind = 0.05f; gusts = 0.1f;
        darkness = 0.06f; vignette = 0.2f; break;
    case 7: // Snowfall
        reflect = 0; rain = 0; glass = 0.08f; fog = 0.2f; mist = 0.1f; haze = 0.15f; storm = 0; snow = 0.55f; snowSize = 0.5f; wind = 0.12f; gusts = 0.35f;
        darkness = 0.12f; vignette = 0.3f; break;
    case 8: // Blizzard
        reflect = 0; rain = 0; glass = 0; fog = 0.35f; mist = 0.1f; haze = 0.4f; storm = 0; stormClouds = 0; snow = 1.0f; snowSize = 0.4f; snowPile = 0.9f; wind = 0.85f; gusts = 1.0f;
        darkness = 0.25f; vignette = 0.5f; break;
    case 9: // Lyrics only: no weather at all, the words move over a clear desktop and mirror in the sill
        rain = 0; splashes = 0; glass = 0; mist = 0; fog = 0; fogRegrow = 0; dirt = 0; focus = 0; haze = 0; groundFog = 0; storm = 0; stormClouds = 0;
        lightning = 0; snow = 0; snowPile = 0; hail = 0; leaves = 0; aurora = 0; sun = 0;
        wind = 0; gusts = 0; darkness = 0; vignette = 0; reflect = 0.6f;
        ly.enabled = true; break;
    case 10: // Hail: pellets bouncing off the window tops over a hard rain
        reflect = 0.5f; rain = 0.35f; rainSpeed = 0.7f; rainLength = 0.5f; hail = 0.7f; hailSize = 0.55f; glass = 0.35f; dropSize = 0.35f; mist = 0;
        haze = 0.08f; storm = 0.3f; stormClouds = 0; wind = 0.3f; gusts = 0.7f; darkness = 0.32f; vignette = 0.45f; break;
    case 11: // After the storm: the sun breaks through, a rainbow, light on the drops that are left
        reflect = 0.65f; rain = 0; glass = 0.55f; dropSize = 0.6f; roundness = 0.35f; shading = 0.8f; specular = 0.9f; dirt = 0.15f; fog = 0; mist = 0.05f;
        haze = 0.12f; storm = 0; wind = 0.08f; gusts = 0.2f; darkness = 0.03f; vignette = 0.2f; sun = 0.85f; sunHeight = 0.45f; break;
    case 12: // Misty sunrise: low fog banks, a low warm sun, clearing slowly
        reflect = 0.25f; rain = 0; glass = 0.2f; dropSize = 0.4f; fog = 0.2f; mist = 0.2f; haze = 0.3f; storm = 0; wind = 0.04f; gusts = 0.1f;
        darkness = 0.04f; vignette = 0.2f; groundFog = 0.85f; fogClearing = 0.5f; sun = 0.7f; sunHeight = 0.1f; break;
    case 13: // Midnight rain: deep nocturnal gloom, steady rain, glossy dark reflections, moody cloud deck
        reflect = 0.85f; rain = 0.58f; rainSpeed = 0.62f; rainLength = 0.6f; splashes = 0.8f; glass = 0.72f; dropSize = 0.58f;
        roundness = 0.32f; shading = 0.85f; specular = 0.72f; fog = 0; mist = 0; haze = 0.16f; storm = 0; stormClouds = 0;
        wind = 0.18f; gusts = 0.45f; darkness = 0.58f; vignette = 0.68f; break;
    case 14: // Neon drizzle: wet glass that mirrors screen colours, light drifting drizzle, punchy glints
        reflect = 0.95f; rain = 0.22f; rainSpeed = 0.45f; rainLength = 0.42f; splashes = 0.5f; glass = 0.85f; dropSize = 0.68f;
        roundness = 0.42f; shading = 0.9f; specular = 0.95f; dispersion = 0.85f; fog = 0; mist = 0; haze = 0.2f; focus = 0.18f;
        storm = 0.0f; wind = 0.06f; gusts = 0.15f; darkness = 0.48f; vignette = 0.58f; break;
    case 15: // Winter night: quiet dark snowfall, soft frost-forming condensation, deep cold sky
        reflect = 0; rain = 0; glass = 0.05f; fog = 0.28f; mist = 0.12f; haze = 0.22f; storm = 0; stormClouds = 0;
        snow = 0.62f; snowSize = 0.55f; snowPile = 0.75f; bokeh = 0.8f; wind = 0.10f; gusts = 0.25f; darkness = 0.52f; vignette = 0.65f; break;
    case 16: // Autumn storm: leaves torn off the trees and driven across the screen by gusty wind, showers, distant thunder
        reflect = 0.5f; rain = 0.4f; rainSpeed = 0.7f; rainLength = 0.6f; glass = 0.55f; fog = 0; mist = 0; haze = 0.15f;
        storm = 0.3f; stormClouds = 0; leaves = 0.85f; wind = 0.65f; gusts = 0.95f; darkness = 0.3f; vignette = 0.45f; break;
    case 17: // Northern lights: a clear cold night, the aurora folding across the sky, a few slow flakes
        reflect = 0; rain = 0; glass = 0.1f; fog = 0.1f; mist = 0.05f; haze = 0.1f; storm = 0; stormClouds = 0;
        aurora = 1.0f; snow = 0.15f; snowSize = 0.45f; snowPile = 0.4f; bokeh = 0.6f; wind = 0.05f; gusts = 0.1f; darkness = 0.55f; vignette = 0.55f; break;
    }
}
