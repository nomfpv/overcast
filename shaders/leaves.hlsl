#include "common.hlsli"
#include "sky.hlsli"

// Autumn leaves: tumbling in the wind (curl-noise gusts), gliding and flipping as they fall, coming to rest on window
// tops and the taskbar for a while until a gust lifts them off again.
// p: x, y, depth, age   v: vx, vy, state (-1 dead, 0 flying, > 0 seconds left to rest), seed
RWStructuredBuffer<Particle> gLeafRW : register(u0);
StructuredBuffer<Span> gSpans : register(t0);
StructuredBuffer<Particle> gLeafRO : register(t0);
Texture2D<float4> gDesk : register(t1);
SamplerState gLinear : register(s0);

cbuffer Leaves : register(b8) {
    uint gLeafActive; float gLeafAmount; float2 gLeafPad;
};

float LeafSize(float z, uint s) { return lerp(24, 9, z) * (0.75 + 0.5 * ((s >> 20) & 255u) / 255.0) * gDpi; }

void SpawnLeaf(uint id, inout Particle q, bool fresh) {
    uint s = Hash(id * 4813u + gFrame * 7351u + 11u);
    float z = pow(Rand(s), 0.7);
    float spread = abs(gWind) * gScreen.y * 1.1 + 120;
    q.p = float4(Rand(s) * (gScreen.x + spread) - (gWind > 0 ? spread : 0), fresh ? Rand(s) * gScreen.y : -30 - Rand(s) * 140, z, Rand(s) * 20);
    q.v = float4(gWind * 200 * gDpi, 60 * gDpi, 0, asfloat(s));
}

[numthreads(64, 1, 1)]
void CS_Leaves(uint id : SV_DispatchThreadID) {
    if (id >= 1024) return;
    Particle q = gLeafRW[id];
    bool active = id < gLeafActive;
    if (q.v.z < 0) { if (active) SpawnLeaf(id, q, true); gLeafRW[id] = q; return; }
    uint s = asuint(q.v.w);
    float z = q.p.z, near = 1 - z;
    float ph = (s & 1023u) / 1023.0 * 6.2831853;
    q.p.w += gDt;
    // leaves no longer wanted (another weather): gone within a few seconds instead of resting and drifting on for half a minute
    if (!active) {
        uint rk = s ^ (gFrame * 2246822519u);
        if (Rand(rk) < gDt * 0.6) { q.v.z = -1; q.p.y = -1e5; gLeafRW[id] = q; return; }
    }
    float2 gq = q.p.xy / (520 * gDpi) + float2(-gWind * gTime * 0.22, gTime * 0.05);
    float2 flow = CurlNoise2D(gq) + 0.5 * CurlNoise2D(gq * 2.7 + 3.3);

    if (q.v.z > 0) {
        // resting on a ledge: shuffles a little in the wind, and a strong gust (or its time running out) lifts it off
        q.v.z -= gDt;
        float gust = abs(gWind) * (0.6 + 0.6 * flow.x);
        q.p.x += (gWind * 18 + flow.x * 6) * gDpi * gDt;
        // per-frame roll on a copy: s is the leaf's identity (shape, size, hue, resting pose) and must not change
        uint r = s ^ (gFrame * 2654435761u);
        bool lift = q.v.z <= 0 || gust > 0.75 && Rand(r) < gDt * 0.8;
        // the ledge it lies on is gone (window moved or closed): fall again
        bool onLedge = false;
        [loop] for (uint k = 0; k < gSpanCount; k++) {
            Span sp = gSpans[k];
            if (abs(sp.y - (q.p.y + 2 * gDpi)) < 3 * gDpi && q.p.x >= sp.x0 && q.p.x <= sp.x1) { onLedge = true; break; }
        }
        if (lift || !onLedge) { q.v.z = 0; q.v.xy = float2(gWind * 260 * gDpi, lift ? -70 * gDpi : 0); }
        q.v.w = asfloat(s);
        gLeafRW[id] = q;
        return;
    }
    // flying: a leaf glides on a swinging path (falling-leaf "flutter"), much slower than snow, pushed hard by the wind
    float swing = sin(q.p.w * (1.1 + (s & 15u) * 0.05) + ph);
    float2 target = float2(gWind * 330 * (0.4 + near) + flow.x * 110 + swing * 70,
                           (lerp(95, 45, z) + flow.y * 40) * (0.6 + 0.4 * abs(swing)) + abs(gWind) * 30) * gDpi;
    target += FluidVel(q.p.xy) * (0.6 + near);
    q.v.xy = lerp(q.v.xy, target, 1 - exp(-gDt * 1.8));
    if (gCursorActive > 0.5) {
        float2 d = q.p.xy - gCursor;
        float r = 170 * gDpi, len = length(d);
        if (len < r) { float f = 1 - len / r; q.v.xy += (gCursorVel * f * 3.5 + d / max(len, 1) * f * 260 * gDpi) * gDt * 6; }
    }
    float2 np = q.p.xy + q.v.xy * gDt;
    // settle on the top edge of a window or the taskbar (mid-depth leaves only: the near ones fly past the glass)
    if (z > 0.15 && z < 0.8 && q.v.y > 0) {
        [loop] for (uint k = 0; k < gSpanCount; k++) {
            Span sp = gSpans[k];
            if (k > 0 && gRoofs < 0.5) break;
            if (q.p.y <= sp.y - 2 * gDpi && np.y >= sp.y - 2 * gDpi && np.x >= sp.x0 && np.x <= sp.x1) {
                np.y = sp.y - 2 * gDpi;
                q.v.xy = 0;
                uint r = s;
                q.v.z = 4 + Rand(r) * 22;
                break;
            }
        }
    }
    q.p.xy = np;
    float spread = abs(gWind) * gScreen.y * 1.1 + 200;
    if (q.p.y > gScreen.y + 40 || q.p.x < -spread || q.p.x > gScreen.x + spread) {
        if (active) SpawnLeaf(id, q, false); else { q.v.z = -1; q.p.y = -1e5; }
    }
    q.v.w = asfloat(s);
    gLeafRW[id] = q;
}

struct VOut {
    float4 pos : SV_Position;
    float2 uv : TEXCOORD0;                 // leaf space: y along the leaf (-1 stem .. 1 tip), x across
    float4 info : TEXCOORD1;               // depth, face (cos of the flip: < 0 shows the paler back), shade, hue pick
};

VOut LeafVert(uint vid, uint iid, out float2 pxOut);

VOut VS_Leaf(uint vid : SV_VertexID, uint iid : SV_InstanceID) {
    float2 px;
    VOut o = LeafVert(vid, iid, px);
    if (o.pos.x < 1.5) o.pos = PxToNdc(px);
    return o;
}

// the leaves in the sun's occlusion map (sky.hlsl PS_SunOcc): a leaf crossing the light throws a moving shadow beam
VOut VS_LeafOcc(uint vid : SV_VertexID, uint iid : SV_InstanceID) {
    float2 px;
    VOut o = LeafVert(vid, iid, px);
    if (o.pos.x < 1.5) o.pos = float4((px - gOccRect.xy) / (gOccRect.zw - gOccRect.xy) * float2(2, -2) + float2(-1, 1), 0, 1);
    return o;
}
float4 PS_LeafOcc(VOut i) : SV_Target {
    float y = i.uv.y;
    float halfW = 0.95 * pow(saturate(1 - y * y), 0.75) * (1 - 0.25 * saturate(y));
    float a = smoothstep(-0.15, 0.15, halfW - abs(i.uv.x));
    if (a <= 0.01) discard;
    // max blend into G (near occluders); R=0 leaves cloud density untouched
    return float4(0, 0.85 * a * lerp(1.0, 0.5, i.info.x), 0, 0);
}

VOut LeafVert(uint vid, uint iid, out float2 pxOut) {
    pxOut = 0;
    VOut o = (VOut)0;
    Particle q = gLeafRO[iid];
    if (q.v.z < 0 || q.p.y < -1e4) { o.pos = float4(2, 2, 2, 1); return o; }
    uint s = asuint(q.v.w);
    float sz = LeafSize(q.p.z, s);
    float ph = (s & 1023u) / 1023.0 * 6.2831853;
    bool rest = q.v.z > 0;
    // tumbling: a spin in the screen plane and a flip about the leaf's own axis (foreshortening)
    float spin = rest ? ph : ph + q.p.w * (0.8 + ((s >> 10) & 7u) * 0.25) * (s & 2u ? 1 : -1);
    float flip = rest ? 0.35 + 0.25 * sin(ph) : cos(q.p.w * (1.6 + ((s >> 13) & 7u) * 0.3) + ph);
    if (rest) spin = 1.5708 + 0.5 * sin(ph);   // lying down: roughly flat along the ledge
    float2 corner = float2(vid & 1, vid >> 1) * 2 - 1;
    float2 l = float2(corner.x * 0.62 * max(abs(flip), 0.12), corner.y) * sz;
    float c = cos(spin), sn = sin(spin);
    float2 px = q.p.xy + float2(l.x * c - l.y * sn, l.x * sn + l.y * c);
    if (rest) px.y -= sz * 0.15;
    pxOut = px;
    o.pos = float4(0, 0, 0, 1);
    o.uv = corner;
    o.info = float4(q.p.z, flip, rest ? 0.8 : 1.0, ((s >> 24) & 255u) / 255.0);
    return o;
}

float4 PS_Leaf(VOut i) : SV_Target {
    float2 uv = i.uv;
    float y = uv.y;
    // an oval leaf with a pointed tip and a short stem
    float halfW = 0.95 * pow(saturate(1 - y * y), 0.75) * (1 - 0.25 * saturate(y));
    float edge = halfW - abs(uv.x);
    float z = i.info.x;
    float soft = lerp(0.06, 0.22, z);                       // far leaves are blurrier
    float a = smoothstep(-soft, soft, edge);
    float stem = (y < -0.85 && y > -1.0 && abs(uv.x) < 0.05) ? 1 : 0;
    a = max(a, stem);
    if (a <= 0.003) discard;
    // colour: red, orange, golden yellow, brown, picked per leaf
    float h = i.info.w;
    float3 col = h < 0.3 ? float3(0.72, 0.16, 0.06) : h < 0.6 ? float3(0.88, 0.42, 0.08) : h < 0.85 ? float3(0.86, 0.68, 0.14) : float3(0.42, 0.26, 0.11);
    col *= 0.85 + 0.3 * ValueNoise2D(uv * 3.1 + h * 17);  // mottled
    float vein = smoothstep(0.06, 0.0, abs(uv.x)) * 0.35 + smoothstep(0.05, 0.0, abs(abs(uv.x) - (y + 1) * 0.3 * 0.7)) * 0.12 * step(abs(uv.x), halfW * 0.8);
    col *= 1 - vein;
    if (i.info.y < 0) col = lerp(col, col * 0.75 + 0.12, 0.5);   // the back of the leaf is paler
    float pw = gPaperWhite;
    float2 suv = i.pos.xy / gScreen;
    float3 amb = gCaptureValid > 0.5 ? gDesk.SampleLevel(gLinear, suv, 4).rgb / max(pw, 1e-3) : 0.5;
    float lum = 0.55 + 0.45 * saturate(Lum(amb) * 1.5);
    float lit = (0.45 + 0.55 * abs(i.info.y)) * lum * (1 - gDarkness * 0.55) * lerp(1.0, 0.6, z) * i.info.z;
    float3 c = col * pw * lit * gLookTint * (1 + gFlash * 2.5);
    a *= lerp(0.98, 0.55, z) * gOpacity * lerp(0.2, 1.0, FocusClearMask(i.pos.xy));
    return float4(c * a, a);
}
