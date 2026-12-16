// Lyric sound effects: a tiny synthesiser (noise through a sweeping filter, sine/FM tones, clicks, one shared
// room reverb) and a "director" that turns lyric events into sounds that fit the moment and sit under the music.
// The main thread decides everything (which sound, how loud, random variation) and hands finished recipes to the
// audio thread through a lock-free ring; the audio thread only plays them, so nothing is allocated at trigger time.
#include "miniaudio.h"   // the implementation lives in audio.cpp
#include "lyric_sfx.h"
#include "lyric_events.h"
#include "kinetic.h"
#include "common.h"
#include <atomic>
#include <cstdio>
#include <cstring>
#include <xmmintrin.h>

namespace lyricsfx {
namespace {

// ---------------------------------------------------------------- recipes

// One sound: up to three layers (filtered noise, a gliding sine/FM tone, a click) under one envelope.
struct Spec {
    float delay = 0;                         // s after the trigger
    float gain = 0, pan = 0, width = 0;      // width: 0 mono noise .. 1 fully different noise left and right
    float send = 0.2f;                       // into the room reverb
    float atk = 0.002f, curve = 1, rel = 0.1f, len = 0;   // rise over atk as (t/atk)^curve, then exp fall; len = hard end
    float nAmt = 0; int nMode = 1;           // noise: 0 lowpass, 1 bandpass, 2 highpass
    float nF0 = 1000, nF1 = 1000, nSweep = 0.1f, nQ = 0.7f;   // cutoff moves f0 -> f1 (exponentially) over nSweep
    float tAmt = 0, tF0 = 100, tF1 = 100, tGlide = 0.05f;     // tone glides f0 -> f1 with this time constant
    float tDecay = 0;                        // tone's own decay (s); 0 = follows the envelope
    float fmRatio = 0, fmIdx = 0, fmDecay = 0;                // FM: modulator at f*ratio, index fading with fmDecay
    float cAmt = 0, cLp = 6000;              // click: a 1 ms burst through a lowpass
    int tag = 0;                             // 1 = the pre-chorus riser (can be cut)
};
void Finish(Spec& s) {
    if (s.len <= 0) s.len = std::max({s.atk + s.rel * 7, s.tDecay * 7 + 0.01f, 0.03f});
}

struct Mix { float gain = 0, lowpass = 20000, wet = 0.2f, rt60 = 1.5f; };
enum CmdType : uint8_t { CPlay, CStop, CMix };
// at: when the sound should start on the director's clock (0 = as soon as possible). A sound aimed at a future
// moment waits on the audio clock; one that arrives late skips ahead, so its end still lands where it should.
struct Cmd { CmdType type = CPlay; Spec s; Mix m; int tag = 0; double at = 0; };

// single producer (main thread), single consumer (audio thread)
struct Ring {
    static constexpr int N = 512;
    Cmd buf[N];
    std::atomic<uint32_t> head{0}, tail{0};
    bool Push(const Cmd& c) {
        uint32_t h = head.load(std::memory_order_relaxed);
        uint32_t used = h - tail.load(std::memory_order_acquire);
        // Reserve the last 8 slots exclusively for control commands (CMix / CStop) so mute/stop are never dropped
        uint32_t limit = c.type == CPlay ? (N - 8) : N;
        if (used >= limit) return false;
        buf[h % N] = c;
        head.store(h + 1, std::memory_order_release);
        return true;
    }
    bool Pop(Cmd& c) {
        uint32_t t = tail.load(std::memory_order_relaxed);
        if (t == head.load(std::memory_order_acquire)) return false;
        c = buf[t % N];
        tail.store(t + 1, std::memory_order_release);
        return true;
    }
};

// sin(2 pi p), parabolic approximation (error ~0.1 %), cheap enough for dozens of voices
inline float SinCycle(float p) {
    p -= std::floor(p);
    float x = p < 0.5f ? p : p - 1.0f;
    float y = 8 * x - 16 * x * std::fabs(x);
    return 0.225f * (y * std::fabs(y) - y) + y;
}
inline float White(uint32_t& s) { s ^= s << 13; s ^= s >> 17; s ^= s << 5; return (s >> 8) * (2.0f / 16777216.0f) - 1.0f; }

// ---------------------------------------------------------------- synth

struct Voice {
    Spec s;
    bool on = false;
    int64_t n = 0, stopAt = -1;       // samples since start (negative while delayed)
    float ic[4]{};                     // filter states, left and right
    double ph = 0, mph = 0;
    float clickE = 1, clickLp = 0;
    uint32_t r1 = 1, r2 = 2;
};

// Small feedback delay network: 8 lines, Hadamard mixing, damped. A room, not a hall.
struct Reverb {
    std::vector<float> buf[8], pre;
    int len[8]{}, pos[8]{}, preLen = 1, prePos = 0;
    float lp[8]{}, g[8]{}, damp = 0.5f, rt = 0;
    void Init(float sr) {
        const float ms[8] = {31.7f, 37.3f, 41.9f, 47.1f, 53.9f, 61.3f, 67.1f, 73.7f};
        for (int i = 0; i < 8; i++) { len[i] = (int)(ms[i] * 0.001f * sr); buf[i].assign(len[i], 0); pos[i] = 0; lp[i] = 0; }
        preLen = (int)(0.014f * sr); pre.assign(preLen, 0); prePos = 0;
        damp = 1 - std::exp(-2 * 3.14159265f * 4200 / sr);
        SetRt(1.5f, sr);
    }
    void SetRt(float r, float sr) {
        if (std::fabs(r - rt) < 0.01f) return;
        rt = r;
        for (int i = 0; i < 8; i++) g[i] = std::pow(10.0f, -3.0f * len[i] / (r * sr));
    }
    void Process(float in, float& oL, float& oR) {
        float x = pre[prePos]; pre[prePos] = in; if (++prePos >= preLen) prePos = 0;
        float o[8];
        for (int i = 0; i < 8; i++) { lp[i] += damp * (buf[i][pos[i]] - lp[i]); o[i] = lp[i]; }
        oL = (o[0] + o[2] + o[4] + o[6]) * 0.3f;
        oR = (o[1] + o[3] + o[5] + o[7]) * 0.3f;
        for (int h = 1; h < 8; h <<= 1)
            for (int i = 0; i < 8; i += h * 2)
                for (int j = i; j < i + h; j++) { float a = o[j], b = o[j + h]; o[j] = a + b; o[j + h] = a - b; }
        for (int i = 0; i < 8; i++) {
            buf[i][pos[i]] = o[i] * 0.35355339f * g[i] + x * ((i & 1) ? -0.3f : 0.3f);
            if (++pos[i] >= len[i]) pos[i] = 0;
        }
    }
};

struct Synth {
    static constexpr int kVoices = 48;
    float sr = 48000;
    Voice v[kVoices];
    Reverb rev;
    Mix mix;                                  // targets
    float gainS = 0, lpS = 20000, wetS = 0.2f, lpL = 0, lpR = 0;
    int64_t idle = 1 << 30;                   // samples since anything sounded
    uint32_t seed = 0x1234567u;
    int64_t softClipped = 0;
    float peak = 0;
    std::vector<float> busL, busR, busS;

    float hp[4]{}, hpA1 = 0, hpA2 = 0, hpA3 = 0;

    void Init(float rate) {
        sr = rate;
        rev.Init(sr);
        float g = std::tan(3.14159265f * 45 / sr), k = 1.41421356f;
        hpA1 = 1 / (1 + g * (g + k)); hpA2 = g * hpA1; hpA3 = g * hpA2;
        for (float& h : hp) h = 0;
        busL.assign(4096, 0); busR.assign(4096, 0); busS.assign(4096, 0);
        for (auto& x : v) x.on = false;
    }

    void Apply(const Cmd& c, double now) {   // now: the director's clock at the start of this buffer
        if (c.type == CMix) { mix = c.m; return; }
        if (c.type == CStop) {
            for (auto& x : v) if (x.on && x.s.tag == c.tag && x.stopAt < 0) x.stopAt = std::max<int64_t>(x.n, 0);
            return;
        }
        // a free voice, else the oldest non-riser voice (protect active pre-chorus risers from voice stealing)
        Voice* w = nullptr;
        for (auto& x : v) if (!x.on) { w = &x; break; }
        if (!w) {
            for (auto& x : v) if (x.s.tag != 1 && (!w || x.n > w->n)) w = &x;
            if (!w) { w = &v[0]; for (auto& x : v) if (x.n > w->n) w = &x; }
        }
        *w = Voice{};
        w->s = c.s; w->on = true;
        w->n = c.at > 0 ? (int64_t)std::llround((now - c.at - c.s.delay) * sr) : -(int64_t)(c.s.delay * sr);
        seed = seed * 1664525u + 1013904223u; w->r1 = seed | 1;
        seed = seed * 1664525u + 1013904223u; w->r2 = seed | 1;
        idle = 0;
    }

    static float Shape(const Spec& s, float t) {
        return t < s.atk ? std::pow(std::max(t, 0.0f) / s.atk, s.curve) : std::exp(-(t - s.atk) / s.rel);
    }
    // the hard end and a cut (riser stopped by the chorus) apply to every layer
    float Fade(const Voice& x, float t) const {
        float f = 1;
        if (t > x.s.len - 0.008f) f *= std::max(0.0f, (x.s.len - t) / 0.008f);
        if (x.stopAt >= 0) { float st = t - (float)(x.stopAt / sr); if (st > 0) f *= std::exp(-st / 0.03f); }
        return f;
    }

    // adds one voice into the dry buses and the reverb send
    void RunVoice(Voice& x, int frames) {
        const Spec& s = x.s;
        int i = 0;
        if (x.n < 0) { int64_t skip = std::min<int64_t>(frames, -x.n); x.n += skip; i = (int)skip; }
        float pa = (s.pan + 1) * 0.78539816f, gl = std::cos(pa), gr = std::sin(pa);
        while (i < frames && x.on) {
            int blk = std::min(16, frames - i);
            float t0 = (float)(x.n / sr), t1 = (float)((x.n + blk) / sr), tm = (t0 + t1) * 0.5f;
            float f0 = Fade(x, t0) * s.gain, f1 = Fade(x, t1) * s.gain;
            float e0 = Shape(s, t0) * f0, e1 = Shape(s, t1) * f1;
            // noise filter for this block
            float a1 = 0, a2 = 0, a3 = 0, k = 1, comp = 1;
            if (s.nAmt > 0) {
                float fc = s.nF0 * std::pow(s.nF1 / s.nF0, std::min(1.0f, tm / std::max(s.nSweep, 0.001f)));
                fc = std::clamp(fc, 20.0f, sr * 0.45f);
                float gg = std::tan(3.14159265f * fc / sr);
                k = 1 / s.nQ; a1 = 1 / (1 + gg * (gg + k)); a2 = gg * a1; a3 = gg * a2;
                // keep loudness about the same whatever the band width
                float bw = s.nMode == 0 ? fc : s.nMode == 1 ? fc / s.nQ : sr * 0.5f - fc;
                comp = std::clamp(std::sqrt(sr * 0.5f / std::max(bw, 1.0f)), 1.0f, 10.0f) * s.nAmt;
            }
            float f = s.tF1 + (s.tF0 - s.tF1) * std::exp(-tm / std::max(s.tGlide, 0.0005f));
            float te0 = e0, te1 = e1;   // the tone has its own decay, or follows the envelope
            if (s.tDecay > 0) {
                te0 = std::min(1.0f, t0 / 0.0012f) * std::exp(-t0 / s.tDecay) * f0;
                te1 = std::min(1.0f, t1 / 0.0012f) * std::exp(-t1 / s.tDecay) * f1;
            }
            float fmI = s.fmIdx * (s.fmDecay > 0 ? std::exp(-tm / s.fmDecay) : 1.0f);
            float dph = f / sr, dmph = f * s.fmRatio / sr;
            float cA = 1 - std::exp(-2 * 3.14159265f * s.cLp / sr), cD = std::exp(-1 / (0.0012f * sr));
            for (int j = 0; j < blk; j++, i++) {
                float fr = (float)j / blk;
                float e = e0 + (e1 - e0) * fr, fd = f0 + (f1 - f0) * fr;
                float nl = 0, nr = 0, mono = 0;
                if (s.nAmt > 0) {
                    float a = White(x.r1), b = White(x.r2);
                    float in[2] = {a, a + (b - a) * s.width};
                    float out[2];
                    for (int ch = 0; ch < 2; ch++) {
                        float& c1 = x.ic[ch * 2]; float& c2 = x.ic[ch * 2 + 1];
                        float v3 = in[ch] - c2, v1 = a1 * c1 + a2 * v3, v2 = c2 + a2 * c1 + a3 * v3;
                        c1 = 2 * v1 - c1; c2 = 2 * v2 - c2;
                        out[ch] = s.nMode == 0 ? v2 : s.nMode == 1 ? v1 * k : in[ch] - k * v1 - v2;
                    }
                    nl = out[0] * comp; nr = out[1] * comp;
                }
                if (s.tAmt > 0) {
                    float mod = s.fmRatio > 0 ? fmI * SinCycle((float)x.mph) : 0;
                    float tone = SinCycle((float)x.ph + mod * 0.15915494f) * s.tAmt;
                    x.ph += dph; if (x.ph > 1) x.ph -= 1;
                    x.mph += dmph; if (x.mph > 1) x.mph -= 1;
                    mono += tone * (te0 + (te1 - te0) * fr);
                }
                if (s.cAmt > 0 && x.clickE > 1e-4f) {   // the click ignores the envelope: it is the transient
                    x.clickLp += cA * (White(x.r1) * x.clickE - x.clickLp);
                    mono += x.clickLp * s.cAmt * 3.0f * fd;
                    x.clickE *= cD;
                }
                float L = nl * e * gl + mono * gl, R = nr * e * gr + mono * gr;
                busL[i] += L; busR[i] += R; busS[i] += (L + R) * 0.5f * s.send;
            }
            x.n += blk;
            if (t1 > s.len || (x.stopAt >= 0 && x.n - x.stopAt > (int64_t)(0.25 * sr))) x.on = false;
        }
    }

    // interleaved stereo float
    void Render(float* out, int frames) {
        unsigned csr = _mm_getcsr();
        _mm_setcsr(csr | 0x8040);   // flush denormals: decaying filters and reverb would otherwise crawl
        for (int off = 0; off < frames;) {
            int n = std::min(frames - off, (int)busL.size());
            RenderBlock(out + off * 2, n);
            off += n;
        }
        _mm_setcsr(csr);
    }
    void RenderBlock(float* out, int frames) {
        bool any = false;
        for (auto& x : v) if (x.on) { any = true; break; }
        float rtMax = mix.rt60 * 1.3f;
        if (!any && idle > (int64_t)(rtMax * sr)) {
            std::fill(out, out + frames * 2, 0.0f);
            // Keep smoothed mix parameters tracking targets while idle so wake-up doesn't ramp from stale gain/cutoff
            gainS = mix.gain; wetS = mix.wet; lpS = mix.lowpass;
            peak *= 0.9f;
            return;
        }
        std::fill(busL.begin(), busL.begin() + frames, 0.0f);
        std::fill(busR.begin(), busR.begin() + frames, 0.0f);
        std::fill(busS.begin(), busS.begin() + frames, 0.0f);
        for (auto& x : v) if (x.on) RunVoice(x, frames);
        idle = any ? 0 : idle + frames;
        rev.SetRt(mix.rt60, sr);
        float sm = 1 - std::exp(-1 / (0.02f * sr));
        float pk = 0;
        float lpA = 1 - std::exp(-2 * 3.14159265f * lpS / sr);
        for (int i = 0; i < frames; i++) {
            gainS += (mix.gain - gainS) * sm;
            wetS += (mix.wet - wetS) * sm;
            lpS += (mix.lowpass - lpS) * sm;
            // Recompute lowpass coefficient every 16 samples instead of per-sample expf (~16x faster)
            if ((i & 15) == 0) lpA = 1 - std::exp(-2 * 3.14159265f * lpS / sr);
            float rl, rr;
            rev.Process(busS[i], rl, rr);
            float L = busL[i] + rl * wetS * 4, R = busR[i] + rr * wetS * 4;
            lpL += lpA * (L - lpL); lpR += lpA * (R - lpR);
            // high-pass at 45 Hz: the song's kick and bass own the very bottom
            float io[2] = {lpL, lpR};
            for (int ch = 0; ch < 2; ch++) {
                float& c1 = hp[ch * 2]; float& c2 = hp[ch * 2 + 1];
                float v3 = io[ch] - c2, v1 = hpA1 * c1 + hpA2 * v3, v2 = c2 + hpA2 * c1 + hpA3 * v3;
                c1 = 2 * v1 - c1; c2 = 2 * v2 - c2;
                io[ch] = io[ch] - 1.41421356f * v1 - v2;
            }
            L = io[0] * gainS; R = io[1] * gainS;
            auto clip = [&](float s) {
                float m = std::fabs(s);
                if (m <= 0.6f) return s;
                softClipped++;
                return std::copysign(0.6f + 0.4f * std::tanh((m - 0.6f) / 0.4f), s);
            };
            L = clip(L); R = clip(R);
            out[i * 2] = L; out[i * 2 + 1] = R;
            pk = std::max(pk, std::max(std::fabs(L), std::fabs(R)));
        }
        peak = std::max(pk, peak * 0.9f);
    }
};

// ---------------------------------------------------------------- the director

enum Look { Cinematic, Neon, Editorial, Minimal };

// A sound character: one of four synth vocabularies plus how big the room is, how bright and how loud.
struct Char { int engine = Cinematic; float gain = 1, wet = 1, rt = 1, lp = 20000, swell = 1; const char* name = "cinematic"; };
// the lyric display's art directions, each with a sound that belongs to it
Char CharFor(const char* dir) {
    struct M { const char* dir; Char c; };
    static const M map[] = {
        {"Neon Night",    {Neon, 1.0f, 1.0f, 1.0f, 20000, 1.0f}},
        {"Editorial",     {Editorial, 1.0f, 1.0f, 1.0f, 20000, 0.8f}},
        {"Brutalist",     {Editorial, 1.1f, 0.35f, 0.7f, 20000, 0.6f}},    // hard and dry
        {"Cold Minimal",  {Minimal, 0.8f, 1.0f, 1.0f, 12000, 0.0f}},       // almost nothing
        {"Warm Analogue", {Cinematic, 0.95f, 0.9f, 1.0f, 7000, 0.9f}},     // soft, organic, no glassy top
        {"Dream",         {Cinematic, 0.85f, 2.0f, 1.6f, 11000, 1.2f}},    // airy and reverberant
        {"Hyper",         {Neon, 1.05f, 0.8f, 0.9f, 20000, 1.0f}},
        {"Terminal",      {Neon, 0.95f, 0.25f, 0.6f, 20000, 0.5f}},        // dry digital ticks
        {"Handwritten",   {Editorial, 0.85f, 0.8f, 1.0f, 6500, 0.7f}},     // soft paper and pencil
        {"Mono Punk",     {Editorial, 1.1f, 0.3f, 0.6f, 20000, 0.5f}},     // hard and dry
        {"Sunset Pop",    {Cinematic, 1.0f, 1.1f, 1.0f, 16000, 1.0f}},
        {"Velvet",        {Cinematic, 0.85f, 1.7f, 1.5f, 9000, 1.1f}},     // dark, soft, a long room
    };
    for (auto& m : map) if (dir && strcmp(dir, m.dir) == 0) { Char c = m.c; c.name = m.dir; return c; }
    return Char{};
}

struct Director {
    Rng rng;
    double clock = 0;
    float wordRate = 0;                 // words per second, leaky
    double lastTick = -9, lastBig = -9, lastDrop = -9, preAt = -1;
    float preLen = 7.5f;                // learned length of this song's pre-chorus (the riser aims at the chorus)
    bool riser = false;
    double riserEnd = -9, lastSwell = -9;
    double at = 0;                      // when the sounds being built should start (0 = now)
    struct Soon { double t; float x, y, gain; };
    std::vector<Soon> soon;             // hero hits already scheduled by HeroSoon
    int look = 0;
    Char ch;
    float mood = 0;
    std::vector<Cmd>* out = nullptr;

    float J(float a) { return rng.Range(1 - a, 1 + a); }
    static float Pan(float x) { return std::clamp((x - 0.5f) * 1.5f, -0.85f, 0.85f); }
    void Play(Spec s) { Finish(s); Cmd c; c.type = CPlay; c.s = s; c.at = at; out->push_back(c); }
    void Stop(int tag) { Cmd c; c.type = CStop; c.tag = tag; out->push_back(c); }
    static float SecGain(int sec) { return sec == 2 ? 1.0f : sec == 1 ? 0.7f : sec == 3 ? 0.55f : 0.45f; }

    void EndRiser(bool learn) {
        if (!riser) return;
        if (learn && preAt >= 0) { float l = (float)(clock - preAt); if (l > 2.5f && l < 16) preLen = l; }
        Stop(1);
        riser = false; riserEnd = clock;
    }

    // returns the gain it played at (0 = nothing)
    float Event(const lyricev::Event& e, bool skipTick) {
        using K = lyricev::Kind;
        const int L = look;
        // rides under the music: quiet in verses, present in choruses, a little lower when the song is very busy
        float g = SecGain(e.section) * (0.35f + 0.85f * mood) * (e.estimated ? 0.5f : 1.0f);
        if (mood > 0.8f) g *= 1 - (mood - 0.8f) * 1.5f;
        if (L == Minimal) g *= 0.55f;
        g *= ch.gain;
        bool masked = std::fabs(clock - lastBig) < 0.12;   // small sounds step back right after a big one
        float pan = Pan(e.x);
        auto base = [&](float gain) { Spec s; s.gain = gain; s.pan = pan; return s; };

        switch (e.kind) {
        case K::LineIn: {
            float d = std::clamp(e.duration, 0.12f, 1.2f), gg = g * e.strength * (clock - lastDrop < 0.3 ? 0.5f : 1.0f);
            bool up = e.y > 0.45f ? true : rng.F() < 0.35f;   // lines low on screen rise in, high ones settle down
            Spec s = base(gg * 0.5f);
            if (L == Minimal) {
                if (e.strength < 0.55f) return 0;
                s.nMode = 0; s.nF0 = s.nF1 = 900 * J(0.15f); s.nAmt = 0.4f; s.atk = d * 0.7f; s.curve = 1.6f; s.rel = 0.1f; s.gain *= 0.7f; s.send = 0.2f;
            } else if (L == Editorial) {   // a paper swish
                s.nMode = 2; s.nF0 = 1800 * J(0.15f); s.nF1 = 4500 * J(0.1f); s.nSweep = d; s.nAmt = 0.45f;
                s.atk = d * 0.5f; s.curve = 1.5f; s.rel = 0.05f; s.send = 0.06f; s.width = 0.3f;
            } else {                       // air moving with the line; neon is a narrower, laser-like band
                s.nMode = 1; s.nQ = L == Neon ? 4.0f : 0.9f;
                float lo = (L == Neon ? 600 : 350) * J(0.15f), hi = (L == Neon ? 4200 : 2600) * J(0.15f);
                s.nF0 = up ? lo : hi; s.nF1 = up ? hi : lo; s.nSweep = d;
                s.nAmt = L == Neon ? 0.4f : 0.55f; s.atk = d * 0.8f; s.curve = 2.2f; s.rel = 0.07f + 0.1f * d;
                s.width = 0.6f; s.send = 0.22f;
                if (L == Neon) { s.tAmt = 0.06f; s.tF0 = 70; s.tF1 = 140; s.tGlide = d; s.fmRatio = 1.41f; s.fmIdx = 2.5f; }
            }
            Play(s);
            return s.gain;
        }
        case K::LineOut: {
            float d = e.duration;
            if (d < 0.05f || L == Minimal) return 0;
            Spec s = base(g * e.strength * 0.32f);
            if (L == Editorial) { s.nMode = 2; s.nF0 = 3000; s.nF1 = 1200; s.nSweep = d; s.nAmt = 0.4f; s.atk = 0.01f; s.rel = d * 0.3f; s.send = 0.05f; s.gain *= 0.8f; }
            else {                         // a soft tape-like fall
                s.nMode = L == Neon ? 1 : 0; s.nQ = 2; s.nF0 = 3200 * J(0.1f); s.nF1 = 260 * J(0.1f); s.nSweep = d * 1.3f; s.nAmt = 0.45f;
                s.atk = 0.015f; s.rel = d * 0.45f; s.width = 0.5f; s.send = 0.3f;
                s.tAmt = 0.12f; s.tF0 = 190 * J(0.1f); s.tF1 = 70; s.tGlide = d * 0.6f; s.tDecay = d * 0.5f; s.fmRatio = 0.5f; s.fmIdx = 0.8f;
                if (L == Neon) { s.tF0 = 95; s.tF1 = 60; s.fmRatio = 1.41f; s.fmIdx = 3; s.tAmt = 0.06f; }
            }
            Play(s);
            return s.gain;
        }
        case K::WordOn: {
            if (e.estimated || L == Minimal || skipTick) return 0;
            // dense runs (fast rap) become a soft texture instead of a rattle
            bool dense = wordRate > 5;
            if (clock - lastTick < (dense ? 0.06 : 0.075)) return 0;
            if (wordRate > 7 && rng.F() < 0.4f) return 0;
            float dg = wordRate > 3 ? std::sqrt(3 / wordRate) : 1.0f;
            Spec s = base(g * e.strength * 0.28f * dg * (masked ? 0.5f : 1.0f));
            if (dense) s.pan = std::clamp(pan + rng.Range(-0.15f, 0.15f), -0.9f, 0.9f);
            if (L == Neon) {               // a tiny electric tick
                s.cAmt = dense ? 0 : 0.4f; s.cLp = 9000; s.nMode = 2; s.nF0 = s.nF1 = 6000 * J(0.2f); s.nAmt = 0.3f;
                s.atk = 0.001f; s.rel = dense ? 0.006f : 0.008f; s.tAmt = 0.12f; s.tF0 = s.tF1 = 120 * J(0.15f); s.fmRatio = 1.41f; s.fmIdx = 4; s.tDecay = 0.018f;
                s.gain *= 0.95f; s.send = 0.1f;
            } else if (L == Editorial) {   // a soft type tap
                s.tAmt = 0.35f; s.tF0 = s.tF1 = 1500 * J(0.08f); s.tDecay = 0.007f; s.nMode = 1; s.nF0 = s.nF1 = 2200 * J(0.15f); s.nQ = 1;
                s.nAmt = 0.35f; s.atk = 0.001f; s.rel = 0.01f; s.cAmt = dense ? 0 : 0.2f; s.cLp = 4000; s.send = 0.05f;
            } else {                       // a soft, tight breath-tick
                s.nMode = 1; s.nQ = 1.4f; s.nF0 = s.nF1 = (dense ? 2500 : 4200) * J(0.2f); s.nAmt = 0.5f;
                s.atk = 0.0015f; s.rel = (dense ? 0.009f : 0.016f) * J(0.2f); s.cAmt = dense ? 0 : 0.35f; s.cLp = 7000; s.send = 0.12f;
            }
            Play(s);
            lastTick = clock;
            return s.gain;
        }
        case K::HeroSoon: {
            // The hit is scheduled now, on the audio clock, for the exact moment the word lights; the HeroOn that
            // follows is then only a confirmation. A reverse swell runs into it, unless the pre-chorus riser owns
            // that moment (stacking both makes the chorus entry muddy).
            if (e.estimated || e.duration <= 0.05f) return 0;
            double T = clock + e.duration;
            lyricev::Event h = e; h.kind = K::HeroOn;
            at = T;
            float gh = Event(h, false);
            bool riserOwns = riser || clock - riserEnd < 1.5;
            if (gh > 0 && !riserOwns && ch.swell > 0 && L != Minimal && clock - lastSwell > 3) {
                float sl = std::clamp(e.duration, 0.4f, 1.0f);
                Spec s = base(g * (0.4f + 0.6f * e.strength) * 0.3f * ch.swell); s.tag = 2;
                s.nMode = L == Editorial ? 2 : 1; s.nQ = L == Neon ? 3.0f : 0.9f;
                s.nF0 = L == Editorial ? 1500 : 500; s.nF1 = L == Neon ? 5000 : 7000; s.nSweep = sl; s.nAmt = 0.5f;
                s.atk = sl; s.curve = 3.2f; s.rel = 0.006f; s.len = sl + 0.03f; s.width = 1; s.send = 0.12f;
                at = T - sl;
                Play(s);
                lastSwell = clock;
            }
            at = 0;
            if (gh > 0) { if (soon.size() >= 16) soon.erase(soon.begin()); soon.push_back({T, e.x, e.y, gh}); }
            return gh;
        }
        case K::HeroOn: {
            if (at == 0) {   // already played if a HeroSoon scheduled it
                for (size_t i = 0; i < soon.size();) {
                    auto& p = soon[i];
                    if (clock - p.t > 1.0) { soon.erase(soon.begin() + i); continue; }
                    if (std::fabs(clock - p.t) < 0.15 && std::fabs(p.x - e.x) < 0.08f && std::fabs(p.y - e.y) < 0.08f) {
                        float gp = p.gain; soon.erase(soon.begin() + i); lastBig = clock; return -gp;
                    }
                    i++;
                }
            }
            float big = e.strength;
            bool chorus = e.section == 2 || big > 0.95f;
            Spec s = base(g * (0.55f + 0.45f * big) * 0.75f);
            if (L == Minimal) { s.tAmt = 0.5f; s.tF0 = 95 * J(0.05f); s.tF1 = 58; s.tGlide = 0.04f; s.tDecay = 0.18f; s.atk = 0.002f; s.rel = 0.18f; s.send = 0.15f; Play(s); if (at == 0) lastBig = clock; return s.gain; }
            if (L == Editorial) {          // a stamp
                s.tAmt = 0.8f; s.tF0 = 175 * J(0.05f); s.tF1 = 88; s.tGlide = 0.02f; s.tDecay = 0.1f;
                s.nMode = 1; s.nF0 = s.nF1 = 1300 * J(0.1f); s.nQ = 0.8f; s.nAmt = 0.5f; s.atk = 0.001f; s.rel = 0.045f;
                s.cAmt = 0.4f; s.cLp = 2500; s.send = 0.08f; s.gain *= 0.93f;
                Play(s); if (at == 0) lastBig = clock; return s.gain;
            }
            // a short sub thump with a clean transient
            s.tAmt = 0.85f; s.tF0 = 140 * J(0.06f); s.tF1 = 58; s.tGlide = 0.04f; s.tDecay = (L == Neon ? 0.13f : 0.17f) * (0.8f + 0.4f * big);
            s.cAmt = 0.45f; s.cLp = 3500; s.nMode = 0; s.nF0 = 900; s.nF1 = 300; s.nSweep = 0.1f; s.nAmt = 0.35f;
            s.atk = 0.002f; s.rel = 0.07f; s.send = 0.22f;
            Play(s);
            if (L == Neon) {               // the switch-on: flicker, buzz, then a faint hum glow
                float dl[3] = {0, rng.Range(0.028f, 0.04f), rng.Range(0.07f, 0.09f)}, gs[3] = {1, 0.6f, 0.8f};
                for (int i = 0; i < 3; i++) {
                    Spec b = base(s.gain * 0.5f * gs[i]); b.delay = dl[i];
                    b.cAmt = 0.5f; b.cLp = 8000; b.tAmt = 0.25f; b.tF0 = b.tF1 = 95; b.fmRatio = 1.41f; b.fmIdx = 5; b.tDecay = 0.022f;
                    b.nMode = 2; b.nF0 = b.nF1 = 5000; b.nAmt = 0.2f; b.atk = 0.001f; b.rel = 0.01f; b.send = 0.15f;
                    Play(b);
                }
                Spec h = base(s.gain * 0.5f); h.delay = 0.09f; h.tAmt = 0.08f; h.tF0 = h.tF1 = 95; h.fmRatio = 2; h.fmIdx = 1.2f;
                h.atk = 0.03f; h.rel = 0.35f; h.send = 0.3f; Play(h);
            }
            if (chorus) {                  // glassy shimmer on chorus heroes
                Spec h = base(g * 0.5f * big); h.nMode = 2; h.nF0 = 6500 * J(0.1f); h.nF1 = 10500; h.nSweep = 0.4f; h.nAmt = 0.28f;
                h.atk = 0.004f; h.rel = 0.32f; h.width = 1; h.send = 0.55f; Play(h);
            }
            if (at == 0) lastBig = clock;
            return s.gain;
        }
        case K::Carry: {
            if (L == Minimal) return 0;
            float d = std::clamp(e.duration, 0.2f, 1.0f);
            Spec s = base(g * e.strength * 0.4f);
            if (L == Editorial) { s.nMode = 2; s.nF0 = 2500; s.nF1 = 4000; s.gain *= 0.85f; s.send = 0.05f; }
            else { s.nMode = 1; s.nQ = L == Neon ? 6.0f : 2.2f; s.nF0 = (L == Neon ? 900 : 700) * J(0.1f); s.nF1 = (L == Neon ? 3600 : 2200) * J(0.1f); s.send = 0.25f; }
            s.nSweep = d; s.nAmt = 0.4f; s.atk = d * 0.6f; s.curve = 1.6f; s.rel = d * 0.3f; s.width = 0.5f;
            if (L == Neon) { s.tAmt = 0.04f; s.tF0 = 80; s.tF1 = 160; s.tGlide = d; s.fmRatio = 1.41f; s.fmIdx = 2; s.nAmt = 0.3f; }
            Play(s);
            return s.gain;
        }
        case K::CameraMove: {
            if (L == Minimal) return 0;
            float d = std::clamp(e.duration, 0.1f, 1.5f);
            Spec s = base(g);
            switch (e.variant) {
            case 3:   // cut: a sharp, short edit sound (skipped when the drop impact takes the moment)
                if (clock - lastDrop < 0.3) return 0;
                s.gain *= 0.55f; s.cAmt = 0.7f; s.cLp = L == Editorial ? 3000 : 10000; s.nMode = 2; s.nF0 = s.nF1 = 3500; s.nAmt = 0.5f;
                s.atk = 0.001f; s.rel = 0.02f; s.send = 0.15f;
                if (L != Editorial) { s.tAmt = 0.4f; s.tF0 = 90; s.tF1 = 45; s.tGlide = 0.03f; s.tDecay = 0.09f; }
                lastBig = clock;
                break;
            case 4:   // whip: a fast, steep swish
                s.gain *= 0.6f; s.nMode = L == Editorial ? 2 : 1; s.nQ = L == Neon ? 3.0f : 1.1f; s.nF0 = 900 * J(0.1f); s.nF1 = 7000 * J(0.1f);
                s.nSweep = d * 0.4f; s.nAmt = 0.7f; s.atk = d * 0.35f; s.curve = 3; s.rel = 0.045f; s.width = 0.7f; s.send = 0.2f;
                break;
            case 2:   // push in: a low swell
                s.gain *= 0.4f; s.nMode = 0; s.nF0 = 180; s.nF1 = 1800; s.nSweep = d * 0.7f; s.nAmt = 0.5f; s.atk = d * 0.7f; s.curve = 2.5f; s.rel = 0.06f;
                s.tAmt = 0.15f; s.tF0 = 50; s.tF1 = 70; s.tGlide = d; s.width = 0.6f; s.send = 0.2f;
                if (L == Editorial) { s.tAmt = 0; s.gain *= 0.7f; }
                break;
            default:  // pan: a gentle wide sweep
                s.gain *= L == Editorial ? 0.2f : 0.35f; s.nMode = L == Editorial ? 2 : L == Neon ? 1 : 0; s.nQ = 1.5f;
                s.nF0 = L == Editorial ? 1500 : 250 * J(0.1f); s.nF1 = L == Editorial ? 3000 : 1400 * J(0.1f);
                s.nSweep = d * 0.6f; s.nAmt = 0.5f; s.atk = d * 0.55f; s.curve = 1.5f; s.rel = d * 0.35f; s.width = 0.9f; s.send = 0.25f;
                break;
            }
            Play(s);
            return s.gain;
        }
        case K::Drop: {
            EndRiser(true);
            lastDrop = lastBig = clock;
            Spec s = base(g * 0.9f); s.pan *= 0.3f;
            if (L == Minimal) { s.tAmt = 0.6f; s.tF0 = 80; s.tF1 = 40; s.tGlide = 0.06f; s.tDecay = 0.35f; s.atk = 0.002f; s.rel = 0.3f; s.send = 0.3f; Play(s); return s.gain; }
            if (L == Editorial) {
                s.tAmt = 0.9f; s.tF0 = 90; s.tF1 = 45; s.tGlide = 0.05f; s.tDecay = 0.4f; s.cAmt = 0.6f; s.cLp = 3000;
                s.nMode = 1; s.nF0 = s.nF1 = 900; s.nQ = 0.7f; s.nAmt = 0.5f; s.atk = 0.001f; s.rel = 0.12f; s.send = 0.2f;
                Play(s); return s.gain;
            }
            // a wide impact: sub drop, a crack and a room bloom
            s.tAmt = 1.0f; s.tF0 = 72; s.tF1 = 38; s.tGlide = 0.2f; s.tDecay = 0.7f; s.cAmt = 0.8f; s.cLp = 6000;
            s.atk = 0.001f; s.rel = 0.5f; s.send = 0.3f;
            Play(s);
            Spec c = base(g * 0.9f); c.pan = 0; c.nMode = 0; c.nF0 = 9000; c.nF1 = 700; c.nSweep = 0.45f; c.nAmt = 0.8f;
            c.atk = 0.001f; c.rel = 0.38f; c.width = 1; c.send = 0.7f; Play(c);
            Spec b = base(g * 0.45f); b.pan = 0; b.nMode = 1; b.nF0 = b.nF1 = 400; b.nQ = 0.7f; b.nAmt = 0.25f; b.atk = 0.02f; b.rel = 1.2f;
            b.width = 1; b.send = 0.8f; Play(b);
            if (L == Neon) {
                Spec m = base(g * 0.9f); m.pan = 0; m.tAmt = 0.12f; m.tF0 = m.tF1 = 180; m.fmRatio = 1.41f; m.fmIdx = 7; m.fmDecay = 0.25f;
                m.tDecay = 0.9f; m.atk = 0.001f; m.rel = 0.9f; m.send = 0.6f; Play(m);
            }
            return s.gain;
        }
        case K::SectionIn: {
            int sec = e.variant;   // SectionType
            if (sec == 1) {
                EndRiser(false);
                if (L == Minimal) return 0;
                // the riser climbs towards where the chorus should land (learned from the first pre-chorus)
                float len = preLen;
                Spec a = base(g * 0.45f * (L == Editorial ? 0.6f : 1.0f)); a.pan *= 0.3f; a.tag = 1;
                a.nMode = 1; a.nQ = 1.2f; a.nF0 = 260; a.nF1 = 5200; a.nSweep = len; a.nAmt = 0.55f;
                a.atk = len; a.curve = 2.4f; a.rel = 2.0f; a.len = len + 4; a.width = 0.8f; a.send = 0.35f;
                Play(a);
                Spec b = a; b.gain = a.gain * 0.9f; b.nMode = 2; b.nF0 = 4000; b.nF1 = 9000; b.nAmt = 0.25f; b.curve = 3.2f; b.width = 1;
                Play(b);
                if (L == Neon) { Spec c = a; c.nAmt = 0; c.tAmt = 0.05f; c.tF0 = 55; c.tF1 = 55; c.fmRatio = 1.41f; c.fmIdx = 3; c.gain = a.gain; Play(c); }
                riser = true; preAt = clock;
                return a.gain;
            }
            if (sec == 2) {
                EndRiser(true);
                if (L == Minimal || clock - lastDrop < 0.3) return 0;
                Spec s = base(g * 0.35f); s.pan *= 0.3f; s.nMode = 2; s.nF0 = 2500; s.nF1 = 6000; s.nSweep = 0.4f; s.nAmt = 0.35f;
                s.atk = 0.006f; s.rel = 0.55f; s.width = 1; s.send = 0.6f;
                Play(s);
                return s.gain;
            }
            EndRiser(false);
            Spec s = base(g * 0.22f); s.pan *= 0.3f; s.nMode = 0; s.nF0 = s.nF1 = 700; s.nAmt = 0.35f; s.atk = 0.3f; s.curve = 1.5f; s.rel = 0.6f;
            s.width = 1; s.send = 0.4f;
            Play(s);
            return s.gain;
        }
        case K::BreakIn: {
            EndRiser(false);
            Spec s = base(0.45f * (0.6f + 0.5f * mood) * (L == Minimal ? 0.4f : 1.0f)); s.pan *= 0.3f;
            s.tAmt = 0.35f; s.tF0 = 210; s.tF1 = 38; s.tGlide = 0.35f; s.tDecay = 0.9f; s.fmRatio = 0.5f; s.fmIdx = 1.5f; s.fmDecay = 0.6f;
            s.nMode = 0; s.nF0 = 2400; s.nF1 = 160; s.nSweep = 0.9f; s.nAmt = 0.4f; s.atk = 0.01f; s.rel = 0.6f; s.width = 0.6f; s.send = 0.5f;
            if (L == Editorial) { s.tAmt = 0.2f; s.send = 0.2f; }
            Play(s);
            return s.gain;
        }
        case K::TitleIn: {
            Spec s = base(0.35f * (L == Minimal ? 0.5f : 1.0f)); s.pan *= 0.3f;
            s.nMode = 2; s.nF0 = 5000; s.nF1 = 9500; s.nSweep = 1.2f; s.nAmt = 0.35f; s.atk = 0.35f; s.curve = 1.6f; s.rel = 0.9f;
            s.width = 1; s.send = 0.8f;
            Play(s);
            Spec a = s; a.nMode = 0; a.nF0 = a.nF1 = 500; a.nAmt = 0.3f; a.atk = 0.4f; a.rel = 0.8f; a.send = 0.4f; Play(a);
            if (L == Neon) { Spec h = s; h.nAmt = 0; h.tAmt = 0.06f; h.tF0 = h.tF1 = 95; h.fmRatio = 2; h.fmIdx = 1.2f; h.delay = 0.2f; Play(h); }
            return s.gain;
        }
        case K::WordFx: {
            if (L == Minimal) return 0;
            Spec s = base(g * e.strength * 0.35f * (masked || skipTick ? 0.5f : 1.0f));
            s.atk = 0.002f; s.rel = 0.2f; s.send = 0.25f; s.width = 0.4f; s.nMode = 1; s.nQ = 1.2f;
            switch (e.variant) {
            case 1: s.nF0 = 2800; s.nF1 = 500; s.nSweep = 0.35f; s.nAmt = 0.4f; s.rel = 0.25f; s.tAmt = 0.1f; s.tF0 = 260; s.tF1 = 90; s.tGlide = 0.15f; s.tDecay = 0.25f; break;
            case 2: s.nF0 = 500; s.nF1 = 3000; s.nSweep = 0.3f; s.nAmt = 0.45f; s.atk = 0.25f; s.curve = 2; s.rel = 0.06f; break;
            case 3: s.nQ = 3; s.nF0 = 1200; s.nF1 = 2400; s.nSweep = 0.5f; s.nAmt = 0.4f; s.atk = 0.1f; s.rel = 0.3f; break;
            case 4:
                for (int i = 0; i < 4; i++) {
                    Spec c = s; c.delay = i * 0.045f * J(0.15f); c.nF0 = c.nF1 = 1800 * J(0.2f); c.nAmt = 0.4f; c.rel = 0.012f; c.cAmt = 0.25f; c.gain *= 1 - i * 0.18f;
                    Play(c);
                }
                return s.gain;
            case 5: s.tAmt = 0.8f; s.tF0 = 115; s.tF1 = 45; s.tGlide = 0.05f; s.tDecay = 0.3f; s.cAmt = 0.4f; s.cLp = 3000; s.nAmt = 0; s.rel = 0.3f; s.gain *= 1.6f; lastBig = clock; break;
            case 6: s.cAmt = 0.3f; s.cLp = 9000; s.nMode = 2; s.nF0 = s.nF1 = 7000; s.nAmt = 0.3f; s.rel = 0.01f; s.send = 0.1f; break;
            case 7: s.nMode = 0; s.nF0 = 200; s.nF1 = 1200; s.nSweep = 0.25f; s.nAmt = 0.45f; s.atk = 0.2f; s.curve = 1.5f; s.rel = 0.3f; s.tAmt = 0.4f; s.tF0 = s.tF1 = 55; s.tDecay = 0.4f; break;
            case 8: s.nMode = 0; s.nF0 = 1500; s.nF1 = 400; s.nSweep = 0.5f; s.nAmt = 0.3f; s.atk = 0.05f; s.rel = 0.5f; s.send = 0.4f; break;
            case 9: s.tAmt = 0.25f; s.tF0 = 200; s.tF1 = 420; s.tGlide = 0.12f; s.tDecay = 0.2f; s.fmRatio = 0.5f; s.fmIdx = 1; s.nF0 = 600; s.nF1 = 2000; s.nSweep = 0.3f; s.nAmt = 0.25f; s.rel = 0.15f; break;
            case 10:
                for (int i = 0; i < 2; i++) {
                    Spec c = s; c.delay = i * 0.18f; c.nAmt = 0; c.tAmt = 0.6f; c.tF0 = 100; c.tF1 = 50; c.tGlide = 0.04f; c.tDecay = 0.14f; c.rel = 0.14f; c.gain *= i ? 0.7f : 1.0f;
                    Play(c);
                }
                return s.gain;
            default: s.nF0 = s.nF1 = 2000; s.nAmt = 0.3f; s.rel = 0.08f; break;
            }
            Play(s);
            return s.gain;
        }
        case K::Glitch: {
            if (L == Minimal) return 0;
            int n = L == Editorial ? 2 : 3 + (int)(rng.F() * 3);
            float gg = g * e.strength * 0.22f * (masked ? 0.6f : 1.0f);
            float span = std::clamp(e.duration, 0.1f, 0.4f) * 0.9f;
            for (int i = 0; i < n; i++) {
                Spec s = base(gg * rng.Range(0.6f, 1.0f)); s.delay = i == 0 ? 0 : rng.F() * span;
                s.pan = std::clamp(pan + rng.Range(-0.3f, 0.3f), -0.9f, 0.9f);
                s.cAmt = 0.5f; s.cLp = 9000; s.nMode = 1; s.nQ = 3; s.nF0 = s.nF1 = rng.Range(1500, 6000); s.nAmt = 0.4f;
                s.atk = 0.001f; s.rel = rng.Range(0.006f, 0.015f); s.send = 0.1f;
                if (L == Neon) { s.tAmt = 0.15f; s.tF0 = s.tF1 = rng.Range(90, 240); s.fmRatio = 1.41f; s.fmIdx = 5; s.tDecay = 0.015f; }
                Play(s);
            }
            return gg;
        }
        case K::Ring: {
            if (L == Minimal) return 0;
            Spec s = base(g * e.strength * 0.25f * (masked ? 0.5f : 1.0f));
            s.nMode = 1; s.nQ = 4; s.nF0 = 2500 * J(0.1f); s.nF1 = 6500 * J(0.1f); s.nSweep = 0.25f; s.nAmt = 0.35f;
            s.atk = 0.003f; s.rel = 0.22f; s.width = 0.7f; s.send = 0.6f;
            Play(s);
            return s.gain;
        }
        }
        return 0;
    }
};

// overall loudness of the effects at the default volume: tuned so a busy chorus sits about 15 dB under a
// typically mastered song (around -14 LUFS) and calm verses much lower
constexpr float kMaster = 0.42f;

// ---------------------------------------------------------------- live and recorded paths

struct Source { ma_data_source_base base; };
Source g_src;
ma_sound g_sound;
bool g_attached = false;
Synth g_live;
Ring g_ring;
Director g_dir;
std::vector<Cmd> g_cmds;
std::vector<lyricev::Event> g_evs;
Mix g_lastMix;
double g_mixSent = -9;
std::atomic<float> g_level{0};

ma_result SrcRead(ma_data_source*, void* out, ma_uint64 frames, ma_uint64* read) {
    Cmd c;
    double now = NowSeconds();
    while (g_ring.Pop(c)) g_live.Apply(c, now);
    g_live.Render((float*)out, (int)frames);
    g_level.store(g_live.peak, std::memory_order_relaxed);
    if (read) *read = frames;
    return MA_SUCCESS;
}
ma_result SrcSeek(ma_data_source*, ma_uint64) { return MA_SUCCESS; }
ma_result SrcFormat(ma_data_source*, ma_format* f, ma_uint32* ch, ma_uint32* rate, ma_channel* map, size_t cap) {
    *f = ma_format_f32; *ch = 2; *rate = (ma_uint32)g_live.sr;
    if (map && cap >= 2) { map[0] = MA_CHANNEL_FRONT_LEFT; map[1] = MA_CHANNEL_FRONT_RIGHT; }
    return MA_SUCCESS;
}
ma_result SrcCursor(ma_data_source*, ma_uint64* c) { *c = 0; return MA_SUCCESS; }
ma_result SrcLength(ma_data_source*, ma_uint64* l) { *l = 0; return MA_NOT_IMPLEMENTED; }
ma_data_source_vtable g_vt = {SrcRead, SrcSeek, SrcFormat, SrcCursor, SrcLength, nullptr, 0};

// recording (--sfx-render)
struct Rec { double t; Cmd c; };
struct EvRec { double t, song; lyricev::Event e; float gain; int cmds; size_t first; };   // first: index into g_rec
bool g_recording = false;
std::vector<Rec> g_rec;
std::vector<EvRec> g_evRec;
double g_songStart = -1;

// sfxLook 0 follows the direction the lyric display chose for this song, else a direction by hand
Char EffectiveChar(const Settings& user) {
    int n = kinetic::StyleCount();
    if (user.ly.sfxLook > 0 && user.ly.sfxLook <= n) return CharFor(kinetic::StyleName(user.ly.sfxLook - 1));
    return CharFor(kinetic::CurrentLook().direction);
}
}

void Attach(void* engine) {
    auto* eng = (ma_engine*)engine;
    g_live.Init((float)ma_engine_get_sample_rate(eng));
    ma_data_source_config cfg = ma_data_source_config_init();
    cfg.vtable = &g_vt;
    if (ma_data_source_init(&cfg, &g_src) != MA_SUCCESS) return;
    if (ma_sound_init_from_data_source(eng, &g_src, MA_SOUND_FLAG_NO_SPATIALIZATION | MA_SOUND_FLAG_NO_PITCH, nullptr, &g_sound) != MA_SUCCESS) {
        ma_data_source_uninit(&g_src);
        return;
    }
    ma_sound_start(&g_sound);
    g_attached = true;
    g_dir.rng.s = (uint32_t)GetTickCount() | 1;
    g_cmds.reserve(64); g_evs.reserve(256);
    ma_device* dev = ma_engine_get_device(eng);
    LOG("lyric sfx: %u Hz, device period %u frames", (unsigned)g_live.sr, dev ? (unsigned)dev->playback.internalPeriodSizeInFrames : 0u);
}

void Detach() {
    if (!g_attached) return;
    ma_sound_uninit(&g_sound);
    ma_data_source_uninit(&g_src);
    g_attached = false;
}

float OutputLevel() { return g_level.load(std::memory_order_relaxed); }

void Update(const Settings& user, const Settings& eff, double dt, bool paused) {
    g_evs.clear();
    { auto taken = lyricev::Take(); g_evs.swap(taken); }
    if (!g_attached && !g_recording) return;
    Director& d = g_dir;
    if (g_recording) {
        d.clock = kinetic::demo::Active() ? kinetic::demo::Clock() - 1000 : d.clock + dt;
        if (g_songStart < 0) g_songStart = kinetic::demo::Active() ? kinetic::demo::Position() - d.clock : 0;
        // test aid (OVERCAST_SFX_RAP=1): the first verse gets an extra fast-rap word stream, 9 words a second
        static bool rap = GetEnvironmentVariableW(L"OVERCAST_SFX_RAP", nullptr, 0) > 0;
        static double nextRap = 0;
        double song = kinetic::demo::Active() ? kinetic::demo::Position() : d.clock;
        if (rap && song >= 8 && song < 24 && song >= nextRap) {
            lyricev::Event e; e.kind = lyricev::Kind::WordOn; e.strength = 0.5f; e.x = 0.3f + 0.4f * (float)std::fmod(song, 1.0); e.section = 0;
            g_evs.push_back(e);
            nextRap = song + 1.0 / 9;
        }
    } else d.clock = NowSeconds();
    // Lyric SFX has its own toggle and volume slider — keep it independent of weather sound mute (user.sound)
    bool on = g_recording || (user.ly.sfx && user.ly.enabled && !paused);
    float vol = g_recording ? LyricSettings{}.sfxVolume : user.ly.sfxVolume;
    d.ch = EffectiveChar(user);
    d.look = d.ch.engine;
    d.mood = kinetic::WeatherMood();
    d.wordRate *= (float)std::exp(-dt / 1.2);
    d.out = &g_cmds;
    g_cmds.clear();

    // the room: a little more reverb when it rains; behind the glass the effects lose some top end
    Mix m;
    m.gain = on ? kMaster * vol / 0.7f : 0;
    float wet = Clamp01(eff.rain + eff.storm * 0.5f);
    m.wet = (0.16f + 0.1f * wet) * d.ch.wet;
    m.rt60 = (1.3f + 0.6f * wet) * d.ch.rt;
    m.lowpass = std::min(d.ch.lp, user.lyricsBehindGlass ? 15000 - 6000 * Clamp01(eff.glass) : 20000.0f);
    if (std::fabs(m.gain - g_lastMix.gain) > 1e-4f || std::fabs(m.lowpass - g_lastMix.lowpass) > 200 || std::fabs(m.wet - g_lastMix.wet) > 0.01f ||
        std::fabs(m.rt60 - g_lastMix.rt60) > 0.05f) {
        Cmd c; c.type = CMix; c.m = m; g_cmds.push_back(c); g_lastMix = m;
    }

    if (on) {
        using K = lyricev::Kind;
        for (auto& e : g_evs) if (e.kind == K::WordOn) d.wordRate += 1 / 1.2f;
        // the drop owns its frame: the cut and the chorus bloom step aside, small sounds step back
        for (auto& e : g_evs) if (e.kind == K::Drop) d.lastDrop = d.lastBig = d.clock;
        for (auto& e : g_evs) {
            // a word that acts out its meaning gets its own sound instead of the plain tick; on a hero word it
            // only adds a little colour to the thump
            bool same = false;
            for (auto& o : g_evs)
                if (&o != &e && std::fabs(o.x - e.x) < 0.02f && std::fabs(o.y - e.y) < 0.02f &&
                    ((e.kind == K::WordOn && o.kind == K::WordFx) || (e.kind == K::WordFx && o.kind == K::HeroOn))) same = true;
            size_t before = g_cmds.size();
            float gain = d.Event(e, same);
            if (g_recording) g_evRec.push_back({d.clock, kinetic::demo::Active() ? kinetic::demo::Position() : d.clock, e, gain, (int)(g_cmds.size() - before), g_rec.size() + before});
        }
    }
    if (g_recording) { for (auto& c : g_cmds) g_rec.push_back({d.clock, c}); return; }
    for (auto& c : g_cmds) g_ring.Push(c);
}

// ---------------------------------------------------------------- offline render and measurements

void RecordBegin() {
    g_recording = true;
    g_rec.clear(); g_evRec.clear(); g_songStart = -1;
    g_dir = Director{};
    g_dir.rng.s = 0x5EEDu;   // same output every run
    g_lastMix = Mix{}; g_lastMix.gain = -1;
}

bool RecordFinish(const std::wstring& wavPath) {
    g_recording = false;
    const float sr = 48000;
    double endT = g_dir.clock + 4.0;
    size_t frames = (size_t)(endT * sr);
    std::vector<float> pcm(frames * 2, 0.0f);
    auto* sy = new Synth;
    sy->Init(sr);
    size_t ri = 0, pos = 0;
    while (pos < frames) {
        while (ri < g_rec.size() && (size_t)(g_rec[ri].t * sr) <= pos) sy->Apply(g_rec[ri++].c, pos / (double)sr);
        size_t next = ri < g_rec.size() ? std::min(frames, (size_t)(g_rec[ri].t * sr)) : frames;
        if (next <= pos) next = pos + 1;
        sy->Render(pcm.data() + pos * 2, (int)(next - pos));
        pos = next;
    }

    // float WAV
    FILE* f = _wfopen(wavPath.c_str(), L"wb");
    if (!f) { delete sy; LOG("sfx render: cannot write %s", Narrow(wavPath).c_str()); return false; }
    auto u32 = [&](uint32_t v) { fwrite(&v, 4, 1, f); };
    auto u16 = [&](uint16_t v) { fwrite(&v, 2, 1, f); };
    uint32_t bytes = (uint32_t)(pcm.size() * 4);
    fwrite("RIFF", 1, 4, f); u32(36 + bytes); fwrite("WAVEfmt ", 1, 8, f);
    u32(16); u16(3); u16(2); u32((uint32_t)sr); u32((uint32_t)sr * 8); u16(8); u16(32);
    fwrite("data", 1, 4, f); u32(bytes); fwrite(pcm.data(), 4, pcm.size(), f);
    fclose(f);

    // events
    static const char* names[] = {"LineIn", "LineOut", "WordOn", "HeroOn", "Carry", "CameraMove", "Drop", "SectionIn", "BreakIn", "TitleIn", "WordFx", "Glitch", "Ring", "HeroSoon"};
    auto nm = [&](lyricev::Kind k) { return (size_t)k < 14 ? names[(int)k] : "?"; };
    if (FILE* c = _wfopen((wavPath + L".events.csv").c_str(), L"w")) {
        fprintf(c, "t,song,kind,strength,x,duration,variant,section,gain,sounds\n");
        for (auto& r : g_evRec) fprintf(c, "%.4f,%.4f,%s,%.2f,%.2f,%.3f,%d,%d,%.3f,%d\n", r.t, r.song, nm(r.e.kind), r.e.strength, r.e.x, r.e.duration, r.e.variant, r.e.section, r.gain, r.cmds);
        fclose(c);
    }

    // measurements
    FILE* rp = _wfopen((wavPath + L".txt").c_str(), L"w");
    if (!rp) { delete sy; return true; }
    float peak = 0; size_t clipped = 0;
    for (float s : pcm) { peak = std::max(peak, std::fabs(s)); if (std::fabs(s) >= 0.999f) clipped++; }
    fprintf(rp, "length %.1f s, %zu events, %zu sounds, character %s (engine %d)\n", endT, g_evRec.size(), g_rec.size(), g_dir.ch.name, g_dir.look);
    fprintf(rp, "peak %.1f dBFS, clipped samples %zu, samples in the soft limiter %lld\n", 20 * std::log10(std::max(peak, 1e-9f)), clipped, (long long)sy->softClipped);

    // timing: when each word sound becomes audible (half its peak, rendered alone) against the sung word time
    const Lyrics* song = kinetic::demo::Active() ? &kinetic::demo::Song() : nullptr;
    std::vector<double> errs;
    double worst = 0;
    if (song) {
        auto* solo = new Synth;
        std::vector<float> buf((size_t)(0.25f * sr) * 2);
        for (auto& r : g_evRec) {
            if ((r.e.kind != lyricev::Kind::WordOn && r.e.kind != lyricev::Kind::HeroOn) || r.gain <= 0) continue;
            solo->Init(sr);
            Mix mm; mm.gain = 1; mm.wet = 0; mm.lowpass = 20000; solo->mix = mm; solo->gainS = 1; solo->wetS = 0; solo->lpS = 20000;
            for (int k = 0; k < r.cmds && r.first + k < g_rec.size(); k++) if (g_rec[r.first + k].c.type == CPlay) solo->Apply(g_rec[r.first + k].c, 0);
            std::fill(buf.begin(), buf.end(), 0.0f);
            solo->Render(buf.data(), (int)(buf.size() / 2));
            float pk = 0; for (float s : buf) pk = std::max(pk, std::fabs(s));
            size_t on = 0; while (on < buf.size() && std::fabs(buf[on]) < pk * 0.5f) on++;
            double onset = r.song + (on / 2) / sr;
            double best = 1e9;
            for (auto& L : song->lines) for (auto& w : L.words) if (std::fabs(w.t - onset) < std::fabs(best)) best = onset - w.t;
            if (std::fabs(best) < 0.5) { errs.push_back(best); worst = std::max(worst, std::fabs(best)); }
            if (std::fabs(best) > 0.03) fprintf(rp, "  late/early: %s at song %.3f, sound onset +%.1f ms, %+.1f ms from the nearest word (variant %d)\n",
                                                r.e.kind == lyricev::Kind::HeroOn ? "HeroOn" : "WordOn", r.song, (on / 2) / sr * 1000, best * 1000, r.e.variant);
        }
        // hero hits scheduled ahead by HeroSoon: thump onset against the word, and the reverse swell's peak
        // (its cut) against the thump onset
        std::vector<double> sw;
        std::vector<float> lb((size_t)(1.6f * sr) * 2);
        for (auto& r : g_evRec) {
            if (r.e.kind != lyricev::Kind::HeroSoon || r.gain <= 0) continue;
            double tSwell = -1, tHit = -1;
            for (int pass = 0; pass < 2; pass++) {
                solo->Init(sr);
                Mix mm; mm.gain = 1; mm.wet = 0; mm.lowpass = 20000; solo->mix = mm; solo->gainS = 1; solo->wetS = 0; solo->lpS = 20000;
                int n = 0;
                for (int k = 0; k < r.cmds && r.first + k < g_rec.size(); k++) {
                    const Cmd& cc = g_rec[r.first + k].c;
                    if (cc.type == CPlay && (cc.s.tag == 2) == (pass == 0)) { solo->Apply(cc, r.t); n++; }
                }
                if (!n) continue;
                std::fill(lb.begin(), lb.end(), 0.0f);
                solo->Render(lb.data(), (int)(lb.size() / 2));
                if (pass == 0) {   // the swell is noise: where its 1 ms level last stands above half its peak (the cut)
                    const size_t W = 48 * 2;
                    std::vector<double> en;
                    for (size_t i = 0; i + W <= lb.size(); i += W) { double e = 0; for (size_t j = i; j < i + W; j++) e += lb[j] * lb[j]; en.push_back(e); }
                    double best = 0; for (double e : en) best = std::max(best, e);
                    size_t last = 0; for (size_t i = 0; i < en.size(); i++) if (en[i] >= best * 0.25) last = i;
                    tSwell = (last + 1) * 48 / sr;
                } else {
                    float pk = 0; for (float s : lb) pk = std::max(pk, std::fabs(s));
                    size_t on = 0; while (on < lb.size() && std::fabs(lb[on]) < pk * 0.5f) on++;
                    tHit = (on / 2) / sr;
                }
            }
            if (tHit < 0) continue;
            double onset = r.song + tHit, best = 1e9;
            for (auto& L : song->lines) for (auto& w : L.words) if (std::fabs(w.t - onset) < std::fabs(best)) best = onset - w.t;
            if (std::fabs(best) < 0.5) { errs.push_back(best); worst = std::max(worst, std::fabs(best)); }
            fprintf(rp, "  hero ahead: song %.3f, hit %+.1f ms from the word%s", r.song + r.e.duration, best * 1000, tSwell >= 0 ? "" : ", no swell\n");
            if (tSwell >= 0) { sw.push_back(tSwell - tHit); fprintf(rp, ", swell peak %+.1f ms from the hit onset\n", (tSwell - tHit) * 1000); }
        }
        if (!sw.empty()) {
            double mx = 0, mean = 0; for (double x : sw) { mx = std::max(mx, std::fabs(x)); mean += x; }
            fprintf(rp, "swell to hit (%zu swells): mean %+.1f ms, worst %.1f ms\n", sw.size(), mean / sw.size() * 1000, mx * 1000);
        }
        delete solo;
    }
    if (!errs.empty()) {
        std::vector<double> a; for (double e : errs) a.push_back(std::fabs(e));
        std::sort(a.begin(), a.end());
        double mean = 0; for (double e : errs) mean += e; mean /= errs.size();
        fprintf(rp, "word timing (%zu word/hero sounds): mean %+.1f ms, median |err| %.1f ms, 95%% |err| %.1f ms, worst %.1f ms\n",
                errs.size(), mean * 1000, a[a.size() / 2] * 1000, a[std::min(a.size() - 1, a.size() * 95 / 100)] * 1000, worst * 1000);
    }

    // density: sounds started per second (sliding 1 s), all and word ticks only
    int maxAll = 0, maxTicks = 0; double atAll = 0, atTicks = 0;
    for (size_t i = 0; i < g_evRec.size(); i++) {
        int na = 0, nt = 0;
        for (size_t j = i; j < g_evRec.size() && g_evRec[j].t < g_evRec[i].t + 1.0; j++) {
            if (g_evRec[j].gain > 0) na++;
            if (g_evRec[j].gain > 0 && g_evRec[j].e.kind == lyricev::Kind::WordOn) nt++;
        }
        if (na > maxAll) { maxAll = na; atAll = g_evRec[i].song; }
        if (nt > maxTicks) { maxTicks = nt; atTicks = g_evRec[i].song; }
    }
    int words = 0, ticks = 0;
    for (auto& r : g_evRec) if (r.e.kind == lyricev::Kind::WordOn) { words++; if (r.gain > 0) ticks++; }
    fprintf(rp, "densest second: %d sounds (song %.1f s); %d word ticks (song %.1f s); %d of %d plain words ticked\n", maxAll, atAll, maxTicks, atTicks, ticks, words);

    // level per song section
    if (song) {
        const char* sn[] = {"verse", "pre", "chorus", "bridge"};
        fprintf(rp, "section          from     to   rms dBFS  peak dBFS\n");
        auto& ls = song->lines;
        for (size_t a = 0; a < ls.size();) {
            size_t b = a;
            while (b < ls.size() && ls[b].inst == ls[a].inst && ls[b].sec.type == ls[a].sec.type && ls[b].sec.num == ls[a].sec.num) b++;
            double t0 = ls[a].t - g_songStart, t1 = (b < ls.size() ? ls[b].t : song->duration) - g_songStart;
            t0 = std::max(0.0, t0); t1 = std::min(t1, (double)frames / sr);
            if (t1 > t0 + 0.5) {
                double sum = 0; float pk = 0; size_t i0 = (size_t)(t0 * sr) * 2, i1 = (size_t)(t1 * sr) * 2;
                for (size_t i = i0; i < i1; i++) { sum += pcm[i] * pcm[i]; pk = std::max(pk, std::fabs(pcm[i])); }
                double rms = std::sqrt(sum / std::max<size_t>(1, i1 - i0));
                fprintf(rp, "%-8s %d%s  %6.1f %6.1f   %7.1f   %7.1f\n", ls[a].inst ? "break" : sn[(int)ls[a].sec.type], ls[a].sec.num, ls[a].inst ? " " : " ",
                        t0, t1, 20 * std::log10(std::max(rms, 1e-9)), 20 * std::log10(std::max(pk, 1e-9f)));
            }
            a = b;
        }
    }
    // how many events of each kind made a sound
    for (int k = 0; k < 14; k++) {
        int n = 0, p = 0; float gs = 0;
        for (auto& r : g_evRec) if ((int)r.e.kind == k) { n++; if (r.gain > 0) { p++; gs += r.gain; } }
        if (n) fprintf(rp, "%-10s %4d events, %4d played, mean gain %.3f\n", names[k], n, p, p ? gs / p : 0);
    }
    fclose(rp);
    delete sy;
    LOG("sfx render: wrote %s (%.1f s, %zu events)", Narrow(wavPath).c_str(), endT, g_evRec.size());
    return true;
}
}
