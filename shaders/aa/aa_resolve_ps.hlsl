// Anti-aliasing pass 2: sub-pixel coverage and neighbourhood resolve. Owner: shader-engineer.
//
// For each pixel and each of its four edges, walk along the edge until the run ends or a crossing edge turns the
// staircase. The pixel gets a coverage weight only when it sits at one end of a run: weight = 0.5 / runLength. That is
// the area of the triangle cut off by a straight line that approximates the staircase over the run (a 45-degree step
// has run length 1 and weight 0.5; a 26.6-degree step has length 2 and weight 0.25). The middle of a straight run gets
// nothing: a long axis-aligned edge or a text stem is already resolved by the pixel grid.
//
// Work out the local coverage, then immediately blend towards the strongest neighbour.
//
// Written from the published description of MLAA (Reshetov, Intel, 2009) and SMAA (Jimenez et al., 2011). No
// third-party shader code was copied.
#include "aa/aa_common.hlsli"

#ifndef AA_DIRECTIONAL
#define AA_DIRECTIONAL 0
#endif

uint Edges(int2 p)
{
    return edgeTex.Load(int3(clamp(p, AaContentLo(), AaContentHi()), 0));
}

#if AA_DIRECTIONAL
// A shallow staircase can look diagonal at a single corner. Gate it only when the diagonal continues
// on both sides, so isolated corners still get the usual shallow-edge coverage.
bool ContinuesDiagonal(int2 p, uint centre)
{
    if ((centre & AA_EDGE_DIAGONAL) == 0u) return false;
    return ((Edges(p + int2(-2, -2)) & Edges(p + int2(2, 2))) & AA_EDGE_DIAGONAL) != 0u ||
           ((Edges(p + int2(-2, 2)) & Edges(p + int2(2, -2))) & AA_EDGE_DIAGONAL) != 0u;
}
#endif

// Distance, in edge pixels, from the pixel that OWNS the edge to the end of the horizontal run in `dir`
// (+1 right, -1 left). 0 means the run ends at that pixel. A crossing vertical edge ends the run where it is found.
int HorizontalRun(int2 anchor, int dir, int maxSteps)
{
    int d = 0;
    [loop]
    for (int k = 1; k <= maxSteps; ++k)
    {
        const int2 q = anchor + int2(dir * k, 0);
        if (!AaInsideContent(q)) break;
        const uint edges = edgeTex.Load(int3(q, 0));
        if ((edges & AA_EDGE_H) == 0u) break;
        d = k;
        if (((edges | Edges(q + int2(1, 0))) & AA_EDGE_V) != 0u) break;
    }
    return d;
}

int VerticalRun(int2 anchor, int dir, int maxSteps)
{
    int d = 0;
    [loop]
    for (int k = 1; k <= maxSteps; ++k)
    {
        const int2 q = anchor + int2(0, dir * k);
        if (!AaInsideContent(q)) break;
        const uint edges = edgeTex.Load(int3(q, 0));
        if ((edges & AA_EDGE_V) == 0u) break;
        d = k;
        if (((edges | Edges(q + int2(0, 1))) & AA_EDGE_H) != 0u) break;
    }
    return d;
}

// Drop coverage on a thin feature when the sample beyond either side matches the opposite side.
bool IsThin(int2 first, int2 second, int2 axis)
{
    const float a = AaLuma(AaLoad(first));
    const float b = AaLuma(AaLoad(second));
    const float contrast = abs(a - b);
    const float before = AaLuma(AaLoad(first - axis));
    const float after = AaLuma(AaLoad(second + axis));
    return contrast > 0.0 && min(abs(after - a), abs(before - b)) < 0.25 * contrast;
}

float HorizontalWeight(int2 anchor, int maxSteps, bool protect, bool skipDiagonal)
{
    const int2 left = anchor - int2(1, 0);
    const int2 right = anchor + int2(1, 0);
    const bool hasLeft = AaInsideContent(left) && (Edges(left) & AA_EDGE_H) != 0u;
    const bool hasRight = AaInsideContent(right) && (Edges(right) & AA_EDGE_H) != 0u;
    if (hasLeft && hasRight) return 0.0;
    const int len = 1 + (hasLeft ? HorizontalRun(anchor, -1, maxSteps)
                        : hasRight ? HorizontalRun(anchor, 1, maxSteps) : 0);
    if (len == 1 && skipDiagonal) return 0.0;
    if (protect && IsThin(anchor - int2(0, 1), anchor, int2(0, 1))) return 0.0;
    return 0.5 * rsqrt(float(len));
}

float VerticalWeight(int2 anchor, int maxSteps, bool protect, bool skipDiagonal)
{
    const int2 top = anchor - int2(0, 1);
    const int2 bottom = anchor + int2(0, 1);
    const bool hasTop = AaInsideContent(top) && (Edges(top) & AA_EDGE_V) != 0u;
    const bool hasBottom = AaInsideContent(bottom) && (Edges(bottom) & AA_EDGE_V) != 0u;
    if (hasTop && hasBottom) return 0.0;
    const int len = 1 + (hasTop ? VerticalRun(anchor, -1, maxSteps)
                        : hasBottom ? VerticalRun(anchor, 1, maxSteps) : 0);
    if (len == 1 && skipDiagonal) return 0.0;
    if (protect && IsThin(anchor - int2(1, 0), anchor, int2(1, 0))) return 0.0;
    return 0.5 * rsqrt(float(len));
}

float4 main(AaVsOut i) : SV_Target
{
    const int2 p = int2(i.pos.xy);
    const float4 original = srcTex.Load(int3(p, 0));
    if (!AaInsideContent(p)) return original;

    const uint centre = edgeTex.Load(int3(p, 0));
    if (aaDebug == 1)
        return float4((centre & AA_EDGE_V) != 0u, (centre & AA_EDGE_H) != 0u, 0.0, 1.0);
    const float4 noWeights = aaDebug == 2 ? float4(0.0, 0.0, 0.0, 1.0) : original;
    if (aaStrength <= 0.0) return noWeights;
    if (aaDebug == 3 && i.pos.x < aaContentOrigin.x + aaContentSize.x * 0.5)
        return original;

    const int2 south = p + int2(0, 1), east = p + int2(1, 0);
    const uint below = Edges(south);
    const uint beside = Edges(east);
    const bool northEdge = (centre & AA_EDGE_H) != 0u;
    const bool southEdge = (below & AA_EDGE_H) != 0u && AaInsideContent(south);
    const bool westEdge = (centre & AA_EDGE_V) != 0u;
    const bool eastEdge = (beside & AA_EDGE_V) != 0u && AaInsideContent(east);
    [branch]
    if (!northEdge && !southEdge && !westEdge && !eastEdge) return noWeights;

    const bool protect = aaProtectText != 0 || aaProtectHud != 0;
    if (protect && ((centre | below | beside | Edges(p - int2(0, 1)) | Edges(p - int2(1, 0))) & AA_EDGE_THIN) != 0u)
        return noWeights;

    bool skipDiagonal = false;
#if AA_DIRECTIONAL
    // Choose the north-facing side of a corner on either diagonal slope.
    skipDiagonal = !(northEdge && (westEdge || eastEdge)) && ContinuesDiagonal(p, centre);
#endif

    const int steps = AaSearchSteps();
    const float wN = northEdge ? HorizontalWeight(p, steps, protect, skipDiagonal) : 0.0;
    const float wS = southEdge ? HorizontalWeight(south, steps, protect, skipDiagonal) : 0.0;
    const float wW = westEdge ? VerticalWeight(p, steps, protect, skipDiagonal) : 0.0;
    const float wE = eastEdge ? VerticalWeight(east, steps, protect, skipDiagonal) : 0.0;

    const float4 weights = float4(wN, wS, wW, wE) * aaStrength;
    const float weight = max(max(weights.x, weights.y), max(weights.z, weights.w));
    if (aaDebug == 2) return float4(weight, weight, weight, 1.0);
    if (weight <= 0.0) return original;

    int2 neighbour;
    if (weight == weights.x)      neighbour = int2(0, -1);
    else if (weight == weights.y) neighbour = int2(0, 1);
    else if (weight == weights.z) neighbour = int2(-1, 0);
    else                          neighbour = int2(1, 0);
    return float4(lerp(original.rgb, AaLoad(p + neighbour), weight), original.a);
}
