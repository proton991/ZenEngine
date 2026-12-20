#pragma once
#include "ZenRender/Renderer/RendererSettings.h"
#include "ZenRender/Scene/Math.h"
#include "Graphics/RenderCore/SceneLighting.h"
#include "Graphics/RenderCore/VoxelGISettings.h"
#include "Graphics/RenderCore/TransparencySettings.h"
#include <string>

namespace zen::rc
{
enum class LightOrigin : uint32_t
{
    eImported = 0, // Preserves the former imported-glTF origin value.
    eManual,
    eSides,
    eCorners
};

struct RenderingLight
{
    uint64_t    id{0};
    LightOrigin origin{LightOrigin::eManual};
    SceneLight  light;
};

struct EnvironmentSettings
{
    std::string texturePath;
    float       intensity{1.0f};
    float       rotationDegrees{0.0f};
    bool        lighting{true};
    bool        skybox{true};
};

// The environment and display values installed with a new GPU scene.
struct SceneAppearance
{
    EnvironmentSettings environment;
    ToneMappingSettings toneMapping;
    bool                anisotropicFiltering{false};
};

// Scene authoring values extend the settings shared with standalone renderers.
struct RenderingSettings : RendererSettings
{
    std::string                scenePath;
    Vec3                       normalizationCenter{0.0f};
    float                      normalizationScale{1.0f};
    HeapVector<RenderingLight> lights;
    CameraLightSettings        cameraLight;
    EnvironmentSettings        environment;
    TransparencySettings       transparency;
    ToneMappingSettings        toneMapping;
    bool                       normalMaps{true};
    bool                       anisotropicFiltering{false};
    bool                       includeLampShadesInGI{true};
};

RendererSettings LoadRendererSettings(const platform::ConfigLoader& config);

bool ValidateRenderingSettings(const RenderingSettings& settings, std::string& error);

bool RequiresRenderingResourceApply(const RenderingSettings& previous, const RenderingSettings& next);

// Keeps the values that require Apply at their applied state, so other edits can preview
// first; selections that depend on those values are clamped to them.
void HoldRenderingResources(const RenderingSettings& applied, RenderingSettings& settings);
} // namespace zen::rc
