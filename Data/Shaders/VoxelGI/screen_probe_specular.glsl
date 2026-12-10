layout(std430, set = 1, binding = 93) readonly buffer FilteredScreenProbeSpecular
{
    uvec2 filteredProbeSpecularData[];
};
// Octahedral edge extension reflects across the adjoining edge, including corner wrapping.
ivec2 ProbeWrapOct(ivec2 pixel, int side)
{
    if (pixel.x < 0 || pixel.x >= side)
    {
        pixel = ivec2(pixel.x < 0 ? -pixel.x - 1 : 2 * side - pixel.x - 1, side - pixel.y - 1);
    }
    if (pixel.y < 0 || pixel.y >= side)
    {
        pixel = ivec2(side - pixel.x - 1, pixel.y < 0 ? -pixel.y - 1 : 2 * side - pixel.y - 1);
    }
    return clamp(pixel, ivec2(0), ivec2(side - 1));
}
struct ProbeSpecularFootprint
{
    uint texels;
    vec2 fraction;
};
struct ProbeSpecularLookup
{
    ProbeSpecularFootprint lower;
    ProbeSpecularFootprint upper;
    float                  blend;
};
ProbeSpecularFootprint ProbeSpecularLevelFootprint(vec2 uv, uint level)
{
    uint  offset     = level == 0u ? 0u : 64u + (level - 1u) * 16u;
    int   side       = level == 0u ? 8 : 4;
    vec2  coordinate = uv * float(side) - .5;
    ivec2 base       = ivec2(floor(coordinate));
    uint  texels     = 0u;
    for (uint tap = 0u; tap < 4u; ++tap)
    {
        ivec2 delta = ivec2(tap & 1u, tap >> 1u);
        ivec2 pixel = ProbeWrapOct(base + delta, side);
        uint  texel = offset + uint(pixel.x + pixel.y * side);
        // Each of the four bilinear texels is an eight-bit offset within the probe atlas.
        texels |= texel << (8u * tap);
    }
    return ProbeSpecularFootprint(texels, fract(coordinate));
}
const float         kProbeSpecularMinRoughness = .4;
ProbeSpecularLookup PrepareProbeSpecularLookup(vec3 direction, float roughness)
{
    float                  level = clamp((roughness - kProbeSpecularMinRoughness) * 5.0, 0.0, 3.0);
    vec2                   uv    = EncodeGBufferNormal(direction);
    ProbeSpecularFootprint lower = ProbeSpecularLevelFootprint(uv, uint(level));
    float                  blend = fract(level);
    ProbeSpecularFootprint upper = lower;
    if (blend > 0.0)
    {
        upper = ProbeSpecularLevelFootprint(uv, uint(level) + 1u);
    }
    return ProbeSpecularLookup(lower, upper, blend);
}
vec4 ProbeSpecularLevel(uint address, ProbeSpecularFootprint footprint)
{
    vec2  inv   = vec2(1.0) - footprint.fraction;
    vec4  w     = vec4(inv.x * inv.y, footprint.fraction.x * inv.y, inv.x * footprint.fraction.y,
                       footprint.fraction.x * footprint.fraction.y);
    uvec2 p0    = filteredProbeSpecularData[address + bitfieldExtract(footprint.texels, 0, 8)];
    uvec2 p1    = filteredProbeSpecularData[address + bitfieldExtract(footprint.texels, 8, 8)];
    uvec2 p2    = filteredProbeSpecularData[address + bitfieldExtract(footprint.texels, 16, 8)];
    uvec2 p3    = filteredProbeSpecularData[address + bitfieldExtract(footprint.texels, 24, 8)];
    return vec4(unpackHalf2x16(p0.x), unpackHalf2x16(p0.y)) * w.x
         + vec4(unpackHalf2x16(p1.x), unpackHalf2x16(p1.y)) * w.y
         + vec4(unpackHalf2x16(p2.x), unpackHalf2x16(p2.y)) * w.z
         + vec4(unpackHalf2x16(p3.x), unpackHalf2x16(p3.y)) * w.w;
}
vec4 ProbeSpecular(uint index, ProbeSpecularLookup lookup)
{
    uint address = index * ZEN_SCREEN_PROBE_SPECULAR_TEXELS;
    vec4 value   = ProbeSpecularLevel(address, lookup.lower);
    if (lookup.blend > 0.0)
    {
        value = mix(value, ProbeSpecularLevel(address, lookup.upper), lookup.blend);
    }
    return value;
}
