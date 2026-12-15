#pragma once
#include "common.h"

constexpr int kMaxSlots = 64;     // windows that can carry snow at once (slot 0 = ground/taskbar)
constexpr int kMaxSpans = 128;    // visible ledge pieces uploaded to the GPU

// A visible piece of a window's top edge, in virtual-desktop pixels.
struct LedgeSpan {
    int x0, x1, y;
    int slot;
    int originX;   // window left edge: snow heights are stored relative to it, so piles ride along
};

struct ShedEvent { int slot; RECT rect; float vx, vy; };

// Tracks top-level windows so weather can land on them.
class WindowTracker {
public:
    void Update(double dt);
    const std::vector<LedgeSpan>& Spans() const { return spans_; }
    std::vector<ShedEvent> TakeSheds() { auto s = std::move(sheds_); sheds_.clear(); return s; }
    RECT foreground{};
    bool foregroundFullscreen = false;
    HMONITOR foregroundMonitor{};
    std::vector<HWND> ownWindows;
private:
    struct Slot { HWND hwnd{}; RECT rect{}; bool seen = false; float vx = 0, vy = 0; };
    Slot slots_[kMaxSlots];
    std::vector<LedgeSpan> spans_;
    std::vector<ShedEvent> sheds_;
    int SlotFor(HWND h);
    double sinceScan_ = 0.1;   // time since the last full scan of the windows (the frames between reuse its result)
};
