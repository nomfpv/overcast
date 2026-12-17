#include "appfeat.h"
#include <cstdio>

namespace appfeat {
namespace {
HWND g_wnd{};
bool g_capture = false;
int g_reg[kActionCount] = {};              // combination registered for each action (0 = none)
double g_retryAt[kActionCount] = {};
int g_status[kActionCount] = {};

bool g_onBattery = false, g_saver = false;
int g_percent = -1;
double g_powerAt = -100;
bool g_saving = false;

int g_slot = -2;                           // schedule slot last switched to (-2 = none yet)
double g_schedAt = -100;

double g_focusStart = -1, g_focusLen = 0;
constexpr double kFocusIn = 20, kFocusOut = 60;   // seconds of fade at each end
std::vector<std::string> g_recentApps;
std::string g_activeApp;

const char* kNames[kActionCount] = {"next preset", "previous preset", "clear the glass", "toggle lyrics", "pause the weather", "save snapshot", "summon a storm", "squeegee the glass"};

void Unregister(int a) {
    if (g_reg[a]) UnregisterHotKey(g_wnd, kHotkeyBaseId + a);
    g_reg[a] = 0;
}
}

const char* ActionName(int a) { return a >= 0 && a < kActionCount ? kNames[a] : ""; }

std::string HotkeyText(int code) {
    if (!(code & 0xFFFF)) return "none";
    std::string o;
    const int m = code >> 16, vk = code & 0xFFFF;
    if (m & MOD_CONTROL) o += "Ctrl + ";
    if (m & MOD_ALT) o += "Alt + ";
    if (m & MOD_SHIFT) o += "Shift + ";
    if (m & MOD_WIN) o += "Win + ";
    if ((vk >= 'A' && vk <= 'Z') || (vk >= '0' && vk <= '9')) o += (char)vk;
    else if (vk >= VK_F1 && vk <= VK_F24) o += "F" + std::to_string(vk - VK_F1 + 1);
    else {
        const char* n = nullptr;
        switch (vk) {
        case VK_LEFT: n = "Left"; break;      case VK_RIGHT: n = "Right"; break;
        case VK_UP: n = "Up"; break;          case VK_DOWN: n = "Down"; break;
        case VK_PRIOR: n = "PageUp"; break;   case VK_NEXT: n = "PageDown"; break;
        case VK_HOME: n = "Home"; break;      case VK_END: n = "End"; break;
        case VK_INSERT: n = "Insert"; break;  case VK_DELETE: n = "Delete"; break;
        case VK_SPACE: n = "Space"; break;
        }
        o += n ? n : "?";
    }
    return o;
}

void Init(HWND wnd) { g_wnd = wnd; }

void Shutdown() {
    for (int a = 0; a < kActionCount; a++) Unregister(a);
    g_wnd = nullptr;
}

void CaptureHotkeys(bool on) { g_capture = on; }

void SyncHotkeys(const Settings& s) {
    if (!g_wnd) return;
    const double now = NowSeconds();
    for (int a = 0; a < kActionCount; a++) {
        int want = (s.af.hotkeys && !g_capture) ? s.af.hotkey[a] : 0;
        if (want && !(want & 0xFFFF)) want = 0;
        bool dup = false;                               // the earlier action keeps a combination two actions share
        for (int b = 0; b < a && want; b++) if (s.af.hotkey[b] == want && s.af.hotkeys) dup = true;
        if (dup) { Unregister(a); g_status[a] = 2; continue; }
        if (g_reg[a] != want) { Unregister(a); g_retryAt[a] = 0; g_status[a] = 0; }
        if (want && !g_reg[a] && now >= g_retryAt[a]) {
            // another program may let go of the combination later: look again every few seconds
            if (RegisterHotKey(g_wnd, kHotkeyBaseId + a, (UINT)(want >> 16) | MOD_NOREPEAT, (UINT)(want & 0xFFFF))) { g_reg[a] = want; g_status[a] = 0; }
            else { g_status[a] = 1; g_retryAt[a] = now + 5; }
        }
    }
}

int HotkeyStatus(int a, const Settings& s) {
    if (a < 0 || a >= kActionCount || !s.af.hotkeys || !s.af.hotkey[a]) return 0;
    for (int b = 0; b < a; b++) if (s.af.hotkey[b] == s.af.hotkey[a]) return 2;
    return g_capture ? 0 : g_status[a];
}

// ---------------------------------------------------------------- battery

static void ReadPower() {
    SYSTEM_POWER_STATUS ps{};
    if (!GetSystemPowerStatus(&ps)) return;
    g_onBattery = ps.ACLineStatus == 0;
    g_percent = ps.BatteryLifePercent <= 100 ? ps.BatteryLifePercent : -1;
    g_saver = (ps.SystemStatusFlag & 1) != 0;
}

bool BatterySaving() { return g_saving; }

std::string BatteryText(const Settings& s) {
    if (g_powerAt < 0) { ReadPower(); g_powerAt = NowSeconds(); }
    char b[96];
    if (!g_onBattery) return "On mains power.";
    if (g_percent >= 0) snprintf(b, sizeof b, "On battery, %d%%%s.", g_percent, g_saver ? ", Windows battery saver on" : "");
    else snprintf(b, sizeof b, "On battery.");
    std::string o = b;
    if (g_saving) o += " Saving power now.";
    else if (s.af.batteryMode == 2) o += " Saves below 20% or with battery saver.";
    return o;
}

// ---------------------------------------------------------------- schedule

static int SlotNow(const Settings& s) {
    SYSTEMTIME st;
    GetLocalTime(&st);
    const int now = st.wHour * 60 + st.wMinute;
    int best = -1, latest = -1;
    for (int i = 0; i < 4; i++) {
        if (s.af.schedPreset[i] < 0) continue;
        if (latest < 0 || s.af.schedTime[i] > s.af.schedTime[latest]) latest = i;
        if (s.af.schedTime[i] <= now && (best < 0 || s.af.schedTime[i] > s.af.schedTime[best])) best = i;
    }
    return best >= 0 ? best : latest;     // before the first time of the day: the last one of yesterday still holds
}

int ScheduleTick(const Settings& s) {
    if (!s.af.schedule) { g_slot = -2; return -1; }
    const double now = NowSeconds();
    if (now - g_schedAt < 1.0) return -1;
    g_schedAt = now;
    const int slot = SlotNow(s);
    if (slot < 0 || slot == g_slot) return -1;
    g_slot = slot;
    LOG("schedule: slot %d -> preset %d", slot, s.af.schedPreset[slot]);
    return s.af.schedPreset[slot];
}

std::string ScheduleText(const Settings& s) {
    if (!s.af.schedule) return "Off.";
    const int slot = SlotNow(s);
    if (slot < 0) return "Pick a preset for at least one time.";
    char b[96];
    snprintf(b, sizeof b, "Now: %02d:%02d, %s.", s.af.schedTime[slot] / 60, s.af.schedTime[slot] % 60, kPresetNames[std::clamp(s.af.schedPreset[slot], 0, kPresetCount - 1)]);
    return b;
}

// ---------------------------------------------------------------- focus timer

void FocusStart(int minutes) { g_focusStart = NowSeconds(); g_focusLen = minutes * 60.0; LOG("focus: %d min", minutes); }
void FocusStop() { g_focusStart = -1; }
bool FocusActive() { return g_focusStart >= 0 && NowSeconds() - g_focusStart < g_focusLen; }
double FocusRemaining() { return FocusActive() ? g_focusLen - (NowSeconds() - g_focusStart) : 0; }

void SetRecentApps(const std::vector<std::string>& recent, const std::string& active) {
    g_recentApps = recent;
    g_activeApp = active;
}
const std::vector<std::string>& RecentApps() { return g_recentApps; }
const std::string& ActiveApp() { return g_activeApp; }

// ---------------------------------------------------------------- the settings the weather runs on

void Effective(const Settings& user, Settings& run, const std::string& fgExe, bool* appPaused) {
    run = user;   // copies into the same buffers each frame: no allocation
    if (appPaused) *appPaused = false;
    const double now = NowSeconds();
    if (now - g_powerAt > 5) { ReadPower(); g_powerAt = now; }
    if (!fgExe.empty() && !user.af.appRules.empty()) {
        for (const auto& rule : user.af.appRules) {
            if (rule.exe.empty() || rule.exe != fgExe) continue;
            if (rule.action == 0) {
                if (appPaused) *appPaused = true;
            } else if (rule.action == 1) {
                run.clarity = std::max(run.clarity, rule.clarity);
            } else if (rule.action == 2 && rule.preset >= 0 && rule.preset < kPresetCount) {
                run.ApplyPreset(rule.preset);
            }
            break;
        }
    }
    if (g_focusStart >= 0) {
        const double e = now - g_focusStart;
        if (e >= g_focusLen) g_focusStart = -1;
        else {
            auto ss = [](double x) { x = std::clamp(x, 0.0, 1.0); return (float)(x * x * (3 - 2 * x)); };
            const double out = std::min(kFocusOut, g_focusLen * 0.25);
            const float env = std::min(ss(e / kFocusIn), ss((g_focusLen - e) / out));
            const float dense = user.af.focusRain / 100.0f;
            run.rain = Lerp(run.rain, std::max(run.rain, dense), env);
            run.glass = Lerp(run.glass, std::max(run.glass, 0.6f), env);
            run.storm = Lerp(run.storm, 0.0f, env);           // steady rain, no thunder to break the concentration
            run.rainVolume = Lerp(run.rainVolume, 1.0f, env);
            if (user.sound) run.volume = Lerp(run.volume, std::max(run.volume, 0.5f), env);
            else { run.sound = true; run.volume = 0.5f * env; run.thunderVolume = 0; run.windVolume *= 0.3f; }
        }
    }
    // the battery saver last, so it also scales a preset picked by a per-app rule or the focus timer's rain
    const int mode = user.af.batteryMode;
    g_saving = g_onBattery && (mode == 1 || (mode == 2 && ((g_percent >= 0 && g_percent <= 20) || g_saver)));
    if (g_saving) {
        const int cap = user.af.batteryFps;
        if (cap > 0 && (run.fpsCap == 0 || run.fpsCap > cap)) run.fpsCap = cap;
        if (user.af.batteryQuality) {
            run.dropQuality = 0;
            run.rain *= 0.6f; run.snow *= 0.6f; run.splashes *= 0.6f;
        }
    }
}
}
