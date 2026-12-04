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

// The Lumen probes trace their rays as batches of the shared hit passes.
static_assert(ZEN_LUMEN_PROBE_BATCHES * ZEN_SCREEN_PROBE_RAYS == ZEN_LUMEN_PROBE_RAYS);

ScreenProbeGI::ScreenProbeGI(RenderDevice* device) : m_device(device), m_glossy(device), m_radiance(device) {}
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
        m_device->DestroyTexture(side.specular);
        m_device->DestroyTexture(side.ao);
        m_device->DestroyBuffer(side.guide);
        side.specular = nullptr;
        side.ao       = nullptr;
        side.guide    = nullptr;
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
    for (uint32_t side = 0; side < std::size(m_lumenProbes); ++side)
    {
        m_device->DestroyBuffer(m_lumenProbes[side]);
        m_device->DestroyBuffer(m_lumenLuminance[side]);
        m_lumenProbes[side]    = nullptr;
        m_lumenLuminance[side] = nullptr;
    }
    m_lumen              = false;
    m_lumenFrame         = 0;
    m_lumenHistory       = false;
    m_lumenPreviousView  = Mat4(1);
    m_uniforms.placement = 0;
    m_useSpecular        = false;
    m_extent             = glm::uvec2(0);
    m_uniforms.grid      = glm::uvec4(0);
    m_needsClear         = true;
    m_validHistory       = 0;
    m_current            = 0;
    m_recorded           = false;
}

bool ScreenProbeGI::AllocatePixelHistory(glm::uvec2 extent, uint32_t guideBytes, bool specular, bool ambientOcclusion)
{
    TextureFormat format;
    format.dimension = TextureDimension::e2D;
    format.width     = extent.x;
    format.height    = extent.y;
    format.depth     = 1;
    format.format    = DataFormat::eR16G16B16A16SFloat;
    // The short-range AO is a packed bent normal (lumen_probe_ao.glsl).
    TextureFormat aoFormat = format;
    aoFormat.format        = DataFormat::eR32UInt;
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
            side.diffuse[0] = m_device->CreateTextureStorage(format, {}, "ScreenProbeHistorySky");
            side.diffuse[1] = m_device->CreateTextureStorage(format, {}, "ScreenProbeHistoryBounce");
            side.specular   = specular ? m_device->CreateTextureStorage(format, {}, "ScreenProbeHistorySpecular") : nullptr;
            side.ao         = ambientOcclusion ? m_device->CreateTextureStorage(aoFormat, {}, "ScreenProbeHistoryAO") : nullptr;
            side.guide      = m_device->CreateBuffer(guide);
            ready = side.diffuse[0] != nullptr && side.diffuse[1] != nullptr && (!specular || side.specular != nullptr)
                 && (!ambientOcclusion || side.ao != nullptr) && side.guide != nullptr;
        }
    }
    return ready;
}

bool ScreenProbeGI::Prepare(glm::uvec2 extent, bool useSpecular, bool hardwareTracing, bool temporal, bool refine, bool lumen)
{
    return lumen ? PrepareLumen(extent, useSpecular, temporal)
                 : PrepareAnchored(extent, useSpecular, hardwareTracing, temporal, refine);
}

bool ScreenProbeGI::PrepareAnchored(glm::uvec2 extent, bool useSpecular, bool hardwareTracing, bool temporal, bool refine)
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
        && (m_lumen || m_extent != extent || m_useSpecular != useSpecular || m_uniforms.layoutInfo.x != lightingStride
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
        if (ready && pixelHistory && !AllocatePixelHistory(extent, uint32_t(guideBytes), false, false))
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

// One uniform probe per 16-pixel tile and room for adaptive probes up to half the uniform count. The placement,
// ray, hit and radiance buffers of a frame are transient (RecordLumen). With specular, the glossy reflections below
// their roughness limit keep their own history, as in the anchored mode. With temporal accumulation, the pixel
// history (RecordLumenHistory) keeps sky, bounce, the short-range AO and, with specular, rough specular.
bool ScreenProbeGI::PrepareLumen(glm::uvec2 extent, bool useSpecular, bool temporal)
{
    const uint32_t    spacing      = ZEN_LUMEN_PROBE_SPACING;
    const glm::uvec2  tiles        = (extent + glm::uvec2(spacing - 1u)) / spacing;
    const uint64_t    uniform      = uint64_t(tiles.x) * tiles.y;
    const uint64_t    count        = uniform + uniform / ZEN_LUMEN_PROBE_ADAPTIVE_DIVISOR;
    const uint64_t    adaptive     = (1u + uniform * ZEN_LUMEN_PROBE_TILE_WORDS) * sizeof(uint32_t);
    const uint64_t    texels       = count * ZEN_LUMEN_PROBE_RAYS;
    const uint64_t    hits         = texels * ZEN_SCREEN_PROBE_HIT_WORDS * sizeof(uint32_t);
    const uint64_t    luminance    = texels * sizeof(float);
    const RHIGPUInfo& info         = m_device->GetGPUInfo();
    uint64_t          guideBytes   = 0;
    const bool        pixelHistory = temporal
                                  && ValidateGIStorageBuffer(uint64_t(extent.x) * extent.y, kPixelGuideBytes, info, guideBytes)
                                         == GIResourceStatus::eSuccess;
    bool ready = count != 0 && count <= uint64_t(info.maxComputeWorkGroupCount[0]) * info.maxComputeWorkGroupCount[1]
              && adaptive <= info.maxStorageBufferRange && hits <= info.maxStorageBufferRange;
    if (ready && (!m_lumen || m_extent != extent || m_useSpecular != useSpecular || pixelHistory != m_pixelHistoryRequested))
    {
        Destroy();
        for (uint32_t side = 0; side < std::size(m_lumenProbes) && ready; ++side)
        {
            m_lumenProbes[side]    = m_device->CreateStorageBuffer(uint32_t(count * 48u), nullptr, "LumenProbes");
            m_lumenLuminance[side] = m_device->CreateStorageBuffer(uint32_t(luminance), nullptr, "LumenProbeLuminance");
            ready                  = m_lumenProbes[side] != nullptr && m_lumenLuminance[side] != nullptr;
        }
        if (ready && useSpecular)
        {
            ready = m_glossy.Prepare(extent);
        }
        // As in the anchored mode, the probes still gather without memory for the pixel history.
        if (ready && pixelHistory && !AllocatePixelHistory(extent, uint32_t(guideBytes), useSpecular, true))
        {
            DestroyPixelHistory();
            LOGW("Lumen probe pixel history unavailable at {}x{}; gathering without it", extent.x, extent.y);
        }
        if (ready)
        {
            m_lumen                  = true;
            m_pixelHistoryRequested  = pixelHistory;
            m_useSpecular            = useSpecular;
            m_extent                 = extent;
            m_uniforms.grid          = glm::uvec4(tiles, uint32_t(uniform), uint32_t(count));
            m_uniforms.spacing       = spacing;
            m_uniforms.adaptiveTiles = ZEN_LUMEN_PROBE_ADAPTIVE_DIVISOR;
            m_uniforms.layoutInfo    = glm::uvec4(0);
            // Every frame places all probes before any pass reads them. Only the glossy history needs a clear.
            m_needsClear = useSpecular;
        }
    }
    if (!ready)
    {
        Destroy();
        LOGE("Unable to allocate Lumen screen probes for {}x{}", extent.x, extent.y);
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
    if (m_lumen)
    {
        // The Lumen programs declare no anchored probe history or lighting (screen_probe.glsl).
        pass.BindStorageBuffer("ScreenProbes", m_lumenProbes[m_lumenFrame % std::size(m_lumenProbes)], probes);
    }
    else
    {
        RHIBuffer* previousProbes[ZEN_SCREEN_PROBE_HISTORY_FRAMES - 1];
        RHIBuffer* previousLighting[ZEN_SCREEN_PROBE_HISTORY_FRAMES - 1];
        for (uint32_t history = 0; history < ZEN_SCREEN_PROBE_HISTORY_FRAMES - 1; ++history)
        {
            const uint32_t side =
                (m_current + ZEN_SCREEN_PROBE_HISTORY_FRAMES - 1u - history) % ZEN_SCREEN_PROBE_HISTORY_FRAMES;
            previousProbes[history]   = m_probes[side];
            previousLighting[history] = m_lighting[side];
        }
        pass.BindStorageBuffer("ScreenProbes", m_probes[m_current], probes);
        pass.BindStorageBuffer("PreviousScreenProbes", MakeVecView(previousProbes));
        pass.BindStorageBuffer("ScreenProbeLighting", m_lighting[m_current]);
        pass.BindStorageBuffer("PreviousScreenProbeLighting", MakeVecView(previousLighting));
    }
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
    // The Lumen variants of the hit passes draw no anchored proposals (lumen_probe_generate_rays.glsl).
    if (!m_lumen)
    {
        pass.BindStorageBuffer("ScreenProbeCDF", m_cdf[m_current]);
    }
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
    // The Lumen variants bind the Lumen probes (screen_probe.glsl); the cache update reads no probe.
    const char* probes = m_lumen ? "Lumen" : "";
    for (uint32_t chunk = 0; chunk < ZEN_PROBE_CACHE_CHUNKS(m_radiance.Capacity()); ++chunk)
    {
        const uint32_t        offset = 6u * sizeof(uint32_t) * chunk;
        RDGRayTracingPassDesc trace;
        trace.SetShaderProgramName(NameID(fmt::format("{}ProbeCacheTrace{}SP", probes, bits)));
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
                pass.SetShaderProgramName(NameID(fmt::format("{}ProbeCacheShade{}SP", probes, bits)));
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
    const char* const inputNames[]    = {"inputSky", "inputBounce"};
    const char* const previousNames[] = {"previousSky", "previousBounce"};
    const char* const outputNames[]   = {"outputSky", "outputBounce"};
    const RDGTexture  older[] = {resources.ImportTexture(previous.diffuse[0]), resources.ImportTexture(previous.diffuse[1])};
    for (uint32_t signal = 0; signal < std::size(inputNames); ++signal)
    {
        const RDGTexture raw = m_gatheredDiffuse[signal];
        pass.BindSampledTexture(inputNames[signal], sampler, raw);
        pass.BindSampledTexture(previousNames[signal], sampler, uniforms.sampling.w != 0u ? older[signal] : raw);
        m_output[signal] = resources.ImportTexture(current.diffuse[signal]);
        pass.BindStorageImage(outputNames[signal], m_output[signal], RDGContentGuarantee::eFullWrite);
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

// The per-pixel gather of either mode ("ScreenProbe" or "LumenProbe"): its program, the per-pixel environment sources
// where the probes leave them out (RecordSources), and the inputs both gathers read. The caller binds its probe lighting
// and records the pass with FinishGather.
RDGComputePassDesc ScreenProbeGI::BeginGather(const char*                mode,
                                              VoxelGIRenderer&           voxelGI,
                                              RenderScene&               scene,
                                              const HybridGIUniformData& receiver,
                                              RHISampler*                sampler)
{
    const bool         sources = m_uniforms.residualEnvironment != 0u;
    RDGComputePassDesc gather;
    gather.SetShaderProgramName(
        NameID(fmt::format("{}Gather{}{}SP", mode, m_useSpecular ? "" : "Diffuse", sources ? "Sources" : "")));
    if (sources)
    {
        RecordSources(gather, voxelGI, scene, receiver, sampler);
    }
    gather.SetPassTag(NameID(fmt::format("{}Gather", mode)));
    Bind(gather, receiver, sampler);
    voxelGI.BindLightingInputs(gather, m_useSpecular);
    gather.BindValue("uSceneData", scene.GetIndirectSceneUniformData(), sizeof(SceneUniformData));
    return gather;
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

// Records the gather into this frame's sky, bounce and specular images, in groups of groupSize x groupSize pixels.
void ScreenProbeGI::FinishGather(RDGComputePassDesc&& gather, uint32_t groupSize)
{
    RenderGraph&        graph     = *m_device->GetCurrentFrameRDG();
    RDGResourceManager& resources = *graph.GetResourceManager();
    const char*         names[]   = {"probeSky", "probeBounce", "probeSpecular"};
    for (uint32_t signal = 0; signal < 3; ++signal)
    {
        m_output[signal] = CreateSignalImage(resources, names[signal]);
        gather.BindStorageImage(names[signal], m_output[signal], RDGContentGuarantee::eFullWrite);
    }
    const glm::uvec2 extent = (m_extent + glm::uvec2(groupSize - 1u)) / groupSize;
    graph.AddComputePass(std::move(gather)).RecordPassCommands([extent](RDGPassCmdEncoder& encoder) {
        encoder.Dispatch(extent.x, extent.y, 1);
    });
    m_gatheredDiffuse[0] = m_output[0];
    m_gatheredDiffuse[1] = m_output[1];
}

void ScreenProbeGI::RecordClear(RenderGraph& graph) const
{
    // The Lumen probes keep no history of their own (PrepareLumen).
    if (!m_lumen)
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
    }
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
    if (m_lumen)
    {
        RecordLumen(voxelGI, scene, cache, receiver, projectionView, sampler, reset, pixelReset, skyLight);
    }
    else
    {
        RecordAnchored(voxelGI, scene, cache, receiver, projectionView, sampler, reset, pixelReset, skyLight);
    }
}

// Lumen's screen probe gather (Doc/HybridGI/LumenProbeModePlan.md): placement (ScreenProbeDownsampleDepthUniformCS,
// ScreenProbeAdaptivePlacementMarkCS and SpawnCS), the radiance cache's update, ray directions from the BRDF and last
// frame's lighting, 64 rays per probe through the shared hit passes with the radiance cache beyond their handoff
// distance, the composite, the spatial filter, SH3 irradiance, the per-pixel gather with the glossy reflections below
// their roughness limit, the short-range AO and the pixel history. The final images come from the pixel history, with
// the AO applied; the raw images are the gather.
void ScreenProbeGI::RecordLumen(VoxelGIRenderer&           voxelGI,
                                RenderScene&               scene,
                                WorldRadianceCache&        cache,
                                const HybridGIUniformData& receiver,
                                const Mat4&                projectionView,
                                RHISampler*                sampler,
                                bool                       reset,
                                bool                       pixelReset,
                                bool                       skyLight)
{
    RenderGraph&        graph             = *m_device->GetCurrentFrameRDG();
    RDGResourceManager& resources         = *graph.GetResourceManager();
    const uint32_t      uniform           = m_uniforms.grid.z;
    const uint32_t      count             = GetProbeCount();
    const uint32_t      current           = m_lumenFrame % std::size(m_lumenProbes);
    const uint32_t      previous          = (m_lumenFrame + 1u) % std::size(m_lumenProbes);
    m_uniforms.projectionView             = projectionView;
    m_uniforms.previousProjectionViews[0] = m_lumenPreviousView;
    // Last frame's probes guide the rays only when a submitted Lumen frame wrote them and nothing reset the history
    // since (lumen_probe_generate_rays.glsl). They are never cleared.
    const bool history   = m_lumenHistory && !reset;
    m_uniforms.control   = Vec4(scene.GetVoxelSceneBounds().GetMaxExtent(), history ? 1 : 0,
                                voxelGI.GetSettings().lumenMaxRayIntensity, scene.GetSceneUnitScale());
    m_uniforms.placement = m_lumenFrame;
    // A measurement's sampling phase reseeds the probes' sampling noise but leaves their placement, as for the anchored
    // probes (LumenNoiseFrame in lumen_probe.glsl).
    m_uniforms.layoutInfo.w = voxelGI.GetSettings().samplingPhase;
    // As for the anchored probes, per-pixel rays light the environment's compact sources, so the probes' misses see
    // only the residual environment (ProbeMissRadiance).
    m_uniforms.residualEnvironment = skyLight ? 1u : 0u;
    // Last frame's pixel history counts when a submitted Lumen frame wrote it, nothing reset it since, and it holds the
    // same kind of sky: with per-pixel sources it keeps the residual sky. The generate pass reads its frame counts for
    // the filter's relaxed angle test, and the history pass blends with it.
    m_recordedResidual               = skyLight;
    const bool          pixelHistory = m_pixelHistory[0].guide != nullptr;
    HybridGIUniformData pixels       = receiver;
    pixels.sampling.w =
        pixelHistory && m_lumenHistory && !reset && !pixelReset && m_recordedResidual == m_pixelHistoryResidual ? 1u : 0u;
    const SceneUniformData& lighting = *reinterpret_cast<const SceneUniformData*>(scene.GetIndirectSceneUniformData());
    m_uniforms.environment[0] =
        Vec4(lighting.environment.x * lighting.environment.z, lighting.environment.y, float(m_uniforms.residualEnvironment), 0);
    m_uniforms.orientation[0] = lighting.environmentOrientation;
    if (m_needsClear)
    {
        RecordClear(graph);
    }
    RDGBufferDesc buffer;
    buffer.usageFlags.SetFlag(RHIBufferUsageFlagBits::eStorageBuffer);
    buffer.name                 = "lumen_probe_adaptive";
    buffer.size                 = (1u + uint64_t(uniform) * ZEN_LUMEN_PROBE_TILE_WORDS) * sizeof(uint32_t);
    const RDGBuffer    adaptive = resources.CreateBuffer(buffer);
    RDGComputePassDesc place;
    place.SetShaderProgramName("LumenProbePlaceSP");
    place.SetPassTag("LumenProbePlacement");
    // Placement writes every uniform and adaptive probe record (lumen_probe_place.comp).
    Bind(place, receiver, sampler, RDGContentGuarantee::eFullWrite);
    Dispatch(graph, std::move(place), (uniform + 63u) / 64u);
    // One 64-lane group tests all candidates of eight uniform probes (lumen_probe.glsl).
    const uint32_t     tilesPerGroup = 64u / ZEN_LUMEN_PROBE_ADAPTIVE_SAMPLES;
    const uint32_t     groups        = (uniform + tilesPerGroup - 1u) / tilesPerGroup;
    RDGComputePassDesc mark;
    mark.SetShaderProgramName("LumenProbeAdaptiveMarkSP");
    mark.SetPassTag("LumenProbeAdaptiveMark");
    Bind(mark, receiver, sampler);
    mark.BindStorageBuffer("LumenProbeAdaptive", adaptive, RDGContentGuarantee::eFullWrite);
    Dispatch(graph, std::move(mark), groups);
    RDGComputePassDesc spawn;
    spawn.SetShaderProgramName("LumenProbeAdaptiveSpawnSP");
    spawn.SetPassTag("LumenProbeAdaptiveSpawn");
    Bind(spawn, receiver, sampler);
    spawn.BindStorageBuffer("LumenProbeAdaptive", adaptive);
    Dispatch(graph, std::move(spawn), groups);

    const uint32_t bits = m_device->GetGPUInfo().supportBufferInt64Atomics ? 64u : 32u;
    // Lumen's radiance cache (r.Lumen.ScreenProbeGather.RadianceCache, on by default), whatever the anchored probes'
    // cache setting: this frame's probes mark the cells around them, the marked cells update, and then the lighting PDF
    // and the probe rays read it (LumenScreenProbeGather.cpp). The rays stop at the cache's handoff distance and read
    // the cache beyond it. Without the cache's memory the probes keep the world-cache PDF and full-length rays.
    const bool radianceCache =
        m_radiance.Prepare(true, lighting.viewPos, m_uniforms.control.x / 32.0f, scene.GetGeometryRevision(),
                           static_cast<uint32_t>(VoxelGISettings::ProbeRadianceCache::FarField));
    if (radianceCache)
    {
        RDGComputePassDesc cacheMark;
        cacheMark.SetShaderProgramName("LumenProbeCacheMarkSP");
        Bind(cacheMark, receiver, sampler);
        m_radiance.RecordSchedule(std::move(cacheMark), count, nullptr, true);
        RecordCacheRays(voxelGI, scene, cache, receiver, sampler, bits);
    }
    const uint32_t slots            = count * ZEN_LUMEN_PROBE_RAYS;
    buffer.name                     = "lumen_probe_hits";
    buffer.size                     = uint64_t(slots) * ZEN_SCREEN_PROBE_HIT_WORDS * sizeof(uint32_t);
    const RDGBuffer hits            = resources.CreateBuffer(buffer);
    buffer.name                     = "lumen_probe_rays";
    buffer.size                     = uint64_t(count) * ZEN_LUMEN_PROBE_RAY_WORDS * sizeof(uint32_t);
    const RDGBuffer rays            = resources.CreateBuffer(buffer);
    buffer.name                     = "lumen_probe_disocclusion";
    buffer.size                     = uint64_t(count) * sizeof(uint32_t);
    const RDGBuffer    disocclusion = resources.CreateBuffer(buffer);
    RDGComputePassDesc generate;
    generate.SetShaderProgramName(NameID(fmt::format("LumenProbeGenerateRays{}{}SP", radianceCache ? "Cache" : "", bits)));
    generate.SetPassTag("LumenProbeGenerateRays");
    Bind(generate, pixels, sampler);
    cache.Bind(generate);
    if (radianceCache)
    {
        m_radiance.BindLookup(generate);
    }
    generate.BindValue("uSceneData", scene.GetIndirectSceneUniformData(), sizeof(SceneUniformData));
    // Without a valid pixel history the shader reads none of it; this frame's records stand in, as below.
    generate.BindStorageBuffer("LumenPreviousPixelHistory", pixels.sampling.w != 0u
                                                                ? m_pixelHistory[(m_lumenFrame + 1u) % 2u].guide
                                                                : m_lumenProbes[current]);
    // Without last frame's probes the shader reads neither previous binding, and the buffers may never have been
    // written. This frame's records, which the place pass has written, stand in for both so the graph sees no read of
    // unwritten contents.
    generate.BindStorageBuffer("PreviousLumenProbes", m_lumenProbes[history ? previous : current]);
    generate.BindStorageBuffer("PreviousLumenProbeLuminance", history ? m_lumenLuminance[previous] : m_lumenProbes[current]);
    generate.BindStorageBuffer("ScreenProbeHits", hits, RDGContentGuarantee::eFullWrite);
    generate.BindStorageBuffer("LumenProbeRays", rays, RDGContentGuarantee::eFullWrite);
    generate.BindStorageBuffer("LumenProbeDisocclusion", disocclusion, RDGContentGuarantee::eFullWrite);
    Dispatch(graph, std::move(generate), count);
    RDGRayTracingPassDesc trace;
    trace.SetShaderProgramName(NameID(fmt::format("LumenProbeTrace{}{}SP", radianceCache ? "Far" : "Hits", bits)));
    trace.SetPassTag("LumenProbeTraceHits");
    BindTrace(trace, voxelGI, scene, cache, receiver, sampler);
    if (radianceCache)
    {
        m_radiance.BindLookup(trace);
    }
    trace.BindStorageBuffer("ScreenProbeHits", hits);
    AddTracePass(std::move(trace), ZEN_SCREEN_PROBE_RAYS, count * ZEN_LUMEN_PROBE_BATCHES);
    RDGComputePassDesc shade;
    shade.SetShaderProgramName(NameID(fmt::format("LumenProbeShadeHits{}SP", bits)));
    shade.SetPassTag("LumenProbeShadeHits");
    BindTrace(shade, voxelGI, scene, cache, receiver, sampler);
    voxelGI.BindSecondaryBRDF(shade);
    shade.BindStorageBuffer("ScreenProbeHits", hits);
    Dispatch(graph, std::move(shade), (slots + 63u) / 64u);
    // This frame's composited radiance and nearest hits feed the spatial filter.
    buffer.name                    = "lumen_probe_radiance";
    buffer.size                    = uint64_t(slots) * ZEN_LUMEN_PROBE_RADIANCE_WORDS * sizeof(uint32_t);
    RDGBuffer radiance             = resources.CreateBuffer(buffer);
    buffer.name                    = "lumen_probe_hit_distance";
    buffer.size                    = uint64_t(slots) * sizeof(float);
    const RDGBuffer    hitDistance = resources.CreateBuffer(buffer);
    RDGComputePassDesc composite;
    composite.SetShaderProgramName("LumenProbeCompositeSP");
    composite.SetPassTag("LumenProbeComposite");
    Bind(composite, receiver, sampler);
    composite.BindStorageBuffer("ScreenProbeHits", hits);
    composite.BindStorageBuffer("LumenProbeRays", rays);
    composite.BindStorageBuffer("LumenProbeRadiance", radiance, RDGContentGuarantee::eFullWrite);
    composite.BindStorageBuffer("LumenProbeHitDistance", hitDistance, RDGContentGuarantee::eFullWrite);
    Dispatch(graph, std::move(composite), count);
    // Lumen's spatial filter. Each pass reads the previous pass's radiance and the composite's hits; the last also
    // writes the luminance that guides the next frame's rays, as Lumen keeps its filtered radiance for them.
    buffer.size = uint64_t(slots) * ZEN_LUMEN_PROBE_RADIANCE_WORDS * sizeof(uint32_t);
    for (uint32_t pass = 0; pass < ZEN_LUMEN_PROBE_FILTER_PASSES; ++pass)
    {
        const bool last             = pass + 1u == ZEN_LUMEN_PROBE_FILTER_PASSES;
        buffer.name                 = NameID(fmt::format("lumen_probe_filtered_radiance{}", pass));
        const RDGBuffer    filtered = resources.CreateBuffer(buffer);
        RDGComputePassDesc filter;
        filter.SetShaderProgramName(last ? "LumenProbeFilterLastSP" : "LumenProbeFilterSP");
        filter.SetPassTag(NameID(fmt::format("LumenProbeFilter{}", pass)));
        Bind(filter, receiver, sampler);
        filter.BindStorageBuffer("LumenProbeRadiance", radiance);
        filter.BindStorageBuffer("LumenProbeHitDistance", hitDistance);
        filter.BindStorageBuffer("LumenProbeDisocclusion", disocclusion);
        filter.BindStorageBuffer("LumenProbeFilteredRadiance", filtered, RDGContentGuarantee::eFullWrite);
        if (last)
        {
            filter.BindStorageBuffer("LumenProbeLuminance", m_lumenLuminance[current], RDGContentGuarantee::eFullWrite);
        }
        Dispatch(graph, std::move(filter), count);
        radiance = filtered;
    }
    // Lumen's ScreenProbeConvertToIrradianceCS: the SH3 of each probe's filtered sky, bounce and escape fraction.
    buffer.name                   = "lumen_probe_irradiance";
    buffer.size                   = uint64_t(count) * ZEN_LUMEN_PROBE_SH_WORDS * sizeof(float);
    const RDGBuffer    irradiance = resources.CreateBuffer(buffer);
    RDGComputePassDesc convert;
    convert.SetShaderProgramName("LumenProbeIrradianceSP");
    convert.SetPassTag("LumenProbeIrradiance");
    Bind(convert, receiver, sampler);
    convert.BindStorageBuffer("LumenProbeRadiance", radiance);
    convert.BindStorageBuffer("LumenProbeIrradiance", irradiance, RDGContentGuarantee::eFullWrite);
    Dispatch(graph, std::move(convert), count);
    // Lumen's ScreenProbeIntegrateCS, one pixel per invocation in 8 x 8 groups. The glossy reflections trace and filter
    // their receivers before it and trace the receivers neither path covers after it, as in the anchored mode.
    RDGComputePassDesc gather = BeginGather("LumenProbe", voxelGI, scene, receiver, sampler);
    gather.BindStorageBuffer("LumenProbeAdaptive", adaptive);
    gather.BindStorageBuffer("LumenProbeIrradiance", irradiance);
    if (m_useSpecular)
    {
        m_glossy.Record(voxelGI, scene, cache, receiver, sampler, reset);
        m_glossy.BindGather(gather);
    }
    FinishGather(std::move(gather), 8u);
    // The short-range AO is accumulated and applied by the pixel history, so it is traced only with one.
    if (pixelHistory)
    {
        RecordLumenHistory(voxelGI, scene, pixels, sampler, RecordLumenAO(voxelGI, scene, receiver, sampler));
    }
    if (m_useSpecular)
    {
        m_glossy.RecordTrace(voxelGI, scene, cache, receiver, sampler, {}, m_output[2]);
    }
    m_recorded = true;
}

// Lumen's ShortRangeAOHardwareRayTracing (lumen_probe_ao.rgen), one launch per half-resolution pixel. Its visibility rays
// use the shadow rays' miss and alpha-tested any-hit.
RDGTexture ScreenProbeGI::RecordLumenAO(VoxelGIRenderer&           voxelGI,
                                        RenderScene&               scene,
                                        const HybridGIUniformData& receiver,
                                        RHISampler*                sampler) const
{
    RenderGraph&     graph  = *m_device->GetCurrentFrameRDG();
    const glm::uvec2 extent = (m_extent + glm::uvec2(1u)) / 2u;
    RDGTextureDesc   texture;
    texture.name                = "lumen_probe_short_range_ao";
    texture.texFormat.dimension = TextureDimension::e2D;
    texture.texFormat.width     = extent.x;
    texture.texFormat.height    = extent.y;
    texture.texFormat.depth     = 1;
    texture.texFormat.format    = DataFormat::eR32UInt;
    texture.usageFlags.SetFlags(RHITextureUsageFlagBits::eStorage, RHITextureUsageFlagBits::eSampled);
    const RDGTexture      ao = graph.GetResourceManager()->CreateTexture(texture);
    RDGRayTracingPassDesc trace;
    trace.SetShaderProgramName("LumenProbeAOSP");
    trace.SetPassTag("LumenProbeAO");
    trace.SetShaderGroups({{RHIRayTracingShaderGroupType::eRayGeneration, 0},
                           {RHIRayTracingShaderGroupType::eMiss, 1},
                           {RHIRayTracingShaderGroupType::eHit, kUnusedRayTracingShader, kUnusedRayTracingShader, 2}});
    Bind(trace, receiver, sampler);
    voxelGI.BindHardwareRayInputs(trace, false);
    trace.BindValue("uSceneData", scene.GetIndirectSceneUniformData(), sizeof(SceneUniformData));
    trace.BindStorageImage("lumenShortRangeAOTrace", ao, RDGContentGuarantee::eFullWrite);
    graph.AddRayTracingPass(std::move(trace)).RecordPassCommands([extent](RDGPassCmdEncoder& encoder) {
        encoder.TraceRays(extent.x, extent.y, 1);
    });
    return ao;
}

// Lumen's ScreenProbeTemporalReprojectionCS (lumen_probe_history.glsl), one pixel per invocation in 8 x 8 groups. The
// history sides alternate with the Lumen frames. It keeps sky, bounce, specular and the upsampled short-range AO, and
// writes this frame's final sky, bounce and specular images with the AO applied; the raw sky and bounce stay the gather.
// With per-pixel sources the history keeps the sky without them, and the pass adds them to the final sky. The final
// specular image is always this frame's, so the uncovered-receiver trace that completes it never enters the history.
void ScreenProbeGI::RecordLumenHistory(VoxelGIRenderer&           voxelGI,
                                       RenderScene&               scene,
                                       const HybridGIUniformData& receiver,
                                       RHISampler*                sampler,
                                       RDGTexture                 ao)
{
    RenderGraph&            graph     = *m_device->GetCurrentFrameRDG();
    RDGResourceManager&     resources = *graph.GetResourceManager();
    const bool              valid     = receiver.sampling.w != 0u;
    const bool              sources   = m_recordedResidual;
    const PixelHistorySide& current   = m_pixelHistory[m_lumenFrame % 2u];
    const PixelHistorySide& previous  = m_pixelHistory[(m_lumenFrame + 1u) % 2u];
    RDGComputePassDesc      pass;
    pass.SetShaderProgramName(
        NameID(fmt::format("LumenProbeHistory{}{}SP", m_useSpecular ? "" : "Diffuse", sources ? "Sources" : "")));
    pass.SetPassTag("LumenProbeHistory");
    Bind(pass, receiver, sampler);
    voxelGI.BindLightingInputs(pass);
    pass.BindValue("uSceneData", scene.GetIndirectSceneUniformData(), sizeof(SceneUniformData));
    // Without a valid history the shader reads none of last frame's; this frame's records and gather stand in.
    pass.BindStorageBuffer("LumenPreviousPixelHistory",
                           valid ? previous.guide : m_lumenProbes[m_lumenFrame % std::size(m_lumenProbes)]);
    pass.BindStorageBuffer("LumenPixelHistoryState", current.guide, RDGContentGuarantee::eFullWrite);
    const uint32_t    signals         = m_useSpecular ? 3u : 2u;
    const char* const inputNames[]    = {"lumenInputSky", "lumenInputBounce", "lumenInputSpecular"};
    const char* const previousNames[] = {"lumenPreviousSky", "lumenPreviousBounce", "lumenPreviousSpecular"};
    const char* const historyNames[]  = {"lumenHistorySky", "lumenHistoryBounce", "lumenHistorySpecular"};
    RHITexture* const older[]         = {previous.diffuse[0], previous.diffuse[1], previous.specular};
    RHITexture* const newer[]         = {current.diffuse[0], current.diffuse[1], current.specular};
    const RDGTexture  raw[]           = {m_gatheredDiffuse[0], m_gatheredDiffuse[1], m_output[2]};
    for (uint32_t signal = 0; signal < signals; ++signal)
    {
        pass.BindSampledTexture(inputNames[signal], sampler, raw[signal]);
        pass.BindSampledTexture(previousNames[signal], sampler, valid ? resources.ImportTexture(older[signal]) : raw[signal]);
        m_output[signal] = resources.ImportTexture(newer[signal]);
        pass.BindStorageImage(historyNames[signal], m_output[signal], RDGContentGuarantee::eFullWrite);
    }
    pass.BindSampledTexture("lumenShortRangeAO", sampler, ao);
    // Without a valid history this frame's trace stands in for last frame's AO, which the shader then does not read.
    pass.BindSampledTexture("lumenPreviousAO", sampler, valid ? resources.ImportTexture(previous.ao) : ao);
    pass.BindStorageImage("lumenHistoryAO", resources.ImportTexture(current.ao), RDGContentGuarantee::eFullWrite);
    pass.BindSampledTexture("receiverAlbedo", sampler, "offscreen_albedo");
    if (sources)
    {
        pass.BindStorageBuffer("ScreenProbeSourceLights", m_sourceLights);
        pass.BindSampledTexture("probeSourceVisibility", sampler, m_sourceVisibility);
    }
    // The history keeps the unoccluded signals; the AO applies to this frame's final images only.
    m_output[0] = CreateSignalImage(resources, "lumen_probe_final_sky");
    pass.BindStorageImage("lumenFinalSky", m_output[0], RDGContentGuarantee::eFullWrite);
    m_output[1] = CreateSignalImage(resources, "lumen_probe_final_bounce");
    pass.BindStorageImage("lumenFinalBounce", m_output[1], RDGContentGuarantee::eFullWrite);
    if (m_useSpecular)
    {
        m_output[2] = CreateSignalImage(resources, "lumen_probe_final_specular");
        pass.BindStorageImage("lumenFinalSpecular", m_output[2], RDGContentGuarantee::eFullWrite);
    }
    const glm::uvec2 groups = (m_extent + glm::uvec2(7u)) / 8u;
    graph.AddComputePass(std::move(pass)).RecordPassCommands([groups](RDGPassCmdEncoder& encoder) {
        encoder.Dispatch(groups.x, groups.y, 1);
    });
}

void ScreenProbeGI::RecordAnchored(VoxelGIRenderer&           voxelGI,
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
    m_uniforms.layoutInfo.w = settings.anchoredProbeHistoryFrames;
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
    Dispatch(graph, std::move(place), (m_uniforms.grid.z + 63u) / 64u);
    // Adaptive support must observe the actual world-anchored base probes.
    // A separate pass makes those writes visible before selecting extra receivers.
    RDGComputePassDesc adaptive;
    adaptive.SetShaderProgramName("ScreenProbeAdaptiveSP");
    adaptive.SetPassTag("ScreenProbeAdaptive");
    Bind(adaptive, receiver, sampler);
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
        mark.SetShaderProgramName("ProbeCacheMarkSP");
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
        m_radiance.RecordSchedule(std::move(mark), count, proactive ? &prefetch : nullptr, false);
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
        sampleHits.SetShaderProgramName(NameID(fmt::format("ScreenProbeSampleHits{}SP", bits)));
        sampleHits.SetPassTag("ScreenProbeSampleHits");
        BindTrace(sampleHits, voxelGI, scene, cache, receiver, sampler);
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
    integrate.BindStorageBuffer("ScreenProbeCDF", m_cdf[m_current]);
    integrate.BindStorageBuffer(recordedHits ? "ScreenProbeHits" : "ScreenProbeRays", recordedHits ? hits : rays);
    Dispatch(graph, std::move(integrate), count);
    if (recordedHits && settings.worldCacheSeed)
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
    RDGComputePassDesc gather = BeginGather("ScreenProbe", voxelGI, scene, receiver, sampler);
    gather.BindStorageBuffer("FilteredScreenProbeLighting", filtered);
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
    FinishGather(std::move(gather), ZEN_SCREEN_PROBE_SPACING);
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

void ScreenProbeGI::OnRenderGraphExecuted(RenderFrameResult result)
{
    m_radiance.OnRenderGraphExecuted(result);
    if (m_useSpecular)
    {
        m_glossy.OnRenderGraphExecuted(result);
    }
    if (m_recorded && result == RenderFrameResult::eSubmitted && m_lumen)
    {
        ++m_lumenFrame;
        m_lumenHistory         = true;
        m_lumenPreviousView    = m_uniforms.projectionView;
        m_pixelHistoryResidual = m_recordedResidual;
        m_needsClear           = false;
    }
    else if (m_recorded && result == RenderFrameResult::eSubmitted)
    {
        m_validHistory         = std::min(uint32_t(m_uniforms.control.y) + 1u, uint32_t(ZEN_SCREEN_PROBE_HISTORY_FRAMES - 1));
        m_pixelHistoryResidual = m_recordedResidual;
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
