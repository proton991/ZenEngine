// Directional moments of one lane's samples, kept apart for the sky (valid misses) and the bounce.
// Returns the sample's signal.
uint ProbeAddSample(inout mat4x3 moments[2], mat3 basis, vec3 normal, vec4 sampleRay, vec3 incoming, bool hit, bool valid)
{
    float cosine        = max(dot(normal, sampleRay.xyz), 0.0);
    uint  signal        = valid && !hit ? 0u : 1u;
    vec3  weighted      = incoming / sampleRay.w;
    moments[signal][0] += weighted;
    moments[signal][1] += weighted * dot(sampleRay.xyz, basis[0]);
    moments[signal][2] += weighted * dot(sampleRay.xyz, basis[1]);
    moments[signal][3] += weighted * cosine;
    return signal;
}
// One signal's moments averaged over the batches, packed in the precision the temporal integration reads.
uvec4 ProbePackMoments(mat4x3 moments, uint batches)
{
    mat4x3 m = moments / float(batches);
    return uvec4(ProbePackRGBE(m[0]), HybridPackSignedRGBE(m[1]), HybridPackSignedRGBE(m[2]), ProbePackRGBE(m[3]));
}
