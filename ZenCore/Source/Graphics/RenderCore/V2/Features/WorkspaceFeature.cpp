#include "WorkspaceFeature.h"
#include "SceneInputs.h"

namespace zen::rc
{
RenderFeatureType WorkspaceFeature::Type()
{
    return MakeSceneFeature<WorkspaceFeature>("Workspace",
                                              {RenderPort::Host<SceneSelection>("selection"),
                                               RenderPort::Host<RenderView>("view"),
                                               RenderPort::Host<ScenePresentation>("presentation")},
                                              {RenderPort::Texture("color")});
}

bool WorkspaceFeature::Build(RenderBuild& build)
{
    const SceneSelection*    selection    = build.Input<SceneSelection>("selection");
    const RenderView*        view         = build.Input<RenderView>("view");
    const ScenePresentation* presentation = build.Input<ScenePresentation>("presentation");
    bool                     valid        = selection && view && presentation;
    if (valid)
    {
        RHITexture* backBuffer = presentation->viewport ? presentation->viewport->GetColorBackBuffer() : nullptr;
        RHITexture* target     = selection->scene ? view->color : backBuffer;
        if (backBuffer && (!selection->scene || target != backBuffer))
        {
            build.Graph().AddTransferPass("WorkspaceClear").ClearTexture(backBuffer, Color(0.055f, 0.06f, 0.075f, 1.0f));
        }
        valid = target && build.Output("color", build.Graph().GetResourceManager()->ImportTexture(target));
    }
    return valid;
}
} // namespace zen::rc
