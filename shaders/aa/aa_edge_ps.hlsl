// Anti-aliasing pass 1: edge detection and thin-stroke mask. Owner: shader-engineer.
//
// Writes RGBA8:
//   R = a vertical edge between this pixel and the one to its west,
//   G = a horizontal edge between this pixel and the one above it,
//   B = this pixel is a one-texel-wide stroke (text, railing, fine line),
//   A = this pixel's local step is diagonal (roughly 45 degrees).
//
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

float4 main(AaVsOut i) : SV_Target
{
    const int2 p = int2(i.pos.xy);
    if (!AaInsideContent(p)) return float4(0.0, 0.0, 0.0, 1.0);

    const float lM  = AaLuma(AaLoad(p));
    const float lW  = AaLuma(AaLoad(p + int2(-1,  0)));
    const float lN  = AaLuma(AaLoad(p + int2( 0, -1)));
    const float lE  = AaLuma(AaLoad(p + int2( 1,  0)));
    const float lS  = AaLuma(AaLoad(p + int2( 0,  1)));
    const float lWW = AaLuma(AaLoad(p + int2(-2,  0)));
    const float lNN = AaLuma(AaLoad(p + int2( 0, -2)));

    // Deltas across the two edges that meet at this pixel, and one texel further out. The maximum over the four
    // deltas is the local contrast used by the adaptation step.
    const float2 d0 = abs(float2(lM, lM) - float2(lW, lN));
    const float2 d1 = abs(float2(lM, lM) - float2(lE, lS));
    const float2 d2 = abs(float2(lW, lN) - float2(lWW, lNN));
    const float maxDelta = max(max(d0.x, d0.y), max(max(d1.x, d1.y), max(d2.x, d2.y)));

    const float localMax = max(lM, max(max(lW, lN), max(lE, lS)));
    const float threshold = max(aaEdgeThresholdMin, aaEdgeThreshold * localMax);

    float2 edges = step(threshold.xx, d0);
    // An edge is kept only if it is at least half the strongest local step: weak texture next to a silhouette is not
    // resolved by blending it, it only loses contrast.
    edges *= step(maxDelta.xx, 2.0 * d0);

    // One-texel stroke, in either axis. A 2 px feature does not match because its far neighbour is still the feature.
    const float cW = lW - lM, cE = lE - lM, cN = lN - lM, cS = lS - lM;
    const bool hThin = cW * cE > 0.0f && min(abs(cW), abs(cE)) > 0.25f * max(abs(cW), abs(cE)) &&
                       max(abs(cW), abs(cE)) > 0.02f;
    const bool vThin = cN * cS > 0.0f && min(abs(cN), abs(cS)) > 0.25f * max(abs(cN), abs(cS)) &&
                       max(abs(cN), abs(cS)) > 0.02f;

    // A channel: the local step is roughly diagonal (45 degrees), not near-horizontal/vertical. The directional tier
    // uses it to keep its corner gate away from shallow edges and rooflines. A central difference is enough.
    const float gx = lE - lW, gy = lS - lN;
    const float axis = max(abs(gx), abs(gy)) / (abs(gx) + abs(gy) + 1e-4f);
    const bool diagonal = axis < 0.80f;

    return float4(edges.x, edges.y, (hThin || vThin) ? 1.0 : 0.0, diagonal ? 1.0 : 0.0);
}
