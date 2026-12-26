#include "Graphics/RenderCore/WorldStreaming.h"
#include "Utils/Errors.h"
#include "Graphics/RenderCore/GeometryStreaming.h"
#include "ZenRender/Features/GI/GIResourcePlanning.h"
#include "ZenRender/Runtime/RenderDevice.h"
#include "SceneGraph/Camera.h"

namespace zen::rc
{
WorldStreaming::WorldStreaming(const asset::LoadedScene& source,
                               RenderScene&              scene,
                               asset::GeometryRange      prefix,
                               GeometryCapacity          room) :
    m_pool(prefix, room.vertices, room.indices),
    m_scene(*scene.m_pScene),
    m_initialCount(scene.GetInstanceCount()),
    m_stream(source.world),
    m_view(source.worldSettings)
{
    const asset::WorldSnapshot& initial   = m_stream->Active();
    const zenasset::WorldIndex& directory = *m_stream->Directory();
    const glm::dvec3            reference = asset::WorldOrigin(directory) + glm::dvec3(m_view.center);
    m_frame                               = {reference, reference, m_view.scale};
    m_stats.renderOriginMeters            = reference;
    m_baseBounds                          = scene.GetSceneBounds();
    m_positions.resize(m_initialCount);
    struct Owner
    {
        uint32_t                          cell;
        const zenasset::AssemblyInstance* placement;
    };
    HashMap<std::string_view, Owner>            ownership;
    HashMap<std::string_view, std::string_view> prototypeNames;
    HashMap<std::string_view, std::string_view> first;
    for (const asset::WorldActivation& active : initial.selection)
    {
        CellSlots& slots                        = m_slots[active.cell];
        slots.published                         = true;
        slots.visible                           = true;
        const zenasset::SceneAssembly& assembly = *initial.cells.find(active.cell)->second.assembly;
        for (const zenasset::AssemblyInstance& instance : assembly.instances)
        {
            ownership.emplace(instance.key, Owner{active.cell, &instance});
            if (first.emplace(instance.model, instance.key).second)
            {
                prototypeNames.emplace(instance.key, instance.model);
            }
        }
    }
    scene.m_worldVisibility = HeapVector<uint8_t>(scene.GetInstanceCount(), 1);
    for (const sg::Node* node : scene.GetRenderableNodes())
    {
        const sg::Node* root = node;
        while (root->GetParent())
        {
            root = root->GetParent();
        }
        const auto owner = ownership.find(root->GetName());
        if (owner == ownership.end())
        {
            scene.m_geometryReady = false;
            LOGE("World instance has no owning cell: {}", root->GetName());
            break;
        }
        const uint32_t cell = owner->second.cell;
        const uint32_t slot = node->GetRenderableIndex();
        m_slots[cell].indices.push_back(slot);
        glm::dmat4 local(1);
        for (const sg::Node* child = node; child != root; child = child->GetParent())
        {
            local = glm::dmat4(child->GetComponent<sg::Transform>()->GetLocalMatrix()) * local;
        }
        const glm::dmat4 placement = asset::ToWorldMatrix(owner->second.placement->transform) * local;
        m_positions[slot] =
            asset::RelativeCellOrigin(directory, directory.cells[cell], glm::dvec3(0)) + glm::dvec3(placement[3]);
        const auto prototype = prototypeNames.find(root->GetName());
        if (prototype != prototypeNames.end())
        {
            m_parts[std::string(prototype->second)].push_back({node, node->GetRenderableIndex(), local});
        }
    }
    m_stats.modelPoolBytes = room.StreamBytes(scene.GetUVSetCount());
    m_required.resize(m_stream->Directory()->cells.size());
    m_stats.directoryBytes   = m_stream->DirectoryBytes();
    m_stats.peakOverlapBytes = initial.retainedBytes;
    RecordSnapshot();
}

void WorldStreaming::AddSlot(RenderScene& scene, const Placement& placement)
{
    Part&                 part   = *placement.part;
    const bool            base   = part.source != UINT32_MAX;
    HeapVector<uint32_t>& free   = part.free.empty() && !base ? m_emptySlots : part.free;
    const bool            reused = !free.empty();
    const uint32_t        slot   = reused ? free.back() : scene.GetInstanceCount();
    if (reused)
    {
        free.pop_back();
        ++m_stats.reusedSlots;
    }
    else
    {
        UniquePtr<sg::Node> node = MakeUnique<sg::Node>(UINT32_MAX, "world-slot-" + std::to_string(slot));
        node->SetData(slot, placement.matrix);
        scene.m_nodesData.push_back(node->GetData());
        m_positions.push_back(placement.absolute);
        m_scene.AddRenderableNode(node.Get());
        m_added.push_back(AddedNode{nullptr, std::move(node)});
        scene.m_instanceEnabled.push_back(1);
        scene.m_authoredVisibility.push_back(1);
        scene.m_instanceClasses.push_back(GI_STATIC);
        scene.m_dirtyShadowInstances.push_back(0);
        scene.m_worldVisibility.push_back(0);
        scene.m_rayMeshVariants.push_back(UINT32_MAX);
        if (!scene.m_meshRevisions.empty())
        {
            scene.m_meshRevisions.push_back(scene.m_pageGeneration);
        }
        if (base && scene.m_geometryStreaming)
        {
            scene.m_geometryStreaming->AddInstance(part.source, slot);
        }
        scene.m_nodeBuffers.MarkDirty(slot * sizeof(sg::NodeData), sizeof(sg::NodeData));
        ++m_stats.addedSlots;
    }

    AddedNode& alias = m_added[slot - m_initialCount];
    alias.node->AddComponent(part.node->GetComponent<sg::Mesh>());
    alias.node->SetData(slot, placement.matrix);
    alias.part = &part;
    ++part.uses;
    scene.m_instanceEnabled[slot]    = 1;
    scene.m_authoredVisibility[slot] = base ? scene.m_authoredVisibility[part.source] : part.node->IsVisible();
    scene.m_instanceClasses[slot]    = base ? scene.m_instanceClasses[part.source] : GI_STATIC;
    scene.m_rayMeshVariants[slot]    = base ? scene.m_rayMeshVariants[part.source] : UINT32_MAX;
    if (!scene.m_meshRevisions.empty())
    {
        scene.m_meshRevisions[slot] = base ? scene.m_meshRevisions[part.source] : part.revision;
    }
    m_positions[slot] = placement.absolute;
    const bool placed = scene.SetRenderTransform(slot, placement.matrix);
    VERIFY_EXPR_MSG(placed, "Validated world transform failed to bind");
    m_slots[placement.cell].indices.push_back(slot);
}

bool WorldStreaming::Bind(RenderScene& scene, const asset::WorldSnapshot& snapshot)
{
    const zenasset::WorldIndex& world = *m_stream->Directory();
    HeapVector<Placement>       placements;
    uint64_t                            triangles = scene.GetTriangleRecordCount();
    uint64_t                    nodes     = scene.GetInstanceCount();
    HashMap<const Part*, size_t>        reserved;
    bool                        valid = true;
    HeapVector<asset::WorldModelUpload> uploads = m_stream->TakeUploads(snapshot.generation);
    for (asset::WorldModelUpload& upload : uploads)
    {
        if (!m_parts.contains(world.models[upload.model].key) && !Admit(scene, upload))
        {
            valid = false;
            break;
        }
    }
    for (const asset::WorldActivation& active : snapshot.selection)
    {
        if (!valid)
        {
            break;
        }
        if (!(active.uses & asset::WorldRender) || m_slots.contains(active.cell))
        {
            continue;
        }
        const zenasset::WorldCell& cell = world.cells[active.cell];
        const glm::dvec3               offset = asset::RelativeCellOrigin(world, cell, glm::dvec3(0));
        const zenasset::SceneAssembly& local = *snapshot.cells.find(active.cell)->second.assembly;
        for (const zenasset::AssemblyInstance& instance : local.instances)
        {
            const auto prototype = m_parts.find(instance.model);
            if (prototype == m_parts.end())
            {
                valid = false;
                break;
            }
            const glm::dmat4 transform = asset::ToWorldMatrix(instance.transform);
            for (Part& part : prototype->second)
            {
                const glm::dmat4 local    = transform * part.local;
                const glm::dvec3 absolute = offset + glm::dvec3(local[3]);
                Mat4             matrix(glm::scale(glm::dmat4(1), glm::dvec3(m_frame.scale)) * local);
                matrix[3] = Vec4(m_frame.Relative(absolute), 1);
                Mat4 normal;
                if (!RenderScene::ValidateInstanceTransform(matrix, normal))
                {
                    valid = false;
                    break;
                }
                if (++reserved[&part] > part.free.size())
                {
                    ++nodes;
                    for (const sg::SubMesh* primitive : part.node->GetComponent<sg::Mesh>()->GetSubMeshes())
                    {
                        if (primitive->topology == sg::MeshTopology::Triangles)
                        {
                            triangles += primitive->GetIndexCount() / 3;
                        }
                    }
                }
                placements.push_back({active.cell, &part, matrix, absolute});
            }
            if (!valid)
            {
                break;
            }
        }
        if (!valid)
        {
            break;
        }
    }
    if (valid && !placements.empty())
    {
        const RHIGPUInfo& gpu   = scene.m_pRenderDevice->GetGPUInfo();
        uint64_t          bytes = 0;
        valid                   = ValidateGIStorageBuffer(nodes, sizeof(sg::NodeData), gpu, bytes) == GIResourceStatus::eSuccess
                               && ValidateGIStorageBuffer(triangles, sizeof(glm::uvec4), gpu, bytes) == GIResourceStatus::eSuccess;
        if (valid)
        {
            for (const Placement& request : placements)
            {
                AddSlot(scene, request);
            }
        }
    }
    return valid;
}

void WorldStreaming::RecordSnapshot()
{
    const asset::WorldSnapshot& active  = m_stream->Active();
    m_stats.activeCells                 = static_cast<uint32_t>(active.cells.size());
    m_stats.activeModels                = static_cast<uint32_t>(active.models.size());
    m_stats.generation                  = active.generation;
    m_stats.activeBytes                 = active.retainedBytes;
    m_stats.openedCells                += active.openedCells;
    m_stats.openedModels               += active.openedModels;
    m_stats.manifestReadBytes          += active.addedManifestBytes;
}

bool WorldStreaming::Apply(RenderScene& scene, const asset::WorldSnapshot& snapshot, bool provisional)
{
    bool protectedView = false;
    for (auto entry = m_slots.begin(); entry != m_slots.end();)
    {
        CellSlots& group   = entry->second;
        const bool active  = (snapshot.Uses(entry->first) & asset::WorldRender) != 0;
        group.published   |= active && !provisional;
        // A cut may reuse accepted slots immediately. Never retain an alias
        // introduced by a rejected frame just because it is in the frustum.
        const bool visible  = active || (group.published && m_required[entry->first]);
        protectedView      |= visible && !active;
        if (group.visible != visible)
        {
            group.visible = visible;
            for (uint32_t slot : group.indices)
            {
                scene.m_worldVisibility[slot] = visible ? 1 : 0;
                scene.MarkVisibilityDirty(slot);
            }
        }
        // Startup coverage remains available for cuts. Old transforms are
        // owned by the frame ring, so unused alias slots can be rebound.
        if (!provisional && !visible && !group.indices.empty() && group.indices.front() >= m_initialCount)
        {
            for (uint32_t slot : group.indices)
            {
                Part& part = *m_added[slot - m_initialCount].part;
                --part.uses;
                part.free.push_back(slot);
            }
            entry = m_slots.erase(entry);
        }
        else
        {
            ++entry;
        }
    }
    if (!provisional && !m_models.empty())
    {
        ReleaseModels(scene);
    }
    return protectedView;
}

void WorldStreaming::Resolve(RenderScene& scene, bool accepted)
{
    if (!accepted)
    {
        ++m_stats.rejected;
    }
    const bool resolved = m_stream->Resolve(m_staged, accepted);
    VERIFY_EXPR_MSG(resolved, "World generation changed during frame dispatch");
    if (accepted)
    {
        ++m_stats.accepted;
        if (m_stream->Loading())
        {
            m_started = std::chrono::steady_clock::now();
        }
        RecordSnapshot();
    }
    Apply(scene, m_stream->Active(), false);
    m_ticket = {};
    m_staged = 0;
}

void WorldStreaming::Dispatched(RenderScene& scene, bool submitted, const RHISubmissionTicket& handoff)
{
    if (m_staged && !m_ticket.IsValid())
    {
        if (submitted && handoff.IsValid())
        {
            m_ticket = handoff;
            ++m_stats.queued;
        }
        else
        {
            Resolve(scene, submitted);
        }
    }
}

void WorldStreaming::Demand(const StreamingView& view, const Vec3& eye)
{
    const Vec3 movement = eye - m_previousEye;
    const bool cut = view.IsCameraCut(movement, m_previousForward, m_view.scale * float(m_stream->Directory()->cellMeters));
    // Use a 12-frame travel horizon for the observed 245 ms maximum at
    // 45 frames/s. A cut has no reliable incoming velocity.
    const StreamingView predicted      = cut ? view : view.Predict(eye, 12.0f * movement, m_previousForward);
    m_previousEye                      = eye;
    m_previousForward                  = view.forward;
    const zenasset::WorldIndex& index  = *m_stream->Directory();
    for (uint32_t i = 0; i < index.cells.size(); ++i)
    {
        const zenasset::WorldCell& cell = index.cells[i];
        const zenasset::Bounds&    box  = cell.bounds;
        const glm::dvec3           lo(box.min.x, box.min.y, box.min.z), hi(box.max.x, box.max.y, box.max.z);
        const glm::dvec3           absolute = asset::RelativeCellOrigin(index, cell, glm::dvec3(0)) + .5 * (lo + hi);
        const Vec3                 center   = m_frame.Relative(absolute);
        const Vec3                 extent(.5 * (hi - lo) * m_frame.scale);
        bool                       required = view.Intersects(center, extent) || predicted.Intersects(center, extent);
        for (const StreamingView& preview : m_previews)
        {
            required = required || preview.Intersects(Vec3((absolute - m_frame.reference) * m_frame.scale), extent);
        }
        m_required[i] = required;
    }
    m_previews.clear();
}

bool WorldStreaming::Tick(RenderScene& scene, const StreamingView& camera, const Vec3& eye)
{
    if (m_ticket.IsValid() && m_ticket.IsReady())
    {
        Resolve(scene, m_ticket.Wait().submission == RHISubmissionResult::eSuccess);
    }
    if (m_stats.modelPoolBytes)
    {
        scene.CollectTextureVersions();
        RenderDevice& device = *scene.m_pRenderDevice;
        m_pool.Collect(device.CaptureResourceRetirement(), device.GetCachedCompletedSerials());
        m_stats.modelRetiringBytes = m_pool.RetiringBytes(scene.GetUVSetCount());
    }
    Demand(camera, eye);
    bool valid = true;
    if (!m_staged)
    {
        const glm::dvec3     where = m_frame.Absolute(eye);
        asset::WorldInterest view{where, m_view.radiusMeters, m_view.radiusMeters + m_view.hysteresisMeters};
        view.required = {m_required.data(), m_required.size()};
        if (!m_stream->Loading())
        {
            m_started = std::chrono::steady_clock::now();
        }
        zenasset::Status status = m_stream->Request({&view, 1});
        if (status.Succeeded())
        {
            status = m_stream->Poll();
        }
        if (!status.Succeeded())
        {
            ++m_stats.failed;
            LOGE("World transition held previous coverage: {}", status.message);
        }
        else if (const asset::WorldSnapshot* next = m_stream->Prepared())
        {
            m_stats.readyMS = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - m_started).count();
            m_stats.peakOverlapBytes = std::max(m_stats.peakOverlapBytes, m_stream->Active().retainedBytes + next->addedBytes);
            m_staged                 = next->generation;
            if (!Bind(scene, *next))
            {
                LOGE("Incoming cell models or instance capacity unavailable");
                ++m_stats.failed;
                m_stream->DeferFailedRequest();
                Resolve(scene, false);
            }
        }
    }
    // A turn or an unannounced cut can precede the worker. Keep any
    // already-bound models in the new frustum visible immediately.
    const asset::WorldSnapshot& coverage = m_staged ? *m_stream->Prepared() : m_stream->Active();
    if (Apply(scene, coverage, m_staged != 0))
    {
        ++m_stats.protectedFrames;
    }
    valid = scene.CommitGeometryUpdates();
    if (!valid && m_staged && !m_ticket.IsValid())
    {
        Resolve(scene, false);
    }
    return valid;
}

void RenderScene::PrefetchWorldView(const sg::Camera& destination)
{
    if (m_worldStreaming)
    {
        m_worldStreaming->Prefetch(destination.GetViewMatrix(), destination.GetProjectionMatrix());
    }
}

void RenderScene::OnViewDispatched(bool submitted, const RHISubmissionTicket& ticket)
{
    if (m_worldStreaming)
    {
        m_worldStreaming->Dispatched(*this, submitted, ticket);
    }
}

const WorldStreamingStats* RenderScene::GetWorldStreamingStats() const
{
    return m_worldStreaming ? &m_worldStreaming->Stats() : nullptr;
}
} // namespace zen::rc
