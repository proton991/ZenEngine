#include "ZenRender/Scene/Math.h"
#include "Panels/EditorPanels.h"
#include "EditorWidgets.h"
#include "ImGui/LightingBackendControls.h"
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace zen::editor
{
namespace
{
void DrawTextureResidency(EditorController& editor)
{
    if (ImGui::CollapsingHeader("Texture streaming"))
    {
        EditorViewport& viewport = editor.GetViewport();
        ImGui::BeginDisabled(editor.GetLoadState().IsActive());
        ImGui::Checkbox("Stream indexed textures on open", &viewport.streamTexturesOnOpen);
        ImGui::EndDisabled();
        DrawHint("Reopen the scene to switch modes. Leave streaming off to load full detail.");
        int pool = viewport.GetTexturePoolMiB();
        if (ImGui::InputInt(PropertyLabel("Pool (MiB)").c_str(), &pool, 64, 512))
        {
            viewport.SetTexturePoolMiB(pool);
        }
        ImGui::Checkbox("Show residency over scene", &viewport.showTextureResidency);
        const rc::RenderScene*      scene     = viewport.GetRenderScene();
        const rc::TextureStreaming* streaming = scene ? scene->GetTextureStreaming() : nullptr;
        if (streaming)
        {
            const rc::TextureStreamingStats& stats = streaming->GetStats();
            constexpr double                 mib   = 1024.0 * 1024.0;
            ImGui::Text("Material images  %.1f / %.0f MiB", stats.physicalBytes / mib, stats.poolLimitBytes / mib);
            ImGui::Text("Reserved  %.1f MiB   Retiring  %.1f MiB", stats.reservedBytes / mib, stats.retiringBytes / mib);
            ImGui::Text("Missing  %u of %u   Visible  %u", stats.missingDetailImages, stats.trackedImages,
                        stats.missingVisibleImages);
            ImGui::Text("Reads  %u   Stored limit  %.1f MiB", stats.pendingReadJobs, stats.pendingStoredBytes / mib);
            ImGui::Text("Ready to upload  %.1f MiB", stats.pendingUploadBytes / mib);
            ImGui::Text("Promotions  %llu   Demotions  %llu", stats.promotions, stats.demotions);
            ImGui::Text("Pressure evictions  %llu   Failures  %llu", stats.pressureEvictions, stats.failures);
            ImGui::Text("Waiting for detail  %llu frames", stats.timeToDetailFrames);
            ImGui::Text("Longest wait  %llu frames", stats.longestDetailWaitFrames);
            if (stats.pressureCause)
            {
                DrawStatusText(GetEditorPalette().warning, "Over budget. Pinned textures remain available.");
            }
            DrawHint("Level 0 is full resolution. Shared images appear once.");
            if (ImGui::BeginTable("TextureLevels", 4,
                                  ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY | ImGuiTableFlags_Resizable,
                                  ImVec2(0, ImGui::GetTextLineHeightWithSpacing() * 9)))
            {
                ImGui::TableSetupScrollFreeze(0, 1);
                for (const char* title : {"Image", "Wanted", "Resident", "Fallback"})
                {
                    ImGui::TableSetupColumn(title);
                }
                ImGui::TableHeadersRow();
                const HeapVector<rc::TextureStreamingImageStatus>& images = streaming->GetImageStatuses();
                ImGuiListClipper                                   clip;
                clip.Begin(static_cast<int>(images.size()));
                while (clip.Step())
                {
                    for (int i = clip.DisplayStart; i < clip.DisplayEnd; ++i)
                    {
                        const rc::TextureStreamingImageStatus& image = images[i];
                        ImGui::TableNextColumn();
                        ImGui::Text("%u", image.logicalIndex);
                        ImGui::TableNextColumn();
                        ImGui::Text("%u", image.requestedFirstLevel);
                        ImGui::TableNextColumn();
                        const bool missing = image.residentFirstLevel > image.requestedFirstLevel;
                        ImGui::TextColored(missing ? GetEditorPalette().warning : ImGui::GetStyleColorVec4(ImGuiCol_Text), "%u",
                                           image.residentFirstLevel);
                        ImGui::TableNextColumn();
                        ImGui::Text("%u", image.fallbackFirstLevel);
                    }
                }
                ImGui::EndTable();
            }
        }
        else
        {
            ImGui::TextDisabled("%s", scene ? "Full residency or no eligible images" : "No active scene");
        }
    }
}

const char* GetLightTypeName(rc::SceneLightType type)
{
    return type == rc::SceneLightType::ePoint ? "Point" : type == rc::SceneLightType::eSpot ? "Spot" : "Directional";
}

// A light intensity in physical units (EditorController::GetLightUnitScale): candela for point and spot lights, lux
// for directional ones. The slider runs from zero to where GI saturates (EditorController::GetMaxLightIntensity), on
// a logarithmic scale because intensities span several decades, from a 1 cd lamp to over 100000 cd. As in Unreal,
// the range is soft: Ctrl+click can type a larger value, which brightens only the direct light. Values stay at or
// above zero.
bool LightIntensitySlider(const char* label, float& intensity, float maximum, float unitScale, const char* unit)
{
    float      shown   = intensity * unitScale;
    const bool changed = ImGui::SliderFloat(label, &shown, 0.0f, maximum * unitScale, fmt::format("%.5g {}", unit).c_str(),
                                            ImGuiSliderFlags_Logarithmic | ImGuiSliderFlags_NoRoundToFormat);
    if (changed)
    {
        intensity = std::max(shown, 0.0f) / unitScale;
    }
    return changed;
}

const char* GetLightUnitName(rc::SceneLightType type)
{
    return type == rc::SceneLightType::eDirectional ? "lux" : "cd";
}

// How much of the light reaches GI and reflections (rc::SceneLight::indirectIntensity). The slider spans Unreal's
// 0 to 6; Ctrl+click can type a larger value.
bool IndirectIntensitySlider(const char* label, float& indirectIntensity)
{
    const bool changed = ImGui::SliderFloat(label, &indirectIntensity, 0.0f, 6.0f, "%.2f");
    if (changed)
    {
        indirectIntensity = std::max(indirectIntensity, 0.0f);
    }
    return changed;
}

class RenderSettingsPanel final : public EditorPanel
{
public:
    RenderSettingsPanel() : EditorPanel({"RenderSettings", "Rendering", EditorDockArea::Right}) {}

private:
    void Synchronize(EditorContext& context) override
    {
        const EditorSelection& selection = context.editor.GetSelection();
        if (m_selectionRevision != selection.GetRevision())
        {
            // Preserve the saved tab on startup; only a new empty selection reveals Rendering.
            const bool changed  = m_selectionRevision != UINT64_MAX;
            m_selectionRevision = selection.GetRevision();
            if (changed && selection.GetNode().generation == 0 && selection.GetAsset().generation == 0)
            {
                visible = true;
                ImGui::SetNextWindowCollapsed(false);
                ImGui::SetNextWindowFocus();
            }
        }
    }

    void DrawEnvironment(EditorContext& context)
    {
        EditorController& editor = context.editor;

        EditorViewport& viewport = editor.GetViewport();

        if (ImGui::CollapsingHeader("Environment"))
        {
            ImGui::BeginDisabled(!viewport.HasScene() || editor.GetLoadState().IsActive() || editor.IsEnvironmentPending());

            rc::RenderingSettings draft = editor.GetRenderingState().GetDraft();

            EditorEnvironment& settings = draft.environment;

            const std::string label     = EnvironmentTextureLabel(settings.texturePath);

            if (ImGui::BeginCombo(PropertyLabel("Texture").c_str(), label.c_str()))
            {
                if (ImGui::Selectable("Scene / engine default", settings.texturePath.empty()))
                {
                    editor.RequestEnvironmentTexture("");
                }

                for (const EnvironmentTextureItem& item : editor.GetEnvironmentTextures())
                {
                    ImGui::PushID(item.path.c_str());

                    if (ImGui::Selectable(item.label.c_str(), settings.texturePath == item.path))
                    {
                        editor.RequestEnvironmentTexture(item.path);
                    }

                    if (ImGui::IsItemHovered())
                    {
                        ImGui::SetTooltip("%s", item.path.c_str());
                    }

                    ImGui::PopID();
                }

                ImGui::EndCombo();
            }

            if (context.nativeFileDialog && ImGui::Button("Browse..."))
            {
                editor.RequestEnvironmentFileOpen();
            }

            if (context.nativeFileDialog)
            {
                SameLineIfFits(ImGui::CalcTextSize("Refresh list").x + ImGui::GetStyle().FramePadding.x * 2);
            }

            if (ImGui::Button("Refresh list"))
            {
                editor.RefreshEnvironmentTextures();
            }

            if (!context.nativeFileDialog)
            {
                ImGui::SetNextItemWidth(EditorControlWidth(320));

                ImGui::InputTextWithHint("##EnvironmentPath", "HDR / KTX / DDS file path", m_environmentPath,
                                         sizeof(m_environmentPath));

                SameLineIfFits(ImGui::CalcTextSize("Load").x + ImGui::GetStyle().FramePadding.x * 2);

                if (ImGui::Button("Load") && m_environmentPath[0] != '\0')
                {
                    editor.RequestEnvironmentTexture(m_environmentPath);
                }
            }

            bool changed = ImGui::DragFloat(PropertyLabel("Intensity").c_str(), &settings.intensity, 0.05f, 0.0f, 0.0f, "%.2f");

            if (ImGui::Button("Reset environment"))
            {
                const std::string texture = settings.texturePath;

                settings                  = editor.GetRenderingDefaults().environment;

                settings.texturePath      = texture;

                editor.RequestEnvironmentTexture("");

                changed = true;
            }

            changed |=
                ImGui::SliderFloat(PropertyLabel("Rotation").c_str(), &settings.rotationDegrees, -180.0f, 180.0f, "%.0f deg");

            changed |= ImGui::Checkbox("Environment lighting", &settings.lighting);

            if (!settings.lighting
                && std::any_of(draft.lights.begin(), draft.lights.end(),
                               [](const rc::RenderingLight& light) { return light.origin == rc::LightOrigin::eImported; }))
            {
                DrawHint("Off by default: the scene's imported lights replace the environment light.");
            }

            changed |= ImGui::Checkbox("Show skybox", &settings.skybox);

            changed                |= ImGui::Checkbox("Filmic tone mapping", &draft.toneMapping.filmic);
            constexpr float limit  = rc::ToneMappingSettings::MaxExposureEV;
            changed |= ImGui::SliderFloat(PropertyLabel("Display exposure").c_str(), &draft.toneMapping.exposureEV, -limit,
                                          limit, "%+.2f EV", ImGuiSliderFlags_AlwaysClamp);
            changed |= ImGui::SliderFloat(PropertyLabel("Display contrast").c_str(), &draft.toneMapping.contrast, 1.0f,
                                          rc::ToneMappingSettings::MaxContrast, "%.2f", ImGuiSliderFlags_AlwaysClamp);
            DrawHint("+1 EV doubles the light entering the tone curve. Contrast increases separation around middle gray.");

            if (changed)
            {
                editor.StageRenderingSettings(draft);
            }

            ImGui::EndDisabled();

            if (!viewport.HasScene() && !settings.texturePath.empty())
            {
                ImGui::BeginDisabled(editor.GetLoadState().IsActive() || editor.IsEnvironmentPending());

                if (ImGui::Button("Restore scene / engine default"))
                {
                    editor.RequestEnvironmentTexture("");
                }

                ImGui::EndDisabled();
            }

            if (editor.IsEnvironmentPending())
            {
                ImGui::TextUnformatted("Loading environment...");
            }

            if (!editor.GetEnvironmentError().empty())
            {
                DrawStatusText(GetEditorPalette().error, editor.GetEnvironmentError().c_str());
            }

            DrawHint("HDR panorama or floating-point cubemap. Preview settings apply across scenes for this session; "
                     "each scene resets environment lighting.");
        }
    }

    void DrawLights(EditorController& editor)
    {
        if (ImGui::CollapsingHeader("Lighting", ImGuiTreeNodeFlags_DefaultOpen))
        {
            ImGui::BeginDisabled(!editor.GetViewport().HasScene() || editor.GetLoadState().IsActive());

            const char* types[] = {"Directional", "Point", "Spot"};

            ImGui::Combo(PropertyLabel("New type").c_str(), &m_newLightType, types, 3);

            if (ImGui::Button("Add light"))
            {
                editor.AddRenderingLight(static_cast<rc::SceneLightType>(m_newLightType));
            }

            SameLineIfFits(ImGui::CalcTextSize("Sides (6)").x + ImGui::GetStyle().FramePadding.x * 2);

            if (ImGui::Button("Sides (6)"))
            {
                editor.AddBoundsLights(false);
            }

            SameLineIfFits(ImGui::CalcTextSize("Corners (8)").x + ImGui::GetStyle().FramePadding.x * 2);

            if (ImGui::Button("Corners (8)"))
            {
                editor.AddBoundsLights(true);
            }

            if (ImGui::Button("Reset imported lights"))
            {
                editor.ResetRenderingLights();
            }

            SameLineIfFits(ImGui::CalcTextSize("Clear lights").x + ImGui::GetStyle().FramePadding.x * 2);

            rc::RenderingSettings draft = editor.GetRenderingState().GetDraft();

            bool changed                = false;

            if (ImGui::Button("Clear lights"))
            {
                draft.lights.clear();

                changed = true;
            }

            const rc::RenderScene* scene = editor.GetViewport().GetRenderScene();
            if (scene != nullptr && scene->HasLampShades())
            {
                changed |= ImGui::Checkbox("Enable lamp shades in GI", &draft.includeLampShadesInGI);
                ImGui::SetItemTooltip(
                    "Turn off to exclude every detected lamp shade from GI. Turn on to restore each lamp's setting.");
            }

            if (draft.lights.empty())
            {
                ImGui::TextDisabled("No lights");
            }

            const char* origins[] = {"Imported", "Manual", "Side preset", "Corner preset"};

            size_t remove         = draft.lights.size();

            for (size_t index = 0; index < draft.lights.size(); ++index)
            {
                rc::RenderingLight& entry = draft.lights[index];

                ImGui::PushID(static_cast<int>(entry.id));

                // The visible title follows type and state; the ID keeps the node open while they change.
                const std::string label =
                    fmt::format("{} {} | {}{}###Light", GetLightTypeName(entry.light.type), entry.id,
                                origins[static_cast<int>(entry.origin)], entry.light.enabled ? "" : " | off");

                if (ImGui::TreeNode(label.c_str()))
                {
                    rc::SceneLight& light  = entry.light;

                    int type               = static_cast<int>(light.type);

                    changed               |= ImGui::Checkbox("Enabled", &light.enabled);

                    changed               |= ImGui::Combo(PropertyLabel("Type").c_str(), &type, types, 3);

                    light.type             = static_cast<rc::SceneLightType>(type);

                    changed |= ImGui::ColorEdit3(PropertyLabel("Color").c_str(), &light.color.x, ImGuiColorEditFlags_Float);

                    changed |= LightIntensitySlider(PropertyLabel("Intensity").c_str(), light.intensity,
                                                    editor.GetMaxLightIntensity(light.type),
                                                    editor.GetLightUnitScale(light.type), GetLightUnitName(light.type));

                    changed |= IndirectIntensitySlider(PropertyLabel("Indirect intensity").c_str(), light.indirectIntensity);

                    if (light.type != rc::SceneLightType::eDirectional)
                    {
                        changed |= ImGui::DragFloat3(PropertyLabel("Position").c_str(), &light.position.x, 0.01f);

                        changed |= ImGui::DragFloat(PropertyLabel("Range").c_str(), &light.range, 0.01f);
                    }

                    if (light.type != rc::SceneLightType::ePoint)
                    {
                        changed |= ImGui::DragFloat3(PropertyLabel("Direction").c_str(), &light.direction.x, 0.01f);
                    }

                    if (light.type == rc::SceneLightType::eSpot)
                    {
                        changed |= ImGui::DragFloat(PropertyLabel("Inner angle").c_str(), &light.innerAngleDegrees, 0.1f);

                        changed |= ImGui::DragFloat(PropertyLabel("Outer angle").c_str(), &light.outerAngleDegrees, 0.1f);
                    }

                    changed |= ImGui::Checkbox("Casts shadows (GI path)", &light.castsShadows);
                    if (entry.origin == rc::LightOrigin::eImported && light.type != rc::SceneLightType::eDirectional)
                    {
                        const std::string* shade = editor.GetLightEnclosureMaterialName(entry.id);
                        if (shade != nullptr)
                        {
                            ImGui::BeginDisabled(!draft.includeLampShadesInGI);
                            changed |= ImGui::Checkbox("Include lamp shade in GI", &light.includeEnclosureInGI);
                            ImGui::SetItemTooltip("GI visibility of this fixture's %s material.",
                                                  shade->empty() ? "enclosure" : shade->c_str());
                            ImGui::EndDisabled();
                        }
                    }
                    changed |= ImGui::Checkbox("Movable", &light.movable);

                    if (ImGui::Button("Remove"))
                    {
                        remove = index;
                    }

                    ImGui::TreePop();
                }

                ImGui::PopID();
            }

            if (remove < draft.lights.size())
            {
                draft.lights.erase(draft.lights.begin() + remove);

                changed = true;
            }

            changed |= ImGui::Checkbox("Light markers", &draft.lightMarkers);

            changed |= ImGui::DragFloat(PropertyLabel("Marker size").c_str(), &draft.lightMarkerSize, 0.001f);

            DrawHint("Enable Move lights in the Scene toolbar to drag point and spot lights in the viewport.");

            ImGui::SeparatorText("Light ball - GI test");

            changed     |= ImGui::Checkbox("Light ball", &draft.cameraLight.enabled);

            bool follow  = draft.cameraLight.followCamera;

            if (ImGui::Checkbox("Follow camera", &follow))
            {
                Vec3 origin;

                Vec3 direction;

                editor.GetCamera().MakeRay(Vec2(0.5f), origin, direction);

                draft.cameraLight.position =
                    rc::CameraLightPosition(draft.cameraLight, editor.GetCamera().GetCamera().GetPos(), direction);

                draft.cameraLight.followCamera = follow;

                changed                        = true;
            }

            if (follow)
            {
                changed |= ImGui::DragFloat(PropertyLabel("Hold distance").c_str(), &draft.cameraLight.followDistance, 0.001f,
                                            0, 0, "%.3f");
            }
            else
            {
                changed |= ImGui::DragFloat3(PropertyLabel("Ball position").c_str(), &draft.cameraLight.position.x, 0.001f, 0,
                                             0, "%.3f");
            }

            changed |=
                ImGui::ColorEdit3(PropertyLabel("Ball color").c_str(), &draft.cameraLight.color.x, ImGuiColorEditFlags_Float);

            changed |= LightIntensitySlider(PropertyLabel("Ball intensity").c_str(), draft.cameraLight.intensity,
                                            editor.GetMaxLightIntensity(rc::SceneLightType::ePoint),
                                            editor.GetLightUnitScale(rc::SceneLightType::ePoint),
                                            GetLightUnitName(rc::SceneLightType::ePoint));

            changed |= ImGui::DragFloat(PropertyLabel("Light range").c_str(), &draft.cameraLight.range, 0.001f, 0, 0, "%.3f");

            changed |= ImGui::DragFloat(PropertyLabel("Ball radius").c_str(), &draft.cameraLight.radius, 0.0001f, 0, 0, "%.4f");

            if (ImGui::Button("Reset light ball"))
            {
                draft.cameraLight = editor.GetRenderingDefaults().cameraLight;

                changed           = true;
            }

            DrawHint(
                "Disable Follow camera to hold the ball in place. Range, radius and distance use normalized scene units (scene span = 1). Range and hold distance must exceed the radius.");

            DrawHint(
                "Lights nearby surfaces in every direction. Enable GI and Analytic lights under Diffuse light sources for bounce light. Mesh shadows include the ball; moving it updates shadows and GI radiance.");

            if (changed)
            {
                editor.StageRenderingSettings(draft);
            }

            ImGui::EndDisabled();
        }
    }

    void DrawTransparency(EditorController& editor)
    {
        if (ImGui::CollapsingHeader("Transparency"))
        {
            ImGui::BeginDisabled(!editor.GetViewport().HasScene() || editor.GetLoadState().IsActive());
            rc::RenderingSettings draft   = editor.GetRenderingState().GetDraft();
            const char*           modes[] = {"Automatic", "Disabled", "Force"};
            int                   mode    = static_cast<int>(draft.transparency.coreMode);
            bool                  changed = ImGui::Combo(PropertyLabel("Opaque core").c_str(), &mode, modes, 3);
            draft.transparency.coreMode   = static_cast<rc::TransparencyCoreMode>(mode);
            changed |=
                ImGui::SliderFloat(PropertyLabel("Core cutoff").c_str(), &draft.transparency.coreCutoff, 0.5f, 1.0f, "%.3f");
            DrawHint(
                "Automatic uses known opacity statistics across accessible mips. Force also splits partial-alpha textures; lighting can change.");
            if (changed)
            {
                editor.StageRenderingSettings(draft);
            }
            ImGui::EndDisabled();
        }
    }

    void DrawMaterials(EditorController& editor)
    {
        if (ImGui::CollapsingHeader("Materials"))
        {
            ImGui::BeginDisabled(!editor.GetViewport().HasScene() || editor.GetLoadState().IsActive());
            rc::RenderingSettings draft   = editor.GetRenderingState().GetDraft();
            bool                  changed = ImGui::Checkbox("Normal maps", &draft.normalMaps);
            DrawHint(
                "Applies live and restarts GI history. Per-pixel ReSTIR GI always shades its diffuse-ray hits without normal maps.");
            changed |= ImGui::Checkbox("Anisotropic filtering", &draft.anisotropicFiltering);
            DrawHint("Uses up to 16x filtering for mipmapped materials at oblique angles where supported.");
            if (changed)
            {
                editor.StageRenderingSettings(draft);
            }
            ImGui::EndDisabled();
        }
    }

    // Writes the panel's GI options into Data/engine.cfg, which the editor reads at startup.
    void SaveGIDefaults(const rc::RenderingSettings& draft)
    {
        const bool        enabled = draft.algorithm == rc::RenderAlgorithm::eVoxelGI;
        std::string       text;
        std::ifstream     input(std::filesystem::u8path(ZEN_CONFIG_PATH), std::ios::binary);
        std::stringstream contents;
        contents << input.rdbuf();
        text = rc::UpdateGIConfigText(contents.str(), draft.gi, enabled);
        input.close();
        std::ofstream output(std::filesystem::u8path(ZEN_CONFIG_PATH), std::ios::binary | std::ios::trunc);
        output << text;
        m_giSaveStatus = output.good() ? "Saved to Data/engine.cfg." : "Data/engine.cfg could not be written.";
    }

    void DrawGIExport(const rc::RenderingSettings& draft)
    {
        const bool enabled = draft.algorithm == rc::RenderAlgorithm::eVoxelGI;
        if (ImGui::SmallButton("Copy engine.cfg lines"))
        {
            ImGui::SetClipboardText(rc::FormatGIConfig(draft.gi, enabled).c_str());
        }
        ImGui::SetItemTooltip("The voxel_gi_* lines for Data/engine.cfg or a file for ZenApp --gi-config.");
        ImGui::SameLine();
        if (ImGui::SmallButton("Copy ZenApp arguments"))
        {
            ImGui::SetClipboardText(rc::FormatGIArguments(draft.gi, enabled).c_str());
        }
        ImGui::SetItemTooltip("The same options as ZenApp --gi-* arguments.");
        if (ImGui::SmallButton("Save as startup defaults"))
        {
            SaveGIDefaults(draft);
        }
        ImGui::SetItemTooltip("Replaces the GI options in Data/engine.cfg; other lines are kept.");
        if (!m_giSaveStatus.empty())
        {
            ImGui::SameLine();
            ImGui::TextDisabled("%s", m_giSaveStatus.c_str());
        }
    }

    void DrawGI(EditorController& editor, const EditorRenderSnapshot& snapshot)
    {
        if (ImGui::CollapsingHeader("GI settings", ImGuiTreeNodeFlags_DefaultOpen))
        {
            rc::RenderingSettings       draft    = editor.GetRenderingState().GetDraft();
            rc::VoxelGIRuntimeSettings& settings = draft.gi;
            bool                        enabled  = draft.algorithm == rc::RenderAlgorithm::eVoxelGI;
            bool                        changed  = ImGui::Checkbox("Enable GI", &enabled);
            if (changed)
            {
                draft.algorithm    = enabled ? rc::RenderAlgorithm::eVoxelGI : rc::RenderAlgorithm::ePBR;
                draft.debug.output = rc::DebugOutput::eFinal;
            }

            bool temporalAA = snapshot.temporalAA;
            if (ImGui::Checkbox("Temporal anti-aliasing (TAA)", &temporalAA))
            {
                editor.GetViewport().SetTemporalAAEnabled(temporalAA);
            }
            ImGui::SetItemTooltip("Accumulate final scene color independently of GI and denoising.");
            if (temporalAA && snapshot.temporalAA && !snapshot.temporalAAResolved)
            {
                DrawHint("TAA is paused for this view.");
            }

            ImGui::BeginDisabled(!enabled);
            ui::GIControlsContext context;
            context.effective             = &snapshot.effectiveSettings;
            context.hardwareReady        = snapshot.hardwareQueries;
            context.reason               = snapshot.rayQueryReason.c_str();
            context.rayQueries           = snapshot.rayQueriesSupported;
            context.rayTracingPipeline   = snapshot.rayTracingPipelineSupported;
            changed                     |= ui::DrawGIControls(settings, context);
            const rc::VoxelGIRuntimeSettings& shown =
                rc::IsOptimalVoxelGIConfiguration(settings) ? snapshot.effectiveSettings : settings;
            if (settings.cone.shadows && !shown.cone.UsesRayShadows(snapshot.hardwareQueries))
            {
                int size = static_cast<int>(settings.shadowMapResolution);
                if (ImGui::SliderInt("Shadow map size", &size, 128, 2048))
                {
                    if (rc::IsOptimalVoxelGIConfiguration(settings))
                    {
                        // A custom configuration starts from the resolved one, like the other controls.
                        settings         = ui::GetEditableGISettings(settings, snapshot.effectiveSettings);
                        settings.optimal = false;
                    }
                    settings.shadowMapResolution = static_cast<uint32_t>(size);
                    changed                      = true;
                }
            }
            if (ImGui::TreeNode("Diagnostics"))
            {
                bool gpuTimings = snapshot.gpuTimingsEnabled;
                if (ImGui::Checkbox("Measure GI GPU passes", &gpuTimings))
                {
                    editor.GetViewport().SetGPUTimingsEnabled(gpuTimings);
                }
                if (snapshot.gpuTimingsEnabled)
                {
                    ImGui::TextDisabled("Last completed sample; intervals include barriers and may overlap.");
                    for (const rc::RDGNodeMetrics& pass : snapshot.giPassTimings)
                    {
                        if (pass.gpuStatus == RHIGPUTimingStatus::eAvailable)
                        {
                            ImGui::Text("%s: %.3f ms", pass.name.CStr(), pass.gpuUs / 1000.0);
                        }
                        else
                        {
                            ImGui::TextDisabled("%s: %s", pass.name.CStr(), RHIGPUTimingStatusName(pass.gpuStatus));
                        }
                    }
                    if (snapshot.giPassTimings.empty())
                    {
                        ImGui::TextDisabled("Waiting for a completed GI sample.");
                    }
                }

                ImGui::TreePop();
            }
            ImGui::EndDisabled();
            DrawGIExport(draft);
            if (changed)
            {
                m_giSaveStatus.clear();
                editor.StageRenderingSettings(draft);
            }
        }
    }

    void DrawDebug(EditorController& editor, const EditorRenderSnapshot& snapshot)
    {
        if (ImGui::CollapsingHeader("Debug output"))
        {
            rc::RenderingSettings draft = editor.GetRenderingState().GetDraft();

            rc::DebugSelection& debug   = draft.debug;

            int output                  = static_cast<int>(debug.output);

            const char* outputs[]       = {"Final",  "Depth",         "Albedo",          "Normal (world)",
                                           "Shadow", "GI raw signal", "GI output signal"};
            bool        changed = ImGui::Combo(PropertyLabel("Output").c_str(), &output, outputs, IM_ARRAYSIZE(outputs));

            if (changed)
            {
                debug.output  = static_cast<rc::DebugOutput>(output);

                debug.minimum = 0.0f;

                debug.maximum = debug.output == rc::DebugOutput::eDepth && debug.linearDepth ? 10.0f : 1.0f;


                if (debug.lightId == 0 && !draft.lights.empty())
                {
                    debug.lightId = draft.lights.front().id;
                }
            }

            if (debug.output == rc::DebugOutput::eGIRawSky || debug.output == rc::DebugOutput::eGIReconstructedSky)
            {
                const char* signals[]  = {"Sky", "Reflection", "Bounce"};
                int         signal     = static_cast<int>(std::min(debug.face, 2u));
                changed               |= ImGui::Combo(PropertyLabel("GI signal").c_str(), &signal, signals, 3);
                debug.face             = static_cast<uint32_t>(signal);
            }
            if (debug.output == rc::DebugOutput::eDepth)
            {
                if (ImGui::Checkbox("Linear view distance", &debug.linearDepth))
                {
                    debug.maximum = debug.linearDepth ? 10.0f : 1.0f;

                    changed       = true;
                }
            }

            if (debug.output == rc::DebugOutput::eShadow)
            {
                const std::string selected = debug.lightId == 0 ? "Select light" : std::to_string(debug.lightId);

                if (ImGui::BeginCombo(PropertyLabel("Shadow light").c_str(), selected.c_str()))
                {
                    for (const rc::RenderingLight& light : draft.lights)
                    {
                        if (light.light.enabled && light.light.castsShadows && light.light.intensity > 0.0f)
                        {
                            const std::string label = std::to_string(light.id);

                            if (ImGui::Selectable(label.c_str(), light.id == debug.lightId))
                            {
                                debug.lightId = light.id;

                                debug.face    = 0;

                                changed       = true;
                            }
                        }
                    }

                    ImGui::EndCombo();
                }

                bool point = false;

                for (const rc::RenderingLight& light : draft.lights)
                {
                    point |= light.id == debug.lightId && light.light.type == rc::SceneLightType::ePoint;
                }

                if (point)
                {
                    int face             = static_cast<int>(debug.face);

                    const char* faces[]  = {"+X", "-X", "+Y", "-Y", "+Z", "-Z"};

                    changed             |= ImGui::Combo(PropertyLabel("Face").c_str(), &face, faces, 6);

                    debug.face           = static_cast<uint32_t>(face);
                }
                else if (debug.face != 0)
                {
                    debug.face = 0;

                    changed    = true;
                }
            }

            if (debug.output == rc::DebugOutput::eDepth || debug.output == rc::DebugOutput::eShadow)
            {
                changed |= ImGui::DragFloat(PropertyLabel("Range minimum").c_str(), &debug.minimum, 0.001f);

                changed |= ImGui::DragFloat(PropertyLabel("Range maximum").c_str(), &debug.maximum, 0.001f);
            }

            if (changed)
            {
                editor.StageRenderingSettings(draft);
            }

            if (snapshot.debug.available)
            {
                ImGui::Text("Source: %u x %u x %u", snapshot.debug.width, snapshot.debug.height, snapshot.debug.depth);

                ImGui::TextWrapped("%s", snapshot.debug.interpretation.c_str());
            }
            else
            {
                DrawStatusText(GetEditorPalette().warning, ("Unavailable: " + snapshot.debug.reason).c_str());
            }
        }
    }

    void DrawSettings(EditorContext& context)
    {
        if (ImGui::CollapsingHeader("Run settings"))
        {
            runtime::RuntimeWindowSettings& run = context.editor.GetRunSettings();
            ImGui::Checkbox("Start fullscreen", &run.fullscreen);
            ImGui::Checkbox("Match play window", &run.followWindow);
            ImGui::BeginDisabled(run.followWindow);
            int extent[2] = {static_cast<int>(run.renderWidth), static_cast<int>(run.renderHeight)};
            if (ImGui::InputInt2("Render size", extent))
            {
                run.renderWidth  = static_cast<uint32_t>(std::clamp(extent[0], 1, 8192));
                run.renderHeight = static_cast<uint32_t>(std::clamp(extent[1], 1, 8192));
            }
            ImGui::EndDisabled();
            ImGui::Checkbox("Play VSync", &run.vsync);
        }
        EditorController& editor = context.editor;

        // The file name fits a docked panel; the tooltip shows the full path.
        const std::string& scenePath = editor.GetRenderingState().GetDraft().scenePath;

        ImGui::TextDisabled("Scene");

        ImGui::SameLine();

        ImGui::TextUnformatted(scenePath.empty() ? "None" : PathToUtf8(std::filesystem::u8path(scenePath).filename()).c_str());

        if (!scenePath.empty() && ImGui::IsItemHovered())
        {
            ImGui::SetTooltip("%s", scenePath.c_str());
        }

        if (ImGui::Button("Open scene..."))
        {
            editor.GetActions().Execute(actions::Open);
        }

        SameLineIfFits(ImGui::CalcTextSize("Reset setup").x + ImGui::GetStyle().FramePadding.x * 2);

        ImGui::BeginDisabled(editor.IsEnvironmentPending() || editor.GetLoadState().IsActive());

        if (ImGui::Button("Reset setup"))
        {
            editor.ResetRenderingSetup();
        }

        ImGui::EndDisabled();

        int projection            = editor.GetCamera().IsOrthographic() ? 1 : 0;

        const char* projections[] = {"Perspective", "Orthographic"};

        if (ImGui::Combo(PropertyLabel("View projection").c_str(), &projection, projections, 2))
        {
            editor.GetCamera().SetOrthographic(projection == 1);
        }

        const EditorRenderingState& state    = editor.GetRenderingState();

        const EditorRenderSnapshot& snapshot = GetRenderSnapshot(context);

        if (snapshot.debug.output == rc::DebugOutput::eFinal || snapshot.debug.output == rc::DebugOutput::eDepth)
        {
            ImGui::TextDisabled("Effective algorithm: %s", GetRenderAlgorithmName(snapshot.status.effective));
        }
        else
        {
            ImGui::TextDisabled("Inspecting diagnostic output");
        }

        if (!state.GetError().empty())
        {
            DrawStatusText(GetEditorPalette().error, state.GetError().c_str());
        }

        // Problems stay above the sections, where they are seen without scrolling.
        if (snapshot.requestedMode != snapshot.renderedMode)
        {
            DrawStatusText(GetEditorPalette().warning, ("PBR fallback: " + snapshot.status.fallbackReason).c_str());

            if (ImGui::Button("Retry settings"))
            {
                editor.StageRenderingSettings(editor.GetRenderingState().GetDraft(), true);
            }

            SameLineIfFits(ImGui::CalcTextSize("Restore last working setup").x + ImGui::GetStyle().FramePadding.x * 2);

            ImGui::BeginDisabled(!editor.CanRestoreRenderingSettings());

            if (ImGui::Button("Restore last working setup"))
            {
                editor.RestoreRenderingSettings();
            }

            ImGui::EndDisabled();
        }

        ImGui::Spacing();

        DrawGI(editor, snapshot);

        DrawLights(editor);

        DrawEnvironment(context);

        DrawTransparency(editor);

        DrawMaterials(editor);

        DrawTextureResidency(editor);

        DrawDebug(editor, snapshot);

        if (ImGui::CollapsingHeader("Viewer info"))
        {
            const rc::RenderView& view = context.editor.GetViewport().GetRenderView();

            ImGui::Text("Scene target: %u x %u", view.width, view.height);

            ImGui::TextUnformatted("SDR | single sample | independent editor camera");

            DrawHint(
                "Surface picking includes opaque and alpha-masked triangles. Blended/transmissive surfaces, points and lines are excluded. Animations are frozen.");
        }
    }

    void DrawContents(EditorContext& context) override
    {
        const ImGuiStyle& style = ImGui::GetStyle();

        const float buttonsWidth =
            ImGui::CalcTextSize("Apply").x + ImGui::CalcTextSize("Revert").x + 4 * style.FramePadding.x + style.ItemSpacing.x;

        const float buttonRows = ImGui::GetContentRegionAvail().x >= buttonsWidth ? 1.0f : 2.0f;

        // Reserve the same footer height for pending and applied states, including wrapped buttons.
        const float footerHeight   = ImGui::GetTextLineHeightWithSpacing() + buttonRows * ImGui::GetFrameHeightWithSpacing()
                                   + 2 * style.ItemSpacing.y + 1;

        const float settingsHeight = std::max(1.0f, ImGui::GetContentRegionAvail().y - footerHeight);

        if (ImGui::BeginChild("RenderingSettingsScroll", ImVec2(0, settingsHeight), ImGuiChildFlags_None,
                              ImGuiWindowFlags_NoBackground))
        {
            DrawSettings(context);
        }

        ImGui::EndChild();

        ImGui::Separator();

        EditorController& editor          = context.editor;

        const EditorRenderingState& state = editor.GetRenderingState();

        // The status bar reports the same status, so both always agree. Live edits apply on
        // the next frame and report Applied, so text and buttons stay steady during drags.
        const EditorRenderingApplyStatus status = state.GetApplyStatus();

        const bool attention                    = status != EditorRenderingApplyStatus::Applied;

        ImGui::TextColored(attention ? GetEditorPalette().warning : style.Colors[ImGuiCol_TextDisabled], "%s",
                           status == EditorRenderingApplyStatus::Failed          ? "Rendering settings error"
                           : status == EditorRenderingApplyStatus::AwaitingApply ? "Resource changes pending Apply"
                                                                                 : "All changes applied");

        if (ImGui::IsItemHovered())
        {
            const std::string error = state.GetError().empty() ? "" : state.GetError() + "\n";

            ImGui::SetTooltip("%sRevision %llu, applied %llu", error.c_str(),
                              static_cast<unsigned long long>(state.GetRevision()),
                              static_cast<unsigned long long>(state.GetAppliedRevision()));
        }

        // Apply stays available after a failed application so pending changes can be retried.
        ImGui::BeginDisabled(!state.IsPending() || status == EditorRenderingApplyStatus::Applied);

        if (ImGui::Button("Apply"))
        {
            editor.StageRenderingSettings(state.GetDraft(), true);
        }

        ImGui::EndDisabled();

        SameLineIfFits(ImGui::CalcTextSize("Revert").x + style.FramePadding.x * 2);

        ImGui::BeginDisabled(!attention);

        if (ImGui::Button("Revert"))
        {
            editor.RevertRenderingSettings();
        }

        ImGui::EndDisabled();
    }

    uint64_t m_selectionRevision{UINT64_MAX};

    int m_newLightType{1};

    char m_environmentPath[4096]{};

    std::string m_giSaveStatus;
};
} // namespace

UniquePtr<EditorPanel> CreateRenderSettingsPanel()
{
    return MakeUnique<RenderSettingsPanel>();
}
} // namespace zen::editor
