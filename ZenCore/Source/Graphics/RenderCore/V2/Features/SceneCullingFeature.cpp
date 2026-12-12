#include "SceneCullingFeature.h"
#include "GBufferDrawGroups.h"
#include "Graphics/RenderCore/V2/Renderer/DeferredLightingRenderer.h"
#include "Graphics/RenderCore/V2/ComputeDispatch.h"
#include "Graphics/RenderCore/V2/VoxelResourcePlanning.h"
#include "SceneGraph/Camera.h"
#include <algorithm>
#include <cstring>

namespace zen::rc
{
namespace
{
HeapVector<SceneCullingBatch> BuildIndirectBatches(const GBufferDrawGroups& groups)
{
    HeapVector<SceneCullingBatch> batches;
    uint32_t                      first = 0;
    for (const GBufferDrawGroup& group : groups)
    {
        for (const GBufferDrawItem& item : group.items)
        {
            const uint32_t materialIndex = item.draw.materialIndex;
            if (batches.empty() || batches.back().shader != group.shader || batches.back().cullMode != group.cullMode
                || batches.back().materialIndex != materialIndex)
            {
                batches.push_back({group.shader, group.cullMode, materialIndex, first, 1});
            }
            else
            {
                ++batches.back().drawCount;
            }
            ++first;
        }
    }
    return batches;
}

SceneCullingStatus ValidateCullingDevice(const RHIGPUInfo& gpu, bool hybrid)
{
    SceneCullingStatus status = SceneCullingStatus::eCulled;
    if (!SupportsGBufferCulling(gpu))
    {
        status = SceneCullingStatus::eUnsupportedFirstInstance;
    }
    else if (hybrid && !SupportsHybridGBufferCulling(gpu))
    {
        status = SceneCullingStatus::eVaryingLimit;
    }
    return status;
}

SceneCullingStatus ValidateCullingResources(uint64_t candidateCount, const RHIGPUInfo& gpu, uint64_t& bytes)
{
    SceneCullingStatus status = SceneCullingStatus::eCulled;
    if (candidateCount == 0)
    {
        status = SceneCullingStatus::eEmpty;
    }
    else if (ValidateGIStorageBuffer(candidateCount, sizeof(GBufferDrawData), gpu, bytes) != GIResourceStatus::eSuccess)
    {
        status = SceneCullingStatus::eBufferLimit;
    }
    // Draw records and previous matrices are both 64 bytes. Indirect arguments
    // are smaller (20 bytes), so the same validation covers all three buffers.
    static_assert(sizeof(GBufferDrawData) == sizeof(Mat4));
    static_assert(sizeof(DrawIndexedIndirectCommand) < sizeof(GBufferDrawData));
    return status;
}

bool BuildCullingDispatches(uint32_t count, const RHIGPUInfo& gpu, HeapVector<ComputeDispatchChunk>& chunks)
{
    bool     valid = true;
    uint32_t first = 0;
    while (valid && first < count)
    {
        ComputeDispatchChunk chunk;
        valid = BuildComputeDispatchChunk(first, count - first, ZEN_SCENE_CULL_GROUP_SIZE, gpu, chunk);
        if (valid)
        {
            chunks.push_back(chunk);
            first += chunk.itemCount;
        }
    }
    return valid;
}

HeapVector<GBufferDrawData> BuildGBufferDrawRecords(const GBufferDrawGroups& groups, uint32_t count)
{
    HeapVector<GBufferDrawData> data;
    data.reserve(count);
    for (const GBufferDrawGroup& group : groups)
    {
        for (const GBufferDrawItem& item : group.items)
        {
            data.push_back({Vec4(item.bounds.GetMin(), 0.0f), Vec4(item.bounds.GetMax(), 0.0f),
                            glm::uvec4(item.draw.indexCount, item.draw.firstIndex, 0, 0),
                            glm::uvec4(item.draw.nodeIndex, 0, 0, 0)});
        }
    }
    return data;
}

// Previous transforms change without a committed revision, so they are rebuilt every frame.
HeapVector<Mat4> BuildPreviousModels(const HeapVector<GBufferDrawData>& records, const HybridGIRenderer& hybrid)
{
    HeapVector<Mat4> models;
    models.reserve(records.size());
    for (const GBufferDrawData& record : records)
    {
        models.push_back(hybrid.PreviousModel(record.indices.x));
    }
    return models;
}

template <typename T> bool UploadCullingData(RenderDevice&    device,
                                             FrameBufferRing& buffer,
                                             HeapVector<T>&   contents,
                                             HeapVector<T>&   data,
                                             uint32_t         bytes,
                                             NameID           name,
                                             uint64_t&        uploadedBytes)
{
    const bool changed = contents.size() != data.size() || std::memcmp(contents.data(), data.data(), bytes) != 0;
    if (changed)
    {
        buffer.MarkDirty(0, bytes);
    }
    const uint64_t previousGeneration = buffer.GetGeneration();
    const bool     valid              = buffer.Update(device, data.data(), bytes, name);
    if (valid)
    {
        if (changed)
        {
            contents = std::move(data);
        }
        if (buffer.GetGeneration() != previousGeneration)
        {
            uploadedBytes += bytes;
        }
    }
    return valid;
}

void RecordCullingDispatches(RDGPassCmdEncoder& encoder, const HeapVector<ComputeDispatchChunk>& chunks)
{
    for (const ComputeDispatchChunk& chunk : chunks)
    {
        const glm::uvec4 range(chunk.firstItem, chunk.itemCount, 0, 0);
        encoder.SetPushConstants(range);
        encoder.Dispatch(chunk.groups.x, chunk.groups.y, chunk.groups.z);
    }
}

void AddGBufferCullPass(RenderGraph&                     graph,
                        const RenderScene&               scene,
                        RHIBuffer*                       drawData,
                        RDGBuffer                        arguments,
                        HeapVector<ComputeDispatchChunk> chunks)
{
    const sg::CameraUniformData& camera = *reinterpret_cast<const sg::CameraUniformData*>(scene.GetCameraUniformData());
    const FrustumCullUniformData uniforms{camera.projViewMatrix};
    RDGComputePassDesc           cull;
    cull.SetShaderProgramName("SceneFrustumCullSP");
    cull.SetPassTag("GBufferFrustumCull");
    // Each chunk writes a disjoint command range and only reads scene metadata.
    cull.independentDispatches = true;
    // Do not request async compute: graphics immediately consumes the arguments.
    cull.BindValue("uFrustumCull", uniforms);
    cull.BindStorageBuffer("GBufferDrawBuffer", drawData);
    // All chunks belong to one pass and collectively write every command slot.
    cull.BindStorageBuffer("IndirectBuffer", arguments, RDGContentGuarantee::eFullWrite);
    graph.AddComputePass(std::move(cull)).RecordPassCommands([chunks = std::move(chunks)](RDGPassCmdEncoder& encoder) {
        RecordCullingDispatches(encoder, chunks);
    });
}
} // namespace

SceneCullingResult CullGBufferDraws(RenderDevice&           device,
                                    SceneCullingDrawCache&  cache,
                                    RenderGraph&            graph,
                                    const RenderScene&      scene,
                                    const HybridGIRenderer* hybrid,
                                    bool                    preserveDrawOrder,
                                    RDGBuffer&              arguments)
{
    const RHIGPUInfo&  gpu = device.GetGPUInfo();
    SceneCullingResult result;
    result.status = ValidateCullingDevice(gpu, hybrid != nullptr);
    const SceneCullingDrawKey key{scene.GetIdentity(),        scene.GetGeometryRevision(),
                                  scene.GetSurfaceRevision(), scene.GetRenderableNodes().size(),
                                  hybrid != nullptr,          preserveDrawOrder};
    const bool                reuseDraws = cache.key == key;
    // Check the device first: the direct path groups draws again for itself.
    GBufferDrawGroups                groups;
    uint64_t                         bytes = 0;
    HeapVector<ComputeDispatchChunk> chunks;
    if (result.status == SceneCullingStatus::eCulled)
    {
        uint64_t candidateCount = cache.contents.size();
        if (!reuseDraws)
        {
            groups         = GroupGBufferDraws(scene, hybrid, preserveDrawOrder, true);
            candidateCount = 0;
            for (const GBufferDrawGroup& group : groups)
            {
                candidateCount += group.items.size();
            }
        }
        result.status         = ValidateCullingResources(candidateCount, gpu, bytes);
        result.candidateCount = static_cast<uint32_t>(std::min(candidateCount, uint64_t(UINT32_MAX)));
    }
    if (result.status == SceneCullingStatus::eCulled && !BuildCullingDispatches(result.candidateCount, gpu, chunks))
    {
        result.status = SceneCullingStatus::eDispatchLimit;
    }
    if (result.status == SceneCullingStatus::eCulled)
    {
        bool uploaded = true;
        if (!reuseDraws)
        {
            HeapVector<GBufferDrawData> data = BuildGBufferDrawRecords(groups, result.candidateCount);
            uploaded = UploadCullingData(device, cache.draws, cache.contents, data, static_cast<uint32_t>(bytes),
                                         "gbuffer_draw_data", result.uploadedBytes);
            if (uploaded)
            {
                cache.batches = BuildIndirectBatches(groups);
                cache.key     = key;
            }
        }
        if (uploaded && hybrid != nullptr)
        {
            HeapVector<Mat4> previousModels = BuildPreviousModels(cache.contents, *hybrid);
            uploaded = UploadCullingData(device, cache.previousModels, cache.previousModelContents, previousModels,
                                         static_cast<uint32_t>(bytes), "gbuffer_previous_models", result.uploadedBytes);
        }
        if (!uploaded)
        {
            result.status = SceneCullingStatus::eUploadFailed;
        }
    }
    if (result.status == SceneCullingStatus::eCulled)
    {
        RDGBufferDesc bufferDesc;
        bufferDesc.name = "gbuffer_indirect_arguments";
        bufferDesc.size = uint64_t(result.candidateCount) * sizeof(DrawIndexedIndirectCommand);
        bufferDesc.usageFlags.SetFlags(RHIBufferUsageFlagBits::eStorageBuffer, RHIBufferUsageFlagBits::eIndirectBuffer);
        arguments = graph.GetResourceManager()->CreateBuffer(bufferDesc);
        if (!arguments)
        {
            result.status = SceneCullingStatus::eAllocationFailed;
        }
    }
    if (result.status == SceneCullingStatus::eCulled)
    {
        AddGBufferCullPass(graph, scene, cache.draws.GetBuffer(), arguments, std::move(chunks));
    }
    return result;
}

void SceneCullingDrawCache::Destroy(RenderDevice& device)
{
    draws.Destroy(device);
    previousModels.Destroy(device);
    contents.clear();
    previousModelContents.clear();
    batches.clear();
    key = {};
}

const char* SceneCullingStatusName(SceneCullingStatus status)
{
    const char* name = "not_used";
    switch (status)
    {
        case SceneCullingStatus::eNotUsed: break;
        case SceneCullingStatus::eDisabled: name = "direct_disabled"; break;
        case SceneCullingStatus::eEmpty: name = "empty"; break;
        case SceneCullingStatus::eCulled: name = "gpu_indirect"; break;
        case SceneCullingStatus::eUnsupportedFirstInstance: name = "direct_unsupported_first_instance"; break;
        case SceneCullingStatus::eVaryingLimit: name = "direct_varying_limit"; break;
        case SceneCullingStatus::eBufferLimit: name = "direct_buffer_limit"; break;
        case SceneCullingStatus::eDispatchLimit: name = "direct_dispatch_limit"; break;
        case SceneCullingStatus::eUploadFailed: name = "direct_upload_failed"; break;
        case SceneCullingStatus::eAllocationFailed: name = "direct_allocation_failed"; break;
    }
    return name;
}

const char* SceneCullingFallbackReason(SceneCullingStatus status)
{
    const char* reason = "";
    switch (status)
    {
        case SceneCullingStatus::eNotUsed:
        case SceneCullingStatus::eDisabled:
        case SceneCullingStatus::eEmpty:
        case SceneCullingStatus::eCulled: break;
        case SceneCullingStatus::eUnsupportedFirstInstance:
            reason = "Indexed indirect first-instance drawing is unavailable.";
            break;
        case SceneCullingStatus::eVaryingLimit:
            reason = "Indirect hybrid GBuffer shader interfaces exceed device component limits.";
            break;
        case SceneCullingStatus::eBufferLimit: reason = "Culling data exceeds storage-buffer size or alignment limits."; break;
        case SceneCullingStatus::eDispatchLimit: reason = "Culling workgroups exceed device compute limits."; break;
        case SceneCullingStatus::eUploadFailed: reason = "Culling metadata allocation or upload failed."; break;
        case SceneCullingStatus::eAllocationFailed: reason = "Culling argument-buffer declaration failed."; break;
    }
    return reason;
}


RenderFeatureType SceneCullingFeature::Type()
{
    return MakeSceneFeature<SceneCullingFeature>(
        "SceneCulling",
        {RenderPort::Host<SceneSelection>("selection"), RenderPort::Host<LightingResources>("lighting"),
         RenderPort::Host<RenderView>("view"), RenderPort::Host<SceneVisibility>("visibility")},
        {RenderPort::Host<GBufferDraws>("draws")});
}

bool SceneCullingFeature::Build(RenderBuild& build)
{
    const SceneSelection*    selection  = build.Input<SceneSelection>("selection");
    const LightingResources* resources  = build.Input<LightingResources>("lighting");
    const RenderView*        view       = build.Input<RenderView>("view");
    const SceneVisibility*   visibility = build.Input<SceneVisibility>("visibility");
    const bool               valid      = selection && resources && view && visibility;
    m_draws                             = {};
    if (valid && (selection->UsesLighting() || selection->UsesGBufferDebug()))
    {
        resources->recorded   = true;
        m_draws               = Cull(build.Graph(), resources->renderer, *selection->scene, *view, visibility->gi != nullptr);
        resources->gpuCulling = resources->renderer.GetGPUCullingStatus();
    }
    return valid && build.Output("draws", m_draws);
}

GBufferDraws SceneCullingFeature::Cull(RenderGraph&              graph,
                                       DeferredLightingRenderer& state,
                                       RenderScene&              scene,
                                       const RenderView&         view,
                                       bool                      hybrid)
{
    const SceneCullingStatus previousCullingStatus = state.m_gpuCullingStatus.status;
    state.m_gpuCullingStatus                       = {};
    state.PrepareHybrid(scene, view, hybrid);

    // Lighting fetches one G-buffer texel per pixel. Translucent layers alone
    // need forward shading even when deferred covers every opaque material.
    const bool declared   = view.width && view.height && (hybrid || SupportsDeferredOpaque(scene.GetMaterialsData()));
    state.m_gbufferExtent = declared ? glm::uvec2(view.width, view.height) : glm::uvec2(0);
    GBufferDraws draws{declared, state.GetHybridGI()};
    if (declared)
    {
        state.m_gpuCullingStatus   = state.m_gpuCullingEnabled
                                       ? CullGBufferDraws(*state.m_pRenderDevice, state.m_gbufferDrawData, graph, scene,
                                                          draws.hybrid, false, draws.arguments)
                                       : SceneCullingResult{SceneCullingStatus::eDisabled};
        const char* fallbackReason = SceneCullingFallbackReason(state.m_gpuCullingStatus.status);
        if (state.m_gpuCullingStatus.status != previousCullingStatus && fallbackReason[0] != '\0')
        {
            LOGW("GPU culling fell back to direct drawing: {}", fallbackReason);
        }
    }
    return draws;
}

} // namespace zen::rc
