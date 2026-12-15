// Fullscreen triangle. Draw(3, 0) with no vertex buffer. The viewport selects the destination rectangle.
#if AA_TEMPORAL_CUT
#include "aa/aa_common.hlsli"
Buffer<uint> motionStats : register(t5);
#endif

struct VsOut
{
    float4 pos : SV_Position;
#if AA_TEMPORAL_CUT
    nointerpolation uint sceneCut : TEXCOORD1;
#else
    float2 uv : TEXCOORD0;
#endif
};

VsOut main(uint id : SV_VertexID)
{
    VsOut o;
    float2 t = float2((id << 1) & 2, id & 2); // (0,0) (2,0) (0,2)
    o.pos = float4(t * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
#if AA_TEMPORAL_CUT
    // The estimator writes one flag for the frame pair. Pass it as a constant over the triangle.
    o.sceneCut = 0u;
    [branch]
    if (aaSceneCutIndex != ~0u) o.sceneCut = motionStats[aaSceneCutIndex];
#else
    o.uv = t;
#endif
    return o;
}
