#include "ForwardFeature.h"
#include "LightingFeature.h"
#include "ToneMappingFeature.h"
#include "Graphics/RenderCore/V2/Renderer/DeferredLightingRenderer.h"
#include "Graphics/RenderCore/V2/Renderer/VoxelGIRenderer.h"
#include "Graphics/RenderCore/V2/Renderer/SceneShadowRenderer.h"
#include "Graphics/RenderCore/V2/Renderer/RendererUtils.h"
#include "Graphics/RenderCore/V2/Renderer/HybridGIRenderer.h"
#include "Graphics/RenderCore/V2/RenderScene.h"
#include "Graphics/RenderCore/V2/ShaderProgram.h"
#include "SceneGraph/Camera.h"
#include <algorithm>

namespace zen::rc
{
namespace
{
struct ForwardPushConstants
{
    uint32_t nodeIndex;
    uint32_t materialIndex;
    uint32_t topology;
};

void SetForwardConstants(RDGPassCmdEncoder& encoder, const ForwardPushConstants& constants, glm::uvec2 captureExtent)
{
    if (captureExtent.x != 0)
    {
        struct CaptureConstants
        {
            ForwardPushConstants draw;
            uint32_t             padding;
            glm::uvec2           extent;
        };
        encoder.SetPushConstants(CaptureConstants{constants, 0, captureExtent});
    }
    else
    {
        encoder.SetPushConstants(constants);
    }
}

void RecordForwardDraws(RDGPassCmdEncoder&               encoder,
                        const HeapVector<SceneMeshDraw>& draws,
                        bool                             displayLinear = false,
                        glm::uvec2                       captureExtent = glm::uvec2(0))
{
    for (const SceneMeshDraw& draw : draws)
    {
        const ForwardPushConstants constants{draw.nodeIndex, draw.materialIndex,
                                             static_cast<uint32_t>(draw.topology) | (displayLinear ? 4u : 0u)
                                                 | (draw.restingDecal ? 8u : 0u)};

        SetForwardConstants(encoder, constants, captureExtent);
        encoder.DrawIndexed(draw.indexCount, 1, draw.firstIndex, 0, 0);
    }
}

RHIDrawPrimitiveType ForwardTopology(sg::MeshTopology topology)
{
    RHIDrawPrimitiveType result = RHIDrawPrimitiveType::eTriangleList;

    if (topology == sg::MeshTopology::Points)
    {
        result = RHIDrawPrimitiveType::ePointList;
    }
    else if (topology == sg::MeshTopology::Lines)
    {
        result = RHIDrawPrimitiveType::eLineList;
    }

    return result;
}


constexpr uint32_t triangles = static_cast<uint32_t>(sg::MeshTopology::Triangles);

struct ForwardTargets
{
    RDGTexture displayColor;
    RDGTexture scatterLighting;
    RDGTexture scatterPosition;
    RDGTexture opaque;
    bool       scattering{false};
    bool       refraction{false};
};

ForwardTargets PrepareTargets(RenderGraph& graph, const RenderScene& scene, const RenderView& view, RDGTexture color)
{
    ForwardTargets      targets;
    const uint32_t      width               = view.width;
    const uint32_t      height              = view.height;
    RDGResourceManager* resources           = graph.GetResourceManager();
    bool                displayTransparency = false;
    for (const sg::MaterialData& material : scene.GetMaterialsData())
    {
        displayTransparency |=
            material.materialProperties.y > 0.5f && material.surfaceProperties.y == static_cast<float>(sg::AlphaMode::Blend);
        targets.scattering |= material.diffuseTransmissionColorFactor.w > 0.0f
                           && glm::any(glm::greaterThan(Vec3(material.volumeScatterColorRetroreflection), Vec3(0.0f)));
        targets.refraction |= material.sheenColorTransmission.w > 0.0f;
    }

    targets.displayColor =
        displayTransparency ? resources->CreateTexture(ForwardColorDescription(view, "forward_display_linear")) : color;

    RDGTextureDesc scatterDesc   = ForwardColorDescription(view, "forward_scatter_lighting");
    scatterDesc.texFormat.width  = targets.scattering ? width : 1u;
    scatterDesc.texFormat.height = targets.scattering ? height : 1u;
    scatterDesc.texFormat.format = DataFormat::eR32G32B32A32SFloat;
    scatterDesc.usageFlags.SetFlag(RHITextureUsageFlagBits::eTransferDst);
    targets.scatterLighting = resources->CreateTexture(scatterDesc);
    scatterDesc.name        = "forward_scatter_position";
    targets.scatterPosition = resources->CreateTexture(scatterDesc);
    graph.AddTransferPass("InitializeScattering")
        .ClearTexture(targets.scatterLighting, Color(0.0f))
        .ClearTexture(targets.scatterPosition, Color(0.0f));

    RDGTextureDesc opaqueDesc    = ForwardColorDescription(view, "forward_opaque");
    opaqueDesc.texFormat.width   = targets.refraction ? width : 1u;
    opaqueDesc.texFormat.height  = targets.refraction ? height : 1u;
    opaqueDesc.texFormat.mipmaps = 1;
    uint32_t mipSize             = std::max(opaqueDesc.texFormat.width, opaqueDesc.texFormat.height);
    while (mipSize > 1)
    {
        ++opaqueDesc.texFormat.mipmaps;
        mipSize /= 2;
    }
    opaqueDesc.usageFlags.SetFlag(RHITextureUsageFlagBits::eTransferDst);
    targets.opaque = resources->CreateTexture(opaqueDesc);
    graph.AddTransferPass("InitializeRefraction").ClearTexture(targets.opaque, Color(0.0f));

    return targets;
}

void BindForwardScene(RDGGraphicsPassDesc& pass, const RenderScene& scene, RHISampler* sampler, const LightingSources& sources)
{
    const EnvTexture& env = scene.GetEnvTexture();
    pass.BindStorageBuffer("NodeBuffer", scene.GetNodesDataSSBO());
    pass.BindStorageBuffer("MaterialBuffer", scene.GetMaterialsDataSSBO());
    pass.BindStorageBuffer("UVBuffer", scene.GetUVBuffer());
    pass.BindValue("uCameraData", scene.GetCameraUniformData(), sizeof(sg::CameraUniformData));
    pass.BindValue("uSceneData", scene.GetSceneUniformData(), sizeof(SceneUniformData));
    pass.BindSampledTexture("envIrradianceMap", env.pIrradianceSampler, env.pIrradiance->GetDefaultView());
    BindSceneTextureArray(pass, sampler, scene.GetSceneTextureViews(), scene.GetSceneSamplers());

    if (sources.gi)
    {
        sources.gi->BindLightingInputs(pass);
        sources.gi->BindShadowInputs(pass, sources.shadows, true);
    }
}

void DrawScattering(RenderGraph&                           graph,
                    const RenderScene&                     scene,
                    const RenderView&                      view,
                    const LightingPath&                    lighting,
                    const ForwardTargets&                  targets,
                    RHISampler*                            sampler,
                    const HeapVector<SceneMeshDraw>* const (&opaqueDraws)[3])
{
    VoxelGIRenderer* voxelGI = lighting.sources.gi;
    for (uint32_t topology = 0; topology < 3; ++topology)
    {
        if (!opaqueDraws[topology]->empty())
        {
            RHIGfxPipelineStates state{};
            state.primitiveType               = ForwardTopology(static_cast<sg::MeshTopology>(topology));
            state.rasterizationState.cullMode = RHIPolygonCullMode::eDisabled;
            state.depthStencilState           = RHIGfxPipelineDepthStencilState::Create(
                true, !lighting.prefilled || topology != triangles, RHIDepthCompareOperator::eLessOrEqual);
            state.colorBlendState.AddAttachments(2);
            state.dynamicStates.Enable(RHIDynamicState::eScissor, RHIDynamicState::eViewport);
            RDGGraphicsPassDesc source;
            source.SetShaderProgramName(voxelGI == nullptr ? "ForwardScatterSP" : "ForwardScatterVoxelGISP");
            if (voxelGI != nullptr && voxelGI->UsesRayShadows())
            {
                const bool counts = voxelGI->CountsRays();
                source.SetShaderProgramName(counts ? "ForwardScatterHardwareShadowsCountsSP"
                                                   : "ForwardScatterHardwareShadowsSP");
                if (counts)
                {
                    voxelGI->BindRayTotals(source);
                }
            }
            source.SetPassTag("ForwardScatterSource");
            source.SetPipelineStates(state);
            source.SetRenderArea(0, 0, view.width, view.height);
            source.AddColorOutput(targets.scatterLighting, RHIRenderTargetLoadOp::eLoad);
            source.AddColorOutput(targets.scatterPosition, RHIRenderTargetLoadOp::eLoad);
            source.AddDepthStencilOutput(view.GetDepthTarget(), RHIRenderTargetLoadOp::eLoad, RHIRenderTargetStoreOp::eStore);

            BindForwardScene(source, scene, sampler, lighting.sources);
            source.BindVertexBuffer(scene.GetVertexBuffer());
            source.BindIndexBuffer(scene.GetIndexBuffer());
            graph.AddGraphicsPass(std::move(source))
                .RecordPassCommands(
                    [draws = *opaqueDraws[topology]](RDGPassCmdEncoder& encoder) { RecordForwardDraws(encoder, draws); });
        }
    }
}

void PrepareTransparency(RenderGraph&          graph,
                         const RenderView&     view,
                         const ForwardTargets& targets,
                         RDGTexture            color,
                         RHISampler*           sampler)
{
    if (targets.refraction)
    {
        RHITextureCopyRegion region{};
        region.size                       = RHIOffset3D(view.width, view.height, 1);
        region.srcSubresources.layerCount = 1;
        region.dstSubresources.layerCount = 1;
        region.srcSubresources.aspect.SetFlag(RHITextureAspectFlagBits::eColor);
        region.dstSubresources.aspect.SetFlag(RHITextureAspectFlagBits::eColor);
        graph.AddTransferPass("ResolveRefraction").CopyTexture(color, targets.opaque, MakeVecView(&region, 1));
        graph.AddTransferPass("FilterRefraction").GenerateMipmaps(targets.opaque);
    }

    if (targets.displayColor != color)
    {
        // Keep the opaque HDR snapshot for transmission and refraction.
        AddToneMapPass(graph, view, sampler, color, targets.displayColor, ToneMapMode::eHDRToDisplay);
    }
}

RHIGfxPipelineStates ForwardPipeline(sg::MeshTopology topology, bool writeDepth, bool splitCore, bool translucent)
{
    RHIGfxPipelineStates state{};
    state.primitiveType               = ForwardTopology(topology);
    state.rasterizationState.cullMode = RHIPolygonCullMode::eDisabled;
    state.depthStencilState           = RHIGfxPipelineDepthStencilState::Create(
        true, writeDepth, splitCore ? RHIDepthCompareOperator::eLess : RHIDepthCompareOperator::eLessOrEqual);
    state.colorBlendState.AddAttachment();
    state.dynamicStates.Enable(RHIDynamicState::eScissor, RHIDynamicState::eViewport);
    if (translucent)
    {
        RHIGfxPipelineColorBlendState::Attachment& blend = state.colorBlendState.attachments[0];
        blend.enableBlend                                = true;
        blend.srcColorBlendFactor                        = RHIBlendFactor::eSrcAlpha;
        blend.dstColorBlendFactor                        = RHIBlendFactor::eOneMinusSrcAlpha;
        blend.srcAlphaBlendFactor                        = RHIBlendFactor::eOne;
        blend.dstAlphaBlendFactor                        = RHIBlendFactor::eOneMinusSrcAlpha;
    }

    return state;
}
} // namespace

RenderFeatureType ForwardFeature::Type()
{
    return MakeSceneFeature<ForwardFeature>(
        "Forward",
        {RenderPort::Host<SceneSelection>("selection"), RenderPort::Host<LightingResources>("lighting"),
         RenderPort::Host<RenderView>("view"), RenderPort::Host<GBufferTextures>("surfaces"),
         RenderPort::Host<LightingPath>("path")},
        {RenderPort::Host<ForwardColor>("forwardColor")});
}

bool ForwardFeature::Build(RenderBuild& build)
{
    const SceneSelection*    selection = build.Input<SceneSelection>("selection");
    const LightingResources* resources = build.Input<LightingResources>("lighting");
    const RenderView*        view      = build.Input<RenderView>("view");
    const GBufferTextures*   surfaces  = build.Input<GBufferTextures>("surfaces");
    const LightingPath*      path      = build.Input<LightingPath>("path");
    const bool               valid = selection && resources && view && surfaces && path && (!path->forward || selection->scene);
    m_color                        = {};
    if (valid && path->forward)
    {
        m_color = Draw(build.Graph(), resources->renderer, *selection->scene, *view, *surfaces, *path);
    }
    return valid && build.Output("forwardColor", m_color);
}

ForwardColor ForwardFeature::Draw(RenderGraph&              graph,
                                  DeferredLightingRenderer& state,
                                  const RenderScene&        scene,
                                  const RenderView&         view,
                                  const GBufferTextures&    surfaces,
                                  const LightingPath&       lighting)
{
    VoxelGIRenderer*  voxelGI                = lighting.sources.gi;
    const RDGTexture  color                  = lighting.forward;
    const bool        capture                = lighting.capture;
    const uint32_t    width                  = view.GetWidth();
    const uint32_t    height                 = view.GetHeight();
    const EnvTexture& env                    = scene.GetEnvTexture();
    const glm::uvec2  captureExtent          = capture ? glm::uvec2(width, height) : glm::uvec2(0);

    const ForwardTargets targets             = PrepareTargets(graph, scene, view, color);
    const bool           displayTransparency = targets.displayColor != color;
    // Ray-shadowed and hybrid forward layers read the deferred receivers' exact shadow results.
    const bool              rayShadows = voxelGI != nullptr && voxelGI->UsesRayShadows();
    const HybridGIRenderer* hybrid     = lighting.sources.hybrid;

    const Mat4             cameraView  = reinterpret_cast<const sg::CameraUniformData*>(scene.GetCameraUniformData())->view;
    const ForwardGPUResult gpuForward =
        state.m_gpuCullingEnabled
            ? state.m_forwardGPUDraws.Build(*state.m_pRenderDevice, graph, scene, state.m_forwardDraws, cameraView)
            : ForwardGPUResult{};
    if (!gpuForward)
    {
        state.m_forwardDraws.Update(scene, cameraView);
    }
    const HeapVector<SceneMeshDraw>      noDraws;
    const HeapVector<SceneMeshDraw>*     opaqueDraws[3]    = {&state.m_forwardDraws.opaque[0], &state.m_forwardDraws.opaque[1],
                                                              &state.m_forwardDraws.opaque[2]};
    const HeapVector<ForwardSortedDraw>& translucentDepths = state.m_forwardDraws.translucent;
    const HeapVector<uint32_t>&          sortedIndices     = state.m_forwardDraws.indices;
    const uint32_t                       sortedBytes       = static_cast<uint32_t>(sortedIndices.size() * sizeof(uint32_t));
    if (!gpuForward && state.m_forwardDraws.indicesChanged)
    {
        state.m_sortedBlendIndices.MarkDirty(0, sortedBytes);
    }
    // Retry a declined upload on a cache hit; its ring retains dirty ranges until it succeeds.
    const bool sortedReady = !gpuForward && !sortedIndices.empty()
                          && state.m_sortedBlendIndices.Update(*state.m_pRenderDevice, sortedIndices.data(), sortedBytes,
                                                               "forward_sorted_blend_indices");
    const bool cachedRuns  = sortedReady || !state.m_forwardDraws.hasBlend;

    // Deferred lighting already covered opaque triangles on mixed frames.
    if (lighting.deferredOpaque)
    {
        opaqueDraws[triangles] = &noDraws;
    }
    if (targets.scattering)
    {
        DrawScattering(graph, scene, view, lighting, targets, state.m_pColorSampler, opaqueDraws);
    }

    for (uint32_t stage = 0; stage < 4; ++stage)
    {
        if (stage == 3)
        {

            PrepareTransparency(graph, view, targets, color, state.m_pTransmissionSampler);
        }
        uint32_t   first  = 0;
        const bool gpuRun = stage == 3 && bool(gpuForward);
        if (gpuRun)
        {
            const sg::CameraUniformData& camera = *reinterpret_cast<const sg::CameraUniformData*>(scene.GetCameraUniformData());
            state.m_forwardGPUDraws.Emit(*state.m_pRenderDevice, graph, gpuForward, view.GetDepthTarget(), width, height,
                                         camera.projViewMatrix);
        }
        bool pending = stage < 3 ? !opaqueDraws[stage]->empty() : gpuRun || !translucentDepths.empty();
        while (pending)
        {
            HeapVector<SceneMeshDraw> draws;
            const ForwardDrawBatch*   batch =
                stage == 3 && !gpuRun && cachedRuns ? &state.m_forwardDraws.batches[first] : nullptr;
            const sg::MeshTopology topology = stage < 3        ? static_cast<sg::MeshTopology>(stage)
                                            : gpuRun           ? sg::MeshTopology::Triangles
                                            : batch != nullptr ? batch->topology
                                                               : translucentDepths[first].draw.topology;
            const bool             writeDepth =
                stage < 3
                || (!gpuRun
                    && (batch != nullptr
                            ? batch->writeDepth
                            : scene.GetMaterialsData()[translucentDepths[first].draw.materialIndex].surfaceProperties.y
                                  != static_cast<float>(sg::AlphaMode::Blend)));
            const bool sortedRun = batch != nullptr && batch->sorted;
            const bool splitCore =
                stage == 3 && topology == sg::MeshTopology::Triangles
                && (gpuRun ? gpuForward.splitCore
                    : batch != nullptr
                        ? batch->splitCore
                        : scene.GetMaterialsData()[translucentDepths[first].draw.materialIndex].textureSampling.z > 0.0f);
            const bool basicPBR =
                stage == 3
                && (gpuRun
                    || (batch != nullptr
                            ? batch->basicPBR
                            : IsBasicForwardMaterial(scene.GetMaterialsData()[translucentDepths[first].draw.materialIndex])));
            if (gpuRun)
            {
                pending = false;
            }
            else if (stage < 3)
            {
                draws   = *opaqueDraws[stage];
                pending = false;
            }
            else if (batch != nullptr)
            {
                draws = HeapVector<SceneMeshDraw>(state.m_forwardDraws.draws.data() + batch->firstDraw, batch->drawCount);
                ++first;
                pending = first < state.m_forwardDraws.batches.size();
            }
            else
            {
                // An unavailable sorted index buffer keeps the original per-triangle draw order.
                while (first < translucentDepths.size() && translucentDepths[first].draw.topology == topology
                       && (scene.GetMaterialsData()[translucentDepths[first].draw.materialIndex].surfaceProperties.y
                           != static_cast<float>(sg::AlphaMode::Blend))
                              == writeDepth
                       && IsBasicForwardMaterial(scene.GetMaterialsData()[translucentDepths[first].draw.materialIndex])
                              == basicPBR
                       && (topology == sg::MeshTopology::Triangles
                           && scene.GetMaterialsData()[translucentDepths[first].draw.materialIndex].textureSampling.z > 0.0f)
                              == splitCore)
                {
                    draws.push_back(translucentDepths[first].draw);
                    ++first;
                }
                pending = first < translucentDepths.size();
            }

            RDGGraphicsPassDesc forward;
            forward.SetShaderProgramName(voxelGI == nullptr ? (basicPBR ? "ForwardMaterialBasicSP" : "ForwardMaterialSP")
                                                            : (basicPBR ? "ForwardHybridGIBasicSP" : "ForwardHybridGISP"));
            if (hybrid)
            {
                forward.SetShaderProgramName(capture ? (basicPBR ? "ForwardHybridGICaptureBasicSP" : "ForwardHybridGICaptureSP")
                                                     : (basicPBR ? "ForwardHybridGIBasicSP" : "ForwardHybridGISP"));
                if (capture)
                {
                    forward.BindStorageBuffer("LightingCapture", state.m_captureOutput);
                }
                hybrid->BindForwardLightingInputs(forward, surfaces);
            }
            if (lighting.visibility)
            {
                forward.BindSampledTexture("receiverLightVisibility", state.m_pDepthSampler, lighting.visibility);
            }
            if (rayShadows)
            {
                const bool counts = !capture && voxelGI->CountsRays();
                if (!gpuRun)
                {
                    WorldRadianceCache::BindForwardLookup(forward, hybrid ? &hybrid->GetWorldCache() : nullptr,
                                                          scene.GetNodesDataSSBO());
                }
                const char* const transmission = RayTransmissionShaderSuffix(scene.GetRayTransmissionMode());
                forward.SetShaderProgramName(NameID(fmt::format("ForwardHardwareShadows{}{}{}SP",
                                                                capture  ? "Capture"
                                                                : counts ? "Counts"
                                                                         : "",
                                                                transmission, basicPBR ? "Basic" : "")));
                if (counts)
                {
                    voxelGI->BindRayTotals(forward);
                }
            }
            if (gpuRun)
            {
                std::string name(forward.shaderProgramName.CStr());
                name.insert(name.size() - 2u, "GPU");
                forward.SetShaderProgramName(NameID(name));
            }
            forward.SetShaderProgramName(MaterialUVShaderName(forward.shaderProgramName, scene.GetUVSetCount()));
            forward.SetPassTag(stage < 3 ? "ForwardOpaque" : "ForwardTranslucent");
            forward.SetPipelineStates(
                ForwardPipeline(topology, writeDepth && (!lighting.prefilled || stage != triangles), splitCore, stage == 3));
            forward.SetRenderArea(0, 0, width, height);
            forward.AddColorOutput(stage == 3 ? targets.displayColor : color, RHIRenderTargetLoadOp::eLoad);
            forward.AddDepthStencilOutput(view.GetDepthTarget(), RHIRenderTargetLoadOp::eLoad, RHIRenderTargetStoreOp::eStore);

            BindForwardScene(forward, scene, state.m_pColorSampler, lighting.sources);
            forward.BindSampledTexture("envPrefilteredMap", env.pPrefilteredSampler, env.pPrefiltered->GetDefaultView());
            forward.BindSampledTexture("lutBRDFMap", env.pLutBRDFSampler, env.pLutBRDF->GetDefaultView());
            forward.BindSampledTexture("envSourceMap", env.pPrefilteredSampler, env.pSkybox->GetDefaultView());
            forward.BindSampledTexture("opaqueColorMap", state.m_pTransmissionSampler, targets.opaque);
            forward.BindSampledTexture("scatterLightingMap", state.m_pDepthSampler, targets.scatterLighting);
            forward.BindSampledTexture("scatterPositionMap", state.m_pDepthSampler, targets.scatterPosition);
            if (gpuRun)
            {
                forward.BindStorageBuffer("ForwardTriangles", state.m_forwardGPUDraws.GetTriangles());
                forward.BindStorageBuffer("ForwardVertices", scene.GetVertexBuffer());
                forward.BindStorageBuffer("ForwardSourceIndices", scene.GetIndexBuffer());
                forward.BindIndexBuffer(gpuForward.indices);
                forward.UseIndirectBuffer(gpuForward.arguments);
            }
            else
            {
                forward.BindVertexBuffer(scene.GetVertexBuffer());
                forward.BindIndexBuffer(sortedRun ? state.m_sortedBlendIndices.GetBuffer() : scene.GetIndexBuffer());
            }

            if (gpuRun)
            {
                graph.AddGraphicsPass(std::move(forward))
                    .RecordPassCommands(
                        [arguments = gpuForward.arguments, captureExtent, displayTransparency](RDGPassCmdEncoder& encoder) {
                            const ForwardPushConstants constants{0, 0, 2u | (displayTransparency ? 4u : 0u)};
                            SetForwardConstants(encoder, constants, captureExtent);
                            encoder.DrawIndexedIndirect(arguments, 0, 1, 20);
                        });
            }
            else
            {
                graph.AddGraphicsPass(std::move(forward))
                    .RecordPassCommands([draws         = std::move(draws), captureExtent,
                                         displayLinear = stage == 3 && displayTransparency](RDGPassCmdEncoder& encoder) {
                        RecordForwardDraws(encoder, draws, displayLinear, captureExtent);
                    });
            }
        }
    }

    return {color, targets.displayColor, capture};
}
} // namespace zen::rc
