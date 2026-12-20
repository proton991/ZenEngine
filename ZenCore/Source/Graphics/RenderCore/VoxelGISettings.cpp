#include "Utils/Errors.h"
#include "Graphics/RenderCore/VoxelGISettings.h"
#include <spdlog/fmt/fmt.h>
#include <algorithm>
#include <limits>
#include <sstream>

namespace zen::rc
{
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

bool ReadHistorySwitches(const platform::ConfigLoader& config, VoxelGISettings& settings)
{
    bool valid  = true;
    valid      &= config.ReadBool("voxel_gi_diffuse_probe_history", settings.diffuseProbeHistory);
    valid      &= config.ReadBool("voxel_gi_specular_probe_history", settings.specularProbeHistory);
    valid      &= config.ReadBool("voxel_gi_rough_reflection_history", settings.roughReflectionHistory);
    valid       &= config.ReadBool("voxel_gi_rough_reflection_spatial", settings.roughReflectionSpatial);
    valid      &= config.ReadBool("voxel_gi_glossy_reflection_history", settings.glossyReflectionHistory);
    valid      &= config.ReadBool("voxel_gi_world_cache_reuse", settings.worldCacheReuse);
    valid      &= config.ReadBool("voxel_gi_sky_guide_history", settings.skyGuideHistory);
    valid      &= config.ReadBool("voxel_gi_restir_history", settings.restirHistory);
    valid      &= config.ReadBool("voxel_gi_output_history", settings.outputHistory);
    return valid;
}

} // namespace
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
    valid &= config.ReadNumber("voxel_gi_per_pixel_samples", settings.perPixelSamples);
    valid &= config.ReadNumber("voxel_gi_reblur_history_frames", settings.reblurSettings.historyFrames);
    valid &= config.ReadNumber("voxel_gi_reblur_stabilization_frames", settings.reblurSettings.stabilizationFrames);
    valid &= config.ReadNumber("voxel_gi_reblur_blur_radius", settings.reblurSettings.blurRadius);
    valid &= config.ReadNumber("voxel_gi_reblur_diffuse_prepass_radius", settings.reblurSettings.diffusePrepassRadius);
    valid &= config.ReadNumber("voxel_gi_reblur_specular_prepass_radius", settings.reblurSettings.specularPrepassRadius);
    valid &= config.ReadBool("voxel_gi_reblur_anti_firefly", settings.reblurSettings.antiFirefly);
    valid &= config.ReadBool("voxel_gi_freeze_diffuse_sampling", settings.freezeDiffuseSampling);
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
    if (config.HasKey("voxel_gi_temporal") || config.HasKey("voxel_gi_filter"))
    {
        settings.SetHistoryDefaults();
    }
    valid &= ReadHistorySwitches(config, settings);
    valid &= config.ReadBool("voxel_gi_data_driven_anti_lag", settings.dataDrivenAntiLag);
    valid &= config.ReadBool("voxel_gi_young_receiver_samples", settings.youngReceiverSamples);
    valid &= config.ReadBool("voxel_gi_world_radiance_cache", settings.worldRadianceCache);
    valid &= config.ReadBool("voxel_gi_world_cache_secondary_specular", settings.worldCacheSecondarySpecular);
    valid &= config.ReadBool("voxel_gi_world_cache_feedback", settings.worldCacheFeedback);
    valid &= config.ReadBool("voxel_gi_world_cache_seed", settings.worldCacheSeed);
    valid &= config.ReadNumber("voxel_gi_world_cache_tile_size", settings.worldCacheTileSize);
    valid &= config.ReadNumber("voxel_gi_world_cache_history", settings.worldCacheHistory);
    valid &= config.ReadNumber("voxel_gi_world_cache_budget_mib", settings.worldCacheBudgetMiB);
    valid &= config.ReadNumber("voxel_gi_world_cache_unused_frames", settings.worldCacheUnusedFrames);
    valid &= config.ReadNumber("voxel_gi_anchored_probe_history_frames", settings.anchoredProbeHistoryFrames);
    valid &= config.ReadBool("voxel_gi_fast_probe_gather", settings.fastProbeGather);
    valid &= config.ReadBool("voxel_gi_sample_local_lights", settings.sampleLocalLights);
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

namespace
{
// Presets removed on 2026-12-03. A config that still names one loads as custom.
const char* const kRemovedPresetNames[] = {"low", "medium", "high", "ultra", "native", "balanced"};

// These controls can retain different values on the hardware gather and its per-pixel fallback.
#define ZEN_PIXEL_OPTION(name, values)          \
    {"voxel_gi_" name, values, true},           \
    {                                           \
        "voxel_gi_fallback_" name, values, true \
    }
constexpr GIConfigOption kOptions[] = {
    {"voxel_gi_enabled", "true|false", false},
    {"voxel_gi_preset", "optimal|custom", false},
    // Help lists only the offered methods and tiers (IsGIMethodOffered, IsGITracingOffered); configs and arguments still
    // accept the others, so a saved fallback configuration loads.
    {"voxel_gi_method", "screen-probes|pixel-gather|per-pixel-diffuse", true},
    {"voxel_gi_tracing", "auto|compute|rt-pipeline", true},
    {"voxel_gi_fallback_ray_provider", "auto|voxel|hardware", true},
    {"voxel_gi_fallback_ray_tracing_pipeline", "true|false", true},
    {"voxel_gi_fallback_rt_shadows", "true|false", true},
    {"voxel_gi_fallback_shadow_reuse", "true|false", true},
    {"voxel_gi_fallback_temporal", "true|false", true},
    {"voxel_gi_fallback_filter", "true|false", true},
    {"voxel_gi_pixel_resolution_divisor", "auto|1|2|4", true},
    ZEN_PIXEL_OPTION("restir_spatial", "true|false"),
    ZEN_PIXEL_OPTION("ray_intensity_scale", "0..65504"),
    ZEN_PIXEL_OPTION("ray_intensity_fallback", "0..65504"),
    ZEN_PIXEL_OPTION("reservoir_weight_limit", "0..65504"),
    ZEN_PIXEL_OPTION("young_receiver_sample_count", "0..32"),
    ZEN_PIXEL_OPTION("young_receiver_age", "0..64"),
    ZEN_PIXEL_OPTION("diffuse_temporal_m", "1..120"),
    ZEN_PIXEL_OPTION("reflection_temporal_m", "1..120"),
    ZEN_PIXEL_OPTION("world_cache_seed_young_frames", "0..32"),
    ZEN_PIXEL_OPTION("history_fix_frames", "1..32"),
    ZEN_PIXEL_OPTION("atrous_passes", "0..3"),
    ZEN_PIXEL_OPTION("atrous_edge_strength", "0.125..8"),
    ZEN_PIXEL_OPTION("history_fixed_firefly", "true|false"),
    ZEN_PIXEL_OPTION("traced_specular_sky", "true|false"),
    ZEN_PIXEL_OPTION("resolution_scaled_history", "true|false"),
    ZEN_PIXEL_OPTION("continuous_reflection_reprojection", "true|false"),
    ZEN_PIXEL_OPTION("history_frames", "1..256"),
    ZEN_PIXEL_OPTION("restir_spatial_visibility", "true|false"),
    {"voxel_gi_restir_spatial_samples", "1..4", true},
    {"voxel_gi_field_resolution", "32|64", true},
    {"voxel_resolution", "64|128|256", true},
    {"voxel_gi_denoiser", "spatiotemporal|temporal|spatial|off|reblur", true},
    {"voxel_gi_diffuse_probe_history", "true|false", true},
    {"voxel_gi_specular_probe_history", "true|false", true},
    {"voxel_gi_rough_reflection_history", "true|false", true},
    {"voxel_gi_rough_reflection_spatial", "true|false", true},
    {"voxel_gi_glossy_reflection_history", "true|false", true},
    {"voxel_gi_sampling_phase", "0..63", true},
    {"voxel_gi_per_pixel_samples", "1..1024", true},
    {"voxel_gi_reblur_history_frames", "1..63", true},
    {"voxel_gi_reblur_stabilization_frames", "0..63", true},
    {"voxel_gi_reblur_blur_radius", "0..128", true},
    {"voxel_gi_reblur_diffuse_prepass_radius", "0..128", true},
    {"voxel_gi_reblur_specular_prepass_radius", "0..128", true},
    {"voxel_gi_reblur_anti_firefly", "true|false", true},
    {"voxel_gi_freeze_diffuse_sampling", "true|false", true},
    {"voxel_gi_higher_bounces", "off|fresh|persistent", true},
    {"voxel_gi_world_cache_reuse", "true|false", true},
    {"voxel_gi_sky_guide_history", "true|false", true},
    {"voxel_gi_restir_history", "true|false", true},
    {"voxel_gi_output_history", "true|false", true},
    ZEN_PIXEL_OPTION("bicubic_history", "true|false"),
    ZEN_PIXEL_OPTION("data_driven_anti_lag", "true|false"),
    ZEN_PIXEL_OPTION("anti_firefly", "true|false"),
    ZEN_PIXEL_OPTION("young_receiver_samples", "true|false"),
    ZEN_PIXEL_OPTION("footprint_receivers", "true|false"),
    {"voxel_gi_anchored_probe_history_frames", "", false},
    {"voxel_gi_fast_probe_gather", "true|false", false},
    {"voxel_gi_sample_local_lights", "true|false", false},
    ZEN_PIXEL_OPTION("world_cache_secondary_specular", "true|false"),
    ZEN_PIXEL_OPTION("world_cache_feedback", "true|false"),
    ZEN_PIXEL_OPTION("restir_specular", "true|false"),
    ZEN_PIXEL_OPTION("world_cache_seed", "true|false"),
    {"voxel_gi_world_cache_tile_size", "6..16", true},
    {"voxel_gi_world_cache_history", "1..128", true},
    {"voxel_gi_world_cache_budget_mib", "MiB (0 = automatic)", false},
    {"voxel_gi_world_cache_unused_frames", "1..4096", true},
    {"voxel_gi_shadows", "maps|ray-traced|ray-traced-reuse", true},
    {"shadow_map_resolution", "128..2048", true},
    {"voxel_gi_indirect_diffuse", "true|false", false},
    {"voxel_gi_indirect_intensity", "0..10", false},
    {"voxel_gi_analytic_lighting", "true|false", false},
    {"voxel_gi_environment_lighting", "true|false", false},
    {"voxel_gi_emissive_lighting", "true|false", false},
    {"voxel_gi_specular_occlusion", "true|false", false},
    {"voxel_gi_reflections", "true|false|auto", false},
    {"voxel_gi_shadow_enabled", "true|false", false},
};

#undef ZEN_PIXEL_OPTION

// Lower-level keys that the table's options set together (the fallback controls are read through them). Present in a
// config, they turn the optimal configuration off like the table's configuration options. UpdateGIConfigText replaces
// them.
const char* const kLowerLevelConfigurationKeys[] = {"voxel_gi_ray_provider",
                                                    "voxel_gi_ray_tracing_pipeline",
                                                    "voxel_gi_restir",
                                                    "voxel_gi_screen_probes",
                                                    "voxel_gi_world_radiance_cache",
                                                    "voxel_gi_temporal",
                                                    "voxel_gi_filter",
                                                    "voxel_gi_rt_shadows",
                                                    "voxel_gi_native_shadow_reuse",
                                                    "voxel_gi_shadow_reuse",
                                                    "voxel_gi_samples"};

bool HasOptionKey(std::span<const GIConfigOption> options, std::string_view key)
{
    bool found = false;
    for (const GIConfigOption& option : options)
    {
        found = found || key == option.key;
    }
    return found;
}

// Read the same enum names used by the renderer and by FormatGIConfig.
template <class Enum>
bool ReadName(const platform::ConfigLoader& config, const char* key, const char* (*getName)(Enum), Enum& value)
{
    bool valid = true;
    if (config.HasKey(key))
    {
        const std::string name = config.GetString(key, "");
        valid                  = false;
        for (uint32_t index = 0; index < static_cast<uint32_t>(Enum::Count); ++index)
        {
            const Enum candidate = static_cast<Enum>(index);
            if (name == getName(candidate))
            {
                value = candidate;
                valid = true;
                break;
            }
        }
    }
    return valid;
}

const char* FormatBool(bool value)
{
    return value ? "true" : "false";
}

constexpr std::string_view kFallbackPrefix = "voxel_gi_fallback_";
std::string                FallbackControlKey(std::string_view key)
{
    return "voxel_gi_" + std::string(key.substr(kFallbackPrefix.size()));
}

std::string GetGIOptionValue(std::string_view key, const VoxelGIRuntimeSettings& settings, bool enabled)
{
    const VoxelGISettings& cone          = settings.cone;
    const char* const      reflections[] = {"auto", "false", "true"};
    std::string            value;
    if (key == "voxel_gi_enabled")
    {
        value = FormatBool(enabled);
    }
    else if (key == "voxel_gi_preset")
    {
        value = IsOptimalVoxelGIConfiguration(settings) ? "optimal" : "custom";
    }
    else if (key.starts_with(kFallbackPrefix))
    {
        VoxelGIRuntimeSettings fallback = settings;
        SetGIMethod(fallback.cone, GIMethod::PixelReSTIRCache);
        value = GetGIOptionValue(FallbackControlKey(key), fallback, enabled);
    }
    else if (key == "voxel_gi_method")
    {
        value = GetGIMethodName(GetGIMethod(cone));
    }
    else if (key == "voxel_gi_tracing")
    {
        value = GetGITracingName(GetGITracing(cone));
    }
    else if (key == "voxel_gi_pixel_resolution_divisor")
    {
        value = cone.pixelResolutionDivisor == 0 ? "auto" : std::to_string(cone.pixelResolutionDivisor);
    }
    else if (key == "voxel_gi_ray_provider")
    {
        value = cone.rayProvider == VoxelGISettings::RayProvider::Hardware ? "hardware"
              : cone.rayProvider == VoxelGISettings::RayProvider::Voxel    ? "voxel"
                                                                           : "auto";
    }
    else if (key == "voxel_gi_ray_tracing_pipeline")
    {
        value = FormatBool(cone.rayTracingPipeline);
    }
    else if (key == "voxel_gi_rt_shadows")
    {
        value = FormatBool(cone.rtShadows);
    }
    else if (key == "voxel_gi_shadow_reuse")
    {
        value = FormatBool(cone.shadowReuse);
    }
    else if (key == "voxel_gi_temporal")
    {
        value = FormatBool(cone.temporal);
    }
    else if (key == "voxel_gi_filter")
    {
        value = FormatBool(cone.filter);
    }
    else if (key == "voxel_gi_diffuse_probe_history")
    {
        value = FormatBool(cone.diffuseProbeHistory);
    }
    else if (key == "voxel_gi_specular_probe_history")
    {
        value = FormatBool(cone.specularProbeHistory);
    }
    else if (key == "voxel_gi_rough_reflection_history")
    {
        value = FormatBool(cone.roughReflectionHistory);
    }
    else if (key == "voxel_gi_rough_reflection_spatial")
    {
        value = FormatBool(cone.roughReflectionSpatial);
    }
    else if (key == "voxel_gi_glossy_reflection_history")
    {
        value = FormatBool(cone.glossyReflectionHistory);
    }
    else if (key == "voxel_gi_sampling_phase")
    {
        value = std::to_string(cone.samplingPhase);
    }
    else if (key == "voxel_gi_per_pixel_samples")
    {
        value = std::to_string(cone.perPixelSamples);
    }
    else if (key == "voxel_gi_reblur_history_frames")
    {
        value = fmt::format("{}", cone.reblurSettings.historyFrames);
    }
    else if (key == "voxel_gi_reblur_stabilization_frames")
    {
        value = fmt::format("{}", cone.reblurSettings.stabilizationFrames);
    }
    else if (key == "voxel_gi_reblur_blur_radius")
    {
        value = fmt::format("{}", cone.reblurSettings.blurRadius);
    }
    else if (key == "voxel_gi_reblur_diffuse_prepass_radius")
    {
        value = fmt::format("{}", cone.reblurSettings.diffusePrepassRadius);
    }
    else if (key == "voxel_gi_reblur_specular_prepass_radius")
    {
        value = fmt::format("{}", cone.reblurSettings.specularPrepassRadius);
    }
    else if (key == "voxel_gi_reblur_anti_firefly")
    {
        value = FormatBool(cone.reblurSettings.antiFirefly);
    }
    else if (key == "voxel_gi_freeze_diffuse_sampling")
    {
        value = FormatBool(cone.freezeDiffuseSampling);
    }
    else if (key == "voxel_gi_higher_bounces")
    {
        value = GetGIHigherBouncesName(cone.higherBounces);
    }
    else if (key == "voxel_gi_world_cache_reuse")
    {
        value = FormatBool(cone.worldCacheReuse);
    }
    else if (key == "voxel_gi_sky_guide_history")
    {
        value = FormatBool(cone.skyGuideHistory);
    }
    else if (key == "voxel_gi_restir_history")
    {
        value = FormatBool(cone.restirHistory);
    }
    else if (key == "voxel_gi_output_history")
    {
        value = FormatBool(cone.outputHistory);
    }
    else if (key == "voxel_gi_restir_specular")
    {
        value = FormatBool(cone.restirSpecular);
    }
    else if (key == "voxel_gi_world_cache_feedback")
    {
        value = FormatBool(cone.worldCacheFeedback);
    }
    else if (key == "voxel_gi_restir_spatial")
    {
        value = FormatBool(cone.restirSpatial);
    }
    else if (key == "voxel_gi_ray_intensity_scale")
    {
        value = fmt::format("{}", cone.rayIntensityScale);
    }
    else if (key == "voxel_gi_ray_intensity_fallback")
    {
        value = fmt::format("{}", cone.rayIntensityFallback);
    }
    else if (key == "voxel_gi_reservoir_weight_limit")
    {
        value = fmt::format("{}", cone.reservoirWeightLimit);
    }
    else if (key == "voxel_gi_young_receiver_sample_count")
    {
        value = fmt::format("{}", cone.youngReceiverSampleCount);
    }
    else if (key == "voxel_gi_young_receiver_age")
    {
        value = fmt::format("{}", cone.youngReceiverAge);
    }
    else if (key == "voxel_gi_diffuse_temporal_m")
    {
        value = fmt::format("{}", cone.diffuseTemporalM);
    }
    else if (key == "voxel_gi_reflection_temporal_m")
    {
        value = fmt::format("{}", cone.reflectionTemporalM);
    }
    else if (key == "voxel_gi_world_cache_seed_young_frames")
    {
        value = fmt::format("{}", cone.worldCacheSeedYoungFrames);
    }
    else if (key == "voxel_gi_history_fix_frames")
    {
        value = fmt::format("{}", cone.historyFixFrames);
    }
    else if (key == "voxel_gi_atrous_passes")
    {
        value = fmt::format("{}", cone.atrousPasses);
    }
    else if (key == "voxel_gi_atrous_edge_strength")
    {
        value = fmt::format("{}", cone.atrousEdgeStrength);
    }
    else if (key == "voxel_gi_history_fixed_firefly")
    {
        value = FormatBool(cone.historyFixedFirefly);
    }
    else if (key == "voxel_gi_traced_specular_sky")
    {
        value = FormatBool(cone.tracedSpecularSky);
    }
    else if (key == "voxel_gi_continuous_reflection_reprojection")
    {
        value = FormatBool(cone.continuousReflectionReprojection);
    }
    else if (key == "voxel_gi_resolution_scaled_history")
    {
        value = FormatBool(cone.resolutionScaledHistory);
    }
    else if (key == "voxel_gi_history_frames")
    {
        value = fmt::format("{}", cone.historyFrames);
    }
    else if (key == "voxel_gi_restir_spatial_visibility")
    {
        value = FormatBool(cone.restirSpatialVisibility);
    }
    else if (key == "voxel_gi_restir_spatial_samples")
    {
        value = std::to_string(cone.restirSpatialSamples);
    }
    else if (key == "voxel_gi_field_resolution")
    {
        value = std::to_string(cone.fieldResolution);
    }
    else if (key == "voxel_resolution")
    {
        value = std::to_string(settings.resolution);
    }
    else if (key == "voxel_gi_denoiser")
    {
        value = GetGIDenoiserName(GetGIDenoiser(cone));
    }
    else if (key == "voxel_gi_bicubic_history")
    {
        value = FormatBool(cone.bicubicHistory);
    }
    else if (key == "voxel_gi_data_driven_anti_lag")
    {
        value = FormatBool(cone.dataDrivenAntiLag);
    }
    else if (key == "voxel_gi_anti_firefly")
    {
        value = FormatBool(cone.antiFirefly);
    }
    else if (key == "voxel_gi_young_receiver_samples")
    {
        value = FormatBool(cone.youngReceiverSamples);
    }
    else if (key == "voxel_gi_footprint_receivers")
    {
        value = FormatBool(cone.footprintReceivers);
    }
    else if (key == "voxel_gi_world_cache_tile_size")
    {
        value = std::to_string(cone.worldCacheTileSize);
    }
    else if (key == "voxel_gi_world_cache_history")
    {
        value = std::to_string(cone.worldCacheHistory);
    }
    else if (key == "voxel_gi_world_cache_budget_mib")
    {
        value = std::to_string(cone.worldCacheBudgetMiB);
    }
    else if (key == "voxel_gi_world_cache_unused_frames")
    {
        value = std::to_string(cone.worldCacheUnusedFrames);
    }
    else if (key == "voxel_gi_fast_probe_gather")
    {
        value = FormatBool(cone.fastProbeGather);
    }
    else if (key == "voxel_gi_sample_local_lights")
    {
        value = FormatBool(cone.sampleLocalLights);
    }
    else if (key == "voxel_gi_anchored_probe_history_frames")
    {
        value = std::to_string(cone.anchoredProbeHistoryFrames);
    }
    else if (key == "voxel_gi_world_cache_secondary_specular")
    {
        value = FormatBool(cone.worldCacheSecondarySpecular);
    }
    else if (key == "voxel_gi_world_cache_seed")
    {
        value = FormatBool(cone.worldCacheSeed);
    }
    else if (key == "voxel_gi_shadows")
    {
        value = GetGIShadowsName(GetGIShadows(cone));
    }
    else if (key == "shadow_map_resolution")
    {
        value = std::to_string(settings.shadowMapResolution);
    }
    else if (key == "voxel_gi_indirect_diffuse")
    {
        value = FormatBool(cone.indirectDiffuse);
    }
    else if (key == "voxel_gi_indirect_intensity")
    {
        value = fmt::format("{}", cone.indirectIntensity);
    }
    else if (key == "voxel_gi_analytic_lighting")
    {
        value = FormatBool(cone.analyticLighting);
    }
    else if (key == "voxel_gi_environment_lighting")
    {
        value = FormatBool(cone.environmentLighting);
    }
    else if (key == "voxel_gi_emissive_lighting")
    {
        value = FormatBool(cone.emissiveLighting);
    }
    else if (key == "voxel_gi_specular_occlusion")
    {
        value = FormatBool(cone.specularOcclusion);
    }
    else if (key == "voxel_gi_reflections")
    {
        value = reflections[static_cast<uint32_t>(cone.reflections)];
    }
    else if (key == "voxel_gi_shadow_enabled")
    {
        value = FormatBool(cone.shadows);
    }
    return value;
}

// Options written for these settings: the optimal configuration omits what it chooses itself.
bool WritesGIOption(const GIConfigOption& option, const VoxelGIRuntimeSettings& settings)
{
    const std::string_view key   = option.key;
    bool                   write = !IsOptimalVoxelGIConfiguration(settings) || !option.configuration;
    if (key.starts_with("voxel_gi_reblur_"))
    {
        write = write && (settings.cone.reblur || settings.cone.reblurSettings != ReblurSettings{});
    }
    else if (key == "voxel_gi_anchored_probe_history_frames")
    {
        // Preserve explicitly stored legacy values without emitting the retired control for new scenes.
        write = settings.cone.anchoredProbeHistoryFrames != VoxelGISettings::kMinAnchoredProbeHistoryFrames;
    }
    else if (key.starts_with(kFallbackPrefix))
    {
        write = false;
        if (settings.cone.pixelGather)
        {
            const std::string control = FallbackControlKey(key);
            // Tracing and Shadows export one combined value. Recover the raw fields that reading
            // those combined names would set, including Auto's RT pipeline and Maps' reuse flag.
            const std::string active =
                control == "voxel_gi_ray_tracing_pipeline" ? FormatBool(GetGITracing(settings.cone) != GITracing::RayQueries)
                : control == "voxel_gi_shadow_reuse" ? FormatBool(GetGIShadows(settings.cone) == GIShadows::RayTracedReuse)
                                                     : GetGIOptionValue(control, settings, true);
            write = GetGIOptionValue(key, settings, true) != active;
        }
    }
    return write;
}

bool IsGIConfigKey(std::string_view key)
{
    const bool found = std::find(std::begin(kLowerLevelConfigurationKeys), std::end(kLowerLevelConfigurationKeys), key)
                        != std::end(kLowerLevelConfigurationKeys)
                    || HasOptionKey(kOptions, key);
    return found;
}

bool HasConfigurationKey(const platform::ConfigLoader& config)
{
    bool found = false;
    for (const char* key : kLowerLevelConfigurationKeys)
    {
        found = found || config.HasKey(key);
    }
    for (const GIConfigOption& option : kOptions)
    {
        found = found || (option.configuration && config.HasKey(option.key));
    }
    return found;
}

// The key of a "key=value" line, or empty for comments and other lines.
std::string_view GetLineKey(std::string_view line)
{
    const size_t     first = line.find_first_not_of(" \t");
    const size_t     equal = line.find('=');
    std::string_view key;
    if (first != std::string_view::npos && line[first] != '#' && equal != std::string_view::npos && equal > first)
    {
        key = line.substr(first, equal - first);
        key = key.substr(0, key.find_last_not_of(" \t") + 1);
    }
    return key;
}
} // namespace

namespace
{
// Combined choices take precedence over their raw controls.
bool ReadCombinedControls(const platform::ConfigLoader& config, VoxelGISettings& settings)
{
    GITracing  tracing  = GetGITracing(settings);
    GIDenoiser denoiser = GetGIDenoiser(settings);
    GIShadows  shadows  = GetGIShadows(settings);
    bool       valid    = ReadName(config, "voxel_gi_tracing", GetGITracingName, tracing)
                       && ReadName(config, "voxel_gi_denoiser", GetGIDenoiserName, denoiser)
                       && ReadName(config, "voxel_gi_higher_bounces", GetGIHigherBouncesName, settings.higherBounces)
                       && ReadName(config, "voxel_gi_shadows", GetGIShadowsName, shadows);
    if (valid)
    {
        if (config.HasKey("voxel_gi_tracing"))
        {
            SetGITracing(settings, tracing);
        }
        if (config.HasKey("voxel_gi_denoiser"))
        {
            SetGIDenoiser(settings, denoiser);
            // Individual switches take precedence over the legacy bundle.
            valid = ReadHistorySwitches(config, settings);
        }
        if (config.HasKey("voxel_gi_shadows"))
        {
            SetGIShadows(settings, shadows);
        }
    }
    return valid;
}

bool ReadFallbackControls(const platform::ConfigLoader& config, VoxelGISettings& settings)
{
    VoxelGISettings fallback = settings;
    SetGIMethod(fallback, GIMethod::PixelReSTIRCache);
    // Explicit user controls apply on either tier. A saved configuration only needs fallback
    // keys for values that differ, for example an authored 23-frame window under a 60-frame gather.
    bool        valid = LoadVoxelGISettings(config, fallback, fallback) && ReadCombinedControls(config, fallback);
    std::string overrides;
    for (const GIConfigOption& option : kOptions)
    {
        const std::string_view key = option.key;
        if (key.starts_with(kFallbackPrefix) && config.HasKey(option.key))
        {
            overrides += FallbackControlKey(key) + "=" + config.GetString(option.key, "") + "\n";
        }
    }
    if (valid && !overrides.empty())
    {
        std::istringstream     stream(overrides);
        platform::ConfigLoader fallbackConfig(stream);
        valid = LoadVoxelGISettings(fallbackConfig, fallback, fallback);
    }
    if (valid)
    {
        settings.pixelGatherFallback = fallback;
    }
    return valid;
}
} // namespace

bool LoadVoxelGIRuntimeSettings(const platform::ConfigLoader& config,
                                VoxelGIRuntimeSettings&       output,
                                const VoxelGIRuntimeSettings* inherited)
{
    VoxelGIRuntimeSettings settings = inherited != nullptr ? *inherited : VoxelGIRuntimeSettings{};

    // "custom" applies no preset: keys absent from the configuration keep the built-in or inherited values. A removed
    // preset's name loads as custom. Any other name must be "optimal", so a typo is rejected rather than read as custom.
    const std::string presetName = config.GetString("voxel_gi_preset", inherited != nullptr ? "custom" : "optimal");
    const bool        removedPreset =
        std::find(std::begin(kRemovedPresetNames), std::end(kRemovedPresetNames), presetName) != std::end(kRemovedPresetNames);
    bool presetValid = presetName == GetVoxelGIPresetName(VoxelGIPreset::Custom) || removedPreset;
    if (removedPreset)
    {
        LOGW("voxel_gi_preset={} was removed; the configuration loads as custom", presetName);
    }
    if (presetValid && config.HasKey("voxel_gi_preset"))
    {
        settings.optimal = false;
    }
    if (presetName == GetVoxelGIPresetName(VoxelGIPreset::Optimal))
    {
        presetValid = ApplyVoxelGIPreset(VoxelGIPreset::Optimal, settings);
    }

    GIMethod method = GetGIMethod(settings.cone);
    presetValid     = presetValid && ReadName(config, "voxel_gi_method", GetGIMethodName, method);
    if (presetValid && config.HasKey("voxel_gi_method"))
    {
        SetGIMethod(settings.cone, method);
    }
    const std::string async =
        config.GetString("async_compute", settings.asyncCompute == platform::AsyncComputeMode::eAuto ? "auto" : "off");

    const std::string reflectance =
        config.GetString("voxel_reflectance_policy", settings.averagedReflectance ? "averaged" : "owner");

    uint64_t budgetMiB = 0;

    bool valid         = presetValid && config.ReadNumber("voxel_resolution", settings.resolution)
                      && LoadVoxelGISettings(config, settings.cone, settings.cone) && (async == "off" || async == "auto")
                      && (reflectance == "owner" || reflectance == "averaged")
                      && config.ReadNumber("voxel_reflectance_budget_mb", budgetMiB)
                      && budgetMiB <= std::numeric_limits<uint64_t>::max() / (1024 * 1024)
                      && config.ReadNumber("shadow_map_resolution", settings.shadowMapResolution);

    if (valid && config.HasKey("voxel_gi_method"))
    {
        SetGIMethod(settings.cone, method);
    }
    valid = valid && ReadCombinedControls(config, settings.cone);
    if (valid && settings.cone.pixelGather)
    {
        valid = ReadFallbackControls(config, settings.cone);
    }

    if (valid)
    {
        settings.optimal      = settings.optimal && !HasConfigurationKey(config);

        settings.asyncCompute = async == "auto" ? platform::AsyncComputeMode::eAuto : platform::AsyncComputeMode::eDisabled;

        settings.averagedReflectance = reflectance == "averaged";

        if (config.HasKey("voxel_reflectance_budget_mb"))
        {
            settings.reflectanceBudgetBytes = budgetMiB * 1024 * 1024;
        }

        valid = ValidateVoxelGIRuntimeSettings(settings);
    }

    if (valid)
    {
        output = settings;
    }

    return valid;
}

std::span<const GIConfigOption> GetGIConfigOptions()
{
    return kOptions;
}

std::string GetGIConfigArgumentName(const GIConfigOption& option)
{
    std::string_view key = option.key;
    if (key.starts_with("voxel_gi_"))
    {
        key.remove_prefix(9);
    }
    std::string name(key);
    std::replace(name.begin(), name.end(), '_', '-');
    return name;
}

namespace
{
const GIConfigOption* FindOptionArgument(std::span<const GIConfigOption> options, std::string_view name)
{
    const GIConfigOption* found = nullptr;
    for (const GIConfigOption& option : options)
    {
        if (found == nullptr && GetGIConfigArgumentName(option) == name)
        {
            found = &option;
        }
    }
    return found;
}
} // namespace

const GIConfigOption* FindGIConfigArgument(std::string_view name)
{
    return FindOptionArgument(kOptions, name);
}

std::string FormatGIConfig(const VoxelGIRuntimeSettings& settings, bool enabled)
{
    std::string text;
    for (const GIConfigOption& option : kOptions)
    {
        if (WritesGIOption(option, settings))
        {
            text += fmt::format("{}={}\n", option.key, GetGIOptionValue(option.key, settings, enabled));
        }
    }
    return text;
}

std::string FormatGIArguments(const VoxelGIRuntimeSettings& settings, bool enabled)
{
    std::string text;
    for (const GIConfigOption& option : kOptions)
    {
        if (WritesGIOption(option, settings))
        {
            text += fmt::format("{}--gi-{}={}", text.empty() ? "" : " ", GetGIConfigArgumentName(option),
                                GetGIOptionValue(option.key, settings, enabled));
        }
    }
    return text;
}

std::string UpdateGIConfigText(std::string_view text, const VoxelGIRuntimeSettings& settings, bool enabled)
{
    std::string        output;
    bool               inserted = false;
    std::istringstream lines{std::string(text)};
    std::string        line;
    while (std::getline(lines, line))
    {
        if (!IsGIConfigKey(GetLineKey(line)))
        {
            output += line + "\n";
        }
        else if (!inserted)
        {
            output   += FormatGIConfig(settings, enabled);
            inserted  = true;
        }
    }
    if (!inserted)
    {
        output += (output.empty() || output.ends_with("\n\n") ? "" : "\n") + FormatGIConfig(settings, enabled);
    }
    return output;
}

} // namespace zen::rc
