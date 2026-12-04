#include "Utils/Errors.h"
#include "Graphics/RenderCore/V2/VoxelGISettings.h"
#include "Graphics/RenderCore/V2/RenderConfig.h"
#include <spdlog/fmt/fmt.h>
#include <algorithm>
#include <limits>
#include <sstream>

namespace zen::rc
{
namespace
{
constexpr GIMethod   kOptimalMethod   = GIMethod::ScreenProbes;
constexpr GIDenoiser kOptimalDenoiser = GIDenoiser::Spatiotemporal;
constexpr GIShadows  kOptimalShadows  = GIShadows::RayTracedReuse;

const char* const kMethodNames[]      = {"per-pixel",     "per-pixel-restir", "per-pixel-cache", "per-pixel-restir-cache",
                                         "screen-probes", "pixel-gather"};
const char* const kTracingNames[]     = {"auto", "compute", "ray-queries", "rt-pipeline"};
const char* const kDenoiserNames[]    = {"spatiotemporal", "temporal", "spatial", "off"};
const char* const kShadowNames[]      = {"maps", "ray-traced", "ray-traced-reuse"};
const char* const kProbeCacheNames[]  = {"off", "guide", "farField"};
const char* const kProbeModeNames[]   = {"anchored", "lumen"};
const char* const kPresetNames[]      = {"custom", "optimal"};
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
    {"voxel_gi_method", "screen-probes|pixel-gather", true},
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
    {"voxel_gi_denoiser", "spatiotemporal|temporal|spatial|off", true},
    ZEN_PIXEL_OPTION("bicubic_history", "true|false"),
    ZEN_PIXEL_OPTION("data_driven_anti_lag", "true|false"),
    ZEN_PIXEL_OPTION("anti_firefly", "true|false"),
    ZEN_PIXEL_OPTION("young_receiver_samples", "true|false"),
    ZEN_PIXEL_OPTION("footprint_receivers", "true|false"),
    {"voxel_gi_probe_radiance_cache", "off|guide|farField", false},
    {"voxel_gi_probe_mode", "anchored|lumen", false},
    {"voxel_gi_anchored_probe_history_frames", "1..128", false},
    {"voxel_gi_lumen_max_ray_intensity", "0..65504", false},
    ZEN_PIXEL_OPTION("world_cache_secondary_specular", "true|false"),
    ZEN_PIXEL_OPTION("world_cache_feedback", "true|false"),
    ZEN_PIXEL_OPTION("restir_specular", "true|false"),
    ZEN_PIXEL_OPTION("world_cache_seed", "true|false"),
    {"voxel_gi_world_cache_tile_size", "6..16", true},
    {"voxel_gi_world_cache_history", "1..128", true},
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

template <size_t Count> int32_t FindName(const char* const (&names)[Count], const std::string& name)
{
    int32_t index = -1;
    for (size_t candidate = 0; candidate < Count && index < 0; ++candidate)
    {
        if (name == names[candidate])
        {
            index = static_cast<int32_t>(candidate);
        }
    }
    return index;
}

// Reads an enumerated key. Missing keys leave value unchanged; unknown names are invalid.
template <class Enum, size_t Count>
bool ReadName(const platform::ConfigLoader& config, const char* key, const char* const (&names)[Count], Enum& value)
{
    bool valid = true;
    if (config.HasKey(key))
    {
        const int32_t index = FindName(names, config.GetString(key, ""));
        valid               = index >= 0;
        if (valid)
        {
            value = static_cast<Enum>(index);
        }
    }
    return valid;
}


// The optimal configuration for hardware RT with an automatic provider; content is kept.
void ApplyOptimalDefaults(VoxelGIRuntimeSettings& settings)
{
    VoxelGIRuntimeSettings optimal;
    CopyVoxelGIContent(settings, optimal);
    optimal.cone.samplingPhase = settings.cone.samplingPhase;
    // Setup-only probe experiments survive the optimal configuration. The world-cache seed is a configuration key:
    // enabling it makes the settings custom, so a saved engine.cfg keeps it.
    optimal.cone.probeCacheRefine     = settings.cone.probeCacheRefine;
    optimal.cone.probeCachePrefetch   = settings.cone.probeCachePrefetch;
    optimal.cone.probeCacheMatureMix  = settings.cone.probeCacheMatureMix;
    optimal.cone.probeRadianceCache   = settings.cone.probeRadianceCache;
    optimal.cone.probeMode            = settings.cone.probeMode;
    optimal.cone.anchoredProbeHistoryFrames = settings.cone.anchoredProbeHistoryFrames;
    optimal.cone.lumenMaxRayIntensity = settings.cone.lumenMaxRayIntensity;
    optimal.optimal                   = true;
    optimal.resolution                = 128;
    SetGITracing(optimal.cone, GITracing::Automatic);
    SetGIMethod(optimal.cone, kOptimalMethod);
    optimal.cone.pixelResolutionDivisor = 1;
    SetGIDenoiser(optimal.cone, kOptimalDenoiser);
    SetGIShadows(optimal.cone, kOptimalShadows);
    settings = optimal;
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
    else if (key == "voxel_gi_world_cache_unused_frames")
    {
        value = std::to_string(cone.worldCacheUnusedFrames);
    }
    else if (key == "voxel_gi_probe_radiance_cache")
    {
        value = kProbeCacheNames[static_cast<uint32_t>(cone.probeRadianceCache)];
    }
    else if (key == "voxel_gi_probe_mode")
    {
        value = kProbeModeNames[static_cast<uint32_t>(cone.probeMode)];
    }
    else if (key == "voxel_gi_anchored_probe_history_frames")
    {
        value = std::to_string(cone.anchoredProbeHistoryFrames);
    }
    else if (key == "voxel_gi_lumen_max_ray_intensity")
    {
        value = fmt::format("{}", cone.lumenMaxRayIntensity);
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
    if (key.starts_with(kFallbackPrefix))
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

void CopyVoxelGIContent(const VoxelGIRuntimeSettings& source, VoxelGIRuntimeSettings& target)
{
    target.cone.indirectDiffuse     = source.cone.indirectDiffuse;
    target.cone.indirectIntensity   = source.cone.indirectIntensity;
    target.cone.analyticLighting    = source.cone.analyticLighting;
    target.cone.environmentLighting = source.cone.environmentLighting;
    target.cone.emissiveLighting    = source.cone.emissiveLighting;
    target.cone.specularOcclusion   = source.cone.specularOcclusion;
    target.cone.reflections         = source.cone.reflections;
    target.cone.shadows             = source.cone.shadows;
    target.asyncCompute             = source.asyncCompute;
    target.averagedReflectance      = source.averagedReflectance;
    target.reflectanceBudgetBytes   = source.reflectanceBudgetBytes;
}

GIMethod GetGIMethod(const VoxelGISettings& settings)
{
    GIMethod method = settings.restirGI ? GIMethod::PixelReSTIR : GIMethod::Pixel;
    if (settings.pixelGather)
    {
        method = GIMethod::PixelGather;
    }
    else if (settings.screenProbeGI)
    {
        method = GIMethod::ScreenProbes;
    }
    else if (settings.worldRadianceCache)
    {
        method = settings.restirGI ? GIMethod::PixelReSTIRCache : GIMethod::PixelCache;
    }
    return method;
}

void SetGIMethod(VoxelGISettings& settings, GIMethod method)
{
    const bool gather = method == GIMethod::PixelGather;
    if (gather != settings.pixelGather)
    {
        PixelGatherControls& controls = settings;
        if (gather)
        {
            settings.pixelGatherFallback              = controls;
            controls                                  = {};
            settings.rayTracingPipeline               = true;
            settings.shadowReuse                      = true;
            settings.historyFrames                    = 60;
            settings.dataDrivenAntiLag                = false;
            settings.worldCacheSeed                   = true;
            settings.worldCacheSecondarySpecular      = true;
            settings.rayIntensityScale                = 8.0f;
            settings.rayIntensityFallback             = 32.0f;
            settings.reservoirWeightLimit             = 16.0f;
            settings.youngReceiverSampleCount         = 12;
            settings.reflectionTemporalM              = 8;
            settings.worldCacheSeedYoungFrames        = 4;
            settings.historyFixFrames                 = 4;
            settings.atrousPasses                     = 2;
            settings.atrousEdgeStrength               = 2.0f;
            settings.historyFixedFirefly              = true;
            settings.tracedSpecularSky                = true;
            settings.resolutionScaledHistory          = false;
            settings.continuousReflectionReprojection = true;
        }
        else
        {
            controls                     = settings.pixelGatherFallback;
            settings.pixelGatherFallback = {};
        }
    }
    settings.pixelGather   = gather;
    settings.screenProbeGI = method == GIMethod::ScreenProbes;
    settings.restirGI      = gather || method == GIMethod::PixelReSTIR || method == GIMethod::PixelReSTIRCache;
    settings.worldRadianceCache =
        settings.screenProbeGI || gather || method == GIMethod::PixelCache || method == GIMethod::PixelReSTIRCache;
}

bool IsGIMethodOffered(GIMethod method)
{
    return method == GIMethod::ScreenProbes || method == GIMethod::PixelGather;
}

const char* GetGIMethodName(GIMethod method)
{
    return kMethodNames[std::min(static_cast<uint32_t>(method), static_cast<uint32_t>(GIMethod::Count) - 1)];
}

GITracing GetGITracing(const VoxelGISettings& settings)
{
    GITracing tracing = GITracing::Automatic;
    if (settings.rayProvider == VoxelGISettings::RayProvider::Voxel)
    {
        tracing = GITracing::Compute;
    }
    else if (settings.rayProvider == VoxelGISettings::RayProvider::Hardware)
    {
        tracing = settings.rayTracingPipeline ? GITracing::RayTracingPipeline : GITracing::RayQueries;
    }
    return tracing;
}

void SetGITracing(VoxelGISettings& settings, GITracing tracing)
{
    using Provider              = VoxelGISettings::RayProvider;
    settings.rayProvider        = tracing == GITracing::Automatic ? Provider::Auto
                                : tracing == GITracing::Compute   ? Provider::Voxel
                                                                  : Provider::Hardware;
    settings.rayTracingPipeline = tracing != GITracing::RayQueries;
    if (settings.pixelGather)
    {
        // A tracing override explicitly supplied after selecting the method also governs fallback.
        settings.pixelGatherFallback.rayProvider        = settings.rayProvider;
        settings.pixelGatherFallback.rayTracingPipeline = settings.rayTracingPipeline;
    }
}

bool IsGITracingOffered(GITracing tracing)
{
    return tracing != GITracing::RayQueries && tracing < GITracing::Count;
}

const char* GetGITracingName(GITracing tracing)
{
    return kTracingNames[std::min(static_cast<uint32_t>(tracing), static_cast<uint32_t>(GITracing::Count) - 1)];
}

GIDenoiser GetGIDenoiser(const VoxelGISettings& settings)
{
    return settings.temporal ? (settings.filter ? GIDenoiser::Spatiotemporal : GIDenoiser::Temporal)
                             : (settings.filter ? GIDenoiser::Spatial : GIDenoiser::Off);
}

void SetGIDenoiser(VoxelGISettings& settings, GIDenoiser denoiser)
{
    settings.temporal = denoiser == GIDenoiser::Spatiotemporal || denoiser == GIDenoiser::Temporal;
    settings.filter   = denoiser == GIDenoiser::Spatiotemporal || denoiser == GIDenoiser::Spatial;
}

const char* GetGIDenoiserName(GIDenoiser denoiser)
{
    return kDenoiserNames[std::min(static_cast<uint32_t>(denoiser), static_cast<uint32_t>(GIDenoiser::Count) - 1)];
}

GIShadows GetGIShadows(const VoxelGISettings& settings)
{
    return !settings.rtShadows        ? GIShadows::ShadowMaps
         : settings.UsesShadowReuse() ? GIShadows::RayTracedReuse
                                      : GIShadows::RayTraced;
}

void SetGIShadows(VoxelGISettings& settings, GIShadows shadows)
{
    settings.rtShadows         = shadows != GIShadows::ShadowMaps;
    settings.nativeShadowReuse = shadows == GIShadows::RayTracedReuse;
    settings.shadowReuse       = settings.nativeShadowReuse;
}

const char* GetGIShadowsName(GIShadows shadows)
{
    return kShadowNames[std::min(static_cast<uint32_t>(shadows), static_cast<uint32_t>(GIShadows::Count) - 1)];
}

const char* GetGIMethodUnavailableReason(GIMethod method, GITracing tracing)
{
    const bool restir =
        method == GIMethod::PixelReSTIR || method == GIMethod::PixelReSTIRCache || method == GIMethod::PixelGather;
    const bool  cache  = method == GIMethod::PixelCache || method == GIMethod::PixelReSTIRCache
                      || method == GIMethod::ScreenProbes || method == GIMethod::PixelGather;
    const char* reason = nullptr;
    if (restir && tracing == GITracing::Compute)
    {
        reason = "ReSTIR reuse needs hardware RT";
    }
    else if (cache && tracing == GITracing::RayQueries)
    {
        reason = "The world cache needs the RT pipeline or Compute";
    }
    return reason;
}

const char* GetGITracingUnavailableReason(GITracing tracing, const RHIGPUInfo& gpu)
{
    const char* reason = nullptr;
    if (tracing == GITracing::RayQueries || tracing == GITracing::RayTracingPipeline)
    {
        VoxelGISettings settings;
        SetGITracing(settings, tracing);
        reason = GetHardwareTierUnavailableReason(settings, gpu);
    }
    return reason;
}

void ApplyOptimalVoxelGIConfiguration(VoxelGIRuntimeSettings& settings, const RHIGPUInfo& gpu)
{
    // An explicitly forced provider (ZenApp --backend) stays; the rest follows its tier.
    const VoxelGISettings::RayProvider provider = settings.cone.rayProvider;
    ApplyOptimalDefaults(settings);
    settings.cone.rayProvider = provider;
    // Automatic falls back to field tracing for the same gather. A hardware-only request
    // on a query-only device uses the per-pixel method supported by that tier.
    if (provider == VoxelGISettings::RayProvider::Hardware && gpu.rayQuery.IsUsable()
        && GetGITracingUnavailableReason(GITracing::RayTracingPipeline, gpu) != nullptr)
    {
        SetGITracing(settings.cone, GITracing::RayQueries);
        SetGIMethod(settings.cone, GetOptimalGIMethod(GITracing::RayQueries));
        settings.cone.pixelResolutionDivisor = 0;
    }
}

bool IsOptimalVoxelGIConfiguration(const VoxelGIRuntimeSettings& settings)
{
    VoxelGIRuntimeSettings optimal = settings;
    ApplyOptimalDefaults(optimal);
    optimal.cone.rayProvider = settings.cone.rayProvider;
    return settings.optimal && optimal == settings;
}

GITracing GetOptimalGITracing(bool rayQueries, bool rayTracingPipeline)
{
    return rayQueries && rayTracingPipeline ? GITracing::RayTracingPipeline : GITracing::Compute;
}

GIMethod GetOptimalGIMethod(GITracing tracing)
{
    return tracing == GITracing::RayQueries ? GIMethod::PixelReSTIR : kOptimalMethod;
}

const char* GetVoxelGIPresetName(VoxelGIPreset preset)
{
    return kPresetNames[preset <= VoxelGIPreset::Optimal ? static_cast<uint32_t>(preset) : 0];
}

bool ApplyVoxelGIPreset(VoxelGIPreset preset, VoxelGIRuntimeSettings& settings)
{
    const bool valid = preset == VoxelGIPreset::Optimal;
    if (valid)
    {
        ApplyOptimalDefaults(settings);
    }
    return valid;
}

VoxelGIPreset GetVoxelGIPreset(const VoxelGIRuntimeSettings& settings)
{
    return IsOptimalVoxelGIConfiguration(settings) ? VoxelGIPreset::Optimal : VoxelGIPreset::Custom;
}

const char* ResolveVoxelGIAutomaticProvider(VoxelGIRuntimeSettings& settings, const RHIGPUInfo& gpu)
{
    const char* reason = "explicit_provider";
    if (IsOptimalVoxelGIConfiguration(settings))
    {
        ApplyOptimalVoxelGIConfiguration(settings, gpu);
    }
    else
    {
        // An edited configuration field wins over the optimal choice.
        settings.optimal = false;
    }
    if (settings.cone.pixelGather
        && (GetGITracingUnavailableReason(GITracing::RayTracingPipeline, gpu) != nullptr
            || settings.cone.rayProvider == VoxelGISettings::RayProvider::Voxel || !settings.cone.rayTracingPipeline))
    {
        const VoxelGISettings::RayProvider provider = settings.cone.rayProvider;
        SetGIMethod(settings.cone, GIMethod::PixelReSTIRCache);
        // A backend override can be applied directly by a launch after the method was selected.
        if (provider != VoxelGISettings::RayProvider::Auto)
        {
            settings.cone.rayProvider = provider;
        }
    }
    if (settings.cone.rayProvider == VoxelGISettings::RayProvider::Auto)
    {
        // Capability decides, never device or driver identity. Usable ray queries imply the
        // acceleration-structure, device-address and build features the hardware tier needs; the
        // RT-pipeline tier also needs its pipelines. A scene that cannot build its structures
        // moves the automatic tier to Compute at runtime (VoxelGIRenderer::SetAutomaticTier).
        const char* unavailable = GetHardwareTierUnavailableReason(settings.cone, gpu);
        settings.cone.rayProvider =
            unavailable == nullptr ? VoxelGISettings::RayProvider::Hardware : VoxelGISettings::RayProvider::Voxel;
        reason = unavailable == nullptr ? "ray_query_available" : unavailable;
    }
    return reason;
}

bool ValidateVoxelGIRuntimeSettings(const VoxelGIRuntimeSettings& settings)
{
    const bool async = settings.asyncCompute == platform::AsyncComputeMode::eDisabled
                    || settings.asyncCompute == platform::AsyncComputeMode::eAuto;

    return (settings.resolution == 64 || settings.resolution == 128 || settings.resolution == 256)
        && ValidateVoxelGISettings(settings.cone)
        && (!settings.cone.pixelGather
            || (settings.cone.restirGI && settings.cone.worldRadianceCache && !settings.cone.screenProbeGI))
        && async && (!settings.averagedReflectance || settings.reflectanceBudgetBytes != 0)
        && settings.shadowMapResolution >= 128 && settings.shadowMapResolution <= 2048;
}

namespace
{
// Combined choices take precedence over their raw controls.
bool ReadCombinedControls(const platform::ConfigLoader& config, VoxelGISettings& settings)
{
    GITracing  tracing  = GetGITracing(settings);
    GIDenoiser denoiser = GetGIDenoiser(settings);
    GIShadows  shadows  = GetGIShadows(settings);
    const bool valid    = ReadName(config, "voxel_gi_tracing", kTracingNames, tracing)
                       && ReadName(config, "voxel_gi_denoiser", kDenoiserNames, denoiser)
                       && ReadName(config, "voxel_gi_shadows", kShadowNames, shadows);
    if (valid)
    {
        if (config.HasKey("voxel_gi_tracing"))
        {
            SetGITracing(settings, tracing);
        }
        if (config.HasKey("voxel_gi_denoiser"))
        {
            SetGIDenoiser(settings, denoiser);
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
    presetValid     = presetValid && ReadName(config, "voxel_gi_method", kMethodNames, method);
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
    valid = valid && ReadName(config, "voxel_gi_probe_radiance_cache", kProbeCacheNames, settings.cone.probeRadianceCache)
         && ReadName(config, "voxel_gi_probe_mode", kProbeModeNames, settings.cone.probeMode)
         && ReadCombinedControls(config, settings.cone);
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

bool RequiresVoxelGIRebuild(const VoxelGIRuntimeSettings& previous, const VoxelGIRuntimeSettings& next)
{
    return previous.averagedReflectance != next.averagedReflectance
        || ((previous.averagedReflectance || next.averagedReflectance)
            && previous.reflectanceBudgetBytes != next.reflectanceBudgetBytes)
        || previous.resolution != next.resolution;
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
