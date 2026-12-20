#include "Graphics/RenderCore/WorldStreaming.h"
#include "AssetLib/SceneRuntimeBuilderInternal.h"
#include "ZenRender/Features/GI/VoxelResourcePlanning.h"
#include "ZenRender/Runtime/RenderDevice.h"
#include "Utils/Errors.h"
#include <algorithm>

namespace zen::rc
{
namespace
{
uint64_t ModelBytes(const GeometryAllocation& allocation, uint32_t stride)
{
    const GeometryCapacity capacity{allocation.vertexCount, allocation.indexCount, 0};
    return capacity.StreamBytes(stride);
}

bool PrepareStreams(asset::LoadedScene& source, uint32_t stride, uint32_t firstVertex, HeapVector<Vec2>& uv)
{
    const HeapVector<sg::VertexTextureCoordinates>& rows = source.scene->GetAssetData().vertexTexCoords;
    bool valid = stride >= 2 && source.vertices.size() <= UINT32_MAX / sizeof(Vec2) / stride;
    if (valid)
    {
        uv = HeapVector<Vec2>(source.vertices.size() * stride, Vec2(0));
        for (size_t i = 0; i < source.vertices.size(); ++i)
        {
            const size_t row = i * stride;
            uv[row]          = source.vertices[i].uv0;
            uv[row + 1]      = source.vertices[i].uv1;
            if (i < rows.size())
            {
                if (rows[i].size() > stride)
                {
                    valid = false;
                    break;
                }
                for (size_t set = 2; set < rows[i].size(); ++set)
                {
                    uv[row + set] = rows[i][set];
                }
            }
        }
        // The runtime builder has already validated local vertex indices.
        // Generate tangents before converting the local indices to pool offsets.
        for (uint32_t& index : source.indices)
        {
            index += firstVertex;
        }
    }
    return valid;
}

void RemapModelSamplers(sg::Scene& model, const HeapVector<uint32_t>& samplers)
{
    for (sg::Texture* texture : model.GetComponents<sg::Texture>())
    {
        if (texture->samplerIndex >= 0)
        {
            texture->samplerIndex = static_cast<int32_t>(samplers[texture->samplerIndex]);
        }
    }
    for (sg::Material* material : model.GetComponents<sg::Material>())
    {
        asset::ResolveMaterialSamplers(*material);
    }
}
} // namespace

bool WorldStreaming::Admit(RenderScene& scene, asset::WorldModelUpload& upload)
{
    const zenasset::WorldModel& entry         = m_stream->Directory()->models[upload.model];
    asset::LoadedScene&         source        = *upload.source;
    sg::Scene&                  model         = *source.scene;
    const uint32_t              stride        = scene.GetUVSetCount();
    const RHIGPUInfo&           gpu           = scene.m_pRenderDevice->GetGPUInfo();
    const size_t                materialCount = scene.m_materialsData.size() + model.GetComponents<sg::Material>().size();
    uint64_t                    materialBytes = 0;
    bool                        valid =
        model.GetAssetData().deformations.empty() && model.GetAssetData().animations.empty()
        && !model.GetRenderableNodes().empty() && source.vertices.size() <= UINT32_MAX && source.indices.size() <= UINT32_MAX
        && RenderScene::GetResourceError(gpu, model, source.vertices.size(), source.indices.size()).empty()
        && ValidateGIStorageBuffer(materialCount, sizeof(sg::MaterialData), gpu, materialBytes) == GIResourceStatus::eSuccess;
    GeometryLease lease;
    if (valid)
    {
        const GeometryPageKey key{entry.identity, entry.identity, {0, 1}, upload.model};
        lease =
            m_pool.Acquire(key, static_cast<uint32_t>(source.vertices.size()), static_cast<uint32_t>(source.indices.size()));
        valid = bool(lease);
    }
    if (valid)
    {
        RenderScene::GenerateMissingSmoothTangents(model, source.indices, source.vertices);
        HeapVector<Vec2> uv;
        valid =
            PrepareStreams(source, stride, lease->range.firstVertex, uv)
            && scene.StageGeometryRange(lease->range.firstVertex, lease->range.firstIndex, source.vertices, source.indices, uv);
    }

    // The device caches samplers. Keep the original scene's numbering and
    // reuse equivalent descriptors without changing any live binding.
    const size_t         initialSamplers = scene.m_sceneSamplers.size();
    HeapVector<uint32_t> samplers;
    if (valid)
    {
        const uint32_t limit = gpu.bindlessHeapCapacities.Get(RHIBindlessHeapType::eSampler);
        for (const sg::Sampler* sampler : model.GetComponents<sg::Sampler>())
        {
            RHISampler* handle = scene.SceneSampler(*sampler);
            const auto  found  = std::find(scene.m_sceneSamplers.begin(), scene.m_sceneSamplers.end(), handle);
            if (!handle || (found == scene.m_sceneSamplers.end() && scene.m_sceneSamplers.size() + 1 >= limit))
            {
                valid = false;
                break;
            }
            const uint32_t slot = static_cast<uint32_t>(found - scene.m_sceneSamplers.begin());
            if (found == scene.m_sceneSamplers.end())
            {
                scene.m_sceneSamplers.push_back(handle);
            }
            samplers.push_back(slot);
        }
    }
    if (valid && scene.AppendModelTextures(model))
    {
        RemapModelSamplers(model, samplers);
        for (sg::SubMesh* subMesh : model.GetComponents<sg::SubMesh>())
        {
            subMesh->SetFirstIndex(lease->range.firstIndex + subMesh->GetFirstIndex());
            subMesh->assetMesh      = UINT32_MAX;
            subMesh->assetPrimitive = UINT32_MAX;
        }
        scene.BuildMeshVertexIndices(model, lease->range.firstVertex);
        HeapVector<Part>& parts    = m_parts[entry.key];
        const uint64_t    revision = ++scene.m_pageGeneration;
        for (const sg::Node* node : model.GetRenderableNodes())
        {
            parts.push_back({node, UINT32_MAX, glm::dmat4(node->GetData().modelMatrix), revision});
        }
        lease->ready = true;
        ++m_stats.uploadedModels;
        m_stats.modelUsedBytes += ModelBytes(*lease, stride);
        m_models.push_back({upload.model, std::move(source.scene), std::move(lease)});
        UpdateMaterials(scene);
    }
    else
    {
        valid = false;
        scene.m_sceneSamplers.resize(initialSamplers);
        LOGW("Could not admit static world model {}", entry.key);
    }
    return valid;
}

void WorldStreaming::UpdateMaterials(RenderScene& scene)
{
    if (m_baseMaterials == UINT32_MAX)
    {
        m_baseMaterials = static_cast<uint32_t>(scene.m_materialsData.size());
    }
    scene.m_materialsData.resize(m_baseMaterials);
    scene.m_materialRevisions.resize(m_baseMaterials);
    scene.m_normalMapBindings.resize(m_baseMaterials);
    for (Model& model : m_models)
    {
        for (sg::Material* material : model.owner->GetComponents<sg::Material>())
        {
            material->index = static_cast<uint32_t>(scene.m_materialsData.size());
            material->SetData();
            scene.AppendMaterial(material->data);
            scene.m_materialRevisions.back() = scene.m_surfaceRevision + 1;
        }
        for (sg::SubMesh* primitive : model.owner->GetComponents<sg::SubMesh>())
        {
            primitive->SetMaterial(primitive->GetMaterial()->index, primitive->GetMaterial());
        }
    }
    const uint32_t count = static_cast<uint32_t>(scene.m_materialsData.size()) - m_baseMaterials;
    scene.m_materialBuffers.MarkDirty(m_baseMaterials * sizeof(sg::MaterialData), count * sizeof(sg::MaterialData));
    scene.m_materialsDirty        = true;
    scene.m_restingDecalsDirty    = true;
    scene.m_transparencyDirty     = true;
    scene.m_triangleRecordsDirty  = true;
    scene.m_dirtySurfaceClasses  |= GI_STATIC;
}

void WorldStreaming::ReleaseModels(RenderScene& scene)
{
    const asset::WorldSnapshot& active  = m_stream->Active();
    bool                        changed = false;
    for (auto it = m_models.begin(); it != m_models.end();)
    {
        const auto              resident = active.models.find(it->id);
        const std::string&      key      = m_stream->Directory()->models[it->id].key;
        const HeapVector<Part>& parts    = m_parts.find(key)->second;
        bool                    held     = resident != active.models.end() && resident->second.render;
        for (const Part& part : parts)
        {
            held |= part.uses != 0;
        }
        if (held)
        {
            ++it;
            continue;
        }
        for (const Part& part : parts)
        {
            for (uint32_t slot : part.free)
            {
                AddedNode& alias = m_added[slot - m_initialCount];
                alias.part       = nullptr;
                alias.node->AddComponent(&m_emptyMesh);
                scene.MarkVisibilityDirty(slot);
                m_emptySlots.push_back(slot);
            }
            const sg::Mesh* mesh = part.node->GetComponent<sg::Mesh>();
            scene.m_meshVertexIndices.erase(mesh);
            for (const sg::SubMesh* primitive : mesh->GetSubMeshes())
            {
                scene.m_subMeshBoundsChecks.erase(primitive);
            }
        }
        m_parts.erase(key);
        scene.RemoveModelTextures(*it->owner);
        m_stats.modelUsedBytes -= ModelBytes(*it->lease, scene.GetUVSetCount());
        ++m_stats.releasedModels;
        it      = m_models.erase(it);
        changed = true;
    }
    if (changed)
    {
        ++scene.m_pageGeneration;
        UpdateMaterials(scene);
    }
}
} // namespace zen::rc
