#pragma once
#include "textfx.h"
#include "lyrics.h"
#include "analyzer.h"
#include <string>
#include <vector>

// The song director: a profile of the song (album art, lyric text, audio, metadata) picks one of a set of art
// directions and varies it within its bounds, so every song gets its own coherent look: type pairing, palette,
// motion vocabulary, karaoke sweep, camera personality, layout habits, texture and light. Same song, same look.
namespace kstyle {

enum Sweep { SwGlow, SwWipe, SwFlicker, SwType, SwPop, SwBleed };
enum CamP { CamLocked, CamDrift, CamHandheld, CamWhip, CamPunch };
enum Align { AlAlternate, AlCentre, AlLeft, AlRight, AlLoose };
enum PalMode { PalDuo, PalAccent, PalMono, PalWarm, PalCold, PalPhosphor, PalPastel, PalSunset, PalDeep, PalRed };

struct Style {
    const char* name = "";
    // type: hero, chorus hero, small supporting face, hairline cut, soft face (italic / whisper)
    Face hero = Face::Heavy, chorus = Face::Black, support = Face::Light, thin = Face::Thin, soft = Face::Serif;
    int supportMode = 0;        // 0 small tracked caps, 1 the soft face, 2 the hairline cut
    bool outlineUnlit = true;   // unsung words wait as outlines (else as a faint fill)
    // colour
    int pal = PalDuo; float sat = 1, hot = 1;   // palette mode, saturation, HDR heat
    // motion
    int enterVerse = 0, enterSupport = 0, enterHero = 1, enterBridge = 2;   // kinetic.cpp Enter values
    bool dropGlitch = true;
    int sweep = SwGlow; float spring = 1, blur = 1;
    // camera
    int cam = CamPunch; float camAmt = 1;
    // layout: weights for stack, wall, inline, crescendo, vertical, whisper, stream
    float w[7] = {1, 1, 0.6f, 1, 0.5f, 1, 1};
    int align = AlAlternate; float size = 1, chorusSize = 1, tilt = 0;
    // texture and light
    float glow = 1, threshold = 1, chroma = 1, grain = 0.012f, shadow = 0.5f, scan = 0;
    float depth = 0;       // 3D letters this look brings by itself (added to the user's slider)
    float streak = 0.2f;   // anamorphic light streaks: on hero words and, a little, all the time
    float chromaBase = 0;  // a spectral fringe that is always there (the rest comes on hits and flashes)
    bool echoes = true, labels = true, brackets = false, counter = false;
};

struct Art { bool valid = false; float lum = 0.3f, sat = 0.5f, contrast = 0.3f, warm = 0, hues = 1, flat = 0.3f; float h1 = 0.94f, s1 = 0.7f, h2 = 0.54f; };
struct Text {
    int script = 0;             // 0 latin, 1 cyrillic, 2 cjk, 3 arabic/hebrew, 4 other
    int lang = 0;               // 0 english/unknown, 1 german
    float density = 1.5f;       // sung words per second
    float lineLen = 6, repetition = 0.3f, shout = 0, profanity = 0;
    float love = 0, loss = 0, night = 0, city = 0, money = 0, violence = 0, faith = 0, party = 0, nature = 0, cold = 0, heat = 0, dream = 0, tech = 0;
    float winter = 0, sunny = 0;   // season words (snow, christmas / summer, sunshine), for the song-picks-the-weather mode
    int timing = 0;             // 0 word-synced, 1 line, 2 estimated
    std::wstring sample;        // some of the text, for font coverage checks
};
struct Audio { float energy = 0.5f, peak = 0.5f, bpm = 0, bass = 0.5f, bright = 0.5f, dist = 0, perc = 0.5f, vocal = 0.5f; float seconds = 0; };

int Count();                        // directions
const char* Name(int i);
Art AnalyzeArt(const uint8_t* bgra, int w, int h, int stride);
Text AnalyzeLyrics(const Lyrics& ly);
void Listen(Audio& a, const MusicState& m, float dt);   // accumulate while the intro plays

struct Decision { int dir = 0; Style st; std::string why; uint32_t seed = 0; };
// forced: 0 auto, else 1-based direction; variety 0 = always the best fit, 1 = may stray to other good fits
Decision Direct(const Art& art, const Text& text, const Audio& audio, const std::wstring& artist, const std::wstring& title, int forced, float variety);
}
