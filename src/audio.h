#pragma once
#include "settings.h"
#include "weather.h"

// Weather sound: looping beds that crossfade with the visuals, and thunder timed to the lightning.
namespace audio {
bool Init();
void Update(const Settings& user, const Settings& eff, double dt, bool paused);
void Thunder(const Strike& s);   // call when lightning strikes; the sound arrives later for distant strikes
void SnowSplat(float pan = 0.0f); // soft muffled thud + wet snow burst when a snowball hits the pane
void IcicleSnap(float pan = 0.0f); // crisp crystalline clink when icicles snap off a window ledge
void Shutdown();
}
