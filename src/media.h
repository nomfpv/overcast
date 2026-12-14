#pragma once
#include <string>
#include <vector>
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
    int seeks = 0;              // reports that disagreed with the running clock by more than 0.25 s
    bool playing = false;
    bool valid = false;
    std::vector<uint8_t> art;   // encoded cover image (jpeg/png), may be empty
    uint32_t trackId = 0;       // changes whenever title/artist change
    uint32_t artId = 0;         // changes whenever the cover changes
    double Position(double now) const { return position + (playing ? (now - positionAt) * rate : 0); }
    // The player has gone quiet about its position (typical for browsers): our clock is pure extrapolation.
    bool Sparse(double now) const { return playing && (reports <= 1 || now - reportAt > 12); }
};

namespace media {
void Start();                    // background thread polling the media session
NowPlaying Snapshot();
void Stop();
}
