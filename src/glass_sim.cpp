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
    wetT_.assign((size_t)ww_ * wh_, -1e9);
    t_ = 0;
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

void GlassSim::Clear() { d_.clear(); std::fill(wetT_.begin(), wetT_.end(), -1e9); }

float GlassSim::PowerLaw(float r0k, float r1k, float invK) {
    return std::pow(r0k + rng_.F() * (r1k - r0k), invK);
}

float GlassSim::Wet(float x, float y) const {
    float fx = x / wcell_, fy = y / wcell_;
    int ix = std::clamp((int)fx, 0, std::max(0, ww_ - 2));
    int iy = std::clamp((int)fy, 0, std::max(0, wh_ - 2));
    float tx = Clamp01(fx - ix), ty = Clamp01(fy - iy);
    auto at = [&](int cx, int cy) {
        double age = t_ - wetT_[(size_t)cy * ww_ + cx];
        return (age < 0 || age > 180.0) ? 0.0f : (float)std::exp(-age / 28.0);
    };
    return Lerp(Lerp(at(ix, iy), at(ix + 1, iy), tx), Lerp(at(ix, iy + 1), at(ix + 1, iy + 1), tx), ty);
}

void GlassSim::MarkWet(float x0, float y0, float x1, float y1, float r) {
    float dist = std::hypot(x1 - x0, y1 - y0);
    int steps = std::max(1, (int)std::ceil(dist / std::max(wcell_ * 0.6f, 1.0f)));
    for (int s = 0; s <= steps; s++) {
        float u = (float)s / steps;
        float x = Lerp(x0, x1, u), y = Lerp(y0, y1, u);
        int cx0 = std::max((int)((x - r) / wcell_), 0), cx1 = std::min((int)((x + r) / wcell_), ww_ - 1);
        int cy = (int)(y / wcell_);
        if (cy < 0 || cy >= wh_) continue;
        for (int cx = cx0; cx <= cx1; cx++) wetT_[(size_t)cy * ww_ + cx] = t_;
    }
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
    big.grow = std::min(big.grow, 0.72f);   // brief capillary wobble on coalescence
    sm.r = 0;
}

void GlassSim::Impact(float x, float y, float r, const GlassParams& p, bool startSliding) {
    if (d_.size() >= kMaxDrops) {
        // recycle the smallest bead among a few random samples so active big runners stay alive
        size_t pick = rng_.Next() % d_.size();
        for (int k = 0; k < 4; k++) {
            size_t cand = rng_.Next() % d_.size();
            if (d_[cand].r < d_[pick].r) pick = cand;
        }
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
    n.bead = !startSliding && r < kPromote * scale_;
    n.sliding = startSliding;
    if (startSliding) { n.vy = rng_.Range(25.0f, 80.0f) * scale_; n.rcf = 0.7f; }
    n.nextBead = rng_.Range(3.2f, 8.0f);
    d_.push_back(n);
    // a third of the bigger impacts throw satellite droplets
    if (!startSliding && r > 3 * scale_ && rng_.F() < 0.3f) {
        int k = 2 + (int)(rng_.F() * 5);
        for (int i = 0; i < k && d_.size() < kMaxDrops; i++) {
            float a = rng_.Range(0, 6.2832f), dist = r * rng_.Range(1.6f, 4.0f);
            D s = n;
            s.x = x + std::cos(a) * dist; s.y = y + std::sin(a) * dist;
            s.r = r * rng_.Range(0.12f, 0.3f);
            s.bead = true; s.sliding = false; s.seed = rng_.F(); s.grow = 0.5f;
            d_.push_back(s);
        }
    }
    (void)p;
}

void GlassSim::Finger(float x0, float y0, float x1, float y1, float radius, float water) {
    stamps.push_back({x0, y0, x1, y1, radius, 1.0f, 1.0f, 0});
    // the wipe pushes the water aside: it piles up along both edges of the path as beads that keep growing, merge, and run
    water = Clamp01(water);
    if (water < 0.03f || radius > 80 * scale_) return;
    float len = std::hypot(x1 - x0, y1 - y0);
    if (len < 0.5f) return;
    float nx = -(y1 - y0) / len, ny = (x1 - x0) / len;
    float spacing = Lerp(11.0f, 5.0f, water) * scale_;
    wipeAcc_ += len;
    GlassParams none;
    for (int k = 0; k < 6 && wipeAcc_ >= spacing && d_.size() < kMaxDrops; k++) {
        wipeAcc_ -= spacing;
        float u = rng_.F();
        float side = rng_.F() < 0.5f ? -1.0f : 1.0f;
        float off = radius * rng_.Range(0.9f, 1.15f);
        float r = rng_.Range(0.9f, 2.6f) * scale_;
        size_t before = d_.size();
        Impact(x0 + (x1 - x0) * u + nx * off * side, y0 + (y1 - y0) * u + ny * off * side, r, none);
        if (d_.size() > before) {
            D& b = d_[before];
            b.bead = true; b.grow = 0.5f;
            b.feedR = rng_.Range(3.0f, 9.0f) * scale_ * (0.6f + 0.6f * water);
        }
    }
}

void GlassSim::Splash(float x, float y, float strength, float radius) {
    GlassParams none;
    int count = std::clamp((int)std::lround(2.0f + strength * 10.0f), 1, 14);
    for (int i = 0; i < count && d_.size() < kMaxDrops; i++) {
        float a = rng_.Range(0.0f, 6.2831853f);
        float dist = rng_.Range(0.25f, 1.35f) * radius;
        float r = rng_.Range(2.2f, 7.5f) * scale_ * (0.5f + 0.5f * strength);
        Impact(x + std::cos(a) * dist, y + std::sin(a) * dist, r, none, strength > 0.2f && rng_.F() < 0.45f);
    }
}

void GlassSim::Step(float dt, const GlassParams& p) {
    dt = std::clamp(dt, 0.0f, 0.05f);
    t_ += dt;
    drops.clear();
    stamps.clear();   // finger stamps are added by the caller after Step

    // ---- impacts (Poisson): many fine droplets, few big drops. Only what is falling hits the pane: with no rain
    // there are no new drops (the fine-droplet floor fades in over the first few percent of rain)
    float mp = (float)w_ * h_ / 1e6f;
    const bool dry = p.rain < 0.02f && p.frostMelt < 0.02f;
    // Wind drives the rain onto the glass (a vertical pane in still air catches little), and a gust throws a sheet of
    // rain at it: the rate swells and the hits gather in a band that sweeps across the pane with the wind.
    const float aw = std::min(std::fabs(p.wind), 1.5f), gust = Clamp01(p.gust);
    float rate = p.amount * (130.0f * Clamp01(p.rain / 0.08f) + 850.0f * std::pow(p.rain, 1.2f)) * mp * (0.8f + 0.4f * aw) * (1 + 1.4f * gust);
    int n = (int)std::floor(rate * dt + rng_.F());
    float rMin = 1.1f * scale_;
    // drizzle is fine droplets, a downpour brings the big drops (raindrop sizes grow with the rain rate)
    float rMax = std::max(rMin * 1.2f, 16.0f * scale_ * std::max(p.dropSize, 0.1f) * Lerp(0.55f, 1.15f, std::sqrt(Clamp01(p.rain))));
    const float kPow = 1.0f - 1.9f, invK = 1.0f / kPow;
    float r0k = std::pow(rMin, kPow), r1k = std::pow(rMax, kPow);
    const float band = (float)std::fmod(t_ * 0.11 * (p.wind >= 0 ? 1 : -1) + 10.0, 1.0) * w_;   // the sheet's centre
    // rain coming in at an angle hits as a short smear along the wind
    const float sx = p.wind * 0.8f, sl = std::sqrt(sx * sx + 1.0f);
    for (int i = 0; i < n; i++) {
        float r = PowerLaw(r0k, r1k, invK);
        float x = rng_.Range(0, (float)w_);
        if (rng_.F() < 0.6f * gust) x = std::fmod(band + (rng_.F() + rng_.F() + rng_.F() - 1.5f) * w_ * 0.16f + w_, (float)w_);
        size_t before = d_.size();
        Impact(x, rng_.Range(-r, (float)h_), r, p);
        if (d_.size() > before && aw > 0.15f) {
            D& d = d_[before];
            d.stretch = 1 + 0.45f * std::min(aw, 1.0f) * (r > 3 * scale_ ? 1.0f : 0.5f);
            d.dirX = sx / sl; d.dirY = 1 / sl;
        }
    }

    // ---- occasional top-edge eave drips during heavy rain
    if (p.amount > 0.15f && p.rain > 0.2f) {
        float eaveRate = p.amount * p.rain * 3.5f * (w_ / 1920.0f);
        int ne = (int)std::floor(eaveRate * dt + rng_.F());
        for (int i = 0; i < ne; i++)
            Impact(rng_.Range(0, (float)w_), rng_.Range(0, 6.0f * scale_), rng_.Range(6.5f, 12.0f) * scale_ * std::max(p.dropSize, 0.35f), p, true);
    }

    // ---- snow hitting the warm pane melts into small water droplets; thawing edge frost releases running meltwater drops
    if (p.snow > 0.05f && p.amount < 0.35f) {
        float snowMeltRate = p.snow * 14.0f * mp;
        int ns = (int)std::floor(snowMeltRate * dt + rng_.F());
        for (int i = 0; i < ns; i++)
            Impact(rng_.Range(0, (float)w_), rng_.Range(0, (float)h_), rng_.Range(1.8f, 4.8f) * scale_, p);
    }
    if (p.frostMelt > 0.02f) {
        float fmRate = p.frostMelt * 32.0f * mp;
        int nf = (int)std::floor(fmRate * dt + rng_.F());
        for (int i = 0; i < nf; i++) {
            // spawn near the frosted borders (top and sides) as thawing meltwater runners
            float fx, fy;
            if (rng_.F() < 0.65f) { fx = rng_.Range(0, (float)w_); fy = rng_.Range(0, h_ * 0.16f); }
            else { fx = rng_.F() < 0.5f ? rng_.Range(0, w_ * 0.14f) : rng_.Range(w_ * 0.86f, (float)w_); fy = rng_.Range(0, h_ * 0.85f); }
            Impact(fx, fy, rng_.Range(5.5f, 11.5f) * scale_, p, true);
        }
    }

    // ---- a dry pane with water set (After the storm): the last of the rain stays as pinned drops. Resting drops
    // already there are kept first, then a few condense in until the pane holds its share; the rest dries off.
    const float rcBase0 = std::max(0.5f * scale_, kRCrit * scale_ * std::max(p.dropSize, 0.15f) * std::max(p.stickiness, 0.1f));
    if (dry && p.amount > 0.01f) {
        int target = (int)(p.amount * 260.0f * mp), have = 0;
        for (auto& d : d_) have += d.keep && d.r > 0;
        for (auto& d : d_) { if (have <= target) break; if (d.keep) { d.keep = false; have--; } }   // less water set: the extra dries off
        for (auto& d : d_) {
            if (have >= target) break;
            if (!d.keep && !d.sliding && d.r > 0.8f * scale_ && d.r < rcBase0 * 0.9f) { d.keep = true; have++; }
        }
        if (have < target) {
            int nk = std::min(target - have, (int)std::floor((target - have) * dt * 0.5f + rng_.F()));
            float kMax = std::max(rMin * 1.2f, std::min(rMax, rcBase0 * 0.8f)), k1 = std::pow(kMax, kPow);
            for (int i = 0; i < nk && d_.size() < kMaxDrops; i++) {
                size_t before = d_.size();
                Impact(rng_.Range(0, (float)w_), rng_.Range(0, (float)h_), PowerLaw(r0k, k1, invK), p);
                if (d_.size() > before) { d_[before].keep = true; d_[before].bead = false; }
            }
        }
    } else if (!dry) {
        for (auto& d : d_) d.keep = false;   // rain again: everything takes part
    }

    const float g = 1.0f;
    const float sqrtDt = std::sqrt(std::max(dt, 1e-6f));
    float rcBase = std::max(0.5f * scale_, kRCrit * scale_ * std::max(p.dropSize, 0.15f) * std::max(p.stickiness, 0.1f));
    size_t countBefore = d_.size();
    for (size_t idx = 0; idx < countBefore; idx++) {
        D& d = d_[idx];
        if (d.r <= 0) continue;
        d.age += dt;
        d.grow = std::min(1.0f, d.grow + dt * 5.0f);
        if (d.feedR > d.r) {   // wiped-edge water keeps gathering for a while
            d.r = std::min(d.feedR, d.r + 1.8f * scale_ * dt);
            if (d.bead && d.r >= kPromote * scale_) d.bead = false;
        }
        float px = d.x, py = d.y;
        float rc = std::max(0.5f * scale_, rcBase * d.rcf * (1 - 0.15f * Wet(d.x, d.y)));
        // wind gusts help unpin drops hanging near the threshold
        float effR = d.r * (1.0f + std::fabs(p.wind) * 0.22f);
        if (!d.sliding) {
            if (!d.bead && !d.keep && effR >= rc) { d.sliding = true; d.vy = 0; d.rcf = 0.8f + rng_.F() * 0.3f; }
            d.stretch = Approach(d.stretch, 1.0f, 0.6f, dt);
        }
        if (d.sliding) {
            // gravity beyond the pinning force drives the drop; friction (static > dynamic) holds it back
            float drive = (effR / rc - 0.85f) * 520.0f * scale_ * p.slideSpeed * g;
            float fr = Friction(d.x, d.y + d.r) * (d.vy > 4 * scale_ ? 0.7f : 1.0f) * 140.0f * scale_;
            d.stall = (d.vy < 3 * scale_) ? d.stall + dt : 0;
            float accel = drive - fr + d.stall * 260.0f * scale_;   // stall pressure lets it lurch on
            d.vy = std::max(0.0f, d.vy + accel * dt * 4.0f);
            d.vy = std::min(d.vy, 900.0f * scale_ * p.slideSpeed);
            // lateral wander: true frame-rate-independent OU noise (sqrt(dt)), wind, and steering into slick (wet) paths
            d.ou += -d.ou * 1.25f * dt + rng_.Range(-1.0f, 1.0f) * 1.8f * sqrtDt;
            // A drop only moves sideways while it runs down: the wander, the wind and the pull of slick paths tilt
            // its path, they do not push it across the pane (a stalled drop stands still)
            float fl = Friction(d.x - d.r, d.y + d.r), frr = Friction(d.x + d.r, d.y + d.r);
            float slope = std::clamp(d.ou * 0.3f + (fl - frr) * 0.35f + p.wind * 0.55f, -0.9f, 0.9f);
            d.vx = Approach(d.vx, d.vy * slope, 6.0f, dt);
            if (d.vy < 1 * scale_ && effR < rc * 0.85f) { d.patience -= dt; if (d.patience < 0) { d.sliding = false; d.patience = rng_.Range(1, 4); } }
            d.x += d.vx * dt; d.y += d.vy * dt;
            float speed = std::hypot(d.vx, d.vy);
            if (speed > 1 * scale_) { d.dirX = d.vx / speed; d.dirY = d.vy / speed; }
            float targetStretch = 1 + std::min(speed / (220.0f * scale_), 1.3f);
            d.stretch = Approach(d.stretch, targetStretch, targetStretch > d.stretch ? 6.0f : 0.5f, dt);
            float moved = std::hypot(d.x - px, d.y - py);
            // only some runners clear a visible path (big ones always): most just slide, wetting the glass
            bool trails = d.r > 12.0f * scale_ || std::fmod(d.seed * 7.31f, 1.0f) < 0.25f;
            if (moved > 0.01f) {
                if (trails) stamps.push_back({px, py, d.x, d.y, d.r * 0.90f, 1.0f, 0.0f, d.seed});
                MarkWet(px, py, d.x, d.y, d.r);
            }
            // pearling: shed small beads near the centreline behind the tail (threshold stored per drop -> FPS-independent)
            d.beadAcc += moved;
            float beadR = d.r * 0.22f;
            float spacing = beadR * 2.0f * d.nextBead / std::max(p.beads, 0.05f);
            if (trails && d.beadAcc > spacing && speed > 20 * scale_ && d_.size() < kMaxDrops && p.beads > 0.01f) {
                d.beadAcc = 0;
                d.nextBead = rng_.Range(3.2f, 8.2f);
                beadR = d.r * rng_.Range(0.16f, 0.28f);
                float vb = beadR * beadR * beadR;
                d.r = std::cbrt(std::max(d.r * d.r * d.r - vb, 0.1f));
                D b{};
                // behind the tail along the drop's own path (wind-blown runners slant), with a little jitter across it
                float dl = std::max(std::hypot(d.dirX, d.dirY), 1e-3f), ux = d.dirX / dl, uy = d.dirY / dl;
                float back = d.r * d.stretch * 1.25f, side = rng_.Range(-0.28f, 0.28f) * d.r;
                b.x = d.x - ux * back - uy * side; b.y = d.y - uy * back + ux * side;
                b.r = beadR; b.bead = true; b.seed = rng_.F(); b.grow = 1; b.stretch = 1; b.dirY = 1; b.rcf = 3; b.nextBead = 5.0f;
                d_.push_back(b);
            }
        }
        // Cursor attracts drops: gentle surface-tension pull toward the pointer so nearby beads gather & merge
        if (p.cursorAttract && p.cursorX > -1e4f) {
            float dx = p.cursorX - d.x, dy = p.cursorY - d.y;
            float dist = std::hypot(dx, dy);
            float reach = 95.0f * scale_;
            if (dist < reach && dist > d.r * 0.6f) {
                float pull = (1.0f - dist / reach);
                pull = pull * pull;
                float step = (52.0f + 75.0f * pull) * scale_ * dt * (d.bead ? 1.25f : 0.85f);
                d.x += (dx / dist) * step;
                d.y += (dy / dist) * step;
                d.dirX = Lerp(d.dirX, dx / dist, Clamp01(dt * 8.0f));
                d.dirY = Lerp(d.dirY, dy / dist, Clamp01(dt * 8.0f));
                d.stretch = std::max(d.stretch, 1.0f + pull * 0.45f);
                MarkWet(px, py, d.x, d.y, d.r * 0.7f);
            }
        }
        // once the rain stops (or the water is turned off) the pane dries within ~6-8 s: the drops shrink
        // proportionally (big ones as fast as small ones), beads quicker. Kept drops stay while water is set.
        if (p.amount < 0.01f || (dry && !d.keep)) d.r -= dt * (0.3f * scale_ + d.r * (d.bead ? 0.9f : 0.45f));
    }

    // ---- coalescence via a spatial hash (reused member buffers: zero per-frame allocations)
    float cell = 26.0f * scale_;
    int gw = (int)(w_ / cell) + 3, gh = (int)(h_ / cell) + 4;
    head_.assign((size_t)gw * gh, -1);
    next_.assign(d_.size(), -1);
    for (int i = 0; i < (int)d_.size(); i++) {
        D& a = d_[i];
        if (a.r <= 0.05f || a.y < -40 || a.y > h_ + 40) continue;
        int cx = std::clamp((int)(a.x / cell) + 1, 0, gw - 1), cy = std::clamp((int)(a.y / cell) + 1, 0, gh - 1);
        int reach = std::max(1, (int)std::ceil((a.r * 2.4f * a.stretch) / cell));
        for (int dy = -reach; dy <= reach; dy++)
            for (int dx = -reach; dx <= reach; dx++) {
                int x = cx + dx, y = cy + dy;
                if (x < 0 || y < 0 || x >= gw || y >= gh) continue;
                for (int j = head_[(size_t)y * gw + x]; j >= 0; j = next_[j]) {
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
            next_[i] = head_[c];
            head_[c] = i;
        }
    }
    float margin = 60.0f * scale_;
    d_.erase(std::remove_if(d_.begin(), d_.end(), [&](const D& d) {
        return d.r <= 0.05f || d.y > h_ + d.r * 4 + 20 || d.x < -margin || d.x > w_ + margin;
    }), d_.end());

    drops.reserve(d_.size());
    for (auto& d : d_) drops.push_back({d.x, d.y, d.r, d.sliding ? d.stretch : std::max(d.stretch, 1.0f), d.dirX, d.dirY, d.seed, d.grow});
}

// The blade runs from (x + tilt) at the top to (x - tilt) at the bottom. Drops it passes over are not lost: they are
// pushed to the blade's edge, where they merge into a few heavy beads that start to run down.
void GlassSim::Sweep(float xFrom, float xTo, float tilt) {
    float gathered = 0;
    for (size_t i = 0; i < d_.size();) {
        float bx = d_[i].x + tilt * (2 * d_[i].y / std::max(1, h_) - 1);   // the drop's x along an upright blade
        if (bx >= xFrom && bx < xTo) { gathered += d_[i].r * d_[i].r; d_[i] = d_.back(); d_.pop_back(); }
        else i++;
    }
    if (gathered <= 0) return;
    GlassParams none;
    int n = std::min(4, 1 + (int)(gathered / (60.0f * scale_ * scale_)));
    for (int k = 0; k < n && d_.size() < kMaxDrops; k++) {
        float y = rng_.Range(0.1f, 0.95f) * h_;
        float x = xTo - tilt * (2 * y / std::max(1, h_) - 1) + 4 * scale_;
        size_t before = d_.size();
        Impact(x, y, std::min(9.0f * scale_, std::sqrt(gathered / n)), none);
        if (d_.size() > before) { d_[before].bead = true; d_[before].feedR = 6 * scale_; }
    }
}
