#include "Math/Math.h"
#include "Utils/Errors.h"
#include "Graphics/RenderCore/V2/SceneRayQuery.h"
#include "Graphics/RenderCore/V2/RenderScene.h"
#include "Graphics/RenderCore/V2/RenderDevice.h"
#include "Graphics/RenderCore/V2/Renderer/RendererUtils.h"
#include "Graphics/RenderCore/V2/VoxelResourcePlanning.h"
#include "Graphics/RenderCore/V2/RenderConfig.h"
#include "Graphics/Shared/RayHitShading.h"
#include "Graphics/Shared/RayMasks.h"
#include "ZenFoundation/Templates/SmallVector.h"
#include <bit>
#include <cstring>

namespace zen::rc
{
namespace
{
bool SameGeometry(VectorView<const RHIAccelerationStructureGeometry> first,
                  VectorView<const RHIAccelerationStructureGeometry> second)
{
    bool same = first.size() == second.size();
    for (size_t i = 0; same && i < first.size(); ++i)
    {
        same = first[i].vertexCount == second[i].vertexCount && first[i].vertexStride == second[i].vertexStride
            && first[i].indexCount == second[i].indexCount && first[i].indexOffset == second[i].indexOffset
            && first[i].opaque == second[i].opaque
            && first[i].noDuplicateAnyHitInvocation == second[i].noDuplicateAnyHitInvocation
            && first[i].pOpacityMicromap == second[i].pOpacityMicromap
            && first[i].pOpacityIndexBuffer == second[i].pOpacityIndexBuffer;
    }
    return same;
}

// Whether a primitive can ever block a ray (MaterialMayOcclude over its largest vertex alpha). New
// Sponza's dirt decals (alpha factor 0.35) cover the walls just above every shadow-ray origin.
bool PrimitiveMayOcclude(const RenderScene& scene, const sg::SubMesh& primitive, uint32_t material)
{
    bool occludes = material >= scene.GetMaterialsData().size();
    if (!occludes)
    {
        const HeapVector<uint32_t>&      indices  = scene.GetIndices();
        const HeapVector<asset::Vertex>& vertices = scene.GetVertices();
        // Out-of-range indices count as fully opaque; the caller rejects the primitive anyway.
        const uint64_t end   = uint64_t(primitive.GetFirstIndex()) + primitive.GetIndexCount();
        float          alpha = end > indices.size() ? 1.0f : 0.0f;
        for (uint64_t index = primitive.GetFirstIndex(); index < std::min<uint64_t>(end, indices.size()); ++index)
        {
            alpha = std::max(alpha, indices[index] < vertices.size() ? vertices[indices[index]].color.a : 1.0f);
        }
        occludes = MaterialMayOcclude(scene.GetMaterialsData()[material], alpha);
    }
    return occludes;
}

// FNV-1a over the position bits; only the BLAS inputs (positions) matter.
uint64_t HashPositions(const HeapVector<asset::Vertex>& vertices, uint32_t begin, uint32_t end)
{
    uint64_t hash = 0xcbf29ce484222325ull;
    for (uint32_t vertex = begin; vertex < end; ++vertex)
    {
        for (uint32_t axis = 0; axis < 3; ++axis)
        {
            hash = (hash ^ std::bit_cast<uint32_t>(vertices[vertex].pos[axis])) * 0x100000001b3ull;
        }
    }
    return hash;
}
} // namespace

bool MaterialIsTransmissive(const sg::MaterialData& material)
{
    return material.sheenColorTransmission.w > 0.0f || material.diffuseTransmissionColorFactor.w > 0.0f;
}

RayTransmissionMode RenderScene::GetRayTransmissionMode() const
{
    RayTransmissionMode result = RayTransmissionMode::Binary;
    if (m_pScene != nullptr)
    {
        for (const sg::Node* node : m_pScene->GetRenderableNodes())
        {
            const uint32_t instance = node->GetRenderableIndex();
            if (GetInstanceMask(instance) != 0)
            {
                const HeapVector<sg::SubMesh*>& subMeshes = node->GetComponent<sg::Mesh>()->GetSubMeshes();
                for (uint32_t subMeshIndex = 0; subMeshIndex < subMeshes.size(); ++subMeshIndex)
                {
                    const sg::SubMesh* primitive     = subMeshes[subMeshIndex];
                    const uint32_t     materialIndex = primitive->GetMaterial()->index;
                    if (primitive->topology == sg::MeshTopology::Triangles && primitive->GetIndexCount() != 0
                        && materialIndex < m_materialsData.size() && !IsGIEnclosureDisabled(instance, materialIndex)
                        && !IsRestingDecal(instance, subMeshIndex))
                    {
                        const sg::MaterialData& material = m_materialsData[materialIndex];
                        if (material.sheenColorTransmission.w > 0.0f && material.volumeIridescence.x > 0.0f)
                        {
                            result = RayTransmissionMode::Volume;
                            break;
                        }
                        if (MaterialIsTransmissive(material)
                            || material.surfaceProperties.y == static_cast<float>(sg::AlphaMode::Blend))
                        {
                            result = RayTransmissionMode::Thin;
                        }
                    }
                }
                if (result == RayTransmissionMode::Volume)
                {
                    break;
                }
            }
        }
    }
    else
    {
        for (const sg::MaterialData& material : m_materialsData)
        {
            if (material.sheenColorTransmission.w > 0.0f && material.volumeIridescence.x > 0.0f)
            {
                result = RayTransmissionMode::Volume;
                break;
            }
            if (MaterialIsTransmissive(material) || material.surfaceProperties.y == static_cast<float>(sg::AlphaMode::Blend))
            {
                result = RayTransmissionMode::Thin;
            }
        }
    }
    return result;
}

const char* RayTransmissionShaderSuffix(RayTransmissionMode mode)
{
    const char* suffix = "";
    if (mode == RayTransmissionMode::Binary)
    {
        suffix = "Binary";
    }
    else if (mode == RayTransmissionMode::Thin)
    {
        suffix = "Thin";
    }
    return suffix;
}

bool MaterialIsOpaqueRayGeometry(const sg::MaterialData& material)
{
    return material.surfaceProperties.y == static_cast<float>(sg::AlphaMode::Opaque) && !MaterialIsTransmissive(material);
}

bool MaterialMayOcclude(const sg::MaterialData& material, float vertexAlpha)
{
    bool occludes = material.surfaceProperties.y == static_cast<float>(sg::AlphaMode::Opaque);
    if (!occludes)
    {
        const float alpha =
            vertexAlpha * (material.surfaceProperties.w > 0.5f ? material.diffuseFactor.a : material.baseColorFactor.a);
        occludes = material.surfaceProperties.y == static_cast<float>(sg::AlphaMode::Mask)
                     ? alpha >= material.surfaceProperties.x
                     : alpha > 0.0f;
    }
    return occludes;
}

const SceneRayQuery::Generation& SceneRayQuery::Current() const
{
    return m_recorded ? m_pending : m_active;
}

bool SceneRayQuery::IsReady() const
{
    return !m_device->AreSubmissionsBlocked() && Current().tlas != nullptr;
}

bool SceneRayQuery::HasNonOpaqueShadowCasters() const
{
    return Current().hasNonOpaqueShadowCasters;
}

bool SceneRayQuery::HasNonOpaqueGeometries() const
{
    return Current().hasNonOpaqueGeometries;
}

uint64_t SceneRayQuery::GetGeneration() const
{
    return IsReady() ? Current().generation : 0;
}

uint64_t SceneRayQuery::GetMemoryBytes() const
{
    // Cached TLASes retain their immutable BLAS dependencies even when the current
    // scene no longer contains those meshes. Count those allocations too, once.
    SmallVector<RHIAccelerationStructure*, 64>   structures;
    SmallVector<const SceneOpacityMicromap*, 64> micromaps;
    uint64_t                                     bytes =
        m_scratchBytes + m_pendingInstanceBytes + m_hitVertices.GetAllocatedBytes() + m_hitMaterials.GetAllocatedBytes();
    for (uint32_t i = 0; i < RenderFrameState::kMaxFramesInFlight + 2; ++i)
    {
        const Generation& generation = i == 0 ? m_active : i == 1 ? m_pending : m_cached[i - 2];
        for (RHIBuffer* buffer : {generation.geometryMetadata, generation.instanceMetadata})
        {
            bytes += buffer != nullptr ? buffer->GetRequiredSize() : 0;
        }
        if (generation.tlas != nullptr)
        {
            structures.push_back(generation.tlas);
        }
        for (const MeshBuild& mesh : generation.meshes)
        {
            for (const SharedPtr<SceneOpacityMicromap>& micromap : mesh.micromaps)
            {
                if (micromap && std::find(micromaps.begin(), micromaps.end(), micromap.Get()) == micromaps.end())
                {
                    micromaps.push_back(micromap.Get());
                    bytes += micromap->GetBufferBytes();
                    structures.push_back(micromap->GetStructure());
                }
            }
            if (mesh.structure != nullptr)
            {
                structures.push_back(mesh.structure);
            }
        }
    }
    // The RHI dependency types form three acyclic levels: TLAS, BLAS, micromap.
    // Flatten before sorting so large TLASes do not require quadratic membership scans.
    for (size_t i = 0; i < structures.size(); ++i)
    {
        for (RHIAccelerationStructure* dependency : structures[i]->GetReferencedStructures())
        {
            structures.push_back(dependency);
        }
    }
    std::sort(structures.begin(), structures.end(), std::less<RHIAccelerationStructure*>());
    for (size_t i = 0; i < structures.size(); ++i)
    {
        if (i == 0 || structures[i] != structures[i - 1])
        {
            bytes += structures[i]->GetSize();
        }
    }
    for (const RetiredMemory& retired : m_retired)
    {
        bytes += retired.bytes;
    }
    return bytes;
}

void SceneRayQuery::RetireReleasedMemory(uint64_t previousBytes)
{
    const uint64_t currentBytes = GetMemoryBytes();
    VERIFY_EXPR(currentBytes <= previousBytes);
    if (currentBytes < previousBytes)
    {
        m_retired.push_back({previousBytes - currentBytes, m_device->CaptureResourceRetirement()});
    }
}

void SceneRayQuery::Release(Generation& generation)
{
    m_device->DeferReleaseResource(generation.tlas);
    for (MeshBuild& mesh : generation.meshes)
    {
        m_device->DeferReleaseResource(mesh.structure);
    }
    m_device->DestroyBuffer(generation.geometryMetadata);
    m_device->DestroyBuffer(generation.instanceMetadata);
    generation = Generation{};
}

void SceneRayQuery::ReleaseGenerations()
{
    // Generations share BLASes, so account for the whole release at once.
    const uint64_t previousBytes = GetMemoryBytes();
    Release(m_pending);
    Release(m_active);
    for (Generation& generation : m_cached)
    {
        Release(generation);
    }
    RetireReleasedMemory(previousBytes);
    m_recorded = false;
}

void SceneRayQuery::Cache(Generation& generation)
{
    if (generation.tlas != nullptr)
    {
        VERIFY_EXPR(m_cached[generation.slot].tlas == nullptr);
        m_cached[generation.slot] = std::move(generation);
        generation                = Generation{};
    }
}

void SceneRayQuery::Destroy()
{
    ReleaseGenerations();
    const uint64_t hitBytes = m_hitVertices.GetAllocatedBytes() + m_hitMaterials.GetAllocatedBytes();
    if (hitBytes != 0)
    {
        m_retired.push_back({hitBytes, m_device->CaptureResourceRetirement()});
    }
    m_hitVertices.Destroy(*m_device);
    m_hitMaterials.Destroy(*m_device);
    m_hitVertexGeneration = 0;
    m_hitSurfaceRevision  = 0;
    m_hitStreamReady      = false;
    if (m_scratchBytes != 0)
    {
        m_retired.push_back({m_scratchBytes, m_device->CaptureResourceRetirement()});
    }
    m_device->DestroyBuffer(m_scratch);
    m_scratch              = nullptr;
    m_scratchBytes         = 0;
    m_pendingInstanceBytes = 0;
    m_recorded             = false;
    m_scene                = nullptr;
    m_reason               = "scene_not_ready";
}

bool SceneRayQuery::UpdateInput(RHIBuffer*& buffer, HeapVector<uint8_t>& payload, NameID name, uint32_t size, const void* data)
{
    bool valid = true;
    if (buffer == nullptr || buffer->GetRequiredSize() < size)
    {
        RHIBuffer* replacement = m_device->CreateStorageBuffer(size, static_cast<const uint8_t*>(data), name);
        valid                  = replacement != nullptr;
        if (valid)
        {
            if (buffer != nullptr)
            {
                m_retired.push_back({buffer->GetRequiredSize(), m_device->CaptureResourceRetirement()});
            }
            m_device->DestroyBuffer(buffer);
            buffer = replacement;
        }
    }
    else if (payload.size() != size || std::memcmp(payload.data(), data, size) != 0)
    {
        valid = m_device->UpdateBuffer(buffer, size, static_cast<const uint8_t*>(data));
    }
    if (valid)
    {
        payload.resize(size);
        std::memcpy(payload.data(), data, size);
    }
    return valid;
}

bool SceneRayQuery::PrepareMeshes(RenderScene& scene, HeapVector<glm::uvec4>& metadata)
{
    bool valid = true;
    for (const sg::Node* node : scene.GetRenderableNodes())
    {
        const sg::Mesh* mesh    = node->GetComponent<sg::Mesh>();
        const uint32_t  variant = scene.GetRayMeshVariant(node->GetRenderableIndex());
        bool            present = false;
        for (const MeshBuild& existing : m_pending.meshes)
        {
            present |= existing.mesh == mesh && existing.enclosureVariant == variant;
        }
        if (!present && scene.GetInstanceMask(node->GetRenderableIndex()) != 0)
        {
            valid &= PrepareMesh(scene, *mesh, variant, false, metadata);
            valid &= PrepareMesh(scene, *mesh, variant, true, metadata);
        }
    }
    return valid;
}

bool SceneRayQuery::PrepareMesh(RenderScene&            scene,
                                const sg::Mesh&         mesh,
                                uint32_t                variant,
                                bool                    lightFixtures,
                                HeapVector<glm::uvec4>& metadata)
{
    bool      valid = true;
    MeshBuild build;
    build.mesh                      = &mesh;
    build.lightFixtures             = lightFixtures;
    build.enclosureVariant          = variant;
    build.metadataOffset            = static_cast<uint32_t>(metadata.size());
    const MeshBuild* coverageSource = nullptr;
    for (const MeshBuild& candidate : m_active.meshes)
    {
        if (candidate.mesh == &mesh && candidate.enclosureVariant == variant && candidate.lightFixtures == lightFixtures
            && m_active.indexIdentity == scene.GetIndexBuffer()->GetStableId())
        {
            coverageSource = &candidate;
            break;
        }
    }
    bool                            primitivesValid = true;
    const HeapVector<sg::SubMesh*>& subMeshes       = mesh.GetSubMeshes();
    for (uint32_t subMeshIndex = 0; subMeshIndex < subMeshes.size(); ++subMeshIndex)
    {
        const sg::SubMesh* primitive = subMeshes[subMeshIndex];
        const bool         castsShadows =
            variant == UINT32_MAX ? primitive->castsShadows : scene.SubMeshCastsShadows(variant, subMeshIndex, *primitive);
        if (primitive->topology == sg::MeshTopology::Triangles && castsShadows != lightFixtures
            && (variant == UINT32_MAX
                || (!scene.IsGIEnclosureDisabled(variant, primitive->GetMaterial()->index)
                    && !scene.IsRestingDecal(variant, subMeshIndex)))
            && primitive->GetIndexCount() != 0 && PrimitiveMayOcclude(scene, *primitive, primitive->GetMaterial()->index))
        {
            const uint32_t                   material = primitive->GetMaterial()->index;
            RHIAccelerationStructureGeometry geometry;
            geometry.pVertexBuffer = scene.GetVertexBuffer();
            geometry.pIndexBuffer  = scene.GetIndexBuffer();
            geometry.vertexStride  = sizeof(asset::Vertex);
            geometry.vertexCount   = static_cast<uint32_t>(scene.GetVertices().size());
            geometry.indexOffset   = uint64_t(primitive->GetFirstIndex()) * sizeof(uint32_t);
            geometry.indexCount    = primitive->GetIndexCount();
            // Keep opaque=true only for truly opaque, non-transmissive surfaces so hardware early-out
            // stays fast. Transmissive and blended geometries set noDuplicateAnyHitInvocation so
            // unordered any-hit traversal never double-counts an interface.
            const bool validMaterial = material < scene.GetMaterialsData().size();
            geometry.opaque          = !validMaterial || MaterialIsOpaqueRayGeometry(scene.GetMaterialsData()[material]);
            geometry.noDuplicateAnyHitInvocation =
                !geometry.opaque && validMaterial
                && (scene.GetMaterialsData()[material].surfaceProperties.y == static_cast<float>(sg::AlphaMode::Blend)
                    || MaterialIsTransmissive(scene.GetMaterialsData()[material]));
            SharedPtr<SceneOpacityMicromap> previousMicromap;
            const size_t                    geometryIndex = build.geometries.size();
            if (coverageSource != nullptr && geometryIndex < coverageSource->geometries.size()
                && coverageSource->geometries[geometryIndex].indexOffset == geometry.indexOffset
                && coverageSource->geometries[geometryIndex].indexCount == geometry.indexCount)
            {
                previousMicromap = coverageSource->micromaps[geometryIndex];
            }
            const bool                      sameCoverage = m_active.vertexIdentity == scene.GetVertexBuffer()->GetStableId()
                                                        && m_active.vertexGeneration == scene.GetVertexGeneration()
                                                        && m_active.surfaceRevision == scene.GetSurfaceRevision();
            SharedPtr<SceneOpacityMicromap> micromap =
                previousMicromap && sameCoverage && !geometry.opaque
                    ? previousMicromap
                    : SceneOpacityMicromap::Prepare(m_device, scene, geometry, material, previousMicromap);
            if (micromap)
            {
                micromap->Attach(geometry);
            }
            build.micromaps.push_back(std::move(micromap));
            build.hasNonOpaque |= !geometry.opaque;
            build.geometries.push_back(geometry);
            metadata.push_back({primitive->GetFirstIndex(), material, geometry.indexCount / 3, 0});
            primitivesValid &= geometry.indexCount % 3 == 0 && primitive->GetFirstIndex() <= scene.GetIndices().size()
                            && geometry.indexCount <= scene.GetIndices().size() - primitive->GetFirstIndex();
        }
    }
    valid &= primitivesValid;
    if (!build.geometries.empty() && primitivesValid)
    {
        RHIAccelerationStructureBuildDesc desc;
        desc.geometries            = MakeVecView(build.geometries);
        desc.allowUpdate           = true;
        build.sizes                = GDynamicRHI->GetAccelerationStructureBuildSizes(desc);
        valid                     &= build.sizes.IsValid();
        const MeshBuild* previous  = nullptr;
        for (const MeshBuild& candidate : m_active.meshes)
        {
            if (candidate.mesh == &mesh && candidate.enclosureVariant == variant && candidate.lightFixtures == lightFixtures
                && m_active.indexIdentity == scene.GetIndexBuffer()->GetStableId()
                && SameGeometry(MakeVecView(candidate.geometries), MakeVecView(build.geometries)))
            {
                previous = &candidate;
                break;
            }
        }
        const bool sameVertices = m_active.vertexIdentity == scene.GetVertexBuffer()->GetStableId()
                               && m_active.vertexGeneration == scene.GetVertexGeneration();
        if (previous != nullptr && (sameVertices || !scene.HasUncommittedVertices()))
        {
            // The BLAS holds its own copy of the positions, so an unchanged mesh
            // keeps it even when another mesh's deformation replaced the buffer.
            build.vertexBegin = previous->vertexBegin;
            build.vertexEnd   = previous->vertexEnd;
            build.positionHash =
                sameVertices ? previous->positionHash : HashPositions(scene.GetVertices(), build.vertexBegin, build.vertexEnd);
            build.structure = previous->structure;
            build.structure->AddReference();
            build.refits     = previous->refits;
            build.needsBuild = build.positionHash != previous->positionHash;
            // Refit in place; rebuild after kMaxRefits to bound BVH degradation.
            build.update = build.needsBuild && previous->refits < kMaxRefits;
            build.refits = build.needsBuild ? (build.update ? previous->refits + 1 : 0) : previous->refits;
        }
        else if (previous != nullptr)
        {
            // CPU vertices are ahead of the committed buffer, so they cannot prove
            // this mesh unchanged: refit unconditionally and record no hash.
            build.vertexBegin = previous->vertexBegin;
            build.vertexEnd   = previous->vertexEnd;
            build.structure   = previous->structure;
            build.structure->AddReference();
            build.update = previous->refits < kMaxRefits;
            build.refits = build.update ? previous->refits + 1 : 0;
        }
        else
        {
            build.vertexBegin = UINT32_MAX;
            for (uint32_t subMeshIndex = 0; subMeshIndex < subMeshes.size(); ++subMeshIndex)
            {
                const sg::SubMesh* primitive = subMeshes[subMeshIndex];
                const bool castsShadows = variant == UINT32_MAX ? primitive->castsShadows
                                                                : scene.SubMeshCastsShadows(variant, subMeshIndex, *primitive);
                if (primitive->topology == sg::MeshTopology::Triangles && castsShadows != lightFixtures
                    && (variant == UINT32_MAX || !scene.IsGIEnclosureDisabled(variant, primitive->GetMaterial()->index)))
                {
                    for (uint32_t i = 0; i < primitive->GetIndexCount(); ++i)
                    {
                        const uint32_t vertex = scene.GetIndices()[primitive->GetFirstIndex() + i];
                        build.vertexBegin     = std::min(build.vertexBegin, vertex);
                        build.vertexEnd       = std::max(build.vertexEnd, vertex + 1);
                    }
                }
            }
            valid &= build.vertexEnd <= scene.GetVertices().size();
            // A zero hash forces the next comparison to refit; it never proves equality.
            build.positionHash = valid && !scene.HasUncommittedVertices()
                                   ? HashPositions(scene.GetVertices(), build.vertexBegin, build.vertexEnd)
                                   : 0;
        }
        m_pending.meshes.push_back(std::move(build));
    }
    return valid;
}

bool SceneRayQuery::Prepare(RenderScene& scene, uint64_t budgetBytes)
{
    uint32_t slot = ToIndex(GRenderFrameState.GetFrameSlot());
    if (m_active.tlas != nullptr && m_active.slot == slot)
    {
        slot = (slot + 1) % std::max(2u, GRenderFrameState.GetNumFramesInFlight());
    }
    m_pending                    = std::move(m_cached[slot]);
    m_cached[slot]               = Generation{};
    m_pending.slot               = slot;
    const uint64_t previousBytes = GetMemoryBytes();
    for (MeshBuild& mesh : m_pending.meshes)
    {
        m_device->DeferReleaseResource(mesh.structure);
    }
    m_pending.meshes.clear();
    m_pending.hasNonOpaqueShadowCasters = false;
    m_pending.hasNonOpaqueGeometries    = false;
    RetireReleasedMemory(previousBytes);
    HeapVector<glm::uvec4>                       geometryMetadata;
    HeapVector<glm::uvec4>                       instanceMetadata;
    HeapVector<RHIAccelerationStructureInstance> instances;
    HeapVector<size_t>                           instanceMeshes;
    bool                                         valid = PrepareMeshes(scene, geometryMetadata);
    for (const sg::Node* node : scene.GetRenderableNodes())
    {
        if (scene.GetInstanceMask(node->GetRenderableIndex()) != 0)
        {
            const uint32_t variant = scene.GetRayMeshVariant(node->GetRenderableIndex());
            // A mesh with light fixtures has two structures, so its node gets two instances.
            for (size_t meshIndex = 0; meshIndex < m_pending.meshes.size(); ++meshIndex)
            {
                const MeshBuild& mesh = m_pending.meshes[meshIndex];
                if (mesh.mesh == node->GetComponent<sg::Mesh>() && mesh.enclosureVariant == variant)
                {
                    const Mat4&                      transform = scene.GetInstanceTransform(node->GetRenderableIndex());
                    RHIAccelerationStructureInstance instance;
                    for (uint32_t row = 0; row < 3; ++row)
                    {
                        for (uint32_t column = 0; column < 4; ++column)
                        {
                            instance.transform[row][column] = transform[column][row];
                        }
                    }
                    instance.customIndex = static_cast<uint32_t>(instances.size());
                    instance.mask        = mesh.lightFixtures ? ZEN_RAY_MASK_LIGHT_FIXTURE : ZEN_RAY_MASK_SHADOW_CASTER;
                    // Culling is evaluated with the raster material in the candidate shader.
                    instance.flags.SetFlag(RHIAccelerationStructureInstanceFlagBits::eDisableTriangleCulling);
                    // A singular transform is invalid in a TLAS and covers no area, so no ray
                    // could hit the instance; omitting it keeps the rest of the frame valid.
                    if (instance.HasInvertibleTransform())
                    {
                        instances.push_back(instance);
                        instanceMeshes.push_back(meshIndex);
                        instanceMetadata.push_back({node->GetRenderableIndex(), mesh.metadataOffset, 0, 0});
                        m_pending.hasNonOpaqueGeometries |= mesh.hasNonOpaque;
                        if (!mesh.lightFixtures)
                        {
                            m_pending.hasNonOpaqueShadowCasters |= mesh.hasNonOpaque;
                        }
                    }
                }
            }
        }
    }
    valid &= instances.size() <= 0xffffffu && instances.size() <= m_device->GetGPUInfo().rayQuery.maxInstances;
    // The TLAS is rebuilt for every generation: it is small, and refitting it would
    // let BVH quality degrade without bound while instances move.
    RHIAccelerationStructureBuildDesc tlasDesc;
    tlasDesc.type                                       = RHIAccelerationStructureType::eTopLevel;
    tlasDesc.instances                                  = MakeVecView(instances);
    const RHIAccelerationStructureBuildSizes tlasSizes  = GDynamicRHI->GetAccelerationStructureBuildSizes(tlasDesc);
    valid                                              &= tlasSizes.IsValid();
    uint64_t scratchSize                                = tlasSizes.buildScratchSize;
    uint64_t newStructureBytes                          = 0;
    for (const MeshBuild& mesh : m_pending.meshes)
    {
        for (const SharedPtr<SceneOpacityMicromap>& micromap : mesh.micromaps)
        {
            if (micromap)
            {
                scratchSize = std::max(scratchSize, micromap->GetScratchBytes());
            }
        }
        newStructureBytes += mesh.structure == nullptr ? mesh.sizes.storageSize : 0;
        if (mesh.needsBuild)
        {
            scratchSize = std::max(scratchSize, mesh.update ? mesh.sizes.updateScratchSize : mesh.sizes.buildScratchSize);
        }
    }
    const uint32_t alignment  = m_device->GetGPUInfo().rayQuery.scratchAlignment;
    scratchSize              += alignment;
    // Scratch only grows; a replacement retires the previous buffer.
    const uint64_t scratchGrowth = scratchSize > m_scratchBytes ? scratchSize : 0;
    // Shader metadata descriptors remain valid even for zero-instance scenes.
    if (instanceMetadata.empty())
    {
        instanceMetadata.push_back(glm::uvec4(0));
    }
    if (geometryMetadata.empty())
    {
        geometryMetadata.push_back(glm::uvec4(0));
    }
    bool reuseTLAS = m_pending.tlas != nullptr && m_pending.tlas->GetSize() >= tlasSizes.storageSize;
    if (reuseTLAS)
    {
        const std::span<RHIAccelerationStructure* const> references = m_pending.tlas->GetReferencedStructures();
        reuseTLAS                                                   = references.size() == m_pending.meshes.size();
        for (size_t i = 0; reuseTLAS && i < references.size(); ++i)
        {
            reuseTLAS = references[i] == m_pending.meshes[i].structure;
        }
    }
    uint64_t       bytes        = reuseTLAS ? 0 : tlasSizes.storageSize;
    const uint64_t inputSizes[] = {geometryMetadata.size() * sizeof(glm::uvec4), instanceMetadata.size() * sizeof(glm::uvec4)};
    RHIBuffer*     inputs[]     = {m_pending.geometryMetadata, m_pending.instanceMetadata};
    for (uint32_t i = 0; i < 2; ++i)
    {
        bytes += inputs[i] == nullptr || inputs[i]->GetRequiredSize() < inputSizes[i] ? inputSizes[i] : 0;
    }
    uint64_t metadataBytes  = 0;

    valid                  &= scratchSize <= UINT32_MAX && tlasSizes.instanceDataSize <= UINT32_MAX
                           && ValidateGIStorageBuffer(geometryMetadata.size(), sizeof(glm::uvec4), m_device->GetGPUInfo(), metadataBytes)
                                  == GIResourceStatus::eSuccess
                           && ValidateGIStorageBuffer(instanceMetadata.size(), sizeof(glm::uvec4), m_device->GetGPUInfo(), metadataBytes)
                                  == GIResourceStatus::eSuccess;
    const uint64_t added    = bytes + newStructureBytes + scratchGrowth + tlasSizes.instanceDataSize;
    if (valid && budgetBytes != 0 && (added > budgetBytes || GetMemoryBytes() > budgetBytes - added))
    {
        valid    = false;
        m_reason = "acceleration_structure_budget";
    }
    if (valid)
    {
        HeapVector<RHIAccelerationStructure*> references;
        for (MeshBuild& mesh : m_pending.meshes)
        {
            if (mesh.structure == nullptr)
            {
                HeapVector<RHIAccelerationStructure*> micromaps;
                for (const SharedPtr<SceneOpacityMicromap>& micromap : mesh.micromaps)
                {
                    if (micromap)
                    {
                        micromaps.push_back(micromap->GetStructure());
                    }
                }
                RHIAccelerationStructureCreateInfo info;
                info.size                 = mesh.sizes.storageSize;
                info.tag                  = "scene_blas";
                info.referencedStructures = MakeVecView(micromaps);
                mesh.structure            = GDynamicRHI->CreateAccelerationStructure(info);
            }
            valid &= mesh.structure != nullptr;
            references.push_back(mesh.structure);
        }
        if (valid)
        {
            for (size_t i = 0; i < instances.size(); ++i)
            {
                instances[i].pStructure = references[instanceMeshes[i]];
            }
            if (!reuseTLAS)
            {
                RHIAccelerationStructureCreateInfo info;
                info.type                             = RHIAccelerationStructureType::eTopLevel;
                info.size                             = tlasSizes.storageSize;
                info.tag                              = "scene_tlas";
                info.referencedStructures             = MakeVecView(references);
                RHIAccelerationStructure* replacement = GDynamicRHI->CreateAccelerationStructure(info);
                valid                                 = replacement != nullptr;
                if (valid)
                {
                    const uint64_t beforeRelease = GetMemoryBytes();
                    m_device->DeferReleaseResource(m_pending.tlas);
                    m_pending.tlas = nullptr;
                    RetireReleasedMemory(beforeRelease);
                    m_pending.tlas = replacement;
                }
            }
            valid = valid
                 && UpdateInput(m_pending.geometryMetadata, m_pending.geometryMetadataPayload, "ray_geometry_metadata",
                                static_cast<uint32_t>(inputSizes[0]), geometryMetadata.data())
                 && UpdateInput(m_pending.instanceMetadata, m_pending.instanceMetadataPayload, "ray_instance_metadata",
                                static_cast<uint32_t>(inputSizes[1]), instanceMetadata.data());
            if (valid && scratchGrowth != 0)
            {
                if (m_scratchBytes != 0)
                {
                    m_retired.push_back({m_scratchBytes, m_device->CaptureResourceRetirement()});
                }
                m_device->DestroyBuffer(m_scratch);
                RHIBufferCreateInfo scratch;
                scratch.size         = scratchSize;
                scratch.allocateType = RHIBufferAllocateType::eGPU;
                scratch.usageFlags.SetFlag(RHIBufferUsageFlagBits::eStorageBuffer);
                if (m_device->GetGPUInfo().rayQuery.bufferDeviceAddress)
                {
                    scratch.usageFlags.SetFlag(RHIBufferUsageFlagBits::eDeviceAddress);
                }
                scratch.tag    = "ray_build_scratch";
                m_scratch      = m_device->CreateBuffer(scratch);
                m_scratchBytes = m_scratch != nullptr ? scratchSize : 0;
            }
            valid = valid && m_pending.tlas != nullptr && m_pending.geometryMetadata != nullptr
                 && m_pending.instanceMetadata != nullptr && m_scratch != nullptr;
            if (valid)
            {
                m_pending.instances    = std::move(instances);
                m_pendingInstanceBytes = tlasSizes.instanceDataSize;
            }
        }
    }
    return valid;
}

void SceneRayQuery::RecordBuilds(RenderScene& scene)
{
    RenderGraph*                      graph = m_device->GetCurrentFrameRDG();
    RHIAccelerationStructureBuildInfo info;
    info.pScratchBuffer          = m_scratch;
    const uint64_t alignment     = m_device->GetGPUInfo().rayQuery.scratchAlignment;
    info.scratchOffset           = (alignment - m_scratch->GetDeviceAddress() % alignment) % alignment;
    info.description.allowUpdate = true;
    for (const MeshBuild& mesh : m_pending.meshes)
    {
        for (const SharedPtr<SceneOpacityMicromap>& micromap : mesh.micromaps)
        {
            if (micromap)
            {
                micromap->Record(scene, m_scratch, info.scratchOffset);
            }
        }
        m_statistics.built   += mesh.needsBuild && !mesh.update ? 1 : 0;
        m_statistics.updated += mesh.update ? 1 : 0;
        m_statistics.reused  += mesh.needsBuild ? 0 : 1;
        if (mesh.needsBuild)
        {
            // Updates and periodic rebuilds write the existing BLAS in place; the graph
            // orders them after the previous generation's readers.
            info.pDestination           = mesh.structure;
            info.pSource                = mesh.update ? mesh.structure : nullptr;
            info.description.geometries = MakeVecView(mesh.geometries);
            graph->AddTransferPass(mesh.update ? "UpdateSceneBLAS" : "BuildSceneBLAS").BuildAccelerationStructure(info);
        }
    }
    info.description.geometries  = {};
    info.description.type        = RHIAccelerationStructureType::eTopLevel;
    info.description.instances   = MakeVecView(m_pending.instances);
    info.description.allowUpdate = false;
    info.pDestination            = m_pending.tlas;
    info.pSource                 = nullptr;
    graph->AddTransferPass("BuildSceneTLAS").BuildAccelerationStructure(info);
    m_pending.geometryRevision = scene.GetGeometryRevision();
    m_pending.surfaceRevision  = scene.GetSurfaceRevision();
    m_pending.vertexIdentity   = scene.GetVertexBuffer()->GetStableId();
    m_pending.vertexGeneration = scene.GetVertexGeneration();
    m_pending.indexIdentity    = scene.GetIndexBuffer()->GetStableId();
    m_pending.generation       = m_active.generation + 1;
    m_recorded                 = true;
}

bool SceneRayQuery::PrepareHitShading(RenderScene& scene, uint64_t budgetBytes)
{
    m_hitStreamReady   = false;
    const bool enabled = RenderConfig::GetInstance().hybridHitStream;
    bool       ready   = true;
    if (enabled)
    {
        const bool verticesChanged =
            m_hitVertices.GetBuffer() == nullptr || m_hitVertexGeneration != scene.GetVertexGeneration();
        const bool materialsChanged =
            m_hitMaterials.GetBuffer() == nullptr || m_hitSurfaceRevision != scene.GetSurfaceRevision();
        const HeapVector<asset::Vertex>&    vertices    = scene.GetVertices();
        const HeapVector<sg::MaterialData>& materials   = scene.GetMaterialsData();
        uint64_t                            vertexBytes = 0, materialBytes = 0;
        ready = (!verticesChanged || !scene.HasUncommittedVertices()) && (!materialsChanged || !scene.HasUncommittedMaterials())
             && ValidateGIStorageBuffer(std::max(vertices.size(), size_t(1)), sizeof(RayHitVertex), m_device->GetGPUInfo(),
                                        vertexBytes)
                    == GIResourceStatus::eSuccess
             && ValidateGIStorageBuffer(std::max(materials.size(), size_t(1)), sizeof(RayHitMaterial), m_device->GetGPUInfo(),
                                        materialBytes)
                    == GIResourceStatus::eSuccess;
        // Reserve a complete new slot before updating either stream. Existing ring slots and
        // retired resources remain included in the query budget until GPU retirement.
        const uint64_t additional = (verticesChanged ? vertexBytes : 0) + (materialsChanged ? materialBytes : 0);
        ready                     = ready && (budgetBytes == 0 || GetMemoryBytes() + additional <= budgetBytes);
        if (ready && verticesChanged)
        {
            HeapVector<RayHitVertex> compact(std::max(vertices.size(), size_t(1)));
            for (size_t i = 0; i < vertices.size(); ++i)
            {
                compact[i] = {vertices[i].normal, vertices[i].tangent, vertices[i].color};
            }
            m_hitVertices.MarkDirty(0, static_cast<uint32_t>(vertexBytes));
            uint64_t retiredBytes = 0;
            ready = m_hitVertices.Update(*m_device, compact.data(), static_cast<uint32_t>(vertexBytes), "ray_hit_vertices",
                                         false, &retiredBytes);
            if (retiredBytes != 0)
            {
                m_retired.push_back({retiredBytes, m_device->CaptureResourceRetirement()});
            }
        }
        if (ready && materialsChanged)
        {
            HeapVector<RayHitMaterial> compact(std::max(materials.size(), size_t(1)));
            for (size_t i = 0; i < materials.size(); ++i)
            {
                const sg::MaterialData& source           = materials[i];
                RayHitMaterial&         target           = compact[i];
                const bool              specular         = source.surfaceProperties.w > 0.5f;
                bool                    hasExtraTextures = source.occlusionTexIndex >= 0;
                for (uint32_t slot = 0; slot < 17; ++slot)
                {
                    if (slot != 2 && slot != 3 && source.featureTextures[slot].properties.x >= 0.0f)
                    {
                        hasExtraTextures = true;
                    }
                }
                target.baseColorFactor                   = specular ? source.diffuseFactor : source.baseColorFactor;
                target.emissiveFactor                    = source.emissiveFactor;
                target.surfaceProperties                 = source.surfaceProperties;
                target.materialProperties                = source.materialProperties;
                target.specularColorIor                  = source.specularColorIor;
                target.specularFactor                    = source.specularGlossiness;
                target.clearcoatSheenSpecular            = source.clearcoatSheenSpecular;
                target.sheenColorTransmission            = source.sheenColorTransmission;
                target.volumeIridescence                 = source.volumeIridescence;
                target.attenuationColorDispersion        = source.attenuationColorDispersion;
                target.iridescenceAnisotropy             = source.iridescenceAnisotropy;
                target.diffuseTransmissionColorFactor    = source.diffuseTransmissionColorFactor;
                target.volumeScatterColorRetroreflection = source.volumeScatterColorRetroreflection;
                target.normalEncoding                    = source.normalEncoding;
                target.textureSampling                   = source.textureSampling;
                target.factors     = Vec4(source.metallicFactor, source.roughnessFactor, hasExtraTextures ? 1.0f : 0.0f, 0.0f);
                target.textures[0] = specular ? source.featureTextures[2]
                                              : sg::MaterialTextureData{Vec4(source.bcTexIndex, source.bcTexSet, 0, 0),
                                                                        source.textureTransforms[0]};
                target.textures[1] = specular ? source.featureTextures[3]
                                              : sg::MaterialTextureData{Vec4(source.mrTexIndex, source.mrTexSet, 0, 0),
                                                                        source.textureTransforms[1]};
                target.textures[2] = {Vec4(source.normalTexIndex, source.normalTexSet, 0, 0), source.textureTransforms[2]};
                target.textures[3] = {Vec4(source.emissiveTexIndex, source.emissiveTexSet, 0, 0), source.textureTransforms[4]};
            }
            m_hitMaterials.MarkDirty(0, static_cast<uint32_t>(materialBytes));
            uint64_t retiredBytes = 0;
            ready = m_hitMaterials.Update(*m_device, compact.data(), static_cast<uint32_t>(materialBytes), "ray_hit_materials",
                                          false, &retiredBytes);
            if (retiredBytes != 0)
            {
                m_retired.push_back({retiredBytes, m_device->CaptureResourceRetirement()});
            }
        }
        if (ready)
        {
            m_hitVertexGeneration = scene.GetVertexGeneration();
            m_hitSurfaceRevision  = scene.GetSurfaceRevision();
            m_hitStreamReady      = true;
            if (verticesChanged || materialsChanged)
            {
                LOGI("Ray hit shading stream: vertex-bytes={}, material-bytes={}, allocated-ring-bytes={}", vertexBytes,
                     materialBytes, m_hitVertices.GetAllocatedBytes() + m_hitMaterials.GetAllocatedBytes());
            }
        }
        else
        {
            m_reason = "hit_shading_stream_uncommitted_or_allocation_or_budget";
            LOGE(
                "Ray hit shading stream rejected: uncommitted scene edits, invalid size, allocation failure or query budget exceeded");
        }
    }
    return ready;
}

bool SceneRayQuery::BuildRenderGraph(RenderScene& scene, uint64_t budgetBytes)
{
    if (m_scene != &scene)
    {
        Destroy();
        m_scene = &scene;
    }
    m_statistics = {};
    for (const MeshBuild& mesh : m_active.meshes)
    {
        for (const SharedPtr<SceneOpacityMicromap>& micromap : mesh.micromaps)
        {
            if (micromap)
            {
                micromap->PollCache();
            }
        }
    }
    for (size_t i = m_retired.size(); i > 0; --i)
    {
        if (m_device->IsResourceRetired(m_retired[i - 1].retirement))
        {
            m_retired.erase(m_retired.begin() + i - 1);
        }
    }
    bool ready = m_device->GetGPUInfo().rayQuery.IsUsable();
    m_reason   = ready ? "hardware_ready" : "ray_query_features_disabled_or_unavailable";
    ready      = ready && PrepareHitShading(scene, budgetBytes);
    if (ready && budgetBytes != 0 && GetMemoryBytes() > budgetBytes)
    {
        ReleaseGenerations();
        ready    = false;
        m_reason = "acceleration_structure_budget";
    }
    if (ready
        && (m_active.tlas == nullptr || m_active.geometryRevision != scene.GetGeometryRevision()
            || m_active.surfaceRevision != scene.GetSurfaceRevision()))
    {
        ready = Prepare(scene, budgetBytes);
        if (ready)
        {
            RecordBuilds(scene);
        }
        else
        {
            // A stale TLAS is never a fallback for the current raster generation.
            ReleaseGenerations();
            if (std::strcmp(m_reason, "hardware_ready") == 0)
            {
                m_reason = "scene_build_preparation_failed";
            }
        }
    }
    return ready && IsReady();
}

void BindSceneRayGeometry(RDGPassDescBase& pass, RenderDevice& device, RenderScene& scene, bool forwardMaterialBound)
{
    pass.BindStorageBuffer("VertexBuffer", scene.GetVertexBuffer());
    pass.BindStorageBuffer("IndexBuffer", scene.GetIndexBuffer());
    if (!forwardMaterialBound)
    {
        pass.BindStorageBuffer("NodeBuffer", scene.GetNodesDataSSBO());
        pass.BindStorageBuffer("MaterialBuffer", scene.GetMaterialsDataSSBO());
        pass.BindStorageBuffer("UVBuffer", scene.GetUVBuffer());
        const RHISamplerCreateInfo samplerInfo = RHISamplerCreateInfo::CreateLinearRepeat();
        BindSceneTextureArray(pass, device.CreateSampler(samplerInfo), scene.GetSceneTextureViews(), scene.GetSceneSamplers());
    }
}

void SceneRayQuery::BindInputs(RDGPassDescBase& pass, RenderScene& scene, bool forwardMaterialBound) const
{
    const Generation& generation = Current();
    pass.BindAccelerationStructure("sceneAccelerationStructure", generation.tlas);
    pass.BindStorageBuffer("RayGeometryMetadata", generation.geometryMetadata);
    pass.BindStorageBuffer("RayInstanceMetadata", generation.instanceMetadata);
    BindSceneRayGeometry(pass, *m_device, scene, forwardMaterialBound);
    pass.BindStorageBuffer("RayHitVertices", m_hitStreamReady ? m_hitVertices.GetBuffer() : scene.GetVertexBuffer());
    pass.BindStorageBuffer("RayHitMaterials", m_hitStreamReady ? m_hitMaterials.GetBuffer() : scene.GetMaterialsDataSSBO());
    struct QueryUniforms
    {
        Vec4       minimum;
        Vec4       maximum;
        glm::uvec4 generation;
    };
    const QueryUniforms uniforms{Vec4(scene.GetAABB().GetMin(), 0), Vec4(scene.GetAABB().GetMax(), 0),
                                 glm::uvec4(static_cast<uint32_t>(generation.generation),
                                            static_cast<uint32_t>(generation.generation >> 32), m_hitStreamReady ? 1u : 0u, 0)};
    pass.BindValue("uRayQueryData", uniforms);
}

void SceneRayQuery::OnRenderGraphExecuted(RenderFrameResult result)
{
    const bool succeeded = result == RenderFrameResult::eSubmitted;

    if (m_recorded)
    {
        for (const MeshBuild& mesh : m_pending.meshes)
        {
            for (const SharedPtr<SceneOpacityMicromap>& micromap : mesh.micromaps)
            {
                if (micromap)
                {
                    micromap->OnExecuted(result);
                }
            }
        }
        if (result != RenderFrameResult::eDeclined && m_pendingInstanceBytes != 0)
        {
            m_retired.push_back({m_pendingInstanceBytes, m_device->CaptureResourceRetirement()});
        }
        m_pendingInstanceBytes = 0;
        if (succeeded)
        {
            Cache(m_active);
            m_active  = std::move(m_pending);
            m_pending = Generation{};
        }
        else
        {
            if (result == RenderFrameResult::eDeclined)
            {
                Cache(m_pending);
            }
            else
            {
                ReleaseGenerations();

                m_reason = "failed_frame";
            }
        }
    }
    m_recorded = false;
}
} // namespace zen::rc
