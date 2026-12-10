#include "../Common/material_surface.glsl"
#include "../Common/hdr_storage.glsl"
#include "../Common/gbuffer.glsl"
#ifdef HYBRID_RECEIVER
#    include "material_camera.glsl"
#endif
layout(location = 0) out vec2 outNormal;
layout(location = 1) out vec4 outAlbedo;
layout(location = 2) out vec4 outMetallicRoughness;
layout(location = 3) out vec4 outEmissiveOcclusion;
#ifdef HYBRID_RECEIVER
layout(location = 4) out uvec2 outReceiver;
layout(location = 5) out vec2 outMotion;
layout(location = 6) out vec4 outPosition;
layout(location = 16) in vec4 inPreviousClip;
layout(location = 17) in vec4 inCurrentClip;
#endif
layout(std140, set = 1, binding = 2) readonly buffer MaterialBuffer
{
    Material materialData[];
};
#ifdef GPU_CULLED_DRAW
layout(push_constant) uniform uMaterialPushConstant
{
    layout(offset = 0) uint uMaterialIndex;
};
#    ifdef HYBRID_RECEIVER
layout(location = 18) flat in uint inNodeIndex;
#    endif
#else
layout(push_constant) uniform Constants
{
    uint uNodeIndex;
    uint uMaterialIndex;
};
#endif


void main()
{
#if defined(GPU_CULLED_DRAW) && defined(HYBRID_RECEIVER)
    uint uNodeIndex = inNodeIndex;
#endif
    vec4 surfaceProperties  = materialData[uMaterialIndex].surfaceProperties;
    vec4 materialProperties = materialData[uMaterialIndex].materialProperties;
    vec4 textureSampling    = materialData[uMaterialIndex].textureSampling;
    vec2 sampling           = textureSampling.xy;
    bool doubleSided        = materialProperties.z > 0.5;
    vec3 geomNormal         = GeometricNormal(doubleSided);
    int  normalTexIndex     = materialData[uMaterialIndex].normalTexIndex;
    int  normalTexSet       = materialData[uMaterialIndex].normalTexSet;
    vec3 normal             = MappedSurfaceNormal(geomNormal, normalTexIndex, normalTexSet,
                                                  materialData[uMaterialIndex].textureTransforms[2], sampling,
                                                  materialData[uMaterialIndex].normalEncoding.x, surfaceProperties.z,
                                                  doubleSided);
#ifdef HYBRID_RECEIVER
    // Orient the receiver plane using the mesh, independently of the normal map.
    vec3 geometric = TriangleNormal(geomNormal);
#endif
    vec4 albedo = materialData[uMaterialIndex].baseColorFactor * inColor
                * MaterialBoundTexture(materialData[uMaterialIndex].bcTexIndex,
                                       materialData[uMaterialIndex].textureTransforms[0], sampling, 0,
                                       materialData[uMaterialIndex].bcTexSet, inUV, inUV1);
#ifdef GBUFFER_ALPHA_MASK
    // Specular-glossiness coverage comes from the diffuse texture, as in the forward pass that
    // depth-tests against these receivers.
    float coverage =
        surfaceProperties.w > 0.5
            ? materialData[uMaterialIndex].diffuseFactor.a * inColor.a
                  * MaterialBoundFeatureTexture(materialData[uMaterialIndex].featureTextures[2], sampling, 2, inUV, inUV1).a
            : albedo.a;
    if ((surfaceProperties.y == 1.0 && coverage < surfaceProperties.x)
        || (surfaceProperties.y == 2.0 && coverage < textureSampling.z))
    {
        discard;
    }
#endif
    vec4 mr = MaterialBoundTexture(materialData[uMaterialIndex].mrTexIndex,
                                   materialData[uMaterialIndex].textureTransforms[1], sampling, 1,
                                   materialData[uMaterialIndex].mrTexSet, inUV, inUV1);
    vec3 emission = materialData[uMaterialIndex].emissiveFactor.rgb
                  * MaterialBoundTexture(materialData[uMaterialIndex].emissiveTexIndex,
                                         materialData[uMaterialIndex].textureTransforms[4], sampling, 4,
                                         materialData[uMaterialIndex].emissiveTexSet, inUV, inUV1)
                        .rgb;
    float occlusion = MaterialBoundTexture(materialData[uMaterialIndex].occlusionTexIndex,
                                           materialData[uMaterialIndex].textureTransforms[3], sampling, 3,
                                           materialData[uMaterialIndex].aoTexSet, inUV, inUV1)
                          .r;
    occlusion = mix(1.0, occlusion, materialProperties.x);
#ifdef HYBRID_RECEIVER
    // Forward-only layers are excluded from the CPU draw list. Hardware culling handles
    // single-sided geometry; preserve the logical facing for two-sided/mirrored receivers.
    bool facing = gl_FrontFacing == (inOrientation >= 0.0);
    outReceiver = uvec2(packUnorm2x16(EncodeGBufferNormal(geometric)), (uNodeIndex + 1u) * 2u + (facing ? 1u : 0u));
    // Keep NDC motion at full precision; the position's unused w carries previous clip w.
    // A nonpositive previous w identifies receivers behind the previous camera.
    outMotion   = inPreviousClip.w > 0.0 ? inPreviousClip.xy / inPreviousClip.w - inCurrentClip.xy / inCurrentClip.w : vec2(0);
    outPosition = vec4(inWorldPos, inPreviousClip.w);
#endif
    float metallic  = materialData[uMaterialIndex].metallicFactor * mr.b;
    float roughness = materialData[uMaterialIndex].roughnessFactor * mr.g;
#ifdef HYBRID_RECEIVER
    roughness = clamp(roughness, 0.001, 1.0);
    if (surfaceProperties.w > 0.5)
    {
        vec4 specRough = MaterialSpecularRoughness(
            materialData[uMaterialIndex].specularGlossiness,
            MaterialBoundFeatureTexture(materialData[uMaterialIndex].featureTextures[3], sampling, 3, inUV, inUV1));
        roughness = specRough.a;
    }
#endif
    outNormal            = EncodeGBufferNormal(normal);
    outAlbedo            = vec4(albedo.rgb, 1);
    outMetallicRoughness = vec4(metallic, roughness, materialProperties.y, 0);
    outEmissiveOcclusion = vec4(ClampHDRStorage(emission), occlusion);
#ifdef HYBRID_RECEIVER
    if (materialProperties.y < 0.5)
    {
        float clearcoatFactor  = materialData[uMaterialIndex].clearcoatSheenSpecular.x;
        float anisotropyFactor = materialData[uMaterialIndex].iridescenceAnisotropy.z;
        if (clearcoatFactor > 0.0 || anisotropyFactor > 0.0)
        {
            float clearcoat = 0.0;
            float clearcoatRoughness = 1.0;
            vec3  coatN = geomNormal;
            if (clearcoatFactor > 0.0)
            {
                clearcoat = clearcoatFactor
                          * MaterialBoundFeatureTexture(materialData[uMaterialIndex].featureTextures[4], sampling, 4, inUV,
                                                        inUV1)
                                .r;
                clearcoatRoughness =
                    clamp(materialData[uMaterialIndex].clearcoatSheenSpecular.y
                              * MaterialBoundFeatureTexture(materialData[uMaterialIndex].featureTextures[5], sampling, 5, inUV,
                                                            inUV1)
                                    .g,
                          0.001, 1.0);
                MaterialTextureData coatBinding = materialData[uMaterialIndex].featureTextures[6];
                if (coatBinding.properties.x >= 0.0)
                {
                    vec2 coatBasisUV = MaterialTransformedUV(materialData[uMaterialIndex].textureTransforms[2], 2, normalTexSet,
                                                             inUV, inUV1);
                    bool backface    = doubleSided && !(gl_FrontFacing == (inOrientation >= 0.0));
                    mat3 coatBasis   = SurfaceBasis(geomNormal, coatBasisUV, true, backface);
                    vec3 mapped      = MaterialNormalVector(
                        MaterialBoundFeatureTexture(coatBinding, sampling, 6, inUV, inUV1).xyz,
                        materialData[uMaterialIndex].normalEncoding.y, coatBinding.properties.z);
                    coatN = SafeNormalize(coatBasis * mapped, geomNormal);
                }
            }
            float anisotropy = anisotropyFactor;
            vec2  direction  = vec2(1, 0);
            vec3  tangent    = vec3(1, 0, 0);
            if (anisotropyFactor > 0.0)
            {
                if (materialData[uMaterialIndex].featureTextures[13].properties.x >= 0.0)
                {
                    vec3 texel = MaterialBoundFeatureTexture(materialData[uMaterialIndex].featureTextures[13], sampling, 13,
                                                             inUV, inUV1)
                                     .rgb;
                    direction  = texel.rg * 2.0 - 1.0;
                    direction  = dot(direction, direction) > 1e-8 ? normalize(direction) : vec2(1, 0);
                    anisotropy *= texel.b;
                }
                float rotation = materialData[uMaterialIndex].iridescenceAnisotropy.w;
                vec2  anisoDir = mat2(cos(rotation), sin(rotation), -sin(rotation), cos(rotation)) * direction;
                bool  backface = doubleSided && !(gl_FrontFacing == (inOrientation >= 0.0));
                vec2  tangentUV =
                    normalTexIndex >= 0
                        ? MaterialTransformedUV(materialData[uMaterialIndex].textureTransforms[2], 2, normalTexSet, inUV, inUV1)
                        : MaterialBindingUV(0, materialData[uMaterialIndex].bcTexSet);
                mat3 basis = SurfaceBasis(normal, tangentUV, true, backface);
                tangent    = SafeNormalize(basis[0] * anisoDir.x + basis[1] * anisoDir.y, basis[0]);
            }
            if (clearcoat > 0.0 && clearcoatRoughness < roughness && anisotropy == 0.0)
            {
                outMetallicRoughness.ba =
                    EncodeGBufferCoat(ViewFacingMappedNormal(coatN, geomNormal, MaterialViewDirection(inWorldPos)));
                outAlbedo.a = EncodeGBufferCoatRoughness(clearcoatRoughness);
            }
            else if (anisotropy > 0.0)
            {
                outMetallicRoughness.ba = EncodeGBufferAnisotropy(normal, tangent, anisotropy);
            }
        }
    }
#endif
}
