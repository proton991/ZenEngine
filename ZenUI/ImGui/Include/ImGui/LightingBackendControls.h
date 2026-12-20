#pragma once
#include "Graphics/RenderCore/VoxelGISettings.h"
#include "imgui.h"

namespace zen::ui
{
// What the GI settings panel needs from the renderer and the device.
struct GIControlsContext
{
    // Settings in use, with the optimal configuration and automatic tracing resolved. Null uses the input.
    const rc::VoxelGIRuntimeSettings* effective{nullptr};
    bool                              hardwareReady{false};      // Hardware RT is active.
    const char*                       reason{""};                // Why hardware RT is not active.
    bool                              rayQueries{false};         // The device supports ray queries.
    bool                              rayTracingPipeline{false}; // The device supports the RT pipeline.
    bool                              temporalAA{false};         // The final view also resolves display history.
    bool                              showLegacyDenoisers{true}; // The runtime overlay also supports the older methods.
};

// Resolve the Optimal display from the last renderer frame while retaining the latest editable settings.
rc::VoxelGIRuntimeSettings GetEditableGISettings(const rc::VoxelGIRuntimeSettings& settings,
                                                 const rc::VoxelGIRuntimeSettings& effective);
// Shared editor and runtime GI controls. Returns true on a settings edit. Choices specific to Anchored
// probes remain editable under Optimal; method and tracing changes select Custom.
bool DrawGIControls(rc::VoxelGIRuntimeSettings& settings, const GIControlsContext& context);

const char* GetGIMethodLabel(rc::GIMethod method);
const char* GetGITracingLabel(rc::GITracing tracing);
const char* GetGIDenoiserLabel(rc::GIDenoiser denoiser);
const char* GetGIShadowsLabel(rc::GIShadows shadows);

enum class GILightingState
{
    Inactive,
    Preparing,
    Refining,
    Ready,
    Unavailable
};
// Inactive scenes have no status. Display in the scene toolbar, outside the rendered image.
const char* GetGILightingStatus(GILightingState state);
} // namespace zen::ui
