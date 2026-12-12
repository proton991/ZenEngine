#include "PresentationFeature.h"
#include "SceneInputs.h"
#include "Graphics/RenderCore/V2/Renderer/RenderOverlay.h"

namespace zen::rc
{
RenderFeatureType PresentationFeature::Type()
{
    return MakeSceneFeature<PresentationFeature>(
        "Presentation", {RenderPort::Host<ScenePresentation>("presentation"), RenderPort::Texture("color")},
        {RenderPort::Texture("color")});
}

bool PresentationFeature::Build(RenderBuild& build)
{
    const ScenePresentation* presentation = build.Input<ScenePresentation>("presentation");
    RDGTexture               color        = build.Texture("color");
    bool                     valid        = presentation && color;
    if (valid)
    {
        RHIViewport* viewport = presentation->viewport;
        valid = !presentation->overlay || (viewport && presentation->overlay->BuildRenderGraph(build.Graph(), *viewport));
        if (valid && viewport)
        {
            // A docked scene can have a different target from the native overlay.
            color = build.Graph().GetResourceManager()->ImportTexture(viewport->GetColorBackBuffer());
        }
    }
    return valid && build.Output("color", color);
}
} // namespace zen::rc
