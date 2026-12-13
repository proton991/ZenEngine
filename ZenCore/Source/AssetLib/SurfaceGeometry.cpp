#include "ZenRender/Scene/Math.h"
#include "AssetLib/SurfaceGeometry.h"
#include <algorithm>
#include <limits>

namespace zen::asset
{
namespace
{
float TriangleCornerAngle(const Vec3& edgeA, const Vec3& edgeB)
{
    const float lenSq = glm::dot(edgeA, edgeA) * glm::dot(edgeB, edgeB);
    float       angle = 1.0f;
    if (lenSq > 1e-20f)
    {
        angle = std::acos(std::clamp(glm::dot(edgeA, edgeB) / std::sqrt(lenSq), -1.0f, 1.0f));
    }
    return angle;
}

Vec2 TransformTangentUV(const Vec2& uv, const TangentUVTransform& transform)
{
    const Vec3 extended(uv.x, uv.y, 1.0f);
    return Vec2(glm::dot(Vec3(transform.row0), extended), glm::dot(Vec3(transform.row1), extended));
}
} // namespace

void GenerateFlatNormals(HeapVector<Vertex>& vertices, HeapVector<uint32_t>& indices, HeapVector<uint32_t>& sourceVertices)
{
    // Indexed vertices can belong to faces with different normals. Split them so both
    // the raster path and voxel attribute resolve receive the same flat-shaded surface.
    HeapVector<Vertex> flatVertices(indices.size());

    HeapVector<uint32_t> flatSourceVertices(indices.size());

    for (size_t first = 0; first < indices.size(); first += 3)
    {
        const Vec3 a(vertices[indices[first]].pos);

        const Vec3 b(vertices[indices[first + 1]].pos);

        const Vec3 c(vertices[indices[first + 2]].pos);

        Vec3 normal = glm::cross(b - a, c - a);

        if (!NormalizeSurfaceNormal(normal))
        {
            normal = Vec3(0, 1, 0);
        }

        for (size_t corner = 0; corner < 3; ++corner)
        {
            const size_t index          = first + corner;

            flatVertices[index]         = vertices[indices[index]];

            flatSourceVertices[index]   = sourceVertices[indices[index]];

            flatVertices[index].normal  = Vec4(normal, 0);

            flatVertices[index].tangent = Vec4(0);

            indices[index]              = static_cast<uint32_t>(index);
        }
    }

    vertices       = std::move(flatVertices);

    sourceVertices = std::move(flatSourceVertices);
}

void GenerateSmoothTangents(HeapVector<Vertex>&         vertices,
                            const HeapVector<uint32_t>& indices,
                            uint32_t                    firstIndex,
                            uint32_t                    indexCount,
                            VectorView<const Vec2>      uvs,
                            const TangentUVTransform&   uvTransform)
{
    if (indexCount >= 3u && firstIndex < indices.size() && indexCount <= indices.size() - firstIndex && !vertices.empty())
    {
        uint32_t       minVertex         = std::numeric_limits<uint32_t>::max();
        uint32_t       maxVertex         = 0u;
        bool           hasMissingTangent = false;
        const uint32_t endIndex          = firstIndex + (indexCount / 3u) * 3u;
        for (uint32_t index = firstIndex; index < endIndex; ++index)
        {
            const uint32_t vertexIndex = indices[index];
            if (vertexIndex < vertices.size())
            {
                minVertex          = std::min(minVertex, vertexIndex);
                maxVertex          = std::max(maxVertex, vertexIndex);
                hasMissingTangent |= !HasAuthoredTangent(vertices[vertexIndex]);
            }
        }
        if (hasMissingTangent && minVertex <= maxVertex)
        {
            const size_t        span = static_cast<size_t>(maxVertex - minVertex) + 1u;
            HeapVector<Vec3>    accumT(span, Vec3(0.0f));
            HeapVector<Vec3>    accumB(span, Vec3(0.0f));
            HeapVector<uint8_t> touched(span, 0u);
            for (uint32_t tri = firstIndex; tri < endIndex; tri += 3u)
            {
                const uint32_t i0 = indices[tri];
                const uint32_t i1 = indices[tri + 1u];
                const uint32_t i2 = indices[tri + 2u];
                if (i0 < vertices.size() && i1 < vertices.size() && i2 < vertices.size())
                {
                    const Vec3  p0(vertices[i0].pos);
                    const Vec3  p1(vertices[i1].pos);
                    const Vec3  p2(vertices[i2].pos);
                    const Vec2  raw0 = i0 < uvs.size() ? uvs[i0] : vertices[i0].uv0;
                    const Vec2  raw1 = i1 < uvs.size() ? uvs[i1] : vertices[i1].uv0;
                    const Vec2  raw2 = i2 < uvs.size() ? uvs[i2] : vertices[i2].uv0;
                    const Vec2  uv0  = TransformTangentUV(raw0, uvTransform);
                    const Vec2  uv1  = TransformTangentUV(raw1, uvTransform);
                    const Vec2  uv2  = TransformTangentUV(raw2, uvTransform);
                    const Vec3  e1   = p1 - p0;
                    const Vec3  e2   = p2 - p0;
                    const Vec3  e3   = p2 - p1;
                    const Vec2  d1   = uv1 - uv0;
                    const Vec2  d2   = uv2 - uv0;
                    const float det  = d1.x * d2.y - d1.y * d2.x;
                    if (std::isfinite(det) && std::abs(det) > 1e-12f)
                    {
                        const float invDet = 1.0f / det;
                        Vec3        faceT  = (e1 * d2.y - e2 * d1.y) * invDet;
                        Vec3        faceB  = (e2 * d1.x - e1 * d2.x) * invDet;
                        if (NormalizeSurfaceNormal(faceT) && NormalizeSurfaceNormal(faceB))
                        {
                            const float    a0  = TriangleCornerAngle(e1, e2);
                            const float    a1  = TriangleCornerAngle(-e1, e3);
                            const float    a2  = TriangleCornerAngle(-e2, -e3);
                            const uint32_t o0  = i0 - minVertex;
                            const uint32_t o1  = i1 - minVertex;
                            const uint32_t o2  = i2 - minVertex;
                            accumT[o0]        += a0 * faceT;
                            accumB[o0]        += a0 * faceB;
                            touched[o0]        = 1u;
                            accumT[o1]        += a1 * faceT;
                            accumB[o1]        += a1 * faceB;
                            touched[o1]        = 1u;
                            accumT[o2]        += a2 * faceT;
                            accumB[o2]        += a2 * faceB;
                            touched[o2]        = 1u;
                        }
                    }
                }
            }
            for (size_t offset = 0; offset < span; ++offset)
            {
                if (touched[offset] != 0u)
                {
                    Vertex& vertex = vertices[minVertex + offset];
                    if (!HasAuthoredTangent(vertex))
                    {
                        Vec3 normal(vertex.normal);
                        if (NormalizeSurfaceNormal(normal))
                        {
                            Vec3 tangent = accumT[offset] - normal * glm::dot(normal, accumT[offset]);
                            if (NormalizeSurfaceNormal(tangent))
                            {
                                const float handedness =
                                    glm::dot(glm::cross(normal, tangent), accumB[offset]) < 0.0f ? -1.0f : 1.0f;
                                vertex.tangent = Vec4(tangent, handedness);
                            }
                        }
                    }
                }
            }
        }
    }
}

} // namespace zen::asset
