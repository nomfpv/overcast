// Kinetic lyrics, redesigned as a lyric video: each line is typeset with real hierarchy (one hero word set huge,
// the rest small and tight around it), placed in a world the camera travels through as one continuous shot, and
// lit word by word as it is sung (a sweep with a hot leading edge, a switch-on flash). Light, bloom, shadow,
// chromatic split and depth of field come from the post pass in kinetic_post.
// Every pose is a pure function of time, so motion blur is real: a moving word is drawn at several sub-frame
// times and summed.
#include "kinetic.h"
#include "songprint.h"
#include <DirectXPackedVector.h>
#include "kinetic_post.h"
#include "weather.h"
#include "lyric_events.h"
#include "kinetic_style.h"
#include "fontmatch.h"
#include "sync.h"
#include "gpu.h"
#include <wincodec.h>
#include <set>
#include <ctime>
#include <array>
#include <mutex>
#include <thread>
#include <atomic>

namespace kinetic {
namespace {
using Mat = D2D1::Matrix3x2F;
constexpr float kPi = 3.14159265f;
constexpr float kShutter = 1.0f / 40;   // motion blur exposure (a little longer than a 180 degree shutter at 24 fps)

// ---------------------------------------------------------------- small helpers
uint32_t g_seed = 1;
float RR() {
    g_seed += 0x6D2B79F5u;
    uint32_t t = g_seed;
    t = (t ^ (t >> 15)) * (1u | t);
    t = (t + ((t ^ (t >> 7)) * (61u | t))) ^ t;
    return ((t ^ (t >> 14)) & 0xffffff) / 16777216.0f;
}
float Rnd(float a, float b) { return a + RR() * (b - a); }
uint32_t HashStr(const std::wstring& s) { uint32_t h = 2166136261u; for (wchar_t c : s) { h ^= c; h *= 16777619u; } return h; }
float Hash1(uint32_t a) { a ^= a >> 16; a *= 0x7feb352dU; a ^= a >> 15; a *= 0x846ca68bU; a ^= a >> 16; return (a & 0xffffff) / 16777216.0f; }
std::wstring LowerW(std::wstring s) { for (auto& c : s) c = (wchar_t)towlower(c); return s; }
float Smooth(float a, float b, float x) { float t = Clamp01((x - a) / (b - a)); return t * t * (3 - 2 * t); }
float EaseInOut(float t) { t = Clamp01(t); return t < 0.5f ? 4 * t * t * t : 1 - std::pow(-2 * t + 2, 3.0f) / 2; }
float EaseOutExpo(float t) { t = Clamp01(t); return t >= 1 ? 1 : 1 - std::pow(2.0f, -10 * t); }
float EaseInOutSine(float t) { t = Clamp01(t); return -(std::cos(kPi * t) - 1) / 2; }
// damped spring from 0 to 1 (u in seconds, w = stiffness, z = damping ratio): overshoot, settle
float Spring(float u, float w, float z) {
    if (u <= 0) return 0;
    float wd = w * std::sqrt(1 - z * z);
    return 1 - std::exp(-z * w * u) * (std::cos(wd * u) + z * w / wd * std::sin(wd * u));
}
const Glyphs& G(const std::wstring& t, Face f) { return g_text.Get(t, f); }

// ---------------------------------------------------------------- colour
struct C3 { float r = 1, g = 1, b = 1; };
C3 Mix(C3 a, C3 b, float t) { return {Lerp(a.r, b.r, t), Lerp(a.g, b.g, t), Lerp(a.b, b.b, t)}; }
C3 Mul(C3 a, float k) { return {a.r * k, a.g * k, a.b * k}; }
float Lin(float c) { c = Clamp01(c); return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f); }
C3 Lin(C3 c) { return {Lin(c.r), Lin(c.g), Lin(c.b)}; }
C3 Hsv(float h, float s, float v) {
    h = std::fmod(std::fmod(h, 1.0f) + 1, 1.0f) * 6; int i = (int)h; float f = h - i, p = v * (1 - s), q = v * (1 - s * f), t = v * (1 - s * (1 - f));
    switch (i % 6) { case 0: return {v, t, p}; case 1: return {q, v, p}; case 2: return {p, v, t}; case 3: return {p, q, v}; case 4: return {t, p, v}; default: return {v, p, q}; }
}
void ToHsv(C3 c, float& h, float& s, float& v) {
    float mx = std::max({c.r, c.g, c.b}), mn = std::min({c.r, c.g, c.b}), d = mx - mn; v = mx; s = mx > 0 ? d / mx : 0; h = 0;
    if (d > 1e-5f) { if (mx == c.r) h = std::fmod((c.g - c.b) / d, 6.0f); else if (mx == c.g) h = (c.b - c.r) / d + 2; else h = (c.r - c.g) / d + 4; h /= 6; if (h < 0) h += 1; }
}
// Three colours: a = the hero accent, b = a second hue for edges, echoes and ad-libs, paper = warm white for the
// supporting words (a hint of a). All linear.
struct Pal { C3 a{1, 0.2f, 0.45f}, b{0.25f, 0.7f, 1}, paper{1, 0.96f, 0.93f}; };
Pal PalFromHue(float h, float s, float h2) {
    Pal p; s = std::max(0.55f, s);
    p.a = Lin(Hsv(h, s, 1)); p.b = Lin(Hsv(h2, std::max(0.5f, s * 0.9f), 1));
    p.paper = Mix(C3{1, 0.965f, 0.93f}, p.a, 0.06f);
    return p;
}

// ---------------------------------------------------------------- the model
enum Role { RHero, RSupport, RAdlib, RLabel };
enum Enter { ERise, ESlam, ETrack, EDrop, EGlitch, EFade, ESpin, EZoom, EWave, EFlip, EAssemble, EType, ESplit };   // the style table only knows the first six; the rest are picked per line in Show()
constexpr int kLineEnters = 7;   // ESpin .. ESplit
enum Exit { XDissolve, XSlide, XPush, XCut, XFall, XRise, XScatter };
enum Trans { TDrift, TPan, TPush, TCut, TWhip };
enum Comp { CStack, CWall, CInline, CCrescendo, CVertical, CWhisper, CStream, CCount };
const char* kCompNames[CCount] = {"stack", "wall", "inline", "crescendo", "vertical", "whisper", "stream"};

struct Item {
    int word = -1;
    std::wstring text;
    Face face = Face::Heavy;
    float fs = 100, x = 0, y = 0, rot = 0;   // block space: centre of the 100 px line box, size, rotation
    int role = RSupport, slot = 0;            // slot: 0 paper, 1 accent a, 2 accent b, 3 paper tinted with a, 4 paper tinted with b
    bool outline = false;
    float z = 1;                              // depth: > 1 is nearer the camera (moves more)
    double t = 0, tEnd = 0, appear = 0;       // sung, next word, starts entering
    bool early = false;                       // on screen unlit before it is sung
    int enter = ERise;
    float order = 0, alpha = 1;
    Glyphs g;                                 // kept here so drawing never looks anything up
    std::vector<Glyphs> lg;                   // per letter
    int fx = 0;                               // word that acts out its meaning (WordFx), 0 = none
    // carried: the same word was the previous line's hero; it travels from there instead of re-entering
    bool carried = false; float cx0 = 0, cy0 = 0, ck0 = 1, cr0 = 0; double c0 = 0, c1 = 0; Glyphs cg;
    bool soonDone = false;                    // HeroSoon was sent (or the chance passed)
    bool grad = false;                        // big hero in a loud line: its letters run from one accent to the other
};
struct LineC {
    std::vector<Item> items;
    float bx0 = 0, by0 = 0, bx1 = 0, by1 = 0;   // block bounds (block space)
    float wx = 0, wy = 0, wr = 0;               // world placement
    double start = 0, sungEnd = 0, next = 0, enterAt = 0;
    double retireAt = 1e18; int exit = XDissolve; float exitDur = 0.3f, exitSpread = 0.06f;
    int comp = CStack, kind = 0, index = -1, sec = 0, num = 1;   // num: how often this section has come (chorus 2 = second chorus)
    bool isBreak = false, isTitle = false, chorus = false, drop = false;
    std::wstring marquee;                       // giant title crossing the back layer during breaks
    std::wstring trans; float transFs = 0;      // translation line under the block (setting), and its font size
};
struct Echo { Glyphs g; Mat world; double t0; int slot; };
struct Ring { Glyphs g; Mat world; double t0; int slot; };
struct Cam { float x = 0, y = 0, zoom = 1, rot = 0; };
struct Move { double t0 = -1e9, dur = 0.001; Cam a, b; int ease = 0; };
enum SecK { KVerse, KPre, KChorus, KBridge };

struct State {
    NowPlaying np;
    uint32_t track = 0;
    uint32_t lookTrack = 0;       // track seen by UpdateLookOnly (lyrics off); never touches track, so Frame still requests lyrics later
    Lyrics ly;
    bool hasLyrics = false;
    int idx = -99;
    int gapGone = -1;
    // plain lyrics without times: lines step on with the singing (a new vocal phrase brings the next line)
    int estIdx = -1, estOnsets = 0; uint32_t estTrack = 0;
    double estShift = 0, estLast = -100, estPrevPos = 0, estPrevNow = 0;                               // the line let go early in a long pause (not shown again)
    std::vector<LineC> lines;
    std::vector<Echo> echoes;
    std::vector<Ring> rings;
    uint32_t artId = 0;
    ComPtr<ID2D1Bitmap1> art, artBlur;
    Pal artPal; bool hasArtPal = false;
    Pal pal;
    float sceneX = 0, sceneY = 0;
    Move move[2];                 // current camera move and the one before
    double pushAt = -1e9; float pushRate = 0;
    struct Kick { double t; float s; } kicks[8]{};
    int kickI = 0, kickCount = 0, dropCount = 0;
    double dropAt = -1e9, hitAt = -1e9; float hitStr = 0;
    int panDir = 0, side = 0;
    float mood = 0.5f;
    double lastFrame = 0, prevNow = 0;
    std::wstring status;
    // perf
    double cpuSum = 0, cpuMax = 0, gpuSum = 0, gpuMax = 0; int cpuN = 0, gpuN = 0; double perfAt = 0;
    // events for listeners (sound): queued until the moment the visual they describe starts
    struct Pend { double at; lyricev::Event e; }; std::vector<Pend> pend;
    float sw = 1, sh = 1; bool est = false; float energy = 0.5f; double dropEvAt = -1e9;
    // song identity
    kstyle::Text txt; bool hasTxt = false; Director dir;   // the lyrics' themes, and the last section / drop moment
    kstyle::Art artP; fontmatch::CoverType cover; std::string fontsWhy; kstyle::Style baseSt; bool lastFontMatch = true; kstyle::Audio audio; kstyle::Decision dec; bool decided = false, lyricsSeen = false; int lastForced = -1; float lastVariety = -1;
    int lastComp = -1, lastComp2 = -1, maxChorus = 1, lastEn = -1, lastEn2 = -1, lastTr = -1, lastTr2 = -1;
    int lastExit = -1, lastExit2 = -1, lastHeroEn = -1;   // recent exits and hero entrances, so the same one does not keep coming back
    uint32_t idHash = 0;                            // artist + title, for a stable colour when the cover has none
    Lyrics demoDeliver; double demoDeliverAt = 0;   // test aid: staged lyric delivery in demo runs
    double lastPos = -1e9, lastPosAt = 0;           // song position last frame, to notice seeks
    double lyricUntil = 0;                          // when a sung line last had something left to sing (the lyric-free visuals wait 2 s after it)
    int leadBar = -1, leadTarget = 0;               // the bar the accent rotation last looked at, and the accent that leads since
} S;

LyricSettings g_set;
float g_pw = 1;
float g_artPw = 1;   // the paper white the current cover was decoded at
float g_avoid[4] = {0, 0, 0, 0};   // SetAvoid
float W = 1920, H = 1080;        // scene size (the lyrics area)
std::vector<std::wstring> g_words;
std::vector<double> g_wt, g_wEnd;

// the song's style sheet (kinetic_style): chosen per song, or a direction picked by hand
kstyle::Style g_style;
const kstyle::Style& St() { return g_style; }

float g_swap = 0;   // a and b trade places for a moment on a drop (0..1, set once per frame)
float g_pr = 0;     // this frame's beat pulse times the beat setting, 0..1: the colour lean and the flash (set once per frame)
float g_lead = 0;   // which accent leads, 0 = a, 1 = b: flips on bar boundaries (eased over ~0.15 s), never mid-bar
// The beat grid frozen for this frame (from MusicState): every beat effect is a pure function of time on it, so motion
// blur samples agree, any frame rate gives the same motion and nothing drifts.
struct Grid { bool on = false, bars = false; double prev = 0, period = 0.5; int idx = 0; } g_grid;   // prev = the beat that just passed; idx = number of the beat after it
float g_hard = 0.5f, g_amp = 1;   // how hard the song hits (energy, mood, tempo) and the beat amplitude that follows from it and the style
float g_build = 0, g_calm = 0;    // a build-up / a breakdown, eased, already times the beat setting
float g_spread = 0;               // tracking of the whole block: tight in a build, wide in a breakdown, released on a drop
float g_idle = 0;                 // how much the lyric-free visuals show (0..1)
bool Restrained() { return St().pal == kstyle::PalMono || St().pal == kstyle::PalRed; }   // deliberately few colours: no extra colour play
C3 Slot(int s) {
    float sw = g_swap + g_lead - 2 * g_swap * g_lead;   // the drop's swap and the bar rotation, as an exclusive or
    C3 a = sw > 0 ? Mix(S.pal.a, S.pal.b, sw) : S.pal.a, b = sw > 0 ? Mix(S.pal.b, S.pal.a, sw) : S.pal.b;
    switch (s) { case 1: return a; case 2: return b; case 3: return Mix(S.pal.paper, a, 0.35f); case 4: return Mix(S.pal.paper, b, 0.35f); default: return S.pal.paper; }
}
D2D1_COLOR_F Col(C3 c, float k, float a = 1) { return {c.r * k, c.g * k, c.b * k, a}; }

// ---------------------------------------------------------------- typesetting
// Rows of words sit on a shared baseline and are spaced ink to ink; rows stack on their ink with tight leading.
struct TI { int id = 0; Face f = Face::Heavy; float fs = 100, x = 0, y = 0, rot = 0; int role = RSupport, slot = 0; bool outline = false; };
struct Row { std::vector<TI> it; float x0 = 0, x1 = 0, y0 = 0, y1 = 0; float Hh() const { return y1 - y0; } float Ww() const { return x1 - x0; } };

float GapEm(Face f) {
    if (g_text.IsMatch(f)) return g_text.MatchGap(f);
    switch (f) {
    case Face::Light: case Face::GeoLight: return 0.55f;
    case Face::Mono: case Face::MonoLight: case Face::MonoBold: case Face::Type: return 0.62f;
    case Face::Serif: case Face::SerifItal: return 0.26f;
    case Face::Wide: case Face::Script: case Face::CJK: case Face::CJKLight: return 0.3f;
    case Face::Thin: case Face::SansThin: case Face::TallLight: return 0.26f;
    case Face::SerifBlack: case Face::Slab: case Face::GeoBlack: case Face::SansBlack: return 0.22f;
    default: return 0.18f;
    }
}
float CapRatio(Face f) {
    static float c[(int)Face::Count] = {};
    static uint32_t gen = 0;
    if (gen != g_text.Generation()) { gen = g_text.Generation(); for (int i = (int)Face::MHero; i < (int)Face::Count; i++) c[i] = 0; }
    if (!c[(int)f]) { const Glyphs& g = G(L"H", f); c[(int)f] = std::max(0.2f, (g.ink.bottom - g.ink.top) / 100); }
    return c[(int)f];
}
void Lay(Row& r) {
    float cur = 0, pfs = 0; Face pf = Face::Heavy; r.y0 = 1e9f; r.y1 = -1e9f;
    for (size_t i = 0; i < r.it.size(); i++) {
        TI& t = r.it[i]; const Glyphs& g = G(g_words[t.id], t.f); float k = t.fs / 100;
        if (i) cur += (t.fs < pfs ? GapEm(t.f) * t.fs : GapEm(pf) * pfs);
        t.x = cur - g.ink.left * k; t.y = -g.base * k;
        cur += (g.ink.right - g.ink.left) * k; pfs = t.fs; pf = t.f;
        r.y0 = std::min(r.y0, t.y + g.ink.top * k); r.y1 = std::max(r.y1, t.y + g.ink.bottom * k);
    }
    r.x0 = 0; r.x1 = cur;
    if (r.it.empty()) { r.y0 = r.y1 = 0; }
}
Row MkRow(const std::vector<int>& ids, Face f, float fs, int slot = 0) { Row r; for (int id : ids) { TI t; t.id = id; t.f = f; t.fs = fs; t.slot = slot; r.it.push_back(t); } Lay(r); return r; }
void ScaleRow(Row& r, float s) { for (auto& t : r.it) t.fs *= s; Lay(r); }
// greedy rows no wider than maxW
std::vector<Row> Rows(const std::vector<int>& ids, Face f, float fs, float maxW, int slot = 0) {
    std::vector<Row> rows; std::vector<int> cur;
    for (int id : ids) {
        auto tryIds = cur; tryIds.push_back(id);
        if (!cur.empty() && MkRow(tryIds, f, fs).Ww() > maxW) { rows.push_back(MkRow(cur, f, fs, slot)); cur = {id}; }
        else cur = tryIds;
    }
    if (!cur.empty()) rows.push_back(MkRow(cur, f, fs, slot));
    return rows;
}
// split into n rows of about equal length
std::vector<std::vector<int>> Balance(const std::vector<int>& ids, int n) {
    std::vector<std::vector<int>> out; if (ids.empty()) return out;
    n = std::max(1, std::min(n, (int)ids.size()));
    float tot = 0; for (int i : ids) tot += g_words[i].size() + 1.0f;
    float per = tot / n, acc = 0; std::vector<int> cur;
    for (size_t k = 0; k < ids.size(); k++) {
        float l = g_words[ids[k]].size() + 1.0f;
        int left = (int)(ids.size() - k);
        if (!cur.empty() && (int)out.size() < n - 1 && (acc + l * 0.5f > per * (out.size() + 1) || left < n - (int)out.size())) { out.push_back(cur); cur.clear(); }
        cur.push_back(ids[k]); acc += l;
    }
    if (!cur.empty()) out.push_back(cur);
    return out;
}
std::vector<TI> Stack(std::vector<Row>& rows, int align, float leadBig, float leadSmall) {
    float maxH = 0; for (auto& r : rows) maxH = std::max(maxH, r.Hh());
    std::vector<TI> out; float y = 0;
    for (size_t i = 0; i < rows.size(); i++) {
        Row& r = rows[i]; if (r.it.empty()) continue;
        float dy;
        if (out.empty()) dy = -r.y0;
        else { Row& p = rows[i - 1]; bool big = p.Hh() > maxH * 0.45f && r.Hh() > maxH * 0.45f; dy = y + (big ? leadBig : leadSmall) * std::min(p.Hh(), r.Hh()) - r.y0; }
        float dx = align == 0 ? -r.x0 : align == 2 ? -r.x1 : -(r.x0 + r.x1) / 2;
        for (auto t : r.it) { t.x += dx; t.y += dy; out.push_back(t); }
        y = r.y1 + dy;
    }
    return out;
}
void Bounds(const TI& t, float& x0, float& y0, float& x1, float& y1) {
    const Glyphs& g = G(g_words[t.id], t.f); float k = t.fs / 100, a = t.rot * kPi / 180, c = std::cos(a), s = std::sin(a);
    float px[4] = {g.ink.left, g.ink.right, g.ink.right, g.ink.left}, py[4] = {g.ink.top, g.ink.top, g.ink.bottom, g.ink.bottom};
    for (int i = 0; i < 4; i++) { float X = px[i] * k, Y = py[i] * k, rx = X * c - Y * s + t.x, ry = X * s + Y * c + t.y; x0 = std::min(x0, rx); x1 = std::max(x1, rx); y0 = std::min(y0, ry); y1 = std::max(y1, ry); }
}
void BlockBounds(const std::vector<TI>& v, float& x0, float& y0, float& x1, float& y1) { x0 = y0 = 1e9f; x1 = y1 = -1e9f; for (auto& t : v) Bounds(t, x0, y0, x1, y1); }

// which word carries the line: long, held (sung longest), late in the line; never a small word if avoidable
int PickHero(const std::vector<int>& ids) {
    int best = ids.empty() ? 0 : ids[0]; float bs = -1e9f;
    for (size_t k = 0; k < ids.size(); k++) {
        int i = ids[k]; float held = (float)std::min(1.6, std::max(0.0, g_wEnd[i] - g_wt[i]));
        float s = g_words[i].size() + held * 3.2f + (k + 1 == ids.size() ? 1.2f : 0) - (lyrics::IsSmallWord(g_words[i]) ? 40.f : 0);
        if (s > bs) { bs = s; best = i; }
    }
    return best;
}

struct TypeSys { Face hero, chorus, support, thin, soft; };
TypeSys g_ts{Face::Heavy, Face::Black, Face::Light, Face::Thin, Face::Serif};
void ApplyType() { g_ts = {St().hero, St().chorus, St().support, St().thin, St().soft}; }

struct CompIn { SecK k; float cap; float maxW, maxH; int align; bool fast; float chaos; };

// kicker (small) / HERO (huge) / tail (small)
std::vector<TI> CompStack(const CompIn& c) {
    std::vector<int> all; for (int i = 0; i < (int)g_words.size(); i++) all.push_back(i);
    int h = PickHero(all);
    Face hf = c.k == KChorus ? g_ts.chorus : c.k == KBridge ? g_ts.soft : g_ts.hero;
    const Glyphs& hg = G(g_words[h], hf);
    float hfs = std::min(c.cap / CapRatio(hf), 100 * c.maxW / std::max(1.0f, hg.ink.right - hg.ink.left));
    float heroW = (hg.ink.right - hg.ink.left) * hfs / 100;
    // the supporting words: tracked caps, an italic, or the thin cut of the hero face for weight contrast
    int v = St().supportMode == 1 || c.k == KBridge ? 1 : (c.k == KChorus || c.k == KPre) && g_words.size() <= 6 ? 2 : St().supportMode;
    Face sf = v == 1 ? g_ts.soft : v == 2 ? g_ts.thin : g_ts.support;
    float scap = v == 0 ? std::clamp(c.cap * 0.16f, H * 0.022f, H * 0.036f) : v == 1 ? std::clamp(c.cap * 0.36f, H * 0.04f, H * 0.075f) : c.cap * 0.42f;
    float sfs = scap / CapRatio(sf), sw = std::max(heroW, W * 0.26f);
    std::vector<int> kick, tail; for (int i = 0; i < (int)g_words.size(); i++) if (i != h) (i < h ? kick : tail).push_back(i);
    std::vector<Row> rows;
    for (auto& r : Rows(kick, sf, sfs, sw)) rows.push_back(r);
    Row hr = MkRow({h}, hf, hfs, 1); hr.it[0].role = RHero; rows.push_back(hr);
    for (auto& r : Rows(tail, sf, sfs, sw)) rows.push_back(r);
    return Stack(rows, c.align, 0.12f, v == 0 ? 0.62f : 0.3f);
}

// every row justified to one width, heavy and hairline cuts alternating: the poster look for choruses
std::vector<TI> CompWall(const CompIn& c) {
    std::vector<int> all; for (int i = 0; i < (int)g_words.size(); i++) all.push_back(i);
    int h = PickHero(all);
    float tot = 0; for (auto& w : g_words) tot += w.size() + 1.0f;
    int n = g_words.size() <= 1 ? 1 : std::clamp((int)std::round(tot / 9.0f), 2, 4);
    auto parts = Balance(all, n);
    float bw = std::min(c.maxW, W * (0.42f + 0.1f * c.chaos) * std::max(1.0f, c.cap / (H * 0.29f)));
    std::vector<Row> rows; std::vector<bool> heroRow; int thinFirst = (int)(RR() * 2);
    for (size_t r = 0; r < parts.size(); r++) {
        bool hasHero = std::find(parts[r].begin(), parts[r].end(), h) != parts[r].end();
        bool allSmall = true; for (int i : parts[r]) allSmall &= lyrics::IsSmallWord(g_words[i]);
        Row row;
        for (int i : parts[r]) {
            TI t; t.id = i; t.fs = 100;
            if (hasHero) { t.f = i == h ? g_ts.chorus : g_ts.thin; t.slot = i == h ? 1 : 0; t.role = i == h ? RHero : RSupport; }
            else { t.f = allSmall || ((r + thinFirst) % 2 == 0) ? g_ts.thin : g_ts.hero; t.slot = 0; }
            row.it.push_back(t);
        }
        Lay(row);
        ScaleRow(row, bw / std::max(1.0f, row.Ww()));
        rows.push_back(row); heroRow.push_back(hasHero);
    }
    // the hero row sets the scale: nothing else may be taller than three quarters of it, and the hero itself
    // stays near the size asked for (short rows would otherwise turn into giants)
    auto capOf = [](const Row& r) { float c = 0; for (auto& t : r.it) c = std::max(c, CapRatio(t.f) * t.fs); return c; };
    float heroCap = c.cap;
    for (size_t r = 0; r < rows.size(); r++) if (heroRow[r]) { float cn = capOf(rows[r]); if (cn > c.cap * 1.25f) ScaleRow(rows[r], c.cap * 1.25f / cn); heroCap = capOf(rows[r]); }
    for (size_t r = 0; r < rows.size(); r++) if (!heroRow[r]) { float cn = capOf(rows[r]); if (cn > heroCap * 0.75f) ScaleRow(rows[r], heroCap * 0.75f / cn); }
    return Stack(rows, 1, 0.13f, 0.13f);
}

// one line of type: the hero big, the rest in the italic on the same baseline
std::vector<TI> CompInline(const CompIn& c) {
    std::vector<int> all; for (int i = 0; i < (int)g_words.size(); i++) all.push_back(i);
    int h = PickHero(all);
    Face hf = c.k == KChorus ? g_ts.chorus : g_ts.hero;
    float hfs = c.cap / CapRatio(hf), sfs = c.cap * 0.62f / CapRatio(g_ts.soft);
    auto mk = [&](const std::vector<int>& ids) { Row r; for (int i : ids) { TI t; t.id = i; t.f = i == h ? hf : g_ts.soft; t.fs = i == h ? hfs : sfs; t.slot = i == h ? 1 : 0; t.role = i == h ? RHero : RSupport; r.it.push_back(t); } Lay(r); return r; };
    Row one = mk(all);
    std::vector<Row> rows;
    if (one.Ww() <= c.maxW || g_words.size() < 3) rows.push_back(one);
    else {
        // break after the hero (or before it when it ends the line)
        int cut = h < (int)g_words.size() - 1 ? h + 1 : h;
        rows.push_back(mk(std::vector<int>(all.begin(), all.begin() + cut)));
        rows.push_back(mk(std::vector<int>(all.begin() + cut, all.end())));
    }
    return Stack(rows, c.align, 0.2f, 0.25f);
}

// each word bigger and heavier than the one before, bottoms aligned: a build
std::vector<TI> CompCrescendo(const CompIn& c) {
    int n = (int)g_words.size();
    float g = n > 1 ? std::min(1.55f, std::pow(4.0f, 1.0f / (n - 1))) : 1;
    std::vector<Row> rows; Row r;
    for (int i = 0; i < n; i++) {
        TI t; t.id = i; t.f = i < n / 2 ? g_ts.thin : g_ts.hero; t.fs = c.cap / CapRatio(t.f) / std::pow(g, (float)(n - 1 - i));
        t.slot = i == n - 1 ? 1 : 0; t.role = i == n - 1 ? RHero : RSupport;
        r.it.push_back(t);
        if (n > 5 && i == n / 2 - 1) { Lay(r); rows.push_back(r); r = Row{}; }
    }
    Lay(r); rows.push_back(r);
    return Stack(rows, c.align, 0.12f, 0.2f);
}

// the hero turned on its side, the rest stacked against it
std::vector<TI> CompVertical(const CompIn& c) {
    std::vector<int> all; for (int i = 0; i < (int)g_words.size(); i++) all.push_back(i);
    int h = PickHero(all);
    Face hf = g_ts.chorus; const Glyphs& hg = G(g_words[h], hf);
    float iw = std::max(1.0f, hg.ink.right - hg.ink.left), ih = std::max(1.0f, hg.ink.bottom - hg.ink.top);
    float sc = std::clamp(g_set.scale, 0.55f, 1.45f);
    float hfs = std::min(100 * H * 0.7f * sc / iw, 100 * W * 0.2f * sc / ih), k = hfs / 100;
    TI ht; ht.id = h; ht.f = hf; ht.fs = hfs; ht.rot = -90; ht.slot = 1; ht.role = RHero;
    // after a -90 degree turn the ink spans x [top, bottom] and y [-right, -left]
    ht.x = 0; ht.y = 0;
    float vx1 = hg.ink.bottom * k, vy0 = -hg.ink.right * k, vy1 = -hg.ink.left * k, vh = vy1 - vy0;
    std::vector<int> rest; for (int i : all) if (i != h) rest.push_back(i);
    std::vector<TI> out{ht};
    if (!rest.empty()) {
        auto parts = Balance(rest, std::clamp((int)rest.size() / 2, 1, 3));
        std::vector<Row> rows; for (auto& p : parts) rows.push_back(MkRow(p, g_ts.thin, 100));
        auto st = Stack(rows, 0, 0.14f, 0.14f);
        float x0, y0, x1, y1; BlockBounds(st, x0, y0, x1, y1);
        float s = std::min(vh * 0.8f / std::max(1.0f, y1 - y0), W * 0.46f / std::max(1.0f, x1 - x0));
        float ox = vx1 + vh * 0.06f, oy = (vy0 + vy1) / 2 - (y0 + y1) / 2 * s;
        for (auto t : st) { t.fs *= s; t.x = t.x * s + ox - x0 * s; t.y = t.y * s + oy; out.push_back(t); }
    }
    return out;
}

// soft italic lines, centred
std::vector<TI> CompWhisper(const CompIn& c) {
    std::vector<int> all; for (int i = 0; i < (int)g_words.size(); i++) all.push_back(i);
    int h = PickHero(all);
    float fs = c.cap / CapRatio(g_ts.soft);
    auto rows = Rows(all, g_ts.soft, fs, std::min(c.maxW, W * 0.6f));
    for (auto& r : rows) for (auto& t : r.it) if (t.id == h) { t.slot = 2; t.role = RHero; }
    return Stack(rows, 1, 0.32f, 0.32f);
}

// fast lines: plain and readable, one size
std::vector<TI> CompStream(const CompIn& c) {
    std::vector<int> all; for (int i = 0; i < (int)g_words.size(); i++) all.push_back(i);
    int h = PickHero(all);
    float fs = c.cap / CapRatio(g_ts.hero);
    auto rows = Rows(all, g_ts.hero, fs, c.maxW);
    for (int iter = 0; iter < 12 && rows.size() > 3 && fs > 8.0f; iter++) { fs *= 0.85f; rows = Rows(all, g_ts.hero, fs, c.maxW); }
    for (auto& r : rows) for (auto& t : r.it) if (t.id == h) { t.slot = 1; t.role = RHero; }
    return Stack(rows, c.align, 0.16f, 0.16f);
}

// ---------------------------------------------------------------- camera
float EaseK(int e, float k) { return e == 1 ? EaseOutExpo(k) : e == 2 ? 1.0f : e == 3 ? EaseInOutSine(k) : EaseInOut(k); }
Cam CamBase(double t) {
    const Move& m = t >= S.move[0].t0 ? S.move[0] : S.move[1];
    float k = EaseK(m.ease, (float)((t - m.t0) / m.dur));
    Cam c{Lerp(m.a.x, m.b.x, k), Lerp(m.a.y, m.b.y, k), Lerp(m.a.zoom, m.b.zoom, k), Lerp(m.a.rot, m.b.rot, k)};
    if (t > S.pushAt) c.zoom *= 1 + std::min(0.07f, S.pushRate * (float)(t - S.pushAt));
    return c;
}
float Punch(double t) {
    float p = 0;
    for (auto& k : S.kicks) { float u = (float)(t - k.t); if (u < 0 || u > 1) continue; p += k.s * (u < 0.025f ? u / 0.025f : std::exp(-(u - 0.025f) * 7.5f)); }
    return p;
}
bool g_freeze = false; double g_freezeT = 0;   // while drawing, the beat is read at the frame time for every motion blur sample: the hit's jump must not smear a word into two
float SHit(int i) { return g_grid.bars ? ((i & 3) == 0 ? 1.0f : 0.45f) : 0.7f; }   // the bar's first beat hits clearly harder
// The predicted beat pulse at time t: a wind-up (negative) over the last 15 % of the beat, the hit exactly on the beat
// (instant), then a fast decay. calm = false ignores the breakdown (the lyric-free visuals want the beat there too).
float GridBeat(double t, bool calm = true) {
    if (!g_grid.on) return 0;
    if (g_freeze) t = g_freezeT;
    double ph = (t - g_grid.prev) / g_grid.period, n = std::floor(ph); float f = (float)(ph - n); int i = g_grid.idx + (int)n;
    float tau = std::clamp((float)g_grid.period * 0.22f, 0.06f, 0.12f);
    float hit = SHit(i - 1) * std::exp(-f * (float)g_grid.period / tau);
    float wind = Smooth(0.85f, 1.0f, f);
    float rk = g_set.react * 1.35f;
    return (hit - 0.4f * SHit(i) * wind * (1 + 0.6f * g_build)) * g_amp * rk * (calm ? 1 - 0.9f * g_calm : 1.0f);
}
// beat pulse for words and accents: the grid's when there is one (plus the hero slams' own kicks), else the kicks as they come
float BeatAt(double t) {
    float rk = g_set.react * 1.35f;
    if (g_freeze) t = g_freezeT;
    return g_grid.on ? GridBeat(t) + Punch(t) * 0.5f * rk : Clamp01(Punch(t) * rk);
}
// world -> screen at time t for depth z (z > 1 nearer). sx/sy: shake etc.
Mat View(double t, float z) {
    Cam c = CamBase(t);
    float camOn = g_set.camera > 0.001f ? 1.0f : 0.0f;   // camera == 0 locks every zoom/drift/shake cleanly
    float amt = g_set.camera * 2 * St().camAmt;
    float tt = (float)t;
    float dx = (std::sin(tt * 0.13f) * W * 0.007f + std::sin(tt * 0.071f) * W * 0.004f) * amt;
    float dy = (std::cos(tt * 0.11f) * H * 0.006f) * amt;
    float rot = c.rot + 0.35f * std::sin(tt * 0.067f) * amt;
    float punchK = St().cam == kstyle::CamPunch ? 1.7f : St().cam == kstyle::CamLocked ? 0.4f : 1.0f;
    float rkc = g_set.react * 1.35f, bk = std::min(1.3f, 0.5f + 0.5f * St().camAmt) * camOn;
    dx *= 1 + 1.2f * g_calm;   // a breakdown drifts slowly and wide
    float zoom = c.zoom * (1 + 0.006f * std::sin(tt * 0.19f) * amt) * (1 + (0.016f * Punch(t) * rkc * punchK + 0.011f * GridBeat(t) * punchK) * camOn);
    zoom *= 1 + 0.05f * std::pow(g_build, 1.6f) * bk;   // a build creeps in
    if (St().cam == kstyle::CamHandheld) {
        dx += (std::sin(tt * 1.13f) * 0.6f + std::sin(tt * 2.31f + 1.7f) * 0.3f + std::sin(tt * 3.7f + 0.4f) * 0.1f) * W * 0.0035f * amt;
        dy += (std::cos(tt * 0.97f + 0.3f) * 0.6f + std::sin(tt * 2.03f + 2.1f) * 0.4f) * H * 0.0035f * amt;
        rot += std::sin(tt * 0.83f + 1.1f) * 0.35f * amt;
    }
    float du = (float)(t - S.dropAt), shake = du >= 0 && du < 1.5f ? std::exp(-du * 3.2f) * g_set.react * amt : 0;
    float shx = shake * std::sin(tt * 53) * W * 0.006f, shy = shake * std::cos(tt * 47) * H * 0.006f;
    if (du >= 0 && du < 1.2f) zoom *= 1 + 0.075f * std::exp(-du * 5.5f) * rkc * bk;   // the drop's push, released as it settles
    float bsh = g_build * g_build * std::min(amt, 1.0f);   // a fine shake that rises with the build
    shx += bsh * std::sin(tt * 61) * W * 0.0022f; shy += bsh * std::cos(tt * 57) * H * 0.0022f;
    zoom *= z;
    return Mat::Translation(-c.x, -c.y) * Mat::Rotation(rot) * Mat::Scale(zoom, zoom) *
           Mat::Translation(S.sceneX + W / 2 + dx + shx, S.sceneY + H / 2 + dy + shy);
}
void StartMove(double t0, float dur, Cam to, int ease, double now) {
    Cam from = CamBase(now);
    S.move[1] = S.move[0];
    S.move[1].b = from; S.move[1].a = from; S.move[1].t0 = -1e9;   // before the new move: hold where we are
    S.move[0] = {t0, std::max(0.001f, dur), from, to, ease};
    S.pushAt = 1e18;
}

// ---------------------------------------------------------------- motion
struct LP { float dx = 0, dy = 0, s = 1, sx = 1, sy = 1, rot = 0, op = 1; };
void Add(LP& a, const LP& b) { a.dx += b.dx; a.dy += b.dy; a.s *= b.s; a.sx *= b.sx; a.sy *= b.sy; a.rot += b.rot; a.op *= b.op; }

LP EnterP(const Item& it, int li, float lx, double t) {
    LP p; float u0 = (float)(t - it.appear);
    switch (it.enter) {
    case ERise: { float u = u0 - li * 0.024f; float s = Spring(u, 15 * St().spring, 0.66f); p.dy = (1 - s) * 46; p.sy = 1 + (1 - s) * 0.2f; p.op = Smooth(0, 0.13f, u); } break;
    case EDrop: { float u = u0 - li * 0.032f; float s = Spring(u, 12.5f * St().spring, 0.5f); p.dy = -(1 - s) * 95; p.rot = -(1 - s) * 9; p.op = Smooth(0, 0.07f, u); } break;
    case ETrack: { float e = EaseOutExpo(u0 / 1.5f); p.dx = lx * 0.34f * (1 - e); p.op = Smooth(0, 0.8f, u0); } break;
    case ESlam: { float s = Spring(u0, 19 * St().spring, 0.42f); p.s = 1 + (1 - s) * 0.45f; p.op = Smooth(0, 0.05f, u0); } break;
    case EGlitch: {
        float u = u0 - li * 0.012f;
        if (u < 0) p.op = 0;
        else if (u < 0.3f) { int st = (int)(u / 0.045f); float h = Hash1((uint32_t)(it.word * 131 + li * 17 + st * 7919)); p.dx = (h - 0.5f) * 80 * (1 - u / 0.3f); p.dy = (Hash1((uint32_t)(h * 1e6f)) - 0.5f) * 24; p.op = h > 0.25f ? 1.0f : 0.2f; }
    } break;
    case ESpin: case EZoom: {
        // both pivot on the word's centre (the local origin is its left baseline), so it turns / grows in place
        float cx = (it.g.ink.left + it.g.ink.right) / 2, cy = (it.g.ink.top + it.g.ink.bottom) / 2, a = 0;
        if (it.enter == ESpin) { float s = Spring(u0, 14 * St().spring, 0.55f); p.s = 0.6f + 0.4f * s; a = -25 * (1 - s); p.op = Smooth(0, 0.1f, u0); }
        else { float e = EaseOutExpo(u0 / 0.5f); p.s = 1 + 1.2f * (1 - e); p.op = Smooth(0, 0.16f, u0); }
        p.rot = a; float r = a * kPi / 180, c = std::cos(r), sn = std::sin(r);
        p.dx = cx - p.s * (cx * c - cy * sn); p.dy = cy - p.s * (cx * sn + cy * c);   // Scale*Rotation about the origin, then moved back so the centre stays put
    } break;
    case EFlip: { float u = u0 - std::max(0, li) * 0.018f; float s = Spring(u, 13 * St().spring, 0.5f); p.sy = std::max(0.02f, s); p.dy = (1 - s) * 18; p.op = Smooth(0, 0.08f, u); } break;   // letters flip up like a departure board
    case EAssemble: {   // every letter flies in from its own scattered spot and snaps into the word
        uint32_t h = (uint32_t)(it.word * 977 + std::max(0, li) * 131 + 7);
        float a = Hash1(h) * 6.2832f, d = 60 + 120 * Hash1(h * 3 + 1);
        float s = Spring(u0 - Hash1(h * 5 + 2) * 0.12f, 12 * St().spring, 0.62f);
        p.dx = std::cos(a) * d * (1 - s); p.dy = std::sin(a) * d * (1 - s); p.rot = (Hash1(h * 7 + 3) - 0.5f) * 90 * (1 - s); p.op = Smooth(0, 0.15f, u0);
    } break;
    case EType: { float u = u0 - std::max(0, li) * 0.035f; p.op = u > 0 ? 1.0f : 0.0f; p.s = u > 0 ? 1 + 0.25f * std::max(0.0f, 1 - u / 0.08f) : 1; } break;   // typed out, one letter at a time
    case ESplit: { float s = Spring(u0, 14 * St().spring, 0.55f); p.dx = ((std::max(0, li) & 1) ? 1.0f : -1.0f) * 140 * (1 - s); p.dy = ((std::max(0, li) & 1) ? -1.0f : 1.0f) * 30 * (1 - s); p.op = Smooth(0, 0.12f, u0); } break;   // odd and even letters slide in from opposite sides
    case EWave: { float u = u0 - std::max(0, li) * 0.045f; float s = Spring(u, 16 * St().spring, 0.5f); p.dy = (1 - s) * 62; p.op = Smooth(0, 0.1f, u); } break;   // letters rise one after another
    default: { p.op = Smooth(0, 0.6f, u0); p.s = 1 + 0.06f * (1 - EaseOutExpo(u0 / 1.2f)); } break;
    }
    return p;
}
// Words that act out what they mean (ported from the original's WORD_FX), played when the word is sung.
// Kept small: they accent the type, they never fight the layout.
enum WordFx { FNone, FFall, FRise, FSpin, FShake, FBoom, FSmall, FBig, FFade, FStretch, FPulse };
int WordFxOf(const std::wstring& w0) {
    std::wstring w; for (wchar_t c : w0) if (iswalpha(c)) w += (wchar_t)towlower(c);
    static const std::pair<WordFx, std::vector<const wchar_t*>> table[] = {
        {FFall, {L"fall", L"falls", L"falling", L"fell", L"drop", L"drops", L"down", L"sink", L"sinking", L"crash", L"crashing", L"gravity"}},
        {FRise, {L"rise", L"rising", L"rose", L"up", L"high", L"higher", L"fly", L"flying", L"float", L"floating", L"sky", L"heaven", L"lift", L"soar"}},
        {FSpin, {L"spin", L"spinning", L"turn", L"turning", L"around", L"twist", L"roll", L"rolling", L"circle", L"world"}},
        {FShake, {L"shake", L"shaking", L"tremble", L"shiver", L"rage", L"angry", L"fire", L"burn", L"burning", L"crazy", L"static"}},
        {FBoom, {L"explode", L"boom", L"bang", L"burst", L"blast", L"breaks", L"break"}},
        {FSmall, {L"whisper", L"quiet", L"small", L"little", L"soft", L"softly", L"tiny", L"silent", L"silence"}},
        {FBig, {L"loud", L"louder", L"big", L"bigger", L"huge", L"scream", L"shout", L"giant", L"everything", L"forever", L"electric"}},
        {FFade, {L"fade", L"fading", L"gone", L"disappear", L"vanish", L"away", L"lost", L"goodbye", L"ghost", L"empty"}},
        {FStretch, {L"stretch", L"long", L"longer", L"slow", L"slowly", L"wait", L"waiting", L"last"}},
        {FPulse, {L"heart", L"heartbeat", L"love", L"beat", L"beating", L"pulse", L"alive"}},
    };
    for (auto& [fx, words] : table) for (auto* x : words) if (w == x) return fx;
    return FNone;
}
LP WordP(const Item& it, double t) {
    LP p; float u = (float)(t - it.t); if (u < 0 || it.role == RLabel) return p;
    if (St().sweep == kstyle::SwPop && u < 0.6f) p.s = 1 + 0.12f * (1 - Spring(u, 16 * St().spring, 0.4f));   // the pop of a word switching on
    float hold = (float)std::max(0.0, it.tEnd - it.t), r = g_set.react * 1.35f;
    switch (it.fx) {
    case FFall: { float s = Spring(u, 11, 0.45f); p.dy = -(1 - s) * 45 * r; p.rot = -(1 - s) * 6 * r; } break;
    case FRise: { float s = Spring(u, 9, 0.6f); p.dy = (1 - s) * 40 * r; } break;
    case FSpin: { float e = EaseOutExpo(u / 0.8f); p.rot = -360 * (1 - e) * (r > 0.3f ? 1.0f : 0.0f); p.s = Lerp(0.7f, 1, e); } break;
    case FShake: { float k = u < 0.9f ? 1 - u / 0.9f : 0; p.dx = std::sin(u * 95) * 5 * k * r; p.dy = std::cos(u * 77) * 2 * k * r; } break;
    case FBoom: { float s = Spring(u, 15, 0.38f); p.s = 1 + (1 - s) * 0.5f * r; } break;
    case FSmall: { p.s = Lerp(1, 0.86f, Smooth(0, 0.6f, u)); } break;
    case FBig: { float s = Spring(u, 12, 0.35f); p.s = 1 + (1 - s) * 0.3f * r; } break;
    case FFade: { p.op = Lerp(1, 0.45f, Smooth(0, std::max(0.9f, hold), u)); } break;
    case FStretch: { p.sx = 1 + 0.18f * (1 - EaseOutExpo(u / std::max(0.7f, hold * 0.9f))) * r; } break;
    case FPulse: { float k = u < 1.0f ? 1 - u : 0; p.s = 1 + 0.07f * std::fabs(std::sin(u * 7.5f)) * k * r; } break;
    case FNone: default:
        // a held note swells gently for as long as it is sung
        if (hold > 0.75f) p.s = 1 + std::min(0.05f, hold * 0.02f) * r * Smooth(0, hold, u);
        break;
    }
    return p;
}

// Exits are short and front-loaded: a leaving word drops most of its opacity in the first third, so nothing
// lingers as a soft coloured shape over the desktop.
LP ExitP(const LineC& L, const Item& it, int li, double t) {
    LP p; if (t < L.retireAt) return p;
    float u = (float)(t - L.retireAt) - it.order * L.exitSpread - std::max(0, li) * 0.008f, e = Clamp01(u / L.exitDur);
    switch (L.exit) {
    case XDissolve: p.op = (1 - e) * (1 - e) * (1 - e); p.dy = -22 * e; break;
    case XFall: p.dy = 700 * e * e; p.rot = (Hash1((uint32_t)(it.word * 7 + li)) - 0.5f) * 70 * e * e; p.op = (1 - e) * (1 - e); break;
    case XSlide: p.op = 1 - Smooth(0.0f, 0.48f, (float)(t - L.retireAt) / L.exitDur); break;   // smooth fade across the pan
    case XPush: p.op = 1 - Smooth(0.0f, 0.7f, e); break;
    case XCut: p.op = t >= L.retireAt ? 0.0f : 1.0f; break;
    case XRise: p.dy = -70 * e - 60 * e * e; p.s = 1 - 0.08f * e; p.op = (1 - e) * (1 - e); break;   // floats up and away like breath
    case XScatter: {   // the words come apart: each drifts off on its own heading, turning
        float a = Hash1((uint32_t)(it.word * 13 + li * 7 + 3)) * 6.2832f, d = 240 * e * e;
        p.dx = std::cos(a) * d; p.dy = std::sin(a) * d * 0.7f; p.rot = (Hash1((uint32_t)(it.word * 5 + li)) - 0.5f) * 80 * e; p.op = (1 - e) * (1 - e) * (1 - e); break;
    }
    }
    return p;
}
bool LetterMode(const LineC& L, const Item& it, double t) {
    if (it.lg.size() < 2) return false;
    bool en = (it.enter == ERise || it.enter == EDrop || it.enter == ETrack || it.enter == EGlitch || it.enter == EWave || it.enter >= EFlip) && t - it.appear < (it.enter == ETrack || it.enter == EType ? 1.6 : it.enter == EWave || it.enter == EAssemble ? 1.5 : 0.9);
    bool ex = t >= L.retireAt && (L.exit == XDissolve || L.exit == XFall);
    if (it.carried && t < it.c1) return false;
    bool typing = St().sweep == kstyle::SwType && t >= it.t && t < it.t + 1.2 && !it.carried;
    // a gradient hero is drawn letter by letter once its entrance, pop and fx are over (so the per-letter pivots agree with the whole word's)
    bool grad = it.grad && !it.carried && it.fx == 0 && t - it.t > 0.7 && t - it.appear > 0.9;
    return en || ex || typing || grad;
}
Mat LineM(const LineC& L, double t) {
    Mat m = Mat::Identity();
    if (L.exit == XPush && t > L.retireAt) { float e = Clamp01((float)(t - L.retireAt) / L.exitDur), s = 1 + 0.55f * e * e; m = Mat::Scale(s, s); }
    return m * Mat::Rotation(L.wr) * Mat::Translation(L.wx, L.wy);
}
// how much a word swells with the beat (1 = not at all): heroes most, ad-libs least; titles and breaks pulse harder;
// a build makes every hit bigger
float BeatScale(const LineC& L, const Item& it, double t) {
    float amp = it.role == RHero ? 0.075f : it.role == RAdlib ? 0.025f : 0.045f;
    if (L.isBreak || L.isTitle) amp *= 1.8f;
    return 1 + amp * (1 + 0.8f * g_build) * BeatAt(t);
}
// glyph (whole word if li < 0) -> screen
Mat GlyphM(const LineC& L, const Item& it, int li, double t, float& op, float layerScale = 1, float zOverride = -1) {
    float z = zOverride > 0 ? zOverride : it.z;
    float lx = li >= 0 ? it.g.letters[li].x : 0;
    LP p = EnterP(it, li, lx, t); Add(p, ExitP(L, it, li, t)); LP wp = WordP(it, t); Add(p, wp);
    bool live = L.retireAt > 1e17 && it.role != RLabel;
    float bs = live && t >= it.t ? BeatScale(L, it, t) : 1;
    p.s *= bs;
    float k = it.fs / 100;
    float sdx = 0, sdy = 0;
    if (live && g_spread != 0) {
        float cxw = (it.g.ink.left + it.g.ink.right) / 2 * k, cyw = (it.g.ink.top + it.g.ink.bottom) / 2 * k;
        sdx = (it.x + cxw - (L.bx0 + L.bx1) / 2) * g_spread; sdy = (it.y + cyw - (L.by0 + L.by1) / 2) * g_spread * 0.5f;
    }
    if (li >= 0) lx = lx * (1 + g_spread * 0.35f * (live ? 1.0f : 0.0f)) + lx * (wp.s * wp.sx * bs - 1);
    if (it.carried && t < it.c1) {
        LP q = ExitP(L, it, li, t); Add(q, WordP(it, t)); op = q.op;
        if (L.retireAt > 1e17 && it.role != RLabel) q.s *= BeatScale(L, it, t);
        float e = EaseInOut((float)((t - it.c0) / (it.c1 - it.c0)));
        D2D1_POINT_2F np = LineM(L, t).TransformPoint({it.x, it.y});
        float kk = Lerp(it.ck0, k, e), rr = Lerp(it.cr0, it.rot + L.wr, e);
        return Mat::Scale(q.s * q.sx, q.s * q.sy) * Mat::Rotation(q.rot) * Mat::Translation(q.dx, q.dy) * Mat::Scale(kk, kk) * Mat::Rotation(rr) *
               Mat::Translation(Lerp(it.cx0, np.x, e), Lerp(it.cy0, np.y, e)) * View(t, z) * Mat::Scale(layerScale, layerScale);
    }
    op = p.op;
    return Mat::Scale(p.s * p.sx, p.s * p.sy) * Mat::Rotation(p.rot) * Mat::Translation(lx + p.dx, p.dy) *
           Mat::Scale(k, k) * Mat::Rotation(it.rot) * Mat::Translation(it.x, it.y) * Mat::Translation(sdx, sdy) * LineM(L, t) * View(t, z) *
           Mat::Scale(layerScale, layerScale);
}

// ---------------------------------------------------------------- drawing
ID2D1DeviceContext5* Ctx() { return g_text.Ctx(); }
void Geo(const Glyphs& g, const Mat& m, ID2D1Brush* br, bool outline, float strokeEm) {
    if (!g.geo) return;
    auto* ctx = Ctx(); ctx->SetTransform(m);
    if (outline) { float sc = std::sqrt(std::fabs(m._11 * m._22 - m._12 * m._21)); ctx->DrawGeometry(g.geo.Get(), br, std::max(strokeEm * 100, 1.1f / std::max(sc, 1e-3f))); }
    else ctx->FillGeometry(g.geo.Get(), br);
}
ID2D1Brush* Solid(D2D1_COLOR_F c) { return g_text.Brush(c.r, c.g, c.b, c.a); }

struct Light { float lit = 0, flash = 0; D2D1_COLOR_F on, unlit, edge, ga, gb; bool unlitOutline = false; };   // ga, gb: the two ends of a letter gradient
Light LightOf(const LineC& L, const Item& it, double t) {
    Light l; float flick = 0;
    float sweep = (float)std::clamp((it.tEnd - it.t) * 0.85, 0.12, 0.9);
    if (it.role == RLabel) { l.lit = 1; l.on = Col(S.pal.paper, 0.85f * g_pw, 1); return l; }
    switch (St().sweep) {
    case kstyle::SwPop: l.lit = t < it.t ? 0.0f : 1.0f; break;                                   // switches on whole, with a scale pop
    case kstyle::SwFlicker: {                                                                     // a tube catching: on/off, then steady
        float u = (float)(t - it.t);
        l.lit = u < 0 ? 0.0f : u > 0.24f ? 1.0f : (Hash1((uint32_t)(it.word * 977 + (int)(u / 0.04f) * 131)) > 0.42f ? 1.0f : 0.0f);
    } break;
    case kstyle::SwType: l.lit = t < it.t ? 0 : Clamp01((float)(t - it.t) / (sweep * 1.1f)); break;   // letter by letter
    case kstyle::SwBleed: l.lit = t < it.t ? 0 : EaseInOut((float)(t - it.t) / (sweep * 1.6f)); break; // ink soaking in
    default: l.lit = t < it.t ? 0 : EaseInOut((float)(t - it.t) / sweep); break;
    }
    if (it.carried) l.lit = 1;
    if (L.isBreak || L.isTitle) l.lit = std::max(l.lit, Clamp01((float)(t - it.appear) / 0.4f));
    l.flash = t >= it.t && !L.isBreak ? std::exp(-(float)(t - it.t) * 5.5f) : 0;
    float lvl = it.role == RHero ? 1.35f : it.role == RAdlib ? 0.9f : 1.0f;
    if (t > L.sungEnd + 0.8) lvl *= Lerp(1, 0.78f, Clamp01((float)(t - L.sungEnd - 0.8) / 1.5f));
    lvl *= 1 - 0.22f * g_calm;   // a breakdown is dimmer
    float boost = g_set.hdrBoost * St().hot;
    // Scale both the steady lit glow and the initial onset flash with hdrBoost so the slider is always felt
    float steady = std::max(0.55f, 1.0f + (it.role == RHero ? 0.28f : 0.12f) * (boost - 1.0f));
    float hot = steady + l.flash * (it.role == RHero ? 0.9f : 0.3f) * boost;
    bool live = L.retireAt > 1e17 && l.lit > 0;
    // a build flickers words toward the hot colour (the leading accent, white-hot), more of them the closer the drop
    if (g_build > 0.12f && live && Hash1((uint32_t)(it.word * 977 + (int)(t * 16) * 131 + 5)) < 0.7f * g_build * g_build + 0.04f) { flick = 0.8f; hot *= 1 + 0.35f * g_build; }
    // a hit leans the live words toward the other accent for a moment; the flash whitens them
    auto tint = [&](C3 c) {
        if (g_pr > 0 && live && !Restrained()) c = Mix(c, Slot(it.slot == 2 ? 1 : 2), 0.55f * std::min(1.0f, g_pr));
        if (flick > 0) c = Mix(c, Mix(Slot(1), C3{1, 1, 1}, 0.45f), flick);
        return Mix(c, C3{1, 1, 1}, l.flash * (it.role == RHero ? 0.3f : 0.1f));
    };
    C3 base = tint(Slot(it.slot));
    l.on = Col(base, lvl * hot * g_pw, 1);
    if (it.grad) { l.ga = Col(tint(Slot(it.slot == 2 ? 2 : 1)), lvl * hot * g_pw, 1); l.gb = Col(tint(Slot(it.slot == 2 ? 1 : 2)), lvl * hot * g_pw, 1); }
    l.edge = Col(Mix(C3{1, 1, 1}, S.pal.b, 0.2f), (1.0f + 0.6f * boost) * g_pw, 1);
    l.unlitOutline = it.outline || (St().outlineUnlit && it.role == RHero);
    l.unlit = l.unlitOutline ? Col(S.pal.paper, 0.85f * g_pw, 0.42f) : Col(S.pal.paper, 0.6f * g_pw, 0.2f);
    return l;
}

ComPtr<ID2D1LinearGradientBrush> SweepBrush(const Light& l, const Item& it) {
    // lit | hot edge | nothing: the edge rides across the word in its own space
    D2D1_COLOR_F clear = l.on; clear.a = 0;
    D2D1_COLOR_F edge = St().sweep == kstyle::SwGlow ? l.edge : l.on;   // only the glow sweep runs a hot edge
    D2D1_GRADIENT_STOP st[5] = {{0, l.on}, {0.38f, l.on}, {0.5f, edge}, {0.62f, clear}, {1, clear}};
    ComPtr<ID2D1GradientStopCollection1> coll;
    ComPtr<ID2D1LinearGradientBrush> br;
    if (FAILED(Ctx()->CreateGradientStopCollection(st, 5, D2D1_COLOR_SPACE_SCRGB, D2D1_COLOR_SPACE_SCRGB, D2D1_BUFFER_PRECISION_32BPC_FLOAT,
                                                   D2D1_EXTEND_MODE_CLAMP, D2D1_COLOR_INTERPOLATION_MODE_STRAIGHT, &coll))) return br;
    float span = St().sweep == kstyle::SwWipe ? 14.0f : St().sweep == kstyle::SwBleed ? 230.0f : 70.0f;
    float iw = it.g.ink.right - it.g.ink.left, xe = it.g.ink.left - 12 + (iw + 24) * l.lit;
    Ctx()->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties({xe - span / 2, 0}, {xe + span / 2, 0}), coll.Get(), &br);
    return br;
}

void DrawGlyphs(const LineC& L, const Item& it, double t, bool letters, float opMul, const Light& l, ID2D1LinearGradientBrush* sweep) {
    int n = letters ? (int)it.lg.size() : 1;
    const float stroke = it.role == RHero ? 0.02f : 0.03f;
    for (int i = 0; i < n; i++) {
        int li = letters ? i : -1; float op;
        Mat m = GlyphM(L, it, li, t, op);
        op *= opMul * it.alpha;
        if (op <= 0.003f) continue;
        const Glyphs& g = letters ? it.lg[i] : it.g;
        if (!letters && it.carried && t < it.c1 && it.cg.geo) {
            // the face may change between the two lines: cross-fade the outlines on the way
            float e = EaseInOut((float)((t - it.c0) / (it.c1 - it.c0)));
            D2D1_COLOR_F c = l.on; c.a *= op * (1 - e); Geo(it.cg, m, Solid(c), false, 0);
            c = l.on; c.a *= op * e; Geo(g, m, Solid(c), it.outline, stroke);
            continue;
        }
        if (letters && St().sweep == kstyle::SwType && l.lit < 1 && t >= it.t) {
            // typewriter: letters appear lit one after another; the rest wait unlit (or not at all)
            bool on = i < l.lit * n;
            if (on) { D2D1_COLOR_F c = l.on; c.a *= op; Geo(g, m, Solid(c), it.outline, stroke); }
            else if (it.early) { D2D1_COLOR_F u = l.unlit; u.a *= op; Geo(g, m, Solid(u), l.unlitOutline, 0.016f); }
            continue;
        }
        if ((it.early || (it.role == RHero && t >= it.t)) && l.lit < 1) { D2D1_COLOR_F u = l.unlit; u.a *= op; Geo(g, m, Solid(u), l.unlitOutline, 0.016f); }
        if (l.lit >= 1 || (l.lit > 0 && !sweep)) {
            D2D1_COLOR_F c = l.on;
            if (letters && it.grad && n > 1) { float u = (float)i / (n - 1); c = {Lerp(l.ga.r, l.gb.r, u), Lerp(l.ga.g, l.gb.g, u), Lerp(l.ga.b, l.gb.b, u), 1}; }   // one solid colour per letter, no gradient brush
            c.a *= op; Geo(g, m, Solid(c), it.outline, stroke);
        }
        else if (l.lit > 0) {
            float lx = letters ? it.g.letters[i].x : 0;
            LP p = EnterP(it, li, lx, t);
            sweep->SetTransform(Mat::Translation(-(lx + p.dx), -p.dy));
            sweep->SetOpacity(op);
            Geo(g, m, sweep, it.outline, stroke);
        }
    }
}

void DrawItem(const LineC& L, const Item& it, double t, float opMul = 1) {
    if (t < it.appear - 0.05 || it.alpha <= 0) return;
    Light l = LightOf(L, it, t);
    if (!it.early && l.lit <= 0 && it.role != RLabel && !(L.isBreak || L.isTitle)) {
        // revealed words switch on when sung; nothing to draw before that
        if (t < it.t) return;
    }
    bool letters = LetterMode(L, it, t);
    ComPtr<ID2D1LinearGradientBrush> sweep;
    if (l.lit > 0 && l.lit < 1) sweep = SweepBrush(l, it);
    // motion blur: how far does the word travel during the exposure?
    int mid = letters ? (int)it.lg.size() / 2 : -1;
    float o1, o2;
    Mat a = GlyphM(L, it, mid, t, o1), b = GlyphM(L, it, mid, t - kShutter, o2);
    float hw = (it.g.ink.right - it.g.ink.left) * (letters ? 0.1f : 0.5f);
    auto d = [&](float px, float py) { auto pa = a.TransformPoint({px, py}), pb = b.TransformPoint({px, py}); return std::hypot(pa.x - pb.x, pa.y - pb.y); };
    float disp = std::max({d(0, 0), d(hw, 0), d(-hw, 0)});
    static const bool noBlur = GetEnvironmentVariableW(L"OVERCAST_NOBLUR", nullptr, 0) > 0;
    // per-letter moves are short, so they need fewer samples; this also bounds the draw count of long words
    int cap = letters ? std::clamp(48 / std::max(1, (int)it.lg.size()), 3, 8) : 12;
    disp *= St().blur;
    int n = disp > 2.5f && !noBlur ? std::clamp((int)(disp / 4.5f) + 1, 2, cap) : 1;
    if (t >= L.retireAt && L.exit != XPush && L.exit != XSlide) n = 1;
    if (n == 1) { DrawGlyphs(L, it, t, letters, opMul, l, sweep.Get()); return; }
    // very fast moves (whip pans) get a shorter exposure, so the samples stay close enough to blend into a streak
    float shutter = kShutter * std::min(1.0f, n * 7.0f / disp);
    // a long smear spreads the same light over more area: it dims, so a fast word never reads as a solid shape
    opMul *= std::clamp(1 - (disp - 30) / 260, 0.3f, 1.0f);
    Ctx()->SetPrimitiveBlend(D2D1_PRIMITIVE_BLEND_ADD);
    for (int j = 0; j < n; j++) DrawGlyphs(L, it, t - shutter * j / (n - 1), letters, opMul / n, l, sweep.Get());
    Ctx()->SetPrimitiveBlend(D2D1_PRIMITIVE_BLEND_SOURCE_OVER);
}

void DrawLabelRule(const LineC& L, const Item& it, double t) {
    // a hairline that grows out of a section label
    float op; Mat m = GlyphM(L, it, -1, t, op);
    float e = EaseOutExpo((float)(t - it.appear) / 0.9f);
    if (op * e < 0.01f) return;
    Ctx()->SetTransform(m);
    float x0 = it.g.ink.right + 40, len = 900 * e, th = 3.0f;
    Ctx()->FillRectangle({x0, -th / 2 + (it.g.ink.top + it.g.ink.bottom) / 2, x0 + len, th / 2 + (it.g.ink.top + it.g.ink.bottom) / 2}, Solid(Col(S.pal.paper, 0.8f * g_pw, 0.5f * op * it.alpha)));
}

void DrawCountdown(const LineC& L, double t) {
    // three dots light up over the last beats before the voice comes back
    double left = L.next - t;
    if (L.next <= 0 || left > 2.4 || left < -0.2) return;
    float k = 1 - (float)(left / 2.4);
    Mat v = View(t, 1);
    Ctx()->SetTransform(Mat::Translation(L.wx, L.wy + L.by1 + H * 0.07f) * v);
    for (int i = 0; i < 3; i++) {
        float on = Clamp01(k * 3 - i), r = H * 0.006f * (1 + 0.4f * on);
        D2D1_COLOR_F c = on > 0 ? Col(Mix(S.pal.a, C3{1, 1, 1}, 0.3f * on), (0.6f + 1.4f * on) * g_pw, 0.35f + 0.65f * on) : Col(S.pal.paper, 0.6f * g_pw, 0.3f);
        Ctx()->FillEllipse(D2D1::Ellipse({(i - 1) * H * 0.03f, 0}, r, r), Solid(c));
    }
}

// the translation / romanisation line: small, centred under the block, fades in with the line and out when it leaves
void DrawTrans(const LineC& L, double t) {
    float a = Smooth(0, 0.5f, (float)(t - L.start));
    if (t > L.retireAt) a *= 1 - Clamp01((float)((t - L.retireAt) / std::max(0.05f, std::min(L.exitDur, 0.4f))));
    if (a < 0.01f) return;
    const Glyphs& g = G(L.trans, Face::Light);
    if (!g.geo) return;
    float k = std::min(L.transFs / 100, W * 0.8f / std::max(1.0f, g.w));
    float x = (L.bx0 + L.bx1) / 2 - (g.ink.left + g.ink.right) / 2 * k, y = L.by1 + H * 0.045f + g.h * k * 0.5f;
    Geo(g, Mat::Scale(k, k) * Mat::Translation(x, y) * LineM(L, t) * View(t, 1.0f), Solid(Col(S.pal.paper, 0.8f * g_pw, 0.75f * a)), false, 0);
}

void DrawLine(const LineC& L, double t) {
    for (auto& it : L.items) {
        DrawItem(L, it, t);
        if (it.role == RLabel) DrawLabelRule(L, it, t);
    }
    if (!L.trans.empty()) DrawTrans(L, t);
    if (L.isBreak) DrawCountdown(L, t);
}

// back layer (half resolution, defocused by the post pass): echoes of past heroes, depth copies, the break marquee
// ---- velocity layer for the post pass's motion blur: each fast letter (or word) filled with its own velocity (layer px per
// exposure, centred on 0.5), plus a stroke around it so the blur can smear a little past the edge. Half resolution.
constexpr float kVmax = 96;
void DrawVelItem(const LineC& L, const Item& it, double t) {
    if (t < it.appear - 0.05 || it.alpha <= 0) return;
    if (!it.early && t < it.t && it.role != RLabel && !(L.isBreak || L.isTitle)) return;
    bool letters = LetterMode(L, it, t);
    int n = letters ? (int)it.lg.size() : 1;
    for (int i = 0; i < n; i++) {
        int li = letters ? i : -1; float o1, o2;
        Mat a = GlyphM(L, it, li, t, o1, 0.5f), b = GlyphM(L, it, li, t - kShutter, o2, 0.5f);
        if (o1 * it.alpha <= 0.02f) continue;
        const Glyphs& g = letters ? it.lg[i] : it.g;
        if (!g.geo) continue;
        D2D1_POINT_2F c{(g.ink.left + g.ink.right) / 2, (g.ink.top + g.ink.bottom) / 2};
        auto pa = a.TransformPoint(c), pb = b.TransformPoint(c);
        float vx = (pa.x - pb.x) * 2, vy = (pa.y - pb.y) * 2, sp = std::hypot(vx, vy);
        if (sp < 3) continue;
        if (sp > kVmax) { vx *= kVmax / sp; vy *= kVmax / sp; sp = kVmax; }
        ID2D1Brush* br = Solid({0.5f + vx / (2 * kVmax), 0.5f + vy / (2 * kVmax), 0, 1});
        Geo(g, a, br, false, 0);
        float sc = std::sqrt(std::fabs(a._11 * a._22 - a._12 * a._21));
        Geo(g, a, br, true, std::min(sp * 0.25f, 8.0f) * 2 / (std::max(sc, 1e-3f) * 100));
    }
}

// ---- letters to dust: the weather turns a few sampled letter pixels into fine particles (see Weather / lyricfx.hlsl)
std::vector<Shatter> g_shatter;
bool g_bloomLive = false;
// Only real moments: the exit of a chorus or drop line (it dissolves or falls), and the drop itself. A window sweeps
// across the rect in the direction of the wind (the shader picks the side), so a line comes apart from one edge.
void EmitShatter(double now, float dt) {
    g_shatter.clear();
    float amt = g_set.shatter;
    if (amt < 0.01f || dt <= 0) return;
    const bool every = amt > 1.5f;   // test aid (OVERCAST_LY_SHATTER=2): every dissolving line, not only the strong ones
    amt = std::min(amt, 1.0f);
    for (auto& L : S.lines) {
        if (!(every || L.chorus || L.drop) || L.isBreak || (L.exit != XDissolve && L.exit != XFall)) continue;
        double u = now - L.retireAt;
        if (u < 0 || u > L.exitDur || g_shatter.size() >= 6) continue;
        Mat m = LineM(L, now) * View(now, 1.0f);
        float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f;
        for (int k = 0; k < 4; k++) {
            auto p = m.TransformPoint({k & 1 ? L.bx1 : L.bx0, k & 2 ? L.by1 : L.by0});
            x0 = std::min(x0, p.x); x1 = std::max(x1, p.x); y0 = std::min(y0, p.y); y1 = std::max(y1, p.y);
        }
        float pad = (x1 - x0) * 0.05f + 6;
        float e = (float)(u / L.exitDur);
        g_shatter.push_back({x0 - pad, y0 - pad, x1 + pad, y1 + pad, 110 * amt * dt / L.exitDur, std::max(0.0f, e - 0.3f), std::min(1.0f, e + 0.05f), 0});
    }
    double du = now - S.dropAt;
    if (du >= 0 && du < 0.35 && g_shatter.size() < 8) {
        float e = (float)(du / 0.35);
        g_shatter.push_back({S.sceneX, S.sceneY, S.sceneX + W, S.sceneY + H, 70 * amt * dt / 0.35f, std::max(0.0f, e - 0.35f), std::min(1.0f, e + 0.05f), 0});
    }
}

void DrawBack(double t) {
    const float hs = 0.5f;
    for (auto& e : S.echoes) {
        float u = (float)(t - e.t0), k = Clamp01(u / 1.6f);
        if (k >= 1) continue;
        float z = Lerp(0.95f, 0.72f, EaseOutExpo(k)), s = Lerp(1, 0.9f, k);
        Mat m = Mat::Scale(s, s) * e.world * View(t, z) * Mat::Scale(hs, hs);
        Geo(e.g, m, Solid(Col(Slot(e.slot), 1.1f * g_pw, 0.22f * (1 - k) * (1 - k))), true, 0.025f);
    }
    for (auto& L : S.lines) {
        if (L.isBreak && !L.marquee.empty()) {
            const Glyphs& g = G(L.marquee, Face::Heavy);
            float u = (float)(t - L.start), fs = H * 0.6f / CapRatio(Face::Heavy), k = fs / 100;
            float op = Smooth(0, 1.5f, u) * (t > L.retireAt ? 1 - Clamp01((float)(t - L.retireAt) / 0.8f) : 1);
            float x = W * 0.55f - u * W * 0.045f + g.w * k * 0.25f;
            Mat m = Mat::Scale(k, k) * Mat::Translation(x, 0) * LineM(L, t) * View(t, 0.8f) * Mat::Scale(hs, hs);
            Geo(g, m, Solid(Col(S.pal.a, 0.9f * g_pw, 0.35f * op)), true, 0.006f);
        }
        if (!L.chorus || !St().echoes) continue;
        // chorus heroes get two ghost copies further back: the camera's pushes pull them apart into depth
        for (auto& it : L.items) {
            if (it.role != RHero || t < it.t) continue;
            Light l = LightOf(L, it, t);
            for (int d = 1; d <= 2; d++) {
                float op;
                Mat md = GlyphM(L, it, -1, t, op, hs, it.z * (1 - 0.09f * d));
                Geo(it.g, md, Solid(Col(Slot(d == 1 ? 2 : 1), 1.2f * g_pw, (d == 1 ? 0.22f : 0.12f) * op * Smooth(0.6f, 1, l.lit))), true, 0.02f);
            }
        }
    }
}

void DrawRings(double t) {
    for (auto& r : S.rings) {
        float u = (float)(t - r.t0); if (u < 0 || u > 0.6f) continue;
        float k = u / 0.6f, s = 1 + 0.22f * EaseOutExpo(k);
        // scale about the word's own centre
        Mat m = Mat::Scale(s, s) * r.world * View(t, 1);
        Geo(r.g, m, Solid(Col(Slot(r.slot), 1.6f * g_pw, 0.45f * (1 - k) * (1 - k))), true, 0.01f);
    }
}

// The drop's release: a shockwave ring (a second, weaker one behind it) and a streak of light through the middle,
// behind the type so nothing under them gets unreadable.
void DrawShock(double t) {
    float du = (float)(t - S.dropAt); if (du < 0 || du > 1.2f) return;
    float rk = g_set.react * 1.35f * (0.6f + 0.4f * g_hard); if (rk < 0.02f) return;
    auto* ctx = Ctx(); ctx->SetTransform(Mat::Translation(S.sceneX + W / 2, S.sceneY + H / 2));
    float diag = std::hypot(W, H) * 0.5f;
    for (int r = 0; r < 2; r++) {
        float k = (du - r * 0.1f) / 1.0f; if (k <= 0 || k >= 1) continue;
        float R = diag * 1.05f * EaseOutExpo(k), a = std::pow(1 - k, 1.6f) * (r ? 0.45f : 0.8f) * rk, th = Lerp(H * 0.03f, 2.0f, EaseOutExpo(k));
        ctx->DrawEllipse(D2D1::Ellipse({0, 0}, R, R), Solid(Col(Mix(Slot(r ? 2 : 1), C3{1, 1, 1}, 0.35f), 2.0f * g_pw, a)), th);
    }
    float sk = std::exp(-du * 7) * rk;
    if (sk > 0.02f) ctx->FillRectangle({-W / 2, -1.0f, W / 2, 1.0f}, Solid(Col(C3{1, 1, 1}, 1.6f * g_pw, sk * 0.6f)));
}

// Something to look at while nobody sings (intros, instrumental parts, songs without lyrics), all on the beat grid:
// rings that open on every bar's first beat, hairlines that flash, a row of dots (the beat in the bar) over a row of pips
// (the bar in the phrase), converging rings in a build and a burst on a drop. g_idle fades it out before a line is due.
void DrawIdle(double t) {
    float a = g_idle; if (a < 0.01f) return;
    auto* ctx = Ctx(); Mat base = Mat::Translation(S.sceneX + W / 2, S.sceneY + H / 2);
    float amp = a * (0.35f + 0.85f * g_hard), R0 = H * 0.46f;
    C3 ca = Slot(1), cb = Slot(2);
    auto ring = [&](float r, float th, C3 c, float al, float k) { if (al < 0.01f) return; ctx->SetTransform(base); ctx->DrawEllipse(D2D1::Ellipse({0, 0}, r, r), Solid(Col(c, k * g_pw, al)), th); };
    if (!g_grid.on) {
        // no beat grid: two slowly breathing rings, nudged by the kicks
        float br = 0.5f + 0.5f * std::sin((float)t * 0.9f), pk = std::min(1.0f, Punch(t));
        ring(R0 * (0.55f + 0.1f * br + 0.06f * pk), 2.0f, ca, 0.22f * amp * (1 + pk), 1.3f);
        ring(R0 * (0.8f + 0.08f * (1 - br)), 1.5f, cb, 0.12f * amp, 1.2f);
        return;
    }
    double ph = (t - g_grid.prev) / g_grid.period, n = std::floor(ph); float f = (float)(ph - n);
    int last = g_grid.idx + (int)n - 1, inBar = last & 3, bar = (last >> 2) & 7;
    float pos = (g_grid.bars ? inBar : 0) + f, step = g_grid.bars ? 4.0f : 1.0f, life = g_grid.bars ? 7.0f : 3.0f;
    float v = std::max(0.0f, GridBeat(t, false)) / std::max(0.4f, g_amp);
    for (int m = 0; m < 3; m++) {
        float age = pos + m * step, k = age / life; if (k >= 1) break;
        ring(R0 * (0.12f + 0.88f * EaseOutExpo(k)), Lerp(5.0f, 1.5f, k) * (0.6f + 0.4f * SHit(last)), m & 1 ? cb : ca, std::pow(1 - k, 1.5f) * 0.55f * amp, 1.4f);
    }
    // a build: rings close in on the middle once a beat, brighter and whiter as the drop nears
    if (g_build > 0.05f)
        for (int m = 0; m < 2; m++) {
            float u = f + m * 0.5f; u -= std::floor(u);
            ring(R0 * (1.05f - 0.95f * u * u), 1.5f + 2.0f * g_build, Mix(cb, C3{1, 1, 1}, g_build * 0.6f), g_build * amp * 0.55f * Smooth(0, 0.15f, u), 1.5f);
        }
    // a drop: a ring of short rays bursts outward
    float du = (float)(t - S.dropAt);
    if (du >= 0 && du < 0.9f) {
        float k = du / 0.9f;
        for (int j = 0; j < 16; j++) {
            float r0 = R0 * (0.15f + 1.1f * EaseOutExpo(k)), len = R0 * 0.28f * (1 - k);
            ctx->SetTransform(Mat::Rotation(j * 22.5f + 11) * base);
            ctx->FillRectangle({r0, -2.0f, r0 + len, 2.0f}, Solid(Col(j & 1 ? cb : ca, 1.8f * g_pw, std::pow(1 - k, 1.2f) * amp)));
        }
    }
    // hairlines above and below that open on the beat
    float ll = W * (0.12f + 0.22f * v);
    for (int sgn = -1; sgn <= 1; sgn += 2) { ctx->SetTransform(base); float y = sgn * H * 0.31f; ctx->FillRectangle({-ll, y - 1, ll, y + 1}, Solid(Col(ca, 1.6f * g_pw, (0.16f + 0.5f * v) * amp))); }
    // the beat in the bar (dots) and the bar in the phrase (pips)
    ctx->SetTransform(base);
    for (int i = 0; i < 4; i++) {
        float on = i == inBar ? 1.0f : i < inBar ? 0.5f : 0.0f, r = H * 0.0055f * (1 + (i == inBar ? 0.9f * v + 0.2f : 0.0f));
        ctx->FillEllipse(D2D1::Ellipse({(i - 1.5f) * H * 0.04f, H * 0.37f}, r, r), Solid(Col(i == 0 ? cb : ca, (0.8f + 0.9f * on) * g_pw, (0.14f + 0.5f * on + 0.3f * (i == inBar ? Clamp01(v) : 0.0f)) * a)));
    }
    for (int i = 0; i < 8; i++) {
        float r = H * 0.0025f;
        ctx->FillEllipse(D2D1::Ellipse({(i - 3.5f) * H * 0.026f, H * 0.40f}, r, r), Solid(Col(ca, 1.2f * g_pw, (i <= bar ? 0.45f : 0.12f) * a)));
    }
}

// ---------------------------------------------------------------- building a line
SecK KindOf(const Line* L) {
    if (!L || !g_set.choreo) return KVerse;
    switch (L->sec.type) { case SectionType::Chorus: return KChorus; case SectionType::Pre: return KPre; case SectionType::Bridge: return KBridge; default: return KVerse; }
}
const wchar_t* SecName(SectionType s) { return s == SectionType::Chorus ? L"chorus" : s == SectionType::Pre ? L"pre-chorus" : s == SectionType::Bridge ? L"bridge" : L"verse"; }

// ---------------------------------------------------------------- events for listeners (sound effects)
const char* EvName(lyricev::Kind k) {
    static const char* n[] = {"LineIn", "LineOut", "WordOn", "HeroOn", "Carry", "CameraMove", "Drop", "SectionIn", "BreakIn", "TitleIn", "WordFx", "Glitch", "Ring", "HeroSoon"};
    return (size_t)k < sizeof n / sizeof n[0] ? n[(int)k] : "?";
}
// Plain lyrics (no times at all, only guesses spread over the song): instead of hiding them, step through them with
// the voice. A vocal onset after the current line has had time to be sung brings the next line; in continuous rap,
// where there are no gaps to hear, a line moves on after it has had about twice its expected time. The guessed times
// (squeezed into the real song length) only keep the stepping within 20 s of where it should roughly be, and a seek
// jumps there.
int EstimatedLine(double pos, const MusicState& ms, double now) {
    const auto& L = S.ly.lines;
    if (L.empty()) return -1;
    double lastT = L.back().t, dur = S.np.duration;
    double scale = (dur > 20 && lastT > dur * 0.9) ? dur * 0.9 / lastT : 1.0;
    auto idxAt = [&](double p) { int k = -1; for (int i = 0; i < (int)L.size(); i++) if (L[i].t * scale <= p) k = i; else break; return k; };
    auto sung = [&](int i) { return i >= 0 && i < (int)L.size() && !L[i].inst && !L[i].text.empty(); };
    auto nextSung = [&](int i) { do i++; while (i < (int)L.size() && !sung(i)); return i < (int)L.size() ? i : -1; };
    if (S.estTrack != S.track) { S.estTrack = S.track; S.estIdx = -1; S.estLast = now; S.estOnsets = ms.vocalOnsets; S.estPrevPos = pos; S.estPrevNow = now; }
    const double expect = S.estPrevPos + (now - S.estPrevNow);
    if (std::fabs(pos - expect) > 2.5) {   // a seek: go to roughly the right place, next line on the next phrase
        int k = idxAt(pos);
        S.estIdx = sung(k) ? k : -1; S.estLast = now;
        LOG("lyrics (plain): seek to %.1f s, line %d", pos, S.estIdx);
    }
    S.estPrevPos = pos; S.estPrevNow = now;
    const bool onset = ms.vocalOnsets != S.estOnsets;
    S.estOnsets = ms.vocalOnsets;
    const int cur = S.estIdx;
    const double since = now - S.estLast;
    double need = 0;
    if (sung(cur)) need = std::clamp(lyrics::Tokenize(L[cur].text).size() * 0.3, 1.2, 6.0);
    bool adv = false;
    if (cur < 0) adv = onset && pos > 2.0;
    else if (onset && since > std::max(1.0, need * 0.6)) adv = true;
    else if (since > need * 1.8 + 1.5 && ms.vocal > 0.25f) adv = true;
    else if (idxAt(pos) > cur && since > need + 1.0) adv = true;   // no voice heard (or none to hear): follow the rough guess
    const int hi = idxAt(pos + 20), lo = idxAt(pos - 20);
    const int nx = nextSung(cur);
    if (adv && nx >= 0 && (hi < 0 || nx <= hi + 1)) { S.estIdx = nx; S.estLast = now; }
    if (lo >= 0 && S.estIdx < lo) { int k = lo; while (k < (int)L.size() && !sung(k)) k++; if (k < (int)L.size()) { S.estIdx = k; S.estLast = now; } }
    return S.estIdx;
}

// sung words, for the weather (Fogged Glass: a word sung onto the pane sheds a drop). A small ring, read by serial.
struct SungWord { float x, y, strength; uint32_t serial; };
SungWord g_sung[16]; uint32_t g_sungN = 0;
void SendEv(const lyricev::Event& e) {
    lyricev::Push(e);
    if (e.kind == lyricev::Kind::WordOn) { g_sungN++; g_sung[g_sungN % 16] = {e.x, e.y, e.strength, g_sungN}; }
    if (e.kind == lyricev::Kind::SectionIn) { S.dir.sectionSerial++; S.dir.section = e.section; S.dir.strength = e.strength; }
    else if (e.kind == lyricev::Kind::Drop) { S.dir.dropSerial++; S.dir.strength = e.strength; }
    if (demo::Active()) LOG("ev %-10s song %7.3f strength %.2f dur %.2f variant %d section %d at %.2f,%.2f%s", EvName(e.kind), demo::Position(), e.strength, e.duration, e.variant, e.section, e.x, e.y, e.estimated ? " est" : "");
}
// at = when the visual starts on the frame clock; later ones wait in the queue
// viewAt: where to place the event on screen in time (default: when it fires); a HeroSoon is placed where the word will light
void Emit(lyricev::Kind k, double at, float wx, float wy, float strength, float dur, int variant, int section, double viewAt = -1) {
    lyricev::Event e; e.kind = k; e.strength = Clamp01(strength); e.duration = dur; e.variant = variant; e.section = section; e.estimated = S.est;
    D2D1_POINT_2F p = View(viewAt > 0 ? viewAt : std::max(at, S.lastFrame), 1).TransformPoint({wx, wy});
    e.x = Clamp01(p.x / S.sw); e.y = Clamp01(p.y / S.sh);
    if (at <= S.lastFrame + 1e-6) SendEv(e); else S.pend.push_back({at, e});
}
D2D1_POINT_2F BlockCentre(const LineC& L, double t) { return LineM(L, t).TransformPoint({(L.bx0 + L.bx1) / 2, (L.by0 + L.by1) / 2}); }

void Retire(LineC& c, double at, int exit, float dur) {
    if (c.retireAt < 1e17) return;
    c.retireAt = at; c.exit = exit; c.exitDur = dur;
    if (S.np.playing && g_set.enabled) { auto p = BlockCentre(c, at); Emit(lyricev::Kind::LineOut, at, p.x, p.y, c.chorus ? 0.8f : 0.5f, exit == XCut ? 0 : dur, exit, c.kind ? 0 : (int)c.sec); }
    // heroes leave an echo that sinks back into the depth
    if (St().echoes && exit == XSlide && !c.isBreak)
        for (auto& it : c.items) if (it.role == RHero && at >= it.t && it.alpha > 0) {
            float k = it.fs / 100;
            S.echoes.push_back({it.g, Mat::Scale(k, k) * Mat::Rotation(it.rot) * Mat::Translation(it.x, it.y) * LineM(c, at), at, it.slot == 1 ? 2 : 1});
        }
}

Item MakeItem(const TI& t, int order, int count) {
    Item it; it.word = t.id; it.text = g_words[t.id]; it.face = t.f; it.fs = t.fs; it.x = t.x; it.y = t.y; it.rot = t.rot;
    it.role = t.role; it.slot = t.slot; it.outline = t.outline;
    it.t = g_wt[t.id]; it.tEnd = g_wEnd[t.id];
    it.order = count > 1 ? (float)order / (count - 1) : 0;
    it.g = G(it.text, it.face);
    for (auto& L : it.g.letters) it.lg.push_back(G(L.ch, it.face));
    it.z = it.role == RHero ? 1.0f : 1.035f;
    it.fx = WordFxOf(it.text);
    return it;
}

// Build, place and stage one line. kind: 0 sung line, 1 instrumental break, 2 title card
void Show(const Line* L, int index, double now, double t0, double dur, const Line* nextL, int kind) {
    const bool est = kind == 0 && S.ly.estimated;   // guessed line times: nothing may depend on exact timing
    SecK k = kind ? KVerse : KindOf(L);
    bool fast = kind == 0 && dur > 0 && dur < 1.7;
    bool secStart = !L || L->sec.index == 0;
    float chaos = std::min(1.0f, g_set.chaos * (0.5f + S.mood));
    // the section number joins the seed: the third chorus is staged differently from the first, not a replay
    g_seed = HashStr(LowerW(L ? L->text : S.np.title) + L"|" + std::to_wstring(kind) + L"|" + std::to_wstring(L ? L->sec.num : 0));
    bool dropLine = kind == 0 && k == KChorus && secStart && L->sec.num >= 3;
    int prevIdx = index - 1; const Line* prev = L && prevIdx >= 0 && prevIdx < (int)S.ly.lines.size() ? &S.ly.lines[prevIdx] : nullptr;
    if (kind == 0 && k == KChorus && secStart && prev && (prev->inst || prev->sec.type == SectionType::Bridge)) dropLine = true;

    // --- typeset
    float base = k == KChorus ? 0.29f : k == KPre ? 0.15f + 0.03f * std::min(3, L ? L->sec.index : 0) : k == KBridge ? 0.1f : 0.165f;
    if (dropLine) base = 0.34f;
    if (fast) base = 0.085f;
    int nWords = (int)g_words.size();
    if (nWords > 7 && k != KBridge) base *= std::max(0.62f, 1 - (nWords - 7) * 0.05f);
    float cap = H * base * St().size * g_set.scale;
    if (k == KChorus && L) {
        // choruses come back recognisably but bigger each time; the last one is the biggest moment
        int num = std::max(1, L->sec.num);
        cap *= St().chorusSize * (1 + 0.06f * (num - 1)) * (num == S.maxChorus && S.maxChorus > 1 ? 1.05f : 1.0f);
    }
    float zoomMax = 1.12f;
    CompIn ci{k, cap, W * 0.84f / zoomMax, H * 0.76f / zoomMax, 0, fast, chaos};
    int comp;
    if (g_set.layout > 0) comp = std::min(g_set.layout - 1, CCount - 1);
    else if (kind) comp = CStack;
    else if (fast || nWords > 11) comp = CStream;
    else if (L && L->adlibOnly) comp = CWhisper;
    else if (k == KBridge) comp = CWhisper;
    else {
        // the section offers shapes, the style weights them, and the same shape never comes twice in a row
        std::vector<std::pair<int, float>> opts;
        if (k == KPre) opts = {{CCrescendo, nWords <= 4 ? 1.4f : 0.0f}, {CStack, 1}, {CInline, nWords <= 4 ? 0.6f : 0.0f}};
        else if (k == KChorus) opts = {{CWall, dropLine ? 3.0f : 1.0f}, {CStack, 0.8f}, {CVertical, nWords >= 3 ? 0.4f + chaos : 0.0f}, {CInline, nWords <= 3 ? 1.0f : 0.2f}};
        else opts = {{CStack, 1}, {CInline, nWords <= 3 ? 1.2f : 0.3f}, {CWhisper, 0.15f}};
        float tot = 0;
        for (auto& o : opts) { o.second *= St().w[o.first]; if (o.first == S.lastComp && opts.size() > 1) o.second *= 0.15f; if (o.first == S.lastComp2) o.second *= 0.6f; tot += o.second; }
        float r = RR() * tot; comp = opts[0].first;
        for (auto& o : opts) { if (o.second <= 0) continue; comp = o.first; if ((r -= o.second) <= 0) break; }
    }
    // alignment: verses alternate sides so the eye travels, choruses sit centred
    int align = (k == KChorus || k == KBridge || kind) ? 1 : (S.side++ % 2 ? 2 : 0);
    if (St().align == kstyle::AlCentre) align = 1;
    else if (St().align == kstyle::AlLeft && !kind) align = 0;
    else if (St().align == kstyle::AlRight && !kind) align = 2;
    if (comp == CVertical) align = 0;
    ci.align = align;
    std::vector<TI> tis;
    switch (comp) {
    case CWall: tis = CompWall(ci); break;
    case CInline: tis = CompInline(ci); break;
    case CCrescendo: tis = CompCrescendo(ci); break;
    case CVertical: tis = CompVertical(ci); break;
    case CWhisper: tis = CompWhisper(ci); break;
    case CStream: tis = CompStream(ci); break;
    default: tis = CompStack(ci); break;
    }
    if (kind) for (auto& t : tis) if (t.id == 0) { t.slot = 1; t.role = RHero; }
    // fit the block into the safe area and centre it on its own origin
    float x0, y0, x1, y1; BlockBounds(tis, x0, y0, x1, y1);
    float s = std::min({1.0f, ci.maxW / std::max(1.0f, x1 - x0), ci.maxH / std::max(1.0f, y1 - y0)});
    float cx = (x0 + x1) / 2, cy = (y0 + y1) / 2;
    for (auto& t : tis) { t.x = (t.x - cx) * s; t.y = (t.y - cy) * s; t.fs *= s; }
    BlockBounds(tis, x0, y0, x1, y1);

    if (kind == 0) { S.lastComp2 = S.lastComp; S.lastComp = comp; }
    LineC c; c.comp = comp; c.kind = kind; c.index = index; c.chorus = k == KChorus; c.drop = dropLine; c.sec = k; c.num = L ? std::max(1, L->sec.num) : 1;
    c.isBreak = kind == 1; c.isTitle = kind == 2;
    c.start = t0; c.next = nextL ? t0 + (nextL->t - (L ? L->t : 0)) : 0;
    c.bx0 = x0; c.by0 = y0; c.bx1 = x1; c.by1 = y1;
    if (kind == 0 && L && g_set.translation && !L->trans.empty() && !L->adlibOnly) { c.trans = L->trans; c.transFs = H * 0.036f / CapRatio(Face::Light); }
    // reading order for staggers
    std::vector<int> ord(tis.size()); for (size_t i = 0; i < ord.size(); i++) ord[i] = (int)i;
    std::sort(ord.begin(), ord.end(), [&](int a, int b) { return tis[a].id < tis[b].id; });
    for (size_t i = 0; i < ord.size(); i++) c.items.push_back(MakeItem(tis[ord[i]], (int)i, (int)ord.size()));
    c.sungEnd = 0; for (auto& it : c.items) c.sungEnd = std::max(c.sungEnd, it.t);
    // more colour than one hero in a field of white: a second emphasised word (the longest one that is not a small word)
    // takes the other hue, and the remaining supporting words are paper tinted toward a or b in choruses and on every
    // other line, so a block of text is never uniformly white
    // How much colour the line gets follows the music: a loud part colours whole lines (both accents and the tinted paper, a
    // white word kept for contrast, the hero's letters running from one accent to the other), a quiet one stays mostly
    // white with the one accent. Hashes, not RR(): the rest of the line's randomness stays as it was.
    float loud = Clamp01(S.energy * 0.55f + S.mood * 0.45f + (k == KChorus ? 0.2f : k == KPre ? 0.08f : k == KBridge ? -0.12f : 0.0f) + 0.15f * g_build);
    const bool quiet = loud < 0.36f - 0.1f * g_set.variety, colourful = loud > 0.72f - 0.25f * g_set.variety;
    if (kind == 0 && !Restrained() && !est) {
        int second = -1, heroSlot = 1; size_t bestLen = 0, real = 0;
        for (size_t i = 0; i < c.items.size(); i++) {
            const Item& it = c.items[i]; real++;
            if (it.role == RHero) heroSlot = it.slot;
            else if (it.role == RSupport && it.slot == 0 && !lyrics::IsSmallWord(it.text) && it.text.size() > bestLen) { bestLen = it.text.size(); second = (int)i; }
        }
        if (second >= 0 && real >= 3 && !quiet) c.items[second].slot = heroSlot == 2 ? 1 : 2;
        int n = 0;
        for (size_t i = 0; i < c.items.size() && !quiet; i++) {
            Item& it = c.items[i];
            if (it.role != RSupport || it.slot != 0) continue;
            if (k == KChorus) it.slot = 3 + (n++ & 1);
            else if (index & 1) it.slot = 3 + ((index >> 1) & 1);
        }
        if (colourful) {
            static const int pat[4] = {2, 1, 2, 4};
            int q = 0, keep = -1; size_t keepLen = 0;
            for (size_t i = 0; i < c.items.size(); i++) { const Item& it = c.items[i]; if (it.role == RSupport && !lyrics::IsSmallWord(it.text) && it.text.size() >= keepLen) { keepLen = it.text.size(); keep = (int)i; } }
            for (size_t i = 0; i < c.items.size(); i++) {
                Item& it = c.items[i];
                if (it.role != RSupport) continue;
                if ((int)i == keep && real >= 4) it.slot = 0;   // contrast
                else if (lyrics::IsSmallWord(it.text)) it.slot = 3 + ((q++ + index) & 1);
                else it.slot = pat[(q++ + index + (int)(Hash1((uint32_t)index * 31 + 7) * 4)) & 3];
            }
        }
        for (auto& it : c.items) if (it.role == RHero && colourful && it.lg.size() >= 4 && !it.outline) it.grad = true;
    }

    // --- camera: how do we get to this line?
    float camAmt = g_set.camera * 2 * St().camAmt;
    int tr;
    const int cp = St().cam;
    if (camAmt < 0.25f || fast) tr = TDrift;
    else if (kind == 1) tr = cp == kstyle::CamLocked ? TCut : TPan;
    else if (cp == kstyle::CamLocked) tr = secStart && k == KChorus ? TCut : TDrift;              // locked off: holds, then cuts
    else if (cp == kstyle::CamDrift) tr = secStart ? TPan : (k == KChorus && index % 2 ? TPush : TDrift);   // never whips or cuts
    else if (k == KChorus && secStart) tr = (dropLine || S.mood > 0.6f || cp == kstyle::CamWhip) && g_set.react > 0.2f ? TCut : TPan;
    else if (k == KChorus) tr = (cp == kstyle::CamWhip ? RR() < 0.55f : chaos > 0.45f && RR() < 0.35f && cp != kstyle::CamHandheld) ? TWhip : (RR() < 0.5f ? TPush : TPan);
    else if (k == KBridge || k == KVerse) tr = secStart ? TPan : (cp != kstyle::CamHandheld && camAmt > 0.5f && RR() < 0.12f + 0.25f * g_set.variety * S.energy ? (RR() < 0.6f ? TPush : TPan) : TDrift);
    else tr = TDrift;
    // a third pan in a row becomes a push (or, on energetic songs, a cut): the camera should not only ever slide sideways
    if (tr == TPan && kind == 0 && S.lastTr == TPan && S.lastTr2 == TPan && cp != kstyle::CamDrift)
        tr = (cp != kstyle::CamLocked && S.energy > 0.6f && RR() < 0.4f) ? TCut : TPush;
    if (g_set.themeSet == 2 && (tr == TCut || tr == TWhip || tr == TPush)) tr = TPan;
    if (est) tr = TDrift;
    if (kind == 0) { S.lastTr2 = S.lastTr; S.lastTr = tr; }
    Cam from = CamBase(now), to = from;
    to.zoom = k == KPre ? 1.0f + 0.035f * std::min(3, L ? L->sec.index : 0) : k == KBridge ? 0.97f : 1.0f;
    double firstWord = c.items.empty() ? t0 : t0; for (auto& it : c.items) firstWord = std::min(firstWord, it.t);
    float panDist = 1.0f;
    int ease = 0; float mdur = 0.65f; double mt0 = now;
    static const float dirs[8][2] = {{1, 0}, {0, 1}, {-1, 0}, {0, -1}, {0.75f, 0.66f}, {-0.75f, 0.66f}, {-0.75f, -0.66f}, {0.75f, -0.66f}};
    if (tr == TPan || tr == TWhip) {
        const float* d = dirs[(S.panDir++ * 5 + (int)(Hash1((uint32_t)index * 17 + 3) * 3)) % 8];
        if (k == KBridge) d = dirs[1];
        float dx = d[0] * W * 1.1f * panDist, dy = d[1] * H * 1.15f * panDist;
        if (tr == TWhip) { to.rot = from.rot + (RR() < 0.5f ? -90.f : 90.f); ease = 1; mdur = 0.55f; }
        float a = -to.rot * kPi / 180, ca = std::cos(a), sa = std::sin(a);
        to.x = from.x + (dx * ca - dy * sa) / to.zoom; to.y = from.y + (dx * sa + dy * ca) / to.zoom;
        if (k == KBridge || cp == kstyle::CamDrift) { mdur = 1.3f; ease = 3; }
    } else if (tr == TCut) { mt0 = firstWord; mdur = 0.001f; ease = 2; from.zoom = to.zoom * (dropLine ? 1.22f : 1.1f); }
    else if (tr == TDrift) { mdur = 1.1f; ease = 3; }
    // where on screen the block sits (offset from the screen centre), then into the world
    float bw = x1 - x0, bh = y1 - y0, mx = W * 0.07f, my = H * 0.09f;
    float ax = align == 0 ? -W / 2 + mx + bw / 2 + W * Rnd(0, 0.05f) : align == 2 ? W / 2 - mx - bw / 2 - W * Rnd(0, 0.05f) : 0;
    float ay = (k == KBridge ? H * 0.06f : 0) + H * Rnd(-0.05f, 0.05f);
    if (comp == CVertical) ax = -bw * 0.05f;
    // Guard clamp bounds before calling std::clamp (oversized blocks had lo > hi -> UB)
    float axLim = W / 2 - mx - bw / 2, ayLim = H / 2 - my - bh / 2;
    ax = axLim > 0 ? std::clamp(ax, -axLim, axLim) : 0.0f;
    ay = ayLim > 0 ? std::clamp(ay, -ayLim, ayLim) : 0.0f;
    if (tr == TDrift) {
        // the camera follows a little toward the new block unless camera == 0 (true lock)
        Cam c0 = from; float a = -from.rot * kPi / 180, ca = std::cos(a), sa = std::sin(a);
        float follow = g_set.camera <= 0.001f ? 0.0f : (cp == kstyle::CamLocked ? 0.04f : 0.18f);
        float fx = ax * follow, fy = ay * follow;
        to.x = c0.x + (fx * ca - fy * sa) / to.zoom; to.y = c0.y + (fx * sa + fy * ca) / to.zoom; to.rot = from.rot;
    }
    {
        float a = -to.rot * kPi / 180, ca = std::cos(a), sa = std::sin(a);
        c.wx = to.x + (ax * ca - ay * sa) / to.zoom; c.wy = to.y + (ax * sa + ay * ca) / to.zoom; c.wr = -to.rot;
        if (St().tilt > 0 && kind == 0) c.wr += Rnd(-St().tilt, St().tilt);
        else if (kind == 0 && chaos > 0.25f) c.wr += Rnd(-2.2f, 2.2f) * (chaos - 0.25f);
    }
    // previous lines leave
    int exit = tr == TPan || tr == TWhip ? XSlide : tr == TPush ? XPush : tr == TCut ? XCut : XDissolve;
    float exDur = exit == XSlide ? 0.8f : exit == XPush ? 0.36f : exit == XCut ? 0.01f : fast ? 0.2f : 0.3f;
    // the line switches ~0.4 s before its first word is sung, so the previous line's last word may still be
    // sounding: let it finish (never past the new line's first word) before the old line leaves
    double hold = 0;
    if (exit != XCut && !est && kind == 0) {
        for (auto& o : S.lines) if (o.retireAt > 1e17 && !o.isTitle && !o.isBreak && !o.kind)
            for (auto& it : o.items) if (it.role != RLabel && it.alpha > 0) hold = std::max(hold, it.tEnd - now);
        hold = std::clamp(std::min(hold, firstWord - now), 0.0, 0.45);
    }
    double exAt = exit == XCut ? firstWord : now + hold;
    if (k == KChorus && exit == XDissolve && chaos > 0.5f) exit = XFall;
    if (exit == XDissolve && kind == 0 && !est && !fast && g_set.themeSet != 2) {
        const float en = Clamp01(S.energy), calm = St().camAmt < 0.4f ? 1.0f : 0.0f;
        float w[5] = {1.0f, 0.25f + 0.5f * en * (1 - calm), 0.35f + 0.25f * calm, 0.2f + 0.45f * en * (1 - calm) * (0.5f + chaos), 0.3f + 0.3f * en};
        const int ids[5] = {XDissolve, XFall, XRise, XScatter, XPush};
        for (int q = 0; q < 5; q++) if (ids[q] == S.lastExit) w[q] *= (S.lastExit == S.lastExit2 ? 0.0f : 0.35f) * (0.6f + g_set.variety);
        float tot = 0; for (float v : w) tot += v;
        float rr = RR() * tot;
        for (int q = 0; q < 5; q++) { exit = ids[q]; if ((rr -= w[q]) <= 0) break; }
        if (exit == XRise || exit == XScatter) exDur = 0.5f; else if (exit == XFall) exDur = 0.45f; else if (exit == XPush) exDur = 0.36f;
    }
    S.lastExit2 = S.lastExit; S.lastExit = exit;
    // carry: the previous line's hero, sung again in this line, travels to its new place and stays lit
    if (g_set.carry && !est && kind == 0 && tr != TCut) {
        LineC* pl = nullptr;
        for (auto& o : S.lines) if (o.kind == 0 && o.retireAt > 1e17) pl = &o;
        if (pl) for (auto& oi : pl->items) {
            if (oi.role != RHero || oi.alpha <= 0 || now < oi.t) continue;
            std::wstring key = LowerW(oi.text);
            for (auto& ni : c.items) {
                if (ni.carried || ni.role == RLabel || ni.role == RAdlib || LowerW(ni.text) != key) continue;
                D2D1_POINT_2F p = LineM(*pl, now).TransformPoint({oi.x, oi.y});
                ni.carried = true; ni.cx0 = p.x; ni.cy0 = p.y; ni.ck0 = oi.fs / 100; ni.cr0 = oi.rot + pl->wr; ni.cg = oi.g;
                ni.c0 = now; ni.c1 = now + (tr == TPan || tr == TWhip ? mdur : 0.75);
                oi.alpha = 0;   // the old copy is gone: this one is it
                Emit(lyricev::Kind::Carry, now, p.x, p.y, 0.7f, (float)(ni.c1 - ni.c0), tr, k);
                break;
            }
        }
    }
    for (auto& o : S.lines) Retire(o, exAt, exit, exDur);

    StartMove(mt0, mdur, to, ease, now);
    if (tr == TCut) { S.move[0].a = to; S.move[0].a.zoom = to.zoom * (dropLine ? 1.25f : 1.12f); S.move[0].dur = 0.7f; S.move[0].ease = 1; }
    if (k == KChorus) { S.pushAt = std::max(mt0 + mdur, firstWord); S.pushRate = 0.018f * camAmt; }
    if (tr == TCut && dropLine) { S.dropAt = firstWord; }

    // --- entrances
    c.enterAt = now + hold + (exit == XDissolve || exit == XFall ? exDur * 0.7 : exit == XPush ? 0.12 : 0.05);
    if (exit == XCut) c.enterAt = exAt;
    if (exit == XSlide) c.enterAt = now + hold + mdur * 0.55;   // new words arrive as the camera settles, not at full speed
    // a spin-in, a zoom or a letter wave for the whole line: more often the more energy and variety there are, never on
    // calm styles (their entrances are all fades), and the same one rarely twice running (and a plain line after a
    // plain line is more likely to switch)
    int lineEn = -1;
    if (kind == 0 && !fast && !est && g_set.themeSet != 2 && St().enterVerse != EFade && St().enterSupport != EFade) {
        float pNew = std::clamp((0.1f + 0.6f * S.energy) * (0.35f + 1.3f * g_set.variety) * (S.lastEn < ESpin ? 1.5f : 1.0f), 0.0f, 0.85f);
        if (RR() < pNew) {
            float w[kLineEnters], sum = 0;
            for (int q = 0; q < kLineEnters; q++) { w[q] = (ESpin + q == S.lastEn || ESpin + q == S.lastEn2) ? 0.05f : 1.0f; sum += w[q]; }
            float r = RR() * sum; lineEn = ESpin;
            for (int q = 0; q < kLineEnters; q++) { lineEn = ESpin + q; if ((r -= w[q]) <= 0) break; }
        }
    }
    if (lineEn >= 0) S.lastEn2 = S.lastEn;
    S.lastEn = lineEn >= 0 ? lineEn : ERise;
    if (demo::Active()) LOG("line %d: comp %s, camera %d, exit %d, enter %d at song %.2f", index, kCompNames[comp], tr, exit, lineEn, demo::Position());
    for (auto& it : c.items) {
        bool hero = it.role == RHero;
        int en = ERise; bool early = false;
        if (kind) { early = true; en = kind == 1 ? ETrack : ERise; }
        else if (k == KVerse) { en = St().enterVerse; early = hero; }
        else if (k == KPre) { early = comp != CCrescendo; en = comp == CCrescendo ? (St().enterHero == EFade ? EFade : ESlam) : St().enterSupport; }
        else if (k == KChorus) {
            early = !hero;
            en = hero ? St().enterHero : St().enterSupport;
            if (!hero && en == ERise && chaos > 0.55f && Hash1(it.word * 9 + index) < 0.5f) en = EDrop;
            if (dropLine && !hero && St().dropGlitch) en = EGlitch;
        }
        else { en = St().enterBridge; early = false; }
        if (fast) { en = ERise; early = true; }
        if (lineEn >= 0 && !kind && !fast && (en == ERise || en == EDrop || (!hero && (en == ETrack || en == ESlam)))) en = lineEn;
        // a glitch on every word numbs: only some lines glitch, the others arrive in a related, cleaner way
        if (en == EGlitch && !kind && !(dropLine && !hero)) {
            float hl = Hash1((uint32_t)index * 29 + 11);
            if (hl > 0.38f) en = hl > 0.79f ? ESlam : hl > 0.58f ? EZoom : ETrack;
        }
        if (!hero && !kind && !fast && lineEn < 0 && (en == ETrack || en == ESlam)) {
            float hl = Hash1((uint32_t)index * 41 + 5);
            if (hl < 0.18f + 0.3f * g_set.variety) en = en == ETrack ? (hl < 0.2f ? EWave : ERise) : (hl < 0.2f ? EZoom : EDrop);
        }
        // heroes: the style's own slam most of the time, now and then a zoom, a spin or a drop, never the same odd one twice
        if (hero && !kind && !fast && (en == ESlam || en == ERise || en == EDrop || en == EZoom)) {
            float hh = Hash1((uint32_t)index * 53 + it.word * 7 + 1);
            if (hh < 0.2f + 0.35f * g_set.variety) {
                static const int alt[4] = {EZoom, ESpin, EDrop, ESlam};
                int pick = alt[(int)(Hash1((uint32_t)index * 61 + 9) * 4) & 3];
                if (pick == S.lastHeroEn || pick == en) pick = alt[((int)(Hash1((uint32_t)index * 67) * 4) + 1) & 3];
                en = pick;
            }
            S.lastHeroEn = en;
        }
        if (g_set.themeSet == 1 && !hero && k != KBridge && en != EWave) en = EDrop;
        if (g_set.themeSet == 2 && (en == ESlam || en == EGlitch || en == EDrop)) en = hero ? EFade : ERise;
        if (g_set.themeSet == 3 && en != ETrack && en != EWave) en = EDrop;
        if (est) { en = hero ? EFade : ERise; early = true; }
        it.enter = en; it.early = early;
        it.appear = early ? c.enterAt + it.order * (k == KChorus ? 0.18 : 0.3) : it.t - (en == ESlam || en >= ESpin ? 0.0 : 0.08);
        if (kind) it.t = it.appear + 0.2;
        if (est) { it.t = it.appear + 0.25; it.tEnd = it.t + 0.2; }   // the whole line lights as it arrives, no karaoke
        if (it.carried) { it.early = true; it.appear = now - 5; it.enter = EFade; }
    }
    // section label: small tracked caps and a hairline above the block
    if (kind == 0 && secStart && L && !fast && St().labels && comp != CVertical) {
        wchar_t buf[64]; swprintf_s(buf, L"%s  %02d", SecName(L->sec.type), std::max(1, L->sec.num));
        g_words.push_back(buf); g_wt.push_back(firstWord); g_wEnd.push_back(firstWord + 1);
        TI t; t.id = (int)g_words.size() - 1; t.f = Face::Light; t.fs = H * 0.0135f / CapRatio(Face::Light);
        const Glyphs& lg = G(buf, Face::Light); float kk = t.fs / 100;
        float lx = align == 2 ? x1 - lg.ink.right * kk : x0 - lg.ink.left * kk;
        if (align == 1) lx = -(lg.ink.left + lg.ink.right) / 2 * kk - (900 * kk + 40 * kk) / 2;
        t.x = lx; t.y = y0 - H * 0.035f - lg.ink.bottom * kk;
        Item it = MakeItem(t, 0, 1); it.role = RLabel; it.early = true; it.enter = ERise; it.appear = c.enterAt; it.t = it.appear; it.alpha = 0.55f;
        c.items.push_back(it);
    }
    // ad-lib: a soft italic in the second colour, tucked under the block on the side away from the reading start
    if (kind == 0 && L && !L->adlib.empty()) {
        std::wstring ad = St().brackets ? L"[" + L->adlib + L"]" : L->adlib;
        g_words.push_back(ad); double at = c.sungEnd + 0.35; g_wt.push_back(at); g_wEnd.push_back(at + 0.8);
        Face af = St().brackets ? g_ts.support : g_ts.soft;
        TI t; t.id = (int)g_words.size() - 1; t.f = af; t.fs = std::max(H * (St().brackets ? 0.025f : 0.04f), cap * (St().brackets ? 0.17f : 0.3f)) / CapRatio(af); t.slot = 2; t.role = RAdlib;
        const Glyphs& ag = G(ad, af); float kk = t.fs / 100;
        t.x = (align == 2 ? x0 + W * 0.02f : x1 - W * 0.02f) - (align == 2 ? ag.ink.left : ag.ink.right) * kk;
        t.y = y1 + H * 0.03f - ag.ink.top * kk;
        Item it = MakeItem(t, 0, 1); it.enter = ETrack; it.appear = at - 0.1; it.z = 1.08f;
        c.items.push_back(it);
    }
    // line counter: a small mono index under the block, for the directions that use it
    if (kind == 0 && St().counter && L && !fast) {
        int total = 0, nth = 0; for (size_t q = 0; q < S.ly.lines.size(); q++) if (!S.ly.lines[q].inst && !S.ly.lines[q].text.empty()) { total++; if ((int)q <= index) nth = total; }
        wchar_t buf[32]; swprintf_s(buf, L"%02d / %02d", nth, total);
        g_words.push_back(buf); g_wt.push_back(firstWord); g_wEnd.push_back(firstWord + 1);
        TI t; t.id = (int)g_words.size() - 1; t.f = Face::MonoLight; t.fs = H * 0.012f / CapRatio(Face::MonoLight);
        const Glyphs& lg = G(buf, Face::MonoLight); float kk = t.fs / 100;
        t.x = (align == 2 ? x1 - lg.ink.right * kk : x0 - lg.ink.left * kk); t.y = y1 + H * 0.03f - lg.ink.top * kk;
        if (L->adlib.empty() || align != 2) {
            Item it = MakeItem(t, 0, 1); it.role = RLabel; it.early = true; it.enter = EFade; it.appear = c.enterAt; it.t = it.appear; it.alpha = 0.5f;
            c.items.push_back(it);
        }
    }
    if (kind == 1) c.marquee = S.np.title.empty() ? L"instrumental" : S.np.title;
    {
        // what a listener hears: the camera move, the line arriving, a new section, a break or the title card
        auto ctr = BlockCentre(c, now);
        float size = Clamp01(cap / (H * 0.34f));
        if (tr != TDrift) Emit(lyricev::Kind::CameraMove, mt0, ctr.x, ctr.y, tr == TCut ? 1.0f : tr == TWhip ? 0.85f : tr == TPush ? 0.6f : 0.5f, tr == TCut ? 0.0f : mdur, tr, k);
        double firstIn = 1e18; for (auto& it : c.items) firstIn = std::min(firstIn, it.appear);
        float enterDur = (float)std::max(0.1, std::min(1.5, c.sungEnd - firstIn));
        if (kind == 1) Emit(lyricev::Kind::BreakIn, now, ctr.x, ctr.y, 0.5f, 1.5f, 0, 0);
        else if (kind == 2) Emit(lyricev::Kind::TitleIn, now, ctr.x, ctr.y, 0.5f, 1.0f, 0, 0);
        else {
            if (secStart) Emit(lyricev::Kind::SectionIn, std::max(now, firstIn), ctr.x, ctr.y, k == KChorus ? 0.9f : k == KPre ? 0.6f : 0.45f, 0, (int)(L ? L->sec.type : SectionType::Verse), k);
            Emit(lyricev::Kind::LineIn, std::max(now, firstIn), ctr.x, ctr.y, (0.4f + 0.6f * size) * (0.6f + 0.4f * S.energy), enterDur, comp, k);
        }
    }
    S.lines.push_back(std::move(c));
}

// ---------------------------------------------------------------- album art, palette, background
// Covers come as 8-bit sRGB; the lyric layer is linear scRGB where paper white is about 6 on HDR screens. Drawing
// the bytes as they are (and scaling with opacity) blew covers out. Convert once: sRGB -> linear, times paper
// white, as FP16, so the cover sits at the same white as the rest of the desktop.
std::vector<uint16_t> ArtHalf(const BYTE* pbgra, UINT w, UINT h, UINT stride, float white) {
    static const std::array<float, 256> lut = [] { std::array<float, 256> l{}; for (int i = 0; i < 256; i++) { float c = i / 255.0f; l[i] = c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f); } return l; }();
    std::vector<uint16_t> px((size_t)w * h * 4);
    white = std::max(white, 1.0f);
    for (UINT y = 0; y < h; y++)
        for (UINT x = 0; x < w; x++) {
            const BYTE* s = pbgra + (size_t)y * stride + x * 4;
            float a = s[3] / 255.0f;
            auto lin = [&](BYTE v) { if (a <= 0) return 0.0f; int st = std::min(255, (int)std::lround(v / a)); return lut[st] * a * white; };
            uint16_t* d = &px[((size_t)y * w + x) * 4];
            d[0] = DirectX::PackedVector::XMConvertFloatToHalf(lin(s[2]));
            d[1] = DirectX::PackedVector::XMConvertFloatToHalf(lin(s[1]));
            d[2] = DirectX::PackedVector::XMConvertFloatToHalf(lin(s[0]));
            d[3] = DirectX::PackedVector::XMConvertFloatToHalf(a);
        }
    return px;
}

ComPtr<ID2D1Bitmap1> HalfBitmap(const std::vector<uint16_t>& px, UINT w, UINT h) {
    ComPtr<ID2D1Bitmap1> bmp;
    if (w && h) g_text.Ctx()->CreateBitmap(D2D1::SizeU(w, h), px.data(), w * 8,
        D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_NONE, D2D1::PixelFormat(DXGI_FORMAT_R16G16B16A16_FLOAT, D2D1_ALPHA_MODE_PREMULTIPLIED)), &bmp);
    return bmp;
}

ComPtr<ID2D1Bitmap1> MakeArtBitmap(const BYTE* pbgra, UINT w, UINT h, UINT stride) { return HalfBitmap(ArtHalf(pbgra, w, h, stride, g_pw), w, h); }

// Decoding a cover (often a 1000 px JPEG), converting it and reading its palette took up to 50 ms: a visible
// hitch on every song change. It now runs on a worker thread; the render thread only uploads the result.
struct ArtResult {
    std::vector<uint16_t> px; UINT w = 0, h = 0;
    kstyle::Art art; bool hasPal = false; Pal pal;
    std::vector<uint8_t> ocr; int ow = 0, oh = 0;   // the cover at up to 1024 px (BGRA) for reading its lettering
};

ArtResult DecodeArt(std::vector<uint8_t> bytes, float white) {
    ArtResult r;
    if (bytes.empty()) return r;
    HRESULT co = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    {
        ComPtr<IWICImagingFactory> wic;
        ComPtr<IWICStream> st; ComPtr<IWICBitmapDecoder> dec; ComPtr<IWICBitmapFrameDecode> fr; ComPtr<IWICFormatConverter> cv;
        if (SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic))) &&
            SUCCEEDED(wic->CreateStream(&st)) && SUCCEEDED(st->InitializeFromMemory(bytes.data(), (DWORD)bytes.size())) &&
            SUCCEEDED(wic->CreateDecoderFromStream(st.Get(), nullptr, WICDecodeMetadataCacheOnLoad, &dec)) && SUCCEEDED(dec->GetFrame(0, &fr)) &&
            SUCCEEDED(wic->CreateFormatConverter(&cv)) && SUCCEEDED(cv->Initialize(fr.Get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom))) {
            UINT aw = 0, ah = 0;
            cv->GetSize(&aw, &ah);
            // the card shows ~50 px and the background is blurred: 512 px is plenty
            UINT tw = aw, th = ah;
            if (aw > 512 || ah > 512) { tw = aw >= ah ? 512 : std::max(1u, 512 * aw / ah); th = aw >= ah ? std::max(1u, 512 * ah / aw) : 512; }
            if (tw && th) {
                std::vector<BYTE> b((size_t)tw * th * 4);
                if (tw != aw || th != ah) {
                    ComPtr<IWICBitmapScaler> sc; wic->CreateBitmapScaler(&sc);
                    sc->Initialize(cv.Get(), tw, th, WICBitmapInterpolationModeFant);
                    sc->CopyPixels(nullptr, tw * 4, (UINT)b.size(), b.data());
                } else {
                    cv->CopyPixels(nullptr, tw * 4, (UINT)b.size(), b.data());
                }
                r.px = ArtHalf(b.data(), tw, th, tw * 4, white); r.w = tw; r.h = th;
            }
            // the cover at a size the text reader likes, for the font matcher (read after the cover is shown)
            if (g_set.fontMatch && aw && ah) {
                UINT ow = aw, oh = ah;
                if (aw > 1024 || ah > 1024) { ow = aw >= ah ? 1024 : std::max(1u, 1024 * aw / ah); oh = aw >= ah ? std::max(1u, 1024 * ah / aw) : 1024; }
                r.ocr.resize((size_t)ow * oh * 4);
                ComPtr<IWICBitmapScaler> so; wic->CreateBitmapScaler(&so);
                if (so && SUCCEEDED(so->Initialize(cv.Get(), ow, oh, WICBitmapInterpolationModeFant)) &&
                    SUCCEEDED(so->CopyPixels(nullptr, ow * 4, (UINT)r.ocr.size(), r.ocr.data()))) { r.ow = (int)ow; r.oh = (int)oh; }
                else r.ocr.clear();
            }
            // palette: a hue histogram weighted by saturation and brightness; the strongest hue, then the strongest
            // one at least 50 degrees away (or a split complement when the cover is one colour)
            ComPtr<IWICBitmapScaler> scl; wic->CreateBitmapScaler(&scl); scl->Initialize(cv.Get(), 32, 32, WICBitmapInterpolationModeFant);
            std::vector<BYTE> px(32 * 32 * 4); scl->CopyPixels(nullptr, 32 * 4, (UINT)px.size(), px.data());
            r.art = kstyle::AnalyzeArt(px.data(), 32, 32, 32 * 4);
            float bins[24] = {}, sat[24] = {};
            for (size_t i = 0; i < px.size(); i += 4) {
                C3 c{px[i + 2] / 255.f, px[i + 1] / 255.f, px[i] / 255.f}; float hh, s, v; ToHsv(c, hh, s, v);
                if (s < 0.18f || v < 0.18f) continue;
                int bb = std::min(23, (int)(hh * 24)); float w = s * s * (0.4f + v); bins[bb] += w; sat[bb] += s * w;
            }
            int b1 = 0; for (int i = 1; i < 24; i++) if (bins[i] > bins[b1]) b1 = i;
            if (bins[b1] <= 0.5f) { r.pal = PalFromHue(0.93f, 0.6f, 0.55f); }   // grey cover: a neutral rose/cyan
            else {
                int b2 = -1; for (int i = 0; i < 24; i++) { int d = std::abs(i - b1); d = std::min(d, 24 - d); if (d >= 4 && bins[i] > bins[b1] * 0.12f && (b2 < 0 || bins[i] > bins[b2])) b2 = i; }
                float h1 = (b1 + 0.5f) / 24, h2 = b2 >= 0 ? (b2 + 0.5f) / 24 : h1 + 0.42f;
                r.pal = PalFromHue(h1, sat[b1] / bins[b1] * 1.1f, h2);
            }
            r.hasPal = true;
        }
    }
    if (SUCCEEDED(co)) CoUninitialize();
    return r;
}

std::atomic<uint32_t> g_artGen{0};
std::mutex g_artMu;
ArtResult g_artReady;
uint32_t g_artReadyGen = 0;
bool g_artHasReady = false;
fontmatch::CoverType g_coverReady; uint32_t g_coverReadyGen = 0;   // the cover's lettering, read after the cover itself
bool g_artNoBitmap = false;   // a cover was taken without making its bitmap (lyrics off): Frame reloads it

// Non-blocking worker decode: never stalls the render thread in ~future(), and discards stale covers by generation!
std::atomic<int> g_artWorkers{0};   // running decodes: Shutdown waits for them so none outlives the statics at exit
void LoadArt(const std::vector<uint8_t>& bytes) {
    uint32_t gen = ++g_artGen;
    S.art.Reset(); S.artBlur.Reset(); S.hasArtPal = false; S.artP = {}; S.cover = {};
    { std::lock_guard<std::mutex> lk(g_artMu); g_artHasReady = false; g_artReady = {}; g_artReadyGen = 0; g_coverReady = {}; g_coverReadyGen = 0; }
    if (bytes.empty()) return;
    float pw = g_pw;
    g_artWorkers++;
    std::thread([bytes, pw, gen] {
        ArtResult r = DecodeArt(bytes, pw);
        std::vector<uint8_t> ocr = std::move(r.ocr); int ow = r.ow, oh = r.oh;
        if (g_artGen.load() == gen) {
            std::lock_guard<std::mutex> lk(g_artMu);
            if (g_artGen.load() == gen) { g_artReady = std::move(r); g_artReadyGen = gen; g_artHasReady = true; }
        }
        // then read the cover's lettering (OCR + comparing it with every bundled font: a few hundred ms)
        if (!ocr.empty() && g_artGen.load() == gen) {
            HRESULT co = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
            fontmatch::CoverType ct = fontmatch::ReadCover(ocr.data(), ow, oh, ow * 4);
            if (SUCCEEDED(co)) CoUninitialize();
            std::lock_guard<std::mutex> lk(g_artMu);
            if (g_artGen.load() == gen) { g_coverReady = std::move(ct); g_coverReadyGen = gen; }
        }
        g_artWorkers--;
    }).detach();
}

// once per frame: take a finished cover from the worker (returns true if new art arrived)
bool PollArt(bool uploadBitmap = true) {
    ArtResult r;
    {
        std::lock_guard<std::mutex> lk(g_artMu);
        if (!g_artHasReady || g_artReadyGen != g_artGen.load()) return false;
        r = std::move(g_artReady);
        g_artHasReady = false;
    }
    if (uploadBitmap && g_text.Ctx()) { S.art = HalfBitmap(r.px, r.w, r.h); g_artNoBitmap = false; }
    else if (!uploadBitmap) g_artNoBitmap = true;
    S.artBlur.Reset();
    S.artP = r.art;
    S.hasArtPal = r.hasPal; S.artPal = r.pal;
    return true;
}
void ApplyFonts();
// the cover's lettering arrives a little after the cover: the fonts are picked again with it
void PollCover() {
    {
        std::lock_guard<std::mutex> lk(g_artMu);
        if (!g_coverReadyGen || g_coverReadyGen != g_artGen.load()) return;
        S.cover = std::move(g_coverReady); g_coverReady = {}; g_coverReadyGen = 0;
    }
    if (!S.cover.sim.empty() && S.dec.st.name[0]) ApplyFonts();
}
float HueToward(float h, float target, float k) {
    float d = std::fmod(std::fmod(target - h + 0.5f, 1.0f) + 1.0f, 1.0f) - 0.5f;
    return std::fmod(std::fmod(h + d * k, 1.0f) + 1.0f, 1.0f);
}
// the direction grades the cover's colours: which one is the light, how saturated, duotone or mono, warm or cold
Pal StylePal(const LyricSettings& set) {
    float h1 = S.artP.h1, s1 = S.artP.s1, h2 = S.artP.h2;
    if (!set.autoAccent) { float v; ToHsv({set.accent[0], set.accent[1], set.accent[2]}, h1, s1, v); h2 = std::fmod(h1 + 0.42f, 1.0f); }
    else if (!S.artP.valid || S.artP.sat < 0.08f) {
        h1 = Hash1(S.idHash); h2 = std::fmod(h1 + 0.33f + 0.17f * Hash1(S.idHash ^ 0x9E3779B9u), 1.0f); s1 = 0.7f;
    }
    float k = St().sat;
    auto col = [](float h, float s, float v) { return Lin(Hsv(h, Clamp01(s), v)); };
    Pal p = PalFromHue(h1, std::max(0.55f, s1) * k, h2);
    switch (St().pal) {
    case kstyle::PalAccent: p.a = col(h1, 0.8f * k, 1); p.b = col(h1 + 0.04f, 0.55f * k, 1); break;
    case kstyle::PalMono: p.a = col(h1, 0.06f, 1); p.b = col(h1, 0.12f, 0.9f); p.paper = col(h1, 0.03f, 0.95f); break;
    // Respect manual user accent in Brutalist (PalRed) and Terminal (PalPhosphor) as well!
    case kstyle::PalRed: p.a = (!set.autoAccent || (S.artP.valid && S.artP.sat >= 0.08f)) ? col(h1, 0.9f, 1) : col(0.995f, 0.92f, 1); p.b = col(0.0f, 0.0f, 1); p.paper = col(0, 0, 0.97f); break;
    case kstyle::PalWarm: p.a = col(HueToward(h1, 0.07f, 0.65f), 0.75f * k, 1); p.b = col(HueToward(h2, 0.97f, 0.5f), 0.5f * k, 1); p.paper = Lin(C3{1, 0.93f, 0.82f}); break;
    case kstyle::PalCold: p.a = col(HueToward(h1, 0.58f, 0.7f), 0.45f * k, 1); p.b = col(0.5f, 0.3f * k, 1); p.paper = Lin(C3{0.9f, 0.95f, 1}); break;
    case kstyle::PalPhosphor: { float ph = !set.autoAccent ? h1 : (S.artP.warm > 0.15f ? 0.1f : 0.36f); p.a = col(ph, 0.85f * k, 1); p.b = col(ph, 0.5f * k, 1); p.paper = Mix(Lin(C3{1, 1, 1}), p.a, 0.45f); } break;
    case kstyle::PalPastel: p.a = col(h1, 0.38f * k, 1); p.b = col(h2, 0.32f * k, 1); p.paper = Mix(Lin(C3{1, 1, 1}), p.a, 0.08f); break;
    case kstyle::PalSunset: p.a = col(HueToward(h1, 0.05f, 0.75f), 0.85f * k, 1); p.b = col(HueToward(h2, 0.92f, 0.75f), 0.7f * k, 1); p.paper = Lin(C3{1, 0.95f, 0.9f}); break;
    case kstyle::PalDeep: p.a = col(h1, 0.75f * k, 0.95f); p.b = col(0.11f, 0.6f * k, 1); p.paper = Lin(C3{0.98f, 0.94f, 0.9f}); break;
    default: break;
    }
    return p;
}
// Section palettes, applied to the target the palette eases toward: a pre-chorus leans a toward b, a chorus is more
// saturated and brighter with tinted paper and b pushed away from a, a bridge swaps a and b, and each later chorus
// turns the hues a little further so the last one does not look like the first. Restrained styles keep their palette.
float Gam(float c) { c = Clamp01(c); return c <= 0.0031308f ? c * 12.92f : 1.055f * std::pow(c, 1 / 2.4f) - 0.055f; }
C3 Gam(C3 c) { return {Gam(c.r), Gam(c.g), Gam(c.b)}; }
Pal GradeSec(Pal p, int sec, int num) {
    if (Restrained() || sec == KVerse) return p;
    float ha, sa, va, hb, sb, vb; ToHsv(Gam(p.a), ha, sa, va); ToHsv(Gam(p.b), hb, sb, vb);
    auto col = [](float h, float s, float v) { return Lin(Hsv(h, Clamp01(s), v)); };
    float turn = 0.03f * std::min(3, std::max(0, num - 1));
    switch (sec) {
    case KPre: ha = HueToward(ha, hb, 0.2f); p.a = col(ha, sa, va); break;
    case KChorus:
        p.a = Mul(col(ha + turn, sa * 1.12f + 0.05f, va), 1.12f);
        p.b = col(HueToward(hb, ha + 0.5f, 0.45f) + turn, sb, vb);
        p.paper = Mix(p.paper, p.a, 0.15f);
        break;
    case KBridge: std::swap(p.a, p.b); break;
    default: break;
    }
    return p;
}
// the song's own fonts: the matcher picks from the bundled catalog and the direction's faces are swapped for them
void ApplyFonts() {
    S.fontsWhy.clear();
    if (S.baseSt.name[0] == 0) return;
    S.dec.st = S.baseSt;   // the direction's own faces, then the matched ones over them
    g_style = S.dec.st; ApplyType();
    S.lastFontMatch = g_set.fontMatch;
    if (!g_set.fontMatch || !fontmatch::Ready()) return;
    fontmatch::Pick p = fontmatch::Choose(S.artP, S.txt, S.audio, S.cover.sim.empty() ? nullptr : &S.cover, S.dec.st, S.dec.seed, g_set.variety, S.idHash);
    if (p.hero < 0) return;
    fontmatch::Remember(S.idHash, fontmatch::Catalog()[p.hero].family);
    const auto& cat = fontmatch::Catalog();
    auto put = [&](int idx, Face slot, Face& use, bool hero) {
        if (idx < 0) return;
        const fontmatch::Entry& e = cat[idx];
        uint32_t t = e.tags;
        bool script = t & (fontmatch::TScript | fontmatch::THand | fontmatch::TBlack);
        // caps for poster and condensed display faces, never for scripts and blackletter
        bool upper = !script && ((t & fontmatch::TPoster) || e.f[fontmatch::FWidth] < 0.2f || (!hero && e.f[fontmatch::FWeight] < 0.25f && !(t & fontmatch::TElegant)));
        float track = upper ? (e.f[fontmatch::FWeight] < 0.3f ? 0.12f : hero ? 0.0f : 0.06f) : (e.f[fontmatch::FWeight] > 0.7f ? -0.02f : 0.0f);
        if (e.f[fontmatch::FMono] > 0.5f) track = upper ? 0.1f : 0.0f;
        float gap = e.f[fontmatch::FMono] > 0.5f ? 0.62f : script ? 0.3f : 0.18f + 0.3f * (1 - e.f[fontmatch::FWeight]);
        g_text.SetMatch(slot, fontmatch::Collection(), e.family.c_str(), e.weight, e.style, e.stretch, e.font.Get(), upper, track, gap);
        use = slot;
    };
    put(p.hero, Face::MHero, S.dec.st.hero, true);
    put(p.chorus >= 0 ? p.chorus : p.hero, Face::MChorus, S.dec.st.chorus, true);
    put(p.support, Face::MSupport, S.dec.st.support, false);
    put(p.thin, Face::MThin, S.dec.st.thin, false);
    put(p.soft, Face::MSoft, S.dec.st.soft, false);
    g_style = S.dec.st; ApplyType();
    S.fontsWhy = p.why;
    LOG("fonts: %s", p.why.c_str());
}

// pick (or re-pick) the song's direction and apply it
void Decide(const LyricSettings& set, const char* when, bool provisional) {
    kstyle::Text tx; if (S.hasLyrics) tx = kstyle::AnalyzeLyrics(S.ly);
    {   // a title that names the season counts as much as the words
        std::wstring ti = LowerW(S.np.title);
        for (const wchar_t* w : {L"christmas", L"xmas", L"snow", L"winter", L"frost", L"blizzard", L"\u96ea", L"\u51ac"}) if (ti.find(w) != std::wstring::npos) tx.winter = 1;
        for (const wchar_t* w : {L"summer", L"sunshine", L"sunny", L"sunrise", L"\u590f"}) if (ti.find(w) != std::wstring::npos) tx.sunny = std::max(tx.sunny, 0.8f);
    }
    S.txt = tx; S.hasTxt = S.hasLyrics || !S.np.title.empty();
    S.dec = kstyle::Direct(S.artP, tx, S.audio, S.np.artist, S.np.title, g_set.look, g_set.variety);
    g_style = S.dec.st; ApplyType();
    S.baseSt = S.dec.st;
    ApplyFonts();
    S.maxChorus = 1; for (auto& L : S.ly.lines) if (L.sec.type == SectionType::Chorus) S.maxChorus = std::max(S.maxChorus, L.sec.num);
    S.decided = !provisional; S.lastForced = g_set.look; S.lastVariety = g_set.variety;
    LOG("style (%s): %s - %s -> %s", when, Narrow(S.np.artist).c_str(), Narrow(S.np.title).c_str(), S.dec.why.c_str());
}

void DrawBackground(float sw, float sh, const MusicState& ms) {
    auto* ctx = Ctx();
    ctx->SetTransform(Mat::Identity());
    float o = g_set.bgOpacity;
    if (g_set.background == 1) { ctx->FillRectangle({0, 0, sw, sh}, g_text.Brush(0, 0, 0, g_set.dim * o)); return; }
    if (g_set.background == 2 && S.art) {
        if (!S.artBlur) {
            ComPtr<ID2D1Effect> blur; ctx->CreateEffect(CLSID_D2D1GaussianBlur, &blur);
            blur->SetInput(0, S.art.Get()); blur->SetValue(D2D1_GAUSSIANBLUR_PROP_STANDARD_DEVIATION, 18.0f); blur->SetValue(D2D1_GAUSSIANBLUR_PROP_BORDER_MODE, D2D1_BORDER_MODE_HARD);
            D2D1_SIZE_U sz = S.art->GetPixelSize();
            ctx->CreateBitmap(sz, nullptr, 0, D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_TARGET, D2D1::PixelFormat(DXGI_FORMAT_R16G16B16A16_FLOAT, D2D1_ALPHA_MODE_PREMULTIPLIED)), &S.artBlur);
            ComPtr<ID2D1Image> old; ctx->GetTarget(&old); ctx->SetTarget(S.artBlur.Get()); ctx->Clear(); ctx->DrawImage(blur.Get()); ctx->SetTarget(old.Get());
        }
        D2D1_SIZE_F as = S.artBlur->GetSize(); float k = std::max(sw / as.width, sh / as.height) * 1.15f, t = (float)S.lastFrame;
        float dx = std::sin(t * 0.03f) * sw * 0.02f, dy = std::cos(t * 0.025f) * sh * 0.015f;
        ctx->SetTransform(Mat::Scale(k, k) * Mat::Translation((sw - as.width * k) / 2 + dx, (sh - as.height * k) / 2 + dy));
        ctx->DrawBitmap(S.artBlur.Get(), nullptr, o * 0.6f, D2D1_INTERPOLATION_MODE_LINEAR);   // already at paper white
        ctx->SetTransform(Mat::Identity());
        ctx->FillRectangle({0, 0, sw, sh}, g_text.Brush(0, 0, 0, g_set.dim * o));
        return;
    }
    if (g_set.background == 3 || g_set.background == 4) {
        float t = (float)S.lastFrame; C3 a = S.pal.a, b = S.pal.b;
        // Apply g_set.dim to gradient/animated backdrops too (dim 0 -> lighter, dim 1 -> deeper darks)
        float bright = Lerp(1.35f, 0.35f, Clamp01(g_set.dim));
        D2D1_GRADIENT_STOP stops[3] = {{0, Col(a, 0.3f * bright * g_pw, o)}, {0.55f, {0.03f * bright * g_pw, 0.03f * bright * g_pw, 0.04f * bright * g_pw, o}}, {1, Col(b, 0.25f * bright * g_pw, o)}};
        ComPtr<ID2D1GradientStopCollection> sc; ctx->CreateGradientStopCollection(stops, 3, &sc);
        float cx = sw * (0.5f + (g_set.background == 4 ? 0.25f * std::sin(t * 0.11f) : 0)), cy = sh * (0.45f + (g_set.background == 4 ? 0.2f * std::cos(t * 0.07f) : 0));
        ComPtr<ID2D1RadialGradientBrush> rb; ctx->CreateRadialGradientBrush(D2D1::RadialGradientBrushProperties({cx, cy}, {0, 0}, sw * (0.8f + ms.total * 0.05f), sh * 0.9f), sc.Get(), &rb);
        if (rb) ctx->FillRectangle({0, 0, sw, sh}, rb.Get());
    }
}

// The song card stays while the music plays; 10 s into a pause it fades out (and comes straight back on play).
float InfoAlpha(double now) {
    static double pausedAt = -1;
    if (S.np.valid && S.np.playing) { pausedAt = -1; return 1; }
    if (pausedAt < 0) pausedAt = now;
    return 1 - Clamp01((float)(now - pausedAt - 10.0) / 1.5f);
}

void DrawInfo(float sw, float sh, double now) {
    if (!g_set.showInfo || !S.np.valid || S.np.title.empty()) return;
    const float fa = InfoAlpha(now);
    if (fa <= 0.001f) return;
    auto* ctx = Ctx();
    float s = (sh / 1080.0f) * std::clamp(g_set.scale, 0.75f, 1.35f), x = sw * 0.03f, y = sh * 0.935f, art = 46 * s;
    if (S.art) { ctx->SetTransform(Mat::Identity()); ctx->DrawBitmap(S.art.Get(), {x, y - art, x + art, y}, 0.85f * fa, D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC); }
    else { ctx->SetTransform(Mat::Identity()); ctx->FillRectangle({x, y - art, x + art, y}, Solid(Col(S.pal.a, 0.5f * g_pw, 0.5f * fa))); }
    float tx = x + art + 14 * s;
    std::wstring artist = S.np.artist.size() > 48 ? S.np.artist.substr(0, 46) + L"…" : S.np.artist;
    g_text.DrawUi(S.np.title.size() > 48 ? S.np.title.substr(0, 46) + L"…" : S.np.title, Face::Ui, 15 * s, tx, y - art + 12 * s, Col(S.pal.paper, 0.85f * g_pw, 0.9f * fa));
    g_text.DrawUi(artist, Face::Light, 10.5f * s, tx, y - art + 31 * s, Col(S.pal.paper, 0.8f * g_pw, 0.6f * fa));
    if (S.np.duration > 0) {
        float p = Clamp01((float)(S.np.Position(now) / S.np.duration)), bw = 170 * s;
        ctx->SetTransform(Mat::Identity());
        ctx->FillRectangle({tx, y - 3 * s, tx + bw, y - 1.5f * s}, g_text.Brush(g_pw, g_pw, g_pw, 0.15f * fa));
        ctx->FillRectangle({tx, y - 3 * s, tx + bw * p, y - 1.5f * s}, Solid(Col(S.pal.a, 1.2f * g_pw, 0.95f * fa)));
    }
}

void DrawClock(float sw, float sh) {
    static time_t lastMin = -1;
    static std::wstring hm, date;
    time_t tt = time(nullptr);
    if (tt / 60 != lastMin) {
        tm lt{};
        if (localtime_s(&lt, &tt) == 0) {
            lastMin = tt / 60;
            wchar_t b1[16]; swprintf_s(b1, L"%02d:%02d", lt.tm_hour, lt.tm_min); hm = b1;
            static const wchar_t* days[] = {L"Sunday", L"Monday", L"Tuesday", L"Wednesday", L"Thursday", L"Friday", L"Saturday"};
            static const wchar_t* months[] = {L"January", L"February", L"March", L"April", L"May", L"June", L"July", L"August", L"September", L"October", L"November", L"December"};
            wchar_t b2[64]; swprintf_s(b2, L"%s, %d %s", days[std::clamp(lt.tm_wday, 0, 6)], lt.tm_mday, months[std::clamp(lt.tm_mon, 0, 11)]); date = b2;
        }
    }
    if (hm.empty()) return;
    const Glyphs& g = G(hm, Face::Thin); float k = sh * 0.22f / 100 / CapRatio(Face::Thin);
    Geo(g, Mat::Scale(k, k) * Mat::Translation(sw / 2, sh * 0.46f), Solid(Col(S.pal.paper, 0.9f * g_pw, 0.85f)), false, 0);
    const Glyphs& d = G(date, Face::Serif); float kd = sh * 0.04f / 100 / CapRatio(Face::Serif);
    Geo(d, Mat::Scale(kd, kd) * Mat::Translation(sw / 2, sh * 0.46f + (g.ink.bottom * k) + sh * 0.06f), Solid(Col(S.pal.a, 1.1f * g_pw, 0.9f)), false, 0);
}
}

// ---------------------------------------------------------------- public

void Init() {}

void Shutdown() {
    ++g_artGen;
    for (int k = 0; k < 200 && g_artWorkers.load() > 0; k++) Sleep(5);
    S.art.Reset(); S.artBlur.Reset();
    S.artId = 0; S.artP = {}; S.hasArtPal = false; g_artNoBitmap = false;   // the cover reloads after a device reset
    S.lines.clear(); S.echoes.clear(); S.rings.clear(); S.pend.clear();
    kpost::Shutdown();
}

void UpdateLookOnly(double now, float dt, const LyricSettings& set) {
    g_set = set;
    if (demo::Active()) { demo::Advance(dt); now = demo::Clock(); }
    MusicState ms = demo::Active() ? demo::Music() : analyzer::State(now);
    S.mood = Approach(S.mood, Clamp01(ms.total * 0.5f + ms.sectionEnergy * 0.4f + ms.distortion * 0.2f), 0.5f, dt);
    S.np = demo::Active() ? demo::Playing() : media::Snapshot();
    if (S.np.valid && S.np.trackId != S.lookTrack) {
        S.lookTrack = S.np.trackId;
        S.decided = false; S.audio = {}; S.lastComp = S.lastComp2 = S.lastEn = S.lastEn2 = -1; S.lastExit = S.lastExit2 = S.lastHeroEn = -1;
        S.idHash = HashStr(LowerW(S.np.artist + L"|" + S.np.title));
    }
    // a new cover, or the same one again when paper white changed (its brightness is baked in at decode time)
    if (S.np.artId != S.artId || std::fabs(g_pw - g_artPw) > 0.01f * std::max(g_artPw, 0.1f)) {
        S.artId = S.np.artId; g_artPw = g_pw;
        LoadArt(S.np.art ? *S.np.art : std::vector<uint8_t>{});
    }
    bool newArt = PollArt(false);
    PollCover();
    if (S.np.valid && S.np.playing) kstyle::Listen(S.audio, ms, dt);
    if ((!S.decided || newArt) && S.np.valid && !S.np.title.empty()) Decide(set, newArt ? "cover (weather look)" : "weather look", false);
    Pal target = StylePal(set);
    auto ease = [&](C3& c, C3 t) { c.r = Approach(c.r, t.r, 6, dt); c.g = Approach(c.g, t.g, 6, dt); c.b = Approach(c.b, t.b, 6, dt); };
    if (S.prevNow == 0) S.pal = target;
    ease(S.pal.a, target.a); ease(S.pal.b, target.b); ease(S.pal.paper, target.paper);
    S.prevNow = now;
}

float WeatherMood() { return S.mood; }
SongMood CurrentMood() {
    SongMood m;
    m.valid = S.decided && S.np.valid && S.hasTxt;
    m.sad = Clamp01(S.txt.loss * 1.3f + S.txt.dream * 0.1f);
    m.winter = S.txt.winter; m.sunny = Clamp01(S.txt.sunny + S.txt.heat * 0.6f + S.txt.party * 0.2f);
    m.warmth = S.artP.valid ? Clamp01(S.artP.warm * 2 + 0.5f) : 0.5f;
    m.darkness = S.artP.valid ? Clamp01(1 - S.artP.lum) : 0.5f;
    m.energy = Clamp01(S.audio.seconds > 1 ? S.audio.energy : S.mood);
    return m;
}
Director CurrentDirector() { return S.dir; }
ID3D11ShaderResourceView* LettersSrv() { return kpost::FrontSrv(); }
ID3D11ShaderResourceView* BloomSrv() { return g_bloomLive && g_set.lightSpill ? kpost::BloomSrv() : nullptr; }
int TakeShatters(Shatter* out, int maxN) {
    int n = std::min((int)g_shatter.size(), maxN);
    for (int i = 0; i < n; i++) out[i] = g_shatter[i];
    g_shatter.clear();
    return n;
}
int LayoutCount() { return CCount; }
int StyleCount() { return kstyle::Count(); }
const char* StyleName(int i) { return kstyle::Name(i); }
SongLook CurrentLook() {
    SongLook l;
    l.direction = S.dec.st.name;
    l.energy = Clamp01(S.audio.seconds > 1 ? S.audio.energy : S.mood);
    l.warmth = S.artP.valid ? Clamp01(S.artP.warm * 2 + 0.5f) : 0.5f;
    l.darkness = S.artP.valid ? Clamp01(1 - S.artP.lum) : 0.5f;
    C3 cs[3] = {S.pal.a, S.pal.b, S.pal.paper};
    for (int i = 0; i < 3; i++) { l.accent[i] = (&cs[0].r)[i]; l.accent2[i] = (&cs[1].r)[i]; l.paper[i] = (&cs[2].r)[i]; }
    return l;
}
std::string ExplainStyle(const Lyrics& ly, const std::wstring& artist, const std::wstring& title) {
    kstyle::Text tx = kstyle::AnalyzeLyrics(ly);
    auto d = kstyle::Direct(kstyle::Art{}, tx, kstyle::Audio{}, artist, title, 0, 0.5f);
    return d.why;
}
const char* LayoutName(int i) { return i >= 0 && i < CCount ? kCompNames[i] : ""; }
std::wstring Status() { return S.status; }

int SungSince(uint32_t& seen, float* xy, int maxN) {
    int n = 0;
    if (g_sungN - seen > 16) seen = g_sungN - 16;
    while (seen < g_sungN && n < maxN) { seen++; const SungWord& w = g_sung[seen % 16]; xy[n * 3] = w.x; xy[n * 3 + 1] = w.y; xy[n * 3 + 2] = w.strength; n++; }
    return n;
}

void SetAvoid(float left, float top, float right, float bottom) { g_avoid[0] = left; g_avoid[1] = top; g_avoid[2] = right; g_avoid[3] = bottom; }

bool Frame(double now, float dt, int width, int height, float paperWhite, const LyricSettings& set) {
    double cpu0 = NowSeconds();
    g_set = set; g_pw = paperWhite;
    static float pwTest = [] { wchar_t b[16]; return GetEnvironmentVariableW(L"OVERCAST_LYRICS_PW", b, 16) ? (float)_wtof(b) : 0.0f; }();
    if (pwTest > 0) g_pw = pwTest;   // test aid: see the layer as an SDR (1.0) or another paper white would
    static int lookTest = [] { wchar_t b[16]; return GetEnvironmentVariableW(L"OVERCAST_LYRICS_LOOK", b, 16) ? _wtoi(b) : -1; }();
    if (lookTest >= 0) g_set.look = lookTest;   // test aid: force a style preset
    static int fmTest = [] { wchar_t b[16]; return GetEnvironmentVariableW(L"OVERCAST_FONTMATCH", b, 16) ? _wtoi(b) : -1; }();
    if (fmTest >= 0) g_set.fontMatch = fmTest != 0;   // test aid: song fonts on (1) or off (0)
    // test aids: OVERCAST_LY_DEPTH / _SHATTER / _BLUR override the 3D depth, letters-to-dust and letter blur amounts
    auto envF = [](const wchar_t* n, float& v) { wchar_t b[16]; if (GetEnvironmentVariableW(n, b, 16)) v = (float)_wtof(b); };
    envF(L"OVERCAST_LY_DEPTH", g_set.depth3d); envF(L"OVERCAST_LY_SHATTER", g_set.shatter); envF(L"OVERCAST_LY_BLUR", g_set.letterBlur);
    g_bloomLive = false; g_shatter.clear();
    if (demo::Active()) { demo::Advance(dt); now = demo::Clock(); }
    S.lastFrame = now;
    MusicState ms = demo::Active() ? demo::Music() : analyzer::State(now);
    S.mood = Approach(S.mood, Clamp01(ms.total * 0.5f + ms.sectionEnergy * 0.4f + ms.distortion * 0.2f), 0.5f, dt);
    if (!set.enabled) {
        if (!S.lines.empty() || !S.echoes.empty() || !S.rings.empty()) {
            S.lines.clear(); S.echoes.clear(); S.rings.clear(); S.idx = -99;
            kpost::ClearOut();
        }
        S.pend.clear();
        return false;
    }
    S.sw = (float)width; S.sh = (float)height; S.est = S.ly.estimated; S.energy = Clamp01(ms.sectionEnergy);

    // scene rectangle (lyrics area) inside the monitor
    float sw = (float)width, sh = (float)height;
    if (set.area == 1) { W = sw; H = sh * 0.6f; S.sceneX = 0; S.sceneY = sh * 0.2f; }
    else if (set.area == 2) { W = sw; H = sh * 0.36f; S.sceneX = 0; S.sceneY = sh * 0.6f; }
    else if (set.area == 3) {
        // beside the active window: the biggest free band left, right, above or below it; a window filling the
        // screen sends the words to the lower third. The scene glides there over a second or two (new lines take the
        // new size; the lines on screen move with the camera).
        float tx = 0, ty = 0, tw = sw, th = sh;
        const float l = std::clamp(g_avoid[0], 0.0f, sw), t = std::clamp(g_avoid[1], 0.0f, sh), r = std::clamp(g_avoid[2], 0.0f, sw), b = std::clamp(g_avoid[3], 0.0f, sh);
        if (r > l && b > t && (r - l) * (b - t) > sw * sh * 0.12f) {
            struct Band { float x, y, w, h; } best{0, sh * 0.64f, sw, sh * 0.36f};
            float bestA = 0;
            Band c[4] = {{0, 0, l, sh}, {r, 0, sw - r, sh}, {0, 0, sw, t}, {0, b, sw, sh - b}};
            for (int k = 0; k < 4; k++) {
                bool ok = k < 2 ? c[k].w >= sw * 0.26f : c[k].h >= sh * 0.22f;
                if (ok && c[k].w * c[k].h > bestA) { bestA = c[k].w * c[k].h; best = c[k]; }
            }
            tx = best.x; ty = best.y; tw = best.w; th = best.h;
        }
        static float ex = -1, ey, ew, eh;
        if (ex < 0) { ex = tx; ey = ty; ew = tw; eh = th; }
        float k = 1 - std::exp(-dt * 1.6f);
        ex += (tx - ex) * k; ey += (ty - ey) * k; ew += (tw - ew) * k; eh += (th - eh) * k;
        W = std::max(ew, sw * 0.2f); H = std::max(eh, sh * 0.15f); S.sceneX = ex; S.sceneY = ey;
    }
    else { W = sw; H = sh; S.sceneX = 0; S.sceneY = 0; }

    // track changes and lyrics
    S.np = demo::Active() ? demo::Playing() : media::Snapshot();
    if (S.np.valid && S.np.trackId != S.track) {
        S.track = S.np.trackId; S.hasLyrics = false; S.ly = Lyrics{}; S.idx = -99;
        LOG("now playing: %s - %s (%.0f s, %s)", Narrow(S.np.artist).c_str(), Narrow(S.np.title).c_str(), S.np.duration, S.np.playing ? "playing" : "paused");
        for (auto& l : S.lines) Retire(l, now, XDissolve, 0.4f);
        S.decided = false; S.audio = {}; S.lastComp = S.lastComp2 = S.lastEn = S.lastEn2 = -1;
        S.idHash = HashStr(LowerW(S.np.artist + L"|" + S.np.title));
        S.kickCount = ms.kicks; S.dropCount = ms.drops;   // counts so far belong to before this track: only new ones are events
        S.lyricUntil = now; S.leadBar = -1; S.leadTarget = 0;
        if (demo::Active()) {
            S.ly = demo::Song(); S.hasLyrics = true;
            // OVERCAST_DEMO_DELIVERY=miss: nothing at first, plain lyrics with guessed times 1.5 s later;
            // =upgrade: line-level timing first, word timing arriving as an upgrade in the middle of the first verse line
            wchar_t dv[16] = L""; GetEnvironmentVariableW(L"OVERCAST_DEMO_DELIVERY", dv, 16);
            if (!wcscmp(dv, L"miss") || !wcscmp(dv, L"upgrade")) {
                Lyrics coarse = S.ly; coarse.wordSynced = false; coarse.upgrade = false;
                for (auto& L : coarse.lines) {
                    // even spacing across the line, the way a line-level source gets displayed
                    double span = L.words.size() > 1 ? L.words.back().t - L.words.front().t : 0;
                    for (size_t i = 0; i < L.words.size(); i++) { L.words[i].t = L.t + span * i / std::max<size_t>(1, L.words.size() - 1); L.words[i].timed = false; }
                }
                if (!wcscmp(dv, L"miss")) { coarse.estimated = true; S.ly = Lyrics{}; S.hasLyrics = false; S.demoDeliver = coarse; S.demoDeliverAt = now + 1.5; }
                else { S.demoDeliver = S.ly; S.demoDeliver.upgrade = true; S.demoDeliver.revision = 1; S.ly = coarse; S.demoDeliverAt = now + (9.0 - demo::Position()); }
                LOG("demo delivery: %s", Narrow(dv).c_str());
            }
            // the demo song's synthetic cover feeds the palette and the profile like a real one would
            std::vector<uint8_t> px; int aw = 0, ah = 0;
            if (demo::ArtPixels(px, aw, ah)) {
                S.artP = kstyle::AnalyzeArt(px.data(), aw, ah, aw * 4);
                S.art.Reset(); S.artBlur.Reset(); S.artId = S.np.artId;
                S.art = MakeArtBitmap(px.data(), aw, ah, aw * 4);
            }
        }
        else if (!S.np.title.empty()) lyrics::Request(S.track, S.np.title, S.np.artist, S.np.album, S.np.duration);
    }
    if (g_artNoBitmap && !S.art) { g_artNoBitmap = false; S.artId = 0; }   // look-only mode consumed the cover without a bitmap
    // a new cover, or the same one again when paper white changed (its brightness is baked in at decode time)
    if (S.np.artId != S.artId || std::fabs(g_pw - g_artPw) > 0.01f * std::max(g_artPw, 0.1f)) {
        S.artId = S.np.artId; g_artPw = g_pw;
        LoadArt(S.np.art ? *S.np.art : std::vector<uint8_t>{});
    }
    bool newArt = PollArt(true);
    PollCover();
    if (newArt && S.lastComp < 0 && S.decided) S.decided = false;   // cover arrived during intro: let art inform the song's direction!
    Lyrics got;
    bool have = lyrics::Take(S.track, got);
    if (!have && demo::Active() && S.demoDeliverAt > 0 && now >= S.demoDeliverAt) { got = S.demoDeliver; have = true; S.demoDeliverAt = 0; }
    if (have) {
        LOG("lyrics: %s, %zu lines%s%s", Narrow(lyrics::Status()).c_str(), got.lines.size(), got.upgrade ? " (upgrade)" : "", got.estimated ? " (estimated times)" : "");
        int keep = -99;
        if (got.upgrade && S.hasLyrics && S.idx >= 0 && S.idx < (int)S.ly.lines.size()) {
            // better lyrics arrived while a line is on screen: find the same line in the new set and carry on
            // from there, so nothing replays or jumps
            const Line& cur = S.ly.lines[S.idx];
            float best = 1e9f;
            for (int i = 0; i < (int)got.lines.size(); i++) {
                float d = (float)std::fabs(got.lines[i].t - cur.t) + (LowerW(got.lines[i].text) == LowerW(cur.text) ? 0.0f : 4.0f);
                if (d < best) { best = d; keep = i; }
            }
            if (best > 8) keep = -99;
            // word timing arrived for the line on screen: its words that have not lit yet take the real times, in
            // place (same layout, nothing moves); words already lit stay lit
            if (keep >= 0) {
                double posNow = demo::Active() ? demo::Position() : S.np.Position(now) + set.offset + (set.autoSync ? sync::Offset() : 0.0);
                const Line& nl = got.lines[keep];
                for (auto& L : S.lines) {
                    if (L.index != S.idx || L.retireAt < 1e17 || L.kind) continue;
                    int words = 0; for (auto& it : L.items) if (it.role != RLabel && it.role != RAdlib) words++;
                    if (words != (int)nl.words.size()) break;   // different tokens: keep the old timing for this line
                    int upd = 0;
                    for (auto& it : L.items) {
                        if (it.role == RLabel || it.role == RAdlib || it.word < 0 || it.word >= (int)nl.words.size() || it.t <= now) continue;
                        double nt = std::max(now + 0.02, now + (nl.words[it.word].t - posNow));
                        double ne = it.word + 1 < (int)nl.words.size() ? now + (nl.words[it.word + 1].t - posNow) : nt + 0.6;
                        if (!it.early && it.appear > now) it.appear = nt - (it.enter == ESlam || it.enter >= ESpin ? 0.0 : 0.08);
                        it.t = nt; it.tEnd = std::max(nt + 0.12, ne); upd++;
                    }
                    L.sungEnd = 0; for (auto& it : L.items) L.sungEnd = std::max(L.sungEnd, it.t);
                    LOG("lyrics upgrade: %d words of the line on screen retimed in place", upd);
                }
            }
        }
        // a miss first ("no synced lyrics") and lyrics a moment later are both fine: whatever arrives is shown
        S.ly = got; S.hasLyrics = !got.lines.empty(); S.idx = keep;
        if (S.hasLyrics && S.decided && !got.upgrade && S.lastComp < 0) S.decided = false;   // no line sung yet: the real text may still pick the direction
    }
    // the song's direction: decided once the lyrics are in (they arrive within a fraction of a second) and the intro
    // has been heard for a moment, or right away for a title card; changing the style setting re-decides
    if (S.np.valid && S.np.playing) kstyle::Listen(S.audio, ms, dt);
    if (S.decided && (g_set.look != S.lastForced || std::fabs(g_set.variety - S.lastVariety) > 0.01f)) Decide(set, "setting changed", false);
    else if (S.decided && g_set.fontMatch != S.lastFontMatch) ApplyFonts();
    // palette eases toward the cover's colours as the direction grades them
    Pal target = StylePal(set);
    {
        // the section of the line that is live grades the palette (see GradeSec); the ease below makes it a glide of about half a second
        int sec = KVerse, num = 1;
        for (auto& l : S.lines) if (l.kind == 0 && l.retireAt > 1e17) { sec = l.sec; num = l.num; }
        target = GradeSec(target, sec, sec == KChorus ? num : 1);
    }
    auto ease = [&](C3& c, C3 t) { c.r = Approach(c.r, t.r, 6, dt); c.g = Approach(c.g, t.g, 6, dt); c.b = Approach(c.b, t.b, 6, dt); };
    if (S.prevNow == 0) S.pal = target;
    ease(S.pal.a, target.a); ease(S.pal.b, target.b); ease(S.pal.paper, target.paper);
    {
        // settings changed by hand apply now: colours snap, and the line on screen is laid out again
        static LyricSettings last; static bool init = false;
        bool colour = init && (last.autoAccent != set.autoAccent || last.accent[0] != set.accent[0] || last.accent[1] != set.accent[1] || last.accent[2] != set.accent[2] || last.look != set.look);
        bool layout = init && (last.scale != set.scale || last.area != set.area || last.layout != set.layout || last.themeSet != set.themeSet ||
                               last.look != set.look || last.background != set.background || last.choreo != set.choreo || last.translation != set.translation ||
                               std::fabs(last.variety - set.variety) > 0.01f);
        if (colour) S.pal = target;
        if (layout && S.hasLyrics && S.idx >= 0) {
            for (auto& l : S.lines) if (!l.isTitle) Retire(l, now, XDissolve, 0.12f);
            S.idx = -100;
        }
        last = set; init = true;
    }
    S.status = demo::Active() ? std::wstring(L"demo song") : lyrics::Status();
    if (S.dec.st.name[0]) S.status += L" | now showing: " + Widen(S.dec.st.name) + (g_set.look > 0 ? L" (chosen)" : L" (follows the song)");

    if (set.autoSync) sync::Update(S.ly, S.track, S.np, now);
    // the song's fingerprint: a player that gives no position (or a wrong one, after a seek it never reported) gets it
    // from matching what is heard against what was heard at known positions before
    if (!demo::Active()) {
        songprint::Update(S.np, now);
        double fp; float fc;
        if (S.np.valid && S.np.playing && songprint::Fix(now, fp, fc)) {
            double cur = S.np.Position(now);
            // only where the player is silent: no position at all, or none reported for 30 s while the sound says the
            // clock is far off (a seek the player never told anyone about). A fresh report always wins.
            bool stale = now - S.np.positionAt > 30.0;
            bool overrule = !S.np.located || (stale && songprint::Agreement() >= 2 && fc > 0.5f && std::fabs(fp - cur) > 4.0);
            if (overrule) {
                static double lastLog = -100;
                if (now - lastLog > 10) { LOG("songprint: position %.1f s (player says %.1f, %s), conf %.2f", fp, cur, S.np.located ? "overruled" : "unknown", fc); lastLog = now; }
                S.np.position = fp; S.np.positionAt = now; S.np.located = true;
                songprint::Overruled(now);
            }
        }
    }
    double pos = S.np.Position(now) + set.offset + (set.autoSync ? sync::Offset() : 0.0);
    if (demo::Active()) pos = demo::Position();
    bool playing = S.np.valid && S.np.playing;

    // a seek (the song position jumped instead of running on): the lines on screen belong to the old place in the
    // song. Clear them fast and rebuild the line for the new position at once, words timed from the new position.
    if (S.hasLyrics && playing && S.lastPos > -1e8) {
        double expect = S.lastPos + (now - S.lastPosAt);
        if (std::fabs(pos - expect) > 0.6) {
            LOG("lyrics: seek %.1f s -> %.1f s", expect, pos);
            for (auto& l : S.lines) if (!l.isTitle) Retire(l, now, XDissolve, 0.15f);
            S.pend.clear();
            S.idx = -100;   // forces the line for the new position to be built below
        }
    }
    S.lastPos = playing ? pos : -1e9;
    S.lastPosAt = now;

    // ---- the music's beat grid and shape for this frame (GridBeat, BeatAt and everything that follows the build, breakdown, drop)
    {
        float rk = set.react * 1.35f;
        bool want = playing && ms.beatPeriod > 0.2 && ms.beatPeriod < 1.6 && ms.beatConf >= (g_grid.on ? 0.4f : 0.5f);   // a little hysteresis: no flicker around 0.5
        g_grid.on = want; g_grid.prev = ms.nextBeatAt - ms.beatPeriod; g_grid.period = ms.beatPeriod > 0 ? ms.beatPeriod : 0.5; g_grid.idx = ms.beatIndex; g_grid.bars = ms.barConf >= 0.5f;
        float bpm = ms.beatPeriod > 0 ? (float)(60.0 / ms.beatPeriod) : ms.bpm;
        // hardness: loud, busy and fast is hard; a ballad is soft. Remapped so the usual range spreads over 0..1
        float hard = Clamp01((0.5f * S.energy + 0.3f * S.mood + 0.2f * Smooth(80, 175, bpm) - 0.15f) / 0.7f);
        g_hard = Approach(g_hard, hard, 1.5f, dt);
        g_amp = Lerp(0.45f, 1.3f, g_hard) * (0.7f + 0.3f * std::min(1.3f, St().camAmt));
        float bt = playing ? ms.build * (0.6f + 0.4f * g_hard) * rk : 0, ct = playing ? ms.breakdown * (1 - Clamp01(ms.build * 2)) * rk : 0;
        g_build = bt > g_build ? Approach(g_build, bt, 12, dt) : Approach(g_build, bt, 5, dt);   // up fast, and down fast right after a drop
        g_calm = Approach(g_calm, ct, 2.0f, dt);
        float du = (float)(now - S.dropAt);
        g_spread = -0.035f * std::pow(g_build, 1.2f) + 0.05f * g_calm + (du >= 0 && du < 2 ? 0.11f * std::exp(-du * 4.5f) * rk * (0.5f + 0.5f * g_hard) : 0.0f);
        // which accent leads: rotates on bar boundaries (every 4 bars in loud parts, every 8 in quiet ones), never mid-bar
        if (g_grid.on && g_grid.bars && !Restrained()) {
            int bar = (g_grid.idx - 1 + (int)std::floor((now - g_grid.prev) / g_grid.period)) >> 2;
            if (bar != S.leadBar) { S.leadBar = bar; S.leadTarget = (bar / (g_hard > 0.55f ? 4 : 8)) & 1; }
            g_lead = Approach(g_lead, (float)S.leadTarget, 14, dt);
        } else g_lead = Approach(g_lead, 0.0f, 1.5f, dt);
    }

    // which line is current (switch a little early so the camera arrives on the first word)
    int want = -1;
    // unknown position, or plain text with guessed times (lines spread evenly over the song, which has nothing to do
    // with when they are sung): no line, the title card shows
    if (S.hasLyrics && playing && S.np.located && !S.ly.estimated) {
        // The switch comes early enough to read the line before it is sung, but never before the line on screen has
        // been sung out: after a long pause up to 0.6 s ahead, in fast rap barely 0.12 s.
        auto leadFor = [&](int i) {
            const Line& L = S.ly.lines[i];
            if (i == 0 || L.inst || L.text.empty()) return 0.42;
            const Line& P = S.ly.lines[i - 1];
            if (P.inst || P.text.empty()) return 0.6;
            bool timed = !P.words.empty() && P.words.back().timed;
            if (!timed) return 0.42;
            double prevEnd = P.words.back().t + 0.22;   // the last word's onset plus a short syllable
            return std::clamp((L.t - prevEnd) * 0.5, 0.12, 0.6);
        };
        for (int i = 0; i < (int)S.ly.lines.size(); i++) if (S.ly.lines[i].t <= pos + leadFor(i)) want = i; else break;
    } else if (S.hasLyrics && playing && S.np.located && S.ly.estimated) {
        want = EstimatedLine(pos, ms, now);
        if (want >= 0 && want != S.idx) S.estShift = S.ly.lines[want].t - pos - 0.15;   // the line is "sung" from now
    }
    const double lpos = S.ly.estimated ? pos + S.estShift : pos;   // song time on the lines' own clock
    // a long pause after a line (a solo, a bridge): once its words are sung, let it go instead of holding it for 20 s
    if (S.hasLyrics && playing && want >= 0 && want == S.idx && S.gapGone != want) {
        const Line& L = S.ly.lines[want];
        double nextT = want + 1 < (int)S.ly.lines.size() ? S.ly.lines[want + 1].t : 1e9;
        double lastW = !L.words.empty() ? L.words.back().t : L.t + 0.3 * std::max<size_t>(1, lyrics::Tokenize(L.text).size());
        if (!L.inst && !L.text.empty() && nextT - L.t > 9 && lpos > lastW + 4.0 && nextT - lpos > 3.0) {
            for (auto& l : S.lines) if (!l.isTitle) Retire(l, now, XDissolve, 0.8f);
            S.gapGone = want;
        }
    }
    if (S.hasLyrics && playing && want != S.idx) {
        S.idx = want;
        if (want < 0) { for (auto& l : S.lines) if (!l.isTitle) Retire(l, now, XDissolve, 0.4f); }
        else {
            const Line& L = S.ly.lines[want];
            const Line* next = want + 1 < (int)S.ly.lines.size() ? &S.ly.lines[want + 1] : nullptr;
            // (diagnosis) how the line's arrival compares with when it is sung: lead = shown before its first word
            LOG("lyrics: line %d at song %.2f s, lead %+.2f s, sync %+.2f s (conf %.2f)", want, lpos, L.t - lpos, sync::Offset(), sync::Confidence());
            double dur = next ? next->t - L.t : 0;
            double t0 = now + (L.t - lpos);
            g_words.clear(); g_wt.clear(); g_wEnd.clear();
            if (L.inst || L.text.empty()) {
                g_words = {S.np.title.empty() ? L"instrumental" : S.np.title};
                if (!S.np.artist.empty()) g_words.push_back(S.np.artist);
                for (size_t i = 0; i < g_words.size(); i++) { g_wt.push_back(now + 0.3 + i * 0.25); g_wEnd.push_back(now + 2); }
                if (!S.decided) Decide(set, "intro", true);
                Show(&L, want, now, t0, dur, next, 1);
            } else {
                for (auto& w : L.words) { g_words.push_back(w.text); g_wt.push_back(now + (w.t - lpos)); }
                if (g_words.empty()) {
                    // line timing only: spread the words over the time the line is likely sung, each by its length
                    // (a long word takes longer than "a"), instead of a fixed 0.3 s apiece
                    g_words = lyrics::Tokenize(L.text);
                    std::vector<double> wgt;
                    double sum = 0;
                    for (auto& w : g_words) { double k = 0.6 + std::min<size_t>(w.size(), 12) * 0.18; wgt.push_back(k); sum += k; }
                    double span = std::min(dur > 0 ? dur * 0.8 : 1e9, g_words.size() * 0.42);
                    span = std::max(span, std::min(dur > 0 ? dur * 0.8 : 1e9, g_words.size() * 0.18));
                    double at = t0;
                    for (size_t i = 0; i < g_words.size(); i++) { g_wt.push_back(at); at += span * wgt[i] / std::max(sum, 1e-6); }
                }
                double lineEnd = next ? now + (next->t - lpos) : g_wt.back() + 1.5;
                for (size_t i = 0; i < g_wt.size(); i++) g_wEnd.push_back(i + 1 < g_wt.size() ? g_wt[i + 1] : std::max(g_wt[i] + 0.4, std::min(lineEnd, g_wt[i] + 1.4)));
                if (!S.decided) Decide(set, "first line", false);
                Show(&L, want, now, t0, dur, next, 0);
            }
        }
    }
    // (lines on their way out stay in the list for 2.5 s; waiting for them left the screen empty that long)
    bool noneLive = std::none_of(S.lines.begin(), S.lines.end(), [](const LineC& l) { return l.retireAt > 1e17; });
    if (playing && noneLive && !S.np.title.empty() && (S.hasLyrics ? S.idx == -1 : S.idx == -99)) {
        // title card while lyrics load, when there are none, and through the intro before the first line
        g_words = {S.np.title}; if (!S.np.artist.empty()) g_words.push_back(S.np.artist);
        g_wt.assign(g_words.size(), now + 0.2); g_wEnd.assign(g_words.size(), now + 2);
        if (!S.decided) Decide(set, "title card", true);
        Show(nullptr, -1, now, now, 0, nullptr, 2); S.idx = -1;
    }

    // beat events: kicks punch the camera, drops get their moment
    // only an increase is a new event; a counter that goes down (a reset) is just followed silently
    if (ms.kicks > S.kickCount && !g_grid.on) S.kicks[S.kickI++ % 8] = {now, ms.kick * (0.4f + S.mood)};   // with a grid the beat is predicted instead (GridBeat)
    S.kickCount = ms.kicks;
    if (ms.drops < S.dropCount) S.dropCount = ms.drops;
    if (ms.drops > S.dropCount) {
        S.dropCount = ms.drops;
        if (now - S.dropAt > 1.0) S.dropAt = now;
    }
    // heroes that slam in hit like a drum: flash, split, punch; drop lines throw rings
    for (auto& L : S.lines) for (auto& it : L.items) {
        // a chorus hero in a style without ghost copies leaves one echo that sinks into the depth when it lights
        if (it.role == RHero && L.chorus && !St().echoes && L.retireAt > 1e17 && it.alpha > 0 && it.t > std::max(S.prevNow, now - 0.1) && it.t <= now) {
            float k = it.fs / 100;
            S.echoes.push_back({it.g, Mat::Scale(k, k) * Mat::Rotation(it.rot) * Mat::Translation(it.x, it.y) * LineM(L, it.t), it.t, 2});
        }
        if (it.role == RHero && it.enter == ESlam && it.t > std::max(S.prevNow, now - 0.1) && it.t <= now) {
            S.hitAt = it.t; S.hitStr = L.drop ? 1.0f : 0.55f;
            S.kicks[S.kickI++ % 8] = {it.t, 0.8f};
            if (L.drop) {
                float k = it.fs / 100;
                auto wp = LineM(L, it.t).TransformPoint({it.x, it.y});
                for (int r = 0; r < 2; r++) {
                    S.rings.push_back({it.g, Mat::Scale(k, k) * Mat::Rotation(it.rot) * Mat::Translation(it.x, it.y) * LineM(L, it.t), it.t + 0.15 + r * 0.14, it.slot});
                    Emit(lyricev::Kind::Ring, it.t + 0.15 + r * 0.14, wp.x, wp.y, r ? 0.6f : 0.9f, 0.6f, r, L.sec);
                }
            }
        }
    }
    // events: each word as it lights (same clock as the sweep), word effects, glitches. The window never reaches
    // further back than 0.1 s, so words jumped over by a seek stay silent.
    if (playing) {
        double from = std::max(S.prevNow, now - 0.1);
        for (auto& L : S.lines) {
            if (L.isBreak || L.isTitle) continue;
            float heroFs = 1; for (auto& it : L.items) if (it.role == RHero) heroFs = std::max(heroFs, it.fs);
            for (auto& it : L.items) {
                if (it.role == RLabel || it.alpha <= 0) continue;
                auto wp = LineM(L, it.t).TransformPoint({it.x, it.y});
                if (it.t > from && it.t <= now) {
                    float sweep = (float)std::clamp((it.tEnd - it.t) * 0.85, 0.12, 0.9);
                    if (it.role == RHero) Emit(lyricev::Kind::HeroOn, it.t, wp.x, wp.y, L.drop ? 1.0f : 0.55f + 0.45f * S.energy, sweep, it.enter, L.sec);
                    else Emit(lyricev::Kind::WordOn, it.t, wp.x, wp.y, it.role == RAdlib ? 0.3f : (0.25f + 0.6f * Clamp01(it.fs / heroFs)) * (0.6f + 0.4f * S.energy), sweep, it.enter, L.sec);
                    if (it.fx) Emit(lyricev::Kind::WordFx, it.t, wp.x, wp.y, 0.4f + 0.5f * Clamp01(it.fs / heroFs), 0.8f, it.fx, L.sec);
                }
                if (it.enter == EGlitch && it.appear > from && it.appear <= now) Emit(lyricev::Kind::Glitch, it.appear, wp.x, wp.y, 0.7f, 0.3f, 0, L.sec);
                // a big hero word is coming: tell listeners how long until it lights, once, 0.8-1.2 s ahead. If the
                // chance has passed (line built late, or a seek) it is skipped rather than sent with a wrong lead
                if (!it.soonDone && it.role == RHero && (L.chorus || L.drop) && !S.est && L.retireAt > 1e17) {
                    double left = it.t - now;
                    if (left <= 1.2 && left >= 0.8) { it.soonDone = true; Emit(lyricev::Kind::HeroSoon, now, wp.x, wp.y, L.drop ? 1.0f : 0.55f + 0.45f * S.energy, (float)left, it.enter, L.sec, it.t); }
                    else if (left < 0.8) it.soonDone = true;
                }
            }
        }
        if (S.dropAt != S.dropEvAt) { S.dropEvAt = S.dropAt; Cam dc = CamBase(S.dropAt); Emit(lyricev::Kind::Drop, S.dropAt, dc.x, dc.y, 1.0f, 1.5f, 0, 2); }
        // queued events whose moment has come
        for (size_t i = 0; i < S.pend.size();) { if (S.pend[i].at <= now) { SendEv(S.pend[i].e); S.pend.erase(S.pend.begin() + i); } else i++; }
    } else S.pend.clear();
    S.prevNow = now;
    {
        // beat values for this frame, shared by every word: the kick punch (bump, colour lean) and the drop's a/b swap
        float rk = g_set.react * 1.35f, du2 = (float)(now - S.dropAt);
        g_pr = !playing ? 0.0f : Clamp01(std::max(0.0f, BeatAt(now)));
        g_swap = Restrained() || g_set.react <= 0 || du2 < 0 || du2 > 2.4f ? 0.0f : Smooth(0, 0.08f, du2) * (1 - Smooth(1.6f, 2.4f, du2)) * std::min(1.0f, rk);
    }
    S.lines.erase(std::remove_if(S.lines.begin(), S.lines.end(), [&](const LineC& l) { return now - l.retireAt > 2.5; }), S.lines.end());
    S.echoes.erase(std::remove_if(S.echoes.begin(), S.echoes.end(), [&](const Echo& e) { return now - e.t0 > 1.7; }), S.echoes.end());
    S.rings.erase(std::remove_if(S.rings.begin(), S.rings.end(), [&](const Ring& r) { return now - r.t0 > 0.8; }), S.rings.end());

    // lyric-free visuals: wait until no sung line has had anything left to sing for 2 s, fade out before the next one is due
    {
        double until = S.lyricUntil;
        for (auto& l : S.lines) if (l.kind == 0 && l.retireAt > 1e17) for (auto& it : l.items) if (it.role != RLabel) until = std::max(until, it.tEnd);
        S.lyricUntil = until;
        float target = playing && now > until + 2.0 ? 1.0f : 0.0f;
        if (target > 0 && S.hasLyrics) {
            int ni = std::max(0, S.idx + 1);
            while (ni < (int)S.ly.lines.size() && (S.ly.lines[ni].inst || S.ly.lines[ni].text.empty())) ni++;
            if (ni < (int)S.ly.lines.size()) target *= Smooth(0.15f, 1.1f, (float)(S.ly.lines[ni].t - pos));
        }
        g_idle = target > g_idle ? Approach(g_idle, target, 1.6f, dt) : Approach(g_idle, target, 9.0f, dt);
        if (g_idle < 0.004f) g_idle = 0;
    }

    // global light: flashes and chromatic split decay quickly
    float du = (float)(now - S.dropAt), hu = (float)(now - S.hitAt), rkf = std::min(1.0f, g_set.react * 1.35f);
    float flash = std::max(du >= 0 ? std::exp(-du * 3.5f) : 0.0f, hu >= 0 ? S.hitStr * std::exp(-hu * 7) : 0.0f) * rkf;
    flash = std::min(1.0f, flash + g_pr * 0.15f);   // the beat's own small flash
    float glitch = 0;
    for (auto& L : S.lines) for (auto& it : L.items) if (it.enter == EGlitch && now >= it.appear && now - it.appear < 0.3) glitch = 0.6f;
    float tear = du >= 0 && du < 0.5f ? std::exp(-du * 13) * rkf : 0.0f;   // the drop's RGB split and scan tear
    float chroma = std::min(1.0f, flash * 0.9f + glitch + Punch(now) * 0.12f * g_set.react + g_pr * 0.12f + tear * 0.7f + g_build * g_build * 0.35f) * St().chroma;
    chroma = std::min(1.0f, chroma + St().chromaBase * (0.6f + 0.4f * Clamp01(S.energy * 1.5f)));   // the look's own constant fringe

    // ---- draw
    g_freeze = true; g_freezeT = now;
    EmitShatter(now, dt);
    bool post = kpost::Prepare(g_text.Output());
    bool idle = !playing || !S.np.valid;
    bool hasInfo = g_set.showInfo && S.np.valid && !S.np.title.empty() && InfoAlpha(now) > 0.001f;
    // Skip all D2D + 10 bloom/composite passes when paused with idle clock, background and info off!
    if (idle && !set.idleClock && g_set.background == 0 && !hasInfo) {
        if (post) kpost::ClearOut();
        g_freeze = false;
        return false;
    }
    kpost::TimerBegin();
    if (post) {
        // Draw the fullscreen background into the BACK layer (half-res) so FrontSrv() stays strictly sharp letters!
        // That way ly.background > 0 never turns 100% of the screen into a solid rain/snow collider.
        g_text.SetTarget(kpost::Back());
        g_text.Begin();
        if (g_set.background > 0) DrawBackground(sw * 0.5f, sh * 0.5f, ms);
        if (!idle) DrawBack(now);
        g_text.End();
        g_text.SetTarget(kpost::Front());
    }
    g_text.Begin();
    if (!post && g_set.background > 0) DrawBackground(sw, sh, ms);
    if (idle && set.idleClock) DrawClock(sw, sh);
    else if (!idle) {
        DrawIdle(now);
        DrawShock(now);
        for (auto& L : S.lines) DrawLine(L, now);
        DrawRings(now);
    }
    DrawInfo(sw, sh, now);
    g_text.End();
    bool motion = post && !idle && g_set.letterBlur > 0.01f;
    if (motion) {
        if (ID2D1Bitmap1* vb = kpost::Vel()) {
            g_text.SetTarget(vb);
            g_text.Begin();
            for (auto& L : S.lines) for (auto& it : L.items) DrawVelItem(L, it, now);
            g_text.End();
            g_text.SetTarget(kpost::Front());
        } else motion = false;
    }
    static const bool noPost = GetEnvironmentVariableW(L"OVERCAST_NOPOST", nullptr, 0) > 0;
    if (post && !noPost) {
        kpost::Params p;
        p.pw = g_pw; p.glow = set.glow * 1.3f * St().glow; p.chroma = chroma; p.flash = flash; p.shadow = St().shadow; p.time = (float)now; p.scan = St().scan;
        p.grain = St().grain;
        // light on the type: streaks on hard hits (the bar's first beat most), heat shimmer in a build, scan tear on a drop, an afterglow
        float gl = (0.3f + 0.7f * Clamp01(St().glow)) * std::min(1.0f, set.glow), hitG = g_grid.on ? std::max(0.0f, GridBeat(now)) : 0.0f;
        const float sinceHero = (float)(now - S.hitAt);
        const float heroHit = sinceHero >= 0 && sinceHero < 1.5f ? std::exp(-sinceHero * 4.5f) * S.hitStr : 0.0f;
        p.streak = Clamp01(hitG * hitG * 0.9f + flash * 0.6f + g_build * 0.15f + heroHit * St().streak * 1.4f + St().streak * 0.15f) * gl;
        p.heat = std::pow(g_build, 1.2f) * (0.35f + 0.65f * Clamp01(St().camAmt));
        p.tear = std::min(1.0f, tear + glitch * 0.25f) * (St().chroma > 0.05f ? 1.0f : 0.5f);
        p.trail = (0.12f + 0.3f * g_hard) * Clamp01(St().glow) * std::min(1.0f, set.glow); p.trailTau = 0.1f + 0.1f * g_hard; p.dt = dt;
        p.threshold = St().threshold;   // only light above paper white blooms: white type stays crisp, hot cores and accents glow
        p.motion = motion ? Clamp01(g_set.letterBlur) : 0;
        const float depthAmt = std::min(1.0f, g_set.depth3d + St().depth);
        p.depth = depthAmt > 0.01f ? depthAmt * sh * 0.022f : 0;
        if (p.depth > 0) {
            // small text stays flat: the song card, section labels, the translation line
            auto addFlat = [&](float x0, float y0, float x1, float y1) {
                if (p.flatN >= 6) return;
                float* r = p.flat[p.flatN++]; r[0] = x0 / sw; r[1] = y0 / sh; r[2] = x1 / sw; r[3] = y1 / sh;
            };
            if (hasInfo) { float s = (sh / 1080.0f) * std::clamp(g_set.scale, 0.75f, 1.35f); addFlat(sw * 0.03f - 6, sh * 0.935f - 52 * s, sw * 0.03f + 340 * s, sh * 0.935f + 6); }
            auto addGlyphBox = [&](const Glyphs& g, const Mat& m) {
                float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f;
                for (int k = 0; k < 4; k++) { auto q = m.TransformPoint({k & 1 ? g.ink.right : g.ink.left, k & 2 ? g.ink.bottom : g.ink.top}); x0 = std::min(x0, q.x); x1 = std::max(x1, q.x); y0 = std::min(y0, q.y); y1 = std::max(y1, q.y); }
                addFlat(x0 - 4, y0 - 4, x1 + 4, y1 + 4);
            };
            for (auto& L : S.lines) {
                for (auto& it : L.items) if (it.role == RLabel) { float op; addGlyphBox(it.g, GlyphM(L, it, -1, now, op)); }
                if (!L.trans.empty()) {
                    const Glyphs& g = G(L.trans, Face::Light);
                    if (g.geo) {
                        float k = std::min(L.transFs / 100, W * 0.8f / std::max(1.0f, g.w));
                        float x = (L.bx0 + L.bx1) / 2 - (g.ink.left + g.ink.right) / 2 * k, y = L.by1 + H * 0.045f + g.h * k * 0.5f;
                        addGlyphBox(g, Mat::Scale(k, k) * Mat::Translation(x, y) * LineM(L, now) * View(now, 1.0f));
                    }
                }
            }
            p.boltFlash = g_sky.Flash(g_sky.time); p.boltX = g_sky.strike.x;
        }
        kpost::Run(p);
        g_bloomLive = true;
    }
    kpost::TimerEnd();
    g_freeze = false;
    // test aid: OVERCAST_LYRICS_DUMP="dir|background.png|first|every|count" saves the bare lyric layer in demo runs
    if (demo::Active() && post) {
        static std::wstring dumpDir, dumpBg; static double dumpNext = -1, dumpEvery = 1; static int dumpLeft = 0, dumpN = 0; static std::vector<double> dumpAt;
        static bool parsed = false;
        if (!parsed) {
            parsed = true; wchar_t b[1024];
            if (GetEnvironmentVariableW(L"OVERCAST_LYRICS_DUMP", b, 1024) > 0) {
                std::wstring s = b, parts[5]; int k = 0; for (wchar_t ch : s) { if (ch == L'|' && k < 4) k++; else parts[k] += ch; }
                dumpDir = parts[0]; dumpBg = parts[1]; dumpNext = _wtof(parts[2].c_str()); dumpEvery = _wtof(parts[3].c_str()); dumpLeft = _wtoi(parts[4].c_str());
                // or an explicit list of times: "dir|bg|t1,t2,t3"
                if (parts[2].find(L',') != std::wstring::npos) { size_t a = 0; while (a < parts[2].size()) { size_t b = parts[2].find(L',', a); if (b == std::wstring::npos) b = parts[2].size(); dumpAt.push_back(_wtof(parts[2].substr(a, b - a).c_str())); a = b + 1; } dumpNext = dumpAt[0]; dumpLeft = (int)dumpAt.size(); }
            }
        }
        // every <= 0: frame mode. Every rendered frame (every Nth when every = -N) from `first` on is dumped, counted in
        // frames and not by float time, so the fixed 1/60 s demo step gives exactly one file per frame, none doubled or missing.
        static int dumpFrameNo = 0; static bool dumpStarted = false;
        if (dumpLeft > 0 && dumpEvery <= 0) {
            if (!dumpStarted && now - 1000 >= dumpNext - 1e-6) { dumpStarted = true; dumpFrameNo = 0; }
            if (dumpStarted) {
                int stride = std::max(1, (int)std::lround(-dumpEvery));
                if (dumpFrameNo++ % stride == 0) {
                    wchar_t p[64]; swprintf_s(p, L"\\l_%05d.png", dumpN++);
                    kpost::Dump(dumpDir + p, dumpBg, g_pw);
                    dumpLeft--;
                }
            }
        } else
        if (dumpLeft > 0 && now - 1000 >= dumpNext) {
            wchar_t p[64]; swprintf_s(p, L"\\l_%03d.png", dumpN++);
            kpost::Dump(dumpDir + p, dumpBg, g_pw);
            dumpLeft--; dumpNext = dumpAt.empty() ? dumpNext + dumpEvery : dumpN < (int)dumpAt.size() ? dumpAt[dumpN] : 1e18;
        }
    }

    // ---- frame time of the lyric layer
    double cpu = (NowSeconds() - cpu0) * 1000;
    // samples go into fixed arrays; median and p95 are reported because the GPU clock also counts other
    // programs' work that gets scheduled in between (games, other overlays)
    static float cpuS[2048], gpuS[2048];
    S.cpuSum += cpu; S.cpuMax = std::max(S.cpuMax, cpu); if (S.cpuN < 2048) cpuS[S.cpuN] = (float)cpu; S.cpuN++;
    float gms;
    while (kpost::TakeGpuMs(gms)) { S.gpuSum += gms; S.gpuMax = std::max(S.gpuMax, (double)gms); if (S.gpuN < 2048) gpuS[S.gpuN] = gms; S.gpuN++; }
    if (now - S.perfAt > (demo::Active() ? 10 : 120) && S.cpuN > 0) {
        auto pct = [](float* v, int n, float q) { n = std::min(n, 2048); if (!n) return 0.0f; int k = std::min(n - 1, (int)(q * n)); std::nth_element(v, v + k, v + n); return v[k]; };
        if (S.perfAt > 0)
            LOG("lyrics perf: cpu avg %.2f p95 %.2f worst %.2f ms | gpu min %.2f median %.2f p95 %.2f ms (%d frames, song %.0f s)", S.cpuSum / S.cpuN,
                pct(cpuS, S.cpuN, 0.95f), S.cpuMax, pct(gpuS, S.gpuN, 0.0f), pct(gpuS, S.gpuN, 0.5f), pct(gpuS, S.gpuN, 0.95f), S.cpuN, pos);
        S.perfAt = now; S.cpuSum = S.cpuMax = S.gpuSum = S.gpuMax = 0; S.cpuN = S.gpuN = 0;
    }
    return true;
}
}
