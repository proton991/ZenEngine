#include "GBufferFeature.h"
#include "GBufferDrawGroups.h"
#include "SceneCullingFeature.h"
#include "Graphics/RenderCore/V2/Renderer/DeferredLightingRenderer.h"
#include "Graphics/RenderCore/V2/ShaderProgram.h"
#include "SceneGraph/Camera.h"
#include <algorithm>

namespace zen::rc
{
namespace
{
void RecordGBufferDraws(RDGPassCmdEncoder& encoder, const HeapVector<GBufferDrawItem>& items)
{
    GBufferSP::PushConstantsData constants{};

    for (const GBufferDrawItem& item : items)
    {
        constants.nodeIndex     = item.draw.nodeIndex;
        constants.materialIndex = item.draw.materialIndex;
        encoder.SetPushConstants(constants);
        encoder.DrawIndexed(item.draw.indexCount, 1, item.draw.firstIndex, 0, 0);
    }
}

// Batches need each material's draws adjacent. Ordering materials by first use moves draws as
// little as possible from the direct path, whose order decides overdraw and coplanar winners.
void GroupDrawsByFirstMaterialUse(GBufferDrawGroup& group)
{
    HashMap<uint32_t, uint32_t> firstUse;
    for (uint32_t index = 0; index < group.items.size(); ++index)
    {
        firstUse.try_emplace(group.items[index].draw.materialIndex, index);
    }
    std::stable_sort(group.items.begin(), group.items.end(),
                     [&firstUse](const GBufferDrawItem& lhs, const GBufferDrawItem& rhs) {
                         return firstUse.at(lhs.draw.materialIndex) < firstUse.at(rhs.draw.materialIndex);
                     });
}

NameID GBufferShaderName(bool hybrid, bool masked, bool indirect, uint32_t uvSetCount)
{
    const char* const shaders[2][2][2] = {
        {{"GBufferSP", "GBufferIndirectSP"}, {"GBufferMaskedSP", "GBufferMaskedIndirectSP"}},
        {{"HybridReceiverSP", "HybridReceiverIndirectSP"}, {"HybridReceiverMaskedSP", "HybridReceiverMaskedIndirectSP"}}};
    return MaterialUVShaderName(shaders[hybrid][masked][indirect], uvSetCount);
}

void RecordHybridDraws(RDGPassCmdEncoder& encoder, const HeapVector<GBufferDrawItem>& items)
{
    for (const GBufferDrawItem& item : items)
    {
        encoder.SetPushConstants(item.receiver);
        encoder.DrawIndexed(item.draw.indexCount, 1, item.draw.firstIndex, 0, 0);
    }
}

void RecordGBufferGroups(RDGPassCmdEncoder& encoder, const GBufferDrawGroups& groups, bool hybrid)
{
    for (const GBufferDrawGroup& group : groups)
    {
        if (!group.items.empty())
        {
            encoder.SetPipelineVariant(group.pipelineVariant);
            if (hybrid)
            {
                RecordHybridDraws(encoder, group.items);
            }
            else
            {
                RecordGBufferDraws(encoder, group.items);
            }
        }
    }
}

uint32_t DeclareGBufferPipeline(RDGGraphicsPassDesc& desc, NameID shader, RHIPolygonCullMode cullMode)
{
    uint32_t pipelineVariant = 0;
    if (shader != desc.shaderProgramName || cullMode != desc.pipelineStates.rasterizationState.cullMode)
    {
        // Ordered captures may revisit a group; reuse its declared pipeline.
        for (uint32_t index = 0; index < desc.pipelineVariants.size(); ++index)
        {
            const RDGGraphicsPipelineVariant& variant = desc.pipelineVariants[index];
            if (variant.shaderProgramName == shader && variant.cullMode == cullMode)
            {
                pipelineVariant = index + 1;
                break;
            }
        }
        if (pipelineVariant == 0)
        {
            pipelineVariant = desc.AddPipelineVariant(shader, cullMode);
        }
    }
    return pipelineVariant;
}

void DeclareGBufferPipelines(RDGGraphicsPassDesc& desc, GBufferDrawGroups& groups)
{
    for (GBufferDrawGroup& group : groups)
    {
        if (!group.items.empty())
        {
            group.pipelineVariant = DeclareGBufferPipeline(desc, group.shader, group.cullMode);
        }
    }
}

struct GBufferIndirectBatch
{
    uint32_t pipelineVariant;
    uint32_t materialIndex;
    uint32_t firstDraw;
    uint32_t drawCount;
};

void RecordCulledGBufferDraws(RDGPassCmdEncoder&                      encoder,
                              const HeapVector<GBufferIndirectBatch>& batches,
                              RDGBuffer                               arguments,
                              uint32_t                                maxDrawCount)
{
    for (const GBufferIndirectBatch& batch : batches)
    {
        encoder.SetPipelineVariant(batch.pipelineVariant);
        // A push constant keeps material reads and branches uniform across the batch.
        encoder.SetPushConstants(batch.materialIndex);
        uint32_t first     = batch.firstDraw;
        uint32_t remaining = batch.drawCount;
        while (remaining != 0)
        {
            const uint32_t count = std::min(remaining, maxDrawCount);
            encoder.DrawIndexedIndirect(arguments, first * sizeof(DrawIndexedIndirectCommand), count,
                                        sizeof(DrawIndexedIndirectCommand));
            first     += count;
            remaining -= count;
        }
    }
}

HeapVector<GBufferIndirectBatch> DeclareIndirectBatches(RDGGraphicsPassDesc& desc, const HeapVector<SceneCullingBatch>& batches)
{
    HeapVector<GBufferIndirectBatch> declared;
    declared.reserve(batches.size());
    for (const SceneCullingBatch& batch : batches)
    {
        declared.push_back({DeclareGBufferPipeline(desc, batch.shader, batch.cullMode), batch.materialIndex, batch.firstDraw,
                            batch.drawCount});
    }
    return declared;
}

void DrawCulledGBuffer(RenderGraph&                 graph,
                       RDGGraphicsPassDesc          desc,
                       const RenderScene&           scene,
                       const HybridGIRenderer*      hybrid,
                       const SceneCullingDrawCache& cache,
                       RDGBuffer                    arguments,
                       const RHIGPUInfo&            gpu)
{
    desc.SetShaderProgramName(GBufferShaderName(hybrid != nullptr, false, true, scene.GetUVSetCount()));
    desc.BindStorageBuffer("GBufferDrawBuffer", cache.draws.GetBuffer());
    if (hybrid != nullptr)
    {
        desc.BindStorageBuffer("GBufferPreviousModels", cache.previousModels.GetBuffer());
    }
    desc.UseIndirectBuffer(arguments);
    HeapVector<GBufferIndirectBatch> batches      = DeclareIndirectBatches(desc, cache.batches);
    const uint32_t                   maxDrawCount = gpu.supportMultiDrawIndirect ? gpu.maxDrawIndirectCount : 1;
    graph.AddGraphicsPass(std::move(desc))
        .RecordPassCommands([batches = std::move(batches), arguments, maxDrawCount](RDGPassCmdEncoder& encoder) {
            RecordCulledGBufferDraws(encoder, batches, arguments, maxDrawCount);
        });
}


RDGTexture AddSurface(RDGResourceManager&  resources,
                      RDGGraphicsPassDesc& pass,
                      const RenderView&    view,
                      NameID               name,
                      DataFormat           format)
{
    RDGTextureDesc desc;
    desc.name             = name;
    desc.texFormat.format = format;
    desc.texFormat.width  = view.width;
    desc.texFormat.height = view.height;
    desc.texFormat.depth  = 1;
    desc.usageFlags.SetFlags(RHITextureUsageFlagBits::eColorAttachment, RHITextureUsageFlagBits::eSampled,
                             RHITextureUsageFlagBits::eTransferSrc, RHITextureUsageFlagBits::eTransferDst);
    const RDGTexture texture = resources.CreateTexture(desc);
    pass.AddColorOutput(texture);
    return texture;
}
} // namespace

// Opaque before masked, with separate two-sided, mirrored and ordinary pipelines.
GBufferDrawGroups GroupGBufferDraws(const RenderScene&      scene,
                                    const HybridGIRenderer* hybrid,
                                    bool                    preserveDrawOrder,
                                    bool                    indirect)
{
    GBufferDrawGroups groups(preserveDrawOrder ? 0 : 6);
    for (const sg::Node* node : scene.GetRenderableNodes())
    {
        const uint32_t instance = node->GetRenderableIndex();
        if (scene.GetInstanceMask(instance) != 0)
        {
            const bool                      mirrored = scene.GetInstanceOrientation(instance) < 0.0f;
            const HeapVector<sg::SubMesh*>& meshes   = node->GetComponent<sg::Mesh>()->GetSubMeshes();
            for (uint32_t subMeshIndex = 0; subMeshIndex < meshes.size(); ++subMeshIndex)
            {
                const sg::SubMesh*      mesh  = meshes[subMeshIndex];
                const uint32_t          index = mesh->GetMaterial()->index;
                const sg::MaterialData& material =
                    index < scene.GetMaterialsData().size() ? scene.GetMaterialsData()[index] : mesh->GetMaterial()->data;
                const bool core        = material.textureSampling.z > 0.0f;
                const bool forwardOnly = (material.surfaceProperties.y == static_cast<float>(sg::AlphaMode::Blend) && !core)
                                      || material.sheenColorTransmission.w > 0.0f
                                      || (hybrid != nullptr && material.diffuseTransmissionColorFactor.w > 0.0f);
                if (mesh->topology == sg::MeshTopology::Triangles && !forwardOnly)
                {
                    const bool masked       = core || material.surfaceProperties.y == static_cast<float>(sg::AlphaMode::Mask);
                    const bool cullBackface = material.materialProperties.z < 0.5f || material.volumeIridescence.x > 0.0f;
                    const RHIPolygonCullMode cullMode = !cullBackface ? RHIPolygonCullMode::eDisabled
                                                      : mirrored      ? RHIPolygonCullMode::eFront
                                                                      : RHIPolygonCullMode::eBack;
                    const NameID shader     = GBufferShaderName(hybrid != nullptr, masked, indirect, scene.GetUVSetCount());
                    uint32_t     groupIndex = (masked ? 3u : 0u) + static_cast<uint32_t>(cullMode);
                    if (preserveDrawOrder)
                    {
                        if (groups.empty() || groups.back().shader != shader || groups.back().cullMode != cullMode)
                        {
                            groups.emplace_back();
                        }
                        groupIndex = static_cast<uint32_t>(groups.size() - 1);
                    }
                    GBufferDrawGroup& group = groups[groupIndex];
                    group.shader            = shader;
                    group.cullMode          = cullMode;
                    GBufferDrawItem item{{instance, index, mesh->GetIndexCount(), mesh->GetFirstIndex()}};
                    if (indirect)
                    {
                        item.bounds = scene.GetSubMeshWorldBounds(instance, subMeshIndex);
                    }
                    else if (hybrid != nullptr)
                    {
                        item.receiver = hybrid->ReceiverDraw(instance, index);
                    }
                    group.items.push_back(item);
                }
            }
        }
    }
    if (indirect && !preserveDrawOrder)
    {
        for (GBufferDrawGroup& group : groups)
        {
            GroupDrawsByFirstMaterialUse(group);
        }
    }
    return groups;
}

void AddGBufferPass(RenderGraph&            graph,
                    RDGGraphicsPassDesc     desc,
                    const RenderScene&      scene,
                    const HybridGIRenderer* hybrid,
                    bool                    preserveDrawOrder)
{
    desc.SetShaderProgramName(GBufferShaderName(hybrid != nullptr, false, false, scene.GetUVSetCount()));
    GBufferDrawGroups groups = GroupGBufferDraws(scene, hybrid, preserveDrawOrder);
    DeclareGBufferPipelines(desc, groups);
    graph.AddGraphicsPass(std::move(desc))
        .RecordPassCommands([groups = std::move(groups), isHybrid = hybrid != nullptr](RDGPassCmdEncoder& encoder) {
            RecordGBufferGroups(encoder, groups, isHybrid);
        });
}

SceneCullingResult AddCulledGBufferPass(RenderDevice&           device,
                                        SceneCullingDrawCache&  cache,
                                        RenderGraph&            graph,
                                        RDGGraphicsPassDesc&    desc,
                                        const RenderScene&      scene,
                                        const HybridGIRenderer* hybrid,
                                        bool                    preserveDrawOrder,
                                        RDGBuffer*              pArguments)
{
    RDGBuffer                arguments;
    const SceneCullingResult result = CullGBufferDraws(device, cache, graph, scene, hybrid, preserveDrawOrder, arguments);
    if (result.status == SceneCullingStatus::eCulled)
    {
        if (pArguments != nullptr)
        {
            *pArguments = arguments;
        }
        DrawCulledGBuffer(graph, std::move(desc), scene, hybrid, cache, arguments, device.GetGPUInfo());
    }
    return result;
}


RenderFeatureType GBufferFeature::Type()
{
    return MakeSceneFeature<GBufferFeature>("GBuffer",
                                            {RenderPort::Host<SceneSelection>("selection"),
                                             RenderPort::Host<LightingResources>("lighting"),
                                             RenderPort::Host<RenderView>("view"), RenderPort::Host<GBufferDraws>("draws")},
                                            {RenderPort::Host<GBufferTextures>("surfaces")});
}

bool GBufferFeature::Build(RenderBuild& build)
{
    const SceneSelection*    selection = build.Input<SceneSelection>("selection");
    const LightingResources* resources = build.Input<LightingResources>("lighting");
    const RenderView*        view      = build.Input<RenderView>("view");
    const GBufferDraws*      draws     = build.Input<GBufferDraws>("draws");
    const bool               valid     = selection && resources && view && draws && (!draws->enabled || selection->scene);
    m_surfaces                         = {};
    if (valid && draws->enabled)
    {
        m_surfaces = Draw(build.Graph(), resources->renderer, *selection->scene, *view, *draws);
    }
    return valid && build.Output("surfaces", m_surfaces);
}

GBufferTextures GBufferFeature::Draw(RenderGraph&              graph,
                                     DeferredLightingRenderer& state,
                                     const RenderScene&        scene,
                                     const RenderView&         view,
                                     const GBufferDraws&       draws)
{
    GBufferTextures surfaces;
    if (draws.enabled)
    {

        const bool           hybrid = draws.hybrid != nullptr;
        const uint32_t       width  = view.GetWidth();
        const uint32_t       height = view.GetHeight();
        RHIGfxPipelineStates pso{};
        pso.rasterizationState          = {};
        pso.rasterizationState.cullMode = RHIPolygonCullMode::eDisabled;
        pso.depthStencilState           = RHIGfxPipelineDepthStencilState::Create(true, true, RHIDepthCompareOperator::eLess);
        pso.multiSampleState            = {};
        pso.colorBlendState.AddAttachments(hybrid ? 7 : 4);
        pso.dynamicStates.Enable(RHIDynamicState::eScissor, RHIDynamicState::eViewport);
        RDGGraphicsPassDesc offscreen{};

        RDGResourceManager& resources = *graph.GetResourceManager();
        surfaces.normal               = AddSurface(resources, offscreen, view, "offscreen_normal", DataFormat::eR16G16UNORM);
        surfaces.albedo               = AddSurface(resources, offscreen, view, "offscreen_albedo", DataFormat::eR8G8B8A8UNORM);
        surfaces.roughness = AddSurface(resources, offscreen, view, "offscreen_roughness", DataFormat::eR8G8B8A8UNORM);
        surfaces.emissiveOcclusion =
            AddSurface(resources, offscreen, view, "offscreen_emissive_occlusion", DataFormat::eR16G16B16A16SFloat);
        if (hybrid)
        {
            surfaces.receiver = AddSurface(resources, offscreen, view, "offscreen_receiver", DataFormat::eR32G32UInt);
            surfaces.motion   = AddSurface(resources, offscreen, view, "offscreen_motion", DataFormat::eR32G32SFloat);
            surfaces.position = AddSurface(resources, offscreen, view, "offscreen_position", DataFormat::eR32G32B32A32SFloat);
            draws.hybrid->BindReceiverInputs(offscreen);
        }

        RDGTextureDesc depth;
        depth.name             = "offscreen_depth";
        depth.texFormat.format = view.GetDepthStencilFormat();
        depth.texFormat.width  = width;
        depth.texFormat.height = height;
        depth.texFormat.depth  = 1;
        depth.usageFlags.SetFlags(RHITextureUsageFlagBits::eDepthStencilAttachment, RHITextureUsageFlagBits::eSampled);
        surfaces.depth = resources.CreateTexture(depth);
        offscreen.AddDepthStencilOutput(surfaces.depth);
        offscreen.SetPipelineStates(pso);
        offscreen.SetRenderArea(0, 0, width, height);
        offscreen.SetPassTag("OffScreen");
        offscreen.BindStorageBuffer("NodeBuffer", scene.GetNodesDataSSBO());
        offscreen.BindStorageBuffer("MaterialBuffer", scene.GetMaterialsDataSSBO());
        offscreen.BindStorageBuffer("UVBuffer", scene.GetUVBuffer());
        BindSceneTextureArray(offscreen, state.m_pColorSampler, scene.GetSceneTextureViews(), scene.GetSceneSamplers());
        offscreen.BindValue("uCameraData", scene.GetCameraUniformData(), sizeof(sg::CameraUniformData));
        offscreen.BindVertexBuffer(scene.GetVertexBuffer());
        offscreen.BindIndexBuffer(scene.GetIndexBuffer());
        if (draws.arguments)
        {
            DrawCulledGBuffer(graph, std::move(offscreen), scene, draws.hybrid, state.m_gbufferDrawData, draws.arguments,
                              state.m_pRenderDevice->GetGPUInfo());
        }
        else
        {
            AddGBufferPass(graph, std::move(offscreen), scene, draws.hybrid);
        }
    }
    return surfaces;
}


DebugOutputDescription GBufferFeature::BuildDebugView(RenderGraph&                    graph,
                                                      RDGTexture                      color,
                                                      const DeferredLightingRenderer& state,
                                                      const RenderScene&              scene,
                                                      const RenderView&               view,
                                                      const DebugSelection&           selection,
                                                      const GBufferTextures&          surfaces)
{
    DebugOutputDescription description;
    description.output    = selection.output;
    description.width     = view.width;
    description.height    = view.height;
    const bool depth      = selection.output == DebugOutput::eDepth;
    description.available = view.width > 0 && view.height > 0
                         && (depth || (surfaces.depth && state.m_gbufferExtent == glm::uvec2(view.width, view.height)));
    description.reason = description.available
                           ? ""
                           : "Opaque materials of this scene need forward shading (material extensions); it has no G-buffer.";
    description.format = depth                                    ? view.GetDepthStencilFormat()
                       : selection.output == DebugOutput::eNormal ? DataFormat::eR16G16UNORM
                                                                  : DataFormat::eR8G8B8A8UNORM;
    description.interpretation = depth ? "Depth of opaque/masked surfaces: raw device Z or linear view distance."
                               : selection.output == DebugOutput::eNormal ? "World-space normal mapped from [-1,1] to RGB."
                                                                          : "Linear base color encoded as sRGB; no lighting.";
    if (description.available)
    {
        const sg::CameraUniformData& camera = *reinterpret_cast<const sg::CameraUniformData*>(scene.GetCameraUniformData());
        DebugVisualizationData       data;
        data.inverseProjection     = glm::inverse(camera.proj);
        data.range                 = Vec4(selection.minimum, selection.maximum, selection.linearDepth ? 1.0f : 0.0f, 0);
        data.selection.x           = depth ? 1 : selection.output == DebugOutput::eNormal ? 3 : 2;
        const bool          normal = selection.output == DebugOutput::eNormal;
        RDGGraphicsPassDesc pass =
            MakeDebugVisualizationPass(view, color, normal ? "RenderDebugNormalSP" : "RenderDebug2DSP", data);
        if (depth)
        {
            pass.BindSampledTexture("sourceImage", state.m_pDepthSampler, view.depth->GetDefaultView());
        }
        else
        {
            pass.BindSampledTexture("sourceImage", state.m_pDepthSampler, normal ? surfaces.normal : surfaces.albedo);
        }
        if (normal)
        {
            pass.BindSampledTexture("depthMap", state.m_pDepthSampler, surfaces.depth);
        }
        AddDebugVisualizationPass(graph, std::move(pass));
    }
    return description;
}

} // namespace zen::rc
