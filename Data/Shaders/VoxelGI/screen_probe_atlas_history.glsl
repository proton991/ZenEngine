// The footprint's mean of one atlas cell over the taps that observe it above their horizon. support is the
// share of the footprint's weight those taps carry.
vec4 ProbeAtlasHistory(uint cell, vec3 axis, uint taps, float footprintWeight, out float support)
{
    vec4  history = vec4(0);
    float total   = 0.0;
    for (uint tap = 0u; tap < taps; ++tap)
    {
        if (pastWeights[tap] > 0.0 && dot(axis, PreviousProbe(pastIndices[tap]).normal.xyz) > 0.0)
        {
            uvec2 packed  = PreviousProbeSpecular(pastIndices[tap], cell);
            history      += pastWeights[tap] * vec4(unpackHalf2x16(packed.x), unpackHalf2x16(packed.y));
            total        += pastWeights[tap];
        }
    }
    support = total / max(footprintWeight, 1e-20);
    return history / max(total, 1e-20);
}
