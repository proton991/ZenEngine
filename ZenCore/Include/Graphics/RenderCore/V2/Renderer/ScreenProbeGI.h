#pragma once
#include "Graphics/RenderCore/V2/RenderGraph/RenderGraph.h"
#include "Graphics/RenderCore/V2/RenderCoreDefs.h"
#include "Math/Math.h"
#include "Graphics/Shared/ScreenProbeGI.h"
#include "Graphics/Shared/LumenProbeGI.h"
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
// The Lumen mode (Doc/HybridGI/LumenProbeModePlan.md) records its own path with its own buffers and programs.
class ScreenProbeGI
{
public:
    explicit ScreenProbeGI(RenderDevice* device);
    ~ScreenProbeGI();
    bool       Prepare(glm::uvec2 extent, bool useSpecular, bool hardwareTracing, bool temporal, bool refine, bool lumen);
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
        return m_lumen ? uint64_t(GetProbeCount()) * kLumenHistoryBytes * std::size(m_lumenProbes) + GetPixelHistoryBytes()
                             + m_glossy.GetHistoryBytes()
                       : GetAnchoredHistoryBytes();
    }

private:
    static constexpr uint32_t kPixelGuideBytes = 3u * sizeof(uint32_t);
    // Per Lumen probe and side: its record and its radiance luminance per octahedral texel.
    static constexpr uint32_t kLumenHistoryBytes = 48u + ZEN_LUMEN_PROBE_RAYS * sizeof(float);
    static_assert(ZEN_SCREEN_PROBE_HISTORY_FRAMES % 2u == 0u);
    uint64_t GetAnchoredHistoryBytes() const
    {
        return uint64_t(GetProbeCount())
                 * (48u + m_uniforms.layoutInfo.x * sizeof(Vec4)
                    + (m_useSpecular ? (ZEN_SCREEN_PROBE_SPECULAR_TEXELS + 1u) * 8u : 0u)
                    + m_uniforms.layoutInfo.z * sizeof(uint32_t))
                 * ZEN_SCREEN_PROBE_HISTORY_FRAMES
             + GetPixelHistoryBytes() + m_glossy.GetHistoryBytes();
    }
    // Both sides of the pixel history: sky and bounce, the Lumen mode's specular and short-range AO, and the per-pixel
    // guide.
    uint64_t GetPixelHistoryBytes() const
    {
        const uint64_t signals  = m_pixelHistory[0].specular != nullptr ? 3u : 2u;
        const uint64_t aoBytes  = m_pixelHistory[0].ao != nullptr ? sizeof(uint32_t) : 0u;
        const uint64_t perPixel = signals * 8u + aoBytes + kPixelGuideBytes;
        return m_pixelHistory[0].guide != nullptr ? uint64_t(m_extent.x) * m_extent.y * 2u * perPixel : 0u;
    }
    struct PixelHistorySide
    {
        RHITexture* diffuse[2]{};
        // The Lumen mode keeps rough specular and its short-range AO (a packed bent normal) in its pixel history too.
        RHITexture* specular{nullptr};
        RHITexture* ao{nullptr};
        RHIBuffer*  guide{nullptr};
    };
    bool AllocatePixelHistory(glm::uvec2 extent, uint32_t guideBytes, bool specular, bool ambientOcclusion);
    bool PrepareAnchored(glm::uvec2 extent, bool useSpecular, bool hardwareTracing, bool temporal, bool refine);
    bool PrepareLumen(glm::uvec2 extent, bool useSpecular, bool temporal);
    void RecordAnchored(VoxelGIRenderer&           voxelGI,
                        RenderScene&               scene,
                        WorldRadianceCache&        cache,
                        const HybridGIUniformData& receiver,
                        const Mat4&                projectionView,
                        RHISampler*                sampler,
                        bool                       reset,
                        bool                       pixelReset,
                        bool                       skyLight);
    void RecordLumen(VoxelGIRenderer&           voxelGI,
                     RenderScene&               scene,
                     WorldRadianceCache&        cache,
                     const HybridGIUniformData& receiver,
                     const Mat4&                projectionView,
                     RHISampler*                sampler,
                     bool                       reset,
                     bool                       pixelReset,
                     bool                       skyLight);
    // Lumen's short-range AO, traced at half resolution into a transient image of packed bent normals.
    RDGTexture RecordLumenAO(VoxelGIRenderer&           voxelGI,
                             RenderScene&               scene,
                             const HybridGIUniformData& receiver,
                             RHISampler*                sampler) const;
    // receiver's sampling.w says whether last frame's pixel history is valid (RecordLumen). ao is RecordLumenAO's trace.
    void RecordLumenHistory(VoxelGIRenderer&           voxelGI,
                            RenderScene&               scene,
                            const HybridGIUniformData& receiver,
                            RHISampler*                sampler,
                            RDGTexture                 ao);
    void DestroyPixelHistory();
    void RecordPixelHistory(VoxelGIRenderer&           voxelGI,
                            RenderScene&               scene,
                            const HybridGIUniformData& receiver,
                            RHISampler*                sampler,
                            RDGBuffer                  filtered,
                            bool                       reset);
    void RecordCacheRays(VoxelGIRenderer&           voxelGI,
                         RenderScene&               scene,
                         const WorldRadianceCache&  cache,
                         const HybridGIUniformData& receiver,
                         RHISampler*                sampler,
                         uint32_t                   bits);
    void RecordClear(RenderGraph& graph) const;
    // probes is the content guarantee of this frame's probe records, for a pass that writes all of them.
    void               Bind(RDGPassDescBase&           pass,
                            const HybridGIUniformData& receiver,
                            RHISampler*                sampler,
                            RDGContentGuarantee        probes = RDGContentGuarantee::eNone) const;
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
    RDGComputePassDesc BeginGather(const char*                mode,
                                   VoxelGIRenderer&           voxelGI,
                                   RenderScene&               scene,
                                   const HybridGIUniformData& receiver,
                                   RHISampler*                sampler);
    void               FinishGather(RDGComputePassDesc&& gather, uint32_t groupSize);
    RDGTexture         CreateSignalImage(RDGResourceManager& resources, const char* name) const;
    RenderDevice*      m_device;
    GlossyReflections  m_glossy;
    ProbeRadianceCache m_radiance;
    bool               m_useSpecular = false;
    RHIBuffer*         m_probes[ZEN_SCREEN_PROBE_HISTORY_FRAMES]{};
    RHIBuffer*         m_lighting[ZEN_SCREEN_PROBE_HISTORY_FRAMES]{};
    RHIBuffer*         m_specular[ZEN_SCREEN_PROBE_HISTORY_FRAMES]{};
    RHIBuffer*         m_cdf[ZEN_SCREEN_PROBE_HISTORY_FRAMES]{};
    // The Lumen mode's probe records, this frame's and last frame's. They are re-placed every frame.
    bool       m_lumen{false};
    RHIBuffer* m_lumenProbes[2]{};
    // The luminance of each Lumen probe's filtered radiance per octahedral texel, this frame's and last frame's. Last
    // frame's guides this frame's ray directions (Lumen's lighting PDF).
    RHIBuffer* m_lumenLuminance[2]{};
    // Submitted Lumen frames. It selects the probe side and the placement jitter, and advances on a still camera too.
    uint32_t m_lumenFrame{0};
    // Whether last frame's Lumen side holds a submitted frame's probes, and that frame's view.
    bool m_lumenHistory{false};
    Mat4 m_lumenPreviousView{1};
    Vec4 m_environmentHistory[ZEN_SCREEN_PROBE_HISTORY_FRAMES]{}, m_orientationHistory[ZEN_SCREEN_PROBE_HISTORY_FRAMES]{};
    Mat4 m_projectionViews[ZEN_SCREEN_PROBE_HISTORY_FRAMES]{};
    PixelHistorySide m_pixelHistory[2];
    RDGTexture       m_gatheredDiffuse[2];
    RDGTexture       m_output[3];
    glm::uvec2       m_extent{0};
    uint32_t         m_current{0};
    uint32_t         m_validHistory{0};
    bool             m_needsClear{true};
    bool             m_recorded{false};
    // This frame's per-pixel environment sources (RecordSources), when the gather lights them.
    RDGTexture m_sourceVisibility;
    RDGBuffer  m_sourceLights;
    // Whether the last allocation requested a pixel history. Its resources stay null if memory ran out.
    bool m_pixelHistoryRequested{false};
    // Whether the pixel history holds the residual sky without the per-pixel sources, as submitted
    // and as recorded this frame.
    bool m_pixelHistoryResidual{false};
    bool m_recordedResidual{false};
    struct Uniforms
    {
        Mat4       projectionView{1};
        Mat4       previousProjectionViews[ZEN_SCREEN_PROBE_HISTORY_FRAMES - 1]{};
        glm::uvec4 grid{0};
        Vec4       control{0}; // Lumen: scene scale, last frame's probes valid, per-ray clamp, world units per metre
        alignas(16) uint32_t spacing{0};
        uint32_t   adaptiveTiles{0};
        uint32_t   residualEnvironment{0};
        uint32_t   placement{0}; // The Lumen probes' jitter frame; zero for the anchored probes.
        // Lighting stride, proposal flags, proposal stride, Anchored history frames or Lumen sampling phase.
        glm::uvec4 layoutInfo{};
        Vec4       environment[ZEN_SCREEN_PROBE_HISTORY_FRAMES]{};
        Vec4       orientation[ZEN_SCREEN_PROBE_HISTORY_FRAMES]{};
    } m_uniforms;
    static_assert(sizeof(Uniforms) == 320 + 32 * ZEN_SCREEN_PROBE_HISTORY_FRAMES);
};
} // namespace zen::rc
