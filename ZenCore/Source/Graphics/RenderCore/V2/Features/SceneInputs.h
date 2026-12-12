#pragma once
#include "Graphics/RenderCore/V2/Renderer/RendererServer.h"

namespace zen::rc
{
class HybridGIRenderer;

template <class Feature>
RenderFeatureType MakeSceneFeature(NameID name, HeapVector<RenderPort> inputs, HeapVector<RenderPort> outputs)
{
    return {
        name, std::move(inputs), std::move(outputs), {}, {}, [](std::span<const RenderParameter>) -> UniquePtr<RenderFeature> {
            return MakeUnique<Feature>();
        }};
}

// Host inputs are borrowed for one build. Rebind the services each frame because
// settings changes can replace GI resources between builds of the same view.
struct SceneSelection
{
    RenderScene*          scene; // Null for a presentation-only frame.
    const DebugSelection& debug;

    bool UsesLighting() const
    {
        const bool hybridDebug = debug.output >= DebugOutput::eGIRawSky && debug.output <= DebugOutput::eGICache;
        return scene && (debug.output == DebugOutput::eFinal || debug.output == DebugOutput::eDepth || hybridDebug);
    }

    bool UsesGBufferDebug() const
    {
        return scene && (debug.output == DebugOutput::eAlbedo || debug.output == DebugOutput::eNormal);
    }
};

struct LightingResources
{
    DeferredLightingRenderer& renderer;
    SceneCullingResult&       gpuCulling;
    bool&                     recorded;
};

// Preparation can stage a history update even if lighting falls back to PBR.
// The host resolves attempted work after success, rejection or precache.
struct ShadowResources
{
    SceneShadowRenderer& renderer;
    bool&                recorded;
};

struct GIResources
{
    VoxelGIRenderer& renderer;
    RenderOption&    option;
    std::string&     fallbackReason;
    bool&            visibilityRecorded;
    bool&            giRecorded;
};

struct ScenePresentation
{
    RHIViewport*   viewport;
    RenderOverlay* overlay;
};

// Each producing feature owns its intermediate for the duration of the build.
struct SceneVisibility
{
    VoxelGIRenderer* gi{nullptr};
    bool             shadowMaps{false};
};

struct LightingSources
{
    VoxelGIRenderer*        gi{nullptr};
    SceneShadowRenderer*    shadows{nullptr};
    const HybridGIRenderer* hybrid{nullptr};
};
} // namespace zen::rc
