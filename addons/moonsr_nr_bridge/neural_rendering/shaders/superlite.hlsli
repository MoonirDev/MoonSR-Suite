// SPDX-License-Identifier: GPL-3.0-only
#ifndef MOONSR_NR_SUPERLITE_HLSLI
#define MOONSR_NR_SUPERLITE_HLSLI

// Give the centre of a reduced pixel more influence while integrating its entire footprint.
float SuperliteCoverage(float start, float end, float innerStart, float innerEnd)
{
    return max(end - start, 0.0) + max(min(end, innerEnd) - max(start, innerStart), 0.0);
}

// Reconstruct only the signed neural edit. The original full-resolution image guides
// interpolation across colour edges and still supplies the detail under the edit.
float3 SuperliteEdit(Texture2D<float4> input, Texture2D<float4> enhanced,
                    float2 uv, uint2 extent, uint2 outputExtent, float3 guide, bool inputBgra, float sourceActivity)
{
    static const int radius = 2;
    const float2 position = uv * extent - 0.5;
    const int2 center = int2(floor(position + 0.5));
    const float2 scale = float2(extent) / outputExtent;
    const float workingScale = min(scale.x, scale.y);
    const float detailSupport = smoothstep(0.30, 0.75, workingScale);
    // At low scales a moving detail can spread across different reduced texels from frame to frame.
    // Ease the colour match on changing patches while keeping the full weight on still detail.
    const float lowScale = 1.0 - smoothstep(0.40, 0.66, workingScale);
    const float colourWeight = lerp(lerp(900.0, 1800.0, detailSupport), 200.0, sourceActivity * lowScale);
    float3 edit = 0.0;
    float3 editTimesLuma = 0.0;
    float luma = 0.0;
    float lumaSquared = 0.0;
    float total = 0.0;
    float bestMatch = 1.0;

    [unroll] for (int y = -radius; y <= radius; ++y)
    {
        [unroll] for (int x = -radius; x <= radius; ++x)
        {
            const int2 tap = center + int2(x, y);
            const int2 p = clamp(tap, int2(0, 0), int2(extent) - 1);
            const float3 stored = input.Load(int3(p, 0)).rgb;
            const float3 original = inputBgra ? stored.bgr : stored;
            const float3 difference = original - guide;
            const float distance = dot(difference * difference, float3(0.25, 0.5, 0.25));
            const float2 offset = tap - position;
            bestMatch = min(bestMatch, distance + 0.004 * dot(offset, offset));
            // The outer weights reach zero at the texel boundary where taps change.
            const float2 spatial = float(radius) + 0.5 - abs(offset);
            // A close colour match keeps the edit on the correct side of small texture and text edges.
            const float weight = (spatial.x * spatial.y) / (1.0 + colourWeight * distance);
            const float3 residual = enhanced.Load(int3(p, 0)).rgb - original;
            const float differenceLuma = dot(difference, float3(0.2126, 0.7152, 0.0722));
            edit += weight * residual;
            editTimesLuma += weight * residual * differenceLuma;
            luma += weight * differenceLuma;
            lumaSquared += weight * differenceLuma * differenceLuma;
            total += weight;
        }
    }
    // Predict how the edit varies with luminance near the output pixel. Limit the slope to
    // bound extrapolation where the affected detail disappeared from the low-resolution input.
    const float invWeight = rcp(total);
    const float3 meanEdit = edit * invWeight;
    const float meanLuma = luma * invWeight;
    const float variance = lumaSquared * invWeight - meanLuma * meanLuma;
    const float3 covariance = editTimesLuma * invWeight - meanEdit * meanLuma;
    const float3 slope = clamp(covariance / (max(variance, 0.0) + 0.001), -0.5, 0.5);
    // Preserve more of the original at edges without a suitable match in the reduced image.
    const float preservation = lerp(0.40, 0.18, detailSupport);
    const float editStrength = 1.0 - preservation * smoothstep(0.003, 0.045, bestMatch);
    return (meanEdit - meanLuma * slope) * editStrength;
}

#endif
