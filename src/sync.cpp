#include "sync.h"
#include "analyzer.h"
#include "common.h"
#include "miniaudio.h"
#include <map>
#include <mutex>
#include <thread>
#include <cstdio>

// How it works
// - The analyzer's vocal onset curve (a z-score every 10 ms, high where a sung syllable starts) is stored on the
//   *reported* song clock (where the player said it was when the sound played). The offset we want is the shift
//   that makes lyric line and word starts land on peaks of that curve.
// - Scoring a shift: add up the (slightly blurred) curve at every line and word start moved by that shift, lines
//   after a pause weighted more. Lyrics have uneven gaps, so the true shift lines many of them up at once; a shift
//   by one bar lines up almost as many (singing is rhythmic), which is why a lock needs a clear winner over the
//   runner-up, a second search a few seconds later that agrees, and at least four lines that were surely heard.
// - Prior: most clocks are off by little, and by what this song or app was off before (memory). Shifts far from
//   that expectation are penalised, so a one-bar look-alike next to the expected offset loses, and a correction
//   close to it is accepted on much less evidence (it is cheap if wrong) - this is what makes most locks fast.
// - Line-only lyrics: line starts plus weak syllable-placed word guesses, plus a coarse vocal-activity match
//   (busy voice where the lyrics say someone sings, quiet in their pauses) that does not repeat every bar.
// - Locked: a narrow search follows small drift; a wide search keeps checking that the lock is still the best
//   explanation and only moves it for a much better one (again confirmed twice).
// - The applied offset eases toward the target (never a jump); when the clock sits in a gap with nothing on screen
//   that would change, it moves straight there.
// - A jump in the player's clock above 0.3 s is a seek: evidence is dropped, the offset is kept (the player's latency
//   did not change). Smaller jumps are the player correcting itself: evidence and offset move with it, so the text
//   does not jump either.
namespace sync {
namespace {
constexpr double kGrid = 0.01;

template <class T> bool IsEstimated(const T& ly) {
    if constexpr (requires { ly.estimated; }) return (bool)ly.estimated;
    else return false;
}

struct Ev { double t; float w; bool line; };
struct On { double p; float s, a; };   // position on the player's clock, onset z-score, vocal activity
constexpr double kActLag = 0.33;       // the analyzer's activity is smoothed causally and runs this much late
constexpr double kMaskStep = 0.05;
struct Est { bool ok = false; double o = 0; float score = 0, second = 0, mean = 0, ratio = 0, z = 0, lineW = 0, sureW = 0; };

struct Tracker {
    uint32_t track = 0;
    uint64_t lySig = 0;
    std::vector<Ev> ev;
    std::vector<double> marks;      // every line and word start (for "is anything about to change on screen")
    float tol = 0.1f;
    bool estimated = false, wordSynced = false;
    std::vector<On> on;
    double covStart = -1e9;
    bool haveCov = false;
    std::vector<VocalFrame> take;
    std::vector<float> raw, env, sc, actG, asc;
    std::vector<int8_t> mask;       // lyric time, 50 ms steps: +1 someone sings, -1 a pause in the singing, 0 unknown
    float maskNeg = 1;              // pause weight so sung and pause time balance
    double target = 0, applied = 0;
    float conf = 0;
    bool locked = false;
    double nextEval = 0, nextWide = 0, lastNow = 0;
    double candO = 0; int candN = 0;    // fine tracking agreement
    static constexpr int kHist = 16;
    struct Seen { double at = 0, o = 0; } hist[kHist];   // recent wide-search winners
    int histN = 0;
    // clock
    bool havePrev = false, prevPlaying = false;
    double prevPos = 0, prevAt = 0, prevRate = 1;
    double ignoreBefore = -1e9;
    std::wstring app;
    uint32_t lyKeyHash = 0;         // hash of lyrics source + scale so an upgrade doesn't reuse the old source's offset
    double savedTarget = 1e9;
    double prior = 0, appPrior = 0, appSpread = 0;
    bool noAppPrior = false;   // after a manual re-sync: start from zero for the rest of this track
    int priorFrom = 0;
    double priorSpread = 0;              // 0 nothing known, 2 the app's usual delay, 3 this song before
    int appSlot = 0; bool appSlotSet = false;
} S;

// ---------------------------------------------------------------- memory (%APPDATA%\overcast\sync2.tsv)
struct Memory {
    std::mutex mu, saveMu;
    std::map<std::wstring, double> m;
    std::thread saver;
    bool loaded = false, enabled = true, dirty = false, disk = true;
    double nextSave = 0;
    ~Memory() { if (saver.joinable()) saver.join(); }
} M;

// (sync.tsv, the first version, is left alone: it holds offsets learned from a player without a timeline)
std::wstring MemPath() { return AppDataDir() + L"\\sync2.tsv"; }

void MemLoad() {
    M.loaded = true;
    if (!M.enabled) return;
    FILE* f = _wfopen(MemPath().c_str(), L"rb");
    if (!f) return;
    char line[1024];
    std::lock_guard<std::mutex> l(M.mu);
    while (fgets(line, sizeof line, f)) {
        char* tab = strrchr(line, '\t');
        if (!tab) continue;
        *tab = 0;
        double v = atof(tab + 1);
        if (!std::isfinite(v) || std::abs(v) > 10.0) continue;
        M.m[Widen(line)] = v;
    }
    fclose(f);
}

// Writes on a managed background thread so the render thread never waits on disk and shutdown never races.
void MemSave() {
    if (!M.enabled || !M.dirty) return;
    M.dirty = false;
    if (!M.disk) return;
    std::map<std::wstring, double> copy;
    { std::lock_guard<std::mutex> l(M.mu); copy = M.m; }
    std::lock_guard<std::mutex> sl(M.saveMu);
    if (M.saver.joinable()) M.saver.join();
    M.saver = std::thread([copy = std::move(copy)] {
        std::wstring tmp = MemPath() + L".tmp";
        FILE* f = _wfopen(tmp.c_str(), L"wb");
        if (!f) return;
        for (auto& [k, v] : copy) if (std::isfinite(v)) fprintf(f, "%s\t%.3f\n", Narrow(k).c_str(), v);
        fclose(f);
        MoveFileExW(tmp.c_str(), MemPath().c_str(), MOVEFILE_REPLACE_EXISTING);
    });
}

uint32_t LySourceHash(const Lyrics& ly) {
    uint32_t h = 2166136261u;
    // Hash provider base name (before " · ") + rounded scale so different providers/scales get distinct memory slots
    size_t cut = ly.source.find(L" ·");
    size_t len = cut == std::wstring::npos ? ly.source.size() : cut;
    for (size_t i = 0; i < len; i++) { h ^= (uint32_t)ly.source[i]; h *= 16777619u; }
    h ^= (uint32_t)std::lround(ly.scale * 1000.0); h *= 16777619u;
    h ^= (uint32_t)(ly.wordSynced ? 1u : 0u); h *= 16777619u;
    return h;
}

std::wstring SongKey(const std::wstring& app, uint32_t track, uint32_t lyHash) {
    wchar_t b[32];
    swprintf_s(b, L"%08x|%08x", track, lyHash);
    return app + L"|" + b;
}

void MemRemember(double now, bool timeline) {
    // without a player timeline (or with estimated lyrics) the offset is not reusable
    if (!M.enabled || !timeline || S.estimated || std::abs(S.target - S.savedTarget) < 0.03) return;
    S.savedTarget = S.target;
    std::lock_guard<std::mutex> l(M.mu);
    M.m[SongKey(S.app, S.track, S.lyKeyHash)] = S.target;
    // the app's usual delay: the last 7 songs' locks, one slot per song (lyric files differ, the player does not)
    if (!S.appSlotSet) {
        int raw = (int)M.m[S.app + L"|#next"];
        S.appSlot = ((raw % 7) + 7) % 7;
        M.m[S.app + L"|#next"] = (double)((S.appSlot + 1) % 7);
        S.appSlotSet = true;
    }
    M.m[S.app + L"|#" + std::to_wstring(S.appSlot)] = S.target;
    M.dirty = true;
    if (M.nextSave < now) M.nextSave = now + 10;
}

// ---------------------------------------------------------------- lyrics -> events
uint64_t Signature(const Lyrics& ly) {
    if (ly.lines.empty()) return 0;
    uint64_t h = ly.lines.size() * 0x9E3779B97F4A7C15ull;
    h ^= (uint64_t)(ly.lines.front().t * 1000) * 31 + (uint64_t)(ly.lines.back().t * 1000) * 131 + ly.wordSynced + ((uint64_t)LySourceHash(ly) << 17);
    return h ? h : 1;
}

// Unicode-aware syllable count (Latin + accented + Cyrillic + CJK/Hangul).
int Syllables(const std::wstring& w) {
    if (w.empty()) return 1;
    std::wstring low = w;
    int ln = LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_LOWERCASE, w.c_str(), (int)w.size(), nullptr, 0, nullptr, nullptr, 0);
    if (ln > 0) { low.resize(ln); LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_LOWERCASE, w.c_str(), (int)w.size(), low.data(), ln, nullptr, nullptr, 0); }
    static const wchar_t* vow = L"aeiouyäöüéèêëáíóúàâîôûœæåøаеёиоуыэюяіїє";
    int n = 0; bool in = false;
    for (wchar_t ch : low) {
        if ((ch >= 0x3040 && ch <= 0x30FF) || (ch >= 0x3400 && ch <= 0x9FFF) || (ch >= 0xAC00 && ch <= 0xD7AF)) { n++; in = false; continue; }
        bool v = wcschr(vow, ch) != nullptr;
        if (v && !in) n++;
        in = v;
    }
    return std::max(1, n);
}
constexpr float kEstW = 0.15f;

void BuildEvents(const Lyrics& ly) {
    S.ev.clear(); S.marks.clear();
    S.mask.assign(ly.lines.empty() ? 0 : (size_t)((ly.lines.back().t + 10) / kMaskStep) + 1, 0);
    auto paint = [&](double a, double b, int8_t v) { for (int k = std::max(0, (int)std::ceil(a / kMaskStep)); k <= std::min((int)S.mask.size() - 1, (int)(b / kMaskStep)); k++) S.mask[k] = v; };
    S.estimated = IsEstimated(ly);
    // Require at least 10 genuinely timed words before treating the file as word-synced
    int timedWords = 0;
    for (const Line& L : ly.lines) for (const Word& wd : L.words) if (wd.timed) timedWords++;
    S.wordSynced = ly.wordSynced && !S.estimated && timedWords >= 10;
    // hand-made line times are off by +-0.15 s line to line, so they get a much wider blur than word times
    S.tol = S.wordSynced ? 0.04f : 0.2f;
    double prevEnd = -99;
    for (size_t i = 0; i < ly.lines.size(); i++) {
        const Line& L = ly.lines[i];
        S.marks.push_back(L.t);
        if (L.inst || L.text.empty()) { prevEnd = L.t; continue; }
        // where the singing of this line probably ends
        double next = i + 1 < ly.lines.size() ? ly.lines[i + 1].t : L.t + 8;
        double lastWord = L.t;
        bool timed = false;
        for (const Word& wd : L.words) if (wd.timed) { lastWord = std::max(lastWord, wd.t); timed = true; }
        double end = timed ? lastWord + 0.35 : L.t + std::clamp(L.words.size() * 0.3 + 0.2, 0.6, 6.0);
        end = std::min(end, next - 0.05);
        double gap = L.t - prevEnd;
        if (gap > 0.8) paint(std::max(0.0, prevEnd + 0.3), L.t - 0.25, -1);   // nobody sings here (the intro too)
        paint(L.t + 0.1, end, 1);
        prevEnd = end;
        // a line that starts after a pause is the most telling moment: the voice comes back from nothing
        float w = 1.0f + (gap > 2 ? 0.6f : 0) + (gap > 5 ? 0.6f : 0);
        if (L.adlibOnly) w *= 0.5f;
        S.ev.push_back({L.t, w, true});
        if (!S.wordSynced && L.words.size() >= 2 && kEstW > 0) {
            // no word times: spread the words over the line by syllable count as weak hints
            int syl[64], tot = 0, nw = (int)std::min<size_t>(64, L.words.size());
            for (int j = 0; j < nw; j++) { syl[j] = Syllables(L.words[j].text); tot += syl[j]; }
            double span = std::min(next - L.t - 0.15, std::clamp(tot * 0.2 + 0.2, 0.5, 6.0));
            int acc = syl[0];
            for (int j = 1; j < nw; j++) { S.ev.push_back({L.t + span * acc / tot, kEstW, false}); acc += syl[j]; }
        }
        double last = L.t;
        for (size_t j = 1; j < L.words.size(); j++) {
            const Word& wd = L.words[j];
            if (!wd.timed) continue;
            S.marks.push_back(wd.t);
            if (S.wordSynced && wd.t - last >= 0.08) { S.ev.push_back({wd.t, 0.35f, false}); last = wd.t; }
        }
    }
    std::sort(S.ev.begin(), S.ev.end(), [](const Ev& a, const Ev& b) { return a.t < b.t; });
    std::sort(S.marks.begin(), S.marks.end());
    int pos = 0, neg = 0;
    for (int8_t v : S.mask) { pos += v > 0; neg += v < 0; }
    S.maskNeg = neg ? std::min(3.0f, (float)pos / neg) : 1;
}

void ResetEvidence() { S.on.clear(); S.haveCov = false; S.candN = 0; for (auto& h : S.hist) h = {}; }

void LoadPriorForLyHash(uint32_t lyHash) {
    S.lyKeyHash = lyHash;
    S.locked = false; S.conf = 0; S.savedTarget = 1e9;
    const double ap = S.noAppPrior ? 0 : S.appPrior, as = S.noAppPrior ? 0 : S.appSpread;
    S.prior = ap; S.priorSpread = as; S.priorFrom = as > 0 || ap != 0 ? 2 : 0;
    S.target = S.applied = (S.priorFrom == 2 && S.priorSpread < 0.1) ? ap : 0;
    if (!M.enabled || !lyHash) return;
    std::lock_guard<std::mutex> l(M.mu);
    auto song = M.m.find(SongKey(S.app, S.track, lyHash));
    if (song != M.m.end()) {
        S.prior = S.target = S.applied = song->second;
        S.priorFrom = 3; S.priorSpread = 0; S.locked = true; S.conf = 0.5f; S.savedTarget = song->second;
    }
}

void ResetTrack(uint32_t track, const NowPlaying& np) {
    std::wstring app = np.app;
    Tracker fresh;
    fresh.ev.swap(S.ev); fresh.on.swap(S.on); fresh.env.swap(S.env); fresh.sc.swap(S.sc); fresh.take.swap(S.take); fresh.raw.swap(S.raw); fresh.marks.swap(S.marks);
    fresh.ev.clear(); fresh.on.clear(); fresh.marks.clear();   // keep the capacity, drop the contents
    S = std::move(fresh);
    S.track = track;
    S.app = app;
    if (!M.enabled) return;
    std::lock_guard<std::mutex> l(M.mu);
    // a head start from the app's usual delay, only when its recent songs agree with each other
    double v[7]; int n = 0;
    for (int i = 0; i < 7; i++) { auto it = M.m.find(app + L"|#" + std::to_wstring(i)); if (it != M.m.end()) v[n++] = it->second; }
    if (n >= 3) {
        std::sort(v, v + n);
        double med = v[n / 2], dev[7];
        for (int i = 0; i < n; i++) dev[i] = std::abs(v[i] - med);
        std::sort(dev, dev + n);
        if (dev[n / 2] < 0.3 && std::abs(med) < 1.0) { S.appPrior = S.prior = med; S.appSpread = S.priorSpread = dev[n / 2]; S.priorFrom = 2; }
        if (dev[n / 2] < 0.1 && std::abs(med) < 1.0) S.target = S.applied = med;
    }
}

// ---------------------------------------------------------------- scoring
// Best shift in [c-R, c+R] using the onset curve heard in the raw window [lo, hi].
Est Search(double c, double R, double lo, double hi, bool usePrior = false) {
    Est e;
    if (hi - lo < 4) return e;
    // every event that lands inside the heard window for some shift; outside it the curve reads 0 (its average),
    // so the edges count as "no opinion" and no evidence is thrown away
    double t0 = lo + c - R, t1 = hi + c + R;
    auto a = std::lower_bound(S.ev.begin(), S.ev.end(), t0, [](const Ev& x, double t) { return x.t < t; });
    auto b = std::lower_bound(S.ev.begin(), S.ev.end(), t1, [](const Ev& x, double t) { return x.t < t; });
    if (b - a < 3) return e;
    // onset curve on a 10 ms grid, blurred by a small triangle (lyric times are never exact)
    double elo = lo - 0.2;
    int n = (int)((hi - elo + 0.2) / kGrid) + 2;
    S.raw.assign(n, 0.0f);
    S.env.assign(n, 0.0f);
    auto oa = std::lower_bound(S.on.begin(), S.on.end(), elo, [](const On& x, double p) { return x.p < p; });
    for (auto o = oa; o != S.on.end() && o->p <= hi + 0.2; ++o) { int ci = (int)std::lround((o->p - elo) / kGrid); if (ci >= 0 && ci < n) S.raw[ci] = o->s; }
    // O(n) triangle blur via 2 cascaded prefix-sum box blurs (replaces O(n * half) nested loop, ~20x faster!)
    int half = (int)std::ceil(S.tol / kGrid);
    int r = std::max(1, (half + 1) / 2);
    auto boxPass = [&](const std::vector<float>& src, std::vector<float>& dst) {
        dst.resize(n);
        double sum = 0;
        int cnt = 0;
        for (int j = 0; j <= std::min(n - 1, r); j++) { sum += src[j]; cnt++; }
        for (int k = 0; k < n; k++) {
            dst[k] = cnt > 0 ? (float)(sum / cnt) : 0.0f;
            int outI = k - r, inI = k + r + 1;
            if (outI >= 0) { sum -= src[outI]; cnt--; }
            if (inI < n) { sum += src[inI]; cnt++; }
        }
    };
    boxPass(S.raw, S.actG);   // reuse S.actG as scratch before activity pass overwrites it
    boxPass(S.actG, S.env);
    auto envAt = [&](double p) { if (p < lo || p > hi) return 0.0f; double fi = (p - elo) / kGrid; int k = (int)fi; if (k < 0 || k + 1 >= n) return 0.0f; float f = (float)(fi - k); return S.env[k] * (1 - f) + S.env[k + 1] * f; };
    int m = (int)std::lround(2 * R / kGrid) + 1;
    S.sc.assign(m, 0.0f);
    for (int i = 0; i < m; i++) {
        double o = c - R + i * kGrid;
        float s = 0;
        for (auto x = a; x != b; ++x) s += x->w * envAt(x->t - o);
        S.sc[i] = s;
    }
    float wAct = S.wordSynced ? 0 : 0.5f;   // more weight measured worse
    if (wAct > 0 && !S.mask.empty()) {
        // Whole lines, not just their first instant: is the voice busier where the lyrics say someone sings than
        // in their pauses? Coarse, but it does not repeat every bar, so it breaks one-bar ties.
        S.actG.assign(n, 0.0f);
        for (auto o = oa; o != S.on.end() && o->p <= hi + 0.2; ++o) { int ci = (int)std::lround((o->p - kActLag - elo) / kGrid); if (ci >= 0 && ci < n) S.actG[ci] = o->a; }
        int g0 = std::max(0, (int)std::ceil((lo - elo) / kGrid)), g1 = std::min(n - 1, (int)((hi - kActLag - elo) / kGrid));
        const int step = 5, ms = (m - 1) / step + 1;
        S.asc.assign(ms, 0.0f);
        float am = 0, asd = 0, om = 0, osd = 0;
        for (int j = 0; j < ms; j++) {
            double o = c - R + j * step * kGrid;
            float s = 0;
            for (int g = g0; g <= g1; g += step) {
                int k = (int)std::floor((elo + g * kGrid + o) / kMaskStep);   // floor: shifts before 0 must not land in cell 0
                if (k < 0 || k >= (int)S.mask.size() || !S.mask[k]) continue;
                s += S.actG[g] * (S.mask[k] > 0 ? 1.0f : -S.maskNeg);
            }
            S.asc[j] = s; am += s;
        }
        am /= ms;
        for (int j = 0; j < ms; j++) asd += (S.asc[j] - am) * (S.asc[j] - am);
        asd = std::sqrt(asd / ms);
        for (int i = 0; i < m; i++) om += S.sc[i];
        om /= m;
        for (int i = 0; i < m; i++) osd += (S.sc[i] - om) * (S.sc[i] - om);
        osd = std::sqrt(osd / m);
        if (asd > 1e-6f && osd > 1e-6f)
            for (int i = 0; i < m; i++) {
                float fj = (float)i / step; int j = std::min(ms - 1, (int)fj); float f = fj - j;
                float v = j + 1 < ms ? S.asc[j] * (1 - f) + S.asc[j + 1] * f : S.asc[j];
                S.sc[i] += wAct * (v - am) / asd * osd;
            }
    }
    float mean = 0, var = 0;
    for (int i = 0; i < m; i++) mean += S.sc[i];
    mean /= m;
    for (int i = 0; i < m; i++) var += (S.sc[i] - mean) * (S.sc[i] - mean);
    float sd = std::sqrt(var / m);
    // Keep unpenalised curve mean/sd intact for unbiased z-score calculation while penalising candidate selection
    std::vector<float> pen = S.sc;
    if (usePrior) {
        const float PL = 0.7f, PW = 0.8f + 2 * (float)S.priorSpread;
        for (int i = 0; i < m; i++) {
            double d = std::abs(c - R + i * kGrid - S.prior) / PW;
            pen[i] -= PL * sd * (float)std::min(1.0, d * d);
        }
    }
    int bi = (int)(std::max_element(pen.begin(), pen.end()) - pen.begin());
    float best = pen[bi], second = -1e9f;
    for (int i = 0; i < m; i++) {
        bool peak = (i == 0 || pen[i] >= pen[i - 1]) && (i == m - 1 || pen[i] >= pen[i + 1]);
        if (peak && std::abs(i - bi) * kGrid >= 0.12 && pen[i] > second) second = pen[i];
    }
    // peak and runner-up measured above the average shift; z uses unpenalised evidence at the chosen shift
    e.mean = mean;
    e.score = best - mean; e.second = std::max(0.0f, second - mean);
    e.ratio = e.second > 1e-6f ? e.score / e.second : 9;
    e.z = sd > 1e-6f ? (S.sc[bi] - mean) / sd : 0;
    e.o = c - R + bi * kGrid;
    if (bi > 0 && bi < m - 1) {   // between grid steps
        float y0 = pen[bi - 1], y1 = pen[bi], y2 = pen[bi + 1], den = y0 - 2 * y1 + y2;
        if (den < 0) e.o += std::clamp(0.5f * (y0 - y2) / den, -0.5f, 0.5f) * kGrid;
    }
    for (auto x = a; x != b; ++x) {
        if (!x->line) continue;
        if (x->t - e.o >= lo && x->t - e.o <= hi) e.lineW += x->w;
        if (x->t >= lo + c + R && x->t <= hi + c - R) e.sureW += x->w;   // heard whichever shift is right
    }
    e.ok = true;
    return e;
}

FILE* g_dbg = nullptr;   // test harness trace
double g_dbgTruth = 0;
bool g_dbgWideOnly = false;

// Wide-search winners seen recently: a lock needs the current winner to agree with one from a few seconds ago
// (the evidence then was different, so a chance peak rarely repeats at the same shift).
bool Agrees(double o, double now, double minAge, double tol) {
    for (int i = 0; i < Tracker::kHist; i++) {
        const auto& h = S.hist[i];
        if (h.at > 0 && now - h.at >= minAge && now - h.at < 30 && std::abs(h.o - o) < tol) return true;
    }
    return false;
}
void Remember(double o, double now) { S.hist[S.histN++ % Tracker::kHist] = {now, o}; }

void Evaluate(const NowPlaying& np, double now) {
    if (S.ev.size() < 3 || S.on.size() < 300 || !np.playing || !np.located || !S.haveCov) return;   // unknown position: nothing to lock onto
    double hi = np.Position(now) - 0.1;   // the newest audio is still in the detector (look-ahead)
    bool sparse = np.Sparse(now);
    // How far off the clock may be, and how clearly the best shift must beat the runner-up. Picked on 79 songs with
    // hand-aligned words (sync-test sweeps): at these ratios a single wide search is right ~94 % of the time, and a
    // second, later search agreeing makes a wrong lock rare.
    double R = S.estimated ? 4.0 : sparse ? 2.5 : 2.0;
    // Line-only timing is a far weaker signal (a single 45 s window is right only ~70 % of the time), so it needs
    // more lines, a stronger peak and a longer wait: few locks, but almost never a wrong one.
    float needRatio = S.wordSynced ? 1.2f : 1.5f, needZ = S.wordSynced ? 3.0f : 3.5f, needSure = S.wordSynced ? 4.0f : 8.0f;
    if (S.estimated || sparse) needRatio += 0.1f;
    double minAge = S.estimated ? 6 : S.wordSynced ? 2 : 4;
    if (!S.locked || now >= S.nextWide) {
        S.nextWide = now + 2;
        Est e = Search(0, R, std::max(S.covStart, hi - 90), hi, true);
        if (g_dbg && e.ok) fprintf(g_dbg, "#wide\t%.2f\t%.3f\t%.2f\t%.2f\t%.1f\t%.2f\t%d\t%d\n", now, e.o - g_dbgTruth, e.ratio, e.z, e.lineW, g_dbgTruth, (int)sparse, (int)S.wordSynced);
        // sureW: lines heard whichever shift is right, so intro music can never pass for singing
        // close to where we expected it, a correction is cheap if wrong and needs less proof
        const float NR = 1.0f, NZ = 1.9f, NS = 0.4f;
        bool trusted = S.priorFrom != 2 || S.priorSpread < 0.1;
        bool close = e.ok && trusted && std::abs(e.o - S.prior) < 0.35 && !S.estimated;
        // Keep wide-search relaxed thresholds local so they never leak into fine tracking below!
        float wideRatio = close ? std::min(needRatio, NR + (S.wordSynced ? 0 : 0.25f)) : needRatio;
        float wideZ = close ? std::min(needZ, NZ + (S.wordSynced ? 0 : 0.8f)) : needZ;
        float wideSure = close ? needSure * NS : needSure;
        if (e.ok && e.sureW >= wideSure && e.ratio >= wideRatio && e.z >= wideZ) {
            bool away = !S.locked || std::abs(e.o - S.target) > 0.25;
            if (away && Agrees(e.o, now, minAge, 0.06)) {
                bool take = true;
                if (S.locked) {
                    int ti = (int)std::lround((S.target + R) / kGrid);
                    float cur = ti >= 0 && ti < (int)S.sc.size() ? S.sc[ti] - e.mean : 0;
                    take = e.score > cur + 0.3f * std::abs(cur) && e.ratio >= wideRatio + 0.2f;   // 30 % better, also when cur is below the mean
                }
                if (take) {
                    S.target = e.o;
                    S.locked = true;
                    S.conf = Clamp01(0.5f + (e.ratio - wideRatio) + (e.z - 3) * 0.05f);
                    S.candN = 0;
                    MemRemember(now, np.timeline);
                }
            }
            Remember(e.o, now);
        }
    }
    if (S.locked) {
        // fine tracking around the lock over the last 40 s
        Est f = Search(S.target, 0.3, std::max(S.covStart, hi - 40), hi);
        if (f.ok && f.lineW >= (S.wordSynced ? 3 : 6) && f.z >= needZ && f.ratio >= 1.15f) {
            if (S.candN > 0 && std::abs(f.o - S.candO) < 0.03) {
                double t = (f.o + S.candO) * 0.5;
                if (std::abs(t - S.target) > 0.015) S.target = t;
                S.conf = Clamp01(std::max(S.conf, 0.5f + (f.z - 3) * 0.1f));
                MemRemember(now, np.timeline);
            }
            S.candO = f.o; S.candN = 1;
        }
    }
}

// Nothing on screen changes between raw+applied and raw+target: no line or word start nearby.
bool CanSnap(double a, double b) {
    double lo = std::min(a, b) - 0.35, hi = std::max(a, b) + 0.9;   // lines show 0.35 s early; leave room for that
    auto it = std::lower_bound(S.marks.begin(), S.marks.end(), lo);
    return it == S.marks.end() || *it > hi;
}
}

void Update(const Lyrics& ly, uint32_t trackId, const NowPlaying& np, double now) {
    if (!M.loaded) MemLoad();
    if (trackId != S.track) { MemSave(); ResetTrack(trackId, np); S.lastNow = now; }
    uint64_t sig = Signature(ly);
    if (sig != S.lySig) {
        S.lySig = sig;
        BuildEvents(ly);
        uint32_t lh = ly.lines.empty() ? 0 : LySourceHash(ly);
        if (lh != S.lyKeyHash) LoadPriorForLyHash(lh);
        S.candN = 0; for (auto& h : S.hist) h = {}; S.nextEval = now;
    }
    // Never auto-sync or learn offsets on estimated (guessed plain-text) lyrics
    if (S.estimated) { S.take.clear(); analyzer::TakeVocalFrames(S.take); S.take.clear(); S.applied = S.target = 0; S.locked = false; S.conf = 0; S.lastNow = now; return; }
    double dt = std::clamp(now - S.lastNow, 0.0, 0.1);
    S.lastNow = now;

    // the player's clock: seeks and self-corrections
    if (S.havePrev && (np.position != S.prevPos || np.positionAt != S.prevAt)) {
        double expect = S.prevPos + (S.prevPlaying ? (now - S.prevAt) * S.prevRate : 0);
        double got = np.playing ? np.Position(now) : np.position;
        double d = got - expect;
        if (std::abs(d) > 0.3) { ResetEvidence(); S.ignoreBefore = now; S.conf *= 0.7f; }
        else if (std::abs(d) > 0.004) {
            for (auto& o : S.on) o.p += d;
            S.covStart += d;
            if (S.locked) { S.target -= d; S.applied -= d; S.candO -= d; }
            for (auto& h : S.hist) h.o -= d;
        }
    }
    S.havePrev = true; S.prevPos = np.position; S.prevAt = np.positionAt; S.prevPlaying = np.playing; S.prevRate = np.rate;

    // what was heard, on the player's clock
    S.take.clear();
    analyzer::TakeVocalFrames(S.take);
    if (np.valid && np.playing) {
        for (auto& f : S.take) {
            if (f.t < S.ignoreBefore) continue;
            double p = np.position + (f.t - np.positionAt) * np.rate;
            if (!S.on.empty() && p < S.on.back().p) continue;   // keep them sorted (only after odd clock steps)
            S.on.push_back({p, f.onset, f.act});
            if (!S.haveCov) { S.covStart = p; S.haveCov = true; }
        }
        if (!S.on.empty() && S.on.front().p < S.on.back().p - 90) {
            auto keep = std::lower_bound(S.on.begin(), S.on.end(), S.on.back().p - 75, [](const On& x, double p) { return x.p < p; });
            S.on.erase(S.on.begin(), keep);
            S.covStart = std::max(S.covStart, S.on.front().p);
        }
    }
    if (now >= S.nextEval) { S.nextEval = now + 0.5; Evaluate(np, now); }

    // ease toward the target; jump only where nothing visible depends on it
    double d = S.target - S.applied;
    if (std::abs(d) > 0.002) {
        double raw = np.Position(now);
        if (np.playing && CanSnap(raw + S.applied, raw + S.target)) S.applied = S.target;
        else {
            double rate = std::min(0.35, 0.1 + std::max(0.0, std::abs(d) - 0.3) * 0.5);
            S.applied += (d > 0 ? 1 : -1) * std::min(std::abs(d), rate * dt);
        }
    }
    if (M.dirty && now > M.nextSave) MemSave();
}

double Offset() { return S.applied; }
float Confidence() { return S.locked ? S.conf : 0; }

void Shutdown() {
    MemSave();
    std::lock_guard<std::mutex> sl(M.saveMu);
    if (M.saver.joinable()) M.saver.join();
}

void Resync() {
    if (!S.track) return;
    LOG("sync: re-sync asked for, forgetting %+.2f s for this song", S.applied);
    if (M.enabled) {
        std::lock_guard<std::mutex> l(M.mu);
        if (M.m.erase(SongKey(S.app, S.track, S.lyKeyHash))) { M.dirty = true; M.nextSave = 0; }
    }
    NowPlaying np;
    np.app = S.app;
    ResetTrack(S.track, np);   // the song's own memory is gone
    S.noAppPrior = true;       // and the player's usual delay is not trusted either: a re-sync starts from zero
    S.appPrior = S.appSpread = 0; S.prior = S.target = S.applied = 0; S.priorFrom = 0;
    S.lySig = 0;               // rebuild the lyric events on the next Update
    MemSave();
}

// ================================================================ offline test harness
namespace {
struct Sample { double t, err, terr; };

double ParseTag(const std::wstring& s) {   // "mm:ss.xx"
    int m = 0; double sec = 0;
    if (swscanf_s(s.c_str(), L"%d:%lf", &m, &sec) != 2) return -1;
    return m * 60 + sec;
}

Lyrics LoadLrc(const std::wstring& path) {
    Lyrics ly;
    FILE* f = _wfopen(path.c_str(), L"rb");
    if (!f) return ly;
    std::string all; char buf[4096]; size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0) all.append(buf, n);
    fclose(f);
    if (all.size() >= 3 && (unsigned char)all[0] == 0xEF && (unsigned char)all[1] == 0xBB && (unsigned char)all[2] == 0xBF) all.erase(0, 3);
    std::wstring txt = Widen(all);
    size_t a = 0;
    while (a < txt.size()) {
        size_t e = txt.find(L'\n', a); if (e == std::wstring::npos) e = txt.size();
        std::wstring ln = txt.substr(a, e - a); a = e + 1;
        while (!ln.empty() && (ln.back() == L'\r' || ln.back() == L' ')) ln.pop_back();
        std::vector<double> ts; size_t p = 0;
        while (p < ln.size() && ln[p] == L'[') { size_t q = ln.find(L']', p); if (q == std::wstring::npos) break; double t = ParseTag(ln.substr(p + 1, q - p - 1)); if (t >= 0) ts.push_back(t); p = q + 1; }
        if (ts.empty()) continue;
        std::wstring rest = ln.substr(p);
        Line L; L.t = ts[0];
        // enhanced LRC: <mm:ss.xx>word
        size_t i = 0; double wt = -1;
        std::wstring plain;
        while (i < rest.size()) {
            if (rest[i] == L'<') { size_t q = rest.find(L'>', i); if (q != std::wstring::npos) { wt = ParseTag(rest.substr(i + 1, q - i - 1)); i = q + 1; continue; } }
            size_t j = i; while (j < rest.size() && rest[j] != L'<' && rest[j] != L' ') j++;
            std::wstring w = rest.substr(i, j - i);
            if (!w.empty()) { Word W; W.text = w; W.timed = wt >= 0; W.t = wt >= 0 ? wt : L.t; L.words.push_back(W); if (!plain.empty()) plain += L' '; plain += w; wt = -1; }
            i = j; while (i < rest.size() && rest[i] == L' ') i++;
        }
        L.text = plain;
        if (std::any_of(L.words.begin(), L.words.end(), [](const Word& w) { return w.timed; })) ly.wordSynced = true;
        for (double t : ts) { L.t = t; ly.lines.push_back(L); }
    }
    std::sort(ly.lines.begin(), ly.lines.end(), [](const Line& x, const Line& y) { return x.t < y.t; });
    ly.source = L"test lrc";
    return ly;
}

struct RunResult { double lockVocal = -1, targetVocal = -1, resid = 0, frac80 = 0, worse = 0, worse80 = 0, maxErr = 0, finalErr = 0, sing80 = 0, sing150 = 0, fix = -1, startErr = 0; bool wrong = false; float conf = 0; double prior = 0; int priorFrom = 0; };

// Sung spans of a lyric file: from each line start until its last word (or a guess from the word count).
std::vector<std::pair<double, double>> SungSpans(const Lyrics& ly) {
    std::vector<std::pair<double, double>> v;
    for (size_t i = 0; i < ly.lines.size(); i++) {
        const Line& L = ly.lines[i];
        if (L.inst || L.text.empty()) continue;
        double next = i + 1 < ly.lines.size() ? ly.lines[i + 1].t : L.t + 8, end = L.t;
        bool timed = false;
        for (auto& w : L.words) if (w.timed) { end = std::max(end, w.t + 0.4); timed = true; }
        if (!timed) end = L.t + L.words.size() * 0.35 + 0.3;
        v.push_back({L.t, std::min(end, next)});
    }
    return v;
}

// One simulated play: audio goes through analyzer::TestPush in 10 ms capture callbacks, frames run at 120 Hz.
// The player clock is wrong by `inject` (it reports true - inject); browser mode reports once and never again,
// otherwise the player re-reports every 8-25 s with +-20 ms of jitter.
RunResult RunOne(const std::vector<float>& pcm, uint32_t rate, const Lyrics& ly, double inject, bool browser, uint32_t seed, FILE* trace, bool keepMem = false, const Lyrics* truth = nullptr) {
    Rng rng; rng.s = seed | 1;
    analyzer::TestBegin(rate);
    if (!keepMem) M.enabled = false;
    M.loaded = true; M.disk = false;
    S = Tracker{};
    size_t frames = pcm.size() / 2, chunk = rate / 100, pushed = 0;
    double dur = (double)frames / rate;
    NowPlaying np;
    np.valid = true; np.playing = true; np.timeline = true; np.title = L"test"; np.artist = L"test"; np.duration = dur;
    np.app = browser ? L"chrome" : L"Spotify.exe";
    np.trackId = 0x5000 + seed;
    double nextReport = 0.15;
    std::vector<Sample> rec;
    double first = 1e9;
    for (auto& L : ly.lines) if (!L.inst && !L.text.empty()) { first = L.t; break; }
    double fps = 120, nextRec = 0;
    for (double t = 0; t < dur; t += 1 / fps) {
        while (pushed < frames && (double)(pushed + chunk) / rate <= t) {
            uint32_t n = (uint32_t)std::min(chunk, frames - pushed);
            analyzer::TestPush(pcm.data() + pushed * 2, n, 2, (double)(pushed + n) / rate + rng.F() * 0.004);
            pushed += n;
        }
        if (t >= nextReport) {
            np.position = t - inject + (np.reports ? (rng.F() - 0.5f) * 0.04 : 0);
            np.positionAt = t; np.reportAt = t; np.reports++; np.lastTimelineUpdate = t;
            nextReport = browser ? 1e9 : t + rng.Range(8, 25);
        }
        analyzer::State(t);
        Update(ly, np.trackId, np, t);
        if (t >= nextRec) {
            nextRec = t + 0.1;
            double err = np.Position(t) + Offset() - t;   // displayed position minus true position
            rec.push_back({t, err, np.Position(t) + S.target - t});
            if (trace && !g_dbgWideOnly) fprintf(trace, "%.2f\t%.3f\t%.3f\t%d\t%.2f\n", t, err, S.target + np.Position(t) - t, (int)S.locked, S.conf);
        }
    }
    RunResult r;
    double lockAt = -1;
    for (size_t i = rec.size(); i-- > 0;) { if (std::abs(rec[i].err) > 0.08) { lockAt = i + 1 < rec.size() ? rec[i + 1].t : -1; break; } if (i == 0) lockAt = 0; }
    r.lockVocal = lockAt < 0 ? -1 : std::max(0.0, lockAt - first);
    double tAt = -1;   // the same for the target alone (before easing)
    for (size_t i = rec.size(); i-- > 0;) { if (std::abs(rec[i].terr) > 0.08) { tAt = i + 1 < rec.size() ? rec[i + 1].t : -1; break; } if (i == 0) tAt = 0; }
    r.targetVocal = tAt < 0 ? -1 : std::max(0.0, tAt - first);
    std::vector<double> late;
    int in = 0, cnt = 0, worse = 0, worse80 = 0;
    for (auto& s : rec) {
        r.maxErr = std::max(r.maxErr, std::abs(s.err));
        if (std::abs(s.err) > std::abs(inject) + 0.03) worse++;
        if (std::abs(s.err) > std::max(std::abs(inject), 0.08) + 0.01) worse80++;   // worse AND outside the +-80 ms band
        if (s.t >= first + 20) { late.push_back(s.err); cnt++; if (std::abs(s.err) <= 0.08) in++; }
    }
    r.worse = rec.empty() ? 0 : (double)worse / rec.size();
    r.worse80 = rec.empty() ? 0 : (double)worse80 / rec.size();
    r.frac80 = cnt ? (double)in / cnt : 0;
    if (!late.empty()) { std::nth_element(late.begin(), late.begin() + late.size() / 2, late.end()); r.resid = late[late.size() / 2]; }
    r.finalErr = rec.empty() ? 0 : rec.back().err;
    r.conf = Confidence(); r.prior = S.prior; r.priorFrom = S.priorFrom;
    // singing-time view (the realistic scenario): share of sung time within +-80 / +-150 ms, first good moment
    auto spans = SungSpans(truth ? *truth : ly);
    int sn = 0, s80 = 0, s150 = 0;
    for (auto& s : rec) {
        bool sung = false;
        for (auto& sp : spans) if (s.t >= sp.first && s.t < sp.second) { sung = true; break; }
        if (std::abs(s.err) > std::abs(inject) + 0.3) r.wrong = true;
        if (!sung) continue;
        sn++; s80 += std::abs(s.err) <= 0.08; s150 += std::abs(s.err) <= 0.15;
        if (r.fix < 0 && std::abs(s.err) <= 0.08) r.fix = std::max(0.0, s.t - first);
    }
    r.sing80 = sn ? (double)s80 / sn : 0; r.sing150 = sn ? (double)s150 / sn : 0;
    return r;
}

// How well the detected onsets match hand-aligned word starts.
void OnsetEval(const std::vector<float>& pcm, uint32_t rate, const Lyrics& truth, FILE* out, const std::wstring& name) {
    analyzer::TestBegin(rate);
    std::vector<VocalFrame> on;
    size_t frames = pcm.size() / 2, chunk = rate / 100;
    for (size_t p = 0; p < frames; p += chunk) {
        uint32_t n = (uint32_t)std::min(chunk, frames - p);
        analyzer::TestPush(pcm.data() + p * 2, n, 2, (double)(p + n) / rate);
        analyzer::State((double)(p + n) / rate);
        analyzer::TakeVocalFrames(on);
    }
    std::vector<double> words, lines;
    for (auto& L : truth.lines) { lines.push_back(L.t); for (auto& w : L.words) if (w.timed) words.push_back(w.t); }
    std::sort(words.begin(), words.end());
    auto nearest = [&](const std::vector<double>& v, double t) { auto it = std::lower_bound(v.begin(), v.end(), t); double d = 1e9; if (it != v.end()) d = *it - t; if (it != v.begin() && std::abs(*(it - 1) - t) < std::abs(d)) d = *(it - 1) - t; return d; };
    std::vector<double> ot; for (auto& o : on) ot.push_back(o.t);
    int w50 = 0, w100 = 0, l100 = 0, p70 = 0; std::vector<double> lag;
    for (double w : words) { double d = nearest(ot, w); if (std::abs(d) <= 0.05) w50++; if (std::abs(d) <= 0.1) { w100++; lag.push_back(d); } }
    for (double l : lines) if (std::abs(nearest(ot, l)) <= 0.1) l100++;
    for (double o : ot) if (std::abs(nearest(words, o)) <= 0.07) p70++;
    double med = 0; if (!lag.empty()) { std::nth_element(lag.begin(), lag.begin() + lag.size() / 2, lag.end()); med = lag[lag.size() / 2]; }
    // what the aligner would make of it: 20 s windows, wide search, true answer is 0
    float acc[2]{}, gAcc[2]{}, gN[2]{}, nW[2]{};
    for (int kind = 0; kind < 2; kind++) {
        Lyrics L2 = truth; L2.wordSynced = kind == 0;
        S = Tracker{}; BuildEvents(L2);
        for (auto& o : on) S.on.push_back({o.t, o.onset, o.act});
        double first = lines.empty() ? 0 : lines.front(), last = lines.empty() ? 0 : lines.back();
        double WL = 20; { char ev[32]{}; if (GetEnvironmentVariableA("OVERCAST_WIN", ev, 32)) WL = atof(ev); }
        for (double w = first - 2; w + WL + 4 < last + 4; w += 5) {
            Est e = Search(0, 2.0, w, w + WL + 4);
            if (!e.ok || e.lineW < 3) continue;
            nW[kind]++;
            if (GetEnvironmentVariableA("OVERCAST_DUMP", nullptr, 0)) fprintf(out, "#win\t%d\t%.1f\t%.3f\t%.2f\t%.2f\t%.1f\n", kind, w, e.o, e.ratio, e.z, e.lineW);
            static double okTol = -1; if (okTol < 0) { okTol = 0.08; char ev[32]{}; if (GetEnvironmentVariableA("OVERCAST_OKTOL", ev, 32)) okTol = atof(ev); }
            bool ok = std::abs(e.o) <= okTol;
            acc[kind] += ok;
            if (e.ratio >= 1.2f) { gN[kind]++; gAcc[kind] += ok; }
        }
    }
    fprintf(out, "%s\tonsets=%zu\twords=%zu\trecall50=%.2f\trecall100=%.2f\tlineRecall100=%.2f\tprecision70=%.2f\tlag=%.3f\twN=%.0f\twA=%.0f\twG=%.0f\twGA=%.0f\tlN=%.0f\tlA=%.0f\tlG=%.0f\tlGA=%.0f\n", Narrow(name).c_str(), ot.size(), words.size(),
            words.empty() ? 0 : (double)w50 / words.size(), words.empty() ? 0 : (double)w100 / words.size(), lines.empty() ? 0 : (double)l100 / lines.size(), ot.empty() ? 0 : (double)p70 / ot.size(), med,
            nW[0], acc[0], gN[0], gAcc[0], nW[1], acc[1], gN[1], gAcc[1]);
    fflush(out);
}
}

bool Decode(const std::wstring& path, std::vector<float>& pcm) {
    ma_decoder_config dc = ma_decoder_config_init(ma_format_f32, 2, 48000);
    ma_decoder dec;
    if (ma_decoder_init_file_w(path.c_str(), &dc, &dec) != MA_SUCCESS) return false;
    pcm.clear();
    std::vector<float> blk(4096 * 2);
    for (;;) { ma_uint64 got = 0; ma_decoder_read_pcm_frames(&dec, blk.data(), 4096, &got); if (!got) break; pcm.insert(pcm.end(), blk.begin(), blk.begin() + got * 2); }
    ma_decoder_uninit(&dec);
    return true;
}

// Realistic scenario: --sync-list <file: audio \t lrc \t truth-lrc \t name per line> [--seed N] [--out f] [--reps K]
// Songs play one after another in one process with the memory on (in RAM only), like a listening session.
// Each play picks an app: Spotify-like (re-reports, clock bias +0.18 s) or a browser (one report, bias -0.30 s),
// and a play-to-play error on top: 70 % within +-0.25 s, 22 % 0.25-0.6 s, 8 % 0.6-1.5 s.
int RunList(int argc, wchar_t** argv, const std::wstring& listPath) {
    std::wstring outPath; uint32_t seed = 1; int reps = 1;
    for (int i = 1; i < argc; i++) {
        std::wstring a = argv[i];
        if (a == L"--out" && i + 1 < argc) outPath = argv[++i];
        else if (a == L"--seed" && i + 1 < argc) seed = (uint32_t)_wtoi(argv[++i]);
        else if (a == L"--reps" && i + 1 < argc) reps = _wtoi(argv[++i]);
    }
    FILE* out = outPath.empty() ? nullptr : _wfopen(outPath.c_str(), L"ab");
    FILE* lf = _wfopen(listPath.c_str(), L"rb");
    if (!lf) return 2;
    std::string all; char buf[4096]; size_t n;
    while ((n = fread(buf, 1, sizeof buf, lf)) > 0) all.append(buf, n);
    fclose(lf);
    if (all.size() >= 3 && (unsigned char)all[0] == 0xEF && (unsigned char)all[1] == 0xBB && (unsigned char)all[2] == 0xBF) all.erase(0, 3);
    std::vector<std::vector<std::wstring>> items;
    std::wstring txt = Widen(all);
    for (size_t a = 0; a < txt.size();) {
        size_t e = txt.find(L'\n', a); if (e == std::wstring::npos) e = txt.size();
        std::wstring ln = txt.substr(a, e - a); a = e + 1;
        while (!ln.empty() && (ln.back() == L'\r')) ln.pop_back();
        std::vector<std::wstring> f; size_t p = 0, q;
        while ((q = ln.find(L'\t', p)) != std::wstring::npos) { f.push_back(ln.substr(p, q - p)); p = q + 1; }
        f.push_back(ln.substr(p));
        if (f.size() >= 4) items.push_back(f);
    }
    Rng rng; rng.s = seed * 2654435761u | 1;
    M.m.clear(); M.dirty = false; M.enabled = true; M.loaded = true; M.disk = false;
    std::vector<float> pcm;
    for (int rep = 0; rep < reps; rep++)
        for (auto& it : items) {
            if (!Decode(it[0], pcm)) continue;
            Lyrics ly = LoadLrc(it[1]), truth = LoadLrc(it[2]);
            bool browser = rng.F() < 0.4f;
            double u = rng.F(), sgn = rng.F() < 0.5f ? -1 : 1;
            double noise = u < 0.7 ? rng.Range(-0.25f, 0.25f) : u < 0.92 ? sgn * rng.Range(0.25f, 0.6f) : sgn * rng.Range(0.6f, 1.5f);
            double inject = std::clamp((browser ? -0.30 : 0.18) + noise, -1.5, 1.5);
            uint32_t s = rng.Next();
            RunResult r = RunOne(pcm, 48000, ly, inject, browser, s, nullptr, true, &truth);
            char b[1024];
            snprintf(b, sizeof b, "%s\t%s\t%s\t%+.2f\tsing80=%.3f\tsing150=%.3f\tfix=%.1f\twrong=%d\tlock=%.1f\tin80=%.2f\tmax=%.2f\tfinal=%+.3f\tprior=%+.2f\tpfrom=%d",
                     Narrow(it[3]).c_str(), browser ? "browser" : "player", ly.wordSynced ? "word" : "line", inject, r.sing80, r.sing150, r.fix, (int)r.wrong, r.lockVocal, r.frac80, r.maxErr, r.finalErr, r.prior, r.priorFrom);
            LOG("%s", b);
            if (out) { fprintf(out, "%s\n", b); fflush(out); }
        }
    if (out) fclose(out);
    return 0;
}

// --sync-test <audio> <lrc file | "artist|title"> [--inject S | --sweep] [--browser | --both] [--truth file.lrc]
//             [--onset-eval] [--out results.tsv] [--trace trace.tsv] [--name label]
int RunList(int argc, wchar_t** argv, const std::wstring& listPath);
int RunTest(int argc, wchar_t** argv) {
    int at = -1;
    for (int i = 1; i + 2 < argc; i++) if (std::wstring(argv[i]) == L"--sync-test") { at = i; break; }
    for (int i = 1; i + 1 < argc; i++) if (std::wstring(argv[i]) == L"--sync-list") return RunList(argc, argv, argv[i + 1]);
    if (at < 0) return -1;
    std::wstring audio = argv[at + 1], lyr = argv[at + 2], outPath, tracePath, truthPath, name;
    double inject = 0.7, step = 0.25; bool sweep = false, browser = false, both = false, onsetEval = false;
    for (int i = 1; i < argc; i++) {
        std::wstring a = argv[i];
        auto next = [&]() { return i + 1 < argc ? std::wstring(argv[++i]) : std::wstring(); };
        if (a == L"--inject") inject = _wtof(next().c_str());
        else if (a == L"--sweep") sweep = true;
        else if (a == L"--step") step = _wtof(next().c_str());
        else if (a == L"--browser") browser = true;
        else if (a == L"--both") both = true;
        else if (a == L"--out") outPath = next();
        else if (a == L"--trace") tracePath = next();
        else if (a == L"--truth") truthPath = next();
        else if (a == L"--name") name = next();
        else if (a == L"--onset-eval") onsetEval = true;
    }
    if (name.empty()) { name = audio.substr(audio.find_last_of(L"\\/") + 1); }
    FILE* out = outPath.empty() ? nullptr : _wfopen(outPath.c_str(), L"ab");
    auto emit = [&](const char* fmt, auto... args) { char b[1024]; snprintf(b, sizeof b, fmt, args...); LOG("%s", b); if (out) { fprintf(out, "%s\n", b); fflush(out); } };

    // decode the whole file to 48 kHz stereo float, like the loopback capture delivers
    const uint32_t rate = 48000;
    ma_decoder_config dc = ma_decoder_config_init(ma_format_f32, 2, rate);
    ma_decoder dec;
    if (ma_decoder_init_file_w(audio.c_str(), &dc, &dec) != MA_SUCCESS) { emit("sync-test: cannot decode %s", Narrow(audio).c_str()); if (out) fclose(out); return 2; }
    std::vector<float> pcm;
    std::vector<float> blk(4096 * 2);
    for (;;) { ma_uint64 got = 0; ma_decoder_read_pcm_frames(&dec, blk.data(), 4096, &got); if (!got) break; pcm.insert(pcm.end(), blk.begin(), blk.begin() + got * 2); }
    ma_decoder_uninit(&dec);

    Lyrics ly;
    if (lyr.find(L'|') != std::wstring::npos && GetFileAttributesW(lyr.c_str()) == INVALID_FILE_ATTRIBUTES) {
        size_t bar = lyr.find(L'|');
        lyrics::Request(1, lyr.substr(bar + 1), lyr.substr(0, bar), L"", (double)pcm.size() / 2 / rate);
        for (int k = 0; k < 400 && !lyrics::Take(1, ly); k++) Sleep(100);
    } else ly = LoadLrc(lyr);
    if (ly.lines.empty()) { emit("sync-test: no lyrics for %s", Narrow(lyr).c_str()); if (out) fclose(out); return 3; }

    if (onsetEval) {
        Lyrics truth = truthPath.empty() ? ly : LoadLrc(truthPath);
        OnsetEval(pcm, rate, truth, out ? out : stdout, name);
        if (out) fclose(out);
        return 0;
    }
    std::vector<double> inj;
    if (sweep) for (double x = -1.5; x <= 1.5001; x += step) inj.push_back(x); else inj.push_back(inject);
    std::vector<bool> modes; if (both) modes = {false, true}; else modes = {browser};
    FILE* trace = tracePath.empty() ? nullptr : _wfopen(tracePath.c_str(), L"wb");
    g_dbg = trace;
    g_dbgWideOnly = GetEnvironmentVariableA("OVERCAST_WIDEONLY", nullptr, 0) != 0;
    uint32_t seed = 1;
    for (bool br : modes)
        for (double x : inj) {
            g_dbgTruth = x;
            RunResult r = RunOne(pcm, rate, ly, x, br, seed++, trace);
            emit("%s\t%s\t%s\t%+.2f\tlock=%.1f\ttlock=%.1f\tresid=%+.3f\tin80=%.2f\tworse=%.2f\tworse80=%.2f\tmax=%.2f\tfinal=%+.3f\tconf=%.2f", Narrow(name).c_str(), br ? "browser" : "player",
                 ly.wordSynced ? "word" : "line", x, r.lockVocal, r.targetVocal, r.resid, r.frac80, r.worse, r.worse80, r.maxErr, r.finalErr, r.conf);
        }
    if (trace) fclose(trace);
    if (out) fclose(out);
    return 0;
}
}
