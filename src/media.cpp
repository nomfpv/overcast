#include "media.h"
#include "common.h"
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Media.Control.h>
#include <winrt/Windows.Storage.Streams.h>
#include <thread>
#include <mutex>
#include <atomic>
#include <functional>
#include <memory>
#include <algorithm>
#include <cmath>

using namespace winrt;
using namespace winrt::Windows::Media::Control;
using namespace winrt::Windows::Storage::Streams;

namespace media {
namespace {
std::mutex g_mu;
NowPlaying g_np;
std::atomic<bool> g_run{false};
std::thread g_thread;
uint32_t g_coverTrack = 0;   // track whose cover is being followed

HANDLE g_evt = nullptr;   // auto-reset: set by GSMTC change events (WinRT threads) so Poll runs at once
std::atomic<bool> g_propsDirty{true};   // title / artist / cover changed (MediaPropertiesChanged): read them again

// A player that hangs (a stalled browser, an Electron app mid-reload) must never hang the poll thread or the exit:
// every WinRT call waits at most `ms`, then is cancelled.
template <typename Op> auto Await(Op op, int ms) -> decltype(op.GetResults()) {
    if (op.wait_for(std::chrono::milliseconds(ms)) != winrt::Windows::Foundation::AsyncStatus::Completed) {
        try { op.Cancel(); } catch (...) {}
        return nullptr;
    }
    return op.GetResults();
}

// The handlers only SetEvent. Session tokens follow whichever session is current.
struct Subs {
    GlobalSystemMediaTransportControlsSessionManager mgr{nullptr};
    GlobalSystemMediaTransportControlsSession sess{nullptr};
    event_token tMgr{}, tSes{}, tTl{}, tPb{}, tMp{};
    void DropSession() {
        if (sess) try { sess.TimelinePropertiesChanged(tTl); sess.PlaybackInfoChanged(tPb); sess.MediaPropertiesChanged(tMp); } catch (...) {}
        sess = nullptr;
    }
    void Drop() {
        DropSession();
        if (mgr) try { mgr.CurrentSessionChanged(tMgr); mgr.SessionsChanged(tSes); } catch (...) {}
        mgr = nullptr;
    }
    void Follow(const GlobalSystemMediaTransportControlsSessionManager& m) {
        if (mgr != m) {
            Drop();
            mgr = m;
            tMgr = mgr.CurrentSessionChanged([](auto&&, auto&&) { SetEvent(g_evt); });
            tSes = mgr.SessionsChanged([](auto&&, auto&&) { SetEvent(g_evt); });
        }
        // a new pick at most once a second (looking through all sessions is a round of cross-process calls), unless
        // there is no session yet
        static double pickedAt = 0;
        const double t = NowSeconds();
        if (sess && t - pickedAt < 1.0) return;
        pickedAt = t;
        auto cur = Pick(mgr);
        if (cur == sess) return;
        DropSession();
        sess = cur;
        if (!sess) return;
        tTl = sess.TimelinePropertiesChanged([](auto&&, auto&&) { SetEvent(g_evt); });
        tPb = sess.PlaybackInfoChanged([](auto&&, auto&&) { SetEvent(g_evt); });
        tMp = sess.MediaPropertiesChanged([](auto&&, auto&&) { g_propsDirty = true; SetEvent(g_evt); });
        g_propsDirty = true;
    }
    // Windows' "current" session can be a paused player while another one plays: then the playing one is meant
    static GlobalSystemMediaTransportControlsSession Pick(const GlobalSystemMediaTransportControlsSessionManager& m) {
        auto cur = m.GetCurrentSession();
        auto playing = [](const GlobalSystemMediaTransportControlsSession& s) {
            try { auto pi = s.GetPlaybackInfo(); return pi && pi.PlaybackStatus() == GlobalSystemMediaTransportControlsSessionPlaybackStatus::Playing; }
            catch (...) { return false; }
        };
        if (cur && playing(cur)) return cur;
        try { for (auto const& s : m.GetSessions()) if (playing(s)) return s; } catch (...) {}
        return cur;
    }
};

uint32_t Hash(const std::wstring& s) {
    uint32_t h = 2166136261u;
    for (wchar_t c : s) { h ^= (uint32_t)c; h *= 16777619u; }
    return h;
}

void Poll(GlobalSystemMediaTransportControlsSession session, PlayerClock& clock) {
    static bool firstPoll = true;   // only a track already there when the app starts has an unknown position
    bool first = firstPoll;
    firstPoll = false;
    NowPlaying np;
    {
        std::lock_guard<std::mutex> l(g_mu);
        np = g_np;
    }
    static GlobalSystemMediaTransportControlsSessionMediaProperties props{nullptr};
    static GlobalSystemMediaTransportControlsSession propsOf{nullptr};
    static double propsAt = 0;
    if (!session) {
        // no player: forget the track, so the next one (even the same title) starts fresh
        np = NowPlaying{};
        clock.lastKey.clear();
        props = nullptr; propsOf = nullptr;
        std::lock_guard<std::mutex> l(g_mu);
        g_np = np;
        return;
    }
    // the properties only when they changed (event), the player changed, or every 3 s as a safety net:
    // not ten cross-process calls a second
    if (!props || session != propsOf || g_propsDirty.exchange(false) || NowSeconds() - propsAt > 3.0) {
        auto p = Await(session.TryGetMediaPropertiesAsync(), 1500);
        if (p) { props = p; propsOf = session; propsAt = NowSeconds(); }
    }
    auto info = session.GetPlaybackInfo();
    auto tl = session.GetTimelineProperties();
    if (!props || !info || !tl) return;   // the player is mid-change: next poll
    np.title = props.Title().c_str();
    np.artist = props.Artist().c_str();
    if (np.artist.empty()) np.artist = props.AlbumArtist().c_str();
    np.album = props.AlbumTitle().c_str();
    np.app = session.SourceAppUserModelId().c_str();
    ClockIn in;
    in.now = NowSeconds();
    in.first = first;
    in.playing = info.PlaybackStatus() == GlobalSystemMediaTransportControlsSessionPlaybackStatus::Playing;
    in.rate = 1;
    if (auto r = info.PlaybackRate()) in.rate = r.Value();
    in.end = std::chrono::duration<double>(tl.EndTime() - tl.StartTime()).count();
    // The timeline is a snapshot taken at LastUpdatedTime; the clock extrapolates it to now while playing.
    in.pos = std::max(0.0, std::chrono::duration<double>(tl.Position() - tl.StartTime()).count());
    auto updated = tl.LastUpdatedTime();
    in.age = std::chrono::duration<double>(winrt::clock::now() - updated).count();
    in.stamp = std::chrono::duration<double>(updated.time_since_epoch()).count();
    in.key = np.artist + L"|" + np.title;
    in.app = np.app;
    clock.Step(in, np);
    double now = in.now;
    const std::wstring& key = in.key;
    // Cover art. Players change the title first and the thumbnail a moment later (Spotify often up to a few
    // seconds), so re-read every 0.4 s for up to 8 s until a fresh cover arrives, then stop wasting IPC reads.
    static std::shared_ptr<const std::vector<uint8_t>> oldCover;
    static std::wstring oldAlbum;
    static bool sameAlbum = false, gotFreshCover = false;
    static double changedAt = -1, nextRead = 0;
    static uint32_t coverHash = 0;
    static GlobalSystemMediaTransportControlsSessionMediaProperties coverProps{nullptr};
    if (gotFreshCover && props != coverProps) nextRead = now;   // new properties: the cover may have been swapped in
    coverProps = props;
    if (np.trackId != g_coverTrack) {
        g_coverTrack = np.trackId;
        if (np.art) oldCover = np.art;   // a rapid skip before the new cover arrived keeps the last real cover to compare with
        sameAlbum = !np.album.empty() && np.album == oldAlbum;   // same album: the old cover is the right one, not stale
        oldAlbum = np.album;
        coverHash = 0;
        gotFreshCover = false;
        if (!sameAlbum) {   // same album: the cover stays up (no blank flash); a different one replaces it when read
            np.art.reset();
            np.artId = Hash(key) * 2654435761u;   // a new id: the display drops the old cover at once
        }
        changedAt = now;
        nextRead = now;
    }
    // after a fresh cover, keep a slow re-read (5 s): a player may swap the cover in later; only a changed hash reloads it
    if (now >= nextRead) {
        nextRead = now + (gotFreshCover ? 1e9 : now - changedAt < 8 ? 0.4 : 10.0);   // after a fresh cover: only when the player says the properties changed
        std::vector<uint8_t> bytes;
        try {
            if (auto thumb = props.Thumbnail()) {
                auto stream = Await(thumb.OpenReadAsync(), 1500);
                uint64_t rawSize = stream ? stream.Size() : 0;
                if (rawSize > 0 && rawSize < 20ull * 1024 * 1024) {
                    uint32_t size = (uint32_t)rawSize;
                    Buffer buf(size);
                    auto read = Await(stream.ReadAsync(buf, size, InputStreamOptions::None), 1500);
                    if (read) bytes.assign(read.data(), read.data() + read.Length());
                }
            }
        } catch (...) {}
        bool stale = !bytes.empty() && !sameAlbum && oldCover && bytes == *oldCover && now - changedAt < 6;
        if (!bytes.empty() && !stale) {
            uint32_t h = 2166136261u;
            for (size_t i = 0; i < bytes.size(); i += 7) { h ^= bytes[i]; h *= 16777619u; }
            h ^= (uint32_t)bytes.size();
            if (h != coverHash) {
                coverHash = h;
                np.art = std::make_shared<const std::vector<uint8_t>>(std::move(bytes));
                np.artId = h | 1;
                gotFreshCover = true;
                LOG("media: cover %zu bytes (%.1f s after the track change)", np.art->size(), now - changedAt);
            }
        }
    }
    std::lock_guard<std::mutex> l(g_mu);
    g_np = np;
}
}

// Median of a few numbers (the deviations history is tiny).
static double Median(double* v, int n) {
    std::sort(v, v + n);
    return n & 1 ? v[n / 2] : 0.5 * (v[n / 2 - 1] + v[n / 2]);
}

// Seek threshold for this player: 0.25 s for precise players, 4 x the robust spread (MAD of the last 8 clock-vs-report
// deviations) for noisy ones, capped at 1.5 s. A player that reports whole seconds has a spread near 0.25 s: threshold 1 s (never below 1.1 s: two floored reports can differ by 1 s).
double PlayerClock::SeekThreshold() const {
    double spread = 0;
    if (nDev >= 4) {
        double v[8]; std::copy(dev, dev + nDev, v);
        double m = Median(v, nDev);
        for (int i = 0; i < nDev; i++) v[i] = std::abs(dev[i] - m);
        spread = Median(v, nDev);
    }
    return std::clamp(4 * spread, intStreak >= 2 ? 1.1 : 0.25, 1.5);   // whole-second positions are off by up to +-0.5 s whatever the history says
}

void PlayerClock::Step(const ClockIn& in, NowPlaying& np) {
    const double now = in.now, end = in.end, stamp = in.stamp;
    double rate = in.rate > 0.05 && in.rate < 8 ? in.rate : 1;
    double age = in.age;
    if (age < 0 || age > 3600) age = 0;   // a stamp from the future or absurdly old: the report is "now"
    if (in.app != app) { app = in.app; nDev = devHead = intStreak = 0; lastRaw = -1; }   // report quality is per player
    np.valid = true;
    bool wasPlaying = np.playing;
    np.playing = in.playing;
    // A player that changes the title before the duration still shows the last track's length for a moment:
    // that value is ignored until it changes (or 3 s pass: two tracks in a row can be equally long).
    double prevDur = np.duration;
    bool staleDur = end > 1 && std::abs(end - staleEnd) < 0.5 && now < staleUntil;
    if (end > 1 && !staleDur && std::abs(end - np.duration) > 0.5) { LOG("media: duration %.0f s", end); durChangedAt = now; }
    if (end > 1 && !staleDur) np.duration = end;
    // A stamp that is not newer than the last one is a stale echo: it never moves the clock.
    bool newStamp = stamp > np.lastTimelineUpdate;
    // Players that floor the position to whole seconds: two different whole-second reports in a row. The truth is then
    // half a second later on average, and the spread is wide, so they are not mistaken for seeking.
    if (newStamp) {
        bool whole = in.pos > 0.5 && std::abs(in.pos - std::round(in.pos)) < 1e-3;
        if (!whole && in.pos > 0.5) intStreak = 0; else if (whole && in.pos != lastRaw) intStreak++;
        lastRaw = in.pos;
    }
    double got = in.pos + (np.playing ? age * rate : 0) + (intStreak >= 2 ? 0.5 : 0);   // the report, brought to now
    if (np.playing != wasPlaying) LOG("media: %s (clock %.2f s, player says %.2f s, report %.2f s old)", np.playing ? "playing" : "paused", np.position + (wasPlaying ? (now - np.positionAt) * np.rate : 0), in.pos, age);
    if (in.key != lastKey) {
        lastKey = in.key;
        // players that publish the new track's position just before its title: that report is this track's
        bool fresh = newStamp || (stamp > 0 && age < 0.8 && in.pos < 0.5);
        np.trackId = Hash(in.key) | 1;   // never 0 (0 means no track)
        intStreak = 0; lastRaw = -1;
        // the same length as the last track and not just reported: most likely still the last track's
        if (end > 1 && std::abs(end - prevDur) < 0.5 && now - durChangedAt > 2) { staleEnd = end; staleUntil = now + 3; np.duration = 0; }
        else np.duration = end > 1 ? end : 0;
        // without a fresh stamp `pos` is still the previous track's last report: a new track starts at 0
        np.position = fresh ? got : 0;
        np.timeline = fresh;
        np.located = fresh || !in.first;   // already running at app start and no timeline: the position is unknown
        np.positionAt = now;
        np.rate = playerRate = rate;
        clamped = false;
        np.reports = fresh ? 1 : 0;
        np.reportAt = np.reports ? now - age : 0;
        np.seeks = 0;
        np.lastTimelineUpdate = stamp;
        // A replay of the same title (repeat-one, "previous") shows up as a fresh report near 0 while the clock was far
        // in the song: a seek, below. A player without a timeline cannot show it at all; there is nothing to do.
    } else if (newStamp) {
        // fresh report. While playing steadily the deviation from the running clock decides: above the seek threshold
        // it is a seek (jump); below it the clock moves a fifth of the way, so timing noise averages out and a real
        // small drift is still followed.
        bool steady = np.reports > 0 && wasPlaying == np.playing;   // not a pause / resume: those reports are exact and anchor at once
        double expect = np.Position(now), d = got - expect, thr = SeekThreshold();
        if (steady && std::abs(d) <= 1.5) { dev[devHead] = d; devHead = (devHead + 1) & 7; nDev = std::min(nDev + 1, 8); }
        if (steady && std::abs(d) <= thr) np.position = expect + 0.2 * d;
        else {
            if (steady && np.playing) { np.seeks++; LOG("media: position report %.1f s, expected %.1f s", got, expect); }
            np.position = got;
        }
        np.lastTimelineUpdate = stamp;
        np.timeline = true;
        np.located = true;
        np.positionAt = now;
        np.rate = playerRate = rate;
        clamped = false;
        np.reports++;
        np.reportAt = now - age;
    } else if (!np.playing) {
        // paused without a report: freeze where the running clock was; `pos` is 0 or stale for such players
        if (wasPlaying) { np.position += (now - np.positionAt) * np.rate; np.positionAt = now; }
    } else if (!wasPlaying || rate != playerRate) {
        // resumed or changed speed without a new report: re-anchor so the extrapolation starts here
        np.position = wasPlaying ? np.Position(now) : np.position;
        np.positionAt = now;
        np.rate = playerRate = rate;
        clamped = false;
    }
    // A player that stops reporting at the end must not run the lyrics on forever: freeze at duration + 2 s
    // (rate 0; the next report or re-anchor restores it). Done here so Position() keeps its signature.
    if (np.playing && np.duration > 1 && np.Position(now) > np.duration + 2) {
        np.position = np.duration + 2; np.positionAt = now; np.rate = 0; clamped = true;
    } else if (clamped && np.playing && np.duration > np.position + 0.5) {
        // the duration grew (it arrived late, or the player corrected it): the clock runs again from where it stood
        np.positionAt = now; np.rate = playerRate; clamped = false;
    }
}

void Start() {
    if (g_run) return;
    g_run = true;
    if (!g_evt) g_evt = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    g_thread = std::thread([] {
        winrt::init_apartment(winrt::apartment_type::multi_threaded);
        GlobalSystemMediaTransportControlsSessionManager mgr{nullptr};
        Subs subs;
        PlayerClock clock;
        while (g_run) {
            try {
                if (!mgr) mgr = Await(GlobalSystemMediaTransportControlsSessionManager::RequestAsync(), 3000);
                if (mgr) {
                    subs.Follow(mgr);
                    Poll(subs.sess, clock);
                }
            } catch (...) {
                subs.Drop();
                mgr = nullptr;   // the session service restarted; reconnect next time
                std::lock_guard<std::mutex> l(g_mu);
                g_np.playing = false;
            }
            WaitForSingleObject(g_evt, 100);   // a change event wakes it at once; 100 ms otherwise so seeks show up fast
        }
        subs.Drop();
        winrt::uninit_apartment();
    });
}

NowPlaying Snapshot() {
    // test hook: OVERCAST_FAKE="artist|title|duration|startPosition" pretends a track is playing
    static NowPlaying fake; static std::once_flag once; static bool on = false;
    std::call_once(once, [] {
        wchar_t buf[512];
        if (GetEnvironmentVariableW(L"OVERCAST_FAKE", buf, 512)) {
            std::wstring v = buf; std::vector<std::wstring> f; size_t a = 0, b;
            while ((b = v.find(L'|', a)) != std::wstring::npos) { f.push_back(v.substr(a, b - a)); a = b + 1; }
            f.push_back(v.substr(a));
            if (f.size() >= 4) {
                fake.artist = f[0]; fake.title = f[1]; fake.duration = _wtof(f[2].c_str()); fake.position = _wtof(f[3].c_str());
                fake.playing = true; fake.valid = true; fake.trackId = 7777; fake.positionAt = NowSeconds(); on = true;
            }
        }
    });
    if (on) return fake;
    std::lock_guard<std::mutex> l(g_mu);
    return g_np;
}

void Stop() {
    g_run = false;
    if (g_evt) SetEvent(g_evt);   // wake the thread so it exits now
    if (g_thread.joinable()) g_thread.join();
    if (g_evt) { CloseHandle(g_evt); g_evt = nullptr; }
}

// ---------------------------------------------------------------- --media-test
// Scripted players through PlayerClock with a simulated clock (100 ms polls + an immediate poll 20 ms after every
// change the player makes, like the real loop woken by GSMTC events) against a ground-truth song position.
namespace {
struct Rng { uint32_t s = 12345; double F() { s = s * 1664525u + 1013904223u; return (s >> 8) / 16777216.0; } double N(double a) { return (F() * 2 - 1) * a; } };
struct Sim {   // what the player shows through the session, and the truth behind it
    bool session = false, playing = false;
    std::wstring title; double pos = 0, stamp = -1, end = 0;   // stamp < 0: no timeline
    double tAnchor = 0, pAnchor = 0; bool tPlaying = false;
    double True(double t) const { return pAnchor + (tPlaying ? std::max(0.0, t - tAnchor) : 0); }
    void TSet(double t, double p, bool pl) { tAnchor = t; pAnchor = p; tPlaying = pl; }
    void TBy(double t, double d) { TSet(t, std::max(0.0, True(t) + d), tPlaying); }
    void TPause(double t) { TSet(t, True(t), false); }
    void TResume(double t) { TSet(t, pAnchor, true); }
    void Rep(double t, double noise) { pos = std::max(0.0, True(t) + noise); stamp = t; }
};
struct Act { double t; std::function<void(Sim&)> f; };
struct Ev { double t, settle, durAt, dur = 0, oldDur = 0; std::string label; char k; bool seek = false, followed = true, noDetect = false; std::wstring title; };
struct Scn {
    std::string name; std::vector<Act> acts; std::vector<Ev> evs; double end = 68, tol = 0.05;
    double maxErrT = 0.06, meanT = 0.03, slack = 0.35, jumpT = 0.01;   // thresholds: max/mean |error|, delay allowed beyond the event's own settle time
    bool startMid = false, durKnown = true;
};
struct Smp { double t, err, rel; bool ok, located, zone; int trk; double dur; };

const struct { double t; char k; double a; const char* label; } kScript[] = {
    {1, 'S', 0, "start"}, {21, 'F', 60, "seek+60"}, {26, 'F', -3, "seek-3"}, {31, 'P', 0, "pause"}, {36, 'R', 0, "resume"},
    {41, 'F', 1, "seek+1"}, {46, 'S', 0, "next"}, {56, 'Y', 0, "replay"}};

Scn Build(const std::string& prof) {
    Scn sc; sc.name = prof;
    auto rng = std::make_shared<Rng>();
    bool swift = prof == "swiftify" || prof == "late-duration", late = prof == "late-duration", spot = prof == "spotify",
         brow = prof == "browser", coarse = prof == "coarse", notl = prof.rfind("no-timeline", 0) == 0;
    double nz = swift ? 0.015 : 0;
    sc.startMid = prof == "no-timeline-mid"; sc.durKnown = !notl;
    if (coarse) { sc.tol = 0.75; sc.maxErrT = 0.8; sc.meanT = 0.5; sc.slack = 2.5; sc.jumpT = 0.15; }
    if (spot || brow || notl) sc.maxErrT = 0.06;
    int trk = 0; double oldDur = 0;
    auto add = [&](double t, std::function<void(Sim&)> f) { sc.acts.push_back({t, f}); };
    for (auto& e : kScript) {
        double t = e.t; Ev ev; ev.t = t; ev.settle = t; ev.durAt = t; ev.k = e.k; ev.label = e.label;
        bool report = swift || spot;   // players that report on every event
        switch (e.k) {
        case 'S': {
            trk++;
            std::wstring title = trk == 1 ? L"Song A" : L"Song B"; double dur = trk == 1 ? 200 : 180;
            ev.title = title; ev.dur = dur; ev.oldDur = oldDur; oldDur = dur;
            if (swift) {   // position + duration published BEFORE the title; paused for 0.2 s, then playing
                add(t - 0.03, [=](Sim& s) { s.session = true; s.playing = false; s.TSet(t + 0.2, 0, true); s.Rep(t - 0.03, rng->N(nz)); if (!late) s.end = dur; });
                add(t, [=](Sim& s) { s.title = title; });
                add(t + 0.2, [=](Sim& s) { s.playing = true; s.Rep(t + 0.2, rng->N(nz)); });
                if (late) add(t + 0.4, [=](Sim& s) { s.end = dur; });   // and until then it still shows the previous length
                ev.settle = t + 0.2; ev.durAt = late ? t + 0.4 : t - 0.03;
            } else if (spot) {   // PROFILE FROM DOCUMENTATION/EXPERIENCE, NOT MEASURED HERE: title first, the timeline (position 0, new
                                 // duration) 0.1-1.5 s later; nothing while playing steadily. Track 1: audio starts with the report;
                                 // track 2: the report says it is already a few hundred ms into the song.
                double dly = trk == 1 ? 1.2 : 0.4;
                add(t, [=](Sim& s) { s.session = true; s.title = title; s.playing = true; s.TSet(trk == 1 ? t + dly : t, 0, true); });
                add(t + dly, [=](Sim& s) { s.Rep(t + dly, 0); s.end = dur; });
                ev.settle = t + dly; ev.durAt = t + dly;
            } else if (brow) {   // one report at the track start, never again
                add(t, [=](Sim& s) { s.session = true; s.title = title; s.playing = true; s.TSet(t, 0, true); });
                add(t + 0.3, [=](Sim& s) { s.Rep(t + 0.3, 0); s.end = dur; });
                ev.settle = t + 0.3; ev.durAt = t + 0.3;
            } else if (coarse) {
                add(t, [=](Sim& s) { s.session = true; s.title = title; s.playing = true; s.end = dur; s.TSet(t, 0, true); });
                ev.settle = t + 1; ev.durAt = t;
            } else if (trk == 1 && sc.startMid) {   // no timeline, and the app starts with the track already running (6 s in): `located` must be false
                add(-1, [=](Sim& s) { s.session = true; s.title = title; s.playing = true; s.TSet(-6, 0, true); });
                ev.durAt = 1e9; ev.followed = false;
            } else {   // no timeline: title and play/pause only
                add(t, [=](Sim& s) { s.session = true; s.title = title; s.playing = true; s.TSet(t, 0, true); });
                ev.durAt = 1e9;
            }
            break; }
        case 'F': {
            ev.seek = true;
            double da = e.a + (coarse ? rng->F() : 0);
            add(t, [=](Sim& s) { s.TBy(t, da); if (report) s.Rep(t, rng->N(nz)); });
            if (brow || notl) ev.followed = false;   // KNOWN LIMIT: nothing reports the new position
            if (coarse) ev.settle = t + 1;
            if (coarse && std::abs(e.a) <= 1) { ev.noDetect = true; ev.settle = t + 8; }   // inside the report resolution: only followed by drift
            break; }
        case 'P':
            add(t, [=](Sim& s) { s.TPause(t); s.playing = false; if (report) s.Rep(t, rng->N(nz)); });
            break;
        case 'R':
            add(t, [=](Sim& s) { s.TResume(t); s.playing = true; if (report) s.Rep(t, rng->N(nz)); });
            break;
        case 'Y':   // the same title again from 0: no title change
            ev.seek = true;
            add(t, [=](Sim& s) { s.TSet(t, 0, true); if (report) s.Rep(t, rng->N(nz)); });
            if (brow || notl) ev.followed = false;
            if (coarse) ev.settle = t + 1;
            break;
        }
        sc.evs.push_back(ev);
    }
    if (swift) for (int k = 3; k < 68; k += 2) add(k, [=](Sim& s) { if (s.session && s.playing) s.Rep(k, rng->N(nz)); });   // every 2 s while playing
    if (coarse) for (int k = 1; k < 68; k++) { double tk = k + 0.37 + rng->N(0.15); add(tk, [=](Sim& s) { if (s.session) { s.pos = std::floor(s.True(tk)); s.stamp = tk; } }); }   // whole seconds, once a second
    return sc;
}

struct Res { double maxErr = 0, meanErr = 0, lim = 0, drift = 0, maxDelay = 0, jump = 0; int det = 0, scr = 0, falseSeeks = 0, durBad = 0; bool locOk = true, pass = true; std::vector<std::string> lines; };

Res Run(Scn sc) {
    const double B = 5000;   // the simulated clock starts here (a stamp of 0 means "no timeline")
    std::stable_sort(sc.acts.begin(), sc.acts.end(), [](const Act& a, const Act& b) { return a.t < b.t; });
    Sim s; PlayerClock clk; NowPlaying np; bool first = true;
    std::vector<Smp> sm; std::vector<double> dets;
    size_t ai = 0; double last = -0.1; uint32_t prevId = 0; int prevSeeks = 0;
    for (;;) {
        double pt = last + 0.1, nextAct = ai < sc.acts.size() ? sc.acts[ai].t + 0.02 : 1e18;
        if (first) pt = 0;   // the app's first poll
        else if (nextAct < pt) pt = nextAct;
        if (pt > sc.end) break;
        while (ai < sc.acts.size() && sc.acts[ai].t <= pt) sc.acts[ai++].f(s);
        if (!s.session) { np.valid = false; np.playing = false; }
        else {
            np.title = s.title; np.artist = L"Artist"; np.app = L"test.app";
            ClockIn in; in.key = np.artist + L"|" + np.title; in.app = np.app; in.playing = s.playing; in.first = first;
            in.pos = s.pos; in.end = s.end; in.stamp = s.stamp < 0 ? 0 : B + s.stamp; in.now = B + pt; in.age = s.stamp < 0 ? 1e9 : pt - s.stamp;
            clk.Step(in, np);
            if (np.trackId == prevId && np.seeks > prevSeeks) for (int i = prevSeeks; i < np.seeks; i++) dets.push_back(pt);
            prevId = np.trackId; prevSeeks = np.seeks;
        }
        first = false; last = pt;
        Smp m{pt, 0, 0, np.valid && np.located && s.session, np.located, false, np.title == L"Song A" ? 1 : np.title == L"Song B" ? 2 : 0, np.duration};
        m.err = np.Position(B + pt) - s.True(pt); m.rel = m.err;
        sm.push_back(m);
    }
    Res r; char b[256];
    auto& ev = sc.evs;
    // Zones: after an unfollowed seek the clock is wrong by a constant until the next track start. That error is the documented
    // limit (`lim`); what must still hold there is that pause/resume leave it alone (`drift`: error relative to the zone's start).
    for (auto& m : sm) {
        const Ev* z = nullptr;
        for (auto& e : ev) if (e.t <= m.t && (e.k == 'S' || (e.seek && !e.followed))) z = &e;
        if (!z || z->k == 'S') continue;
        double ref = 0; bool have = false;
        for (auto& q : sm) if (q.t >= z->t + 0.5 && q.ok) { ref = q.err; have = true; break; }
        m.zone = true;
        if (m.t < z->t + 0.5 || !have) m.ok = false;
        else { m.rel = m.err - ref; r.lim = std::max(r.lim, std::abs(m.err)); }
    }
    auto excluded = [&](double t) { for (auto& e : ev) if (t >= e.t - 0.1 && t <= e.settle + 0.3) return true; return false; };
    double sum = 0; int n = 0;
    const Smp* pv = nullptr; double jumpAt = 0;
    for (auto& m : sm) {
        if (!m.ok || excluded(m.t)) { pv = nullptr; continue; }
        if (pv && pv->zone == m.zone && std::abs(m.err - pv->err) > r.jump) { r.jump = std::abs(m.err - pv->err); jumpAt = m.t; }   // the clock's own twitch between polls
        pv = &m;
        if (m.zone) r.drift = std::max(r.drift, std::abs(m.rel));
        else { r.maxErr = std::max(r.maxErr, std::abs(m.err)); sum += std::abs(m.err); n++; }
    }
    r.meanErr = n ? sum / n : 0;
    if (r.jump > 0.02) { snprintf(b, sizeof b, "  %-13s largest clock twitch %.3f s at t=%.2f", sc.name.c_str(), r.jump, jumpAt); r.lines.push_back(b); }
    // `located`: a no-timeline player found mid-song is not located until its first track change; everyone else always
    double nextT = 1e9; for (auto& e : ev) if (e.k == 'S' && e.t > ev[0].t) { nextT = e.t; break; }
    for (auto& m : sm) {
        if (sc.startMid && m.t > nextT - 0.001 && m.t < nextT + 0.1) continue;
        if (m.located != (!sc.startMid || m.t >= nextT)) r.locOk = false;
    }
    // seeks: every followed seek needs a detection within its settle window + 3 s; detections explained by no event are false
    for (auto& e : ev) if (e.seek && e.followed && !e.noDetect) {
        r.scr++;
        for (double d : dets) if (d >= e.t && d <= e.settle + 3) { r.det++; break; }
    }
    for (double d : dets) { bool ex = false; for (auto& e : ev) if (d >= e.t - 0.1 && d <= e.settle + 3) ex = true; if (!ex) r.falseSeeks++; }
    // delay to right, per followed event: the last out-of-tolerance poll before the next event, counted from the event time
    for (size_t i = 0; i < ev.size(); i++) {
        auto& e = ev[i];
        double segEnd = i + 1 < ev.size() ? ev[i + 1].t - 0.1 : sc.end, lastBad = -1, delay = -1; bool any = false, tail = false;
        if (e.followed) {
            for (auto& m : sm) if (m.t >= e.t && m.t < segEnd && m.ok) { any = true; if (std::abs(m.rel) > sc.tol) { lastBad = m.t; tail = m.t >= segEnd - 0.25; } }
            delay = !any ? -2 : tail ? 1e9 : lastBad < 0 ? 0 : lastBad - e.t + 0.1;
            if (delay >= 0) { r.maxDelay = std::max(r.maxDelay, delay); if (delay > (e.settle - e.t) + sc.slack) r.pass = false; }
        }
        std::string ds = !e.followed ? "n/f (known limit: not followed)" : delay == -2 ? "n/a (clock not located)" : delay > 1e8 ? "NEVER" : (snprintf(b, sizeof b, "%.2f s", delay), b);
        snprintf(b, sizeof b, "  %-13s %-8s t=%5.1f  delay %s (player settles %.2f s after the event)", sc.name.c_str(), e.label.c_str(), e.t, ds.c_str(), e.settle - e.t);
        r.lines.push_back(b);
    }
    // duration: never the previous track's once the new title is up; the new one 0.3 s after the player publishes it
    for (auto& e : ev) if (e.k == 'S') {
        int tr = e.title == L"Song A" ? 1 : 2;
        for (auto& m : sm) {
            if (m.trk != tr || m.t < e.t + 0.05 || (tr == 1 && m.t > nextT - 0.1)) continue;   // (a player may publish the next duration just before its title)
            bool known = sc.durKnown && m.t >= e.durAt + 0.3;
            if (!sc.durKnown ? m.dur != 0 : known ? std::abs(m.dur - e.dur) > 0.5 : (e.oldDur > 0 && std::abs(m.dur - e.oldDur) < 0.5)) r.durBad++;
        }
    }
    if (r.maxErr > sc.maxErrT || r.meanErr > sc.meanT || r.det != r.scr || r.falseSeeks || r.durBad || !r.locOk || r.drift > 0.1 || r.jump > sc.jumpT) r.pass = false;
    return r;
}

// the pure unit checks that are not part of a scripted player
bool UnitChecks(std::vector<std::string>& out) {
    bool ok = true; char b[200];
    auto rep = [&](const char* n, bool p, double v) { snprintf(b, sizeof b, "unit %-18s %s (%.3f)", n, p ? "PASS" : "FAIL", v); out.push_back(b); ok &= p; };
    ClockIn in; in.key = L"a|b"; in.app = L"x"; in.playing = true; in.end = 20; in.pos = 0.2; in.stamp = 100; in.now = 100;
    {   // clamp: a player that stops reporting at the end
        PlayerClock c; NowPlaying np; np.artist = L"a"; np.title = L"b"; c.Step(in, np);
        double mx = 0;
        for (double t = 100.1; t < 160; t += 0.1) { ClockIn i2 = in; i2.now = t; i2.age = t - 100; c.Step(i2, np); mx = std::max(mx, np.Position(t)); }
        rep("clamp duration+2", mx <= 22.05 && mx >= 21.95 && np.seeks == 0, mx);
    }
    {   // a stale echo (older stamp, wild position) never moves the clock; a future stamp is "now"
        PlayerClock c; NowPlaying np; c.Step(in, np);
        ClockIn a = in; a.pos = 8.3; a.stamp = 108; a.now = 108; a.age = 0; c.Step(a, np);   // steady report at 8 s
        double before = np.Position(110);
        ClockIn e = in; e.pos = 15.3; e.stamp = 105; e.now = 110; e.age = 5; c.Step(e, np);   // older stamp
        e.stamp = 108; c.Step(e, np);                                                       // same stamp again
        rep("stale echo ignored", std::abs(np.Position(110) - before) < 1e-9 && np.seeks == 0, np.Position(110) - before);
        ClockIn f = in; f.pos = 12.3; f.stamp = 300; f.now = 111; f.age = -189; c.Step(f, np);   // from the future: age 0
        rep("future stamp as now", std::abs(np.Position(111) - 12.3) < 1e-6 && np.seeks == 1, np.Position(111));
        ClockIn o = in; o.pos = 5.3; o.stamp = 400; o.now = 112; o.age = 7200; c.Step(o, np);    // absurdly old age: also "now"
        rep("absurd age as now", std::abs(np.Position(112) - 5.3) < 1e-6, np.Position(112));
    }
    return ok;
}
}

int RunTest(int argc, wchar_t** argv) {
    bool want = false; std::wstring outp;
    for (int i = 1; i < argc; i++) { std::wstring a = argv[i]; if (a == L"--media-test") want = true; else if (a == L"--out" && i + 1 < argc) outp = argv[++i]; }
    if (!want) return -1;
    std::vector<std::string> L;
    L.push_back("scenario\tmaxErr\tmeanErr\tseeks(det/scripted)\tfalse\tmaxDelay\tjump\tdrift\tlimitErr\tdurBad\tlocated\tverdict");
    L.push_back("thresholds: max|err| <= 0.06 s (coarse 0.8), mean <= 0.03 s (coarse 0.5), every followed seek detected, no false seeks, delay <= event settle + 0.35 s (coarse +2.5 s),");
    L.push_back("  twitch (clock change per poll beyond the truth) <= 0.01 s (coarse 0.15), drift after unfollowed seeks <= 0.1 s, duration never the previous track's and right 0.3 s after the player publishes it. Errors exclude [event-0.1, settle+0.3].");
    bool all = true; std::vector<std::string> detail;
    for (const char* p : {"swiftify", "spotify", "browser", "coarse", "no-timeline", "no-timeline-mid", "late-duration"}) {
        Res r = Run(Build(p)); char b[400];
        snprintf(b, sizeof b, "%s\t%.3f\t%.3f\t%d/%d\t%d\t%.2f\t%.3f\t%.3f\t%.2f\t%d\t%s\t%s", p, r.maxErr, r.meanErr, r.det, r.scr, r.falseSeeks, r.maxDelay, r.jump, r.drift, r.lim, r.durBad, r.locOk ? "ok" : "BAD", r.pass ? "PASS" : "FAIL");
        L.push_back(b); all &= r.pass;
        for (auto& l : r.lines) detail.push_back(l);
    }
    L.push_back("per-event delay (seconds from the event until the clock is within tolerance for good):");
    for (auto& d : detail) L.push_back(d);
    all &= UnitChecks(L);
    L.push_back(all ? "media-test: ALL PASS" : "media-test: FAILED");
    FILE* f = outp.empty() ? nullptr : _wfopen(outp.c_str(), L"w");
    for (auto& l : L) { LOG("%s", l.c_str()); if (f) fprintf(f, "%s\n", l.c_str()); }
    if (f) fclose(f);
    return all ? 0 : 1;
}
}
