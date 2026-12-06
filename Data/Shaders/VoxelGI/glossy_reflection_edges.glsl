void GlossyPixelGradient(ivec2 p, ivec2 axis, GIDenoiseGuide center, out vec3 position, out vec3 normal)
{
    ivec2          last = ivec2(hybrid.resolution.xy) - 1;
    GIDenoiseGuide lo   = DenoiseGuide(clamp(p - axis, ivec2(0), last));
    GIDenoiseGuide hi   = DenoiseGuide(clamp(p + axis, ivec2(0), last));
    // Take a one-sided derivative at a silhouette instead of sampling a different receiver.
    float a  = float(all(greaterThanEqual(p - axis, ivec2(0))) && DenoiseSurfaceWeight(center, lo) > 0.0);
    float b  = float(all(lessThanEqual(p + axis, last)) && DenoiseSurfaceWeight(center, hi) > 0.0);
    position = ((center.position - lo.position) * a + (hi.position - center.position) * b) / max(a + b, 1.0);
    normal   = ((center.normal - lo.normal) * a + (hi.normal - center.normal) * b) / max(a + b, 1.0);
}
// Coverage rays use the same alpha-tested geometry as shading rays.
uvec2 GlossyCoverageGeometry(vec3 origin, vec3 direction)
{
    float end;
    hitPayload.material = ~0u;
    if (HardwareRayInterval(origin, direction, 1e20, end))
    {
        hitPayload.skipNormalMap = kGlossyCoverageOnly;
        ZenTraceRay(sceneAccelerationStructure, 0u, ZEN_RAY_MASK_ALL, 0u, 0u, 0u, origin, 0.0, direction, end, 0);
    }
    return hitPayload.material == ~0u ? uvec2(~0u) : hitPayload.reflectedGeometry;
}
GIDenoiseGuide GlossySubpixelGuide(GIDenoiseGuide guide, mat2x3 dp, mat2x3 dn, vec2 offset)
{
    guide.position += dp * offset;
    guide.normal    = normalize(guide.normal + dn * offset);
    return guide;
}
vec4 GlossySubpixelShading(GIDenoiseGuide guide, uint seed, float sky, vec3 centerSky)
{
    vec3  direction = reflect(-DenoiseView(guide.position), guide.normal);
    float distance;
    uvec2 unused;
    vec4  value  = GlossyTraceRay(guide, direction, seed, true, false, distance, unused);
    value.rgb   += value.a * sky * (MaterialEnvironment(direction, guide.roughness) - centerSky);
    return value;
}
vec4 GlossyPixelMirror(ivec2 p, GIDenoiseGuide guide, uint seed)
{
    mat2x3 dp, dn;
    GlossyPixelGradient(p, ivec2(1, 0), guide, dp[0], dn[0]);
    GlossyPixelGradient(p, ivec2(0, 1), guide, dp[1], dn[1]);
    const vec2 offsets[4]      = {vec2(-.375, -.125), vec2(.125, -.375), vec2(.375, .125), vec2(-.125, .375)};
    float      sky             = sceneUbo.environment.x * sceneUbo.environment.z * gi.lighting.y;
    vec3       centerDirection = reflect(-DenoiseView(guide.position), guide.normal);
    vec3       centerSky       = MaterialEnvironment(centerDirection, guide.roughness);
    vec4       sum             = vec4(0);
    ivec2      base            = ivec2(floor(GlossyCoordinate(vec2(p))));
    vec4       coarse[4];
    uvec2      geometries[4];
    for (uint tap = 0u; tap < 4u; ++tap)
    {
        ivec2 q               = clamp(base + ivec2(tap & 1u, tap >> 1u), ivec2(0), ivec2(glossy.extent.xy) - 1);
        uint  index           = GlossyIndex(q);
        coarse[tap]           = glossyRaw[index * 2u];
        GlossyHistory history = glossyCurrent[index];
        bool          mirror  = history.position.w == guide.identity && unpackUnorm2x16(history.normal.z).x < glossy.control.w;
        geometries[tap]       = mirror ? floatBitsToUint(glossyRaw[index * 2u + 1u].zw) : uvec2(~0u);
    }
    uvec2 unresolved[4];
    vec2  firstOffset[4];
    uint  coverage[4], groupCount = 0u;
    for (uint i = 0u; i < 4u; ++i)
    {
        GIDenoiseGuide sampleGuide = GlossySubpixelGuide(guide, dp, dn, offsets[i]);
        vec3           direction   = reflect(-DenoiseView(sampleGuide.position), sampleGuide.normal);
        vec4           value       = vec4(0);
        if (hybrid.reflection.x == 0u)
        {
            // Specular occlusion alone uses the material-aware shadow mask and transmittance.
            float distance;
            uvec2 unused;
            value = GlossyTraceRay(sampleGuide, direction, seed, true, false, distance, unused);
        }
        else if (dot(sampleGuide.geometric, direction) > 0.0)
        {
            vec3  origin   = HybridTraceOrigin(sampleGuide.position, sampleGuide.geometric, 0.0);
            uvec2 geometry = GlossyCoverageGeometry(origin, direction);
            if (geometry == uvec2(~0u))
            {
                value.a = 1.0;
            }
            else
            {
                vec2  fraction = clamp(GlossyCoordinate(vec2(p) + offsets[i]) - vec2(base), vec2(0), vec2(1));
                vec3  low = vec3(1e20), high = vec3(-1e20);
                float weight = 0.0;
                for (uint tap = 0u; tap < 4u; ++tap)
                {
                    if (geometries[tap] == geometry)
                    {
                        vec2  tent  = mix(vec2(1) - fraction, fraction, vec2(tap & 1u, tap >> 1u));
                        float w     = max(tent.x * tent.y, 1e-4);
                        value      += w * coarse[tap];
                        weight     += w;
                        low         = min(low, coarse[tap].rgb);
                        high        = max(high, coarse[tap].rgb);
                    }
                }
                // Coverage alone cannot reconstruct shading detail within one surface, such as a cast shadow.
                bool shadingEdge = any(greaterThan(high - low, .18 * max(high, vec3(0)) + vec3(.008)));
                if (weight > 0.0 && !shadingEdge)
                {
                    value /= weight;
                }
                else
                {
                    value      = vec4(0);
                    uint group = 0u;
                    while (group < groupCount && unresolved[group] != geometry)
                    {
                        ++group;
                    }
                    if (group == groupCount)
                    {
                        unresolved[group]  = geometry;
                        coverage[group]    = 0u;
                        firstOffset[group] = offsets[i];
                        ++groupCount;
                    }
                    ++coverage[group];
                }
            }
        }
        // Composition adds centerSky times the escape fraction. Preserve each sample's own sky direction.
        value.rgb += value.a * sky * (MaterialEnvironment(direction, guide.roughness) - centerSky);
        sum       += value;
    }
    for (uint group = 0u; group < groupCount; ++group)
    {
        // Use one shading sample per reflected surface and weight it by exact subpixel coverage.
        // A partial group uses a sample that hit that geometry. A fully covered pixel uses its center.
        vec2 offset  = coverage[group] == 4u ? vec2(0) : firstOffset[group];
        vec4 value   = GlossySubpixelShading(GlossySubpixelGuide(guide, dp, dn, offset), seed, sky, centerSky);
        sum         += float(coverage[group]) * value;
    }
    return 0.25 * sum;
}
