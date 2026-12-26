#include "Utils/Errors.h"
#include "Graphics/RenderCore/GISettings.h"
#include <spdlog/fmt/fmt.h>
#include <algorithm>
#include <limits>
#include <sstream>

namespace zen::rc
{
namespace
{
// Keys of removed GI options. Older configs still load; each key present is logged and ignored.
const char* const kRemovedConfigurationKeys[] = {"gi_normal_bias_voxels",
                                                 "gi_mode",
                                                 "gi_backend",
                                                 "gi_history_response",
                                                 "gi_compute_traversal",
                                                 "gi_brick_resolution",
                                                 "gi_relax_denoiser",
                                                 "gi_radiance_cache",
                                                 "gi_native_probe_benchmark",
                                                 "gi_probe_radiance_cache",
                                                 "gi_probe_mode",
                                                 "gi_lumen_max_ray_intensity"};

} // namespace
bool ParseRadianceCacheBackendName(std::string_view name, bool& enabled)
{
    bool valid = true;
    if (name == "hash-grid")
    {
        enabled = true;
    }
    else if (name == "none")
    {
        enabled = false;
    }
    else
    {
        valid = false;
    }
    return valid;
}

bool LoadGISettings(const platform::ConfigLoader& config, GISettings& output, const GISettings& defaults)
{
    GISettings settings  = defaults;

    bool valid           = config.ReadNumber("gi_indirect_intensity", settings.indirectIntensity);

    valid               &= config.ReadBool("gi_shadow_enabled", settings.shadows);
    valid               &= config.ReadBool("gi_rt_shadows", settings.rtShadows);

    valid               &= config.ReadBool("gi_analytic_lighting", settings.analyticLighting);

    valid               &= config.ReadBool("gi_environment_lighting", settings.environmentLighting);

    valid               &= config.ReadBool("gi_emissive_lighting", settings.emissiveLighting);

    valid               &= config.ReadNumber("gi_acceleration_structure_budget_mb", settings.accelerationStructureBudgetMB);
    valid               &= config.ReadNumber("gi_sampling_phase", settings.samplingPhase);
    valid               &= config.ReadNumber("gi_per_pixel_samples", settings.perPixelSamples);
    const bool hasDiffuseCache  = config.HasKey("gi_diffuse_cache");
    const bool hasCacheBackend  = config.HasKey("gi_cache_backend");
    bool       diffuseCacheBool = settings.diffuseCache;
    bool       cacheBackendBool = settings.diffuseCache;
    if (hasDiffuseCache)
    {
        valid &= config.ReadBool("gi_diffuse_cache", diffuseCacheBool);
    }
    if (hasCacheBackend)
    {
        const std::string backendName = config.GetString("gi_cache_backend", "");
        if (!ParseRadianceCacheBackendName(backendName, cacheBackendBool))
        {
            LOGE("Invalid gi_cache_backend={} (expected none or hash-grid)", backendName);
            valid = false;
        }
    }
    if (valid && hasDiffuseCache && hasCacheBackend && diffuseCacheBool != cacheBackendBool)
    {
        LOGE("Conflicting GI cache options: gi_diffuse_cache={} conflicts with gi_cache_backend={}",
             diffuseCacheBool ? "true" : "false", config.GetString("gi_cache_backend", ""));
        valid = false;
    }
    if (valid)
    {
        if (hasDiffuseCache)
        {
            settings.diffuseCache = diffuseCacheBool;
        }
        else if (hasCacheBackend)
        {
            settings.diffuseCache = cacheBackendBool;
        }
    }
    valid &= config.ReadNumber("gi_reblur_history_frames", settings.reblurSettings.historyFrames);
    valid &= config.ReadNumber("gi_reblur_stabilization_frames", settings.reblurSettings.stabilizationFrames);
    valid &= config.ReadNumber("gi_reblur_blur_radius", settings.reblurSettings.blurRadius);
    valid &= config.ReadNumber("gi_reblur_diffuse_prepass_radius", settings.reblurSettings.diffusePrepassRadius);
    valid &= config.ReadNumber("gi_reblur_specular_prepass_radius", settings.reblurSettings.specularPrepassRadius);
    valid &= config.ReadBool("gi_reblur_anti_firefly", settings.reblurSettings.antiFirefly);
    valid &= config.ReadBool("gi_freeze_diffuse_sampling", settings.freezeDiffuseSampling);
    valid &= config.ReadBool("gi_restir_history", settings.restirHistory);
    valid &= config.ReadBool("gi_restir", settings.restirGI);
    valid &= config.ReadNumber("gi_reservoir_weight_limit", settings.reservoirWeightLimit);
    valid &= config.ReadNumber("gi_diffuse_temporal_m", settings.diffuseTemporalM);
    valid &= config.ReadBool("gi_restir_spatial", settings.restirSpatial);
    valid &= config.ReadNumber("gi_restir_spatial_samples", settings.restirSpatialSamples);
    valid &= config.ReadBool("gi_restir_spatial_visibility", settings.restirSpatialVisibility);
    valid &= config.ReadBool("gi_sample_local_lights", settings.sampleLocalLights);
    valid &= config.ReadBool("gi_native_shadow_reuse", settings.nativeShadowReuse);
    valid &= config.ReadBool("gi_indirect_diffuse", settings.indirectDiffuse);
    valid &= config.ReadBool("gi_specular_occlusion", settings.specularOcclusion);
    const char*       defaultReflections  = settings.reflections == GISettings::Reflections::Off  ? "false"
                                          : settings.reflections == GISettings::Reflections::Auto ? "auto"
                                                                                                  : "true";
    const std::string reflections         = config.GetString("gi_reflections", defaultReflections);
    valid                                &= reflections == "auto" || reflections == "true" || reflections == "false";
    settings.reflections                  = reflections == "true"  ? GISettings::Reflections::On
                                          : reflections == "false" ? GISettings::Reflections::Off
                                                                   : GISettings::Reflections::Auto;
    for (const char* key : kRemovedConfigurationKeys)
    {
        if (config.HasKey(key))
        {
            LOGI("{} was removed and is ignored", key);
        }
    }
    valid = valid && ValidateGISettings(settings);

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

constexpr GIConfigOption kOptions[]     = {
    {"gi_enabled", "true|false", false},
    {"gi_preset", "optimal|custom", false},
    {"gi_method", "per-pixel-diffuse", true},
    {"gi_tracing", "auto|rt-pipeline", true},
    {"gi_restir", "true|false", true},
    {"gi_restir_spatial", "true|false", true},
    {"gi_reservoir_weight_limit", "0..65504", true},
    {"gi_diffuse_temporal_m", "1..120", true},
    {"gi_restir_spatial_visibility", "true|false", true},
    {"gi_restir_spatial_samples", "1..4", true},
    {"gi_denoiser", "off|reblur", true},
    {"gi_sampling_phase", "0..63", true},
    {"gi_per_pixel_samples", "0.25|0.5|1", true},
    {"gi_diffuse_cache", "true|false", true},
    {"gi_reblur_history_frames", "1..63", true},
    {"gi_reblur_stabilization_frames", "0..63", true},
    {"gi_reblur_blur_radius", "0..128", true},
    {"gi_reblur_diffuse_prepass_radius", "0..128", true},
    {"gi_reblur_specular_prepass_radius", "0..128", true},
    {"gi_reblur_anti_firefly", "true|false", true},
    {"gi_freeze_diffuse_sampling", "true|false", true},
    {"gi_restir_history", "true|false", true},
    {"gi_sample_local_lights", "true|false", false},
    {"gi_shadows", "maps|ray-traced|ray-traced-reuse", true},
    {"shadow_map_resolution", "128..2048", true},
    {"gi_indirect_diffuse", "true|false", false},
    {"gi_indirect_intensity", "0..10", false},
    {"gi_analytic_lighting", "true|false", false},
    {"gi_environment_lighting", "true|false", false},
    {"gi_emissive_lighting", "true|false", false},
    {"gi_specular_occlusion", "true|false", false},
    {"gi_reflections", "true|false|auto", false},
    {"gi_shadow_enabled", "true|false", false},
};
// Input-only aliases mapped onto canonical serialized GI settings.
constexpr GIConfigOption kAliasOptions[] = {
    {"gi_cache_backend", "none|hash-grid", true},
};
const char* const kLowerLevelConfigurationKeys[] = {"gi_rt_shadows", "gi_native_shadow_reuse"};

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

std::string GetGIOptionValue(std::string_view key, const GIRuntimeSettings& settings, bool enabled)
{
    const GISettings& lighting      = settings.lighting;
    const char* const reflections[] = {"auto", "false", "true"};
    std::string       value;
    if (key == "gi_enabled")
    {
        value = FormatBool(enabled);
    }
    else if (key == "gi_preset")
    {
        value = IsOptimalGIConfiguration(settings) ? "optimal" : "custom";
    }
    else if (key == "gi_method")
    {
        value = GetGIMethodName(GetGIMethod(lighting));
    }
    else if (key == "gi_tracing")
    {
        value = GetGITracingName(GetGITracing(lighting));
    }
    else if (key == "gi_sampling_phase")
    {
        value = std::to_string(lighting.samplingPhase);
    }
    else if (key == "gi_per_pixel_samples")
    {
        value = fmt::format("{}", lighting.perPixelSamples);
    }
    else if (key == "gi_diffuse_cache")
    {
        value = FormatBool(lighting.diffuseCache);
    }
    else if (key == "gi_reblur_history_frames")
    {
        value = fmt::format("{}", lighting.reblurSettings.historyFrames);
    }
    else if (key == "gi_reblur_stabilization_frames")
    {
        value = fmt::format("{}", lighting.reblurSettings.stabilizationFrames);
    }
    else if (key == "gi_reblur_blur_radius")
    {
        value = fmt::format("{}", lighting.reblurSettings.blurRadius);
    }
    else if (key == "gi_reblur_diffuse_prepass_radius")
    {
        value = fmt::format("{}", lighting.reblurSettings.diffusePrepassRadius);
    }
    else if (key == "gi_reblur_specular_prepass_radius")
    {
        value = fmt::format("{}", lighting.reblurSettings.specularPrepassRadius);
    }
    else if (key == "gi_reblur_anti_firefly")
    {
        value = FormatBool(lighting.reblurSettings.antiFirefly);
    }
    else if (key == "gi_freeze_diffuse_sampling")
    {
        value = FormatBool(lighting.freezeDiffuseSampling);
    }
    else if (key == "gi_restir")
    {
        value = FormatBool(lighting.restirGI);
    }
    else if (key == "gi_restir_history")
    {
        value = FormatBool(lighting.restirHistory);
    }
    else if (key == "gi_restir_spatial")
    {
        value = FormatBool(lighting.restirSpatial);
    }
    else if (key == "gi_reservoir_weight_limit")
    {
        value = fmt::format("{}", lighting.reservoirWeightLimit);
    }
    else if (key == "gi_diffuse_temporal_m")
    {
        value = fmt::format("{}", lighting.diffuseTemporalM);
    }
    else if (key == "gi_restir_spatial_visibility")
    {
        value = FormatBool(lighting.restirSpatialVisibility);
    }
    else if (key == "gi_restir_spatial_samples")
    {
        value = std::to_string(lighting.restirSpatialSamples);
    }
    else if (key == "gi_denoiser")
    {
        value = GetGIDenoiserName(GetGIDenoiser(lighting));
    }
    else if (key == "gi_sample_local_lights")
    {
        value = FormatBool(lighting.sampleLocalLights);
    }
    else if (key == "gi_shadows")
    {
        value = GetGIShadowsName(GetGIShadows(lighting));
    }
    else if (key == "shadow_map_resolution")
    {
        value = std::to_string(settings.shadowMapResolution);
    }
    else if (key == "gi_indirect_diffuse")
    {
        value = FormatBool(lighting.indirectDiffuse);
    }
    else if (key == "gi_indirect_intensity")
    {
        value = fmt::format("{}", lighting.indirectIntensity);
    }
    else if (key == "gi_analytic_lighting")
    {
        value = FormatBool(lighting.analyticLighting);
    }
    else if (key == "gi_environment_lighting")
    {
        value = FormatBool(lighting.environmentLighting);
    }
    else if (key == "gi_emissive_lighting")
    {
        value = FormatBool(lighting.emissiveLighting);
    }
    else if (key == "gi_specular_occlusion")
    {
        value = FormatBool(lighting.specularOcclusion);
    }
    else if (key == "gi_reflections")
    {
        value = reflections[static_cast<uint32_t>(lighting.reflections)];
    }
    else if (key == "gi_shadow_enabled")
    {
        value = FormatBool(lighting.shadows);
    }
    return value;
}

// Options written for these settings: the optimal configuration omits what it chooses itself.
bool WritesGIOption(const GIConfigOption& option, const GIRuntimeSettings& settings)
{
    const std::string_view key   = option.key;
    bool                   write = !IsOptimalGIConfiguration(settings) || !option.configuration;
    if (key.starts_with("gi_reblur_"))
    {
        write = write && (settings.lighting.reblur || settings.lighting.reblurSettings != ReblurSettings{});
    }
    return write;
}

bool IsGIConfigKey(std::string_view key)
{
    key              = platform::ConfigLoader::CanonicalKey(key);
    const bool found = key == "gi_normal_bias_voxels"
                    || std::find(std::begin(kLowerLevelConfigurationKeys), std::end(kLowerLevelConfigurationKeys), key)
                           != std::end(kLowerLevelConfigurationKeys)
                    || HasOptionKey(kOptions, key) || HasOptionKey(kAliasOptions, key);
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
    for (const GIConfigOption& option : kAliasOptions)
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
bool ReadCombinedControls(const platform::ConfigLoader& config, GISettings& settings)
{
    GITracing  tracing  = GetGITracing(settings);
    GIDenoiser denoiser = GetGIDenoiser(settings);
    GIShadows  shadows  = GetGIShadows(settings);
    bool       valid    = ReadName(config, "gi_tracing", GetGITracingName, tracing)
                       && ReadName(config, "gi_denoiser", GetGIDenoiserName, denoiser)
                       && ReadName(config, "gi_shadows", GetGIShadowsName, shadows);
    if (valid)
    {
        if (config.HasKey("gi_tracing"))
        {
            SetGITracing(settings, tracing);
        }
        if (config.HasKey("gi_denoiser"))
        {
            SetGIDenoiser(settings, denoiser);
        }
        if (config.HasKey("gi_shadows"))
        {
            SetGIShadows(settings, shadows);
        }
    }
    return valid;
}

} // namespace

bool LoadGIRuntimeSettings(const platform::ConfigLoader& config, GIRuntimeSettings& output, const GIRuntimeSettings* inherited)
{
    GIRuntimeSettings settings = inherited != nullptr ? *inherited : GIRuntimeSettings{};

    // "custom" applies no preset: keys absent from the configuration keep the built-in or inherited values. A removed
    // preset's name loads as custom. Any other name must be "optimal", so a typo is rejected rather than read as custom.
    const std::string presetName = config.GetString("gi_preset", inherited != nullptr ? "custom" : "optimal");
    const bool        removedPreset =
        std::find(std::begin(kRemovedPresetNames), std::end(kRemovedPresetNames), presetName) != std::end(kRemovedPresetNames);
    bool presetValid = presetName == GetGIPresetName(GIPreset::Custom) || removedPreset;
    if (removedPreset)
    {
        LOGW("gi_preset={} was removed; the configuration loads as custom", presetName);
    }
    if (presetValid && config.HasKey("gi_preset"))
    {
        settings.optimal = false;
    }
    if (presetName == GetGIPresetName(GIPreset::Optimal))
    {
        presetValid = ApplyGIPreset(GIPreset::Optimal, settings);
    }

    GIMethod method = GetGIMethod(settings.lighting);
    presetValid     = presetValid && ReadName(config, "gi_method", GetGIMethodName, method);
    const std::string async =
        config.GetString("async_compute", settings.asyncCompute == platform::AsyncComputeMode::eAuto ? "auto" : "off");

    bool valid = presetValid && LoadGISettings(config, settings.lighting, settings.lighting)
              && (async == "off" || async == "auto")
              && config.ReadNumber("shadow_map_resolution", settings.shadowMapResolution);
    valid      = valid && ReadCombinedControls(config, settings.lighting);

    if (valid)
    {
        settings.optimal      = settings.optimal && !HasConfigurationKey(config);

        settings.asyncCompute = async == "auto" ? platform::AsyncComputeMode::eAuto : platform::AsyncComputeMode::eDisabled;

        valid                 = ValidateGIRuntimeSettings(settings);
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

std::span<const GIConfigOption> GetGIConfigAliasOptions()
{
    return kAliasOptions;
}

std::string GetGIConfigArgumentName(const GIConfigOption& option)
{
    std::string_view key = option.key;
    if (key.starts_with("gi_"))
    {
        key.remove_prefix(3);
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
    const GIConfigOption* found = FindOptionArgument(kOptions, name);
    if (found == nullptr)
    {
        found = FindOptionArgument(kAliasOptions, name);
    }
    return found;
}

std::string FormatGIConfig(const GIRuntimeSettings& settings, bool enabled)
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

std::string FormatGIArguments(const GIRuntimeSettings& settings, bool enabled)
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

std::string UpdateGIConfigText(std::string_view text, const GIRuntimeSettings& settings, bool enabled)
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
