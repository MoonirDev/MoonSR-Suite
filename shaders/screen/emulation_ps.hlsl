Texture2D<float4> Scene : register(t0);
SamplerState LinearClamp : register(s0);

cbuffer ScreenConstants : register(b0)
{
    float2 ContentOrigin;
    float2 ContentEnd;
    float2 SourceStep;
    float2 OutputInverse;
    float Pattern;
    float Beam;
    float Mask;
    float Brightness;
    uint Preset;
    uint Bgr;
    float Curvature;
    uint Padding;
};

float3 Decode(float3 c)
{
    return lerp(c / 12.92, pow(abs((c + 0.055) / 1.055), 2.4), step(0.04045, c));
}

float3 Encode(float3 c)
{
    c = saturate(c);
    return lerp(c * 12.92, 1.055 * pow(max(c, 0.0031308), 1.0 / 2.4) - 0.055, step(0.0031308, c));
}

float Luma(float3 c) { return dot(c, float3(0.2126, 0.7152, 0.0722)); }

// Integral of a periodic rectangular pulse centered halfway through each cell.
float PulseIntegral(float x, float width)
{
    return floor(x) * width + clamp(frac(x) - (1.0 - width) * 0.5, 0.0, width);
}

float Coverage(float phase, float footprint, float width)
{
    float halfWidth = footprint * 0.5;
    return saturate((PulseIntegral(phase + halfWidth, width) - PulseIntegral(phase - halfWidth, width)) / footprint);
}

float PatternWeight(float stepSize)
{
    // Reduce the contrast smoothly as the output approaches two pixels per cell.
    return 1.0 - smoothstep(0.28, 0.57, stepSize);
}

float3 BeamSample(float2 position, float3 center)
{
    float offset = min(0.36 / SourceStep.x, 3.0);
    float2 start = ContentOrigin + 0.5;
    float2 end = ContentEnd - 0.5;
    float2 left = clamp(position - float2(offset, 0.0), start, end);
    float2 right = clamp(position + float2(offset, 0.0), start, end);
    float3 neighbors = (Decode(Scene.SampleLevel(LinearClamp, left * OutputInverse, 0).rgb)
                      + Decode(Scene.SampleLevel(LinearClamp, right * OutputInverse, 0).rgb)) * 0.5;
    return lerp(center, neighbors, Beam * 0.75);
}

float NeighborLuma(int2 pixel)
{
    pixel = clamp(pixel, int2(ContentOrigin), int2(ContentEnd) - 1);
    return Luma(Scene.Load(int3(pixel, 0)).rgb);
}

float3 PostEffect(float2 position, float3 color)
{
    [branch] if (Pattern > 0.0)
    {
        if (Preset == 7)
        {
            float darkest = min(color.r, min(color.g, color.b));
            float brightest = max(color.r, max(color.g, color.b));
            float chroma = brightest - darkest;
            float luma = Luma(color);
            float room = min(luma / max(luma - darkest, 0.0001),
                             (1.0 - luma) / max(brightest - luma, 0.0001));
            color += (color - luma) * min(Pattern * (1.0 - chroma), max(room - 1.0, 0.0));
        }
        else if (Preset == 8)
        {
            float2 offset = 2.0 * (position - ContentOrigin) / (ContentEnd - ContentOrigin) - 1.0;
            color *= 1.0 - Pattern * 0.8 * smoothstep(0.25, 1.7, dot(offset, offset));
        }
        else
        {
            int2 pixel = int2(position);
            float center = Luma(color);
            float4 neighbors = float4(NeighborLuma(pixel + int2(-1, 0)), NeighborLuma(pixel + int2(1, 0)),
                                      NeighborLuma(pixel + int2(0, -1)), NeighborLuma(pixel + int2(0, 1)));
            float dark = min(center, min(min(neighbors.x, neighbors.y), min(neighbors.z, neighbors.w)));
            float light = max(center, max(max(neighbors.x, neighbors.y), max(neighbors.z, neighbors.w)));
            // Limit gain on strong edges and bound overshoot on pixel-art transitions.
            float gain = Pattern * (1.0 - smoothstep(0.12, 0.60, light - dark));
            float correction = clamp(center - dot(neighbors, float4(0.25, 0.25, 0.25, 0.25)), -0.08, 0.08);
            color = saturate(color + gain * correction);
        }
    }
    [branch] if (Brightness != 1.0)
    {
        color = Decode(color);
        color = Encode(color * lerp(Brightness, 1.0, saturate(Luma(color))));
    }
    return color;
}

float4 main(float4 position : SV_Position) : SV_Target
{
    uint2 pixel = uint2(position.xy);
    float4 original = Scene.Load(int3(pixel, 0));
    [branch] if (any(position.xy < ContentOrigin) || any(position.xy >= ContentEnd)) return original;
    [branch] if (Preset >= 7) return float4(PostEffect(position.xy, original.rgb), original.a);

    float2 samplePosition = position.xy;
    float rowFootprint = SourceStep.y;
    float screenCoverage = 1.0;
    [branch] if (Preset <= 2 && Curvature > 0.0)
    {
        float2 halfSize = (ContentEnd - ContentOrigin) * 0.5;
        float2 normalized = (position.xy - ContentOrigin) / halfSize - 1.0;
        // Bend each axis increasingly toward the ends of the other axis.
        float2 stretch = 1.0 + Curvature * normalized.yx * normalized.yx;
        float2 warped = normalized * stretch;
        float2 edgeDistance = (1.0 - abs(warped)) * halfSize;
        screenCoverage = saturate(min(edgeDistance.x, edgeDistance.y) + 0.5);
        if (screenCoverage == 0.0) return float4(0.0, 0.0, 0.0, original.a);
        samplePosition = ContentOrigin + (warped + 1.0) * halfSize;
        samplePosition = clamp(samplePosition, ContentOrigin + 0.5, ContentEnd - 0.5);
        original.rgb = Scene.SampleLevel(LinearClamp, samplePosition * OutputInverse, 0).rgb;

        // Account for the row phase changing across both axes of the output pixel.
        float rowShear = abs(2.0 * Curvature * normalized.x * normalized.y) * halfSize.y / halfSize.x;
        rowFootprint *= stretch.y + rowShear;
    }

    float2 phase = (samplePosition - ContentOrigin) * SourceStep;
    float3 color = Decode(original.rgb);
    float level = sqrt(saturate(Luma(color)));
    float rows = PatternWeight(rowFootprint);

    [branch] if (Preset <= 2)
    {
        color = BeamSample(samplePosition, color);
        float coreWidth = lerp(0.40, 0.83, level) + Beam * 0.11;
        float core = Coverage(phase.y, rowFootprint, coreWidth);
        float skirtWidth = min(coreWidth + 0.22, 1.0);
        float skirt = Coverage(phase.y, rowFootprint, skirtWidth);
        color *= 1.0 + Pattern * rows * (0.70 * (core - coreWidth) + 0.30 * (skirt - skirtWidth));

        // Use physical output pixels. Slot rows are staggered and have small ties.
        uint row = pixel.y / 2;
        uint column = (pixel.x + (Preset == 2 ? row % 2 : 0)) % 3;
        float3 phosphor = float3(column == 0, column == 1, column == 2);
        float maskWeight = 1.0 - smoothstep(0.30, 0.75, max(SourceStep.x, SourceStep.y));
        float3 modulation = (phosphor - 0.3333333) * Mask;
        if (Preset == 2) modulation -= (pixel.y % 2 == 0 ? 0.10 : -0.10) * Mask;
        color *= 1.0 + modulation * maskWeight;
    }
    else if (Preset == 3 || Preset == 4 || Preset == 6)
    {
        float columns = PatternWeight(SourceStep.x);
        float horizontal = lerp(0.87, Coverage(phase.y, SourceStep.y, 0.87), rows);
        float vertical = lerp(0.87, Coverage(phase.x, SourceStep.x, 0.87), columns);
        float grid = horizontal * vertical;
        if (Preset == 4 || Preset == 6)
        {
            // Four reflectance levels for the driven LCD cells and a light substrate in the gaps.
            float ink = floor(level * 3.0 + 0.5) / 3.0;
            float3 dark = Preset == 4 ? float3(0.022, 0.073, 0.037) : float3(0.031, 0.031, 0.031);
            float3 light = Preset == 4 ? float3(0.44, 0.53, 0.16) : float3(0.68, 0.68, 0.68);
            color = lerp(dark, light, ink);
            color = lerp(color, light, (1.0 - grid) * Pattern * min(rows, columns));
        }
        else
        {
            color *= 1.0 + Pattern * (grid - 0.7569);
            float stripeWeight = Mask * (1.0 - smoothstep(0.17, 0.34, SourceStep.x));
            float3 stripes = float3(
                Coverage(phase.x + 1.0 / 3.0, SourceStep.x, 1.0 / 3.0),
                Coverage(phase.x, SourceStep.x, 1.0 / 3.0),
                Coverage(phase.x - 1.0 / 3.0, SourceStep.x, 1.0 / 3.0));
            if (Bgr != 0) stripes = stripes.bgr;
            color *= 1.0 + stripeWeight * (stripes - 0.3333333);
        }
    }
    else if (Preset == 5)
    {
        color *= 1.0 - Pattern * rows * (1.0 - Coverage(phase.y, SourceStep.y, 0.72));
    }

    // Apply gain as a shoulder that keeps black and white fixed.
    color *= lerp(Brightness, 1.0, saturate(Luma(color)));
    return float4(Encode(color * screenCoverage), original.a);
}
