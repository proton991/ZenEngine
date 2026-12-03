#include "Math/Math.h"
#include "Utils/Errors.h"
#include "Graphics/RenderCore/V2/Renderer/ScreenProbeGI.h"
#include "Graphics/RenderCore/V2/Renderer/HybridGIRenderer.h"
#include "Graphics/RenderCore/V2/RenderDevice.h"
#include "Graphics/RenderCore/V2/RenderScene.h"
#include "Graphics/RenderCore/V2/VoxelResourcePlanning.h"
#include "Graphics/Shared/EnvironmentSampling.h"
#include <cstring>

namespace zen::rc
{
#include "ScreenProbeBlueNoise.inl"
static uint64_t ProbeTraceBytesPerProbe(bool useSpecular)
{
    return ZEN_SCREEN_PROBE_RAYS * 8u * sizeof(float)
         + (useSpecular ? ZEN_SCREEN_PROBE_SPECULAR_RAYS * 6u * sizeof(float) : 0u);
}

static uint32_t HitBatchesPerProbe(bool useSpecular)
{
    return useSpecular ? ZEN_SCREEN_PROBE_MAX_BATCHES : ZEN_SCREEN_PROBE_DIFFUSE_BATCHES;
}

// Lumen's placement jitter (GetScreenTileJitter): the eight-point Hammersley set scaled to the tile, so that the
// eight offsets cover every row and column of an eight-pixel tile once.
static glm::uvec2 ProbeJitterOffset(uint32_t index, uint32_t spacing)
{
    const uint32_t reversed = ((index & 1u) << 2u) | (index & 2u) | ((index & 4u) >> 2u);
    return glm::uvec2(index * spacing / 8u, reversed * spacing / 8u);
}

// The placement word of uScreenProbeData: this frame's offset within each tile, whether probes are re-placed every
// frame, and whether they carry no lighting history. Anchored probes keep the tile centre unless a fixed jitter index
// places the whole grid for a measurement. Bit 18 skips the diffuse spatial filter and bits 20-23 select a gather
// diagnostic (VoxelGISettings::probeSpatialFilter, probeGatherDiagnostic). The junction-drift candidates: bit 19
// filters by projected anchors, bits 24-25 select anchor ownership and bit 26 keeps anchors on a still camera
// (probeFilterAnchors, probeAnchorOwnership, probeStillRecenter). Redraw diagnostics: bits 27-28 select the gather's
// slope correction and bit 29 keeps anchors of another orientation (probeGatherSlope, probeAnchorPersist).
static uint32_t ProbePlacementWord(const VoxelGISettings& settings, uint32_t frame, uint32_t spacing)
{
    const bool       stateless = settings.probePlacement == VoxelGISettings::ProbePlacement::Jittered;
    const bool       jittered  = stateless || settings.probePlacement == VoxelGISettings::ProbePlacement::Reprojected;
    const bool       fixed     = settings.probeJitterIndex < VoxelGISettings::kProbeJitterPerFrame;
    const glm::uvec2 offset    = fixed    ? ProbeJitterOffset(settings.probeJitterIndex, spacing)
                               : jittered ? ProbeJitterOffset(frame % 8u, spacing)
                                          : glm::uvec2(spacing / 2u);
    return offset.x | (offset.y << 8u) | (jittered ? 0x10000u : 0u) | (stateless ? 0x20000u : 0u)
         | (settings.probeSpatialFilter ? 0u : 0x40000u) | (settings.probeFilterAnchors ? 0x80000u : 0u)
         | (settings.probeGatherDiagnostic << 20u) | (static_cast<uint32_t>(settings.probeAnchorOwnership) << 24u)
         | (settings.probeStillRecenter ? 0u : 0x4000000u) | (static_cast<uint32_t>(settings.probeGatherSlope) << 27u)
         | (settings.probeAnchorPersist ? 0x20000000u : 0u);
}

// uScreenProbeData.diagnostics.x: diagnostics of the tap set the gather sees from frame to frame. Bit 0 counts an
// anchor that several probes hold once, bits 1-2 select the adaptive probes, bit 3 keeps a rotation-stable anchor set
// and bits 4-5 filter over anchors in two dimensions, 1 the reference and 2 the fast form (probeGatherDedupe,
// probeAdaptive, probeStableAnchors, probeFilterDirect, probeFilterFast). probeStableGather turns on all of the
// candidate.
static uint32_t ProbeRedrawDiagnostics(const VoxelGISettings& settings)
{
    const bool     bundle = settings.probeStableGather;
    const uint32_t filter = settings.probeFilterDirect ? 1u : settings.probeFilterFast || bundle ? 2u : 0u;
    return (settings.probeGatherDedupe || bundle ? 1u : 0u) | (static_cast<uint32_t>(settings.probeAdaptive) << 1u)
         | (settings.probeStableAnchors || bundle ? 8u : 0u) | (filter << 4u);
}

// uScreenProbeData.diagnostics.z: the frames a new anchor's weight ramps over (probeAnchorRamp, or the bundle's).
static uint32_t ProbeAnchorRampFrames(const VoxelGISettings& settings)
{
    return settings.probeAnchorRamp != 0u || !settings.probeStableGather ? settings.probeAnchorRamp
                                                                         : VoxelGISettings::kProbeStableGatherRamp;
}

// The near-field radius's fixed part as a share of the scene extent: 10 cm in New Sponza's 36 m.
static constexpr float kNearFieldSceneFraction = 1.0f / 360.0f;

// uScreenProbeData.nearField (ProbeNearFieldRadius): the fixed scene length, the on-surface probe spacings, the pixel
// footprint per unit clip depth and the mode. Only recorded hardware hits carry the split.
static Vec4 ProbeNearFieldData(const VoxelGISettings& settings,
                               const Mat4&            projectionView,
                               float                  sceneExtent,
                               uint32_t               height,
                               bool                   recordedHits)
{
    // The projection's second row is the view's up axis scaled by 1 / tan(fov / 2).
    const float    focal     = glm::length(Vec3(projectionView[0][1], projectionView[1][1], projectionView[2][1]));
    const float    footprint = focal > 0.0f && height != 0u ? 2.0f / (focal * float(height)) : 0.0f;
    const uint32_t mode      = recordedHits ? static_cast<uint32_t>(settings.probeNearField) : 0u;
    return Vec4(sceneExtent * kNearFieldSceneFraction, float(settings.nearFieldSpacing), footprint, float(mode));
}

ScreenProbeGI::ScreenProbeGI(RenderDevice* device) : m_device(device), m_glossy(device), m_radiance(device) {}
ScreenProbeGI::~ScreenProbeGI()
{
    Destroy();
}

void ScreenProbeGI::DestroyPixelHistory()
{
    for (PixelHistorySide& side : m_pixelHistory)
    {
        for (RHITexture*& signal : side.signals)
        {
            m_device->DestroyTexture(signal);
            signal = nullptr;
        }
        for (RHITexture*& signal : side.smoothed)
        {
            m_device->DestroyTexture(signal);
            signal = nullptr;
        }
        m_device->DestroyBuffer(side.guide);
        side.guide = nullptr;
    }
}

void ScreenProbeGI::Destroy()
{
    m_radiance.Destroy();
    m_glossy.Destroy();
    DestroyPixelHistory();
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
    m_device->DestroyBuffer(m_churn);
    m_device->DestroyBuffer(m_churnReadback);
    m_churn         = nullptr;
    m_churnReadback = nullptr;
    m_copiedChurn   = false;
    m_readyChurn    = false;
    m_useSpecular   = false;
    m_extent        = glm::uvec2(0);
    m_uniforms.grid = glm::uvec4(0);
    m_needsClear    = true;
    m_validHistory  = 0;
    m_current       = 0;
    m_recorded      = false;
}

bool ScreenProbeGI::AllocatePixelHistory(glm::uvec2 extent, uint32_t guideBytes)
{
    TextureFormat format;
    format.dimension = TextureDimension::e2D;
    format.width     = extent.x;
    format.height    = extent.y;
    format.depth     = 1;
    format.format    = DataFormat::eR16G16B16A16SFloat;
    RHIBufferCreateInfo guide{};
    guide.size         = guideBytes;
    guide.allocateType = RHIBufferAllocateType::eGPU;
    guide.usageFlags.SetFlag(RHIBufferUsageFlagBits::eStorageBuffer);
    guide.tag  = "ScreenProbeHistoryGuide";
    bool ready = true;
    for (PixelHistorySide& side : m_pixelHistory)
    {
        if (ready)
        {
            side.signals[0]  = m_device->CreateTextureStorage(format, {}, "ScreenProbeHistorySky");
            side.signals[1]  = m_device->CreateTextureStorage(format, {}, "ScreenProbeHistoryBounce");
            side.signals[2]  = m_device->CreateTextureStorage(format, {}, "ScreenProbeHistorySpecular");
            side.smoothed[0] = m_device->CreateTextureStorage(format, {}, "ScreenProbeSmoothedSky");
            side.smoothed[1] = m_device->CreateTextureStorage(format, {}, "ScreenProbeSmoothedBounce");
            side.smoothed[2] = m_device->CreateTextureStorage(format, {}, "ScreenProbeSmoothedSpecular");
            side.guide       = m_device->CreateBuffer(guide);
            ready            = side.guide != nullptr;
            for (uint32_t signal = 0; signal < 3u; ++signal)
            {
                ready = ready && side.signals[signal] != nullptr && side.smoothed[signal] != nullptr;
            }
        }
    }
    return ready;
}

bool ScreenProbeGI::Prepare(glm::uvec2 extent, bool useSpecular, bool hardwareTracing, bool temporal, bool refine)
{
    const uint32_t proposalStride = ZEN_SCREEN_PROBE_PROPOSAL_WORDS + (refine ? ZEN_SCREEN_PROBE_REFINEMENT_WORDS : 0u);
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
        if (ready)
        {
            RHIBufferCreateInfo churn{};
            churn.size         = sizeof(ProbeChurnCounts);
            churn.tag          = "ScreenProbeChurnCounts";
            churn.allocateType = RHIBufferAllocateType::eGPU;
            churn.usageFlags.SetFlag(RHIBufferUsageFlagBits::eStorageBuffer);
            churn.usageFlags.SetFlag(RHIBufferUsageFlagBits::eTransferSrcBuffer);
            m_churn = m_device->CreateBuffer(churn);
            ready   = m_churn != nullptr;
        }
        if (ready && useSpecular)
        {
            ready = m_glossy.Prepare(extent);
        }
        // The pixel history only reduces motion noise. Without memory for it, the probes still gather.
        if (ready && pixelHistory && !AllocatePixelHistory(extent, uint32_t(guideBytes)))
        {
            DestroyPixelHistory();
            LOGW("Screen-probe pixel history unavailable at {}x{}; gathering without it", extent.x, extent.y);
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

void ScreenProbeGI::Bind(RDGPassDescBase& pass, const HybridGIUniformData& receiver, RHISampler* sampler) const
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
    pass.BindStorageBuffer("ScreenProbes", m_probes[m_current]);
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
                              RHISampler*                sampler) const
{
    Bind(pass, receiver, sampler);
    cache.Bind(pass);
    pass.BindStorageBuffer("ScreenProbeCDF", m_cdf[m_current]);
    pass.BindValue("uSceneData", scene.GetIndirectSceneUniformData(), sizeof(SceneUniformData));
    if (voxelGI.UsesRayTracingPipeline())
    {
        voxelGI.BindHardwareRayInputs(pass, false);
        voxelGI.BindLightingInputs(pass, true);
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

void ScreenProbeGI::RecordCacheRays(VoxelGIRenderer&           voxelGI,
                                    RenderScene&               scene,
                                    const WorldRadianceCache&  cache,
                                    const HybridGIUniformData& receiver,
                                    RHISampler*                sampler,
                                    uint32_t                   bits)
{
    RenderGraph& graph     = *m_device->GetCurrentFrameRDG();
    RHIBuffer*   arguments = m_radiance.IndirectArgs();
    for (uint32_t chunk = 0; chunk < ZEN_PROBE_CACHE_CHUNKS(m_radiance.Capacity()); ++chunk)
    {
        const uint32_t        offset = 6u * sizeof(uint32_t) * chunk;
        RDGRayTracingPassDesc trace;
        trace.SetShaderProgramName(NameID(fmt::format("ProbeCacheTrace{}SP", bits)));
        trace.SetPassTag("ProbeCacheTrace");
        BindTrace(trace, voxelGI, scene, cache, receiver, sampler);
        m_radiance.BindUpdate(trace, chunk);
        if (m_device->GetGPUInfo().rayTracing.indirect)
        {
            SetHybridRayTracingGroups(trace, 2);
            trace.UseIndirectBuffer(arguments);
            graph.AddRayTracingPass(std::move(trace)).RecordPassCommands([arguments, offset](RDGPassCmdEncoder& encoder) {
                encoder.TraceRaysIndirect(arguments, offset);
            });
        }
        else
        {
            AddTracePass(std::move(trace), 64u, ZEN_PROBE_CACHE_RAYS_PER_CHUNK / 64u);
        }
        const uint32_t computeOffset = offset + 3u * sizeof(uint32_t);
        for (uint32_t stage = 0; stage < 2; ++stage)
        {
            RDGComputePassDesc pass;
            if (stage == 0)
            {
                pass.SetShaderProgramName(NameID(fmt::format("ProbeCacheShade{}SP", bits)));
                pass.SetPassTag("ProbeCacheShade");
                BindTrace(pass, voxelGI, scene, cache, receiver, sampler);
                voxelGI.BindSecondaryBRDF(pass);
            }
            else
            {
                pass.SetShaderProgramName("ProbeCacheIntegrateSP");
                pass.SetPassTag("ProbeCacheIntegrate");
            }
            m_radiance.BindUpdate(pass, chunk, stage != 0);
            pass.UseIndirectBuffer(arguments);
            graph.AddComputePass(std::move(pass)).RecordPassCommands([arguments, computeOffset](RDGPassCmdEncoder& encoder) {
                encoder.DispatchIndirect(arguments, computeOffset);
            });
        }
    }
}

// Resolve visibility once per pixel. The gather weights each visible source at the receiver.
void ScreenProbeGI::RecordSources(RDGComputePassDesc&        gather,
                                  VoxelGIRenderer&           voxelGI,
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
    texture.texFormat.format    = DataFormat::eR32UInt;
    texture.usageFlags.SetFlags(RHITextureUsageFlagBits::eStorage, RHITextureUsageFlagBits::eSampled);
    const RDGTexture sources = graph.GetResourceManager()->CreateTexture(texture);
    // A compact sun seen through small openings dominates sparse probe estimates. Shadow rays
    // resolve it per pixel instead: a coarse grid first, then only where coplanar samples disagree.
    texture.name             = "screen_probe_coarse_sources";
    texture.texFormat.width  = (m_extent.x + ZEN_SCREEN_PROBE_SOURCE_STRIDE - 1u) / ZEN_SCREEN_PROBE_SOURCE_STRIDE;
    texture.texFormat.height = (m_extent.y + ZEN_SCREEN_PROBE_SOURCE_STRIDE - 1u) / ZEN_SCREEN_PROBE_SOURCE_STRIDE;
    const RDGTexture coarse  = graph.GetResourceManager()->CreateTexture(texture);
    RDGBufferDesc    buffer;
    buffer.usageFlags.SetFlag(RHIBufferUsageFlagBits::eStorageBuffer);
    buffer.name            = "screen_probe_source_lights";
    buffer.size            = 2u * ZEN_ENVIRONMENT_MAX_SOURCES * sizeof(Vec4);
    const RDGBuffer lights = graph.GetResourceManager()->CreateBuffer(buffer);
    // Resolve each source tile's direction and energy once, not in every pixel group.
    RDGComputePassDesc setup;
    setup.SetShaderProgramName("ScreenProbeSourceSetupSP");
    setup.SetPassTag("ScreenProbeSourceSetup");
    setup.BindValue("uSceneData", scene.GetIndirectSceneUniformData(), sizeof(SceneUniformData));
    voxelGI.BindLightingInputs(setup);
    voxelGI.BindEnvironmentSamplingInputs(setup);
    setup.BindStorageBuffer("ScreenProbeSourceLights", lights, RDGContentGuarantee::eFullWrite);
    graph.AddComputePass(std::move(setup)).RecordPassCommands([](RDGPassCmdEncoder& encoder) { encoder.Dispatch(1, 1, 1); });
    for (uint32_t stage = 0; stage < 2; ++stage)
    {
        RDGComputePassDesc pass;
        pass.SetShaderProgramName(stage == 0 ? "ScreenProbeSourcesCoarseSP" : "ScreenProbeSourcesSP");
        pass.SetPassTag(stage == 0 ? "ScreenProbeSourcesCoarse" : "ScreenProbeSources");
        BindHybridReceiverGuides(pass, sampler, receiver);
        pass.BindValue("uSceneData", scene.GetIndirectSceneUniformData(), sizeof(SceneUniformData));
        voxelGI.BindHardwareRayInputs(pass, false);
        pass.BindStorageBuffer("ScreenProbeSourceLights", lights);
        if (stage == 0)
        {
            pass.BindStorageImage("coarseSourceVisibility", coarse, RDGContentGuarantee::eFullWrite);
        }
        else
        {
            pass.BindSampledTexture("coarseSourceVisibility", sampler, coarse);
            pass.BindStorageImage("probeSourceVisibility", sources, RDGContentGuarantee::eFullWrite);
        }
        const glm::uvec2 extent = stage == 0 ? glm::uvec2(texture.texFormat.width, texture.texFormat.height) : m_extent;
        const glm::uvec2 groups = (extent + glm::uvec2(7u)) / 8u;
        graph.AddComputePass(std::move(pass)).RecordPassCommands([groups](RDGPassCmdEncoder& encoder) {
            encoder.Dispatch(groups.x, groups.y, 1);
        });
    }
    gather.BindStorageBuffer("ScreenProbeSourceLights", lights);
    gather.BindSampledTexture("probeSourceVisibility", sampler, sources);
    m_sourceVisibility = sources;
    m_sourceLights     = lights;
    if (m_useSpecular)
    {
        voxelGI.BindSecondaryBRDF(gather);
    }
}

void ScreenProbeGI::RecordPixelHistory(VoxelGIRenderer&           voxelGI,
                                       RenderScene&               scene,
                                       const HybridGIUniformData& receiver,
                                       RHISampler*                sampler,
                                       RDGBuffer                  filtered,
                                       bool                       reset)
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
    voxelGI.BindLightingInputs(pass);
    pass.BindValue("uSceneData", scene.GetIndirectSceneUniformData(), sizeof(SceneUniformData));
    pass.BindValue("uScreenProbeHistory", BuildGBufferUniformData(receiver.previousProjectionView));
    pass.BindStorageBuffer("FilteredScreenProbeLighting", filtered);
    // Use defined descriptors when no previous frame will be sampled.
    if (uniforms.sampling.w != 0u)
    {
        pass.BindStorageBuffer("PreviousScreenProbeHistoryGuide", previous.guide);
    }
    else
    {
        pass.BindStorageBuffer("PreviousScreenProbeHistoryGuide", filtered);
    }
    pass.BindStorageBuffer("ScreenProbeHistoryGuide", current.guide, RDGContentGuarantee::eFullWrite);
    // Rough reflections pass through the same history; the uncovered-receiver trace then writes into its output.
    const char* const inputNames[]            = {"inputSky", "inputBounce", "inputSpecular"};
    const char* const previousNames[]         = {"previousSky", "previousBounce", "previousSpecular"};
    const char* const outputNames[]           = {"outputSky", "outputBounce", "outputSpecular"};
    const char* const previousSmoothedNames[] = {"previousSmoothedSky", "previousSmoothedBounce", "previousSmoothedSpecular"};
    const char* const outputSmoothedNames[]   = {"outputSmoothedSky", "outputSmoothedBounce", "outputSmoothedSpecular"};
    const RDGTexture  gathered[]              = {m_gatheredDiffuse[0], m_gatheredDiffuse[1], m_output[2]};
    const RDGTexture  older[] = {resources.ImportTexture(previous.signals[0]), resources.ImportTexture(previous.signals[1]),
                                 resources.ImportTexture(previous.signals[2])};
    const RDGTexture  olderSmoothed[] = {resources.ImportTexture(previous.smoothed[0]),
                                         resources.ImportTexture(previous.smoothed[1]),
                                         resources.ImportTexture(previous.smoothed[2])};
    for (uint32_t signal = 0; signal < std::size(inputNames); ++signal)
    {
        const RDGTexture raw = gathered[signal];
        pass.BindSampledTexture(inputNames[signal], sampler, raw);
        pass.BindSampledTexture(previousNames[signal], sampler, uniforms.sampling.w != 0u ? older[signal] : raw);
        pass.BindStorageImage(outputNames[signal], resources.ImportTexture(current.signals[signal]),
                              RDGContentGuarantee::eFullWrite);
        // The renderer reads the second stage.
        pass.BindSampledTexture(previousSmoothedNames[signal], sampler,
                                uniforms.sampling.w != 0u ? olderSmoothed[signal] : raw);
        m_output[signal] = resources.ImportTexture(current.smoothed[signal]);
        pass.BindStorageImage(outputSmoothedNames[signal], m_output[signal], RDGContentGuarantee::eFullWrite);
    }
    if (m_recordedResidual)
    {
        pass.BindStorageBuffer("ScreenProbeSourceLights", m_sourceLights);
        pass.BindSampledTexture("probeSourceVisibility", sampler, m_sourceVisibility);
    }
    const glm::uvec2 groups = (m_extent + glm::uvec2(ZEN_SCREEN_PROBE_SPACING - 1u)) / ZEN_SCREEN_PROBE_SPACING;
    graph.AddComputePass(std::move(pass)).RecordPassCommands([groups](RDGPassCmdEncoder& encoder) {
        encoder.Dispatch(groups.x, groups.y, 1);
    });
    if (m_recordedResidual)
    {
        // The exact sources return after the blend. The previous side is free until the next frame's history
        // pass overwrites it, so the lit sky needs no texture of its own.
        RDGComputePassDesc compose;
        compose.SetShaderProgramName("ScreenProbeSkySourcesSP");
        compose.SetPassTag("ScreenProbeSkySources");
        BindHybridReceiverGuides(compose, sampler, receiver);
        compose.BindStorageBuffer("ScreenProbeSourceLights", m_sourceLights);
        compose.BindSampledTexture("probeSourceVisibility", sampler, m_sourceVisibility);
        compose.BindSampledTexture("residualSky", sampler, m_output[0]);
        compose.BindStorageImage("outputLitSky", older[0], RDGContentGuarantee::eFullWrite);
        m_output[0]                    = older[0];
        const glm::uvec2 composeGroups = (m_extent + glm::uvec2(7u)) / 8u;
        graph.AddComputePass(std::move(compose)).RecordPassCommands([composeGroups](RDGPassCmdEncoder& encoder) {
            encoder.Dispatch(composeGroups.x, composeGroups.y, 1);
        });
    }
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
    // Hardware probes leave the environment's compact sources to per-pixel rays (RecordSources).
    const bool recordedHits          = voxelGI.UsesRayTracingPipeline();
    m_uniforms.residualEnvironment   = recordedHits && skyLight ? 1u : 0u;
    const SceneUniformData& lighting = *reinterpret_cast<const SceneUniformData*>(scene.GetIndirectSceneUniformData());
    m_environmentHistory[m_current] =
        Vec4(lighting.environment.x * lighting.environment.z, lighting.environment.y, float(m_uniforms.residualEnvironment), 0);
    m_orientationHistory[m_current] = lighting.environmentOrientation;
    for (uint32_t age = 0; age < ZEN_SCREEN_PROBE_HISTORY_FRAMES; ++age)
    {
        const uint32_t side         = (m_current + ZEN_SCREEN_PROBE_HISTORY_FRAMES - age) % ZEN_SCREEN_PROBE_HISTORY_FRAMES;
        m_uniforms.environment[age] = m_environmentHistory[side];
        m_uniforms.orientation[age] = m_orientationHistory[side];
    }
    m_uniforms.layoutInfo.w = recordedHits ? settings.probeSamplingPattern : 0u;
    m_uniforms.placement    = ProbePlacementWord(settings, m_placementFrame, m_uniforms.spacing);
    m_uniforms.nearField    = ProbeNearFieldData(settings, projectionView, m_uniforms.control.x, m_extent.y, recordedHits);
    m_uniforms.diagnostics  = glm::uvec4(ProbeRedrawDiagnostics(settings), m_requestChurn && m_churn != nullptr ? 1u : 0u,
                                         ProbeAnchorRampFrames(settings), 0u);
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
    buffer.size                = uint64_t(count) * (ZEN_SCREEN_PROBE_FILTER_COEFFICIENTS + 1u) * sizeof(Vec4);
    const RDGBuffer filtered   = resources.CreateBuffer(buffer);
    buffer.name                = "screen_probe_horizontal";
    buffer.size                = uint64_t(count) * ZEN_SCREEN_PROBE_FILTER_COEFFICIENTS * sizeof(Vec4);
    const RDGBuffer horizontal = resources.CreateBuffer(buffer);


    RDGComputePassDesc place;
    place.SetShaderProgramName("ScreenProbePlaceSP");
    place.SetPassTag("ScreenProbePlacement");
    Bind(place, receiver, sampler);
    // The base placement clears the churn counters every frame.
    place.BindStorageBuffer("ScreenProbeChurnCounts", m_churn, RDGContentGuarantee::eFullWrite);
    Dispatch(graph, std::move(place), (m_uniforms.grid.z + 63u) / 64u);
    // Adaptive support must observe the actual world-anchored base probes.
    // A separate pass makes those writes visible before selecting extra receivers.
    RDGComputePassDesc adaptive;
    adaptive.SetShaderProgramName("ScreenProbeAdaptiveSP");
    adaptive.SetPassTag("ScreenProbeAdaptive");
    Bind(adaptive, receiver, sampler);
    adaptive.BindStorageBuffer("ScreenProbeChurnCounts", m_churn);
    Dispatch(graph, std::move(adaptive), count - m_uniforms.grid.z);
    const bool cacheRequested = recordedHits && m_useSpecular && settings.temporal && voxelGI.UsesReflections()
                             && settings.probeRadianceCache != VoxelGISettings::ProbeRadianceCache::Off;
    const bool atlasGuide = m_radiance.Prepare(cacheRequested, lighting.viewPos, m_uniforms.control.x / 32.0f,
                                               scene.GetGeometryRevision(), static_cast<uint32_t>(settings.probeRadianceCache));
    const uint32_t bits   = m_device->GetGPUInfo().supportBufferInt64Atomics ? 64u : 32u;
    m_uniforms.layoutInfo.y = (settings.probeCacheMatureMix ? 1u : 0u) | (atlasGuide && settings.probeCacheRefine ? 2u : 0u);
    RDGComputePassDesc proposal;
    proposal.SetShaderProgramName(atlasGuide ? "ScreenProbeProposalAtlasSP" : "ScreenProbeProposalSP");
    if (atlasGuide)
    {
        RDGComputePassDesc mark;
        Bind(mark, receiver, sampler);
        RDGComputePassDesc prefetch;
        const bool         proactive = settings.probeCachePrefetch && cache.IsRecorded();
        if (proactive)
        {
            prefetch.SetPassTag("ProbeCachePrefetch");
            prefetch.SetShaderProgramName(NameID(fmt::format("ProbeCachePrefetch{}SP", bits)));
            prefetch.BindValue("uPrefetchView", projectionView);
            cache.BindRecordedPaths(prefetch);
        }
        m_radiance.RecordSchedule(std::move(mark), count, proactive ? &prefetch : nullptr);
        RecordCacheRays(voxelGI, scene, cache, receiver, sampler, bits);
        m_radiance.BindLookup(proposal);
        BindHistory(proposal, nullptr, "PreviousScreenProbeSpecular", m_specular);
    }
    proposal.SetPassTag("ScreenProbeProposal");
    Bind(proposal, receiver, sampler);
    BindHistory(proposal, "ScreenProbeCDF", "PreviousScreenProbeCDF", m_cdf);
    proposal.BindValue("uSceneData", scene.GetIndirectSceneUniformData(), sizeof(SceneUniformData));
    Dispatch(graph, std::move(proposal), count);

    RDGBuffer hits;
    if (recordedHits)
    {
        // Give each scheduled direction its own record from sampling through accumulation.
        const uint32_t slotBatches = HitBatchesPerProbe(m_useSpecular);
        const uint32_t slots       = count * ZEN_SCREEN_PROBE_RAYS * slotBatches;
        buffer.name                = "screen_probe_hits";
        buffer.size                = uint64_t(slots) * ZEN_SCREEN_PROBE_HIT_WORDS * sizeof(uint32_t);
        hits                       = resources.CreateBuffer(buffer);
        RDGComputePassDesc sampleHits;
        const char*        sampleProgram = m_uniforms.layoutInfo.w == 0u ? "SampleHits" : "SampleTileHits";
        sampleHits.SetShaderProgramName(NameID(fmt::format("ScreenProbe{}{}SP", sampleProgram, bits)));
        sampleHits.SetPassTag("ScreenProbeSampleHits");
        BindTrace(sampleHits, voxelGI, scene, cache, receiver, sampler);
        if (m_uniforms.layoutInfo.w != 0u)
        {
            sampleHits.BindValue("uProbeBlueNoise", kProbeBlueNoise);
        }
        sampleHits.BindStorageBuffer("ScreenProbeHits", hits, RDGContentGuarantee::eFullWrite);
        Dispatch(graph, std::move(sampleHits), (count * ZEN_SCREEN_PROBE_RAYS + 63u) / 64u);
        RDGRayTracingPassDesc findHits;
        const bool farField = atlasGuide && settings.probeRadianceCache == VoxelGISettings::ProbeRadianceCache::FarField;
        findHits.SetShaderProgramName(NameID(fmt::format("ScreenProbeTrace{}{}SP", farField ? "Far" : "Hits", bits)));
        if (farField)
        {
            m_radiance.BindLookup(findHits);
        }
        findHits.SetPassTag("ScreenProbeTraceHits");
        BindTrace(findHits, voxelGI, scene, cache, receiver, sampler);
        findHits.BindStorageBuffer("ScreenProbeHits", hits);
        AddTracePass(std::move(findHits), ZEN_SCREEN_PROBE_RAYS, count * slotBatches);
        RDGComputePassDesc shadeHits;
        shadeHits.SetShaderProgramName(NameID(fmt::format("ScreenProbeShadeHits{}SP", bits)));
        shadeHits.SetPassTag("ScreenProbeShadeHits");
        BindTrace(shadeHits, voxelGI, scene, cache, receiver, sampler);
        voxelGI.BindSecondaryBRDF(shadeHits);
        shadeHits.BindStorageBuffer("ScreenProbeHits", hits);
        Dispatch(graph, std::move(shadeHits), (slots + 63u) / 64u);
    }
    else
    {
        RDGComputePassDesc trace;
        trace.SetShaderProgramName(NameID(fmt::format("ScreenProbeTraceField{}SP", bits)));
        trace.SetPassTag("ScreenProbeTrace");
        BindTrace(trace, voxelGI, scene, cache, receiver, sampler);
        trace.BindStorageBuffer("ScreenProbeRays", rays, RDGContentGuarantee::eFullWrite);
        Dispatch(graph, std::move(trace), count);
    }
    RDGComputePassDesc integrate;
    integrate.SetShaderProgramName(recordedHits ? "ScreenProbeIntegrateHitsSP" : "ScreenProbeIntegrateSP");
    integrate.SetPassTag("ScreenProbeTemporal");
    Bind(integrate, receiver, sampler);
    integrate.BindStorageBuffer("ScreenProbeChurnCounts", m_churn);
    integrate.BindStorageBuffer("ScreenProbeCDF", m_cdf[m_current]);
    integrate.BindStorageBuffer(recordedHits ? "ScreenProbeHits" : "ScreenProbeRays", recordedHits ? hits : rays);
    Dispatch(graph, std::move(integrate), count);
    if (m_uniforms.diagnostics.y != 0u)
    {
        if (m_churnReadback == nullptr)
        {
            RHIBufferCreateInfo info{};
            info.size         = sizeof(ProbeChurnCounts);
            info.tag          = "ScreenProbeChurnReadback";
            info.allocateType = RHIBufferAllocateType::eCPURead;
            info.usageFlags.SetFlag(RHIBufferUsageFlagBits::eTransferDstBuffer);
            m_churnReadback = m_device->CreateBuffer(info);
        }
        if (m_churnReadback != nullptr)
        {
            graph.AddTransferPass("ReadProbeChurnCounts")
                .CopyBuffer(m_churn, m_churnReadback, {0, 0, sizeof(ProbeChurnCounts)});
            m_copiedChurn = true;
        }
    }
    // Every jittered probe is new each frame; seeding them all would blend the cache into every probe.
    if (recordedHits && settings.worldCacheSeed && settings.probePlacement != VoxelGISettings::ProbePlacement::Jittered)
    {
        RDGComputePassDesc prior;
        prior.SetShaderProgramName(NameID(fmt::format("ScreenProbePrior{}SP", bits)));
        prior.SetPassTag("ScreenProbePrior");
        Bind(prior, receiver, sampler);
        cache.Bind(prior);
        Dispatch(graph, std::move(prior), count);
        cache.CopySeedCounts();
    }
    // The light the vertical filter's young-probe limit removes, which the spread pass hands to neighbours.
    buffer.name             = "screen_probe_clipped";
    buffer.size             = uint64_t(count) * (ZEN_SCREEN_PROBE_FILTER_COEFFICIENTS + 1u) * sizeof(Vec4);
    const RDGBuffer clipped = resources.CreateBuffer(buffer);
    for (uint32_t axis = 0; axis < 2; ++axis)
    {
        RDGComputePassDesc filter;
        filter.SetShaderProgramName(axis == 0 ? "ScreenProbeFilterSP" : "ScreenProbeFilterVerticalSP");
        filter.SetPassTag(axis == 0 ? "ScreenProbeSpatialHorizontal" : "ScreenProbeSpatial");
        Bind(filter, receiver, sampler);
        if (axis != 0)
        {
            filter.BindStorageBuffer("HorizontalScreenProbeLighting", horizontal);
            filter.BindStorageBuffer("ScreenProbeClipped", clipped, RDGContentGuarantee::eFullWrite);
        }
        filter.BindStorageBuffer("FilteredScreenProbeLighting", axis == 0 ? horizontal : filtered,
                                 RDGContentGuarantee::eFullWrite);
        Dispatch(graph, std::move(filter), (count + 63u) / 64u);
    }
    RDGComputePassDesc spread;
    spread.SetShaderProgramName("ScreenProbeSpreadSP");
    spread.SetPassTag("ScreenProbeSpread");
    Bind(spread, receiver, sampler);
    spread.BindStorageBuffer("FilteredScreenProbeLighting", filtered);
    spread.BindStorageBuffer("ScreenProbeClipped", clipped);
    Dispatch(graph, std::move(spread), (count + 63u) / 64u);
    RDGComputePassDesc gather;
    if (m_uniforms.residualEnvironment != 0u)
    {
        gather.SetShaderProgramName(m_useSpecular ? "ScreenProbeGatherSourcesSP" : "ScreenProbeGatherDiffuseSourcesSP");
        RecordSources(gather, voxelGI, scene, receiver, sampler);
    }
    else
    {
        gather.SetShaderProgramName(m_useSpecular ? "ScreenProbeGatherSP" : "ScreenProbeGatherDiffuseSP");
    }
    gather.SetPassTag("ScreenProbeGather");
    Bind(gather, receiver, sampler);
    voxelGI.BindLightingInputs(gather, m_useSpecular);
    gather.BindValue("uSceneData", scene.GetIndirectSceneUniformData(), sizeof(SceneUniformData));
    gather.BindStorageBuffer("FilteredScreenProbeLighting", filtered);
    if (m_useSpecular)
    {
        RDGComputePassDesc specular;
        const bool         footprint = recordedHits && settings.roughFootprintHistory;
        specular.SetShaderProgramName(footprint      ? "ScreenProbeSpecularFootprintSP"
                                      : recordedHits ? "ScreenProbeSpecularHitsSP"
                                                     : "ScreenProbeSpecularSP");
        specular.SetPassTag("ScreenProbePrefilter");
        Bind(specular, receiver, sampler);
        specular.BindValue("uSceneData", scene.GetIndirectSceneUniformData(), sizeof(SceneUniformData));
        voxelGI.BindLightingInputs(specular);
        specular.BindStorageBuffer("ScreenProbeCDF", m_cdf[m_current]);
        BindHistory(specular, "ScreenProbeSpecular", "PreviousScreenProbeSpecular", m_specular);
        specular.BindStorageBuffer(recordedHits ? "ScreenProbeHits" : "ScreenProbeRays", recordedHits ? hits : rays);
        Dispatch(graph, std::move(specular), count);
        buffer.name                         = "screen_probe_specular_filtered";
        buffer.size                         = uint64_t(count) * ZEN_SCREEN_PROBE_SPECULAR_TEXELS * 8u;
        const RDGBuffer    filteredSpecular = resources.CreateBuffer(buffer);
        RDGComputePassDesc specularFilter;
        specularFilter.SetShaderProgramName("ScreenProbeSpecularFilterSP");
        specularFilter.SetPassTag("ScreenProbeSpecularSpatial");
        Bind(specularFilter, receiver, sampler);
        specularFilter.BindStorageBuffer("ScreenProbeSpecular", m_specular[m_current]);
        specularFilter.BindStorageBuffer("FilteredScreenProbeSpecular", filteredSpecular, RDGContentGuarantee::eFullWrite);
        Dispatch(graph, std::move(specularFilter), count);

        m_glossy.Record(voxelGI, scene, cache, receiver, sampler, reset);
        m_glossy.BindGather(gather);
        gather.BindStorageBuffer("FilteredScreenProbeSpecular", filteredSpecular);
    }
    const char* names[] = {"probeSky", "probeBounce", "probeSpecular"};
    for (uint32_t signal = 0; signal < 3; ++signal)
    {
        RDGTextureDesc texture;
        texture.name                = names[signal];
        texture.texFormat.dimension = TextureDimension::e2D;
        texture.texFormat.width     = m_extent.x;
        texture.texFormat.height    = m_extent.y;
        texture.texFormat.depth     = 1;
        texture.texFormat.format    = DataFormat::eR16G16B16A16SFloat;
        texture.usageFlags.SetFlags(RHITextureUsageFlagBits::eStorage, RHITextureUsageFlagBits::eSampled);
        m_output[signal] = resources.CreateTexture(texture);
        gather.BindStorageImage(names[signal], m_output[signal], RDGContentGuarantee::eFullWrite);
    }
    const glm::uvec2 extent = (m_extent + glm::uvec2(ZEN_SCREEN_PROBE_SPACING - 1u)) / ZEN_SCREEN_PROBE_SPACING;
    graph.AddComputePass(std::move(gather)).RecordPassCommands([extent](RDGPassCmdEncoder& encoder) {
        encoder.Dispatch(extent.x, extent.y, 1);
    });
    m_gatheredDiffuse[0] = m_output[0];
    m_gatheredDiffuse[1] = m_output[1];
    if (m_pixelHistory[0].guide != nullptr)
    {
        RecordPixelHistory(voxelGI, scene, receiver, sampler, filtered, reset || pixelReset);
    }
    if (m_useSpecular)
    {
        m_glossy.RecordTrace(voxelGI, scene, cache, receiver, sampler, {}, m_output[2]);
    }
    m_recorded = true;
}

ProbeChurnCounts ScreenProbeGI::ReadChurnCounts() const
{
    ProbeChurnCounts counts{};
    if (m_readyChurn && m_churnReadback != nullptr)
    {
        m_device->WaitForIdle();
        const uint8_t* data = m_churnReadback->Map();
        if (data != nullptr)
        {
            std::memcpy(&counts, data, sizeof(counts));
            m_churnReadback->Unmap();
        }
    }
    return counts;
}

void ScreenProbeGI::OnRenderGraphExecuted(RenderFrameResult result)
{
    m_readyChurn   = m_copiedChurn && result == RenderFrameResult::eSubmitted;
    m_requestChurn = false;
    m_copiedChurn  = false;
    m_radiance.OnRenderGraphExecuted(result);
    if (m_useSpecular)
    {
        m_glossy.OnRenderGraphExecuted(result);
    }
    if (m_recorded && result == RenderFrameResult::eSubmitted)
    {
        m_validHistory         = std::min(uint32_t(m_uniforms.control.y) + 1u, uint32_t(ZEN_SCREEN_PROBE_HISTORY_FRAMES - 1));
        m_pixelHistoryResidual = m_recordedResidual;
        m_needsClear           = false;
        m_current              = (m_current + 1u) % ZEN_SCREEN_PROBE_HISTORY_FRAMES;
        m_placementFrame       = m_placementFrame + 1u;
    }
    else if (result != RenderFrameResult::eDeclined && result != RenderFrameResult::eSubmitted)
    {
        Destroy();
    }
    m_recorded = false;
}
} // namespace zen::rc
