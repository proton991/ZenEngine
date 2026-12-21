#include "ImGui/LightingBackendControls.h"
#include "imgui.h"
#include <algorithm>
#include <iterator>
#include <string>

namespace zen::ui
{
namespace
{
using rc::GIDenoiser;
using rc::GIMethod;
using rc::GIShadows;
using rc::GITracing;

const char* const kDenoiserLabels[] = {"Off", "NRD REBLUR"};
const char* const kTracingLabels[]  = {"Automatic", "Hardware RT pipeline"};
const char* const kShadowLabels[]   = {"Shadow maps", "Ray traced", "Ray traced with reuse"};
struct GIChanges
{
    bool configuration{false};
    bool content{false};
};
void DrawSelector(rc::VoxelGIRuntimeSettings& settings, const rc::VoxelGIRuntimeSettings& shown, bool& changed)
{
    ImGui::SeparatorText("Configuration");
    const bool optimal = rc::IsOptimalVoxelGIConfiguration(settings);
    if (ImGui::RadioButton("Optimal", optimal) && !optimal)
    {
        rc::ApplyVoxelGIPreset(rc::VoxelGIPreset::Optimal, settings);
        changed = true;
    }
    ImGui::SameLine();
    if (ImGui::RadioButton("Custom", !optimal) && optimal)
    {
        settings         = shown;
        settings.optimal = false;
        changed          = true;
    }
    ImGui::TextDisabled("Per-pixel GI / Hardware RT pipeline");
}
bool DrawCount(const char* label, uint32_t& value, uint32_t minimum, uint32_t maximum, ImGuiSliderFlags flags = 0)
{
    return ImGui::SliderScalar(label, ImGuiDataType_U32, &value, &minimum, &maximum, "%u",
                               flags | ImGuiSliderFlags_AlwaysClamp);
}

#if ZEN_ENABLE_REBLUR
void DrawReblurSettings(rc::VoxelGISettings& cone, GIChanges& changes)
{
    ReblurSettings& settings  = cone.reblurSettings;
    changes.configuration    |= DrawCount("History frames##REBLUR", settings.historyFrames, 1, ReblurSettings::kMaxFrames);
    ImGui::SetItemTooltip("Maximum frames in REBLUR's main history. Changing settings restarts accumulation.");
    changes.configuration |= DrawCount("Stabilization", settings.stabilizationFrames, 0, ReblurSettings::kMaxFrames);
    ImGui::SetItemTooltip("Frame limit for final radiance stabilization. Zero skips the stabilization pass.");
    changes.configuration |= ImGui::SliderFloat("Blur radius", &settings.blurRadius, 0.0f, ReblurSettings::kMaxRadius,
                                                "%.1f px", ImGuiSliderFlags_AlwaysClamp);
    ImGui::SetItemTooltip("Maximum spatial radius after temporal accumulation. The pre-pass radii are independent.");
    changes.configuration |= ImGui::SliderFloat("Diffuse pre-pass", &settings.diffusePrepassRadius, 0.0f,
                                                ReblurSettings::kMaxRadius, "%.1f px", ImGuiSliderFlags_AlwaysClamp);
    ImGui::BeginDisabled(!cone.specularOcclusion);
    changes.configuration |= ImGui::SliderFloat("Specular pre-pass", &settings.specularPrepassRadius, 0.0f,
                                                ReblurSettings::kMaxRadius, "%.1f px", ImGuiSliderFlags_AlwaysClamp);
    ImGui::SetItemTooltip("Pre-filter radius for reflection lighting and hit-distance tracking.");
    ImGui::EndDisabled();
    changes.configuration |= ImGui::Checkbox("Anti-firefly##REBLUR", &settings.antiFirefly);
    ImGui::SetItemTooltip("Suppress isolated bright samples. This can reduce reflected brightness.");
    if (ImGui::Button("Reset REBLUR settings"))
    {
        settings              = {};
        changes.configuration = true;
    }
}
#endif

void DrawPerPixelLighting(rc::VoxelGISettings& cone, GIChanges& changes)
{
    ImGui::PushItemWidth(-ImGui::CalcTextSize("Samples per pixel").x - ImGui::GetStyle().ItemInnerSpacing.x);
    ImGui::SeparatorText("Ray sampling");
    constexpr const char* rates[]   = {"0.25 (Quarter)", "0.5 (Half)", "1 (Full)"};
    constexpr float       samples[] = {0.25f, 0.5f, 1.0f};
    int                   rate      = cone.perPixelSamples == samples[0] ? 0 : cone.perPixelSamples == samples[1] ? 1 : 2;
    if (ImGui::Combo("Samples per pixel", &rate, rates, IM_ARRAYSIZE(rates)))
    {
        cone.perPixelSamples  = samples[rate];
        changes.configuration = true;
    }
    ImGui::SetItemTooltip("Per enabled lobe. Quarter rotates over 2x2 blocks. Half alternates checkerboard pixels.");
    changes.configuration |= ImGui::Checkbox("Diffuse cache", &cone.diffuseCache);
    ImGui::SetItemTooltip("Reuse indirect lighting at ray hits. Adds sparse update rays and two history buffers.");
    changes.configuration |= DrawCount("Sampling phase", cone.samplingPhase, 0, 63);
    ImGui::SetItemTooltip("Select the starting point in the ray sequence. Changing it resets history.");
    changes.configuration |= ImGui::Checkbox("Freeze diffuse sampling", &cone.freezeDiffuseSampling);
    ImGui::SetItemTooltip("Repeat the same diffuse directions for diagnostics. Reflection samples keep advancing.");

    ImGui::SeparatorText("ReSTIR GI");
    if (ImGui::Checkbox("Enable sample reuse", &cone.restirGI))
    {
        if (cone.restirGI && !cone.restirHistory && !cone.restirSpatial)
        {
            cone.restirHistory = true;
        }
        changes.configuration = true;
    }
    ImGui::SetItemTooltip("Reuse indirect diffuse hits before denoising. Reflections and the sky are sampled separately.");
    if (cone.restirGI)
    {
        const bool temporalChanged = ImGui::Checkbox("Temporal reuse", &cone.restirHistory);
        if (cone.restirHistory)
        {
            changes.configuration |= DrawCount("History samples", cone.diffuseTemporalM, 1, 120);
        }
        const bool spatialChanged = ImGui::Checkbox("Spatial reuse", &cone.restirSpatial);
        if (cone.restirSpatial)
        {
            changes.configuration |= DrawCount("Reuse neighbors", cone.restirSpatialSamples, 1, 4);
        }
        changes.configuration |= ImGui::Checkbox("Pairwise visibility", &cone.restirSpatialVisibility);
        if (temporalChanged || spatialChanged)
        {
            cone.restirGI         = cone.restirHistory || cone.restirSpatial;
            changes.configuration = true;
        }
    }

    ImGui::SeparatorText("Per-pixel denoiser");
    const GIDenoiser current  = rc::GetGIDenoiser(cone);
    GIDenoiser       selected = GIDenoiser::Count;
    if (ImGui::RadioButton("Off##perPixel", current == GIDenoiser::Off))
    {
        selected = GIDenoiser::Off;
    }
#if ZEN_ENABLE_REBLUR
    if (ImGui::RadioButton("NRD REBLUR", current == GIDenoiser::Reblur))
    {
        selected = GIDenoiser::Reblur;
    }
    ImGui::SetItemTooltip("Diffuse and specular reconstruction. Uses NRD's own history and spatial filtering.");
    if (current == GIDenoiser::Reblur)
    {
        DrawReblurSettings(cone, changes);
    }
#else
    ImGui::TextDisabled("NRD REBLUR unavailable in this build");
#endif
    if (selected != GIDenoiser::Count)
    {
        rc::SetGIDenoiser(cone, selected);
        changes.configuration = true;
    }
    ImGui::PopItemWidth();
}
void DrawIndirect(rc::VoxelGISettings& cone, GIChanges& changes)
{
    ImGui::SeparatorText("Indirect lighting");
    changes.content |= ImGui::Checkbox("Diffuse GI", &cone.indirectDiffuse);
    if (cone.indirectDiffuse)
    {
        changes.content |= ImGui::SliderFloat("Indirect intensity", &cone.indirectIntensity, 0.0f, 10.0f);
        if (ImGui::TreeNode("Diffuse light sources"))
        {
            changes.content |= ImGui::Checkbox("Analytic lights", &cone.analyticLighting);
            changes.content |= ImGui::Checkbox("Environment", &cone.environmentLighting);
            changes.content |= ImGui::Checkbox("Emissive surfaces", &cone.emissiveLighting);
            ImGui::TreePop();
        }
    }
    changes.content |= ImGui::Checkbox("Specular GI", &cone.specularOcclusion);
    if (cone.specularOcclusion)
    {
        bool reflections = cone.reflections != rc::VoxelGISettings::Reflections::Off;
        if (ImGui::Checkbox("Trace reflections", &reflections))
        {
            cone.reflections = reflections ? rc::VoxelGISettings::Reflections::On : rc::VoxelGISettings::Reflections::Off;
            changes.content  = true;
        }
    }
    if (!cone.indirectDiffuse || !cone.specularOcclusion)
    {
        ImGui::TextWrapped("Disabled terms use the unoccluded environment.");
    }
}

void DrawShadows(rc::VoxelGISettings& cone, GIChanges& changes)
{
    ImGui::SeparatorText("Direct shadows");
    changes.content |= ImGui::Checkbox("Cast shadows", &cone.shadows);
    if (cone.shadows)
    {
        const GIShadows shadows = rc::GetGIShadows(cone);
        if (ImGui::BeginCombo("Shadow method", GetGIShadowsLabel(shadows)))
        {
            for (uint32_t index = 0; index < static_cast<uint32_t>(GIShadows::Count); ++index)
            {
                const GIShadows candidate = static_cast<GIShadows>(index);
                if (ImGui::Selectable(GetGIShadowsLabel(candidate), candidate == shadows))
                {
                    rc::SetGIShadows(cone, candidate);
                    changes.configuration = true;
                }
            }
            ImGui::EndCombo();
        }
    }
}
} // namespace

rc::VoxelGIRuntimeSettings GetEditableGISettings(const rc::VoxelGIRuntimeSettings& settings,
                                                 const rc::VoxelGIRuntimeSettings& effective)
{
    rc::VoxelGIRuntimeSettings shown = settings;
    if (rc::IsOptimalVoxelGIConfiguration(settings))
    {
        shown = effective;
        rc::CopyVoxelGIContent(settings, shown);
        shown.cone.sampleLocalLights = settings.cone.sampleLocalLights;
        shown.optimal                = true;
    }
    return shown;
}

bool DrawGIControls(rc::VoxelGIRuntimeSettings& settings, const GIControlsContext& context)
{
    const rc::VoxelGIRuntimeSettings& effective = context.effective != nullptr ? *context.effective : settings;
    const rc::VoxelGIRuntimeSettings  shown     = GetEditableGISettings(settings, effective);
    bool                              changed   = false;
    DrawSelector(settings, shown, changed);
    if (!changed)
    {
        GIChanges                  changes;
        rc::VoxelGIRuntimeSettings working = shown;
        DrawPerPixelLighting(working.cone, changes);
        changes.content |= ImGui::Checkbox("Sample local lights", &working.cone.sampleLocalLights);
        DrawIndirect(working.cone, changes);
        DrawShadows(working.cone, changes);
        if (changes.configuration)
        {
            settings         = working;
            settings.optimal = false;
        }
        else if (changes.content)
        {
            rc::CopyVoxelGIContent(working, settings);
        }
        changed = changes.configuration || changes.content;
    }
    return changed;
}

const char* GetGIMethodLabel(GIMethod)
{
    return "Per-pixel diffuse";
}

const char* GetGITracingLabel(GITracing tracing)
{
    return kTracingLabels[std::min(static_cast<uint32_t>(tracing), static_cast<uint32_t>(GITracing::Count) - 1)];
}

const char* GetGIDenoiserLabel(GIDenoiser denoiser)
{
    return kDenoiserLabels[std::min(static_cast<uint32_t>(denoiser), static_cast<uint32_t>(GIDenoiser::Count) - 1)];
}

const char* GetGIShadowsLabel(GIShadows shadows)
{
    return kShadowLabels[std::min(static_cast<uint32_t>(shadows), static_cast<uint32_t>(GIShadows::Count) - 1)];
}

const char* GetGILightingStatus(GILightingState state)
{
    const char* text = nullptr;
    switch (state)
    {
        case GILightingState::Ready: text = "GI ready"; break;
        case GILightingState::Unavailable: text = "GI unavailable. Check Rendering for details."; break;
        case GILightingState::Inactive: break;
    }
    return text;
}

} // namespace zen::ui
