// Directional moments of one lane's samples, kept apart for the sky (valid misses) and the bounce.
// Explicit sky/bounce parameters avoid dynamic indexing on mat4x3[2] which otherwise spills to local memory.
// Returns the sample's signal.
uint ProbeAddSample(inout mat4x3 skyMoments,
                    inout mat4x3 bounceMoments,
                    mat3         basis,
                    vec3         normal,
                    vec4         sampleRay,
                    vec3         incoming,
                    bool         hit,
                    bool         valid)
{
    float cosine   = max(dot(normal, sampleRay.xyz), 0.0);
    uint  signal   = valid && !hit ? 0u : 1u;
    vec3  weighted = incoming / sampleRay.w;
    float bx       = dot(sampleRay.xyz, basis[0]);
    float by       = dot(sampleRay.xyz, basis[1]);
    if (signal == 0u)
    {
        skyMoments[0] += weighted;
        skyMoments[1] += weighted * bx;
        skyMoments[2] += weighted * by;
        skyMoments[3] += weighted * cosine;
    }
    else
    {
        bounceMoments[0] += weighted;
        bounceMoments[1] += weighted * bx;
        bounceMoments[2] += weighted * by;
        bounceMoments[3] += weighted * cosine;
    }
    return signal;
}
// One signal's moments averaged over the batches, packed in the precision the temporal integration reads.
uvec4 ProbePackMoments(mat4x3 moments, uint batches)
{
    mat4x3 m = moments / float(batches);
    return uvec4(ProbePackRGBE(m[0]), HybridPackSignedRGBE(m[1]), HybridPackSignedRGBE(m[2]), ProbePackRGBE(m[3]));
}
