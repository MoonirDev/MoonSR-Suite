struct TestRay
{
    float travelPixels;
    float currentShare;
    uint stepsPerSide;
    uint generated;
};

StructuredBuffer<TestRay> Rays : register(t0);
Texture2D<float> Profiles : register(t1);
SamplerState ProfileSampler : register(s0);
RWStructuredBuffer<float> Hits : register(u0);

float HeightAt(float2 current, float2 previous, float2 offset, bool generated, float currentShare)
{
    float height = Profiles.SampleLevel(ProfileSampler, current + offset, 0);
    if (!generated)
        return height;
    float prior = Profiles.SampleLevel(ProfileSampler, previous + offset, 0);
    return lerp(prior, height, currentShare);
}

#include "../shaders/relief/relief_pom.hlsli"

[numthreads(1, 1, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    uint width, rows;
    Profiles.GetDimensions(width, rows);
    TestRay ray = Rays[id.x];
    float2 current = float2((32.0 + 0.5) / width, (id.x * 2 + 0.5) / rows);
    float2 previous = float2(current.x, (id.x * 2 + 1.5) / rows);
    float2 rayUv = float2(ray.travelPixels / width, 0.0);
    bool generated = ray.generated != 0;
    float centre = HeightAt(current, previous, float2(0.0, 0.0), generated, ray.currentShare);
    Hits[id.x] = PomFirstHit(current, previous, rayUv, generated, ray.currentShare, centre, ray.stepsPerSide, abs(ray.travelPixels));
}
