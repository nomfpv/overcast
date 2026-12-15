#include "tracker.h"
#include <dwmapi.h>
#include <atomic>

namespace {
// Scanning every window costs ~0.25 ms (about 200 top-level windows, a few calls each), which at 280 fps is 7 % of a
// core, and nearly always finds nothing new. Windows says when something that matters happens (a window moves,
// opens, closes, hides, minimizes, changes z-order, is cloaked, takes the focus): then the next frame scans.
// A scan every 100 ms stays as a safety net for anything that raises no event.
std::atomic<bool> g_windowsChanged{true};
bool g_hooked = false;   // false (a hook failed): scan every frame, as before
void CALLBACK OnWinEvent(HWINEVENTHOOK, DWORD, HWND, LONG idObject, LONG, DWORD, DWORD) {
    if (idObject == OBJID_WINDOW) g_windowsChanged = true;   // not the caret, the cursor or the contents of a window
}
void HookWindowEvents() {
    const DWORD ranges[][2] = {{EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND}, {EVENT_SYSTEM_MOVESIZESTART, EVENT_SYSTEM_MOVESIZEEND},
                               {EVENT_SYSTEM_MINIMIZESTART, EVENT_SYSTEM_MINIMIZEEND}, {EVENT_OBJECT_CREATE, EVENT_OBJECT_REORDER},
                               {EVENT_OBJECT_LOCATIONCHANGE, EVENT_OBJECT_LOCATIONCHANGE}, {EVENT_OBJECT_CLOAKED, EVENT_OBJECT_UNCLOAKED}};
    g_hooked = true;   // delivered through the message loop of the thread that calls Update
    for (auto& r : ranges)
        if (!SetWinEventHook(r[0], r[1], nullptr, OnWinEvent, 0, 0, WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS)) g_hooked = false;
}
struct Win { HWND h; RECT r; };

bool Usable(HWND h, const std::vector<HWND>& own, RECT& out) {
    if (!IsWindowVisible(h) || IsIconic(h)) return false;
    for (HWND o : own) if (o == h) return false;
    LONG ex = GetWindowLongW(h, GWL_EXSTYLE);
    if (ex & WS_EX_TOOLWINDOW) return false;
    if ((ex & WS_EX_TRANSPARENT) && (ex & WS_EX_LAYERED)) return false; // other click-through overlays
    BOOL cloaked = FALSE;
    DwmGetWindowAttribute(h, DWMWA_CLOAKED, &cloaked, sizeof cloaked);
    if (cloaked) return false;
    wchar_t cls[64];
    GetClassNameW(h, cls, 64);
    if (!wcscmp(cls, L"Progman") || !wcscmp(cls, L"WorkerW") || !wcscmp(cls, L"Shell_TrayWnd") ||
        !wcscmp(cls, L"Shell_SecondaryTrayWnd"))
        return false;
    if (FAILED(DwmGetWindowAttribute(h, DWMWA_EXTENDED_FRAME_BOUNDS, &out, sizeof out))) GetWindowRect(h, &out);
    return (out.right - out.left) >= 120 && (out.bottom - out.top) >= 60;
}
}

int WindowTracker::SlotFor(HWND h) {
    for (int i = 1; i < kMaxSlots; i++) if (slots_[i].hwnd == h) return i;
    for (int i = 1; i < kMaxSlots; i++) if (!slots_[i].hwnd) { slots_[i] = {}; slots_[i].hwnd = h; return i; }
    return -1;
}

void WindowTracker::Update(double dt) {
    static bool once = (HookWindowEvents(), true);
    (void)once;
    sinceScan_ += dt;
    bool ev = g_windowsChanged.exchange(false);
    if (!ev && g_hooked && sinceScan_ < 0.1) return;
    dt = sinceScan_;   // speeds are measured between scans
    sinceScan_ = 0;
    std::vector<Win> wins;
    struct Ctx { std::vector<Win>* w; const std::vector<HWND>* own; } c{&wins, &ownWindows};
    EnumWindows([](HWND h, LPARAM lp) -> BOOL {
        auto* c = (Ctx*)lp;
        RECT r;
        if (Usable(h, *c->own, r)) c->w->push_back({h, r});
        return TRUE;
    }, (LPARAM)&c);

    for (auto& s : slots_) s.seen = false;
    spans_.clear();

    for (size_t i = 0; i < wins.size(); i++) {
        const RECT& r = wins[i].r;
        int slot = SlotFor(wins[i].h);
        if (slot < 0) continue;
        Slot& s = slots_[slot];
        s.seen = true;
        if (s.rect.right != 0 || s.rect.left != 0) {
            float vx = (float)(r.left - s.rect.left) / (float)std::max(dt, 1e-3);
            float vy = (float)(r.top - s.rect.top) / (float)std::max(dt, 1e-3);
            int dw = (r.right - r.left) - (s.rect.right - s.rect.left);
            s.vx = vx; s.vy = vy;
            // A jerk or a resize shakes the snow off; a slow drag lets it ride along.
            if (std::fabs(vx) + std::fabs(vy) > 2200.0f || std::abs(dw) > 4)
                sheds_.push_back({slot, s.rect, vx, vy});
        }
        s.rect = r;

        HMONITOR m = MonitorFromRect(&r, MONITOR_DEFAULTTONEAREST);
        MONITORINFO mi{sizeof mi};
        GetMonitorInfoW(m, &mi);
        if (r.top <= mi.rcMonitor.top + 4) continue; // maximized: no visible ledge

        // Subtract parts of this top edge hidden by windows above it (earlier in z-order).
        std::vector<std::pair<int, int>> pieces{{(int)r.left, (int)r.right}};
        for (size_t j = 0; j < i && !pieces.empty(); j++) {
            const RECT& a = wins[j].r;
            if (r.top < a.top || r.top >= a.bottom) continue;
            std::vector<std::pair<int, int>> next;
            for (auto [x0, x1] : pieces) {
                if (a.right <= x0 || a.left >= x1) { next.push_back({x0, x1}); continue; }
                if (a.left > x0) next.push_back({x0, (int)a.left});
                if (a.right < x1) next.push_back({(int)a.right, x1});
            }
            pieces.swap(next);
        }
        for (auto [x0, x1] : pieces)
            if (x1 - x0 >= 8 && (int)spans_.size() < kMaxSpans) spans_.push_back({x0, x1, (int)r.top, slot, (int)r.left});
    }

    // Windows that closed or minimized drop their snow.
    for (int i = 1; i < kMaxSlots; i++) {
        if (slots_[i].hwnd && !slots_[i].seen) {
            sheds_.push_back({i, slots_[i].rect, 0, 0});
            slots_[i] = {};
        }
    }

    HWND fg = GetForegroundWindow();
    foreground = {};
    foregroundFullscreen = false;
    if (fg) {
        DwmGetWindowAttribute(fg, DWMWA_EXTENDED_FRAME_BOUNDS, &foreground, sizeof foreground);
        wchar_t cls[64];
        GetClassNameW(fg, cls, 64);
        bool shell = !wcscmp(cls, L"Progman") || !wcscmp(cls, L"WorkerW");
        RECT wr; GetWindowRect(fg, &wr);
        foregroundMonitor = MonitorFromWindow(fg, MONITOR_DEFAULTTONEAREST);
        MONITORINFO mi{sizeof mi};
        GetMonitorInfoW(foregroundMonitor, &mi);
        LONG style = GetWindowLongW(fg, GWL_STYLE);
        foregroundFullscreen = !shell && !(style & WS_CAPTION) && wr.left <= mi.rcMonitor.left && wr.top <= mi.rcMonitor.top &&
                               wr.right >= mi.rcMonitor.right && wr.bottom >= mi.rcMonitor.bottom;
    }
}
