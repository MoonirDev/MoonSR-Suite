// Reconstruct the bidirectional field in the stage's content coordinates.
cbuffer Parameters : register(b0) {
    uint2 sourceCells;
    uint2 targetCells;
    float2 scale;
    float stride;
    float padding;
};
RWTexture2DArray<float4> flow : register(u0);
#ifdef MOTION_FROM_ARRAY
Texture2DArray<float4> sourceField : register(t0);
#else
Texture2D<float4> packed : register(t0);
RWBuffer<uint> stats : register(u1);
#endif

float4 Read(int2 p, uint slice) {
    p = clamp(p, 0, int2(sourceCells) - 1);
#ifdef MOTION_FROM_ARRAY
    return sourceField.Load(int4(p, slice, 0));
#else
    return packed.Load(int3(p.x, p.y + slice * sourceCells.y, 0));
#endif
}

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID) {
    if (any(id.xy >= targetCells)) return;
    const float2 p = (id.xy + 0.5) * stride / scale - 0.5;
    const int2 base = int2(floor(p));
    const float2 f = frac(p);
    float4 v = lerp(lerp(Read(base, id.z), Read(base + int2(1, 0), id.z), f.x),
                    lerp(Read(base + int2(0, 1), id.z), Read(base + 1, id.z), f.x), f.y);
    flow[id] = float4(v.xy * scale, v.zw);
#ifndef MOTION_FROM_ARRAY
    if (all(id == 0)) stats[0] = packed.Load(int3(0, sourceCells.y * 2, 0)).w != 0.0;
#endif
}
