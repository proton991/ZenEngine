#pragma once
#include "Graphics/RenderCore/V2/RenderGraph/RenderGraph.h"
#include "Graphics/RenderCore/V2/RenderCoreDefs.h"
#include "Graphics/RenderCore/V2/RenderGraph/RDGResourceManager.h"
#include "Math/Math.h"
#include "Graphics/RenderCore/V2/SceneLighting.h"

namespace zen::rc
{
class RenderDevice;
class RenderScene;
class VoxelGIRenderer;
struct HybridGIUniformData;
struct VoxelGISettings;

struct WorldCacheFrameData
{
    glm::uvec4 schedule{
        0}; // frame + 1, tile side, path count, flags: initialization (1), geometry change (2), compact sky record (4)
    glm::uvec4 lightCount{0}; // local lights, records per cell, indirect intensity bits
    Vec4       localLights[MaxSceneLights + 1]{};
};
static_assert(sizeof(WorldCacheFrameData) == 32 + 16 * (MaxSceneLights + 1));
// Scalar state in the matching WorldCellState storage buffer.
constexpr uint32_t WorldCacheCellBytes = 5u * sizeof(uint32_t);
// Cache statistics and the per-light probe guides with the light snapshot that keeps them (world_cache_lighting.glsl).
constexpr uint32_t WorldCacheLightingBytes =
    (2u + 2u * ((MaxSceneLights + 4u) / 4u) + 4u * (MaxSceneLights + 1u)) * sizeof(Vec4);

class WorldRadianceCache
{
public:
    explicit WorldRadianceCache(RenderDevice* device);
    ~WorldRadianceCache();
    bool Prepare(VoxelGIRenderer& voxelGI, const VoxelGISettings& settings, RenderScene& scene, glm::uvec2 extent, bool reset);
    void Record(VoxelGIRenderer&           voxelGI,
                const VoxelGISettings&     settings,
                RenderScene&               scene,
                const HybridGIUniformData& receiver,
                RHISampler*                sampler);
    void Bind(RDGPassDescBase& pass) const;
    void BindLighting(RDGPassDescBase& pass) const;
    static void BindForwardLookup(RDGPassDescBase& pass, const WorldRadianceCache* cache, RHIBuffer* placeholder);
    void OnRenderGraphExecuted(RenderFrameResult result);
    void Destroy();
    uint32_t GetCapacity() const
    {
        return m_capacity;
    }
    bool IsRecorded() const
    {
        return m_recorded;
    }
    uint64_t   GetRequiredBytes() const;
    RDGTexture RecordDebug(const HybridGIUniformData& receiver, RHISampler* sampler, glm::uvec2 extent) const;

private:
    bool          Allocate(RenderScene& scene, bool reset, uint32_t records, uint64_t pathBytes, uint32_t unusedFrames);
    RenderDevice* m_device;
    RHIBuffer*    m_buffers[5]{};
    glm::uvec2    m_tiles{0};
    uint32_t      m_capacity{0};
    uint32_t      m_records{12}; // Six indirect and six direct records, plus optional sky, seed or normal records.
    uint32_t      m_frame{0};
    uint32_t      m_lightingPolicy{UINT32_MAX};
    uint64_t      m_geometry{0}, m_recordedGeometry{0};
    uint64_t      m_radianceRevision{0}, m_recordedRadianceRevision{0};
    bool          m_needsClear{true};
    bool          m_recorded{false};
    bool          m_keptOverPlanLogged{false}; // A smaller plan left this allocation in place, and the log said so.
    struct Uniforms
    {
        glm::uvec4 limits{0};
        Vec4       camera{0};
        Vec4       previousCamera{0};
        Vec4       grid{0};
    } m_cache;
    static_assert(sizeof(Uniforms) == 64);
    WorldCacheFrameData m_frameData{};
};
} // namespace zen::rc
