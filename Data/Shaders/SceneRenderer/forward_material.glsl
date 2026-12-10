#include "../Common/material_surface.glsl"
#include "../Common/material_lighting.glsl"
#include "../Common/scene_lighting.glsl"
#ifdef VOXEL_GI
#    include "../VoxelGI/gi_common.glsl"
#    ifdef LIGHTING_CAPTURE
vec3 captureDiffuseBounced = vec3(0), captureDiffuseEscaped = vec3(0);
#    endif
#    include "../ShadowMapping/scene_shadows.glsl"
#    include "../VoxelGI/gi_ray_totals.glsl"
#endif
#ifdef HYBRID_HARDWARE_PROVIDER
#    include "../VoxelGI/hybrid_provider.glsl"
#endif
// ForwardDrawCache selects this only when every omitted lobe is disabled.
layout(constant_id = 0) const bool basicForwardMaterial = false;
#include "material_camera.glsl"
#if !defined(HYBRID_HARDWARE_PROVIDER)
struct NodeData
{
    mat4 modelMatrix;
    mat4 normalMatrix;
    vec4 surfaceScale;
};
layout(std140, set = 1, binding = 1) readonly buffer NodeBuffer
{
    NodeData nodesData[];
};
layout(std140, set = 1, binding = 2) readonly buffer MaterialBuffer
{
    Material materialData[];
};
#endif
layout(set = 3, binding = 1) uniform samplerCube envIrradianceMap;
layout(set = 3, binding = 2) uniform samplerCube envPrefilteredMap;
layout(set = 3, binding = 3) uniform sampler2D lutBRDFMap;
layout(set = 3, binding = 4) uniform sampler2D opaqueColorMap;
layout(set = 3, binding = 5) uniform samplerCube envSourceMap;
layout(set = 3, binding = 6) uniform sampler2D scatterLightingMap;
layout(set = 3, binding = 7) uniform sampler2D scatterPositionMap;
layout(push_constant) uniform Constants
{
#ifdef GPU_FORWARD_DRAW
    uint unusedNodeIndex;
    uint unusedMaterialIndex;
#else
    uint uNodeIndex;
    uint uMaterialIndex;
#endif
    uint uTopology;
#ifdef LIGHTING_CAPTURE
    uint  padding;
    uvec2 captureExtent;
#endif
};
#ifdef GPU_FORWARD_DRAW
layout(location = 16) flat in uvec2 inForwardIdentity;
#    define uNodeIndex     inForwardIdentity.x
#    define uMaterialIndex (inForwardIdentity.y & 0x7fffffffu)
#    define uRestingDecal  ((inForwardIdentity.y & 0x80000000u) != 0u)
#else
#    define uRestingDecal  ((uTopology & 8u) != 0u)
#endif
#ifdef LIGHTING_CAPTURE
#    include "Graphics/Shared/LightingCapture.h"
layout(set = 4, binding = 2, std430) buffer LightingCapture
{
    vec4 components[];
};
#endif
layout(location = 0) out vec4 outColor;
#if defined(HYBRID_GI)
// The deferred receiver's exact shadow results (deferred_lighting.glsl); zero when no deferred pass ran.
layout(set = 4, binding = 4) uniform usampler2D receiverLightVisibility;
#endif
#ifdef HYBRID_GI
#    include "../VoxelGI/hybrid_composition.glsl"
layout(std140, set = 3, binding = 16) uniform uForwardReflection
{
    uint probeSpecular;
    uint forwardCacheKeys64;
};
float hybridSpecularVisibility = 1.0;
vec3  hybridReflectedRadiance  = vec3(0);
vec3  hybridDiffuseBounce      = vec3(0);

// The opaque receiver's shading normal and roughness, for reflection reuse by decals.
layout(set = 3, binding = 14) uniform sampler2D hybridNormal;
layout(set = 3, binding = 15) uniform sampler2D hybridRoughness;

// A blended layer resting on the visible receiver (a decal) inherits its reconstructed diffuse
// lighting and its shadow-ray results, as deferred decals do (HybridLayerRests).
bool HybridReceiverSupports(vec3 normal, bool tracedGI)
{
    ivec2 p         = ivec2(gl_FragCoord.xy);
    float depth     = texelFetch(hybridDepth, p, 0).r;
    uvec2 surface   = texelFetch(hybridSurface, p, 0).rg;
    vec3  ng        = DecodeGBufferNormal(unpackUnorm2x16(surface.x));
    vec3  fragment  = (uViewMatrix * vec4(inWorldPos, 1.0)).xyz;
    float receiverZ = (uProjMatrix[3][2] - depth * uProjMatrix[3][3]) / (depth * uProjMatrix[2][3] - uProjMatrix[2][2]);
    vec3  receiver  = uProjMatrix[3][3] > 0.5 ? vec3(fragment.xy, receiverZ) : fragment * (receiverZ / fragment.z);
    return depth < 1.0 && surface.y != 0u
        && HybridLayerRests(fragment, receiver, mat3(uViewMatrix) * ng, dot(ng, normal), tracedGI, 0.5 * gi.gridMinVoxelSize.w);
}

bool HybridReceiverReflects(vec3 normal, float roughness)
{
    ivec2 p = ivec2(gl_FragCoord.xy);
    vec4  surface = texelFetch(hybridRoughness, p, 0);
    return !(probeSpecular != 0u && GBufferHasCoat(surface))
        && HybridLayerLobeMatches(DecodeGBufferNormal(texelFetch(hybridNormal, p, 0).rg), surface.g, normal, roughness);
}
#else
const float hybridSpecularVisibility = 1.0;
const vec3  hybridReflectedRadiance  = vec3(0);
const vec3  hybridDiffuseBounce      = vec3(0);
#endif

vec3 Prefiltered(vec3 direction, float roughness)
{
    vec3 env = hybridSpecularVisibility > 0.0
                 ? textureLod(envPrefilteredMap, EnvironmentDirection(direction),
                              roughness * float(textureQueryLevels(envPrefilteredMap) - 1))
                           .rgb
                       * sceneUbo.environment.x * sceneUbo.environment.z * hybridSpecularVisibility
                 : vec3(0.0);
    return max(env + hybridReflectedRadiance, vec3(0));
}

// Non-base lobes (anisotropy, clearcoat, retroreflection, sheen) sample envPrefilteredMap at a
// different direction or roughness than the isotropic base lobe subtracted into hybridReflectedRadiance.
// Use non-negative scene bounce irradiance (rather than clamping signed base-lobe residuals) for the
// occluded fraction so chromatic sky residuals never bleed onto grazing rims.
vec3 PrefilteredLobe(vec3 direction, float roughness)
{
    vec3 env = textureLod(envPrefilteredMap, EnvironmentDirection(direction),
                          roughness * float(textureQueryLevels(envPrefilteredMap) - 1))
                   .rgb
             * sceneUbo.environment.x * sceneUbo.environment.z;
    return max(env * hybridSpecularVisibility + hybridDiffuseBounce * (1.0 - hybridSpecularVisibility), vec3(0));
}

vec3 SheenEnvironment(MaterialSurface s, vec3 N, vec3 V)
{
    vec3 result = vec3(0.0);
    if (max(max(s.sheenColor.r, s.sheenColor.g), s.sheenColor.b) > 0.0)
    {
        vec3  axis = abs(N.z) < 0.999 ? vec3(0, 0, 1) : vec3(0, 1, 0);
        vec3  T    = normalize(cross(axis, N));
        vec3  B    = cross(N, T);
        float nv   = max(dot(N, V), 1e-5);
        for (uint sampleIndex = 0; sampleIndex < 64; ++sampleIndex)
        {
            float u        = (float(sampleIndex) + 0.5) / 64.0;
            float phi      = float(sampleIndex) * 2.399963229728653;
            float sinTheta = pow(u, (s.sheenRoughness * s.sheenRoughness) / (1.0 + 2.0 * s.sheenRoughness * s.sheenRoughness));
            float cosTheta = sqrt(max(1.0 - sinTheta * sinTheta, 0.0));
            vec3  H        = T * (sinTheta * cos(phi)) + B * (sinTheta * sin(phi)) + N * cosTheta;
            float vh       = max(dot(V, H), 0.0);
            vec3  L        = reflect(-V, H);
            float nl       = max(dot(N, L), 0.0);
            if (nl > 0.0 && vh > 0.0)
            {
                // Integrate the solid angle represented by this Charlie half-vector sample.
                // Point sampling the source cube aliases compact lights into isolated glints.
                vec3  cubeDir    = EnvironmentSourceDirection(L);
                float major      = max(max(abs(cubeDir.x), abs(cubeDir.y)), abs(cubeDir.z));
                float size       = float(textureSize(envSourceMap, 0).x);
                float texelOmega = 4.0 * major * major * major / (size * size);
                float pdf        = D_Charlie(s.sheenRoughness, cosTheta) * cosTheta / (4.0 * vh);
                float lod        = -0.5 * log2(max(64.0 * pdf * texelOmega, 1e-20));
                result += max(textureLod(envSourceMap, cubeDir, lod).rgb * sceneUbo.environment.x * sceneUbo.environment.z
                                      * hybridSpecularVisibility
                                  + hybridDiffuseBounce * (1.0 - hybridSpecularVisibility),
                              vec3(0))
                        * V_Sheen(nl, nv, s.sheenRoughness) * nl * 4.0 * vh / max(cosTheta, 1e-5);
            }
        }
        result *= s.sheenColor / 64.0;
    }
    return result;
}

#if defined(HYBRID_HARDWARE_PROVIDER) && !defined(GPU_FORWARD_DRAW)
#    include "forward_glass_refraction.glsl"
#endif

vec3 Refraction(MaterialSurface s, vec3 N, vec3 V)
{
    vec3  modelScale  = nodesData[uNodeIndex].surfaceScale.xyz;
    float halfSpread  = (s.ior - 1.0) * 0.025 * s.dispersion;
    vec3  iors        = vec3(max(s.ior - halfSpread, 1.0), s.ior, s.ior + halfSpread);
    vec3  transmitted = vec3(0.0);
    float distance    = 0.0;
    for (int channel = 0; channel < 3; ++channel)
    {
        vec3 ray = refract(-V, N, 1.0 / iors[channel]) * s.thickness * modelScale;
        if (channel == 1)
        {
            distance = length(ray);
        }
        vec4  projected = uProjViewMatrix * vec4(inWorldPos + ray, 1.0);
        vec2  uv        = projected.xy / max(projected.w, 1e-6) * 0.5 + 0.5;
        float lod = log2(float(textureSize(opaqueColorMap, 0).x)) * s.roughness * clamp(2.0 * iors[channel] - 2.0, 0.0, 1.0);
        transmitted[channel] = projected.w > 0.0 && all(greaterThanEqual(uv, vec2(0))) && all(lessThanEqual(uv, vec2(1)))
                                 ? textureLod(opaqueColorMap, uv, lod)[channel]
                                 : Prefiltered(SafeNormalize(ray, -V), s.roughness)[channel];
    }
    return transmitted * s.diffuse * VolumeAttenuation(s, distance);
}

// Burley diffusion profile and single-scattering conversion follow the
// Khronos Sample Renderer implementation of KHR_materials_volume_scatter.
vec3 GatherVolumeScatter(MaterialSurface s)
{
    vec3  radius         = s.attenuationDistance * s.multiscatterColor;
    float maximum        = max(max(radius.r, radius.g), radius.b);
    vec2  texel          = 1.0 / vec2(textureSize(scatterLightingMap, 0));
    vec2  uv             = gl_FragCoord.xy * texel;
    vec4  center         = textureLod(scatterLightingMap, uv, 0.0);
    vec4  centerPosition = textureLod(scatterPositionMap, uv, 0.0);
    vec4  offset         = inverse(uProjViewMatrix) * vec4((uv + vec2(texel.x, 0)) * 2.0 - 1.0, gl_FragCoord.z, 1.0);
    float metersPerPixel = distance(inWorldPos, offset.xyz / offset.w);
    vec3  result         = center.rgb;
    if (maximum > metersPerPixel && metersPerPixel > 1e-8)
    {
        vec3  d           = max(radius, vec3(maximum * 0.001)) * (0.25 / M_PI) / 1.04;
        float largestD    = max(max(d.r, d.g), d.b);
        vec3  accumulated = vec3(0.0);
        vec3  weights     = vec3(0.0);
        for (uint sampleIndex = 0; sampleIndex < 64; ++sampleIndex)
        {
            float u        = (float(sampleIndex) + 0.5) / 64.0;
            float r        = u < 0.25 ? -largestD * log(1.0 - u * 4.0) : -3.0 * largestD * log(1.0 - (u - 0.25) / 0.75);
            float phi      = float(sampleIndex) * 2.399963229728653;
            vec2  sampleUV = uv + vec2(cos(phi), sin(phi)) * r / metersPerPixel * texel;
            if (any(lessThan(sampleUV, vec2(0))) || any(greaterThan(sampleUV, vec2(1))))
            {
                continue;
            }
            vec4 lighting = textureLod(scatterLightingMap, sampleUV, 0.0);
            vec4 position = textureLod(scatterPositionMap, sampleUV, 0.0);
            if (lighting.w != center.w || position.w != centerPosition.w)
            {
                continue;
            }
            float worldDistance  = distance(position.xyz, centerPosition.xyz);
            vec3  profile        = (exp(-worldDistance / d) + exp(-worldDistance / (3.0 * d))) / (4.0 * d);
            float pdf            = (exp(-r / largestD) + exp(-r / (3.0 * largestD))) / (4.0 * largestD);
            vec3  weight         = profile / max(pdf, 1e-8);
            accumulated         += lighting.rgb * weight;
            weights             += weight;
        }
        result = accumulated / max(weights, vec3(1e-8));
    }
    return result * s.diffuseTransmissionColor;
}

MaterialSurface ReadBasicForwardMaterialSurface(uint materialIndex, vec2 sampling, vec4 baseColor)
{
    MaterialSurface s;
    s.baseColor = baseColor;
    vec4 mr     = MaterialBoundTexture(materialData[materialIndex].mrTexIndex,
                                       materialData[materialIndex].textureTransforms[1], sampling, 1,
                                       materialData[materialIndex].mrTexSet, inUV, inUV1);
    s.metallic  = clamp(materialData[materialIndex].metallicFactor * mr.b, 0.0, 1.0);
    s.roughness = clamp(materialData[materialIndex].roughnessFactor * mr.g, 0.001, 1.0);
    vec4  specularColorIor = materialData[materialIndex].specularColorIor;
    bool  infiniteIor      = specularColorIor.w == 0.0;
    s.ior                  = infiniteIor ? 1e6 : max(specularColorIor.w, 1.0);
    float dielectricF0     = infiniteIor ? 1.0 : sq((s.ior - 1.0) / (s.ior + 1.0));
    float specularWeight   = materialData[materialIndex].clearcoatSheenSpecular.w
                           * MaterialBoundFeatureTexture(materialData[materialIndex].featureTextures[0], sampling, 0, inUV,
                                                         inUV1)
                                 .a;
    vec3 specularColor = specularColorIor.rgb
                       * MaterialBoundFeatureTexture(materialData[materialIndex].featureTextures[1], sampling, 1, inUV, inUV1)
                             .rgb;
    s.dielectricF0             = min(vec3(dielectricF0) * specularColor, vec3(1.0)) * specularWeight;
    s.dielectricF90            = infiniteIor ? min(specularColor, vec3(1.0)) * specularWeight : vec3(specularWeight);
    s.f0                       = mix(s.dielectricF0, s.baseColor.rgb, s.metallic);
    s.f90                      = mix(s.dielectricF90, vec3(1.0), s.metallic);
    s.diffuse                  = s.baseColor.rgb * (1.0 - s.metallic);
    s.emissive                 = materialData[materialIndex].emissiveFactor.rgb
                               * MaterialBoundTexture(materialData[materialIndex].emissiveTexIndex,
                                                      materialData[materialIndex].textureTransforms[4], sampling, 4,
                                                      materialData[materialIndex].emissiveTexSet, inUV, inUV1)
                                     .rgb;
    s.ao                       = mix(1.0,
                                     MaterialBoundTexture(materialData[materialIndex].occlusionTexIndex,
                                                          materialData[materialIndex].textureTransforms[3], sampling, 3,
                                                          materialData[materialIndex].aoTexSet, inUV, inUV1)
                                         .r,
                                     materialData[materialIndex].materialProperties.x);
    s.clearcoat                = 0.0;
    s.clearcoatRoughness       = 1.0;
    s.sheenColor               = vec3(0.0);
    s.sheenRoughness           = 1.0;
    s.transmission             = 0.0;
    s.thickness                = 0.0;
    s.modelScale               = vec3(1.0);
    s.attenuationDistance      = 0.0;
    s.attenuationColor         = vec3(1.0);
    s.dispersion               = 0.0;
    s.iridescence              = 0.0;
    s.iridescenceIor           = 1.3;
    s.iridescenceThickness     = 0.0;
    s.anisotropy               = 0.0;
    s.anisotropyDirection      = vec2(1.0, 0.0);
    s.diffuseTransmission      = 0.0;
    s.diffuseTransmissionColor = vec3(0.0);
    s.multiscatterColor        = vec3(0.0);
    s.retroreflection          = 0.0;
    return s;
}

vec3 BasicSurfaceIBLFresnel(MaterialSurface s, vec2 brdf)
{
    vec3  single   = s.f0 * brdf.x + s.f90 * brdf.y;
    float escaped  = max(1.0 - brdf.x - brdf.y, 0.0);
    vec3  average  = s.f0 + (s.f90 - s.f0) / 21.0;
    vec3  multiple = escaped * single * average / max(vec3(1.0) - average * escaped, vec3(1e-6));
    return single + multiple;
}

vec3 BasicSurfaceDirect(MaterialSurface s, vec3 N, vec3 V, vec3 L, float directEss, float distribution)
{
    vec3  H              = SafeNormalize(V + L, N);
    float nl             = max(dot(N, L), 0.0);
    float nv             = max(dot(N, V), 1e-5);
    float vh             = max(dot(V, H), 0.0);
    vec3  F              = F_Schlick(s.f0, s.f90, vh);
    float alpha          = s.roughness * s.roughness;
    float brdf           = V_GGX(nl, nv, alpha) * distribution;
    vec3  specEnergyComp = vec3(1.0) + s.f0 * ((1.0 - directEss) / max(directEss, 0.12));
    vec3  diffuseF       = F_Schlick(s.dielectricF0, s.dielectricF90, vh);
    return nl * (F * brdf * specEnergyComp + (vec3(1.0) - diffuseF) * s.diffuse / M_PI);
}

void main()
{
    uint topology           = uTopology & 3u;
    bool displayLinear      = (uTopology & 4u) != 0u;
    vec4 surfaceProperties  = materialData[uMaterialIndex].surfaceProperties;
    vec4 materialProperties = materialData[uMaterialIndex].materialProperties;
    vec4 textureSampling    = materialData[uMaterialIndex].textureSampling;
    // Quad-uniform single-sided backface discard before texture fetches and tangent reconstruction.
    if (topology == 2u && (materialProperties.z < 0.5 || materialData[uMaterialIndex].volumeIridescence.x > 0.0)
        && !(gl_FrontFacing == (inOrientation >= 0.0)))
    {
        discard;
    }
    // Early alpha discard before normal mapping, tangent reconstruction, and secondary texture fetches.
    vec4 earlyBaseColor = materialData[uMaterialIndex].baseColorFactor * inColor
                        * MaterialBoundTexture(materialData[uMaterialIndex].bcTexIndex,
                                               materialData[uMaterialIndex].textureTransforms[0], textureSampling.xy, 0,
                                               materialData[uMaterialIndex].bcTexSet, inUV, inUV1);
    if ((surfaceProperties.y == 1.0 && earlyBaseColor.a < surfaceProperties.x)
        || (surfaceProperties.y == 2.0 && earlyBaseColor.a <= 0.0)
        || (topology == 2u && textureSampling.z > 0.0 && earlyBaseColor.a >= textureSampling.z))
    {
        discard;
    }
    bool doubleSided = materialProperties.z > 0.5;
    vec3 geomN       = GeometricNormal(doubleSided);
    vec3 N;
    vec3 coatN;
    vec3 T;
    vec3 B;
    MaterialSurface s;
    if (basicForwardMaterial)
    {
        N     = MappedSurfaceNormal(geomN, materialData[uMaterialIndex].normalTexIndex,
                                    materialData[uMaterialIndex].normalTexSet,
                                    materialData[uMaterialIndex].textureTransforms[2], textureSampling.xy,
                                    materialData[uMaterialIndex].normalEncoding.x, surfaceProperties.z, doubleSided);
        coatN = geomN;
        s     = ReadBasicForwardMaterialSurface(uMaterialIndex, textureSampling.xy, earlyBaseColor);
        vec3 axis = abs(N.z) < 0.999 ? vec3(0, 0, 1) : vec3(0, 1, 0);
        T         = normalize(cross(axis, N));
        B         = cross(N, T);
    }
    else
    {
        Material material = materialData[uMaterialIndex];
        N                 = SurfaceNormal(material);
        coatN             = ClearcoatNormal(material);
        bool backface     = doubleSided && !(gl_FrontFacing == (inOrientation >= 0.0));
        // Missing mesh tangents use the normal texture's authored tangent space.
        vec2 tangentUV = material.normalTexIndex >= 0
                           ? MaterialTransformedUV(material, 2, material.normalTexSet, inUV, inUV1)
                           : MaterialBindingUV(0, material.bcTexSet);
        mat3 basis     = SurfaceBasis(N, tangentUV, true, backface);
        s              = ReadMaterialSurface(material);
        T              = SafeNormalize(basis[0] * s.anisotropyDirection.x + basis[1] * s.anisotropyDirection.y, basis[0]);
        B              = cross(N, T);
    }
#ifdef VOXEL_GI
    vec3 shadowNormal = geomN;
#    if defined(HYBRID_HARDWARE_PROVIDER)
    shadowNormal = TriangleNormal(shadowNormal);
#    endif
#endif
    s.modelScale = nodesData[uNodeIndex].surfaceScale.xyz;
    float alpha  = surfaceProperties.y == 2.0 ? s.baseColor.a : 1.0;
    vec3  color = s.baseColor.rgb;
#ifdef LIGHTING_CAPTURE
    vec3 capturedDirect = vec3(0), capturedDiffuse = vec3(0), capturedSpecular = vec3(0), capturedEmission = color;
    vec3 capturedSky = vec3(0), capturedBounce = vec3(0), capturedDirectIrradiance = vec3(0);
    captureDiffuseEscaped = vec3(0);
    captureDiffuseBounced = vec3(0);
#endif
    if (materialProperties.y < 0.5 && (topology == 2 || dot(inNormal, inNormal) > 1e-12))
    {
        vec3  V                = MaterialViewDirection(inWorldPos);
        vec3  smoothCoatNormal = geomN;
        float coatCosine       = 0.0;
        if (!basicForwardMaterial)
        {
            coatCosine = abs(dot(coatN, V));
            coatN      = ViewFacingMappedNormal(coatN, smoothCoatNormal, V);
        }
        float nv   = max(dot(N, V), 1e-5);
        vec2  brdf = texture(lutBRDFMap, vec2(nv, s.roughness)).rg;
        vec3  iblF = basicForwardMaterial ? BasicSurfaceIBLFresnel(s, brdf) : SurfaceIBLFresnel(s, nv, brdf);
#if defined(HYBRID_HARDWARE_PROVIDER) && !defined(GPU_FORWARD_DRAW)
        if (!basicForwardMaterial && s.thickness > 0.0 && s.transmission > 0.0 && s.iridescence == 0.0 && s.metallic == 0.0)
        {
            // Resolve the dielectric interface with the same Fresnel law used at the traced exit.
            float f0         = sq((s.ior - 1.0) / (s.ior + 1.0));
            float exact      = ForwardGlassFresnel(nv, 1.0, s.ior);
            float angular    = (exact - f0) / max(1.0 - f0, 1e-6);
            vec3  interfaceF = mix(s.dielectricF0, s.dielectricF90, clamp(angular, 0.0, 1.0));
            iblF             = mix(interfaceF, iblF, s.roughness * s.roughness);
        }
#endif
        float essRough  = s.roughness;
        if (!basicForwardMaterial && s.anisotropy > 0.0)
        {
            float ab = clamp(s.roughness * s.roughness, 1e-3, 1.0);
            float at = mix(ab, 1.0, s.anisotropy * s.anisotropy);
            essRough = clamp(sqrt(sqrt(0.5 * (at * at + ab * ab))), 0.04, 1.0);
        }
        float directEss          = SmithGGXDirectionalAlbedo(nv, essRough);
        vec3  irradiance         = vec3(0.0);
        uvec2 receiverVisibility = uvec2(0);
#ifdef VOXEL_GI
#    ifdef HYBRID_GI
        // Only the matching receiver or a resting decal may reuse screen GI.
        // Other layers retain PBR/environment lighting and their own shadow queries.
        bool receiverLayer    = topology == 2u && s.transmission == 0.0;
        bool reconstructed    = gl_HelperInvocation
                             || (receiverLayer && surfaceProperties.y != 2.0
                                 && HybridReceiverMatches(uNodeIndex, gl_FrontFacing == (inOrientation >= 0.0)));
        bool hardwareDiffuse  = (uint(gi.indirect.y) & 9u) == 9u;
        bool hardwareSpecular = (uint(gi.indirect.y) & 18u) != 0u;
        bool decal            = receiverLayer && surfaceProperties.y == 2.0;
        bool supported        = decal && HybridReceiverSupports(shadowNormal, hardwareDiffuse);
        bool diffuse          = reconstructed || supported;
        // Resting within the ray-traced reconstruction's own plane limit.
        bool resting = decal && hardwareSpecular && (hardwareDiffuse ? supported : HybridReceiverSupports(shadowNormal, true));
        bool reflected = reconstructed || (resting && HybridReceiverReflects(N, s.roughness));
        // Indirect diffuse off (GI tracing panel) keeps the unoccluded environment, as without GI.
        bool indirect = gi.indirect.x > 0.5;
        if (!(indirect && diffuse))
        {
            irradiance = texture(envIrradianceMap, EnvironmentDirection(N)).rgb * sceneUbo.environment.x * sceneUbo.environment.z;
        }
#        ifdef LIGHTING_CAPTURE
        captureDiffuseEscaped = irradiance;
#        endif
        if (indirect && diffuse)
        {
            hybridDiffuseBounce = texelFetch(hybridBounce, ivec2(gl_FragCoord.xy), 0).rgb;
            irradiance          = hybridDiffuseBounce;
        }
        if (diffuse)
        {
            // A split fringe reuses shadows only from its own core. Verified coplanar resting decals
            // (excluded from the TLAS) reuse the underlying receiver's exact binary shadow bits;
            // non-resting floating translucent layers keep their own shadow rays.
            bool sameNode      = texelFetch(hybridSurface, ivec2(gl_FragCoord.xy), 0).g / 2u == uNodeIndex + 1u;
            receiverVisibility = (reconstructed || !hardwareDiffuse || (uRestingDecal && supported))
                                  && (textureSampling.z <= 0.0 || sameNode)
                                   ? texelFetch(receiverLightVisibility, ivec2(gl_FragCoord.xy), 0).rg
                                   : uvec2(0);
            vec3 escaped       = indirect ? HybridSky(ivec2(gl_FragCoord.xy)) : irradiance;
            irradiance         = indirect ? irradiance + escaped : irradiance;
#        ifdef LIGHTING_CAPTURE
            captureDiffuseEscaped = escaped;
            captureDiffuseBounced = irradiance - captureDiffuseEscaped;
#        endif
        }
        if (reflected)
        {
            hybridSpecularVisibility = texelFetch(hybridSpecular, ivec2(gl_FragCoord.xy), 0).a;
            hybridReflectedRadiance  = texelFetch(hybridSpecular, ivec2(gl_FragCoord.xy), 0).rgb;
        }
#    else
        irradiance = texture(envIrradianceMap, EnvironmentDirection(N)).rgb * sceneUbo.environment.x * sceneUbo.environment.z;
#    endif
#else
        irradiance = texture(envIrradianceMap, EnvironmentDirection(N)).rgb * sceneUbo.environment.x * sceneUbo.environment.z;
#endif
        vec3 diffuseF      = mix(s.dielectricF0, s.dielectricF90, DiffuseSchlickWeight(nv));
        if (!basicForwardMaterial && s.iridescence > 0.0)
        {
            diffuseF = iblF;
        }
        vec3 diffuseFactor = basicForwardMaterial
                               ? (vec3(1.0) - diffuseF) * s.diffuse
                               : (vec3(1.0) - diffuseF) * s.diffuse * (1.0 - s.transmission) * (1.0 - s.diffuseTransmission);
        color              = diffuseFactor * irradiance;
#ifdef LIGHTING_CAPTURE
        capturedDiffuse    = color;
        capturedSky        = captureDiffuseEscaped * diffuseFactor;
        capturedBounce     = captureDiffuseBounced * diffuseFactor;
#endif
        vec3 reflectionN = N;
        if (!basicForwardMaterial && s.anisotropy > 0.0)
        {
            vec3  anisotropicN = SafeNormalize(cross(cross(B, V), B), N);
            float bend         = 1.0 - s.anisotropy * (1.0 - s.roughness);
            reflectionN        = SafeNormalize(mix(anisotropicN, N, bend * bend * bend * bend), N);
        }
#ifdef HYBRID_GI
        bool useDenoisedAniso = reflected;
        bool traceCoat        = !basicForwardMaterial && probeSpecular != 0u && reflected && !decal && s.clearcoat > 0.0
                             && GBufferHasCoat(texelFetch(hybridRoughness, ivec2(gl_FragCoord.xy), 0));
#else
        bool useDenoisedAniso = false;
        bool traceCoat        = false;
#endif
        vec3 baseDirection = reflect(-V, reflectionN);
        vec3 baseSpecular  = (!basicForwardMaterial && s.anisotropy > 0.0 && !useDenoisedAniso)
                               ? PrefilteredLobe(baseDirection, s.roughness)
                               : Prefiltered(baseDirection, s.roughness);
#ifdef HYBRID_GI
        if (traceCoat)
        {
            // A resolved mirror stores its full radiance in RGB, including escaping sky,
            // so its alpha cannot represent visibility for the broad substrate lobe.
            vec3 unoccluded =
                texture(envIrradianceMap, EnvironmentDirection(N)).rgb * sceneUbo.environment.x * sceneUbo.environment.z;
            vec3 skyFraction =
                indirect ? clamp((irradiance - hybridDiffuseBounce) / max(unoccluded, vec3(1e-6)), 0.0, 1.0) : vec3(1);
            vec3 environment = textureLod(envPrefilteredMap, EnvironmentDirection(baseDirection),
                                          s.roughness * float(textureQueryLevels(envPrefilteredMap) - 1))
                                   .rgb
                             * sceneUbo.environment.x * sceneUbo.environment.z;
            baseSpecular     = environment * skyFraction + hybridDiffuseBounce;
        }
#endif
#if defined(HYBRID_HARDWARE_PROVIDER) && !defined(GPU_FORWARD_DRAW)
        vec3 tracedRefraction = vec3(0.0);
        vec3 tracedBackIrr    = vec3(0.0);
        bool hasTracedBackIrr = false;
        if (!basicForwardMaterial && (s.transmission > 0.0 || s.diffuseTransmission > 0.0) && !gl_HelperInvocation)
        {
            bool traceFrontRefl = s.transmission > 0.0 && s.anisotropy <= 0.0 && s.roughness < 0.25;
            vec3 frontRefl;
            ForwardEvaluateGlass(s, N, shadowNormal, V, traceFrontRefl, frontRefl, tracedRefraction, tracedBackIrr);
            hasTracedBackIrr = s.transmission <= 0.0 && s.diffuseTransmission > 0.0;
            if (traceFrontRefl)
            {
                baseSpecular = frontRefl;
            }
        }
#endif
        color += baseSpecular * iblF;
        if (!basicForwardMaterial && s.retroreflection > 0.0)
        {
            vec3 retroV = reflect(-V, N);
            vec3 retroN = N;
            if (s.anisotropy > 0.0)
            {
                vec3  bent = SafeNormalize(cross(cross(B, retroV), B), N);
                float bend = 1.0 - s.anisotropy * (1.0 - s.roughness);
                retroN     = SafeNormalize(mix(bent, N, bend * bend * bend * bend), N);
            }
            color += s.retroreflection * (PrefilteredLobe(reflect(-retroV, retroN), s.roughness) - baseSpecular) * iblF;
        }
        if (!basicForwardMaterial && s.diffuseTransmission > 0.0)
        {
#if defined(HYBRID_HARDWARE_PROVIDER) && !defined(GPU_FORWARD_DRAW)
            vec3 backIrradiance =
                hasTracedBackIrr
                    ? tracedBackIrr
                    : texture(envIrradianceMap, EnvironmentDirection(-N)).rgb * sceneUbo.environment.x * sceneUbo.environment.z;
#else
            vec3 backIrradiance =
                texture(envIrradianceMap, EnvironmentDirection(-N)).rgb * sceneUbo.environment.x * sceneUbo.environment.z;
#endif
            color += (vec3(1.0) - SurfaceFresnel(s, nv)) * backIrradiance * (1.0 - s.metallic) * (1.0 - s.transmission)
                   * s.diffuseTransmissionColor * s.diffuseTransmission * VolumeAttenuation(s, DiffuseVolumeThickness(s))
                   * (vec3(1.0) - MultiscatterToSingleScatter(s.multiscatterColor));
        }
        if (!basicForwardMaterial && s.transmission > 0.0)
        {
#if defined(HYBRID_HARDWARE_PROVIDER) && !defined(GPU_FORWARD_DRAW)
            color += (vec3(1.0) - iblF) * (!basicForwardMaterial && !gl_HelperInvocation ? tracedRefraction : Refraction(s, N, V))
                   * s.transmission;
#else
            color += (vec3(1.0) - iblF) * Refraction(s, N, V) * s.transmission;
#endif
        }
        if (!basicForwardMaterial)
        {
            color = color * SheenLayerScale(s, nv, nv) + SheenEnvironment(s, N, V);
        }
        color         *= s.ao;
        vec3 coatSpec  = vec3(0.0);
        if (!basicForwardMaterial && s.clearcoat > 0.0)
        {
            float coatNV   = dot(coatN, V);
            coatSpec       = F_Schlick(vec3(0.04), coatCosine);
            vec3 direction = reflect(-V, coatN);
            vec3 coatRefl =
                traceCoat ? Prefiltered(direction, s.clearcoatRoughness) : PrefilteredLobe(direction, s.clearcoatRoughness);
            vec2 coatBRDF = texture(lutBRDFMap, vec2(max(coatNV, 0.0), s.clearcoatRoughness)).rg;
            // The coating attenuates the base at the incident interface. Its reflected
            // radiance also includes the single-scattering albedo of the unit-Fresnel GGX lobe.
            float reflectedAlbedo = coatNV > 0.0 ? coatBRDF.x + coatBRDF.y : 0.0;
            if (traceCoat)
            {
                // Fraction of the projected GGX slopes whose reflection clears the smooth-surface horizon.
                // Linearize reflection around the coat normal and integrate the marginal slope density.
                vec3  geometric    = smoothCoatNormal;
                float horizon      = dot(direction, geometric);
                float alignment    = dot(geometric, coatN);
                vec3  slope        = coatNV * (geometric - alignment * coatN) + alignment * (V - coatNV * coatN);
                float width        = 2.0 * s.clearcoatRoughness * s.clearcoatRoughness * length(slope);
                float denominator  = length(vec2(horizon, width));
                reflectedAlbedo   *= denominator > 0.0 ? 0.5 + 0.5 * horizon / denominator : 0.5;
                // Smith masking of the normal-map relief at the smooth-surface horizon
                // (Estevez et al., Ray Tracing Gems, 2019).
                float cosine2    = alignment * alignment;
                float alpha2     = min(0.125 * (1.0 - cosine2) / max(cosine2, 1e-8), 1.0);
                float h2         = horizon * horizon;
                reflectedAlbedo *= 2.0 / (1.0 + sqrt(1.0 + alpha2 * max(1.0 - h2, 0.0) / max(h2, 1e-8)));
            }
            color = mix(color, coatRefl * reflectedAlbedo * s.ao, s.clearcoat * coatSpec);
        }
#ifdef LIGHTING_CAPTURE
        vec3 layer = vec3(SheenLayerScale(s, nv, nv) * s.ao);
        if (s.clearcoat > 0.0)
        {
            layer *= vec3(1.0) - s.clearcoat * coatSpec;
        }
        capturedDiffuse  *= layer;
        capturedSky      *= layer;
        capturedBounce   *= layer;
        capturedSpecular  = color - capturedDiffuse;
#endif
        // Precompute screen-space differentials once outside the light loop so per-light GGX
        // filtering runs analytically only for visible, lit lights without derivative control-flow constraints.
        vec3 dNdx        = dFdx(N);
        vec3 dNdy        = dFdy(N);
        vec3 dVdx        = dFdx(V);
        vec3 dVdy        = dFdy(V);
        vec3 dPdx        = dFdx(inWorldPos);
        vec3 dPdy        = dFdy(inWorldPos);
        int  lightCount  = int(sceneUbo.lightInfo.x);
        uint sceneMask   = lightCount >= 32 ? 0xffffffffu : ((1u << uint(lightCount)) - 1u);
        // Non-transmissive surfaces skip scene lights already proven occluded by the receiver's exact mask.
        bool canSkipOccluded = basicForwardMaterial || (s.transmission == 0.0 && s.diffuseTransmission == 0.0);
        uint pendingLights   = canSkipOccluded ? (sceneMask & (~receiverVisibility.x | receiverVisibility.y)) : sceneMask;
        bool pendingCamera   = sceneUbo.cameraLight.colorIntensity.w > 0.0;
        while (pendingLights != 0u || pendingCamera)
        {
            int i;
            if (pendingLights != 0u)
            {
                i              = findLSB(pendingLights);
                pendingLights &= pendingLights - 1u;
            }
            else
            {
                i             = lightCount;
                pendingCamera = false;
            }
            SceneLight light = i == lightCount ? sceneUbo.cameraLight : sceneUbo.lights[i];
            if (light.colorIntensity.w <= 0.0)
            {
                continue;
            }
            if (basicForwardMaterial || (s.clearcoat <= 0.0 && s.transmission <= 0.0 && s.diffuseTransmission <= 0.0))
            {
                if (int(light.directionType.w) != 0)
                {
                    vec3 toLight = light.positionRange.xyz - inWorldPos;
                    if (dot(N, toLight) <= 0.0)
                    {
                        continue;
                    }
                    float range = light.positionRange.w;
                    if (range > 0.0 && dot(toLight, toLight) >= range * range)
                    {
                        continue;
                    }
                }
                else if (dot(N, -light.directionType.xyz) <= 0.0)
                {
                    continue;
                }
            }
            vec3  L;
            float distanceToLight;
            vec3  radiance   = EvaluateLight(light, inWorldPos, L, distanceToLight);
            vec3  visibility = vec3(1.0);
            // All reflection lobes vanish below their surface. Transmission can light the back hemisphere.
            // Test that support before tracing, and evaluate the material only for visible lights.
            float nl  = dot(N, L);
            bool  lit = any(greaterThan(radiance, vec3(0.0)))
                     && (nl > 0.0
                         || (!basicForwardMaterial
                             && ((s.clearcoat > 0.0 && dot(coatN, L) > 0.0)
                                 || (nl < 0.0 && (s.transmission > 0.0 || s.diffuseTransmission > 0.0)))));
#ifdef VOXEL_GI
            // Visibility only scales a nonzero contribution, as the deferred pass skips lights behind it.
            // Helper lanes never contribute color.
            if (!gl_HelperInvocation && lit)
            {
                bool traced = nl > 0.0 && i < lightCount && ((receiverVisibility.x >> uint(i)) & 1u) != 0u;
                visibility  = traced ? vec3(float((receiverVisibility.y >> uint(i)) & 1u))
                                     : SceneLightVisibility(i == lightCount ? MAX_SCENE_LIGHTS : i, inWorldPos, shadowNormal);
            }
#endif
            vec3 direct = vec3(0.0);
            if (lit && any(greaterThan(visibility, vec3(0.0))))
            {
                vec3  dLdx = vec3(0.0);
                vec3  dLdy = vec3(0.0);
                if (int(light.directionType.w) != 0 && distanceToLight > 1e-6)
                {
                    float invDist = 1.0 / distanceToLight;
                    dLdx          = (L * dot(L, dPdx) - dPdx) * invDist;
                    dLdy          = (L * dot(L, dPdy) - dPdy) * invDist;
                }
                vec3  halfSum = V + L;
                float sumSq   = dot(halfSum, halfSum);
                vec3  H       = sumSq > 1e-12 ? halfSum * inversesqrt(sumSq) : N;
                float invH    = sumSq > 1e-12 ? inversesqrt(sumSq) : 0.0;
                vec3  duDx    = dVdx + dLdx;
                vec3  duDy    = dVdy + dLdy;
                vec3  dHdx    = (duDx - H * dot(H, duDx)) * invH;
                vec3  dHdy    = (duDy - H * dot(H, duDy)) * invH;
                float distribution =
                    PixelGGXDistribution(N, T, B, H, dHdx, dHdy, dNdx, dNdy, s.roughness * s.roughness);
                vec3 surfaceTerm = basicForwardMaterial ? BasicSurfaceDirect(s, N, V, L, directEss, distribution)
                                                        : SurfaceDirect(s, N, coatN, T, B, V, L, directEss, distribution);
                direct           = surfaceTerm * radiance * visibility;
            }
            color += direct;
#ifdef LIGHTING_CAPTURE
            capturedDirect           += direct;
            capturedDirectIrradiance += radiance * max(dot(N, L), 0.0) * visibility / M_PI;
#endif
        }
        if (!basicForwardMaterial && max(max(s.multiscatterColor.r, s.multiscatterColor.g), s.multiscatterColor.b) > 0.0
            && s.diffuseTransmission > 0.0)
        {
            color += GatherVolumeScatter(s) * (1.0 - s.metallic) * (1.0 - s.transmission)
                   * (vec3(1.0) - s.clearcoat * F_Schlick(vec3(0.04), max(dot(coatN, V), 0.0)));
        }
        vec3 emissionLayer = s.emissive;
        if (!basicForwardMaterial && s.clearcoat > 0.0)
        {
            emissionLayer *= vec3(1.0) - s.clearcoat * F_Schlick(vec3(0.04), max(dot(coatN, V), 0.0));
        }
        color += emissionLayer;
#ifdef LIGHTING_CAPTURE
        capturedEmission = emissionLayer;
#endif
    }
    else if (topology != 2 && materialProperties.y < 0.5)
    {
        color += s.emissive;
    }
#ifdef LIGHTING_CAPTURE
    if (topology == 2u && surfaceProperties.y != 2.0 && s.transmission == 0.0 && s.diffuseTransmission == 0.0
        && HybridReceiverMatches(uNodeIndex, gl_FrontFacing == (inOrientation >= 0.0))
        && all(lessThan(uvec2(gl_FragCoord.xy), captureExtent)))
    {
        uvec2 p               = uvec2(gl_FragCoord.xy);
        uint  index           = (p.x + captureExtent.x * p.y) * ZEN_LIGHTING_CAPTURE_COMPONENTS;
        components[index + 0] = vec4(color, 1);
        components[index + 1] = vec4(capturedDirect, 1);
        components[index + 2] = vec4(capturedDiffuse, 1);
        components[index + 3] = vec4(capturedSpecular, 1);
        components[index + 4] = vec4(capturedEmission, 1);
        components[index + 5] = vec4(capturedSky, 1);
        components[index + 6] = vec4(capturedBounce, 1);
        // Unmaterialed terms, as deferred_lighting.glsl records them.
        components[index + 7] = vec4(capturedDirectIrradiance, 1);
        components[index + 8] = vec4(captureDiffuseEscaped, 1);
        components[index + 9] = vec4(captureDiffuseBounced, 1);
    }
#endif
    // Unlit base colors are display-referred. Encode the inverse tone curve so
    // the common HDR composition preserves their authored colors.
    if (materialProperties.y > 0.5 && !displayLinear)
    {
        color = clamp(color, 0.0, 1.0) / max(vec3(1.0) - clamp(color, 0.0, 1.0), vec3(1.0 / 65504.0));
    }
    else if (materialProperties.y < 0.5 && displayLinear)
    {
        color = clamp(color, 0.0, 65504.0);
        color = color / (color + vec3(1.0));
    }
    outColor = vec4(clamp(color, 0.0, 65504.0), clamp(alpha, 0.0, 1.0));
#ifdef GI_COUNT_RAY_SLOT
    RecordGIRays();
#endif
}
