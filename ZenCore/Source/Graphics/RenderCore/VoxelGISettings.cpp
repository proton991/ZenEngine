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

    valid &= config.ReadNumber("voxel_gi_acceleration_structure_budget_mb", settings.accelerationStructureBudgetMB);
    valid &= config.ReadNumber("voxel_gi_sampling_phase", settings.samplingPhase);
    valid &= config.ReadNumber("voxel_gi_per_pixel_samples", settings.perPixelSamples);
    valid &= config.ReadBool("voxel_gi_diffuse_cache", settings.diffuseCache);
    valid &= config.ReadNumber("voxel_gi_reblur_history_frames", settings.reblurSettings.historyFrames);
    valid &= config.ReadNumber("voxel_gi_reblur_stabilization_frames", settings.reblurSettings.stabilizationFrames);
    valid &= config.ReadNumber("voxel_gi_reblur_blur_radius", settings.reblurSettings.blurRadius);
    valid &= config.ReadNumber("voxel_gi_reblur_diffuse_prepass_radius", settings.reblurSettings.diffusePrepassRadius);
    valid &= config.ReadNumber("voxel_gi_reblur_specular_prepass_radius", settings.reblurSettings.specularPrepassRadius);
    valid &= config.ReadBool("voxel_gi_reblur_anti_firefly", settings.reblurSettings.antiFirefly);
    valid &= config.ReadBool("voxel_gi_freeze_diffuse_sampling", settings.freezeDiffuseSampling);
    valid &= config.ReadBool("voxel_gi_restir_history", settings.restirHistory);
    valid &= config.ReadBool("voxel_gi_restir", settings.restirGI);
    valid &= config.ReadNumber("voxel_gi_reservoir_weight_limit", settings.reservoirWeightLimit);
    valid &= config.ReadNumber("voxel_gi_diffuse_temporal_m", settings.diffuseTemporalM);
    valid &= config.ReadBool("voxel_gi_restir_spatial", settings.restirSpatial);
    valid &= config.ReadNumber("voxel_gi_restir_spatial_samples", settings.restirSpatialSamples);
    valid &= config.ReadBool("voxel_gi_restir_spatial_visibility", settings.restirSpatialVisibility);
    valid &= config.ReadBool("voxel_gi_sample_local_lights", settings.sampleLocalLights);
    valid &= config.ReadBool("voxel_gi_native_shadow_reuse", settings.nativeShadowReuse);
    valid &= config.ReadBool("voxel_gi_indirect_diffuse", settings.indirectDiffuse);
    valid &= config.ReadBool("voxel_gi_specular_occlusion", settings.specularOcclusion);
    const char* defaultReflections     = settings.reflections == VoxelGISettings::Reflections::Off  ? "false"
                                       : settings.reflections == VoxelGISettings::Reflections::Auto ? "auto"
                                                                                                    : "true";
    const std::string reflections             = config.GetString("voxel_gi_reflections", defaultReflections);
    valid                             &= reflections == "auto" || reflections == "true" || reflections == "false";
    settings.reflections               = reflections == "true"  ? VoxelGISettings::Reflections::On
                                       : reflections == "false" ? VoxelGISettings::Reflections::Off
                                                                : VoxelGISettings::Reflections::Auto;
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

constexpr GIConfigOption kOptions[]     = {
    {"voxel_gi_enabled", "true|false", false},
    {"voxel_gi_preset", "optimal|custom", false},
    {"voxel_gi_method", "per-pixel-diffuse", true},
    {"voxel_gi_tracing", "auto|rt-pipeline", true},
    {"voxel_gi_restir", "true|false", true},
    {"voxel_gi_restir_spatial", "true|false", true},
    {"voxel_gi_reservoir_weight_limit", "0..65504", true},
    {"voxel_gi_diffuse_temporal_m", "1..120", true},
    {"voxel_gi_restir_spatial_visibility", "true|false", true},
    {"voxel_gi_restir_spatial_samples", "1..4", true},
    {"voxel_gi_denoiser", "off|reblur", true},
    {"voxel_gi_sampling_phase", "0..63", true},
    {"voxel_gi_per_pixel_samples", "0.25|0.5|1", true},
    {"voxel_gi_diffuse_cache", "true|false", true},
    {"voxel_gi_reblur_history_frames", "1..63", true},
    {"voxel_gi_reblur_stabilization_frames", "0..63", true},
    {"voxel_gi_reblur_blur_radius", "0..128", true},
    {"voxel_gi_reblur_diffuse_prepass_radius", "0..128", true},
    {"voxel_gi_reblur_specular_prepass_radius", "0..128", true},
    {"voxel_gi_reblur_anti_firefly", "true|false", true},
    {"voxel_gi_freeze_diffuse_sampling", "true|false", true},
    {"voxel_gi_restir_history", "true|false", true},
    {"voxel_gi_sample_local_lights", "true|false", false},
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
const char* const kLowerLevelConfigurationKeys[] = {"voxel_gi_rt_shadows", "voxel_gi_native_shadow_reuse"};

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
    else if (key == "voxel_gi_method")
    {
        value = GetGIMethodName(GetGIMethod(cone));
    }
    else if (key == "voxel_gi_tracing")
    {
        value = GetGITracingName(GetGITracing(cone));
    }
    else if (key == "voxel_gi_sampling_phase")
    {
        value = std::to_string(cone.samplingPhase);
    }
    else if (key == "voxel_gi_per_pixel_samples")
    {
        value = fmt::format("{}", cone.perPixelSamples);
    }
    else if (key == "voxel_gi_diffuse_cache")
    {
        value = FormatBool(cone.diffuseCache);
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
    else if (key == "voxel_gi_restir")
    {
        value = FormatBool(cone.restirGI);
    }
    else if (key == "voxel_gi_restir_history")
    {
        value = FormatBool(cone.restirHistory);
    }
    else if (key == "voxel_gi_restir_spatial")
    {
        value = FormatBool(cone.restirSpatial);
    }
    else if (key == "voxel_gi_reservoir_weight_limit")
    {
        value = fmt::format("{}", cone.reservoirWeightLimit);
    }
    else if (key == "voxel_gi_diffuse_temporal_m")
    {
        value = fmt::format("{}", cone.diffuseTemporalM);
    }
    else if (key == "voxel_gi_restir_spatial_visibility")
    {
        value = FormatBool(cone.restirSpatialVisibility);
    }
    else if (key == "voxel_gi_restir_spatial_samples")
    {
        value = std::to_string(cone.restirSpatialSamples);
    }
    else if (key == "voxel_gi_denoiser")
    {
        value = GetGIDenoiserName(GetGIDenoiser(cone));
    }
    else if (key == "voxel_gi_sample_local_lights")
    {
        value = FormatBool(cone.sampleLocalLights);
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
        }
        if (config.HasKey("voxel_gi_shadows"))
        {
            SetGIShadows(settings, shadows);
        }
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
    const std::string async =
        config.GetString("async_compute", settings.asyncCompute == platform::AsyncComputeMode::eAuto ? "auto" : "off");

    bool valid = presetValid && LoadVoxelGISettings(config, settings.cone, settings.cone) && (async == "off" || async == "auto")
              && config.ReadNumber("shadow_map_resolution", settings.shadowMapResolution);
    valid = valid && ReadCombinedControls(config, settings.cone);

    if (valid)
    {
        settings.optimal      = settings.optimal && !HasConfigurationKey(config);

        settings.asyncCompute = async == "auto" ? platform::AsyncComputeMode::eAuto : platform::AsyncComputeMode::eDisabled;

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
