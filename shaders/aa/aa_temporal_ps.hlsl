// Resolve the spatial result against the previous resolved real frame. The current pair's motion and cut flag
// are produced by the estimator before this pass. Generated frames bypass this shader.
#include "aa/aa_common.hlsli"

Texture2D<float4> historyTex : register(t3);
Texture2DArray<float4> motionTex : register(t4);
Buffer<uint> motionStats : register(t5);
Texture2D<float> staticMaskTex : register(t6);

float3 ClampToNeighbourhood(float3 history, float3 current, int2 p)
{
    const float3 cE = AaLoad(p + int2(1, 0));
    const float3 cW = AaLoad(p + int2(-1, 0));
    const float3 cS = AaLoad(p + int2(0, 1));
    const float3 cN = AaLoad(p + int2(0, -1));
    float3 lo = min(current, min(min(cE, cW), min(cS, cN)));
    float3 hi = max(current, max(max(cE, cW), max(cS, cN)));
    return clamp(history, lo, hi);
}

// Compare a five-tap cross. Every candidate uses the same current-frame taps.
float MatchError(float2 previous, float centre, float4 neighbours)
{
    const float2 uv = previous * aaTexelSize;
    const float oldCentre = AaLuma(historyTex.SampleLevel(linearClamp, uv, 0).rgb);
    const float4 oldNeighbours = float4(
        AaLuma(historyTex.SampleLevel(linearClamp, uv, 0, int2(1, 0)).rgb),
        AaLuma(historyTex.SampleLevel(linearClamp, uv, 0, int2(-1, 0)).rgb),
        AaLuma(historyTex.SampleLevel(linearClamp, uv, 0, int2(0, 1)).rgb),
        AaLuma(historyTex.SampleLevel(linearClamp, uv, 0, int2(0, -1)).rgb));
    return abs(centre - oldCentre) + dot(abs(neighbours - oldNeighbours), 1.0);
}

float2 RefineMotion(int2 p, float3 current, float2 base, out bool refined)
{
    const float2 origin = float2(p) + 0.5;
    const float centre = AaLuma(current);
    const float4 neighbours = float4(AaLuma(AaLoad(p + int2(1, 0))), AaLuma(AaLoad(p + int2(-1, 0))),
                                     AaLuma(AaLoad(p + int2(0, 1))), AaLuma(AaLoad(p + int2(0, -1))));
    const float baseErr = MatchError(origin + base, centre, neighbours);
    // A correct cell vector already matches the history: do not pay for the eight-candidate search. The 0.06 threshold
    // is five luma sums (about 3/255 per tap), well below a one-texel miss on a real edge.
    if (baseErr < 0.06)
    {
        refined = false;
        return base;
    }
    float bestErr = baseErr;
    float2 best = base;
    const float2 candidates[4] =
    {
        base + float2(-1, 0), base + float2(1, 0), base + float2(0, -1), base + float2(0, 1)
    };
    [unroll]
    for (int k = 0; k < 4; ++k)
    {
        const float err = MatchError(origin + candidates[k], centre, neighbours);
        if (err < bestErr)
        {
            bestErr = err;
            best = candidates[k];
        }
    }
    refined = bestErr + 0.03 < baseErr;
    return refined ? best : base;
}

float MaxChannel(float3 v)
{
    return max(v.r, max(v.g, v.b));
}

float4 main(AaVsOut i) : SV_Target
{
    const int2 p = int2(i.pos.xy);
    const float4 current = srcTex.Load(int3(p, 0));
    if (!AaInsideContent(p) || motionStats[aaSceneCutIndex] != 0u) return current;
    if (aaDebug == 3 && i.pos.x < aaContentOrigin.x + aaContentSize.x * 0.5) return current;

    const float2 t = (i.pos.xy - aaContentOrigin) / aaContentSize;
    const int2 cell = min(int2(t * aaMotionCellsPerContent), int2(aaMotionCells) - 1);
    // Slice 1 maps newest to previous, in pixels of the image fed to the estimator.
    const float4 motion = motionTex.Load(int4(cell, 1, 0));
    const float confidence = saturate(motion.z);
    float weight = aaHistoryWeight * confidence * (1.0 - saturate(motion.w));
    [branch]
    if (aaDebug != 4 && (weight <= 0.0 ||
        (aaProtectHud != 0 && staticMaskTex.SampleLevel(pointClamp, t, 0) >= 0.5)))
        return current;

    const uint edge = edgeTex.Load(int3(p, 0));
    const bool onEdge = (edge & AA_EDGE_THIN) != 0u ||
        ((edge & (AA_EDGE_V | AA_EDGE_H)) != 0u && confidence < 0.5);
    float2 offset = motion.xy * aaMotionScale;
    bool refined = false;
    // Keep all refinement taps and their one-pixel search inside the visible picture.
    const float2 prior = i.pos.xy + offset;
    const float2 lo = aaContentOrigin + 2.5;
    const float2 hi = aaContentOrigin + aaContentSize - 2.5;
    [branch]
    if (onEdge && confidence > 0.35 && all(prior >= lo) && all(prior <= hi))
        offset = RefineMotion(p, current.rgb, offset, refined);
    if (aaDebug == 4)
        return float4(refined ? 1.0 : 0.0, onEdge ? 0.5 : 0.0, confidence, 1.0);

    const float2 previous = i.pos.xy + offset;
    if (any(previous < aaContentOrigin + 0.5) || any(previous > aaContentOrigin + aaContentSize - 0.5))
        return current;

    const float3 history = historyTex.SampleLevel(linearClamp, previous * aaTexelSize, 0).rgb;
    // Reject history on disocclusions and thin features whose motion differs from the local cell.
    const float centre = MaxChannel(abs(history - current.rgb));
    weight *= saturate(1.0 - centre * 8.0);
    [branch]
    if (weight <= 0.0 || centre == 0.0) return current;

    const float3 clamped = ClampToNeighbourhood(history, current.rgb, p);
    weight *= saturate(1.0 - MaxChannel(abs(history - clamped)) * 8.0);
    return float4(lerp(current.rgb, clamped, weight), current.a);
}
