#pragma once
#include "AssetLib/SceneGeometryPages.h"
#include "ZenFoundation/Utils/SharedPtr.h"
#include "ZenRender/RDG/ResourceRetirement.h"
#include "ZenRender/Scene/SceneVertex.h"

namespace zen::rc
{
// The verified page ordinal determines mesh, material section and LOD
// within a revision. Different assembly UV layouts cannot share a GPU page.
struct GeometryPageKey
{
    zenasset::PackageIdentity model;
    zenasset::PackageIdentity package;
    std::array<uint32_t, 2>   uvSlots;
    uint32_t                  page;
    bool                      operator==(const GeometryPageKey&) const = default;
};

// Additional capacity beyond the always-resident fallback. The UV buffer
// stores one header element before all vertex rows. Triangle records grow
// per placement, even when all placements refer to the same shared page.
struct GeometryCapacity
{
    uint32_t vertices{0};
    uint32_t indices{0};
    uint64_t triangleBytes{0};
    uint64_t StreamBytes(uint32_t uvStride, size_t vertexStride = sizeof(SceneVertex)) const;
    void     Fit(asset::GeometryRange prefix, uint32_t uvStride, uint64_t budget, uint64_t storageLimit);
};

struct GeometryAllocation
{
    GeometryPageKey      key;
    asset::GeometryRange range;
    uint32_t             vertexCount;
    uint32_t             indexCount;
    bool                 ready{false};
};
using GeometryLease = SharedPtr<GeometryAllocation, MultiThreadCounter>;

// Render-owner only. One lease for each pending upload, placement group
// or retained snapshot. The pooled GPU buffers outlive every lease.
class GeometryPagePool
{
public:
    GeometryPagePool(asset::GeometryRange prefix, uint32_t vertices, uint32_t indices);
    GeometryLease Acquire(const GeometryPageKey& key, uint32_t vertices, uint32_t indices);
    void          Collect(const ResourceRetirement& submitted, const RHICompletionSet& completed);
    uint64_t      RetiringBytes(uint32_t uvStride) const;

private:
    struct Span
    {
        uint32_t first;
        uint32_t count;
    };
    class FreeRanges
    {
    public:
        FreeRanges(uint32_t first, uint32_t count);
        size_t   Find(uint32_t count) const;
        uint32_t Take(size_t slot, uint32_t count);
        void     Release(Span span);

    private:
        HeapVector<Span> m_ranges;
    };
    struct Entry
    {
        GeometryLease      allocation;
        ResourceRetirement retirement;
        bool               retiring{false};
    };
    FreeRanges        m_vertices;
    FreeRanges        m_indices;
    HeapVector<Entry> m_entries;
};
} // namespace zen::rc
