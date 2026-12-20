#include "AssetLib/WorldStream.h"
#include "AssetLib/AssetPaths.h"
#include "AssetLib/SceneAssembly.h"
#include "AssetLib/ProcessedSceneAdapter.h"
#include "AssetLib/ProcessedSceneIO.h"
#include "AssetLib/SceneRuntimeBuilderInternal.h"
#include <algorithm>
#include <chrono>

namespace zen::asset
{
namespace
{
bool Matches(const HeapVector<WorldActivation>& a, const HeapVector<WorldActivation>& b)
{
    return a.size() == b.size() && (a.empty() || std::equal(a.begin(), a.end(), b.begin()));
}

bool Extends(const HeapVector<WorldActivation>& next, const HeapVector<WorldActivation>& pending)
{
    size_t retained = 0;
    for (const WorldActivation& entry : next)
    {
        if (retained < pending.size() && pending[retained] == entry)
        {
            ++retained;
        }
    }
    return retained == pending.size() && next.size() > retained;
}

zenasset::Status LoadCell(const std::string&            path,
                          const zenasset::WorldIndex&   world,
                          const WorldSnapshot&          active,
                          uint32_t                      cell,
                          zenasset::SceneReadLimits&    limits,
                          const zenasset::Cancellation& cancel,
                          WorldSnapshot&                next)
{
    zenasset::Status status;
    ResidentCell&    entry    = next.cells[cell];
    const auto       existing = active.cells.find(cell);
    if (existing != active.cells.end())
    {
        entry = existing->second;
    }
    else
    {
        zenasset::AssemblyReadResult read = zenasset::ReadWorldCell(path, world, cell, limits, &cancel);
        status                            = read.status;
        if (status.Succeeded())
        {
            entry                      = {std::move(read.assembly), read.retainedBytes};
            limits.maxAllocationBytes -= entry.bytes;
            next.addedManifestBytes   += world.cells[cell].assembly.fileBytes;
            ++next.openedCells;
        }
    }
    next.retainedBytes += entry.bytes;
    return status;
}

zenasset::Status LoadModel(const std::string&             path,
                           const WorldSnapshot&           active,
                           uint32_t                       id,
                           const zenasset::AssemblyModel& model,
                           zenasset::SceneReadLimits&     limits,
                           const zenasset::Cancellation&  cancel,
                           WorldSnapshot&                 next)
{
    zenasset::Status status;
    ResidentModel&   entry = next.models[id];
    if (entry.references == 0)
    {
        const auto previous = active.models.find(id);
        if (previous != active.models.end())
        {
            entry            = previous->second;
            entry.references = 0;
            entry.render     = false;
        }
        else
        {
            zenasset::SceneReadResult native;
            status = ReadAssemblyModel(path, model, limits, cancel, native, entry.package);
            if (status.Succeeded())
            {
                entry.scene                = std::move(native.scene);
                entry.bytes                = native.retainedBytes;
                limits.maxAllocationBytes -= entry.bytes;
                ++next.openedModels;
            }
        }
        next.retainedBytes += entry.bytes;
    }
    if (status.Succeeded() && entry.definition && !SameModelSummary(*entry.definition, model))
    {
        status = {zenasset::StatusCode::InvalidData, "Conflicting summaries for the same world model"};
    }
    if (status.Succeeded())
    {
        entry.definition = &model;
        ++entry.references;
    }
    return status;
}
} // namespace

uint8_t WorldSnapshot::Uses(uint32_t cell) const
{
    uint8_t result = 0;
    if (!selection.empty())
    {
        const auto it = std::lower_bound(selection.begin(), selection.end(), cell,
                                         [](const WorldActivation& entry, uint32_t id) { return entry.cell < id; });
        if (it != selection.end() && it->cell == cell)
        {
            result = it->uses;
        }
    }
    return result;
}

WorldStream::~WorldStream()
{
    if (m_cancel)
    {
        m_cancel->Cancel();
    }
    m_workers.Stop(true);
}

zenasset::Status WorldStream::Open(const std::string& path, uint64_t readerBudget, bool deferIndexedImages)
{
    zenasset::Status status;
    if (m_index.world || path.empty() || readerBudget == 0)
    {
        status = {zenasset::StatusCode::InvalidArgument, "Expected an unopened world and a positive reader budget"};
    }
    else
    {
        m_path                        = AbsoluteUtf8Path(std::filesystem::u8path(path));
        m_limits.maxAllocationBytes   = readerBudget;
        m_limits.deferIndexedPayloads = deferIndexedImages;
        m_index                       = zenasset::ReadWorld(m_path, m_limits);
        status                        = m_index.status;
        if (status.Succeeded())
        {
            m_limits.maxAllocationBytes -= m_index.retainedBytes;
        }
    }
    return status;
}

WorldStream::Read WorldStream::Load(uint64_t                           generation,
                                    const HeapVector<WorldActivation>& selection,
                                    const zenasset::Cancellation&      cancellation,
                                    sys::WorldTravel                   travel) const
{
    Read           read;
    WorldSnapshot& next               = read.snapshot;
    next.generation                   = generation;
    next.selection                    = selection;
    zenasset::SceneReadLimits limits  = m_limits;
    limits.maxAllocationBytes        -= m_active.retainedBytes;
    const uint64_t available          = limits.maxAllocationBytes;
    for (const WorldActivation& target : selection)
    {
        const uint32_t cell = target.cell;
        if (cancellation.IsCancelled())
        {
            read.status = {zenasset::StatusCode::Cancelled, "World activation cancelled"};
        }
        else
        {
            read.status = LoadCell(m_path, *m_index.world, m_active, cell, limits, cancellation, next);
        }
        const zenasset::WorldCell& record = m_index.world->cells[cell];
        for (size_t i = 0; read.status.Succeeded() && i < record.models.size(); ++i)
        {
            const zenasset::AssemblyModel& model = next.cells.find(cell)->second.assembly->models[i];
            const uint32_t                 id    = record.models[i];
            read.status                          = LoadModel(m_path, m_active, id, model, limits, cancellation, next);
            if (read.status.Succeeded() && (target.uses & WorldRender))
            {
                next.models.find(id)->second.render = true;
            }
        }
        if (!read.status.Succeeded())
        {
            break;
        }
    }
    if (read.status.Succeeded() && travel.revision)
    {
        read.status = CheckLanding(*m_index.world, next, travel, cancellation, next.landing);
    }
    next.addedBytes = available - limits.maxAllocationBytes;
    return read;
}

zenasset::Status WorldStream::Prime(const WorldInterest& view, const zenasset::Cancellation& cancellation)
{
    zenasset::Status status;
    if (!m_index.world || m_generation || m_read.valid())
    {
        status = {zenasset::StatusCode::InvalidArgument, "World startup requires a newly opened directory"};
    }
    else
    {
        status = SelectWorldCells(*m_index.world, {&view, 1}, {}, m_requested);
        if (status.Succeeded())
        {
            Read read = Load(++m_generation, m_requested, cancellation);
            status    = read.status;
            if (status.Succeeded())
            {
                m_active = std::move(read.snapshot);
                m_baseModels.resize(m_index.world->models.size());
                for (const std::pair<const uint32_t, ResidentModel>& entry : m_active.models)
                {
                    m_baseModels[entry.first] = entry.second.render;
                }
            }
            else
            {
                m_requested.clear();
            }
        }
    }
    return status;
}

WorldStream::Read WorldStream::LoadRequested(uint64_t                           generation,
                                             const HeapVector<WorldActivation>& selection,
                                             sys::WorldTravel                   travel) const
{
    // The owner cancels this control but cannot replace it or change m_active
    // until it consumes this job's future.
    SceneImportControl*          control = m_cancel.get();
    const zenasset::Cancellation cancellation(&ProcessedOperationCancelled, control);
    Read                         read = Load(generation, selection, cancellation, travel);
    if (read.status.Succeeded() && !m_baseModels.empty())
    {
        HeapVector<uint32_t> missing;
        for (const std::pair<const uint32_t, ResidentModel>& entry : read.snapshot.models)
        {
            const auto prior = m_active.models.find(entry.first);
            if (entry.second.render && !m_baseModels[entry.first] && (prior == m_active.models.end() || !prior->second.render))
            {
                missing.push_back(entry.first);
            }
        }
        // Keep CPU and GPU allocation order deterministic across hash layouts.
        std::sort(missing.begin(), missing.end());
        CookedImageCache images;
        if (!missing.empty())
        {
            images = m_startupImages;
        }
        for (uint32_t id : missing)
        {
            const ResidentModel&                      model = read.snapshot.models.find(id)->second;
            SharedPtr<SceneAsset, MultiThreadCounter> owner;
            SceneImportResult imported = AdaptProcessedScene(*model.scene, control, m_limits.maxAllocationBytes, &owner);
            if (owner)
            {
                imported.asset.Reset();
                read.status = ShareCookedImages(images, model.package, *owner, 0, cancellation);
                if (!read.status.Succeeded())
                {
                    break;
                }
                SceneLoadResult runtime = BuildConsumedSceneRuntime(std::move(owner), control);
                if (runtime.scene)
                {
                    read.uploads.push_back({id, std::move(runtime.scene)});
                }
                else
                {
                    read.status = {zenasset::StatusCode::InvalidData, runtime.error};
                }
            }
            else
            {
                read.status = {zenasset::StatusCode::InvalidData, imported.error};
            }
            if (cancellation.IsCancelled())
            {
                read.status = {zenasset::StatusCode::Cancelled, "World model preparation cancelled"};
            }
            if (!read.status.Succeeded())
            {
                break;
            }
        }
    }
    return read;
}

void WorldStream::Schedule()
{
    if (!m_read.valid() && !m_ready && (m_requestedTravel.revision || !Matches(m_requested, m_active.selection)))
    {
        m_cancel = std::make_unique<SceneImportControl>();
        m_read   = m_workers.Push(&WorldStream::LoadRequested, this, m_generation, m_requested, m_requestedTravel);
    }
}

void WorldStream::DeferFailedRequest()
{
    // A bad package or a full pool should not re-run the entire worker
    // and upload path every frame. A new destination bypasses this delay.
    m_retryDelay = std::clamp(m_retryDelay * 2, std::chrono::milliseconds(250), std::chrono::milliseconds(4000));
    m_retryAfter = std::chrono::steady_clock::now() + m_retryDelay;
    m_extension.clear();
}

zenasset::Status WorldStream::Request(std::span<const WorldInterest> interests)
{
    zenasset::Status status;
    if (!m_index.world)
    {
        status = {zenasset::StatusCode::InvalidArgument, "Open the world directory before requesting cells"};
    }
    else
    {
        const sys::WorldTravel& travel = m_actors.m_pending;
        if (const sys::WorldActor* player = m_actors.Find(m_actors.m_player))
        {
            m_interests.clear();
            for (const WorldInterest& interest : interests)
            {
                m_interests.push_back(interest);
            }
            const double radius = m_actors.m_collisionRadius;
            m_interests.push_back({player->position, radius, radius, WorldCollision | WorldSimulation});
            if (travel.revision)
            {
                m_interests.push_back({travel.feet, radius, radius, WorldCollision | WorldRender | WorldSimulation});
            }
            interests = {m_interests.data(), m_interests.size()};
        }
        status = SelectWorldCells(*m_index.world, interests, {m_active.selection.data(), m_active.selection.size()}, m_scratch);
    }
    // A widening view can add several cells on consecutive frames. Publish
    // useful work in order, but supersede a teleport or obsolete coverage.
    if (status.Succeeded())
    {
        m_extension.clear();
    }
    const bool changed =
        status.Succeeded() && (!Matches(m_scratch, m_requested) || m_requestedTravel.revision != m_actors.m_pending.revision);
    const bool retry =
        m_retryAfter != std::chrono::steady_clock::time_point{} && std::chrono::steady_clock::now() >= m_retryAfter;
    if (status.Succeeded() && m_read.valid() && !m_cancel->IsCancelled() && !m_requestedTravel.revision
        && !m_actors.m_pending.revision && Extends(m_scratch, m_requested))
    {
        std::swap(m_scratch, m_extension);
    }
    else if (status.Succeeded() && (changed || retry))
    {
        if (changed)
        {
            m_retryDelay = {};
        }
        m_retryAfter      = {};
        m_requestedTravel = m_actors.m_pending;
        if (m_cancel)
        {
            m_cancel->Cancel();
        }
        m_ready    = false;
        m_prepared = {};
        m_uploads.clear();
        ++m_generation;
        std::swap(m_requested, m_scratch);
        Schedule();
    }
    return status;
}

zenasset::Status WorldStream::Poll()
{
    zenasset::Status status;
    if (m_read.valid() && m_read.wait_for(std::chrono::seconds(0)) == std::future_status::ready)
    {
        Read read = m_read.get();
        m_cancel.reset();
        if (read.snapshot.generation != m_generation)
        {
            read = {};
            Schedule();
        }
        else if (read.status.Succeeded())
        {
            m_uploads  = std::move(read.uploads);
            m_prepared = std::move(read.snapshot);
            m_ready    = true;
        }
        else
        {
            status = std::move(read.status);
            DeferFailedRequest();
        }
    }
    return status;
}

HeapVector<WorldModelUpload> WorldStream::TakeUploads(uint64_t generation)
{
    HeapVector<WorldModelUpload> result;
    if (m_ready && m_prepared.generation == generation)
    {
        std::swap(result, m_uploads);
    }
    return result;
}

bool WorldStream::Resolve(uint64_t generation, bool accepted)
{
    const bool current = m_ready && m_prepared.generation == generation && (!accepted || m_uploads.empty());
    if (current)
    {
        if (accepted)
        {
            m_retryDelay = {};
            m_retryAfter = {};
            m_active = std::move(m_prepared);
            m_actors.Resolve(m_active.landing.revision, m_active.landing.clear, m_active.landing.groundY);
        }
        else if (m_retryAfter == std::chrono::steady_clock::time_point{})
        {
            m_requestedTravel = {};
            m_requested = m_active.selection;
        }
        m_uploads.clear();
        m_prepared = {};
        m_ready    = false;
        if (accepted && !m_extension.empty() && !m_actors.m_pending.revision)
        {
            std::swap(m_requested, m_extension);
            ++m_generation;
            Schedule();
        }
        m_extension.clear();
    }
    return current;
}
} // namespace zen::asset
