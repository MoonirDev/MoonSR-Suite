// SPDX-License-Identifier: GPL-3.0-only
#include "superlite.hlsli"

Texture2D<float4> original : register(t0);
Texture2D<float4> reducedInput : register(t1);
Texture2D<float4> reducedResult : register(t2);
RWTexture2D<float4> target : register(u0);

[numthreads(8, 8, 1)]
void CSMain(uint3 id : SV_DispatchThreadID)
{
    uint2 extent;
    target.GetDimensions(extent.x, extent.y);
    if (any(id.xy >= extent)) return;

    uint2 sourceExtent;
    original.GetDimensions(sourceExtent.x, sourceExtent.y);
    if (all(sourceExtent == extent))
    {
        uint2 reducedExtent;
        reducedInput.GetDimensions(reducedExtent.x, reducedExtent.y);
        const float4 full = original.Load(int3(id.xy, 0));
        const float2 uv = (id.xy + 0.5) / extent;
        const float3 edit = SuperliteEdit(reducedInput, reducedResult, uv, reducedExtent, extent, full.rgb, true, 0.0);
        target[id.xy] = float4(saturate(full.rgb + edit), full.a);
        return;
    }

    const float2 ratio = float2(sourceExtent) / extent;
    const float2 start = id.xy * ratio;
    const float2 end = min((id.xy + 1) * ratio, float2(sourceExtent));
    const int2 begin = int2(floor(start));
    const int2 limit = int2(ceil(end));
    const float2 footprint = end - start;
    const float2 margin = 0.14 * footprint;
    const float2 weightedExtent = footprint + (footprint - 2.0 * margin);
    float4 sum = 0.0;
    for (int y = begin.y; y < limit.y; ++y)
    {
        const float wy = SuperliteCoverage(max(start.y, float(y)), min(end.y, y + 1.0),
                                           start.y + margin.y, end.y - margin.y);
        for (int x = begin.x; x < limit.x; ++x)
        {
            const float wx = SuperliteCoverage(max(start.x, float(x)), min(end.x, x + 1.0),
                                               start.x + margin.x, end.x - margin.x);
            float4 sample = original.Load(int3(x, y, 0));
            sample.rgb *= sample.rgb;
            sum += wx * wy * sample;
        }
    }
    // The runtime takes BGRA bytes, while the UAV format underneath is RGBA8.
    sum /= weightedExtent.x * weightedExtent.y;
    sum.rgb = sqrt(max(0.0, sum.rgb));
    target[id.xy] = sum.bgra;
}
