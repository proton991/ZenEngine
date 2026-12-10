#include "Math/Math.h"
#include "Utils/Errors.h"
#include "Graphics/RenderCore/V2/Renderer/ScreenProbeGI.h"
#include "Graphics/RenderCore/V2/Renderer/HybridGIRenderer.h"
#include "Graphics/RenderCore/V2/RenderDevice.h"
#include "Graphics/RenderCore/V2/RenderScene.h"
#include "Graphics/RenderCore/V2/VoxelResourcePlanning.h"
#include "Graphics/Shared/EnvironmentSampling.h"

namespace zen::rc
{
static uint64_t ProbeTraceBytesPerProbe(bool useSpecular)
{
    return ZEN_SCREEN_PROBE_RAYS * 8u * sizeof(float)
         + (useSpecular ? ZEN_SCREEN_PROBE_SPECULAR_RAYS * 6u * sizeof(float) : 0u);
}

static uint32_t HitBatchesPerProbe(bool useSpecular)
{
    return useSpecular ? ZEN_SCREEN_PROBE_MAX_BATCHES : ZEN_SCREEN_PROBE_DIFFUSE_BATCHES;
}

ScreenProbeGI::ScreenProbeGI(RenderDevice* device) : m_device(device), m_glossy(device) {}
ScreenProbeGI::~ScreenProbeGI()
{
    Destroy();
}

void ScreenProbeGI::DestroyPixelHistory()
{
    for (PixelHistorySide& side : m_pixelHistory)
    {
        for (RHITexture*& signal : side.diffuse)
        {
            m_device->DestroyTexture(signal);
            signal = nullptr;
        }
        m_device->DestroyTexture(side.guide);
        m_device->DestroyTexture(side.reflectionColor);
        m_device->DestroyTexture(side.reflectionMeta);
        side.guide           = nullptr;
        side.reflectionColor = nullptr;
        side.reflectionMeta  = nullptr;
    }
}

void ScreenProbeGI::Destroy()
{
    m_glossy.Destroy();
    DestroyPixelHistory();
    m_linearSampler         = nullptr;
    m_gatheredNoise         = {};
    m_pixelHistoryRequested = false;
    for (uint32_t side = 0; side < ZEN_SCREEN_PROBE_HISTORY_FRAMES; ++side)
    {
        m_device->DestroyBuffer(m_probes[side]);
        m_device->DestroyBuffer(m_lighting[side]);
        m_device->DestroyBuffer(m_specular[side]);
        m_device->DestroyBuffer(m_cdf[side]);
        m_probes[side]   = nullptr;
        m_lighting[side] = nullptr;
        m_specular[side] = nullptr;
        m_cdf[side]      = nullptr;
    }
    m_device->DestroyBuffer(m_activeProbeReset);
    m_activeProbeReset     = nullptr;
    m_useSpecular          = false;
    m_extent               = glm::uvec2(0);
    m_uniforms.grid        = glm::uvec4(0);
    m_uniforms.gatherFlags = 0;
    m_sourceVisibility     = {};
    m_sourceLights         = {};
    m_recordedResidual     = false;
    m_needsClear           = true;
    m_validHistory         = 0;
    m_current              = 0;
    m_recorded             = false;
}

bool ScreenProbeGI::AllocatePixelHistory(glm::uvec2 extent, bool useSpecular)
{
    TextureFormat format;
    format.dimension = TextureDimension::e2D;
    format.width     = extent.x;
    format.height    = extent.y;
    format.depth     = 1;
    format.format    = DataFormat::eR16G16B16A16SFloat;
    TextureFormat uint4Format = format;
    uint4Format.format        = DataFormat::eR32G32B32A32UInt;
    bool ready                = true;
    for (PixelHistorySide& side : m_pixelHistory)
    {
        if (ready)
        {
            side.diffuse[0] = m_device->CreateTextureStorage(format, {}, "ScreenProbeHistorySky");
            side.diffuse[1] = m_device->CreateTextureStorage(format, {}, "ScreenProbeHistoryBounce");
            side.guide      = m_device->CreateTextureStorage(uint4Format, {}, "ScreenProbeHistoryGuide");
            ready           = side.diffuse[0] != nullptr && side.diffuse[1] != nullptr && side.guide != nullptr;
        }
    }
    if (ready && useSpecular)
    {
        TextureFormat uint2Format = format;
        uint2Format.format        = DataFormat::eR32G32UInt;
        bool allocated            = true;
        for (PixelHistorySide& side : m_pixelHistory)
        {
            if (allocated)
            {
                side.reflectionColor = m_device->CreateTextureStorage(format, {}, "ScreenProbeReflectionColor");
                side.reflectionMeta  = m_device->CreateTextureStorage(uint2Format, {}, "ScreenProbeReflectionMeta");
                allocated            = side.reflectionColor != nullptr && side.reflectionMeta != nullptr;
            }
        }
        if (!allocated)
        {
            for (PixelHistorySide& side : m_pixelHistory)
            {
                m_device->DestroyTexture(side.reflectionColor);
                m_device->DestroyTexture(side.reflectionMeta);
                side.reflectionColor = nullptr;
                side.reflectionMeta  = nullptr;
            }
            LOGW("Screen-probe reflection history unavailable at {}x{}", extent.x, extent.y);
        }
    }
    return ready;
}

bool ScreenProbeGI::Prepare(glm::uvec2 extent, bool useSpecular, bool hardwareTracing, bool temporal)
{
    const uint32_t proposalStride = ZEN_SCREEN_PROBE_PROPOSAL_WORDS;
    const uint32_t lightingStride = ZEN_SCREEN_PROBE_LIGHTING_VECTORS;
    // Spend the diffuse-only memory headroom on uncovered surfaces within each base tile.
    const uint32_t    spacing       = ZEN_SCREEN_PROBE_SPACING;
    const uint32_t    adaptiveTiles = useSpecular ? ZEN_SCREEN_PROBE_ADAPTIVE_TILES : 1u;
    const glm::uvec2  tiles         = (extent + glm::uvec2(spacing - 1u)) / spacing;
    const uint64_t    base          = uint64_t(tiles.x) * tiles.y;
    const uint64_t    count         = base + (base + adaptiveTiles - 1u) / adaptiveTiles;
    const RHIGPUInfo& info          = m_device->GetGPUInfo();
    const uint64_t    hitBytes      = hardwareTracing ? HitBatchesPerProbe(useSpecular) * ZEN_SCREEN_PROBE_RAYS
                                                            * ZEN_SCREEN_PROBE_HIT_WORDS * sizeof(uint32_t)
                                                      : 0;
    const uint64_t    bytesPerProbe = std::max(ProbeTraceBytesPerProbe(useSpecular && !hardwareTracing), hitBytes);
    uint64_t          guideBytes    = 0;
    const bool        pixelHistory  = temporal
                                   && ValidateGIStorageBuffer(uint64_t(extent.x) * extent.y, kPixelGuideBytes, info, guideBytes)
                                          == GIResourceStatus::eSuccess;
    bool ready = count != 0 && count <= uint64_t(info.maxComputeWorkGroupCount[0]) * info.maxComputeWorkGroupCount[1]
              && (base + 63u) / 64u <= uint64_t(info.maxComputeWorkGroupCount[0])
              && count <= info.maxStorageBufferRange / bytesPerProbe;
    if (ready
        && (m_extent != extent || m_useSpecular != useSpecular || m_uniforms.layoutInfo.x != lightingStride
            || m_uniforms.layoutInfo.z != proposalStride || pixelHistory != m_pixelHistoryRequested))
    {
        Destroy();
        for (uint32_t side = 0; side < ZEN_SCREEN_PROBE_HISTORY_FRAMES && ready; ++side)
        {
            m_probes[side] = m_device->CreateStorageBuffer(uint32_t(count * 48u), nullptr, "ScreenProbes");
            m_lighting[side] =
                m_device->CreateStorageBuffer(uint32_t(count * lightingStride * sizeof(Vec4)), nullptr, "ScreenProbeLighting");
            if (useSpecular)
            {
                m_specular[side] = m_device->CreateStorageBuffer(uint32_t(count * ZEN_SCREEN_PROBE_ATLAS_CELLS * 8u), nullptr,
                                                                 "ScreenProbeSpecular");
            }
            m_cdf[side] =
                m_device->CreateStorageBuffer(uint32_t(count * proposalStride * sizeof(uint32_t)), nullptr, "ScreenProbeCDF");
            ready = m_probes[side] != nullptr && m_lighting[side] != nullptr && (!useSpecular || m_specular[side] != nullptr)
                 && m_cdf[side] != nullptr;
        }
        if (ready && useSpecular)
        {
            ready = m_glossy.Prepare(extent);
        }
        // The pixel history only reduces motion noise. Without memory for it, the probes still gather.
        if (ready && pixelHistory && !AllocatePixelHistory(extent, useSpecular))
        {
            DestroyPixelHistory();
            LOGW("Screen-probe pixel history unavailable at {}x{}; gathering without it", extent.x, extent.y);
        }
        if (ready && m_linearSampler == nullptr)
        {
            RHISamplerCreateInfo linearInfo = RHISamplerCreateInfo::CreateLinearRepeat();
            linearInfo.repeatU              = RHISamplerRepeatMode::eClampToEdge;
            linearInfo.repeatV              = RHISamplerRepeatMode::eClampToEdge;
            m_linearSampler                 = m_device->CreateSampler(linearInfo);
            ready                           = m_linearSampler != nullptr;
        }
        if (ready && m_activeProbeReset == nullptr)
        {
            const glm::uvec4 initialArgs[4] = {
                glm::uvec4(0u, 1u, 1u, 0u),
                glm::uvec4(0u, 1u, 1u, 0u),
                glm::uvec4(0u, 1u, 1u, 0u),
                glm::uvec4(uint32_t(ZEN_SCREEN_PROBE_RAYS), 0u, 1u, 0u),
            };
            RHIBufferCreateInfo resetInfo{};
            resetInfo.size         = sizeof(initialArgs);
            resetInfo.tag          = "ScreenProbeActiveReset";
            resetInfo.allocateType = RHIBufferAllocateType::eGPU;
            resetInfo.usageFlags.SetFlags(RHIBufferUsageFlagBits::eTransferSrcBuffer,
                                          RHIBufferUsageFlagBits::eTransferDstBuffer);
            m_activeProbeReset = m_device->CreateBuffer(resetInfo);
            ready              = m_activeProbeReset != nullptr
                              && m_device->UpdateBuffer(m_activeProbeReset, sizeof(initialArgs),
                                                        reinterpret_cast<const uint8_t*>(initialArgs));
        }
        if (ready)
        {
            m_pixelHistoryRequested  = pixelHistory;
            m_uniforms.layoutInfo    = glm::uvec4(lightingStride, 0, proposalStride, 0);
            m_useSpecular            = useSpecular;
            m_extent                 = extent;
            m_uniforms.grid          = glm::uvec4(tiles, uint32_t(base), uint32_t(count));
            m_uniforms.spacing       = spacing;
            m_uniforms.adaptiveTiles = adaptiveTiles;
        }
    }
    if (!ready)
    {
        Destroy();
        LOGE("Unable to allocate screen probes for {}x{}", extent.x, extent.y);
    }
    return ready;
}

void ScreenProbeGI::Bind(RDGPassDescBase&           pass,
                         const HybridGIUniformData& receiver,
                         RHISampler*                sampler,
                         RDGContentGuarantee        probes) const
{
    BindHybridReceiverGuides(pass, sampler, receiver);
    pass.BindValue("uScreenProbeData", m_uniforms);
    RHIBuffer* previousProbes[ZEN_SCREEN_PROBE_HISTORY_FRAMES - 1];
    RHIBuffer* previousLighting[ZEN_SCREEN_PROBE_HISTORY_FRAMES - 1];
    for (uint32_t history = 0; history < ZEN_SCREEN_PROBE_HISTORY_FRAMES - 1; ++history)
    {
        const uint32_t side = (m_current + ZEN_SCREEN_PROBE_HISTORY_FRAMES - 1u - history) % ZEN_SCREEN_PROBE_HISTORY_FRAMES;
        previousProbes[history]   = m_probes[side];
        previousLighting[history] = m_lighting[side];
    }
    pass.BindStorageBuffer("ScreenProbes", m_probes[m_current], probes);
    pass.BindStorageBuffer("PreviousScreenProbes", MakeVecView(previousProbes));
    pass.BindStorageBuffer("ScreenProbeLighting", m_lighting[m_current]);
    pass.BindStorageBuffer("PreviousScreenProbeLighting", MakeVecView(previousLighting));
}

void ScreenProbeGI::BindHistory(RDGPassDescBase& pass,
                                const char*      currentName,
                                const char*      previousName,
                                RHIBuffer* const (&buffers)[ZEN_SCREEN_PROBE_HISTORY_FRAMES],
                                bool             initialize) const
{
    RHIBuffer* previous[ZEN_SCREEN_PROBE_HISTORY_FRAMES - 1];
    for (uint32_t history = 0; history < ZEN_SCREEN_PROBE_HISTORY_FRAMES - 1; ++history)
    {
        const uint32_t side = (m_current + ZEN_SCREEN_PROBE_HISTORY_FRAMES - 1u - history) % ZEN_SCREEN_PROBE_HISTORY_FRAMES;
        previous[history]   = buffers[side];
    }
    if (currentName != nullptr)
    {
        pass.BindStorageBuffer(currentName, buffers[m_current], RDGContentGuarantee::eFullWrite);
    }
    pass.BindStorageBuffer(previousName, MakeVecView(previous),
                           initialize ? RDGContentGuarantee::eFullWrite : RDGContentGuarantee::eNone);
}

void ScreenProbeGI::Dispatch(RenderGraph& graph, RDGComputePassDesc&& pass, uint32_t groups) const
{
    const uint32_t   width = std::min(groups, 256u);
    const glm::uvec2 extent(width, (groups + width - 1u) / width);
    graph.AddComputePass(std::move(pass)).RecordPassCommands([extent](RDGPassCmdEncoder& encoder) {
        encoder.Dispatch(extent.x, extent.y, 1);
    });
}

void ScreenProbeGI::BindTrace(RDGPassDescBase&           pass,
                              VoxelGIRenderer&           voxelGI,
                              RenderScene&               scene,
                              const WorldRadianceCache&  cache,
                              const HybridGIUniformData& receiver,
                              RHISampler*                sampler,
                              bool                       occluders,
                              bool                       bindConeEnv) const
{
    Bind(pass, receiver, sampler);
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

void ScreenProbeGI::AddTracePass(RDGRayTracingPassDesc&& pass, uint32_t width, uint32_t height) const
{
    SetHybridRayTracingGroups(pass, 2);
    m_device->GetCurrentFrameRDG()
        ->AddRayTracingPass(std::move(pass))
        .RecordPassCommands([width, height](RDGPassCmdEncoder& encoder) { encoder.TraceRays(width, height, 1); });
}

// Resolve visibility once per pixel. The gather and pixel history weight each visible source at the receiver.
void ScreenProbeGI::RecordSources(VoxelGIRenderer&           voxelGI,
                                  RenderScene&               scene,
                                  const HybridGIUniformData& receiver,
                                  RHISampler*                sampler)
{
    RenderGraph&   graph = *m_device->GetCurrentFrameRDG();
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
        pass.SetShaderProgramName(
            NameID(fmt::format("ScreenProbeSources{}{}SP", stage == 0 ? "Coarse" : "", RayTransmissionShaderSuffix(sourceMode))));
        pass.SetPassTag(stage == 0 ? "ScreenProbeSourcesCoarse" : "ScreenProbeSources");
        pass.SetQueuePreference(RDGQueuePreference::ePreferAsyncCompute);
        BindHybridReceiverGuides(pass, sampler, receiver);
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
            pass.BindSampledTexture("coarseSourceVisibility", sampler, coarse);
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

void ScreenProbeGI::RecordPixelHistory(VoxelGIRenderer&           voxelGI,
                                       RenderScene&               scene,
                                       const HybridGIUniformData& receiver,
                                       RHISampler*                sampler,
                                       bool                       reset,
                                       RDGBuffer                  specTileArgs,
                                       RDGBuffer                  specRoughTiles,
                                       RDGBuffer                  specGlossyTiles)
{
    RenderGraph&        graph     = *m_device->GetCurrentFrameRDG();
    RDGResourceManager& resources = *graph.GetResourceManager();
    // Both histories advance with submitted probe frames. The probe ring has an even number of sides.
    const uint32_t          side     = m_current % 2u;
    const PixelHistorySide& current  = m_pixelHistory[side];
    const PixelHistorySide& previous = m_pixelHistory[1u - side];
    HybridGIUniformData     uniforms = receiver;
    // With per-pixel sources the history keeps the residual sky. A history of the other kind restarts.
    m_recordedResidual  = m_uniforms.residualEnvironment != 0u;
    uniforms.sampling.w = !reset && m_validHistory != 0 && m_recordedResidual == m_pixelHistoryResidual ? 1u : 0u;

    RDGComputePassDesc pass;
    pass.SetShaderProgramName(m_recordedResidual ? "ScreenProbeHistorySourcesSP" : "ScreenProbeHistorySP");
    pass.SetPassTag("ScreenProbeHistory");
    Bind(pass, uniforms, sampler);
    voxelGI.BindLightingInputs(pass, false);
    pass.BindValue("uSceneData", scene.GetIndirectSceneUniformData(), sizeof(SceneUniformData));
    pass.BindValue("uScreenProbeHistory", BuildGBufferUniformData(receiver.previousProjectionView));
    pass.BindSampledTexture("probeNoise", sampler, m_gatheredNoise);
    // Use a defined uint 2D texture when no previous frame will be sampled.
    if (uniforms.sampling.w != 0u)
    {
        pass.BindSampledTexture("previousGuide", sampler, resources.ImportTexture(previous.guide));
    }
    else
    {
        pass.BindSampledTexture("previousGuide", sampler, "offscreen_receiver");
    }
    pass.BindStorageImage("outputGuide", resources.ImportTexture(current.guide), RDGContentGuarantee::eFullWrite);
    const char* const inputNames[]    = {"inputSky", "inputBounce"};
    const char* const previousNames[] = {"previousSky", "previousBounce"};
    const char* const outputNames[]   = {"outputSky", "outputBounce"};
    const RDGTexture  older[] = {resources.ImportTexture(previous.diffuse[0]), resources.ImportTexture(previous.diffuse[1])};
    for (uint32_t signal = 0; signal < std::size(inputNames); ++signal)
    {
        const RDGTexture raw = m_gatheredDiffuse[signal];
        pass.BindSampledTexture(inputNames[signal], sampler, raw);
        pass.BindSampledTexture(previousNames[signal], m_linearSampler, uniforms.sampling.w != 0u ? older[signal] : raw);
        m_output[signal] = resources.ImportTexture(current.diffuse[signal]);
        pass.BindStorageImage(outputNames[signal], m_output[signal], RDGContentGuarantee::eFullWrite);
    }
    if (m_recordedResidual)
    {
        const RDGTexture litSky = CreateSignalImage(resources, "probe_lit_sky");
        pass.BindStorageBuffer("ScreenProbeSourceLights", m_sourceLights);
        pass.BindSampledTexture("probeSourceVisibility", sampler, m_sourceVisibility);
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

RDGTexture ScreenProbeGI::RecordLitRawSky(const HybridGIUniformData& receiver, RHISampler* sampler) const
{
    RDGTexture rawSky = m_gatheredDiffuse[0];
    if (m_uniforms.residualEnvironment != 0u && (m_uniforms.gatherFlags & 1u) != 0u && bool(m_sourceLights)
        && bool(m_sourceVisibility))
    {
        RenderGraph&       graph  = *m_device->GetCurrentFrameRDG();
        RDGTexture         litSky = CreateSignalImage(*graph.GetResourceManager(), "probe_lit_raw_sky");
        RDGComputePassDesc compose;
        compose.SetShaderProgramName("ScreenProbeSkySourcesSP");
        compose.SetPassTag("ScreenProbeRawSkySources");
        BindHybridReceiverGuides(compose, sampler, receiver);
        compose.BindStorageBuffer("ScreenProbeSourceLights", m_sourceLights);
        compose.BindSampledTexture("probeSourceVisibility", sampler, m_sourceVisibility);
        compose.BindSampledTexture("residualSky", sampler, rawSky);
        compose.BindStorageImage("outputLitSky", litSky, RDGContentGuarantee::eFullWrite);
        const glm::uvec2 groups = (m_extent + glm::uvec2(7u)) / 8u;
        graph.AddComputePass(std::move(compose)).RecordPassCommands([groups](RDGPassCmdEncoder& encoder) {
            encoder.Dispatch(groups.x, groups.y, 1);
        });
        rawSky = litSky;
    }
    return rawSky;
}

void ScreenProbeGI::RecordDiffuseGather(VoxelGIRenderer&           voxelGI,
                                        RenderScene&               scene,
                                        const HybridGIUniformData& receiver,
                                        RHISampler*                sampler,
                                        RDGBuffer                  filtered)
{
    RenderGraph&        graph          = *m_device->GetCurrentFrameRDG();
    RDGResourceManager& resources      = *graph.GetResourceManager();
    const bool          sources        = m_uniforms.residualEnvironment != 0u;
    const bool          diffuseSources = sources && m_pixelHistory[0].guide == nullptr;
    RDGComputePassDesc  gather;
    gather.SetShaderProgramName(diffuseSources ? "ScreenProbeGatherDiffuseSourcesSP" : "ScreenProbeGatherDiffuseSP");
    gather.SetPassTag("ScreenProbeGather");
    Bind(gather, receiver, sampler);
    voxelGI.BindLightingInputs(gather, false);
    gather.BindValue("uSceneData", scene.GetIndirectSceneUniformData(), sizeof(SceneUniformData));
    gather.BindStorageBuffer("FilteredScreenProbeLighting", filtered);
    if (diffuseSources)
    {
        gather.BindStorageBuffer("ScreenProbeSourceLights", m_sourceLights);
        gather.BindSampledTexture("probeSourceVisibility", sampler, m_sourceVisibility);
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

void ScreenProbeGI::RecordSpecularGather(VoxelGIRenderer&           voxelGI,
                                         RenderScene&               scene,
                                         const HybridGIUniformData& receiver,
                                         RHISampler*                sampler,
                                         RDGBuffer                  filteredSpecular,
                                         RDGBuffer                  specTileArgs,
                                         RDGBuffer                  specRoughTiles,
                                         RDGBuffer                  specGlossyTiles)
{
    RenderGraph&        graph             = *m_device->GetCurrentFrameRDG();
    RDGResourceManager& resources         = *graph.GetResourceManager();
    const bool          sources           = m_uniforms.residualEnvironment != 0u;
    const bool          reflectionHistory = m_pixelHistory[0].reflectionColor != nullptr;
    const bool          useTileList       = (m_uniforms.gatherFlags & 8u) != 0u;
    m_output[2]                           = CreateSignalImage(resources, "probeSpecular");
    const uint32_t      passCount         = useTileList ? 2u : 1u;
    const glm::uvec2    groups            = (m_extent + glm::uvec2(7u)) / 8u;
    for (uint32_t passIndex = 0u; passIndex < passCount; ++passIndex)
    {
        const bool                roughPass      = useTileList && passIndex == 0u;
        const RDGContentGuarantee writeGuarantee = passIndex == 0u ? RDGContentGuarantee::eFullWrite : RDGContentGuarantee::eNone;
        RDGComputePassDesc        gather;
        if (useTileList)
        {
            gather.SetShaderProgramName(
                NameID(fmt::format("ScreenProbeGatherHistory{}{}", sources ? "Sources" : "", roughPass ? "RoughSP" : "TilesSP")));
            gather.SetPassTag(roughPass ? "ScreenProbeGatherSpecularRough" : "ScreenProbeGatherSpecularGlossy");
        }
        else
        {
            gather.SetShaderProgramName(
                NameID(fmt::format("ScreenProbeGather{}{}SP", reflectionHistory ? "History" : "", sources ? "Sources" : "")));
            gather.SetPassTag("ScreenProbeGatherSpecular");
        }
        Bind(gather, receiver, sampler);
        voxelGI.BindLightingInputs(gather, true);
        gather.BindValue("uSceneData", scene.GetIndirectSceneUniformData(), sizeof(SceneUniformData));
        gather.BindSampledTexture("receiverAlbedo", sampler, "offscreen_albedo");
        m_glossy.BindGather(gather, true, roughPass);
        gather.BindStorageBuffer("FilteredScreenProbeSpecular", filteredSpecular);
        gather.BindSampledTexture("probeSupportTex", sampler,
                                  (m_uniforms.gatherFlags & 1u) != 0u ? m_gatheredDiffuse[0] : m_gatheredNoise);
        if (sources)
        {
            gather.BindStorageBuffer("ScreenProbeSourceLights", m_sourceLights);
            gather.BindSampledTexture("probeSourceVisibility", sampler, m_sourceVisibility);
            voxelGI.BindSecondaryBRDF(gather);
        }
        if (reflectionHistory)
        {
            const uint32_t          side     = m_current & 1u;
            const PixelHistorySide& current  = m_pixelHistory[side];
            const PixelHistorySide& previous = m_pixelHistory[1u - side];
            const bool              valid    = (m_uniforms.gatherFlags & 2u) != 0u;
            gather.BindValue("uScreenProbeHistory", BuildGBufferUniformData(receiver.previousProjectionView));
            if (valid)
            {
                gather.BindSampledTexture("previousGuide", sampler, resources.ImportTexture(previous.guide));
                gather.BindSampledTexture("previousReflectionColor", m_linearSampler,
                                          resources.ImportTexture(previous.reflectionColor));
                gather.BindSampledTexture("previousReflectionMeta", sampler, resources.ImportTexture(previous.reflectionMeta));
            }
            else
            {
                gather.BindSampledTexture("previousGuide", sampler, "offscreen_receiver");
                gather.BindSampledTexture("previousReflectionColor", m_linearSampler, m_gatheredDiffuse[0]);
                gather.BindSampledTexture("previousReflectionMeta", sampler, "offscreen_receiver");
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

void ScreenProbeGI::RecordClear(RenderGraph& graph) const
{
    RDGComputePassDesc clear;
    clear.SetShaderProgramName(m_useSpecular ? "ScreenProbeClearSP" : "ScreenProbeClearDiffuseSP");
    clear.SetPassTag("ScreenProbeInitialize");
    clear.BindValue("uScreenProbeData", m_uniforms);
    BindHistory(clear, "ScreenProbes", "PreviousScreenProbes", m_probes, true);
    BindHistory(clear, "ScreenProbeLighting", "PreviousScreenProbeLighting", m_lighting, true);
    BindHistory(clear, "ScreenProbeCDF", "PreviousScreenProbeCDF", m_cdf, true);
    if (m_useSpecular)
    {
        BindHistory(clear, "ScreenProbeSpecular", "PreviousScreenProbeSpecular", m_specular, true);
    }
    Dispatch(graph, std::move(clear), GetProbeCount());
    if (m_useSpecular)
    {
        m_glossy.RecordClear(graph);
    }
}

bool ScreenProbeGI::InitializeHistories()
{
    bool ready = true;
    if (m_needsClear && GetProbeCount() != 0)
    {
        RenderGraph& graph = *m_device->GetCurrentFrameRDG();
        ready              = graph.Begin();
        if (ready)
        {
            RecordClear(graph);
            ready        = graph.End() && m_device->ExecuteRenderGraph(graph);
            m_needsClear = !ready;
        }
    }
    return ready;
}

void ScreenProbeGI::Record(VoxelGIRenderer&           voxelGI,
                           RenderScene&               scene,
                           WorldRadianceCache&        cache,
                           const HybridGIUniformData& receiver,
                           const Mat4&                projectionView,
                           RHISampler*                sampler,
                           bool                       reset,
                           bool                       pixelReset,
                           bool                       skyLight)
{
    RenderGraph&           graph     = *m_device->GetCurrentFrameRDG();
    RDGResourceManager&    resources = *graph.GetResourceManager();
    const VoxelGISettings& settings  = voxelGI.GetSettings();
    const uint32_t         count     = GetProbeCount();
    m_uniforms.projectionView        = projectionView;
    m_projectionViews[m_current]     = projectionView;
    for (uint32_t history = 0; history < ZEN_SCREEN_PROBE_HISTORY_FRAMES - 1; ++history)
    {
        const uint32_t side = (m_current + ZEN_SCREEN_PROBE_HISTORY_FRAMES - 1u - history) % ZEN_SCREEN_PROBE_HISTORY_FRAMES;
        m_uniforms.previousProjectionViews[history] = m_projectionViews[side];
    }
    m_uniforms.control = Vec4(scene.GetVoxelSceneBounds().GetMaxExtent(), reset ? 0 : m_validHistory, settings.temporal ? 1 : 0,
                              settings.filter ? 1 : 0);
    m_uniforms.layoutInfo.y = settings.samplingPhase;
    m_uniforms.layoutInfo.w = settings.anchoredProbeHistoryFrames;
    // Hardware probes leave the environment's compact sources to per-pixel rays (RecordSources).
    const bool                recordedHits = voxelGI.UsesRayTracingPipeline();
    const RayTransmissionMode transmission = recordedHits ? scene.GetRayTransmissionMode() : RayTransmissionMode::Binary;
    m_uniforms.residualEnvironment = recordedHits && skyLight ? 1u : 0u;
    const bool classifySpecTiles =
        m_useSpecular && m_pixelHistory[0].guide != nullptr && m_pixelHistory[0].reflectionColor != nullptr;
    m_uniforms.gatherFlags =
        (m_pixelHistory[0].guide != nullptr ? 1u : 0u) | (m_useSpecular ? 4u : 0u) | (classifySpecTiles ? 8u : 0u);
    const CameraLightSettings& cameraLight = scene.GetCameraLight();
    m_recordedReflectionSources =
        settings.analyticLighting
            ? (scene.GetLights().GetStructureRevision() << 1u) | uint64_t(cameraLight.enabled && cameraLight.intensity > 0.0f)
            : 0u;
    if (m_recordedReflectionSources == m_reflectionSources && !reset && !pixelReset && receiver.reflection.y != 0u
        && m_validHistory != 0 && m_pixelHistory[0].reflectionColor != nullptr
        && (m_uniforms.residualEnvironment != 0u) == m_pixelHistoryResidual)
    {
        m_uniforms.gatherFlags |= 2u;
    }
    m_sourceVisibility                     = {};
    m_sourceLights                         = {};
    m_recordedResidual                     = false;
    const SceneUniformData& lighting       = *reinterpret_cast<const SceneUniformData*>(scene.GetIndirectSceneUniformData());
    m_environmentHistory[m_current] =
        Vec4(lighting.environment.x * lighting.environment.z, lighting.environment.y, float(m_uniforms.residualEnvironment), 0);
    m_orientationHistory[m_current] = lighting.environmentOrientation;
    for (uint32_t age = 0; age < ZEN_SCREEN_PROBE_HISTORY_FRAMES; ++age)
    {
        const uint32_t side         = (m_current + ZEN_SCREEN_PROBE_HISTORY_FRAMES - age) % ZEN_SCREEN_PROBE_HISTORY_FRAMES;
        m_uniforms.environment[age] = m_environmentHistory[side];
        m_uniforms.orientation[age] = m_orientationHistory[side];
    }
    if (m_needsClear)
    {
        RecordClear(graph);
    }
    RDGBufferDesc buffer;
    buffer.usageFlags.SetFlag(RHIBufferUsageFlagBits::eStorageBuffer);
    // Field-traced probes pack their samples here; recorded hits are accumulated by the temporal integration.
    RDGBuffer rays;
    if (!recordedHits)
    {
        buffer.name = "screen_probe_rays";
        buffer.size = uint64_t(count) * ProbeTraceBytesPerProbe(m_useSpecular);
        rays        = resources.CreateBuffer(buffer);
    }
    buffer.name                = "screen_probe_filtered";
    buffer.size                = uint64_t(count) * ZEN_SCREEN_PROBE_FILTER_COEFFICIENTS * sizeof(Vec4);
    const RDGBuffer filtered   = resources.CreateBuffer(buffer);
    buffer.name                = "screen_probe_horizontal";
    buffer.size                = uint64_t(count) * ZEN_SCREEN_PROBE_FILTER_COEFFICIENTS * sizeof(Vec4);
    const RDGBuffer horizontal = resources.CreateBuffer(buffer);

    const uint32_t bits        = m_device->GetGPUInfo().supportBufferInt64Atomics ? 64u : 32u;
    const bool     useIndirectRT = recordedHits && m_device->GetGPUInfo().rayTracing.indirect;
    uint32_t       slotBatches = 0;
    uint32_t       slots       = 0;
    RDGBuffer      hits;
    RDGBuffer      missArgs;
    RDGBuffer      missList;
    RDGBuffer      activeBatches;
    if (recordedHits)
    {
        // Give each scheduled direction its own record from sampling through accumulation.
        slotBatches = HitBatchesPerProbe(m_useSpecular);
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
    if (m_pixelHistory[0].guide != nullptr)
    {
        RDGBufferDesc specArgsDesc;
        specArgsDesc.name = "screen_probe_spec_tile_args";
        specArgsDesc.size = 2u * sizeof(glm::uvec4);
        specArgsDesc.usageFlags.SetFlags(RHIBufferUsageFlagBits::eStorageBuffer, RHIBufferUsageFlagBits::eIndirectBuffer,
                                         RHIBufferUsageFlagBits::eTransferDstBuffer);
        specTileArgs = resources.CreateBuffer(specArgsDesc);
        const glm::uvec2 tileGrid  = (m_extent + glm::uvec2(7u)) / 8u;
        const uint64_t   tileCount = classifySpecTiles ? uint64_t(tileGrid.x) * tileGrid.y : 1u;
        buffer.name                = "screen_probe_spec_rough_tiles";
        buffer.size                = tileCount * sizeof(uint32_t);
        specRoughTiles             = resources.CreateBuffer(buffer);
        buffer.name                = "screen_probe_spec_glossy_tiles";
        buffer.size                = tileCount * sizeof(uint32_t);
        specGlossyTiles            = resources.CreateBuffer(buffer);
    }

    const RDGBuffer resetSource = resources.ImportBuffer(m_activeProbeReset);
    RDGTransferPassCmdRecorder resetPass = graph.AddTransferPass("ScreenProbeResetArgs");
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
    Bind(place, receiver, sampler);
    place.BindStorageBuffer("ScreenProbeActiveArgs", activeArgs);
    place.BindStorageBuffer("ScreenProbeActiveList", activeList, RDGContentGuarantee::eProducedElements);
    Dispatch(graph, std::move(place), (m_uniforms.grid.z + 63u) / 64u);
    // Adaptive support must observe the actual world-anchored base probes.
    // A separate pass makes those writes visible before selecting extra receivers.
    RDGComputePassDesc adaptive;
    adaptive.SetShaderProgramName("ScreenProbeAdaptiveSP");
    adaptive.SetPassTag("ScreenProbeAdaptive");
    Bind(adaptive, receiver, sampler);
    adaptive.BindStorageBuffer("ScreenProbeActiveArgs", activeArgs);
    adaptive.BindStorageBuffer("ScreenProbeActiveList", activeList, RDGContentGuarantee::eProducedElements);
    Dispatch(graph, std::move(adaptive), count - m_uniforms.grid.z);

    RDGComputePassDesc proposal;
    proposal.SetShaderProgramName(recordedHits ? "ScreenProbeProposalHitsSP" : "ScreenProbeProposalSP");
    proposal.SetPassTag("ScreenProbeProposal");
    Bind(proposal, receiver, sampler);
    BindHistory(proposal, "ScreenProbeCDF", "PreviousScreenProbeCDF", m_cdf);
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
        BindTrace(findHits, voxelGI, scene, cache, receiver, sampler);
        findHits.BindStorageBuffer("ScreenProbeHits", hits);
        findHits.BindStorageBuffer("ScreenProbeActiveArgs", activeArgs);
        findHits.BindStorageBuffer("ScreenProbeActiveBatches", activeBatches, RDGContentGuarantee::eConsumeProducedElements);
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
            AddTracePass(std::move(findHits), ZEN_SCREEN_PROBE_RAYS, count * slotBatches);
        }

        RDGComputePassDesc shadeHits;
        shadeHits.SetShaderProgramName(
            NameID(fmt::format("ScreenProbeShadeHits{}{}SP", RayTransmissionShaderSuffix(transmission), bits)));
        shadeHits.SetPassTag("ScreenProbeShadeHits");
        BindTrace(shadeHits, voxelGI, scene, cache, receiver, sampler, false, false);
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
        BindTrace(shadeMiss, voxelGI, scene, cache, receiver, sampler, true);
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
        BindTrace(trace, voxelGI, scene, cache, receiver, sampler);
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
    Bind(integrate, receiver, sampler);
    integrate.BindStorageBuffer("ScreenProbeCDF", m_cdf[m_current]);
    integrate.BindStorageBuffer(recordedHits ? "ScreenProbeHits" : "ScreenProbeRays", recordedHits ? hits : rays);
    integrate.BindStorageBuffer("ScreenProbeActiveArgs", activeArgs);
    integrate.BindStorageBuffer("ScreenProbeActiveList", activeList, RDGContentGuarantee::eConsumeProducedElements);
    integrate.UseIndirectBuffer(activeArgs);
    graph.AddComputePass(std::move(integrate)).RecordPassCommands([activeArgs](RDGPassCmdEncoder& encoder) {
        encoder.DispatchIndirect(activeArgs, sizeof(glm::uvec4));
    });
    // The light the vertical filter's young-probe limit removes from base probes, which the spread pass hands to neighbours.
    buffer.name             = "screen_probe_clipped";
    buffer.size             = uint64_t(m_uniforms.grid.z) * (ZEN_SCREEN_PROBE_FILTER_COEFFICIENTS + 1u) * sizeof(Vec4);
    const RDGBuffer clipped = resources.CreateBuffer(buffer);
    for (uint32_t axis = 0; axis < 2; ++axis)
    {
        RDGComputePassDesc filter;
        filter.SetShaderProgramName(axis == 0 ? "ScreenProbeFilterSP" : "ScreenProbeFilterVerticalSP");
        filter.SetPassTag(axis == 0 ? "ScreenProbeSpatialHorizontal" : "ScreenProbeSpatial");
        Bind(filter, receiver, sampler);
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
    Bind(spread, receiver, sampler);
    spread.BindStorageBuffer("FilteredScreenProbeLighting", filtered);
    spread.BindStorageBuffer("ScreenProbeClipped", clipped);
    spread.UseIndirectBuffer(spreadIndirect);
    graph.AddComputePass(std::move(spread)).RecordPassCommands([spreadIndirect](RDGPassCmdEncoder& encoder) {
        encoder.DispatchIndirect(spreadIndirect, 0);
    });
    if (m_uniforms.residualEnvironment != 0u)
    {
        RecordSources(voxelGI, scene, receiver, sampler);
    }
    RDGBuffer filteredSpecular;
    if (m_useSpecular)
    {
        RDGComputePassDesc specular;
        specular.SetShaderProgramName(recordedHits ? "ScreenProbeSpecularHitsSP" : "ScreenProbeSpecularSP");
        specular.SetPassTag("ScreenProbePrefilter");
        Bind(specular, receiver, sampler);
        specular.BindValue("uSceneData", scene.GetIndirectSceneUniformData(), sizeof(SceneUniformData));
        voxelGI.BindLightingInputs(specular);
        specular.BindStorageBuffer("ScreenProbeCDF", m_cdf[m_current]);
        BindHistory(specular, "ScreenProbeSpecular", "PreviousScreenProbeSpecular", m_specular);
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
        Bind(specularFilter, receiver, sampler);
        specularFilter.BindStorageBuffer("ScreenProbeSpecular", m_specular[m_current]);
        specularFilter.BindStorageBuffer("FilteredScreenProbeSpecular", filteredSpecular, RDGContentGuarantee::eFullWrite);
        specularFilter.BindStorageBuffer("ScreenProbeActiveArgs", activeArgs);
        specularFilter.BindStorageBuffer("ScreenProbeActiveList", activeList, RDGContentGuarantee::eConsumeProducedElements);
        specularFilter.UseIndirectBuffer(activeArgs);
        graph.AddComputePass(std::move(specularFilter)).RecordPassCommands([activeArgs](RDGPassCmdEncoder& encoder) {
            encoder.DispatchIndirect(activeArgs, 0u);
        });

        // Compact environment sources are integrated analytically per pixel by ScreenProbeSources,
        // matching the diffuse and rough-specular probe paths and keeping HDR suns out of the sparse
        // rough glossy rays. Mirror receivers (< 0.08 roughness) still trace the full sky.
        const bool glossyResidual = m_uniforms.residualEnvironment != 0u;
        m_glossy.Record(voxelGI, scene, cache, receiver, sampler, reset, glossyResidual,
                        m_pixelHistory[0].reflectionColor != nullptr, m_sourceLights);
    }
    RecordDiffuseGather(voxelGI, scene, receiver, sampler, filtered);
    if (m_pixelHistory[0].guide != nullptr)
    {
        RecordPixelHistory(voxelGI, scene, receiver, sampler, reset || pixelReset, specTileArgs, specRoughTiles, specGlossyTiles);
    }
    if (m_useSpecular)
    {
        RecordSpecularGather(voxelGI, scene, receiver, sampler, filteredSpecular, specTileArgs, specRoughTiles, specGlossyTiles);
    }
    if (m_useSpecular)
    {
        m_glossy.RecordTrace(voxelGI, scene, cache, receiver, sampler, {}, m_output[2]);
    }
    m_recorded = true;
}

void ScreenProbeGI::OnRenderGraphExecuted(RenderFrameResult result)
{
    if (m_useSpecular)
    {
        m_glossy.OnRenderGraphExecuted(result);
    }
    if (m_recorded && result == RenderFrameResult::eSubmitted)
    {
        m_validHistory         = std::min(uint32_t(m_uniforms.control.y) + 1u, uint32_t(ZEN_SCREEN_PROBE_HISTORY_FRAMES - 1));
        m_pixelHistoryResidual = m_recordedResidual;
        m_reflectionSources    = m_recordedReflectionSources;
        m_needsClear           = false;
        m_current              = (m_current + 1u) % ZEN_SCREEN_PROBE_HISTORY_FRAMES;
    }
    else if (result != RenderFrameResult::eDeclined && result != RenderFrameResult::eSubmitted)
    {
        Destroy();
    }
    m_recorded = false;
}
} // namespace zen::rc
