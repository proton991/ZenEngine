#include "GIFeatures.h"
#include "Graphics/RenderCore/V2/Renderer/HybridGIRenderer.h"
#include "Graphics/RenderCore/V2/RenderDevice.h"
#include "Graphics/RenderCore/V2/RenderScene.h"
#include "Graphics/Shared/EnvironmentSampling.h"

namespace zen::rc
{
RenderFeatureType ScreenProbeFeature::Type()
{
    return MakeSceneFeature<ScreenProbeFeature>("ScreenProbe", {RenderPort::Host<GIGather>("gather")},
                                                {RenderPort::Host<ScreenProbeLighting>("probes")});
}

bool ScreenProbeFeature::Build(RenderBuild& build)
{
    const GIGather* gather = build.Input<GIGather>("gather");
    if (gather)
    {
        probes = Record(build.Graph(), *gather);
    }
    return gather && build.Output("probes", probes);
}

ScreenProbeLighting ScreenProbeFeature::Record(RenderGraph& graph, const GIGather& gather)
{
    ScreenProbeLighting result;
    if (gather.probes)
    {
        ScreenProbeGI&            history            = *gather.probes;
        HybridGIRenderer&         hybrid             = *gather.hybrid;
        VoxelGIRenderer&          voxelGI            = *gather.radiance.gi;
        RenderScene&              scene              = *hybrid.m_scene;
        const WorldRadianceCache& cache              = hybrid.m_worldCache;
        const HybridReceivers     receiver           = hybrid.Receivers();
        const Mat4&               projectionView     = hybrid.m_recordedProjectionView;
        const bool                reset              = gather.probeReset;
        const bool                pixelReset         = gather.pixelReset;
        const bool                skyLight           = gather.skyLight;
        RDGResourceManager&       resources          = *graph.GetResourceManager();
        const VoxelGISettings&    settings           = voxelGI.GetSettings();
        const uint32_t            count              = history.GetProbeCount();
        history.m_uniforms.projectionView            = projectionView;
        history.m_projectionViews[history.m_current] = projectionView;
        for (uint32_t age = 0; age < ZEN_SCREEN_PROBE_HISTORY_FRAMES - 1; ++age)
        {
            const uint32_t side =
                (history.m_current + ZEN_SCREEN_PROBE_HISTORY_FRAMES - 1u - age) % ZEN_SCREEN_PROBE_HISTORY_FRAMES;
            history.m_uniforms.previousProjectionViews[age] = history.m_projectionViews[side];
        }
        history.m_uniforms.control      = Vec4(scene.GetVoxelSceneBounds().GetMaxExtent(), reset ? 0 : history.m_validHistory,
                                               settings.temporal ? 1 : 0, settings.filter ? 1 : 0);
        history.m_uniforms.layoutInfo.y = settings.samplingPhase;
        history.m_uniforms.layoutInfo.w = settings.anchoredProbeHistoryFrames;
        // Hardware probes leave the environment's compact sources to per-pixel rays (RecordSources).
        const bool                recordedHits = voxelGI.UsesRayTracingPipeline();
        const RayTransmissionMode transmission = recordedHits ? scene.GetRayTransmissionMode() : RayTransmissionMode::Binary;
        history.m_uniforms.residualEnvironment = recordedHits && skyLight ? 1u : 0u;
        const bool classifySpecTiles           = history.m_useSpecular && history.m_pixelHistory[0].guide != nullptr
                                              && history.m_pixelHistory[0].reflectionColor != nullptr;
        history.m_uniforms.gatherFlags         = (history.m_pixelHistory[0].guide != nullptr ? 1u : 0u)
                                               | (history.m_useSpecular ? 4u : 0u) | (classifySpecTiles ? 8u : 0u);
        const CameraLightSettings& cameraLight = scene.GetCameraLight();
        history.m_recordedReflectionSources    = settings.analyticLighting
                                                   ? (scene.GetLights().GetStructureRevision() << 1u)
                                                         | uint64_t(cameraLight.enabled && cameraLight.intensity > 0.0f)
                                                   : 0u;
        if (history.m_recordedReflectionSources == history.m_reflectionSources && !reset && !pixelReset
            && receiver.uniforms.reflection.y != 0u && history.m_validHistory != 0
            && history.m_pixelHistory[0].reflectionColor != nullptr
            && (history.m_uniforms.residualEnvironment != 0u) == history.m_pixelHistoryResidual)
        {
            history.m_uniforms.gatherFlags |= 2u;
        }
        history.m_sourceVisibility       = {};
        history.m_sourceLights           = {};
        history.m_recordedResidual       = false;
        const SceneUniformData& lighting = *reinterpret_cast<const SceneUniformData*>(scene.GetIndirectSceneUniformData());
        history.m_environmentHistory[history.m_current] =
            Vec4(lighting.environment.x * lighting.environment.z, lighting.environment.y,
                 float(history.m_uniforms.residualEnvironment), 0);
        history.m_orientationHistory[history.m_current] = lighting.environmentOrientation;
        for (uint32_t age = 0; age < ZEN_SCREEN_PROBE_HISTORY_FRAMES; ++age)
        {
            const uint32_t side = (history.m_current + ZEN_SCREEN_PROBE_HISTORY_FRAMES - age) % ZEN_SCREEN_PROBE_HISTORY_FRAMES;
            history.m_uniforms.environment[age] = history.m_environmentHistory[side];
            history.m_uniforms.orientation[age] = history.m_orientationHistory[side];
        }
        if (history.m_needsClear)
        {
            history.RecordClear(graph);
        }
        RDGBufferDesc buffer;
        buffer.usageFlags.SetFlag(RHIBufferUsageFlagBits::eStorageBuffer);
        // Field-traced probes pack their samples here; recorded hits are accumulated by the temporal integration.
        RDGBuffer rays;
        if (!recordedHits)
        {
            buffer.name = "screen_probe_rays";
            buffer.size = uint64_t(count) * ScreenProbeGI::ProbeTraceBytesPerProbe(history.m_useSpecular);
            rays        = resources.CreateBuffer(buffer);
        }
        buffer.name                  = "screen_probe_filtered";
        buffer.size                  = uint64_t(count) * ZEN_SCREEN_PROBE_FILTER_COEFFICIENTS * sizeof(Vec4);
        const RDGBuffer filtered     = resources.CreateBuffer(buffer);
        buffer.name                  = "screen_probe_horizontal";
        buffer.size                  = uint64_t(count) * ZEN_SCREEN_PROBE_FILTER_COEFFICIENTS * sizeof(Vec4);
        const RDGBuffer horizontal   = resources.CreateBuffer(buffer);

        const uint32_t bits          = history.m_device->GetGPUInfo().supportBufferInt64Atomics ? 64u : 32u;
        const bool     useIndirectRT = recordedHits && history.m_device->GetGPUInfo().rayTracing.indirect;
        uint32_t       slotBatches   = 0;
        uint32_t       slots         = 0;
        RDGBuffer      hits;
        RDGBuffer      missArgs;
        RDGBuffer      missList;
        RDGBuffer      activeBatches;
        if (recordedHits)
        {
            // Give each scheduled direction its own record from sampling through accumulation.
            slotBatches = ScreenProbeGI::HitBatchesPerProbe(history.m_useSpecular);
            slots       = count * ZEN_SCREEN_PROBE_RAYS * slotBatches;
            buffer.name = "screen_probe_hits";
            buffer.size = uint64_t(slots) * ZEN_SCREEN_PROBE_HIT_WORDS * sizeof(uint32_t);
            hits        = resources.CreateBuffer(buffer);
            RDGBufferDesc missArgsDesc;
            missArgsDesc.usageFlags.SetFlags(RHIBufferUsageFlagBits::eStorageBuffer, RHIBufferUsageFlagBits::eIndirectBuffer,
                                             RHIBufferUsageFlagBits::eTransferDstBuffer);
            missArgsDesc.name = "screen_probe_miss_args";
            missArgsDesc.size = sizeof(glm::uvec4);
            missArgs          = resources.CreateBuffer(missArgsDesc);
            buffer.name       = "screen_probe_miss_list";
            buffer.size       = uint64_t(slots) * sizeof(uint32_t);
            missList          = resources.CreateBuffer(buffer);
            buffer.name       = "screen_probe_active_batches";
            buffer.size       = uint64_t(count) * slotBatches * sizeof(uint32_t);
            activeBatches     = resources.CreateBuffer(buffer);
        }

        RDGBufferDesc activeArgsDesc;
        activeArgsDesc.name = "screen_probe_active_args";
        activeArgsDesc.size = 4u * sizeof(glm::uvec4);
        activeArgsDesc.usageFlags.SetFlags(RHIBufferUsageFlagBits::eStorageBuffer, RHIBufferUsageFlagBits::eIndirectBuffer,
                                           RHIBufferUsageFlagBits::eTransferDstBuffer);
        if (useIndirectRT)
        {
            activeArgsDesc.usageFlags.SetFlag(RHIBufferUsageFlagBits::eDeviceAddress);
        }
        const RDGBuffer activeArgs = resources.CreateBuffer(activeArgsDesc);
        buffer.name                = "screen_probe_active_list";
        buffer.size                = uint64_t(count) * sizeof(uint32_t);
        const RDGBuffer activeList = resources.CreateBuffer(buffer);

        RDGBufferDesc spreadIndirectDesc;
        spreadIndirectDesc.usageFlags.SetFlags(RHIBufferUsageFlagBits::eStorageBuffer, RHIBufferUsageFlagBits::eIndirectBuffer,
                                               RHIBufferUsageFlagBits::eTransferDstBuffer);
        spreadIndirectDesc.name        = "screen_probe_spread_indirect";
        spreadIndirectDesc.size        = sizeof(glm::uvec4);
        const RDGBuffer spreadIndirect = resources.CreateBuffer(spreadIndirectDesc);

        RDGBuffer specTileArgs;
        RDGBuffer specRoughTiles;
        RDGBuffer specGlossyTiles;
        if (history.m_pixelHistory[0].guide != nullptr)
        {
            RDGBufferDesc specArgsDesc;
            specArgsDesc.name = "screen_probe_spec_tile_args";
            specArgsDesc.size = 2u * sizeof(glm::uvec4);
            specArgsDesc.usageFlags.SetFlags(RHIBufferUsageFlagBits::eStorageBuffer, RHIBufferUsageFlagBits::eIndirectBuffer,
                                             RHIBufferUsageFlagBits::eTransferDstBuffer);
            specTileArgs               = resources.CreateBuffer(specArgsDesc);
            const glm::uvec2 tileGrid  = (history.m_extent + glm::uvec2(7u)) / 8u;
            const uint64_t   tileCount = classifySpecTiles ? uint64_t(tileGrid.x) * tileGrid.y : 1u;
            buffer.name                = "screen_probe_spec_rough_tiles";
            buffer.size                = tileCount * sizeof(uint32_t);
            specRoughTiles             = resources.CreateBuffer(buffer);
            buffer.name                = "screen_probe_spec_glossy_tiles";
            buffer.size                = tileCount * sizeof(uint32_t);
            specGlossyTiles            = resources.CreateBuffer(buffer);
        }

        const RDGBuffer            resetSource = resources.ImportBuffer(history.m_activeProbeReset);
        RDGTransferPassCmdRecorder resetPass   = graph.AddTransferPass("ScreenProbeResetArgs");
        resetPass.CopyBuffer(resetSource, activeArgs, {0, 0, 4u * sizeof(glm::uvec4)})
            .CopyBuffer(resetSource, spreadIndirect, {0, 0, sizeof(glm::uvec4)});
        if (recordedHits)
        {
            resetPass.CopyBuffer(resetSource, missArgs, {0, 0, sizeof(glm::uvec4)});
        }
        if (specTileArgs)
        {
            resetPass.CopyBuffer(resetSource, specTileArgs, {0, 0, 2u * sizeof(glm::uvec4)});
        }

        RDGComputePassDesc place;
        place.SetShaderProgramName("ScreenProbePlaceSP");
        place.SetPassTag("ScreenProbePlacement");
        history.Bind(place, receiver);
        place.BindStorageBuffer("ScreenProbeActiveArgs", activeArgs);
        place.BindStorageBuffer("ScreenProbeActiveList", activeList, RDGContentGuarantee::eProducedElements);
        history.Dispatch(graph, std::move(place), (history.m_uniforms.grid.z + 63u) / 64u);
        // Adaptive support must observe the actual world-anchored base probes.
        // A separate pass makes those writes visible before selecting extra receivers.
        RDGComputePassDesc adaptive;
        adaptive.SetShaderProgramName("ScreenProbeAdaptiveSP");
        adaptive.SetPassTag("ScreenProbeAdaptive");
        history.Bind(adaptive, receiver);
        adaptive.BindStorageBuffer("ScreenProbeActiveArgs", activeArgs);
        adaptive.BindStorageBuffer("ScreenProbeActiveList", activeList, RDGContentGuarantee::eProducedElements);
        history.Dispatch(graph, std::move(adaptive), count - history.m_uniforms.grid.z);

        RDGComputePassDesc proposal;
        proposal.SetShaderProgramName(recordedHits ? "ScreenProbeProposalHitsSP" : "ScreenProbeProposalSP");
        proposal.SetPassTag("ScreenProbeProposal");
        history.Bind(proposal, receiver);
        history.BindHistory(proposal, "ScreenProbeCDF", "PreviousScreenProbeCDF", history.m_cdf);
        proposal.BindValue("uSceneData", scene.GetIndirectSceneUniformData(), sizeof(SceneUniformData));
        proposal.BindStorageBuffer("ScreenProbeActiveArgs", activeArgs);
        proposal.BindStorageBuffer("ScreenProbeActiveList", activeList, RDGContentGuarantee::eConsumeProducedElements);
        proposal.UseIndirectBuffer(activeArgs);
        if (recordedHits)
        {
            voxelGI.BindLightingInputs(proposal);
            voxelGI.BindEnvironmentSamplingInputs(proposal);
            cache.BindLighting(proposal);
            proposal.BindStorageBuffer("ScreenProbeHits", hits, RDGContentGuarantee::eFullWrite);
            proposal.BindStorageBuffer("ScreenProbeActiveBatches", activeBatches, RDGContentGuarantee::eProducedElements);
        }
        graph.AddComputePass(std::move(proposal)).RecordPassCommands([activeArgs](RDGPassCmdEncoder& encoder) {
            encoder.DispatchIndirect(activeArgs, 0u);
        });

        if (recordedHits)
        {
            RDGRayTracingPassDesc findHits;
            findHits.SetShaderProgramName(NameID(fmt::format("ScreenProbeTraceHits{}SP", bits)));
            findHits.SetPassTag("ScreenProbeTraceHits");
            history.BindTrace(findHits, voxelGI, scene, cache, receiver);
            findHits.BindStorageBuffer("ScreenProbeHits", hits);
            findHits.BindStorageBuffer("ScreenProbeActiveArgs", activeArgs);
            findHits.BindStorageBuffer("ScreenProbeActiveBatches", activeBatches,
                                       RDGContentGuarantee::eConsumeProducedElements);
            if (useIndirectRT)
            {
                findHits.UseIndirectBuffer(activeArgs);
                SetHybridRayTracingGroups(findHits, 2);
                graph.AddRayTracingPass(std::move(findHits)).RecordPassCommands([activeArgs](RDGPassCmdEncoder& encoder) {
                    encoder.TraceRaysIndirect(activeArgs, 3u * sizeof(glm::uvec4));
                });
            }
            else
            {
                history.AddTracePass(graph, std::move(findHits), ZEN_SCREEN_PROBE_RAYS, count * slotBatches);
            }

            RDGComputePassDesc shadeHits;
            shadeHits.SetShaderProgramName(
                NameID(fmt::format("ScreenProbeShadeHits{}{}SP", RayTransmissionShaderSuffix(transmission), bits)));
            shadeHits.SetPassTag("ScreenProbeShadeHits");
            history.BindTrace(shadeHits, voxelGI, scene, cache, receiver, false, false);
            voxelGI.BindSecondaryBRDF(shadeHits);
            shadeHits.BindStorageBuffer("ScreenProbeHits", hits);
            shadeHits.BindStorageBuffer("ScreenProbeMissArgs", missArgs);
            shadeHits.BindStorageBuffer("ScreenProbeMissList", missList, RDGContentGuarantee::eProducedElements);
            shadeHits.BindStorageBuffer("ScreenProbeActiveArgs", activeArgs);
            shadeHits.BindStorageBuffer("ScreenProbeActiveList", activeList, RDGContentGuarantee::eConsumeProducedElements);
            shadeHits.UseIndirectBuffer(activeArgs);
            graph.AddComputePass(std::move(shadeHits)).RecordPassCommands([activeArgs](RDGPassCmdEncoder& encoder) {
                encoder.DispatchIndirect(activeArgs, sizeof(glm::uvec4));
            });

            RDGComputePassDesc shadeMiss;
            shadeMiss.SetShaderProgramName(
                NameID(fmt::format("ScreenProbeShadeMiss{}{}SP", RayTransmissionShaderSuffix(transmission), bits)));
            shadeMiss.SetPassTag("ScreenProbeShadeMiss");
            history.BindTrace(shadeMiss, voxelGI, scene, cache, receiver, true);
            voxelGI.BindSecondaryBRDF(shadeMiss);
            shadeMiss.BindStorageBuffer("ScreenProbeHits", hits);
            shadeMiss.BindStorageBuffer("ScreenProbeMissArgs", missArgs);
            shadeMiss.BindStorageBuffer("ScreenProbeMissList", missList, RDGContentGuarantee::eConsumeProducedElements);
            shadeMiss.UseIndirectBuffer(missArgs);
            graph.AddComputePass(std::move(shadeMiss)).RecordPassCommands([missArgs](RDGPassCmdEncoder& encoder) {
                encoder.DispatchIndirect(missArgs, 0);
            });
        }
        else
        {
            RDGComputePassDesc trace;
            trace.SetShaderProgramName(NameID(fmt::format("ScreenProbeTraceField{}SP", bits)));
            trace.SetPassTag("ScreenProbeTrace");
            history.BindTrace(trace, voxelGI, scene, cache, receiver);
            trace.BindStorageBuffer("ScreenProbeRays", rays, RDGContentGuarantee::eFullWrite);
            trace.BindStorageBuffer("ScreenProbeActiveArgs", activeArgs);
            trace.BindStorageBuffer("ScreenProbeActiveList", activeList, RDGContentGuarantee::eConsumeProducedElements);
            trace.UseIndirectBuffer(activeArgs);
            graph.AddComputePass(std::move(trace)).RecordPassCommands([activeArgs](RDGPassCmdEncoder& encoder) {
                encoder.DispatchIndirect(activeArgs, 0u);
            });
        }
        RDGComputePassDesc integrate;
        integrate.SetShaderProgramName(recordedHits ? "ScreenProbeIntegrateHitsSP" : "ScreenProbeIntegrateSP");
        integrate.SetPassTag("ScreenProbeTemporal");
        history.Bind(integrate, receiver);
        integrate.BindStorageBuffer("ScreenProbeCDF", history.m_cdf[history.m_current]);
        integrate.BindStorageBuffer(recordedHits ? "ScreenProbeHits" : "ScreenProbeRays", recordedHits ? hits : rays);
        integrate.BindStorageBuffer("ScreenProbeActiveArgs", activeArgs);
        integrate.BindStorageBuffer("ScreenProbeActiveList", activeList, RDGContentGuarantee::eConsumeProducedElements);
        integrate.UseIndirectBuffer(activeArgs);
        graph.AddComputePass(std::move(integrate)).RecordPassCommands([activeArgs](RDGPassCmdEncoder& encoder) {
            encoder.DispatchIndirect(activeArgs, sizeof(glm::uvec4));
        });
        // The light the vertical filter's young-probe limit removes from base probes, which the spread pass hands to neighbours.
        buffer.name = "screen_probe_clipped";
        buffer.size = uint64_t(history.m_uniforms.grid.z) * (ZEN_SCREEN_PROBE_FILTER_COEFFICIENTS + 1u) * sizeof(Vec4);
        const RDGBuffer clipped = resources.CreateBuffer(buffer);
        for (uint32_t axis = 0; axis < 2; ++axis)
        {
            RDGComputePassDesc filter;
            filter.SetShaderProgramName(axis == 0 ? "ScreenProbeFilterSP" : "ScreenProbeFilterVerticalSP");
            filter.SetPassTag(axis == 0 ? "ScreenProbeSpatialHorizontal" : "ScreenProbeSpatial");
            history.Bind(filter, receiver);
            if (axis == 1)
            {
                filter.BindStorageBuffer("HorizontalScreenProbeLighting", horizontal);
                filter.BindStorageBuffer("ScreenProbeClipped", clipped, RDGContentGuarantee::eFullWrite);
                filter.BindStorageBuffer("ScreenProbeSpreadIndirect", spreadIndirect);
            }
            filter.BindStorageBuffer("FilteredScreenProbeLighting", axis == 0 ? horizontal : filtered,
                                     RDGContentGuarantee::eFullWrite);
            filter.BindStorageBuffer("ScreenProbeActiveArgs", activeArgs);
            filter.BindStorageBuffer("ScreenProbeActiveList", activeList, RDGContentGuarantee::eConsumeProducedElements);
            filter.UseIndirectBuffer(activeArgs);
            graph.AddComputePass(std::move(filter)).RecordPassCommands([activeArgs](RDGPassCmdEncoder& encoder) {
                encoder.DispatchIndirect(activeArgs, 2u * sizeof(glm::uvec4));
            });
        }
        RDGComputePassDesc spread;
        spread.SetShaderProgramName("ScreenProbeSpreadSP");
        spread.SetPassTag("ScreenProbeSpread");
        history.Bind(spread, receiver);
        spread.BindStorageBuffer("FilteredScreenProbeLighting", filtered);
        spread.BindStorageBuffer("ScreenProbeClipped", clipped);
        spread.UseIndirectBuffer(spreadIndirect);
        graph.AddComputePass(std::move(spread)).RecordPassCommands([spreadIndirect](RDGPassCmdEncoder& encoder) {
            encoder.DispatchIndirect(spreadIndirect, 0);
        });
        if (history.m_uniforms.residualEnvironment != 0u)
        {
            history.RecordSources(graph, voxelGI, scene, receiver);
        }
        RDGBuffer filteredSpecular;
        if (history.m_useSpecular)
        {
            RDGComputePassDesc specular;
            specular.SetShaderProgramName(recordedHits ? "ScreenProbeSpecularHitsSP" : "ScreenProbeSpecularSP");
            specular.SetPassTag("ScreenProbePrefilter");
            history.Bind(specular, receiver);
            specular.BindValue("uSceneData", scene.GetIndirectSceneUniformData(), sizeof(SceneUniformData));
            voxelGI.BindLightingInputs(specular);
            specular.BindStorageBuffer("ScreenProbeCDF", history.m_cdf[history.m_current]);
            history.BindHistory(specular, "ScreenProbeSpecular", "PreviousScreenProbeSpecular", history.m_specular);
            specular.BindStorageBuffer(recordedHits ? "ScreenProbeHits" : "ScreenProbeRays", recordedHits ? hits : rays);
            specular.BindStorageBuffer("ScreenProbeActiveArgs", activeArgs);
            specular.BindStorageBuffer("ScreenProbeActiveList", activeList, RDGContentGuarantee::eConsumeProducedElements);
            specular.UseIndirectBuffer(activeArgs);
            graph.AddComputePass(std::move(specular)).RecordPassCommands([activeArgs](RDGPassCmdEncoder& encoder) {
                encoder.DispatchIndirect(activeArgs, 0u);
            });
            buffer.name      = "screen_probe_specular_filtered";
            buffer.size      = uint64_t(count) * ZEN_SCREEN_PROBE_SPECULAR_TEXELS * 8u;
            filteredSpecular = resources.CreateBuffer(buffer);
            RDGComputePassDesc specularFilter;
            specularFilter.SetShaderProgramName("ScreenProbeSpecularFilterSP");
            specularFilter.SetPassTag("ScreenProbeSpecularSpatial");
            history.Bind(specularFilter, receiver);
            specularFilter.BindStorageBuffer("ScreenProbeSpecular", history.m_specular[history.m_current]);
            specularFilter.BindStorageBuffer("FilteredScreenProbeSpecular", filteredSpecular, RDGContentGuarantee::eFullWrite);
            specularFilter.BindStorageBuffer("ScreenProbeActiveArgs", activeArgs);
            specularFilter.BindStorageBuffer("ScreenProbeActiveList", activeList,
                                             RDGContentGuarantee::eConsumeProducedElements);
            specularFilter.UseIndirectBuffer(activeArgs);
            graph.AddComputePass(std::move(specularFilter)).RecordPassCommands([activeArgs](RDGPassCmdEncoder& encoder) {
                encoder.DispatchIndirect(activeArgs, 0u);
            });
        }
        result = {filtered, filteredSpecular, history.m_sourceLights, specTileArgs, specRoughTiles, specGlossyTiles};
    }
    return result;
}
void ScreenProbeGI::BindTrace(RDGPassDescBase&          pass,
                              VoxelGIRenderer&          voxelGI,
                              RenderScene&              scene,
                              const WorldRadianceCache& cache,
                              const HybridReceivers&    receiver,
                              bool                      occluders,
                              bool                      bindConeEnv) const
{
    Bind(pass, receiver);
    cache.Bind(pass);
    pass.BindStorageBuffer("ScreenProbeCDF", m_cdf[m_current]);
    pass.BindValue("uSceneData", scene.GetIndirectSceneUniformData(), sizeof(SceneUniformData));
    if (voxelGI.UsesRayTracingPipeline())
    {
        voxelGI.BindHardwareRayInputs(pass, false, occluders);
        voxelGI.BindLightingInputs(pass, bindConeEnv);
        voxelGI.BindEnvironmentSamplingInputs(pass);
    }
    else
    {
        voxelGI.BindNativeFieldInputs(pass);
        // Probe rays importance-sample the environment in both tiers.
        voxelGI.BindEnvironmentSamplingInputs(pass);
    }
}

void ScreenProbeGI::AddTracePass(RenderGraph& graph, RDGRayTracingPassDesc&& pass, uint32_t width, uint32_t height) const
{
    SetHybridRayTracingGroups(pass, 2);
    graph.AddRayTracingPass(std::move(pass)).RecordPassCommands([width, height](RDGPassCmdEncoder& encoder) {
        encoder.TraceRays(width, height, 1);
    });
}

// Resolve visibility once per pixel. The gather and pixel history weight each visible source at the receiver.
void ScreenProbeGI::RecordSources(RenderGraph&           graph,
                                  VoxelGIRenderer&       voxelGI,
                                  RenderScene&           scene,
                                  const HybridReceivers& receiver)
{
    RDGTextureDesc texture;
    texture.name                = "screen_probe_source_visibility";
    texture.texFormat.dimension = TextureDimension::e2D;
    texture.texFormat.width     = m_extent.x;
    texture.texFormat.height    = m_extent.y;
    texture.texFormat.depth     = 1;
    const bool transmitting     = scene.GetRayTransmissionMode() != RayTransmissionMode::Binary;
    texture.texFormat.format    = transmitting ? DataFormat::eR32G32B32A32UInt : DataFormat::eR32UInt;
    texture.usageFlags.SetFlags(RHITextureUsageFlagBits::eStorage, RHITextureUsageFlagBits::eSampled);
    const RDGTexture sources = graph.GetResourceManager()->CreateTexture(texture);
    // A compact sun seen through small openings dominates sparse probe estimates. Shadow rays
    // resolve it per pixel instead: a coarse grid first, then only where coplanar samples disagree.
    texture.name             = "screen_probe_coarse_sources";
    texture.texFormat.width  = (m_extent.x + ZEN_SCREEN_PROBE_SOURCE_STRIDE - 1u) / ZEN_SCREEN_PROBE_SOURCE_STRIDE;
    texture.texFormat.height = (m_extent.y + ZEN_SCREEN_PROBE_SOURCE_STRIDE - 1u) / ZEN_SCREEN_PROBE_SOURCE_STRIDE;
    const RDGTexture coarse  = graph.GetResourceManager()->CreateTexture(texture);
    RDGBufferDesc    buffer;
    buffer.usageFlags.SetFlags(RHIBufferUsageFlagBits::eStorageBuffer, RHIBufferUsageFlagBits::eIndirectBuffer);
    buffer.name                   = "screen_probe_source_lights";
    buffer.size                   = (2u * ZEN_ENVIRONMENT_MAX_SOURCES + 2u) * sizeof(Vec4);
    const RDGBuffer  lights       = graph.GetResourceManager()->CreateBuffer(buffer);
    const glm::uvec2 coarseGroups = (glm::uvec2(texture.texFormat.width, texture.texFormat.height) + glm::uvec2(7u)) / 8u;
    const glm::uvec2 fineGroups   = (m_extent + glm::uvec2(7u)) / 8u;
    const glm::uvec4 dispatchGroups(coarseGroups, fineGroups);
    // Resolve each source tile's direction, energy, and indirect dispatch extents once.
    RDGComputePassDesc setup;
    setup.SetShaderProgramName("ScreenProbeSourceSetupSP");
    setup.SetPassTag("ScreenProbeSourceSetup");
    setup.BindValue("uSceneData", scene.GetIndirectSceneUniformData(), sizeof(SceneUniformData));
    voxelGI.BindLightingInputs(setup);
    voxelGI.BindEnvironmentSamplingInputs(setup);
    setup.BindStorageBuffer("ScreenProbeSourceLights", lights, RDGContentGuarantee::eFullWrite);
    graph.AddComputePass(std::move(setup)).RecordPassCommands([dispatchGroups](RDGPassCmdEncoder& encoder) {
        encoder.SetPushConstants(dispatchGroups);
        encoder.Dispatch(1, 1, 1);
    });
    const RayTransmissionMode sourceMode = scene.GetRayTransmissionMode();
    for (uint32_t stage = 0; stage < 2; ++stage)
    {
        RDGComputePassDesc pass;
        pass.SetShaderProgramName(NameID(
            fmt::format("ScreenProbeSources{}{}SP", stage == 0 ? "Coarse" : "", RayTransmissionShaderSuffix(sourceMode))));
        pass.SetPassTag(stage == 0 ? "ScreenProbeSourcesCoarse" : "ScreenProbeSources");
        pass.SetQueuePreference(RDGQueuePreference::ePreferAsyncCompute);
        receiver.Bind(pass);
        pass.BindValue("uSceneData", scene.GetIndirectSceneUniformData(), sizeof(SceneUniformData));
        voxelGI.BindHardwareRayInputs(pass, false);
        pass.BindStorageBuffer("ScreenProbeSourceLights", lights);
        pass.UseIndirectBuffer(lights);
        // Zero-source environments dispatch (0, 0, 0) and leave coarse/sources unwritten; GatherProbeSources
        // checks sourceLights[0].w > 0 before reading probeSourceVisibility.
        if (stage == 0)
        {
            pass.BindStorageImage("coarseSourceVisibility", coarse, RDGContentGuarantee::eFullWrite);
        }
        else
        {
            pass.BindSampledTexture("coarseSourceVisibility", receiver.sampler, coarse);
            pass.BindStorageImage("probeSourceVisibility", sources, RDGContentGuarantee::eFullWrite);
        }
        const uint32_t offset = uint32_t((2u * ZEN_ENVIRONMENT_MAX_SOURCES + stage) * sizeof(Vec4));
        graph.AddComputePass(std::move(pass)).RecordPassCommands([lights, offset](RDGPassCmdEncoder& encoder) {
            encoder.DispatchIndirect(lights, offset);
        });
    }
    m_sourceVisibility = sources;
    m_sourceLights     = lights;
}

} // namespace zen::rc
