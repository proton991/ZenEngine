#include "Graphics/RenderCore/GeometryStreaming.h"
#include "ZenRender/Runtime/RenderDevice.h"
#include "ZenRender/Runtime/StagingUploadQueue.h"
#include <algorithm>
#include <chrono>
#include <numeric>
#include "Utils/Errors.h"

namespace zen::rc
{
TangentMapping::TangentMapping(const sg::MaterialData& material)
{
    if (material.normalTexIndex >= 0)
    {
        set            = std::max(0, material.normalTexSet);
        transform.row0 = material.textureTransforms[2].row0;
        transform.row1 = material.textureTransforms[2].row1;
    }
    else if (material.featureTextures[6].properties.x >= 0.0f || material.iridescenceAnisotropy.z > 0.0f)
    {
        set = std::max(0, material.bcTexSet);
    }
}

GeometryPayload GeometryPayload::Read(const asset::GeometryModel&   model,
                                      uint32_t                      page,
                                      uint32_t                      firstVertex,
                                      uint32_t                      stride,
                                      TangentMapping                tangent,
                                      const zenasset::Cancellation& cancellation)
{
    GeometryPayload        result;
    zenasset::GeometryPage decoded;
    result.status = model.pages.Read(page, decoded, {}, &cancellation);
    if (result.status.Succeeded()
        && (stride < 2 || decoded.vertices.size() > UINT32_MAX - firstVertex
            || decoded.vertices.size() > UINT32_MAX / sizeof(Vec2) / stride))
    {
        result.status = {zenasset::StatusCode::ResourceLimit, "Geometry page exceeds destination range"};
    }
    if (result.status.Succeeded())
    {
        result.streams.uvRowSize = stride;
        result.streams.vertices.reserve(decoded.vertices.size());
        result.streams.indices.reserve(decoded.indices.size());
        result.uv.reserve(decoded.vertices.size() * stride);
        if (!result.streams.Append(model, decoded, &result.uv))
        {
            result.status = {zenasset::StatusCode::InvalidData, "Geometry page conversion failed"};
        }
    }
    if (result.status.Succeeded() && !cancellation.IsCancelled())
    {
        if (tangent.set >= 0)
        {
            HeapVector<Vec2> scratch;
            if (tangent.set > 0 && static_cast<uint32_t>(tangent.set) < stride)
            {
                scratch.reserve(result.streams.vertices.size());
                for (size_t i = 0; i < result.streams.vertices.size(); ++i)
                {
                    scratch.push_back(result.uv[i * stride + tangent.set]);
                }
            }
            asset::GenerateSmoothTangents(result.streams.vertices, result.streams.indices, 0,
                                          static_cast<uint32_t>(result.streams.indices.size()), MakeVecView(scratch),
                                          tangent.transform);
        }
        // The package reader validated every local index against the vertex
        // count. Tangent construction above must still use the local indices.
        for (uint32_t& index : result.streams.indices)
        {
            index += firstVertex;
        }
    }
    if (result.status.Succeeded() && cancellation.IsCancelled())
    {
        result.status = {zenasset::StatusCode::Cancelled, "Geometry page read cancelled"};
    }
    return result;
}

namespace
{
constexpr uint32_t MaxReads        = 32;
constexpr uint64_t MaxPayloadBytes = 24ull << 20;

// Requests retain decoded asset vertices until the render thread stages
// them. The read budget must cover the larger CPU representation.
uint64_t ReadBytes(const zenasset::GeometryLevel& level, uint32_t stride)
{
    return GeometryCapacity{level.vertexCount, level.indexCount}.StreamBytes(stride, sizeof(asset::Vertex));
}
} // namespace

GeometryStreaming::GeometryStreaming(const SharedPtr<const asset::SceneGeometryPages, MultiThreadCounter>& pages,
                                     asset::GeometryRange                                                  prefix,
                                     GeometryCapacity                                                      room) :
    m_pages(pages),
    m_pool(prefix, room.vertices, room.indices),
    m_capacity(room),
    m_sections(pages->sections.size()),
    m_order(pages->sections.size())
{
    m_stats.tracked = static_cast<uint32_t>(m_sections.size());
    std::iota(m_order.begin(), m_order.end(), 0u);
    for (uint32_t i : m_order)
    {
        m_sections[i].current = pages->sections[i].levelCount - 1;
        m_sections[i].placements = pages->sections[i].placements;
    }
}

void GeometryStreaming::AddInstance(uint32_t source, uint32_t slot)
{
    for (uint32_t index : m_order)
    {
        const HeapVector<uint32_t>& initial = m_pages->sections[index].placements;
        if (std::find(initial.begin(), initial.end(), source) != initial.end())
        {
            Section&       state    = m_sections[index];
            const uint64_t previous = RecordBytes(index, state.current);
            state.placements.push_back(slot);
            m_stats.triangleBytes += RecordBytes(index, state.current) - previous;
        }
    }
}

uint64_t GeometryStreaming::RecordBytes(uint32_t index, uint32_t level) const
{
    const asset::GeometrySection&                  section = m_pages->sections[index];
    const std::span<const zenasset::GeometryLevel> levels  = m_pages->Levels(section);
    return (levels[level].indexCount - levels.back().indexCount) / 3 * m_sections[index].placements.size() * sizeof(glm::uvec4);
}

void GeometryStreaming::Select(const RenderScene&   scene,
                               const StreamingView& view,
                               const StreamingView& future,
                               bool                 cut,
                               uint32_t             stride)
{
    for (uint32_t index : m_order)
    {
        Section&                                       state    = m_sections[index];
        const asset::GeometrySection&                  section  = m_pages->sections[index];
        const std::span<const zenasset::GeometryLevel> levels   = m_pages->Levels(section);
        const uint32_t                                 previous = cut ? UINT32_MAX : state.wanted;
        state.visible                                           = false;
        state.wanted                                            = section.levelCount - 1;
        state.priority                                          = 0;
        state.target                                            = state.wanted;
        for (uint32_t instance : state.placements)
        {
            if (scene.GetInstanceMask(instance))
            {
                const Mat4&          model   = scene.GetInstanceTransform(instance);
                const GeometryDemand demand  = view.SelectGeometry(levels, model, previous, scene.m_geometryErrorPixels);
                state.visible               |= demand.visible;
                state.wanted                 = std::min(state.wanted, demand.level);
                state.target                 = std::min(state.target, demand.level);
                state.priority               = std::max(state.priority, demand.fallbackError);
                if (!cut)
                {
                    // Reserve early for a visible destination without counting
                    // the predicted need as a miss for the current frame.
                    const GeometryDemand predicted =
                        future.SelectGeometry(levels, model, previous, scene.m_geometryErrorPixels);
                    if (predicted.visible)
                    {
                        state.target   = std::min(state.target, predicted.level);
                        state.priority = std::max(state.priority, predicted.fallbackError);
                    }
                }
            }
        }
    }
    std::sort(m_order.begin(), m_order.end(), [this](uint32_t a, uint32_t b) {
        const Section& left  = m_sections[a];
        const Section& right = m_sections[b];
        return left.visible != right.visible   ? left.visible
             : left.priority != right.priority ? left.priority > right.priority
                                               : a < b;
    });
    // Allocate a target working set independently of read completion order.
    // Under pressure choose the best fitting coarser page before falling back.
    GeometryCapacity free = m_capacity;
    for (uint32_t index : m_order)
    {
        Section&                                       state  = m_sections[index];
        const std::span<const zenasset::GeometryLevel> levels = m_pages->Levels(m_pages->sections[index]);
        while (state.target + 1 < levels.size())
        {
            const zenasset::GeometryLevel& page    = levels[state.target];
            const uint64_t                 records = RecordBytes(index, state.target);
            if (page.vertexCount <= free.vertices && page.indexCount <= free.indices && records <= free.triangleBytes
                && ReadBytes(page, stride) <= MaxPayloadBytes)
            {
                free.vertices      -= page.vertexCount;
                free.indices       -= page.indexCount;
                free.triangleBytes -= records;
                break;
            }
            ++state.target;
        }
        if (state.read && state.target != state.read->level && !state.read->cancel.IsCancelled())
        {
            state.read->cancel.Cancel();
            ++m_stats.cancellations;
        }
    }
}

void GeometryStreaming::Schedule(uint32_t stride)
{
    for (uint32_t index : m_order)
    {
        if (m_stats.readJobs >= MaxReads)
        {
            break;
        }
        Section&                      state   = m_sections[index];
        const asset::GeometrySection& section = m_pages->sections[index];
        if (state.read || state.target == state.current || state.target + 1 == section.levelCount || state.retryAfter > m_tick)
        {
            continue;
        }
        const asset::GeometryModel&    model = m_pages->models[section.model];
        const zenasset::GeometryLevel& page  = m_pages->Levels(section)[state.target];
        const uint64_t                 bytes = ReadBytes(page, stride);
        if (bytes > MaxPayloadBytes - m_stats.readBytes)
        {
            continue;
        }
        const uint32_t        ordinal = section.firstPage + state.target;
        const GeometryPageKey key{model.revision, model.pageRevision, model.uvSlots, ordinal};
        GeometryLease         lease = m_pool.Acquire(key, page.vertexCount, page.indexCount);
        if (!lease)
        {
            ++m_stats.deferrals;
            continue;
        }
        state.read    = MakeUnique<Request>();
        Request& read = *state.read;
        read.level    = state.target;
        read.bytes    = bytes;
        read.lease    = std::move(lease);
        const TangentMapping tangent(section.bindings.front()->GetMaterial()->data);
        read.future = m_workers.Push(&GeometryPayload::Read, std::cref(model), ordinal, read.lease->range.firstVertex, stride,
                                     tangent, std::cref(read.cancel));
        ++m_stats.readJobs;
        m_stats.readBytes += bytes;
    }
}

void GeometryStreaming::DropRead(Section& section)
{
    m_stats.readBytes -= section.read->bytes;
    --m_stats.readJobs;
    section.read.Reset();
}

bool RenderScene::StageGeometryRange(uint32_t                         vertex,
                                     uint32_t                         first,
                                     const HeapVector<asset::Vertex>& vertices,
                                     const HeapVector<uint32_t>&      indices,
                                     const HeapVector<Vec2>&          uv)
{
    const uint32_t stride = GetUVSetCount();
    const uint64_t row    = 1 + uint64_t(vertex) * stride;
    bool valid            = GetVertexBuffer() && GetUVBuffer() && GetIndexBuffer() && stride
                         && vertices.size() <= UINT32_MAX / sizeof(SceneVertex) && indices.size() <= UINT32_MAX / sizeof(uint32_t)
                         && uv.size() <= UINT32_MAX / sizeof(Vec2) && uv.size() == vertices.size() * stride
                         && row <= UINT32_MAX / sizeof(Vec2) && vertex <= UINT32_MAX / sizeof(SceneVertex)
                         && first <= UINT32_MAX / sizeof(uint32_t);
    if (valid)
    {
        const StagingUploadQueue::BufferWrite writes[] = {
            {GetVertexBuffer(), uint32_t(vertex * sizeof(SceneVertex)), uint32_t(vertices.size() * sizeof(SceneVertex)),
             SceneVertexSource(vertices)},
            {GetUVBuffer(), uint32_t(row * sizeof(Vec2)), uint32_t(uv.size() * sizeof(Vec2)),
             reinterpret_cast<const uint8_t*>(uv.data())},
            {GetIndexBuffer(), uint32_t(first * sizeof(uint32_t)), uint32_t(indices.size() * sizeof(uint32_t)),
             reinterpret_cast<const uint8_t*>(indices.data())}};
        valid = m_pRenderDevice->GetUploadQueue()->TryEnqueueStreamingBuffers(writes);
    }
    if (valid)
    {
        if (m_vertices.size() < vertex + vertices.size())
        {
            m_vertices.resize(vertex + vertices.size());
            m_dirtyShadowVertices.resize(m_vertices.size());
            m_uvCoordinates.resize(row + uv.size());
        }
        if (m_indices.size() < first + indices.size())
        {
            m_indices.resize(first + indices.size());
        }
        std::copy(vertices.begin(), vertices.end(), m_vertices.begin() + vertex);
        std::copy(indices.begin(), indices.end(), m_indices.begin() + first);
        std::copy(uv.begin(), uv.end(), m_uvCoordinates.begin() + row);
    }
    return valid;
}

bool GeometryStreaming::Stage(RenderScene& scene, Request& read)
{
    GeometryAllocation& page = *read.lease;
    if (!page.ready)
    {
        const asset::GeometryStreams& data = read.payload.streams;
        if (scene.StageGeometryRange(page.range.firstVertex, page.range.firstIndex, data.vertices, data.indices,
                                     read.payload.uv))
        {
            m_stats.uploadedBytes  += GeometryCapacity{page.vertexCount, page.indexCount}.StreamBytes(scene.GetUVSetCount());
            page.ready             = true;
        }
    }
    return page.ready;
}

void GeometryStreaming::Gather(RenderScene& scene)
{
    m_changes.clear();
    const uint64_t storage    = scene.m_pRenderDevice->GetGPUInfo().maxStorageBufferRange;
    const uint64_t baseline   = uint64_t(scene.GetTriangleRecordCount()) * sizeof(glm::uvec4) - m_stats.triangleBytes;
    const uint64_t limit      = std::min(m_capacity.triangleBytes, storage - std::min(storage, baseline));
    uint64_t       additional = m_stats.triangleBytes;
    // Apply demotions first so their placement records can pay for promotions
    // in the same snapshot. The immutable fallback needs no transfer.
    for (uint32_t pass = 0; pass < 2; ++pass)
    {
        for (uint32_t index : m_order)
        {
            Section& state = m_sections[index];
            if ((state.target < state.current) != (pass == 1))
            {
                continue;
            }
            const uint32_t fallback = m_pages->sections[index].levelCount - 1;
            state.next              = state.current;
            if (state.read)
            {
                Request& read = *state.read;
                if (read.future.valid())
                {
                    if (read.future.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
                    {
                        continue;
                    }
                    read.payload = read.future.get();
                }
                if (read.cancel.IsCancelled() || !read.payload.status.Succeeded())
                {
                    if (!read.cancel.IsCancelled())
                    {
                        LOGW("Geometry page {} unavailable: {}", read.lease->key.page, read.payload.status.message);
                        ++m_stats.failures;
                        state.retryAfter = m_tick + 120;
                    }
                    DropRead(state);
                }
            }
            if (state.target == state.current)
            {
                continue;
            }
            const uint64_t afterRelease = additional - RecordBytes(index, state.current);
            if (state.target == fallback || (state.target > state.current && !state.read && state.retryAfter <= m_tick))
            {
                state.next = fallback;
            }
            else if (state.read)
            {
                if (afterRelease + RecordBytes(index, state.target) <= limit && Stage(scene, *state.read))
                {
                    state.next = state.target;
                }
                else
                {
                    ++m_stats.deferrals;
                }
            }
            if (state.next != state.current)
            {
                additional = afterRelease + RecordBytes(index, state.next);
                m_changes.push_back(index);
            }
        }
    }
}

void GeometryStreaming::Bind(RenderScene& scene, bool restore)
{
    for (uint32_t index : m_changes)
    {
        const asset::GeometrySection& section = m_pages->sections[index];
        const Section&                state   = m_sections[index];
        const uint32_t                level   = restore ? state.current : state.next;
        asset::GeometryRange          range   = section.fallback;
        if (level + 1 != section.levelCount)
        {
            range = restore ? state.active->range : state.read->lease->range;
        }
        section.Bind(range, m_pages->Levels(section)[level]);
        for (uint32_t instance : state.placements)
        {
            scene.m_dirtyShadowInstances[instance]  = restore ? 0 : RenderScene::ShadowVisibilityDirty;
            scene.m_dirtyClasses                   |= scene.m_instanceClasses[instance];
        }
    }
    scene.m_triangleRecordsDirty = !restore;
    if (restore)
    {
        scene.m_dirtyClasses = 0;
    }
}

void GeometryStreaming::Publish(RenderScene& scene)
{
    // Scene::Update has already committed ordinary edits. No render graph
    // consumer can observe the tentative bindings inside this transaction.
    Bind(scene, false);
    if (scene.CommitGeometryUpdates(true))
    {
        ++scene.m_pageGeneration;
        for (uint32_t index : m_changes)
        {
            Section&                      state   = m_sections[index];
            const asset::GeometrySection& section = m_pages->sections[index];
            for (uint32_t instance : state.placements)
            {
                scene.m_meshRevisions[instance] = scene.m_pageGeneration;
            }
            if (scene.m_textureDemand)
            {
                const uint32_t first = state.active ? state.active->range.firstIndex : section.fallback.firstIndex;
                scene.m_textureDemand->ReleaseGeometryRange(first, m_pages->Levels(section)[state.current].indexCount);
            }
            if (state.next + 1 == section.levelCount)
            {
                state.active.Reset();
            }
            else
            {
                state.active = std::move(state.read->lease);
                DropRead(state);
            }
            if (state.next < state.current)
            {
                ++m_stats.promotions;
            }
            else
            {
                ++m_stats.demotions;
            }
            state.current = state.next;
        }
    }
    else
    {
        // Failed record allocation leaves the old buffer and bounds intact.
        // Keep staged leases until a later publication or cancellation.
        Bind(scene, true);
        scene.m_geometryReady = !scene.m_pRenderDevice->AreSubmissionsBlocked();
        ++m_stats.failures;
    }
    m_lastPublication = m_tick;
}

void GeometryStreaming::UpdateStats(uint32_t stride)
{
    m_stats.streamCapacityBytes = m_capacity.StreamBytes(stride);
    m_stats.retiringBytes       = m_pool.RetiringBytes(stride);
    m_stats.triangleBytes       = 0;
    m_stats.residentBytes       = 0;
    m_stats.residentPages       = 0;
    m_stats.missingVisible      = 0;
    for (uint32_t index : m_order)
    {
        const Section& state = m_sections[index];
        if (state.active)
        {
            ++m_stats.residentPages;
            m_stats.triangleBytes += RecordBytes(index, state.current);
            const zenasset::GeometryLevel& level  = m_pages->Levels(m_pages->sections[index])[state.current];
            m_stats.residentBytes                += GeometryCapacity{level.vertexCount, level.indexCount}.StreamBytes(stride);
        }
        m_stats.missingVisible += state.visible && state.current > state.wanted;
    }
}

void GeometryStreaming::Tick(RenderScene& scene, const StreamingView& view, Vec3 eye)
{
    RenderDevice&       device = *scene.m_pRenderDevice;
    const uint32_t      stride = scene.GetUVSetCount();
    const bool          cut    = view.IsCameraCut(eye - m_previousEye, m_previousForward, scene.GetSceneBounds().GetScale());
    const StreamingView future = cut ? view : view.Predict(eye, 4.0f * (eye - m_previousEye), m_previousForward);
    m_previousEye              = eye;
    m_previousForward          = view.forward;
    ++m_tick;
    m_pool.Collect(device.CaptureResourceRetirement(), device.GetCachedCompletedSerials());
    Select(scene, view, future, cut, stride);
    Schedule(stride);
    // Amortize the shared triangle buffer rebuild across completed sections.
    if (m_tick >= m_lastPublication + 4)
    {
        Gather(scene);
        if (!m_changes.empty())
        {
            Publish(scene);
        }
    }
    UpdateStats(stride);
}
} // namespace zen::rc
