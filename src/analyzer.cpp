#include "analyzer.h"
#include "common.h"
#include "beat.h"
#include "miniaudio.h"
#include <audioclient.h>
#include <mmdeviceapi.h>
#include <audioclientactivationparams.h>
#include <wrl/implements.h>
#include <atomic>
#include <mutex>
#include <thread>
#include <complex>

namespace analyzer {
namespace {
constexpr int kN = 2048;          // FFT size (~43 ms at 48 kHz)
constexpr size_t kRing = 1 << 16; // ~1.4 s of mono samples, so a slow frame never loses audio for the onset detector
ma_device g_dev;
bool g_ok = false, g_test = false;
std::mutex g_mu;
std::vector<float> g_ring(kRing, 0.0f);

uint64_t g_write = 0;             // samples written since start (never wraps in practice)
uint32_t g_rate = 48000;
std::atomic<double> g_lastSampleAt{0};
std::atomic<float> g_centerFocus{0.5f};   // stereo Mid / (Mid + Side) ratio for cleaner vocal isolation
float g_hann[kN]{};
bool g_hannInit = false;
// Capture clock: sample i was handed to the speakers at about g_base + i / rate. Callbacks arrive with jitter but
// never early, so the earliest arrival seen is the best estimate; it creeps up slowly to follow clock drift and
// re-anchors after a gap (loopback delivers nothing while the PC is silent).
double g_base = 0;
bool g_baseOk = false;

void Fft(std::vector<std::complex<float>>& a) {
    size_t n = a.size();
    for (size_t i = 1, j = 0; i < n; i++) {
        size_t bit = n >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) std::swap(a[i], a[j]);
    }
    for (size_t len = 2; len <= n; len <<= 1) {
        float ang = -6.2831853f / len;
        std::complex<float> wl(std::cos(ang), std::sin(ang));
        for (size_t i = 0; i < n; i += len) {
            std::complex<float> w(1);
            for (size_t k = 0; k < len / 2; k++) {
                auto u = a[i + k], v = a[i + k + len / 2] * w;
                a[i + k] = u + v; a[i + k + len / 2] = u - v;
                w *= wl;
            }
        }
    }
}

void Push(const float* s, uint32_t frames, int ch, double now) {
    if (frames == 0 || ch <= 0) return;
    double midE = 0, sideE = 0;
    {
        std::lock_guard<std::mutex> l(g_mu);
        if (ch == 2) {
            for (uint32_t i = 0; i < frames; i++) {
                float L = s[i * 2], R = s[i * 2 + 1];
                float m = 0.5f * (L + R), sd = 0.5f * (L - R);
                g_ring[g_write++ % kRing] = m;
                midE += m * m; sideE += sd * sd;
            }
        } else {
            for (uint32_t i = 0; i < frames; i++) {
                float v = 0;
                for (int c = 0; c < ch; c++) v += s[i * ch + c];
                float m = v / ch;
                g_ring[g_write++ % kRing] = m;
                midE += m * m;
            }
        }
        double b = now - (double)g_write / g_rate;
        if (!g_baseOk || b < g_base || b - g_base > 0.05) g_base = b;
        else g_base += 1e-6;
        g_baseOk = true;
    }
    if (midE + sideE > 1e-9) {
        float ratio = (float)(midE / (midE + sideE + 1e-9));
        g_centerFocus.store(g_centerFocus.load(std::memory_order_relaxed) * 0.85f + ratio * 0.15f, std::memory_order_relaxed);
    }
    g_lastSampleAt.store(now, std::memory_order_relaxed);
}

void OnData(ma_device* d, void*, const void* in, ma_uint32 frames) {
    if (in) Push((const float*)in, frames, (int)d->capture.channels, NowSeconds());
}

// ---------------------------------------------------------------- vocal onsets
// Spectral flux on a log spectrum in the voice band (150 Hz - 4 kHz, 21 ms frames every 10 ms), measured against
// the frame three hops back after a small max filter across frequency (SuperFlux: vibrato and held notes do not
// count as new). Drums raise every bin at once, so the median rise across the band is taken off: what is left is
// mostly new partials in part of the band, which is what a sung syllable starting looks like.
// The result is not thresholded into discrete onsets: every 10 ms frame is handed on as a local z-score
// (against the surrounding 0.4 s), because matching lyrics against the whole curve proved far more reliable than
// matching against picked peaks (83 % vs 48 % of 20 s windows right on 79 hand-aligned songs). Each choice here
// (band, frame size, lag, no peak picking, global median) was picked by that same measurement.
struct Onsets {
    uint32_t rate = 48000;
    int N = 2048, hop = 480, k0 = 0, k1 = 0, nb = 0;
    std::vector<float> win, pend, cur, p1, p2, p3, d, tmp;
    float slow = 0, act = 0;       // ~10 s average of the raw curve, and the ~0.3 s activity against it
    std::vector<std::complex<float>> fft;
    uint64_t pendAt = 0;           // stream index of pend[0]
    float level = 1e-4f;           // slow loudness reference for the log compression
    static constexpr int kHist = 64, kLook = 3, kBack = 40, kLag = 3;
    float odf[kHist]{}; uint64_t odfIdx[kHist]{}; int64_t frames = 0;
    std::vector<VocalFrame> out;   // t in stream samples / rate

    void Init(uint32_t r) {
        rate = r; N = r >= 32000 ? 1024 : 512; hop = (int)(r / 100);
        k0 = std::max(1, (int)(150.0 * N / r)); k1 = std::min(N / 2 - 2, (int)(4000.0 * N / r)); nb = k1 - k0 + 1;
        win.resize(N); for (int i = 0; i < N; i++) win[i] = 0.5f - 0.5f * std::cos(6.2831853f * i / (N - 1));
        fft.assign(N, {}); cur.assign(nb, 0); p1.assign(nb, 0); p2.assign(nb, 0); p3.assign(nb, 0); d.assign(nb, 0); tmp.assign(nb, 0);
        pend.clear(); pend.reserve(kRing + N); pendAt = 0; level = 1e-4f; frames = 0; out.clear(); slow = 0; act = 0;
        std::fill(std::begin(odf), std::end(odf), 0.0f);
    }
    // New mono samples starting at stream index `at` (a jump in `at` means samples were lost: start over cleanly).
    void Feed(const float* s, size_t n, uint64_t at) {
        if (at != pendAt + pend.size()) { pend.clear(); pendAt = at; }
        pend.insert(pend.end(), s, s + n);
        size_t used = 0;
        while (pend.size() - used >= (size_t)N) { Frame(pend.data() + used, pendAt + used); used += hop; }
        if (used) { pend.erase(pend.begin(), pend.begin() + used); pendAt += used; }
    }
    void Frame(const float* x, uint64_t at) {
        for (int i = 0; i < N; i++) fft[i] = x[i] * win[i];
        Fft(fft);
        float e = 0;
        for (int k = 0; k < nb; k++) { cur[k] = std::abs(fft[k0 + k]); e += cur[k]; }
        e /= nb;
        level = std::max(e, level * 0.9995f);   // ~14 s memory of the loudest frames
        float inv = 20.0f / std::max(level, 1e-7f);
        for (int k = 0; k < nb; k++) cur[k] = std::log1p(cur[k] * inv);
        for (int k = 0; k < nb; k++) {
            float pm = p3[k];
            if (k > 0) pm = std::max(pm, p3[k - 1]);
            if (k + 1 < nb) pm = std::max(pm, p3[k + 1]);
            d[k] = cur[k] - pm;
        }
        tmp = d;
        std::nth_element(tmp.begin(), tmp.begin() + nb / 2, tmp.end());
        float med = std::max(0.0f, tmp[nb / 2]), sum = 0;
        for (int k = 0; k < nb; k++) sum += std::max(0.0f, d[k] - med);
        float v = e > 1e-6f ? sum / nb : 0;
        p3.swap(p2); p2.swap(p1); p1 = cur;
        int64_t n = frames++;
        odf[n % kHist] = v; odfIdx[n % kHist] = at;
        Emit(n - kLook);
    }
    void Emit(int64_t c) {
        if (c < kBack) return;
        float m = 0, dv = 0; int cnt = 0;
        for (int64_t j = c - kBack; j <= c + kLook; j++) { m += odf[j % kHist]; cnt++; }
        m /= cnt;
        for (int64_t j = c - kBack; j <= c + kLook; j++) dv += std::abs(odf[j % kHist] - m);
        dv /= cnt;
        // the rise sits between this frame and the one kLag hops back
        double t = ((double)odfIdx[c % kHist] + N * 0.5 - hop * kLag * 0.5) / rate;

        float raw = odf[c % kHist];
        slow = slow <= 0 ? raw : slow + (raw - slow) * 0.001f;
        act += (std::clamp(raw / std::max(slow, 1e-6f) - 1.0f, -1.0f, 3.0f) - act) * 0.03f;
        out.push_back({t, std::clamp((raw - m) / std::max(dv, 1e-4f), -2.0f, 4.0f), act});
    }
};
Onsets g_det;

// ---------------------------------------------------------------- song fingerprint
// 32-bit sub-fingerprints every 20 ms (Haitsma & Kalker): 33 log-spaced bands from 300 Hz to 3 kHz of an ~85 ms
// frame; bit m = whether the energy difference between bands m and m+1 grew since the last frame. Loudness and EQ
// cancel out, so the same moment of a song gives (nearly) the same bits every time it plays.
struct Prints {
    uint32_t rate = 48000;
    int N = 4096, hop = 960;
    std::vector<float> win, pend;
    std::vector<std::complex<float>> fft;
    uint64_t pendAt = 0;
    int edge[34]{};
    float prev[33]{};
    bool havePrev = false;
    std::vector<PrintFrame> out;
    void Init(uint32_t r) {
        rate = r; N = r >= 32000 ? 4096 : 2048; hop = (int)(r / 50);
        win.resize(N); for (int i = 0; i < N; i++) win[i] = 0.5f - 0.5f * std::cos(6.2831853f * i / (N - 1));
        fft.assign(N, {}); pend.clear(); pendAt = 0; havePrev = false; out.clear();
        for (int m = 0; m <= 33; m++) {
            double f = 300.0 * std::pow(3000.0 / 300.0, m / 33.0);
            edge[m] = std::max(1, (int)std::lround(f * N / r));
            if (m > 0 && edge[m] <= edge[m - 1]) edge[m] = edge[m - 1] + 1;
        }
    }
    void Feed(const float* s, size_t n, uint64_t at) {
        if (at != pendAt + pend.size()) { pend.clear(); pendAt = at; havePrev = false; }
        pend.insert(pend.end(), s, s + n);
        size_t used = 0;
        while (pend.size() - used >= (size_t)N) { Frame(pend.data() + used, pendAt + used); used += hop; }
        if (used) { pend.erase(pend.begin(), pend.begin() + used); pendAt += used; }
    }
    void Frame(const float* x, uint64_t at) {
        for (int i = 0; i < N; i++) fft[i] = x[i] * win[i];
        Fft(fft);
        float e[33]; float total = 0;
        for (int m = 0; m < 33; m++) {
            float s = 0;
            for (int k = edge[m]; k < edge[m + 1]; k++) s += std::norm(fft[k]);
            e[m] = s; total += s;
        }
        uint32_t code = 0;
        if (havePrev)
            for (int m = 0; m < 32; m++) if ((e[m] - e[m + 1]) - (prev[m] - prev[m + 1]) > 0) code |= 1u << m;
        std::copy(e, e + 33, prev);
        havePrev = true;
        out.push_back({((double)at + N * 0.5) / rate, code, std::sqrt(total / N)});
    }
};
Prints g_prt;
beat::Tracker g_beat;
double g_beatBase = 0;
std::vector<PrintFrame> g_prints;
uint64_t g_read = 0;
std::vector<float> g_scratch;
std::vector<VocalFrame> g_onsets;
bool g_onsetHigh = false;
// Detector delay to take off the frame times (calibrated against hand-aligned word starts, see sync.cpp's harness).
constexpr double kOnsetLag = 0.05;

// running state of the band analysis
struct Run {
    struct Agc { float l = 1e-3f, m = 1e-3f, h = 1e-3f, t = 1e-3f; } pk;
    float lowA = 0.3f, highA = 0.3f, totSlow = 0.3f, flat = 0, flatA = -1, e3 = -1, eSong = -1;
    double lastKick = 0, lastHat = 0, lastDrop = 0, lastFrame = 0;
    float beatGate = 0, quietT = 0; bool beatGap = false; int dropSeen = 0;
    std::vector<double> kickTimes;
    MusicState state;
} g;
std::vector<std::complex<float>> g_buf(kN);

void Reset(uint32_t rate) {
    if (!g_hannInit) {
        for (int i = 0; i < kN; i++) g_hann[i] = 0.5f - 0.5f * std::cos(6.2831853f * i / (kN - 1));
        g_hannInit = true;
    }
    g_rate = rate; g_write = 0; g_read = 0; g_baseOk = false; g_lastSampleAt.store(0, std::memory_order_relaxed);
    std::fill(g_ring.begin(), g_ring.end(), 0.0f);

    g = Run{};
    g_det.Init(rate);
    g_prt.Init(rate);
    g_beat.Init(rate, &Fft);
    g_prints.clear();
    g_onsets.clear();
    g_scratch.reserve(kRing);
}

// Runs the onset detector over everything captured since the last call.
void DetectOnsets() {
    double base;
    {
        std::lock_guard<std::mutex> l(g_mu);
        if (g_write - g_read > kRing - 4096) g_read = g_write - (kRing - 4096);   // fell behind: drop the oldest
        size_t n = (size_t)(g_write - g_read);
        g_scratch.resize(n);
        for (size_t i = 0; i < n; i++) g_scratch[i] = g_ring[(g_read + i) % kRing];
        base = g_base;
    }
    size_t had = g_det.out.size(), n = g_scratch.size();
    if (n) { g_det.Feed(g_scratch.data(), n, g_read); g_prt.Feed(g_scratch.data(), n, g_read); g_beat.Feed(g_scratch.data(), n, g_read); }
    g_beatBase = base;
    for (auto& f : g_prt.out) { f.t += base; g_prints.push_back(f); }
    g_prt.out.clear();
    if (g_prints.size() > 1500) g_prints.erase(g_prints.begin(), g_prints.begin() + 500);   // nobody is reading them
    g_read += n;
    for (size_t i = had; i < g_det.out.size(); i++) {
        VocalFrame f = g_det.out[i];
        f.t += base - kOnsetLag;
        g_onsets.push_back(f);
        if (f.onset > 2.5f && !g_onsetHigh) g.state.vocalOnsets++;   // count rising edges, not frames
        g_onsetHigh = f.onset > 2.5f;
    }
    g_det.out.clear();
    if (g_onsets.size() > 2000) g_onsets.erase(g_onsets.begin(), g_onsets.begin() + 1000);   // nobody is reading them
}
}

// ---------------------------------------------------------------- capture of everything except this process
// Our own rain, thunder and lyric sound effects must not reach the vocal detector (sync would lock onto effects
// fired on word starts). WASAPI process loopback (Windows 10 2004+) can leave this process out; miniaudio cannot
// open it on desktop, so it is done here by hand. Older systems fall back to miniaudio's whole-mix loopback.
namespace {
std::thread g_capThread;
bool g_maDev = false;
std::atomic<bool> g_capRun{false};

struct ActivateDone : Microsoft::WRL::RuntimeClass<Microsoft::WRL::RuntimeClassFlags<Microsoft::WRL::ClassicCom>, Microsoft::WRL::FtmBase, IActivateAudioInterfaceCompletionHandler> {
    HANDLE ev = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    HRESULT hr = E_FAIL;
    ComPtr<IAudioClient> client;
    ~ActivateDone() { CloseHandle(ev); }
    STDMETHOD(ActivateCompleted)(IActivateAudioInterfaceAsyncOperation* op) override {
        ComPtr<IUnknown> u;
        if (SUCCEEDED(op->GetActivateResult(&hr, &u)) && SUCCEEDED(hr)) u.As(&client);
        SetEvent(ev);
        return S_OK;
    }
};

// Runs on its own thread; `ok` is set once the stream is running (or the attempt failed).
void ProcessLoopbackThread(std::atomic<int>* state) {
    HRESULT coHr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    using Fn = HRESULT(WINAPI*)(LPCWSTR, REFIID, PROPVARIANT*, IActivateAudioInterfaceCompletionHandler*, IActivateAudioInterfaceAsyncOperation**);
    HMODULE mm = LoadLibraryW(L"Mmdevapi.dll");
    Fn activate = mm ? (Fn)GetProcAddress(mm, "ActivateAudioInterfaceAsync") : nullptr;
    HANDLE ready = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    auto openStream = [&](ComPtr<IAudioClient>& client, ComPtr<IAudioCaptureClient>& cap, bool& isFloat, bool logFail) -> bool {
        client.Reset(); cap.Reset(); isFloat = true;
        auto fail = [&](const char* why, HRESULT hr) { if (logFail) LOG("analyzer: process loopback unavailable (%s 0x%08X)", why, (unsigned)hr); };
        if (!activate || !ready) { fail("no ActivateAudioInterfaceAsync", 0); return false; }
        AUDIOCLIENT_ACTIVATION_PARAMS ap{};
        ap.ActivationType = AUDIOCLIENT_ACTIVATION_TYPE_PROCESS_LOOPBACK;
        ap.ProcessLoopbackParams.TargetProcessId = GetCurrentProcessId();
        ap.ProcessLoopbackParams.ProcessLoopbackMode = PROCESS_LOOPBACK_MODE_EXCLUDE_TARGET_PROCESS_TREE;
        PROPVARIANT pv{};
        pv.vt = VT_BLOB; pv.blob.cbSize = sizeof ap; pv.blob.pBlobData = (BYTE*)&ap;
        auto done = Microsoft::WRL::Make<ActivateDone>();
        ComPtr<IActivateAudioInterfaceAsyncOperation> op;
        HRESULT hr = activate(VIRTUAL_AUDIO_DEVICE_PROCESS_LOOPBACK, __uuidof(IAudioClient), &pv, done.Get(), &op);
        if (FAILED(hr)) { fail("activate", hr); return false; }
        if (WaitForSingleObject(done->ev, 3000) != WAIT_OBJECT_0 || FAILED(done->hr) || !done->client) { fail("activation result", done->hr); return false; }
        client = done->client;
        WAVEFORMATEX wf{WAVE_FORMAT_IEEE_FLOAT, 2, 48000, 48000 * 8, 8, 32, 0};
        DWORD flags = AUDCLNT_STREAMFLAGS_LOOPBACK | AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM;
        hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED, flags, 200000, 0, &wf, nullptr);
        if (FAILED(hr)) {
            client = nullptr;
            done = Microsoft::WRL::Make<ActivateDone>();
            HRESULT hr2 = activate(VIRTUAL_AUDIO_DEVICE_PROCESS_LOOPBACK, __uuidof(IAudioClient), &pv, done.Get(), &op);
            if (FAILED(hr2) || WaitForSingleObject(done->ev, 3000) != WAIT_OBJECT_0 || FAILED(done->hr) || !done->client) { fail("re-activate", FAILED(hr2) ? hr2 : done->hr); return false; }
            client = done->client;
            wf = {WAVE_FORMAT_PCM, 2, 48000, 48000 * 4, 4, 16, 0};
            isFloat = false;
            hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED, flags, 200000, 0, &wf, nullptr);
            if (FAILED(hr)) { fail("initialize", hr); return false; }
        }
        if (FAILED(hr = client->SetEventHandle(ready))) { fail("event", hr); return false; }
        if (FAILED(hr = client->GetService(IID_PPV_ARGS(&cap)))) { fail("capture client", hr); return false; }
        if (FAILED(hr = client->Start())) { fail("start", hr); return false; }
        return true;
    };
    ComPtr<IAudioClient> client;
    ComPtr<IAudioCaptureClient> cap;
    bool isFloat = true;
    if (!openStream(client, cap, isFloat, true)) {
        state->store(-1);
    } else {
        state->store(1);
    }
    std::vector<float> buf;
    buf.reserve(4096);
    while (state->load() == 1 && g_capRun) {
        if (!cap) {
            Sleep(500);
            if (g_capRun && openStream(client, cap, isFloat, false)) LOG("analyzer: process loopback recovered");
            continue;
        }
        WaitForSingleObject(ready, 100);
        UINT32 n = 0;
        HRESULT pHr = cap->GetNextPacketSize(&n);
        if (pHr == AUDCLNT_E_DEVICE_INVALIDATED || pHr == AUDCLNT_E_SERVICE_NOT_RUNNING) {
            LOG("analyzer: audio device invalidated (0x%08X), reconnecting", (unsigned)pHr);
            if (client) client->Stop();
            cap.Reset(); client.Reset();
            continue;
        }
        while (SUCCEEDED(pHr) && n > 0) {
            BYTE* data = nullptr; UINT32 frames = 0; DWORD fl = 0;
            HRESULT bHr = cap->GetBuffer(&data, &frames, &fl, nullptr, nullptr);
            if (FAILED(bHr)) {
                if (bHr == AUDCLNT_E_DEVICE_INVALIDATED || bHr == AUDCLNT_E_SERVICE_NOT_RUNNING) {
                    if (client) client->Stop();
                    cap.Reset(); client.Reset();
                }
                break;
            }
            if (frames && !(fl & AUDCLNT_BUFFERFLAGS_SILENT)) {
                buf.resize(frames * 2);
                if (isFloat) memcpy(buf.data(), data, frames * 8);
                else for (UINT32 i = 0; i < frames * 2; i++) buf[i] = ((const int16_t*)data)[i] / 32768.0f;
                cap->ReleaseBuffer(frames);
                Push(buf.data(), frames, 2, NowSeconds());
            } else {
                cap->ReleaseBuffer(frames);   // silent packets do not bump g_lastSampleAt so gap/silence detection works
            }
            pHr = cap->GetNextPacketSize(&n);
        }
    }
    if (client) client->Stop();
    cap = nullptr; client = nullptr;
    if (ready) CloseHandle(ready);
    if (mm) FreeLibrary(mm);
    if (SUCCEEDED(coHr)) CoUninitialize();
}
}

bool Start() {
    Reset(48000);
    if (!GetEnvironmentVariableA("OVERCAST_LOOPBACK_ALL", nullptr, 0)) {   // (env: self-test comparison only)
        static std::atomic<int> state{0};
        state = 0;
        g_capRun = true;
        g_capThread = std::thread(ProcessLoopbackThread, &state);
        while (state.load() == 0) Sleep(5);
        if (state.load() == 1) {
            g_ok = true;
            LOG("analyzer: listening to every app except overcast at %u Hz", g_rate);
            return true;
        }
        g_capRun = false;
        g_capThread.join();
    }
    ma_device_config cfg = ma_device_config_init(ma_device_type_loopback);
    cfg.capture.format = ma_format_f32;
    cfg.capture.channels = 2;
    cfg.sampleRate = 48000;
    cfg.dataCallback = OnData;
    ma_backend backends[] = {ma_backend_wasapi};
    if (ma_device_init_ex(backends, 1, nullptr, &cfg, &g_dev) != MA_SUCCESS) { LOG("analyzer: loopback capture unavailable"); return false; }
    Reset(g_dev.sampleRate);
    if (ma_device_start(&g_dev) != MA_SUCCESS) { ma_device_uninit(&g_dev); return false; }
    g_ok = g_maDev = true;
    LOG("analyzer: listening to the whole mix (own sounds included) at %u Hz", g_rate);
    return true;
}
const beat::Tracker& BeatTracker() { return g_beat; }   // for --beat-test's cost report
void TestBegin(uint32_t sampleRate) { Reset(sampleRate); g_ok = true; g_test = true; }
void TestPush(const float* s, uint32_t frames, int ch, double now) { Push(s, frames, ch, now); }

MusicState State(double now) {
    MusicState& S = g.state;
    float dt = g.lastFrame > 0 ? (float)std::clamp(now - g.lastFrame, 0.0, 0.1) : (1.0f / 60.0f);
    g.lastFrame = now;
    // events decay smoothly between hits
    S.kick *= std::exp(-dt * 7.0f);
    S.hat *= std::exp(-dt * 12.0f);
    S.drop *= std::exp(-dt * 1.2f);
    if (!g_ok) return S;
    DetectOnsets();

    std::vector<std::complex<float>>& buf = g_buf;
    float raw[kN];
    {
        std::lock_guard<std::mutex> l(g_mu);
        uint64_t start = g_write + kRing - kN;
        for (int i = 0; i < kN; i++) raw[i] = g_ring[(start + i) % kRing];
    }
    for (int i = 0; i < kN; i++) buf[i] = raw[i] * g_hann[i];
    double lastAt = g_lastSampleAt.load(std::memory_order_relaxed);
    bool stale = now - lastAt > 0.3;   // loopback delivers nothing while the PC is silent
    Fft(buf);
    float hz = (float)g_rate / kN;
    auto band = [&](float f0, float f1) {
        int a = std::max(1, (int)(f0 / hz)), b = std::min(kN / 2 - 1, (int)(f1 / hz));
        float s = 0;
        for (int k = a; k <= b; k++) s += std::abs(buf[k]);
        return s / std::max(1, b - a + 1) / kN;
    };
    float rl = stale ? 0 : band(30, 150), rm = stale ? 0 : band(300, 3000), rh = stale ? 0 : band(5000, 14000), rt = stale ? 0 : band(30, 14000);
    bool playing = rt > 1e-6f;
    float dk = playing ? 1.0f : 0.0f;
    auto& pk = g.pk;
    pk.l = std::max(pk.l * (1 - 0.25f * dt * dk), rl);
    pk.m = std::max(pk.m * (1 - 0.25f * dt * dk), rm);
    pk.h = std::max(pk.h * (1 - 0.25f * dt * dk), rh);
    pk.t = std::max(pk.t * (1 - 0.12f * dt * dk), rt);
    bool quiet = pk.t < 2e-5f || !playing;
    float low = quiet ? 0 : rl / std::max(pk.l, 1e-6f), mid = quiet ? 0 : rm / std::max(pk.m, 1e-6f);
    float high = quiet ? 0 : rh / std::max(pk.h, 1e-6f), tot = quiet ? 0 : rt / std::max(pk.t, 1e-6f);
    S.low = low; S.mid = mid; S.high = high; S.total = tot;
    S.silence = Approach(S.silence, quiet ? 1.0f : 0.0f, 3.0f, dt);

    // spectral flatness compared with the song's own average (clamped to Nyquist + dt-independent smoothing)
    double lg = 0, ar = 0; int n = 0;
    int kLo = std::max(1, (int)(200 / hz)), kHi = std::min(kN / 2 - 1, (int)(12000 / hz));
    for (int k = kLo; k < kHi; k += 2) { double v = std::abs(buf[k]) / kN + 1e-9; lg += std::log(v); ar += v; n++; }
    float flat = n ? (float)(std::exp(lg / n) / (ar / n)) : 0;
    g.flat = Approach(g.flat, flat, 12.0f, dt);
    g.flatA = g.flatA < 0 ? flat : Approach(g.flatA, flat, 0.3f, dt);

    double ms = now * 1000;
    if (low > g.lowA * 1.3f + 0.08f && low > 0.45f && ms - g.lastKick > 160) {
        S.kick = std::min(1.0f, (low - g.lowA) * 1.8f + 0.25f);
        g.lastKick = ms; S.kicks++; S.lastKickAt = now;
        g.kickTimes.push_back(now);
        if (g.kickTimes.size() > 24) g.kickTimes.erase(g.kickTimes.begin());
    }
    if (high > g.highA * 1.4f + 0.06f && high > 0.35f && ms - g.lastHat > 110) { S.hat = 1; g.lastHat = ms; S.hats++; }
    if (tot > g.totSlow * 1.9f && g.totSlow < 0.4f && tot > 0.7f && ms - g.lastDrop > 4000) { S.drop = 1; g.lastDrop = ms; S.drops++; }
    g.lowA = Approach(g.lowA, low, 9.5f, dt);
    g.highA = Approach(g.highA, high, 13.0f, dt);
    g.totSlow = Approach(g.totSlow, tot, 0.9f, dt);
    S.distortion = Approach(S.distortion, (g.flat > g.flatA + 0.08f && tot > 0.55f) ? 1.0f : 0.0f, 6.0f, dt);
    float centerBoost = Lerp(0.75f, 1.25f, Clamp01((g_centerFocus.load(std::memory_order_relaxed) - 0.35f) / 0.5f));
    S.vocal = Approach(S.vocal, std::min(1.0f, mid * centerBoost / std::max(0.15f, (low + high) * 0.6f)), 5.0f, dt);
    if (playing) {
        g.e3 = g.e3 < 0 ? tot : g.e3 + (tot - g.e3) * (1 - std::exp(-dt * 0.9f));
        g.eSong = g.eSong < 0 ? tot : g.eSong + (tot - g.eSong) * (1 - std::exp(-dt * 0.06f));
        S.sectionEnergy = Clamp01(0.5f + (g.e3 - g.eSong) * 2.2f);
    }
    // tempo from the median kick interval
    if (g.kickTimes.size() >= 8) {
        double iv[24]; int ni = 0;
        for (size_t i = 1; i < g.kickTimes.size(); i++) { double dd = g.kickTimes[i] - g.kickTimes[i - 1]; if (dd > 0.25 && dd < 1.5) iv[ni++] = dd; }
        if (ni >= 5) { std::sort(iv, iv + ni); S.bpm = (float)(60.0 / iv[ni / 2]); }
    }
    // beat grid and shape from the tracker (speaker time = stream time + the capture clock). Loopback delivers nothing
    // while the PC is silent: after 1.5 s of that the grid is forgotten, and everything fades out at once.
    bool gapped = stale && now - lastAt > 1.5;
    if (gapped) { if (!g.beatGap) { g_beat.Gap(); g.beatGap = true; } } else g.beatGap = false;
    g.quietT = quiet ? g.quietT + dt : 0.0f;   // the gaps between hits of a sparse beat are not silence
    g.beatGate = Approach(g.beatGate, (stale || g.quietT > 0.3f) ? 0.0f : 1.0f, 6.0f, dt);
    beat::Out bo = g_beat.Get(now - g_beatBase);
    S.beatConf = bo.conf * g.beatGate; S.barConf = bo.barConf * g.beatGate;
    S.build = bo.build * g.beatGate; S.breakdown = bo.breakdown * g.beatGate;
    S.beatPeriod = bo.period; S.nextBeatAt = bo.nextAt > 0 ? bo.nextAt + g_beatBase : 0; S.beatIndex = bo.index;
    if (bo.dropReturns != g.dropSeen) {   // the kick came back after a build-up: that is a drop too
        g.dropSeen = bo.dropReturns;
        if (ms - g.lastDrop > 1500) { S.drop = 1; g.lastDrop = ms; S.drops++; }
    }
    return S;
}

std::vector<std::pair<double, float>> TakeVocalOnsets() { std::vector<std::pair<double, float>> v; for (auto& f : g_onsets) v.push_back({f.t, f.onset}); g_onsets.clear(); return v; }
void TakeVocalFrames(std::vector<VocalFrame>& append) { append.insert(append.end(), g_onsets.begin(), g_onsets.end()); g_onsets.clear(); }
void TakePrintFrames(std::vector<PrintFrame>& append) { append.insert(append.end(), g_prints.begin(), g_prints.end()); g_prints.clear(); }

// Plays a quiet 1 kHz tone from this process for 2 s and measures how loud the capture hears it.
// With the process excluded the level must not rise above the silence before it.
double SelfTest() {
    if (!g_ok) return -1;
    auto rms = [](double secs) {
        Sleep((DWORD)(secs * 1000));
        std::lock_guard<std::mutex> l(g_mu);
        double s = 0; size_t n = (size_t)(g_rate * 0.5);
        for (size_t i = 0; i < n; i++) { float v = g_ring[(g_write + kRing - 1 - i) % kRing]; s += v * v; }
        return std::sqrt(s / n) + (NowSeconds() - g_lastSampleAt.load(std::memory_order_relaxed) > 0.3 ? 0 : 1e-9);
    };
    double before = rms(1.0);
    ma_device_config pc = ma_device_config_init(ma_device_type_playback);
    pc.playback.format = ma_format_f32; pc.playback.channels = 2; pc.sampleRate = 48000;
    static double phase = 0;
    pc.dataCallback = [](ma_device*, void* out, const void*, ma_uint32 n) {
        float* o = (float*)out;
        for (ma_uint32 i = 0; i < n; i++) { float v = 0.05f * (float)std::sin(phase); phase += 6.2831853 * 1000 / 48000; o[i * 2] = o[i * 2 + 1] = v; }
    };
    ma_device play;
    if (ma_device_init(nullptr, &pc, &play) != MA_SUCCESS) return -2;
    ma_device_start(&play);
    double during = rms(1.5);
    ma_device_uninit(&play);
    LOG("analyzer self-test: capture rms before %.6f, while our tone plays %.6f (tone rms 0.035)", before, during);
    return during - before;
}

void Stop() {
    if (g_maDev) { ma_device_uninit(&g_dev); g_maDev = false; }
    if (g_capThread.joinable()) { g_capRun = false; g_capThread.join(); }
    g_ok = false;
}
}
