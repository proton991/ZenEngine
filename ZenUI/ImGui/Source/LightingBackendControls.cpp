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

const char* const kMethodLabels[]   = {"Per-pixel",
                                       "Per-pixel ReSTIR",
                                       "Per-pixel + world cache",
                                       "Per-pixel ReSTIR + world cache",
                                       "Screen probes + world cache",
                                       "Pixel gather",
                                       "Per-pixel diffuse"};
const char* const kTracingLabels[]  = {"Automatic", "Compute (distance field)", "Hardware ray queries", "Hardware RT pipeline"};
const char* const kDenoiserLabels[] = {"Spatiotemporal", "Temporal only", "Spatial only", "Off", "NRD REBLUR"};
const char* const kShadowLabels[]   = {"Shadow maps", "Ray traced", "Ray traced with reuse"};
// The tiers offered for a method; ray queries remain only as a fallback (rc::IsGITracingOffered).
const char* const kTierHeaders[] = {"Compute", "RT pipeline"};
const GITracing   kTiers[]       = {GITracing::Compute, GITracing::RayTracingPipeline};

struct GIChanges
{
    bool configuration{false};
    bool content{false};
    // These probe settings can be edited while keeping the optimal preset.
    bool probeSettings{false};
};

void CopyProbeControls(const rc::VoxelGISettings& source, rc::VoxelGISettings& target)
{
    target.worldCacheBudgetMiB = source.worldCacheBudgetMiB;
    target.fastProbeGather     = source.fastProbeGather;
    target.sampleLocalLights   = source.sampleLocalLights;
}

bool IsPixelMethod(GIMethod method)
{
    return method != GIMethod::ScreenProbes && method != GIMethod::PerPixelDiffuse;
}

bool UsesReSTIR(GIMethod method)
{
    return method == GIMethod::PixelReSTIR || method == GIMethod::PixelReSTIRCache || method == GIMethod::PixelGather;
}

bool SupportsTier(GITracing tracing, const GIControlsContext& context)
{
    return tracing == GITracing::Automatic || tracing == GITracing::Compute
        || (tracing == GITracing::RayQueries && context.rayQueries)
        || (tracing == GITracing::RayTracingPipeline && context.rayQueries && context.rayTracingPipeline);
}

// The tier the renderer runs: the effective settings carry the resolved provider.
GITracing GetActiveTier(const rc::VoxelGIRuntimeSettings& effective)
{
    const GITracing tracing = rc::GetGITracing(effective.cone);
    return tracing == GITracing::Automatic ? GITracing::Compute : tracing;
}

// Keep the active tier when it supports the method, then use the RT pipeline when available, else Compute.
GITracing GetTierForMethod(GIMethod method, GITracing active, const GIControlsContext& context)
{
    GITracing tier = active;
    if (rc::GetGIMethodUnavailableReason(method, active) != nullptr)
    {
        tier = SupportsTier(GITracing::RayTracingPipeline, context) ? GITracing::RayTracingPipeline : GITracing::Compute;
    }
    return tier;
}

void Hint(const char* text)
{
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextDisabled("%s", text);
    ImGui::PopTextWrapPos();
}

std::string GetSummary(const rc::VoxelGIRuntimeSettings& settings, GITracing active)
{
    const GIMethod method  = rc::GetGIMethod(settings.cone);
    std::string    summary = std::string(GetGIMethodLabel(method)) + " / " + GetGITracingLabel(active);
    if (IsPixelMethod(method))
    {
        const uint32_t divisor  = settings.cone.pixelResolutionDivisor;
        summary                += divisor == 0 ? " / automatic resolution"
                                : divisor == 1 ? " / full resolution"
                                : divisor == 2 ? " / half resolution"
                                               : " / quarter resolution";
    }
    return summary;
}

void DrawSelector(rc::VoxelGIRuntimeSettings&       settings,
                  const rc::VoxelGIRuntimeSettings& shown,
                  GITracing                         active,
                  bool&                             changed)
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
    if (optimal)
    {
        Hint(("Chosen for this GPU at startup: " + GetSummary(shown, active) + ".").c_str());
    }
}

void DrawProbeSettings(rc::VoxelGISettings& cone, GITracing active, GIChanges& changes)
{
    if (active == GITracing::Compute || active == GITracing::RayTracingPipeline)
    {
        if (active == GITracing::RayTracingPipeline && cone.rtShadows)
        {
            if (ImGui::Checkbox("Sample local lights", &cone.sampleLocalLights))
            {
                changes.probeSettings = true;
            }
            ImGui::SetItemTooltip("Trace the strongest shadowed local light and one weighted sample of the rest "
                                  "per opaque pixel. Can introduce grain in moving shadows.");
        }
        if (!cone.perPixelDiffuse)
        {
            changes.probeSettings |= ImGui::Checkbox("Fast probe gather", &cone.fastProbeGather);
            ImGui::SetItemTooltip("Keeps native resolution with fewer diffuse samples and simpler mirror edges. "
                                  "Fine reflected details can shimmer in motion.");
        }
    }
}

void DrawMethod(rc::VoxelGIRuntimeSettings& settings, GITracing active, const GIControlsContext& context, GIChanges& changes)
{
    rc::VoxelGISettings& cone   = settings.cone;
    const GIMethod       method = rc::GetGIMethod(cone);
    ImGui::SeparatorText("Method");
    if (ImGui::BeginCombo("Method", GetGIMethodLabel(method)))
    {
        for (uint32_t index = 0; index < static_cast<uint32_t>(GIMethod::Count); ++index)
        {
            const GIMethod candidate = static_cast<GIMethod>(index);
            if (!rc::IsGIMethodOffered(candidate))
            {
                continue;
            }
            const char*       reason = rc::GetGIMethodUnavailableReason(candidate, active);
            const std::string label  = reason == nullptr ? std::string(GetGIMethodLabel(candidate))
                                                         : std::string(GetGIMethodLabel(candidate)) + " (switches tracing)";
            const bool        available =
                candidate != GIMethod::PerPixelDiffuse || SupportsTier(GITracing::RayTracingPipeline, context);
            if (ImGui::Selectable(label.c_str(), candidate == method,
                                  available ? ImGuiSelectableFlags_None : ImGuiSelectableFlags_Disabled))
            {
                rc::SetGIMethod(cone, candidate);
                if (reason != nullptr)
                {
                    rc::SetGITracing(cone, GetTierForMethod(candidate, active, context));
                }
                changes.configuration = true;
            }
            if (reason != nullptr && ImGui::IsItemHovered())
            {
                ImGui::SetTooltip("%s", reason);
            }
        }
        ImGui::EndCombo();
    }

    const GITracing tracing = rc::GetGITracing(cone);
    if (ImGui::BeginCombo("Tracing", GetGITracingLabel(tracing)))
    {
        for (uint32_t index = 0; index < static_cast<uint32_t>(GITracing::Count); ++index)
        {
            const GITracing candidate = static_cast<GITracing>(index);
            if (!rc::IsGITracingOffered(candidate))
            {
                continue;
            }
            const bool supported =
                SupportsTier(candidate, context) && (!cone.perPixelDiffuse || candidate != GITracing::Compute);
            if (ImGui::Selectable(GetGITracingLabel(candidate), candidate == tracing,
                                  supported ? ImGuiSelectableFlags_None : ImGuiSelectableFlags_Disabled))
            {
                rc::SetGITracing(cone, candidate);
                changes.configuration = true;
            }
            if (!supported && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            {
                ImGui::SetTooltip("Not supported by this GPU");
            }
        }
        ImGui::EndCombo();
    }
    if (active != GITracing::Compute)
    {
        if (context.hardwareReady)
        {
            ImGui::TextDisabled("Hardware RT is active.");
        }
        else
        {
            ImGui::TextWrapped("Hardware RT is not active: %s", context.reason);
        }
    }
    const char* unavailable = rc::GetGIMethodUnavailableReason(method, active);
    if (unavailable != nullptr)
    {
        ImGui::TextWrapped(cone.perPixelDiffuse ? "%s" : "%s; the per-pixel trace runs instead.", unavailable);
    }

    if (IsPixelMethod(method))
    {
        const char* resolutions[] = {"Automatic (at least 540 lines)", "Full", "Half per axis", "Quarter per axis"};
        int         resolution    = cone.pixelResolutionDivisor == 0 ? 0
                                  : cone.pixelResolutionDivisor == 4 ? 3
                                                                     : static_cast<int>(cone.pixelResolutionDivisor);
        if (ImGui::Combo("GI resolution", &resolution, resolutions, 4))
        {
            cone.pixelResolutionDivisor = resolution == 0 ? 0u : 1u << (resolution - 1);
            changes.configuration       = true;
        }
    }
    else
    {
        ImGui::TextDisabled(cone.perPixelDiffuse ? "Full-resolution diffuse trace" : "Full-resolution probe gather");
        DrawProbeSettings(cone, active, changes);
    }
    if (UsesReSTIR(method) && active != GITracing::Compute)
    {
        changes.configuration |= ImGui::Checkbox("Spatial reuse", &cone.restirSpatial);
        if (cone.restirSpatial)
        {
            int neighbors = static_cast<int>(cone.restirSpatialSamples);
            if (ImGui::SliderInt("Reuse neighbors", &neighbors, 1, 4))
            {
                cone.restirSpatialSamples = static_cast<uint32_t>(neighbors);
                changes.configuration     = true;
            }
        }
    }
    if (active == GITracing::Compute)
    {
        const char* cells[] = {"32", "64"};
        int         field   = cone.fieldResolution == 32 ? 0 : 1;
        if (ImGui::Combo("Distance field cells per axis", &field, cells, 2))
        {
            cone.fieldResolution  = 32u << field;
            changes.configuration = true;
        }
        const char* grids[] = {"64", "128", "256"};
        int         grid    = settings.resolution == 64 ? 0 : settings.resolution == 128 ? 1 : 2;
        if (ImGui::Combo("Material voxels per axis", &grid, grids, 3))
        {
            settings.resolution   = 64u << grid;
            changes.configuration = true;
        }
    }
}

// Every offered method against every offered tracing tier, with what this GPU runs and the optimal choice.
void DrawCombinations(rc::VoxelGISettings& cone, GITracing active, const GIControlsContext& context, GIChanges& changes)
{
    if (ImGui::TreeNodeEx("All combinations", ImGuiTreeNodeFlags_DefaultOpen))
    {
        const GITracing optimalTier   = rc::GetOptimalGITracing(context.rayQueries, context.rayTracingPipeline);
        const GIMethod  optimalMethod = rc::GetOptimalGIMethod(optimalTier);
        const GIMethod  method        = rc::GetGIMethod(cone);
        if (ImGui::BeginTable("GI combinations", 1 + static_cast<int>(std::size(kTiers)),
                              ImGuiTableFlags_Borders | ImGuiTableFlags_SizingStretchProp))
        {
            ImGui::TableSetupColumn("Method", ImGuiTableColumnFlags_WidthStretch, 2.8f);
            for (const char* header : kTierHeaders)
            {
                ImGui::TableSetupColumn(header, ImGuiTableColumnFlags_WidthStretch, 1.0f);
            }
            ImGui::TableHeadersRow();
            for (uint32_t row = 0; row < static_cast<uint32_t>(GIMethod::Count); ++row)
            {
                const GIMethod candidate = static_cast<GIMethod>(row);
                if (!rc::IsGIMethodOffered(candidate))
                {
                    continue;
                }
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                ImGui::TextUnformatted(GetGIMethodLabel(candidate));
                for (GITracing tier : kTiers)
                {
                    ImGui::TableNextColumn();
                    const char*       reason   = rc::GetGIMethodUnavailableReason(candidate, tier);
                    const bool        runs     = reason == nullptr && SupportsTier(tier, context);
                    const bool        optimal  = candidate == optimalMethod && tier == optimalTier;
                    const std::string label    = std::string(!runs     ? "-"
                                                             : optimal ? "Optimal"
                                                                       : "Available")
                                               + "##" + std::to_string(row) + "_" + std::to_string(static_cast<uint32_t>(tier));
                    const bool        selected = candidate == method && tier == active;
                    if (ImGui::Selectable(label.c_str(), selected,
                                          runs ? ImGuiSelectableFlags_None : ImGuiSelectableFlags_Disabled))
                    {
                        rc::SetGIMethod(cone, candidate);
                        rc::SetGITracing(cone, tier);
                        changes.configuration = true;
                    }
                    if (!runs && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                    {
                        ImGui::SetTooltip("%s", reason != nullptr ? reason : "Not supported by this GPU");
                    }
                }
            }
            ImGui::EndTable();
        }
        Hint("Select a cell to use that method and tracing tier.");
        ImGui::TreePop();
    }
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
    changes.configuration |= DrawCount("Samples per pixel", cone.perPixelSamples, 1, rc::VoxelGISettings::kMaxPerPixelSamples,
                                       ImGuiSliderFlags_Logarithmic);
    ImGui::SetItemTooltip("Samples per enabled lobe per frame. Ctrl+click to enter an exact count from 1 to 1024.");
    ImGui::TextDisabled("%u diffuse + %u specular per frame", cone.indirectDiffuse ? cone.perPixelSamples : 0u,
                        cone.specularOcclusion ? cone.perPixelSamples : 0u);
    if (cone.perPixelSamples > 2)
    {
        Hint("High sample counts are for quality checks and can make the editor slow to respond.");
    }
    changes.configuration |= DrawCount("Sampling phase", cone.samplingPhase, 0, 63);
    ImGui::SetItemTooltip("Select the starting point in the ray sequence. Changing it resets history.");
    changes.configuration |= ImGui::Checkbox("Freeze diffuse sampling", &cone.freezeDiffuseSampling);
    ImGui::SetItemTooltip("Repeat the same diffuse directions for diagnostics. Reflection samples keep advancing.");
    const char* modes[] = {"Off", "Fresh each frame", "Persistent"};
    int         mode    = static_cast<int>(cone.higherBounces);
    if (ImGui::Combo("Higher bounces", &mode, modes, 3))
    {
        cone.higherBounces    = static_cast<rc::GIHigherBounces>(mode);
        changes.configuration = true;
    }
    ImGui::SetItemTooltip("Add indirect light at diffuse hits only.");

    ImGui::SeparatorText("Per-pixel denoiser");
    const GIDenoiser current  = rc::GetGIDenoiser(cone);
    GIDenoiser       selected = GIDenoiser::Count;
    if (ImGui::RadioButton("Off##perPixel", current == GIDenoiser::Off))
    {
        selected = GIDenoiser::Off;
    }
    if (ImGui::RadioButton("Per-pixel history", current == GIDenoiser::Temporal))
    {
        selected = GIDenoiser::Temporal;
    }
    ImGui::SetItemTooltip("Accumulate diffuse and specular lighting in Zen's temporal filter.");
    if (current != GIDenoiser::Reblur)
    {
        ImGui::BeginDisabled(current != GIDenoiser::Temporal);
        changes.configuration |= DrawCount("History frames", cone.historyFrames, 1, 256);
        ImGui::EndDisabled();
    }
#if ZEN_ENABLE_REBLUR
    if (ImGui::RadioButton("NRD REBLUR", current == GIDenoiser::Reblur))
    {
        selected = GIDenoiser::Reblur;
    }
    ImGui::SetItemTooltip("Experimental diffuse and specular reconstruction. Uses NRD's own history and spatial filtering.");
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
        cone.roughReflectionSpatial = false;
        changes.configuration = true;
    }
    else if (cone.filter || cone.UsesRoughReflectionSpatial())
    {
        Hint("Saved spatial filtering is active. Choose a denoiser to replace it.");
    }
    Hint("TAA stays off for per-pixel diffuse.");
    ImGui::PopItemWidth();
}

void DrawLegacyDenoiser(rc::VoxelGISettings& cone, GIChanges& changes, bool temporalAA)
{
    const GIMethod method = rc::GetGIMethod(cone);
    ImGui::SeparatorText("GI filtering and history");
    changes.configuration |= ImGui::Checkbox("Spatial GI filter", &cone.filter);
    ImGui::SetItemTooltip("Filter neighboring lighting samples within the current frame.");
    if (cone.screenProbeGI)
    {
        changes.configuration |= ImGui::Checkbox("Diffuse probe history", &cone.diffuseProbeHistory);
        ImGui::SetItemTooltip("Reuse diffuse lighting at matching probe locations as the camera moves.");
        changes.configuration |= ImGui::Checkbox("Specular probe history", &cone.specularProbeHistory);
        ImGui::SetItemTooltip("Reuse directional lighting at matching probes before gathering reflections.");
        changes.configuration |= ImGui::Checkbox("Diffuse receiver history", &cone.temporal);
        ImGui::SetItemTooltip("Accumulate sky and bounced light at each visible surface after the probe gather.");
        changes.configuration |= ImGui::Checkbox("Rough reflection history", &cone.roughReflectionHistory);
        ImGui::SetItemTooltip("Accumulate gathered reflection radiance at visible surfaces.");
        changes.configuration |= ImGui::Checkbox("Glossy reflection history", &cone.glossyReflectionHistory);
        ImGui::SetItemTooltip("Reproject traced reflection samples on the glossy receiver grid.");
    }
    else
    {
        changes.configuration |= ImGui::Checkbox("Temporal GI filter", &cone.temporal);
        ImGui::SetItemTooltip("Accumulate lighting in the per-pixel denoiser.");
        changes.configuration |= ImGui::Checkbox("Sky guide history", &cone.skyGuideHistory);
        ImGui::SetItemTooltip("Learn sky sampling directions from previous frames while environment lighting is active.");
        if (UsesReSTIR(method))
        {
            changes.configuration |= ImGui::Checkbox("ReSTIR reservoir history", &cone.restirHistory);
            ImGui::SetItemTooltip("Reuse ray samples from the previous frame during reservoir resampling.");
        }
        changes.configuration |= ImGui::Checkbox("GI output history", &cone.outputHistory);
        ImGui::SetItemTooltip("Stabilize the denoised lighting before scene composition.");
    }
    if (cone.worldRadianceCache)
    {
        changes.configuration |= ImGui::Checkbox("World cache history", &cone.worldCacheReuse);
        ImGui::SetItemTooltip("Keep world-space lighting between frames. Turning this off clears the cache every frame.");
    }
    if (temporalAA)
    {
        Hint("TAA separately accumulates the final image.");
    }
    if (IsPixelMethod(method) && cone.temporal && ImGui::TreeNode("Denoiser details"))
    {
        changes.configuration |= ImGui::Checkbox("Bicubic history", &cone.bicubicHistory);
        changes.configuration |= ImGui::Checkbox("Data-driven anti-lag", &cone.dataDrivenAntiLag);
        changes.configuration |= ImGui::Checkbox("Anti-firefly", &cone.antiFirefly);
        changes.configuration |= ImGui::Checkbox("Extra samples for young receivers", &cone.youngReceiverSamples);
        if (cone.pixelResolutionDivisor != 1)
        {
            changes.configuration |= ImGui::Checkbox("Footprint receivers", &cone.footprintReceivers);
        }
        if (method == GIMethod::PixelCache || method == GIMethod::PixelReSTIRCache || method == GIMethod::PixelGather)
        {
            changes.configuration |= ImGui::Checkbox("Seed new pixels from the world cache", &cone.worldCacheSeed);
            ImGui::SetItemTooltip("Experimental: disoccluded pixels start from their cache cell's indirect light.");
        }
        ImGui::TreePop();
    }
}

void DrawIndirect(rc::VoxelGISettings& cone, GIChanges& changes)
{
    ImGui::SeparatorText("Indirect lighting");
    if (cone.worldRadianceCache && (!cone.perPixelDiffuse || cone.UsesHigherBounces()))
    {
        uint32_t budget = cone.worldCacheBudgetMiB;
        if (ImGui::InputScalar("World cache budget (MiB)", ImGuiDataType_U32, &budget, nullptr, nullptr, "%u",
                               ImGuiInputTextFlags_EnterReturnsTrue))
        {
            cone.worldCacheBudgetMiB = budget;
            changes.probeSettings    = true;
        }
        ImGui::SetItemTooltip("Caps persistent world lighting data. Enter 0 for automatic sizing. "
                              "Smaller tables may lose lighting history as the camera moves.");
    }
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

void DrawShadows(rc::VoxelGISettings& cone, GITracing active, GIChanges& changes)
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
                const char*     reason    = candidate == GIShadows::ShadowMaps ? nullptr
                                          : active == GITracing::Compute       ? "Compute uses shadow maps"
                                          : candidate == GIShadows::RayTracedReuse && active == GITracing::RayQueries
                                              ? "Reuse needs the RT pipeline; every receiver is traced"
                                              : nullptr;
                if (ImGui::Selectable(GetGIShadowsLabel(candidate), candidate == shadows))
                {
                    rc::SetGIShadows(cone, candidate);
                    changes.configuration = true;
                }
                if (reason != nullptr && ImGui::IsItemHovered())
                {
                    ImGui::SetTooltip("%s", reason);
                }
            }
            ImGui::EndCombo();
        }
        if (shadows != GIShadows::ShadowMaps && active == GITracing::Compute)
        {
            ImGui::TextDisabled("Compute uses shadow maps.");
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
        // Probe controls may have newer edits than the renderer's last published frame.
        CopyProbeControls(settings.cone, shown.cone);
        shown.optimal = true;
    }
    return shown;
}

bool DrawGIControls(rc::VoxelGIRuntimeSettings& settings, const GIControlsContext& context)
{
    const rc::VoxelGIRuntimeSettings& effective = context.effective != nullptr ? *context.effective : settings;
    const GITracing                   active    = GetActiveTier(effective);
    const rc::VoxelGIRuntimeSettings  shown     = GetEditableGISettings(settings, effective);
    bool                              changed   = false;
    DrawSelector(settings, shown, active, changed);
    if (!changed)
    {
        GIChanges                  changes;
        rc::VoxelGIRuntimeSettings working = shown;
        DrawMethod(working, active, context, changes);
        DrawCombinations(working.cone, active, context, changes);
        if (working.cone.perPixelDiffuse)
        {
            DrawPerPixelLighting(working.cone, changes);
        }
        else if (context.showLegacyDenoisers)
        {
            DrawLegacyDenoiser(working.cone, changes, context.temporalAA);
        }
        else
        {
            Hint("Select Per-pixel diffuse to configure the denoiser.");
        }
        DrawIndirect(working.cone, changes);
        DrawShadows(working.cone, active, changes);
        if (changes.configuration)
        {
            settings         = working;
            settings.optimal = false;
        }
        else if (changes.content)
        {
            rc::CopyVoxelGIContent(working, settings);
        }
        if (changes.probeSettings)
        {
            CopyProbeControls(working.cone, settings.cone);
        }
        changed = changes.configuration || changes.content || changes.probeSettings;
    }
    return changed;
}

const char* GetGIMethodLabel(GIMethod method)
{
    return kMethodLabels[std::min(static_cast<uint32_t>(method), static_cast<uint32_t>(GIMethod::Count) - 1)];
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
        case GILightingState::Preparing: text = "Preparing GI..."; break;
        case GILightingState::Refining: text = "GI active. Refining lighting..."; break;
        case GILightingState::Ready: text = "GI ready"; break;
        case GILightingState::Unavailable: text = "GI unavailable. Check Rendering for details."; break;
        case GILightingState::Inactive: break;
    }
    return text;
}

} // namespace zen::ui
