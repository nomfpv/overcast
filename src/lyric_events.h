#pragma once
#include <vector>
#include <cstdint>

// What the lyric display just did, for anything that wants to react (sound effects first of all).
// The display pushes events while it draws a frame; a listener takes them once per frame.
// Everything happens on the main thread.
namespace lyricev {
enum class Kind : uint8_t {
    LineIn,      // a new line starts to enter
    LineOut,     // a line starts to leave
    WordOn,      // a word lights up as it is sung
    HeroOn,      // the hero word of a line lights up
    Carry,       // a repeated hero word travels to its new place
    CameraMove,  // the camera pans, whips or cuts to the next line
    Drop,        // the drop moment (flash, shake, rings)
    SectionIn,   // a new section begins (verse, pre-chorus, chorus, bridge)
    BreakIn,     // an instrumental break begins
    TitleIn,     // the title card appears
    WordFx,      // a word acts out its meaning as it is sung; variant: 1 fall, 2 rise, 3 spin, 4 shake, 5 boom, 6 small, 7 big, 8 fade, 9 stretch, 10 pulse
    Glitch,      // a word glitches in (jitter and colour split), mostly on drops
    Ring,        // an outline ring bursts off a hero word (drop lines)
    HeroSoon,    // a chorus or drop hero word will light in `duration` seconds (pushed 0.8-1.2 s ahead), for swells that land on it
};

struct Event {
    Kind kind{};
    float strength = 1;    // 0..1: how big the moment is (size of the word, energy of the section)
    float x = 0.5f;        // 0..1 across the screen, for stereo placement
    float y = 0.5f;        // 0..1 down the screen
    float duration = 0;    // seconds the visual move takes (entrances, pans, carries), 0 if instant
    int variant = 0;       // which entrance / exit / camera style, so different moves can sound different
    int section = 0;       // 0 verse, 1 pre-chorus, 2 chorus, 3 bridge
    bool estimated = false;// lyrics with guessed timing: keep reactions soft
};

inline std::vector<Event>& Queue() { static std::vector<Event> q; return q; }
inline void Push(const Event& e) { auto& q = Queue(); if (q.size() < 256) q.push_back(e); }
// Returns this frame's events and empties the queue.
inline std::vector<Event> Take() { std::vector<Event> out; out.swap(Queue()); return out; }
}