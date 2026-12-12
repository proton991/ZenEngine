#include "LightingFeature.h"
#include "Graphics/RenderCore/V2/Renderer/DeferredLightingRenderer.h"
#include "Graphics/RenderCore/V2/Renderer/VoxelGIRenderer.h"
#include "Graphics/RenderCore/V2/Renderer/SceneShadowRenderer.h"
#include "Graphics/RenderCore/V2/Renderer/HybridGIRenderer.h"
#include "Graphics/RenderCore/V2/Renderer/RendererUtils.h"
#include "Graphics/RenderCore/V2/RenderScene.h"
#include "Graphics/RenderCore/V2/ComputeDispatch.h"
#include "Graphics/RenderCore/V2/VoxelResourcePlanning.h"
#include "Graphics/Shared/LightingCapture.h"
#include "Graphics/Shared/ReceiverVisibility.h"
#include "SceneGraph/Camera.h"

namespace zen::rc
{
namespace
{
void RecordLightingCaptureClear(RDGPassCmdEncoder& encoder, const HeapVector<ComputeDispatchChunk>& chunks)
{
    for (const ComputeDispatchChunk& chunk : chunks)
    {
        encoder.SetPushConstants(glm::uvec2(chunk.firstItem, chunk.itemCount));
        encoder.Dispatch(chunk.groups.x, chunk.groups.y, chunk.groups.z);
    }
}

bool ClearLightingCapture(RenderGraph&      graph,
                          const RenderView& view,
                          const RHIGPUInfo& gpu,
                          RHIBuffer*        output,
                          RHIBuffer*        readback)
{
    const uint64_t pixels = uint64_t(view.GetWidth()) * view.GetHeight();
    uint64_t       bytes  = 0;
    bool valid            = pixels != 0 && gpu.supportFragmentStoresAndAtomics
                         && ValidateGIStorageBuffer(pixels, ZEN_LIGHTING_CAPTURE_BYTES_PER_PIXEL, gpu, bytes) == GIResourceStatus::eSuccess
                         && output != nullptr && readback != nullptr && output->GetRequiredSize() == bytes
                         && readback->GetRequiredSize() == bytes;
    HeapVector<ComputeDispatchChunk> chunks;
    uint32_t                         first = 0;
    while (valid && first < pixels)
    {
        ComputeDispatchChunk chunk;
        valid = BuildComputeDispatchChunk(first, static_cast<uint32_t>(pixels) - first, ZEN_LIGHTING_CAPTURE_GROUP_SIZE, gpu,
                                          chunk);
        if (valid)
        {
            chunks.push_back(chunk);
            first += chunk.itemCount;
        }
    }
    if (valid)
    {
        RDGComputePassDesc clear;
        clear.SetShaderProgramName("ClearLightingCaptureSP");
        clear.SetPassTag("ClearLightingCapture");
        clear.independentDispatches = true;
        clear.BindStorageBuffer("LightingCapture", output, RDGContentGuarantee::eFullWrite);
        graph.AddComputePass(std::move(clear)).RecordPassCommands([chunks = std::move(chunks)](RDGPassCmdEncoder& encoder) {
            RecordLightingCaptureClear(encoder, chunks);
        });
    }
    return valid;
}

bool UsesForwardMaterials(const RenderScene& scene)
{
    bool result = false;
    for (const sg::MaterialData& material : scene.GetMaterialsData())
    {
        result = result || material.materialProperties.w > 0.5f || IsForwardTranslucent(material);
    }
    for (const SceneMeshDraw& draw : SnapshotSceneDraws(scene, GI_ALL, false))
    {
        result = result || draw.topology != sg::MeshTopology::Triangles;
    }
    return result;
}

void DrawBackground(RenderGraph&       graph,
                    const RenderScene& scene,
                    const RenderView&  view,
                    RHISampler*        depthSampler,
                    RDGTexture         color,
                    RDGTexture         depth)
{
    const bool           prefilled = bool(depth);
    const EnvTexture&    env       = scene.GetEnvTexture();
    RHIGfxPipelineStates state{};
    state.colorBlendState.AddAttachment();
    state.dynamicStates.Enable(RHIDynamicState::eScissor, RHIDynamicState::eViewport);
    state.depthStencilState = RHIGfxPipelineDepthStencilState::Create(prefilled, prefilled, RHIDepthCompareOperator::eAlways);

    RDGGraphicsPassDesc background;
    background.SetShaderProgramName(prefilled ? "ForwardBackgroundDepthSP" : "ForwardBackgroundSP");
    background.SetPassTag("ForwardBackground");
    background.SetPipelineStates(state);
    background.SetRenderArea(0, 0, view.width, view.height);
    background.AddColorOutput(color, RHIRenderTargetLoadOp::eClear, RHIRenderTargetStoreOp::eStore, true);
    background.AddDepthStencilOutput(view.GetDepthTarget(), RHIRenderTargetLoadOp::eClear, RHIRenderTargetStoreOp::eStore);
    background.BindValue("uCameraData", scene.GetCameraUniformData(), sizeof(sg::CameraUniformData));
    background.BindValue("uSceneData", scene.GetSceneUniformData(), sizeof(SceneUniformData));
    background.BindSampledTexture("envSourceMap", env.pPrefilteredSampler, env.pSkybox->GetDefaultView());
    if (prefilled)
    {
        background.BindSampledTexture("depthMap", depthSampler, depth);
    }
    graph.AddGraphicsPass(std::move(background)).RecordPassCommands([](RDGPassCmdEncoder& encoder) { encoder.Draw(3, 1); });
}

bool PrefillDepth(const RenderScene& scene, const ForwardDrawCache& draws)
{
    // Diffuse transmission and volume back faces require depth that the hybrid receivers exclude.
    bool prefill = true;
    for (const SceneMeshDraw& draw : draws.opaque[static_cast<uint32_t>(sg::MeshTopology::Triangles)])
    {
        const sg::MaterialData& material = scene.GetMaterialsData()[draw.materialIndex];
        if (material.diffuseTransmissionColorFactor.w != 0.0f || material.volumeIridescence.x != 0.0f)
        {
            prefill = false;
            break;
        }
    }
    return prefill;
}

void RecordLightingDraw(RDGPassCmdEncoder& encoder, bool captureValid, bool capture, glm::uvec2 captureExtent)
{
    if (!captureValid)
    {
        encoder.Fail(RDGErrorCode::eRange, "Lighting capture extent, buffer size or device limits changed");
    }
    else
    {
        if (capture)
        {
            encoder.SetPushConstants(captureExtent);
        }
        encoder.Draw(3, 1);
    }
}

void BindVisibilityReceivers(RDGPassDescBase&       pass,
                             const RenderScene&     scene,
                             RHISampler*            sampler,
                             const GBufferTextures& surfaces)
{
    pass.BindValue("uSceneData", scene.GetSceneUniformData(), sizeof(SceneUniformData));
    pass.BindSampledTexture("receiverPosition", sampler, surfaces.position);
    pass.BindSampledTexture("receiverDepth", sampler, surfaces.depth);
    pass.BindSampledTexture("receiverSurface", sampler, surfaces.receiver);
}
} // namespace

RDGTextureDesc ForwardColorDescription(const RenderView& view, NameID name)
{
    RDGTextureDesc colorDesc;
    colorDesc.name             = name;
    colorDesc.texFormat.format = DataFormat::eR16G16B16A16SFloat;
    colorDesc.texFormat.width  = view.width;
    colorDesc.texFormat.height = view.height;
    colorDesc.texFormat.depth  = 1;
    colorDesc.usageFlags.SetFlags(RHITextureUsageFlagBits::eColorAttachment, RHITextureUsageFlagBits::eSampled,
                                  RHITextureUsageFlagBits::eTransferSrc);

    return colorDesc;
}

RenderFeatureType LightingFeature::Type()
{
    return MakeSceneFeature<LightingFeature>(
        "Lighting",
        {RenderPort::Host<SceneSelection>("selection"), RenderPort::Host<LightingResources>("lighting"),
         RenderPort::Host<RenderView>("view"), RenderPort::Host<GBufferTextures>("surfaces"),
         RenderPort::Host<LightingSources>("sources"), RenderPort::Texture("color")},
        {RenderPort::Host<LightingPath>("path"), RenderPort::Texture("color")});
}

bool LightingFeature::Build(RenderBuild& build)
{
    const SceneSelection*    selection = build.Input<SceneSelection>("selection");
    const LightingResources* resources = build.Input<LightingResources>("lighting");
    const RenderView*        view      = build.Input<RenderView>("view");
    const GBufferTextures*   surfaces  = build.Input<GBufferTextures>("surfaces");
    const LightingSources*   sources   = build.Input<LightingSources>("sources");
    const RDGTexture         color     = build.Texture("color");
    const bool               valid     = selection && resources && view && surfaces && sources && color;
    m_path                             = {};
    if (valid && selection->UsesLighting())
    {
        m_path = Shade(build.Graph(), resources->renderer, *selection->scene, *view, *surfaces, *sources, color);
    }
    return valid && build.Output("path", m_path) && build.Output("color", color);
}

LightingPath LightingFeature::Shade(RenderGraph&              graph,
                                    DeferredLightingRenderer& state,
                                    const RenderScene&        scene,
                                    const RenderView&         view,
                                    const GBufferTextures&    surfaces,
                                    const LightingSources&    sources,
                                    RDGTexture                color)
{
    LightingPath path;
    path.sources = sources;
    // The HDR composition target also serves opaque-only scenes on linear capture frames.
    const bool forward         = UsesForwardMaterials(scene) || state.m_luminanceReadback != nullptr;
    const bool gbuffer         = surfaces.depth && state.m_gbufferExtent == glm::uvec2(view.width, view.height);
    path.deferredOpaque        = !forward || (gbuffer && SupportsDeferredOpaque(scene.GetMaterialsData()));
    const bool rayShadows      = sources.gi && sources.gi->UsesRayShadows();
    const bool pipelineShadows = rayShadows && sources.gi->UsesRayTracingPipeline() && path.deferredOpaque;
    if (pipelineShadows)
    {
        path.visibility = BuildLightVisibility(graph, state, scene, view, sources, surfaces);
    }

    const bool hybrid       = sources.hybrid != nullptr;
    const bool requested    = state.m_captureOutput && (!forward || hybrid);
    const bool captureValid = !requested
                           || ClearLightingCapture(graph, view, state.m_pRenderDevice->GetGPUInfo(), state.m_captureOutput,
                                                   state.m_captureReadback);
    state.m_captureRecorded = false;
    path.capture            = requested && (!forward || captureValid);
    if (!forward)
    {
        AddLightingPass(graph, state, scene, view, surfaces, color, path, captureValid, false);
        if (path.capture && captureValid)
        {
            graph.AddTransferPass("ReadLightingCapture")
                .CopyBuffer(state.m_captureOutput, state.m_captureReadback, {0, 0, state.m_captureOutput->GetRequiredSize()})
                .NeverCull();
            state.m_captureRecorded = true;
        }
    }
    else
    {
        RDGResourceManager& resources = *graph.GetResourceManager();
        path.forward                  = resources.CreateTexture(ForwardColorDescription(view, "forward_hdr"));
        const bool receiverVisibility = rayShadows || hybrid;
        if (receiverVisibility && !pipelineShadows)
        {
            RDGTextureDesc visibilityDesc;
            visibilityDesc.name             = "deferred_light_visibility";
            visibilityDesc.texFormat.format = DataFormat::eR32G32UInt;
            visibilityDesc.texFormat.width  = view.width;
            visibilityDesc.texFormat.height = view.height;
            visibilityDesc.texFormat.depth  = 1;
            visibilityDesc.usageFlags.SetFlags(RHITextureUsageFlagBits::eColorAttachment, RHITextureUsageFlagBits::eSampled,
                                               RHITextureUsageFlagBits::eTransferDst);
            path.visibility = resources.CreateTexture(visibilityDesc);
        }

        // The background needs opaque coverage. Depth sorting is deferred to the forward draws.
        state.m_forwardDraws.Prepare(scene);
        // A late GI fallback still has hybrid receiver depth.
        path.prefilled = path.deferredOpaque || (surfaces.receiver && gbuffer && PrefillDepth(scene, state.m_forwardDraws));
        DrawBackground(graph, scene, view, state.m_pDepthSampler, path.forward, path.prefilled ? surfaces.depth : RDGTexture{});

        // Only blend triangles resting on deferred receivers can reuse exact shadow results.
        // A lighting capture evaluates shadow maps in the layer itself.
        const bool shareRays =
            (rayShadows || (hybrid && !path.capture)) && path.deferredOpaque && state.m_forwardDraws.hasBlend;
        if (path.deferredOpaque)
        {
            AddLightingPass(graph, state, scene, view, surfaces, path.forward, path, true, shareRays && !pipelineShadows);
        }
        if (receiverVisibility && !shareRays && !pipelineShadows)
        {
            graph.AddTransferPass("ClearLightVisibility").ClearTexture(path.visibility, Color(0.0f));
        }
    }
    return path;
}

RDGTexture LightingFeature::BuildLightVisibility(RenderGraph&                    graph,
                                                 const DeferredLightingRenderer& state,
                                                 const RenderScene&              scene,
                                                 const RenderView&               view,
                                                 const LightingSources&          sources,
                                                 const GBufferTextures&          surfaces)
{
    VoxelGIRenderer&        voxelGI   = *sources.gi;
    const SceneUniformData& sceneData = *reinterpret_cast<const SceneUniformData*>(scene.GetSceneUniformData());
    const bool              wide      = sceneData.lightInfo.x >= static_cast<float>(MaxSceneLights);
    RDGTextureDesc          desc;
    desc.name             = "deferred_light_visibility";
    desc.texFormat.format = wide ? DataFormat::eR32G32B32A32UInt : DataFormat::eR32G32UInt;
    desc.texFormat.width  = view.GetWidth();
    desc.texFormat.height = view.GetHeight();
    desc.texFormat.depth  = 1;
    desc.usageFlags.SetFlags(RHITextureUsageFlagBits::eStorage, RHITextureUsageFlagBits::eSampled);
    const RDGTexture visibility = graph.GetResourceManager()->CreateTexture(desc);
    const bool       counts     = state.m_captureOutput == nullptr && voxelGI.CountsRays();
    const uint32_t   lightSlots = static_cast<uint32_t>(sceneData.lightInfo.x) + 1u;
    const glm::uvec2 tiles((view.GetWidth() + ZEN_RECEIVER_VISIBILITY_STRIDE - 1u) / ZEN_RECEIVER_VISIBILITY_STRIDE,
                           (view.GetHeight() + ZEN_RECEIVER_VISIBILITY_STRIDE - 1u) / ZEN_RECEIVER_VISIBILITY_STRIDE);
    uint64_t         blockerBytes = 0;
    const bool       reuse        = sources.hybrid && sources.hybrid->GetRecordedSettings().UsesShadowReuse() && !counts
                                 && ValidateGIStorageBuffer(uint64_t(tiles.x) * tiles.y, lightSlots * sizeof(glm::uvec2),
                                                            state.m_pRenderDevice->GetGPUInfo(), blockerBytes)
                                        == GIResourceStatus::eSuccess;
    RDGBuffer        blockers;
    if (reuse)
    {
        RDGBufferDesc candidates;
        candidates.name = "receiver_blocker_triangles";
        candidates.size = blockerBytes;
        candidates.usageFlags.SetFlag(RHIBufferUsageFlagBits::eStorageBuffer);
        blockers = graph.GetResourceManager()->CreateBuffer(candidates);
        if (state.m_pRenderDevice->GetGPUInfo().rayQuery.IsUsable())
        {
            RDGComputePassDesc coarse;
            coarse.SetShaderProgramName("ReceiverVisibilityCoarseComputeSP");
            coarse.SetPassTag("ReceiverVisibilityCoarse");
            coarse.SetQueuePreference(RDGQueuePreference::ePreferAsyncCompute);
            BindVisibilityReceivers(coarse, scene, state.m_pDepthSampler, surfaces);
            coarse.BindStorageBuffer("ReceiverBlockers", blockers, RDGContentGuarantee::eFullWrite);
            voxelGI.BindHardwareRayInputs(coarse, false, false);
            const glm::uvec3 coarseGroups((tiles.x + 7u) / 8u, (tiles.y + 7u) / 8u, lightSlots);
            graph.AddComputePass(std::move(coarse)).RecordPassCommands([coarseGroups](RDGPassCmdEncoder& encoder) {
                encoder.Dispatch(coarseGroups.x, coarseGroups.y, coarseGroups.z);
            });
        }
        else
        {
            RDGRayTracingPassDesc pass;
            pass.SetShaderProgramName("ReceiverVisibilityCoarseSP");
            pass.SetPassTag("ReceiverVisibilityCoarse");
            pass.SetQueuePreference(RDGQueuePreference::ePreferAsyncCompute);
            pass.SetShaderGroups({{RHIRayTracingShaderGroupType::eRayGeneration, 0},
                                  {RHIRayTracingShaderGroupType::eMiss, 1},
                                  {RHIRayTracingShaderGroupType::eHit, kUnusedRayTracingShader, 2u, 3u}});
            BindVisibilityReceivers(pass, scene, state.m_pDepthSampler, surfaces);
            pass.BindStorageBuffer("ReceiverBlockers", blockers, RDGContentGuarantee::eFullWrite);
            voxelGI.BindHardwareRayInputs(pass, false, false);
            const glm::uvec3 extent(tiles, lightSlots);
            graph.AddRayTracingPass(std::move(pass)).RecordPassCommands([extent](RDGPassCmdEncoder& encoder) {
                encoder.TraceRays(extent.x, extent.y, extent.z);
            });
        }
    }
    if (counts)
    {
        RDGRayTracingPassDesc pass;
        pass.SetShaderProgramName(wide ? "ReceiverVisibilityWideCountsSP" : "ReceiverVisibilityCountsSP");
        pass.SetPassTag("ReceiverVisibility");
        pass.SetShaderGroups({{RHIRayTracingShaderGroupType::eRayGeneration, 0},
                              {RHIRayTracingShaderGroupType::eMiss, 1},
                              {RHIRayTracingShaderGroupType::eHit, kUnusedRayTracingShader, kUnusedRayTracingShader, 2u}});
        BindVisibilityReceivers(pass, scene, state.m_pDepthSampler, surfaces);
        pass.BindSampledTexture("receiverNormal", state.m_pDepthSampler, surfaces.normal);
        pass.BindSampledTexture("receiverAlbedo", state.m_pDepthSampler, surfaces.albedo);
        pass.BindStorageImage("receiverVisibility", visibility, RDGContentGuarantee::eFullWrite);
        voxelGI.BindHardwareRayInputs(pass, false, true);
        voxelGI.BindRayTotals(pass);
        const glm::uvec3 extent(view.GetWidth(), view.GetHeight(), 1u);
        graph.AddRayTracingPass(std::move(pass)).RecordPassCommands([extent](RDGPassCmdEncoder& encoder) {
            encoder.TraceRays(extent.x, extent.y, extent.z);
        });
    }
    else
    {
        const bool         opaqueCasters = !voxelGI.GetSceneRayQuery().HasNonOpaqueShadowCasters();
        const char* const  modeSuffix = opaqueCasters ? "Opaque" : RayTransmissionShaderSuffix(scene.GetRayTransmissionMode());
        RDGComputePassDesc pass;
        pass.SetShaderProgramName(
            NameID(fmt::format("ReceiverVisibilityCompute{}{}{}SP", reuse ? "Refine" : "", wide ? "Wide" : "", modeSuffix)));
        pass.SetPassTag("ReceiverVisibility");
        pass.SetQueuePreference(RDGQueuePreference::ePreferAsyncCompute);
        BindVisibilityReceivers(pass, scene, state.m_pDepthSampler, surfaces);
        pass.BindSampledTexture("receiverNormal", state.m_pDepthSampler, surfaces.normal);
        pass.BindSampledTexture("receiverAlbedo", state.m_pDepthSampler, surfaces.albedo);
        pass.BindStorageImage("receiverVisibility", visibility, RDGContentGuarantee::eFullWrite);
        if (reuse)
        {
            pass.BindStorageBuffer("ReceiverBlockers", blockers);
        }
        voxelGI.BindHardwareRayInputs(pass, false, true);
        graph.AddComputePass(std::move(pass)).RecordPassCommands([tiles](RDGPassCmdEncoder& encoder) {
            encoder.Dispatch(tiles.x, tiles.y, 1u);
        });
    }
    return visibility;
}

void LightingFeature::AddLightingPass(RenderGraph&                    graph,
                                      const DeferredLightingRenderer& state,
                                      const RenderScene&              scene,
                                      const RenderView&               view,
                                      const GBufferTextures&          surfaces,
                                      RDGTexture                      color,
                                      const LightingPath&             path,
                                      bool                            captureValid,
                                      bool                            exportVisibility)
{
    const bool              capture = path.capture;
    VoxelGIRenderer*        voxelGI = path.sources.gi;
    SceneShadowRenderer*    shadows = path.sources.shadows;
    const glm::uvec2        captureExtent(view.GetWidth(), view.GetHeight());
    const bool              rayShadows      = voxelGI != nullptr && voxelGI->UsesRayShadows();
    const bool              pipelineShadows = rayShadows && voxelGI->UsesRayTracingPipeline();
    const HybridGIRenderer* hybrid          = path.sources.hybrid;
    RHIGfxPipelineStates    pso{};
    pso.primitiveType      = RHIDrawPrimitiveType::eTriangleList;
    pso.rasterizationState = {};
    pso.multiSampleState   = {};
    pso.dynamicStates.Enable(RHIDynamicState::eScissor, RHIDynamicState::eViewport);
    pso.colorBlendState.AddAttachments(exportVisibility ? 2 : 1);
    pso.depthStencilState = RHIGfxPipelineDepthStencilState::Create(true, true, RHIDepthCompareOperator::eLessOrEqual);
    RDGGraphicsPassDesc lighting{};
    // Without GI, scene shadow maps still shadow direct light when the frame prepared them.
    const bool mapShadowedPBR = voxelGI == nullptr && shadows != nullptr && !capture;
    lighting.SetShaderProgramName(voxelGI == nullptr ? (capture          ? "DeferredLightingCaptureSP"
                                                        : mapShadowedPBR ? "DeferredShadowMapsSP"
                                                                         : "DeferredLightingSP")
                                                     : (capture ? "DeferredHybridGICaptureSP" : "DeferredHybridGISP"));
    if (hybrid)
    {
        lighting.SetShaderProgramName(capture            ? "DeferredHybridGICaptureSP"
                                      : exportVisibility ? "DeferredHybridGIVisibilitySP"
                                                         : "DeferredHybridGISP");
        hybrid->BindLightingInputs(lighting, surfaces);
    }
    if (pipelineShadows)
    {
        VERIFY_EXPR(path.visibility);
        const char* const transmission = RayTransmissionShaderSuffix(scene.GetRayTransmissionMode());
        lighting.SetShaderProgramName(
            NameID(fmt::format("DeferredPipelineShadows{}{}SP", capture ? "Capture" : "", transmission)));
        lighting.BindSampledTexture("shadowReceiverPosition", state.m_pDepthSampler, surfaces.position);
        lighting.BindSampledTexture("receiverLightVisibility", state.m_pDepthSampler, path.visibility);
    }
    else if (rayShadows)
    {
        // Ray-count diagnostics never coincide with a lighting capture.
        const bool counts = !capture && voxelGI->CountsRays();
        // Hardware ray shadows. [plain, capture, counts][color only, with receiver visibility]
        static const char* const programs[3][2] = {
            {"DeferredHardwareShadowsSP", "DeferredHardwareShadowsVisibilitySP"},
            {"DeferredHardwareShadowsCaptureSP", "DeferredHardwareShadowsCaptureVisibilitySP"},
            {"DeferredHardwareShadowsCountsSP", "DeferredHardwareShadowsCountsVisibilitySP"}};
        const uint32_t variant = capture ? 1 : counts ? 2 : 0;
        lighting.SetShaderProgramName(programs[variant][exportVisibility ? 1 : 0]);
        lighting.BindSampledTexture("shadowReceiverPosition", state.m_pDepthSampler, surfaces.position);
        if (counts)
        {
            voxelGI->BindRayTotals(lighting);
        }
    }
    lighting.AddColorOutput(color, RHIRenderTargetLoadOp::eLoad);
    // The forward background has already prefilled depth on the linear path.
    lighting.AddDepthStencilOutput(view.GetDepthTarget(),
                                   path.forward ? RHIRenderTargetLoadOp::eLoad : RHIRenderTargetLoadOp::eClear,
                                   RHIRenderTargetStoreOp::eStore);
    if (exportVisibility)
    {
        lighting.AddColorOutput(path.visibility, RHIRenderTargetLoadOp::eClear);
    }
    lighting.SetPipelineStates(pso);
    lighting.SetRenderArea(0, 0, view.GetWidth(), view.GetHeight());
    lighting.SetPassTag("SceneLighting");
    const EnvTexture&            env     = scene.GetEnvTexture();
    const sg::CameraUniformData& camera  = *reinterpret_cast<const sg::CameraUniformData*>(scene.GetCameraUniformData());
    GBufferUniformData           gbuffer = BuildGBufferUniformData(camera.projViewMatrix);
    gbuffer.worldOrigin.w                = path.forward ? 1.0f : 0.0f;
    lighting.BindValue("uGBufferData", gbuffer);
    lighting.BindSampledTexture("normalMap", state.m_pColorSampler, surfaces.normal);
    lighting.BindSampledTexture("albedoMap", state.m_pColorSampler, surfaces.albedo);
    lighting.BindSampledTexture("metallicRoughnessMap", state.m_pColorSampler, surfaces.roughness);
    lighting.BindSampledTexture("emissiveOcclusionMap", state.m_pColorSampler, surfaces.emissiveOcclusion);
    lighting.BindSampledTexture("depthMap", state.m_pDepthSampler, surfaces.depth);
    lighting.BindSampledTexture("envIrradianceMap", env.pIrradianceSampler, env.pIrradiance->GetDefaultView());
    lighting.BindSampledTexture("envPrefilteredMap", env.pPrefilteredSampler, env.pPrefiltered->GetDefaultView());
    lighting.BindSampledTexture("lutBRDFMap", env.pLutBRDFSampler, env.pLutBRDF->GetDefaultView());
    lighting.BindValue("uSceneData", scene.GetSceneUniformData(), sizeof(SceneUniformData));
    if (capture)
    {
        lighting.BindStorageBuffer("LightingCapture", state.m_captureOutput);
    }
    if (voxelGI != nullptr)
    {
        voxelGI->BindLightingInputs(lighting);
        voxelGI->BindShadowInputs(lighting, shadows);
    }
    else if (mapShadowedPBR)
    {
        shadows->BindLightingInputs(lighting);
    }

    graph.AddGraphicsPass(std::move(lighting))
        .RecordPassCommands([capture, captureValid, captureExtent](RDGPassCmdEncoder& encoder) {
            RecordLightingDraw(encoder, captureValid, capture, captureExtent);
        });
}

} // namespace zen::rc
