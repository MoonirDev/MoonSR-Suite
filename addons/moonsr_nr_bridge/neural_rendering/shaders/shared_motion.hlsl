// Convert the capture pair's backward field to NR working pixels. Generated frames use
// the segment between their presentation phases of the same capture pair.
cbuffer Parameters : register(b0) {
    uint2 targetSize;
    uint reset;
    uint padding;
};
Texture2D<float4> packed : register(t0);
RWTexture2D<float2> motion : register(u0);
RWByteAddressBuffer summary : register(u1);

float4 Read(int2 p, int2 cells) {
    p = clamp(p, 0, cells - 1);
    return packed.Load(int3(p.x, p.y + cells.y, 0));
}

float4 Backward(float2 position, float cellSize, int2 cells) {
    const float2 p = position / cellSize - 0.5;
    const int2 base = int2(floor(p));
    const float2 f = frac(p);
    return lerp(lerp(Read(base, cells), Read(base + int2(1, 0), cells), f.x),
                lerp(Read(base + int2(0, 1), cells), Read(base + 1, cells), f.x), f.y);
}

[numthreads(8, 8, 1)]
void CSMain(uint3 id : SV_DispatchThreadID) {
    if (any(id.xy >= targetSize)) return;
    uint width, height;
    packed.GetDimensions(width, height);
    const float4 header = packed.Load(int3(0, height - 1, 0));
    const bool cut = header.w != 0;
    const float2 phases = packed.Load(int3(1, height - 1, 0)).xy;
    // Report a cut once per capture pair, even if the scheduler presents several phases.
    if (all(id.xy == 0)) summary.Store2(0, cut && phases.y == 0.0 ? uint2(1000000, 1000000) : uint2(0, 0));
    if (height <= 1 || header.z <= 0.0 || reset || cut) {
        motion[id.xy] = 0.0;
        return;
    }
    const int2 cells = int2(width, (height - 1) / 2);
    const float2 capturePosition = (id.xy + 0.5) * header.xy / targetSize;
    const float4 initial = Backward(capturePosition, header.z, cells);
    const float2 newestPosition = capturePosition - (1.0 - phases.x) * initial.xy;
    const float4 v = Backward(newestPosition, header.z, cells);
    motion[id.xy] = v.xy * (phases.x - phases.y) * targetSize / header.xy;
}
