// Convert the model's RGBA UAV to MoonSR's render target. The shared cut flag
// remains authoritative, including when asynchronous CPU stats are unavailable.
Texture2D<float4> generated : register(t0);
Texture2D<float4> nearestReal : register(t1);
Buffer<uint> stats : register(t2);
Texture2D<float> legacyHud : register(t3);
cbuffer Cut : register(b0) { uint cutIndex; };

float4 main(float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target {
    int3 p = int3(pos.xy, 0);
    uint2 maskSize;
    legacyHud.GetDimensions(maskSize.x, maskSize.y);
    float keep = stats[cutIndex] ? 1.0 : legacyHud.Load(int3(uv * maskSize, 0));
    return float4(lerp(generated.Load(p).rgb, nearestReal.Load(p).rgb, keep), 1);
}
