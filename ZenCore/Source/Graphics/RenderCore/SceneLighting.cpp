#include "ZenRender/Scene/Math.h"
#include "Utils/Errors.h"
#include "Graphics/RenderCore/SceneLighting.h"
#include "Graphics/RenderCore/RenderScene.h"
#include "ZenRender/Features/Shared/HybridGI.h"
#include "Platform/ConfigLoader.h"
#include <cmath>
#include <limits>

namespace zen::rc
{
bool RenderScene::SetEnvironmentLighting(float intensity, float rotationDegrees, bool enabled, bool visible)
{
    const bool valid = ValidateEnvironmentLighting(intensity, rotationDegrees);

    if (valid)
    {
        m_environmentIntensity = intensity;

        const Vec4 environment(intensity * m_authoredEnvironmentIntensity, glm::radians(rotationDegrees), enabled ? 1.0f : 0.0f,
                               visible ? 1.0f : 0.0f);

        // Background visibility does not change the irradiance seen by scene surfaces.
        if (Vec3(environment) != Vec3(m_sceneUniformData.environment))
        {
            ++m_environmentRevision;
        }

        m_sceneUniformData.environment = environment;
    }

    return valid;
}

bool RenderScene::ValidateEnvironmentLighting(float intensity, float rotationDegrees) const
{
    return std::isfinite(intensity) && intensity >= 0.0f && std::isfinite(rotationDegrees)
        && std::isfinite(intensity * m_authoredEnvironmentIntensity);
}

HeapVector<SceneLight> BuildSceneLights(const sg::Scene& scene)
{
    HeapVector<SceneLight> lights;

    const zen::HeapVector<sg::Light*> imported = scene.GetComponents<sg::Light>();

    if (!imported.empty())
    {
        HashMap<const sg::Light*, bool> visibility;

        for (const UniquePtr<sg::Node>& node : scene.GetNodes())
        {
            if (node->HasComponent<sg::Light>())
            {
                visibility[node->GetComponent<sg::Light>()] = node->IsVisible();
            }
        }

        for (const sg::Light* source : imported)
        {
            const sg::LightProperties& properties = source->GetProperties();

            SceneLight light;

            light.type                                                  = static_cast<SceneLightType>(source->GetType());

            light.position                                              = properties.position;

            light.direction                                             = Vec3(properties.direction);

            light.color                                                 = Vec3(properties.color);

            light.intensity                                             = properties.intensity;

            light.range                                                 = properties.range;

            light.innerAngleDegrees                                     = glm::degrees(properties.innerConeAngle);

            light.outerAngleDegrees                                     = glm::degrees(properties.outerConeAngle);

            const HashMap<const sg::Light*, bool>::const_iterator owner = visibility.find(source);

            light.enabled                                               = owner == visibility.end() || owner->second;

            lights.push_back(light);
        }
    }

    return lights;
}


bool ResolveEnvironmentLighting(bool configured, bool importedLights, const platform::ConfigLoader& config)
{
    bool replace = true;

    config.ReadBool("imported_lights_replace_environment", replace);

    return configured && !(importedLights && replace);
}

bool RenderScene::ReplaceLights(HeapVector<LightEntry>& entries)
{
    const bool valid = m_lights.Replace(entries);

    if (valid)
    {
        m_importedLightIds.clear();
    }

    return valid;
}

bool RenderScene::SetCameraLight(const CameraLightSettings& settings)
{
    const bool valid = ValidateCameraLight(settings);

    if (valid)
    {
        m_cameraLight = settings;
    }

    return valid;
}

HeapVector<ConfiguredLight> LoadSceneLights(const platform::ConfigLoader& config)
{
    HeapVector<ConfiguredLight> lights;

    uint32_t count            = 4;

    const bool explicitLights = config.HasKey("light_count");

    if (!config.ReadNumber("light_count", count) || count > MaxSceneLights)
    {
        LOGW("Invalid light_count; expected 0..{}", MaxSceneLights);

        count = 0;
    }

    for (uint32_t i = 0; i < count; ++i)
    {
        SceneLight light;

        bool valid = true;

        if (explicitLights)
        {
            const std::string key   = "light." + std::to_string(i) + ".";

            const std::string type  = config.GetString(key + "type", "point");

            valid                   = type == "point" || type == "directional" || type == "spot";

            light.type              = type == "directional" ? SceneLightType::eDirectional
                                                            : (type == "spot" ? SceneLightType::eSpot : SceneLightType::ePoint);

            valid                  &= config.ReadVec3(key + "position", light.position);

            valid                  &= config.ReadVec3(key + "direction", light.direction);

            valid                  &= config.ReadVec3(key + "color", light.color);

            valid                  &= config.ReadNumber(key + "intensity", light.intensity);

            valid                  &= config.ReadNumber(key + "indirect_intensity", light.indirectIntensity);

            valid                  &= config.ReadNumber(key + "range", light.range);

            valid                  &= config.ReadNumber(key + "inner_angle_degrees", light.innerAngleDegrees);

            valid                  &= config.ReadNumber(key + "outer_angle_degrees", light.outerAngleDegrees);

            valid                  &= config.ReadBool(key + "enabled", light.enabled);

            valid                  &= config.ReadBool(key + "casts_shadows", light.castsShadows);
            valid                  &= config.ReadBool(key + "movable", light.movable);
        }
        else
        {
            light.position = Vec3((i & 1u) ? 1.0f : -1.0f, 1.0f, (i & 2u) ? 1.0f : -1.0f);
        }

        if (valid && SceneLights::Validate(light))
        {
            lights.push_back({i, light});
        }
        else
        {
            LOGW("Invalid light.{} configuration; skipping light", i);
        }
    }

    return lights;
}
} // namespace zen::rc
