#include "GIFeatures.h"
#include "Graphics/RenderCore/V2/Renderer/HybridGIRenderer.h"
#include "Graphics/RenderCore/V2/RenderDevice.h"
#include "Graphics/RenderCore/V2/RenderScene.h"

namespace zen::rc
{
RenderFeatureType ScreenProbeGatherFeature::Type()
{
    return MakeSceneFeature<ScreenProbeGatherFeature>("ScreenProbeGather",
                                                      {RenderPort::Host<GIGather>("gather"),
                                                       RenderPort::Host<ScreenProbeLighting>("probes"),
                                                       RenderPort::Host<GlossyLighting>("glossy")},
                                                      {RenderPort::Host<LightingSources>("probeSources")});
}

bool ScreenProbeGatherFeature::Build(RenderBuild& build)
{
    const GIGather*            gather = build.Input<GIGather>("gather");
    const ScreenProbeLighting* probes = build.Input<ScreenProbeLighting>("probes");
    const GlossyLighting*      glossy = build.Input<GlossyLighting>("glossy");
    const bool                 valid  = gather && probes && glossy;
    if (valid)
    {
        probeSources = Record(build.Graph(), *gather, *probes, *glossy);
    }
    return valid && build.Output("probeSources", probeSources);
}

LightingSources ScreenProbeGatherFeature::Record(RenderGraph&               graph,
                                                 const GIGather&            gather,
                                                 const ScreenProbeLighting& probes,
                                                 const GlossyLighting&      glossy)
{
    LightingSources result;
    if (gather.probes)
    {
        HybridGIRenderer&     hybrid   = *gather.hybrid;
        ScreenProbeGI&        history  = *gather.probes;
        VoxelGIRenderer&      voxelGI  = *gather.radiance.gi;
        RenderScene&          scene    = *hybrid.m_scene;
        const HybridReceivers receiver = hybrid.Receivers();
        history.RecordDiffuseGather(graph, voxelGI, scene, receiver, probes.diffuse);
        if (history.m_pixelHistory[0].guide != nullptr)
        {
            history.RecordPixelHistory(graph, voxelGI, scene, receiver, gather.probeReset || gather.pixelReset, probes.tileArgs,
                                       probes.roughTiles, probes.glossyTiles);
        }
        if (probes.specular)
        {
            history.RecordSpecularGather(graph, voxelGI, scene, receiver, glossy, probes.specular, probes.tileArgs,
                                         probes.roughTiles, probes.glossyTiles);
            history.m_glossy.RecordTrace(graph, voxelGI, scene, hybrid.m_worldCache, receiver, glossy, history.m_output[2]);
        }
        history.m_recorded            = true;
        hybrid.m_outputSky            = hybrid.m_screenProbes.GetSky();
        hybrid.m_outputBounce         = hybrid.m_screenProbes.GetBounce();
        hybrid.m_outputSpecular       = hybrid.m_screenProbes.GetSpecular();
        hybrid.m_rawSky               = hybrid.m_screenProbes.GetRawSky();
        hybrid.m_rawBounce            = hybrid.m_screenProbes.GetRawBounce();
        hybrid.m_rawSpecular          = hybrid.m_outputSpecular;
        hybrid.m_recordedGuideWritten = false;
        hybrid.m_recorded             = true;
        if (hybrid.m_captureOutput != nullptr && hybrid.m_captureReadback != nullptr)
        {
            RDGComputePassDesc capture;
            capture.SetShaderProgramName(NameID(
                fmt::format("ScreenProbeCapture{}SP", hybrid.m_device->GetGPUInfo().supportBufferInt64Atomics ? 64 : 32)));
            capture.SetPassTag("HybridCapture");
            hybrid.m_worldCache.Bind(capture);
            hybrid.Receivers().Bind(capture);
            capture.BindSampledTexture("rawSky", hybrid.m_sampler,
                                       hybrid.m_screenProbes.RecordLitRawSky(graph, hybrid.Receivers()));
            capture.BindSampledTexture("rawBounce", hybrid.m_sampler, hybrid.m_rawBounce);
            capture.BindSampledTexture("rawSpecular", hybrid.m_sampler, hybrid.m_outputSpecular);
            capture.BindSampledTexture("reconstructedSky", hybrid.m_sampler, hybrid.m_outputSky);
            capture.BindSampledTexture("reconstructedBounce", hybrid.m_sampler, hybrid.m_outputBounce);
            capture.BindSampledTexture("reconstructedSpecular", hybrid.m_sampler, hybrid.m_outputSpecular);
            capture.BindStorageBuffer("HybridCapture", hybrid.m_captureOutput, RDGContentGuarantee::eFullWrite);
            hybrid.Dispatch(graph, std::move(capture), true);
            graph.AddTransferPass("ReadHybridCapture")
                .CopyBuffer(hybrid.m_captureOutput, hybrid.m_captureReadback, {0, 0, hybrid.m_captureOutput->GetRequiredSize()})
                .NeverCull();
            hybrid.m_captureRecorded = true;
        }

        result = {gather.radiance.gi, gather.radiance.shadows, &hybrid};
    }
    return result;
}

void ScreenProbeGI::RecordPixelHistory(RenderGraph&           graph,
                                       VoxelGIRenderer&       voxelGI,
                                       RenderScene&           scene,
                                       const HybridReceivers& receiver,
                                       bool                   reset,
                                       RDGBuffer              specTileArgs,
                                       RDGBuffer              specRoughTiles,
                                       RDGBuffer              specGlossyTiles)
{
    RDGResourceManager& resources = *graph.GetResourceManager();
    // Both histories advance with submitted probe frames. The probe ring has an even number of sides.
    const uint32_t          side     = m_current % 2u;
    const PixelHistorySide& current  = m_pixelHistory[side];
    const PixelHistorySide& previous = m_pixelHistory[1u - side];
    HybridGIUniformData     uniforms = receiver.uniforms;
    // With per-pixel sources the history keeps the residual sky. A history of the other kind restarts.
    m_recordedResidual  = m_uniforms.residualEnvironment != 0u;
    uniforms.sampling.w = !reset && m_validHistory != 0 && m_recordedResidual == m_pixelHistoryResidual ? 1u : 0u;

    RDGComputePassDesc pass;
    pass.SetShaderProgramName(m_recordedResidual ? "ScreenProbeHistorySourcesSP" : "ScreenProbeHistorySP");
    pass.SetPassTag("ScreenProbeHistory");
    Bind(pass, {uniforms, receiver.surfaces, receiver.sampler});
    voxelGI.BindLightingInputs(pass, false);
    pass.BindValue("uSceneData", scene.GetIndirectSceneUniformData(), sizeof(SceneUniformData));
    pass.BindValue("uScreenProbeHistory", BuildGBufferUniformData(receiver.uniforms.previousProjectionView));
    pass.BindSampledTexture("probeNoise", receiver.sampler, m_gatheredNoise);
    // Use a defined uint 2D texture when no previous frame will be sampled.
    if (uniforms.sampling.w != 0u)
    {
        pass.BindSampledTexture("previousGuide", receiver.sampler, resources.ImportTexture(previous.guide));
    }
    else
    {
        pass.BindSampledTexture("previousGuide", receiver.sampler, receiver.surfaces.receiver);
    }
    pass.BindStorageImage("outputGuide", resources.ImportTexture(current.guide), RDGContentGuarantee::eFullWrite);
    const char* const inputNames[]    = {"inputSky", "inputBounce"};
    const char* const previousNames[] = {"previousSky", "previousBounce"};
    const char* const outputNames[]   = {"outputSky", "outputBounce"};
    const RDGTexture  older[] = {resources.ImportTexture(previous.diffuse[0]), resources.ImportTexture(previous.diffuse[1])};
    for (uint32_t signal = 0; signal < std::size(inputNames); ++signal)
    {
        const RDGTexture raw = m_gatheredDiffuse[signal];
        pass.BindSampledTexture(inputNames[signal], receiver.sampler, raw);
        pass.BindSampledTexture(previousNames[signal], m_linearSampler, uniforms.sampling.w != 0u ? older[signal] : raw);
        m_output[signal] = resources.ImportTexture(current.diffuse[signal]);
        pass.BindStorageImage(outputNames[signal], m_output[signal], RDGContentGuarantee::eFullWrite);
    }
    if (m_recordedResidual)
    {
        const RDGTexture litSky = CreateSignalImage(resources, "probe_lit_sky");
        pass.BindStorageBuffer("ScreenProbeSourceLights", m_sourceLights);
        pass.BindSampledTexture("probeSourceVisibility", receiver.sampler, m_sourceVisibility);
        pass.BindStorageImage("outputLitSky", litSky, RDGContentGuarantee::eFullWrite);
        m_output[0] = litSky;
    }
    pass.BindStorageBuffer("ScreenProbeSpecTileArgs", specTileArgs);
    pass.BindStorageBuffer("ScreenProbeSpecRoughTiles", specRoughTiles, RDGContentGuarantee::eProducedElements);
    pass.BindStorageBuffer("ScreenProbeSpecGlossyTiles", specGlossyTiles, RDGContentGuarantee::eProducedElements);
    const glm::uvec2 groups = (m_extent + glm::uvec2(7u)) / 8u;
    graph.AddComputePass(std::move(pass)).RecordPassCommands([groups](RDGPassCmdEncoder& encoder) {
        encoder.Dispatch(groups.x, groups.y, 1);
    });
}

RDGTexture ScreenProbeGI::RecordLitRawSky(RenderGraph& graph, const HybridReceivers& receiver) const
{
    RDGTexture rawSky = m_gatheredDiffuse[0];
    if (m_uniforms.residualEnvironment != 0u && (m_uniforms.gatherFlags & 1u) != 0u && bool(m_sourceLights)
        && bool(m_sourceVisibility))
    {
        RDGTexture         litSky = CreateSignalImage(*graph.GetResourceManager(), "probe_lit_raw_sky");
        RDGComputePassDesc compose;
        compose.SetShaderProgramName("ScreenProbeSkySourcesSP");
        compose.SetPassTag("ScreenProbeRawSkySources");
        receiver.Bind(compose);
        compose.BindStorageBuffer("ScreenProbeSourceLights", m_sourceLights);
        compose.BindSampledTexture("probeSourceVisibility", receiver.sampler, m_sourceVisibility);
        compose.BindSampledTexture("residualSky", receiver.sampler, rawSky);
        compose.BindStorageImage("outputLitSky", litSky, RDGContentGuarantee::eFullWrite);
        const glm::uvec2 groups = (m_extent + glm::uvec2(7u)) / 8u;
        graph.AddComputePass(std::move(compose)).RecordPassCommands([groups](RDGPassCmdEncoder& encoder) {
            encoder.Dispatch(groups.x, groups.y, 1);
        });
        rawSky = litSky;
    }
    return rawSky;
}

void ScreenProbeGI::RecordDiffuseGather(RenderGraph&           graph,
                                        VoxelGIRenderer&       voxelGI,
                                        RenderScene&           scene,
                                        const HybridReceivers& receiver,
                                        RDGBuffer              filtered)
{
    RDGResourceManager& resources      = *graph.GetResourceManager();
    const bool          sources        = m_uniforms.residualEnvironment != 0u;
    const bool          diffuseSources = sources && m_pixelHistory[0].guide == nullptr;
    RDGComputePassDesc  gather;
    gather.SetShaderProgramName(diffuseSources ? "ScreenProbeGatherDiffuseSourcesSP" : "ScreenProbeGatherDiffuseSP");
    gather.SetPassTag("ScreenProbeGather");
    Bind(gather, receiver);
    voxelGI.BindLightingInputs(gather, false);
    gather.BindValue("uSceneData", scene.GetIndirectSceneUniformData(), sizeof(SceneUniformData));
    gather.BindStorageBuffer("FilteredScreenProbeLighting", filtered);
    if (diffuseSources)
    {
        gather.BindStorageBuffer("ScreenProbeSourceLights", m_sourceLights);
        gather.BindSampledTexture("probeSourceVisibility", receiver.sampler, m_sourceVisibility);
    }
    m_output[0] = CreateSignalImage(resources, "probeSky");
    m_output[1] = CreateSignalImage(resources, "probeBounce");
    gather.BindStorageImage("probeSky", m_output[0], RDGContentGuarantee::eFullWrite);
    gather.BindStorageImage("probeBounce", m_output[1], RDGContentGuarantee::eFullWrite);
    if (!m_useSpecular)
    {
        m_output[2] = CreateSignalImage(resources, "probeSpecular");
        gather.BindStorageImage("probeSpecular", m_output[2], RDGContentGuarantee::eFullWrite);
    }
    else
    {
        RDGTextureDesc unusedSpec;
        unusedSpec.name                = "probe_specular_unused";
        unusedSpec.texFormat.dimension = TextureDimension::e2D;
        unusedSpec.texFormat.width     = 1u;
        unusedSpec.texFormat.height    = 1u;
        unusedSpec.texFormat.depth     = 1u;
        unusedSpec.texFormat.format    = DataFormat::eR16G16B16A16SFloat;
        unusedSpec.usageFlags.SetFlags(RHITextureUsageFlagBits::eStorage);
        gather.BindStorageImage("probeSpecular", resources.CreateTexture(unusedSpec), RDGContentGuarantee::eFullWrite);
    }
    const bool     needFullNoise = m_pixelHistory[0].guide != nullptr || m_useSpecular;
    RDGTextureDesc noiseDesc;
    noiseDesc.name                = "probeNoise";
    noiseDesc.texFormat.dimension = TextureDimension::e2D;
    noiseDesc.texFormat.width     = needFullNoise ? m_extent.x : 1u;
    noiseDesc.texFormat.height    = needFullNoise ? m_extent.y : 1u;
    noiseDesc.texFormat.depth     = 1;
    noiseDesc.texFormat.format    = DataFormat::eR16G16SFloat;
    noiseDesc.usageFlags.SetFlags(RHITextureUsageFlagBits::eStorage, RHITextureUsageFlagBits::eSampled);
    m_gatheredNoise = resources.CreateTexture(noiseDesc);
    gather.BindStorageImage("probeNoise", m_gatheredNoise, RDGContentGuarantee::eFullWrite);
    const glm::uvec2 extent = (m_extent + glm::uvec2(ZEN_SCREEN_PROBE_SPACING - 1u)) / ZEN_SCREEN_PROBE_SPACING;
    graph.AddComputePass(std::move(gather)).RecordPassCommands([extent](RDGPassCmdEncoder& encoder) {
        encoder.Dispatch(extent.x, extent.y, 1);
    });
    m_gatheredDiffuse[0] = m_output[0];
    m_gatheredDiffuse[1] = m_output[1];
}

void ScreenProbeGI::RecordSpecularGather(RenderGraph&           graph,
                                         VoxelGIRenderer&       voxelGI,
                                         RenderScene&           scene,
                                         const HybridReceivers& receiver,
                                         const GlossyLighting&  glossy,
                                         RDGBuffer              filteredSpecular,
                                         RDGBuffer              specTileArgs,
                                         RDGBuffer              specRoughTiles,
                                         RDGBuffer              specGlossyTiles)
{
    RDGResourceManager& resources         = *graph.GetResourceManager();
    const bool          sources           = m_uniforms.residualEnvironment != 0u;
    const bool          reflectionHistory = m_pixelHistory[0].reflectionColor != nullptr;
    const bool          useTileList       = (m_uniforms.gatherFlags & 8u) != 0u;
    m_output[2]                           = CreateSignalImage(resources, "probeSpecular");
    const uint32_t   passCount            = useTileList ? 2u : 1u;
    const glm::uvec2 groups               = (m_extent + glm::uvec2(7u)) / 8u;
    for (uint32_t passIndex = 0u; passIndex < passCount; ++passIndex)
    {
        const bool                roughPass = useTileList && passIndex == 0u;
        const RDGContentGuarantee writeGuarantee =
            passIndex == 0u ? RDGContentGuarantee::eFullWrite : RDGContentGuarantee::eNone;
        RDGComputePassDesc gather;
        if (useTileList)
        {
            gather.SetShaderProgramName(NameID(
                fmt::format("ScreenProbeGatherHistory{}{}", sources ? "Sources" : "", roughPass ? "RoughSP" : "TilesSP")));
            gather.SetPassTag(roughPass ? "ScreenProbeGatherSpecularRough" : "ScreenProbeGatherSpecularGlossy");
        }
        else
        {
            gather.SetShaderProgramName(
                NameID(fmt::format("ScreenProbeGather{}{}SP", reflectionHistory ? "History" : "", sources ? "Sources" : "")));
            gather.SetPassTag("ScreenProbeGatherSpecular");
        }
        Bind(gather, receiver);
        voxelGI.BindLightingInputs(gather, true);
        gather.BindValue("uSceneData", scene.GetIndirectSceneUniformData(), sizeof(SceneUniformData));
        gather.BindSampledTexture("receiverAlbedo", receiver.sampler, receiver.surfaces.albedo);
        m_glossy.BindGather(gather, glossy, roughPass);
        gather.BindStorageBuffer("FilteredScreenProbeSpecular", filteredSpecular);
        gather.BindSampledTexture("probeSupportTex", receiver.sampler,
                                  (m_uniforms.gatherFlags & 1u) != 0u ? m_gatheredDiffuse[0] : m_gatheredNoise);
        if (sources)
        {
            gather.BindStorageBuffer("ScreenProbeSourceLights", m_sourceLights);
            gather.BindSampledTexture("probeSourceVisibility", receiver.sampler, m_sourceVisibility);
            voxelGI.BindSecondaryBRDF(gather);
        }
        if (reflectionHistory)
        {
            const uint32_t          side     = m_current & 1u;
            const PixelHistorySide& current  = m_pixelHistory[side];
            const PixelHistorySide& previous = m_pixelHistory[1u - side];
            const bool              valid    = (m_uniforms.gatherFlags & 2u) != 0u;
            gather.BindValue("uScreenProbeHistory", BuildGBufferUniformData(receiver.uniforms.previousProjectionView));
            if (valid)
            {
                gather.BindSampledTexture("previousGuide", receiver.sampler, resources.ImportTexture(previous.guide));
                gather.BindSampledTexture("previousReflectionColor", m_linearSampler,
                                          resources.ImportTexture(previous.reflectionColor));
                gather.BindSampledTexture("previousReflectionMeta", receiver.sampler,
                                          resources.ImportTexture(previous.reflectionMeta));
            }
            else
            {
                gather.BindSampledTexture("previousGuide", receiver.sampler, receiver.surfaces.receiver);
                gather.BindSampledTexture("previousReflectionColor", m_linearSampler, m_gatheredDiffuse[0]);
                gather.BindSampledTexture("previousReflectionMeta", receiver.sampler, receiver.surfaces.receiver);
            }
            gather.BindStorageImage("currentReflectionColor", resources.ImportTexture(current.reflectionColor), writeGuarantee);
            gather.BindStorageImage("currentReflectionMeta", resources.ImportTexture(current.reflectionMeta), writeGuarantee);
        }
        gather.BindStorageImage("probeSpecular", m_output[2], writeGuarantee);
        if (useTileList)
        {
            gather.BindStorageBuffer("ScreenProbeSpecTileArgs", specTileArgs);
            gather.BindStorageBuffer("ScreenProbeSpecTiles", roughPass ? specRoughTiles : specGlossyTiles,
                                     RDGContentGuarantee::eConsumeProducedElements);
            gather.UseIndirectBuffer(specTileArgs);
            const uint32_t argsOffset = roughPass ? 0u : uint32_t(sizeof(glm::uvec4));
            graph.AddComputePass(std::move(gather)).RecordPassCommands([specTileArgs, argsOffset](RDGPassCmdEncoder& encoder) {
                encoder.DispatchIndirect(specTileArgs, argsOffset);
            });
        }
        else
        {
            graph.AddComputePass(std::move(gather)).RecordPassCommands([groups](RDGPassCmdEncoder& encoder) {
                encoder.Dispatch(groups.x, groups.y, 1);
            });
        }
    }
}

// A transient image of this frame's extent for one of the sky, bounce and specular signals.
RDGTexture ScreenProbeGI::CreateSignalImage(RDGResourceManager& resources, const char* name) const
{
    RDGTextureDesc texture;
    texture.name                = name;
    texture.texFormat.dimension = TextureDimension::e2D;
    texture.texFormat.width     = m_extent.x;
    texture.texFormat.height    = m_extent.y;
    texture.texFormat.depth     = 1;
    texture.texFormat.format    = DataFormat::eR16G16B16A16SFloat;
    texture.usageFlags.SetFlags(RHITextureUsageFlagBits::eStorage, RHITextureUsageFlagBits::eSampled);
    return resources.CreateTexture(texture);
}

} // namespace zen::rc
