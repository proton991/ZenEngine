#include "Graphics/RenderCore/GeometryPagePool.h"
#include <algorithm>

namespace zen::rc
{
uint64_t GeometryCapacity::StreamBytes(uint32_t uvStride, size_t vertexStride) const
{
    return uint64_t(vertices) * (vertexStride + sizeof(Vec2) * uvStride) + uint64_t(indices) * sizeof(uint32_t);
}

void GeometryCapacity::Fit(asset::GeometryRange prefix, uint32_t uvStride, uint64_t budget, uint64_t storageLimit)
{
    // Divide the available bytes in the ratio of the highest-detail streams.
    // Each individual buffer is also bounded by device and RHI address limits.
    const uint64_t limit       = std::min<uint64_t>(storageLimit, UINT32_MAX);
    const uint64_t uvSlots     = limit / sizeof(Vec2);
    const uint64_t vertexLimit = uvStride && uvSlots ? std::min(limit / sizeof(SceneVertex), (uvSlots - 1) / uvStride) : 0;
    const uint64_t indexLimit  = limit / sizeof(uint32_t);
    vertices =
        static_cast<uint32_t>(std::min<uint64_t>(vertices, vertexLimit - std::min<uint64_t>(prefix.firstVertex, vertexLimit)));
    indices =
        static_cast<uint32_t>(std::min<uint64_t>(indices, indexLimit - std::min<uint64_t>(prefix.firstIndex, indexLimit)));
    triangleBytes        = std::min(triangleBytes, limit);
    const uint64_t total = StreamBytes(uvStride) + triangleBytes;
    if (total > budget)
    {
        vertices = static_cast<uint32_t>(uint64_t(vertices) * budget / total);
        indices  = static_cast<uint32_t>(uint64_t(indices) * budget / total);
    }
    indices -= indices % 3;
    if (indices < 3 || vertices < 3)
    {
        *this = {};
    }
    else
    {
        triangleBytes = std::min(triangleBytes, budget - StreamBytes(uvStride));
    }
}

GeometryPagePool::FreeRanges::FreeRanges(uint32_t first, uint32_t count)
{
    if (count && count <= UINT32_MAX - first)
    {
        m_ranges.push_back({first, count});
    }
}

size_t GeometryPagePool::FreeRanges::Find(uint32_t count) const
{
    size_t best = SIZE_MAX;
    for (size_t i = 0; i < m_ranges.size(); ++i)
    {
        if (count <= m_ranges[i].count && (best == SIZE_MAX || m_ranges[i].count < m_ranges[best].count))
        {
            best = i;
            if (count == m_ranges[i].count)
            {
                break;
            }
        }
    }
    return best;
}

uint32_t GeometryPagePool::FreeRanges::Take(size_t slot, uint32_t count)
{
    Span&          range  = m_ranges[slot];
    const uint32_t first  = range.first;
    range.first          += count;
    range.count          -= count;
    if (!range.count)
    {
        m_ranges.erase(m_ranges.begin() + slot);
    }
    return first;
}

void GeometryPagePool::FreeRanges::Release(Span span)
{
    // Every release originates from exactly one prior acquisition. Join both
    // neighbors so a large page can reclaim adjacent smaller allocations.
    size_t position = 0;
    while (position < m_ranges.size() && m_ranges[position].first < span.first)
    {
        ++position;
    }
    if (position < m_ranges.size() && span.first + span.count == m_ranges[position].first)
    {
        span.count += m_ranges[position].count;
        m_ranges.erase(m_ranges.begin() + position);
    }
    if (position > 0 && m_ranges[position - 1].first + m_ranges[position - 1].count == span.first)
    {
        m_ranges[position - 1].count += span.count;
    }
    else
    {
        m_ranges.push_back(span);
        std::rotate(m_ranges.begin() + position, m_ranges.end() - 1, m_ranges.end());
    }
}

GeometryPagePool::GeometryPagePool(asset::GeometryRange prefix, uint32_t vertices, uint32_t indices) :
    m_vertices(prefix.firstVertex, vertices), m_indices(prefix.firstIndex, indices)
{}

GeometryLease GeometryPagePool::Acquire(const GeometryPageKey& key, uint32_t vertices, uint32_t indices)
{
    GeometryLease lease;
    bool          available = vertices >= 3 && indices >= 3 && indices % 3 == 0;
    for (const Entry& entry : m_entries)
    {
        if (entry.allocation->key == key)
        {
            if (available && !entry.retiring && entry.allocation->vertexCount == vertices
                && entry.allocation->indexCount == indices)
            {
                lease = entry.allocation;
            }
            available = false;
            break;
        }
    }
    if (available)
    {
        const size_t vertexSpan = m_vertices.Find(vertices);
        const size_t indexSpan  = m_indices.Find(indices);
        if (vertexSpan != SIZE_MAX && indexSpan != SIZE_MAX)
        {
            lease              = MakeShared<GeometryAllocation, MultiThreadCounter>();
            lease->key         = key;
            lease->range       = {m_vertices.Take(vertexSpan, vertices), m_indices.Take(indexSpan, indices)};
            lease->vertexCount = vertices;
            lease->indexCount  = indices;
            m_entries.push_back({lease, {}, false});
        }
    }
    return lease;
}

void GeometryPagePool::Collect(const ResourceRetirement& submitted, const RHICompletionSet& completed)
{
    size_t retained = 0;
    for (size_t i = 0; i < m_entries.size(); ++i)
    {
        Entry& entry = m_entries[i];
        if (!entry.retiring && entry.allocation.Unique())
        {
            entry.retirement = submitted;
            entry.retiring   = true;
        }
        if (entry.retiring && entry.retirement.IsCompleteAt(completed))
        {
            const GeometryAllocation& page = *entry.allocation;
            m_vertices.Release({page.range.firstVertex, page.vertexCount});
            m_indices.Release({page.range.firstIndex, page.indexCount});
        }
        else
        {
            if (retained != i)
            {
                m_entries[retained] = std::move(entry);
            }
            ++retained;
        }
    }
    m_entries.resize(retained);
}

uint64_t GeometryPagePool::RetiringBytes(uint32_t uvStride) const
{
    uint64_t bytes = 0;
    for (const Entry& entry : m_entries)
    {
        if (entry.retiring)
        {
            const GeometryAllocation& page  = *entry.allocation;
            bytes                          += GeometryCapacity{page.vertexCount, page.indexCount}.StreamBytes(uvStride);
        }
    }
    return bytes;
}
} // namespace zen::rc
