#pragma once
#include "ZenRender/Renderer/Renderer.h"

namespace zen::rc
{
struct PresentationFeature final : RenderFeature
{
    static RenderFeatureType Type();
    bool                     Build(RenderBuild& build) override;
};
} // namespace zen::rc
