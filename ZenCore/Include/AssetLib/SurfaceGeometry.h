#pragma once
#include "ZenRender/Scene/Math.h"
#include "AssetLib/Types.h"
#include "ZenFoundation/Templates/HeapVector.h"
#include "ZenFoundation/Templates/VectorView.h"
#include <cmath>

namespace zen::asset
{
// Requires validated triangle indices and one source mapping per input vertex.
void GenerateFlatNormals(HeapVector<Vertex>& vertices, HeapVector<uint32_t>& indices, HeapVector<uint32_t>& sourceVertices);

struct TangentUVTransform
{
    Vec4 row0{1.0f, 0.0f, 0.0f, 0.0f};
    Vec4 row1{0.0f, 1.0f, 0.0f, 0.0f};
};

// Populates angle-weighted smooth vertex tangents for vertices in a triangle index range
// that lack authored tangents, preserving any existing authored vertex tangents.
void GenerateSmoothTangents(HeapVector<Vertex>&         vertices,
                            const HeapVector<uint32_t>& indices,
                            uint32_t                    firstIndex,
                            uint32_t                    indexCount,
                            VectorView<const Vec2>      uvs,
                            const TangentUVTransform&   uvTransform = {});

inline bool HasAuthoredTangent(const Vertex& vertex)
{
    const Vec3 tangent(vertex.tangent);
    return glm::dot(tangent, tangent) >= 1e-12f && std::abs(vertex.tangent.w) >= 0.5f;
}

inline bool NormalizeSurfaceNormal(Vec3& normal)
{
    const float lengthSquared = glm::dot(normal, normal);

    const bool valid          = std::isfinite(lengthSquared) && lengthSquared > 1e-12f;

    if (valid)
    {
        normal /= std::sqrt(lengthSquared);
    }

    return valid;
}

} // namespace zen::asset
