#include "shader_nr_weights.hlsli"

Texture2D<float4> Source : register(t0);
Texture2D<float4> Residual : register(t1);
SamplerState LinearClamp : register(s0);

cbuffer Frame : register(b0) {
    float2 Origin, Extent;
    float2 InverseTextureSize;
    float DetailAmount, ToneAmount;
    uint Hdr, AdjustPicture;
    float3 PictureGain;
    float Contrast;
    float Midtones, Shadows, Highlights, Saturation;
    float Vibrance, Sharpen;
    float2 Padding;
};

static const float3 LumaWeights = float3(.2126, .7152, .0722);

float Luma(float3 rgb) {
    float y = dot(rgb, LumaWeights);
    if (!Hdr) return y;
    y = max(y, 0);
    return y / (1 + y);
}

float Tap(float2 p) {
    float2 inside = clamp(p, .5, Extent - .5);
    return Luma(Source.SampleLevel(LinearClamp, (Origin + inside) * InverseTextureSize, 0).rgb);
}

float4 Cross(float2 p, float radius) {
    return float4(Tap(p - float2(radius, 0)), Tap(p + float2(radius, 0)),
                  Tap(p - float2(0, radius)), Tap(p + float2(0, radius)));
}

float Spread(float center, float4 n) {
    return max(center, max(max(n.x, n.y), max(n.z, n.w))) -
           min(center, min(min(n.x, n.y), min(n.z, n.w)));
}

float EdgeWeight(float spread) {
    return 1 - smoothstep(.10, .30, spread);
}

float2 Infer(float4 position : SV_Position, float2 uv : TEXCOORD0) : SV_Target {
    float2 p = uv * Extent;
    float c = Tap(p);
    float4 nearSamples = Cross(p, 1);
    float spread = Spread(c, nearSamples);
    [branch] if (spread >= .30) return 0;
    float4 farSamples = Cross(p, 3);
    float nearMean = dot(nearSamples, .25);
    float farMean = dot(farSamples, .25);
    float4 spatial = float4(2 * c - 1, 8 * (c - nearMean), 6 * (nearMean - farMean), 2 * spread);
    float4 gradients = abs(float4(nearSamples.xz - nearSamples.yw, farSamples.xz - farSamples.yw));
    float2 prediction = PredictResidual(spatial, gradients * float4(4, 4, 3, 3));
    return clamp(prediction, -float2(.035, .04), float2(.035, .04)) * EdgeWeight(spread);
}

float3 ToLinear(float3 rgb) {
    return lerp(rgb / 12.92, pow(saturate((rgb + .055) / 1.055), 2.4), step(.04045, rgb));
}

float3 ToDisplay(float3 rgb) {
    rgb = saturate(rgb);
    return lerp(rgb * 12.92, 1.055 * pow(rgb, 1.0 / 2.4) - .055, step(.0031308, rgb));
}

float3 ApplyPicture(float3 rgb, float center, float4 neighbours) {
    rgb = Hdr ? rgb : ToLinear(rgb);
    float spread = Spread(center, neighbours);
    float localDetail = center - dot(neighbours, .25);
    rgb *= PictureGain * (1 + clamp(Sharpen * localDetail, -.35, .35) * (1 - .5 * saturate(spread)));
    float y = dot(rgb, LumaWeights);
    if (y > 1e-6) {
        float relative = Hdr ? y / (1 + y) : saturate(y);
        float pivot = log2(max(y, 1e-6) / .18);
        float stops = Contrast * (.9 * pivot / (2 + abs(pivot))) +
                      Midtones * (4 * relative * (1 - relative)) +
                      Shadows * (1 - relative) * (1 - relative) + Highlights * relative * relative;
        rgb *= exp2(stops);
    }
    y = dot(rgb, LumaWeights);
    float chroma = max(rgb.r, max(rgb.g, rgb.b)) - min(rgb.r, min(rgb.g, rgb.b));
    rgb = y + (rgb - y) * (Saturation * (1 + Vibrance * (1 - saturate(chroma))));
    return Hdr ? clamp(rgb, -65504, 65504) : ToDisplay(rgb);
}

float4 Compose(float4 position : SV_Position, float2 uv : TEXCOORD0) : SV_Target {
    float4 source = Source.Load(int3(int2(Origin + position.xy), 0));
    float center = Luma(source.rgb);
    bool enhance = DetailAmount > 0 || ToneAmount > 0;
    float4 neighbours = center;
    [branch] if (enhance || Sharpen > 0) neighbours = Cross(position.xy, 1);
    float3 rgb = source.rgb;
    [branch] if (enhance) {
        float spread = Spread(center, neighbours);
        float2 residual = Residual.SampleLevel(LinearClamp, uv, 0).xy;
        // Full-resolution guard protects hard edges even when the model runs at reduced resolution.
        float contribution = dot(residual, float2(DetailAmount, ToneAmount)) *
                             EdgeWeight(spread) * smoothstep(.003, .018, spread);
        float gain = 1 + clamp(contribution / max(center, .12), -.16, .16);
        if (!Hdr) {
            float peak = max(source.r, max(source.g, source.b));
            gain = min(gain, 1 / max(peak, .001));
        }
        rgb *= gain;
        if (Hdr) rgb = clamp(rgb, -65504, 65504);
    }
    [branch] if (AdjustPicture) rgb = ApplyPicture(rgb, center, neighbours);
    return float4(rgb, source.a);
}
