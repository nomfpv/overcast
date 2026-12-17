#pragma once
#include "media.h"

// Song fingerprints (Haitsma-Kalker style 32-bit codes every 20 ms, made by analyzer::Prints). While a song plays with
// a position the app can trust, its codes are stored against that position (in memory and under %APPDATA%\overcast\
// prints). When a player reports no position (a browser tab picked up mid-song) or a wrong one (a seek it never told
// anyone about), the last 3 s heard are matched against the stored ones, and that gives the real position back.
namespace songprint {
// once a frame: takes the new fingerprint frames, records them or looks for a match. `now` = NowSeconds()
void Update(const NowPlaying& np, double now);
// a position found by matching (seconds into the song at `now`); false if there is none to offer
bool Fix(double now, double& pos, float& conf);
int Agreement();
void Overruled(double positionAt);   // kinetic set the clock from a match (so it is not recorded as truth)   // matches in a row that agreed (2+: solid enough to overrule a player's own position)
void Shutdown();   // saves the current song's codes and waits for the matcher
}
