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

// Present the existing shading fields without changing its arithmetic. The non-stream
// program reads the original records directly; the stream program expands all scalar/vector
// extension fields and falls back to MaterialBuffer only when AO or extra feature textures exist.
Vertex LoadRayHitVertex(uint index)
{
    Vertex result;
#ifdef HYBRID_HIT_STREAM
    RayHitVertex source = rayHitVertices[index];
    result.position     = vertices[index].position;
    result.normal       = source.normal;
    result.tangent      = source.tangent;
    result.color        = source.color;
#else
    result = vertices[index];
#endif
    return result;
}

Material LoadRayHitMaterial(uint index)
{
    Material result;
#ifdef HYBRID_HIT_STREAM
    RayHitMaterial source = rayHitMaterials[index];
    if (source.factors.z > 0.5)
    {
        result = materialData[index];
    }
    else
    {
        result.baseColorFactor                   = source.baseColorFactor;
        result.diffuseFactor                     = source.baseColorFactor;
        result.emissiveFactor                    = source.emissiveFactor;
        result.surfaceProperties                 = source.surfaceProperties;
        result.materialProperties                = source.materialProperties;
        result.specularColorIor                  = source.specularColorIor;
        result.specularGlossiness                = source.specularFactor;
        result.clearcoatSheenSpecular            = source.clearcoatSheenSpecular;
        result.sheenColorTransmission            = source.sheenColorTransmission;
        result.volumeIridescence                 = source.volumeIridescence;
        result.attenuationColorDispersion        = source.attenuationColorDispersion;
        result.iridescenceAnisotropy             = source.iridescenceAnisotropy;
        result.diffuseTransmissionColorFactor    = source.diffuseTransmissionColorFactor;
        result.volumeScatterColorRetroreflection = source.volumeScatterColorRetroreflection;
        result.normalEncoding                    = source.normalEncoding;
        result.textureSampling                   = source.textureSampling;
        result.metallicFactor                    = source.factors.x;
        result.roughnessFactor                   = source.factors.y;
        result.bcTexIndex                        = int(source.textures[0].properties.x);
        result.bcTexSet                          = int(source.textures[0].properties.y);
        result.mrTexIndex                        = int(source.textures[1].properties.x);
        result.mrTexSet                          = int(source.textures[1].properties.y);
        result.normalTexIndex                    = int(source.textures[2].properties.x);
        result.normalTexSet                      = int(source.textures[2].properties.y);
        result.occlusionTexIndex                 = -1;
        result.aoTexSet                          = 0;
        result.emissiveTexIndex                  = int(source.textures[3].properties.x);
        result.emissiveTexSet                    = int(source.textures[3].properties.y);
        result.textureTransforms[0]              = source.textures[0].transform;
        result.textureTransforms[1]              = source.textures[1].transform;
        result.textureTransforms[2]              = source.textures[2].transform;
        result.textureTransforms[4]              = source.textures[3].transform;
        for (int slot = 0; slot < 17; ++slot)
        {
            result.featureTextures[slot].properties = vec4(-1.0, 0.0, 1.0, 0.0);
        }
        result.featureTextures[2] = source.textures[0];
        result.featureTextures[3] = source.textures[1];
    }
#else
    result = materialData[index];
#endif
    return result;
}
// The interpolated vertex normal on the side of the geometric hit normal.
vec3 RayHitVertexNormal(HybridRayResult hit, vec3 weights, out bool flipped)
{
    Vertex   a    = LoadRayHitVertex(indices[hit.triangle.x]);
    Vertex   b    = LoadRayHitVertex(indices[hit.triangle.x + 1u]);
    Vertex   c    = LoadRayHitVertex(indices[hit.triangle.x + 2u]);
    NodeData node = nodesData[hit.triangle.y];
    vec3 normal   = mat3(node.normalMatrix) * (a.normal.xyz * weights.x + b.normal.xyz * weights.y + c.normal.xyz * weights.z);
    normal        = dot(normal, normal) > 1e-12 ? normalize(normal) : hit.normal;
    flipped       = dot(normal, hit.normal) < 0.0;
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
