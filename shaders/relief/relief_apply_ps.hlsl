// Smart parallax, Apply (once per displayed frame, output resolution): relief shading and position-based parallax.
// Research note 2.1 and 2.5. Reads the game-resolution height H and the half-size protection gates (bilinear, so they are upsampled
// smoothly; both are already edge-aware: H comes from the guided-filter detail layer and P is zero across geometry
// edges, HUD and flat regions) and modulates luminance only, in linear light:
//   N      = normalize(-bump * dH/dx, -bump * dH/dy, 1)        (dH from 4 diagonal bilinear taps, game px)
//   shade  = tanh(-bump * grad(H) . L.xy)                       (0 on flat areas; slopes facing L brighten, others darken)
//   cavity = max(0, mean4(H) - H)                              (pixels lower than their neighbourhood darken)
//   delta  = maxDelta * tanh(strength * (shading*Ks*shade - cavity*Kc*cavity) / maxDelta) * P * fade
//   out    = srgb(linear(src) * (1 + delta))                   (all three channels scaled: chroma kept)
// maxDelta is 15 % at any strength (soft clip), so the change never exceeds about +-15 % of the pixel's
// linear luminance. Where delta is 0 (protected, letterbox, Split left half) the source pixel is returned unchanged,
// bit for bit. A generated frame blends heights from both real frames at their motion-warped positions.
// The stricter HUD and edge gates from either source protect the interpolated output.
#define RELIEF_NO_ANALYSE_CB
#include "relief/relief_common.hlsli"

cbuffer ReliefApplyCB : register(b0)
{
    float4 aContent;    // content rect in dst px: x, y, width, height
    float2 aGameSize;   // analysed size (game px)
    float2 aGameTexel;  // 1 / aGameSize
    float4 aLight;      // xyz: unit light vector in screen space (x right, y DOWN, z towards the viewer)
    float  aShadeGain;  // strength * shading * Ks
    float  aCavityGain; // strength * cavity * Kc
    float  aMaxDelta;
    float  aBump;
    uint   aDebug;      // ReliefDebugView value
    float  aSplitX;     // dst x of the Split divider (Split view only)
    float  aPhase;      // 1 on the newest real frame
    uint   aSrcLinear;  // 1: the SRV returns linear values (sRGB view or float format): no conversion
    float2 aCellInv;    // 1 / cell size (game px)
    uint2  aCells;
    float  aTapPx;      // height-tap distance in game px (scales with the detail size: borders bevel, grain does not)
    float  aParallaxPx; // strength times the maximum output-pixel offset, zero for Shading
    float2 aOutTexel;   // 1 / output texture size
    uint   aProtectCharacters; // Motion depth independent-motion mask
    uint   aHasMotion;
    uint   aHasHistory;
    uint   aHasDepthHistory;
    uint   aHasSelection;
    uint   aProtectHud;
    uint   aHasDepth;
};

Texture2D<float4>      srcTex   : register(t0);
Texture2D<float>       hTex     : register(t1);
Texture2D<float4>      pTex     : register(t2); // half-size gates (hud, edge * tex, change or path mask, SigmaEnc(sigma))
ByteAddressBuffer      state    : register(t3);
Texture2DArray<float4> flowTex  : register(t4);
#ifdef RELIEF_MOTION_DEPTH
Texture2D<float4> motionDepth  : register(t5);
Texture2D<float4> prevDepth    : register(t8);
#endif
Texture2D<float>       prevH   : register(t6);
Texture2D<float4>      prevP   : register(t7);
#if defined(RELIEF_PAIR) && defined(RELIEF_FILTERED)
Texture2D<float4>      selectionTex : register(t9); // phase motion (xy), frame share and confidence from FG
#endif
SamplerState           linClamp : register(s0);

struct VsOut
{
    float4 pos : SV_Position;
    float2 uv  : TEXCOORD0;
};

#define DBG_NONE 0
#define DBG_HEIGHT 1
#define DBG_NORMALS 2
#define DBG_PROTECTION 3
#define DBG_OFFSET 4
#define DBG_DEPTH 5
#define DBG_SPLIT 6

float4 ReadProtection(Texture2D<float4> gates, float2 uv)
{
    float4 p = gates.SampleLevel(linClamp, uv, 0);
    const float4 hud = gates.GatherRed(linClamp, uv);
    p.x = min(min(hud.x, hud.y), min(hud.z, hud.w));
    return p;
}

float HeightAt(float2 current, float2 previous, float2 offset, bool generated, float currentShare)
{
    float h = hTex.SampleLevel(linClamp, current + offset, 0);
#ifdef RELIEF_PAIR
    if (generated) h = lerp(prevH.SampleLevel(linClamp, previous + offset, 0), h, currentShare);
#endif
    return h;
}

#ifdef RELIEF_PAIR
float LengthSquared(float2 v) { return dot(v, v); }

float FlowProtection(int2 cell, float4 backward)
{
    const int2 hi = int2(aCells) - 1;
    const float2 left  = flowTex.Load(int4(max(cell - int2(1, 0), 0), 1, 0)).xy;
    const float2 right = flowTex.Load(int4(min(cell + int2(1, 0), hi), 1, 0)).xy;
    const float2 up    = flowTex.Load(int4(max(cell - int2(0, 1), 0), 1, 0)).xy;
    const float2 down  = flowTex.Load(int4(min(cell + int2(0, 1), hi), 1, 0)).xy;
    const float discontinuity = sqrt(max(max(LengthSquared(backward.xy - left), LengthSquared(backward.xy - right)),
                                         max(LengthSquared(backward.xy - up), LengthSquared(backward.xy - down))));
    return smoothstep(0.1, 0.65, backward.z) *
           ReliefMotionMatch(backward.w) *
           (1.0 - smoothstep(1.5, 5.0, discontinuity));
}
#endif

#ifdef RELIEF_PARALLAX
#ifdef RELIEF_POM
static const float kWarpSurfaceMin = 0.84;
#else
static const float kWarpSurfaceMin = 0.9;
#endif

// Fetch towards the point from which a raised texel would have projected. For an assumed facing wall
// that is towards the centre, and for an assumed floor it is down, away from the estimated horizon.
bool WarpStopped(Texture2D<float4> gates, float2 uv)
{
    return any(gates.GatherRed(linClamp, uv) < 0.75) || any(gates.GatherGreen(linClamp, uv) < kWarpSurfaceMin);
}

#ifdef RELIEF_POM
#include "relief_pom.hlsli"

// Check both sides of the ray including the final bilinear support. Each
// half-size gate spans two game pixels. The centre gather bridges the outer
// gathers when a long ray crosses three half-size texels.
float PomPath(Texture2D<float4> gates, float2 centre, float2 extent)
{
    const float4 nearEnd = gates.GatherBlue(linClamp, centre + extent);
    const float4 farEnd = gates.GatherBlue(linClamp, centre - extent);
    float4 cover = min(min(nearEnd, farEnd), gates.GatherBlue(linClamp, centre));
    // Include intermediate support on oblique rays. Vertical floor rays
    // already cover every intervening column with the three gathers.
    [branch] if (extent.x != 0.0 && extent.y != 0.0) {
        cover = min(cover, gates.GatherBlue(linClamp, centre + 0.5 * extent));
        cover = min(cover, gates.GatherBlue(linClamp, centre - 0.5 * extent));
    }
    return min(min(cover.x, cover.y), min(cover.z, cover.w));
}

float2 PomOffset(float2 local, float2 current, float2 previous, bool generated, float share,
                 float h, float2 gradient, float protection, float depthGain, float groundHint)
{
    const float2 halfSize = 0.5 * aContent.zw;
    const float2 fromCentre = local - halfSize;
    const float groundY = saturate(fromCentre.y / halfSize.y);
    const float groundBlend = saturate(smoothstep(0.0, 0.35, groundY) + groundHint);
    const float2 view = lerp(-fromCentre / length(halfSize), float2(0.0, groundY), groundBlend);
    const float detail = smoothstep(0.10, 0.40, length(gradient));
    float2 ray = view * (1.44 * depthGain * (1.0 - 0.40 * detail));
    ray *= (aParallaxPx * protection) * rsqrt(max(1.0, dot(ray, ray)));
    const float2 extent = ray / aContent.zw;
    const float2 pixels = abs(extent * aGameSize);
    const float travel = max(pixels.x, pixels.y);
    if (!(travel > 0.01 && travel <= 3.01 && abs(h) <= 1.0)) return 0.0;
    const float2 pad = abs(extent) + 0.5 * max(aGameTexel, rcp(aContent.zw));
    if (any(min(current, 1.0 - current) < pad)) return 0.0;
    float mask = PomPath(pTex, current, extent);
    [branch] if (generated) {
        const float2 screen = local / aContent.zw;
        // Both frames use the POM path mask even without measured depth.
        if (any(min(previous, 1.0 - previous) < pad) ||
            any(min(screen, 1.0 - screen) < pad)) return 0.0;
        mask = min(mask, PomPath(prevP, previous, extent));
        // Reuse the aligned guards if the phase stayed at the same texel.
        [branch] if (any(abs(current - screen) > 1e-7) || any(abs(previous - screen) > 1e-7))
            mask = min(mask, min(PomPath(pTex, screen, extent), PomPath(prevP, screen, extent)));
    }
    // Protect discontinuities and moving occluders, independent of whether
    // the surface lies in front of or behind the fitted plane.
    [branch] if (aHasDepth != 0 && mask > 0.0) {
        const float2 scale = aGameSize * aCellInv / float2(aCells);
        const float4 high = motionDepth.SampleLevel(linClamp, (current + extent) * scale, 0);
        const float4 low = motionDepth.SampleLevel(linClamp, (current - extent) * scale, 0);
        float jump = abs(high.x - low.x) * min(high.y, low.y);
        float moving = max(high.z, low.z);
        float farTip = max((1.0 - smoothstep(0.0, 0.08, high.x)) * high.y,
                           (1.0 - smoothstep(0.0, 0.08, low.x)) * low.y);
        if (generated && aHasDepthHistory != 0) {
            const float4 oldHigh = prevDepth.SampleLevel(linClamp, (previous + extent) * scale, 0);
            const float4 oldLow = prevDepth.SampleLevel(linClamp, (previous - extent) * scale, 0);
            jump = max(jump, abs(oldHigh.x - oldLow.x) * min(oldHigh.y, oldLow.y));
            // Stop a generated ray if either source ends on a reliable far cell.
            farTip = max(farTip, max((1.0 - smoothstep(0.0, 0.08, oldHigh.x)) * oldHigh.y,
                                     (1.0 - smoothstep(0.0, 0.08, oldLow.x)) * oldLow.y));
            moving = max(moving, max(oldHigh.z, oldLow.z));
        }
        mask *= (1.0 - smoothstep(0.15, 0.65, jump)) * (1.0 - smoothstep(0.25, 0.65, farTip));
        if (aProtectCharacters != 0) mask *= 1.0 - smoothstep(0.10, 0.55, moving);
    }
    [branch] if (mask <= 0.0) return 0.0;
    const float span = travel * mask;
    // The centre estimate is enough below a fraction of a game pixel.
    float z = h;
    [branch] if (span > 0.25) {
        const uint steps = span > 2.0 ? 3u : (span > 1.0 ? 2u : 1u);
        const float hit = PomFirstHit(current, previous, extent * mask, generated, share, h, steps, span);
        z = lerp(h, hit, smoothstep(0.25, 0.60, span));
    }
    return ray * (mask * z);
}
#else
float2 ParallaxOffset(float2 local, float2 uv, float2 prevUv, bool generated, float h, float2 gradient,
                      float protection, float depthGain, float groundHint, float curvature, float2 tapScale)
{
    const float2 halfSize = 0.5 * aContent.zw;
    const float2 fromCentre = local - halfSize;
    const float2 wall = -fromCentre / length(halfSize);
    const float groundY = saturate(fromCentre.y / halfSize.y);
    const float groundBlend = saturate(smoothstep(0.0, 0.35, groundY) + groundHint);
    const float2 ray = lerp(wall, float2(0.0, groundY), groundBlend);
    // Give coherent surfaces more displacement at the default cap. Taper the gain towards
    // the maximum setting, where a larger position-driven offset can make textures swim.
    const float amplitude = lerp(1.2, 0.94, saturate(aParallaxPx - 2.0)) * aParallaxPx * depthGain;
    const float slope = amplitude * dot(gradient, ray);
    // Keep strong or poorly resolved height gradients from dragging adjacent detail.
    const float fineDetail = 1.0 - 0.55 * smoothstep(0.04, 0.25, length(gradient));
    const float response = protection * fineDetail;
    // Intersect the ray with the local tangent of the height field. Limiting the
    // scaled slope to 0.25 keeps the denominator positive and suppresses texture folds.
    const float slopeLimit = max(1.0, 4.0 * abs(slope));
    const float heightToPixels = amplitude * response / (slopeLimit - response * slope);
    float displacement = clamp(heightToPixels * h, -aParallaxPx, aParallaxPx);
#ifndef RELIEF_FILTERED
    [branch] if (groundBlend > 0.0) {
        // Near the floor an offset can span a curved height profile. Estimate that bend
        // from the existing lighting taps and limit the correction to the local height.
        const float2 travel = ray * displacement * tapScale;
        const float correction = 0.5 * groundBlend * saturate(dot(travel, travel)) * curvature;
        const float limit = 0.25 * abs(h);
        displacement = clamp(displacement + heightToPixels * clamp(correction, -limit, limit), -aParallaxPx, aParallaxPx);
    }
#endif
    float2 offset = ray * displacement;
#ifndef RELIEF_FILTERED
    // Clip the ray at the last in-content pixel centre before testing the gates.
    // This keeps border pixels from dropping an entire step as the view changes.
    const float2 room = offset < 0.0 ? local - 0.5 : aContent.zw - 0.5 - local;
    const bool2 crossesBorder = abs(offset) > room;
    [branch] if (any(crossesBorder)) {
        const float2 limit = crossesBorder ? room / max(abs(offset), 1e-6) : 1.0;
        offset *= min(limit.x, limit.y);
    }
    const float2 uvOffset = offset / aContent.zw;
    const float2 screenUv = local / aContent.zw;
#endif
    float2 accepted = 0.0;
    [unroll] for (int step = 1; step <= 3; ++step) {
        const float fraction = float(step) / 3.0;
        const float2 candidate = offset * fraction;
#ifdef RELIEF_FILTERED
        const float2 sampleLocal = local + candidate;
        if (any(sampleLocal < 0.5) || any(sampleLocal > aContent.zw - 0.5)) break;
        const float2 tap = candidate / aContent.zw;
#else
        const float2 tap = uvOffset * fraction;
#endif
        // Check every tap in the gate's bilinear footprint, including the HUD footprint, before
        // accepting the step. At the three-pixel cap each step is at most one output pixel.
        if (WarpStopped(pTex, uv + tap)) break;
#ifdef RELIEF_PAIR
        if (generated) {
            if (WarpStopped(prevP, prevUv + tap)) break;
            // Motion can move the gate lookup off a HUD element that stays fixed in screen space.
#ifdef RELIEF_FILTERED
            const float2 screenUv = sampleLocal / aContent.zw;
            if (any(pTex.GatherRed(linClamp, screenUv) < 0.75) || any(prevP.GatherRed(linClamp, screenUv) < 0.75))
#else
            if (aHasMotion != 0 && (any(pTex.GatherRed(linClamp, screenUv + tap) < 0.75) ||
                                   any(prevP.GatherRed(linClamp, screenUv + tap) < 0.75)))
#endif
                break;
        }
#endif
        accepted = candidate;
    }
    return accepted;
}
#endif

float3 SampleParallax(float3 source, float2 pixel, float2 offset)
{
    const float3 shifted = srcTex.SampleLevel(linClamp, (pixel + offset) * aOutTexel, 0).rgb;
#ifdef RELIEF_FILTERED
    // Limit the colour sweep of larger shifts after interpolation, where a ray can
    // begin sampling a new source texel as the frame-generation phase changes.
    const float footprint = max(abs(offset.x), abs(offset.y));
    const float blend = 0.55 - 0.14 * saturate(footprint - 0.5);
    return lerp(source, shifted, blend);
#else
#ifdef RELIEF_POM
    // Partial coverage at steep lips prevents isolated first-hit changes
    // from swapping a dark recess for a full bright texel in one frame.
    return lerp(source, shifted, 1.0 - 0.19 * smoothstep(0.45, 1.6, length(offset)));
#else
    return shifted;
#endif
#endif
}
#if defined(RELIEF_PAIR) && defined(RELIEF_FILTERED)
// Use the generator's smooth-region motion and colour weights where neighbouring hypotheses agree.
// The original flow and the most protective masks still control where lighting and displacement can apply.
void AlignHeightToSelection(float2 screen, inout float2 currentUv, inout float2 previousUv, inout float currentShare)
{
    const int2 last = int2(ceil(0.5 * aGameSize)) - 1;
    const float2 grid = 0.5 * (screen - 1.0);
    const int2 base = int2(floor(grid));
    const float2 f = frac(grid);
    const float4 topLeft = selectionTex.Load(int3(clamp(base, 0, last), 0));
    const float4 topRight = selectionTex.Load(int3(clamp(base + int2(1, 0), 0, last), 0));
    const float4 bottomLeft = selectionTex.Load(int3(clamp(base + int2(0, 1), 0, last), 0));
    const float4 bottomRight = selectionTex.Load(int3(clamp(base + 1, 0, last), 0));
    const float4 selected = lerp(lerp(topLeft, topRight, f.x), lerp(bottomLeft, bottomRight, f.x), f.y);
    const float spread = sqrt(max(max(LengthSquared(topLeft.xy - selected.xy), LengthSquared(topRight.xy - selected.xy)),
                                  max(LengthSquared(bottomLeft.xy - selected.xy), LengthSquared(bottomRight.xy - selected.xy))));
    const float weight = smoothstep(0.3, 0.7, selected.w) * (1.0 - smoothstep(0.5, 1.0, spread));
    const float2 current = screen + (1.0 - aPhase) * selected.xy;
    const float2 previous = screen - aPhase * selected.xy;
    if (all(current >= 0.5) && all(current <= aGameSize - 0.5) &&
        all(previous >= 0.5) && all(previous <= aGameSize - 0.5)) {
        currentUv = lerp(currentUv, current * aGameTexel, weight);
        previousUv = lerp(previousUv, previous * aGameTexel, weight);
        currentShare = lerp(currentShare, saturate(selected.z), weight);
    }
}
#endif
#endif

float3 ScaleSrgb(float3 colour, float gain)
{
    // In the power-law part of sRGB, scaling in linear light is equivalent to multiplying
    // the encoded channel plus its bias by gain^(1/2.4). Only a knee crossing needs decoding.
    const float3 low = colour * gain;
    const float3 high = (colour + 0.055) * pow(abs(gain), 1.0 / 2.4) - 0.055;
    const bool3 inHigh = colour > 0.04045;
    float3 scaled = inHigh ? high : low;
    [branch] if (any(inHigh != (scaled > 0.04045)))
        scaled = LinearToSrgb3(saturate(SrgbToLinear3(colour) * gain));
    return saturate(scaled);
}

float4 main(VsOut i) : SV_Target
{
    const int2 px = int2(i.pos.xy);
    const float4 src = srcTex.Load(int3(px, 0));
    const float2 local = i.pos.xy - aContent.xy;
    if (any(local < 0.0) || any(local >= aContent.zw)) return src; // letterbox
    if (aDebug == DBG_SPLIT && abs(i.pos.x - aSplitX) < 1.0) return float4(0.5, 0.5, 0.5, src.a); // divider
    if (aDebug == DBG_SPLIT && i.pos.x < aSplitX) return src;

    float2 g = local / aContent.zw * aGameSize; // game px
    float2 previous = g;
    float motionProtection = 1.0;
#ifdef RELIEF_PAIR
    const bool generated = aHasHistory != 0 && aPhase < 1.0;
    if (aHasMotion != 0) {
        const int2 hi = int2(aCells) - 1;
        const int2 cell = min(int2(g * aCellInv), hi);
        const float4 backward = flowTex.Load(int4(cell, 1, 0));
        const float backwardProtection = FlowProtection(cell, backward);
        motionProtection = backwardProtection;
        if (generated) {
            const float4 forward = flowTex.Load(int4(cell, 0, 0));
            previous -= aPhase * forward.xy;
            g -= (1.0 - aPhase) * backward.xy;
            const float forwardProtection = smoothstep(0.1, 0.65, forward.z) * ReliefMotionMatch(forward.w);
            // The older frame's confidence matters less as the generated frame approaches the newest real one.
            motionProtection = lerp(min(forwardProtection, backwardProtection), backwardProtection, aPhase);
        } else {
            previous += backward.xy;
        }
        if (any(g < 0.0) || any(g >= aGameSize) || any(previous < 0.0) || any(previous >= aGameSize))
            motionProtection = 0.0;
    }
#else
    const bool generated = false;
#endif
    const float2 uv = g * aGameTexel;
    const float2 prevUv = previous * aGameTexel;
    const float2 t = aGameTexel * aTapPx;
    float4 prot = ReadProtection(pTex, uv);
    const float fade = asfloat(state.Load(RST_FADE));
#ifdef RELIEF_MOTION_DEPTH
    // Pair recovery can only reduce the current mask. Skip history and depth
    // gathers on protected pixels before the more expensive per-phase work.
    [branch] if ((aDebug == DBG_NONE || aDebug == DBG_SPLIT) &&
                 (prot.y <= 0.10 || prot.x * motionProtection * fade <= 0.0)) return src;
#endif
#ifdef RELIEF_PAIR
    if (generated || (aHasHistory != 0 && aHasMotion != 0 && motionProtection > 0.0)) {
        const float2 old = ReadProtection(prevP, prevUv).xy;
        float2 recovering = min(prot.xy, lerp(prot.xy, old, 0.35 * motionProtection));
#ifdef RELIEF_POM
        // Average only matching material support. HUD and edge rejection
        // remain conservative when one side loses the surface.
        recovering.y = lerp(prot.y, min(old.y, prot.y + 0.12), 0.5 * motionProtection);
#endif
        if (generated) {
            // Keep the stricter HUD mask. Let the surface strength approach the newest frame's strength.
            prot.x = min(old.x, prot.x);
            prot.y = lerp(min(old.y, prot.y), recovering.y, aPhase);
        } else {
            prot.xy = recovering;
        }
    }
    if (generated && aHasMotion != 0) {
        const float2 screenUv = local / aContent.zw;
        prot.x = min(prot.x, min(ReadProtection(pTex, screenUv).x, ReadProtection(prevP, screenUv).x));
    }
#endif
    prot.w = prot.x * prot.y * motionProtection;
    float depthGain = 1.0, groundHint = 0.0, depthProtection = 1.0;
#ifdef RELIEF_MOTION_DEPTH
    // Small sampling shifts are particularly visible on highlights. Roll off the depth boost and
    // displacement across bright tones so changing flow does not make shiny detail shimmer.
    const float luminance = dot(src.rgb, kRec709);
    const float bright = aSrcLinear ? smoothstep(0.45, 0.85, luminance) : smoothstep(0.70, 0.93, luminance);
    float4 depth = float4(0.0, 0.0, 0.0, 1.0);
    [branch] if (aHasDepth != 0) {
        const float2 cellUv = g * aCellInv / float2(aCells);
        depth = motionDepth.SampleLevel(linClamp, cellUv, 0);
        if (generated && aHasDepthHistory != 0) {
            const float4 old = prevDepth.SampleLevel(linClamp, previous * aCellInv / float2(aCells), 0);
            depth.xy = lerp(old.xy, depth.xy, aPhase);
            depth.z = max(old.z, depth.z);
            depth.w = lerp(old.w, depth.w, aPhase);
        }
        const float4 nearby = motionDepth.GatherRed(linClamp, cellUv);
        const float boundary = max(max(nearby.x, nearby.y), max(nearby.z, nearby.w)) -
                               min(min(nearby.x, nearby.y), min(nearby.z, nearby.w));
        depthProtection = 1.0 - depth.y * smoothstep(0.15, 0.65, boundary);
        if (aProtectCharacters != 0) {
            const float4 moving = motionDepth.GatherBlue(linClamp, cellUv);
            depthProtection *= 1.0 - max(depth.z, max(max(moving.x, moving.y), max(moving.z, moving.w)));
        }
        const float gx = 0.5 * (nearby.y + nearby.z - nearby.x - nearby.w);
        const float gy = 0.5 * (nearby.x + nearby.y - nearby.z - nearby.w);
        groundHint = 0.3 * (1.0 - bright) * depth.y * smoothstep(0.025, 0.2, abs(gy) - abs(gx)) *
                     smoothstep(0.0, 0.2, local.y / aContent.w - 0.5);
    }
    if (aDebug == DBG_DEPTH)
        return float4(lerp((0.5 + 0.5 * depth.x * depth.y).xxx, float3(1.0, 0.0, 0.0), 1.0 - depthProtection), src.a);
#ifndef RELIEF_POM
    // With no translational baseline, use perspective only as a foreground hint.
    // Avoid the screen margins where fixed controls are common. Measured depth
    // retains priority, including a measured far surface after the camera stops.
    const float2 margin = min(uv, 1.0 - uv);
    const float foreground = smoothstep(0.38, 0.66, uv.y) *
                             smoothstep(0.025, 0.105, min(margin.x, margin.y));
    depth.w *= lerp(foreground, 1.0, saturate(4.0 * depth.y));
    depthGain = (1.0 + 0.35 * depth.x * depth.y * (1.0 - bright)) * (1.0 - 0.5 * bright);
    depthProtection *= depth.w;
#else
    // A reliable fit can reject distant detail anywhere on screen. With no
    // translation, use a soft perspective prior, never a stale near weight.
    const float spatial = smoothstep(0.37, 0.60, uv.y);
    const float measured = smoothstep(0.015, 0.145, depth.x);
    depthProtection *= lerp(spatial, measured, smoothstep(0.08, 0.55, depth.y));
    depthGain = 1.0 - 0.5 * bright;
    // At the margins static overlays are hard to distinguish from a floor
    // when the camera stops. Require support on both sides of a possible
    // glyph or panel. Use screen coordinates even on generated frames.
    [branch] if (aProtectHud != 0) {
        const float2 screen = local / aContent.zw;
        const float2 edge = min(screen, 1.0 - screen);
        const float room = min(edge.x, edge.y);
        const float corner = max(edge.x, screen.y * 0.6);
        const float safe = smoothstep(0.04, 0.075, room) * smoothstep(0.12, 0.17, corner);
        float support = 1.0;
        // Dense toolbars generally occupy the top or bottom, not the
        // entire side of the image. Preserve broad textured side walls.
        [branch] if (edge.y < 0.155) {
            const float2 r = 4.0 * aGameTexel;
            const float left = pTex.SampleLevel(linClamp, screen - float2(r.x, 0.0), 0).z;
            const float right = pTex.SampleLevel(linClamp, screen + float2(r.x, 0.0), 0).z;
            const float top = pTex.SampleLevel(linClamp, screen - float2(0.0, r.y), 0).z;
            const float bottom = pTex.SampleLevel(linClamp, screen + float2(0.0, r.y), 0).z;
            support = lerp(smoothstep(0.25, 0.80, min(min(left, right), min(top, bottom))),
                           1.0, smoothstep(0.140, 0.155, edge.y));
        }
        depthProtection *= safe * support;
    }
#endif
#else
    if (aDebug == DBG_DEPTH) return float4(0.5, 0.5, 0.5, src.a);
#endif
    prot.w *= depthProtection * smoothstep(0.10, 0.55, prot.y);
    // Protected, faded-out or unprocessed pixels skip the height taps (normal output only; debug views need them).
    if ((aDebug == DBG_NONE || aDebug == DBG_SPLIT) && prot.w * fade <= 0.0) return src;
    float2 heightUv = uv, prevHeightUv = prevUv;
    float currentShare = aPhase;
#if defined(RELIEF_PAIR) && defined(RELIEF_FILTERED)
    if (generated && aHasSelection != 0 && asfloat(state.Load(RST_CUT)) < 0.5)
        AlignHeightToSelection(local / aContent.zw * aGameSize, heightUv, prevHeightUv, currentShare);
#endif
    const float h0 = HeightAt(heightUv, prevHeightUv, 0.0, generated, currentShare);
    const float4 neighbourhood = smoothstep(0.15, 0.65, pTex.GatherGreen(linClamp, uv));
    const float hA = lerp(h0, HeightAt(heightUv, prevHeightUv, float2(t.x, t.y), generated, currentShare), neighbourhood.y);
    const float hB = lerp(h0, HeightAt(heightUv, prevHeightUv, float2(-t.x, t.y), generated, currentShare), neighbourhood.x);
    const float hC = lerp(h0, HeightAt(heightUv, prevHeightUv, float2(t.x, -t.y), generated, currentShare), neighbourhood.z);
    const float hD = lerp(h0, HeightAt(heightUv, prevHeightUv, float2(-t.x, -t.y), generated, currentShare), neighbourhood.w);

    const float dhx = 0.25 * ((hA + hC) - (hB + hD));
    const float dhy = 0.25 * ((hA + hB) - (hC + hD));
    const float3 n = normalize(float3(-aBump * dhx, -aBump * dhy, 1.0));
    // Directional term, symmetric for slopes facing towards and away from the light (N.L - L.z is not: a slope can
    // darken by up to L.z but brighten only by 1 - L.z), so light-facing bevel edges get a highlight as strong as the
    // shadow on the opposite edge.
    const float shade = ReliefTanh(-aBump * dot(float2(dhx, dhy), aLight.xy));
    const float neighbourHeight = 0.25 * (hA + hB + hC + hD);
    float cavity = max(0.0, neighbourHeight - h0);
#ifdef RELIEF_MOTION_DEPTH
    // A dark local minimum with support on opposite sides is a better recess cue
    // than a single bright neighbour. Reuse the lighting taps and keep the same soft cap.
    const float basin = max(min(hA, hD), min(hB, hC)) - h0;
    const float recess = smoothstep(0.02, 0.24, min(-h0, basin));
    cavity *= 1.0 + 0.85 * recess;
#endif

    if (aDebug == DBG_HEIGHT) return float4((0.5 + 0.5 * h0).xxx, src.a);
    if (aDebug == DBG_NORMALS) return float4(0.5 + 0.5 * n, src.a);
    if (aDebug == DBG_PROTECTION) // red = HUD-protected, blue = edge-protected or no texture, green = receives relief
        return float4(0.25 * src.rgb + 0.75 * float3(1.0 - prot.x, prot.w, 1.0 - prot.y), src.a);

    float4 colour = src;
    float2 offset = 0.0;
#ifdef RELIEF_PARALLAX
    if (aParallaxPx > 0.0 && prot.x >= 0.75 && prot.y >= kWarpSurfaceMin && fade > 0.0) {
        const float2 tapScale = aGameSize / (aTapPx * aContent.zw);
        const float2 gradient = float2(dhx, dhy) * tapScale;
        const float warpProtection = prot.x * smoothstep(kWarpSurfaceMin, 1.0, prot.y) * depthProtection * motionProtection * fade;
#ifdef RELIEF_POM
        offset = PomOffset(local, heightUv, prevHeightUv, generated, currentShare, h0, gradient,
                           warpProtection, depthGain, groundHint);
#else
        // The generator already interpolated fine detail. Use the local height average for most of the
        // displacement after generation, while retaining the centre estimate for lighting and cavity.
#ifdef RELIEF_FILTERED
        const float warpHeight = lerp(h0, neighbourHeight, 0.65);
#else
        const float warpHeight = h0;
#endif
        offset = ParallaxOffset(local, uv, prevUv, generated, warpHeight, gradient, warpProtection, depthGain,
                                groundHint, neighbourHeight - h0, tapScale);
#endif
        if (any(offset != 0.0) && aDebug != DBG_OFFSET)
            colour.rgb = SampleParallax(src.rgb, i.pos.xy, offset);
    }
#endif
    if (aDebug == DBG_OFFSET) return float4(0.5 + offset / 6.0, length(offset) / 3.0, src.a);

    const float d = aShadeGain * shade - aCavityGain * cavity;
    const float delta = aMaxDelta * ReliefTanh(d / aMaxDelta) * prot.w * fade;
    if (abs(delta) < (1.0 / 2048.0)) return colour;
    if (aSrcLinear) return float4(colour.rgb * (1.0 + delta), colour.a);
    return float4(ScaleSrgb(saturate(colour.rgb), 1.0 + delta), colour.a);
}
