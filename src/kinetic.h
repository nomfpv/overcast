#pragma once
#include "common.h"
#include "textfx.h"
#include "lyrics.h"
#include "media.h"
#include "analyzer.h"
#include <string>
#include "settings.h"

namespace kinetic {
void Init();
// Draw this frame's lyrics into the bound FP16 layer (width x height). Returns true if anything was drawn.
bool Frame(double now, float dt, int width, int height, float paperWhite, const LyricSettings& s);
float WeatherMood();        // 0..1 energy of the music, for weather that follows the song
// The finished layer carries a soft drop shadow in its alpha and bloom as light with no alpha. For "where are the
// letters" (collisions, snow on the words) use this instead: the sharp letters only, same size, premultiplied.
// Null until the first frame was drawn.
ID3D11ShaderResourceView* LettersSrv();
std::wstring Status();
int LayoutCount();
const char* LayoutName(int i);
int StyleCount();                 // art directions the "style" setting can pick by hand (setting value = index + 1, 0 = auto)
const char* StyleName(int i);
// The song's look, for the weather to follow (read-only; linear colours, paper white = 1)
struct SongLook { const char* direction = ""; float energy = 0.5f, warmth = 0.5f, darkness = 0.5f; float accent[3]{}, accent2[3]{}, paper[3]{}; };
SongLook CurrentLook();
// --style-test: the decision and its reasons for a song's lyrics (no art, no audio)
std::string ExplainStyle(const Lyrics& ly, const std::wstring& artist, const std::wstring& title);

// --demo: built-in song, simulated clock and music, so the lyrics render the same way every run
namespace demo {
void Set(int level, double startAt);
void SetSong(int index);              // built-in demo songs: 0 the original, 1.. contrasting songs
int SongCount();
bool ArtPixels(std::vector<uint8_t>& bgra, int& w, int& h);   // the demo song's synthetic cover   // level -1 off, 0 calm, 1 mid, 2 hard; startAt = song position to begin at
bool Active();
int Level();
void Advance(float dt);
double Clock();                        // simulated "now" in seconds
double Position();                     // song position
const Lyrics& Song();
NowPlaying Playing();
MusicState Music();
}
}
