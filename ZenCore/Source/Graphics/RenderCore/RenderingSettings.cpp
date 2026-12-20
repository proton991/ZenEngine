#include "Graphics/RenderCore/RenderingSettings.h"
#include "Utils/Errors.h"
#include <algorithm>
#include <cmath>

namespace zen::rc
{
RendererSettings LoadRendererSettings(const platform::ConfigLoader& config)
{
    RendererSettings settings;
    if (!LoadVoxelGIRuntimeSettings(config, settings.gi))
    {
        LOGW("Using GI defaults after rejected configuration");
        ApplyVoxelGIPreset(VoxelGIPreset::Optimal, settings.gi);
    }

    if (!config.ReadBool("light_markers.enabled", settings.lightMarkers)
        || !config.ReadNumber("light_markers.size", settings.lightMarkerSize) || !std::isfinite(settings.lightMarkerSize)
        || settings.lightMarkerSize <= 0.0f)
    {
        LOGW("Invalid light_markers configuration, markers disabled");
        settings.lightMarkers    = false;
        settings.lightMarkerSize = RendererSettings{}.lightMarkerSize;
    }
    return settings;
}

bool ValidateTransparencySettings(const TransparencySettings& settings)
{
    return settings.coreMode <= TransparencyCoreMode::eForce && std::isfinite(settings.coreCutoff) && settings.coreCutoff > 0.0f
        && settings.coreCutoff <= 1.0f;
}

bool ValidateRenderingSettings(const RenderingSettings& settings, std::string& error)
{
    if (ValidateRendererSettings(settings, error))
    {
        if (!ValidateTransparencySettings(settings.transparency))
        {
            error = "Invalid transparency mode or core cutoff (must be greater than zero and at most one).";
        }
        else if (!std::isfinite(settings.environment.intensity) || settings.environment.intensity < 0.0f
                 || !std::isfinite(settings.environment.rotationDegrees))
        {
            error = "Environment intensity must be finite and non-negative. Rotation must be finite.";
        }
        else if (!std::isfinite(settings.toneMapping.exposureEV)
                 || std::abs(settings.toneMapping.exposureEV) > ToneMappingSettings::MaxExposureEV)
        {
            error = "Display exposure must be finite and between -8 and +8 EV.";
        }
        else if (!std::isfinite(settings.toneMapping.contrast) || settings.toneMapping.contrast < 1.0f
                 || settings.toneMapping.contrast > ToneMappingSettings::MaxContrast)
        {
            error = "Display contrast must be finite and between 1 and 2.";
        }
        else if (!ValidateCameraLight(settings.cameraLight))
        {
            error = "Camera light color, intensity and range must be finite and non-negative.";
        }
        else if (!std::isfinite(settings.normalizationScale) || settings.normalizationScale <= 0.0f
                 || !std::isfinite(settings.normalizationCenter.x) || !std::isfinite(settings.normalizationCenter.y)
                 || !std::isfinite(settings.normalizationCenter.z) || settings.lights.size() > MaxSceneLights)
        {
            error = "Invalid normalization or light capacity (maximum 32 lights).";
        }
    }

    for (size_t index = 0; error.empty() && index < settings.lights.size(); ++index)
    {
        const RenderingLight& entry = settings.lights[index];

        if (entry.id == 0 || entry.origin > LightOrigin::eCorners || !SceneLights::Validate(entry.light))
        {
            error = "Invalid light: check direction, non-negative values and spot angles (inner < outer <= 90).";
        }

        for (size_t previous = 0; previous < index; ++previous)
        {
            if (settings.lights[previous].id == entry.id)
            {
                error = "Light configuration IDs must be unique.";
            }
        }
    }

    return error.empty();
}

bool RequiresRenderingResourceApply(const RenderingSettings& previous, const RenderingSettings& next)
{
    return previous.gi.shadowMapResolution != next.gi.shadowMapResolution;
}

void HoldRenderingResources(const RenderingSettings& applied, RenderingSettings& settings)
{
    settings.gi.shadowMapResolution = applied.gi.shadowMapResolution;
}
} // namespace zen::rc
