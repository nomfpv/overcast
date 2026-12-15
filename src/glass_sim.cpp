#include "glass_sim.h"

namespace {
constexpr size_t kMaxDrops = 16000;
constexpr float kCoalesce = 1.08f;     // merge when centres are closer than this * (r1 + r2)
constexpr float kRCrit = 8.5f;         // px at 1440p: pinned drops below this radius stay put
constexpr float kPromote = 2.2f;       // beads that grow past this become drops

float Hash(int x, int y, uint32_t s) {
    uint32_t h = (uint32_t)x * 374761393u + (uint32_t)y * 668265263u + s * 2246822519u;
    h = (h ^ (h >> 13)) * 1274126177u;
    return ((h ^ (h >> 16)) & 0xffffff) / 16777216.0f;
}
}

void GlassSim::Init(int width, int height, uint32_t seed) {
    w_ = width; h_ = height;
    scale_ = height / 1440.0f;
    rng_.s = seed | 1;
    fcell_ = 22 * scale_; wcell_ = 10 * scale_;
    fw_ = (int)(w_ / fcell_) + 3; fh_ = (int)(h_ / fcell_) + 3;
    fric_.resize((size_t)fw_ * fh_);
    for (int y = 0; y < fh_; y++)
        for (int x = 0; x < fw_; x++) {
            // smooth unevenness plus sparse sticky defects (dirt, scratches)
            float base = 0.55f + 0.5f * Hash(x / 4, y / 4, seed) + 0.3f * Hash(x, y, seed + 7);
            if (Hash(x, y, seed + 13) < 0.2f) base += 0.9f + Hash(x, y, seed + 21);
            fric_[(size_t)y * fw_ + x] = base;
        }
    ww_ = (int)(w_ / wcell_) + 2; wh_ = (int)(h_ / wcell_) + 2;
    wetT_.assign((size_t)ww_ * wh_, -1e9f);
    d_.clear();
    d_.reserve(kMaxDrops);
}

void GlassSim::Shake(float s) {
    s = Clamp01(s);
    if (s < 0.02f) return;
    // a jolt through the glass: everything above a size that falls with the strength lets go and runs
    float minR = Lerp(5.0f, 2.2f, s) * scale_;
    for (auto& d : d_) {
        if (d.r <= 0) continue;
        if (!d.bead && d.r >= minR) {
            d.sliding = true;
            d.stall = 0;
            d.vy += s * rng_.Range(120.0f, 320.0f) * scale_;
            d.vx += rng_.Range(-1.0f, 1.0f) * s * 50.0f * scale_;
            d.patience = rng_.Range(0.5f, 1.5f);
        } else {
            d.x += rng_.Range(-1.0f, 1.0f) * s * 1.2f * scale_;   // small beads only shiver
            d.y += rng_.Range(0.0f, 1.0f) * s * 1.5f * scale_;
        }
    }
}

void GlassSim::Thin(float keep) {
    keep = Clamp01(keep);
    if (keep >= 0.999f) return;
    d_.erase(std::remove_if(d_.begin(), d_.end(), [&](const D&) { return rng_.F() > keep; }), d_.end());
}

void GlassSim::Clear() { d_.clear(); std::fill(wetT_.begin(), wetT_.end(), -1e9f); }

float GlassSim::PowerLaw(float r0, float r1, float alpha) {
    float u = rng_.F();
    float k = 1 - alpha;
    return std::pow(std::pow(r0, k) + u * (std::pow(r1, k) - std::pow(r0, k)), 1 / k);
}

float GlassSim::Wet(float x, float y) const {
    int cx = std::clamp((int)(x / wcell_), 0, ww_ - 1), cy = std::clamp((int)(y / wcell_), 0, wh_ - 1);
    float age = t_ - wetT_[(size_t)cy * ww_ + cx];
    return age < 0 ? 0 : std::exp(-age / 28.0f);
}

void GlassSim::MarkWet(float x, float y, float r) {
    int x0 = (int)((x - r) / wcell_), x1 = (int)((x + r) / wcell_), cy = (int)(y / wcell_);
    if (cy < 0 || cy >= wh_) return;
    for (int cx = std::max(x0, 0); cx <= std::min(x1, ww_ - 1); cx++) wetT_[(size_t)cy * ww_ + cx] = t_;
}

float GlassSim::Friction(float x, float y) const {
    float fx = x / fcell_ + 1, fy = y / fcell_ + 1;
    int ix = std::clamp((int)fx, 0, fw_ - 2), iy = std::clamp((int)fy, 0, fh_ - 2);
    float tx = Clamp01(fx - ix), ty = Clamp01(fy - iy);
    auto at = [&](int a, int b) { return fric_[(size_t)b * fw_ + a]; };
    float f = Lerp(Lerp(at(ix, iy), at(ix + 1, iy), tx), Lerp(at(ix, iy + 1), at(ix + 1, iy + 1), tx), ty);
    return f * (1 - 0.65f * Wet(x, y));   // old trails are slick
}

void GlassSim::Merge(D& a, D& b) {
    // volume-weighted; the bigger drop keeps its identity
    D& big = a.r >= b.r ? a : b;
    D& sm = a.r >= b.r ? b : a;
    float va = big.r * big.r * big.r, vb = sm.r * sm.r * sm.r, v = va + vb;
    float wb = vb / v;
    if (!big.sliding) wb *= 0.35f;   // a pinned drop's far contact line stays put
    big.x = Lerp(big.x, sm.x, wb); big.y = Lerp(big.y, sm.y, wb);
    big.vx = Lerp(big.vx, sm.vx, vb / v); big.vy = Lerp(big.vy, sm.vy, vb / v);
    big.r = std::cbrt(v);
    big.bead = big.bead && big.r < kPromote * scale_;
    if (sm.sliding && !big.sliding && vb > va * 0.3f) { big.sliding = true; big.rcf = 0.75f; }
    big.grow = std::min(big.grow, 0.85f);
    sm.r = 0;
}

void GlassSim::Impact(float x, float y, float r, const GlassParams& p) {
    if (d_.size() >= kMaxDrops) {
        // at capacity: recycle the smallest bead nearby in the list
        size_t pick = rng_.Next() % d_.size();
        d_[pick] = d_.back();
        d_.pop_back();
    }
    D n{};
    n.x = x; n.y = y; n.r = r;
    n.rcf = 0.8f + 2.2f * std::pow(rng_.F(), 3.0f);     // most drops normal, a few on sticky sites
    n.patience = rng_.Range(0.5f, 3.0f);
    n.seed = rng_.F();
    n.grow = 0;
    n.stretch = 1;
    n.dirX = 0; n.dirY = 1;
    n.bead = r < kPromote * scale_;
    d_.push_back(n);
    // a third of the bigger impacts throw satellite droplets
    if (r > 3 * scale_ && rng_.F() < 0.3f) {
        int k = 2 + (int)(rng_.F() * 5);
        for (int i = 0; i < k && d_.size() < kMaxDrops; i++) {
            float a = rng_.Range(0, 6.2832f), dist = r * rng_.Range(1.6f, 4.0f);
            D s = n;
            s.x = x + std::cos(a) * dist; s.y = y + std::sin(a) * dist;
            s.r = r * rng_.Range(0.12f, 0.3f);
            s.bead = true; s.seed = rng_.F(); s.grow = 0.5f;
            d_.push_back(s);
        }
    }
    (void)p;
}

void GlassSim::Finger(float x0, float y0, float x1, float y1, float radius) {
    stamps.push_back({x0, y0, x1, y1, radius, 1.0f, 1.0f, 0});
}

void GlassSim::Step(float dt, const GlassParams& p) {
    t_ += dt;
    drops.clear();
    stamps.clear();   // finger stamps are added by the caller after Step

    // ---- impacts (Poisson): many fine droplets, few big drops
    float mp = (float)w_ * h_ / 1e6f;
    float rate = p.amount * (130.0f + 850.0f * std::pow(p.rain, 1.2f)) * mp;
    int n = 0;
    for (float acc = rate * dt + rng_.F(); acc >= 1; acc -= 1) n++;
    float rMax = 16.0f * scale_ * p.dropSize;
    for (int i = 0; i < n; i++) {
        float r = PowerLaw(1.1f * scale_, rMax, 1.9f);
        Impact(rng_.Range(0, (float)w_), rng_.Range(-r, (float)h_), r, p);
    }

    const float g = 1.0f;
    float rcBase = kRCrit * scale_ * p.dropSize * p.stickiness;
    for (auto& d : d_) {
        if (d.r <= 0) continue;
        d.age += dt;
        d.grow = std::min(1.0f, d.grow + dt * 5.0f);
        float px = d.x, py = d.y;
        float rc = rcBase * d.rcf * (1 - 0.12f * Wet(d.x, d.y));
        if (!d.sliding) {
            if (!d.bead && d.r >= rc) { d.sliding = true; d.vy = 0; d.rcf = 0.8f + rng_.F() * 0.3f; }
            d.stretch = Approach(d.stretch, 1.0f, 0.6f, dt);
        }
        if (d.sliding) {
            // gravity beyond the pinning force drives the drop; friction (static > dynamic) holds it back
            float drive = (d.r / rc - 0.85f) * 520.0f * scale_ * p.slideSpeed * g;
            float fr = Friction(d.x, d.y + d.r) * (d.vy > 4 ? 0.7f : 1.0f) * 140.0f * scale_;
            d.stall = (d.vy < 3) ? d.stall + dt : 0;
            float accel = drive - fr + d.stall * 260.0f * scale_;   // stall pressure lets it lurch on
            d.vy = std::max(0.0f, d.vy + accel * dt * 4.0f);
            d.vy = std::min(d.vy, 900.0f * scale_ * p.slideSpeed);
            // lateral wander: OU noise, wind, and steering into slick (wet) paths
            d.ou += (-d.ou * 1.25f + rng_.Range(-1, 1) * 2.4f) * dt;
            float fl = Friction(d.x - d.r, d.y + d.r), frr = Friction(d.x + d.r, d.y + d.r);
            float steer = (fl - frr) * 30.0f * scale_;
            d.vx = Approach(d.vx, (d.ou * 18.0f + steer) * scale_ + p.wind * 60.0f * scale_ + 0.0f, 3.0f, dt);
            if (d.vy < 1 && d.r < rc * 0.85f) { d.patience -= dt; if (d.patience < 0) { d.sliding = false; d.patience = rng_.Range(1, 4); } }
            d.x += d.vx * dt; d.y += d.vy * dt;
            float speed = std::hypot(d.vx, d.vy);
            if (speed > 1) { d.dirX = d.vx / speed; d.dirY = d.vy / speed; }
            float targetStretch = 1 + std::min(speed / (220.0f * scale_), 1.3f);
            d.stretch = Approach(d.stretch, targetStretch, targetStretch > d.stretch ? 6.0f : 0.5f, dt);
            float moved = std::hypot(d.x - px, d.y - py);
            if (moved > 0.01f) {
                stamps.push_back({px, py, d.x, d.y, d.r * 0.92f, 1.0f, 0.0f, d.seed});
                MarkWet(d.x, d.y, d.r);
            }
            // pearling: shed small beads near the centreline behind the tail
            d.beadAcc += moved;
            float beadR = d.r * rng_.Range(0.16f, 0.28f);
            float spacing = beadR * 2 * rng_.Range(3.0f, 8.0f) / std::max(p.beads, 0.05f);
            if (d.beadAcc > spacing && speed > 20 * scale_ && d_.size() < kMaxDrops && p.beads > 0.01f) {
                d.beadAcc = 0;
                float vb = beadR * beadR * beadR;
                d.r = std::cbrt(std::max(d.r * d.r * d.r - vb, 0.1f));
                D b{};
                b.x = d.x + rng_.Range(-0.25f, 0.25f) * d.r; b.y = d.y - d.r * d.stretch * 1.3f;
                b.r = beadR; b.bead = true; b.seed = rng_.F(); b.grow = 1; b.stretch = 1; b.dirY = 1; b.rcf = 3;
                d_.push_back(b);
            }
        }
        // beads slowly evaporate once the rain stops; drops much more slowly
        if (p.rain < 0.02f) d.r -= dt * (d.bead ? 0.08f : 0.015f) * scale_;
    }

    // ---- coalescence via a spatial hash
    float cell = 26.0f * scale_;
    int gw = (int)(w_ / cell) + 3, gh = (int)(h_ / cell) + 4;
    std::vector<int> head((size_t)gw * gh, -1), next(d_.size(), -1);
    for (int i = 0; i < (int)d_.size(); i++) {
        D& a = d_[i];
        if (a.r <= 0.05f || a.y < -40 || a.y > h_ + 40) continue;
        int cx = std::clamp((int)(a.x / cell) + 1, 0, gw - 1), cy = std::clamp((int)(a.y / cell) + 1, 0, gh - 1);
        int reach = std::max(1, (int)std::ceil((a.r * 2.4f * a.stretch) / cell));
        for (int dy = -reach; dy <= reach; dy++)
            for (int dx = -reach; dx <= reach; dx++) {
                int x = cx + dx, y = cy + dy;
                if (x < 0 || y < 0 || x >= gw || y >= gh) continue;
                for (int j = head[(size_t)y * gw + x]; j >= 0; j = next[j]) {
                    D& b = d_[j];
                    if (b.r <= 0.05f || a.r <= 0.05f) continue;
                    // a runner's footprint is stretched along its path
                    float ex = a.x - b.x, ey = a.y - b.y;
                    float st = std::max(a.sliding ? a.stretch : 1.0f, b.sliding ? b.stretch : 1.0f);
                    float along = ex * (a.sliding ? a.dirX : b.dirX) + ey * (a.sliding ? a.dirY : b.dirY);
                    float across2 = ex * ex + ey * ey - along * along;
                    float dist = std::sqrt(std::max(across2, 0.0f) + (along / st) * (along / st));
                    if (dist < kCoalesce * (a.r + b.r)) Merge(a, b);
                }
            }
        if (a.r > 0.05f) {
            int c = cy * gw + cx;
            next[i] = head[c];
            head[c] = i;
        }
    }
    d_.erase(std::remove_if(d_.begin(), d_.end(), [&](const D& d) { return d.r <= 0.05f || d.y > h_ + d.r * 4 + 20; }), d_.end());

    drops.reserve(d_.size());
    for (auto& d : d_) drops.push_back({d.x, d.y, d.r, d.sliding ? d.stretch : std::max(d.stretch, 1.0f), d.dirX, d.dirY, d.seed, d.grow});
}
