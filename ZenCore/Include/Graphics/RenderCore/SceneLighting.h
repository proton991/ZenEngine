#pragma once
#include "ZenRender/Scene/SceneLighting.h"
#include "ZenRender/Scene/Math.h"
#include "ZenFoundation/Templates/HeapVector.h"
#include "SceneGraph/AABB.h"
#include <cstdint>
#include <cstddef>

namespace zen::platform
{
class ConfigLoader;
}

namespace zen::sg
{
class Scene;
}

namespace zen::rc
{
// Keeps config slots stable even when an invalid light is skipped.
struct ConfiguredLight
{
    uint32_t   configIndex{0};
    SceneLight light;
};
HeapVector<ConfiguredLight> LoadSceneLights(const platform::ConfigLoader& config);

HeapVector<SceneLight> BuildSceneLights(const sg::Scene& scene);

// A scene's imported lights replace the environment light by default, so an authored light rig is
// seen on its own; imported_lights_replace_environment=false keeps both. Returns the environment
// lighting state to apply in place of the configured one.
bool ResolveEnvironmentLighting(bool configured, bool importedLights, const platform::ConfigLoader& config);








} // namespace zen::rc
