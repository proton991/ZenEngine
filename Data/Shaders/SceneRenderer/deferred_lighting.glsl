#include "../Common/bindless_heap.glsl"
#include "../Common/linear_to_srgb.glsl"
#include "../Common/gbuffer.glsl"

layout(set = 1, binding = 0, std140) uniform uGBufferData
{
    mat4 inverseViewProjection;
    vec4 worldOrigin; // w: 1 writes linear HDR for forward composition instead of the display color
}
gbuffer;
layout(set = 1, binding = 1) uniform sampler2D normalMap;
layout(set = 1, binding = 2) uniform sampler2D albedoMap;
layout(set = 1, binding = 3) uniform sampler2D metallicRoughnessMap;
layout(set = 1, binding = 4) uniform sampler2D emissiveOcclusionMap;
layout(set = 1, binding = 5) uniform sampler2D depthMap;
layout(set = 1, binding = 6) uniform samplerCube envIrradianceMap;
layout(set = 1, binding = 7) uniform samplerCube envPrefilteredMap;
layout(set = 1, binding = 8) uniform sampler2D lutBRDFMap;
#if defined(HARDWARE_SHADOWS) || defined(PIPELINE_SHADOWS)
layout(set = 4, binding = 3) uniform sampler2D shadowReceiverPosition;
#endif

layout(location = 0) out vec4 outFragColor;
#ifdef RECEIVER_LIGHT_VISIBILITY
// Shadow results for layers resting on this receiver (decals, forward_material.glsl): bit i of x
// marks scene light i as exact, bit i of y as visible. Ray results are always exact; a shadow-map
// filter only where fully lit or fully shadowed, so resting layers recompute its penumbrae.
// Background and unrecorded lights stay 0. Only the visibility variants used when such a layer is
// drawn write it.
layout(location = 1) out uvec2 outLightVisibility;
#endif
#ifdef LIGHTING_CAPTURE
#    include "Graphics/Shared/LightingCapture.h"
layout(set = 4, binding = 2, std430) buffer LightingCapture
{
    vec4 components[];
};
layout(push_constant) uniform CaptureConstants
{
    uvec2 extent;
}
capture;
#endif

#include "../Common/scene_lighting.glsl"
#ifdef VOXEL_GI
#    include "../VoxelGI/gi_common.glsl"
#    ifdef LIGHTING_CAPTURE
vec3 captureDiffuseBounced = vec3(0), captureDiffuseEscaped = vec3(0);
#    endif
#    include "../ShadowMapping/scene_shadows.glsl"
#    include "../VoxelGI/gi_ray_totals.glsl"
#elif defined(SCENE_SHADOW_MAPS)
// PBR with scene shadow maps, while GI preparation is pending without HW RT.
#    include "../ShadowMapping/scene_shadows.glsl"
#endif
#ifdef HYBRID_GI
#    include "../VoxelGI/hybrid_composition.glsl"
#endif
const float PI = 3.14159265359;

// ---------- PBR Helpers ----------
float DistributionGGX(vec3 N, vec3 H, float roughness)
{
    float a      = roughness * roughness;
    float a2     = a * a;
    float NdotH  = max(dot(N, H), 0.0);
    float NdotH2 = NdotH * NdotH;
    float denom  = (NdotH2 * (a2 - 1.0) + 1.0);
    denom        = PI * denom * denom;
    return a2 / max(denom, 1e-12);
}

// Height-correlated Smith GGX visibility: G / (4 * NdotV * NdotL).
float VisibilitySmithGGX(float NdotV, float NdotL, float roughness)
{
    float a  = roughness * roughness;
    float a2 = a * a;
    float gv = NdotL * sqrt(NdotV * NdotV * (1.0 - a2) + a2);
    float gl = NdotV * sqrt(NdotL * NdotL * (1.0 - a2) + a2);
    return 0.5 / max(gv + gl, 1e-6);
}

vec3 FresnelSchlick(float cosTheta, vec3 F0)
{
    return F0 + (1.0 - F0) * pow(1.0 - cosTheta, 5.0);
}

vec3 IBLSpecularResponse(vec3 f0, vec2 brdf)
{
    vec3  single   = f0 * brdf.x + brdf.y;
    float escaped  = max(1.0 - brdf.x - brdf.y, 0.0);
    vec3  average  = f0 + (vec3(1.0) - f0) / 21.0;
    vec3  multiple = escaped * single * average / max(vec3(1.0) - average * escaped, vec3(1e-6));
    return single + multiple;
}

vec3 SamplePrefiltered(vec3 R, float roughness)
{
    float lod = roughness * float(textureQueryLevels(envPrefilteredMap) - 1);
    return textureLod(envPrefilteredMap, EnvironmentDirection(R), lod).rgb * sceneUbo.environment.x * sceneUbo.environment.z;
}

// ---------- Main ----------
void main()
{
// The G-buffer matches the viewport, so each fragment reads exactly its own texel.
// Filtering would blend positions and normals across silhouettes.
#define SURFACE_SAMPLE(map) texelFetch(map, ivec2(gl_FragCoord.xy), 0)
    float depth = SURFACE_SAMPLE(depthMap).r;
    // Authored near/far ranges can place valid geometry arbitrarily close to
    // depth one. Only the attachment's exact clear depth identifies background.
    if (depth >= 1.0)
    {
        discard;
    }
#if (defined(HARDWARE_SHADOWS) || defined(PIPELINE_SHADOWS)) && defined(HYBRID_GI)
    vec3 worldPos = texelFetch(shadowReceiverPosition, ivec2(gl_FragCoord.xy), 0).xyz;
#else
    vec3 relativePosition =
        ReconstructGBufferPosition(gl_FragCoord.xy, textureSize(depthMap, 0), depth, gbuffer.inverseViewProjection);
    vec3 worldPos = relativePosition + gbuffer.worldOrigin.xyz;
#    if defined(HARDWARE_SHADOWS) || defined(PIPELINE_SHADOWS)
    worldPos = texelFetch(shadowReceiverPosition, ivec2(gl_FragCoord.xy), 0).xyz;
#    endif
#endif
    vec3 N = DecodeGBufferNormal(SURFACE_SAMPLE(normalMap).rg);
#if defined(VOXEL_GI) || defined(SCENE_SHADOW_MAPS)
#    if defined(HYBRID_GI) && !defined(PIPELINE_SHADOWS)
    vec3 surfaceNormal = DecodeGBufferNormal(unpackUnorm2x16(texelFetch(hybridSurface, ivec2(gl_FragCoord.xy), 0).r));
#    elif !defined(HYBRID_GI)
    vec3  surfaceNormal = cross(dFdx(relativePosition), dFdy(relativePosition));
    float normalLength  = length(surfaceNormal);
    surfaceNormal       = normalLength > 1e-8 ? surfaceNormal / normalLength : N;
    if (dot(surfaceNormal, N) < 0)
    {
        surfaceNormal = -surfaceNormal;
    }
#    endif
#endif
    vec4 albRGBA = SURFACE_SAMPLE(albedoMap);
    vec3 albedo  = albRGBA.rgb;
    if (albRGBA.a < 0.1)
    {
        discard;
    }
    // Preserve scene depth for forward-rendered light markers.
    gl_FragDepth       = depth;

    vec4  mr           = SURFACE_SAMPLE(metallicRoughnessMap);
    float metallic     = clamp(mr.r, 0.0, 1.0);
    float roughness    = clamp(mr.g, 0.02, 1.0);
    float envRoughness = clamp(mr.g, 0.001, 1.0);

    vec3 V =
        sceneUbo.viewPosition.w < 0.5 ? normalize(sceneUbo.lightInfo.yzw) : normalize(sceneUbo.viewPosition.xyz - worldPos);
    float NdotV          = max(dot(N, V), 0.001);
    vec3  F0             = mix(vec3(0.04), albedo, metallic);
    float singleEss      = SmithGGXDirectionalAlbedo(NdotV, roughness);
    vec3  specEnergyComp = vec3(1.0) + F0 * ((1.0 - singleEss) / singleEss);

    // ---------- Direct Lighting ----------
    vec3 Lo = vec3(0.0);
#ifdef LIGHTING_CAPTURE
    vec3 directIrradiance = vec3(0.0);
#endif
#ifdef RECEIVER_LIGHT_VISIBILITY
    uvec2 lightVisibility = uvec2(0);
#endif
    int lightCount = int(sceneUbo.lightInfo.x);
#ifdef PIPELINE_SHADOWS
    // ReceiverVisibility marks both contributing binary and fractional lights in visibility.y.
    // Walk the set bits in scene order, followed by the separate wide camera-light slot.
    uvec4 receiverVisibility = texelFetch(receiverLightVisibility, ivec2(gl_FragCoord.xy), 0);
    uint  visibleLights      = receiverVisibility.y;
    bool  visibleWideCamera  = lightCount == MAX_SCENE_LIGHTS && receiverVisibility.z != 0u;
    while (visibleLights != 0u || visibleWideCamera)
    {
        int lightIndex = MAX_SCENE_LIGHTS;
        if (visibleLights != 0u)
        {
            int bit        = findLSB(visibleLights);
            visibleLights &= visibleLights - 1u;
            lightIndex     = bit == MAX_SCENE_LIGHTS - 1 && lightCount < MAX_SCENE_LIGHTS ? MAX_SCENE_LIGHTS : bit;
        }
        else
        {
            visibleWideCamera = false;
        }
#else
    for (int i = 0; i <= lightCount; ++i)
    {
        int lightIndex = i == lightCount ? MAX_SCENE_LIGHTS : i;
#endif
        SceneLight light = lightIndex == MAX_SCENE_LIGHTS ? sceneUbo.cameraLight : sceneUbo.lights[lightIndex];
        vec3       L;
        float      distanceToLight;
        vec3       radiance = EvaluateLight(light, worldPos, L, distanceToLight);
        float      NdotL    = max(dot(N, L), 0.0);
        if (NdotL <= 0.0 || !any(greaterThan(radiance, vec3(0.0))))
        {
            continue;
        }

        vec3 visibility = vec3(1.0);
#if defined(PIPELINE_SHADOWS) && defined(HYBRID_GI)
        bool wideCamera = lightIndex == MAX_SCENE_LIGHTS && lightCount == MAX_SCENE_LIGHTS;
        uint bit        = uint(min(lightIndex, MAX_SCENE_LIGHTS - 1));
        bool exact      = wideCamera ? receiverVisibility.z == 1u : ((receiverVisibility.x >> bit) & 1u) != 0u;
        if (!exact && kTraceMaterialLayers)
        {
            vec3 surfaceNormal = DecodeGBufferNormal(unpackUnorm2x16(texelFetch(hybridSurface, ivec2(gl_FragCoord.xy), 0).r));
            visibility = CachedLightOccluded(lightIndex, worldPos, surfaceNormal, light)
                           ? vec3(0.0)
                           : HardwareLightTransmittance(worldPos, surfaceNormal, light);
        }
#elif defined(PIPELINE_SHADOWS)
        visibility = PipelineLightVisibility(receiverVisibility, lightIndex, worldPos, surfaceNormal, light);
#elif defined(VOXEL_GI) || defined(SCENE_SHADOW_MAPS)
        visibility = SceneLightVisibility(lightIndex, worldPos, surfaceNormal);
#endif
#ifdef RECEIVER_LIGHT_VISIBILITY
        // The camera light is not recorded. Only exact binary 0/1 results are reused by resting decals.
        if (lightIndex != MAX_SCENE_LIGHTS)
        {
            bool exactZero   = all(lessThanEqual(visibility, vec3(0.0)));
            bool exactOne    = all(greaterThanEqual(visibility, vec3(1.0)));
            bool exact       = exactZero || exactOne;
            lightVisibility  |= uvec2(exact ? 1u : 0u, exactOne ? 1u : 0u) << uint(lightIndex);
        }
#endif
        // Occluded lights have no material response. Retain their exact visibility above for forward reuse.
        if (all(lessThanEqual(visibility, vec3(0.0))))
        {
            continue;
        }
        vec3  H         = normalize(V + L);
        float HdotV     = max(dot(H, V), 0.0);
        float D         = DistributionGGX(N, H, roughness);
        float Vis       = VisibilitySmithGGX(NdotV, NdotL, roughness);
        vec3  F         = FresnelSchlick(HdotV, F0);
        vec3  specular  = D * Vis * F * specEnergyComp;

        vec3 kD         = (vec3(1.0) - FresnelSchlick(HdotV, vec3(0.04))) * (1.0 - metallic);
        vec3 diffuse    = albedo / PI;

        Lo             += (kD * diffuse + specular) * radiance * NdotL * visibility;
#ifdef LIGHTING_CAPTURE
        directIrradiance += radiance * NdotL * visibility / PI;
#endif
    }
#ifdef RECEIVER_LIGHT_VISIBILITY
    outLightVisibility = lightVisibility;
#endif

    // ---------- IBL ----------
    vec4  emissiveOccl = SURFACE_SAMPLE(emissiveOcclusionMap);
    vec3  emissive     = emissiveOccl.rgb;
    float ao           = clamp(emissiveOccl.a, 0.0, 1.0);
    vec2 brdf = texture(lutBRDFMap, vec2(NdotV, roughness)).rg;
    vec3 R    = reflect(-V, N);
    vec3 kD   = vec3((1.0 - 0.04) * (1.0 - DiffuseSchlickWeight(NdotV)) * (1.0 - metallic));
#if defined(VOXEL_GI) && defined(HYBRID_GI)
    // Indirect diffuse off (GI tracing panel) keeps the unoccluded environment, as without GI.
    vec3 sky    = vec3(0);
    vec3 bounce = vec3(0);
    if (gi.indirect.x > 0.5)
    {
        sky    = HybridSky(ivec2(gl_FragCoord.xy));
        bounce = texelFetch(hybridBounce, ivec2(gl_FragCoord.xy), 0).rgb;
    }
    else
    {
        sky = texture(envIrradianceMap, EnvironmentDirection(N)).rgb * sceneUbo.environment.x * sceneUbo.environment.z;
    }
    vec3 diffuseIBL       = (bounce + sky) * albedo;
    vec4 reflected        = texelFetch(hybridSpecular, ivec2(gl_FragCoord.xy), 0);
    vec3 prefilteredColor = reflected.a > 0.0 ? SamplePrefiltered(R, envRoughness) * reflected.a : vec3(0.0);
    prefilteredColor      = max(prefilteredColor + reflected.rgb, vec3(0));
#    ifdef LIGHTING_CAPTURE
    captureDiffuseEscaped = sky;
    captureDiffuseBounced = bounce;
#    endif
#else
    vec3 irradiance       = texture(envIrradianceMap, EnvironmentDirection(N)).rgb * sceneUbo.environment.x * sceneUbo.environment.z;
    vec3 prefilteredColor = SamplePrefiltered(R, envRoughness);
    vec3 diffuseIBL       = irradiance * albedo;
#endif
    vec3 specularIBL = prefilteredColor * IBLSpecularResponse(F0, brdf);
    vec3 ambient     = (kD * diffuseIBL * ao) + (specularIBL * ao);

    bool unlit       = mr.b >= (254.5 / 255.0);
    if (unlit)
    {
        Lo       = vec3(0);
        ambient  = vec3(0);
        emissive = albedo;
    }
    vec3 color = Lo + ambient + emissive;
#ifdef LIGHTING_CAPTURE
    uvec2 pixel = uvec2(gl_FragCoord.xy);
    if (all(lessThan(pixel, capture.extent)))
    {
        uint index            = (pixel.x + capture.extent.x * pixel.y) * ZEN_LIGHTING_CAPTURE_COMPONENTS;
        components[index + 0] = vec4(color, 1);
        components[index + 1] = vec4(Lo, 1);
        components[index + 2] = vec4(kD * diffuseIBL * ao, 1);
        components[index + 3] = vec4(specularIBL * ao, 1);
        components[index + 4] = vec4(emissive, 1);
        components[index + 7] = vec4(directIrradiance, 1);
#    ifdef VOXEL_GI
        components[index + 5] = vec4(kD * (captureDiffuseEscaped * albedo) * ao, 1);
        components[index + 6] = vec4(kD * (captureDiffuseBounced * albedo) * ao, 1);
        components[index + 8] = vec4(captureDiffuseEscaped, 1);
        components[index + 9] = vec4(captureDiffuseBounced, 1);
#    else
        components[index + 5] = vec4(kD * diffuseIBL * ao, 1);
        components[index + 6] = vec4(0, 0, 0, 1);
        components[index + 8] = vec4(irradiance, 1);
        components[index + 9] = vec4(0, 0, 0, 1);
#    endif
    }
#endif

    if (gbuffer.worldOrigin.w > 0.5)
    {
        // The forward tone map follows. Unlit display-referred colors take the inverse tone
        // curve, as forward_material.glsl encodes them, so they keep their authored values.
        color = unlit ? clamp(color, 0.0, 1.0) / max(vec3(1.0) - clamp(color, 0.0, 1.0), vec3(1.0 / 65504.0))
                      : clamp(color, 0.0, 65504.0);
    }
    else
    {
        // simple Reinhard tone mapping
        if (!unlit)
        {
            color = color / (color + vec3(1.0));
        }
        color = LinearToSRGB(color);
    }

    outFragColor = vec4(color, 1.0);
#ifdef GI_COUNT_RAY_SLOT
    RecordGIRays();
#endif
}
