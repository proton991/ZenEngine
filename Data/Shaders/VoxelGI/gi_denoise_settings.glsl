layout(std140, set = 1, binding = 46) uniform uDenoiseSettings
{
    float historyFixFrames;
    float atrousEdgeStrength;
    float seedYoungFrames;
    float resolutionScaledHistory;
}
denoise;

uint DenoiseHistoryLimit()
{
    uint area = denoise.resolutionScaledHistory > 0.0 ? max(hybrid.resolution.z * hybrid.resolution.z, 1u) : 1u;
    return hybrid.sampling.z * area;
}
