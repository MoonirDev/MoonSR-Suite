// Anti-aliasing pass 4: temporal resolve. Owner: shader-engineer. Contract and design: documentation/research/
// aa_temporal.md.
//
// The spatial pass has already written the current frame to srcTex (t0). This pass reprojects the previous resolved
// frame with MoonSR's cell motion field (slice 1: newest -> previous), clamps it to the current 3x3 neighbourhood and
// blends. The clamp is the main anti-ghosting guard: when the reprojected colour is far outside what the current
// neighbourhood can contain, the history weight falls to zero and the pixel keeps the spatial result.
//
// T3a deliberately runs on real frames only. A generated frame has no true previous displayed frame for its phase, so
// the pass receives aaTemporalFlags bit 0 = 0 and returns the spatial result without touching the history.
//
// Scene cut: motionStats[aaSceneCutIndex] is written by the frame generator for the current pair. When it is non-zero,
// or the CPU fallback flag is set, the history is ignored. The C++ side clears the history for that frame.
//
// No jitter is available (the game owns its projection), so this tier stabilises motion; it does not supersample a
// still camera.
#include "aa/aa_common.hlsli"

Texture2D<float4> historyTex : register(t3);
Texture2DArray<float4> motionTex : register(t4);
Buffer<uint> motionStats : register(t5);
Texture2D<float> staticMaskTex : register(t6);
// edgeTex (t1) is declared in aa_common.hlsli; the temporal pass binds this frame's edge/stroke mask there.

// Neighbourhood clamp: the history must stay inside the current spatial result's 3x3 colour range. 3x3 is enough for
// a one-texel morphological result and keeps the pass at 10 texture loads.
float3 ClampToNeighbourhood(float3 history, int2 p)
{
    float3 lo = history;
    float3 hi = history;
    [unroll]
    for (int y = -1; y <= 1; ++y)
    {
        [unroll]
        for (int x = -1; x <= 1; ++x)
        {
            const float3 c = AaLoad(p + int2(x, y));
            lo = min(lo, c);
            hi = max(hi, c);
        }
    }
    return clamp(history, lo, hi);
}

// Luma of a history sample at q displaced by the candidate vector. The history is the previous accumulated image, so
// this is a colour match, not an optical-flow residual.
float HistoryLuma(int2 q, float2 offset)
{
    return AaLuma(historyTex.SampleLevel(linearClamp, (float2(q) + 0.5 + offset) * aaTexelSize, 0).rgb);
}

// Five-tap luma match around the current pixel. The centre plus the four direct neighbours is enough to reject a flat
// background match and to follow a one-pixel feature; nine of these are evaluated per edge pixel.
float MatchError(int2 p, float2 candidate)
{
    return
        abs(AaLuma(AaLoad(p)) - HistoryLuma(p, candidate)) +
        abs(AaLuma(AaLoad(p + int2(1, 0))) - HistoryLuma(p + int2(1, 0), candidate)) +
        abs(AaLuma(AaLoad(p + int2(-1, 0))) - HistoryLuma(p + int2(-1, 0), candidate)) +
        abs(AaLuma(AaLoad(p + int2(0, 1))) - HistoryLuma(p + int2(0, 1), candidate)) +
        abs(AaLuma(AaLoad(p + int2(0, -1))) - HistoryLuma(p + int2(0, -1), candidate));
}

// T3c: edge-only per-pixel refinement. The cell field is one vector per 8x8 block; a one-pixel railing that moves at a
// different speed can be off by a texel. Search the 3x3 integer candidates around the cell vector and accept the best
// only if it reduces the five-tap luma error. Everything else keeps the cell vector, so flat regions pay one branch.
float2 RefineMotion(int2 p, float2 base, out bool refined)
{
    const float baseErr = MatchError(p, base);
    // A correct cell vector already matches the history: do not pay for the eight-candidate search. The 0.06 threshold
    // is five luma sums (about 3/255 per tap), well below a one-texel miss on a real edge.
    if (baseErr < 0.06)
    {
        refined = false;
        return base;
    }
    float bestErr = baseErr;
    float2 best = base;
    [unroll]
    for (int y = -1; y <= 1; ++y)
    {
        [unroll]
        for (int x = -1; x <= 1; ++x)
        {
            if (x == 0 && y == 0) continue;
            const float2 candidate = base + float2(x, y);
            const float err = MatchError(p, candidate);
            if (err < bestErr)
            {
                bestErr = err;
                best = candidate;
            }
        }
    }
    refined = bestErr + 0.03 < baseErr;
    return refined ? best : base;
}

float4 main(AaVsOut i) : SV_Target
{
    const int2 p = int2(i.pos.xy);
    const float3 current = AaLoad(p);
    if (!AaInsideContent(p)) return float4(current, 1.0); // letterbox: untouched

    const bool usable = (aaTemporalFlags & 1u) != 0u;
    if (!usable) return float4(current, 1.0);

    // Scene cut: the generator's GPU flag is same-frame; the CPU bit is a fallback when stats is unavailable.
    const bool cut = (aaTemporalFlags & 2u) != 0u || motionStats[aaSceneCutIndex] != 0u;
    if (cut) return float4(current, 1.0);

    // Motion cell for this output pixel. The field covers the game image uniformly, so normalised content coordinates
    // are valid at game and output resolution alike.
    const float2 t = (float2(p) + 0.5 - aaContentOrigin) / max(aaContentSize, float2(1.0, 1.0));
    const int2 cells = int2(aaMotionCells);
    if (any(t < 0.0) || any(t > 1.0) || cells.x <= 0 || cells.y <= 0) return float4(current, 1.0);
    const int2 cell = clamp(int2(t * float2(cells)), int2(0, 0), cells - 1);

    // Slice 1 is newest -> previous, in frame pixels: add it to the current pixel to land on the previous position.
    // Scale it to the resolution of this stage.
    const float4 m = motionTex.Load(int4(cell, 1, 0));
    float2 v = m.xy * aaMotionScale;
    const float confidence = saturate(m.z);
    const float residual = saturate(m.w);

    // T3c: refine only where the spatial edge mask (R/G edge or B thin-stroke flag) is active and the cell is
    // reasonably confident. Flat regions keep the cell vector and do not run the search.
    const float4 edge = edgeTex.Load(int3(clamp(p, AaContentLo(), AaContentHi()), 0));
    const bool onEdge = max(max(edge.r, edge.g), edge.b) > 0.5;
    bool refined = false;
    if (onEdge && confidence > 0.35)
        v = RefineMotion(p, v, refined);

    if (aaDebug == 4)
        return float4(refined ? 1.0 : 0.0, onEdge ? 0.5 : 0.0, confidence, 1.0);

    float3 history = historyTex.SampleLevel(linearClamp, (float2(p) + 0.5 + v) * aaTexelSize, 0).rgb;

    // How far the reprojected colour is from what this frame can contain. A large miss means the cell motion does not
    // describe this pixel (thin feature, occlusion, HUD); drop the history instead of smearing it.
    const float3 clamped = ClampToNeighbourhood(history, p);
    const float3 outside = abs(history - clamped);
    const float mismatch = max(outside.r, max(outside.g, outside.b));
    // A second, stricter guard for thin features: a one-texel stem or railing carries little of its colour in a 3x3
    // range, so the box clamp alone can accept a background history value. A large difference from the centre pixel
    // is exactly the ghosting case; drop it.
    const float3 centreMiss = abs(history - current);
    const float centre = max(centreMiss.r, max(centreMiss.g, centreMiss.b));

    float w = aaHistoryWeight * confidence * (1.0 - residual);
    w *= saturate(1.0 - mismatch * 8.0);
    w *= saturate(1.0 - centre * 8.0);

    // Static overlay: the generator's mask is full-resolution and aligned with the game image. Point sampling keeps a
    // one-pixel protection line from being diluted by the filter, at both game and output resolution.
    const float mask = staticMaskTex.SampleLevel(pointClamp, t, 0).r;
    const float protect = step(0.5, mask) * (float)aaProtectHud;
    w *= 1.0 - saturate(protect);

    return float4(lerp(current, clamped, saturate(w)), 1.0);
}
