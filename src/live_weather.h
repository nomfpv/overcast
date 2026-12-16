#pragma once
#include "settings.h"
#include <string>

// Strictly opt-in live local weather via Open-Meteo (city name only; no IP geolocation, no GPS).
namespace liveweather {
void Start();
void Stop();
// Call once per frame on the main thread. When enabled and data is available, overlays live weather
// parameters onto `run` (leaving user's audio/lyrics/UI settings untouched).
void Apply(const Settings& user, Settings& run);
void RefreshNow();
std::string Status();
}
