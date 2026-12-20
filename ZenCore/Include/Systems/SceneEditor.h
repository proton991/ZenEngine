#pragma once
#include "ZenRender/Scene/Math.h"

namespace zen::sg
{
class Scene;
}

namespace zen::sys
{
class SceneEditor
{
public:
    static void CenterAndNormalizeScene(sg::Scene* pScene);
    static void ApplySceneFrame(sg::Scene* pScene, const Vec3& center, float scale);
};
} // namespace zen::sys