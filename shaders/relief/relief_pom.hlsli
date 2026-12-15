// Signed relief is measured around the captured image plane (z=0).
// A raised texel projects towards +rayUv, a recess towards -rayUv. Search
// from the viewer at z=+1 so a ridge wins over any later intersection.
// HeightAt must sample the same aligned frame pair at every probe.
float PomFirstHit(float2 current, float2 previous, float2 rayUv, bool generated,
                  float currentShare, float centre, uint stepsPerSide, float span)
{
    // Keep interior probes at fixed game-texel distances from the centre.
    // Dividing a 2.8-pixel ray into thirds can miss the peak at pixel two.
    const float stepZ = rcp(max(span, 1e-6));
    float front = 1.0;
    float gap = 1.0 - HeightAt(current, previous, rayUv, generated, currentShare);
    if (gap <= 0.0) return 1.0;
    [loop] for (uint k = 1; k <= stepsPerSide * 2; ++k) {
        const float z = k == stepsPerSide * 2 ? -1.0 : float(int(stepsPerSide) - int(k)) * stepZ;
        float height = centre;
        [branch] if (k != stepsPerSide)
            height = HeightAt(current, previous, rayUv * z, generated, currentShare);
        const float nextGap = z - height;
        [branch] if (nextGap <= 0.0) {
            // Bounded secant, then one correction inside this bracket. No division
            // by the local tangent, which can be parallel to the view direction.
            float hit = lerp(front, z, saturate(gap / max(gap - nextGap, 1e-6)));
            const float residual = hit - HeightAt(current, previous, rayUv * hit, generated, currentShare);
            const float end = residual > 0.0 ? z : front;
            const float endGap = residual > 0.0 ? nextGap : gap;
            hit = lerp(hit, end, saturate(abs(residual) / max(abs(residual - endGap), 1e-6)));
            return abs(hit) <= 1.0 ? hit : 0.0;
        }
        front = z;
        gap = nextGap;
    }
    return 0.0;
}
