#include "fluid.h"
#include <algorithm>
#include <cmath>

namespace {
inline int Ix(int x, int y) { return std::clamp(y, 0, FluidWind::H - 1) * FluidWind::W + std::clamp(x, 0, FluidWind::W - 1); }
}

void FluidWind::Push(float x, float y, float vx, float vy, float radius) {
    float cx = x / pxW_ * W, cy = y / pxH_ * H, r = std::max(radius / pxW_ * W, 0.8f);
    int x0 = (int)std::floor(cx - r * 2), x1 = (int)std::ceil(cx + r * 2), y0 = (int)std::floor(cy - r * 2), y1 = (int)std::ceil(cy + r * 2);
    for (int j = std::max(0, y0); j <= std::min(H - 1, y1); j++)
        for (int i = std::max(0, x0); i <= std::min(W - 1, x1); i++) {
            float dx = i + 0.5f - cx, dy = j + 0.5f - cy;
            float w = std::exp(-(dx * dx + dy * dy) / (r * r));
            float* v = &vel_[(j * W + i) * 2];
            v[0] += (vx - v[0]) * w * 0.6f; v[1] += (vy - v[1]) * w * 0.6f;
        }
}

void FluidWind::Blast(float x, float y, float strength, float radius) {
    float cx = x / pxW_ * W, cy = y / pxH_ * H, r = std::max(radius / pxW_ * W, 1.0f);
    for (int j = 0; j < H; j++)
        for (int i = 0; i < W; i++) {
            float dx = i + 0.5f - cx, dy = j + 0.5f - cy, d = std::sqrt(dx * dx + dy * dy) + 1e-3f;
            float w = std::exp(-d * d / (r * r)) * strength;
            vel_[(j * W + i) * 2] += dx / d * w; vel_[(j * W + i) * 2 + 1] += dy / d * w;
        }
}

void FluidWind::Step(float dt) {
    dt = std::clamp(dt, 0.0f, 0.05f);
    const float cellX = (float)pxW_ / W, cellY = (float)pxH_ / H;
    // advect the velocity along itself (semi-Lagrangian: look back along the flow, bilinear)
    for (int j = 0; j < H; j++)
        for (int i = 0; i < W; i++) {
            const float* v = &vel_[(j * W + i) * 2];
            float x = i - v[0] * dt / cellX, y = j - v[1] * dt / cellY;
            x = std::clamp(x, 0.0f, W - 1.001f); y = std::clamp(y, 0.0f, H - 1.001f);
            int x0 = (int)x, y0 = (int)y; float fx = x - x0, fy = y - y0;
            for (int c = 0; c < 2; c++) {
                float a = vel_[Ix(x0, y0) * 2 + c], b = vel_[Ix(x0 + 1, y0) * 2 + c], d = vel_[Ix(x0, y0 + 1) * 2 + c], e = vel_[Ix(x0 + 1, y0 + 1) * 2 + c];
                tmp_[(j * W + i) * 2 + c] = (a + (b - a) * fx) + ((d + (e - d) * fx) - (a + (b - a) * fx)) * fy;
            }
        }
    vel_.swap(tmp_);
    // make it divergence-free: a swirl stays a swirl, a push becomes a pair of vortices instead of a lump
    for (int j = 0; j < H; j++)
        for (int i = 0; i < W; i++) {
            div_[j * W + i] = -0.5f * ((vel_[Ix(i + 1, j) * 2] - vel_[Ix(i - 1, j) * 2]) / cellX + (vel_[Ix(i, j + 1) * 2 + 1] - vel_[Ix(i, j - 1) * 2 + 1]) / cellY);
            p_[j * W + i] *= 0.9f;   // warm start
        }
    const float h2 = cellX * cellY;
    for (int it = 0; it < 18; it++)
        for (int j = 0; j < H; j++)
            for (int i = 0; i < W; i++)
                p_[j * W + i] = (div_[j * W + i] * h2 + p_[Ix(i - 1, j)] + p_[Ix(i + 1, j)] + p_[Ix(i, j - 1)] + p_[Ix(i, j + 1)]) * 0.25f;
    energy_ = 0;
    const float decay = std::exp(-dt * 0.6f);   // the air calms down over a few seconds
    for (int j = 0; j < H; j++)
        for (int i = 0; i < W; i++) {
            float* v = &vel_[(j * W + i) * 2];
            v[0] -= 0.5f * (p_[Ix(i + 1, j)] - p_[Ix(i - 1, j)]) / cellX;
            v[1] -= 0.5f * (p_[Ix(i, j + 1)] - p_[Ix(i, j - 1)]) / cellY;
            v[0] *= decay; v[1] *= decay;
            if (!std::isfinite(v[0]) || !std::isfinite(v[1])) { v[0] = v[1] = 0; }
            energy_ = std::max(energy_, std::abs(v[0]) + std::abs(v[1]));
        }
}
