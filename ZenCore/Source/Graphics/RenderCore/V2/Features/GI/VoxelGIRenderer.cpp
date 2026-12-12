#include "Math/Math.h"
#include "Utils/Errors.h"
#include "Graphics/RenderCore/V2/Renderer/VoxelGIRenderer.h"
#include "Graphics/RenderCore/V2/Renderer/VoxelizerBase.h"
#include "Graphics/RenderCore/V2/Renderer/SceneShadowRenderer.h"
#include "Graphics/RenderCore/V2/RenderScene.h"
#include "Platform/ConfigLoader.h"
#include "Graphics/RenderCore/V2/RenderConfig.h"
#include "Graphics/Shared/EnvironmentSampling.h"
#include "Graphics/Shared/VoxelGI.h"
#include "Graphics/RenderCore/V2/SceneLighting.h"
#include "Graphics/RenderCore/V2/VoxelResourcePlanning.h"
#include <cmath>
#include <cstring>
#include <bit>
#include <iterator>

namespace zen::rc
{
namespace
{
// light_visibility_cache.glsl: a light count and the cached lights precede the class masks.
constexpr uint64_t kLightCacheHeaderBytes = sizeof(Vec4) + MaxSceneLights * sizeof(GPULight);

// Light-visibility caches are copied into their history, so they are transfer sources and destinations.
RHIBuffer* CreateLightCache(RenderDevice* device, uint64_t bytes, NameID name)
{
    RHIBufferCreateInfo info;
    info.size         = bytes;
    info.tag          = name;
    info.allocateType = RHIBufferAllocateType::eGPU;
    info.usageFlags.SetFlags(RHIBufferUsageFlagBits::eStorageBuffer, RHIBufferUsageFlagBits::eTransferSrcBuffer,
                             RHIBufferUsageFlagBits::eTransferDstBuffer);
    return device->CreateBuffer(info);
}
} // namespace

bool VoxelGISettings::UsesRayShadows(bool hardwareReady) const
{
    // Direct shadows trace HW rays when HW RT is selected and ready; Compute uses shadow maps.
    return shadows && rtShadows && hardwareReady && rayProvider != RayProvider::Voxel;
}

uint32_t VoxelGISettings::GetHardwareFeatureMask() const
{
    // Existing shader uniforms use six feature bits. A tier always owns all six.
    return rayProvider == RayProvider::Voxel ? 0u : 63u;
}

VoxelGIRenderer::VoxelGIRenderer(RenderDevice* device, VoxelizerBase* voxelizer, const VoxelGISettings* settings) :
    m_rayQuery(device), m_device(device), m_voxelizer(voxelizer)
{
    if (settings != nullptr)
    {
        m_settings = *settings;
    }
    else
    {
        LoadSettings();
    }
}

namespace
{
// Keys of removed GI options. Older configs still load; each key present is logged and ignored.
const char* const kRemovedConfigurationKeys[] = {"voxel_gi_mode",
                                                 "voxel_gi_backend",
                                                 "voxel_gi_history_response",
                                                 "voxel_gi_compute_traversal",
                                                 "voxel_gi_brick_resolution",
                                                 "voxel_gi_relax_denoiser",
                                                 "voxel_gi_radiance_cache",
                                                 "voxel_gi_native_probe_benchmark",
                                                 "voxel_gi_probe_radiance_cache",
                                                 "voxel_gi_probe_mode",
                                                 "voxel_gi_lumen_max_ray_intensity"};

bool ValidPixelGatherControls(const PixelGatherControls& settings)
{
    return settings.rayIntensityScale >= 0 && settings.rayIntensityScale <= 65504 && settings.rayIntensityFallback >= 0
        && settings.rayIntensityFallback <= 65504 && settings.reservoirWeightLimit >= 0
        && settings.reservoirWeightLimit <= 65504 && settings.youngReceiverSampleCount <= 32 && settings.youngReceiverAge <= 64
        && settings.diffuseTemporalM >= 1 && settings.diffuseTemporalM <= 120 && settings.reflectionTemporalM >= 1
        && settings.reflectionTemporalM <= 120 && settings.worldCacheSeedYoungFrames <= 32 && settings.historyFixFrames >= 1
        && settings.historyFixFrames <= 32 && settings.atrousPasses <= 3 && settings.atrousEdgeStrength >= 0.125
        && settings.atrousEdgeStrength <= 8 && settings.historyFrames >= 1 && settings.historyFrames <= 256
        && settings.rayProvider <= VoxelGISettings::RayProvider::Hardware;
}
} // namespace

bool ValidateVoxelGISettings(const VoxelGISettings& settings)
{
    return ValidPixelGatherControls(settings)
        && (!settings.pixelGather || ValidPixelGatherControls(settings.pixelGatherFallback))
        && std::isfinite(settings.indirectIntensity) && settings.indirectIntensity >= 0 && settings.indirectIntensity <= 10
        && std::isfinite(settings.normalBiasVoxels) && settings.normalBiasVoxels >= 0.5f && settings.normalBiasVoxels <= 4
        && settings.worldCacheTileSize >= 6 && settings.worldCacheTileSize <= 16 && settings.worldCacheHistory >= 1
        && settings.worldCacheHistory <= 128 && settings.worldCacheUnusedFrames >= 1 && settings.worldCacheUnusedFrames <= 4096
        && (settings.samples == 1 || settings.samples == 2 || settings.samples == 4)
        && (settings.referenceSamples == 0 || settings.referenceSamples == 64 || settings.referenceSamples == 256
            || settings.referenceSamples == 1024 || settings.referenceSamples == 4096)
        && (settings.referenceTileStride == 1 || (settings.referenceTileStride == 8 && settings.referenceSamples != 0))
        && settings.anchoredProbeHistoryFrames >= VoxelGISettings::kMinAnchoredProbeHistoryFrames
        && settings.anchoredProbeHistoryFrames <= VoxelGISettings::kMaxAnchoredProbeHistoryFrames
        && settings.samplingPhase <= 63u && settings.restirSpatialSamples >= 1 && settings.restirSpatialSamples <= 4
        && static_cast<uint32_t>(settings.reflections) <= static_cast<uint32_t>(VoxelGISettings::Reflections::On)
        && (settings.fieldResolution == 32 || settings.fieldResolution == 64)
        && (settings.pixelResolutionDivisor == 0 || settings.pixelResolutionDivisor == 1 || settings.pixelResolutionDivisor == 2
            || settings.pixelResolutionDivisor == 4);
}

uint32_t ResolvePixelResolutionDivisor(uint32_t requested, uint32_t outputHeight)
{
    constexpr uint32_t minimumLines = 540;
    uint32_t           divisor      = requested;
    if (divisor == 0)
    {
        divisor = outputHeight >= 4 * minimumLines ? 4u : outputHeight >= 2 * minimumLines ? 2u : 1u;
    }
    return divisor;
}

const char* GetHardwareTierUnavailableReason(const VoxelGISettings& settings, const RHIGPUInfo& gpu)
{
    const char* reason = nullptr;
    if (!gpu.rayQuery.IsUsable())
    {
        reason = "ray_query_unavailable";
    }
    else if (settings.rayTracingPipeline && !SupportsHybridRayTracingPipeline(gpu))
    {
        reason = "rt_pipeline_unavailable";
    }
    return reason;
}

bool IsPersistentHardwareTierFailure(const char* reason)
{
    const char* const persistent[] = {"ray_query_features_disabled_or_unavailable", "acceleration_structure_budget",
                                      "scene_build_preparation_failed",
                                      "hit_shading_stream_uncommitted_or_allocation_or_budget"};
    bool              failed       = false;
    for (const char* candidate : persistent)
    {
        failed = failed || (reason != nullptr && std::strcmp(reason, candidate) == 0);
    }
    return failed;
}

void VoxelGIRenderer::SetAutomaticTier(bool automatic)
{
    if (automatic != m_automaticTier)
    {
        m_tierFallback = nullptr;
    }
    m_automaticTier = automatic;
}

bool VoxelGIRenderer::SetSettings(const VoxelGISettings& settings)
{
    const bool valid = ValidateVoxelGISettings(settings);

    if (valid)
    {
        // A changed tier request retries the HW tier.
        if (settings.rayProvider != m_settings.rayProvider || settings.rayTracingPipeline != m_settings.rayTracingPipeline
            || settings.accelerationStructureBudgetMB != m_settings.accelerationStructureBudgetMB)
        {
            m_tierFallback = nullptr;
        }

        if (settings.normalBiasVoxels != m_settings.normalBiasVoxels
            || settings.environmentLighting != m_settings.environmentLighting || settings.rayProvider != m_settings.rayProvider)
        {
            m_distributionTextureRevision = 0;
            m_environmentRevision         = 0;
        }

        if (settings.shadows != m_settings.shadows || settings.rtShadows != m_settings.rtShadows
            || settings.UsesRayShadows(m_hardwareQueries) != m_settings.UsesRayShadows(m_hardwareQueries)
            || settings.rayProvider != m_settings.rayProvider || settings.analyticLighting != m_settings.analyticLighting
            || settings.emissiveLighting != m_settings.emissiveLighting
            || settings.normalBiasVoxels != m_settings.normalBiasVoxels)
        {
            m_lightingRevision = 0;
        }

        m_settings = settings;
    }

    return valid;
}

bool LoadVoxelGISettings(const platform::ConfigLoader& config, VoxelGISettings& output, const VoxelGISettings& defaults)
{
    VoxelGISettings settings  = defaults;

    bool valid                = config.ReadNumber("voxel_gi_indirect_intensity", settings.indirectIntensity);

    valid                    &= config.ReadNumber("voxel_gi_normal_bias_voxels", settings.normalBiasVoxels);

    valid                    &= config.ReadBool("voxel_gi_shadow_enabled", settings.shadows);
    valid                    &= config.ReadBool("voxel_gi_rt_shadows", settings.rtShadows);

    valid                    &= config.ReadBool("voxel_gi_analytic_lighting", settings.analyticLighting);

    valid                    &= config.ReadBool("voxel_gi_environment_lighting", settings.environmentLighting);

    valid                    &= config.ReadBool("voxel_gi_emissive_lighting", settings.emissiveLighting);

    valid                    &= config.ReadNumber("voxel_gi_samples", settings.samples);
    valid &= config.ReadNumber("voxel_gi_acceleration_structure_budget_mb", settings.accelerationStructureBudgetMB);
    valid &= config.ReadNumber("voxel_gi_reference_samples", settings.referenceSamples);
    valid &= config.ReadNumber("voxel_gi_reference_tile_stride", settings.referenceTileStride);
    valid &= config.ReadNumber("voxel_gi_sampling_phase", settings.samplingPhase);
    valid &= config.ReadNumber("voxel_gi_history_frames", settings.historyFrames);
    valid &= config.ReadBool("voxel_gi_temporal", settings.temporal);
    if (config.GetString("voxel_gi_pixel_resolution_divisor", "") == "auto")
    {
        settings.pixelResolutionDivisor = 0;
    }
    else
    {
        // Automatic is spelled "auto"; a numeric zero is rejected like other invalid divisors.
        valid &= config.ReadNumber("voxel_gi_pixel_resolution_divisor", settings.pixelResolutionDivisor)
              && (!config.HasKey("voxel_gi_pixel_resolution_divisor") || settings.pixelResolutionDivisor != 0);
    }
    valid &= config.ReadBool("voxel_gi_restir", settings.restirGI);
    valid &= config.ReadNumber("voxel_gi_ray_intensity_scale", settings.rayIntensityScale);
    valid &= config.ReadNumber("voxel_gi_ray_intensity_fallback", settings.rayIntensityFallback);
    valid &= config.ReadNumber("voxel_gi_reservoir_weight_limit", settings.reservoirWeightLimit);
    valid &= config.ReadNumber("voxel_gi_young_receiver_sample_count", settings.youngReceiverSampleCount);
    valid &= config.ReadNumber("voxel_gi_young_receiver_age", settings.youngReceiverAge);
    valid &= config.ReadNumber("voxel_gi_diffuse_temporal_m", settings.diffuseTemporalM);
    valid &= config.ReadNumber("voxel_gi_reflection_temporal_m", settings.reflectionTemporalM);
    valid &= config.ReadNumber("voxel_gi_world_cache_seed_young_frames", settings.worldCacheSeedYoungFrames);
    valid &= config.ReadNumber("voxel_gi_history_fix_frames", settings.historyFixFrames);
    valid &= config.ReadNumber("voxel_gi_atrous_passes", settings.atrousPasses);
    valid &= config.ReadNumber("voxel_gi_atrous_edge_strength", settings.atrousEdgeStrength);
    valid &= config.ReadBool("voxel_gi_history_fixed_firefly", settings.historyFixedFirefly);
    valid &= config.ReadBool("voxel_gi_traced_specular_sky", settings.tracedSpecularSky);
    valid &= config.ReadBool("voxel_gi_resolution_scaled_history", settings.resolutionScaledHistory);
    valid &= config.ReadBool("voxel_gi_continuous_reflection_reprojection", settings.continuousReflectionReprojection);
    valid &= config.ReadBool("voxel_gi_restir_spatial", settings.restirSpatial);
    valid &= config.ReadNumber("voxel_gi_restir_spatial_samples", settings.restirSpatialSamples);
    valid &= config.ReadBool("voxel_gi_restir_spatial_visibility", settings.restirSpatialVisibility);
    valid &= config.ReadBool("voxel_gi_restir_specular", settings.restirSpecular);
    valid &= config.ReadBool("voxel_gi_filter", settings.filter);
    valid &= config.ReadBool("voxel_gi_data_driven_anti_lag", settings.dataDrivenAntiLag);
    valid &= config.ReadBool("voxel_gi_young_receiver_samples", settings.youngReceiverSamples);
    valid &= config.ReadBool("voxel_gi_world_radiance_cache", settings.worldRadianceCache);
    valid &= config.ReadBool("voxel_gi_world_cache_secondary_specular", settings.worldCacheSecondarySpecular);
    valid &= config.ReadBool("voxel_gi_world_cache_feedback", settings.worldCacheFeedback);
    valid &= config.ReadBool("voxel_gi_world_cache_seed", settings.worldCacheSeed);
    valid &= config.ReadNumber("voxel_gi_world_cache_tile_size", settings.worldCacheTileSize);
    valid &= config.ReadNumber("voxel_gi_world_cache_history", settings.worldCacheHistory);
    valid &= config.ReadNumber("voxel_gi_world_cache_unused_frames", settings.worldCacheUnusedFrames);
    valid &= config.ReadNumber("voxel_gi_anchored_probe_history_frames", settings.anchoredProbeHistoryFrames);
    valid &= config.ReadBool("voxel_gi_screen_probes", settings.screenProbeGI);
    valid &= config.ReadBool("voxel_gi_native_shadow_reuse", settings.nativeShadowReuse);
    valid &= config.ReadBool("voxel_gi_shadow_reuse", settings.shadowReuse);
    valid &= config.ReadBool("voxel_gi_bicubic_history", settings.bicubicHistory);
    valid &= config.ReadBool("voxel_gi_anti_firefly", settings.antiFirefly);
    valid &= config.ReadBool("voxel_gi_footprint_receivers", settings.footprintReceivers);
    valid &= config.ReadBool("voxel_gi_denoiser_validation", settings.denoiserValidation);
    valid &= config.ReadBool("voxel_gi_ray_tracing_pipeline", settings.rayTracingPipeline);
    valid &= config.ReadBool("voxel_gi_indirect_diffuse", settings.indirectDiffuse);
    valid &= config.ReadBool("voxel_gi_specular_occlusion", settings.specularOcclusion);
    const char* defaultReflections     = settings.reflections == VoxelGISettings::Reflections::Off  ? "false"
                                       : settings.reflections == VoxelGISettings::Reflections::Auto ? "auto"
                                                                                                    : "true";
    valid                             &= config.ReadNumber("voxel_gi_field_resolution", settings.fieldResolution);
    const std::string reflections      = config.GetString("voxel_gi_reflections", defaultReflections);
    valid                             &= reflections == "auto" || reflections == "true" || reflections == "false";
    settings.reflections               = reflections == "true"  ? VoxelGISettings::Reflections::On
                                       : reflections == "false" ? VoxelGISettings::Reflections::Off
                                                                : VoxelGISettings::Reflections::Auto;
    const char*       defaultProvider  = settings.rayProvider == VoxelGISettings::RayProvider::Voxel    ? "voxel"
                                       : settings.rayProvider == VoxelGISettings::RayProvider::Hardware ? "hardware"
                                                                                                        : "auto";
    const std::string provider         = config.GetString("voxel_gi_ray_provider", defaultProvider);
    valid                             &= provider == "auto" || provider == "voxel" || provider == "hardware";
    settings.rayProvider               = provider == "hardware" ? VoxelGISettings::RayProvider::Hardware
                                       : provider == "voxel"    ? VoxelGISettings::RayProvider::Voxel
                                                                : VoxelGISettings::RayProvider::Auto;
    for (const char* key : kRemovedConfigurationKeys)
    {
        if (config.HasKey(key))
        {
            LOGI("{} was removed and is ignored", key);
        }
    }
    valid = valid && ValidateVoxelGISettings(settings);

    if (valid)
    {
        output = settings;
    }

    return valid;
}

void VoxelGIRenderer::LoadSettings()
{
    if (!LoadVoxelGISettings(platform::ConfigLoader::GetInstance(), m_settings))
    {
        LOGW("Invalid voxel_gi settings; using defaults");
    }
}

bool VoxelGIRenderer::PrepareMipViews(RHITexture* texture, HeapVector<RHITextureView*>& views)
{
    bool valid = texture != nullptr;

    if (valid)
    {
        for (uint32_t mip = static_cast<uint32_t>(views.size()); mip < texture->GetNumMipmaps() && valid; ++mip)
        {
            TextureViewFormat format;

            format.dimension     = TextureDimension::e3D;

            format.baseMipLevel  = mip;

            RHITextureView* view = m_device->CreateTextureView(
                texture, format, NameID(fmt::format("{}_mip_{}", texture->GetBaseInfo().tag.c_str(), mip)));

            valid = view != nullptr;

            if (valid)
            {
                views.push_back(view);
            }
        }
    }

    return valid;
}

bool VoxelGIRenderer::Init()
{
    bool valid = IsInitialized();

    if (!valid && m_voxelizer != nullptr && m_voxelizer->EnsureReady())
    {
        TextureFormat format;

        format.dimension = TextureDimension::e3D;

        format.format    = DataFormat::eR16G16B16A16SFloat;

        format.width     = m_voxelizer->GetVoxelTexResolution();

        format.height    = format.width;

        format.depth     = format.width;

        format.mipmaps   = std::bit_width(format.width);

        m_radiance       = m_device->CreateTextureStorage(format, {.copyUsage = true}, "voxel_radiance");

        if (m_radiance != nullptr)
        {
            format.mipmaps  = 1;

            m_skyIrradiance = m_device->CreateTextureStorage(format, {.copyUsage = true}, "voxel_sky_irradiance");
        }

        if (m_skyIrradiance != nullptr && m_unshadowedMap == nullptr)
        {
            // Field gathers without scene shadow maps read zeroed shadow data: every light unshadowed.
            TextureFormat unshadowed;
            unshadowed.format      = DataFormat::eR32SFloat;
            unshadowed.dimension   = TextureDimension::e2D;
            unshadowed.width       = 1;
            unshadowed.height      = 1;
            unshadowed.depth       = 1;
            unshadowed.arrayLayers = 1;
            m_unshadowedMap        = m_device->CreateTextureSampled(unshadowed, {}, "voxel_unshadowed_map");
            if (m_unshadowedMap != nullptr)
            {
                TextureViewFormat view;
                view.dimension      = TextureDimension::e2D;
                view.arrayView      = true;
                m_unshadowedMapView = m_device->CreateTextureView(m_unshadowedMap, view, "voxel_unshadowed_array");
            }
            m_unshadowedSampler = m_device->CreateSampler({});
        }

        if (m_skyIrradiance != nullptr)
        {
            format.width = format.height = format.depth = format.mipmaps = 1;
            m_emptyLighting      = m_device->CreateTextureStorage(format, {.copyUsage = true}, "unused_gi_lighting");
            m_environmentColumns = m_device->CreateStorageBuffer(ZEN_ENVIRONMENT_IMPORTANCE_ROWS
                                                                     * (ZEN_ENVIRONMENT_IMPORTANCE_SIZE + 1u) * sizeof(float),
                                                                 nullptr, "environment_columns");
            m_environmentRows = m_device->CreateStorageBuffer((ZEN_ENVIRONMENT_IMPORTANCE_ROWS + 1u) * sizeof(float), nullptr,
                                                              "environment_rows");
            m_environmentHarmonics = m_device->CreateStorageBuffer((ZEN_ENVIRONMENT_HARMONIC_GROUPS + 1u)
                                                                       * ZEN_ENVIRONMENT_HARMONIC_COEFFICIENTS * sizeof(Vec4),
                                                                   nullptr, "environment_harmonics");
            m_environmentLuminance =
                m_device->CreateStorageBuffer(ZEN_ENVIRONMENT_IMPORTANCE_ROWS * ZEN_ENVIRONMENT_IMPORTANCE_SIZE * sizeof(float),
                                              nullptr, "environment_luminance");
            m_environmentTiles =
                m_device->CreateStorageBuffer(ZEN_ENVIRONMENT_TILE_CDF_SIZE * sizeof(float), nullptr, "environment_tiles");
            // Count, tile indices, residual CDF, three scalar RGB energy components and angular spread per source.
            m_environmentSources = m_device->CreateStorageBuffer((2u + 5u * ZEN_ENVIRONMENT_MAX_SOURCES + ZEN_ENVIRONMENT_TILES)
                                                                     * sizeof(uint32_t),
                                                                 nullptr, "environment_sources");
            m_environmentResidualColumns = m_device->CreateStorageBuffer(
                ZEN_ENVIRONMENT_IMPORTANCE_ROWS * (ZEN_ENVIRONMENT_IMPORTANCE_SIZE + 1u) * sizeof(float), nullptr,
                "environment_residual_columns");
            m_environmentResidualRows = m_device->CreateStorageBuffer((ZEN_ENVIRONMENT_IMPORTANCE_ROWS + 1u) * sizeof(float),
                                                                      nullptr, "environment_residual_rows");
        }

        valid = IsInitialized() && m_emptyLighting != nullptr && PrepareMipViews(m_radiance, m_radianceMips)
             && PrepareMipViews(m_voxelizer->GetVoxelTextures().pAlbedo, m_albedoMips) && m_voxelizer->EnableRadianceInputs();

        if (valid)
        {
            // Hit-radiance bindings need the light-visibility caches before a frame graph sizes them.
            PrepareLightCache(false);

            valid = m_lightCache != nullptr && m_previousLightCache != nullptr;
        }

        if (!valid)
        {
            LOGE("Voxel GI resource creation failed");

            Destroy();
        }
    }

    return valid;
}

void VoxelGIRenderer::SetRenderScene(RenderScene* scene)
{
    m_rayQuery.Destroy();
    m_nativeDynamicGeometry.Destroy(*m_device);
    m_nativeDynamicRevision = 0;
    m_nativeDynamicCount    = 0;
    // Another scene may build on the HW tier.
    m_requestedHardware = false;
    m_tierFallback      = nullptr;
    if (m_field)
    {
        m_field->Destroy();
    }
    ++m_fieldSerial;
    m_fieldActive                 = false;
    m_preparingField              = false;
    m_skyVisibility               = 0;
    m_hardwareQueries             = false;
    m_hardwareFeatureMask         = 0;
    m_scene                       = scene;

    m_geometryRevision            = 0;

    m_lightingRevision            = 0;

    m_distributionTextureRevision = 0;
    m_environmentRevision         = 0;

    m_radianceValid               = false;
}

void VoxelGIRenderer::PrepareLightCache(bool requested)
{
    // The cache has a mask per class texel of the voxelizer's class owners.
    const RHITexture* classOwner = m_voxelizer->GetVoxelTextures().pClassOwner;

    const uint64_t headerBytes   = kLightCacheHeaderBytes + sizeof(uint32_t);

    uint64_t bytes               = headerBytes;

    bool active                  = requested && classOwner != nullptr;

    if (active)
    {
        const uint64_t resolution = classOwner->GetWidth();

        const uint64_t masks      = uint64_t(ZEN_VOXEL_SURFACE_CLASSES) * resolution * resolution * resolution;

        active                    = ValidateGIStorageBuffer(masks + kLightCacheHeaderBytes / sizeof(uint32_t), sizeof(uint32_t),
                                                            m_device->GetGPUInfo(), bytes)
                                 == GIResourceStatus::eSuccess;

        bytes                     = active ? bytes : headerBytes;
    }

    if (m_lightCache == nullptr || m_previousLightCache == nullptr || bytes != m_lightCacheBytes)
    {
        m_device->DestroyBuffer(m_lightCache);

        m_device->DestroyBuffer(m_previousLightCache);


        m_lightCache         = CreateLightCache(m_device, bytes, "voxel_light_cache");

        m_previousLightCache = CreateLightCache(m_device, bytes, "voxel_previous_light_cache");


        // A zero light count makes a lookup of a never-injected cache dark instead of undefined.
        const HeapVector<uint8_t> zeros(kLightCacheHeaderBytes, uint8_t{0});

        for (RHIBuffer* cache : {m_lightCache, m_previousLightCache})
        {
            if (cache != nullptr)
            {
                m_device->UpdateBuffer(cache, static_cast<uint32_t>(kLightCacheHeaderBytes), zeros.data());
            }
        }

        m_lightCacheBytes              = bytes;


        m_lightCacheHistoryInitialized = false;

        if (requested && !active)
        {
            LOGW("Voxel light-visibility cache does not fit a storage buffer; hits use the isotropic radiance");
        }

        m_lightingRevision = 0;

        m_radianceValid    = false;
    }

    active = active && m_lightCache != nullptr && m_previousLightCache != nullptr;

    if (active != m_lightCacheActive)
    {
        // The radiance changes meaning with the cache: reinject it immediately.
        m_lightingRevision = 0;

        m_radianceValid    = false;
    }

    m_lightCacheActive = active;
}

void VoxelGIRenderer::BindFrameData(RDGPassDescBase& pass) const
{
    pass.BindValue("uSceneData", m_scene->GetIndirectSceneUniformData(), sizeof(SceneUniformData));

    pass.BindValue("uGISettings", m_uniforms);
}

bool VoxelGIRenderer::UsesComputeQueries() const
{
    return m_fieldActive;
}

bool VoxelGIRenderer::IsRefiningField() const
{
    return m_fieldActive && m_field && m_scene != nullptr && (m_field->LocalWorkRemains() || !m_field->IsCurrent(*m_scene));
}

void VoxelGIRenderer::BindLightingInputs(RDGPassDescBase& pass, bool environment) const
{
    pass.BindValue("uGISettings", m_uniforms);
    if (environment)
    {
        const EnvTexture& env = m_scene->GetEnvTexture();
        pass.BindSampledTexture("coneEnvironmentMap", env.pPrefilteredSampler, env.pPrefiltered->GetDefaultView());
    }
}

void VoxelGIRenderer::BindSecondaryBRDF(RDGPassDescBase& pass) const
{
    const EnvTexture& env = m_scene->GetEnvTexture();
    pass.BindSampledTexture("secondaryBRDFMap", env.pLutBRDFSampler, env.pLutBRDF->GetDefaultView());
}

bool VoxelGIRenderer::UsesRayTracingPipeline() const
{
    return m_hardwareQueries && m_settings.rayTracingPipeline && SupportsHybridRayTracingPipeline(m_device->GetGPUInfo());
}

void VoxelGIRenderer::BindRayInputs(RDGPassDescBase& pass) const
{
    BindLightingInputs(pass, true);
    pass.BindSampledTexture(
        "voxelOpacity", m_voxelizer->GetVoxelSampler(),
        (UsesVoxelLighting() ? m_voxelizer->GetVoxelTextures().pAlbedo : m_emptyLighting)->GetDefaultView());
}

void VoxelGIRenderer::BindHardwareRayInputs(RDGPassDescBase& pass, bool environment, bool occluders) const
{
    if (environment)
    {
        BindRayInputs(pass);
    }
    else
    {
        BindLightingInputs(pass);
    }
    m_rayQuery.BindInputs(pass, *m_scene);
    if (occluders)
    {
        pass.BindStorageBuffer("LightOccluders", m_lightOccluders);
    }
}

void VoxelGIRenderer::BindFieldInputs(RDGPassDescBase& pass) const
{
    // Gather passes read near-light visibility from the frame's shadow maps (hit_radiance.glsl). A frame
    // without them, which the renderer never composes with field GI, sees every light unshadowed.
    VERIFY_EXPR(m_fieldActive);
    m_field->BindCompositeInputs(pass);
    if (m_shadowMaps != nullptr)
    {
        m_shadowMaps->BindLightingInputs(pass);
    }
    else
    {
        static const SceneShadowUniformData unshadowed{};
        pass.BindValue("uSceneShadows", unshadowed);
        pass.BindSampledTexture("sceneShadowMaps", m_unshadowedSampler, m_unshadowedMapView);
        pass.BindSampledTexture("sceneShadowMaxDepth", m_unshadowedSampler, m_unshadowedMapView);
    }
}

void VoxelGIRenderer::BindNativeFieldInputs(RDGPassDescBase& pass, bool environment) const
{
    VERIFY_EXPR(m_fieldActive && UsesVoxelLighting());
    m_field->BindCompositeInputs(pass);
    // Native Compute traces committed dynamic triangles while the static scene and
    // light-detail regions use the distance field. A continuously moving mesh must
    // not make every ray from its still-building field region unavailable.
    DistanceFieldLocalsUniform locals = m_field->GetLocalsUniform();
    for (uint32_t index = 0; index < locals.header.x; ++index)
    {
        if (locals.volumes[index].slot.w != 0u)
        {
            locals.volumes[index].slot.z = 0u;
        }
    }
    pass.BindValue("uDistanceFieldLocals", locals);
    BindSceneRayGeometry(pass, *m_device, *m_scene, false);
    pass.BindStorageBuffer("TriangleRecords", m_scene->GetVoxelTriangleBuffer());
    pass.BindStorageBuffer("NativeDynamicGeometry", m_nativeDynamicGeometry.GetBuffer());
    BindLightingInputs(pass, environment);
    const VoxelTextures& textures = m_voxelizer->GetVoxelTextures();
    pass.BindSampledTexture("nativeReflectance", m_voxelizer->GetVoxelSampler(),
                            m_voxelizer->UsesAveragedReflectance() ? textures.pReflectance->GetDefaultView()
                                                                   : textures.pAlbedoView);
    pass.BindSampledTexture("nativeNormal", m_voxelizer->GetVoxelSampler(), textures.pNormal->GetDefaultView());
    pass.BindSampledTexture("nativeEmission", m_voxelizer->GetVoxelSampler(), textures.pEmissiveView);
    pass.BindValue("uNativeFieldData",
                   glm::uvec4(m_voxelizer->UsesAveragedReflectance() ? 1u : 0u, m_nativeDynamicCount, 0u, 0u));
}

void VoxelGIRenderer::BindShadowInputs(RDGPassDescBase& pass, SceneShadowRenderer* shadows, bool forwardMaterialBound) const
{
    if (UsesHardwareShadows())
    {
        m_rayQuery.BindInputs(pass, *m_scene, forwardMaterialBound);
        pass.BindStorageBuffer("LightOccluders", m_lightOccluders);
    }
    else
    {
        VERIFY_EXPR(shadows != nullptr);
        shadows->BindLightingInputs(pass);
    }
}

void VoxelGIRenderer::BindRayTotals(RDGPassDescBase& pass) const
{
    VERIFY_EXPR(m_rayTotals != nullptr);
    pass.BindStorageBuffer("GIRayTotals", m_rayTotals);
}

void VoxelGIRenderer::ReadRayTotals(RenderGraph& graph)
{
    // Totals are meaningful only in the frame that zeroed them.
    if (m_rayTotalsCleared && m_rayTotalsReadback != nullptr)
    {
        graph.AddTransferPass("ReadGIRayTotals")
            .CopyBuffer(m_rayTotals, m_rayTotalsReadback, {0, 0, kRayTotalsBytes})
            .NeverCull();
        m_rayTotalsRecorded = true;
    }
}

void VoxelGIRenderer::BindHitRadianceInputs(RDGPassDescBase& pass) const
{
    // Only the Compute tier reads cached hit lighting.
    if (!m_hardwareQueries)
    {
        RHITexture* previous = m_previousRadiance != nullptr ? m_previousRadiance : m_radiance;

        pass.BindSampledTexture("hitRadiance", m_voxelizer->GetVoxelSampler(), m_radiance->GetDefaultView());
        pass.BindSampledTexture("hitRadiancePrevious", m_voxelizer->GetVoxelSampler(), previous->GetDefaultView());
        pass.BindSampledTexture("hitNormal", m_voxelizer->GetVoxelSampler(),
                                m_voxelizer->GetVoxelTextures().pNormal->GetDefaultView());

        pass.BindStorageBuffer("HitLightCache", m_lightCache);

        pass.BindStorageBuffer("HitLightCachePrevious", m_previousLightCache);

        const VoxelTextures& textures = m_voxelizer->GetVoxelTextures();

        pass.BindSampledTexture("hitReflectance", m_voxelizer->GetVoxelSampler(),
                                m_voxelizer->UsesAveragedReflectance() ? textures.pReflectance->GetDefaultView()
                                                                       : textures.pAlbedoView);
    }
}

void VoxelGIRenderer::BindEnvironmentSamplingInputs(RDGPassDescBase& pass) const
{
    pass.BindStorageBuffer("EnvironmentColumns", m_environmentColumns);
    pass.BindStorageBuffer("EnvironmentRows", m_environmentRows);
    pass.BindStorageBuffer("EnvironmentLuminance", m_environmentLuminance);
    pass.BindStorageBuffer("EnvironmentTiles", m_environmentTiles);
    pass.BindStorageBuffer("EnvironmentSources", m_environmentSources);
    pass.BindStorageBuffer("EnvironmentResidualColumns", m_environmentResidualColumns);
    pass.BindStorageBuffer("EnvironmentResidualRows", m_environmentResidualRows);
}

void VoxelGIRenderer::BindEnvironmentHarmonics(RDGPassDescBase& pass) const
{
    pass.BindStorageBuffer("EnvironmentHarmonics", m_environmentHarmonics);
}

void VoxelGIRenderer::OnRenderGraphExecuted(RenderFrameResult result)
{
    const bool succeeded = result == RenderFrameResult::eSubmitted;

    if (succeeded)
    {
        ++m_frame;
        m_emptyLightingInitialized |= m_recordedEmptyLighting;
        if (m_recordedEnvironmentDistribution)
        {
            m_distributionTextureRevision = m_recordedTextureRevision;
        }
    }
    m_recordedEmptyLighting           = false;
    m_recordedEnvironmentDistribution = false;

    if (succeeded && m_recordedPreviousRadianceInitialization)
    {
        m_previousRadianceInitialized = true;
    }

    m_recordedPreviousRadianceInitialization   = false;

    m_lightCacheHistoryInitialized            |= succeeded && m_recordedLightCacheHistoryInitialization;

    m_recordedLightCacheHistoryInitialization  = false;

    if (succeeded && m_recordedRadiance)
    {
        m_radianceValid = true;

        ++m_radianceGeneration;
        m_skyVisibility       = m_recordedSkyVisibility;
        m_geometryRevision    = m_recordedGeometry;
        m_lightingRevision    = m_recordedLighting;
        m_environmentRevision = m_recordedEnvironment;
    }
    else if (result == RenderFrameResult::eFailed || result == RenderFrameResult::eBlocked)
    {
        m_geometryRevision            = 0;
        m_lightingRevision            = 0;
        m_distributionTextureRevision = 0;
        m_environmentRevision         = 0;
        m_skyVisibility               = UINT64_MAX;

        m_radianceValid               = false;
    }
    // Query preparation may execute in a frame which falls back before injection.
    // Publish cache revisions only when their radiance was actually recorded.
    m_recordedRadiance = false;
}

void VoxelGIRenderer::OnVisibilityGraphExecuted(RenderFrameResult result)
{
    m_rayQuery.OnRenderGraphExecuted(result);
    if (m_fieldRecorded && m_field)
    {
        m_field->OnRenderGraphExecuted(result);
    }
    m_fieldRecorded = false;
}

void VoxelGIRenderer::Destroy()
{
    m_rayQuery.Destroy();
    m_nativeDynamicGeometry.Destroy(*m_device);
    m_nativeDynamicRevision = 0;
    m_nativeDynamicCount    = 0;
    if (m_field)
    {
        m_field->Destroy();
    }
    m_field.Reset();
    m_fieldResolution     = 0;
    m_fieldActive         = false;
    m_fieldRecorded       = false;
    m_preparingField      = false;
    m_skyVisibility       = 0;
    m_hardwareQueries     = false;
    m_hardwareFeatureMask = 0;
    m_requestedHardware   = false;
    m_tierFallback        = nullptr;
    m_device->DestroyTexture(m_radiance);
    m_device->DestroyTexture(m_emptyLighting);
    m_emptyLighting                   = nullptr;
    m_emptyLightingInitialized        = false;
    m_recordedEmptyLighting           = false;
    m_recordedEnvironmentDistribution = false;
    m_frame                           = 0;

    m_device->DestroyTexture(m_previousRadiance);
    m_previousRadiance = nullptr;




    m_device->DestroyBuffer(m_lightCache);

    m_device->DestroyBuffer(m_previousLightCache);


    m_lightCache                              = nullptr;

    m_previousLightCache                      = nullptr;


    m_lightCacheBytes                         = 0;


    m_lightCacheActive                        = false;

    m_lightCacheHistoryInitialized            = false;

    m_recordedLightCacheHistoryInitialization = false;

    m_previousRadianceInitialized             = false;

    m_recordedPreviousRadianceInitialization  = false;

    m_radianceValid                           = false;

    m_recordedRadiance                        = false;


    m_device->DestroyTexture(m_skyIrradiance);

    m_device->DestroyTexture(m_unshadowedMap);

    m_unshadowedMap     = nullptr;
    m_unshadowedMapView = nullptr;

    m_device->DestroyBuffer(m_environmentColumns);
    m_device->DestroyBuffer(m_environmentRows);
    m_device->DestroyBuffer(m_environmentHarmonics);
    m_device->DestroyBuffer(m_environmentLuminance);
    m_device->DestroyBuffer(m_environmentTiles);
    m_device->DestroyBuffer(m_environmentSources);
    m_device->DestroyBuffer(m_environmentResidualColumns);
    m_device->DestroyBuffer(m_environmentResidualRows);
    m_environmentColumns         = nullptr;
    m_environmentRows            = nullptr;
    m_environmentHarmonics       = nullptr;
    m_environmentLuminance       = nullptr;
    m_environmentTiles           = nullptr;
    m_environmentSources         = nullptr;
    m_environmentResidualColumns = nullptr;
    m_environmentResidualRows    = nullptr;

    m_radiance                   = nullptr;

    m_skyIrradiance              = nullptr;

    m_radianceMips.clear();

    // These views belong to the voxelizer's surviving albedo texture. Reuse even a partial
    // list after failed GI initialization instead of accumulating owned views on each retry.
    m_geometryRevision            = 0;

    m_lightingRevision            = 0;

    m_distributionTextureRevision = 0;
    m_environmentRevision         = 0;
}
} // namespace zen::rc
