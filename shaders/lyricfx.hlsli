// The lyric layer as a solid, glowing object in the storm. Shared by every weather shader.
// Include after common.hlsli. These slots are bound once per frame by Weather::Frame (black when no lyrics).
Texture2D<float4> gFxLyr : register(t8);    // the sharp letters alone (kinetic::LettersSrv), full res, premultiplied
Texture2D<float4> gFxMask : register(t9);   // quarter resolution: rgb = average light, a = occupancy (max alpha of 4x4), mipmapped
Texture2D<float4> gFxCap : register(t10);   // quarter resolution: r = snow cap height (px) on top-edge cells, g = cap nearby (render early out)
SamplerState gFxLin : register(s3);
static const float kSolid = 0.35;           // letter alpha that counts as solid (outlines and fading words too)

float FxA(float2 px) { return gFxLyr.Load(int3(px, 0)).a; }      // out of range reads 0
float FxOcc(float2 px) { return gFxMask.Load(int3(int2(px) >> 2, 0)).a; }

// Light the words throw on things around them: a near and a wide falloff of the quarter-res layer.
float3 FxLight(float2 uv) {
    return (gFxMask.SampleLevel(gFxLin, uv, 2.0).rgb * 0.7 + gFxMask.SampleLevel(gFxLin, uv, 4.0).rgb * 0.9) * gLyricLight;
}

float FxVN(float2 p) {
    float2 i = floor(p), f = frac(p);
    float2 u = f * f * (3 - 2 * f);
    float a = (Hash(asuint(i.x) * 73856093u ^ asuint(i.y) * 19349663u) & 0xffff) / 65535.0;
    float b = (Hash(asuint(i.x + 1) * 73856093u ^ asuint(i.y) * 19349663u) & 0xffff) / 65535.0;
    float c = (Hash(asuint(i.x) * 73856093u ^ asuint(i.y + 1) * 19349663u) & 0xffff) / 65535.0;
    float d = (Hash(asuint(i.x + 1) * 73856093u ^ asuint(i.y + 1) * 19349663u) & 0xffff) / 65535.0;
    return lerp(lerp(a, b, u.x), lerp(c, d, u.x), u.y);
}

// ---- water beads hanging under the letters in rain. Each bead column has a fixed place and its own rhythm:
// the bead swells, necks and lets go. CS_Caps spawns the falling drip at the exact moment the phase wraps,
// so the drawn bead and the particle agree.
float BeadSpacing() { return 14.0 * gDpi; }
bool Bead(int j, out float xc, out float period, out float off, out float rMax) {
    uint h = Hash(asuint(j) * 2654435761u + 977u);
    float a = (h & 1023) / 1023.0, b = ((h >> 10) & 1023) / 1023.0, c = ((h >> 20) & 1023) / 1023.0;
    xc = (j + 0.15 + 0.7 * a) * BeadSpacing();
    period = lerp(1.6, 5.0, b) / (0.45 + gRain);
    off = c;
    rMax = (2.4 + 2.8 * frac(a * 7.31)) * gDpi;
    return frac(a * 13.7 + b * 3.1) < gWetBeads;
}
float BeadPhase(float period, float off, float t) { return frac(t / period + off); }

// Cap height under a point just inside the top of a letter, smoothed across cells so caps have round ends.
float CapCol(int cx, int cy) {
    return max(gFxCap.Load(int3(cx, cy, 0)).r, max(gFxCap.Load(int3(cx, cy - 1, 0)).r, gFxCap.Load(int3(cx, cy + 1, 0)).r));
}
float CapHeightAt(float2 p) {
    float u = p.x * 0.25 - 0.5;
    int cx = (int)floor(u);
    int cy = (int)(p.y * 0.25);
    return lerp(CapCol(cx, cy), CapCol(cx + 1, cy), smoothstep(0, 1, u - cx));
}

// The lyric layer as the weather leaves it: snow caps on the tops of the letters, water beads under them.
// base is the finished lyric layer at this pixel (with its own bloom and shadow); the shapes come from the
// sharp letters. Returns premultiplied colour, like the layer itself.
float4 DressLyric(float2 px, float4 base) {
    float4 L = gFxLyr.Load(int3(px, 0));
    if (gFx <= 0.001 || gHasLyrics < 0.5) return base;
    float4 o = base;
    float pw = gPaperWhite;
    int2 cell = int2(px) >> 2;

    // ---- snow cap: is there a letter top just below this pixel, and is the snow on it deep enough to reach here?
    float nearCap = gFxCap.Load(int3(cell, 0)).g;
    if (nearCap > 0.25 && L.a < 0.98) {
        float dl = -1, aPrev = L.a;
        [loop] for (int k = 1; k <= 16; k++) {
            if (k > nearCap + 2) break;
            float ak = FxA(px + float2(0, k));
            if (ak > kSolid) { dl = k - 1 + saturate((kSolid - aPrev) / max(ak - aPrev, 1e-3)); break; }
            aPrev = ak;
        }
        if (dl >= 0) {
            float2 surf = px + float2(0, dl + 1.5);
            float h = CapHeightAt(surf);
            h *= 0.82 + 0.36 * FxVN(float2(px.x * 0.19, 3.7)) ;            // a lumpy crest, not a ruler line
            float cov = saturate(h - dl + 0.5) * smoothstep(0.4, 1.2, h);
            if (cov > 0.001) {
                float tTop = saturate(dl / max(h, 1e-3));                     // 0 at the letter, 1 at the crest
                float4 under = gFxLyr.Load(int3(surf + float2(0, 1), 0));
                float3 glowC = under.rgb / max(under.a, 0.05);
                float3 snowC = pw * lerp(float3(0.70, 0.78, 0.93), float3(0.98, 0.985, 1.0), smoothstep(0.1, 0.9, tTop));
                snowC *= (1 - gDarkness * 0.4) * (1 + gFlash * 2.0);
                // the glowing word lights the snow on it from below: light scatters up through the cap
                snowC += glowC * 0.6 * (1 - tTop) * (1 - tTop) + glowC * 0.12;
                uint s = Hash(asuint(floor(px.x)) * 92837u ^ asuint(floor(px.y)) * 689287u);
                float sparkle = (s & 511) < 3 ? pow(saturate(0.5 + 0.5 * sin(gTime * (2.0 + ((s >> 12) & 7) * 0.5) + (s >> 9))), 8) : 0;
                snowC += pw * 1.6 * sparkle * gSparkle * tTop;
                o = float4(snowC, 1) * cov + o * (1 - cov);
            }
        }
    }

    // where snow sits on a letter, the letter's top edge lies in the snow's shade: a thin darker seam that
    // separates a white cap from a white letter
    if (nearCap > 0.25 && L.a > kSolid && (FxA(px - float2(0, 1.5)) < kSolid || FxA(px - float2(0, 3)) < kSolid)) {
        float k = smoothstep(0.8, 2.5, CapHeightAt(px + float2(0, 1))) * 0.5;
        o.rgb *= 1 - k;
    }

    // ---- rain: water gathers on the underside of the letters and hangs in beads
    if (gWetBeads > 0.001 && L.a < kSolid + 0.1 && (FxOcc(px - float2(0, 4)) > kSolid || FxOcc(px - float2(0, 10)) > kSolid || FxOcc(px - float2(0, 16)) > kSolid)) {
        float S = BeadSpacing();
        int j0 = (int)floor(px.x / S);
        [loop] for (int j = j0 - 1; j <= j0 + 1; j++) {
            float xc, per, off, rMax;
            if (!Bead(j, xc, per, off, rMax)) continue;
            float ph = BeadPhase(per, off, gTime);
            float r = rMax * (0.3 + 0.7 * pow(ph, 0.6));
            float dx = px.x - xc;
            if (abs(dx) > r + 1) continue;
            // the bottom edge of the letter in this bead's column
            float e = -1;
            int reach = (int)(r * 2.8 + 3);
            [loop] for (int k = 0; k <= reach; k++) if (FxA(float2(xc, px.y - k)) > kSolid) { e = px.y - k + 0.5; break; }
            if (e < 0) continue;
            float stretch = 1 + 0.8 * smoothstep(0.72, 1.0, ph);              // it necks just before it lets go
            float2 cpos = float2(xc, e + r * 0.62 * stretch);
            float2 n = float2(dx / r, (px.y - cpos.y) / (r * stretch));
            float d = length(n);
            float cov = saturate((1 - d) * r + 0.5);
            // the neck: a thin bridge of water back to the letter
            float neck = saturate((r * 0.35 - abs(dx)) + 0.5) * step(px.y, cpos.y) * step(e - 1, px.y);
            cov = max(cov, neck);
            if (cov <= 0.001) continue;
            float4 above = gFxLyr.Load(int3(xc, e - 3, 0));
            float3 lc = above.rgb / max(above.a, 0.05);
            // a hanging drop is a lens: it gathers the word's light low in the drop (an inverted image),
            // its rim goes dark, and the room light glints high on the side facing it
            float lens = smoothstep(-0.3, 0.85, n.y);
            float rim = smoothstep(0.55, 1.0, d);
            float3 c = lc * (0.25 + 1.25 * lens) * (1 - 0.6 * rim) + pw * float3(0.02, 0.025, 0.035);
            float g = saturate(1 - length(n - float2(-0.35, -0.42)) * 3.0);
            c += pw * 2.4 * g * g * g * gSparkle;
            float a = cov * 0.9;
            o = float4(c * a, a) + o * (1 - a);
        }
    }
    return o;
}
