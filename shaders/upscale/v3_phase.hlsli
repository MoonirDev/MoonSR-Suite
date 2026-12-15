// Experimental spatial residual. See train_phase.py for the matching basis.
#include "upscale/v3_phase_weights.hlsli"

float3 PhaseSpatial(float4 y, float2 f, float3 a, float3 b, float3 c, float3 d,
                    float3 spatial, float3 cubic, float4 context)
{
    float2 grad = 0.5 * abs(float2(y.y+y.w-y.x-y.z, y.z+y.w-y.x-y.y));
    float horiz = (grad.x+0.01)/(grad.x+grad.y+0.02);
    float2 p = abs(1-2*f);
    float4 shape = float4(lerp(p.yx,p,horiz), abs(grad.x-grad.y), abs(y.x+y.w-y.y-y.z));
    float2 correction = 2*V3Phase(shape,context)-1;
    float2 s = f*f*(3-2*f);
    float3 delta = lerp(lerp(a,b,s.x),lerp(c,d,s.x),s.y)
                 - lerp(lerp(a,b,f.x),lerp(c,d,f.x),f.y);
    return lerp(spatial,cubic,V3_GATE_RANGE*context.w+correction.x) + correction.y*delta;
}
