// Moon ALSR pass 2 (source resolution): per-pixel motion. Owner: upscaling-engineer.
// Drawn over a viewport of exactly the frame size. MRT1 (R8G8) = overlay layer and boundary ring, see Layer().
// Output 0 (RGBA32F) = float4(v, confidence, match error):
// v = where the content of this CURRENT pixel was in the PREVIOUS frame, relative displacement in frame px.
//
// Input: the refined cell field (pass 1; one curr -> prev vector per cellPx x cellPx cell), the blurred luma of the
// current frame (pass 0) and the registration reference of the previous history (alsr_refluma), the estimator's prev -> curr field (slice 0 of
// MotionFieldView::flow) for the visibility test, the HUD mask and the scene-cut flag.
//   1. Smooth candidate: bilinear interpolation of the 2x2 nearest refined cells.
//   2. If the 3x3 nearest refined cells all lie within gP3.z frame px of it, it is used as is (coherent motion:
//      per-pixel selection would only add sub-pixel noise). Otherwise (motion boundary) it, the 3x3 cell vectors and
//      the zero vector are scored by the photometric error of a 5-tap cross on the blurred luma,
//        e = mean |(L_curr(x + d) - m_curr) - (L_prev(x + d + v) - m_prev)| + 0.5 |m_curr - m_prev|
//      plus 0.01 x distance to the cell and 0.03 x (1 - cell confidence); the best wins. (Same principle as the
//      generator's interpolation shader, re-implemented for the curr -> prev direction.) This snaps the cell field to
//      motion boundaries at pixel level instead of smearing it across them (halos).
//   3. Visibility: the content is visible in the previous frame if the prev -> curr field at the landing point points
//      back: vis = exp(-0.5 (|F01(x + v) + v| / tau)^2), tau = gP3.x + gP3.y |v|; landing outside the frame -> 0.
//   4. Confidence = cell confidence x vis x (1 - smoothstep(gP1.z, gP1.w, e)), e = the chosen vector's 5-tap error.
//   4b. |v| < 0.02 frame px -> 0 (exact history copy for static content); unchanged input (5-tap blurred luma equal
//       to the previous frame's within 2e-4) -> 0 (development flag 1024 disables the latter).
//   5. Static HUD (mask, if enabled): v -> 0 and confidence -> 1 by the mask value (zero motion: accumulate).
//   No valid pair / reset / scene cut: v = 0, confidence 0.
#include "upscale/alsr_common.hlsli"

struct VsOut
{
    float4 pos : SV_Position;
    float2 uv : TEXCOORD0;
};

Texture2D<float4> gWorkCurr : register(t0);
Texture2D<float4> gWorkPrev : register(t1);
Texture2DArray<float4> gFlow : register(t2);
Texture2D<float> gHud : register(t3);
Buffer<uint> gStats : register(t4);
Texture2D<float4> gCells : register(t5);
Texture2D<float> gRef : register(t6); // registration reference from the previous history (alsr_refluma)
Texture2D<float4> gDepthCur : register(t7);
Texture2D<float4> gDepthPrev : register(t8);

float LPrev(float2 pos)
{
    return (gU1.w & 8u) != 0 ? gWorkPrev.SampleLevel(gLinear, pos * gIn.zw, 0).a : gRef.SampleLevel(gLinear, pos * gIn.zw, 0);
}

#ifdef ALSR_PIXEL_REFINE
#include "upscale/alsr_pixel_refine.hlsli"
#endif

int2 CellClamp(int2 c) { return clamp(c, int2(0, 0), int2(gCell.xy) - 1); }

struct PsOut
{
    float4 motion : SV_Target0;
    float2 layer : SV_Target1;
    float4 historyMotion : SV_Target2;
};

// Overlay layer (development flag 2048 disables it): r = 1 on static-overlay pixels (mask >= 0.5), g = 1 on the
// boundary ring = pixels whose 5x5 neighbourhood holds both overlay and non-overlay pixels (anti-aliased / partially
// covered glyph edges, and the background within 2 px of a glyph). Downstream passes keep the two layers apart:
// the ring takes the single-frame reconstruction (no history, no back-projection), so outside the ring every 3x3
// hull, motion tap and residual footprint lies inside one layer.
// r = 0.5 marks a background pixel with an overlay pixel among its 8 neighbours: with anti-aliased input it is
// partially covered by the overlay (its colour mixes both layers), so the background side of LayerCubic does not
// use it. (Consumers test r > 0.75 for "overlay", r < 0.25 for "clean background".)
float2 Layer(int2 px)
{
    if (gU0.y == 0 || (gU1.w & 2048u) != 0) return float2(0, 0);
    // OvlStrength(e) >= 0.5 <=> e >= 128 / 255 (smoothstep is symmetric about its midpoint; e is an R8 level).
    // (Gather variants were measured slower on the RTX 5060 in Stage 3.)
    // Nine bilinear fetches touch every texel of the 5x5 window. If they are all zero no texel reaches the threshold,
    // and the result is (0, 0) without the 25 loads. Most of the frame has no overlay.
    float evidence = 0;
    [unroll] for (int e9 = 0; e9 < 9; ++e9)
        evidence += gHud.SampleLevel(gLinear, (float2(px) + 0.5 + float2(e9 % 3 - 1, e9 / 3 - 1) * 1.5) * gIn.zw, 0);
    [branch] if (evidence == 0.0) return float2(0, 0);
    const int2 inMax = int2(gIn.xy) - 1;
    float anyO = 0, anyB = 0, adj = 0;
    [unroll] for (int k = 0; k < 25; ++k) {
        const int2 o = int2(k % 5 - 2, k / 5 - 2);
        const float h = gHud.Load(int3(clamp(px + o, int2(0, 0), inMax), 0)) >= 127.5 / 255.0 ? 1.0 : 0.0;
        anyO = max(anyO, h);
        anyB = max(anyB, 1.0 - h);
        if (all(abs(o) <= 1)) adj = max(adj, h);
    }
    const bool self = gHud.Load(int3(px, 0)) >= 127.5 / 255.0;
    return float2(self ? 1.0 : 0.5 * adj, anyO * anyB);
}

PsOut Out(float4 m, float2 l)
{
    PsOut o;
    o.motion = m;
    o.layer = l;
    o.historyMotion = m;
    return o;
}

PsOut main(VsOut i)
{
    const int2 px = int2(i.pos.xy);
    if (gU0.x == 0) return Out(float4(0, 0, 0, 1), float2(0, 0));
    if (gU1.y != 0 && gStats[gU1.x] != 0) return Out(float4(0, 0, 0, 1), float2(0, 0)); // scene cut: no history

    const float2 x = i.pos.xy;
    const int2 inMax = int2(gIn.xy) - 1;
    static const float2 kTap[5] = {float2(0, 0), float2(-1, 0), float2(1, 0), float2(0, -1), float2(0, 1)};
    float yc[5];
    float mc = 0;
    [unroll] for (int k = 0; k < 5; ++k) {
        yc[k] = gWorkCurr.Load(int3(clamp(px + int2(kTap[k]), int2(0, 0), inMax), 0)).a;
        mc += yc[k];
    }
    mc *= 0.2;

    const float2 cellF = x * gCell.w - 0.5;
    const int2 c0 = int2(floor(cellF));
    const float2 cf = cellF - float2(c0);
    const int2 center = int2(round(cellF));
    const int2 base = center - 1;
    // The 2x2 cells around cellF are always part of the 3x3 neighbourhood of its nearest cell: every cell is fetched
    // once (the texture is RGBA32F) and the four corners are selected from the nine.
    float4 cells[9];
    [unroll] for (int c9 = 0; c9 < 9; ++c9) cells[c9] = gCells.Load(int3(CellClamp(base + int2(c9 % 3, c9 / 3)), 0));
    const bool2 right = c0 > base;
    const float4 r0a = right.y ? cells[3] : cells[0], r0b = right.y ? cells[4] : cells[1], r0c = right.y ? cells[5] : cells[2];
    const float4 r1a = right.y ? cells[6] : cells[3], r1b = right.y ? cells[7] : cells[4], r1c = right.y ? cells[8] : cells[5];
    const float4 f00 = right.x ? r0b : r0a, f10 = right.x ? r0c : r0b;
    const float4 f01 = right.x ? r1b : r1a, f11 = right.x ? r1c : r1b;
    const float4 fBil = lerp(lerp(f00, f10, cf.x), lerp(f01, f11, cf.x), cf.y);

    float spread = 0;
#ifdef ALSR_AFFINE_MOTION
    float2 sum = 0, sumX = 0, sumY = 0;
    float sumSquares = 0;
    float minConfidence = 1.0;
#endif
    [unroll] for (int s = 0; s < 9; ++s) {
        const int2 coord = int2(s % 3, s / 3);
        const float4 sampleValue = cells[s];
        const float2 delta = sampleValue.xy - fBil.xy;
        spread = max(spread, length(delta));
#ifdef ALSR_AFFINE_MOTION
        const float2 offset = float2(coord - 1);
        sum += delta;
        sumX += delta * offset.x;
        sumY += delta * offset.y;
        sumSquares += dot(delta, delta);
        minConfidence = min(minConfidence, sampleValue.z);
#endif
    }

    float4 predicted = fBil;
    bool affine = false;
#ifdef ALSR_AFFINE_MOTION
    // On the symmetric 3x3 grid, the constant, x and y columns are orthogonal.
    // Fit displacements relative to the bilinear prediction to keep the error calculation
    // stable at large translations. The remaining variance estimates model mismatch.
    const float2 average = sum / 9.0;
    const float2 gradX = sumX / 6.0, gradY = sumY / 6.0;
    const float gradients = dot(gradX, gradX) + dot(gradY, gradY);
    const float variance = max(0.0, sumSquares - 9.0 * dot(average, average) - 6.0 * gradients) / 9.0;
    const bool interior = all(base >= 0) && all(center + 1 < int2(gCell.xy));
    affine = interior && minConfidence > 0.35 && gradients >= 0.01 && gradients < 6.25 &&
             variance < min(0.075, 0.045 * gradients);
    if (affine) {
        const float2 d = cellF - float2(center);
        predicted.xy = fBil.xy + average + gradX * d.x + gradY * d.y;
    }
#endif
    const bool select = (!affine && spread >= gP3.z) || (gU1.w & 4u) != 0; // flag 4: always select
    float4 best = predicted;
    float bestErr = 0, bestScore = 1e9;
    [loop] for (int n = 0; n < (select ? 11 : 1); ++n) {
        float4 f;
        float dist = 0.0;
        if (n == 0) {
            f = predicted;
        } else if (n < 10) {
            const int2 c = CellClamp(base + int2(uint(n - 1) % 3u, uint(n - 1) / 3u));
            f = gCells.Load(int3(c, 0));
            dist = length(cellF - float2(c));
        } else {
            f = float4(0, 0, 0.5, 0); // zero-motion candidate (static content inside a moving cell)
            dist = 1.0;
        }
        // The match error is never negative, so a candidate whose penalties alone reach the best score cannot win:
        // skip its samples (same result).
        [branch] if (0.01 * dist + 0.03 * (1.0 - f.z) < bestScore) {
            float yp[5];
            float mp = 0;
            [unroll] for (int k2 = 0; k2 < 5; ++k2) {
                yp[k2] = LPrev(x + kTap[k2] + f.xy);
                mp += yp[k2];
            }
            mp *= 0.2;
            float e = 0;
            [unroll] for (int k3 = 0; k3 < 5; ++k3) e += abs(yc[k3] - mc - (yp[k3] - mp));
            e = e * 0.2 + 0.5 * abs(mc - mp);
            const float score = e + 0.01 * dist + 0.03 * (1.0 - f.z);
            if (score < bestScore) {
                best = f;
                bestErr = e;
                bestScore = score;
            }
        }
    }

#ifdef ALSR_PIXEL_REFINE
    [branch] if ((select || affine) && best.z > 0.45 && bestErr > 0.008 && bestErr < 0.12 &&
                 dot(best.xy, best.xy) > 0.0225) {
        RefinePixel(x, yc, mc, best, bestErr);
    }
#endif
    const float2 v = best.xy;
    const float2 land = x + v;
    float vis = 0.0;
    if (all(land >= 0.0) && all(land <= gIn.xy)) {
        const int2 lc = CellClamp(int2(floor(land * gCell.w)));
        const float2 back = gFlow.Load(int4(lc, 0, 0)).xy;
        const float tau = gP3.x + gP3.y * length(v);
        const float ev = length(back + v) / tau;
        vis = exp(-0.5 * ev * ev);
    }
    float conf = saturate(best.z) * vis * (1.0 - smoothstep(gP1.z, gP1.w, bestErr));
    // Sub-0.02 px vectors are snapped to zero: a static scene must reproject as an exact copy (no resampling), and
    // estimation noise of that size is below what accumulation can use. (Measured: without the snap a few pixels of a
    // static scene kept changing by up to 3 levels on the Radeon iGPU.)
    float2 vo = length(v) < 0.02 ? float2(0, 0) : v;
    [branch] if ((gU1.w & 1024u) == 0 && any(vo != 0.0)) {
        // Unchanged input: where the 5-tap blurred luma equals the previous FRAME's (not the history reference's)
        // within 2e-4 (0.05 of an 8-bit level), nothing moved; v = 0 exactly. Needed because at non-integer scales the
        // registration reference (resampled history) differs slightly from the frame it came from and Lucas-Kanade
        // turns that into a few hundredths of a pixel of false motion on static content (tbench static 1.5x).
        float e0 = 0;
        [unroll] for (int k4 = 0; k4 < 5; ++k4)
            e0 += abs(yc[k4] - gWorkPrev.Load(int3(clamp(px + int2(kTap[k4]), int2(0, 0), inMax), 0)).a);
        if (e0 * 0.2 < 2e-4) vo = float2(0, 0);
    }
    if (gU0.y != 0) {
        const float h = OvlStrength(gHud.Load(int3(px, 0)));
        vo *= 1.0 - h;
        conf = lerp(conf, 1.0, h);
    }
    PsOut o = Out(float4(vo, conf, bestErr), Layer(px));
    [branch] if (gP8.w < 0.0 && conf > 0.0) {
        // Relative depth is a capture-grid guide. Sample at the same motion precision
        // as the source-resolution field that history reprojection will read.
        const float2 prev = x + f16tof32(f32tof16(vo));
        const float2 gridPerPixel = gIn.zw * gP8.xy;
        const float4 current = gDepthCur.SampleLevel(gPoint, x * gridPerPixel, 0);
        const float4 previous = gDepthPrev.SampleLevel(gPoint, prev * gridPerPixel, 0);
        const float confidence = min(current.y, previous.y);
        o.historyMotion.z = f16tof32(f32tof16(conf)) * (1.0 - smoothstep(0.45, 0.85, confidence) *
            smoothstep(gP8.z, 2.0 * gP8.z, previous.x - current.x));
    }
    return o;
}
