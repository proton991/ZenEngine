#pragma once
#include "Math/Math.h"
#include <cstddef>
#include "SceneGraph/Material.h"

namespace zen::rc
{
// Source-precision secondary-hit attributes. Position stays in the BLAS/raster stream.
struct RayHitVertex
{
    Vec4 normal;
    Vec4 tangent;
    Vec4 color;
};

// Four core bindings: base/diffuse, metallic-roughness/specular, normal, emission.
// Mirrors ray_hit_material.glsl, std430. Carries every scalar/vector material extension;
// factors.z marks materials with additional feature/AO textures so the shader loads them from MaterialBuffer.
struct RayHitMaterial
{
    Vec4                    baseColorFactor;
    Vec4                    emissiveFactor;
    Vec4                    surfaceProperties;
    Vec4                    materialProperties;
    Vec4                    specularColorIor;
    Vec4                    specularFactor;
    Vec4                    clearcoatSheenSpecular;
    Vec4                    sheenColorTransmission;
    Vec4                    volumeIridescence;
    Vec4                    attenuationColorDispersion;
    Vec4                    iridescenceAnisotropy;
    Vec4                    diffuseTransmissionColorFactor;
    Vec4                    volumeScatterColorRetroreflection;
    glm::uvec4              normalEncoding;
    Vec4                    textureSampling;
    Vec4                    factors; // x: metallic, y: roughness, z: 1 when AO or extra feature textures are bound
    sg::MaterialTextureData textures[4];
};

static_assert(sizeof(RayHitVertex) == 48);
static_assert(sizeof(RayHitMaterial) == 512);
static_assert(offsetof(RayHitMaterial, textures) == 256);
} // namespace zen::rc
