// Estimate capture softness before reconstruction. One group per real frame.
// Use fixed, staggered positions so camera stops do not introduce sampling noise.
#include "upscale/alsr_common.hlsli"
Texture2D<float4> source : register(t0);
RWTexture2D<float> strength : register(u0);
groupshared float2 sums[256];

[numthreads(16,16,1)]
void main(uint3 id : SV_GroupThreadID, uint lane : SV_GroupIndex)
{
    float2 total = 0;
    [unroll] for (uint i = 0; i < 16; ++i) {
        uint2 cell = id.xy + 16*uint2(i & 3, i >> 2);
        float2 offset = frac(cell.yx*float2(.61803399,.41421356) + .5);
        int2 p = 1 + int2((cell+offset)*(max(gIn.xy-2,1)/64));
        float center = LumaOf(source.Load(int3(p,0)).rgb);
        float2 a = float2(LumaOf(source.Load(int3(p,0),int2(-1,0)).rgb),
                          LumaOf(source.Load(int3(p,0),int2(0,-1)).rgb)) - center;
        float2 b = float2(LumaOf(source.Load(int3(p,0),int2(1,0)).rgb),
                          LumaOf(source.Load(int3(p,0),int2(0,1)).rgb)) - center;
        total += float2(.5*(dot(a,a)+dot(b,b)), -dot(a,b));
    }
    sums[lane] = total;
    [unroll] for (uint span = 128; span > 0; span >>= 1) {
        GroupMemoryBarrierWithGroupSync();
        if (lane < span) sums[lane] += sums[lane+span];
    }
    if (lane == 0) {
        float correlation = sums[0].y / max(sums[0].x, 1e-6);
        strength[uint2(0,0)] = saturate((correlation-.10)/.17)*saturate(sums[0].x*(65025./(4096*5)));
    }
}
