// Anti-aliasing pass 1: edge detection and thin-stroke mask. Owner: shader-engineer.
//
// Packs west and north edges, thin strokes and diagonal steps into an R8_UINT mask.

// Only visible luminance steps become edges: the relative threshold plus an absolute floor for dark scenes, then a
// local-contrast adaptation (an edge must carry at least half the strongest delta in its 3x3 neighbourhood). The
// adaptation is the published SMAA improvement on plain MLAA: it stops a weak edge next to a strong one from being
// filtered, which is what keeps texture grain and soft shading out of the mask.
//
// The thin-stroke mask is computed here because this pass already has the four neighbours. It is sign-based: both
// neighbours on one axis must sit on the same side of the centre. That survives a textured background (a checker
// behind text) and does not fire on a straight half-plane edge, where one neighbour is on the centre's side. The
// weights pass dilates it by one texel and drops every coverage weight in the protected region, so a glyph cap or an
// arm/stem junction is protected as well as its straight sides.
//
// Written from the published description (Jimenez et al., "SMAA: Enhanced Subpixel Morphological Antialiasing", 2011;
// Reshetov, "Morphological Antialiasing", 2009). No third-party shader code was copied.
#include "aa/aa_common.hlsli"

uint main(AaVsOut i) : SV_Target
{
    const int2 p = int2(i.pos.xy);
    if (!AaInsideContent(p)) return 0u;

    const float lM  = AaLuma(AaLoad(p));
    const float lW  = AaLuma(AaLoad(p + int2(-1,  0)));
    const float lN  = AaLuma(AaLoad(p + int2( 0, -1)));
    const float lE  = AaLuma(AaLoad(p + int2( 1,  0)));
    const float lS  = AaLuma(AaLoad(p + int2( 0,  1)));
    const float localMax = max(lM, max(max(lW, lN), max(lE, lS)));
    const float threshold = max(aaEdgeThresholdMin, aaEdgeThreshold * localMax);
    const float2 d0 = abs(lM - float2(lW, lN));
    float2 edges = step(threshold.xx, d0) * float2(d0 > 0.0);
    // Read the outer taps only if a west or north edge clears the visible-contrast threshold.
    [branch]
    if (any(edges > 0.0))
    {
        const float lWW = AaLuma(AaLoad(p + int2(-2, 0)));
        const float lNN = AaLuma(AaLoad(p + int2(0, -2)));
        const float2 d1 = abs(lM - float2(lE, lS));
        const float2 d2 = abs(float2(lW, lN) - float2(lWW, lNN));
        const float maxDelta = max(max(d0.x, d0.y), max(max(d1.x, d1.y), max(d2.x, d2.y)));
        edges *= step(maxDelta.xx, 2.0 * d0);
    }

    // One-texel stroke, in either axis. A 2 px feature does not match because its far neighbour is still the feature.
    const float cW = lW - lM, cE = lE - lM, cN = lN - lM, cS = lS - lM;
    const bool hThin = cW * cE > 0.0f && min(abs(cW), abs(cE)) > 0.25f * max(abs(cW), abs(cE)) &&
                       max(abs(cW), abs(cE)) > 0.02f;
    const bool vThin = cN * cS > 0.0f && min(abs(cN), abs(cS)) > 0.25f * max(abs(cN), abs(cS)) &&
                       max(abs(cN), abs(cS)) > 0.02f;

    // A visible central difference in both directions identifies a diagonal step.
    const float2 gradient = abs(float2(lE - lW, lS - lN));
    const float strongest = max(gradient.x, gradient.y);
    const bool diagonal = strongest >= threshold && min(gradient.x, gradient.y) > 0.25f * strongest;

    return (edges.x > 0.0 ? AA_EDGE_V : 0u) | (edges.y > 0.0 ? AA_EDGE_H : 0u) |
           (hThin || vThin ? AA_EDGE_THIN : 0u) | (diagonal ? AA_EDGE_DIAGONAL : 0u);
}
