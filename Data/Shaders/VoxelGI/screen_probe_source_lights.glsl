#ifndef ZEN_SCREEN_PROBE_SOURCE_LIGHTS
#define ZEN_SCREEN_PROBE_SOURCE_LIGHTS
layout(std430, set = 1, binding = 131) readonly buffer ScreenProbeSourceLights
{
    vec4  sourceLights[2u * ZEN_ENVIRONMENT_MAX_SOURCES];
    uvec4 sourceDispatch[2];
};

// Maximum prefiltered-cubemap roughness that can be sampled at `direction` without bleeding
// separated compact HDR sources back into the residual sky.
float GlossyResidualSkySafeRoughness(vec3 direction, float targetRoughness)
{
    float maxCos = -1.0;
    for (int source = 0; source < int(ZEN_ENVIRONMENT_MAX_SOURCES); ++source)
    {
        vec4 src = sourceLights[2 * source];
        if (src.w <= 0.0)
        {
            break;
        }
        maxCos = max(maxCos, dot(direction, src.xyz));
    }
    float sinHalf = sqrt(max(0.5 * (1.0 - maxCos), 0.0));
    return clamp(0.25 * sinHalf - 0.04, 0.0, targetRoughness);
}
#endif
#ifdef SCREEN_PROBE_SOURCE_SPECULAR
layout(set = 1, binding = 128) uniform sampler2D secondaryBRDFMap;

vec3 EvaluateProbeSourceSpecular(vec3 normal, vec3 view, float metallic, float roughness, vec3 energy, vec3 direction)
{
    vec3  result = vec3(0.0);
    float nl     = dot(normal, direction);
    if (nl > 0.0)
    {
        float alpha        = roughness * roughness;
        float alphaSquared = alpha * alpha;
        float k            = 0.5 * alpha;
        float nv           = clamp(dot(normal, view), 0.01, 1.0);
        float f0           = mix(0.04, 1.0, clamp(metallic, 0.0, 1.0));
        vec2  brdf         = textureLod(secondaryBRDFMap, vec2(nv, roughness), 0.0).rg;
        float response     = max(f0 * brdf.x + brdf.y, 1e-5);
        vec3  halfway      = normalize(view + direction);
        float nh           = max(dot(normal, halfway), 0.0);
        float grazing      = 1.0 - max(dot(view, halfway), 0.0);
        float squared      = grazing * grazing;
        float fresnel      = f0 + (1.0 - f0) * squared * squared * grazing;
        float d            = 1.0 + (alphaSquared - 1.0) * nh * nh;
        float lobe =
            fresnel * alphaSquared / (HYBRID_PI * d * d) * nl / (4.0 * (nl * (1.0 - k) + k) * (nv * (1.0 - k) + k));
        result = energy * (lobe / response);
    }
    return result;
}

vec3 EvaluateProbeSourceSpecularAniso(vec3  normal,
                                      vec3  tangent,
                                      vec3  bitangent,
                                      vec3  view,
                                      float metallic,
                                      float roughness,
                                      float anisotropy,
                                      vec3  energy,
                                      vec3  direction)
{
    vec3  result = vec3(0.0);
    float nl     = dot(normal, direction);
    if (nl > 0.0)
    {
        float ab       = clamp(roughness * roughness, 0.001, 1.0);
        float at       = mix(ab, 1.0, anisotropy * anisotropy);
        float nv       = clamp(dot(normal, view), 0.01, 1.0);
        float f0       = mix(0.04, 1.0, clamp(metallic, 0.0, 1.0));
        vec2  brdf     = textureLod(secondaryBRDFMap, vec2(nv, roughness), 0.0).rg;
        float single   = f0 * brdf.x + brdf.y;
        float escaped  = max(1.0 - brdf.x - brdf.y, 0.0);
        float average  = f0 + (1.0 - f0) / 21.0;
        float response = max(single + escaped * single * average / max(1.0 - average * escaped, 1e-6), 1e-5);
        vec3  halfway  = normalize(view + direction);
        float nh       = clamp(dot(normal, halfway), 0.001, 1.0);
        float th       = dot(tangent, halfway);
        float bh       = dot(bitangent, halfway);
        float a2       = at * ab;
        vec3  df       = vec3(ab * th, at * bh, a2 * nh);
        float w2       = a2 / max(dot(df, df), 1e-12);
        float dAniso   = a2 * w2 * w2 / HYBRID_PI;
        float ggxV     = nl * length(vec3(at * dot(tangent, view), ab * dot(bitangent, view), nv));
        float ggxL     = nv * length(vec3(at * dot(tangent, direction), ab * dot(bitangent, direction), nl));
        float vAniso   = clamp(0.5 / max(ggxV + ggxL, 1e-6), 0.0, 1.0);
        float grazing  = 1.0 - max(dot(view, halfway), 0.0);
        float squared  = grazing * grazing;
        float fresnel  = f0 + (1.0 - f0) * squared * squared * grazing;
        float essRough = clamp(sqrt(sqrt(0.5 * (at * at + ab * ab))), 0.04, 1.0);
        float ess      = SmithGGXDirectionalAlbedo(nv, essRough);
        float msScale  = 1.0 + f0 * ((1.0 - ess) / max(ess, 0.12));
        float lobe     = fresnel * dAniso * vAniso * nl * msScale;
        result         = energy * (lobe / response);
    }
    return result;
}

vec3 UnoccludedProbeSourceSpecular(vec3 normal, vec3 view, float metallic, float roughness)
{
    vec3 specular = vec3(0.0);
    if (sourceLights[0].w > 0.0)
    {
        for (int source = 0; source < int(ZEN_ENVIRONMENT_MAX_SOURCES); ++source)
        {
            vec4 dir = sourceLights[2 * source];
            if (dir.w <= 0.0)
            {
                break;
            }
            specular +=
                EvaluateProbeSourceSpecular(normal, view, metallic, roughness, sourceLights[2 * source + 1].rgb, dir.xyz);
        }
    }
    return specular;
}
#endif
