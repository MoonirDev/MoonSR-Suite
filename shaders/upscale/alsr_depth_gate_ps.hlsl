// Category B depth gate (source resolution). Owner: upscaling-engineer.
//
// Copies the image-based motion field and zeroes its confidence where the
// reprojected previous depth does not match the current depth. The reproject
// pass then treats those pixels as untrusted history (single-frame seed), so
// disoccluded pixels cannot ghost even when the image-based motion estimator
// found a confident but wrong match on the foreground.
//
// Inputs: t0 motion (RGBA16F: xy source-pixel motion, z confidence), t1 current
// depth (R32F), t2 previous depth (R32F). Output: the gated motion field.
#include "upscale/alsr_common.hlsli"

struct VsOut
{
    float4 pos : SV_Position;
    float2 uv : TEXCOORD0;
};

Texture2D<float4> gMotion : register(t0);
Texture2D<float> gDepthCur : register(t1);
Texture2D<float> gDepthPrev : register(t2);

float LinearDepth(float d)
{
    if (gP8.w != 0.0)
        d = 1.0 - d;
    return gP8.x * gP8.y / max(gP8.y - d * (gP8.y - gP8.x), 1e-6);
}

float4 main(VsOut i) : SV_Target
{
    const int2 p = int2(i.pos.xy);
    float4 m = gMotion.Load(int3(p, 0));

    // Motion is in source pixels; i.pos.xy is a pixel centre.
    const float2 prev = i.pos.xy + m.xy;
    const bool inside = all(prev >= 0.0) && all(prev < gIn.xy);

    const float currentDepth = gDepthCur.Load(int3(p, 0));
    const int2 prevI = clamp(int2(prev), int2(0, 0), int2(gIn.xy) - 1);
    const float previousDepth = gDepthPrev.Load(int3(prevI, 0));
    const float currentZ = LinearDepth(currentDepth);
    const float previousZ = LinearDepth(previousDepth);
    const float relative = (currentZ - previousZ) / max(currentZ, 1e-3);

    // Reject only history that lands on a nearer surface: that is the moving
    // foreground whose colour would otherwise leak into a revealed background.
    // Point-sampled previous depth avoids mixing both surfaces at edges.
    m.z *= (inside && relative <= gP8.z) ? 1.0 : 0.0;
    return m;
}
