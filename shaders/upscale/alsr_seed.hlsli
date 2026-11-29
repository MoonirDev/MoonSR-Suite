// MoonSR temporal upscaler: single-frame reconstruction ("seed") = MoonSR Spatial at the output pixel.
// Owner: upscaling-engineer. Used by alsr_seed_ps.hlsl (RenderSingle) and alsr_seedblend_ps.hlsl, which evaluates it
// ONLY for the pixels that need it (no history, rejected or partly trusted history, overlay ring).
//
//   f  = (p + 0.5) * src / dst - 0.5         sample position in source texels (centres at integers)
//   C  = the 4x4 texels floor(f) - 1 .. floor(f) + 2 (clamped to the frame)
//   out = MoonSR Spatial(C, f - floor(f)), quantised to 8 bit exactly as the former RGBA8 intermediate
// Before Stage 3 this was a separate output-resolution pass (moonsr_spatial 0.24 ms on the RTX 5060 at 720p -> 1080p)
// evaluated for every pixel every frame, although with tracked history most pixels never use it.
#ifndef MOONSR_ALSR_SEED_HLSLI
#define MOONSR_ALSR_SEED_HLSLI

cbuffer SeedConstants : register(b1)
{
    float4 gSeedSrc;   // src w, h, 1/w, 1/h
    float4 gSeedDst;   // dst w, h, min magnification, 0 (must stay 0: see AlsrSeed)
    float4 gSeedTune;  // x = hybrid covariance blend (variant 4), yzw reserved
};

#ifndef ALSR_SEED_SRC_REG
#define ALSR_SEED_SRC_REG t0
#endif
Texture2D<float4> gSeedTex : register(ALSR_SEED_SRC_REG); // captured frame, gamma-encoded

float Luma(float3 c) { return dot(c, float3(0.299, 0.587, 0.114)); }

#ifdef ALSR_SEED_VARIANT
#include "upscale/alsr_seed_candidates.hlsli"
#include "upscale/moonsr_spatial.hlsli" // hybrid variant (4) blends the spatial and covariance seeds
#else
#include "upscale/moonsr_spatial.hlsli"
#endif

// Gamma-encoded seed colour of output pixel p, 0..1.
float3 AlsrSeed(uint2 p)
{
    const float2 f = (float2(p) + 0.5) * gSeedSrc.xy / gSeedDst.xy - 0.5;
#if ALSR_SEED_VARIANT == 1
    const float3 colour = SeedLanczos(f);
#elif ALSR_SEED_VARIANT == 2
    const float3 colour = SeedDirectional(f);
#elif ALSR_SEED_VARIANT == 3
    const float3 colour = SeedCovariance(f);
#elif ALSR_SEED_VARIANT == 4
    // Hybrid: the covariance seed wins on sparse text but flickers more than the spatial seed on some content.
    // A partial blend keeps most of the reconstruction gain and reduces the temporal variation.
    const float2 base = floor(f);
    const float2 t = f - base;
    const int2 first = int2(base) - 1;
    const int2 hi = int2(gSeedSrc.xy) - 1;
    float3 C[16];
    [unroll] for (int k = 0; k < 16; ++k) {
        const int2 sampleIndex = clamp(first + int2(k % 4, k / 4), int2(0, 0), hi);
        C[k] = gSeedTex.Load(int3(sampleIndex, 0)).rgb;
    }
    const float3 spatial = MoonsrSpatial(C, t, gSeedDst.z, 1.0, 0.015);
    // Per-pixel selection (gSeedTune.y..z, z > y): two-tone measure of the 4x4 patch, the mean of
    // 4 (l - min)(max - l) / range^2. It is 0 when every sample sits at one of two levels (text, line art, hard
    // edges) and about 0.67 for a uniform spread (gradients, zone plates, photographic texture). The covariance
    // seed wins on the former and loses on the latter. Flat patches (range <= gSeedTune.w) keep Spatial: both
    // seeds agree there, and skipping them avoids the covariance solve. z <= y keeps the constant blend.
    float weight = saturate(gSeedTune.x);
    if (gSeedTune.z > gSeedTune.y) {
        float lo = 1.0, top = 0.0, l[16];
        [unroll] for (int k = 0; k < 16; ++k) { l[k] = Luma(C[k]); lo = min(lo, l[k]); top = max(top, l[k]); }
        const float range = top - lo;
        float spread = 0.0;
        [unroll] for (int m = 0; m < 16; ++m) spread += (l[m] - lo) * (top - l[m]);
        spread = 4.0 * spread / max(16.0 * range * range, 1e-6);
        weight *= range > gSeedTune.w ? 1.0 - smoothstep(gSeedTune.y, gSeedTune.z, spread) : 0.0;
    }
    float3 colour = spatial;
    [branch] if (weight > 0.0)
        colour = lerp(spatial, SeedCovariance(f), weight);
#else
    const float2 base = floor(f);
    const float2 t = f - base;
    const int2 first = int2(base) - 1;
    const int2 hi = int2(gSeedSrc.xy) - 1;
    float3 C[16];
    [unroll] for (int k = 0; k < 16; ++k) {
        const int2 sampleIndex = clamp(first + int2(k % 4, k / 4), int2(0, 0), hi);
        C[k] = gSeedTex.Load(int3(sampleIndex, 0)).rgb;
    }
    const float3 colour = MoonsrSpatial(C, t, gSeedDst.z, 1.0, 0.015);
#endif
    const float3 q = round(saturate(colour) * 255.0) / 255.0;
    // Exact no-op (gSeedDst.w is always 0) that stops fxc from folding the 1/255 above into the caller's arithmetic
    // (the sRGB decode in alsr_seedblend). Without it the output is not bit-identical to the 8-bit quantised seed of
    // earlier versions (measured: hashes differ, PSNR within 0.0003 dB).
    return asfloat(asuint(q) | asuint(gSeedDst.w));
}

#endif
