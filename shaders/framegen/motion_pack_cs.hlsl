// A single-slice texture for cross-adapter transport. The last row carries pair metadata.
cbuffer Parameters : register(b0) {
    uint2 cells;
    uint2 frameSize;
    float cellSize;
    uint cutIndex;
    float2 padding;
};
Texture2DArray<float4> flow : register(t0);
Buffer<uint> stats : register(t1);
RWTexture2D<float4> packed : register(u0);

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID) {
    if (id.x >= cells.x || id.y > 2 * cells.y) return;
    if (id.y == 2 * cells.y) {
        if (id.x == 0)
            packed[id.xy] = float4(frameSize, cellSize, stats[cutIndex] != 0 ? 1.0 : 0.0);
        return;
    }
    const uint slice = id.y / cells.y;
    packed[id.xy] = flow.Load(int4(id.x, id.y - slice * cells.y, slice, 0));
}
