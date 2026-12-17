#include "songprint.h"
#include "analyzer.h"
#include "common.h"
#include <mutex>
#include <windows.h>
#include <algorithm>
#include <bit>
#include <cmath>
#include <deque>
#include <future>
#include <string>
#include <vector>

namespace songprint {
namespace {
constexpr double kStep = 0.02;        // seconds per code
constexpr int kQuery = 150;           // 3 s of codes per match
struct Song { uint32_t key = 0; std::vector<uint32_t> code; std::vector<uint8_t> have; std::vector<float> recAt; size_t added = 0; };
double g_overAt = -1;
double g_repAt = -1, g_repPos = 0, g_repRate = 1; bool g_repPlaying = false;   // the player's last own report   // positionAt we wrote ourselves when overruling: never record codes against our own clock
Song g_song;
std::deque<PrintFrame> g_live;        // the last few seconds heard
std::vector<PrintFrame> g_take;
std::future<void> g_job;
struct Found { double songPos = 0, at = -1; float conf = 0; } g_found, g_pending;
std::mutex g_mu;
double g_nextMatch = 0, g_lastJump = -100;
int g_agree = 0;

uint32_t Key(const NowPlaying& np) {
    uint32_t h = 2166136261u;
    for (wchar_t c : np.artist + L"|" + np.title) { h ^= (uint32_t)towlower(c); h *= 16777619u; }
    return h ? h : 1;
}
std::wstring PathOf(uint32_t key) {
    wchar_t b[32]; swprintf_s(b, L"\\prints\\%08x.bin", key);
    return AppDataDir() + b;
}
void Save(const Song& s) {
    if (!s.key || s.added < 1500) return;   // under 30 s of new sound: not worth a file
    CreateDirectoryW((AppDataDir() + L"\\prints").c_str(), nullptr);
    std::wstring p = PathOf(s.key), tmp = p + L".tmp";
    FILE* f = _wfopen(tmp.c_str(), L"wb");
    if (!f) return;
    uint32_t n = (uint32_t)s.code.size();
    fwrite(&n, 4, 1, f); fwrite(s.code.data(), 4, n, f); fwrite(s.have.data(), 1, n, f);
    fclose(f);
    MoveFileExW(tmp.c_str(), p.c_str(), MOVEFILE_REPLACE_EXISTING);
}
void Load(Song& s, uint32_t key) {
    s = {}; s.key = key;
    FILE* f = _wfopen(PathOf(key).c_str(), L"rb");
    if (!f) return;
    uint32_t n = 0;
    if (fread(&n, 4, 1, f) == 1 && n < 60 * 60 * 50) {
        s.code.resize(n); s.have.resize(n); s.recAt.assign(n, -1e9f);
        if (fread(s.code.data(), 4, n, f) != n || fread(s.have.data(), 1, n, f) != n) { s.code.clear(); s.have.clear(); }
    }
    fclose(f);
}

// best place for the query in the stored codes: fewest differing bits per compared bit
void Match(std::vector<uint32_t> codes, std::vector<uint8_t> have, std::vector<PrintFrame> q) {
    Found best;
    int n = (int)codes.size(), m = (int)q.size();
    if (n < m) return;
    int bestErr = INT32_MAX, bestCnt = 1, bestI = -1;
    for (int i = 0; i + m <= n; i++) {
        int err = 0, cnt = 0;
        for (int k = 0; k < m; k++) {
            if (!have[i + k]) continue;
            err += std::popcount(codes[i + k] ^ q[k].code); cnt++;
            if (err > bestErr * 1.2 + 64) break;   // already worse than the best: stop early
        }
        if (cnt >= m * 0.8 && (bestI < 0 || (double)err / cnt < (double)bestErr / bestCnt)) { bestErr = err; bestCnt = cnt; bestI = i; }
    }
    if (bestI < 0) return;
    double ber = bestErr / (32.0 * bestCnt);
    if (ber > 0.27) return;   // random audio scores about 0.5; a real match well under 0.25
    best.songPos = (bestI + m - 1) * kStep;
    best.at = q.back().t;
    best.conf = (float)std::clamp(1.0 - ber / 0.3, 0.0, 1.0);
    std::lock_guard<std::mutex> l(g_mu);
    g_pending = best;
}
}

void Update(const NowPlaying& np, double now) {
    g_take.clear();
    analyzer::TakePrintFrames(g_take);
    if (!np.valid || np.title.empty()) { g_live.clear(); return; }
    uint32_t key = Key(np);
    if (key != g_song.key) {
        if (g_job.valid()) g_job.wait();
        Save(g_song);
        Load(g_song, key);
        g_live.clear(); g_found = {}; g_agree = 0; g_overAt = -1; g_repAt = -1;
        { std::lock_guard<std::mutex> l(g_mu); g_pending = {}; }
    }
    for (auto& f : g_take) {
        if (f.level <= 0.0005f) continue;   // silence carries no fingerprint
        g_live.push_back(f);
        // a trusted clock: store the code under its position in the song
        const bool ours = g_overAt > 0 && std::fabs(np.positionAt - g_overAt) < 1e-6;
        if (!ours && np.playing && np.located && np.timeline && std::fabs(np.rate - 1) < 0.01) {
            double pos = np.position + (f.t - np.positionAt) * np.rate;
            if (pos >= 0 && pos < 3600) {
                size_t i = (size_t)std::lround(pos / kStep);
                if (i >= g_song.code.size()) { g_song.code.resize(i + 1, 0); g_song.have.resize(i + 1, 0); g_song.recAt.resize(i + 1, -1e9f); }
                if (!g_song.have[i]) g_song.added++;
                g_song.code[i] = f.code; g_song.have[i] = 1; g_song.recAt[i] = (float)f.t;
            }
        }
    }
    while (!g_live.empty() && g_live.front().t < now - 6) g_live.pop_front();
    // a new report from the player that does not fit the old clock (a jump): whatever was recorded since the last
    // report may have been filed under the wrong time, so it goes
    if (np.positionAt > 0 && std::fabs(np.positionAt - g_overAt) > 1e-6 && np.positionAt != g_repAt) {
        if (g_repAt > 0) {
            double expect = g_repPos + (g_repPlaying ? (np.positionAt - g_repAt) * g_repRate : 0);
            if (std::fabs(np.position - expect) > 2.0) {
                size_t wiped = 0;
                for (size_t i = 0; i < g_song.recAt.size(); i++)
                    if (g_song.have[i] && g_song.recAt[i] >= (float)g_repAt - 0.5f) { g_song.have[i] = 0; wiped++; }
                if (wiped) LOG("songprint: player jumped (%.1f s, expected %.1f s): dropped %zu codes recorded since", np.position, expect, wiped);
            }
        }
        g_repAt = np.positionAt; g_repPos = np.position; g_repRate = np.rate; g_repPlaying = np.playing;
    }
    if (np.positionAt > 0 && std::fabs(np.positionAt - g_overAt) > 1e-6 && g_found.at > 0 && np.positionAt > g_found.at - kQuery * kStep) {
        g_found = {}; g_agree = 0;   // the player spoke after the matched audio began: it knows better
    }
    {   // take what the matcher found
        std::lock_guard<std::mutex> l(g_mu);
        if (g_pending.at > 0) {
            // two matches in a row that agree make it trusted
            double predicted = g_found.at > 0 ? g_found.songPos + (g_pending.at - g_found.at) * (np.playing ? np.rate : 0) : -1e9;
            g_agree = std::fabs(predicted - g_pending.songPos) < 0.15 ? g_agree + 1 : 0;
            g_found = g_pending; g_pending = {};
        }
    }
    // look for a match every 2 s while playing, if there is something stored and the clock is in doubt (or to check it)
    if (np.playing && now >= g_nextMatch && g_song.code.size() > kQuery && !(g_job.valid() && g_job.wait_for(std::chrono::seconds(0)) != std::future_status::ready)) {
        g_nextMatch = now + (np.located ? 6.0 : 2.0);
        // the newest 150 consecutive frames
        if ((int)g_live.size() >= kQuery) {
            std::vector<PrintFrame> q(g_live.end() - kQuery, g_live.end());
            if (q.back().t - q.front().t < kQuery * kStep * 1.15) {
                // only codes from earlier listening count: what was recorded in the last two minutes came from this
                // very stretch of audio and would just confirm whatever the clock said then
                std::vector<uint8_t> use = g_song.have;
                const float fresh = (float)(q.front().t - 120.0);
                size_t usable = 0;
                for (size_t i = 0; i < use.size(); i++) { if (use[i] && g_song.recAt[i] > fresh) use[i] = 0; usable += use[i]; }
                if (usable > kQuery * 2)
                    g_job = std::async(std::launch::async, Match, g_song.code, std::move(use), std::move(q));
            }
        }
    }
}

void Overruled(double positionAt) { g_overAt = positionAt; }

bool Fix(double now, double& pos, float& conf) {
    if (g_found.at <= 0 || g_agree < 1 || now - g_found.at > 20) return false;
    pos = g_found.songPos + (now - g_found.at);
    conf = g_found.conf;
    return true;
}

int Agreement() { return g_agree; }

void Shutdown() {
    if (g_job.valid()) g_job.wait();
    Save(g_song);
}
}
