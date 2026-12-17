#include "common.hlsli"
#include "lyricfx.hlsli"
#include "ice.hlsli"

// ---------------------------------------------------------------- water field (metaballs)
// Every drop and bead is splatted additively as an irregular teardrop kernel k = (1 - q^2)^3.
// R = F (sum of kernels), GB = dF/dx, dF/dy per pixel (central differences of the closed form),
// A = sum of k * local half-width * height scale, so A / F is a smooth "local drop radius".

struct DropInst { float x, y, r, stretch, dirX, dirY, seed, grow; };
StructuredBuffer<DropInst> gDrops : register(t0);

float H1(float n) { return frac(sin(n) * 43758.5453); }

struct FieldV {
    float4 pos : SV_Position;
    float2 local : TEXCOORD0;
    nointerpolation float4 shape : TEXCOORD1;   // aF, aB, bH, taper
    nointerpolation float4 lobeA : TEXCOORD2;
    nointerpolation float4 lobeB : TEXCOORD3;   // 4-lobe cos/sin, amp, eps
    nointerpolation float2 dir : TEXCOORD4;
};

FieldV VS_Field(uint vid : SV_VertexID, uint iid : SV_InstanceID) {
    FieldV o = (FieldV)0;
    DropInst d = gDrops[iid];
    float grow = saturate(d.grow);
    float r = max(d.r, 0) * lerp(1.3, 1.0, smoothstep(0, 1, grow));   // impacts land spread out, then pull back
    if (r < 0.06) { o.pos = float4(2, 2, 2, 1); return o; }
    float st = max(d.stretch, 1);
    float2 dir = float2(d.dirX, d.dirY);
    dir = length(dir) > 1e-4 ? normalize(dir) : float2(0, 1);
    float2 perp = float2(-dir.y, dir.x);
    float seed = d.seed;

    // teardrop: round fat head in front, long tapering tail; big static drops sag downward
    float a = r * st, b = r * rsqrt(st);
    float sag = 0.22 * smoothstep(4.0 * gDpi, 26.0 * gDpi, r);
    float slide = saturate((st - 1) * 2.5);
    float taper = min(saturate(0.55 * (st - 1) / st + 0.5 * sag), 0.5);
    float bH = b * (1 + 0.5 * taper);
    float aF = lerp(a * (1 + 0.5 * sag), min(1.03 * bH, a), slide);
    float aB = max(2 * a - aF, 0.6 * aF);

    // irregular, pinned contact line: low-order harmonics + damped capillary wobble on merge + cymatic bass ripple
    float4 h = float4(H1(seed * 91.7 + 1.3), H1(seed * 53.1 + 7.9), H1(seed * 17.3 + 3.1), H1(seed * 71.9 + 5.7));
    float sizeT = smoothstep(2.0 * gDpi, 30.0 * gDpi, r);
    float amp = gIrregular * lerp(0.03, 0.085, sizeT) * (0.8 + 0.4 * h.w) * (1 - 0.45 * slide);
    float capWobble = (1 - grow) * sin(grow * 22.0 + h.x * 6.283) * 0.8;
    float cymatic = gMusicSill * sizeT * 0.06 * sin(gTime * 32.0 + h.y * 6.283);
    amp = min(amp * (1 + 2.5 * (1 - grow)) + abs(capWobble) * 0.05 + abs(cymatic), 0.26);
    float3 w = float3(0.4 + 0.3 * h.x, 0.3 + 0.25 * h.y, 0.12 + 0.18 * h.z);
    w /= (w.x + w.y + w.z);
    float3 ph = 6.2831853 * float3(h.y + h.z, h.x * 1.7 + h.w, h.z * 2.3 + h.x) + gMusicSill * sizeT * 0.45 * float3(1, -1.3, 1.7);
    o.lobeA = float4(w.x * cos(ph.x), w.x * sin(ph.x), w.y * cos(ph.y), w.y * sin(ph.y));
    float eps = max(0.015 * min(aF, bH * (1 - taper)), 1e-3);
    o.lobeB = float4(w.z * cos(ph.z), w.z * sin(ph.z), amp, eps);
    o.shape = float4(aF, aB, bH, taper);
    o.dir = dir;

    float S = max(gSupport, 1.05);
    float g1 = S * (1 + amp);
    float margin = 2;
    float2 corner = float2(vid & 1, vid >> 1) * 2 - 1;
    float lu = lerp(-(aB * g1 + margin), aF * g1 + margin, corner.x * 0.5 + 0.5);
    float lw = corner.y * (bH * g1 + margin);
    o.local = float2(lu, lw);
    float2 p = float2(d.x, d.y) + dir * lu + perp * lw;
    o.pos = float4(p / gScreen * float2(2, -2) + float2(-1, 1), 0, 1);
    return o;
}

float Lobes(FieldV i, float2 P, float rho) {
    float2 z = rho > 1 ? P / rho : P;
    float g = 1 - min(rho * rho, 1);
    float x = z.x, y = z.y;
    float c2 = x * x - y * y, s2 = 2 * x * y;
    float c3 = x * c2 - y * s2, s3 = x * s2 + y * c2;
    float c4 = c2 * c2 - s2 * s2, s4 = 2 * s2 * c2;
    float w2 = 1 + g, w3 = 1 + 1.5 * g, w4 = 1 + 2 * g;
    return dot(i.lobeA, float4(s2 * w2, c2 * w2, s3 * w3, c3 * w3)) + dot(i.lobeB.xy, float2(s4, c4) * w4);
}

float Kernel(FieldV i, float2 l, float S, out float bw, out float hs) {
    float aF = i.shape.x, aB = i.shape.y, bH = i.shape.z, taper = i.shape.w;
    float bl = smoothstep(-0.45, 0.45, l.x / max(0.5 * (aF + aB), 1e-4));
    float au = rsqrt(lerp(1 / (aB * aB), 1 / (aF * aF), bl));
    float tx = saturate(-l.x / aB);
    bw = bH * (1 - taper * tx * tx * (3 - 2 * tx));
    hs = 1 - min(3 * taper, 0.6) * smoothstep(0.1, 0.9, tx);   // receding tail is a thin film
    float2 P = float2(l.x / au, l.y / bw);
    float rho = length(P);
    float pert = 1 + i.lobeB.z * Lobes(i, P, rho);
    float q = rho / (S * pert);
    float t = max(1 - q * q, 0);
    return t * t * t;
}

float4 PS_Field(FieldV i) : SV_Target {
    float S = max(gSupport, 1.05);
    float e = i.lobeB.w;
    float bw, hs, dw, dh;
    float k0 = Kernel(i, i.local, S, bw, hs);
    // fast corner reject: skip the 4 finite-difference kernels outside the bounding support
    float maxR = max(max(i.shape.x, i.shape.y), i.shape.z) * S * (1 + i.lobeB.z) + e * 2.0;
    if (k0 <= 0 && dot(i.local, i.local) > maxR * maxR) discard;
    float kxp = Kernel(i, i.local + float2(e, 0), S, dw, dh);
    float kxm = Kernel(i, i.local - float2(e, 0), S, dw, dh);
    float kyp = Kernel(i, i.local + float2(0, e), S, dw, dh);
    float kym = Kernel(i, i.local - float2(0, e), S, dw, dh);
    if (k0 + kxp + kxm + kyp + kym <= 0) discard;
    float inv2e = 0.5 / e;
    float du = (kxp - kxm) * inv2e, dv = (kyp - kym) * inv2e;
    float2 perp = float2(-i.dir.y, i.dir.x);
    float2 g = clamp(i.dir * du + perp * dv, -2000, 2000);
    return float4(k0, g, k0 * bw * hs);
}

// ---------------------------------------------------------------- fog state
// R = outer mist cleared (1 = clear), G = wet film, B = pushed-aside ridge, A = inner condensation cleared.
// Both clear channels fog back over with a creeping, noisy front.
Texture2D<float4> gFogPrev : register(t0);
SamplerState gLin : register(s0);

struct FsV { float4 pos : SV_Position; float2 uv : TEXCOORD0; };
float VNoise(float2 p) { return ValueNoise2D(p); }

float4 PS_FogUpdate(FsV i) : SV_Target {
    float2 tex;
    gFogPrev.GetDimensions(tex.x, tex.y);
    float2 t = 1 / tex;
    float4 s = gFogPrev.SampleLevel(gLin, i.uv, 0);
    float4 sl = gFogPrev.SampleLevel(gLin, i.uv - float2(t.x, 0), 0);
    float4 sr = gFogPrev.SampleLevel(gLin, i.uv + float2(t.x, 0), 0);
    float4 sd = gFogPrev.SampleLevel(gLin, i.uv - float2(0, t.y), 0);
    float4 su = gFogPrev.SampleLevel(gLin, i.uv + float2(0, t.y), 0);
    float dt = min(gDt, 0.1);
    float spd = gRefog;
    float2 p = i.uv * gScreen / gScreen.y;
    float nSlow = VNoise(p * 2.2 + float2(0, gTime * 0.004)) * 0.6 + VNoise(p * 4.7 + 9) * 0.4;
    float nFront = VNoise(p * 55 + 3.1) * 0.65 + VNoise(p * 150 + 9.7) * 0.35;

    float r = s.r;
    float rate = spd * 0.05 * (0.4 + 1.2 * nSlow) * (1 + 2.5 * gRain);   // hard rain re-mists the pane fast: old trails fade instead of piling into stripes
    float drop = max(r - min(min(sl.r, sr.r), min(sd.r, su.r)), 0);
    float v = spd * 0.0013 * (0.12 + 1.8 * nFront * nFront);
    float erode = min(v * drop / t.y * dt, drop);
    r = r - rate * dt - erode;

    float a = s.a;
    float dropA = max(a - min(min(sl.a, sr.a), min(sd.a, su.a)), 0);
    float erodeA = min(0.5 * v * dropA / t.y * dt, dropA);
    a = a - 0.4 * rate * dt - erodeA;
    // frost: the glowing words warm the pane and melt it slowly; what they melted freezes over again later
    if (gMelt > 0.001) {
        float warm = gFxMask.SampleLevel(gFxLin, i.uv, 1.0).a * 0.8 + gFxMask.SampleLevel(gFxLin, i.uv, 3.0).a * 0.6;
        a += gMelt * warm * dt * (0.7 + 0.6 * nFront);
        a -= 0.25 * gMelt * dt * (1 - warm) * nSlow;       // ice regrows from the cold glass around them
    }

    float g = s.g - (spd * 0.3 + 0.015) * (0.5 + nSlow) * dt;
    float b = s.b - ((spd * 0.08 + 0.004) * (0.5 + nSlow) + 3.5 * s.r * s.r) * dt;
    // stochastic rounding (+/- 0.5 ULP for fp16 in [0.5, 1.0], where ULP = 1/1024) keeps tiny per-frame decrements alive at 240+ Hz
    uint seed = Hash((uint)i.pos.x * 1973u ^ (uint)i.pos.y * 9277u ^ gFrame * 26699u);
    float4 o = saturate(float4(r, g, b, a));
    float4 jitter = (float4(Rand(seed), Rand(seed), Rand(seed), Rand(seed)) - 0.5) / 1024.0;
    return saturate(o + jitter * step(0.0001, o));
}

// ---------------------------------------------------------------- ice: frost that grows in, breath fog
// Frost itself is drawn procedurally in composite.hlsl (fern crystals and haze); this texture only holds where
// the cursor, its warmth and the glowing words melted it (R = melted amount, refreezing slowly).
// Breath fog is a soft patch that blooms at the cursor while it is held and fades.
Texture2D<float4> gIcePrev : register(t0);

float4 PS_IceUpdate(FsV i) : SV_Target {
    float2 tex;
    gIcePrev.GetDimensions(tex.x, tex.y);
    float2 t = 1 / tex;
    float2 uv = i.uv;
    float4 s = gIcePrev.SampleLevel(gLin, uv, 0);
    float ice = s.r, breath = s.g, id = s.b;
    float2 px = uv * gScreen;
    float aspect = gScreen.x / gScreen.y;
    float2 pp = px / gScreen.y;
    uint seed = Hash((uint)i.pos.x * 1973u ^ (uint)i.pos.y * 9277u ^ gIceStep * 26699u);
    float dt = min(gIceDt, 0.1);

    // ---- breath: spreads a little, fades raggedly, blooms at the held cursor
    if (breath > 0.0005 || gIceBreathOn > 0.5) {
        float bn = 0.25 * (gIcePrev.SampleLevel(gLin, uv + float2(t.x, 0), 0).g + gIcePrev.SampleLevel(gLin, uv - float2(t.x, 0), 0).g +
                           gIcePrev.SampleLevel(gLin, uv + float2(0, t.y), 0).g + gIcePrev.SampleLevel(gLin, uv - float2(0, t.y), 0).g);
        breath = lerp(breath, bn, saturate(dt * 2.5));
        float nz = VNoise(px * 0.05 + float2(gTime * 0.05, 3.7)) * 0.6 + VNoise(px * 0.13 + 8.1) * 0.4;
        breath -= dt * (0.12 + 0.2 * nz) * (1 + 2.0 * (1 - smoothstep(0.0, 0.3, breath)));
        if (gIceBreathOn > 0.5) {
            float d = length(px - gIceSeg.zw) / (gIceRadius * 2.8);
            breath += dt * 2.4 * exp(-d * d * 1.6) * (1 - breath) * (0.7 + 0.6 * nz);
            breath = min(breath, 0.95);
        }
    }
    // ---- the cursor wipes the breath and its warmth melts the ice
    if (gIceWipe > 0.5) {
        float2 a = gIceSeg.xy, ba = gIceSeg.zw - gIceSeg.xy;
        float L2 = dot(ba, ba);
        float u = L2 > 1e-6 ? saturate(dot(px - a, ba) / L2) : 0;
        float d = length(px - a - ba * u);
        float r = gIceRadius;
        float wipe = 1 - smoothstep(0.65 * r, 1.05 * r, d);
        float warm = 1 - smoothstep(0.9 * r, 1.7 * r, d);
        breath *= 1 - wipe;
        ice = min(max(ice, wipe) + 0.5 * warm * 0.5, 1);
    }
    // Fogged Glass: the sung words breathe onto the pane. Their halo condenses into the breath fog and lingers, fading
    // slowly after the line has gone, so the words leave a ghost on the glass.
    if (gFoggedLyrics > 0.5) {
        float halo = gFxMask.SampleLevel(gFxLin, uv, 2.0).a * 0.7 + gFxMask.SampleLevel(gFxLin, uv, 3.5).a * 0.5;
        breath = min(max(breath, 0) + dt * 0.9 * halo * (0.75 - breath), 0.75);
    }
    // the glowing words warm the pane
    if (gMelt > 0.001) {
        float warm = gFxMask.SampleLevel(gFxLin, uv, 1.0).a * 0.8 + gFxMask.SampleLevel(gFxLin, uv, 3.0).a * 0.6;
        ice = min(ice + gMelt * warm * dt * 1.2, 1);
    }

    // ---- the melted holes refreeze slowly
    if (gIceTick > 0 && gIceFrost > 0.03) ice = max(ice - gIceTick * 0.02 * (0.5 + Rand(seed)), 0);
    if (ice < 0.002) { ice = 0; id = 0; }
    float4 o = float4(saturate(ice), saturate(breath), saturate(id), 0);
    float4 jitter = (float4(Rand(seed), Rand(seed), Rand(seed), 0) - 0.5) / 1024.0;
    return saturate(o + jitter * step(0.0001, o));
}

// capsule stamps: kind 0 = a runner's trail (outer face), kind 1 = the cursor wiping the inner condensation
struct StampInst { float x0, y0, x1, y1, r, strength, kind, seed; };
StructuredBuffer<StampInst> gStamps : register(t0);

struct StV {
    float4 pos : SV_Position;
    float2 p : TEXCOORD0;
    nointerpolation float4 seg : TEXCOORD1;
    nointerpolation float4 par : TEXCOORD2;
};

StV VS_Stamp(uint vid : SV_VertexID, uint iid : SV_InstanceID) {
    StV o = (StV)0;
    StampInst s = gStamps[iid];
    float2 a = float2(s.x0, s.y0), b = float2(s.x1, s.y1);
    float2 d = b - a;
    float L = length(d);
    float2 ax = L > 1e-4 ? d / L : float2(1, 0);
    float2 pe = float2(-ax.y, ax.x);
    if (!(s.r > 0)) { o.pos = float4(2, 2, 2, 1); return o; }
    float ext = s.r * 1.75 + 4;
    float2 c = 0.5 * (a + b);
    float2 corner = float2(vid & 1, vid >> 1) * 2 - 1;
    float2 p = c + ax * (corner.x * (0.5 * L + ext)) + pe * (corner.y * ext);
    o.p = p;
    o.seg = float4(a, b);
    o.par = float4(s.r, s.strength, s.kind, s.seed);
    o.pos = float4(p / gScreen * float2(2, -2) + float2(-1, 1), 0, 1);
    return o;
}

float4 PS_Stamp(StV i) : SV_Target {
    float2 a = i.seg.xy, ba = i.seg.zw - i.seg.xy;
    float L2 = dot(ba, ba);
    float t = L2 > 1e-6 ? saturate(dot(i.p - a, ba) / L2) : 0;
    float d = length(i.p - a - ba * t);
    float2 ax = L2 > 1e-6 ? ba * rsqrt(L2) : float2(1, 0);
    float2 pe = float2(-ax.y, ax.x);
    float r = max(i.par.x, 1e-3);
    float strength = saturate(i.par.y);
    float px = 2;   // fog state is half resolution
    float4 o;
    if (i.par.z < 0.5) {
        // organic meandering wake with softer, pinched edges so cleared mist trails never read as straight vertical bars
        float n = VNoise(i.p / max(r, 2.0) * 0.55 + 61.7 + i.par.w * 19.0) * 0.65 + VNoise(i.p / max(r, 2.0) * 1.7 + 5.3) * 0.35;
        float rw = r * (0.46 + 0.22 * n);   // the contact line pinches: a runner's clear path is narrower than the drop
        float soft = max(px * 1.0, r * 0.12);
        float prof = 1 - smoothstep(rw - soft, rw + soft, d);
        float ridge = smoothstep(rw - soft, rw + 1.2 * soft, d) * (1 - smoothstep(rw + 0.14 * r, rw + 0.55 * r + 2 * px, d));
        o = float4(strength * prof, strength * prof, strength * 0.85 * ridge, 0);
    } else {
        float n = VNoise(i.p / r * 0.9 + 17.3);
        float rw = r * (0.96 + 0.08 * n);
        float soft = max(0.1 * r, 1.5 * px);
        float prof = 1 - smoothstep(rw - soft, rw + 0.5 * soft, d);
        float across = dot(i.p - a, pe) / r;
        float stri = VNoise(float2(across * 4, 0.5)) * 0.6 + VNoise(float2(across * 9 + 3.7, 4.5)) * 0.4;
        float film = smoothstep(0.3, 0.8, stri * (0.6 + 0.8 * VNoise(i.p / r * 0.7 + 41)));
        o = float4(0, 0, 0, strength * prof * (0.8 + 0.2 * (1 - film)));
    }
    if (max(max(o.r, o.g), max(o.b, o.a)) <= 0) discard;
    return o;
}
