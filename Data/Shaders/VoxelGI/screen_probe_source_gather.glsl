#include "Graphics/Shared/EnvironmentSampling.h"
#ifndef SCREEN_PROBE_DIFFUSE_ONLY
#    define SCREEN_PROBE_SOURCE_SPECULAR
#endif
#include "screen_probe_source_lights.glsl"
#include "screen_probe_source_packing.glsl"
layout(set = 1, binding = 129) uniform usampler2D probeSourceVisibility;

void GatherProbeSourcesDiffuse(ivec2 pixel, vec3 normal, inout vec3 sky)
{
    if (sourceLights[0].w <= 0.0)
    {
        return;
    }
    uvec4 packed = SourceVisibilityChannels(texelFetch(probeSourceVisibility, pixel, 0));
    if (any(notEqual(packed, uvec4(0u))))
    {
        for (int source = 0; source < int(ZEN_ENVIRONMENT_MAX_SOURCES); ++source)
        {
            uint entry = packed[source];
            if (entry != 0u)
            {
                vec3  direction     = sourceLights[2 * source].xyz;
                float nl            = dot(normal, direction);
                vec3  transmittance = entry == 0xffffffffu ? vec3(1.0) : unpackUnorm4x8(entry).rgb;
                vec3  energy        = sourceLights[2 * source + 1].rgb * transmittance;
                sky                += energy * (max(nl, 0.0) / HYBRID_PI);
            }
        }
    }
}
#ifndef SCREEN_PROBE_DIFFUSE_ONLY
void GatherProbeSourcesWithGuide(ivec2    pixel,
                                 vec3     normal,
                                 vec3     specNormal,
                                 vec3     view,
                                 vec4     surface,
                                 float    roughness,
                                 inout vec3 sky,
                                 out vec3   specular)
{
    specular = vec3(0);
    if (sourceLights[0].w <= 0.0)
    {
        return;
    }
    uvec4 packed = SourceVisibilityChannels(texelFetch(probeSourceVisibility, pixel, 0));
    if (any(notEqual(packed, uvec4(0u))))
    {
        float metallic = GlossyMetallic(surface);
        vec3  tangent;
        vec3  bitangent;
        float anisotropy = DecodeGBufferAnisotropy(surface, normal, tangent, bitangent);
        for (int source = 0; source < int(ZEN_ENVIRONMENT_MAX_SOURCES); ++source)
        {
            uint entry = packed[source];
            if (entry != 0u)
            {
                vec3  direction     = sourceLights[2 * source].xyz;
                float nl            = dot(normal, direction);
                vec3  transmittance = entry == 0xffffffffu ? vec3(1.0) : unpackUnorm4x8(entry).rgb;
                vec3  energy        = sourceLights[2 * source + 1].rgb * transmittance;
                sky                += energy * (max(nl, 0.0) / HYBRID_PI);
                specular           += anisotropy > 0.0
                                        ? EvaluateProbeSourceSpecularAniso(normal, tangent, bitangent, view, metallic, roughness,
                                                                           anisotropy, energy, direction)
                                        : EvaluateProbeSourceSpecular(specNormal, view, metallic, roughness, energy, direction);
            }
        }
    }
}

void GatherProbeSourcesSpecular(ivec2    pixel,
                                vec3     normal,
                                vec3     specNormal,
                                vec3     view,
                                vec4     surface,
                                float    roughness,
                                out vec3 specular)
{
    specular = vec3(0);
    if (sourceLights[0].w <= 0.0)
    {
        return;
    }
    uvec4 packed = SourceVisibilityChannels(texelFetch(probeSourceVisibility, pixel, 0));
    if (any(notEqual(packed, uvec4(0u))))
    {
        float metallic = GlossyMetallic(surface);
        vec3  tangent;
        vec3  bitangent;
        float anisotropy = DecodeGBufferAnisotropy(surface, normal, tangent, bitangent);
        for (int source = 0; source < int(ZEN_ENVIRONMENT_MAX_SOURCES); ++source)
        {
            uint entry = packed[source];
            if (entry != 0u)
            {
                vec3 direction     = sourceLights[2 * source].xyz;
                vec3 transmittance = entry == 0xffffffffu ? vec3(1.0) : unpackUnorm4x8(entry).rgb;
                vec3 energy        = sourceLights[2 * source + 1].rgb * transmittance;
                specular          += anisotropy > 0.0
                                       ? EvaluateProbeSourceSpecularAniso(normal, tangent, bitangent, view, metallic, roughness,
                                                                          anisotropy, energy, direction)
                                       : EvaluateProbeSourceSpecular(specNormal, view, metallic, roughness, energy, direction);
            }
        }
    }
}
#endif

// The diffuse cosine and the GGX lobe weight each visible source's RGB transmittance independently.
void GatherProbeSources(ivec2 pixel, inout vec3 sky, out vec3 specular)
{
    specular = vec3(0);
    if (sourceLights[0].w <= 0.0)
    {
        return;
    }
    vec3 normal = HybridNormal(pixel);
#ifdef SCREEN_PROBE_DIFFUSE_ONLY
    GatherProbeSourcesDiffuse(pixel, normal, sky);
#else
    vec3  view       = normalize(sceneUbo.viewPosition.w < .5 ? sceneUbo.lightInfo.yzw
                                                              : sceneUbo.viewPosition.xyz - HybridPosition(pixel));
    vec4  surface    = texelFetch(receiverRoughness, pixel, 0);
    vec3  specNormal = GBufferHasCoat(surface) ? DecodeGBufferCoat(surface) : normal;
    float roughness =
        clamp(GBufferHasCoat(surface) ? DecodeGBufferCoatRoughness(texelFetch(receiverAlbedo, pixel, 0).a) : surface.g, 0.04,
              1.0);
    GatherProbeSourcesWithGuide(pixel, normal, specNormal, view, surface, roughness, sky, specular);
#endif
}
