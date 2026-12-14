#pragma once
#include "settings.h"
#include <string>

// Sound effects for the kinetic lyrics. Every visual move the lyric display reports (lyric_events.h) gets a small
// synthesised sound: whooshes for entrances, ticks for words, a thump for hero words, a riser through the
// pre-chorus, an impact on the drop. Nothing is loaded from disk; every hit is built from noise, sines and FM with
// a little random variation, and played through the weather sound's engine.
namespace lyricsfx {
void Attach(void* engine);   // ma_engine* (audio.cpp owns it); the effects become one more sound in its mix
void Detach();
// Once per frame, after the lyrics were drawn: takes this frame's lyric events and turns them into sounds.
void Update(const Settings& user, const Settings& eff, double dt, bool paused);
float OutputLevel();         // smoothed peak of what the effects are playing right now (0..1)

// --sfx-render: collect what would be played during a --demo snapshot run, then write it as a float WAV
// (plus <wav>.events.csv and a <wav>.txt report with timing, clipping and density numbers).
void RecordBegin();
bool RecordFinish(const std::wstring& wavPath);
}
