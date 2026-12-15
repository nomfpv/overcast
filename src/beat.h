#pragma once
#include <vector>
#include <complex>
#include <cstdint>

// Tempo / beat / bar tracker and "shape of the music" detector, fed with the same mono stream as the vocal onset
// detector. Everything is indexed by stream sample, so times are exact and independent of the render frame rate.
namespace beat {
using FftFn = void (*)(std::vector<std::complex<float>>&);

struct Out {
    float conf = 0, barConf = 0, build = 0, breakdown = 0;
    double period = 0;      // seconds per beat (0 = unknown)
    double nextAt = 0;      // stream seconds when the next beat is heard (0 = no grid yet)
    int index = 0;          // number of that beat; % 4 == 0 is the bar's first beat once barConf is up
    int dropReturns = 0;    // counter: the kick came back after a build-up
};

class Tracker {
public:
    static constexpr int kRing = 2048, kMask = kRing - 1, kWin = 800;
    void Init(uint32_t rate, FftFn fft);     // full reset
    void Feed(const float* s, size_t n, uint64_t at);   // new mono samples starting at stream index `at`
    void Gap();                              // the stream stopped for a while (silence): forget the grid, keep the counters
    Out Get(double nowStream);
    double costMs = 0, worstMs = 0; long feeds = 0;   // time spent in Feed (test bookkeeping)               // state as of the newest fed sample, beat predicted after `nowStream`

private:
    void Restart(uint64_t at);
    void Frame(const float* x);
    void Slot();
    void Tempo();
    void AcfStep();
    void TempoFinish();
    void Beats();
    float Fold(double Pq, float* h, int& nb, double& ustar) const;
    float Rn(double lag) const;
    float Rm(double lag) const;
    float Sal(double T) const;

    FftFn fftFn = nullptr;
    uint32_t rate = 48000;
    int N = 1024, hop = 480, kMax = 298, be[6]{};
    std::vector<float> win, pend;
    std::vector<std::complex<float>> fft;
    uint64_t pendAt = 0;
    bool started = false;
    uint64_t t0 = 0;                 // sample index where frame 0 starts
    int64_t nf = 0;                  // frames computed
    float mag[512]{}, cprev[512]{}, lg2[512]{};
    bool havePrev = false;
    float level = 1e-4f, mu = 0, muL = 0; int nMu = 0;
    float nv[kRing]{}, sm[kRing]{}, sl[kRing]{};   // novelty raw and smoothed; low-band amplitude
    double lat = 0;                  // samples from a frame's start to the sound it reports (calibrated)

    // tempo and grid
    float rn[kWin / 2 + 1]{};
    int rnL = 0, acfLen = 0, acfL = 0, acfLag = 0;
    double acfR0 = 0;
    float xw[kWin]{};
    bool haveT = false, haveGrid = false;
    double P = 0;                    // beat period in frames
    double chP = 0, goodP = 0; int chN = 0;     // challenger tempo
    double ancF = 0; int64_t ancK = 0;   // beat ancK sits at frame position ancF
    double pending = 0;              // phase correction still to be slewed in (frames)
    int offN = 0; double lastU = 0;
    float conf = 0, fitRatio = 0, gridEvid = 0;
    int64_t kLast = 0, kDone = 0;

    // bars
    float slotAcc[4]{}; int slotN = 0, curSlot = -1, chSlot = -1, chBeats = 0;
    int shift = 0;
    float barConf = 0;

    // shape
    float accLo = 0, accHi = 0, accAll = 0, accCent = 0, accNov = 0; int accN = 0;
    float loF = 0, loPkHop = 0, loPk = 0, hiPk = 0;
    int64_t lastLowF = 0;
    struct SlotRec { float lo, hi, cent, hiRel; } recs[16]{};
    int nrec = 0;
    float build = 0, breakdown = 0, kickSeen = 0, buildTarget = 0, bdTarget = 0;
    int dropHold = 0, dropReturns = 0;
    bool playing = false;
    int kHi0 = 0;
};

// --beat-test <audio file> [--out file.tsv] [--clicks truth.txt] [--expect-bpm X]; returns -1 when not asked for.
int RunTest(int argc, wchar_t** argv);
}
