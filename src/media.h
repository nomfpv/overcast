#pragma once
#include <string>
#include <vector>
#include <memory>
#include <cstdint>

// What is playing right now, from the Windows media session (Spotify, browsers, any player with media keys).
struct NowPlaying {
    std::wstring title, artist, album, app;
    double duration = 0;        // seconds, 0 if unknown
    double position = 0;        // seconds at `positionAt`
    double positionAt = 0;      // NowSeconds() when position was valid
    double lastTimelineUpdate = 0;
    double rate = 1;            // playback speed (1 = normal)
    double reportAt = 0;        // NowSeconds() of the last fresh timeline report from the player (0 = none yet)
    int reports = 0;            // fresh timeline reports since the track started (browsers often send just one)
    int seeks = 0;              // reports that disagreed with the running clock by more than the player's seek threshold (0.25 s .. 1.5 s)
    bool timeline = false;      // the player has given a real position report for this track (a fresh LastUpdatedTime stamp)
    bool located = true;        // the clock is believable (false: track was already running at app start and no timeline)
    bool playing = false;
    bool valid = false;
    std::shared_ptr<const std::vector<uint8_t>> art;   // encoded cover image (jpeg/png), shared for O(1) snapshots
    uint32_t trackId = 0;       // changes whenever title/artist change
    uint32_t artId = 0;         // changes whenever the cover changes
    bool HasArt() const { return art && !art->empty(); }
    double Position(double now) const { return position + (playing ? (now - positionAt) * rate : 0); }
    // The player has gone quiet about its position (typical for browsers): our clock is pure extrapolation.
    bool Sparse(double now) const { return playing && (reports <= 1 || now - reportAt > 12); }
};

namespace media {
// One observation of the player (what Poll reads from the session), as plain numbers.
struct ClockIn {
    std::wstring key, app;      // "artist|title" (track identity) and the player's app id (its report quality is learned per app)
    bool playing = false, first = false;   // first: the very first poll of the app (a track already running has an unknown position)
    double rate = 1, pos = 0, end = 0;     // timeline: position at `stamp`, end - start
    double stamp = 0;           // the timeline's LastUpdatedTime in seconds (0 = the player never reports one)
    double age = 0;             // seconds since `stamp` (negative / absurd: the report is taken as "now")
    double now = 0;             // NowSeconds()
};
// Turns observations into the song clock in a NowPlaying (title/artist/app are set by the caller). No WinRT, no globals:
// a test makes a fresh one. Everything the old inline Poll() kept in statics lives here.
struct PlayerClock {
    void Step(const ClockIn& in, NowPlaying& np);
    double SeekThreshold() const;
    std::wstring lastKey, app;
    double staleEnd = 0, staleUntil = 0, durChangedAt = -1e9;   // duration shown for the previous track
    double playerRate = 1, lastRaw = -1, dev[8] = {};           // dev: recent clock-vs-report deviations of this app
    int nDev = 0, devHead = 0, intStreak = 0;                   // intStreak: consecutive whole-second positions
    bool clamped = false;       // the clock ran past duration + 2 s and was frozen (np.rate = 0 until the next anchor)
};
void Start();                    // background thread polling the media session
NowPlaying Snapshot();
void Stop();
int RunTest(int argc, wchar_t** argv);   // --media-test [--out f.tsv]: scripted players through PlayerClock; -1 if not asked for
}
