#include "shader_nr_weights.hlsli"

Texture2D<float4> Source : register(t0);
Texture2D<float4> Residual : register(t1);
Texture2D<float> Protection : register(t2);
SamplerState LinearClamp : register(s0);

cbuffer Frame : register(b0) {
    float2 Origin, Extent;
    float2 InverseTextureSize;
    float DetailAmount, ToneAmount;
    uint Hdr, AdjustPicture, ProtectFaces;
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

float3 SampleColor(float2 p) {
    float2 inside = clamp(p, .5, Extent - .5);
    return Source.SampleLevel(LinearClamp, (Origin + inside) * InverseTextureSize, 0).rgb;
}

// Run only when face enhancement is off. Sample a sparse neighborhood at a
// screen-relative scale to keep eyes and lips inside the protected region.
float3 FaceFeatures(float2 p) {
    float3 rgb = SampleColor(p);
    if (Hdr) rgb = sqrt(saturate(rgb));
    float scale = 10 / (.12 + rgb.r + rgb.g + rgb.b);
    return float3(2 * rgb.g - 1, (rgb.r - rgb.g) * scale, (rgb.g - rgb.b) * scale);
}

#include "face_mask_weights.hlsli"

float ClassifyFace(float4 position : SV_Position, float2 uv : TEXCOORD0) : SV_Target {
    float radius = clamp(min(Extent.x, Extent.y) / 17, 6, 24);
    float logit = FaceLogit(uv * Extent, radius);
    return 1 / (1 + exp(-logit));
}

// Four bilinear samples form a separable 3x3 box filter. Do the feathering
// once at mask resolution. Keep this mask fixed across every pass of a frame.
float SmoothFace(float4 position : SV_Position, float2 uv : TEXCOORD0) : SV_Target {
    uint w, h;
    Source.GetDimensions(w, h);
    float2 d = (2.0 / 3.0) / float2(w, h);
    float confidence = .25 * (Source.SampleLevel(LinearClamp, uv - d, 0).r +
                              Source.SampleLevel(LinearClamp, uv + d, 0).r +
                              Source.SampleLevel(LinearClamp, uv + float2(d.x, -d.y), 0).r +
                              Source.SampleLevel(LinearClamp, uv + float2(-d.x, d.y), 0).r);
    // At HD a small face can span only a handful of grid points. Preserve
    // confident central samples without letting isolated votes dominate.
    float compact = saturate((min(Extent.x, Extent.y) - 408) / 400);
    float center = Source.SampleLevel(LinearClamp, uv, 0).r;
    confidence += .28 * compact * max(center - confidence, 0);
    return smoothstep(.15, .43 - .04 * compact, confidence);
}


float Tap(float2 p) {
    return Luma(SampleColor(p));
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
    float3 rgb = SampleColor(p);
    float c = Luma(rgb);
    float3 left = SampleColor(p - float2(1, 0));
    float3 right = SampleColor(p + float2(1, 0));
    float3 up = SampleColor(p - float2(0, 1));
    float3 down = SampleColor(p + float2(0, 1));
    float4 nearSamples = float4(Luma(left), Luma(right), Luma(up), Luma(down));
    float spread = Spread(c, nearSamples);
    [branch] if (spread >= .30) return 0;
    float4 farSamples = Cross(p, 4.5);
    float nearMean = dot(nearSamples, .25);
    float farMean = dot(farSamples, .25);
    float4 spatial = float4(2 * c - 1, 8 * (c - nearMean), 6 * (nearMean - farMean), 2 * spread);
    float4 gradients = abs(float4(nearSamples.xz - nearSamples.yw, farSamples.xz - farSamples.yw));
    float2 prediction = PredictResidual(spatial, gradients * float4(4, 4, 3, 3));

    // Separate broad illumination from small, bright ridges. A pair must agree
    // across the center so a single step edge cannot produce a specular rim.
    float field = lerp(nearMean, farMean, .25);
    float ridge = max(nearMean - max(farSamples.x, farSamples.y),
                      nearMean - max(farSamples.z, farSamples.w));
    float sheen = saturate((nearMean - .27) * 3) * saturate((nearMean - farMean) * 9);
    float glint = min(max(ridge, 0), .10) * sheen;

    // Warm, low-chroma surfaces benefit from gentler modeling of midtones.
    // A continuous weight keeps pores, eyelids and hairlines free of mask edges.
    rgb = .5 * rgb + .125 * (left + right + up + down);
    float warm = saturate((rgb.r - rgb.g - .01) * 17) *
                 saturate(1.25 - 7 * abs(rgb.g - rgb.b)) *
                 saturate(1.5 - 5 * abs(rgb.r - rgb.b));
    // Match the response to illumination. Low-key faces keep their shadow
    // values and bright skin has a soft shoulder instead of a flat offset.
    float mid = smoothstep(.145, .56, field) * saturate((.96 - field) * 4);
    float shoulder = saturate((field - .42) * 2.3) * saturate((1 - field) * 5);
    // Estimate fill on the dark side of soft transitions. Require support from
    // the inner samples so an isolated bright neighbour cannot light a flat panel.
    float indirect = saturate((farMean - field) * 6) * saturate(1 - 1.8 * field);

    // Opposing samples provide continuous support even on quantized ramps.
    // A one-pixel variation mask here would turn gradients into contour bands.
    float4 variation = abs(farSamples - c);
    float2 paired = min(variation.xz, variation.yw);
    float support = saturate((paired.x + paired.y + spread) * 165);
    float fill = saturate((.33 - field) * 5) * saturate((field - .045) * 10);
    // Large reflections can have a flat core. Measure their surroundings
    // outside the bright patch so the entire highlight rolls off together.
    float highlight = 0;
    [branch] if (field > .44) {
        float4 outer = Cross(p, 11.5);
        float isolation = saturate((nearMean - dot(outer, .25)) * 4);
        highlight = isolation * smoothstep(.44, .78, field);
        support = max(support, saturate(4 * highlight));
    }
    // Preserve intermediate-scale structure as the shoulder compresses the
    // light field. Fade near hard boundaries and keep low-key noise subdued.
    float soft = 1 - smoothstep(.026, .13, spread);
    float relief = clamp(nearMean - farMean, -.055, .055) * soft;
    float lighting = .010 * fill + .023 * indirect - .077 * warm * mid
                   - (.024 + .063 * highlight * soft) * shoulder - .065 * glint;
    lighting += .33 * relief * warm * mid;
    float2 correction = float2(prediction.x * .46, prediction.y * .18 + lighting) * support;
    return clamp(correction, -float2(.035, .114), float2(.035, .114)) * EdgeWeight(spread);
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
        // Native curvature keeps fine texture registered to the source at every preset.
        float curvature = center - dot(neighbours, .25);
        float detail = (.18 - .12 * saturate((center - .50) * 4)) * clamp(curvature, -.035, .035);
        float contribution = (DetailAmount * (residual.x + detail) +
                              ToneAmount * residual.y) * EdgeWeight(spread);
        [branch] if (ProtectFaces)
            contribution *= 1 - Protection.SampleLevel(LinearClamp, uv, 0);
        float gain = 1 + clamp(contribution / max(center, .12), -.16, .16);
        if (!Hdr) {
            float peak = max(source.r, max(source.g, source.b));
            // Keep one code of headroom on SDR channels that started below white.
            gain = min(gain, max(peak, 254.0 / 255) / max(peak, .001));
        }
        rgb *= gain;
        if (Hdr) rgb = clamp(rgb, -65504, 65504);
    }
    [branch] if (AdjustPicture) rgb = ApplyPicture(rgb, center, neighbours);
    return float4(rgb, source.a);
}
