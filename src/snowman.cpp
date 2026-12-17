#include "snowman.h"
#include "overlay.h"
#include "settings.h"
#include "tracker.h"
#include "weather.h"
#include "kinetic.h"
#include <shellscalingapi.h>
#include <atomic>
#include <mutex>
#include <thread>
#include <cstdio>
#include <climits>

extern bool g_snapshotMode;

namespace snowman {
namespace {

// ---------------------------------------------------------------- the world

struct Ball {
    int id = 0;
    float x = 0, y = 0, r = 8, vx = 0, vy = 0, angle = 0;
    int below = -1;               // id of the ball this one sits on (-1: on a surface, in flight or held)
    float stackDx = 0;            // offset from the centre of the ball below
    enum State { Rest, Held, Fly } st = Fly;
    // a root ball at rest stands on a surface: a window's top edge (slot) or a monitor's ground (slot 0)
    int supSlot = -1, supMon = -1;
    float supOff = 0, lastOrigin = 0;
    double lostFor = 0;
    bool gentle = false;          // set down by us (loading, a test): lands softly whatever the speed
    // what a snowman is (kept on the bottom ball of the stack)
    int outfit = 0;
    uint32_t seed = 1;
    float squash = 0, hopT = 9, waveT = 9, melt = 0, frost = 0, aliveT = -1, wet = 0;
    float yaw = 0, pitch = 0, tilt = 0, shiver = 0;
    float flyT = 0;
};

struct Mon { Overlay* o; RECT r, work; float dpi; };
struct Surf { float x0, x1, y; int mon; int slot; float originX; };   // virtual px; y = the ledge line itself

std::vector<Ball> g_balls;
int g_nextId = 1;
std::vector<Mon> g_mons;
std::vector<Surf> g_surfs;
RECT g_virt{};
double g_time = 0;
bool g_dirty = false;
double g_saveAt = 0;
int g_outfitNext = 0;
float g_windNow = 0, g_rainNow = 0;
POINT g_cursor{};
constexpr int kOutfits = 5;       // top hat + scarf, beanie + scarf, scarf, bare, top hat

Ball* Find(int id) {
    if (id < 0) return nullptr;
    for (auto& b : g_balls) if (b.id == id) return &b;
    return nullptr;
}
Ball* Above(const Ball& b) {
    for (auto& o : g_balls) if (o.below == b.id) return &o;
    return nullptr;
}
Ball* Root(Ball* b) {
    for (int k = 0; b && b->below >= 0 && k < 8; k++) { Ball* n = Find(b->below); if (!n) break; b = n; }
    return b;
}
// bottom to top
void Chain(Ball* root, std::vector<Ball*>& out) {
    out.clear();
    for (Ball* b = root; b && out.size() < 4; b = Above(*b)) out.push_back(b);
}
bool InStackAbove(const Ball& base, const Ball& o) {   // o sits on base, directly or higher up
    const Ball* b = &o;
    for (int k = 0; k < 8 && b && b->below >= 0; k++) { if (b->below == base.id) return true; b = Find(b->below); }
    return false;
}

int MonAt(float x, float y) {
    int best = 0; float bd = 1e30f;
    for (int i = 0; i < (int)g_mons.size(); i++) {
        const RECT& r = g_mons[i].r;
        if (x >= r.left && x < r.right && y >= r.top && y < r.bottom) return i;
        float dx = std::max({(float)r.left - x, 0.0f, x - (float)r.right}), dy = std::max({(float)r.top - y, 0.0f, y - (float)r.bottom});
        if (dx * dx + dy * dy < bd) { bd = dx * dx + dy * dy; best = i; }
    }
    return best;
}
float Dpi(float x, float y) { return g_mons.empty() ? 1.0f : g_mons[MonAt(x, y)].dpi; }

float PileH(const Surf& s, float x) {
    if (g_mons.empty()) return 0;
    int m = s.slot == 0 ? s.mon : MonAt(x, s.y - 1);
    const Mon& M = g_mons[m];
    return M.o->weather.PileAt((uint32_t)s.slot, s.originX - M.r.left, x - M.r.left);
}
float Top(const Surf& s, float x) { return s.y - PileH(s, x); }

// the highest surface under x whose snow top is at or below y
const Surf* SurfBelow(float x, float y) {
    const Surf* best = nullptr; float bt = 1e30f;
    for (auto& s : g_surfs) {
        if (x < s.x0 || x > s.x1) continue;
        float t = Top(s, x);
        if (t >= y && t < bt) { bt = t; best = &s; }
    }
    return best;
}

void Edit(const Surf& s, float x0, float x1, float amount) {
    if (g_mons.empty() || x1 <= x0) return;
    int m = s.slot == 0 ? s.mon : MonAt((x0 + x1) * 0.5f, s.y - 1);
    Mon& M = g_mons[m];
    float l = (float)M.r.left;
    M.o->weather.edits.push_back({(uint32_t)s.slot, s.originX - l, x0 - l, x1 - l, amount, {}});
    g_dirty = true;
}

void Burst(float x, float y, float vx, float vy, int count, float spread, float up) {
    if (g_mons.empty() || count <= 0) return;
    Mon& M = g_mons[MonAt(x, y)];
    M.o->weather.bursts.push_back({x - M.r.left, y - M.r.top, vx, vy, (float)std::min(count, 64), spread, up, 0});
}

// A ball turns back into snow: clumps fly, land on the drifts and pile up again.
void Shatter(Ball& b, float vx, float vy, float force) {
    float d = Dpi(b.x, b.y);
    int n = (int)std::clamp(b.r * b.r / (45.0f * d * d), 6.0f, 64.0f);
    Burst(b.x, b.y, vx, vy, n, b.r * 0.7f, force);
    if (b.r > 40 * d) Burst(b.x, b.y - b.r * 0.3f, vx, vy, n, b.r * 0.8f, force * 0.8f);
}

void Remove(int id) {
    for (auto& o : g_balls) if (o.below == id) { o.below = -1; o.st = Ball::Fly; o.vy = std::min(o.vy, 0.0f); }
    std::erase_if(g_balls, [&](const Ball& b) { return b.id == id; });
    g_dirty = true;
}

Ball& NewBall(float x, float y, float r) {
    Ball b;
    b.id = g_nextId++;
    b.x = x; b.y = y; b.r = r;
    static Rng rng{0xBADC0DEu ^ (uint32_t)GetTickCount()};
    b.seed = rng.Next() | 1;
    b.outfit = g_outfitNext;
    g_balls.push_back(b);
    g_dirty = true;
    return g_balls.back();
}

// snowmen (balls standing on nothing) whose base sits on this monitor: only kMaxSnowmen of them are drawn per monitor
int RootsOn(int mon) {
    int n = 0;
    for (auto& b : g_balls) if (b.below < 0 && MonAt(b.x, b.y) == mon) n++;
    return n;
}

// ---------------------------------------------------------------- input (hook thread -> main thread)

struct Circle { float x, y, r; };
struct Shared {
    SRWLOCK lock = SRWLOCK_INIT;
    std::vector<Circle> balls;
    std::vector<RECT> piles;
    std::vector<RECT> wins;   // visible windows (front to back): the hook tells desktop from window without asking Windows
    bool enabled = false;
} g_sh;
enum EvType { kDown, kUp, kRDown, kDiag };
struct Ev { EvType type; POINT pt; };
std::mutex g_evMu;
std::vector<Ev> g_events;
std::atomic<bool> g_leftOurs{false}, g_rightOurs{false}, g_hookReady{false};
std::atomic<ULONGLONG> g_hookEventMs{0};   // last mouse event the hook saw (any kind)
std::atomic<DWORD> g_hookThreadId{0};
std::thread g_hookThread;
HHOOK g_hook{};

void Push(EvType t, POINT p) { std::lock_guard<std::mutex> l(g_evMu); g_events.push_back({t, p}); }

// the bare desktop (wallpaper and icons), not a window: snow lying there can be picked up. Called on the hook
// thread with the shared lock held: the window rectangles from the tracker, no WindowFromPoint (which can block on a
// hung window, and a low-level hook that blocks is dropped by Windows).
bool DesktopAtLocked(POINT p) {
    for (const RECT& r : g_sh.wins) if (PtInRect(&r, p)) return false;
    return true;
}

// called on the hook thread: must be quick (Windows drops a slow hook)
bool Grabbable(POINT p, bool right, bool checkDesktop) {
    AcquireSRWLockShared(&g_sh.lock);
    bool onBall = false, onPile = false;
    if (g_sh.enabled) {
        for (auto& c : g_sh.balls) {
            float dx = p.x - c.x, dy = p.y - c.y;
            if (dx * dx + dy * dy <= (c.r + 3) * (c.r + 3)) { onBall = true; break; }
        }
        if (!onBall && !right)
            for (auto& r : g_sh.piles)
                if (p.x >= r.left && p.x < r.right && p.y >= r.top && p.y < r.bottom) { onPile = true; break; }
    }
    bool desk = onPile && (!checkDesktop || DesktopAtLocked(p));
    ReleaseSRWLockShared(&g_sh.lock);
    if (onBall) return true;
    return desk;
}

LRESULT CALLBACK MouseProc(int code, WPARAM w, LPARAM l) {
    if (code == HC_ACTION) {
        const POINT p = ((MSLLHOOKSTRUCT*)l)->pt;
        g_hookEventMs = GetTickCount64();
        switch (w) {
        case WM_LBUTTONDOWN:
            if (Grabbable(p, false, true)) { g_leftOurs = true; Push(kDown, p); return 1; }
            break;
        case WM_LBUTTONUP:
            if (g_leftOurs.exchange(false)) { Push(kUp, p); return 1; }
            break;
        case WM_RBUTTONDOWN:
            if (Grabbable(p, true, false)) { g_rightOurs = true; Push(kRDown, p); return 1; }
            break;
        case WM_RBUTTONUP:
            if (g_rightOurs.exchange(false)) return 1;   // no desktop menu for a click that was ours
            break;
        }
    }
    return CallNextHookEx(nullptr, code, w, l);
}

// The low-level mouse hook costs a context switch into this thread for every mouse event in the whole system
// (1000-8000 a second with a gaming mouse). It is only attached while there is snow or a snowman to grab.
constexpr UINT kHookOn = WM_APP + 1, kHookOff = WM_APP + 2;
std::atomic<bool> g_hookWanted{false};
void HookThread() {
    MSG msg;
    PeekMessageW(&msg, nullptr, 0, 0, PM_NOREMOVE);   // the queue exists before anyone posts to it
    g_hookThreadId = GetCurrentThreadId();
    g_hookReady = true;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (msg.message == kHookOn && !g_hook) {
            g_hook = SetWindowsHookExW(WH_MOUSE_LL, MouseProc, GetModuleHandleW(nullptr), 0);
            if (!g_hook) LOG("snowmen: mouse hook failed (%lu): snowmen cannot be built by hand", GetLastError());
        } else if (msg.message == kHookOff && g_hook) {
            UnhookWindowsHookEx(g_hook);
            g_hook = nullptr;
            g_leftOurs = false; g_rightOurs = false;
        }
    }
    if (g_hook) UnhookWindowsHookEx(g_hook);
    g_hook = nullptr;
}
void WantHook(bool want) {
    if (g_hookWanted.exchange(want) == want) return;
    DWORD tid = g_hookThreadId.load();
    if (tid) PostThreadMessageW(tid, want ? kHookOn : kHookOff, 0, 0);
    else g_hookWanted = !want;   // the thread is not up yet: try again next frame
}

// ---------------------------------------------------------------- dragging

struct Drag {
    int id = -1;
    bool pending = false;         // pressed on a ball, not moved yet: a click unless it moves
    POINT down{};
    double downAt = 0;
    float offX = 0, offY = 0;
    float vx = 0, vy = 0;         // the hand's velocity, smoothed
    POINT last{};
    bool rolling = false;
    float sprayAcc = 0;
} g_drag;

bool PointOnBall(POINT p, Ball** out) {
    Ball* best = nullptr; float bd = 1e30f;
    for (auto& b : g_balls) {
        float dx = p.x - b.x, dy = p.y - b.y, d2 = dx * dx + dy * dy;
        if (d2 > (b.r + 3) * (b.r + 3)) continue;
        float score = d2 / (b.r * b.r) + (Above(b) ? 0.0f : -0.3f);   // the ball on top wins where two touch
        if (score < bd) { bd = score; best = &b; }
    }
    *out = best;
    return best != nullptr;
}

const Surf* PileUnder(POINT p, float& top) {
    for (auto& s : g_surfs) {
        if (p.x < s.x0 || p.x > s.x1) continue;
        float d = Dpi((float)p.x, s.y);
        float h = PileH(s, (float)p.x);
        if (h < 2.5f * d) continue;
        top = s.y - h;
        if (p.y >= top - 10 * d && p.y <= s.y + 4 * d) return &s;
    }
    return nullptr;
}

void OnDown(POINT p) {
    Ball* b;
    if (PointOnBall(p, &b)) {
        g_drag = {};
        g_drag.id = b->id; g_drag.pending = true; g_drag.down = p; g_drag.downAt = g_time;
        g_drag.offX = b->x - p.x; g_drag.offY = b->y - p.y; g_drag.last = p;
        return;
    }
    float top;
    if (const Surf* s = PileUnder(p, top)) {
        // scoop: a small ball comes up out of the drift, and leaves a dent
        if (RootsOn(MonAt((float)p.x, top)) >= kMaxSnowmen) return;   // the rest would be invisible
        float d = Dpi((float)p.x, s->y);
        float r = std::clamp(PileH(*s, (float)p.x) * 0.45f, 7.0f * d, 13.0f * d);
        Ball& nb = NewBall((float)p.x, top - r * 0.7f, r);
        nb.st = Ball::Held;
        nb.squash = 0.6f;
        Edit(*s, p.x - r * 1.6f, p.x + r * 1.6f, r * 0.7f);
        Burst((float)p.x, top, 0, -60, 8, r, 260 * d);
        g_drag = {};
        g_drag.id = nb.id; g_drag.down = p; g_drag.downAt = g_time; g_drag.last = p;
        g_outfitNext = (g_outfitNext + 1) % kOutfits;
    }
}

void OnUp(POINT p) {
    Ball* b = Find(g_drag.id);
    if (b && g_drag.pending) {
        // a click: the snowman hops, waves and changes its outfit
        Ball* root = Root(b);
        std::vector<Ball*> ch;
        Chain(root, ch);
        if (ch.size() >= 2) root->outfit = (root->outfit + 1) % kOutfits;
        root->hopT = 0; root->waveT = 0;
        g_dirty = true;
    } else if (b && b->st == Ball::Held) {
        float d = Dpi(b->x, b->y);
        float sp = std::hypot(g_drag.vx, g_drag.vy);
        float maxSp = 4200 * d;
        float k = sp > maxSp ? maxSp / sp : 1.0f;
        b->st = Ball::Fly;
        b->flyT = 0;
        b->vx = g_drag.vx * k; b->vy = g_drag.vy * k;
        if (sp < 260 * d) { b->vx *= 0.3f; b->vy = std::min(b->vy * 0.3f, 0.0f); }   // set down, not thrown
    }
    g_drag = {};
}

void OnRightDown(POINT p) {
    Ball* b;
    if (!PointOnBall(p, &b)) return;
    // poof: the whole snowman turns back into snow
    Ball* root = Root(b);
    std::vector<Ball*> ch;
    Chain(root, ch);
    std::vector<int> ids;
    for (Ball* c : ch) { Shatter(*c, 0, -100, 420 * Dpi(c->x, c->y)); ids.push_back(c->id); }
    for (int id : ids) Remove(id);
    if (g_drag.id >= 0 && !Find(g_drag.id)) g_drag = {};
}

// ---------------------------------------------------------------- simulation

void UpdateHeld(Ball& b, float dt, POINT cur) {
    float d = Dpi(b.x, b.y);
    float tx = cur.x + g_drag.offX, ty = cur.y + g_drag.offY;
    float k = 1 - std::exp(-dt * 18.0f);
    float hvx = (cur.x - g_drag.last.x) / std::max(dt, 1e-3f), hvy = (cur.y - g_drag.last.y) / std::max(dt, 1e-3f);
    g_drag.vx += (hvx - g_drag.vx) * k; g_drag.vy += (hvy - g_drag.vy) * k;
    g_drag.last = cur;

    // near a surface (or below it) the ball rolls along it and eats the snow; higher up it is carried
    const Surf* s = SurfBelow(tx, ty - b.r - 40 * d);
    float top = s ? Top(*s, tx) : 1e30f;
    bool roll = s && top - (ty + b.r) < 30 * d;
    g_drag.rolling = roll;
    if (roll) {
        float nx = b.x + (tx - b.x) * (1 - std::exp(-dt * 26.0f));
        float lo = s->x0 + b.r * 0.3f, hi = s->x1 - b.r * 0.3f;
        nx = lo <= hi ? std::clamp(nx, lo, hi) : 0.5f * (s->x0 + s->x1);   // a ledge narrower than the ball: its middle
        float dx = nx - b.x;
        float h = PileH(*s, nx);
        float sink = std::min(h * 0.35f, b.r * 0.22f);
        float ny = s->y - h - b.r + sink;
        b.y += (ny - b.y) * (1 - std::exp(-dt * 30.0f));
        b.angle += dx / b.r;
        if (std::fabs(dx) > 0.15f && h > 0.5f * d) {
            // the ball takes a bite out of the drift at its leading edge and grows by what it took
            float bite = std::min(h, 0.3f * b.r + 3 * d) * 0.62f;
            float area = std::fabs(dx) * bite * 2.6f;
            float maxR = 125 * d;
            b.r = std::min(maxR, std::sqrt(b.r * b.r + area / 3.14159f));
            float sgn = dx > 0 ? 1.0f : -1.0f;
            float lead0 = b.x + sgn * b.r * 0.45f, lead1 = nx + sgn * b.r * 0.45f;
            Edit(*s, std::min(lead0, lead1) - 3 * d, std::max(lead0, lead1) + 3 * d, bite);
            // and kicks up a little spray when it moves fast
            g_drag.sprayAcc += std::fabs(dx) * 0.035f;
            if (g_drag.sprayAcc > 1 && std::fabs(dx) / dt > 120 * d) {
                g_drag.sprayAcc = 0;
                Burst(nx + sgn * b.r * 0.6f, s->y - h, dx / dt * 0.25f, -80, 3, b.r * 0.25f, 220 * d);
            }
            b.squash = std::max(b.squash, 0.12f);
        }
        b.x = nx;
        // pushes loose snowballs and snowmen it rolls into
        for (auto& o : g_balls) {
            if (o.id == b.id || o.below >= 0 || o.st != Ball::Rest || InStackAbove(b, o)) continue;
            float ddx = o.x - b.x, ddy = o.y - b.y, need = b.r + o.r * 0.9f;
            if (ddx * ddx + ddy * ddy < need * need && std::fabs(ddy) < need) {
                float push = (ddx > 0 ? 1 : -1) * (need - std::fabs(ddx));
                if (o.r < b.r * 1.3f) { o.x += push; o.supOff += push; o.angle += push / o.r; o.vx = dx / dt * 0.6f; }
                else { b.x -= push; }
            }
        }
    } else {
        float kk = 1 - std::exp(-dt * 22.0f);
        float ox = b.x;
        b.x += (tx - b.x) * kk; b.y += (ty - b.y) * kk;
        b.angle += (b.x - ox) / b.r * 0.15f;   // a little turn as it swings in the hand
    }
    b.vx = g_drag.vx; b.vy = g_drag.vy;
}

void Land(Ball& b, const Surf& s, float impact) {
    float d = Dpi(b.x, b.y);
    b.st = Ball::Rest;
    b.supSlot = s.slot; b.supMon = s.mon; b.supOff = b.x - s.originX; b.lastOrigin = s.originX;
    b.lostFor = 0;
    b.vy = 0;
    b.squash = std::max(b.squash, Clamp01(impact / (1300 * d)));
    if (impact > 280 * d) Burst(b.x, b.y + b.r * 0.9f, b.vx * 0.2f, 0, (int)std::clamp(b.r / (4 * d), 3.0f, 14.0f), b.r * 0.6f, 160 * d + impact * 0.15f);
    b.gentle = false;
    g_dirty = true;
}

// returns false when the ball is gone
bool UpdateFly(Ball& b, float dt) {
    float d = Dpi(b.x, b.y);
    b.flyT += dt;
    b.vy += 2600 * d * dt;
    b.vx *= std::exp(-dt * 0.25f);
    float nx = b.x + b.vx * dt, ny = b.y + b.vy * dt;
    float sp = std::hypot(b.vx, b.vy);
    b.angle += b.vx * dt / b.r * 0.6f;

    auto SplatOnGlass = [&](float sx, float sy) {
        if (!g_mons.empty()) {
            const Mon& M = g_mons[MonAt(sx, sy)];
            M.o->weather.AddSplat(sx - M.r.left, sy - M.r.top, b.r);
        }
        Shatter(b, b.vx * 0.15f, b.vy * 0.15f, 240 * d);
        Remove(b.id);
    };
    // Hard flick into the pane: splat right onto the glass!
    if (!b.gentle && !Above(b) && b.flyT >= 0.09f && b.flyT <= 0.18f && sp > 2150 * d && b.vy < -250 * d) {
        SplatOnGlass(nx, ny);
        return false;
    }

    // other balls: land on top of one (a snowman grows), knock a head off, or bounce away
    for (auto& o : g_balls) {
        if (o.id == b.id || InStackAbove(b, o) || o.st == Ball::Held) continue;
        float dx = nx - o.x, dy = ny - o.y, dist = std::hypot(dx, dy), need = b.r + o.r * 0.9f;
        if (dist >= need || dist < 1e-3f) continue;
        Ball* ob = Root(&o);
        std::vector<Ball*> ch;
        Chain(ob, ch);
        bool top = !Above(o);
        if (sp > 1500 * d && !b.gentle) {
            // a hard throw: the snowball bursts, and a head (a ball on top of a stack) gets knocked off
            Shatter(b, b.vx * 0.3f, b.vy * 0.2f, 300 * d);
            if (top && o.below >= 0 && b.r > o.r * 0.35f) {
                o.below = -1; o.st = Ball::Fly; o.vx = b.vx * 0.45f; o.vy = -420 * d; o.squash = 0.6f;
            } else {
                ob->shiver = 1; ob->hopT = 0.25f;   // it flinches
            }
            Remove(b.id);
            return false;
        }
        if (top && dy < -o.r * 0.25f && b.r <= o.r * 1.12f && ch.size() < 4 && b.vy > -200 * d) {
            int above = 1;
            for (Ball* a = Above(b); a; a = Above(*a)) above++;
            if ((int)ch.size() + above <= 4) {
                b.below = o.id;
                b.stackDx = std::clamp(dx, -o.r * 0.22f, o.r * 0.22f);
                b.st = Ball::Rest;
                b.vx = b.vy = 0;
                b.squash = 0.7f;
                ob->squash = std::max(ob->squash, 0.35f);
                Burst(o.x + b.stackDx, o.y - o.r * 0.85f, 0, 0, 10, b.r * 0.7f, 260 * d);
                if (ch.size() + above >= 2 && ob->aliveT < 0) ob->aliveT = 0;   // it comes alive
                // the bottom of a stack keeps the outfit; a new head brings nothing
                g_dirty = true;
                return true;
            }
        }
        // bounce off (and roll off the side of a head that is too small to stand on)
        float nxn = dx / dist, nyn = dy / dist;
        float vn = b.vx * nxn + b.vy * nyn;
        if (vn < 0) { b.vx -= 1.3f * vn * nxn; b.vy -= 1.3f * vn * nyn; }
        if (std::fabs(nxn) < 0.25f) b.vx += (nxn >= 0 ? 1 : -1) * 120 * d;   // never balance on the very top
        nx = o.x + nxn * need; ny = o.y + nyn * need;
    }

    // surfaces
    if (b.vy >= 0) {
        const Surf* s = SurfBelow(nx, b.y);   // from its middle: a ball set down sinks into the drift a little
        if (s) {
            float top = Top(*s, nx);
            if (ny + b.r >= top) {
                float impact = b.vy;
                if (impact > 2100 * d && !b.gentle && b.r < 70 * d && !Above(b)) {
                    // splat: the snowball bursts on the ledge and its snow joins the drift
                    Shatter(b, b.vx * 0.35f, 0, 280 * d);
                    Edit(*s, nx - b.r * 1.2f, nx + b.r * 1.2f, -b.r * 0.35f);
                    Remove(b.id);
                    return false;
                }
                b.x = nx;
                b.y = top - b.r + std::min(PileH(*s, nx) * 0.35f, b.r * 0.22f);
                Land(b, *s, impact);
                return true;
            }
        }
    }
    // the edges of the desktop: hard throw into border/ceiling splats on the glass
    if (nx - b.r < g_virt.left) {
        if (sp > 1150 * d && !b.gentle && !Above(b)) { SplatOnGlass((float)g_virt.left + b.r * 0.6f, ny); return false; }
        nx = g_virt.left + b.r; b.vx = std::fabs(b.vx) * 0.35f;
    }
    if (nx + b.r > g_virt.right) {
        if (sp > 1150 * d && !b.gentle && !Above(b)) { SplatOnGlass((float)g_virt.right - b.r * 0.6f, ny); return false; }
        nx = g_virt.right - b.r; b.vx = -std::fabs(b.vx) * 0.35f;
    }
    if (ny - b.r < g_virt.top && b.vy < 0) {
        if (sp > 1050 * d && !b.gentle && !Above(b)) { SplatOnGlass(nx, (float)g_virt.top + b.r * 0.6f); return false; }
        b.vy = std::fabs(b.vy) * 0.3f;
    }
    b.x = nx; b.y = ny;
    if (b.y - b.r > g_virt.bottom + 50) { Remove(b.id); return false; }
    return true;
}

void UpdateRest(Ball& b, float dt) {
    float d = Dpi(b.x, b.y);
    // find what it stands on
    const Surf* s = nullptr;
    float xmin = 1e30f, xmax = -1e30f;
    for (auto& c : g_surfs) {
        if (c.slot != b.supSlot || (b.supSlot == 0 && c.mon != b.supMon)) continue;
        if (!s) s = &c;
        xmin = std::min(xmin, c.x0); xmax = std::max(xmax, c.x1);
        if (b.x >= c.x0 && b.x <= c.x1) s = &c;
    }
    if (!s) {
        b.lostFor += dt;
        if (b.lostFor > 0.6) { b.st = Ball::Fly; b.vy = 0; }   // its window went away
        return;
    }
    b.lostFor = 0;
    if (s->slot != 0) {
        float jump = s->originX - b.lastOrigin;
        b.lastOrigin = s->originX;
        float nx = s->originX + b.supOff;
        if (std::fabs(jump) > 60 * d) { b.st = Ball::Fly; b.vx = jump / std::max(dt, 1e-3f) * 0.25f; b.vy = -200 * d; return; }   // yanked away
        b.angle += (nx - b.x) / b.r * 0.2f;
        b.x = nx;
    }
    // a roll that runs out
    b.vx *= std::exp(-dt * 3.5f);
    if (std::fabs(b.vx) < 2) b.vx = 0;
    b.x += b.vx * dt; b.supOff += b.vx * dt;
    b.angle += b.vx * dt / b.r;
    if (b.x < xmin - b.r * 0.05f || b.x > xmax + b.r * 0.05f) { b.st = Ball::Fly; b.vy = 0; return; }   // off the edge
    float h = PileH(*s, b.x);
    float ny = s->y - h - b.r + std::min(h * 0.35f, b.r * 0.22f);
    b.y += (ny - b.y) * (1 - std::exp(-dt * 8.0f));
}

void PublishShapes(bool enabled) {
    static double nextPiles = 0;
    // only what Instances draws can be grabbed: the first kMaxSnowmen snowmen on each monitor, with what sits on them
    static std::vector<Circle> balls;
    static std::vector<int> drawnRoots, perMon;
    balls.clear(); drawnRoots.clear();
    perMon.assign(g_mons.size() + 1, 0);
    for (auto& b : g_balls)
        if (b.below < 0) {
            int& n = perMon[MonAt(b.x, b.y)];
            if (n < kMaxSnowmen) { n++; drawnRoots.push_back(b.id); }
        }
    for (auto& b : g_balls) {
        const Ball* r = &b;
        for (int guard = 0; r->below >= 0 && guard < 16; guard++) { const Ball* u = Find(r->below); if (!u) break; r = u; }
        if (std::find(drawnRoots.begin(), drawnRoots.end(), r->id) != drawnRoots.end()) balls.push_back({b.x, b.y, b.r});
    }
    std::vector<RECT> piles;
    bool redoPiles = g_time >= nextPiles;
    if (redoPiles) {
        nextPiles = g_time + 0.08;
        for (auto& s : g_surfs) {
            float d = Dpi((s.x0 + s.x1) * 0.5f, s.y);
            float step = 16 * d;
            bool inRun = false;          // chunks only join the area before them on the same ledge, side by side
            for (float x = s.x0; x < s.x1; x += step) {
                float h = PileH(s, x + step * 0.5f);
                if (h < 3 * d) { inRun = false; continue; }
                RECT r{(LONG)x, (LONG)(s.y - h - 8 * d), (LONG)(x + step + 1), (LONG)(s.y + 3 * d)};
                if (inRun) {
                    piles.back().right = std::max(piles.back().right, r.right);
                    piles.back().top = std::min(piles.back().top, r.top);
                } else piles.push_back(r);
                inRun = true;
            }
        }
    }
    AcquireSRWLockExclusive(&g_sh.lock);
    g_sh.enabled = enabled;
    g_sh.balls.swap(balls);
    if (redoPiles) g_sh.piles.swap(piles);
    ReleaseSRWLockExclusive(&g_sh.lock);
}

// ---------------------------------------------------------------- saving

std::wstring SavePath() { return AppDataDir() + L"\\snowmen.txt"; }

void Save() {
    std::wstring tmp = SavePath() + L".tmp";
    FILE* f = _wfopen(tmp.c_str(), L"w");
    if (!f) return;
    fprintf(f, "# overcast snowmen: id x y r angle below stackDx outfit seed frost\n");
    for (auto& b : g_balls) {
        if (b.st == Ball::Held) continue;
        fprintf(f, "%d %.1f %.1f %.2f %.3f %d %.2f %d %u %.3f\n", b.id, b.x, b.y, b.r, b.angle, b.below, b.stackDx, b.outfit, b.seed, b.frost);
    }
    fclose(f);
    MoveFileExW(tmp.c_str(), SavePath().c_str(), MOVEFILE_REPLACE_EXISTING);
    g_dirty = false;
}

void Load() {
    FILE* f = _wfopen(SavePath().c_str(), L"r");
    if (!f) return;
    char line[256];
    while (fgets(line, sizeof line, f)) {
        if (line[0] == '#') continue;
        Ball b;
        unsigned seed = 1;
        if (sscanf(line, "%d %f %f %f %f %d %f %d %u %f", &b.id, &b.x, &b.y, &b.r, &b.angle, &b.below, &b.stackDx, &b.outfit, &seed, &b.frost) < 8) continue;
        if (!std::isfinite(b.x) || !std::isfinite(b.y) || !std::isfinite(b.r) || b.r < 4.0f || b.r > 400.0f) continue;
        if (!std::isfinite(b.angle)) b.angle = 0;
        if (!std::isfinite(b.stackDx)) b.stackDx = 0;
        b.frost = Clamp01(std::isfinite(b.frost) ? b.frost : 0.0f);
        b.seed = seed | 1; b.st = b.below >= 0 ? Ball::Rest : Ball::Fly; b.gentle = true;
        b.outfit = std::clamp(b.outfit, 0, kOutfits - 1);
        if (g_balls.size() < (size_t)(kMaxSnowmen * 4)) g_balls.push_back(b);
        g_nextId = std::max(g_nextId, b.id + 1);
    }
    fclose(f);
    for (auto& b : g_balls) {
        if (b.below >= 0 && !Find(b.below)) { b.below = -1; b.st = Ball::Fly; }
        std::vector<Ball*> ch;
        if (b.below < 0) { Chain(&b, ch); if (ch.size() >= 2) b.aliveT = 100; }
    }
    LOG("snowmen: %zu snowballs back from last time", g_balls.size());
}

// ---------------------------------------------------------------- test scripts (snapshot runs)

int g_demo = 0;               // --snowman-demo: finished snowmen on the ground, for looking at the rendering
double g_scriptT0 = -1;       // --snowman-script: a scripted hand builds one
bool g_scriptDown = false;

POINT Script(POINT real) {
    if (g_mons.empty()) return real;
    const Mon& M = g_mons[0];
    float W = (float)(M.r.right - M.r.left), gy = (float)M.work.bottom, L = (float)M.r.left;
    float t = (float)(g_time - g_scriptT0);
    auto at = [&](float fx, float y) { return POINT{(LONG)(L + fx * W), (LONG)y}; };
    auto lerpP = [](POINT a, POINT b, float u) { u = Clamp01(u); u = u * u * (3 - 2 * u); return POINT{(LONG)Lerp((float)a.x, (float)b.x, u), (LONG)Lerp((float)a.y, (float)b.y, u)}; };
    // three rolls: big, medium, small; each one but the first is lifted onto the last
    struct Leg { float start, x0, x1, x2, rollTime; };
    static const Leg legs[3] = {{0.0f, 0.10f, 0.92f, 0.45f, 7.0f}, {9.0f, 0.62f, 0.95f, 0.70f, 4.0f}, {16.0f, 0.75f, 0.92f, 0.80f, 2.2f}};
    POINT p = real;
    bool down = false;
    for (int k = 0; k < 3; k++) {
        const Leg& g = legs[k];
        float u = t - g.start;
        if (u < 0) break;
        float half = g.rollTime * 0.55f;
        if (u < g.rollTime) {
            p = u < half ? lerpP(at(g.x0, gy - 4), at(g.x1, gy - 4), u / half) : lerpP(at(g.x1, gy - 4), at(g.x2, gy - 4), (u - half) / (g.rollTime - half));
            down = true;
        } else if (k > 0 && u < g.rollTime + 2.0f) {
            // lift it, carry it over the snowman, let go just above
            Ball* base = nullptr;
            for (auto& b : g_balls) if (b.st == Ball::Rest && !Above(b) && (!base || b.r > base->r)) if (b.id != g_drag.id) base = &b;
            Ball* held = Find(g_drag.id);
            float lift = u - g.rollTime;
            POINT from = at(g.x2, gy - 4);
            POINT top = base && held ? POINT{(LONG)base->x, (LONG)(base->y - base->r - held->r - 40)} : from;
            POINT high{(from.x + top.x) / 2, top.y - 160};
            p = lift < 0.7f ? lerpP(from, high, lift / 0.7f) : lerpP(high, top, (lift - 0.7f) / 0.9f);
            down = lift < 1.8f;
        }
    }
    if (down && !g_scriptDown) OnDown(p);
    if (!down && g_scriptDown) OnUp(p);
    g_scriptDown = down;
    return p;
}

void SpawnDemo() {
    if (g_mons.empty()) return;
    const Mon& M = g_mons[0];
    float W = (float)(M.r.right - M.r.left), gy = (float)M.work.bottom, L = (float)M.r.left, d = M.dpi;
    auto snowman = [&](float fx, std::initializer_list<float> radii, int outfit, float drop) {
        int below = -1; float y = gy - drop;
        for (float r : radii) {
            Ball& b = NewBall(L + fx * W, 0, r * d);
            b.outfit = outfit; b.gentle = true;
            if (below < 0) { b.st = Ball::Fly; y -= r * d; b.y = y; }
            else { Ball* lo = Find(below); b.below = below; b.st = Ball::Rest; b.y = lo->y - lo->r - r * d; b.stackDx = 0; }
            b.angle = b.id * 1.3f;
            below = b.id;
        }
        Ball* root = Root(Find(below));
        std::vector<Ball*> ch; Chain(root, ch);
        if (ch.size() >= 2) root->aliveT = g_demo == 2 ? 0.0f : 100.0f;
    };
    snowman(0.5f, {78, 58, 40}, 0, 0);
    snowman(0.22f, {62, 44}, 1, 0);
    snowman(0.78f, {70, 52, 38}, 2, 0);
    NewBall(L + 0.36f * W, gy - 40 * d, 26 * d).gentle = true;
}

} // namespace

// ---------------------------------------------------------------- interface

void Start() {
    g_scriptT0 = TestArg(L"--snowman-script", -1);
    g_demo = (int)TestArg(L"--snowman-demo", 0);
    if (!g_snapshotMode) {
        Load();
        g_hookThread = std::thread(HookThread);
    }
}

void Stop() {
    if (g_hookThread.joinable()) {
        for (int k = 0; k < 200 && !g_hookReady; k++) Sleep(5);
        DWORD tid = g_hookThreadId.load();
        if (tid) PostThreadMessageW(tid, WM_QUIT, 0, 0);
        g_hookThread.join();
    }
    if (!g_snapshotMode) Save();
}

bool Any() { return !g_balls.empty(); }
int Count() { int n = 0; for (auto& b : g_balls) if (b.below < 0) n++; return n; }

void Clear() {
    for (auto& b : g_balls) if (!g_mons.empty()) Shatter(b, 0, -100, 380 * Dpi(b.x, b.y));
    g_balls.clear();
    g_drag = {};
    g_dirty = true;
}

void Update(double dtD, const Settings& s, const WindowTracker& tracker, std::vector<std::unique_ptr<Overlay>>& overlays,
            POINT cursor, bool paused) {
    float dt = (float)std::clamp(dtD, 1e-4, 0.05);
    g_time += dt;
    // monitors and the surfaces snow lies on
    g_mons.clear();
    g_virt = {LONG_MAX, LONG_MAX, LONG_MIN, LONG_MIN};
    for (auto& o : overlays) {
        UINT dx = 96, dy = 96;
        GetDpiForMonitor(o->monitor, MDT_EFFECTIVE_DPI, &dx, &dy);
        g_mons.push_back({o.get(), o->rect, o->weather.workRect, dx / 96.0f});
        g_virt.left = std::min(g_virt.left, o->rect.left); g_virt.top = std::min(g_virt.top, o->rect.top);
        g_virt.right = std::max(g_virt.right, o->rect.right); g_virt.bottom = std::max(g_virt.bottom, o->rect.bottom);
    }
    if (g_mons.empty()) return;
    g_surfs.clear();
    for (int i = 0; i < (int)g_mons.size(); i++)
        g_surfs.push_back({(float)g_mons[i].r.left, (float)g_mons[i].r.right, (float)g_mons[i].work.bottom, i, 0, (float)g_mons[i].r.left});
    if (g_sky.eff.windowsAreRoofs)
        for (auto& sp : tracker.Spans())
            g_surfs.push_back({(float)sp.x0, (float)sp.x1, (float)sp.y, MonAt((float)(sp.x0 + sp.x1) * 0.5f, (float)sp.y), sp.slot, (float)sp.originX});

    const bool snowing = g_sky.eff.snow > 0.01f;
    const bool on = s.snowmen;
    if (!on && !g_balls.empty()) Clear();
    for (auto& m : g_mons) m.o->weather.wantPiles = on && (snowing || !g_balls.empty());
    g_windNow += (g_sky.windNow - g_windNow) * (1 - std::exp(-dt * 0.8f));   // the scarf follows the wind slowly, not every gust
    g_rainNow = Clamp01(g_sky.eff.rain * g_sky.musicRain);

    if (g_demo && g_balls.empty() && g_time > 0.5) { SpawnDemo(); g_demo = -g_demo; }
    if (g_scriptT0 >= 0 && g_time >= g_scriptT0) cursor = Script(cursor);
    g_cursor = cursor;

    // recover if WM_LBUTTONUP was lost (UAC / lock screen / elevated window): the hook goes silent for a while.
    // (GetAsyncKeyState cannot tell: the hook eats our button-down, so the button never reads as down.)
    // Holding a ball still also leaves the hook silent, so the quick path needs the secure desktop (UAC, lock screen) to
    // have taken input; otherwise only a long silence counts.
    const ULONGLONG silent = g_leftOurs ? GetTickCount64() - g_hookEventMs.load() : 0;
    bool secure = false;
    if (silent > 2000) {
        HDESK d = OpenInputDesktop(0, FALSE, DESKTOP_READOBJECTS);
        secure = !d;
        if (d) CloseDesktop(d);
    }
    if (g_leftOurs && (secure || silent > 30000)) {
        g_leftOurs = false;
        OnUp(cursor);
    }

    // what the hand did
    std::vector<Ev> evs;
    { std::lock_guard<std::mutex> l(g_evMu); evs.swap(g_events); }
    for (auto& e : evs) {
        if (!on || paused) { if (e.type == kUp) OnUp(e.pt); continue; }
        if (e.type == kDown) OnDown(e.pt);
        else if (e.type == kUp) OnUp(e.pt);
        else if (e.type == kRDown) OnRightDown(e.pt);
    }
    // a press on a ball that starts to move picks it up (off whatever it stood on; what sits on it comes along)
    if (Ball* b = Find(g_drag.id)) {
        if (g_drag.pending && std::hypot((float)(cursor.x - g_drag.down.x), (float)(cursor.y - g_drag.down.y)) > 5 * Dpi(b->x, b->y)) {
            g_drag.pending = false;
            if (b->below >= 0) {
                Ball* lo = Find(b->below);
                b->below = -1;
                if (lo) { Ball* r = Root(lo); r->squash = std::max(r->squash, 0.2f); }
            }
            b->st = Ball::Held;
            b->squash = std::max(b->squash, 0.3f);
        }
    } else if (g_drag.id >= 0) g_drag = {};

    // physics: roots first, then whatever sits on them, bottom up
    std::vector<int> ids;
    for (auto& b : g_balls) ids.push_back(b.id);
    for (int id : ids) {
        Ball* b = Find(id);
        if (!b || b->below >= 0) continue;
        if (b->st == Ball::Held) {
            if (b->id == g_drag.id && !g_drag.pending) UpdateHeld(*b, dt, cursor);
            else b->st = Ball::Fly;
        } else if (b->st == Ball::Fly) {
            if (!UpdateFly(*b, dt)) continue;
        } else UpdateRest(*b, dt);
    }
    for (int pass = 0; pass < 4; pass++)
        for (auto& b : g_balls) {
            if (b.below < 0) continue;
            Ball* lo = Find(b.below);
            if (!lo) { b.below = -1; b.st = Ball::Fly; continue; }
            b.x = lo->x + b.stackDx;
            b.y = lo->y - (lo->r + b.r) * 0.86f;
            b.st = Ball::Rest;
        }

    // weather on them: snow collects on hats and arms, they melt when it stops snowing (faster in rain)
    for (auto& b : g_balls) {
        float d = Dpi(b.x, b.y);
        b.squash *= std::exp(-dt * 7.0f);
        b.hopT += dt; b.waveT += dt; b.shiver *= std::exp(-dt * 3.0f);
        if (b.aliveT >= 0) b.aliveT += dt;
        if (snowing) {
            b.frost = std::min(1.0f, b.frost + dt * g_sky.eff.snow * 0.025f);
            b.melt = std::max(0.0f, b.melt - dt / 40.0f);
        } else if (b.st != Ball::Held) {
            float rate = (0.22f + 2.6f * g_rainNow) * d;
            b.r -= rate * dt;
            b.melt = std::min(1.0f, b.melt + dt / 40.0f * (1 + 4 * g_rainNow));
            b.frost = std::max(0.0f, b.frost - dt * (0.06f + 0.3f * g_rainNow));
            // slump visibly as rain softens and melts them
            b.squash = std::max(b.squash, b.melt * (0.12f + 0.25f * g_rainNow));
        }
        if (g_sky.Flash(g_sky.time) > 0.35f) b.shiver = std::max(b.shiver, g_sky.Flash(g_sky.time) * 0.7f);
        b.wet += (g_rainNow - b.wet) * (1 - std::exp(-dt * 0.5f));
    }
    for (int k = (int)g_balls.size() - 1; k >= 0; k--)
        if (g_balls[k].r < 4 * Dpi(g_balls[k].x, g_balls[k].y)) Remove(g_balls[k].id);
    // a snowman that lost its head is no longer alive; a stack that is one again comes alive again
    for (auto& b : g_balls) {
        if (b.below >= 0) continue;
        bool stack = Above(b) != nullptr;
        if (!stack) b.aliveT = -1;
        else if (b.aliveT < 0) b.aliveT = 0;
    }

    // faces: they look at the cursor and nod to the music
    for (auto& b : g_balls) {
        if (b.below >= 0) continue;
        std::vector<Ball*> ch;
        Chain(&b, ch);
        Ball* head = ch.back();
        float yawT = std::clamp((cursor.x - head->x) / (head->r * 7), -0.55f, 0.55f);
        float pitchT = std::clamp((head->y - cursor.y) / (head->r * 9), -0.35f, 0.4f);
        b.yaw += (yawT - b.yaw) * (1 - std::exp(-dt * 4.0f));
        b.pitch += (pitchT - b.pitch) * (1 - std::exp(-dt * 4.0f));
        float sway = 0.035f * std::sin((float)g_time * 0.8f + (b.seed & 255));
        float tiltT = ((g_sky.beatCount + (b.seed & 1)) & 1 ? 1.0f : -1.0f) * g_sky.beat * 0.16f + sway;
        b.tilt += (tiltT - b.tilt) * (1 - std::exp(-dt * 14.0f));
    }

    const bool enabled = on && !paused && (snowing || !g_balls.empty() || g_sky.hasSnowLedges);
    {
        AcquireSRWLockExclusive(&g_sh.lock);
        const auto& w = tracker.Windows();
        g_sh.wins.assign(w.begin(), w.end());
        ReleaseSRWLockExclusive(&g_sh.lock);
    }
    PublishShapes(enabled);
    if (!g_snapshotMode) WantHook(enabled || g_drag.id >= 0);
    if (!g_snapshotMode && g_dirty && g_time > g_saveAt) { g_saveAt = g_time + 20; Save(); }
}

void Instances(const RECT& mr, std::vector<GpuSnowman>& out) {
    out.clear();
    kinetic::SongLook lk = kinetic::CurrentLook();
    float accentW = Clamp01((std::fabs(g_sky.lookTint[0] - 1) + std::fabs(g_sky.lookTint[1] - 1) + std::fabs(g_sky.lookTint[2] - 1)) * 6);
    static const float scarves[5][3] = {{0.50f, 0.03f, 0.04f}, {0.05f, 0.22f, 0.08f}, {0.05f, 0.11f, 0.38f}, {0.62f, 0.36f, 0.03f}, {0.30f, 0.05f, 0.24f}};
    static const float hats[5][3] = {{0.05f, 0.30f, 0.32f}, {0.55f, 0.06f, 0.05f}, {0.62f, 0.42f, 0.05f}, {0.07f, 0.09f, 0.30f}, {0.40f, 0.05f, 0.30f}};
    for (auto& b : g_balls) {
        if (b.below >= 0 || out.size() >= (size_t)kMaxSnowmen) continue;
        std::vector<Ball*> ch;
        Chain(&b, ch);
        float d = Dpi(b.x, b.y);
        // hop on a click: a quick jump with a squash at take-off and landing
        float hop = b.hopT < 0.45f ? std::sin(b.hopT / 0.45f * 3.14159f) : 0.0f;
        float lift = hop * b.r * 0.35f;
        float maxR = 0;
        for (Ball* c : ch) maxR = std::max(maxR, c->r);
        Ball* head = ch.back();
        float bob = g_sky.beat * head->r * 0.06f;
        GpuSnowman g{};
        float x0 = 1e30f, y0 = 1e30f, x1 = -1e30f, y1 = -1e30f;
        for (size_t i = 0; i < ch.size(); i++) {
            Ball* c = ch[i];
            float shiver = b.shiver * std::sin((float)g_time * 60 + i) * 2 * d;
            float cy = c->y - lift - (i + 1 == ch.size() && ch.size() >= 2 ? bob : 0.0f);
            g.ball[i][0] = c->x - mr.left + shiver; g.ball[i][1] = cy - mr.top; g.ball[i][2] = c->r; g.ball[i][3] = c->angle;
            x0 = std::min(x0, c->x - c->r); x1 = std::max(x1, c->x + c->r);
            y0 = std::min(y0, cy - c->r); y1 = std::max(y1, cy + c->r);
        }
        bool alive = ch.size() >= 2;
        float hr = head->r;
        if (alive) {
            Ball* torso = ch[ch.size() - 2];
            x0 = std::min({x0, torso->x - torso->r * 2.0f, head->x - hr * 1.6f});
            x1 = std::max({x1, torso->x + torso->r * 2.0f, head->x + hr * 1.6f});
            y0 = std::min({y0, head->y - lift - hr * 2.6f, torso->y - torso->r * 1.9f});
        }
        // room for the shadow it casts behind, down and to the right
        x1 += maxR * 0.7f + 6 * d; y1 += maxR * 0.25f + 6 * d; x0 -= 6 * d; y0 -= 6 * d;
        if (x1 < mr.left || x0 > mr.right || y1 < mr.top || y0 > mr.bottom) continue;
        g.box[0] = x0 - mr.left; g.box[1] = y0 - mr.top; g.box[2] = x1 - mr.left; g.box[3] = y1 - mr.top;
        g.info[0] = (float)ch.size(); g.info[1] = (float)b.outfit; g.info[2] = (float)(b.seed % 997); g.info[3] = b.frost;
        float wave = b.waveT < 2.2f ? std::sin(b.waveT / 2.2f * 3.14159f) : 0.0f;
        g.look[0] = b.yaw; g.look[1] = b.pitch; g.look[2] = wave; g.look[3] = b.tilt;
        float ledge = b.st == Ball::Rest ? b.y + b.r : 1e6f;
        for (auto& sf : g_surfs)
            if (b.st == Ball::Rest && sf.slot == b.supSlot && (b.supSlot != 0 || sf.mon == b.supMon) && b.x >= sf.x0 && b.x <= sf.x1) ledge = sf.y;
        g.fx[0] = b.melt; g.fx[1] = ledge - mr.top; g.fx[2] = hop; g.fx[3] = b.squash;
        const float* sc = scarves[b.seed % 5];
        const float* hc = hats[(b.seed / 5) % 5];
        for (int i = 0; i < 3; i++) {
            g.scarf[i] = Lerp(sc[i], lk.accent[i] * 0.55f, accentW * 0.5f);
            g.hat[i] = Lerp(hc[i], lk.accent[i] * 0.7f, accentW * 0.8f);
        }
        g.anim[0] = alive ? std::max(b.aliveT, 0.0f) : -1.0f;
        g.anim[1] = g_windNow; g.anim[2] = b.wet; g.anim[3] = (float)(g_cursor.x - mr.left);
        out.push_back(g);
    }
}

float HoverGlow(const RECT& mr, float& x, float& y) {
    // how much the snow under the cursor invites a grab (the drift brightens a little there)
    x = (float)(g_cursor.x - mr.left); y = (float)(g_cursor.y - mr.top);
    if (g_drag.id >= 0 || g_cursor.x < mr.left || g_cursor.x >= mr.right || g_cursor.y < mr.top || g_cursor.y >= mr.bottom) return 0;
    bool hit = false;
    AcquireSRWLockShared(&g_sh.lock);
    if (g_sh.enabled)
        for (auto& r : g_sh.piles) if (g_cursor.x >= r.left && g_cursor.x < r.right && g_cursor.y >= r.top && g_cursor.y < r.bottom) { hit = true; break; }
    ReleaseSRWLockShared(&g_sh.lock);
    if (!hit) return 0;
    // the same rule as a press: snow on the bare desktop (looked up at most every 100 ms)
    static double at = -1; static bool desk = false; static POINT where{};
    if (g_time - at > 0.1 || where.x != g_cursor.x || where.y != g_cursor.y) { at = g_time; where = g_cursor; if (g_snapshotMode) desk = true; else { AcquireSRWLockShared(&g_sh.lock); desk = DesktopAtLocked(g_cursor); ReleaseSRWLockShared(&g_sh.lock); } }
    return desk ? 1.0f : 0.0f;
}

} // namespace snowman
