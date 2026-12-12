#include "GIFeatures.h"
#include "Graphics/RenderCore/V2/Renderer/HybridGIRenderer.h"
#include "Graphics/RenderCore/V2/RenderDevice.h"
#include "Graphics/RenderCore/V2/RenderScene.h"
#include "Graphics/RenderCore/V2/Renderer/DeferredLightingRenderer.h"
#include "Graphics/RenderCore/V2/VoxelGISettings.h"
#include "Graphics/Shared/HybridGI.h"
#include <string_view>

namespace zen::rc
{
RenderFeatureType WorldRadianceCacheFeature::Type()
{
    return MakeSceneFeature<WorldRadianceCacheFeature>(
        "WorldRadianceCache",
        {RenderPort::Host<GIResources>("gi"), RenderPort::Host<LightingResources>("lighting"),
         RenderPort::Host<RenderView>("view"), RenderPort::Host<GBufferTextures>("surfaces"),
         RenderPort::Host<VoxelRadiance>("radiance")},
        {RenderPort::Host<GIGather>("gather")});
}

bool WorldRadianceCacheFeature::Build(RenderBuild& build)
{
    const GIResources*       gi       = build.Input<GIResources>("gi");
    const LightingResources* lighting = build.Input<LightingResources>("lighting");
    const RenderView*        view     = build.Input<RenderView>("view");
    const GBufferTextures*   surfaces = build.Input<GBufferTextures>("surfaces");
    const VoxelRadiance*     radiance = build.Input<VoxelRadiance>("radiance");
    const bool               valid    = gi && lighting && view && surfaces && radiance;
    gather                            = {};
    if (valid && radiance->gi)
    {
        HybridGIRenderer* hybrid = lighting->renderer.GetHybridGI();
        if (hybrid)
        {
            gather = Record(build.Graph(), *view, *hybrid, *surfaces, *radiance);
        }
        if (!gather.hybrid)
        {
            const char* reason     = hybrid ? hybrid->GetFailureReason() : nullptr;
            const char* diagnostic = !hybrid ? "no Hybrid GI renderer for this view" : reason ? reason : "no GI was recorded";
            if (loggedFailure != diagnostic)
            {
                LOGE("Hybrid GI unavailable ({}); rendering the minimum PBR tier", diagnostic);
                loggedFailure = diagnostic;
            }
            gi->option         = RenderOption::ePBR;
            gi->fallbackReason = std::string("Hybrid GI unavailable (") + (reason ? reason : "no GI was recorded") + ").";
        }
        else
        {
            loggedFailure.clear();
        }
    }
    return valid && build.Output("gather", gather);
}

GIGather WorldRadianceCacheFeature::Record(RenderGraph&           graph,
                                           const RenderView&      view,
                                           HybridGIRenderer&      hybrid,
                                           const GBufferTextures& surfaces,
                                           VoxelRadiance          sources)
{
    GIGather               result;
    VoxelGIRenderer&       voxelGI   = *sources.gi;
    const VoxelGISettings& requested = voxelGI.GetSettings();
    VoxelGISettings        fallback;
    if (requested.pixelGather)
    {
        fallback = requested;
        SetGIMethod(fallback, GIMethod::PixelReSTIRCache);
        // Visibility and the tracing tier have already been prepared for this frame.
        fallback.rayProvider        = requested.rayProvider;
        fallback.rayTracingPipeline = requested.rayTracingPipeline;
    }
    const VoxelGISettings& cacheSettings  = requested.pixelGather && !voxelGI.UsesRayTracingPipeline() ? fallback : requested;
    const bool             reflections    = voxelGI.UsesReflections();
    const uint32_t         hardwareMask   = voxelGI.GetHardwareFeatureMask();
    const uint64_t         visibility     = voxelGI.GetVisibilityGeneration();
    const bool             countRequested = hybrid.m_rayCountOutput != nullptr || hybrid.m_rayCountReadback != nullptr;
    const uint64_t         countBytes     = HybridGIRenderer::GetRayCountCaptureBytes(view.width, view.height);
    const bool             countValid     = !countRequested
                                         || (hybrid.m_rayCountOutput != nullptr && hybrid.m_rayCountReadback != nullptr
                                             && hybrid.m_rayCountOutput->GetRequiredSize() == countBytes
                                             && hybrid.m_rayCountReadback->GetRequiredSize() == countBytes);
    hybrid.m_rayCountsRecorded            = false;
    hybrid.m_captureRecorded              = false;
    hybrid.m_denoiserValidation[0]        = {};
    hybrid.m_denoiserValidation[1]        = {};
    if (!countValid)
    {
        LOGE("Hybrid ray-count capture requires two correctly sized buffers");
    }
    const bool       reference      = cacheSettings.referenceSamples != 0;
    const bool       probeRequested = cacheSettings.screenProbeGI && !reference && !countRequested
                                   && (voxelGI.UsesRayTracingPipeline() || voxelGI.UsesFieldTraversal());
    const glm::uvec2 outputExtent(view.width, view.height);
    // World-space transport survives camera cuts and screen-history resets. Reset it when its traced representation
    // or the environment texture changes; an environment intensity or rotation edit fades through the histories.
    const bool hardwareProbes     = probeRequested && voxelGI.UsesRayTracingPipeline();
    const bool environmentChanged = hardwareProbes
                                      ? hybrid.m_environmentTexture != hybrid.m_scene->GetEnvironmentTextureRevision()
                                      : hybrid.m_environment != hybrid.m_scene->GetEnvironmentRevision();
    const bool worldReset         = environmentChanged
                                 || cacheSettings.environmentLighting != hybrid.m_previousSettings.environmentLighting
                                 || cacheSettings.worldCacheFeedback != hybrid.m_previousSettings.worldCacheFeedback
                                 || cacheSettings.rayProvider != hybrid.m_previousSettings.rayProvider
                                 || cacheSettings.rayTracingPipeline != hybrid.m_previousSettings.rayTracingPipeline
                                 || cacheSettings.normalBiasVoxels != hybrid.m_previousSettings.normalBiasVoxels
                                 || cacheSettings.fieldResolution != hybrid.m_previousSettings.fieldResolution
                                 || hybrid.m_previousHardwareMask != hardwareMask || hybrid.m_previousVisibility != visibility;
    const bool cacheRequested     = !reference && (cacheSettings.worldRadianceCache || probeRequested);
    const bool cacheReady         = countValid && hybrid.m_prepared && cacheRequested
                                 && hybrid.m_worldCache.Prepare(voxelGI, cacheSettings, *hybrid.m_scene, outputExtent, worldReset);
    if (!cacheReady)
    {
        hybrid.m_worldCache.Destroy();
    }
    const VoxelGISettings& settings = requested.pixelGather && !cacheReady ? fallback : cacheSettings;
    const bool             probes   = probeRequested && cacheReady
                                   && hybrid.m_screenProbes.Prepare(outputExtent, settings.specularOcclusion,
                                                                    voxelGI.UsesRayTracingPipeline(), settings.temporal);
    if (!probes && hybrid.m_probePath)
    {
        hybrid.m_screenProbes.Destroy();
    }
    // The GI denoiser runs on every frame except the reference diagnostic's plain mean.
    const bool     relax           = !reference;
    const bool     restirRequested = !probes && settings.restirGI && !reference && !countRequested;
    const uint32_t restirMask =
        restirRequested
            ? (((hardwareMask & 8u) != 0 ? 1u : 0u)
               | (settings.restirSpecular && reflections && settings.specularOcclusion && (hardwareMask & 16u) != 0 ? 2u : 0u))
            : 0u;
    const uint32_t divisor =
        reference || countRequested || probes
            ? 1u
            : ResolvePixelResolutionDivisor(probeRequested ? 0u : settings.pixelResolutionDivisor, view.height);
    const glm::uvec2 extent = (outputExtent + glm::uvec2(divisor - 1u)) / divisor;
    if (countValid && hybrid.m_prepared
        && (hybrid.m_extent != extent || hybrid.m_outputExtent != outputExtent || hybrid.m_probePath != probes))
    {
        // The receiver pass has already captured this frame's vertices.
        RHIResourcePtr<RHIBuffer> recordedVertices = hybrid.m_recordedVertices;
        hybrid.DestroyPixelHistory();
        hybrid.m_recordedVertices    = std::move(recordedVertices);
        hybrid.m_extent              = extent;
        hybrid.m_outputExtent        = outputExtent;
        hybrid.m_resetReason         = hybrid.m_probePath != probes ? "gather_method" : "resize";
        hybrid.m_preparedResetReason = hybrid.m_resetReason;
    }
    hybrid.m_probePath  = probes;
    const bool skyLight = HybridGIRenderer::HasSkyLight(
        settings, *reinterpret_cast<const SceneUniformData*>(hybrid.m_scene->GetIndirectSceneUniformData()));
    // The qualified no-environment path has no learned guide and uses 8x8 groups.
    const bool noGuide = !countRequested && !hybrid.m_deterministicGuideCapture && !skyLight;
    // Reflection reservoir reuse replaces the traced hit radiance, so the escaped environment travels separately.
    const bool specularSky = settings.tracedSpecularSky && relax && skyLight && (restirMask & 2u) != 0;
    const bool ready       = countValid && hybrid.m_prepared
                          && (probes
                              || (hybrid.PrepareHistory(graph, hybrid.m_extent.x, hybrid.m_extent.y, reflections, reference,
                                                        restirMask, relax, skyLight, !noGuide, settings.dataDrivenAntiLag)
                                  && hybrid.PrepareOutputHistory(relax && settings.temporal && settings.filter, skyLight)));
    hybrid.m_failureReason = ready              ? nullptr
                           : !countValid        ? "ray-count capture buffers are missing or mis-sized"
                           : !hybrid.m_prepared ? "the view's receivers were not prepared"
                                                : "GI history allocation failed";
    if (ready)
    {
        const bool hadValidHistory = hybrid.m_valid;
        hybrid.m_resetReason       = hybrid.m_valid ? "none" : hybrid.m_resetReason;
        if (!probes && hybrid.m_geometry != hybrid.m_scene->GetGeometryRevision())
        {
            hybrid.InvalidateHistory("geometry_or_opacity");
        }
        else if (environmentChanged || (!probes && hybrid.m_environment != hybrid.m_scene->GetEnvironmentRevision())
                 || settings.environmentLighting != hybrid.m_previousSettings.environmentLighting)
        {
            hybrid.InvalidateHistory("environment");
        }
        else if ((settings.referenceSamples != 0 && hybrid.m_recordedProjectionView != hybrid.m_uniforms.previousProjectionView)
                 || glm::dot(Vec3(hybrid.m_recordedViewDirection), Vec3(hybrid.m_uniforms.previousViewDirection)) < 0.5f
                 || hybrid.m_recordedProjection != hybrid.m_previousProjection
                 || glm::distance(Vec3(hybrid.m_recordedViewPosition), Vec3(hybrid.m_uniforms.previousViewPosition)) > 0.25f)
        {
            hybrid.InvalidateHistory("camera_cut_or_projection");
        }
        else if (settings.pixelGather != hybrid.m_previousSettings.pixelGather
                 || settings.dataDrivenAntiLag != hybrid.m_previousSettings.dataDrivenAntiLag
                 || settings.historyFixFrames != hybrid.m_previousSettings.historyFixFrames
                 || settings.historyFixedFirefly != hybrid.m_previousSettings.historyFixedFirefly
                 || settings.tracedSpecularSky != hybrid.m_previousSettings.tracedSpecularSky
                 || settings.worldCacheSeed != hybrid.m_previousSettings.worldCacheSeed
                 || settings.worldCacheSeedYoungFrames != hybrid.m_previousSettings.worldCacheSeedYoungFrames
                 || settings.resolutionScaledHistory != hybrid.m_previousSettings.resolutionScaledHistory
                 || settings.continuousReflectionReprojection != hybrid.m_previousSettings.continuousReflectionReprojection
                 || settings.bicubicHistory != hybrid.m_previousSettings.bicubicHistory
                 || settings.footprintReceivers != hybrid.m_previousSettings.footprintReceivers
                 || settings.youngReceiverSamples != hybrid.m_previousSettings.youngReceiverSamples
                 || settings.youngReceiverAge != hybrid.m_previousSettings.youngReceiverAge
                 || settings.youngReceiverSampleCount != hybrid.m_previousSettings.youngReceiverSampleCount
                 || settings.rayIntensityScale != hybrid.m_previousSettings.rayIntensityScale
                 || settings.rayIntensityFallback != hybrid.m_previousSettings.rayIntensityFallback
                 || settings.reservoirWeightLimit != hybrid.m_previousSettings.reservoirWeightLimit
                 || settings.worldCacheSecondarySpecular != hybrid.m_previousSettings.worldCacheSecondarySpecular
                 || settings.diffuseTemporalM != hybrid.m_previousSettings.diffuseTemporalM
                 || settings.reflectionTemporalM != hybrid.m_previousSettings.reflectionTemporalM
                 || settings.worldRadianceCache != hybrid.m_previousSettings.worldRadianceCache
                 || settings.worldCacheFeedback != hybrid.m_previousSettings.worldCacheFeedback
                 || settings.rayTracingPipeline != hybrid.m_previousSettings.rayTracingPipeline
                 || (relax && reflections != hybrid.m_previousReflections)
                 || settings.referenceSamples != hybrid.m_previousSettings.referenceSamples
                 || settings.referenceTileStride != hybrid.m_previousSettings.referenceTileStride
                 || (probes && settings.anchoredProbeHistoryFrames != hybrid.m_previousSettings.anchoredProbeHistoryFrames)
                 || settings.samplingPhase != hybrid.m_previousSettings.samplingPhase
                 || settings.samples != hybrid.m_previousSettings.samples
                 || settings.rayProvider != hybrid.m_previousSettings.rayProvider
                 || settings.normalBiasVoxels != hybrid.m_previousSettings.normalBiasVoxels
                 || settings.temporal != hybrid.m_previousSettings.temporal
                 || settings.historyFrames != hybrid.m_previousSettings.historyFrames
                 || settings.specularOcclusion != hybrid.m_previousSettings.specularOcclusion
                 || settings.fieldResolution != hybrid.m_previousSettings.fieldResolution
                 || settings.restirGI != hybrid.m_previousSettings.restirGI
                 || settings.restirSpatial != hybrid.m_previousSettings.restirSpatial
                 || settings.restirSpecular != hybrid.m_previousSettings.restirSpecular)
        {
            hybrid.InvalidateHistory("settings");
        }
        // Backend availability and a published field generation can change the traced representation
        // without changing the requested settings. Histories and the visibility guide follow it.
        if (hybrid.m_previousHardwareMask != hardwareMask || hybrid.m_previousVisibility != visibility)
        {
            hybrid.InvalidateHistory("provider_changed");
        }
        hybrid.m_recordedRadianceGeneration = voxelGI.GetRadianceGeneration();
        // One injection since the last frame keeps bounce history: the trace measures the change between
        // the previous and the new cache along the same rays, and the temporal pass moves the history by
        // it, so a light that moves every frame still accumulates. A new bounce source or intensity, or
        // several injections in between, make the old history incomparable.
        const uint64_t radianceSteps = hybrid.m_recordedRadianceGeneration - hybrid.m_radianceGeneration;
        // A failed snapshot allocation binds the current cache as a safe descriptor fallback.
        // It cannot measure a lighting change: restart hit-radiance histories on that frame.
        const bool missingPrevious = radianceSteps != 0 && !voxelGI.HasPreviousRadiance();
        const bool radianceReset =
            settings.indirectIntensity != hybrid.m_previousSettings.indirectIntensity || radianceSteps > 1 || missingPrevious;
        const bool hardwareBounce     = (hardwareMask & 8u) != 0;
        const bool hardwareReflection = (hardwareMask & 16u) != 0;
        // Traced hit lighting keeps its history through light and material edits, which fade through the constant
        // windows. A renderer lighting toggle changes what the histories estimate, as a Lumen settings change does.
        const bool tracedLightingChanged = settings.analyticLighting != hybrid.m_previousSettings.analyticLighting
                                        || settings.emissiveLighting != hybrid.m_previousSettings.emissiveLighting
                                        || settings.shadows != hybrid.m_previousSettings.shadows;
        const bool bounceReset           = hybrid.m_frame == 0 || radianceReset || (hardwareBounce && tracedLightingChanged);
        const bool reflectionReset =
            reflections != hybrid.m_previousReflections || radianceReset || (hardwareReflection && tracedLightingChanged);
        hybrid.m_uniforms.bounce = glm::uvec4(1u, hybrid.m_valid && !bounceReset ? 1u : 0u, 0u,
                                              !relax && radianceSteps == 1 && !missingPrevious && !hardwareBounce ? 1u : 0u);
        hybrid.m_uniforms.reflection =
            glm::uvec4(reflections ? 1u : 0u, hybrid.m_valid && !reflectionReset ? 1u : 0u,
                       settings.continuousReflectionReprojection ? 1u : 0u,
                       !relax && radianceSteps == 1 && !missingPrevious && !hardwareReflection ? 1u : 0u);
        const bool hardwareTrace = voxelGI.UsesHardwareQueries();
        // Only geometry-dependent weights survive an unchanged receiver image.
        // Lighting and guide values are always read from this frame's inputs.
        const bool unchangedReceivers = hybrid.m_valid
                                     && hybrid.m_recordedProjectionView == hybrid.m_uniforms.previousProjectionView
                                     && hybrid.m_geometry == hybrid.m_scene->GetGeometryRevision()
                                     && hybrid.m_surface == hybrid.m_scene->GetSurfaceRevision();
        hybrid.m_recordedSettings     = settings;
        hybrid.m_recordedVisibility   = visibility;
        // Keep the tile and 64-frame proposal schedules aligned while changing the random scramble.
        hybrid.m_uniforms.sampling = glm::uvec4(
            hybrid.m_frame + 1024u * settings.samplingPhase, reference ? settings.referenceSamples : settings.samples,
            settings.referenceSamples != 0 ? 256u : settings.historyFrames, hybrid.m_valid ? 1 : 0);
        // A guide from a successful frame can survive geometry, opacity and sampling-setting resets.
        // Provider changes use different visibility geometry and must relearn the proposal.
        // A reset reason alone cannot make a fresh or failed-frame guide safe to read.
        const std::string_view reason     = hybrid.m_resetReason;
        const bool             guideValid = hadValidHistory && hybrid.m_previousGuideWritten
                                         && (hybrid.m_valid || reason == "geometry_or_opacity" || reason == "settings");
        hybrid.m_uniforms.provider        = glm::uvec4(hardwareTrace ? 1u : 0u, guideValid ? 1u : 0u, hardwareMask,
                                                       reference ? settings.referenceTileStride : 1u);
        hybrid.m_uniforms.rejection       = Vec4(ZEN_HYBRID_PLANE_REJECTION, settings.specularOcclusion ? 1.0f : 0.0f,
                                                 settings.temporal || settings.referenceSamples != 0 ? 1.0f : 0.0f,
                                                 settings.referenceSamples != 0 ? 1.0f : 0.0f);
        hybrid.m_uniforms.resolution      = glm::uvec4(view.width, view.height, divisor, unchangedReceivers ? 1u : 0u);
        hybrid.m_uniforms.reservoir =
            glm::uvec4(restirMask, settings.diffuseTemporalM, settings.reflectionTemporalM, relax ? 1u : 0u);
        hybrid.m_surfaces = surfaces;
        hybrid.PrepareGuides(graph);
        if (cacheReady)
        {
            hybrid.m_worldCache.Record(graph, voxelGI, settings, *hybrid.m_scene, hybrid.Receivers());
        }

        result.radiance    = sources;
        result.hybrid      = &hybrid;
        result.skyLight    = skyLight;
        result.countBytes  = countRequested ? countBytes : 0;
        result.noGuide     = noGuide;
        result.specularSky = specularSky;
        if (probes)
        {
            result.probes = &hybrid.m_screenProbes;
            // Only enabled reflections store intensity-scaled hit radiance in the probe history.
            result.probeReset = !hybrid.m_valid || reflections != hybrid.m_previousReflections
                             || (reflections && settings.indirectIntensity != hybrid.m_previousSettings.indirectIntensity);
            result.pixelReset = settings != hybrid.m_previousSettings;
        }
    }
    return result;
}
} // namespace zen::rc
