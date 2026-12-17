#pragma once
#include "common.h"
#include <condition_variable>
#include <mutex>
#include <thread>

constexpr int kMaxSlots = 64;     // snow pile slots (0 = taskbar, 1..55 = windows, 56..63 = desktop icon rows)
constexpr int kWindowSlots = 56;  // slots 1..55 belong to top-level windows
constexpr int kMaxSpans = 256;    // visible ledge pieces uploaded to the GPU

// A visible piece of a window's top edge, in virtual-desktop pixels.
struct LedgeSpan {
    int x0, x1, y;
    int slot;
    int originX;   // window left edge: snow heights are stored relative to it, so piles ride along
};

struct ShedEvent { int slot; RECT rect; float vx, vy; };
struct PloughEvent { RECT prev; RECT cur; float vx, vy; };

// Tracks top-level windows (and optionally desktop icons) so weather can land on them.
class WindowTracker {
public:
    ~WindowTracker();
    void Update(double dt, bool wantIcons = false);
    const std::vector<LedgeSpan>& Spans() const { return spans_; }
    const std::vector<RECT>& Windows() const { return rects_; }   // visible windows, front to back (virtual-desktop px)
    const std::vector<ShedEvent>& Sheds() const { return sheds_; }   // non-destructive: every monitor sees this frame's sheds
    const std::vector<PloughEvent>& Ploughs() const { return ploughs_; }
    void ClearSheds() { sheds_.clear(); ploughs_.clear(); }
    RECT foreground{};
    bool foregroundFullscreen = false;
    HMONITOR foregroundMonitor{};
    std::string foregroundExe;                   // lowercase basename of active app (e.g. "vlc.exe")
    std::vector<std::string> recentExes;         // recent non-shell apps for the per-app rules UI
    std::vector<HWND> ownWindows;
private:
    struct Slot { HWND hwnd{}; RECT rect{}; bool seen = false; float vx = 0, vy = 0; };
    Slot slots_[kMaxSlots];
    std::vector<LedgeSpan> spans_;
    std::vector<RECT> rects_;
    std::vector<ShedEvent> sheds_;
    std::vector<PloughEvent> ploughs_;
    std::vector<RECT> iconRects_;
    struct IconPack { LONG left, top; int slot, at, w, mon; };
    std::vector<IconPack> iconPack_;
    // the icon worker thread (shell COM, every 1.5 s while icons are wanted)
    std::thread iconThread_;
    std::mutex iconMu_;
    std::condition_variable iconCv_;
    bool iconQuit_ = false, iconWant_ = false;
    std::vector<RECT> iconFound_;
    int iconSerial_ = 0, iconSeen_ = 0;
    double hookRetry_ = 0;
    void IconWorker();
    void StopIconWorker();
    void PackIcons();
    HWND lastFg_{};
    int SlotFor(HWND h);
    void UpdateForeground();
    double sinceScan_ = 0.1;   // time since the last full scan of the windows (the frames between reuse its result)
};
