#pragma once
#include <vector>

// A small 2D stable-fluids solver (semi-Lagrangian advection, Jacobi pressure projection) for the air in front of a
// monitor. Things stir it — the cursor, a lightning updraft, a music drop's blast — and rain, snow and leaves drift
// along with it on top of the global wind. 64 x 36 cells: well under 0.1 ms a step on the CPU.
class FluidWind {
public:
    static constexpr int W = 64, H = 36;
    void Resize(int pxW, int pxH) { pxW_ = pxW; pxH_ = pxH; }
    // a push of `vx, vy` (px/s) in a soft disc of `radius` px around (x, y)
    void Push(float x, float y, float vx, float vy, float radius);
    // a radial blast (positive outward) around (x, y)
    void Blast(float x, float y, float strength, float radius);
    void Step(float dt);
    const float* Data() const { return vel_.data(); }   // W*H pairs, px/s
    bool Active() const { return energy_ > 1.0f; }
private:
    std::vector<float> vel_ = std::vector<float>(W * H * 2, 0.0f), tmp_ = std::vector<float>(W * H * 2, 0.0f);
    std::vector<float> p_ = std::vector<float>(W * H, 0.0f), div_ = std::vector<float>(W * H, 0.0f);
    int pxW_ = 1, pxH_ = 1;
    float energy_ = 0;
};
