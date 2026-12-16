#include "beat.h"
#include "analyzer.h"
#include "common.h"
#include <cstdio>
#include <map>
#include <climits>

namespace sync { bool Decode(const std::wstring& path, std::vector<float>& pcm); }
namespace analyzer { const beat::Tracker& BeatTracker(); }

namespace beat {
namespace {
// How long after a frame's first sample the sound it reports was heard (ms, calibrated with synthetic clicks, see RunTest).
constexpr double kLatMs = 11.5;

// Soft tempo prior: flat from 80 to 185 BPM (hardtekk sits at 150-180, pop and rock at 90-140), Gaussian tails outside;
// steep above, so a 100 BPM song with busy hats is not reported as 200.
double Prior(double bpm) {
    double o = bpm < 80 ? std::log2(bpm / 80) / 0.35 : bpm > 185 ? std::log2(bpm / 185) / 0.12 : 0;
    return std::exp(-0.5 * o * o);
}
float Clamp(float v, float a = 0, float b = 1) { return v < a ? a : v > b ? b : v; }
}

void Tracker::Init(uint32_t r, FftFn f) {
    rate = r; fftFn = f;
    N = r >= 32000 ? 1024 : 512; hop = (int)(r / 100);
    kMax = std::min(N / 2 - 1, (int)(14000.0 * N / r));
    double hz = (double)r / N;
    static const double fe[6] = {30, 160, 420, 1500, 5000, 14000};
    be[0] = std::clamp((int)std::ceil(fe[0] / hz), 1, std::max(1, kMax - 4));
    for (int j = 1; j < 5; j++) be[j] = std::clamp(std::max(be[j - 1] + 1, (int)std::ceil(fe[j] / hz)), be[j - 1] + 1, std::max(be[j - 1] + 1, kMax - (4 - j)));
    be[5] = std::max(be[4] + 1, kMax + 1);
    kHi0 = std::min(kMax, (int)std::ceil(4000.0 / hz));
    win.resize(N); for (int i = 0; i < N; i++) win[i] = 0.5f - 0.5f * std::cos(6.2831853f * i / (N - 1));
    fft.assign(N, {});
    for (int k = 1; k < 512; k++) lg2[k] = std::log2((float)k);
    pend.clear(); pend.reserve(65536 + N);
    lat = kLatMs * 0.001 * r;
    kLast = 0; shift = 0; dropReturns = 0;
    Restart(0);
    started = false;
}

void Tracker::Restart(uint64_t at) {
    pend.clear(); pendAt = at; t0 = at; nf = 0; havePrev = false; started = true;
    level = 1e-4f; mu = muL = 0; nMu = 0;
    std::fill(nv, nv + kRing, 0.0f); std::fill(sm, sm + kRing, 0.0f); std::fill(sl, sl + kRing, 0.0f);
    std::fill(cprev, cprev + 512, 0.0f);
    acfLag = 0; goodP = 0; haveT = haveGrid = false; P = 0; chP = 0; chN = 0; pending = 0; offN = 0; lastU = 0; conf = 0; fitRatio = 0; gridEvid = 0; kDone = 0; ancF = 0; ancK = 0; rnL = 0;
    std::fill(slotAcc, slotAcc + 4, 0.0f); slotN = 0; curSlot = -1; chSlot = -1; chBeats = 0; barConf = 0;
    accLo = accHi = accAll = accCent = accNov = 0; accN = 0;
    loF = loPkHop = loPk = hiPk = 0; lastLowF = 0; nrec = 0;
    build = breakdown = kickSeen = buildTarget = bdTarget = 0; dropHold = 0; playing = false;
}

void Tracker::Gap() { Restart(pendAt + pend.size()); }

void Tracker::Feed(const float* s, size_t n, uint64_t at) {
    if (!fftFn) return;
    LARGE_INTEGER q0, q1, qf; QueryPerformanceCounter(&q0);   // cost bookkeeping, shown by --beat-test
    if (!started || at != pendAt + pend.size()) Restart(at);   // samples were lost: start over cleanly
    pend.insert(pend.end(), s, s + n);
    size_t used = 0;
    while (pend.size() - used >= (size_t)N) { Frame(pend.data() + used); used += hop; }
    if (used) { pend.erase(pend.begin(), pend.begin() + used); pendAt += used; }
    QueryPerformanceCounter(&q1); QueryPerformanceFrequency(&qf);
    double ms = (double)(q1.QuadPart - q0.QuadPart) * 1000.0 / (double)qf.QuadPart;
    costMs += ms; if (ms > worstMs) worstMs = ms; feeds++;
}

// One 10 ms step: spectral flux of a log spectrum in five bands (low end weighted most) plus the whole spectrum.
void Tracker::Frame(const float* x) {
    for (int i = 0; i < N; i++) fft[i] = {x[i] * win[i], 0.0f};
    fftFn(fft);
    float e = 0;
    for (int k = 1; k <= kMax; k++) { mag[k] = std::abs(fft[k]); e += mag[k]; }
    e /= kMax;
    level = std::max(e, level * 0.9995f);   // ~14 s memory of the loudest frames, as in the vocal detector
    float inv = 20.0f / std::max(level, 1e-7f), F[5], all = 0;
    for (int b = 0; b < 5; b++) {
        float s = 0;
        for (int k = be[b]; k < be[b + 1]; k++) {
            float c = std::log1p(mag[k] * inv), d = c - cprev[k];
            if (d > 0 && havePrev) s += d;
            cprev[k] = c;
        }
        all += s; F[b] = s / (be[b + 1] - be[b]);
    }
    float nr = 2 * F[0] + F[1] + 0.6f * (F[2] + F[3] + F[4]) + all / kMax;
    float n = 0;
    playing = e > 0.003f;
    if (havePrev && e > 2e-4f) {   // normalised by a slow (~2.5 s) running mean; digital silence stays 0
        nMu++;   // plain average at first, so one early spike does not set the scale for seconds
        mu += (nr - mu) * std::max(0.004f, 1.0f / nMu);
        muL += (nr - muL) * std::max(0.0006f, 1.0f / nMu);   // ~16 s: a quiet part must not blow its own wobble up to full scale
        n = Clamp(nr / std::max(std::max(mu, 0.3f * muL), 0.01f), 0, 6);
    }
    havePrev = true;
    nv[nf & kMask] = n;
    if (nf >= 2) {   // [1 2 1] smoothing, centred: frame nf-1 is final now
        int64_t a = (nf - 2) & kMask, b = (nf - 1) & kMask;
        sm[b] = 0.25f * nv[a] + 0.5f * nv[b] + 0.25f * n;
    }
    // shape features of this hop
    float lo = 0, hi = 0, cs = 0, ms = 0;
    for (int k = be[0]; k < be[1]; k++) lo += mag[k] * mag[k];
    for (int k = kHi0; k <= kMax; k++) hi += mag[k] * mag[k];
    for (int k = be[1]; k <= kMax; k++) { cs += lg2[k] * mag[k]; ms += mag[k]; }
    lo = std::sqrt(lo); hi = std::sqrt(hi);
    sl[nf & kMask] = lo;   // low-band amplitude per hop: how hard each beat hits the bass (bar position)
    accLo += lo; accHi += hi; accCent += ms > 1e-9f ? cs / ms : 0; accNov += n; accN++;
    nf++;

    // low band present / absent, at hop resolution (a kick is gone between hits, so "absent" needs seconds)
    loF += (lo - loF) * 0.22f;
    loPkHop = std::max(loPkHop * 0.9997f, loF);
    float rel = loF / std::max(loPkHop, 1e-9f);
    if (rel > 0.35f && playing) {
        if (nf - lastLowF > 120 && build > 0.4f && dropHold <= 0) { dropReturns++; dropHold = 300; }   // the kick is back after a build
        lastLowF = nf;
    }
    if (dropHold > 0) dropHold--;
    double absentS = (nf - lastLowF) * 0.01;
    float bd = (playing && kickSeen > 0.5f && absentS > std::max(1.0, haveT ? 2 * P * 0.01 : 1.0)) ? 1.0f : 0.0f;
    breakdown += (bd - breakdown) * (bd > 0 ? 0.02f : 0.04f);
    build += (buildTarget - build) * (dropHold > 0 ? 0.05f : buildTarget > build ? 0.0067f : 0.004f);

    Beats();
    if (nf % 50 == 0) Slot();
    if (nf % 50 == 25) Tempo();
    if (acfLag) AcfStep();
    if (pending != 0) { double s = pending * 0.06; ancF += s; pending -= s; if (std::abs(pending) < 1e-3) pending = 0; }
}

// Every 0.5 s: what the music looks like (low / high band level against the song's recent peaks, brightness).
void Tracker::Slot() {
    float lo = accLo / accN, hi = accHi / accN, ce = accCent / accN;
    accLo = accHi = accCent = accNov = 0; accN = 0;
    loPk = std::max(loPk * 0.992f, lo); hiPk = std::max(hiPk * 0.992f, hi);
    float rl = lo / std::max(loPk, 1e-9f), rh = hi / std::max(hiPk, 1e-9f);
    recs[nrec & 15] = {rl, std::log2(hi + 0.05f), ce, rh}; nrec++;
    if (rl > 0.35f) kickSeen += ((conf > 0.5f ? 1.0f : 0.0f) - kickSeen) * 0.12f; else kickSeen *= 0.992f;
    // build-up: high band and brightness climb steadily over ~4 s while the low band is weak or gone
    if (nrec < 8 || !playing) { buildTarget = 0; return; }
    float sh = 0, sc = 0, lm = 0, hn = 0;
    for (int i = 0; i < 8; i++) {
        const SlotRec& r = recs[(nrec - 8 + i) & 15];
        sh += (i - 3.5f) * r.hi; sc += (i - 3.5f) * r.cent;
        if (i >= 4) lm += r.lo * 0.25f;
        if (i >= 6) hn += r.hiRel * 0.5f;
    }
    // least-squares slopes over 4 s, per second: the high band's level in octaves of amplitude (a riser climbs ~0.3/s),
    // the brightness in octaves of centroid. The high band's own recent peak is no yardstick (it climbs with the riser).
    float a = Clamp(sh / 42 * 2 / 0.25f), b = Clamp(sc / 42 * 2 / 0.10f);
    float weak = Clamp((0.5f - lm) / 0.3f);
    float rise = hn > 0.15f && a > 0.2f ? 0.6f * a + 0.4f * b : 0.0f;
    buildTarget = dropHold > 0 ? 0.0f : Clamp(rise * weak * 1.3f);
}

float Tracker::Rn(double lag) const {
    if (lag < 1 || lag > rnL) return 0;
    int i = (int)lag; float f = (float)(lag - i);
    float a = rn[i], b = i + 1 <= rnL ? rn[i + 1] : rn[i];
    return std::max(0.0f, a + (b - a) * f);
}
// Autocorrelation peak near a lag: the larger of the two neighbouring integer lags, so a beat period that falls
// between two frames does not lose against one that happens to sit on a frame (which would fold 174 down to 87).
float Tracker::Rm(double lag) const {
    if (lag < 1 || lag > rnL) return 0;
    int i = (int)lag;
    return std::max(0.0f, i + 1 <= rnL && lag > i ? std::max(rn[i], rn[i + 1]) : rn[i]);
}
// Tempo salience: the autocorrelation at the beat, plus its multiples (so the beat wins over its double).
float Tracker::Sal(double T) const { return Rm(T) + (2 * T <= rnL ? 0.5f * Rm(2 * T) : 0.0f) + (4 * T <= rnL ? 0.25f * Rm(4 * T) : 0.0f); }

// Folds the smoothed novelty of the last 5 s onto one beat period (position = frames back from the newest frame),
// recent frames counting more. Returns peak / mean of the folded curve; ustar is where the peak is.
float Tracker::Fold(double Pq, float* h, int& nbOut, double& ustar) const {
    int nb = std::max(8, std::min(126, (int)Pq));
    double bw = Pq / nb;
    float ws[128];
    std::fill(h, h + nb, 0.0f); std::fill(ws, ws + nb, 0.0f);
    int64_t ref = nf - 2;
    int span = (int)std::min<int64_t>(500, ref - 1);
    double ub = 0;   // u modulo the period, stepped
    for (int u = 0; u <= span; u++, ub += 1) {
        if (ub >= Pq) ub -= Pq;
        float w = 1.0f - 0.75f * u / 500.0f, v = sm[(ref - u) & kMask] * w;
        double pos = ub / bw - 0.5;
        int b0 = (int)std::floor(pos); float fr = (float)(pos - b0);
        int i0 = (b0 + nb) % nb, i1 = (b0 + 1 + nb) % nb;
        h[i0] += v * (1 - fr); ws[i0] += w * (1 - fr);
        h[i1] += v * fr; ws[i1] += w * fr;
    }
    float g[128], mean = 0, peak = -1; int pb = 0;
    for (int i = 0; i < nb; i++) h[i] = ws[i] > 1e-6f ? h[i] / ws[i] : 0;
    for (int i = 0; i < nb; i++) { g[i] = 0.25f * h[(i + nb - 1) % nb] + 0.5f * h[i] + 0.25f * h[(i + 1) % nb]; mean += g[i]; }
    mean /= nb;
    for (int i = 0; i < nb; i++) if (g[i] > peak) { peak = g[i]; pb = i; }
    float y0 = g[(pb + nb - 1) % nb], y1 = g[pb], y2 = g[(pb + 1) % nb], d = y0 - 2 * y1 + y2;
    float off = d < -1e-9f ? Clamp(0.5f * (y0 - y2) / d, -0.5f, 0.5f) : 0.0f;
    ustar = (pb + 0.5 + off) * bw;
    nbOut = nb;
    std::copy(g, g + nb, h);
    return mean > 1e-6f ? peak / mean : 1.0f;
}

// Every 0.5 s: tempo from the autocorrelation of the last ~8 s of novelty, then the fine period and the phase from
// folding it onto the beat grid. The autocorrelation is the only sizeable part: it is computed 40 lags per hop
// (AcfStep), so no single frame pays for it.
void Tracker::Tempo() {
    int len = (int)std::min<int64_t>(kWin, nf - 2);
    if (len < 250) return;
    float m = 0;
    for (int i = 0; i < len; i++) m += sm[(nf - 2 - len + 1 + i) & kMask];
    m /= len;
    double r0 = 0;
    for (int i = 0; i < len; i++) { float w = 0.25f + 0.75f * i / (len - 1); xw[i] = (sm[(nf - 2 - len + 1 + i) & kMask] - m) * w; r0 += xw[i] * xw[i]; }
    if (r0 < 1e-4 * len) { conf *= 0.6f; return; }   // no novelty at all (silence)
    acfLen = len; acfL = std::min(kWin / 2, len / 2); acfR0 = r0; acfLag = 1;
}

void Tracker::AcfStep() {
    int end = std::min(acfLag + 39, acfL);
    for (int l = acfLag; l <= end; l++) {
        float a = 0;
        for (int i = 0; i + l < acfLen; i++) a += xw[i] * xw[i + l];
        rn[l] = (float)(a / (acfLen - l) / (acfR0 / acfLen));
    }
    acfLag = end + 1;
    if (acfLag > acfL) { acfLag = 0; TempoFinish(); }
}

void Tracker::TempoFinish() {
    int L = acfL;
    rnL = L;
    // a fast beat and its half tempo tie when the kick hits every beat; the faster one gets a small bonus (+10 % per octave)
    auto Score = [&](double T) { return Sal(T) * Prior(6000.0 / T) * (1 + 0.1 * std::log2(60.0 / T)); };
    double Tb = 30, best = -1; float sc[300]; int ns = 0;
    for (double T = 30; T <= std::min(100, L); T += 0.25) { sc[ns] = (float)Score(T); if (sc[ns] > best) { best = sc[ns]; Tb = T; } ns++; }
    int ib = (int)((Tb - 30) / 0.25), lo = ib, hi = ib;   // the plateau of near-equal scores around the best: its middle
    while (lo > 0 && sc[lo - 1] >= 0.97 * best) lo--;
    while (hi + 1 < ns && sc[hi + 1] >= 0.97 * best) hi++;
    double Pb = 30 + 0.25 * (lo + hi) * 0.5;
    bool first = false;
    if (!haveT) { P = Pb; haveT = true; first = true; }
    else if (std::abs(std::log2(Pb / P)) >= 0.06) {
        // another tempo wins: needs to be clearly better, several evaluations in a row (or the current lock is worthless).
        // Octaves are sticky, and most of all downwards: a kick on every beat must not be folded to half tempo.
        double scC = Score(P), scB = Score(Pb), ro = std::log2(Pb / P);
        bool octave = std::abs(std::abs(ro) - 1) < 0.08, slower = octave && ro > 0;
        double need = slower ? 1.5 : octave ? 1.2 : 1.12;
        int evals = slower ? 6 : 2;
        if (scB > need * scC || conf < 0.12f) {
            if (chN > 0 && std::abs(std::log2(Pb / chP)) < 0.06) chN++; else { chP = Pb; chN = 1; }
            if (chN >= evals || (conf < 0.12f && chN >= 1)) {
                if (conf < 0.12f && goodP > 0) {   // lock was lost (a break, a fill): come back in the octave it had before
                    double bc = Pb;
                    for (double c : {Pb * 0.5, Pb * 2}) if (c >= 30 && c <= 100 && std::abs(std::log2(c / goodP)) < std::abs(std::log2(bc / goodP)) && Score(c) >= 0.75 * scB) bc = c;
                    Pb = bc;
                }
                P = Pb; haveGrid = false; first = true; chN = 0;
                std::fill(slotAcc, slotAcc + 4, 0.0f); slotN = 0; chBeats = 0; curSlot = -1; chSlot = -1; barConf = 0;   // the new grid counts beats from scratch
            }
        } else chN = 0;
    } else chN = 0;

    // fine period: the one near the autocorrelation tempo whose folded curve is the peakiest
    float h[130]; int nb; double us; float ratio;
    double bestR = -1, bestP = P;
    for (int i = -5; i <= 5; i++) {
        double Pc = P * (1 + 0.005 * i);
        if (std::abs(Pc / Pb - 1) > 0.04) continue;
        float r = Fold(Pc, h, nb, us) * (1 - 0.004f * std::abs(i));
        if (r > bestR) { bestR = r; bestP = Pc; }
    }
    double newP = first ? bestP : P + 0.5 * (bestP - P);
    if (haveGrid) {   // keep the past beats where they were: move the anchor to the newest beat first
        int64_t mm = (int64_t)std::floor(((double)(nf - 1) - ancF) / P);
        ancF += mm * P; ancK += mm;
    }
    P = newP;

    ratio = Fold(P, h, nb, us);
    fitRatio = ratio;
    double ref = (double)(nf - 2);
    if (!haveGrid) {
        ancF = ref - us; ancK = kLast; kDone = ancK; haveGrid = true; pending = 0; offN = 0; lastU = us; gridEvid = 0.6f;
    } else if (ratio >= 1.25f) {
        double ug = std::fmod(ref - ancF, P); if (ug < 0) ug += P;
        double dl = ug - us;
        while (dl > P / 2) dl -= P;
        while (dl < -P / 2) dl += P;
        if (std::abs(dl) < 0.15 * P) { pending += 0.35 * dl; offN = 0; }
        else {   // the evidence says the grid sits somewhere else: only believe it when it keeps saying so
            double du = us - lastU;
            while (du > P / 2) du -= P;
            while (du < -P / 2) du += P;
            if (offN > 0 && std::abs(du) < 0.1 * P) offN++; else offN = 1;
            lastU = us;
            if (offN >= 4) { ancF += dl; pending = 0; offN = 0; }
        }
    }
    // confidence: how peaky the autocorrelation is at the tempo, and how well the onsets sit on the grid
    float pk = Clamp((Rn(P) - 0.12f) / 0.28f), fit = Clamp((ratio - 1.25f) / 0.7f);
    float target = std::sqrt(pk * fit) * gridEvid;
    conf += (target - conf) * (target > conf ? 0.5f : 0.4f);
    if (conf > 0.6f) goodP = P;
}

// Beats that have fully entered the data: add their low-band strength to the bar slot (beat index % 4).
void Tracker::Beats() {
    if (!haveGrid || P <= 0) return;
    int64_t fReady = nf - 2;
    for (int guard = 0; guard < 8; guard++) {
        int64_t k = kDone + 1;
        double B = ancF + (double)(k - ancK) * P;
        if (B + 8 > fReady) break;
        kDone = k;
        if (B < nf - kRing + 16) continue;
        int j0 = (int)std::floor(B + 0.5) - 2;
        float hit = 0;   // is there an onset where this beat was predicted? (the novelty is normalised to a mean of ~1)
        for (int j = j0; j <= j0 + 4; j++) hit = std::max(hit, sm[j & kMask]);
        gridEvid += (Clamp((hit - 1.2f) / 0.8f) - gridEvid) * 0.35f;
        float v = 0;
        for (int j = j0; j <= j0 + 8; j++) v = std::max(v, sl[j & kMask]);
        int s = (int)(k & 3);
        slotAcc[s] = slotAcc[s] * 0.88f + v; slotN++;
        if (slotN < 8) continue;
        int sb = 0; float sum = 0;
        for (int i = 0; i < 4; i++) { sum += slotAcc[i]; if (slotAcc[i] > slotAcc[sb]) sb = i; }
        if (curSlot < 0) { curSlot = sb; shift += (((4 - curSlot) & 3) - (shift & 3) + 4) & 3; }
        else if (sb != curSlot && slotAcc[sb] > 1.3f * slotAcc[curSlot]) {
            // the bar start moves rarely: another slot must stay clearly stronger for two bars
            if (sb == chSlot) chBeats++; else { chSlot = sb; chBeats = 1; }
            if (chBeats >= 8) { curSlot = sb; chBeats = 0; shift += (((4 - curSlot) & 3) - (shift & 3) + 4) & 3; }
        } else chBeats = 0;
        float others = (sum - slotAcc[curSlot]) / 3, ratio = slotAcc[curSlot] / std::max(others, 1e-6f);
        float tgt = Clamp((ratio - 1.05f) / 0.5f) * (conf > 0.3f ? 1.0f : 0.0f);
        barConf += (tgt - barConf) * 0.15f;
    }
}

Out Tracker::Get(double nowStream) {
    Out o;
    o.conf = conf; o.barConf = curSlot >= 0 ? barConf : 0; o.build = build; o.breakdown = breakdown; o.dropReturns = dropReturns;
    o.period = haveT ? P * hop / rate : 0;
    if (haveGrid && P > 0) {
        double fq = (nowStream * rate - lat - (double)t0) / hop;
        int64_t k = ancK + (int64_t)std::floor((fq - ancF) / P) + 1;
        if (k < kLast) k = kLast;   // never count backwards when the phase was nudged
        kLast = k;
        o.nextAt = ((double)t0 + (ancF + (double)(k - ancK) * P) * hop + lat) / rate;
        o.index = (int)(k + shift);
    }
    return o;
}

// ---------------------------------------------------------------- offline test
namespace {
// Independent low-band onsets (not the tracker's own spectrogram): two 150 Hz low-pass biquads, a 4 ms envelope,
// its rise over 10 ms; peaks above mean + 1.5 sigma, at least 120 ms apart.
std::vector<double> LowPeaks(const std::vector<float>& pcm, uint32_t rate, double bias) {
    struct Bq { double b0, b1, b2, a1, a2, z1 = 0, z2 = 0; double Do(double x) { double y = b0 * x + z1; z1 = b1 * x - a1 * y + z2; z2 = b2 * x - a2 * y; return y; } };
    double w0 = 6.2831853 * 150 / rate, al = std::sin(w0) / (2 * 0.7071), c = std::cos(w0), a0 = 1 + al;
    Bq q1{(1 - c) / 2 / a0, (1 - c) / a0, (1 - c) / 2 / a0, -2 * c / a0, (1 - al) / a0}, q2 = q1;
    size_t frames = pcm.size() / 2; int step = rate / 400;
    std::vector<float> ev; double e = 0, ae = 1 - std::exp(-1.0 / (rate * 0.004));
    for (size_t i = 0; i < frames; i++) {
        double y = q2.Do(q1.Do(0.5 * (pcm[i * 2] + pcm[i * 2 + 1])));
        e += (std::abs(y) - e) * ae;
        if (i % step == 0) ev.push_back((float)e);
    }
    std::vector<float> nov(ev.size(), 0.0f);
    for (size_t i = 4; i < ev.size(); i++) nov[i] = std::max(0.0f, ev[i] - ev[i - 4]);
    double mean = 0, var = 0;
    for (float v : nov) mean += v;
    mean /= std::max<size_t>(1, nov.size());
    for (float v : nov) var += (v - mean) * (v - mean);
    double thr = mean + 1.5 * std::sqrt(var / std::max<size_t>(1, nov.size()));
    std::vector<double> pk; int minGap = 48;
    for (size_t i = 8; i + 8 < nov.size(); i++) {
        if (nov[i] < thr) continue;
        bool mx = true;
        for (size_t j = i - 8; j <= i + 8; j++) if (nov[j] > nov[i]) { mx = false; break; }
        if (!mx) continue;
        double t = (double)i * step / rate - bias;
        if (!pk.empty() && (i - (size_t)((pk.back() + bias) * rate / step)) < (size_t)minGap) continue;
        pk.push_back(t);
    }
    return pk;
}
double Nearest(const std::vector<double>& v, double t) {
    if (v.empty()) return 1e9;
    auto it = std::lower_bound(v.begin(), v.end(), t);
    double d = 1e9;
    if (it != v.end()) d = *it - t;
    if (it != v.begin() && std::abs(*(it - 1) - t) < std::abs(d)) d = *(it - 1) - t;
    return d;
}
}

// --beat-test <audio> [--out f.tsv] [--clicks truth.txt (one time in seconds per line)] [--expect-bpm X]
int RunTest(int argc, wchar_t** argv) {
    int at = -1;
    for (int i = 1; i + 1 < argc; i++) if (std::wstring(argv[i]) == L"--beat-test") { at = i; break; }
    if (at < 0) return -1;
    std::wstring audio = argv[at + 1], outPath, clicksPath; double expect = 0; bool verbose = false;
    for (int i = 1; i < argc; i++) {
        std::wstring a = argv[i];
        if (a == L"--out" && i + 1 < argc) outPath = argv[++i];
        else if (a == L"--clicks" && i + 1 < argc) clicksPath = argv[++i];
        else if (a == L"--expect-bpm" && i + 1 < argc) expect = _wtof(argv[++i]);
        else if (a == L"--verbose") verbose = true;
    }
    FILE* out = outPath.empty() ? nullptr : _wfopen(outPath.c_str(), L"wb");
    auto emit = [&](const char* fmt, auto... args) { char b[1024]; snprintf(b, sizeof b, fmt, args...); LOG("%s", b); if (out) { fprintf(out, "%s\n", b); fflush(out); } };
    const uint32_t rate = 48000;
    std::vector<float> pcm;
    if (!sync::Decode(audio, pcm) || pcm.empty()) { emit("beat-test: cannot decode %s", Narrow(audio).c_str()); if (out) fclose(out); return 2; }
    std::vector<double> clicks;
    if (!clicksPath.empty()) if (FILE* cf = _wfopen(clicksPath.c_str(), L"rb")) { double v; while (fscanf(cf, "%lf", &v) == 1) clicks.push_back(v); fclose(cf); }

    analyzer::TestBegin(rate);
    size_t frames = pcm.size() / 2, chunk = rate / 100, pushed = 0;
    double dur = (double)frames / rate, nextLog = 0, lockT = -1;
    std::vector<double> bpmAll, bpmConf;
    std::map<int, std::pair<double, float>> pred;   // beat index -> predicted time (>= 100 ms ahead), confidence then
    float maxConf = 0;
    long nT = 0, nC = 0, nBuild = 0, nBd = 0, viol = 0, nOk = 0, nOkN = 0;
    int lastIdx = INT_MIN, lastDrops = 0;
    emit("t\tbpm\tconf\tbeatIndex\tbarConf\tbuild\tbreakdown");
    for (double t = 0; t < dur; t += 1.0 / 120) {
        while (pushed < frames && (double)(pushed + chunk) / rate <= t) {
            uint32_t n = (uint32_t)std::min(chunk, frames - pushed);
            analyzer::TestPush(pcm.data() + pushed * 2, n, 2, (double)(pushed + n) / rate);
            pushed += n;
        }
        MusicState S = analyzer::State(t);
        double bpm = S.beatPeriod > 0 ? 60.0 / S.beatPeriod : 0;
        nT++; if (S.beatConf > 0.5f) nC++;
        maxConf = std::max(maxConf, S.beatConf);
        if (S.drops != lastDrops) { lastDrops = S.drops; emit("drop\t%.2f", t); }
        if (S.build > 0.5f) nBuild++;
        if (S.breakdown > 0.5f) nBd++;
        if (bpm > 0) { bpmAll.push_back(bpm); if (S.beatConf > 0.5f) bpmConf.push_back(bpm); }
        if (S.nextBeatAt > 0) {
            if (S.beatIndex < lastIdx) viol++;
            lastIdx = S.beatIndex;
            if (S.nextBeatAt <= t) viol++;   // a predicted beat must lie ahead
            if (S.beatConf > 0.5f && S.nextBeatAt - t >= 0.1 && S.nextBeatAt < dur - 0.05) pred[S.beatIndex] = {S.nextBeatAt, S.beatConf};
        }
        if (expect > 0 && S.beatConf > 0.5f) {
            bool ok = std::abs(bpm / expect - 1) < 0.01;
            if (lockT < 0 && ok) lockT = t;
            if (lockT >= 0) { nOkN++; nOk += ok; }
        }
        if (t >= nextLog) {
            nextLog += 1.0;
            emit("%.0f\t%.1f\t%.2f\t%d\t%.2f\t%.2f\t%.2f", t, bpm, S.beatConf, S.beatIndex, S.barConf, S.build, S.breakdown);
        }
    }
    auto med = [](std::vector<double> v) { if (v.empty()) return 0.0; std::sort(v.begin(), v.end()); return v[v.size() / 2]; };
    // beat error against independent low-band onsets (and the true clicks when given)
    std::vector<double> peaks = LowPeaks(pcm, rate, 0.010), ds, dc;   // that detector hears onsets 10 ms late (measured on the synthetic clicks)
    for (auto& p : pred) {
        ds.push_back(std::abs(Nearest(peaks, p.second.first))); if (!clicks.empty()) dc.push_back(Nearest(clicks, p.second.first));
        if (verbose) emit("beat\t%d\t%.3f\tconf=%.2f\tlowpeak_ms=%.1f\tclick_ms=%.1f", p.first, p.second.first, p.second.second, Nearest(peaks, p.second.first) * 1000, clicks.empty() ? 0.0 : Nearest(clicks, p.second.first) * 1000);
    }
    double sumA = 0, medErr = 0; long within = 0;
    { std::vector<double> sd = ds; std::sort(sd.begin(), sd.end()); if (!sd.empty()) medErr = sd[sd.size() / 2]; }
    for (double d : ds) { sumA += d; within += d < 0.03; }
    emit("summary\tmedian_bpm=%.1f\tmedian_bpm_conf=%.1f\tmax_conf=%.2f\tconf>0.5=%.2f\tnon_monotonic=%ld\tbeats=%zu\tlowpeak_err_ms=%.1f\tlowpeak_med_ms=%.1f\twithin30ms=%.2f\tbuild>0.5=%.2f\tbreakdown>0.5=%.2f",
         med(bpmAll), med(bpmConf), maxConf, nT ? (double)nC / nT : 0.0, viol, pred.size(), ds.empty() ? -1.0 : sumA / ds.size() * 1000, medErr * 1000, ds.empty() ? 0.0 : (double)within / ds.size(),
         nT ? (double)nBuild / nT : 0.0, nT ? (double)nBd / nT : 0.0);
    if (!dc.empty()) {
        double sa = 0; long w15 = 0;
        for (double d : dc) { sa += std::abs(d); w15 += std::abs(d) < 0.015; }
        emit("clicks\tbeats=%zu\tmean_abs_ms=%.2f\tmedian_signed_ms=%.2f\twithin15ms=%.2f", dc.size(), sa / dc.size() * 1000, med(dc) * 1000, (double)w15 / dc.size());
        std::vector<double> db;   // bias of the independent detector against the true clicks
        for (double c : clicks) { double d = Nearest(peaks, c); if (std::abs(d) < 0.05) db.push_back(-d); }
        emit("lowpeak_detector_bias_ms=%.2f (n=%zu, after the 10 ms correction)", med(db) * 1000, db.size());
    }
    { const Tracker& tr = analyzer::BeatTracker(); emit("cost\tfeed_total_ms=%.1f\tper_state_call_us=%.2f\tworst_feed_ms=%.3f\tstate_calls=%ld", tr.costMs, tr.costMs * 1000 / std::max(1L, nT), tr.worstMs, nT); }
    if (expect > 0) emit("expect_bpm=%.1f\tfirst_lock_s=%.2f\tshare_within_1pct_after_lock=%.2f", expect, lockT, nOkN ? (double)nOk / nOkN : 0.0);
    if (out) fclose(out);
    return 0;
}
}
