#pragma once
#include "Graphics/RenderCore/V2/RenderGraph/RenderGraph.h"
#include "Graphics/RenderCore/V2/RenderCoreDefs.h"
#include "Math/Math.h"
#include "Graphics/Shared/ScreenProbeGI.h"
#include "Graphics/RenderCore/V2/Renderer/GlossyReflections.h"
#include "Graphics/RenderCore/V2/Renderer/ProbeRadianceCache.h"

namespace zen::rc
{
class RenderDevice;
class RenderScene;
class VoxelGIRenderer;
class WorldRadianceCache;
struct HybridGIUniformData;

// Per-view probe history. Persistent resources are committed only after successful submission.
// One frame's anchor churn (ScreenProbeChurnCounts in screen_probe.glsl). base and adaptive: probes whose anchor was
// kept in the same slot, kept from another slot of the last frame, revived from an older frame, or is new. dropped: last
// frame's anchors that no probe holds now, base, of those still visible, adaptive, still visible. totals: valid base and
// adaptive probes, distinct base and adaptive anchors of the last frame.
struct ProbeChurnCounts
{
    glm::uvec4 base{0};
    glm::uvec4 adaptive{0};
    glm::uvec4 dropped{0};
    glm::uvec4 totals{0};
};
static_assert(sizeof(ProbeChurnCounts) == 16u * sizeof(uint32_t));

class ScreenProbeGI
{
public:
    explicit ScreenProbeGI(RenderDevice* device);
    ~ScreenProbeGI();
    bool       Prepare(glm::uvec2 extent, bool useSpecular, bool hardwareTracing, bool temporal, bool refine);
    bool       InitializeHistories();
    void       Record(VoxelGIRenderer&           voxelGI,
                      RenderScene&               scene,
                      WorldRadianceCache&        cache,
                      const HybridGIUniformData& receiver,
                      const Mat4&                projectionView,
                      RHISampler*                sampler,
                      bool                       reset,
                      bool                       pixelReset,
                      bool                       skyLight);
    void       OnRenderGraphExecuted(RenderFrameResult result);
    void       Destroy();
    RDGTexture GetSky() const
    {
        return m_output[0];
    }
    RDGTexture GetBounce() const
    {
        return m_output[1];
    }
    RDGTexture GetSpecular() const
    {
        return m_output[2];
    }
    RDGTexture GetRawSky() const
    {
        return m_gatheredDiffuse[0];
    }
    RDGTexture GetRawBounce() const
    {
        return m_gatheredDiffuse[1];
    }
    const ProbeRadianceCache& GetRadianceCache() const
    {
        return m_radiance;
    }
    void RequestCacheCounts()
    {
        m_radiance.RequestCounts();
    }

    uint32_t GetProbeCount() const
    {
        return m_uniforms.grid.w;
    }
    uint64_t GetRadianceCacheBytes() const
    {
        const uint32_t extraWords =
            m_uniforms.layoutInfo.z > ZEN_SCREEN_PROBE_PROPOSAL_WORDS ? ZEN_SCREEN_PROBE_REFINEMENT_WORDS : 0u;
        return m_radiance.GetRequiredBytes()
             + uint64_t(GetProbeCount()) * extraWords * sizeof(uint32_t) * ZEN_SCREEN_PROBE_HISTORY_FRAMES;
    }
    uint64_t GetHistoryBytes() const
    {
        return uint64_t(GetProbeCount())
                 * (48u + m_uniforms.layoutInfo.x * sizeof(Vec4)
                    + (m_useSpecular ? (ZEN_SCREEN_PROBE_SPECULAR_TEXELS + 1u) * 8u : 0u)
                    + m_uniforms.layoutInfo.z * sizeof(uint32_t))
                 * ZEN_SCREEN_PROBE_HISTORY_FRAMES
             + (m_pixelHistory[0].guide != nullptr ? uint64_t(m_extent.x) * m_extent.y * 2u * (48u + kPixelGuideBytes) : 0u)
             + m_glossy.GetHistoryBytes();
    }
    // The next recorded frame counts its anchor churn for ReadChurnCounts after it is submitted.
    void RequestChurnCounts()
    {
        m_requestChurn = true;
    }
    // Zero unless the last submitted frame counted its churn.
    ProbeChurnCounts ReadChurnCounts() const;

private:
    static constexpr uint32_t kPixelGuideBytes = 3u * sizeof(uint32_t);
    static_assert(ZEN_SCREEN_PROBE_HISTORY_FRAMES % 2u == 0u);
    struct PixelHistorySide
    {
        // Sky, bounce and rough reflections (the last blends only for stateless probes), then the second, ten-frame
        // stage over them that the renderer reads (screen_probe_history.glsl).
        RHITexture* signals[3]{};
        RHITexture* smoothed[3]{};
        RHIBuffer*  guide{nullptr};
    };
    bool               AllocatePixelHistory(glm::uvec2 extent, uint32_t guideBytes);
    void               DestroyPixelHistory();
    void               RecordPixelHistory(VoxelGIRenderer&           voxelGI,
                                          RenderScene&               scene,
                                          const HybridGIUniformData& receiver,
                                          RHISampler*                sampler,
                                          RDGBuffer                  filtered,
                                          bool                       reset);
    void               RecordCacheRays(VoxelGIRenderer&           voxelGI,
                                       RenderScene&               scene,
                                       const WorldRadianceCache&  cache,
                                       const HybridGIUniformData& receiver,
                                       RHISampler*                sampler,
                                       uint32_t                   bits);
    void               RecordClear(RenderGraph& graph) const;
    void               Bind(RDGPassDescBase& pass, const HybridGIUniformData& receiver, RHISampler* sampler) const;
    void               BindHistory(RDGPassDescBase& pass,
                                   const char*      currentName,
                                   const char*      previousName,
                                   RHIBuffer* const (&buffers)[ZEN_SCREEN_PROBE_HISTORY_FRAMES],
                                   bool             initialize = false) const;
    void               Dispatch(RenderGraph& graph, RDGComputePassDesc&& pass, uint32_t groups) const;
    void               BindTrace(RDGPassDescBase&           pass,
                                 VoxelGIRenderer&           voxelGI,
                                 RenderScene&               scene,
                                 const WorldRadianceCache&  cache,
                                 const HybridGIUniformData& receiver,
                                 RHISampler*                sampler) const;
    void               AddTracePass(RDGRayTracingPassDesc&& pass, uint32_t width, uint32_t height) const;
    void               RecordSources(RDGComputePassDesc&        gather,
                                     VoxelGIRenderer&           voxelGI,
                                     RenderScene&               scene,
                                     const HybridGIUniformData& receiver,
                                     RHISampler*                sampler);
    RenderDevice*      m_device;
    GlossyReflections  m_glossy;
    ProbeRadianceCache m_radiance;
    bool               m_useSpecular = false;
    RHIBuffer*         m_probes[ZEN_SCREEN_PROBE_HISTORY_FRAMES]{};
    RHIBuffer*         m_lighting[ZEN_SCREEN_PROBE_HISTORY_FRAMES]{};
    RHIBuffer*         m_specular[ZEN_SCREEN_PROBE_HISTORY_FRAMES]{};
    RHIBuffer*         m_cdf[ZEN_SCREEN_PROBE_HISTORY_FRAMES]{};
    Vec4 m_environmentHistory[ZEN_SCREEN_PROBE_HISTORY_FRAMES]{}, m_orientationHistory[ZEN_SCREEN_PROBE_HISTORY_FRAMES]{};
    Mat4 m_projectionViews[ZEN_SCREEN_PROBE_HISTORY_FRAMES]{};
    PixelHistorySide m_pixelHistory[2];
    RDGTexture       m_gatheredDiffuse[2];
    RDGTexture       m_output[3];
    glm::uvec2       m_extent{0};
    uint32_t         m_current{0};
    uint32_t         m_validHistory{0};
    // Frames submitted since creation; selects the placement jitter of each frame.
    uint32_t m_placementFrame{0};
    bool     m_needsClear{true};
    bool     m_recorded{false};
    // This frame's per-pixel environment sources (RecordSources), when the gather lights them.
    RDGTexture m_sourceVisibility;
    RDGBuffer  m_sourceLights;
    // Whether the last allocation requested a pixel history. Its resources stay null if memory ran out.
    bool m_pixelHistoryRequested{false};
    // Whether the pixel history holds the residual sky without the per-pixel sources, as submitted
    // and as recorded this frame.
    bool m_pixelHistoryResidual{false};
    bool m_recordedResidual{false};
    // Anchor churn counters (ScreenProbeChurnCounts), cleared by placement and filled by the temporal pass.
    RHIBuffer* m_churn{nullptr};
    RHIBuffer* m_churnReadback{nullptr};
    bool       m_requestChurn{false}, m_copiedChurn{false}, m_readyChurn{false};
    struct Uniforms
    {
        Mat4       projectionView{1};
        Mat4       previousProjectionViews[ZEN_SCREEN_PROBE_HISTORY_FRAMES - 1]{};
        glm::uvec4 grid{0};
        Vec4       control{0};
        alignas(16) uint32_t spacing{0};
        uint32_t adaptiveTiles{0};
        uint32_t residualEnvironment{0};
        // Probe placement: jitter offset x in bits 0-7, y in bits 8-15; bit 16 re-places probes every frame, bit 17
        // keeps no probe lighting history; diagnostics: bit 18 skips the diffuse spatial filter, bits 20-23 select a
        // gather diagnostic; candidates: bit 19 filters by projected anchors, bits 24-25 select anchor ownership, bit 26
        // keeps anchors on a still camera.
        uint32_t   placement{0};
        glm::uvec4 layoutInfo{}; // lighting stride, proposal flags, proposal stride, probe sampling pattern
        Vec4       environment[ZEN_SCREEN_PROBE_HISTORY_FRAMES]{};
        Vec4       orientation[ZEN_SCREEN_PROBE_HISTORY_FRAMES]{};
        // Near-field split (ProbeNearFieldRadius in screen_probe.glsl): fixed scene length, on-surface probe spacings,
        // pixel footprint per unit clip depth, mode (VoxelGISettings::ProbeNearField).
        Vec4 nearField{0};
        // Diagnostics of the tap set the gather sees from frame to frame (ProbeGatherDedupe, ProbeAdaptiveMode and
        // ProbeStableAnchors in screen_probe.glsl); x only.
        glm::uvec4 diagnostics{0};
    } m_uniforms;
    static_assert(sizeof(Uniforms) == 352 + 32 * ZEN_SCREEN_PROBE_HISTORY_FRAMES);
};
} // namespace zen::rc
