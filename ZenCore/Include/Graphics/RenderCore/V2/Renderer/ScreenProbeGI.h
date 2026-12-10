#pragma once
#include "Graphics/RenderCore/V2/RenderGraph/RenderGraph.h"
#include "Graphics/RenderCore/V2/RenderCoreDefs.h"
#include "Math/Math.h"
#include "Graphics/Shared/ScreenProbeGI.h"
#include "Graphics/RenderCore/V2/Renderer/GlossyReflections.h"

namespace zen::rc
{
class RenderDevice;
class RenderScene;
class VoxelGIRenderer;
class WorldRadianceCache;
struct HybridGIUniformData;

// Per-view world-anchored screen-probe history. Persistent resources are committed only after successful submission.
class ScreenProbeGI
{
public:
    explicit ScreenProbeGI(RenderDevice* device);
    ~ScreenProbeGI();
    bool       Prepare(glm::uvec2 extent, bool useSpecular, bool hardwareTracing, bool temporal);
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
    RDGTexture RecordLitRawSky(const HybridGIUniformData& receiver, RHISampler* sampler) const;
    RDGTexture GetRawBounce() const
    {
        return m_gatheredDiffuse[1];
    }

    uint32_t GetProbeCount() const
    {
        return m_uniforms.grid.w;
    }
    uint64_t GetHistoryBytes() const
    {
        return uint64_t(GetProbeCount())
                 * (48u + m_uniforms.layoutInfo.x * sizeof(Vec4) + (m_useSpecular ? ZEN_SCREEN_PROBE_ATLAS_CELLS * 8u : 0u)
                    + m_uniforms.layoutInfo.z * sizeof(uint32_t))
                 * ZEN_SCREEN_PROBE_HISTORY_FRAMES
             + GetPixelHistoryBytes() + m_glossy.GetHistoryBytes();
    }

private:
    static constexpr uint32_t kPixelGuideBytes      = 4u * sizeof(uint32_t);
    static constexpr uint32_t kPixelReflectionBytes = 4u * sizeof(uint32_t);
    static_assert(ZEN_SCREEN_PROBE_HISTORY_FRAMES % 2u == 0u);
    // Both history sides, including directional radiance when reflections are enabled.
    uint64_t GetPixelHistoryBytes() const
    {
        const uint64_t perPixel =
            2u * 8u + kPixelGuideBytes + (m_pixelHistory[0].reflectionColor != nullptr ? kPixelReflectionBytes : 0u);
        return m_pixelHistory[0].guide != nullptr ? uint64_t(m_extent.x) * m_extent.y * 2u * perPixel : 0u;
    }
    struct PixelHistorySide
    {
        RHITexture* diffuse[2]{};
        RHITexture* guide{nullptr};
        RHITexture* reflectionColor{nullptr};
        RHITexture* reflectionMeta{nullptr};
    };
    bool AllocatePixelHistory(glm::uvec2 extent, bool useSpecular);
    void DestroyPixelHistory();
    void RecordPixelHistory(VoxelGIRenderer&           voxelGI,
                            RenderScene&               scene,
                            const HybridGIUniformData& receiver,
                            RHISampler*                sampler,
                            bool                       reset,
                            RDGBuffer                  specTileArgs,
                            RDGBuffer                  specRoughTiles,
                            RDGBuffer                  specGlossyTiles);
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
                                 RHISampler*                sampler,
                                 bool                       occluders    = false,
                                 bool                       bindConeEnv  = true) const;
    void               AddTracePass(RDGRayTracingPassDesc&& pass, uint32_t width, uint32_t height) const;
    void               RecordSources(VoxelGIRenderer&           voxelGI,
                                     RenderScene&               scene,
                                     const HybridGIUniformData& receiver,
                                     RHISampler*                sampler);
    void               RecordDiffuseGather(VoxelGIRenderer&           voxelGI,
                                           RenderScene&               scene,
                                           const HybridGIUniformData& receiver,
                                           RHISampler*                sampler,
                                           RDGBuffer                  filtered);
    void               RecordSpecularGather(VoxelGIRenderer&           voxelGI,
                                            RenderScene&               scene,
                                            const HybridGIUniformData& receiver,
                                            RHISampler*                sampler,
                                            RDGBuffer                  filteredSpecular,
                                            RDGBuffer                  specTileArgs,
                                            RDGBuffer                  specRoughTiles,
                                            RDGBuffer                  specGlossyTiles);
    RDGTexture         CreateSignalImage(RDGResourceManager& resources, const char* name) const;
    RenderDevice*      m_device;
    GlossyReflections  m_glossy;
    RHISampler*        m_linearSampler{nullptr};
    bool               m_useSpecular = false;
    RHIBuffer*         m_probes[ZEN_SCREEN_PROBE_HISTORY_FRAMES]{};
    RHIBuffer*         m_lighting[ZEN_SCREEN_PROBE_HISTORY_FRAMES]{};
    RHIBuffer*         m_specular[ZEN_SCREEN_PROBE_HISTORY_FRAMES]{};
    RHIBuffer*         m_cdf[ZEN_SCREEN_PROBE_HISTORY_FRAMES]{};
    RHIBuffer*         m_activeProbeReset{nullptr};
    Vec4 m_environmentHistory[ZEN_SCREEN_PROBE_HISTORY_FRAMES]{}, m_orientationHistory[ZEN_SCREEN_PROBE_HISTORY_FRAMES]{};
    Mat4 m_projectionViews[ZEN_SCREEN_PROBE_HISTORY_FRAMES]{};
    PixelHistorySide m_pixelHistory[2];
    RDGTexture       m_gatheredDiffuse[2];
    RDGTexture       m_gatheredNoise;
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
    uint64_t m_reflectionSources{0}, m_recordedReflectionSources{0};
    bool     m_pixelHistoryResidual{false};
    bool     m_recordedResidual{false};
    struct Uniforms
    {
        Mat4       projectionView{1};
        Mat4       previousProjectionViews[ZEN_SCREEN_PROBE_HISTORY_FRAMES - 1]{};
        glm::uvec4 grid{0};
        Vec4       control{0};
        alignas(16) uint32_t spacing{0};
        uint32_t adaptiveTiles{0};
        uint32_t residualEnvironment{0};
        // Bit 0: pixel history runs this frame, so ScreenProbeGather keeps probeSky residual.
        uint32_t gatherFlags{0};
        // Lighting stride, sampling phase, proposal stride, probe history frames.
        glm::uvec4 layoutInfo{};
        Vec4       environment[ZEN_SCREEN_PROBE_HISTORY_FRAMES]{};
        Vec4       orientation[ZEN_SCREEN_PROBE_HISTORY_FRAMES]{};
    } m_uniforms;
    static_assert(sizeof(Uniforms) == 64 + 96 * ZEN_SCREEN_PROBE_HISTORY_FRAMES);
};
} // namespace zen::rc
