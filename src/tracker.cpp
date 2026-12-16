#include "tracker.h"
#include <dwmapi.h>
#include <commctrl.h>
#include <atomic>
#include <cctype>

namespace {
// Scanning every window costs ~0.25 ms (about 200 top-level windows, a few calls each), which at 280 fps is 7 % of a
// core, and nearly always finds nothing new. Windows says when something that matters happens (a window moves,
// opens, closes, hides, minimizes, changes z-order, is cloaked, takes the focus): then the next frame scans.
// A scan every 100 ms stays as a safety net for anything that raises no event.
std::atomic<bool> g_windowsChanged{true};
bool g_hooked = false;   // false (a hook failed): scan every frame, as before
std::vector<HWINEVENTHOOK> g_hooks;
void CALLBACK OnWinEvent(HWINEVENTHOOK, DWORD, HWND, LONG idObject, LONG, DWORD, DWORD) {
    if (idObject == OBJID_WINDOW) g_windowsChanged = true;   // not the caret, the cursor or the contents of a window
}
void HookWindowEvents() {
    if (!g_hooks.empty()) return;
    const DWORD ranges[][2] = {{EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND}, {EVENT_SYSTEM_MOVESIZESTART, EVENT_SYSTEM_MOVESIZEEND},
                               {EVENT_SYSTEM_MINIMIZESTART, EVENT_SYSTEM_MINIMIZEEND}, {EVENT_OBJECT_CREATE, EVENT_OBJECT_REORDER},
                               {EVENT_OBJECT_LOCATIONCHANGE, EVENT_OBJECT_LOCATIONCHANGE}, {EVENT_OBJECT_CLOAKED, EVENT_OBJECT_UNCLOAKED}};
    g_hooked = true;   // delivered through the message loop of the thread that calls Update
    for (auto& r : ranges) {
        HWINEVENTHOOK hk = SetWinEventHook(r[0], r[1], nullptr, OnWinEvent, 0, 0, WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
        if (hk) g_hooks.push_back(hk);
        else g_hooked = false;
    }
}
void UnhookWindowEvents() {
    for (HWINEVENTHOOK hk : g_hooks) UnhookWinEvent(hk);
    g_hooks.clear();
    g_hooked = false;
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

WindowTracker::~WindowTracker() { UnhookWindowEvents(); }

int WindowTracker::SlotFor(HWND h) {
    for (int i = 1; i < kWindowSlots; i++) if (slots_[i].hwnd == h) return i;
    for (int i = 1; i < kWindowSlots; i++) if (!slots_[i].hwnd) { slots_[i] = {}; slots_[i].hwnd = h; return i; }
    return -1;
}

static HWND FindDesktopListView() {
    HWND progman = FindWindowW(L"Progman", nullptr);
    HWND defView = progman ? FindWindowExW(progman, nullptr, L"SHELLDLL_DefView", nullptr) : nullptr;
    if (!defView) {
        struct S { HWND dv = nullptr; } s;
        EnumWindows([](HWND h, LPARAM lp) -> BOOL {
            HWND dv = FindWindowExW(h, nullptr, L"SHELLDLL_DefView", nullptr);
            if (dv) { ((S*)lp)->dv = dv; return FALSE; }
            return TRUE;
        }, (LPARAM)&s);
        defView = s.dv;
    }
    return defView ? FindWindowExW(defView, nullptr, L"SysListView32", nullptr) : nullptr;
}

void WindowTracker::ScanDesktopIcons() {
    iconRects_.clear();
    HWND lv = FindDesktopListView();
    if (!lv || !IsWindowVisible(lv)) return;
    DWORD_PTR countRes = 0;
    if (!SendMessageTimeoutW(lv, LVM_GETITEMCOUNT, 0, 0, SMTO_ABORTIFHUNG, 50, &countRes)) return;
    int count = (int)std::min<DWORD_PTR>(countRes, 128);
    if (count <= 0) return;
    DWORD pid = 0;
    GetWindowThreadProcessId(lv, &pid);
    if (!pid) return;
    HANDLE proc = OpenProcess(PROCESS_VM_OPERATION | PROCESS_VM_READ | PROCESS_VM_WRITE, FALSE, pid);
    if (!proc) return;
    void* mem = VirtualAllocEx(proc, nullptr, sizeof(RECT), MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (mem) {
        RECT lvRect{};
        GetWindowRect(lv, &lvRect);
        for (int i = 0; i < count; i++) {
            RECT r{};
            r.left = LVIR_ICON;
            SIZE_T wr = 0, rd = 0;
            if (!WriteProcessMemory(proc, mem, &r, sizeof r, &wr)) break;
            DWORD_PTR ok = 0;
            if (!SendMessageTimeoutW(lv, LVM_GETITEMRECT, (WPARAM)i, (LPARAM)mem, SMTO_ABORTIFHUNG, 30, &ok) || !ok) continue;
            if (!ReadProcessMemory(proc, mem, &r, sizeof r, &rd)) continue;
            OffsetRect(&r, lvRect.left, lvRect.top);
            if (r.right - r.left >= 20 && r.right - r.left <= 240 && r.bottom - r.top >= 20 && r.bottom - r.top <= 240)
                iconRects_.push_back(r);
        }
        VirtualFreeEx(proc, mem, 0, MEM_RELEASE);
    }
    CloseHandle(proc);
}

void WindowTracker::Update(double dt, bool wantIcons) {
    static bool once = (HookWindowEvents(), true);
    (void)once;
    sinceScan_ += dt;
    sinceIconScan_ += dt;
    UpdateForeground();
    bool iconRefresh = false;
    if (wantIcons && sinceIconScan_ >= 1.5) {
        sinceIconScan_ = 0;
        ScanDesktopIcons();
        iconRefresh = true;
    } else if (!wantIcons && !iconRects_.empty()) {
        iconRects_.clear();
        iconRefresh = true;
    }
    bool ev = g_windowsChanged.exchange(false);
    if (!ev && !iconRefresh && g_hooked && sinceScan_ < 0.1) return;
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
    rects_.clear();
    for (auto& w : wins) rects_.push_back(w.r);

    for (size_t i = 0; i < wins.size(); i++) {
        const RECT& r = wins[i].r;
        int slot = SlotFor(wins[i].h);
        if (slot < 0) continue;
        Slot& s = slots_[slot];
        s.seen = true;
        if (s.rect.right != 0 || s.rect.left != 0) {
            float rawVx = (float)(r.left - s.rect.left) / (float)std::max(dt, 0.012);   // clamp dt so 280 Hz single-packet moves don't spike
            float rawVy = (float)(r.top - s.rect.top) / (float)std::max(dt, 0.012);
            int dw = (r.right - r.left) - (s.rect.right - s.rect.left);
            float alpha = 1.0f - std::exp(-(float)dt * 18.0f);
            s.vx = Lerp(s.vx, rawVx, alpha);   // smoothed: only for the direction the snow flies
            s.vy = Lerp(s.vy, rawVy, alpha);
            // A jerk or a resize shakes the snow off; a slow drag lets it ride along. The threshold is for raw speed;
            // the smoothed speed must also be well up, so one jittery frame (high refresh) is not a shake.
            float raw = std::fabs(rawVx) + std::fabs(rawVy), smooth = std::fabs(s.vx) + std::fabs(s.vy);
            if ((raw > 2200.0f && smooth > 700.0f) || std::abs(dw) > 4)
                sheds_.push_back({slot, s.rect, s.vx, s.vy});
            if (std::abs(r.left - s.rect.left) >= 2 || std::abs(r.top - s.rect.top) >= 2 || std::abs(r.right - s.rect.right) >= 2)
                ploughs_.push_back({s.rect, r, rawVx, rawVy});
        }
        s.rect = r;

        POINT topMid{(r.left + r.right) / 2, r.top};
        HMONITOR m = MonitorFromPoint(topMid, MONITOR_DEFAULTTONEAREST);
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
    for (int i = 1; i < kWindowSlots; i++) {
        if (slots_[i].hwnd && !slots_[i].seen) {
            sheds_.push_back({i, slots_[i].rect, 0, 0});
            slots_[i] = {};
        }
    }

    // Desktop icon ledges: clip each icon's top edge against covering top-level windows
    if (wantIcons && !iconRects_.empty()) {
        for (const RECT& ir : iconRects_) {
            if ((int)spans_.size() >= kMaxSpans) break;
            int y = (int)ir.top + 2;
            int x0 = (int)ir.left + 4, x1 = (int)ir.right - 4;
            if (x1 - x0 < 12) continue;
            bool covered = false;
            for (const auto& w : wins) {
                if (y >= w.r.top && y < w.r.bottom && x0 >= w.r.left && x1 <= w.r.right) { covered = true; break; }
            }
            if (covered) continue;
            POINT mid{(x0 + x1) / 2, y};
            HMONITOR m = MonitorFromPoint(mid, MONITOR_DEFAULTTONEAREST);
            MONITORINFO mi{sizeof mi};
            GetMonitorInfoW(m, &mi);
            int rowSlot = kWindowSlots + ((std::max(0, y - (int)mi.rcMonitor.top) / 72) & 7);
            spans_.push_back({x0, x1, y, rowSlot, (int)mi.rcMonitor.left});
        }
    }
}

static std::string ExeNameOf(HWND h) {
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    if (!pid) return {};
    HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!p) return {};
    wchar_t buf[MAX_PATH] = {};
    DWORD sz = MAX_PATH;
    std::string out;
    if (QueryFullProcessImageNameW(p, 0, buf, &sz)) {
        const wchar_t* slash = wcsrchr(buf, L'\\');
        out = Narrow(slash ? slash + 1 : buf);
        for (char& ch : out) ch = (char)tolower((unsigned char)ch);
    }
    CloseHandle(p);
    return out;
}

// Runs every frame (cheap): our own windows raise no events, so a focus change to them must not wait for a scan.
void WindowTracker::UpdateForeground() {
    HWND fg = GetForegroundWindow();
    foreground = {};   // the shell or one of our own windows has the focus: nothing to keep clear
    foregroundFullscreen = false;
    foregroundMonitor = nullptr;
    if (fg) {
        wchar_t cls[64] = {};
        GetClassNameW(fg, cls, 64);
        bool shell = !wcscmp(cls, L"Progman") || !wcscmp(cls, L"WorkerW") || !wcscmp(cls, L"Shell_TrayWnd") ||
                     !wcscmp(cls, L"Shell_SecondaryTrayWnd");
        bool isOwn = false;
        for (HWND o : ownWindows) if (o == fg) { isOwn = true; break; }
        if (!shell && !isOwn) {
            if (FAILED(DwmGetWindowAttribute(fg, DWMWA_EXTENDED_FRAME_BOUNDS, &foreground, sizeof foreground)))
                GetWindowRect(fg, &foreground);
        }
        if (fg != lastFg_) {
            lastFg_ = fg;
            foregroundExe = (!shell && !isOwn) ? ExeNameOf(fg) : std::string{};
            if (!foregroundExe.empty()) {
                auto it = std::find(recentExes.begin(), recentExes.end(), foregroundExe);
                if (it != recentExes.end()) recentExes.erase(it);
                recentExes.insert(recentExes.begin(), foregroundExe);
                if (recentExes.size() > 12) recentExes.resize(12);
            }
        }
        RECT wr{}; GetWindowRect(fg, &wr);
        foregroundMonitor = MonitorFromWindow(fg, MONITOR_DEFAULTTONEAREST);
        MONITORINFO mi{sizeof mi};
        GetMonitorInfoW(foregroundMonitor, &mi);
        LONG style = GetWindowLongW(fg, GWL_STYLE);
        bool hasCaption = (style & WS_CAPTION) == WS_CAPTION;
        foregroundFullscreen = !shell && !isOwn && !hasCaption && wr.left <= mi.rcMonitor.left && wr.top <= mi.rcMonitor.top &&
                               wr.right >= mi.rcMonitor.right && wr.bottom >= mi.rcMonitor.bottom;
    } else if (lastFg_) {
        lastFg_ = nullptr;
        foregroundExe.clear();
    }
}
