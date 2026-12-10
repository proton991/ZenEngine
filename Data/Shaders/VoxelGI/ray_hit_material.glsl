#ifndef ZEN_RAY_HIT_MATERIAL
#define ZEN_RAY_HIT_MATERIAL
#include "hybrid_ray_result.glsl"
// ABI mirrors Graphics/Shared/RayHitShading.h.
struct RayHitVertex
{
    vec4 normal;
    vec4 tangent;
    vec4 color;
};
struct RayHitMaterial
{
    vec4                baseColorFactor;
    vec4                emissiveFactor;
    vec4                surfaceProperties;
    vec4                materialProperties;
    vec4                specularColorIor;
    vec4                specularFactor;
    vec4                clearcoatSheenSpecular;
    vec4                sheenColorTransmission;
    vec4                volumeIridescence;
    vec4                attenuationColorDispersion;
    vec4                iridescenceAnisotropy;
    vec4                diffuseTransmissionColorFactor;
    vec4                volumeScatterColorRetroreflection;
    uvec4               normalEncoding;
    vec4                textureSampling;
    vec4                factors;
    MaterialTextureData textures[4];
};
layout(std430, set = 6, binding = 7) readonly buffer RayHitVertices
{
    RayHitVertex rayHitVertices[];
};
layout(std430, set = 6, binding = 8) readonly buffer RayHitMaterials
{
    RayHitMaterial rayHitMaterials[];
};

// Field-level readers avoid copying 1,632-byte Material or 64-byte Vertex structs onto the local stack.
vec4 LoadRayHitVertexNormal(uint index)
{
#ifdef HYBRID_HIT_STREAM
    return rayHitVertices[index].normal;
#else
    return vertices[index].normal;
#endif
}

vec4 LoadRayHitVertexTangent(uint index)
{
#ifdef HYBRID_HIT_STREAM
    return rayHitVertices[index].tangent;
#else
    return vertices[index].tangent;
#endif
}

vec4 LoadRayHitVertexColor(uint index)
{
#ifdef HYBRID_HIT_STREAM
    return rayHitVertices[index].color;
#else
    return vertices[index].color;
#endif
}

#ifdef HYBRID_HIT_STREAM
#    define HIT_MAT_FIELD(idx, field) rayHitMaterials[idx].field
#else
#    define HIT_MAT_FIELD(idx, field) materialData[idx].field
#endif

vec4 LoadRayHitBaseColorFactor(uint index, bool specular)
{
#ifdef HYBRID_HIT_STREAM
    return rayHitMaterials[index].baseColorFactor;
#else
    return specular ? materialData[index].diffuseFactor : materialData[index].baseColorFactor;
#endif
}

vec4 LoadRayHitSpecularGlossiness(uint index)
{
#ifdef HYBRID_HIT_STREAM
    return rayHitMaterials[index].specularFactor;
#else
    return materialData[index].specularGlossiness;
#endif
}

vec2 LoadRayHitMetallicRoughnessFactors(uint index)
{
#ifdef HYBRID_HIT_STREAM
    return rayHitMaterials[index].factors.xy;
#else
    return vec2(materialData[index].metallicFactor, materialData[index].roughnessFactor);
#endif
}

bool RayHitHasExtraTextures(uint index)
{
#ifdef HYBRID_HIT_STREAM
    return rayHitMaterials[index].factors.z > 0.5;
#else
    return true;
#endif
}

int LoadRayHitNormalTexIndex(uint index)
{
#ifdef HYBRID_HIT_STREAM
    return int(rayHitMaterials[index].textures[2].properties.x);
#else
    return materialData[index].normalTexIndex;
#endif
}

MaterialTextureData LoadRayHitMaterialTexture(uint index, uint compactSlot)
{
#ifdef HYBRID_HIT_STREAM
    return rayHitMaterials[index].textures[compactSlot];
#else
    if (compactSlot == 0u)
    {
        if (materialData[index].surfaceProperties.w > 0.5)
        {
            return materialData[index].featureTextures[2];
        }
        return MaterialTextureData(vec4(materialData[index].bcTexIndex, materialData[index].bcTexSet, 0, 0),
                                   materialData[index].textureTransforms[0]);
    }
    if (compactSlot == 1u)
    {
        if (materialData[index].surfaceProperties.w > 0.5)
        {
            return materialData[index].featureTextures[3];
        }
        return MaterialTextureData(vec4(materialData[index].mrTexIndex, materialData[index].mrTexSet, 0, 0),
                                   materialData[index].textureTransforms[1]);
    }
    if (compactSlot == 2u)
    {
        return MaterialTextureData(vec4(materialData[index].normalTexIndex, materialData[index].normalTexSet, 0, 0),
                                   materialData[index].textureTransforms[2]);
    }
    return MaterialTextureData(vec4(materialData[index].emissiveTexIndex, materialData[index].emissiveTexSet, 0, 0),
                               materialData[index].textureTransforms[4]);
#endif
}

// The interpolated vertex normal on the side of the geometric hit normal.
vec3 RayHitVertexNormal(HybridRayResult hit, vec3 weights, out bool flipped)
{
    uvec3    v      = RayVertexIndices(hit.triangle);
    vec3     nA     = LoadRayHitVertexNormal(v.x).xyz;
    vec3     nB     = LoadRayHitVertexNormal(v.y).xyz;
    vec3     nC     = LoadRayHitVertexNormal(v.z).xyz;
    mat3     mNorm  = mat3(nodesData[hit.triangle.y].normalMatrix);
    vec3     normal = mNorm * (nA * weights.x + nB * weights.y + nC * weights.z);
    normal          = dot(normal, normal) > 1e-12 ? normalize(normal) : hit.normal;
    flipped         = dot(normal, hit.normal) < 0.0;
    return flipped ? -normal : normal;
}
vec3 RayInterfaceNormal(HybridRayResult hit, vec3 direction)
{
    bool flipped;
    vec3 weights = vec3(1.0 - hit.barycentrics.x - hit.barycentrics.y, hit.barycentrics);
    vec3 normal  = RayHitVertexNormal(hit, weights, flipped);
    return dot(normal, direction) < 0.0 ? normal : hit.normal;
}
#endif
