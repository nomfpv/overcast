#pragma once
#include "common.h"
#include "settings.h"
#include "analyzer.h"

// "Song picks the weather": the song's mood (lyric words, cover, loudness, drops) leans the weather toward soft rain,
// a thunderstorm, snow or a clear sky. It is a blend on top of the smoothed settings and is taken off again before the
// next ease, so the saved settings and the user's preset are never touched.
namespace songweather {
struct Moments { float gust = 0; float strike = 0; };   // one-off pushes this frame (wind swell, lightning strength)
// Call before eff.EaseWeather: removes last frame's blend.
void Undo(Settings& eff);
// Call after the music state is known. level: 0 in a quiet part, ~1 in a full chorus. amount: master x viewability.
Moments Apply(Settings& eff, bool on, bool playing, const MusicState& ms, float level, float amount, bool choreo, float dt);
}
