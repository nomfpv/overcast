#include "settings.h"
#include "common.h"
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <cctype>
#include <filesystem>

namespace {
// rate > 0 marks a weather value: it belongs to presets and eases at that rate (1/s) when it changes
struct Field { const char* key; float* f = nullptr; bool* b = nullptr; int* i = nullptr; float rate = 0; };

Field W(const char* key, float* f, float rate = 2.0f) { return Field{key, f, nullptr, nullptr, rate}; }
Field F(const char* key, float* f) { return Field{key, f}; }
Field B(const char* key, bool* b) { return Field{key, nullptr, b}; }
Field I(const char* key, int* i) { return Field{key, nullptr, nullptr, i}; }

std::vector<Field> Fields(Settings& s) {
    return {
        W("rain", &s.rain, 0.6f), W("rainSpeed", &s.rainSpeed), W("rainLength", &s.rainLength), W("splashes", &s.splashes),
        W("glass", &s.glass, 0.6f), W("dropSize", &s.dropSize), W("refraction", &s.refraction, 3),
        W("fog", &s.fog, 0.4f), W("fogRegrow", &s.fogRegrow),
        W("stickiness", &s.stickiness), W("slideSpeed", &s.slideSpeed), W("beads", &s.beads),
        W("roundness", &s.roundness, 3), W("specular", &s.specular, 3), W("rimDark", &s.rimDark, 3),
        W("dispersion", &s.dispersion, 3), W("dropBlur", &s.dropBlur, 3), W("mist", &s.mist, 0.5f),
        W("fogGlow", &s.fogGlow), W("dirt", &s.dirt), W("focus", &s.focus, 1.5f),
        W("storm", &s.storm, 1), W("lightning", &s.lightning, 3),
        W("snow", &s.snow, 0.6f), W("snowSize", &s.snowSize), W("snowPile", &s.snowPile), W("bokeh", &s.bokeh),
        W("wind", &s.wind, 0.8f), W("gusts", &s.gusts, 1), W("darkness", &s.darkness, 0.5f), W("vignette", &s.vignette, 1),
        W("haze", &s.haze, 0.35f), W("shading", &s.shading, 3), W("reflect", &s.reflect, 0.8f),
        F("clarity", &s.clarity), I("preset", &s.preset),
        B("windowsAreRoofs", &s.windowsAreRoofs), B("keepFocusClear", &s.keepFocusClear),
        B("cursorInteracts", &s.cursorInteracts), B("pauseFullscreen", &s.pauseFullscreen), B("showInCapture", &s.showInCapture),
        I("fpsCap", &s.fpsCap),
        B("sound", &s.sound), F("volume", &s.volume), F("rainVolume", &s.rainVolume),
        F("windVolume", &s.windVolume), F("thunderVolume", &s.thunderVolume),
        B("ly.enabled", &s.ly.enabled), I("ly.layout", &s.ly.layout), I("ly.themeSet", &s.ly.themeSet),
        F("ly.chaos", &s.ly.chaos), F("ly.react", &s.ly.react), F("ly.camera", &s.ly.camera), I("ly.background", &s.ly.background),
        F("ly.bgOpacity", &s.ly.bgOpacity), F("ly.dim", &s.ly.dim), B("ly.autoAccent", &s.ly.autoAccent),
        F("ly.accentR", &s.ly.accent[0]), F("ly.accentG", &s.ly.accent[1]), F("ly.accentB", &s.ly.accent[2]), F("ly.offset", &s.ly.offset),
        B("ly.showInfo", &s.ly.showInfo), B("ly.idleClock", &s.ly.idleClock), B("ly.autoSync", &s.ly.autoSync), F("ly.glow", &s.ly.glow), F("ly.hdrBoost", &s.ly.hdrBoost),
        F("ly.scale", &s.ly.scale), I("ly.area", &s.ly.area), B("ly.carry", &s.ly.carry), B("ly.choreo", &s.ly.choreo),
        I("ly.monitor", &s.ly.monitor), B("lyricsBehindGlass", &s.lyricsBehindGlass), I("ly.look2", &s.ly.look), F("ly.variety", &s.ly.variety),
        B("ly.sfx", &s.ly.sfx), F("ly.sfxVolume", &s.ly.sfxVolume), I("ly.sfxLook", &s.ly.sfxLook),
        F("lyricWeather", &s.lyricWeather), F("lyricScrim", &s.lyricScrim), F("music.master", &s.musicWeather),
        F("music.rain", &s.mwRain), F("music.wind", &s.mwWind), F("music.lightning", &s.mwLightning), F("music.snow", &s.mwSnow),
        F("music.drops", &s.mwDrops), F("music.fog", &s.mwFog), F("music.sill", &s.mwSill), F("music.light", &s.mwLight), I("dropQuality", &s.dropQuality), I("ui.page", &s.uiPage), I("ui.adv", &s.uiAdv), F("music.look", &s.mwLook),
    };
}

std::wstring Path() { return AppDataDir() + L"\\settings.ini"; }
std::wstring PresetDir() {
    std::wstring d = AppDataDir() + L"\\presets";
    CreateDirectoryW(d.c_str(), nullptr);
    return d;
}
// names become file names: keep letters, digits, spaces and a few safe marks
std::string CleanName(const std::string& n) {
    std::string o;
    for (unsigned char c : n)
        if (c >= 0x80 || isalnum(c) || c == ' ' || c == '-' || c == '_' || c == '+' || c == '&' || c == '\'') o += (char)c;
    while (!o.empty() && o.back() == ' ') o.pop_back();
    while (!o.empty() && o.front() == ' ') o.erase(o.begin());
    if (o.size() > 40) o.resize(40);
    return o;
}
std::wstring PresetPath(const std::string& name) { return PresetDir() + L"\\" + Widen(CleanName(name)) + L".ini"; }

bool LoadIni(const std::wstring& path, Settings& s, bool weatherOnly) {
    FILE* f = _wfopen(path.c_str(), L"r");
    if (!f) return false;
    char line[256];
    auto fields = Fields(s);
    while (fgets(line, sizeof line, f)) {
        char* eq = strchr(line, '=');
        if (!eq) continue;
        *eq = 0;
        char* val = eq + 1;
        val[strcspn(val, "\r\n")] = 0;
        if (!weatherOnly && strcmp(line, "userPreset") == 0) { s.userPreset = val; continue; }
        for (auto& fd : fields) {
            if (strcmp(fd.key, line) != 0) continue;
            if (weatherOnly && fd.rate <= 0) break;
            if (fd.f) *fd.f = (float)atof(val);
            if (fd.b) *fd.b = atoi(val) != 0;
            if (fd.i) *fd.i = atoi(val);
        }
    }
    fclose(f);
    return true;
}

bool SaveIni(const std::wstring& path, const Settings& s, bool weatherOnly) {
    // write to a temporary file first so a crash never leaves half a settings file behind
    std::wstring tmp = path + L".tmp";
    FILE* f = _wfopen(tmp.c_str(), L"w");
    if (!f) return false;
    for (auto& fd : Fields(const_cast<Settings&>(s))) {
        if (weatherOnly && fd.rate <= 0) continue;
        if (fd.f) fprintf(f, "%s=%.4f\n", fd.key, *fd.f);
        if (fd.b) fprintf(f, "%s=%d\n", fd.key, *fd.b ? 1 : 0);
        if (fd.i) fprintf(f, "%s=%d\n", fd.key, *fd.i);
    }
    if (!weatherOnly) fprintf(f, "userPreset=%s\n", s.userPreset.c_str());
    fclose(f);
    return MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING) != 0;
}
}

bool Settings::Exists() { return GetFileAttributesW(Path().c_str()) != INVALID_FILE_ATTRIBUTES; }
void Settings::Load() { LoadIni(Path(), *this, false); }
void Settings::Save() const { SaveIni(Path(), *this, false); }

void Settings::EaseWeather(const Settings& target, float dt) {
    auto mine = Fields(*this);
    auto theirs = Fields(const_cast<Settings&>(target));
    for (size_t k = 0; k < mine.size(); k++)
        if (mine[k].f && mine[k].rate > 0) *mine[k].f = Approach(*mine[k].f, *theirs[k].f, mine[k].rate, dt);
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
                              "Window seat", "Foggy morning", "Snowfall", "Blizzard", "Lyrics only"};
const int kPresetCount = 10;

void Settings::ApplyPreset(int i) {
    Settings keep = *this;
    *this = Settings{};
    // keep behaviour, audio, lyrics and the viewability choice
    windowsAreRoofs = keep.windowsAreRoofs; keepFocusClear = keep.keepFocusClear;
    cursorInteracts = keep.cursorInteracts; pauseFullscreen = keep.pauseFullscreen; showInCapture = keep.showInCapture; fpsCap = keep.fpsCap;
    ly = keep.ly; lyricsBehindGlass = keep.lyricsBehindGlass; clarity = keep.clarity;
    lyricWeather = keep.lyricWeather; lyricScrim = keep.lyricScrim; musicWeather = keep.musicWeather;
    mwRain = keep.mwRain; mwWind = keep.mwWind; mwLightning = keep.mwLightning; mwSnow = keep.mwSnow;
    mwDrops = keep.mwDrops; mwFog = keep.mwFog; mwSill = keep.mwSill; mwLight = keep.mwLight; dropQuality = keep.dropQuality; mwLook = keep.mwLook; uiPage = keep.uiPage; uiAdv = keep.uiAdv;
    sound = keep.sound; volume = keep.volume; rainVolume = keep.rainVolume; windVolume = keep.windVolume; thunderVolume = keep.thunderVolume;
    preset = i;
    switch (i) {
    case 0: // Drizzle: a few thin streaks, a lightly speckled pane
        reflect = 0.25f; rain = 0.14f; rainSpeed = 0.4f; rainLength = 0.35f; splashes = 0.4f; glass = 0.3f; dropSize = 0.35f; mist = 0.15f; fog = 0.05f;
        storm = 0; wind = 0.06f; gusts = 0.15f; darkness = 0.06f; vignette = 0.15f; break;
    case 1: // Study rain: steady and calm
        rain = 0.3f; rainSpeed = 0.5f; glass = 0.5f; fog = 0.1f; storm = 0; wind = 0.1f; gusts = 0.2f; darkness = 0.1f; vignette = 0.25f; break;
    case 2: // Rain on glass: little in the air, a pane full of fat drops
        reflect = 0.5f; rain = 0.15f; glass = 0.9f; dropSize = 0.65f; roundness = 0.3f; shading = 0.8f; fog = 0.22f; mist = 0.3f; storm = 0; wind = 0.05f;
        darkness = 0.12f; break;
    case 3: // Downpour
        reflect = 0.7f; rain = 0.95f; rainSpeed = 0.8f; rainLength = 0.7f; splashes = 1; glass = 0.8f; fog = 0.2f; mist = 0.4f; haze = 0.18f; storm = 0.15f;
        wind = 0.35f; gusts = 0.7f; darkness = 0.3f; vignette = 0.45f; break;
    case 4: // Thunderstorm
        reflect = 0.75f; rain = 0.85f; rainSpeed = 0.85f; rainLength = 0.75f; glass = 0.7f; fog = 0.15f; mist = 0.35f; haze = 0.12f; storm = 0.85f; lightning = 1;
        wind = 0.45f; gusts = 0.9f; darkness = 0.42f; vignette = 0.55f; break;
    case 5: // Window seat: the world goes soft behind a wet pane
        reflect = 0.6f; rain = 0.3f; rainSpeed = 0.5f; glass = 0.9f; dropSize = 0.7f; roundness = 0.35f; shading = 0.85f; specular = 0.65f; fog = 0.3f; mist = 0.35f;
        focus = 0.3f; storm = 0.08f; wind = 0.08f; darkness = 0.24f; vignette = 0.5f; break;
    case 6: // Foggy morning
        reflect = 0.3f; rain = 0.04f; glass = 0.3f; dropSize = 0.4f; fog = 0.6f; fogRegrow = 0.6f; mist = 0.45f; haze = 0.75f; storm = 0; wind = 0.05f; gusts = 0.1f;
        darkness = 0.06f; vignette = 0.2f; break;
    case 7: // Snowfall
        reflect = 0; rain = 0; glass = 0.08f; fog = 0.2f; mist = 0.1f; haze = 0.15f; storm = 0; snow = 0.55f; snowSize = 0.5f; wind = 0.12f; gusts = 0.35f;
        darkness = 0.12f; vignette = 0.3f; break;
    case 8: // Blizzard
        reflect = 0; rain = 0; glass = 0; fog = 0.35f; mist = 0.1f; haze = 0.4f; storm = 0; snow = 1.0f; snowSize = 0.4f; snowPile = 0.9f; wind = 0.85f; gusts = 1.0f;
        darkness = 0.25f; vignette = 0.5f; break;
    case 9: // Lyrics only: no weather at all, the words move over a clear desktop
        rain = 0; splashes = 0; glass = 0; mist = 0; fog = 0; dirt = 0; focus = 0; haze = 0; storm = 0; snow = 0; snowPile = 0;
        wind = 0; gusts = 0; darkness = 0; vignette = 0; reflect = 0;
        ly.enabled = true; break;
    }
}
