#pragma once
#include "common.h"
#include <d2d1_3.h>

// The lyric layer's own light: the words are drawn by Direct2D into a sharp front layer and a half-size back
// layer (echoes, far type), then one D3D11 chain turns them into the final premultiplied layer: a multi-scale
// bloom (tight glow + wide halo), a soft drop shadow that keeps words readable over bright windows, chromatic
// split on hits, and a defocused back layer for depth.
namespace kpost {
struct Params {
    float pw = 1;          // paper white
    float glow = 0.6f;     // bloom strength
    float threshold = 0.75f;  // bloom starts at this fraction of paper white
    float chroma = 0;      // chromatic split amount (0..1)
    float flash = 0;       // brief extra bloom on hard hits (0..1)
    float shadow = 0.4f;   // drop shadow opacity
    float grain = 0.02f;   // film grain on the letters
    float time = 0;
    float scan = 0;        // fine scanlines on the letters (terminal looks)
    float cx = 0.5f, cy = 0.5f;   // centre of the chromatic split (uv)
    float streak = 0;      // anamorphic glow streaks along the bright parts, on hits (0..1)
    float heat = 0;        // heat shimmer: the picture wobbles upward, for a build (0..1)
    float tear = 0;        // horizontal scan tear, for a drop (0..1)
    float trail = 0;       // afterglow of the bright parts (a half-resolution feedback buffer); 0 = off
    float trailTau = 0.3f; // how long it lingers, seconds
    float dt = 1.0f / 60;  // frame time, so the afterglow fades at the same speed at any frame rate
};
bool Prepare(ID3D11Texture2D* out);   // (re)creates the layers for this output; false = draw straight into `out`
ID2D1Bitmap1* Front();
ID2D1Bitmap1* Back();                 // half resolution
ID3D11ShaderResourceView* FrontSrv();  // the sharp letters alone (no shadow, bloom or back layer)
void Run(const Params& p);            // layers -> out
void TimerBegin();
void TimerEnd();
bool TakeGpuMs(float& ms);            // a finished measurement, if one is ready
// test aid: save the finished lyric layer alone, composited over an image (sRGB PNG, same size or stretched)
bool Dump(const std::wstring& path, const std::wstring& background, float pw);
}
