#include "common.h"
#include "gpu.h"
#include "overlay.h"
#include "settings.h"
#include "ui.h"
#include "audio.h"
#include "lyrics.h"
#include "media.h"
#include "kinetic.h"
#include "textfx.h"
#include "analyzer.h"
#include "sync.h"
#include "beat.h"
#include "lyric_sfx.h"
#include <shellapi.h>
#include <dwmapi.h>
#include <cstdarg>
#include <cstdio>
#include <filesystem>
#include <shlobj.h>
#include <wtsapi32.h>

bool SaveSnapshot(Overlay& o, const std::wstring& path);
extern bool g_snapshotMode;

// ---------------------------------------------------------------- utilities

static FILE* g_log = nullptr;
void LogLine(const char* fmt, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    OutputDebugStringA(buf);
    OutputDebugStringA("\n");
    if (!g_log) {
        // OVERCAST_LOG=<path> sends the log elsewhere, so several test runs can go on side by side
        wchar_t alt[MAX_PATH];
        DWORD n = GetEnvironmentVariableW(L"OVERCAST_LOG", alt, MAX_PATH);
        // every run that is not the plain overlay (any other --flag: snapshot, demo, tests) logs to log-test.txt, so the live log survives
        bool testRun = false;
        int ac = 0;
        if (wchar_t** av = CommandLineToArgvW(GetCommandLineW(), &ac)) {
            for (int i = 1; i < ac; i++)
                if (wcsncmp(av[i], L"--", 2) == 0 && wcscmp(av[i], L"--settings") != 0 && wcscmp(av[i], L"--show-in-capture") != 0) testRun = true;
            LocalFree(av);
        }
        g_log = _wfopen(n > 0 && n < MAX_PATH ? alt : (AppDataDir() + (testRun ? L"\\log-test.txt" : L"\\log.txt")).c_str(), L"w");
    }
    if (g_log) { fprintf(g_log, "%8.3f %s\n", NowSeconds(), buf); fflush(g_log); }
}

double NowSeconds() {
    static LARGE_INTEGER freq{}, start{};
    if (!freq.QuadPart) { QueryPerformanceFrequency(&freq); QueryPerformanceCounter(&start); }
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return double(t.QuadPart - start.QuadPart) / double(freq.QuadPart);
}

std::wstring ExeDir() {
    wchar_t p[MAX_PATH];
    GetModuleFileNameW(nullptr, p, MAX_PATH);
    return std::filesystem::path(p).parent_path().wstring();
}

std::wstring AppDataDir() {
    static std::wstring dir;
    if (dir.empty()) {
        PWSTR p = nullptr;
        SHGetKnownFolderPath(FOLDERID_RoamingAppData, 0, nullptr, &p);
        dir = std::wstring(p) + L"\\overcast";
        CoTaskMemFree(p);
        CreateDirectoryW(dir.c_str(), nullptr);
    }
    return dir;
}

std::string Narrow(const std::wstring& w) {
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s(n, 0);
    WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), s.data(), n, nullptr, nullptr);
    return s;
}

std::wstring Widen(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    std::wstring w(n, 0);
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), w.data(), n);
    return w;
}

// ---------------------------------------------------------------- app

namespace {
constexpr UINT WM_TRAY = WM_APP + 1;
constexpr int kHotkeyPause = 1;
constexpr UINT_PTR kModalTimer = 7;
void RunFrame();
enum { ID_SETTINGS = 100, ID_PAUSE, ID_QUIT, ID_RESYNC, ID_LYRICS, ID_PRESET0 = 200, ID_USER0 = 300, ID_VIEW0 = 400 };
std::vector<std::string> g_trayUser;   // saved presets as listed in the open tray menu

Settings g_settings;
std::vector<std::unique_ptr<Overlay>> g_overlays;
WindowTracker g_tracker;
bool g_paused = false, g_running = true, g_rebuild = false;
// paused by Windows, not by the user: the session is locked, the PC is going to sleep, or the displays are off.
// Nothing can be seen then, so drawing (and capturing a desktop that is not there) only costs power.
bool g_locked = false, g_suspended = false, g_displayOff = false;
bool SystemPaused() { return g_locked || g_suspended || g_displayOff; }
UINT g_taskbarCreated = 0;         // Explorer (re)started: the tray icon has to be added again
HPOWERNOTIFY g_displayNotify{};
HWND g_msgWnd{};
NOTIFYICONDATAW g_tray{};
bool g_excludeFromCapture = true;
std::wstring g_background;

// Right-click: only the few things you want without opening anything. Song, lyrics and weather live in the flyout
// (left-click).
void ShowTrayMenu() {
    HMENU m = CreatePopupMenu();
    NowPlaying np = kinetic::demo::Active() ? kinetic::demo::Playing() : media::Snapshot();
    bool song = np.valid && !np.title.empty();
    AppendMenuW(m, MF_STRING, ID_SETTINGS, L"Settings");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING | (g_paused ? MF_CHECKED : 0), ID_PAUSE, L"Pause weather\tCtrl+Alt+W");
    AppendMenuW(m, MF_STRING | (g_settings.ly.enabled ? MF_CHECKED : 0), ID_LYRICS, L"Show lyrics");
    AppendMenuW(m, MF_STRING | (song && g_settings.ly.enabled ? 0 : MF_GRAYED), ID_RESYNC, L"Re-sync lyrics");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, ID_QUIT, L"Quit overcast");
    SetMenuDefaultItem(m, ID_SETTINGS, FALSE);
    POINT p;
    GetCursorPos(&p);
    SetForegroundWindow(g_msgWnd);
    SetTimer(g_msgWnd, kModalTimer, 1, nullptr);
    TrackPopupMenu(m, TPM_RIGHTBUTTON, p.x, p.y, 0, g_msgWnd, nullptr);
    KillTimer(g_msgWnd, kModalTimer);
    DestroyMenu(m);
}

LRESULT CALLBACK MsgProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
    case WM_TRAY:
        if (LOWORD(l) == WM_RBUTTONUP || LOWORD(l) == WM_CONTEXTMENU) ShowTrayMenu();
        if (LOWORD(l) == WM_LBUTTONDBLCLK) ui::Show();
        if (LOWORD(l) == WM_LBUTTONUP) ui::ToggleFlyout(g_msgWnd, 1);
        return 0;
    case WM_COMMAND: {
        int id = LOWORD(w);
        if (id == ID_SETTINGS) ui::Show();
        else if (id == ID_PAUSE) g_paused = !g_paused;
        else if (id == ID_QUIT) g_running = false;
        else if (id == ID_RESYNC) sync::Resync();
        else if (id == ID_LYRICS) { g_settings.ly.enabled = !g_settings.ly.enabled; g_settings.Save(); }
        else if (id >= ID_PRESET0 && id < ID_PRESET0 + kPresetCount) { g_settings.ApplyPreset(id - ID_PRESET0); g_settings.Save(); }
        else if (id >= ID_USER0 && id < ID_USER0 + (int)g_trayUser.size()) { g_settings.ApplyUserPreset(g_trayUser[id - ID_USER0]); g_settings.Save(); }
        else if (id >= ID_VIEW0 && id < ID_VIEW0 + 5) { g_settings.clarity = (id - ID_VIEW0) / 4.0f; g_settings.Save(); }
        return 0;
    }
    case WM_CLOSE:
        return 0;
    case WM_TIMER:
        if (w == kModalTimer) RunFrame();
        return 0;
    case WM_HOTKEY:
        if (w == kHotkeyPause) g_paused = !g_paused;
        return 0;
    case WM_DISPLAYCHANGE:
    case WM_DPICHANGED:
        g_rebuild = true;
        return 0;
    case WM_WTSSESSION_CHANGE:
        if (w == WTS_SESSION_LOCK || w == WTS_SESSION_UNLOCK) {
            g_locked = w == WTS_SESSION_LOCK;
            LOG("session %s", g_locked ? "locked: pausing" : "unlocked: resuming");
        }
        return 0;
    case WM_POWERBROADCAST:
        if (w == PBT_APMSUSPEND) { g_suspended = true; LOG("going to sleep: pausing"); }
        else if (w == PBT_APMRESUMEAUTOMATIC || w == PBT_APMRESUMESUSPEND) {
            if (g_suspended) LOG("woke up: resuming");
            g_suspended = false;
            g_rebuild = true;        // monitors may have changed while asleep
        } else if (w == PBT_POWERSETTINGCHANGE) {
            auto* ps = (POWERBROADCAST_SETTING*)l;
            if (ps && ps->PowerSetting == GUID_CONSOLE_DISPLAY_STATE && ps->DataLength >= sizeof(DWORD)) {
                bool off = *(DWORD*)ps->Data == 0;   // 0 off, 1 on, 2 dimmed
                if (off != g_displayOff) LOG("displays %s", off ? "off: pausing" : "on: resuming");
                g_displayOff = off;
            }
        }
        return TRUE;
    }
    if (g_taskbarCreated && m == g_taskbarCreated) {
        Shell_NotifyIconW(NIM_ADD, &g_tray);   // Explorer restarted and forgot every tray icon
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

// ---- frame timing: where the time of one frame goes, logged every few seconds
struct Prof {
    static constexpr int N = 10;
    const char* names[N] = {"sky", "tracker", "overlays", "capture", "lyrics", "weather", "present", "ui", "audio", "wait"};
    double acc[N] = {}, cur[N] = {}, worstParts[N] = {}, worst = 0, busy = 0, since = 0;
    int frames = 0;
} g_prof;

double g_last = 0, g_saveAt = 0, g_fpsAcc = 0;
int g_fpsFrames = 0;
float g_fps = 0;
bool g_inFrame = false;

void BuildOverlays();

// Frame pacing: wait for the next refresh of the fastest monitor. DwmFlush waited for a whole composition after the
// frame was done, which halved the frame rate (about 130 fps on a 240/280 Hz pair).
ComPtr<IDXGIOutput> g_paceOutput;
int g_paceHz = 0;

void PickPaceOutput() {
    g_paceOutput.Reset();
    g_paceHz = 0;
    HMONITOR mon = nullptr;
    for (auto& o : g_overlays) if (o->refreshHz > g_paceHz) { g_paceHz = o->refreshHz; mon = o->monitor; }
    ComPtr<IDXGIAdapter1> ad;
    for (UINT a = 0; g_gpu.factory->EnumAdapters1(a, &ad) != DXGI_ERROR_NOT_FOUND; a++, ad.Reset()) {
        ComPtr<IDXGIOutput> out;
        for (UINT i = 0; ad->EnumOutputs(i, &out) != DXGI_ERROR_NOT_FOUND; i++, out.Reset()) {
            DXGI_OUTPUT_DESC d{};
            out->GetDesc(&d);
            if (d.Monitor == mon) { g_paceOutput = out; LOG("pacing to %d Hz", g_paceHz); return; }
        }
    }
    LOG("pacing: no output for the fastest monitor, using DwmFlush");
}

void WaitForNextRefresh(double frameStart) {
    if (!g_paceOutput || FAILED(g_paceOutput->WaitForVBlank())) { DwmFlush(); return; }
    // a sleeping or switched-off monitor returns at once: never spin
    if (NowSeconds() - frameStart < 0.4 / std::max(g_paceHz, 60)) Sleep(2);
}

// One frame of everything: weather, lyrics, sound, the settings window.
void RunFrame() {
    if (g_inFrame) return;            // never re-enter (a timer may fire while a frame runs)
    g_inFrame = true;
    double now = NowSeconds();
    double dt = std::min(now - g_last, 0.1);
    if (g_snapshotMode && kinetic::demo::Active()) dt = 1.0 / 60;   // fixed steps: demo frames come out the same every run
    g_last = now;
    g_fpsAcc += dt; g_fpsFrames++;
    if (g_fpsAcc > 0.5) { g_fps = (float)(g_fpsFrames / g_fpsAcc); g_fpsAcc = 0; g_fpsFrames = 0; }

    auto t0 = NowSeconds();
    for (double& c : g_prof.cur) c = 0;
    auto lap = [&](int slot) { double t = NowSeconds(); double ms = (t - t0) * 1000; g_prof.acc[slot] += ms; g_prof.cur[slot] += ms; t0 = t; };
    g_gpu.CheckShaderReload();
    if (!g_snapshotMode && ui::TakeHandEdit()) g_sky.eff.EaseWeather(g_settings, 1000.0f);   // a slider applies at once
    g_sky.Update(g_settings, dt, (int)g_overlays.size());
    lap(0);
    g_tracker.Update(dt);
    lap(1);
    POINT cursor;
    GetCursorPos(&cursor);
    // the "SDR content brightness" slider in Windows can move while we run, and no message says so: look again now and then
    static double nextWhiteCheck = 0;
    if (!g_snapshotMode && now > nextWhiteCheck) {
        nextWhiteCheck = now + 2.0;
        for (auto& o : g_overlays) {
            if (o->capture.fixedImage) continue;
            float pw = QueryPaperWhite(o->monitor);
            if (std::abs(pw - o->paperWhite) > 0.005f) { LOG("overlay %d: paper white %.2f -> %.2f", o->index, o->paperWhite, pw); o->paperWhite = pw; }
        }
    }
    const bool sysPaused = SystemPaused();
    for (auto& o : g_overlays) {
        bool fs = g_settings.pauseFullscreen && g_tracker.foregroundFullscreen && g_tracker.foregroundMonitor == o->monitor;
        o->Render(g_tracker, dt, cursor, g_paused || fs || sysPaused, g_settings);
    }
    lap(2);
    lyricsfx::Update(g_settings, g_sky.eff, dt, g_paused || sysPaused);   // right after the lyrics drew this frame
    if (!g_snapshotMode) {
        audio::Update(g_settings, g_sky.eff, dt, g_paused || sysPaused);
        lap(8);
        bool changed = false;
        ui::Render(g_settings, changed, g_fps, g_paused);
        if (changed) g_saveAt = now + 1.0;
        if (g_saveAt > 0 && now > g_saveAt) { g_settings.Save(); g_saveAt = 0; }
        lap(7);
    }
    HRESULT removed = g_gpu.device->GetDeviceRemovedReason();
    if (FAILED(removed)) { LOG("GPU device removed: 0x%08X", (unsigned)removed); g_running = false; }
    double busy = (NowSeconds() - now) * 1000;
    g_prof.busy += busy; g_prof.frames++;
    if (busy > g_prof.worst && g_prof.frames > 1) { g_prof.worst = busy; for (int k = 0; k < Prof::N; k++) g_prof.worstParts[k] = g_prof.cur[k]; }
    if (!g_snapshotMode) {
        if (sysPaused) Sleep(50);   // nothing on screen: tick slowly (vblank waits return at once with the displays off)
        else WaitForNextRefresh(now);
    }
    lap(9);
    if (g_settings.fpsCap > 0) {
        double budget = 1.0 / g_settings.fpsCap - (NowSeconds() - now);
        if (budget > 0.002) Sleep((DWORD)(budget * 1000) - 1);
    }
    if (now - g_prof.since > 10 && g_prof.frames > 0) {
        char line[512]; int n = snprintf(line, sizeof line, "frame: %.0f fps, cpu busy avg %.2f worst %.2f ms |", g_fps, g_prof.busy / g_prof.frames, g_prof.worst);
        for (int k = 0; k < Prof::N; k++) n += snprintf(line + n, sizeof line - n, " %s %.2f", g_prof.names[k], g_prof.acc[k] / g_prof.frames);
        LOG("%s", line);
        n = snprintf(line, sizeof line, "frame: worst one was");
        for (int k = 0; k < Prof::N; k++) if (g_prof.worstParts[k] > 0.3) n += snprintf(line + n, sizeof line - n, " %s %.2f", g_prof.names[k], g_prof.worstParts[k]);
        LOG("%s", line);
        g_prof = Prof{};
        g_prof.since = now;
    }
    g_inFrame = false;
}

void BuildOverlays() {
    for (auto& o : g_overlays) o->Destroy();
    g_overlays.clear();
    std::vector<HMONITOR> mons;
    EnumDisplayMonitors(nullptr, nullptr, [](HMONITOR m, HDC, LPRECT, LPARAM p) -> BOOL {
        ((std::vector<HMONITOR>*)p)->push_back(m);
        return TRUE;
    }, (LPARAM)&mons);
    g_tracker.ownWindows.clear();
    for (size_t i = 0; i < mons.size(); i++) {
        auto o = std::make_unique<Overlay>();
        if (o->Create(mons[i], (int)i, g_excludeFromCapture)) {
            g_tracker.ownWindows.push_back(o->hwnd);
            if (!g_background.empty()) o->capture.LoadImageFile(g_background, o->paperWhite);
            g_overlays.push_back(std::move(o));
        }
    }
    if (ui::Window()) g_tracker.ownWindows.push_back(ui::Window());
    PickPaceOutput();
}
}

// other files report how long their parts of a frame took (slots as in Prof::names)
void ProfLap(int slot, double ms) { g_prof.acc[slot] += ms; g_prof.cur[slot] += ms; }

#include <dbghelp.h>
#pragma comment(lib, "dbghelp.lib")
static LONG WINAPI CrashFilter(EXCEPTION_POINTERS* ep) {
    HANDLE proc = GetCurrentProcess();
    SymSetOptions(SYMOPT_LOAD_LINES | SYMOPT_UNDNAME);
    SymInitialize(proc, nullptr, TRUE);
    LOG("CRASH 0x%08lx at %p", ep->ExceptionRecord->ExceptionCode, ep->ExceptionRecord->ExceptionAddress);
    STACKFRAME64 sf{}; CONTEXT ctx = *ep->ContextRecord;
    sf.AddrPC.Offset = ctx.Rip; sf.AddrFrame.Offset = ctx.Rbp; sf.AddrStack.Offset = ctx.Rsp;
    sf.AddrPC.Mode = sf.AddrFrame.Mode = sf.AddrStack.Mode = AddrModeFlat;
    for (int i = 0; i < 24 && StackWalk64(IMAGE_FILE_MACHINE_AMD64, proc, GetCurrentThread(), &sf, &ctx, nullptr, SymFunctionTableAccess64, SymGetModuleBase64, nullptr); i++) {
        char buf[sizeof(SYMBOL_INFO) + 256]{}; SYMBOL_INFO* si = (SYMBOL_INFO*)buf; si->SizeOfStruct = sizeof(SYMBOL_INFO); si->MaxNameLen = 255;
        DWORD64 d = 0; IMAGEHLP_LINE64 ln{}; ln.SizeOfStruct = sizeof ln; DWORD ld = 0;
        bool hs = SymFromAddr(proc, sf.AddrPC.Offset, &d, si), hl = SymGetLineFromAddr64(proc, sf.AddrPC.Offset, &ld, &ln);
        LOG("  #%d %s %s:%lu", i, hs ? si->Name : "?", hl ? ln.FileName : "", hl ? ln.LineNumber : 0);
    }
    return EXCEPTION_EXECUTE_HANDLER;
}

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
    SetUnhandledExceptionFilter(CrashFilter);
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    // our own taskbar identity: the button groups and pins as "overcast" and Windows looks its icon up fresh
    SetCurrentProcessExplicitAppUserModelID(L"nomfpv.overcast");
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    // command line: --snapshot out.png [--seconds 6] [--preset N] [--frames N --every S]
    int argc = 0;
    wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    std::wstring snapPath;
    double snapSeconds = 6, snapEvery = 0.5;
    int presetArg = -1, snapFrames = 1;
    bool showSettings = false;
    float clarityArg = -1;
    int demoLevel = -1; double demoStart = 0;   // --demo [calm|mid|hard] [--demo-start S]: built-in song for the lyrics
    int demoSong = 0;                           // --demo-song N: which built-in demo song (0 the original)
    std::wstring sfxRender;                     // --sfx-render out.wav: with --demo, write what the lyric effects would play
    for (int i = 1; i < argc; i++) {
        std::wstring a = argv[i];
        auto next = [&]() { return i + 1 < argc ? std::wstring(argv[++i]) : std::wstring(); };
        if (a == L"--snapshot") snapPath = next();
        else if (a == L"--seconds") snapSeconds = _wtof(next().c_str());
        else if (a == L"--preset") presetArg = _wtoi(next().c_str());
        else if (a == L"--frames") snapFrames = _wtoi(next().c_str());
        else if (a == L"--every") snapEvery = _wtof(next().c_str());
        else if (a == L"--show-in-capture") g_excludeFromCapture = false;
        else if (a == L"--background") g_background = next();
        else if (a == L"--strike-at") g_sky.forceStrikeAt = _wtof(next().c_str());
        else if (a == L"--settings") showSettings = true;
        else if (a == L"--viewability") clarityArg = (float)_wtof(next().c_str());
        else if (a == L"--demo") {
            demoLevel = 1;
            if (i + 1 < argc && argv[i + 1][0] != L'-') { std::wstring l = next(); demoLevel = l == L"calm" ? 0 : l == L"hard" ? 2 : 1; }
        }
        else if (a == L"--demo-start") demoStart = _wtof(next().c_str());
        else if (a == L"--demo-song") demoSong = _wtoi(next().c_str());
        else if (a == L"--sfx-render") sfxRender = next();
    }
    if (!sfxRender.empty() && snapPath.empty()) snapPath = sfxRender + L".png";   // runs as a snapshot (offscreen)
    g_snapshotMode = !snapPath.empty();
    // --lyrics-bench songs.txt [--lyrics-cache dir|*]: lines "artist<TAB>title<TAB>duration"; timings and hit rate go
    // to the log. Without --lyrics-cache the disk cache is off; "*" uses the real one under %APPDATA%.
    // [--bench-gap S] waits S seconds between songs (real listening); [--bench-warm] keeps connections warm as the app does.
    for (int i = 1; i + 1 < argc; i++)
        if (std::wstring(argv[i]) == L"--lyrics-bench") {
            std::wstring cache;
            double gap = 2;
            bool warm = false;
            for (int k = 1; k < argc; k++) {
                std::wstring a = argv[k];
                if (a == L"--lyrics-cache" && k + 1 < argc) cache = argv[k + 1];
                if (a == L"--bench-gap" && k + 1 < argc) gap = _wtof(argv[k + 1]);
                if (a == L"--bench-warm") warm = true;
            }
            return lyrics::Bench(argv[i + 1], cache, gap, warm);
        }
    if (argc > 1 && std::wstring(argv[1]) == L"--lyrics-idle-probe") return lyrics::ProbeIdle();
    // --sync-test <audio> <lrc | "artist|title"> ...: offline lyric-sync harness (see sync.h), then exit
    if (int r = sync::RunTest(argc, argv); r >= 0) return r;
    if (int r = media::RunTest(argc, argv); r >= 0) return r;   // --media-test [--out f.tsv]: scripted players through the song clock
    // --beat-test <audio> [--out f.tsv]: offline tempo / beat tracker check (see beat.h)
    if (int r = beat::RunTest(argc, argv); r >= 0) return r;
    // --ui-snapshot out.png [--ui-tab N ...]: the settings window drawn offscreen, no window, nothing else started (see ui.h)
    if (int r = ui::RunSnapshot(argc, argv); r >= 0) return r;
    // --loopback-test: does the analyzer hear our own sound? (plays a quiet 2 s tone, logs the levels)
    for (int i = 1; i < argc; i++) if (std::wstring(argv[i]) == L"--loopback-test") { analyzer::Start(); double d = analyzer::SelfTest(); analyzer::Stop(); return d > 0.005 ? 1 : 0; }
    // --style-test "artist" "title": fetch the lyrics and log which art direction the song would get, and why
    for (int i = 1; i + 2 < argc; i++) {
        if (std::wstring(argv[i]) != L"--style-test") continue;
        lyrics::Request(1, argv[i + 2], argv[i + 1], L"", 0);
        Lyrics ly;
        for (int k = 0; k < 400 && !lyrics::Take(1, ly); k++) Sleep(100);
        for (int k = 0; k < 400 && lyrics::Busy(1); k++) Sleep(50);
        lyrics::Take(1, ly);
        LOG("style test: %s - %s, %zu lines (%s)", Narrow(argv[i + 1]).c_str(), Narrow(argv[i + 2]).c_str(), ly.lines.size(), Narrow(lyrics::Status()).c_str());
        LOG("style test -> %s", kinetic::ExplainStyle(ly, argv[i + 1], argv[i + 2]).c_str());
        return 0;
    }
    // --lyrics-test "artist" "title" [duration]: fetch and log, then exit
    for (int i = 1; i + 2 < argc; i++) {
        if (std::wstring(argv[i]) != L"--lyrics-test") continue;
        double dur = i + 3 < argc ? _wtof(argv[i + 3]) : 0;
        lyrics::Request(1, argv[i + 2], argv[i + 1], L"", dur);
        Lyrics ly;
        for (int k = 0; k < 400 && !lyrics::Take(1, ly); k++) Sleep(100);
        for (int k = 0; k < 400 && lyrics::Busy(1); k++) Sleep(50);   // an upgrade may follow the first result
        lyrics::Take(1, ly);
        LOG("lyrics test: %s, %zu lines%s", Narrow(lyrics::Status()).c_str(), ly.lines.size(), ly.estimated ? " (estimated timing)" : "");
        const char* secName[] = {"verse", "pre", "chorus", "bridge"};
        for (auto& L : ly.lines) {
            std::string w;
            for (auto& x : L.words) { char b[32]; snprintf(b, sizeof b, " %.2f%s", x.t, x.timed ? "" : "~"); w += Narrow(x.text) + b + " |"; }
            LOG("%7.2f %-6s%s%s %s", L.t, L.inst ? "BREAK" : secName[(int)L.sec.type], L.chorus ? "*" : " ", Narrow(L.adlib.empty() ? L"" : L"(" + L.adlib + L")").c_str(), w.c_str());
        }
        return 0;
    }

    // single instance (not for snapshots)
    HANDLE mutex = CreateMutexW(nullptr, TRUE, L"overcast.single-instance");
    if (!g_snapshotMode && GetLastError() == ERROR_ALREADY_EXISTS) {
        // already running: bring up its settings window instead of starting twice
        if (HWND other = FindWindowW(L"overcast.msg", nullptr)) PostMessageW(other, WM_COMMAND, ID_SETTINGS, 0);
        return 0;
    }

    LOG("overcast starting");
    if (!g_gpu.Init()) { MessageBoxW(nullptr, L"Direct3D 11 could not start.", L"overcast", MB_ICONERROR); return 1; }
    const bool firstRun = !Settings::Exists();
    g_settings.Load();
    if (firstRun) g_settings.ApplyPreset(1);
    g_text.Init();
    kinetic::Init();
    media::Start();
    lyrics::Start();   // open the lyric providers' connections now, keep them warm while music plays
    analyzer::Start();
    if (presetArg >= 0) g_settings.ApplyPreset(presetArg);
    if (clarityArg >= 0) g_settings.clarity = clarityArg;
    if (demoLevel >= 0) {
        kinetic::demo::Set(demoLevel, demoStart);
        kinetic::demo::SetSong(demoSong);
        // snapshots of the demo always show the lyrics on the captured screen
        if (g_snapshotMode) { g_settings.ly.enabled = true; g_settings.ly.monitor = 0; }
    }
    g_sky.eff = g_settings;

    WNDCLASSW wc{};
    wc.lpfnWndProc = MsgProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"overcast.msg";
    RegisterClassW(&wc);
    g_msgWnd = CreateWindowExW(0, wc.lpszClassName, L"overcast", 0, 0, 0, 0, 0, nullptr, nullptr, wc.hInstance, nullptr);

    if (!g_snapshotMode) {
        ui::Init();
        ui::SetModalTick([] { RunFrame(); });   // dragging or resizing the settings window must not freeze the weather
        g_tray.cbSize = sizeof g_tray;
        g_tray.hWnd = g_msgWnd;
        g_tray.uID = 1;
        g_tray.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
        g_tray.uCallbackMessage = WM_TRAY;
        g_tray.hIcon = ui::AppIcon(GetSystemMetrics(SM_CXSMICON));
        wcscpy_s(g_tray.szTip, L"overcast");
        Shell_NotifyIconW(NIM_ADD, &g_tray);
        g_taskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");
        ChangeWindowMessageFilterEx(g_msgWnd, g_taskbarCreated, MSGFLT_ALLOW, nullptr);
        WTSRegisterSessionNotification(g_msgWnd, NOTIFY_FOR_THIS_SESSION);
        g_displayNotify = RegisterPowerSettingNotification(g_msgWnd, &GUID_CONSOLE_DISPLAY_STATE, DEVICE_NOTIFY_WINDOW_HANDLE);
        RegisterHotKey(g_msgWnd, kHotkeyPause, MOD_CONTROL | MOD_ALT | MOD_NOREPEAT, 'W');
        audio::Init();
        g_sky.onStrike = [](const Strike& s) { audio::Thunder(s); };
        if (firstRun || showSettings) ui::Show();
    }
    BuildOverlays();

    g_last = NowSeconds();
    double nextSnap = snapSeconds;
    int snapsTaken = 0;
    if (!sfxRender.empty()) lyricsfx::RecordBegin();
    while (g_running) {
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) g_running = false;
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        if (g_rebuild) { g_rebuild = false; BuildOverlays(); }
        RunFrame();
        if (g_snapshotMode && g_sky.time >= nextSnap && !g_overlays.empty()) {
            std::wstring p = snapPath;
            if (snapFrames > 1) {
                auto dot = p.rfind(L'.');
                wchar_t num[16];
                swprintf_s(num, L"_%03d", snapsTaken);
                p.insert(dot == std::wstring::npos ? p.size() : dot, num);
            }
            SaveSnapshot(*g_overlays[0], p);
            if (++snapsTaken >= snapFrames) break;
            nextSnap += snapEvery;
        }
    }
    if (!g_snapshotMode) {
        g_settings.Save();
        Shell_NotifyIconW(NIM_DELETE, &g_tray);
        WTSUnRegisterSessionNotification(g_msgWnd);
        if (g_displayNotify) UnregisterPowerSettingNotification(g_displayNotify);
        audio::Shutdown();
        ui::Shutdown();
    }
    if (!sfxRender.empty()) lyricsfx::RecordFinish(sfxRender);
    for (auto& o : g_overlays) o->Destroy();
    media::Stop();
    analyzer::Stop();
    if (mutex) CloseHandle(mutex);
    return 0;
}
