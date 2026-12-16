// Snowmen, ray marched. Each snowman (or loose snowball) is one quad; every pixel of it sends a ray into a small
// signed-distance scene: packed snowballs with the streaks of having been rolled, coal eyes, mouth and buttons, a
// carrot, twig arms, a knitted scarf and a hat. Lit by the weather's light from the upper left with soft shadows
// marched through the scene (the hat shades the face, the carrot casts a shadow), ambient occlusion where the balls
// meet, light scattered inside the snow, sparkles, the colours of the desktop around it, lightning and the lyrics.
// Pixels the ray misses take the shadow the snowman casts on the desktop behind it.
#include "common.hlsli"
#include "lyricfx.hlsli"

struct Snowman {               // mirrors GpuSnowman in src/snowman.h
    float4 ball[4];            // centre x, y (px), radius, roll angle
    float4 box;                // quad, px
    float4 info;               // ball count, outfit, seed, snow on the accessories
    float4 look;               // head yaw, pitch, arm wave, head tilt
    float4 fx;                 // melt, ledge y, hop, squash
    float4 scarf;              // scarf colour
    float4 hat;                // hat colour
    float4 anim;               // seconds alive, wind, wetness, cursor x
};
StructuredBuffer<Snowman> gMen : register(t0);
Texture2D<float4> gDesk : register(t1);       // the desktop behind (linear, mipped)
SamplerState gLin : register(s0);

struct VOut {
    float4 pos : SV_Position;
    nointerpolation uint id : TEXCOORD0;
};

VOut VS_Snowman(uint vid : SV_VertexID, uint iid : SV_InstanceID) {
    VOut o;
    Snowman m = gMen[iid];
    float2 c = float2(vid & 1, vid >> 1);
    float2 px = lerp(m.box.xy, m.box.zw, c);
    o.pos = float4(px / gScreen * float2(2, -2) + float2(-1, 1), 0, 1);
    o.id = iid;
    return o;
}

// ---------------------------------------------------------------- the rig (set once per pixel)

static float3 C[4];            // ball centres: x right, y up, z towards you (px)
static float R[4], ANG[4];
static int N;
static bool ALIVE;
static int OUTFIT;
static float SEED, MELT, SQUASH, T_ALIVE, WIND;
static float3 H, FWD, RIGHT, UP;   // head centre and the way the face looks
static float HR, TR;
static float3 T;                   // torso centre (the ball under the head)
static float3 HATP, HATR, HATU, HATF;   // hat base and its frame
static float3 NOSE_A, NOSE_B;
static float3 EYE[2];
static float3 MOUTH[5];
static float3 BTN[3];
static float3 ARM_S[2], ARM_E[2], TW1_E[2], TW2_S[2], TW2_E[2];
static float3 NECK;
static float3 TAIL_A, TAIL_B;
static float POP_EYE, POP_NOSE, POP_MOUTH, POP_BTN, POP_ARM, POP_SCARF, POP_HAT;
static float MAXR;

float Pop(float delay) {           // a spring that overshoots a little: things pop on, they do not fade in
    float t = T_ALIVE - delay;
    if (t <= 0) return 0;
    return 1 - exp(-t * 7.0) * cos(t * 17.0);
}

float3 Rot(float3 v, float3 axis, float a) {     // Rodrigues
    float c = cos(a), s = sin(a);
    return v * c + cross(axis, v) * s + axis * dot(axis, v) * (1 - c);
}

void SetupRig(Snowman m) {
    N = (int)m.info.x;
    OUTFIT = (int)m.info.y;
    SEED = m.info.z;
    MELT = m.fx.x; SQUASH = m.fx.w;
    T_ALIVE = m.anim.x;
    WIND = m.anim.y;
    ALIVE = N >= 2 && T_ALIVE >= 0;
    MAXR = 0;
    [unroll] for (int i = 0; i < 4; i++) {
        C[i] = float3(m.ball[i].x, -m.ball[i].y, 0);
        R[i] = i < N ? m.ball[i].z : 0;
        ANG[i] = m.ball[i].w;
        MAXR = max(MAXR, R[i]);
    }
    if (!ALIVE) return;
    int hi = N - 1;
    H = C[min(hi, 3)]; HR = R[min(hi, 3)];
    T = C[max(hi - 1, 0)]; TR = R[max(hi - 1, 0)];
    POP_EYE = Pop(0.10); POP_NOSE = Pop(0.35); POP_MOUTH = Pop(0.55); POP_BTN = Pop(0.75);
    POP_ARM = Pop(0.95); POP_SCARF = Pop(1.15); POP_HAT = saturate(Pop(1.45));

    float yaw = m.look.x, pitch = m.look.y, wave = m.look.z, tilt = m.look.w;
    float3 up0 = float3(-sin(tilt), cos(tilt), 0);
    FWD = normalize(float3(sin(yaw) * cos(pitch), sin(pitch), cos(yaw) * cos(pitch)) + float3(0, 0, 0.0001));
    RIGHT = normalize(cross(up0, FWD));
    UP = cross(FWD, RIGHT);

    // face: coal eyes, a smile of five pebbles, the carrot
    float3 eyeDir[2] = {normalize(FWD * 0.90 - RIGHT * 0.36 + UP * 0.30), normalize(FWD * 0.90 + RIGHT * 0.36 + UP * 0.30)};
    EYE[0] = H + eyeDir[0] * HR * 0.97; EYE[1] = H + eyeDir[1] * HR * 0.97;
    [unroll] for (int k = 0; k < 5; k++) {
        float a = (k - 2) / 2.0;
        float3 d = normalize(FWD * 0.88 + RIGHT * a * 0.36 + UP * (-0.36 + 0.11 * a * a));
        MOUTH[k] = H + d * HR * 0.97;
    }
    float3 noseDir = normalize(FWD + UP * -0.08 + RIGHT * 0.05);
    NOSE_A = H + noseDir * HR * 0.80 + UP * HR * 0.02;
    NOSE_B = NOSE_A + noseDir * HR * 0.95 * POP_NOSE;

    // coal buttons down the front of the torso (it faces you, the head turns)
    [unroll] for (int b = 0; b < 3; b++) {
        float k = 0.42 - b * 0.33;
        BTN[b] = T + normalize(float3(0.02 * (b - 1), k, 1)) * TR * 0.97;
    }

    // twig arms out of the torso; the right one waves after a click, both sway with the music
    float sway = tilt * 1.8;
    [unroll] for (int s = 0; s < 2; s++) {
        float sg = s == 0 ? -1 : 1;
        float3 sh = T + float3(sg * TR * 0.78, TR * 0.32, TR * 0.08);
        float3 dir = normalize(float3(sg * 0.92, 0.42 + sway * sg * 0.6, 0.18));
        if (s == 1 && wave > 0.001) {
            float3 w = normalize(float3(0.55, 1.25, 0.25));
            w = Rot(w, float3(0, 0, 1), sin(gTime * 13.0) * 0.45);
            dir = normalize(lerp(dir, w, wave));
        }
        float len = TR * 1.25 * saturate(POP_ARM);
        ARM_S[s] = sh; ARM_E[s] = sh + dir * len;
        float3 f1 = normalize(dir + float3(0, 0.75, 0.15));
        TW1_E[s] = sh + dir * len * 0.62 + f1 * len * 0.32;
        float3 f2 = normalize(dir + float3(0, -0.55, 0.2));
        TW2_S[s] = sh + dir * len * 0.82;
        TW2_E[s] = TW2_S[s] + f2 * len * 0.24;
    }

    // scarf at the neck, its tail hangs in front and moves in the wind
    NECK = H - UP * HR * 0.84;
    TAIL_A = NECK + FWD * HR * 0.62 + RIGHT * HR * 0.38 - UP * HR * 0.05;
    // a heavy knitted scarf: it leans with the wind and stirs a little, it does not flutter like a flag
    float w = clamp(WIND, -1.0, 1.0);
    float flap = (sin(gTime * (1.3 + abs(w) * 0.9) + SEED) * 0.7 + sin(gTime * 2.1 + SEED * 1.7) * 0.3) * (0.03 + abs(w) * 0.07);
    TAIL_B = TAIL_A + float3((w * 0.28 + flap) * HR, -HR * 1.05, HR * 0.18);

    // the hat sits a little rakishly; it drops in from above when the snowman comes alive
    HATU = normalize(UP + RIGHT * 0.10);
    HATF = normalize(FWD - HATU * dot(FWD, HATU));
    HATR = cross(HATU, HATF);
    HATP = H + HATU * HR * 0.80 + float3(0, (1 - POP_HAT) * HR * 4.0, 0);
}

// ---------------------------------------------------------------- distance functions

// float-only hash (no integer multiplies: this runs a few hundred times per pixel)
float H3(float3 p) {
    p = frac(p * 0.1031);
    p += dot(p, p.zyx + 31.32);
    return frac((p.x + p.y) * p.z);
}
float VN3(float3 p) {
    float3 i = floor(p), f = frac(p);
    float3 u = f * f * (3 - 2 * f);
    float a = lerp(lerp(H3(i), H3(i + float3(1, 0, 0)), u.x), lerp(H3(i + float3(0, 1, 0)), H3(i + float3(1, 1, 0)), u.x), u.y);
    float b = lerp(lerp(H3(i + float3(0, 0, 1)), H3(i + float3(1, 0, 1)), u.x), lerp(H3(i + float3(0, 1, 1)), H3(i + float3(1, 1, 1)), u.x), u.y);
    return lerp(a, b, u.z);
}

float2 Rot2(float2 v, float a) { float c = cos(a), s = sin(a); return float2(c * v.x - s * v.y, s * v.x + c * v.y); }

// position on a ball in its own (rolled) frame
float3 BallLocal(float3 q, int i) { q.xy = Rot2(q.xy, ANG[i]); return q; }

// packed snow: lumps, and streaks that run around the axis it was rolled about
float SnowDisp(float3 q, int i) {
    float3 l = BallLocal(q, i) + SEED * 3.1 + i * 17.0;
    float amp = clamp(R[i] / 45.0, 0.45, 1.6);
    float lumps = VN3(l / 15.0) - 0.5;
    float streak = VN3(l * float3(1.0 / 38.0, 1.0 / 38.0, 1.0 / 4.5)) - 0.5;
    return (lumps * 1.9 + streak * 1.25) * amp;
}

float SmoothMin(float a, float b, float k) {
    float h = saturate(0.5 + 0.5 * (b - a) / k);
    return lerp(b, a, h) - k * h * (1 - h);
}

float SdCapsule(float3 p, float3 a, float3 b, float r) {
    float3 pa = p - a, ba = b - a;
    float h = saturate(dot(pa, ba) / max(dot(ba, ba), 1e-4));
    return length(pa - ba * h) - r;
}

// a cone with round ends (iq)
float SdRoundCone(float3 p, float3 a, float3 b, float r1, float r2) {
    float3 ba = b - a;
    float l2 = dot(ba, ba);
    if (l2 < 1e-3) return length(p - a) - r1;
    float rr = r1 - r2, a2 = l2 - rr * rr;
    if (a2 <= 1e-4) return min(length(p - a) - r1, length(p - b) - r2);
    float il2 = 1.0 / l2;
    float3 pa = p - a;
    float y = dot(pa, ba), z = y - l2;
    float3 xv = pa * l2 - ba * y;
    float x2 = dot(xv, xv), y2 = y * y * l2, z2 = z * z * l2;
    float k = sign(rr) * rr * rr * x2;
    if (sign(z) * a2 * z2 > k) return sqrt(x2 + z2) * il2 - r2;
    if (sign(y) * a2 * y2 < k) return sqrt(x2 + y2) * il2 - r1;
    return (sqrt(max(x2 * a2 * il2, 0.0)) + y * rr) * il2 - r1;
}

float SdCylY(float3 p, float r, float hh, float round) {   // along y, centred
    float2 d = abs(float2(length(p.xz), p.y)) - float2(r - round, hh - round);
    return min(max(d.x, d.y), 0) + length(max(d, 0)) - round;
}

float3 HatLocal(float3 p, float3 o) { float3 d = p - o; return float3(dot(d, HATR), dot(d, HATU), dot(d, HATF)); }

// materials: 0 snow, 1 coal, 2 carrot, 3 twig, 4 scarf, 5 felt, 6 band or knit, 7 pompom
void Take(inout float2 r, float d, float mat) { if (d < r.x) r = float2(d, mat); }

float2 Map(float3 p, bool detail) {
    float2 r = float2(1e9, 0);
    // the snowballs, melted and squashed a little, joined where they press into each other
    float ds = 1e9;
    [loop] for (int i = 0; i < N; i++) {
        float3 q = p - C[i];
        float sq = (i == 0 ? SQUASH : 0) * 0.16 + MELT * 0.10;
        q.y /= 1 - sq; q.xz /= 1 + sq * 0.5;
        float d = length(q) - R[i];
        float band = 6 + R[i] * 0.06;                          // lumps fade in near the surface: no seam
        if (detail && d < band) d -= SnowDisp(q, i) * saturate((band - d) / (band * 0.5));
        d *= 1 - sq * 0.5;
        ds = SmoothMin(ds, d, R[i] * 0.10);
    }
    r = float2(ds, 0);
    if (!ALIVE) return r;

    float dh = length(p - H);
    if (dh < HR * 3.2) {
        if (dh < HR * 2.1) {
            if (POP_EYE > 0.01 && dh < HR * 1.3) {
                Take(r, length(p - EYE[0]) - HR * 0.125 * POP_EYE, 1);
                Take(r, length(p - EYE[1]) - HR * 0.125 * POP_EYE, 1);
            }
            if (detail && POP_MOUTH > 0.01 && dh < HR * 1.2)
                [loop] for (int k = 0; k < 5; k++) Take(r, length(p - MOUTH[k]) - HR * 0.068 * saturate(POP_MOUTH * 1.2 - k * 0.05), 1);
            if (POP_NOSE > 0.01) {
                float dn = SdRoundCone(p, NOSE_A, NOSE_B, HR * 0.115, HR * 0.018);
                Take(r, dn, 2);
            }
        }
        // hats
        if (POP_HAT > 0.01 && (OUTFIT == 0 || OUTFIT == 4)) {
            float3 l = HatLocal(p, HATP);
            if (length(l - float3(0, HR * 0.55, 0)) < HR * 1.6) {
                float3 lb = l - float3(0, HR * 0.03 + l.x * l.x / max(HR * HR, 1.0) * HR * 0.06, 0);
                float brim = SdCylY(lb, HR * 0.98, HR * 0.035, HR * 0.03);
                float taper = 1 + 0.06 * saturate(l.y / HR);
                float crown = SdCylY((l - float3(0, HR * 0.56, 0)) * float3(1 / taper, 1, 1 / taper), HR * 0.60, HR * 0.52, HR * 0.05);
                float band = SdCylY(l - float3(0, HR * 0.17, 0), HR * 0.625, HR * 0.10, HR * 0.02);
                Take(r, min(brim, crown), 5);
                Take(r, band, 6);
            }
        } else if (POP_HAT > 0.01 && OUTFIT == 1) {
            float3 l = HatLocal(p, H + float3(0, (1 - POP_HAT) * HR * 4.0, 0));
            float cap = max(length(l) - HR * 1.07, -(l.y - HR * 0.28));
            float2 tq = float2(length(l.xz) - HR * 1.0, l.y - HR * 0.30);
            float rim = length(tq * float2(1, 0.8)) - HR * 0.11;
            Take(r, min(cap, rim), 6);
            float3 pp = l - float3(0, HR * 1.12, 0);
            float dp = length(pp) - HR * 0.24;
            if (detail && dp < HR * 0.1) dp -= (VN3(pp / 3.0 + SEED) - 0.5) * 2.0;   // fluffy
            Take(r, dp, 7);
        }
    }
    // scarf: a knitted ring at the neck and a tail in front
    if (POP_SCARF > 0.01 && OUTFIT <= 2 && length(p - NECK) < HR * 2.3) {
        float3 l = p - NECK;
        float3 ll = float3(dot(l, RIGHT), dot(l, UP), dot(l, FWD));
        float ringR = lerp(HR * 0.5, HR * 0.80, saturate(POP_SCARF));
        float2 tq = float2(length(ll.xz) - ringR, ll.y * 1.25);
        float ring = length(tq) - HR * 0.21 * saturate(POP_SCARF);
        if (detail && ring < 3) ring -= (VN3(float3(atan2(ll.z, ll.x) * HR * 0.25, ll.y * 0.6, 0) + SEED) - 0.5) * 0.9;
        float3 ab = TAIL_B - TAIL_A;
        float3 pa = p - TAIL_A;
        float h = saturate(dot(pa, ab) / dot(ab, ab));
        float3 off = pa - ab * h;
        float3 side = normalize(cross(ab, FWD) + 1e-4);
        float2 cs = float2(dot(off, side), dot(off, normalize(cross(side, ab))));
        float axial = dot(off, ab) / max(length(ab), 1e-3);        // beyond the ends
        float tail = length(float3(max(abs(cs.x) - HR * 0.13, 0), cs.y, axial)) - HR * 0.06;
        Take(r, min(ring, POP_SCARF > 0.6 ? tail : 1e9), 4);
    }
    // arms and buttons
    if (POP_ARM > 0.01 && length(p - T) < TR * 2.5) {
        [loop] for (int s = 0; s < 2; s++) {
            float da = SdRoundCone(p, ARM_S[s], ARM_E[s], TR * 0.055, TR * 0.026);
            da = min(da, SdRoundCone(p, ARM_S[s] + (ARM_E[s] - ARM_S[s]) * 0.62, TW1_E[s], TR * 0.030, TR * 0.013));
            da = min(da, SdRoundCone(p, TW2_S[s], TW2_E[s], TR * 0.025, TR * 0.011));
            Take(r, da, 3);
        }
    }
    if (POP_BTN > 0.01 && length(p - T) < TR * 1.25)
        [loop] for (int b = 0; b < 3; b++) Take(r, length(p - BTN[b]) - TR * 0.075 * saturate(POP_BTN * 1.3 - b * 0.15), 1);
    return r;
}

// ---------------------------------------------------------------- shading

static const float3 kSunDir = normalize(float3(-0.50, 0.74, 0.46));   // the upper left, as the drifts and flakes

float3 Shade(float3 p, float3 n, float mat, float2 px, Snowman m, float sh, float ao) {
    float3 V = float3(0, 0, 1);
    float3 L = kSunDir;
    float ndl = dot(n, L);
    float wet = saturate(m.anim.z * 1.2 + MELT * 0.6);

    // the weather's light: overcast dims it, the song tints it, lightning floods it
    float3 tint = lerp(1, gLookTint, 0.6);
    float3 sun = float3(1.0, 0.965, 0.90) * (1 - gDarkness * 0.45) * tint;
    float3 sky = float3(0.52, 0.64, 0.92) * (1 - gDarkness * 0.35) * tint;
    float3 bounce = float3(0.85, 0.88, 0.95);

    // the desktop around it, blurred, as light from the surroundings
    float2 envUv = (px + float2(n.x, -n.y) * MAXR * 1.6) / gScreen;
    float3 env = gCaptureValid > 0.5 ? gDesk.SampleLevel(gLin, envUv, 6).rgb / max(gPaperWhite, 0.1) : sky * 0.5;

    float3 alb; float rough = 0.6, specK = 0.04, wrap = 0.0, sss = 0;
    float sparkle = 0;
    if (mat < 0.5) {
        alb = float3(0.93, 0.95, 0.99) * lerp(1.0, 0.86, wet);
        wrap = 0.45; sss = 1; rough = lerp(0.85, 0.25, wet); specK = lerp(0.02, 0.08, wet);
        // crystals glint: a few cells of the (rolled) surface catch the sun
        int bi = 0; float bd = 1e9;
        [loop] for (int i = 0; i < N; i++) { float d = abs(length(p - C[i]) - R[i]); if (d < bd) { bd = d; bi = i; } }
        float3 l = BallLocal(p - C[bi], bi);
        uint3 cell = (uint3)(int3)floor(l / 1.6 + 1000);
        uint hs = Hash(cell.x * 73856093u ^ cell.y * 19349663u ^ cell.z * 83492791u ^ (uint)SEED);
        if ((hs & 255) < 4) {
            float3 hv = normalize(L + V);
            float ph = ((hs >> 12) & 1023) / 1023.0 * 6.2831853;
            float tw = 0.6 + 0.4 * sin(gTime * (2 + ((hs >> 8) & 7)) + ph);
            sparkle = pow(saturate(dot(n, hv)), 12) * tw * 2.2 * gSparkle;
        }
    } else if (mat < 1.5) { alb = 0.03; rough = 0.35; specK = 0.06; }                                  // coal
    else if (mat < 2.5) {                                                                                // carrot
        float3 ax = normalize(NOSE_B - NOSE_A + 1e-4);
        float u = dot(p - NOSE_A, ax);
        float ring = 0.85 + 0.15 * smoothstep(0.2, 0.9, abs(sin(u * 1.2 + SEED)));
        alb = float3(0.92, 0.36, 0.06) * ring; wrap = 0.3; sss = 0.4; rough = 0.45; specK = 0.05;
    }
    else if (mat < 3.5) { alb = float3(0.24, 0.14, 0.07) * (0.7 + 0.5 * VN3(p / 2.5)); rough = 0.8; }  // twig
    else if (mat < 4.5) {                                                                                // scarf: knit ribs, stripes
        float3 l = p - NECK;
        float ang = atan2(dot(l, FWD), dot(l, RIGHT));
        float rib = 0.82 + 0.18 * abs(sin(ang * HR * 0.35 + dot(l, UP) * 0.9));
        float stripe = step(0.5, frac(dot(l, UP) / (HR * 0.16) + 0.25));
        alb = lerp(m.scarf.rgb, m.scarf.rgb * 0.45 + 0.35, stripe * 0.5) * rib;
        wrap = 0.5; rough = 0.9; sss = 0.2;
    }
    else if (mat < 5.5) { alb = 0.035; rough = 0.55; specK = 0.05; wrap = 0.1; }                       // felt
    else if (mat < 6.5) {                                                                                // band / beanie knit
        float3 l = HatLocal(p, HATP);
        float rib = 0.8 + 0.2 * abs(sin(atan2(l.z, l.x) * 18));
        alb = m.hat.rgb * rib; wrap = 0.4; rough = 0.85;
    }
    else { alb = float3(0.92, 0.92, 0.90); wrap = 0.6; sss = 0.6; rough = 0.95; }                      // pompom

    // snow settles on whatever faces up: hat brims, arms, the carrot, the scarf
    if (mat > 0.5 && m.info.w > 0.01) {
        float cov = smoothstep(0.55, 0.9, n.y) * saturate(m.info.w * 2.0 - 0.45 - VN3(p / 7.0) * 0.5);
        alb = lerp(alb, float3(0.93, 0.95, 0.99), cov);
        wrap = lerp(wrap, 0.45, cov); sss = lerp(sss, 1, cov); rough = lerp(rough, 0.85, cov);
    }

    float diff = saturate((ndl + wrap) / (1 + wrap)) * (1 + wrap * 0.2);
    sh = lerp(sss * 0.28, 1, sh);            // snow is luminous in its own shadow: light scatters in from the lit side
    // light that went into the snow comes out blue near the edge of the shadow
    float3 scatter = sss * float3(0.30, 0.52, 0.95) * saturate(1 - abs(ndl + 0.1) * 2.2) * 0.35 * lerp(0.4, 1, sh);
    float3 hv = normalize(L + V);
    float spec = pow(saturate(dot(n, hv)), lerp(160, 8, rough)) * (lerp(1.5, 0.2, rough)) * specK * 12;
    float fres = pow(1 - saturate(n.z), 4);

    float3 c = sun * (alb * diff * sh + spec * sh) + sun * scatter * alb;
    c += alb * ao * (sky * (0.40 + 0.25 * n.y) + bounce * saturate(-n.y) * 0.26);
    c += alb * ao * env * 0.22;
    c += fres * ao * (sky * 0.18 + env * 0.15) * (0.4 + 0.6 * (1 - rough));
    c += sparkle * sun * sh;

    // lightning: a flood of cold light + crisp Fresnel rim from the bolt's side
    if (gFlash > 0.001) {
        float3 bp = gBoltOn > 0.5 ? float3(gBoltPos.x, -gBoltPos.y, 400) : float3(px.x, 400, 600);
        float3 lb = normalize(bp - p);
        c += alb * gFlash * gBoltTint * (saturate(dot(n, lb)) * 2.2 + 0.5 + fres * 1.4) * ao;
    }
    // the lyrics light whatever faces them (FxLight is already in gPaperWhite-scaled scRGB)
    if (gHasLyrics > 0.5) c += alb * (FxLight(px / gScreen) / max(gPaperWhite, 0.1)) * gFx * (1.2 + 0.6 * n.z) * ao;
    return c * gPaperWhite;
}

// ---------------------------------------------------------------- the pass

// Every use of the scene goes through one loop that calls Map once per step: the shader compiler inlines the
// scene a single time (six call sites took it minutes). Phases: the shadow on the wall behind, the ray, the
// normal (four taps), ambient occlusion (five taps), the shadow towards the sun.
float4 PS_Snowman(VOut i) : SV_Target {
    Snowman m = gMen[i.id];
    SetupRig(m);
    float2 px = i.pos.xy;
    float zTop = MAXR * 1.15 + (ALIVE ? HR * 1.9 : 0) + 8;
    float3 ro = float3(px.x, -px.y, zTop), rd = float3(0, 0, -1);
    const float3 L = kSunDir;

    // start each ray just in front of the first snowball it meets (unless the face, hat or arms could be nearer)
    float t = 0;
    bool nearHead = ALIVE && length(float2(px.x, -px.y) - H.xy) < HR * 2.6;
    bool nearArms = ALIVE && length(float2(px.x, -px.y) - T.xy) < TR * 2.2;
    if (!nearHead && !nearArms) {
        float entry = 1e9; bool any = false;
        [loop] for (int b = 0; b < N; b++) {
            float2 d = float2(px.x, -px.y) - C[b].xy;
            float rr = R[b] * 1.08 + 4, d2 = dot(d, d);
            if (d2 < rr * rr) { entry = min(entry, zTop - sqrt(rr * rr - d2)); any = true; }
        }
        t = any ? max(entry, 0) : 1e9;                 // 1e9: nothing here but the shadow
    }
    const float tEnd = zTop + MAXR * 1.3;
    const float ledge = m.fx.y;
    const float zb = MAXR * 0.85;
    const float3 wallP = float3(px.x, -px.y, -zb);

    // the wall behind is only shadowed where a line towards the sun passes the snowman: project it to the
    // snowman's plane and skip the march everywhere else (most of the quad)
    bool wallNear = false;
    {
        float2 p0 = wallP.xy + L.xy * (zb / L.z);
        [loop] for (int b = 0; b < N; b++) { float2 d = p0 - C[b].xy; float rr = R[b] * 1.25 + 6; if (dot(d, d) < rr * rr) wallNear = true; }
        if (ALIVE && (length(p0 - H.xy) < HR * 2.8 || length(p0 - T.xy) < TR * 2.3)) wallNear = true;
    }
    int phase = px.y < ledge + 1 && wallNear ? 0 : 1;
    float minD = 1e9, minT = 0, minMat = 0;
    bool hit = false;
    float3 P = 0, Nn = 0;
    float mat = 0;
    // shadow march state (iq's improved penumbra)
    float sres = 1, st = 1.0, sph = 1e9;
    float wallSh = 1, sunSh = 1, ao = 1, aoAcc = 0, aoW = 1;
    float3 nAcc = 0;
    int tap = 0, phaseSteps = 0;
    const float aoStep = max(MAXR * 0.07, 2.0);
    const float e = 0.45;
    [loop] for (int it = 0; it < 260; it++) {
        float3 q;
        bool detail = false;
        float3 corner = 0;
        if (phase == 0) q = wallP + L * st;
        else if (phase == 1) { if (t >= tEnd) break; q = ro + rd * t; detail = true; }
        else if (phase == 2) { corner = float3(((tap + 3) >> 1) & 1, (tap >> 1) & 1, tap & 1) * 2 - 1; q = P + corner * e; detail = true; }
        else if (phase == 3) q = P + Nn * (aoStep * (tap + 1) + (mat < 0.5 ? 2.5 : 0));
        else q = P + Nn * (mat < 0.5 ? 4.0 : 0.8) + L * st;   // smooth balls, from just outside the lumps: no speckle
        float2 r = Map(q, detail);

        if (phase == 0 || phase == 4) {
            float h = r.x;
            bool done = ++phaseSteps >= (phase == 0 ? 40 : 44);          // never let a shadow eat the steps the ray itself needs
            if (h < 0.05) { sres = 0; done = true; }
            else {
                float y = h * h / (2 * sph);
                float d = sqrt(max(h * h - y * y, 0));
                sres = min(sres, (phase == 0 ? 3.0 : 1.2) * d / max(st - y, 1e-3));
                sph = h;
                st += clamp(h, max(MAXR * 0.035, 1.5), max(MAXR * 0.3, 18.0));
                done = done || st > MAXR * (phase == 0 ? 5 : 4) || sres < 0.004;
            }
            if (done) {
                if (phase == 0) { wallSh = saturate(sres); phase = 1; }
                else { sunSh = saturate(sres); break; }
                sres = 1; st = 1.0; sph = 1e9; phaseSteps = 0;
            }
        } else if (phase == 1) {
            if (r.x < minD) { minD = r.x; minT = t; minMat = r.y; }
            if (r.x < 0.25) { hit = true; mat = r.y; }
            else t += r.x * (r.x > 6 ? 0.95 : 0.8);
            if (hit || t >= tEnd) {
                float cov = hit ? 1 : saturate(1 - minD / 1.1);
                if (cov <= 0.002) break;
                P = ro + rd * (hit ? t : minT);
                if (!hit) mat = minMat;
                phase = 2; tap = 0;
            }
        } else if (phase == 2) {
            nAcc += corner * r.x;
            if (++tap == 4) { Nn = normalize(nAcc + float3(0, 0, 1e-6)); phase = 3; tap = 0; }
        } else if (phase == 3) {
            float h = aoStep * (tap + 1) + (mat < 0.5 ? 2.5 : 0);
            aoAcc += (h - r.x) * aoW; aoW *= 0.6;
            if (++tap == 5) {
                ao = saturate(1 - aoAcc / (aoStep * 2.2));
                if (dot(Nn, L) < -0.4) { sunSh = 0; break; }
                phase = 4;
            }
        }
    }

    if (phase == 4) sunSh = min(sunSh, saturate(sres));   // ran out of steps on the way to the sun
    // the shadow on the desktop behind it, and a contact shade where it stands on the ledge
    float shadowA = px.y < ledge + 1 ? (1 - wallSh) * 0.24 * gOpacity : 0;
    {
        float dx = abs(px.x - C[0].x) / max(R[0], 1);
        float under = saturate(1 - dx) * smoothstep(-10.0, 0.0, px.y - ledge) * (1 - smoothstep(0.0, 3.0, px.y - ledge));
        shadowA = max(shadowA, under * under * 0.45);
    }
    float cov = hit ? 1 : saturate(1 - minD / 1.1);   // soft silhouette (one pixel)
    if (cov <= 0.002 || phase < 3) return float4(0, 0, 0, shadowA);
    float3 col = Shade(P, Nn, mat, px, m, sunSh, ao);
    float fcm = lerp(0.15, 1.0, FocusClearMask(px));
    cov *= fcm; shadowA *= fcm;
    return float4(col * cov, cov + shadowA * (1 - cov));
}
