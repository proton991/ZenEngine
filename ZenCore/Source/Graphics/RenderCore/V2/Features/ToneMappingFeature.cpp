#include "ToneMappingFeature.h"
#include "ForwardFeature.h"
#include "Graphics/RenderCore/V2/Renderer/DeferredLightingRenderer.h"
#include "Graphics/RenderCore/V2/Renderer/VoxelGIRenderer.h"
#include "Graphics/RenderCore/V2/Renderer/HybridGIRenderer.h"
#include "Graphics/RenderCore/V2/RenderScene.h"
#include "SceneGraph/Camera.h"

namespace zen::rc
{
namespace
{
RDGGraphicsPassDesc LightGeometryPass(const RenderScene&      scene,
                                      const RenderView&       view,
                                      RDGTexture              color,
                                      const SceneUniformData& sceneData,
                                      NameID                  shader,
                                      NameID                  tag)
{
    RHIGfxPipelineStates pso{};
    pso.rasterizationState.cullMode = RHIPolygonCullMode::eDisabled;
    pso.depthStencilState           = RHIGfxPipelineDepthStencilState::Create(true, true, RHIDepthCompareOperator::eLess);
    pso.colorBlendState.AddAttachment();
    pso.dynamicStates.Enable(RHIDynamicState::eScissor, RHIDynamicState::eViewport);
    RDGGraphicsPassDesc pass;
    pass.SetShaderProgramName(shader);
    pass.SetPassTag(tag);
    pass.SetPipelineStates(pso);
    pass.SetRenderArea(0, 0, view.GetWidth(), view.GetHeight());
    pass.AddColorOutput(color, RHIRenderTargetLoadOp::eLoad);
    pass.AddDepthStencilOutput(view.GetDepthTarget(), RHIRenderTargetLoadOp::eLoad, RHIRenderTargetStoreOp::eStore);
    pass.BindValue("uCameraData", scene.GetCameraUniformData(), sizeof(sg::CameraUniformData));
    pass.BindValue("uSceneData", sceneData);
    return pass;
}

void DrawLights(RenderGraph&                    graph,
                const DeferredLightingRenderer& state,
                const RenderScene&              scene,
                const RenderView&               view,
                RDGTexture                      color)
{
    const SceneUniformData& sceneData  = *reinterpret_cast<const SceneUniformData*>(scene.GetSceneUniformData());
    const uint32_t          lightCount = static_cast<uint32_t>(sceneData.lightInfo.x);
    if (sceneData.cameraLight.colorIntensity.w > 0.0f)
    {
        RDGGraphicsPassDesc ball = LightGeometryPass(scene, view, color, sceneData, "LightBallSP", "CameraLightBall");
        graph.AddGraphicsPass(std::move(ball)).RecordPassCommands([](RDGPassCmdEncoder& encoder) {
            encoder.Draw(24 * 12 * 6, 1);
        });
    }
    if (state.GetLightMarkersEnabled() && lightCount > 0)
    {
        // Visual-only boxes share the lighting snapshot and never enter the voxel volume.
        RDGGraphicsPassDesc markers = LightGeometryPass(scene, view, color, sceneData, "LightMarkerSP", "LightMarkers");
        graph.AddGraphicsPass(std::move(markers))
            .RecordPassCommands([markerSize = state.GetLightMarkerSize(), lightCount](RDGPassCmdEncoder& encoder) {
                encoder.SetPushConstants(markerSize);
                encoder.Draw(36, lightCount);
            });
    }
}
} // namespace

void AddToneMapPass(RenderGraph&      graph,
                    const RenderView& view,
                    RHISampler*       sampler,
                    RDGTexture        source,
                    RDGTexture        target,
                    ToneMapMode       mode)
{
    const bool           opaque = mode == ToneMapMode::eHDRToDisplay;
    RHIGfxPipelineStates fullscreenState{};
    fullscreenState.colorBlendState.AddAttachment();
    fullscreenState.dynamicStates.Enable(RHIDynamicState::eScissor, RHIDynamicState::eViewport);
    fullscreenState.depthStencilState = RHIGfxPipelineDepthStencilState::Create(false, false, RHIDepthCompareOperator::eAlways);

    RDGGraphicsPassDesc toneMap;
    toneMap.SetShaderProgramName("ForwardToneMapSP");
    toneMap.SetPassTag(opaque ? "ForwardOpaqueDisplay" : "ForwardToneMap");
    toneMap.SetPipelineStates(fullscreenState);
    toneMap.SetRenderArea(0, 0, view.width, view.height);
    toneMap.AddColorOutput(target, opaque ? RHIRenderTargetLoadOp::eClear : RHIRenderTargetLoadOp::eLoad);
    toneMap.BindSampledTexture("sceneColorMap", sampler, source);
    graph.AddGraphicsPass(std::move(toneMap)).RecordPassCommands([mode](RDGPassCmdEncoder& encoder) {
        encoder.SetPushConstants(static_cast<uint32_t>(mode));
        encoder.Draw(3, 1);
    });
}

RenderFeatureType ToneMappingFeature::Type()
{
    return MakeSceneFeature<ToneMappingFeature>(
        "ToneMapping",
        {RenderPort::Host<SceneSelection>("selection"), RenderPort::Host<LightingResources>("lighting"),
         RenderPort::Host<RenderView>("view"), RenderPort::Host<LightingSources>("sources"),
         RenderPort::Host<ForwardColor>("forwardColor"), RenderPort::Texture("color")},
        {RenderPort::Texture("color")});
}

bool ToneMappingFeature::Build(RenderBuild& build)
{
    const SceneSelection*    selection = build.Input<SceneSelection>("selection");
    const LightingResources* resources = build.Input<LightingResources>("lighting");
    const RenderView*        view      = build.Input<RenderView>("view");
    const LightingSources*   sources   = build.Input<LightingSources>("sources");
    const ForwardColor*      forward   = build.Input<ForwardColor>("forwardColor");
    const RDGTexture         color     = build.Texture("color");
    const bool               valid     = selection && resources && view && sources && forward && color;
    if (valid && selection->UsesLighting())
    {
        Resolve(build.Graph(), resources->renderer, *selection->scene, *view, *sources, *forward, color);
    }
    return valid && build.Output("color", color);
}

void ToneMappingFeature::Resolve(RenderGraph&              graph,
                                 DeferredLightingRenderer& state,
                                 const RenderScene&        scene,
                                 const RenderView&         view,
                                 const LightingSources&    sources,
                                 const ForwardColor&       forward,
                                 RDGTexture                color)
{
    if (forward.hdr)
    {
        const uint32_t          width     = view.width;
        const uint32_t          height    = view.height;
        RDGResourceManager*     resources = graph.GetResourceManager();
        const HybridGIRenderer* hybrid    = sources.hybrid;
        // Measure the linear HDR scene before the display transform and display-space alpha blend.
        const uint64_t luminanceFloats = state.m_luminanceCaptureRGB ? 5u : 2u;
        const uint64_t luminanceBytes  = uint64_t(width) * height * luminanceFloats * sizeof(float);
        if (state.m_luminanceReadback != nullptr && state.m_luminanceReadback->GetRequiredSize() >= luminanceBytes)
        {
            RDGBufferDesc luminance;
            luminance.name = "capture_luminance";
            luminance.size = luminanceBytes;
            luminance.usageFlags.SetFlags(RHIBufferUsageFlagBits::eStorageBuffer, RHIBufferUsageFlagBits::eTransferSrcBuffer);
            const RDGBuffer    packed = resources->CreateBuffer(luminance);
            RDGComputePassDesc measure;
            measure.SetShaderProgramName("CaptureLuminanceSP");
            measure.SetPassTag("CaptureLinearLuminance");
            measure.BindSampledTexture("sourceColor", state.m_pColorSampler, forward.hdr);
            const uint32_t probeAge = uint32_t(hybrid && hybrid->GetScreenProbeCount() != 0u);
            const uint32_t flags    = probeAge | (state.m_luminanceCaptureRGB ? 2u : 0u);
            measure.BindSampledTexture("sourceAge", state.m_pColorSampler,
                                       probeAge != 0u ? hybrid->GetRawBounceOutput() : forward.hdr);
            measure.BindStorageBuffer("LinearLuminance", packed, RDGContentGuarantee::eFullWrite);
            graph.AddComputePass(std::move(measure)).RecordPassCommands([width, height, flags](RDGPassCmdEncoder& encoder) {
                encoder.SetPushConstants(flags);
                encoder.Dispatch((width + 7u) / 8u, (height + 7u) / 8u, 1u);
            });
            graph.AddTransferPass("ReadLinearLuminance")
                .CopyBuffer(packed, resources->ImportBuffer(state.m_luminanceReadback), {0, 0, luminanceBytes})
                .NeverCull();
            state.m_luminanceRecorded = true;
        }

        const ToneMapMode mode = forward.hdr == forward.display ? ToneMapMode::eHDRToSRGB : ToneMapMode::eDisplayToSRGB;
        AddToneMapPass(graph, view, state.m_pTransmissionSampler, forward.display, color, mode);
        if (forward.capture)
        {
            graph.AddTransferPass("ReadForwardLightingCapture")
                .CopyBuffer(state.m_captureOutput, state.m_captureReadback, {0, 0, state.m_captureOutput->GetRequiredSize()})
                .NeverCull();
        }
        state.m_captureRecorded = forward.capture;
    }
    DrawLights(graph, state, scene, view, color);
    if (sources.gi)
    {
        sources.gi->ReadRayTotals(graph);
    }
}
} // namespace zen::rc
