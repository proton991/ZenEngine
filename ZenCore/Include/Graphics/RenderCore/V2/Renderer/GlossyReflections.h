#pragma once
#include "ZenRender/RDG/RenderGraph.h"
#include "Graphics/RenderCore/V2/RenderCoreDefs.h"
#include "Math/Math.h"

namespace zen::rc
{
class RenderDevice;
class RenderScene;
class VoxelGIRenderer;
class WorldRadianceCache;
struct HybridReceivers;
struct GlossyLighting;

class GlossyReflections
{
public:
    explicit GlossyReflections(RenderDevice* device);
    ~GlossyReflections();
    bool     Prepare(glm::uvec2 extent);
    void     RecordClear(RenderGraph& graph) const;
    void     RecordTrace(RenderGraph&              graph,
                         VoxelGIRenderer&          voxelGI,
                         RenderScene&              scene,
                         const WorldRadianceCache& cache,
                         const HybridReceivers&    receiver,
                         const GlossyLighting&     glossy,
                         RDGTexture                specular) const;
    void     BindGather(RDGPassDescBase& pass, const GlossyLighting& glossy, bool roughOnly) const;
    void     OnRenderGraphExecuted(RenderFrameResult result);
    void     Destroy();
    uint64_t GetHistoryBytes() const;

private:
    friend struct GlossyReflectionsFeature;
    void                      Bind(RDGPassDescBase&       pass,
                                   const HybridReceivers& receiver,
                                   const RenderScene&     scene,
                                   uint32_t               passParameter = 0) const;
    void                      Dispatch(RenderGraph&         graph,
                                       RDGComputePassDesc&& pass,
                                       glm::uvec2           extent,
                                       glm::uvec2           groupExtent = glm::uvec2(8u)) const;
    void                      BindTrace(RDGPassDescBase&          pass,
                                        VoxelGIRenderer&          voxelGI,
                                        RenderScene&              scene,
                                        const WorldRadianceCache& cache,
                                        const HybridReceivers&    receiver,
                                        const GlossyLighting&     glossy,
                                        RDGTexture                specular,
                                        bool                      fullWriteRaw = true,
                                        bool                      bindEdgeList = false) const;
    static constexpr uint32_t kGlossyHistoryFrames = 12u;
    RenderDevice*             m_device;
    RHIBuffer*                m_history[2]{};
    RHIBuffer*                m_indirectReset{};
    uint64_t                  m_sceneRevision[2]{};
    bool                      m_residualEnvironment[2]{};
    glm::uvec2                m_extent{0};
    uint32_t                  m_current{0};
    uint32_t                  m_stationaryFrames{0};
    uint32_t                  m_nextStationaryFrames{0};
    bool                      m_valid{false};
    bool                      m_recorded{false};
    struct Uniforms
    {
        glm::uvec4 extent{0};
        Vec4       control{0};
        Vec4       projection{0};
    } m_uniforms;
};
} // namespace zen::rc
