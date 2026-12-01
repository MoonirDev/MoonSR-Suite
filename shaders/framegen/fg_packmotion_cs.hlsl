// Motion hand-off between devices (FrameGenerator::ExportMotion / ImportMotion). Two entry points.
//
// `pack`: both directions of the final field into one texture that a CrossAdapterLink can carry: rows 0 .. h-1 =
//   prev -> curr, rows h .. 2h-1 = curr -> prev (values unchanged), texel (0, 2h) = 1.0 if the pair is a scene cut.
// `unpackStats`: the scene-cut flag of a received packet (copied to a 1x1 texture) into the stats buffer (the fields are copied, not shaded).
//   gDstSize cell grid
#include "framegen/fg_common.hlsli"

Texture2DArray<float4> gField : register(t0);
Buffer<uint> gStatsIn : register(t1);
Texture2D<float4> gPacked : register(t2);
RWTexture2D<float4> gOut : register(u0);
RWBuffer<uint> gStatsOut : register(u1);

[numthreads(8, 8, 1)]
void pack(uint3 id : SV_DispatchThreadID)
{
    if (all(id.xyz == 0)) gOut[uint2(0, 2 * gDstSize.y)] = float4(gStatsIn[kStatCut] != 0 ? 1.0 : 0.0, 0, 0, 0);
    if (any(int2(id.xy) >= gDstSize)) return;
    gOut[uint2(id.x, id.y + id.z * uint(gDstSize.y))] = gField.Load(int4(id.xy, id.z, 0));
}

[numthreads(1, 1, 1)]
void unpackStats(uint3 id : SV_DispatchThreadID)
{
    gStatsOut[kStatCut] = gPacked.Load(int3(0, 0, 0)).x > 0.5 ? 1u : 0u;
}
