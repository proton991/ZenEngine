#ifndef ZEN_LUMEN_PROBE_GLOSSY
#define ZEN_LUMEN_PROBE_GLOSSY
// The filtered glossy reflection at a pixel, read as the anchored gather reads it. The Lumen gather blends it with the
// probe lobe; the Lumen history reads its weight to tell how much of the per-pixel sources' specular the gather added.
// Include after glossy_reflection.glsl with GLOSSY_FILTER_READ.
void LumenGlossySample(ivec2 pixel, GIDenoiseGuide guide, out vec4 value, out float weight)
{
    value  = vec4(0);
    weight = 0.0;
    if (GlossyReceiver(guide))
    {
        vec2  coordinate = GlossyCoordinate(vec2(pixel));
        ivec2 base       = ivec2(floor(coordinate));
        vec2  fraction   = fract(coordinate);
        for (uint tap = 0u; tap < 4u; ++tap)
        {
            ivec2          q         = clamp(base + ivec2(tap & 1u, tap >> 1u), ivec2(0), ivec2(glossy.extent.xy) - 1);
            uint           index     = GlossyIndex(q);
            GIDenoiseGuide other     = GlossyHistoryGuide(glossyCurrent[index]);
            vec2           bilinear  = mix(vec2(1) - fraction, fraction, vec2(tap & 1u, tap >> 1u));
            float          w         = bilinear.x * bilinear.y;
            w                       *= DenoiseSurfaceWeight(guide, other) * DenoiseLobeWeight(guide, other);
            value                   += glossyFiltered[index] * w;
            weight                  += w;
        }
    }
}
// A glossy sample weight above this counts as coverage.
const float kLumenGlossyMinWeight = .001;
// The probe lobe's share of the specular over the band below the glossy roughness limit.
float LumenProbeBlend(GIDenoiseGuide guide)
{
    return smoothstep(glossy.control.z - .05, glossy.control.z, guide.roughness);
}
#endif
