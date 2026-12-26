#include "ZenRender/Scene/Math.h"
#include "Utils/Errors.h"
#include "Graphics/RenderCore/RenderScene.h"
#include "ZenRender/Features/Shared/MaterialSampling.h"
#include "Graphics/RenderCore/WorldStreaming.h"
#include "ZenRender/Features/GI/GIResourcePlanning.h"
#include "ZenFoundation/Templates/FlatHashMap.h"
#include <algorithm>
#include <cmath>
#include <cstring>

namespace zen::rc
{
namespace
{
bool IsFiniteBounds(const sg::AABB& bounds)
{
    const Vec3 minimum = bounds.GetMin();
    const Vec3 maximum = bounds.GetMax();
    bool       valid   = true;
    for (uint32_t axis = 0; axis < 3; ++axis)
    {
        valid = valid && std::isfinite(minimum[axis]) && std::isfinite(maximum[axis]) && minimum[axis] <= maximum[axis];
    }
    return valid;
}

bool SubMeshBoundsContainVertices(const sg::SubMesh&               mesh,
                                  const HeapVector<asset::Vertex>& vertices,
                                  const HeapVector<uint32_t>&      indices)
{
    const sg::AABB& bounds = mesh.GetAABB();
    bool            valid  = IsFiniteBounds(bounds);
    for (uint32_t index = 0; valid && index < mesh.GetIndexCount(); ++index)
    {
        const Vec3 point(vertices[indices[mesh.GetFirstIndex() + index]].pos);
        valid = glm::all(glm::greaterThanEqual(point, bounds.GetMin())) && glm::all(glm::lessThanEqual(point, bounds.GetMax()));
    }
    return valid;
}

bool FiniteMaterialVector(const Vec4& value)
{
    bool finite = true;

    for (uint32_t component = 0; component < 4; ++component)
    {
        finite &= std::isfinite(value[component]);
    }

    return finite;
}

bool UnitMaterialFactor(float value)
{
    return std::isfinite(value) && value >= 0.0f && value <= 1.0f;
}

bool ValidateMaterialTextureTransform(const sg::TextureTransformData& transform, size_t samplerCount)
{
    return FiniteMaterialVector(transform.row0) && FiniteMaterialVector(transform.row1) && transform.row0.w >= 0
        && transform.row0.w <= samplerCount && transform.row0.w == std::floor(transform.row0.w);
}

bool ValidateMaterialAtlasBinding(const sg::TextureTransformData& transform, int index, const sg::Scene& scene)
{
    const HeapVector<sg::Texture*>& textures = scene.GetComponents<sg::Texture>();
    asset::ImageRegion              region;
    int                             sampler      = 0;
    float                           pageSizeCode = 0.0f;
    if (index >= 0 && static_cast<size_t>(index) < textures.size())
    {
        region       = textures[index]->GetAtlasRegion();
        sampler      = textures[index]->samplerIndex + 1;
        pageSizeCode = sg::GetAtlasPageSizeCode(textures[index]);
    }
    return transform.atlasRegion == glm::uvec4(region.x, region.y, region.width, region.height) && pageSizeCode >= 0.0f
        && transform.row1.w == pageSizeCode
        && (region == asset::ImageRegion{} || transform.row0.w == static_cast<float>(sampler));
}
} // namespace

uint32_t RenderScene::GetInstanceMask(uint32_t instance) const
{
    return instance < m_instanceClasses.size() && instance < m_authoredVisibility.size() && m_instanceEnabled[instance] != 0
                && m_authoredVisibility[instance] != 0 && (m_worldVisibility.empty() || m_worldVisibility[instance] != 0)
             ? m_instanceClasses[instance]
             : 0;
}

const HeapVector<RenderScene::ShadowCaster>& RenderScene::GetShadowCasters() const
{
    return m_shadowCasters;
}

sg::AABB RenderScene::GetSubMeshWorldBounds(uint32_t instance, uint32_t subMeshIndex) const
{
    sg::AABB bounds;
    if (instance < m_subMeshWorldBounds.ranges.size() && subMeshIndex < m_subMeshWorldBounds.ranges[instance].y)
    {
        bounds = m_subMeshWorldBounds.bounds[m_subMeshWorldBounds.ranges[instance].x + subMeshIndex];
    }
    else if (instance < m_shadowCasters.size())
    {
        bounds = m_shadowCasters[instance].bounds;
    }
    return bounds;
}

void RenderScene::WriteEnclosureRadii(SceneUniformData& indirect) const
{
    for (const ImportedEnclosure& enclosure : m_importedEnclosures)
    {
        const uint32_t instance = enclosure.surface.x;
        if (IsGIEnclosureDisabled(instance, enclosure.surface.y) || !GetInstanceMask(instance))
        {
            continue;
        }
        // Uniform slots compact enabled lights. Match the stable runtime ID
        // so disabling or reordering another light cannot move the guide.
        for (uint32_t i = 0; i < MaxSceneLights && i < indirect.lightInfo.x; ++i)
        {
            const glm::uvec4& ids   = indirect.lightIds[i / 2u];
            const uint32_t    word  = (i % 2u) * 2u;
            const LightId     id    = ids[word] | (LightId(ids[word + 1]) << 32u);
            GPULight&         light = indirect.lights[i];
            if (id != enclosure.lightId || light.directionType.w == 0.0f || light.colorIntensity.w <= 0.0f)
            {
                continue;
            }
            sg::AABB bounds;
            for (uint32_t part : enclosure.subMeshes)
            {
                const sg::AABB box = GetSubMeshWorldBounds(instance, part);
                bounds.SetMin(box.GetMin());
                bounds.SetMax(box.GetMax());
            }
            // A moved lamp need no longer be inside its original shade.
            const Vec3 position(light.positionRange);
            if (IsFiniteBounds(bounds) && glm::all(glm::greaterThanEqual(position, bounds.GetMin()))
                && glm::all(glm::lessThanEqual(position, bounds.GetMax())))
            {
                const float radius = glm::length(glm::max(position - bounds.GetMin(), bounds.GetMax() - position));
                if (std::isfinite(radius) && radius > 0.0f)
                {
                    light.coneShadow.w = radius;
                }
            }
            break;
        }
    }
}

uint32_t RenderScene::MarkLightFixtures()
{
    m_lightFixtures.clear();

    for (const sg::Node* node : m_pScene->GetRenderableNodes())
    {
        const uint32_t                  instance  = node->GetRenderableIndex();
        const HeapVector<sg::SubMesh*>& subMeshes = node->GetComponent<sg::Mesh>()->GetSubMeshes();
        for (uint32_t index = 0; index < subMeshes.size(); ++index)
        {
            const sg::SubMesh* subMesh = subMeshes[index];
            const bool candidate       = subMesh->castsShadows && subMesh->topology == sg::MeshTopology::Triangles
                                      && glm::any(glm::greaterThan(Vec3(subMesh->GetMaterial()->data.emissiveFactor), Vec3(0.0f)));
            const sg::AABB bounds      = candidate ? GetSubMeshWorldBounds(instance, index) : sg::AABB();
            if (IsFiniteBounds(bounds))
            {
                // Lamps hang their point light inside or just below the bulb; bound Euclidean distance
                // from the light to the bulb AABB rather than padding every axis by a full diagonal.
                const float maxGap    = std::min(1.15f * bounds.GetMaxExtent(), 0.75f * bounds.GetScale());
                bool        isFixture = false;
                for (const LightEntry& entry : m_lights.GetEntries())
                {
                    if (entry.light.type != SceneLightType::eDirectional)
                    {
                        const Vec3  closest  = glm::clamp(entry.light.position, bounds.GetMin(), bounds.GetMax());
                        const float distance = glm::distance(entry.light.position, closest);
                        if (distance <= maxGap)
                        {
                            isFixture = true;
                            break;
                        }
                    }
                }
                if (isFixture)
                {
                    m_lightFixtures.push_back(glm::uvec2(instance, index));
                }
            }
        }
    }
    return static_cast<uint32_t>(m_lightFixtures.size());
}

namespace
{
struct RestingOpaqueTri
{
    Vec3     a;
    Vec3     ab;
    Vec3     ac;
    Vec3     normal;
    sg::AABB bounds;
    uint32_t instance;
    uint32_t subMesh;
};

uint64_t HashRestingCell(int32_t x, int32_t y, int32_t z)
{
    return (static_cast<uint64_t>(static_cast<uint32_t>(x)) * 73856093ull)
         ^ (static_cast<uint64_t>(static_cast<uint32_t>(y)) * 19349663ull)
         ^ (static_cast<uint64_t>(static_cast<uint32_t>(z)) * 83492791ull);
}

bool BoundsOverlap(const sg::AABB& first, const sg::AABB& second)
{
    const Vec3 aMin = first.GetMin();
    const Vec3 aMax = first.GetMax();
    const Vec3 bMin = second.GetMin();
    const Vec3 bMax = second.GetMax();
    return aMin.x <= bMax.x && aMax.x >= bMin.x && aMin.y <= bMax.y && aMax.y >= bMin.y && aMin.z <= bMax.z && aMax.z >= bMin.z;
}

bool TriangleSupportsDecalPoint(const RestingOpaqueTri& tri,
                                const Vec3&             center,
                                const Vec3&             normal,
                                float                   maxDist,
                                uint32_t                decalInstance,
                                uint32_t                decalSubMesh)
{
    bool supported = false;
    if (tri.instance != decalInstance || tri.subMesh != decalSubMesh)
    {
        const float cosAngle = glm::dot(normal, tri.normal);
        const Vec3  lo       = tri.bounds.GetMin() - Vec3(maxDist);
        const Vec3  hi       = tri.bounds.GetMax() + Vec3(maxDist);
        if (std::abs(cosAngle) >= 0.85f && glm::all(glm::greaterThanEqual(center, lo))
            && glm::all(glm::lessThanEqual(center, hi)))
        {
            const float t = glm::dot(tri.a - center, tri.normal) / cosAngle;
            if (std::isfinite(t) && std::abs(t) <= maxDist)
            {
                const Vec3  q   = center + normal * t;
                const Vec3  aq  = q - tri.a;
                const float d00 = glm::dot(tri.ab, tri.ab);
                const float d01 = glm::dot(tri.ab, tri.ac);
                const float d11 = glm::dot(tri.ac, tri.ac);
                const float d20 = glm::dot(aq, tri.ab);
                const float d21 = glm::dot(aq, tri.ac);
                const float den = d00 * d11 - d01 * d01;
                if (std::abs(den) > 1e-18f)
                {
                    const float inv = 1.0f / den;
                    const float v   = (d11 * d20 - d01 * d21) * inv;
                    const float w   = (d00 * d21 - d01 * d20) * inv;
                    supported       = v >= -1e-4f && w >= -1e-4f && v + w <= 1.0f + 1e-4f;
                }
            }
        }
    }
    return supported;
}
} // namespace

bool RenderScene::FindRestingDecals(const SubMeshWorldBounds& bounds, HeapVector<glm::uvec2>& detected) const
{
    detected.clear();
    bool                   hasBlendCandidates = false;
    HeapVector<glm::uvec2> candidates;
    sg::AABB               blendBounds;
    bool                   hasBounds = false;
    for (const sg::Node* node : m_pScene->GetRenderableNodes())
    {
        const uint32_t                  instance  = node->GetRenderableIndex();
        const HeapVector<sg::SubMesh*>& subMeshes = node->GetComponent<sg::Mesh>()->GetSubMeshes();
        for (uint32_t subMeshIndex = 0; subMeshIndex < subMeshes.size(); ++subMeshIndex)
        {
            const sg::SubMesh* primitive = subMeshes[subMeshIndex];
            const uint32_t     matIndex  = primitive->GetMaterial()->index;
            if (primitive->topology == sg::MeshTopology::Triangles && primitive->GetIndexCount() >= 3
                && matIndex < m_materialsData.size())
            {
                const sg::MaterialData& mat      = m_materialsData[matIndex];
                const bool nonTransmissiveBlend  = mat.surfaceProperties.y == static_cast<float>(sg::AlphaMode::Blend)
                                                && mat.sheenColorTransmission.w <= 0.0f
                                                && mat.diffuseTransmissionColorFactor.w <= 0.0f;
                hasBlendCandidates              |= nonTransmissiveBlend;
                if (nonTransmissiveBlend && GetInstanceMask(instance) != 0)
                {
                    candidates.push_back(glm::uvec2(instance, subMeshIndex));
                    const sg::AABB& worldBounds = bounds.bounds[bounds.ranges[instance].x + subMeshIndex];
                    if (IsFiniteBounds(worldBounds))
                    {
                        if (!hasBounds)
                        {
                            blendBounds = worldBounds;
                            hasBounds   = true;
                        }
                        else
                        {
                            blendBounds = sg::AABB(glm::min(blendBounds.GetMin(), worldBounds.GetMin()),
                                                   glm::max(blendBounds.GetMax(), worldBounds.GetMax()));
                        }
                    }
                }
            }
        }
    }

    if (!candidates.empty() && hasBounds)
    {
        const float maxDist  = std::min(0.05f * m_sceneUnitScale, 0.005f);
        const float cellSize = std::max(maxDist * 2.0f, 0.004f);
        const float invCell  = 1.0f / cellSize;
        sg::AABB    queryBounds(blendBounds.GetMin() - Vec3(maxDist), blendBounds.GetMax() + Vec3(maxDist));

        HeapVector<RestingOpaqueTri>                opaqueTris;
        FlatHashMap<uint64_t, HeapVector<uint32_t>> grid;
        HeapVector<uint32_t>                        largeTris;
        for (const sg::Node* node : m_pScene->GetRenderableNodes())
        {
            const uint32_t instance = node->GetRenderableIndex();
            if (GetInstanceMask(instance) != 0)
            {
                const Mat4&                     model     = m_nodesData[instance].modelMatrix;
                const HeapVector<sg::SubMesh*>& subMeshes = node->GetComponent<sg::Mesh>()->GetSubMeshes();
                for (uint32_t subMeshIndex = 0; subMeshIndex < subMeshes.size(); ++subMeshIndex)
                {
                    const sg::SubMesh* primitive = subMeshes[subMeshIndex];
                    const uint32_t     matIndex  = primitive->GetMaterial()->index;
                    if (primitive->topology == sg::MeshTopology::Triangles && primitive->GetIndexCount() >= 3
                        && matIndex < m_materialsData.size())
                    {
                        const sg::MaterialData& mat = m_materialsData[matIndex];
                        const bool      trulyOpaque = mat.surfaceProperties.y == static_cast<float>(sg::AlphaMode::Opaque)
                                                   && mat.sheenColorTransmission.w <= 0.0f
                                                   && mat.diffuseTransmissionColorFactor.w <= 0.0f;
                        const sg::AABB& subBounds   = bounds.bounds[bounds.ranges[instance].x + subMeshIndex];
                        if (trulyOpaque && (!IsFiniteBounds(subBounds) || BoundsOverlap(subBounds, queryBounds)))
                        {
                            const uint32_t first = primitive->GetFirstIndex();
                            const uint32_t count = primitive->GetIndexCount();
                            for (uint32_t i = 0; i + 2 < count && first + i + 2 < m_indices.size(); i += 3)
                            {
                                const uint32_t i0 = m_indices[first + i];
                                const uint32_t i1 = m_indices[first + i + 1];
                                const uint32_t i2 = m_indices[first + i + 2];
                                if (i0 < m_vertices.size() && i1 < m_vertices.size() && i2 < m_vertices.size())
                                {
                                    const Vec3     p0(model * Vec4(Vec3(m_vertices[i0].pos), 1.0f));
                                    const Vec3     p1(model * Vec4(Vec3(m_vertices[i1].pos), 1.0f));
                                    const Vec3     p2(model * Vec4(Vec3(m_vertices[i2].pos), 1.0f));
                                    const Vec3     lo = glm::min(p0, glm::min(p1, p2));
                                    const Vec3     hi = glm::max(p0, glm::max(p1, p2));
                                    const sg::AABB triBounds(lo, hi);
                                    if (BoundsOverlap(triBounds, queryBounds))
                                    {
                                        const Vec3  ab     = p1 - p0;
                                        const Vec3  ac     = p2 - p0;
                                        const Vec3  crossN = glm::cross(ab, ac);
                                        const float len    = glm::length(crossN);
                                        if (len > 1e-12f)
                                        {
                                            const uint32_t triIndex = static_cast<uint32_t>(opaqueTris.size());
                                            opaqueTris.push_back({p0, ab, ac, crossN / len, triBounds, instance, subMeshIndex});
                                            const glm::ivec3 cMin(glm::floor((lo - Vec3(maxDist)) * invCell));
                                            const glm::ivec3 cMax(glm::floor((hi + Vec3(maxDist)) * invCell));
                                            const int64_t    span = int64_t(cMax.x - cMin.x + 1) * int64_t(cMax.y - cMin.y + 1)
                                                                  * int64_t(cMax.z - cMin.z + 1);
                                            if (span > 64)
                                            {
                                                largeTris.push_back(triIndex);
                                            }
                                            else
                                            {
                                                for (int32_t z = cMin.z; z <= cMax.z; ++z)
                                                {
                                                    for (int32_t y = cMin.y; y <= cMax.y; ++y)
                                                    {
                                                        for (int32_t x = cMin.x; x <= cMax.x; ++x)
                                                        {
                                                            grid[HashRestingCell(x, y, z)].push_back(triIndex);
                                                        }
                                                    }
                                                }
                                            }
                                        }
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }

        if (!opaqueTris.empty())
        {
            for (const glm::uvec2& candidate : candidates)
            {
                const uint32_t  instance     = candidate.x;
                const uint32_t  subMeshIndex = candidate.y;
                const sg::Node* node         = nullptr;
                for (const sg::Node* n : m_pScene->GetRenderableNodes())
                {
                    if (n->GetRenderableIndex() == instance)
                    {
                        node = n;
                        break;
                    }
                }
                if (node != nullptr)
                {
                    const sg::SubMesh* primitive = node->GetComponent<sg::Mesh>()->GetSubMeshes()[subMeshIndex];
                    const Mat4&        model     = m_nodesData[instance].modelMatrix;
                    const uint32_t     first     = primitive->GetFirstIndex();
                    const uint32_t     triCount  = primitive->GetIndexCount() / 3u;
                    const uint32_t     step      = std::max(1u, triCount / 128u);
                    uint32_t           valid     = 0;
                    uint32_t           resting   = 0;
                    for (uint32_t t = 0; t < triCount && valid < 128u; t += step)
                    {
                        const uint32_t base = first + t * 3u;
                        if (base + 2u < m_indices.size())
                        {
                            const uint32_t i0 = m_indices[base];
                            const uint32_t i1 = m_indices[base + 1u];
                            const uint32_t i2 = m_indices[base + 2u];
                            if (i0 < m_vertices.size() && i1 < m_vertices.size() && i2 < m_vertices.size())
                            {
                                const Vec3  p0(model * Vec4(Vec3(m_vertices[i0].pos), 1.0f));
                                const Vec3  p1(model * Vec4(Vec3(m_vertices[i1].pos), 1.0f));
                                const Vec3  p2(model * Vec4(Vec3(m_vertices[i2].pos), 1.0f));
                                const Vec3  crossN = glm::cross(p1 - p0, p2 - p0);
                                const float len    = glm::length(crossN);
                                if (len > 1e-12f)
                                {
                                    ++valid;
                                    const Vec3       center = (p0 + p1 + p2) * (1.0f / 3.0f);
                                    const Vec3       normal = crossN / len;
                                    bool             hit    = false;
                                    const glm::ivec3 cell(glm::floor(center * invCell));
                                    const FlatHashMap<uint64_t, HeapVector<uint32_t>>::const_iterator it =
                                        grid.find(HashRestingCell(cell.x, cell.y, cell.z));
                                    if (it != grid.end())
                                    {
                                        for (uint32_t triIdx : it->second)
                                        {
                                            if (TriangleSupportsDecalPoint(opaqueTris[triIdx], center, normal, maxDist,
                                                                           instance, subMeshIndex))
                                            {
                                                hit = true;
                                                break;
                                            }
                                        }
                                    }
                                    for (size_t k = 0; !hit && k < largeTris.size(); ++k)
                                    {
                                        if (TriangleSupportsDecalPoint(opaqueTris[largeTris[k]], center, normal, maxDist,
                                                                       instance, subMeshIndex))
                                        {
                                            hit = true;
                                        }
                                    }
                                    if (hit)
                                    {
                                        ++resting;
                                    }
                                }
                            }
                        }
                    }
                    if (valid > 0u && resting * 4u >= valid * 3u)
                    {
                        detected.push_back(candidate);
                    }
                }
            }
        }
    }
    return hasBlendCandidates;
}

bool RenderScene::IsSubMeshBoundsValid(const sg::SubMesh& subMesh)
{
    // A new entry holds empty bounds, whose answer is already correct: they are never valid.
    SubMeshBoundsCheck& check = m_subMeshBoundsChecks[&subMesh];
    if (check.bounds != subMesh.GetAABB())
    {
        check.bounds    = subMesh.GetAABB();
        check.contained = SubMeshBoundsContainVertices(subMesh, m_vertices, m_indices);
    }
    return check.contained;
}

bool RenderScene::SetInstanceClass(uint32_t instance, uint32_t objectClass)
{
    const bool valid = instance < m_instanceClasses.size() && (objectClass == GI_STATIC || objectClass == GI_DYNAMIC);

    if (valid && m_instanceClasses[instance] != objectClass)
    {
        m_dirtyClasses                   |= m_instanceClasses[instance] | objectClass;

        m_instanceClasses[instance]       = objectClass;

        m_dirtyShadowInstances[instance]  = ShadowVisibilityDirty;

        m_triangleRecordsDirty             = true;
    }

    return valid;
}

void RenderScene::MarkVisibilityDirty(uint32_t instance)
{
    m_dirtyClasses                   |= m_instanceClasses[instance];
    m_dirtyShadowInstances[instance]  = ShadowVisibilityDirty;
    m_triangleRecordsDirty             = true;
}

bool RenderScene::SetInstanceEnabled(uint32_t instance, bool enabled)
{
    const bool valid = instance < m_instanceClasses.size();

    if (valid && (m_instanceEnabled[instance] != 0) != enabled)
    {
        m_instanceEnabled[instance] = enabled ? 1 : 0;
        MarkVisibilityDirty(instance);
    }

    return valid;
}

float RenderScene::GetInstanceOrientation(uint32_t instance) const
{
    return m_nodesData[instance].surfaceScale.w;
}

bool RenderScene::ValidateInstanceTransform(const Mat4& worldTransform, Mat4& normalMatrix)
{
    const float determinant = glm::determinant(worldTransform);

    bool valid              = worldTransform[0][3] == 0 && worldTransform[1][3] == 0 && worldTransform[2][3] == 0
                           && worldTransform[3][3] == 1 && std::isfinite(determinant) && determinant != 0;

    for (uint32_t column = 0; column < 4; ++column)
    {
        for (uint32_t row = 0; row < 4; ++row)
        {
            valid = valid && std::isfinite(worldTransform[column][row]);
        }
    }

    if (valid)
    {
        normalMatrix = glm::transpose(glm::inverse(worldTransform));

        for (uint32_t column = 0; column < 4; ++column)
        {
            for (uint32_t row = 0; row < 4; ++row)
            {
                valid = valid && std::isfinite(normalMatrix[column][row]);
            }
        }
    }

    return valid;
}

bool RenderScene::SetInstanceTransform(uint32_t instance, const Mat4& worldTransform)
{
    const bool valid = SetRenderTransform(instance, worldTransform);
    if (valid && m_worldStreaming)
    {
        m_worldStreaming->RecordPosition(instance, Vec3(worldTransform[3]));
    }
    return valid;
}

bool RenderScene::SetRenderTransform(uint32_t instance, const Mat4& worldTransform)
{
    Mat4       normalMatrix(1);
    const bool valid = instance < m_nodesData.size() && instance < m_instanceClasses.size()
                    && ValidateInstanceTransform(worldTransform, normalMatrix);
    if (valid && m_nodesData[instance].modelMatrix != worldTransform)
    {
        m_nodesData[instance]            = {worldTransform, normalMatrix};

        m_dirtyShadowInstances[instance] = ShadowVisibilityDirty;

        for (uint32_t axis = 0; axis < 3; ++axis)
        {
            const double scale = glm::length(glm::dvec3(worldTransform[axis]));

            m_nodesData[instance].surfaceScale[axis] =
                static_cast<float>(std::min(scale, static_cast<double>(std::numeric_limits<float>::max())));
        }

        m_nodesData[instance].surfaceScale.w  = glm::determinant(glm::dmat3(worldTransform)) < 0.0 ? -1.0f : 1.0f;

        m_dirtyClasses                       |= m_instanceClasses[instance];

        m_nodeBuffers.MarkDirty(instance * sizeof(sg::NodeData), sizeof(sg::NodeData));
    }

    return valid;
}

bool RenderScene::UpdateVertices(uint32_t first, VectorView<const asset::Vertex> vertices)
{
    // Immutable page ranges cannot be edited through the deformation ring.
    bool valid = m_meshRevisions.empty() && first <= m_vertices.size() && vertices.size() <= m_vertices.size() - first
              && (vertices.empty() || vertices.data() != nullptr);

    for (size_t index = 0; valid && index < vertices.size(); ++index)
    {
        const asset::Vertex& vertex = vertices[index];

        for (uint32_t i = 0; i < 4; ++i)
        {
            valid = valid && std::isfinite(vertex.pos[i]) && std::isfinite(vertex.normal[i]) && std::isfinite(vertex.tangent[i])
                 && std::isfinite(vertex.color[i]) && std::isfinite(vertex.joint0[i]) && std::isfinite(vertex.weight0[i]);
        }

        valid = valid && std::isfinite(vertex.uv0.x) && std::isfinite(vertex.uv0.y) && std::isfinite(vertex.uv1.x)
             && std::isfinite(vertex.uv1.y);
    }

    if (valid && !vertices.empty())
    {
        MarkVertexChanges(vertices, first);

        for (size_t i = 0; i < vertices.size(); ++i)
        {
            m_vertices[first + i] = vertices[i];
        }

        m_verticesDirty = true;

        // Shared mesh vertices can affect instances in both classes.
        for (const sg::Node* node : m_pScene->GetRenderableNodes())
        {
            bool affected = false;

            for (const sg::SubMesh* mesh : node->GetComponent<sg::Mesh>()->GetSubMeshes())
            {
                for (uint32_t i = 0; i < mesh->GetIndexCount(); ++i)
                {
                    const uint32_t vertex = m_indices[mesh->GetFirstIndex() + i];

                    affected              = affected || (vertex >= first && vertex - first < vertices.size());
                }
            }

            if (affected)
            {
                m_dirtyClasses        |= m_instanceClasses[node->GetRenderableIndex()];

                m_dirtySurfaceClasses |= m_instanceClasses[node->GetRenderableIndex()];
            }
        }
    }

    return valid;
}

bool RenderScene::UpdateMaterial(uint32_t material, const sg::MaterialData& sourceData)
{
    sg::MaterialData data = sourceData;
    data.textureSampling  = MaterialTextureSampling(sourceData);
    if (material < m_materialsData.size())
    {
        data.textureSampling.z = m_materialsData[material].textureSampling.z;
        // RefreshTransparency recomputes derived opacity metadata after edits.
        data.textureSampling.w +=
            static_cast<float>(static_cast<uint32_t>(m_materialsData[material].textureSampling.w) & ZEN_MATERIAL_AREA_MASK);
    }

    const double attenuationDistance = static_cast<double>(data.volumeIridescence.y) * m_sceneUnitScale;

    data.volumeIridescence.y =
        attenuationDistance > std::numeric_limits<float>::max() ? 0.0f : static_cast<float>(attenuationDistance);

    bool valid = material < m_materialsData.size() && UnitMaterialFactor(data.metallicFactor)
              && UnitMaterialFactor(data.roughnessFactor) && data.surfaceProperties.x >= 0 && data.surfaceProperties.y >= 0
              && data.surfaceProperties.y <= 2 && data.surfaceProperties.y == std::floor(data.surfaceProperties.y)
              && UnitMaterialFactor(data.surfaceProperties.w) && UnitMaterialFactor(data.materialProperties.x)
              && UnitMaterialFactor(data.materialProperties.y) && UnitMaterialFactor(data.materialProperties.z)
              && UnitMaterialFactor(data.materialProperties.w);

    for (const Vec4& value :
         {data.baseColorFactor, data.emissiveFactor, data.surfaceProperties, data.materialProperties, data.specularColorIor,
          data.specularGlossiness, data.diffuseFactor, data.clearcoatSheenSpecular, data.sheenColorTransmission,
          data.volumeIridescence, data.attenuationColorDispersion, data.iridescenceAnisotropy,
          data.diffuseTransmissionColorFactor, data.volumeScatterColorRetroreflection})
    {
        valid &= FiniteMaterialVector(value);
    }

    for (uint32_t component = 0; component < 4; ++component)
    {
        valid &= UnitMaterialFactor(data.baseColorFactor[component]) && data.emissiveFactor[component] >= 0.0f
              && UnitMaterialFactor(data.diffuseFactor[component]) && UnitMaterialFactor(data.clearcoatSheenSpecular[component])
              && UnitMaterialFactor(data.volumeScatterColorRetroreflection[component]);
    }

    for (uint32_t component = 0; component < 3; ++component)
    {
        valid &= data.specularColorIor[component] >= 0.0f && data.specularGlossiness[component] >= 0.0f
              && UnitMaterialFactor(data.sheenColorTransmission[component])
              && UnitMaterialFactor(data.attenuationColorDispersion[component])
              && UnitMaterialFactor(data.diffuseTransmissionColorFactor[component]);
    }

    valid &= (data.specularColorIor.w == 0.0f || data.specularColorIor.w >= 1.0f)
          && UnitMaterialFactor(data.specularGlossiness.w) && UnitMaterialFactor(data.sheenColorTransmission.w)
          && data.volumeIridescence.x >= 0.0f && data.volumeIridescence.y >= 0.0f
          && UnitMaterialFactor(data.volumeIridescence.z) && data.volumeIridescence.w >= 1.0f
          && data.attenuationColorDispersion.w >= 0.0f && data.iridescenceAnisotropy.x >= 0.0f
          && data.iridescenceAnisotropy.y >= data.iridescenceAnisotropy.x && UnitMaterialFactor(data.iridescenceAnisotropy.z)
          && UnitMaterialFactor(data.diffuseTransmissionColorFactor.w);

    for (const sg::TextureTransformData& transform : data.textureTransforms)
    {
        valid &= ValidateMaterialTextureTransform(transform, m_sceneSamplers.size());
    }

    for (int index : {data.bcTexIndex, data.mrTexIndex, data.normalTexIndex, data.occlusionTexIndex, data.emissiveTexIndex})
    {
        valid = valid
             && (index == -1
                 || (index >= 0 && static_cast<size_t>(index) < m_sceneTextures.size() && m_sceneTextures[index] != nullptr));
    }

    const int textureIndices[] = {data.bcTexIndex, data.mrTexIndex, data.normalTexIndex, data.occlusionTexIndex,
                                  data.emissiveTexIndex};
    for (uint32_t slot = 0; slot < 5; ++slot)
    {
        valid &= ValidateMaterialAtlasBinding(data.textureTransforms[slot], textureIndices[slot], *m_pScene);
    }

    for (int uv : {data.bcTexSet, data.mrTexSet, data.normalTexSet, data.aoTexSet, data.emissiveTexSet})
    {
        valid = valid && uv >= -1 && (uv <= 1 || (!m_uvCoordinates.empty() && uv < m_uvCoordinates[0].x));
    }

    for (const sg::MaterialTextureData& binding : data.featureTextures)
    {
        valid             &= FiniteMaterialVector(binding.properties)
                          && ValidateMaterialTextureTransform(binding.transform, m_sceneSamplers.size());

        const float index  = binding.properties.x;

        valid             &= index == std::floor(index) && index >= -1.0f && (index == -1.0f || index < m_sceneTextures.size());

        if (index >= 0.0f && index < m_sceneTextures.size())
        {
            valid &= m_sceneTextures[static_cast<size_t>(index)] != nullptr;
        }

        if (valid)
        {
            valid &= ValidateMaterialAtlasBinding(binding.transform, static_cast<int>(index), *m_pScene);
        }

        const float uv = binding.properties.y;

        valid &= uv >= 0.0f && uv == std::floor(uv) && (uv <= 1.0f || (!m_uvCoordinates.empty() && uv < m_uvCoordinates[0].x));
    }

    valid &=
        data.normalEncoding.x <= 1 && data.normalEncoding.y <= 1 && data.normalEncoding.z == 0 && data.normalEncoding.w == 0;
    for (uint32_t slot = 0; valid && slot < 2; ++slot)
    {
        const int  index    = slot == 0 ? data.normalTexIndex : static_cast<int>(data.featureTextures[6].properties.x);
        const bool xyNormal = index >= 0 && m_sceneTextures[index]->GetFormat() == DataFormat::eBC5UNORMBlock;
        valid               = (data.normalEncoding[slot] == 1) == xyNormal;
    }

    if (valid)
    {
        StoreMaterialBindings(material, sourceData, data);
    }
    if (valid && std::memcmp(&m_materialsData[material], &data, sizeof(data)) != 0)
    {
        const sg::MaterialData& previous = m_materialsData[material];

        const bool coverageChanged =
            previous.baseColorFactor.a != data.baseColorFactor.a || previous.bcTexIndex != data.bcTexIndex
            || previous.bcTexSet != data.bcTexSet || previous.sheenColorTransmission.w != data.sheenColorTransmission.w
            || previous.diffuseTransmissionColorFactor.w != data.diffuseTransmissionColorFactor.w
            || previous.materialProperties.z != data.materialProperties.z
            || previous.surfaceProperties.w != data.surfaceProperties.w || previous.diffuseFactor.a != data.diffuseFactor.a
            || std::memcmp(&previous.featureTextures[2], &data.featureTextures[2], sizeof(data.featureTextures[2])) != 0
            || glm::vec2(previous.surfaceProperties) != glm::vec2(data.surfaceProperties)
            || previous.textureTransforms[0].row0 != data.textureTransforms[0].row0
            || previous.textureTransforms[0].row1 != data.textureTransforms[0].row1
            || previous.textureTransforms[0].atlasRegion != data.textureTransforms[0].atlasRegion;
        if (coverageChanged)
        {
            m_restingDecalsDirty = true;
        }

        for (const sg::Node* node : m_pScene->GetRenderableNodes())
        {
            for (const sg::SubMesh* mesh : node->GetComponent<sg::Mesh>()->GetSubMeshes())
            {
                if (mesh->GetMaterial()->index == material)
                {
                    const uint32_t objectClass = m_instanceClasses[node->GetRenderableIndex()];

                    // Raster shadow coverage also depends on transmission, tint, IOR,
                    // thickness and their textures, beyond the ray-query alpha contract.
                    m_dirtyShadowInstances[node->GetRenderableIndex()] |=
                        coverageChanged ? ShadowVisibilityDirty : ShadowAppearanceDirty;

                    m_dirtySurfaceClasses |= objectClass;

                    if (coverageChanged)
                    {
                        m_dirtyClasses |= objectClass;
                    }
                }
            }
        }

        m_materialRevisions[material] = m_surfaceRevision + 1;
        m_materialsData[material]     = data;

        m_materialsDirty              = true;

        m_materialBuffers.MarkDirty(material * sizeof(sg::MaterialData), sizeof(sg::MaterialData));
    }

    return valid;
}

bool RenderScene::SetSceneBounds(const sg::AABB& bounds)
{
    const Vec3 center = bounds.GetCenter();

    const float side  = bounds.GetMaxExtent() * (64.0f / 62.0f);

    bool valid        = side > 0 && std::isfinite(side);

    for (uint32_t axis = 0; axis < 3; ++axis)
    {
        valid = valid && bounds.GetMin()[axis] <= bounds.GetMax()[axis] && std::isfinite(center[axis] - side)
             && std::isfinite(center[axis] + side);
    }

    if (valid && bounds != m_sceneBounds)
    {
        m_sceneBounds   = bounds;

        m_dirtyClasses |= GI_ALL;
    }

    return valid;
}

void RenderScene::BuildMeshVertexIndices(const sg::Scene& source, uint32_t firstVertex)
{
    HeapVector<uint32_t> visited(m_vertices.size() - firstVertex, UINT32_MAX);
    for (const sg::Node* node : source.GetRenderableNodes())
    {
        const sg::Mesh* mesh = node->GetComponent<sg::Mesh>();
        if (m_meshVertexIndices.find(mesh) == m_meshVertexIndices.end())
        {
            const uint32_t        meshIndex = static_cast<uint32_t>(m_meshVertexIndices.size());
            HeapVector<uint32_t>& vertices  = m_meshVertexIndices[mesh];
            for (const sg::SubMesh* primitive : mesh->GetSubMeshes())
            {
                for (uint32_t i = 0; i < primitive->GetIndexCount(); ++i)
                {
                    const uint32_t vertex = m_indices[primitive->GetFirstIndex() + i];
                    if (visited[vertex - firstVertex] != meshIndex)
                    {
                        visited[vertex - firstVertex] = meshIndex;
                        vertices.push_back(vertex);
                    }
                }
            }
        }
    }
}

bool RenderScene::ComputeGeometryBounds(sg::AABB&                 bounds,
                                        HeapVector<ShadowCaster>& shadowCasters,
                                        SubMeshWorldBounds&       subMeshBounds)
{
    bool valid    = true;

    bounds        = m_sceneBounds;

    shadowCasters = m_shadowCasters;
    shadowCasters.resize(m_nodesData.size());
    subMeshBounds.ranges = HeapVector<glm::uvec2>(m_nodesData.size(), glm::uvec2(0));
    subMeshBounds.bounds.reserve(m_subMeshWorldBounds.bounds.size());
    // UpdateVertices can leave authored bounds stale, while animation refreshes them
    // before this transaction. A failed commit stays dirty, so it checks again.
    if (m_verticesDirty)
    {
        m_subMeshBoundsChecks.clear();
    }

    for (const sg::Node* node : m_pScene->GetRenderableNodes())
    {
        const uint32_t instance = node->GetRenderableIndex();

        const uint32_t mask     = GetInstanceMask(instance);

        ShadowCaster& caster    = shadowCasters[instance];
        const bool    unchanged = instance < m_shadowCasters.size() && !m_verticesDirty && !m_dirtyShadowInstances[instance]
                               && IsFiniteBounds(caster.bounds)
                               && glm::all(glm::lessThanEqual(caster.bounds.GetMin(), caster.bounds.GetMax()));
        if (!unchanged)
        {
            caster.bounds = sg::AABB();
        }
        bool visibilityChanged = (m_dirtyShadowInstances[instance] & ShadowVisibilityDirty) != 0;

        if (mask && unchanged)
        {
            bounds.SetMin(caster.bounds.GetMin());
            bounds.SetMax(caster.bounds.GetMax());
        }
        else if (mask != 0)
        {
            const HashMap<const sg::Mesh*, HeapVector<uint32_t>>::const_iterator vertices =
                m_meshVertexIndices.find(node->GetComponent<sg::Mesh>());

            valid &= vertices != m_meshVertexIndices.end();

            if (vertices != m_meshVertexIndices.end())
            {
                for (uint32_t vertex : vertices->second)
                {
                    const Vec3 world(m_nodesData[instance].modelMatrix * Vec4(Vec3(m_vertices[vertex].pos), 1));

                    valid = valid && std::isfinite(world.x) && std::isfinite(world.y) && std::isfinite(world.z);

                    bounds.SetMin(world);

                    bounds.SetMax(world);

                    caster.bounds.SetMin(world);

                    caster.bounds.SetMax(world);

                    visibilityChanged |= m_dirtyShadowVertices[vertex] != 0;
                }
            }
        }

        const HeapVector<sg::SubMesh*>& subMeshes = node->GetComponent<sg::Mesh>()->GetSubMeshes();
        subMeshBounds.ranges[instance] =
            glm::uvec2(static_cast<uint32_t>(subMeshBounds.bounds.size()), static_cast<uint32_t>(subMeshes.size()));
        for (const sg::SubMesh* subMesh : subMeshes)
        {
            sg::AABB primitiveBounds = caster.bounds;
            if (mask != 0 && IsSubMeshBoundsValid(*subMesh))
            {
                sg::AABB worldBounds = subMesh->GetAABB();
                worldBounds.Transform(m_nodesData[instance].modelMatrix);
                if (IsFiniteBounds(worldBounds))
                {
                    primitiveBounds = worldBounds;
                    if (!m_meshRevisions.empty())
                    {
                        caster.bounds.SetMin(worldBounds.GetMin());
                        caster.bounds.SetMax(worldBounds.GetMax());
                        bounds.SetMin(worldBounds.GetMin());
                        bounds.SetMax(worldBounds.GetMax());
                    }
                }
            }
            subMeshBounds.bounds.push_back(primitiveBounds);
        }
        if (instance < m_shadowCasters.size())
        {
            visibilityChanged |= caster.bounds != m_shadowCasters[instance].bounds;
            if (visibilityChanged)
            {
                ++caster.rayVisibilityRevision;
            }
            if (visibilityChanged || m_dirtyShadowInstances[instance] != 0)
            {
                ++caster.revision;
            }
        }
    }

    // The cubic grid adds one cell of padding. Reject nonfinite bounds before
    // publishing any buffers or advancing the generation.
    const Vec3 center = bounds.GetCenter();

    const float side  = bounds.GetMaxExtent() * (64.0f / 62.0f);

    for (uint32_t axis = 0; axis < 3; ++axis)
    {
        valid = valid && std::isfinite(center[axis] - side) && std::isfinite(center[axis] + side);
    }

    return valid;
}

RHIBuffer* RenderScene::GetIndexBuffer() const
{
    return m_indexBuffers.GetBuffer();
}

RHIBuffer* RenderScene::GetVertexBuffer() const
{
    return m_vertexBuffers.GetBuffer();
}

RHIBuffer* RenderScene::GetUVBuffer() const
{
    return m_uvBuffers.GetBuffer();
}

uint32_t RenderScene::GetUVSetCount() const
{
    return m_uvCoordinates.empty() ? 0u : static_cast<uint32_t>(m_uvCoordinates[0].x);
}

Vec2 RenderScene::GetVertexUV(uint32_t vertex, uint32_t set) const
{
    const uint32_t stride = GetUVSetCount();
    Vec2           uv(0);
    if (vertex < m_vertices.size() && set < stride)
    {
        uv = m_uvCoordinates[1 + size_t(vertex) * stride + set];
    }
    return uv;
}

RHIBuffer* RenderScene::GetNodesDataSSBO() const
{
    return m_nodeBuffers.GetBuffer();
}

RHIBuffer* RenderScene::GetMaterialsDataSSBO() const
{
    return m_materialBuffers.GetBuffer();
}

uint64_t RenderScene::GetVertexGeneration() const
{
    return m_meshRevisions.empty() ? m_vertexBuffers.GetGeneration() : m_pageGeneration;
}

bool RenderScene::HasVertexGeneration(const RHIBuffer* buffer, uint64_t generation) const
{
    return m_meshRevisions.empty() ? m_vertexBuffers.ContainsGeneration(buffer, generation)
                                   : buffer != nullptr && buffer == GetVertexBuffer() && generation == m_pageGeneration;
}

void RenderScene::MarkVertexChanges(VectorView<const asset::Vertex> vertices, uint32_t first)
{
    size_t begin = 0;
    while (begin < vertices.size())
    {
        if (std::memcmp(&vertices[begin], &m_vertices[first + begin], sizeof(asset::Vertex)) == 0)
        {
            ++begin;
        }
        else
        {
            size_t end = begin + 1;
            while (end < vertices.size() && std::memcmp(&vertices[end], &m_vertices[first + end], sizeof(asset::Vertex)) != 0)
            {
                ++end;
            }
            m_vertexBuffers.MarkDirty(static_cast<uint32_t>((first + begin) * sizeof(asset::Vertex)),
                                      static_cast<uint32_t>((end - begin) * sizeof(asset::Vertex)));
            std::fill(m_dirtyShadowVertices.begin() + first + begin, m_dirtyShadowVertices.begin() + first + end, uint8_t(1));
            begin = end;
        }
    }
}

bool RenderScene::RefreshUVCoordinates()
{
    bool         valid  = true;
    const size_t stride = static_cast<size_t>(m_uvCoordinates[0].x);
    for (size_t vertex = 0; vertex < m_vertices.size(); ++vertex)
    {
        const HeapVector<sg::VertexTextureCoordinates>& coordinates = m_pScene->GetAssetData().vertexTexCoords;
        const size_t sets = vertex < coordinates.size() ? std::min(stride, coordinates[vertex].size()) : 0;
        for (size_t set = 0; set < std::max(sets, size_t(2)); ++set)
        {
            const Vec2 uv = set == 0 ? m_vertices[vertex].uv0 : set == 1 ? m_vertices[vertex].uv1 : coordinates[vertex][set];
            valid         = valid && std::isfinite(uv.x) && std::isfinite(uv.y);
            const size_t offset = 1 + vertex * stride + set;
            if (Vec2(m_uvCoordinates[offset]) != uv)
            {
                m_uvCoordinates[offset]       = uv;
                m_dirtyShadowVertices[vertex] = 1;
                m_uvBuffers.MarkDirty(static_cast<uint32_t>(offset * sizeof(Vec2)), sizeof(Vec2));
            }
        }
    }
    return valid;
}

bool RenderScene::CommitGeometryUpdates()
{
    return CommitGeometryUpdates(false);
}

bool RenderScene::CommitGeometryUpdates(bool pagesOnly)
{
    bool valid = m_geometryReady && !m_pRenderDevice->AreSubmissionsBlocked();
    if (valid && !pagesOnly && (m_transparencyDirty || m_materialsDirty || m_verticesDirty || m_triangleRecordsDirty))
    {
        RefreshTransparency();
    }
    if (valid && (m_dirtyClasses != 0 || m_verticesDirty || m_materialsDirty || m_triangleRecordsDirty))
    {
        HeapVector<InstanceTriangleRange> ranges;
        HeapVector<uint32_t>              materialTriangles;
        const RHIGPUInfo&                 gpu       = m_pRenderDevice->GetGPUInfo();
        uint64_t                          nodeBytes = 0, triangleBytes = 0, vertexBytes = 0, materialBytes = 0, uvBytes = 0;
        sg::AABB                          bounds;
        HeapVector<ShadowCaster>          shadowCasters;
        SubMeshWorldBounds                subMeshBounds;
        // Streamed opaque detail changes neither transforms nor authored
        // contact relationships. Keep the conservative bounds and decal
        // classification established at the last actual scene edit.
        valid = pagesOnly
             || ((!m_verticesDirty || RefreshUVCoordinates()) && ComputeGeometryBounds(bounds, shadowCasters, subMeshBounds));
        HeapVector<glm::uvec2> decals;
        bool                   hasBlendCandidates = m_hasBlendCandidates;
        bool                   decalsChanged      = false;
        if (valid && !pagesOnly && (m_restingDecalsDirty || (m_hasBlendCandidates && (m_dirtyClasses != 0 || m_verticesDirty))))
        {
            hasBlendCandidates = FindRestingDecals(subMeshBounds, decals);
            decalsChanged      = !std::equal(decals.begin(), decals.end(), m_restingDecals.begin(), m_restingDecals.end());
        }
        const bool rebuildRecords  = m_triangleRecordsDirty || decalsChanged;
        const bool geometryChanged = m_dirtyClasses != 0 || m_verticesDirty || rebuildRecords;
        uint32_t   triangleCount   = m_triangleRecordCount;
        if (valid && rebuildRecords)
        {
            valid = BuildTriangleLayout(ranges, materialTriangles, triangleCount, pagesOnly);
        }
        valid = valid
             && ValidateGIStorageBuffer(std::max(m_nodesData.size(), size_t(1)), sizeof(sg::NodeData), gpu, nodeBytes)
                    == GIResourceStatus::eSuccess
             && ValidateGIStorageBuffer(triangleCount, sizeof(glm::uvec4), gpu, triangleBytes) == GIResourceStatus::eSuccess
             && ValidateGIStorageBuffer(std::max(m_vertices.size(), size_t(1)), sizeof(asset::Vertex), gpu, vertexBytes)
                    == GIResourceStatus::eSuccess
             && ValidateGIStorageBuffer(std::max(m_materialsData.size(), size_t(1)), sizeof(sg::MaterialData), gpu,
                                        materialBytes)
                    == GIResourceStatus::eSuccess
             && ValidateGIStorageBuffer(m_uvCoordinates.size(), sizeof(Vec2), gpu, uvBytes) == GIResourceStatus::eSuccess;
        if (valid)
        {
            RHIBuffer* records = m_pTriangleRecordBuffer;
            if (rebuildRecords)
            {
                records = m_deferTriangleRecords
                            ? nullptr
                            : UploadTriangleRecords(decalsChanged ? decals : m_restingDecals, triangleCount);
            }
            const sg::NodeData  emptyNode{};
            const asset::Vertex emptyVertex{};
            valid = (m_deferTriangleRecords || triangleCount == 0 || records != nullptr)
                 && m_nodeBuffers.Update(*m_pRenderDevice, m_nodesData.empty() ? &emptyNode : m_nodesData.data(),
                                         static_cast<uint32_t>(nodeBytes), "scene_nodes")
                 && m_vertexBuffers.Update(*m_pRenderDevice, m_vertices.empty() ? &emptyVertex : m_vertices.data(),
                                           static_cast<uint32_t>(vertexBytes), "scene_vertices", true)
                 && (!m_materialsDirty || UploadMaterialBuffer("scene_materials", m_sceneTextureSlots.Get()))
                 && m_uvBuffers.Update(*m_pRenderDevice, m_uvCoordinates.data(), static_cast<uint32_t>(uvBytes), "scene_uv");
            if (valid)
            {
                m_restingDecalsDirty = false;
                m_hasBlendCandidates = hasBlendCandidates;
                if (decalsChanged)
                {
                    m_restingDecals = std::move(decals);
                    BuildRayMeshVariants();
                    m_dirtyClasses        |= GI_ALL;
                    m_dirtySurfaceClasses |= GI_ALL;
                }
                if (rebuildRecords)
                {
                    m_pRenderDevice->DestroyBuffer(m_pTriangleRecordBuffer);
                    m_instanceTriangleRanges = std::move(ranges);
                    m_materialTriangleCounts = std::move(materialTriangles);
                }
                m_pTriangleRecordBuffer = records;
                m_triangleRecordCount   = triangleCount;
                if (pagesOnly)
                {
                    for (size_t i = 0; i < m_shadowCasters.size(); ++i)
                    {
                        if (m_dirtyShadowInstances[i])
                        {
                            ++m_shadowCasters[i].revision;
                            ++m_shadowCasters[i].rayVisibilityRevision;
                        }
                    }
                }
                else
                {
                    m_pScene->GetAABB()  = bounds;
                    m_shadowCasters      = std::move(shadowCasters);
                    m_subMeshWorldBounds = std::move(subMeshBounds);
                }
                std::fill(m_dirtyShadowInstances.begin(), m_dirtyShadowInstances.end(), uint8_t(0));
                if (m_verticesDirty)
                {
                    std::fill(m_dirtyShadowVertices.begin(), m_dirtyShadowVertices.end(), uint8_t(0));
                }
                for (sg::Node* node : m_pScene->GetRenderableNodes())
                {
                    node->SetData(m_nodesData[node->GetRenderableIndex()]);
                }
                if (geometryChanged)
                {
                    ++m_geometryRevision;
                }
                if ((m_dirtyClasses & GI_STATIC) != 0)
                {
                    ++m_staticRevision;
                }
                if ((m_dirtyClasses & GI_DYNAMIC) != 0)
                {
                    ++m_dynamicRevision;
                }
                if (m_materialsDirty || m_dirtySurfaceClasses != 0)
                {
                    ++m_surfaceRevision;
                    if ((m_dirtySurfaceClasses & GI_STATIC) != 0)
                    {
                        ++m_staticSurfaceRevision;
                    }
                    if ((m_dirtySurfaceClasses & GI_DYNAMIC) != 0)
                    {
                        ++m_dynamicSurfaceRevision;
                    }
                }
                m_dirtyClasses         = 0;
                m_dirtySurfaceClasses  = 0;
                m_materialsDirty       = false;
                m_verticesDirty        = false;
                m_triangleRecordsDirty = false;
            }
            else if (rebuildRecords)
            {
                m_pRenderDevice->DestroyBuffer(records);
            }
        }
        if (!valid)
        {
            LOGE("Scene geometry update rejected; rendering stopped");
        }
        m_geometryReady = valid;
    }
    return valid;
}
} // namespace zen::rc
