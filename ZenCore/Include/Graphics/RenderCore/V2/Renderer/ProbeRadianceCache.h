#pragma once
#include "Graphics/RenderCore/V2/RenderGraph/RenderGraph.h"
#include "Graphics/Shared/ProbeRadianceCache.h"
#include "Math/Math.h"

namespace zen::rc
{
class RenderDevice;

// The directional clipmaps used by screen probes. Camera and frame advance only on submission.
class ProbeRadianceCache
{
public:
    explicit ProbeRadianceCache(RenderDevice* device);
    ~ProbeRadianceCache();
    bool Prepare(bool enabled, const Vec4& camera, float cellSize, uint64_t geometry, uint32_t mode);
    void Destroy();
    void OnRenderGraphExecuted(RenderFrameResult result);
    void BindLookup(RDGPassDescBase& pass) const;
    void BindUpdate(RDGPassDescBase& pass, uint32_t chunk, bool integrate = false) const;
    // The mark pass names its program and binds the probes that mark their cells; the cache adds its own bindings.
    // `lumenBudget` spends Lumen's update budget instead of the anchored probes' (probe_cache_budget.glsl).
    void RecordSchedule(RDGComputePassDesc&& mark, uint32_t probes, RDGComputePassDesc* prefetch, bool lumenBudget);
    void RequestCounts()
    {
        m_requestCounts = true;
    }
    glm::uvec4 ReadCounts(uint32_t& prefetched) const;
    uint64_t   GetRequiredBytes() const;
    uint32_t   Capacity() const
    {
        return m_capacity;
    }
    RHIBuffer* IndirectArgs() const
    {
        return m_buffers[Dispatch];
    }

private:
    enum Buffer
    {
        Grid,
        Slots,
        Work,
        Atlas,
        Hits,
        Dispatch,
        BufferCount
    };
    struct Uniforms
    {
        Vec4       cameraCell{};
        Vec4       previousCamera{};
        glm::uvec4 control{};
    } m_uniforms;
    void          BindGrid(RDGPassDescBase& pass) const;
    bool          Allocate(uint32_t capacity);
    void          ReleaseBuffers();
    RenderDevice* m_device;
    RHIBuffer*    m_buffers[BufferCount]{};
    RHIBuffer*    m_readback{nullptr};
    uint32_t      m_capacity{0};
    uint32_t      m_frame{0};
    uint32_t      m_budgetCountdown{0};
    uint64_t      m_geometry{0}, m_recordedGeometry{0};
    bool          m_recorded{false};
    bool          m_requestCounts{false}, m_copiedCounts{false}, m_readyCounts{false};
};
} // namespace zen::rc
