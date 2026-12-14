#pragma once
#include <vector>
#include <utility>
#include <cstdint>

// Listens to whatever the PC plays (WASAPI loopback) and turns it into musical signals.

// One 10 ms step of the vocal detector.
struct VocalFrame {
    double t = 0;       // NowSeconds() when this sound was played
    float onset = 0;    // local z-score (-2..4) of new sung partials appearing: high = a syllable starts
    float act = 0;      // that curve's ~0.3 s level against its ~10 s average (lags ~0.33 s): above 0 leans "singing"
};

struct MusicState {
    float low = 0, mid = 0, high = 0, total = 0;   // band levels, normalised to the song's own recent peaks
    float kick = 0, hat = 0, drop = 0;              // event pulses: jump to the hit strength, then decay
    int kicks = 0, hats = 0, drops = 0;             // event counters (compare to see a new event)
    float vocal = 0;                                // how much the mids stand out (singing)
    float sectionEnergy = 0.5f;                     // ~3 s energy vs the song's average (0..1)
    float distortion = 0;                           // loud and noisier than usual
    float silence = 1;                              // 1 = nothing playing
    float bpm = 0;                                  // tempo estimate from kick intervals (0 = unknown)
    double lastKickAt = 0;
    int vocalOnsets = 0;                            // counter of detected vocal onsets (compare to see a new one)
};

namespace analyzer {
bool Start();
MusicState State(double now);           // call once per frame
// Vocal onset curve since the last call: one sample per 10 ms of audio, (time on the NowSeconds clock when that
// sound was played, local z-score -2..4 of how strongly new sung partials appear). High values = a syllable starts.
// Times are corrected for the detector's own delay, so they line up with word starts.
std::vector<std::pair<double, float>> TakeVocalOnsets();
void TakeVocalFrames(std::vector<VocalFrame>& append);   // the same, appended without allocating
void Stop();
double SelfTest();   // --loopback-test: how much of our own sound the capture hears (logs the numbers)

// Offline test path: the exact same processing, fed with decoded audio and a simulated clock instead of WASAPI.
void TestBegin(uint32_t sampleRate);
void TestPush(const float* interleaved, uint32_t frames, int channels, double now);   // like one capture callback at `now`
}
