#pragma once
#include "common.h"

// Snowmen: when it snows you can scoop snow off the drifts on the desktop, roll it into balls that grow as they eat
// the snow, stack them and they come alive (face, carrot, twig arms, scarf and hat; they look at your cursor and nod
// to the music). Everything lives in virtual-desktop pixels; each monitor's Weather draws the ones on its screen and
// owns the snow piles they roll through.
//
// Input: the overlay is click-through, so a low-level mouse hook on its own thread watches the mouse. It takes a
// press only when it lands on a snowball or a snowman, or on snow lying on the bare desktop; every other click goes
// to Windows as usual.

class WindowTracker;
class Overlay;
struct Settings;

// GPU instance: one snowman (or one loose ball). Mirrors struct Snowman in shaders/snowman.hlsl.
struct GpuSnowman {
    float ball[4][4];   // centre x, y (monitor px), radius, roll angle; bottom ball first
    float box[4];       // quad to draw: x0, y0, x1, y1 (monitor px)
    float info[4];      // ball count, outfit, seed, snow on the accessories (0..1)
    float look[4];      // head yaw, head pitch, arm wave (0..1), head tilt (rad)
    float fx[4];        // melt (0..1), ledge y (monitor px) under the bottom ball, hop (0..1), squash on landing
    float scarf[4];     // scarf colour (linear rgb), alpha unused
    float hat[4];       // hat band / beanie colour (linear rgb), w: how lit up the drift under the cursor is
    float anim[4];      // seconds since it came alive (accessories pop on), wind, wetness (rain), x of the cursor
};

// A change to the snow piles of one monitor (monitor px): amount > 0 takes snow away, < 0 adds it.
struct SnowEdit { uint32_t slot; float originX, x0, x1; float amount; float pad[3]; };
// Snow clumps flung out (bursts, sprays): monitor px and px/s.
struct SnowBurst { float x, y, vx, vy; float count, spread, up, pad; };

namespace snowman {
void Start();      // loads saved snowmen and starts the input hook thread
void Stop();       // saves and stops
void Update(double dt, const Settings& s, const WindowTracker& tracker, std::vector<std::unique_ptr<Overlay>>& overlays,
            POINT cursor, bool paused);
// instances for one monitor (monitor-local coordinates)
void Instances(const RECT& monitorRect, std::vector<GpuSnowman>& out);
bool Any();        // something to draw or simulate anywhere
void Clear();      // every snowman turns back into snow
int Count();
float HoverGlow(const RECT& monitorRect, float& x, float& y);   // 1 while the cursor rests on snow it could scoop (monitor px out)
}
