// Resolve the spatial result against the previous resolved real frame. The current pair's motion and cut flag
// are produced by the estimator before this pass. Generated frames bypass this shader.
#include "aa/aa_common.hlsli"

Texture2D<float4> historyTex : register(t3);
Texture2DArray<float4> motionTex : register(t4);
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

float MaxChannel(float3 v)
{
    return max(v.r, max(v.g, v.b));
}

bool MatchesFlanks(float centre, float history, float a, float b)
{
    // A sample beyond both halfway points is more consistent with the flanks than the stroke.
    const float2 delta = float2(a, b) - centre;
    const float shift = (history - centre) * 2.0;
    return (min(delta.x, delta.y) > 0.0 && shift >= max(delta.x, delta.y)) ||
           (max(delta.x, delta.y) < 0.0 && shift <= min(delta.x, delta.y));
}

bool HasColourFlanks(float3 centre, float3 a, float3 b)
{
    return min(MaxChannel(abs(a - centre)), MaxChannel(abs(b - centre))) >= 24.0 / 255.0 &&
           MaxChannel(abs(a - b)) <= 8.0 / 255.0;
}

float3 HistoryAt(float2 p)
{
    return historyTex.SampleLevel(linearClamp, p * aaTexelSize, 0).rgb;
}

bool ContainsPatch(float2 p)
{
    return all(p >= aaContentOrigin + 1.5) && all(p <= aaContentOrigin + aaContentSize - 1.5);
}

bool ContainsCurrentPatch(int2 p, int2 reach = int2(0, 0))
{
    // A symmetric reach can cover both support points in one check. Keep the one-pixel patch inset.
    return all(p - reach > AaContentLo()) && all(p + reach < AaContentHi());
}

static const int2 kCrossTaps[4] = {int2(-1, 0), int2(1, 0), int2(0, -1), int2(0, 1)};
static const int2 kSearchOffsets[13] = {
    int2(0, 0),
    int2(-1, 0), int2(1, 0), int2(-2, 0), int2(2, 0),
    int2(0, -1), int2(0, 1), int2(0, -2), int2(0, 2),
    int2(-1, -1), int2(-1, 1), int2(1, -1), int2(1, 1)
};
static const float kPatchCostLimit = 12.0 / 255.0;
static const float kMatchMargin = 3.0 / 255.0;
static const float kRidgePhaseMin = 1.0 / 16.0;

float PatchCost(float2 previous, float3 currentTaps[4], float centre)
{
    float sum = 2.0 * centre;
    [unroll]
    for (int k = 0; k < 4; ++k)
        sum += MaxChannel(abs(HistoryAt(previous + kCrossTaps[k]) - currentTaps[k]));
    return sum / 6.0;
}

uint ObliqueRidge(int2 p, float3 current, float3 currentTaps[4], bool trySteps)
{
    // RefineEdge has already checked the content bounds for all immediate taps.
    const float alongLimit = 8.0 / 255.0, acrossLimit = 24.0 / 255.0;
    const float west = MaxChannel(abs(currentTaps[0] - current));
    const float east = MaxChannel(abs(currentTaps[1] - current));
    const float north = MaxChannel(abs(currentTaps[2] - current));
    const float south = MaxChannel(abs(currentTaps[3] - current));
    uint ridge = 0u;
    [branch]
    if (min(min(west, east), min(north, south)) >= acrossLimit)
    {
        const float nw = MaxChannel(abs(srcTex.Load(int3(p + int2(-1, -1), 0)).rgb - current));
        const float se = MaxChannel(abs(srcTex.Load(int3(p + int2( 1,  1), 0)).rgb - current));
        const float ne = MaxChannel(abs(srcTex.Load(int3(p + int2( 1, -1), 0)).rgb - current));
        const float sw = MaxChannel(abs(srcTex.Load(int3(p + int2(-1,  1), 0)).rgb - current));
        const bool diagonal = (max(nw, se) <= alongLimit && min(ne, sw) >= acrossLimit) ||
                              (max(ne, sw) <= alongLimit && min(nw, se) >= acrossLimit);
        if (diagonal) ridge = AA_EDGE_DIAGONAL;
    }
    else if (trySteps)
    {
        // A one-pixel staircase continues straight on one side of a turn and diagonally on the other.
        const bool vertical = min(west, east) >= acrossLimit && min(north, south) <= alongLimit &&
                              max(north, south) >= acrossLimit;
        const bool horizontal = min(north, south) >= acrossLimit && min(west, east) <= alongLimit &&
                                max(west, east) >= acrossLimit;
        [branch]
        if (vertical || horizontal)
        {
            const int2 across = vertical ? int2(1, 0) : int2(0, 1);
            const int2 along = vertical ? int2(0, north <= alongLimit ? -1 : 1) : int2(west <= alongLimit ? -1 : 1, 0);
            const float a = MaxChannel(abs(srcTex.Load(int3(p - along - across, 0)).rgb - current));
            const float b = MaxChannel(abs(srcTex.Load(int3(p - along + across, 0)).rgb - current));
            const float c = MaxChannel(abs(srcTex.Load(int3(p + along - across, 0)).rgb - current));
            const float d = MaxChannel(abs(srcTex.Load(int3(p + along + across, 0)).rgb - current));
            const int2 repeat = (a <= alongLimit ? -across : across) - 2 * along;
            // Check the next stair in both directions before treating the pattern as a continuous ridge.
            [branch]
            if (min(a, b) <= alongLimit && max(a, b) >= acrossLimit && min(c, d) >= acrossLimit &&
                ContainsCurrentPatch(p, abs(repeat)))
            {
                const float u = MaxChannel(abs(srcTex.Load(int3(p - repeat, 0)).rgb - current));
                const float v = MaxChannel(abs(srcTex.Load(int3(p + repeat, 0)).rgb - current));
                bool repeats = max(u, v) <= alongLimit;
                // Adjacent runs can have different lengths. Extend the check only on the side that missed.
                [branch]
                if (min(u, v) <= alongLimit && max(u, v) >= acrossLimit)
                {
                    const bool missingBefore = u > alongLimit;
                    const int2 step = missingBefore ? along : -along;
                    const int2 third = p + (missingBefore ? -repeat : repeat) + step;
                    [branch]
                    if (ContainsCurrentPatch(third))
                    {
                        const float thirdError = MaxChannel(abs(srcTex.Load(int3(third, 0)).rgb - current));
                        repeats = thirdError <= alongLimit;
                        const int2 fourth = third + step;
                        [branch]
                        if (thirdError >= acrossLimit && ContainsCurrentPatch(fourth))
                            repeats = MaxChannel(abs(srcTex.Load(int3(fourth, 0)).rgb - current)) <= alongLimit;
                    }
                }
                if (repeats) ridge = vertical ? AA_EDGE_V : AA_EDGE_H;
            }
        }
        else
        {
            // A straight interior pixel can still be close enough to a staircase turn for the
            // fractional along-axis sample to mix two different cross patches.
            const bool verticalRun = min(west, east) >= acrossLimit && max(north, south) <= alongLimit;
            const bool horizontalRun = min(north, south) >= acrossLimit && max(west, east) <= alongLimit;
            [branch]
            if (verticalRun || horizontalRun)
            {
                const int2 across = verticalRun ? int2(1, 0) : int2(0, 1);
                const int2 along = 2 * across.yx;
                [branch]
                if (ContainsCurrentPatch(p, abs(along)))
                {
                    const float u = MaxChannel(abs(srcTex.Load(int3(p - along, 0)).rgb - current));
                    const float v = MaxChannel(abs(srcTex.Load(int3(p + along, 0)).rgb - current));
                    [branch]
                    if (min(u, v) <= alongLimit && max(u, v) >= acrossLimit)
                    {
                        const int2 turn = p + (u > alongLimit ? -along : along);
                        const float a = MaxChannel(abs(srcTex.Load(int3(turn - across, 0)).rgb - current));
                        const float b = MaxChannel(abs(srcTex.Load(int3(turn + across, 0)).rgb - current));
                        if (min(a, b) <= alongLimit && max(a, b) >= acrossLimit)
                            ridge = verticalRun ? AA_EDGE_V : AA_EDGE_H;
                    }
                }
            }
        }
    }
    return ridge;
}

struct EdgeMatch
{
    float cost;
    float secondCost;
    float3 history;
    float centre;
};

void SearchEdgeRow(float2 previous, float2 phaseShift, bool horizontal, int first, int count,
                   float3 current, float3 currentTaps[4], inout EdgeMatch match)
{
    const float2 minDelta = max(-2.0, aaContentOrigin + 1.5 - previous);
    const float2 maxDelta = min(2.0, aaContentOrigin + aaContentSize - 1.5 - previous);
    [loop]
    for (int k = first; k < count; ++k)
    {
        const int2 offset = horizontal ? kSearchOffsets[k].yx : kSearchOffsets[k];
        const float2 delta = offset - phaseShift;
        [branch]
        if (any(delta < minDelta) || any(delta > maxDelta)) continue;
        const float2 candidate = previous + delta;
        const float3 candidateHistory = HistoryAt(candidate);
        const float candidateCentre = MaxChannel(abs(candidateHistory - current));
        // The doubled centre contribution alone exceeds the maximum accepted patch cost plus the tie margin.
        [branch]
        if (candidateCentre > 3.0 * (kPatchCostLimit + kMatchMargin)) continue;
        const float cost = PatchCost(candidate, currentTaps, candidateCentre);
        if (cost < match.cost)
        {
            match.secondCost = match.cost;
            match.cost = cost;
            match.history = candidateHistory;
            match.centre = candidateCentre;
        }
        else
        {
            match.secondCost = min(match.secondCost, cost);
        }
    }
}

// A straight edge constrains motion across the edge. When the coarse patch misses a straight one-pixel ridge,
// test texel centres along its normal so fractional cell motion does not dilute the ridge into its background.
bool RefineEdge(int2 p, float2 previous, uint flags, float3 current,
                inout float3 history, inout float centre, out bool matchedRidge, out bool refined)
{
    refined = false;
    matchedRidge = false;
    if (!ContainsCurrentPatch(p)) return flags == 0u;
    // Bilinear reprojection can mix a narrow line with its background even
    // when the nearest texel already agrees exactly. Keep that current colour.
    [branch]
    if (all(historyTex.Load(int3(int2(previous), 0)).rgb == current)) return false;

    float3 currentTaps[4];
    [unroll]
    for (int tap = 0; tap < 4; ++tap)
        currentTaps[tap] = srcTex.Load(int3(p + kCrossTaps[tap], 0)).rgb;

    [branch]
    if (flags == 0u)
    {
        const bool vertical = HasColourFlanks(current, currentTaps[0], currentTaps[1]);
        const bool horizontal = HasColourFlanks(current, currentTaps[2], currentTaps[3]);
        if (!vertical && !horizontal) return true;
        flags = AA_EDGE_THIN | (vertical && horizontal ? AA_EDGE_DIAGONAL : vertical ? AA_EDGE_V : AA_EDGE_H);
    }

    float coarseCost = 1.0;
    [branch]
    if (centre <= 3.0 * (kPatchCostLimit + kMatchMargin) && ContainsPatch(previous))
        coarseCost = PatchCost(previous, currentTaps, centre);
    const uint edges = flags & (AA_EDGE_V | AA_EDGE_H | AA_EDGE_DIAGONAL);
    const bool thin = (flags & AA_EDGE_THIN) != 0;
    const bool cornerOrDiagonal = edges != AA_EDGE_V && edges != AA_EDGE_H;
    if (coarseCost <= 8.0 / 255.0 && centre <= 20.0 / 255.0)
    {
        if (!thin || cornerOrDiagonal) return true;
        const int across = edges == AA_EDGE_H ? 2 : 0;
        if (!MatchesFlanks(AaLuma(current), AaLuma(history), AaLuma(currentTaps[across]),
                           AaLuma(currentTaps[across + 1]))) return true;
    }

    const float2 phase = frac(previous) - 0.5;
    const bool fractionalAlong = abs(edges == AA_EDGE_H ? phase.x : phase.y) >= kRidgePhaseMin;
    // On a continuous ridge, shifts along its length can give several copies of the same match.
    // Constrain the search to one axis only after checking the shape of the current ridge.
    uint oblique = 0u;
    [branch]
    if (thin && (cornerOrDiagonal || fractionalAlong))
    {
        const uint ridge = ObliqueRidge(p, current, currentTaps, any(abs(phase) >= kRidgePhaseMin));
        if (cornerOrDiagonal || ridge == edges) oblique = ridge;
    }
    const bool horizontal = oblique == AA_EDGE_H || edges == AA_EDGE_H;
    const bool searchBoth = cornerOrDiagonal && oblique == 0u;

    // A fractional step along a diagonal ridge still blends with off-ridge texels. Test pixel centres in both
    // dimensions there. For an axis-aligned ridge only the coordinate across it needs correction.
    const float2 normal = horizontal ? float2(0, 1) : float2(1, 0);
    const float2 ridgePhase = oblique != 0u ? phase : phase * normal;
    const bool snap = thin && !searchBoth && any(abs(ridgePhase) >= kRidgePhaseMin);
    const float2 phaseShift = snap ? ridgePhase : float2(0, 0);
    EdgeMatch match = {coarseCost, 1.0, history, centre};
    SearchEdgeRow(previous, phaseShift, horizontal, snap ? 0 : 1, searchBoth ? 13 : 5, current, currentTaps, match);

    // Adjacent rows of a staircase have different cross patches. When the coarse
    // coordinate lies between them, include the other row in the same ambiguity check.
    const float alongPhase = horizontal ? phase.x : phase.y;
    [branch]
    if ((oblique == AA_EDGE_V || oblique == AA_EDGE_H) && abs(alongPhase) >= kRidgePhaseMin)
    {
        const float2 adjacent = normal.yx * (alongPhase < 0.0 ? -1.0 : 1.0);
        SearchEdgeRow(previous, phaseShift - adjacent, horizontal, 0, 5, current, currentTaps, match);
    }

    // A brightness change along a straight stroke can push an aligned patch past the
    // cheap acceptance threshold. Keep the cell only if it wins the search outright
    // and the stroke continues between two distinct flanks.
    if (match.cost > kPatchCostLimit || match.centre > 20.0 / 255.0 ||
        match.secondCost - match.cost < kMatchMargin) return false;
    if (match.cost == coarseCost)
    {
        if (!thin || cornerOrDiagonal || snap) return false;
        const int across = horizontal ? 2 : 0;
        const int along = 2 - across;
        if (max(MaxChannel(abs(currentTaps[along] - current)),
                MaxChannel(abs(currentTaps[along + 1] - current))) > 8.0 / 255.0 ||
            min(MaxChannel(abs(currentTaps[across] - current)),
                MaxChannel(abs(currentTaps[across + 1] - current))) < 48.0 / 255.0) return false;
    }
    refined = match.cost < coarseCost;
    history = match.history;
    centre = match.centre;
    matchedRidge = thin && !searchBoth;
    return true;
}

struct ResolveInput
{
    float4 pos : SV_Position;
    nointerpolation uint sceneCut : TEXCOORD1;
};

float4 Resolve(ResolveInput i)
{
    // The diagnostic view uses the single-target variant.
#if AA_WRITE_HISTORY
    const bool showRefinement = false;
#else
    const bool showRefinement = aaDebug == 4;
#endif
    const int2 p = int2(i.pos.xy);
    const float4 current = srcTex.Load(int3(p, 0));
    if (!AaInsideContent(p) || i.sceneCut != 0u) return current;
    if (aaDebug == 3 && i.pos.x < aaContentOrigin.x + aaContentSize.x * 0.5) return current;

    const float2 t = (i.pos.xy - aaContentOrigin) / aaContentSize;
    const int2 cell = min(int2(t * aaMotionCellsPerContent), int2(aaMotionCells) - 1);
    // Slice 1 maps newest to previous, in pixels of the image fed to the estimator.
    const float4 motion = motionTex.Load(int4(cell, 1, 0));
    const float2 previous = i.pos.xy + motion.xy * aaMotionScale;
    float weight = aaHistoryWeight * saturate(motion.z) * (1.0 - saturate(motion.w));
    [branch]
    if ((weight <= 0.0 && !showRefinement) || any(previous < aaContentOrigin + 0.5) ||
        any(previous > aaContentOrigin + aaContentSize - 0.5))
        return showRefinement ? float4(0, 0, saturate(motion.z), 1) : current;

    const uint flags = edgeTex.Load(int3(p, 0));
    const uint edges = flags & (AA_EDGE_V | AA_EDGE_H | AA_EDGE_DIAGONAL);
    float3 history = HistoryAt(previous);
    float centre = MaxChannel(abs(history - current.rgb));
    [branch]
    if (centre == 0.0 && !showRefinement) return current;
    [branch]
    if (aaUseHudMask != 0 && !showRefinement)
    {
        if (staticMaskTex.SampleLevel(pointClamp, t, 0) >= 0.5) return current;
    }

    bool matchedRidge = false, refined = false;
    [branch]
    if (centre > 3.0 / 255.0)
    {
        const bool colourMismatch = centre >= 24.0 / 255.0 && abs(AaLuma(history - current.rgb)) <= 5.0 / 255.0;
        [branch]
        if ((edges != 0 && (flags & AA_EDGE_THIN) != 0u) || colourMismatch)
        {
            if (!RefineEdge(p, previous, edges != 0 ? flags : 0u, current.rgb, history, centre, matchedRidge, refined) && !showRefinement)
                return current;
        }
    }
    if (showRefinement)
        return float4(refined ? 1.0 : 0.0, edges != 0 ? 0.5 : 0.0, saturate(motion.z), 1.0);

    // A validated thin ridge can retain history across a small brightness change. Use tighter colour agreement
    // elsewhere so that coarse flow cannot readily mix foreground history into newly visible background.
    weight *= saturate(1.0 - centre * (matchedRidge ? 8.0 : 12.0));
    [branch]
    if (weight <= 0.0 || centre == 0.0) return current;

    const float3 clamped = ClampToNeighbourhood(history, current.rgb, p);
    // Without a matched ridge, view an out-of-range history colour as weaker evidence.
    weight *= saturate(1.0 - MaxChannel(abs(history - clamped)) * (matchedRidge ? 8.0 : 32.0));
    return float4(lerp(current.rgb, clamped, weight), current.a);
}

#if AA_WRITE_HISTORY
struct ResolveTargets
{
    float4 color : SV_Target0;
    float4 history : SV_Target1;
};

ResolveTargets main(ResolveInput i)
{
    const float4 resolved = Resolve(i);
    ResolveTargets targets = {resolved, resolved};
    return targets;
}
#else
float4 main(ResolveInput i) : SV_Target
{
    return Resolve(i);
}
#endif
