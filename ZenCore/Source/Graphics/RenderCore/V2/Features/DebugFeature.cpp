#include "DebugFeature.h"
#include "GBufferFeature.h"
#include "SceneInputs.h"
#include "ShadowFeature.h"
#include "Graphics/RenderCore/V2/Renderer/HybridGIRenderer.h"
#include "Graphics/RenderCore/V2/Renderer/VoxelizerBase.h"

namespace zen::rc
{
RenderFeatureType DebugFeature::Type()
{
    return MakeSceneFeature<DebugFeature>(
        "Debug",
        {RenderPort::Host<SceneSelection>("selection"), RenderPort::Host<RenderView>("view"),
         RenderPort::Host<LightingResources>("lighting"), RenderPort::Host<GBufferTextures>("surfaces"),
         RenderPort::Host<LightingSources>("sources"), RenderPort::Host<VoxelizerBase*>("voxelizer"),
         RenderPort::Host<SceneShadowRenderer*>("shadows"), RenderPort::Host<DebugOutputDescription*>("description"),
         RenderPort::Texture("color")},
        {RenderPort::Texture("color")});
}

bool DebugFeature::Build(RenderBuild& build)
{
    const SceneSelection*          selection   = build.Input<SceneSelection>("selection");
    const RenderView*              view        = build.Input<RenderView>("view");
    const LightingResources*       lighting    = build.Input<LightingResources>("lighting");
    const GBufferTextures*         surfaces    = build.Input<GBufferTextures>("surfaces");
    const LightingSources*         sources     = build.Input<LightingSources>("sources");
    VoxelizerBase* const*          voxelizer   = build.Input<VoxelizerBase*>("voxelizer");
    SceneShadowRenderer* const*    shadows     = build.Input<SceneShadowRenderer*>("shadows");
    DebugOutputDescription* const* description = build.Input<DebugOutputDescription*>("description");
    const RDGTexture               color       = build.Texture("color");
    const bool valid = selection && view && lighting && surfaces && sources && voxelizer && *voxelizer && shadows && description
                    && *description && color;
    if (valid && selection->scene)
    {
        const DebugSelection&   debug  = selection->debug;
        DebugOutputDescription& output = **description;
        if (selection->UsesGBufferDebug() || debug.output == DebugOutput::eDepth)
        {
            output = GBufferFeature::BuildDebugView(build.Graph(), color, lighting->renderer, *selection->scene, *view, debug,
                                                    *surfaces);
        }
        else if (debug.output == DebugOutput::eShadow)
        {
            if (*shadows)
            {
                output = ShadowFeature::BuildDebugView(build.Graph(), color, **shadows, *selection->scene, *view, debug);
            }
            else
            {
                output.available = false;
                output.reason    = "Shadow memory preflight or allocation failed.";
            }
        }
        else if (!selection->UsesLighting())
        {
            output = (*voxelizer)->BuildDebugView(build.Graph(), color, *view, debug);
        }
        else if (debug.output != DebugOutput::eFinal && sources->hybrid)
        {
            output = sources->hybrid->BuildDebugView(build.Graph(), color, *view, debug);
        }
        else
        {
            output.available      = debug.output == DebugOutput::eFinal;
            output.reason         = output.available ? "" : "Select Voxel GI to inspect hybrid lighting.";
            output.width          = view->width;
            output.height         = view->height;
            output.format         = view->color->GetFormat();
            output.interpretation = "Final SDR color.";
        }
        if (!output.available)
        {
            build.Graph().AddTransferPass("UnavailableDebugOutput").ClearTexture(color, Color(0.04f, 0.02f, 0.04f, 1.0f));
        }
    }
    return valid && build.Output("color", color);
}
} // namespace zen::rc
