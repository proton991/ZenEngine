#pragma once
#include "Graphics/RenderCore/GeometryPagePool.h"
#include "AssetLib/SurfaceGeometry.h"
#include "Graphics/RenderCore/RenderScene.h"
#include "Graphics/RenderCore/StreamingView.h"
#include "ZenFoundation/Utils/ThreadPool.h"

namespace zen::rc
{
struct TangentMapping
{
    int32_t                   set{-1};
    asset::TangentUVTransform transform;
    TangentMapping() = default;
    explicit TangentMapping(const sg::MaterialData& material);
};

// Decoding never follows scene pointers. The owner snapshots material UV
// selection and reserves the destination range before scheduling the read.
struct GeometryPayload
{
    asset::GeometryStreams streams;
    HeapVector<Vec2>       uv;
    zenasset::Status       status;
    static GeometryPayload Read(const asset::GeometryModel&   model,
                                uint32_t                      page,
                                uint32_t                      firstVertex,
                                uint32_t                      stride,
                                TangentMapping                tangent,
                                const zenasset::Cancellation& cancellation);
};

// Owned by a single RenderScene. The source and its borrowed mesh bindings
// outlive all page reads. Only the render owner changes GPU ranges.
class GeometryStreaming
{
public:
    GeometryStreaming(const SharedPtr<const asset::SceneGeometryPages, MultiThreadCounter>& pages,
                      asset::GeometryRange                                                  prefix,
                      GeometryCapacity                                                      room);
    ~GeometryStreaming()
    {
        for (Section& section : m_sections)
        {
            if (section.read)
            {
                section.read->cancel.Cancel();
            }
        }
        // Tasks borrow the model and the cancellation flag.
        m_workers.Stop(true);
    }
    void                          AddInstance(uint32_t source, uint32_t slot);
    void                          Tick(RenderScene& scene, const StreamingView& view, Vec3 eye);
    const GeometryStreamingStats& Stats() const
    {
        return m_stats;
    }

private:
    struct Request
    {
        zenasset::Cancellation       cancel;
        GeometryLease                lease;
        uint32_t                     level{0};
        uint64_t                     bytes{0};
        std::future<GeometryPayload> future;
        GeometryPayload              payload;
    };
    struct Section
    {
        // Dynamic world slots share the prototype's immutable mesh bindings.
        HeapVector<uint32_t> placements;
        uint32_t           current{0};
        uint32_t           wanted{UINT32_MAX};
        uint32_t           target{0};
        uint32_t           next{0};
        uint64_t           retryAfter{0};
        float              priority{0};
        bool               visible{false};
        GeometryLease      active;
        UniquePtr<Request> read;
    };
    uint64_t RecordBytes(uint32_t index, uint32_t level) const;
    void Select(const RenderScene& scene, const StreamingView& view, const StreamingView& future, bool cut, uint32_t stride);
    void Schedule(uint32_t stride);
    bool     Stage(RenderScene& scene, Request& read);
    void     Gather(RenderScene& scene);
    void Bind(RenderScene& scene, bool restore);
    void Publish(RenderScene& scene);
    void UpdateStats(uint32_t stride);
    void DropRead(Section& section);
    SharedPtr<const asset::SceneGeometryPages, MultiThreadCounter> m_pages;
    GeometryPagePool                                               m_pool;
    GeometryCapacity                                               m_capacity;
    HeapVector<Section>                                            m_sections;
    HeapVector<uint32_t>                                           m_order;
    HeapVector<uint32_t>                                           m_changes;
    ThreadPool<void, uint32_t>                                     m_workers{2};
    GeometryStreamingStats                                         m_stats;
    Vec3                                                           m_previousEye{0};
    Vec3                                                           m_previousForward{0};
    uint64_t                                                       m_tick{0};
    uint64_t                                                       m_lastPublication{0};
};
} // namespace zen::rc
