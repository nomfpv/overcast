#pragma once
#include "common.h"

// Water on the outside of the pane, simulated on the CPU in pixels.
//  - Rain impacts follow a power-law size distribution; some throw satellite droplets.
//  - Drops stay pinned (contact-angle hysteresis) until gravity wins, then slide in stick-slip motion
//    over a friction field. Wet trails lower the friction, so later drops follow old paths.
//  - Every merge conserves volume. Runners sweep up the beads they cross and shed small beads behind them.
struct GlassParams {
    float rain = 0.5f, amount = 0.6f, dropSize = 1.0f, stickiness = 1.0f, slideSpeed = 1.0f, beads = 1.0f;
    float wind = 0.0f;
    float gust = 0.0f;       // 0..1: a gust right now (sheets of rain sweep across the pane)
    float snow = 0.0f;       // falling snow: occasional near flakes melt onto the glass
    float frostMelt = 0.0f;  // 0..1: frost thawing into running meltwater drops around the edges
    float cursorX = -1e5f, cursorY = -1e5f;
    bool cursorAttract = false;
};

struct DropInstance { float x, y, r, stretch, dirX, dirY, seed, grow; };          // field splat
struct StampInstance { float x0, y0, x1, y1, r, strength, kind, seed; };          // fog-state capsule (0 trail, 1 finger)

class GlassSim {
public:
    void Init(int width, int height, uint32_t seed);
    void Step(float dt, const GlassParams& p);
    void Finger(float x0, float y0, float x1, float y1, float radius, float water = 0);   // cursor wipe of the inner condensation
    void Splash(float x, float y, float strength, float radius);   // burst of water droplets (snowball splats, melt drips)
    void Clear();
    void Sweep(float xFrom, float xTo, float tilt);   // squeegee blade from xFrom to xTo: drops under it ride along at its edge
    void Shake(float strength);   // the pane shudders (music drops): drops break loose and run, beads jitter
    void Thin(float keep);        // keep about this fraction of the water (the water setting was turned down)
    std::vector<DropInstance> drops;    // output for this frame
    std::vector<StampInstance> stamps;  // output for this frame
    size_t Count() const { return d_.size(); }
private:
    struct D {
        float x, y, r, vx, vy;
        float feedR, rcf, patience, stall, seed, grow, stretch, dirX, dirY, ou, beadAcc, nextBead, age;
        bool sliding, bead;
        bool keep;   // left over after the rain (dry pane with water set): stays pinned and does not dry
    };
    std::vector<D> d_;
    int w_ = 0, h_ = 0;
    float scale_ = 1;          // px per "1440p pixel"
    Rng rng_;
    float wipeAcc_ = 0;        // wiped path length since the last bead was left at the edge
    double t_ = 0;
    // friction field + wet trails on a coarse grid
    int fw_ = 0, fh_ = 0, ww_ = 0, wh_ = 0;
    float fcell_ = 22, wcell_ = 10;
    std::vector<float> fric_;
    std::vector<double> wetT_;
    std::vector<int> head_, next_;
    float Friction(float x, float y) const;
    float Wet(float x, float y) const;
    void MarkWet(float x0, float y0, float x1, float y1, float r);
    void Impact(float x, float y, float r, const GlassParams& p, bool startSliding = false);
    void Merge(D& a, D& b);
    float PowerLaw(float r0k, float r1k, float invK);
};
