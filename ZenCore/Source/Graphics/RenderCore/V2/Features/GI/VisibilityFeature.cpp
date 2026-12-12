#include "GIFeatures.h"
#include "Graphics/RenderCore/V2/Renderer/SceneShadowRenderer.h"
#include "Graphics/RenderCore/V2/Renderer/VoxelizerBase.h"
#include "Graphics/RenderCore/V2/RenderScene.h"
#include "Graphics/RenderCore/V2/RenderDevice.h"

namespace zen::rc
{
namespace
{
void ReportVisibilityFallback(const GIResources& gi)
{
    gi.option        = RenderOption::ePBR;
    const char* tier = gi.renderer.GetTierFallbackReason();
    if (!gi.renderer.IsPreparingField())
    {
        gi.fallbackReason = std::string("Scene visibility preparation failed (") + gi.renderer.GetProviderReason() + ").";
    }
    else if (tier != nullptr)
    {
        gi.fallbackReason = std::string("HW RT unavailable (") + tier
                          + "); preparing Compute GI distance field; using PBR and environment lighting.";
    }
    else
    {
        gi.fallbackReason = "Preparing Compute GI distance field; using PBR and environment lighting.";
    }
}
} // namespace

RenderFeatureType VisibilityFeature::Type()
{
    return MakeSceneFeature<VisibilityFeature>("Visibility",
                                               {RenderPort::Host<SceneSelection>("selection"),
                                                RenderPort::Host<GIResources>("gi"),
                                                RenderPort::Host<ShadowResources>("shadowResources")},
                                               {RenderPort::Host<SceneVisibility>("visibility")});
}

bool VisibilityFeature::Build(RenderBuild& build)
{
    const SceneSelection*  selection = build.Input<SceneSelection>("selection");
    const GIResources*     gi        = build.Input<GIResources>("gi");
    const ShadowResources* shadows   = build.Input<ShadowResources>("shadowResources");
    const bool             valid     = selection && gi && shadows;
    visibility                       = {};
    if (valid && selection->scene && gi->option == RenderOption::eVoxelGI)
    {
        VoxelGIRenderer& provider = gi->renderer;
        if (!provider.Init())
        {
            gi->option         = RenderOption::ePBR;
            gi->fallbackReason = "Voxelizer or GI resource initialization failed.";
        }
        else
        {
            gi->visibilityRecorded = true;
            if (!provider.BuildRayQueryGraph(build.Graph()))
            {
                ReportVisibilityFallback(*gi);
            }
            else if (selection->UsesLighting())
            {
                // Preflight maps before choosing the G-buffer layout. Field GI
                // uses them for visibility at secondary hits too.
                gi->giRecorded        = true;
                visibility.shadowMaps = !provider.UsesRayShadows() || provider.UsesFieldTraversal();
                if (visibility.shadowMaps
                    && !shadows->renderer.Prepare(*selection->scene, provider.GetSettings().shadows, false))
                {
                    gi->option         = RenderOption::ePBR;
                    gi->fallbackReason = "Shadow memory preflight or allocation failed.";
                }
                else
                {
                    visibility.gi = &provider;
                }
            }
        }
    }
    return valid && build.Output("visibility", visibility);
}

HeapVector<AABB> VoxelGIRenderer::BuildLocalFieldVolumes() const
{
    // Lamps sit in fixtures whose centimetre openings the scene field closes, trapping their light.
    // A finer volume around each point and spot light lets bounce rays leave and enter the fixture
    // and resolves the brightly lit surfaces around it. Three voxels each way passed the New Sponza
    // lamp gates; one and two voxels left 32% and 24% of the floor bounce missing
    // (Doc/ComputeGI/BrixelizerGIExecution.md, milestone 6).
    HeapVector<AABB> volumes;
    const Vec3       extent(3.0f * m_voxelizer->GetVoxelSize());
    for (const LightEntry& entry : m_scene->GetLights().GetEntries())
    {
        const SceneLight& light = entry.light;
        if (light.enabled && light.type != SceneLightType::eDirectional && light.intensity > 0.0f
            && volumes.size() < ZEN_FIELD_LOCAL_VOLUMES)
        {
            volumes.push_back(AABB(light.position - extent, light.position + extent));
        }
    }
    return volumes;
}

DistanceFieldSceneSettings VoxelGIRenderer::BuildFieldSettings() const
{
    // Construction shares the GPU with interactive rendering. Bound both temporary memory and
    // graph size; the adaptive triangle quota targets a 16 ms frame instead of throughput stalls.
    // When rendering alone exceeds that (Compute GI at 4K), construction may instead lengthen the
    // measured render-only frame by a quarter, so local volumes still publish.
    // Capacity changes only batching, never the final field resolution or coverage quality.
    DistanceFieldSceneSettings settings;
    settings.cellsPerAxis                      = m_settings.fieldResolution;
    settings.atlasTexelsPerAxis                = settings.cellsPerAxis * 8;
    settings.triangleBatchSize                 = 65536;
    settings.maxCyclesPerFrame                 = 4;
    settings.throughputFrameBudgetMicroseconds = 16000.0;
    settings.throughputFrameBudgetShare        = 0.25;
    settings.referencesPerCell                 = ZEN_FIELD_MAX_CELL_REFS;
    settings.deriveCapacities                  = true;
    // Two full 64^3 fields plus all 32 local slots and one temporary local build need about
    // 398 MiB. Keep the published field available during refresh; this cap does not preallocate.
    settings.persistentBudgetBytes = 512ull * 1024 * 1024;
    settings.scratchBudgetBytes    = 1024ull * 1024 * 1024;
    return settings;
}

bool VoxelGIRenderer::BuildRayQueryGraph(RenderGraph& graph)
{
    bool ready = IsInitialized() && m_scene != nullptr;
    if (ready)
    {
        const bool     previousHardware = m_hardwareQueries;
        const uint32_t previousMask     = m_hardwareFeatureMask;
        const char*    previousReason   = m_providerReason;
        const bool     previousField    = m_fieldActive;
        uint32_t       requestedMask    = m_settings.GetHardwareFeatureMask();
        // Auto resolves the complete tier by device capability: RT pipeline (or ray-query) HW tier, then
        // Compute, then PBR. An automatic HW tier that persistently fails to build this scene also
        // selects Compute; an explicit HW tier stays unavailable and the frame falls back to PBR.
        const bool automatic = m_settings.rayProvider == VoxelGISettings::RayProvider::Auto || m_automaticTier;
        if (requestedMask != 0 && automatic
            && (m_tierFallback != nullptr || GetHardwareTierUnavailableReason(m_settings, m_device->GetGPUInfo()) != nullptr))
        {
            requestedMask = 0;
        }
        // Only the selected HW tier may build or use acceleration structures.
        // Compute preparation never borrows the previously selected HW backend, including a
        // pending or failed build from the frame that requested it.
        if (requestedMask == 0 && (previousHardware || m_requestedHardware))
        {
            m_rayQuery.Destroy();
        }
        m_requestedHardware = requestedMask != 0;
        m_hardwareQueries =
            requestedMask != 0
            && m_rayQuery.BuildRenderGraph(graph, *m_scene, uint64_t(m_settings.accelerationStructureBudgetMB) * 1024 * 1024);
        if (requestedMask != 0 && !m_hardwareQueries && automatic && IsPersistentHardwareTierFailure(m_rayQuery.GetReason()))
        {
            // Released next frame, after this frame's graph no longer records the failed build.
            m_tierFallback = m_rayQuery.GetReason();
            requestedMask  = 0;
            LOGW("Hybrid GI hardware tier unavailable ({}); using the Compute tier", m_tierFallback);
        }
        m_hardwareFeatureMask             = m_hardwareQueries ? requestedMask : 0;
        const bool                compute = requestedMask == 0;
        DistanceFieldScene::State state   = DistanceFieldScene::State::Pending;
        const bool                nativeGeometryReady =
            !compute || (!m_settings.screenProbeGI && !m_settings.worldRadianceCache) || PrepareNativeDynamicGeometry();
        if (compute && nativeGeometryReady)
        {
            if (!m_field || m_fieldResolution != m_settings.fieldResolution)
            {
                if (m_field)
                {
                    m_field->Destroy();
                }
                m_field           = MakeUnique<DistanceFieldScene>(m_device, BuildFieldSettings());
                m_fieldResolution = m_settings.fieldResolution;
                ++m_fieldSerial;
            }
            m_field->SetLocalVolumes(BuildLocalFieldVolumes());
            state           = m_field->BuildRenderGraph(graph, *m_scene);
            m_fieldRecorded = true;
        }
        else if (m_field)
        {
            // An unfinished build would otherwise hold its construction scratch while unused.
            m_field->Suspend();
        }
        // Hardware-only frames do not build an unused field. Retain an existing published field
        // for a warm switch; the Compute path refreshes it against committed edits when selected.
        const bool hardwareReady = requestedMask == 0 || m_hardwareQueries;
        m_fieldActive            = compute && state == DistanceFieldScene::State::Ready;
        // Cold Compute preparation displays PBR until a field is published.
        m_preparingField = hardwareReady && compute && nativeGeometryReady && state == DistanceFieldScene::State::Pending;
        // A failed backend is unavailable, not permission to trace with the other backend.
        ready             = hardwareReady && nativeGeometryReady && (!compute || m_fieldActive);
        const bool failed = compute && state == DistanceFieldScene::State::Failed;
        m_providerReason  = m_preparingField     ? "field_preparing"
                          : failed               ? "field_failed"
                          : !nativeGeometryReady ? "native_dynamic_geometry_unavailable"
                          : requestedMask != 0   ? m_rayQuery.GetReason()
                                                 : "field_selected";
        if (failed && previousReason != m_providerReason)
        {
            LOGW("Distance field unavailable for Compute GI: {}", m_field->GetFailureReason());
        }
        if (previousField != m_fieldActive)
        {
            LOGI("Compute GI distance field {}", m_fieldActive ? "active" : "inactive");
        }
        if (previousMask != m_hardwareFeatureMask)
        {
            m_distributionTextureRevision = 0;
            m_environmentRevision         = 0;
            m_lightingRevision            = 0;
        }
        if (previousHardware != m_hardwareQueries || previousReason != m_providerReason)
        {
            LOGI("Hybrid GI selected {}: {}", m_hardwareQueries ? "hardware" : "compute", m_providerReason);
        }
    }
    return ready;
}

bool VoxelGIRenderer::PrepareNativeDynamicGeometry()
{
    bool           ready    = true;
    const uint64_t revision = m_scene->GetGeometryRevision();
    if (revision != m_nativeDynamicRevision || m_nativeDynamicGeometry.GetBuffer() == nullptr)
    {
        struct Record
        {
            Vec4       minimum;
            Vec4       maximum;
            glm::uvec4 triangles;
        };
        static_assert(sizeof(Record) == 48);
        HeapVector<Record>                                    records;
        const HeapVector<RenderScene::InstanceTriangleRange>& ranges  = m_scene->GetInstanceTriangleRanges();
        const HeapVector<RenderScene::ShadowCaster>&          casters = m_scene->GetShadowCasters();
        ready                                                         = ranges.size() == casters.size();
        if (!ready)
        {
            LOGE("Native dynamic geometry has {} instance ranges and {} shadow casters", ranges.size(), casters.size());
        }
        for (size_t index = 0; ready && index < ranges.size(); ++index)
        {
            const RenderScene::InstanceTriangleRange& range = ranges[index];
            if ((range.committedMask & GI_DYNAMIC) != 0u && range.triangleCount != 0u)
            {
                const Vec3 minimum = casters[index].bounds.GetMin();
                const Vec3 maximum = casters[index].bounds.GetMax();
                const Vec3 padding = glm::max(glm::max(glm::abs(minimum), glm::abs(maximum)), Vec3(1)) * 1e-6f;
                records.push_back({Vec4(minimum - padding, 0), Vec4(maximum + padding, 0),
                                   glm::uvec4(range.firstTriangle, range.triangleCount, 0, 0)});
            }
        }
        const uint32_t count = static_cast<uint32_t>(records.size());
        if (records.empty())
        {
            records.push_back(Record{});
        }
        const uint64_t bytes = uint64_t(records.size()) * sizeof(Record);
        ready                = ready && bytes <= UINT32_MAX && bytes <= m_device->GetGPUInfo().maxStorageBufferRange;
        if (ready)
        {
            m_nativeDynamicGeometry.MarkDirty(0, static_cast<uint32_t>(bytes));
            ready = m_nativeDynamicGeometry.Update(*m_device, records.data(), static_cast<uint32_t>(bytes),
                                                   "NativeDynamicGeometry");
        }
        if (ready)
        {
            m_nativeDynamicRevision = revision;
            m_nativeDynamicCount    = count;
        }
        else
        {
            LOGE("Unable to upload native Compute dynamic geometry");
        }
    }
    return ready;
}

} // namespace zen::rc
