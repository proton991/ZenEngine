layout(std140, set = 1, binding = 133) uniform uScreenProbeHistory
{
    mat4 previousInverseViewProjection;
    vec4 previousWorldOrigin;
}
pixelHistory;
struct PackedProbeHistoryGuide
{
    uint depth;
    uint normals;
    uint identity;
};
// Stored as a single 2D block-linear RGBA32UI texture (x=depthBits, y=packedNormals, z=identity)
// so 12-tap cubic reprojection issues 1 hardware-tiled texture fetch per tap instead of 2.
layout(set = 1, binding = 140) uniform usampler2D previousGuide;

PackedProbeHistoryGuide LoadPreviousHistoryGuide(ivec2 p)
{
    uvec3 g = texelFetch(previousGuide, p, 0).xyz;
    return PackedProbeHistoryGuide(g.x, g.y, g.z);
}

// Verify the motion vector as well as the camera projection so sliding objects reject stale lighting.
bool ReprojectProbePixel(ivec2 pixel, vec3 position, ivec2 extent, out vec2 previousPixel)
{
    previousPixel = vec2(pixel);
    bool valid    = true;
    if (hybrid.resolution.w == 0u)
    {
        vec4 clip     = hybrid.previousProjectionView * vec4(position, 1.0);
        previousPixel = (.5 * clip.xy / max(clip.w, 1e-20) + .5) * vec2(extent) - .5;
        vec2 motion   = texelFetch(receiverMotion, pixel, 0).xy * .5 * vec2(extent);
        valid         = clip.w > 0.0 && all(lessThanEqual(abs(previousPixel - vec2(pixel) - motion), vec2(1.0)))
                     && all(greaterThan(previousPixel, vec2(-1))) && all(lessThan(previousPixel, vec2(extent)));
    }
    return valid;
}
