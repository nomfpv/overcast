#include "common.hlsli"
#include "sky.hlsli"

// Hail: ice pellets that fall fast, bounce off window tops, the taskbar and snow, roll a little, sit and melt.
// The big ones now and then hit the glass and leave a flash and a crack-like mark.
// Particle: p = x, y, depth, age   v = vx, vy, state, seed
// state: -1 dead, 0..3 flying (the number of bounces so far), 10 sitting on a ledge, 20 impact mark on the pane

RWStructuredBuffer<Particle> gHailRW : register(u0);
StructuredBuffer<Particle> gHailRO : register(t0);
StructuredBuffer<Span> gSpans : register(t0);
StructuredBuffer<int> gHeights : register(t1);
Texture2D<float4> gDesk : register(t1);
SamplerState gLinear : register(s0);

static const uint kMaxHail = 8192;
static const float kFlashLife = 0.9;

float PileH(uint slot, int col) {
    if (col < 0 || col >= (int)gCols) return 0;
    return max(gHeights[slot * gCols + col], 0) / (float)kPileScale;
}

float4 PelletRand(uint sd) {
    uint s = Hash(sd ^ 0x51ed270bu);
    float4 r;
    r.x = Rand(s); r.y = Rand(s); r.z = Rand(s); r.w = Rand(s);
    return r;
}
float PelletR(uint sd, float z) {
    float4 R = PelletRand(sd);
    float base = lerp(2.8, 6.0, gHailSize) * (0.65 + 0.7 * R.x);
    float big = R.x > 0.9 ? (R.x - 0.9) * 10.0 * lerp(2.0, 5.5, gHailSize) : 0;   // a few big stones
    return (base + big) * lerp(1.5, 0.55, z) * gDpi;
}
bool PaneHit(uint sd, float z) { float4 R = PelletRand(sd); return z < 0.2 && R.x > 0.985 && R.z < 0.8; }

void SpawnH(uint id, inout Particle q, bool fresh) {
    uint s = Hash(id * 7919u + gFrame * 4813u + 29u);
    float z = pow(Rand(s), 0.8);
    float spread = abs(gWind) * gScreen.y * 0.4 + 60;
    q.p.x = Rand(s) * (gScreen.x + spread) - (gWind > 0 ? spread : 0);
    q.p.y = fresh ? Rand(s) * gScreen.y : -30 - Rand(s) * gScreen.y * 0.3;
    q.p.z = z;
    q.p.w = 0;
    float speed = lerp(1500, 2300, Rand(s)) * gDpi * lerp(1.0, 0.5, z);
    q.v = float4(gWind * speed * 0.3, speed, 0, asfloat(Hash(s)));
}

void Retire(uint id, inout Particle q, bool active) {
    if (active) SpawnH(id, q, false); else { q.v.z = -1; q.p.y = -1e5; }
}

[numthreads(256, 1, 1)]
void CS_Hail(uint id : SV_DispatchThreadID) {
    if (id >= kMaxHail) return;
    Particle q = gHailRW[id];
    bool active = id < gHailActive;
    float st = q.v.z;
    uint sd = asuint(q.v.w);

    if (st < 0) {                                           // dead
        if (active) SpawnH(id, q, true);
        gHailRW[id] = q;
        return;
    }
    if (st > 19) {                                          // impact mark on the pane
        q.p.w += gDt;
        if (q.p.w > kFlashLife) Retire(id, q, active);
        gHailRW[id] = q;
        return;
    }
    if (st > 9) {                                           // sitting on a ledge: rolls a little, then melts
        q.p.w += gDt;
        float life = lerp(2.0, 5.0, PelletRand(sd).w);
        if (q.p.w > life || (!active && q.p.w > 0.8)) { Retire(id, q, active); gHailRW[id] = q; return; }
        q.p.x += q.v.x * gDt;
        q.v.x *= exp(-2.2 * gDt);
        bool sup = false;
        float surf = 0;
        for (uint k = 0; k < gSpanCount; k++) {
            Span sp = gSpans[k];
            if (k > 0 && gRoofs < 0.5) break;
            if (q.p.x < sp.x0 || q.p.x > sp.x1) continue;
            float s2 = sp.y - PileH(sp.slot, (int)((q.p.x - sp.originX) * 0.5));
            if (abs(s2 - q.p.y) < 7 * gDpi) { sup = true; surf = s2; break; }
        }
        if (sup) q.p.y = surf; else { q.v.z = 1; q.v.y = 0; }       // the ledge moved or ended: it falls
        gHailRW[id] = q;
        return;
    }

    // flying
    if (st > 0.5) {
        q.v.y += 2800 * gDpi * gDt;
        q.v.x *= exp(-0.4 * gDt);
    } else {
        q.v.x = lerp(q.v.x, gWind * q.v.y * 0.3, saturate(gDt * 2.0));
    }
    float2 np = q.p.xy + q.v.xy * gDt;

    // a big stone hits the glass
    if (st < 0.5 && active && PaneHit(sd, q.p.z)) {
        float hy = (0.1 + 0.8 * PelletRand(sd).y) * gScreen.y;
        if (q.p.y < hy && np.y >= hy) {
            q.p.x = lerp(q.p.x, np.x, saturate((hy - q.p.y) / max(np.y - q.p.y, 1e-3)));
            q.p.y = hy;
            q.p.w = 0;
            q.v.z = 20;
            gHailRW[id] = q;
            return;
        }
    }

    // land on the closest ledge (or the snow on it) crossed this frame; the taskbar is span 0
    if (np.y > q.p.y) {
        float hitY = 1e9, hitX = np.x;
        bool hitSnow = false;
        for (uint k = 0; k < gSpanCount; k++) {
            Span sp = gSpans[k];
            if (k > 0 && gRoofs < 0.5) break;
            float dy = max(np.y - q.p.y, 1e-3);
            int col = (int)((np.x - sp.originX) * 0.5);
            float sh = PileH(sp.slot, col);
            float surfY = sp.y - sh;
            if (q.p.y <= surfY + 1 && np.y >= surfY) {
                float tHit = saturate((surfY - q.p.y) / dy);
                float hx = lerp(q.p.x, np.x, tHit);
                if (hx >= sp.x0 && hx <= sp.x1 && surfY < hitY) { hitY = surfY; hitX = hx; hitSnow = sh > 0.4; }
            }
        }
        if (hitY < 1e8) {
            if (q.p.z > 0.55) { Retire(id, q, active); gHailRW[id] = q; return; }
            uint s = Hash(sd + (uint)st * 977u + gFrame * 31u);
            float vImp = q.v.y;
            q.p.xy = float2(hitX, hitY - 0.5);
            if (!hitSnow && st < 3 && vImp > 260 * gDpi) {
                float rest = lerp(0.5, 0.3, q.p.z) * (1 - 0.2 * st) * (0.8 + 0.4 * Rand(s));
                q.v.y = -vImp * rest;
                q.v.x += (Rand(s) - 0.5) * 360 * gDpi;
                q.v.z = st + 1;
            } else {                                        // snow swallows it; a slow one settles
                q.v.z = 10;
                q.p.w = 0;
                q.v.x = hitSnow ? 0 : (Rand(s) - 0.5) * 220 * gDpi;
                q.v.y = 0;
            }
            gHailRW[id] = q;
            return;
        }
    }
    q.p.xy = np;
    float spread = abs(gWind) * gScreen.y * 0.4 + 140;
    if (q.p.y > gScreen.y + 40 || q.p.x < -spread || q.p.x > gScreen.x + spread || (st > 0.5 && q.p.y < -200)) Retire(id, q, active);
    gHailRW[id] = q;
}

// ---------------------------------------------------------------- drawing

struct VOut {
    float4 pos : SV_Position;
    float2 local : TEXCOORD0;      // px from the head of the stone along its path / across it (impact mark: from the centre)
    float4 info : TEXCOORD1;       // kind (0 stone, 1 impact), depth, streak length or age, radius
    float3 extra : TEXCOORD2;      // melt, sitting, unused
    nointerpolation uint seed : TEXCOORD3;
};

VOut VS_Hail(uint vid : SV_VertexID, uint iid : SV_InstanceID) {
    VOut o = (VOut)0;
    Particle q = gHailRO[iid];
    if (q.v.z < 0 || q.p.y < -1e4) { o.pos = float4(2, 2, 2, 1); return o; }
    uint sd = asuint(q.v.w);
    float z = q.p.z;
    float2 corner = float2(vid & 1, vid >> 1);
    o.seed = sd;
    if (q.v.z > 19) {                                       // impact mark
        float rad = lerp(34, 62, PelletRand(sd).x) * gDpi * (0.7 + 0.5 * gHailSize);
        float2 l = (corner * 2 - 1) * rad;
        o.local = l;
        o.info = float4(1, z, q.p.w, rad);
        o.pos = PxToNdc(q.p.xy + l);
        return o;
    }
    float r = PelletR(sd, z);
    bool sit = q.v.z > 9;
    float life = lerp(2.0, 5.0, PelletRand(sd).w);
    float melt = sit ? saturate((q.p.w / life - 0.5) / 0.5) : 0;
    r *= 1 - 0.85 * melt;
    float2 vel = sit ? float2(0, 0) : q.v.xy;
    float sp = length(vel);
    float len = min(sp * 0.0065, 22 * gDpi) * (sit ? 0 : 1);
    float2 dir = sp > 1 ? vel / sp : float2(0, 1);
    float2 side = float2(-dir.y, dir.x);
    float2 head = q.p.xy;
    if (sit) head += float2(0, -r * 0.8 - PelletRand(sd).z * r * 1.6 * (1 - melt));   // resting stones pile on each other a little
    float m = 1.5;
    float u = lerp(-len - r - m, r + m, corner.y);
    float v = lerp(-r - m, r + m, corner.x);
    o.local = float2(u, v);
    o.info = float4(0, z, len, r);
    o.extra = float3(melt, sit ? 1 : 0, atan2(dir.y, dir.x));   // z: the path angle, to turn the stone's normal into screen space
    o.pos = PxToNdc(head + dir * u + side * v);
    return o;
}

float DistSeg(float2 p, float2 a, float2 b) {
    float2 pa = p - a, ba = b - a;
    return length(pa - ba * saturate(dot(pa, ba) / max(dot(ba, ba), 1e-4)));
}

float4 PS_Hail(VOut i) : SV_Target {
    float2 uv = i.pos.xy / gScreen;
    float pw = gPaperWhite;
    float hide = lerp(0.15, 1.0, FocusClearMask(i.pos.xy));
    float3 lightDir = normalize(float3(normalize(gSunPx - i.pos.xy) * 0.7, 0.75));
    float3 amb = gCaptureValid > 0.5 ? gDesk.SampleLevel(gLinear, uv, 3).rgb * 0.9 + pw * 0.12 : float3(0.55, 0.55, 0.55) * pw;
    amb = lerp(amb, Lum(amb).xxx, 0.4) * gLookTint;

    if (i.info.x > 0.5) {
        // impact mark: a quick white flash, a ring, and cracks that spread and fade
        float age = i.info.z, rad = i.info.w, t = age / kFlashLife;
        float2 l = i.local;
        float grow = 1 - exp(-age * 38);
        float burst = exp(-age * 16) * exp(-dot(l, l) / (rad * rad * 0.06));
        float ringR = rad * 0.5 * (1 - exp(-age * 12));
        float ring = saturate(1.6 * gDpi - abs(length(l) - ringR)) * exp(-age * 7) * 0.6;
        uint s = i.seed;
        float crack = 0, halo = 0;
        [unroll] for (int k = 0; k < 8; k++) {
            float ang = (k + Rand(s) * 0.7) * 0.7854;
            float cl = rad * (0.4 + 0.6 * Rand(s)) * grow;
            float kink = (Rand(s) - 0.5) * 1.0;
            float2 d1 = float2(cos(ang), sin(ang)), d2 = float2(cos(ang + kink), sin(ang + kink));
            float2 mid = d1 * cl * 0.55, tip = mid + d2 * cl * 0.45;
            float d = min(DistSeg(l, 0, mid), DistSeg(l, mid, tip));
            crack = max(crack, saturate(1.1 * gDpi - d) * (1 - 0.5 * length(l) / rad));
            halo = max(halo, saturate(2.6 * gDpi - d));
        }
        float fade = 1 - smoothstep(0.3, 1.0, t);
        float aL = saturate(crack * 0.75 * fade + burst * 0.85 + ring);
        float aD = halo * 0.3 * fade;
        float3 col = (pw * float3(0.88, 0.95, 1.0) * lerp(1.0, 0.7, gDarkness) * gLookTint) * (1 + gFlash * 2.0 * gBoltTint);
        float a = (aL + aD * (1 - aL)) * hide;
        return float4(col * aL * hide, a);
    }

    // stone: a short streak with an ice ball at its head
    float len = i.info.z, r = i.info.w, z = i.info.y;
    float2 l = i.local;
    float2 seg = float2(clamp(l.x, -len, 0), 0);
    float2 rel = l - seg;
    // a lumpy stone, not a perfect disc: a few seed-dependent bumps around the outline
    float ang = atan2(rel.y, rel.x);
    float sd0 = (i.seed & 1023u) * 0.0061;
    float lump = 1 + 0.07 * sin(ang * 3 + sd0 * 7) + 0.05 * sin(ang * 5 - sd0 * 11) + 0.03 * sin(ang * 9 + sd0 * 3);
    float d = length(rel) - r * lump;
    float cover = saturate(0.5 - d);
    if (cover <= 0) discard;
    float2 hl = rel / max(r * lump, 0.5);
    float rr = saturate(dot(hl, hl));
    // the stone's own axes follow its path; the light is in screen space, so turn the normal back into it
    float ca = cos(i.extra.z), sa = sin(i.extra.z);
    float2 hs = float2(hl.x * ca - hl.y * sa, hl.x * sa + hl.y * ca);
    float3 n = float3(hs, sqrt(1 - rr));
    float diff = saturate(dot(n, lightDir)) * 0.6 + 0.4;
    float3 refl = reflect(-lightDir, n);
    float spec = pow(saturate(refl.z), 28);
    float rim = pow(1 - n.z, 2.2);
    float3 ice = float3(0.80, 0.90, 1.0);
    // an opaque milky rime core inside a clear glaze shell: the shell shows the background, its edge catches Fresnel
    float core = 1 - smoothstep(0.45, 0.70, sqrt(rr));
    float fres = 0.04 + 0.96 * pow(1 - n.z, 5);
    float3 glaze = amb * ice * 0.75 + pw * float3(0.6, 0.75, 0.95) * fres * 0.5;
    float3 rime = pw * float3(0.92, 0.95, 1.0) * (0.55 + 0.45 * diff);
    float3 c = lerp(glaze, rime, core) * (0.85 + 0.25 * diff);
    c += gSunCol * pw * spec * 1.4 * (0.4 + gSun) * max(1.0, gHdrPeak * 0.6) + pw * float3(0.5, 0.7, 1.0) * rim * 0.18;
    float edge = smoothstep(0.55, 1.0, sqrt(rr));
    c = lerp(c, c * 0.35 + pw * float3(0.05, 0.08, 0.13), edge * 0.5);
    c *= 1 + gFlash * 3.0 * gBoltTint;
    float tail = len > 0.5 ? lerp(1.0, 0.18, saturate(-l.x / len)) : 1.0;
    float melt = i.extra.x;
    float a = cover * tail * lerp(0.96, 0.6, z) * lerp(1.0, 0.7, melt) * hide * gOpacity;
    if (len > 0.5 && l.x < 0) c = lerp(c, amb * ice * 0.9 + pw * 0.1, 0.5 * saturate(-l.x / len));
    c = lerp(c, c * float3(0.8, 0.9, 1.0) + pw * float3(0.06, 0.09, 0.12) * spec, 0.5 * melt);   // wet and clear as it melts
    return float4(c * a, a);
}
