#pragma once
#include "lyrics.h"
#include "media.h"

// Auto-sync: keeps the lyric clock locked to what is actually heard.
// The media session reports the song position late, rarely or coarsely (browsers especially), so the
// lyric clock is corrected by listening: vocal onsets from the analyzer are matched to line and word starts.
namespace sync {
// Call once per frame. Resets itself when trackId changes or new lyrics arrive.
void Update(const Lyrics& ly, uint32_t trackId, const NowPlaying& np, double now);
// Seconds to add to the reported song position (already eased, never jumps).
double Offset();
// 0..1: how sure the current offset is (0 = no lock yet).
float Confidence();
// Forget what was learned for the playing song (also on disk) and start listening for the vocals from scratch.
void Resync();
void Shutdown();   // saves the learned offsets and waits for the write (at exit)
// Offline harness: "--sync-test <audio> <lrc | artist|title> [--inject S | --sweep] [--browser | --both] ...".
// Returns -1 when the command line asks for no test, else the exit code.
int RunTest(int argc, wchar_t** argv);
}