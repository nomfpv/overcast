#pragma once
#include <string>
#include <vector>
#include <cstdint>

// Synced lyrics: fetching (LRCLIB, NetEase, Kugou, QQ Music, lyrics.ovh as a plain-text last resort), parsing (LRC,
// enhanced LRC, YRC, KRC, LRCLIB lyricsfile), a disk cache, and preparing them for display (sections, chorus
// detection, ad-libs, instrumental breaks, word timing).

enum class SectionType { Verse, Pre, Chorus, Bridge };

struct Section { SectionType type = SectionType::Verse; int num = 1, index = 0, count = 1; double start = 0, end = 0; };

struct Word { std::wstring text; double t = 0; bool timed = false; };

struct Line {
    double t = 0;
    std::wstring text;
    std::vector<Word> words;
    std::wstring adlib;         // "(ooh)" side notes
    std::wstring trans;         // translation / romanisation that came with the line (second language of a bilingual LRC)
    bool adlibOnly = false;
    bool chorus = false;        // the line repeats somewhere in the song
    bool inst = false;          // instrumental break marker
    int rep = 0;                // how many times this line came before
    Section sec;
};

struct Lyrics {
    std::vector<Line> lines;
    std::wstring source;        // "lrclib · word-synced" etc.
    bool wordSynced = false;
    double duration = 0;
    bool estimated = false;     // only plain lyrics existed: line times are a guess spread over the song, not real sync
    bool upgrade = false;       // replaces an earlier result for the same track (better match, word timing arrived, or the
                                // duration showed the first one was another version of the song)
    int revision = 0;           // 0 = first result for this track, 1 = the upgrade
    double scale = 1;           // != 1: the original's lyrics with every time multiplied by this (slowed / sped up version)
    std::wstring matchTitle, matchArtist;   // what the source calls the song it matched
};

namespace lyrics {
// Start fetching for a track. Returns immediately; poll Take() each frame. The duration may be 0: it is picked up
// from the media session (or SetDuration) when it arrives and the candidates are re-ranked.
void Request(uint32_t trackId, const std::wstring& title, const std::wstring& artist, const std::wstring& album, double duration);
// True when a result for this track is ready. Can fire twice per track: the first usable result as soon as it
// exists, then at most one upgrade (Lyrics::upgrade) a few seconds later if something clearly better arrived.
bool Take(uint32_t trackId, Lyrics& out);
void SetDuration(uint32_t trackId, double duration);
std::wstring Status();
std::vector<std::wstring> Tokenize(const std::wstring& text);
bool IsSmallWord(const std::wstring& w);
bool Busy(uint32_t trackId);                  // the fetch for this track is still running (an upgrade may still come)
// App start / shutdown: opens the provider connections at once and keeps them warm while music plays (needs media::Start).
void Start();
void Stop();
// --lyrics-bench: fetch every song in the list (lines "artist<TAB>title<TAB>duration") and log timings.
// cacheDir: empty = no disk cache, "*" = the real one under %APPDATA%. gap: seconds between songs (real listening
// lets connections go idle); warm: run the keep-warm thread as the app does while music plays.
int Bench(const std::wstring& songsFile, const std::wstring& cacheDir, double gap = 2, bool warm = false);
int ProbeIdle();   // --lyrics-idle-probe: how long each provider keeps an idle connection (log only)
}
