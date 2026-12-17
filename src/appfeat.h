#pragma once
#include "common.h"
#include "settings.h"
#include <string>

// App features around the weather: global hotkeys, battery saver, time-of-day schedule and the focus timer.
namespace appfeat {
enum Action { kNextPreset, kPrevPreset, kClearGlass, kToggleLyrics, kTogglePause, kSaveClip, kSummonStorm, kSqueegee, kActionCount };
const char* ActionName(int a);

// ---- hotkeys (main thread). code = modifiers (MOD_*) << 16 | virtual key, 0 = none
constexpr int kHotkeyBaseId = 100;               // WM_HOTKEY wParam = base + action
std::string HotkeyText(int code);                 // "Ctrl + Alt + W", or "none"
void Init(HWND wnd);
void Shutdown();
void SyncHotkeys(const Settings& s);              // register what the settings ask for; cheap, call every frame
void CaptureHotkeys(bool on);                     // while the UI listens for a new combination, nothing is registered
// 0 fine (or none), 1 another program owns the combination, 2 another overcast action uses the same one
int HotkeyStatus(int action, const Settings& s);

// ---- battery saver
bool BatterySaving();
std::string BatteryText(const Settings& s);       // for the settings window

// ---- schedule: returns the built-in preset to switch to when a time slot has just begun, else -1
int ScheduleTick(const Settings& s);
std::string ScheduleText(const Settings& s);      // which slot is in force now

// ---- focus timer
void FocusStart(int minutes);
void FocusStop();
bool FocusActive();
double FocusRemaining();                          // seconds

// The settings the weather runs on this frame: the user's, with battery saver, focus timer and per-app rules laid over them.
void Effective(const Settings& user, Settings& run, const std::string& fgExe = {}, bool* appPaused = nullptr);
// Recent non-shell foreground app names (updated by main loop for the per-app rules UI).
void SetRecentApps(const std::vector<std::string>& recent, const std::string& active);
const std::vector<std::string>& RecentApps();
const std::string& ActiveApp();
}
