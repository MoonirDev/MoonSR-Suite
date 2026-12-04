// Anti-aliasing pass 2: sub-pixel coverage weights. Owner: shader-engineer.
//
// For each pixel and each of its four edges, walk along the edge until the run ends or a crossing edge turns the
// staircase. The pixel gets a coverage weight only when it sits at one end of a run: weight = 0.5 / runLength. That is
// the area of the triangle cut off by a straight line that approximates the staircase over the run (a 45-degree step
// has run length 1 and weight 0.5; a 26.6-degree step has length 2 and weight 0.25). The middle of a straight run gets
// nothing: a long axis-aligned edge or a text stem is already resolved by the pixel grid.
//
// Output (RGBA8): R = blend towards north, G = south, B = west, A = east.
//
// The Directional compile adds a one-texel 45-degree corner gate. It only fires when both crossing runs are one texel,
// so a shallow roofline step (one short run, one long run) keeps the spatial rule.
//
// Written from the published description of MLAA (Reshetov, Intel, 2009) and SMAA (Jimenez et al., 2011). No
// third-party shader code was copied.
#include "aa/aa_common.hlsli"

#ifndef AA_DIRECTIONAL
#define AA_DIRECTIONAL 0
#endif
#ifndef AA_SMAA_AREA
#define AA_SMAA_AREA 0
#endif

float EdgeH(int2 p)
{
    return (edgeTex.Load(int3(clamp(p, AaContentLo(), AaContentHi()), 0)) & AA_EDGE_H) != 0u;
}

float EdgeV(int2 p)
{
    return (edgeTex.Load(int3(clamp(p, AaContentLo(), AaContentHi()), 0)) & AA_EDGE_V) != 0u;
}

float ThinFlag(int2 p)
{
    return (edgeTex.Load(int3(clamp(p, AaContentLo(), AaContentHi()), 0)) & AA_EDGE_THIN) != 0u;
}

float DiagonalFlag(int2 p)
{
    return (edgeTex.Load(int3(clamp(p, AaContentLo(), AaContentHi()), 0)) & AA_EDGE_DIAGONAL) != 0u;
}

// Distance, in edge pixels, from the pixel that OWNS the edge to the end of the horizontal run in `dir`
// (+1 right, -1 left). 0 means the run ends at that pixel. A crossing vertical edge ends the run where it is found.
#if AA_SMAA_AREA
// `crossSide` is 0 when the run reaches the search limit, otherwise the geometric side of the crossing edge
// (-1 north/west, +1 south/east). The side selects the SMAA-style L/U/Z area pattern. This path is research-only.
int HorizontalRun(int2 anchor, int dir, int maxSteps, out int crossSide)
{
    crossSide = 0;
    int d = 0;
    [loop]
    for (int k = 1; k <= maxSteps; ++k)
    {
        const int2 q = anchor + int2(dir * k, 0);
        if (!AaInsideContent(q) || EdgeH(q) < 0.5) break;
        d = k;
        if (EdgeV(q) > 0.5) { crossSide = -1; break; }
        if (EdgeV(q + int2(1, 0)) > 0.5) { crossSide = 1; break; }
    }
    return d;
}

int VerticalRun(int2 anchor, int dir, int maxSteps, out int crossSide)
{
    crossSide = 0;
    int d = 0;
    [loop]
    for (int k = 1; k <= maxSteps; ++k)
    {
        const int2 q = anchor + int2(0, dir * k);
        if (!AaInsideContent(q) || EdgeV(q) < 0.5) break;
        d = k;
        if (EdgeH(q) > 0.5) { crossSide = -1; break; }
        if (EdgeH(q + int2(0, 1)) > 0.5) { crossSide = 1; break; }
    }
    return d;
}
#else
int HorizontalRun(int2 anchor, int dir, int maxSteps)
{
    int d = 0;
    [loop]
    for (int k = 1; k <= maxSteps; ++k)
    {
        const int2 q = anchor + int2(dir * k, 0);
        if (!AaInsideContent(q) || EdgeH(q) < 0.5) break;
        d = k;
        if (EdgeV(q) > 0.5 || EdgeV(q + int2(1, 0)) > 0.5) break;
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
        if (!AaInsideContent(q) || EdgeV(q) < 0.5) break;
        d = k;
        if (EdgeH(q) > 0.5 || EdgeH(q + int2(0, 1)) > 0.5) break;
    }
    return d;
}
#endif

// A true 45-degree corner needs both the horizontal and the vertical edge to be exactly one texel long. A shallow
// roofline also has one-texel steps, but its crossing run is long; gating it as a corner is what lost the roofline in
// the first Directional prototype. A neighbouring edge is the cheap test for a run longer than one: it is only
// evaluated for a one-texel run with the diagonal flag, so the cost is a few edge-texture loads.
bool EdgeHAt(int2 p) { return AaInsideContent(p) && EdgeH(p) > 0.5; }
bool EdgeVAt(int2 p) { return AaInsideContent(p) && EdgeV(p) > 0.5; }

bool OnePixelHorizontalEdge(int2 anchor)
{
    return EdgeHAt(anchor) && !EdgeHAt(anchor + int2(-1, 0)) && !EdgeHAt(anchor + int2(1, 0));
}

bool OnePixelVerticalEdge(int2 anchor)
{
    return EdgeVAt(anchor) && !EdgeVAt(anchor + int2(0, -1)) && !EdgeVAt(anchor + int2(0, 1));
}

bool True45Corner(int2 p)
{
    return EdgeHAt(p) && EdgeVAt(p) && DiagonalFlag(p) > 0.5 &&
           OnePixelHorizontalEdge(p) && OnePixelVerticalEdge(p);
}



#if AA_SMAA_AREA
// Area under the line p1 -> p2 for pixel x .. x+1. This is the orthogonal area primitive from the SMAA area
// construction (AreaTex.py), reduced to the unsigned magnitude used by this filter. It is only evaluated at the
// two end pixels of a run, not for every interior pixel.
float SmaaLineArea(float2 p1, float2 p2, int x)
{
    const float2 d = p2 - p1;
    if (abs(d.x) < 1e-5) return 0.0;
    const float x1 = float(x);
    const float x2 = x1 + 1.0;
    if (!((x1 >= p1.x && x1 < p2.x) || (x2 > p1.x && x2 <= p2.x))) return 0.0;
    const float y1 = p1.y + d.y * (x1 - p1.x) / d.x;
    const float y2 = p1.y + d.y * (x2 - p1.x) / d.x;
    if (abs(y1) < 1e-4 || abs(y2) < 1e-4 || (y1 < 0.0) == (y2 < 0.0))
        return abs((y1 + y2) * 0.5);
    // The line crosses y = 0 inside the pixel: the partial area is the two triangles at the crossing.
    const float xc = p1.x - p1.y * d.x / d.y;
    const float f = xc - floor(xc);
    const float a1 = (xc > p1.x) ? y1 * f * 0.5 : 0.0;
    const float a2 = (xc < p2.x) ? y2 * (1.0 - f) * 0.5 : 0.0;
    return abs(a1) + abs(a2);
}

// Orthogonal SMAA-style area at the current pixel. left/right are the distances to the two run ends. Pattern 1/2 is
// an L (one crossing), 3 is a U (both crossings on the same side), 6 is a Z (opposite sides). The U pattern uses the
// published small-run smoothing; L and Z use the line area directly. The one-texel 45-degree gate is separate.
float SmaaArea(int pattern, int left, int right)
{
    const float d = float(left + right + 1);
    float area = 0.0;
    if (pattern == 1)
        area = SmaaLineArea(float2(0.0, -0.5), float2(d * 0.5, 0.0), left);
    else if (pattern == 2)
        area = SmaaLineArea(float2(d * 0.5, 0.0), float2(d, -0.5), left);
    else if (pattern == 3)
    {
        const float a1 = SmaaLineArea(float2(0.0, -0.5), float2(d * 0.5, 0.0), left);
        const float a2 = SmaaLineArea(float2(d * 0.5, 0.0), float2(d, -0.5), left);
        const float p = saturate(d / 32.0);
        const float b1 = sqrt(saturate(a1) * 2.0) * 0.5;
        const float b2 = sqrt(saturate(a2) * 2.0) * 0.5;
        area = lerp(b1, a1, p) + lerp(b2, a2, p);
    }
    else if (pattern == 6)
        area = SmaaLineArea(float2(0.0, 0.5), float2(d, -0.5), left);
    return saturate(area);
}
#endif

// A one-pixel feature (a glyph stem, a railing, a thin highlight) has the background one texel beyond its far side.
// Blending the end of such a feature is the classic way a post-process AA destroys text and fine detail, so the
// weight is dropped while protection is on. Two-pixel features and wider are not matched: they are shapes, not
// strokes, and their staircases are what the filter exists to resolve.
bool ThinVertical(int2 left, int2 right, float contrast)
{
    const float lL = AaLuma(AaLoad(left));
    const float lR = AaLuma(AaLoad(right));
    const float lRR = AaLuma(AaLoad(right + int2(1, 0)));
    const float lLL = AaLuma(AaLoad(left + int2(-1, 0)));
    return abs(lRR - lL) < 0.25 * contrast || abs(lLL - lR) < 0.25 * contrast;
}

bool ThinHorizontal(int2 top, int2 bottom, float contrast)
{
    const float lT = AaLuma(AaLoad(top));
    const float lB = AaLuma(AaLoad(bottom));
    const float lBB = AaLuma(AaLoad(bottom + int2(0, 1)));
    const float lTT = AaLuma(AaLoad(top + int2(0, -1)));
    return abs(lBB - lT) < 0.25 * contrast || abs(lTT - lB) < 0.25 * contrast;
}

// Weight for an edge that runs horizontally. p is the pixel on this side; the edge is owned by `anchor`, the pixel
// whose top edge it is (p itself for a north edge, p + south for a south edge).
float HorizontalWeight(int2 p, bool north, int maxSteps)
{
    const int2 anchor = north ? p : p + int2(0, 1);
    if (EdgeH(anchor) < 0.5) return 0.0;
#if AA_SMAA_AREA
    int leftSide = 0, rightSide = 0;
    const int dL = HorizontalRun(anchor, -1, maxSteps, leftSide);
    const int dR = HorizontalRun(anchor,  1, maxSteps, rightSide);
    const int len = dL + dR + 1;
#if AA_DIRECTIONAL
    if (len == 1 && DiagonalFlag(p) > 0.5)
    {
        const bool cornerAbove = True45Corner(anchor);
        const bool cornerBelow = True45Corner(anchor + int2(0, 1));
        if ((cornerAbove || cornerBelow) && !True45Corner(p)) return 0.0;
    }
#endif
    float w = 0.0;
    if (len == 1 && DiagonalFlag(p) > 0.5)
        w = 0.5;
    else if (dL == 0 || dR == 0)
    {
        int pattern = 0;
        if (leftSide != 0 && rightSide != 0) pattern = (leftSide == rightSide) ? 3 : 6;
        else if (leftSide != 0) pattern = 1;
        else if (rightSide != 0) pattern = 2;
        w = pattern ? SmaaArea(pattern, dL, dR) : 0.5 / sqrt(float(len));
    }
    else
        return 0.0; // interior of the run
#else
    const int dL = HorizontalRun(anchor, -1, maxSteps);
    const int dR = HorizontalRun(anchor,  1, maxSteps);
    const int len = dL + dR + 1;
#if AA_DIRECTIONAL
    if (len == 1 && DiagonalFlag(p) > 0.5)
    {
        const bool cornerAbove = True45Corner(anchor);
        const bool cornerBelow = True45Corner(anchor + int2(0, 1));
        if ((cornerAbove || cornerBelow) && !True45Corner(p)) return 0.0;
    }
#endif
    if (dL > 0 && dR > 0) return 0.0;                    // interior of the run
    float w = 0.5 / sqrt(float(len));
#endif
    if (aaProtectText != 0 || aaProtectHud != 0)
    {
        const int2 top = north ? p : p + int2(0, 1);
        const int2 bottom = north ? p + int2(0, 1) : p;
        const float contrast = abs(AaLuma(AaLoad(top)) - AaLuma(AaLoad(bottom)));
        if (contrast > 0.0 && ThinHorizontal(top, bottom, contrast)) w = 0.0;
    }
    return w;
}

float VerticalWeight(int2 p, bool west, int maxSteps)
{
    const int2 anchor = west ? p : p + int2(1, 0);
    if (EdgeV(anchor) < 0.5) return 0.0;
#if AA_SMAA_AREA
    int topSide = 0, bottomSide = 0;
    const int dT = VerticalRun(anchor, -1, maxSteps, topSide);
    const int dB = VerticalRun(anchor,  1, maxSteps, bottomSide);
    const int len = dT + dB + 1;
#if AA_DIRECTIONAL
    if (len == 1 && DiagonalFlag(p) > 0.5)
    {
        const bool cornerLeft = True45Corner(anchor);
        const bool cornerRight = True45Corner(anchor + int2(1, 0));
        if ((cornerLeft || cornerRight) && !True45Corner(p)) return 0.0;
    }
#endif
    float w = 0.0;
    if (len == 1 && DiagonalFlag(p) > 0.5)
        w = 0.5;
    else if (dT == 0 || dB == 0)
    {
        int pattern = 0;
        if (topSide != 0 && bottomSide != 0) pattern = (topSide == bottomSide) ? 3 : 6;
        else if (topSide != 0) pattern = 1;
        else if (bottomSide != 0) pattern = 2;
        w = pattern ? SmaaArea(pattern, dT, dB) : 0.5 / sqrt(float(len));
    }
    else
        return 0.0; // interior of the run
#else
    const int dT = VerticalRun(anchor, -1, maxSteps);
    const int dB = VerticalRun(anchor,  1, maxSteps);
    const int len = dT + dB + 1;
#if AA_DIRECTIONAL
    if (len == 1 && DiagonalFlag(p) > 0.5)
    {
        const bool cornerLeft = True45Corner(anchor);
        const bool cornerRight = True45Corner(anchor + int2(1, 0));
        if ((cornerLeft || cornerRight) && !True45Corner(p)) return 0.0;
    }
#endif
    if (dT > 0 && dB > 0) return 0.0;
    float w = 0.5 / sqrt(float(len));
#endif
    if (aaProtectText != 0 || aaProtectHud != 0)
    {
        const int2 left = west ? p : p + int2(-1, 0);
        const int2 right = west ? p + int2(1, 0) : p;
        const float contrast = abs(AaLuma(AaLoad(right)) - AaLuma(AaLoad(left)));
        if (contrast > 0.0 && ThinVertical(left, right, contrast)) w = 0.0;
    }
    return w;
}

float4 main(AaVsOut i) : SV_Target
{
    const int2 p = int2(i.pos.xy);
    if (!AaInsideContent(p) || aaStrength <= 0.0) return float4(0.0, 0.0, 0.0, 0.0);

    // Text and HUD protection: a one-texel stroke is a shape, not a staircase. Protecting it covers glyph caps and
    // arm/stem junctions, which the per-edge tests cannot see because those edges are not across the stroke. The mask
    // comes from the edge pass (B channel) and is dilated by one texel, so the corner pixel of a glyph and the
    // background touching it are protected too. Five small edge-texture loads, not twenty luma loads.
    if (aaProtectText != 0 || aaProtectHud != 0)
    {
        bool thin = ThinFlag(p) > 0.5;
        if (!thin)
        {
            const int2 n[4] = {int2(-1, 0), int2(1, 0), int2(0, -1), int2(0, 1)};
            [unroll]
            for (int k = 0; k < 4; ++k)
                thin = thin || ThinFlag(p + n[k]) > 0.5;
        }
        if (thin) return float4(0.0, 0.0, 0.0, 0.0);
    }

#if AA_DIRECTIONAL
    // The diagonal-corner gate is applied inside HorizontalWeight/VerticalWeight for one-texel runs only.
#endif

    const int steps = AaSearchSteps();
    const float wN = HorizontalWeight(p, true, steps);
    const float wS = HorizontalWeight(p, false, steps);
    const float wW = VerticalWeight(p, true, steps);
    const float wE = VerticalWeight(p, false, steps);

    const float s = saturate(aaStrength);
    return float4(wN * s, wS * s, wW * s, wE * s);
}
