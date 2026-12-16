#include "Utils/Errors.h"
#include "AssetTools/SceneTools.h"
#include "Editor/ImGui/EditorWorkspace.h"
#include "EditorShortcuts.h"
#include "EditorWidgets.h"
#include "SceneLoadingDialog.h"
#include "Editor/ImGui/EditorContext.h"
#include "Editor/ImGui/EditorTheme.h"
#include "Editor/Model/EditorText.h"
#include "Platform/BuildInfo.h"
#include "imgui.h"
#include <algorithm>
#include <fstream>
#include <sstream>

namespace zen::editor
{
namespace
{
constexpr const char* kLayoutFile = "imgui-layout-v2.ini";

bool DrawWindowButton(const char* label, EditorWindowAction action, bool maximized, ImVec2 position, ImVec2 size)
{
    ImGui::SetCursorScreenPos(position);

    const bool pressed = ImGui::InvisibleButton(label, size);

    ImDrawList& draw   = *ImGui::GetWindowDrawList();

    const ImVec2 end(position.x + size.x, position.y + size.y);

    if (ImGui::IsItemHovered())
    {
        const EditorPalette& palette = GetEditorPalette();

        draw.AddRectFilled(position, end,
                           action == EditorWindowAction::Close ? palette.closeButtonHover : palette.windowButtonHover);
    }

    const float scale = EditorScale();

    const ImVec2 center(position.x + size.x * 0.5f, position.y + size.y * 0.5f);

    const float half   = 5 * scale;

    const float stroke = std::max(1.0f, scale);

    const ImU32 color  = ImGui::GetColorU32(ImGuiCol_Text);

    if (action == EditorWindowAction::Minimize)
    {
        draw.AddLine(ImVec2(center.x - half, center.y), ImVec2(center.x + half, center.y), color, stroke);
    }
    else if (action == EditorWindowAction::Close)
    {
        draw.AddLine(ImVec2(center.x - half, center.y - half), ImVec2(center.x + half, center.y + half), color, stroke);

        draw.AddLine(ImVec2(center.x - half, center.y + half), ImVec2(center.x + half, center.y - half), color, stroke);
    }
    else
    {
        const float offset = maximized ? 2 * scale : 0;

        if (maximized)
        {
            draw.AddLine(ImVec2(center.x - half + offset, center.y - half), ImVec2(center.x + half, center.y - half), color,
                         stroke);

            draw.AddLine(ImVec2(center.x + half, center.y - half), ImVec2(center.x + half, center.y + half - offset), color,
                         stroke);
        }

        draw.AddRect(ImVec2(center.x - half, center.y - half + offset), ImVec2(center.x + half - offset, center.y + half),
                     color, 0, ImDrawFlags_None, stroke);
    }

    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal))
    {
        ImGui::SetTooltip("%s", label);
    }

    return pressed;
}

EditorMenuItem MakeActionMenuItem(const EditorActions& registry, const char* id, bool blocked)
{
    EditorMenuItem item;

    item.id = id;

    if (const EditorAction* action = registry.Find(id))
    {
        item.label    = action->label;

        item.shortcut = action->shortcut;

        item.tooltip  = action->disabledReason;
    }

    item.enabled = !blocked && registry.IsEnabled(id);

    return item;
}

void DrawActionMenuItem(EditorActions& registry, const char* id)
{
    const EditorAction* action = registry.Find(id);

    if (action != nullptr)
    {
        const bool enabled         = registry.IsEnabled(id);

        const std::string shortcut = FormatShortcut(action->shortcut);

        if (ImGui::MenuItem(action->label.c_str(), shortcut.empty() ? nullptr : shortcut.c_str(), false, enabled))
        {
            registry.Execute(id);
        }

        if (!enabled && !action->disabledReason.empty() && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        {
            ImGui::SetTooltip("%s", action->disabledReason.c_str());
        }
    }
}

// Toolbar buttons show only their icon unless labeled; the tooltip names the action,
// its shortcut and, while disabled, the reason.
void DrawActionButton(EditorActions& registry, const char* id, EditorIcon icon, bool labeled = false)
{
    const EditorAction* action = registry.Find(id);

    if (action != nullptr)
    {
        const bool enabled        = registry.IsEnabled(id);

        const std::string tooltip = FormatActionTooltip(*action, enabled);

        const bool clicked = labeled ? EditorToolButton(GetActionCaption(*action).c_str(), icon, enabled, tooltip.c_str())
                                     : EditorIconButton(id, icon, enabled, tooltip.c_str());

        if (clicked)
        {
            registry.Execute(id);
        }
    }
}

constexpr int kBarStyleCount = 3;

// Square, edge-to-edge bars; the minimum window size would otherwise make the status
// bar taller than its line of text.
void PushBarStyle(ImVec2 padding)
{
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, padding);

    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);

    ImGui::PushStyleVar(ImGuiStyleVar_WindowMinSize, ImVec2(1, 1));
}

float ToolbarButtonsWidth(int buttons)
{
    return float(buttons) * ImGui::GetFrameHeight() + float(buttons - 1) * ImGui::GetStyle().ItemSpacing.x;
}
} // namespace

EditorWorkspace::EditorWorkspace(std::filesystem::path settingsDirectory) :
    m_panels(CreateEditorPanels()), m_settings(std::move(settingsDirectory))
{}

void EditorWorkspace::Initialize(EditorContext& context)
{
    const HashMap<std::string, bool>& saved = context.editor.GetPreferences().panels;

    for (const UniquePtr<EditorPanel>& panel : m_panels)
    {
        const HashMap<std::string, bool>::const_iterator found = saved.find(panel->GetDesc().id);

        panel->visible = found != saved.end() ? found->second : panel->GetDesc().visibleByDefault;
    }

    context.editor.GetActions().Register({actions::ResetLayout, "Reset Layout", {}, "", nullptr, [this]() { ResetLayout(); }});
    context.editor.GetActions().Register(
        {actions::Preprocess, "Preprocess Models...", {}, "", nullptr, [this]() { SetPanelVisible("Preprocess", true); }});

    std::error_code error;

    const std::filesystem::path layout = m_settings / kLayoutFile;

    bool restored                      = false;

    if (std::filesystem::is_regular_file(layout, error) && std::filesystem::file_size(layout, error) < 1024 * 1024)
    {
        std::ifstream file(layout);

        std::ostringstream text;

        text << file.rdbuf();

        const std::string data = text.str();

        restored = data.find("[Docking][Data]") != std::string::npos && data.find("DockSpace") != std::string::npos;

        if (restored)
        {
            ImGui::LoadIniSettingsFromMemory(data.c_str(), data.size());
        }
    }

    m_resetLayout = !restored;

    m_menuBar.Initialize();

    UpdateNativeMenus(context);
}

void EditorWorkspace::Save(EditorContext& context)
{
    std::error_code error;

    std::filesystem::create_directories(m_settings, error);

    size_t size        = 0;

    const char* layout = ImGui::SaveIniSettingsToMemory(&size);

    std::ofstream layoutFile(m_settings / kLayoutFile, std::ios::binary);

    layoutFile.write(layout, static_cast<std::streamsize>(size));

    if (!layoutFile)
    {
        LOGW("Could not save the editor layout");
    }

    for (const UniquePtr<EditorPanel>& panel : m_panels)
    {
        context.editor.GetPreferences().panels[panel->GetDesc().id] = panel->visible;
    }
}

void EditorWorkspace::SetPanelVisible(const char* id, bool visible)
{
    for (const UniquePtr<EditorPanel>& panel : m_panels)
    {
        if (std::string(panel->GetDesc().id) == id)
        {
            panel->visible = visible;
        }
    }
}

void EditorWorkspace::ResetLayout()
{
    m_resetLayout = true;

    for (const UniquePtr<EditorPanel>& panel : m_panels)
    {
        panel->visible = panel->GetDesc().visibleByDefault;
    }
}

void EditorWorkspace::HandleShortcuts(EditorContext& context)
{
    // AppKit consumes the native menu's modified shortcuts during event polling.
    // Keep plain scene keys in ImGui, where text and widget focus can block them.
    HandleActionShortcuts(context.editor.GetActions(), EditorShortcutScope::Global, context.focused, m_menuBar.IsEnabled());
}

void EditorWorkspace::ProcessMenuCommands(EditorContext& context)
{
    std::string command;

    while (m_menuBar.TakeCommand(command))
    {
        if (command != actions::Exit && ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel))
        {
            continue;
        }

        if (command.starts_with("panel:"))
        {
            for (const UniquePtr<EditorPanel>& panel : m_panels)
            {
                if (command.substr(6) == panel->GetDesc().id)
                {
                    panel->visible = !panel->visible;
                }
            }
        }
        else if (command.starts_with("recent:"))
        {
            if (context.editor.GetActions().IsEnabled(actions::Open))
            {
                context.editor.RequestLoad(command.substr(7));
            }
        }
        else if (command == "recent.clear")
        {
            context.editor.GetPreferences().recentFiles.Clear();
        }
        else
        {
            // Enabled state may have changed since AppKit displayed the item.
            context.editor.GetActions().Execute(command);
        }
    }

    UpdateNativeMenus(context);
}

void EditorWorkspace::UpdateNativeMenus(EditorContext& context)
{
    if (m_menuBar.IsEnabled())
    {
        EditorActions& registry = context.editor.GetActions();

        const bool blocked      = ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel);

        EditorMenuItem separator;

        separator.separator = true;

        EditorMenuItem recent;

        recent.label = "Open Recent";

        recent.enabled =
            !blocked && registry.IsEnabled(actions::Open) && !context.editor.GetPreferences().recentFiles.Get().empty();

        for (const std::string& file : context.editor.GetPreferences().recentFiles.Get())
        {
            const std::filesystem::path path = std::filesystem::u8path(file);

            std::error_code error;

            const bool exists = std::filesystem::is_regular_file(path, error);

            EditorMenuItem item;

            item.id      = "recent:" + file;

            item.label   = PathToUtf8(path.filename()) + " — " + PathToUtf8(path.parent_path());

            item.tooltip = file + (exists ? "" : "\nFile not found");

            item.enabled = !blocked && exists && registry.IsEnabled(actions::Open);

            recent.children.push_back(std::move(item));
        }

        recent.children.push_back(separator);

        EditorMenuItem clear;

        clear.id      = "recent.clear";

        clear.label   = "Clear Recent";

        clear.enabled = !blocked;

        recent.children.push_back(std::move(clear));

        EditorMenuItem file;

        file.label    = "File";

        file.children = {MakeActionMenuItem(registry, actions::Open, blocked), std::move(recent), separator,
                         MakeActionMenuItem(registry, actions::Save, blocked),
                         MakeActionMenuItem(registry, actions::Preprocess, blocked)};

        EditorMenuItem edit;

        edit.label    = "Edit";

        edit.children = {MakeActionMenuItem(registry, actions::Undo, blocked),
                         MakeActionMenuItem(registry, actions::Redo, blocked)};

        EditorMenuItem panels;

        panels.label = "Panels";

        for (const UniquePtr<EditorPanel>& panel : m_panels)
        {
            EditorMenuItem item;

            item.id      = "panel:" + std::string(panel->GetDesc().id);

            item.label   = panel->GetDesc().title;

            item.checked = panel->visible;

            item.enabled = !blocked;

            panels.children.push_back(std::move(item));
        }

        EditorMenuItem view;

        view.label    = "View";

        view.children = {std::move(panels), MakeActionMenuItem(registry, actions::ShowRenderGraph, blocked),
                         MakeActionMenuItem(registry, actions::ResetLayout, blocked)};

        EditorMenuItem scene;

        scene.label    = "Scene";

        scene.children = {MakeActionMenuItem(registry, actions::FrameAll, blocked),
                          MakeActionMenuItem(registry, actions::FrameSelection, blocked)};

        EditorMenuItem help;

        help.label = "Help";

        for (const char* text : {"ZenEditor | Scene Viewer", "RMB + WASD/QE: fly | Alt+LMB: orbit | MMB: pan | Wheel: dolly",
                                 "F: frame selection | Home: frame all | Escape: release navigation"})
        {
            EditorMenuItem item;

            item.label   = text;

            item.enabled = false;

            help.children.push_back(std::move(item));
        }

        m_menuBar.Update({std::move(file), std::move(edit), std::move(view), std::move(scene), std::move(help)});
    }
}

void EditorWorkspace::DrawRecentFiles(EditorContext& context)
{
    RecentFiles& recent = context.editor.GetPreferences().recentFiles;

    // A copy: a successful load reorders the list, and Clear Recent empties it.
    const HeapVector<std::string> files = recent.Get();

    for (size_t index = 0; index < files.size(); ++index)
    {
        const std::filesystem::path path = std::filesystem::u8path(files[index]);

        std::error_code error;

        const bool exists        = std::filesystem::is_regular_file(path, error);

        const std::string name   = PathToUtf8(path.filename());

        const std::string folder = PathToUtf8(path.parent_path());

        const std::string hint   = folder.size() > 48 ? "..." + folder.substr(folder.size() - 45) : folder;

        ImGui::PushID(int(index));

        if (ImGui::MenuItem(name.c_str(), hint.c_str(), false, exists))
        {
            context.editor.RequestLoad(files[index]);
        }

        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        {
            ImGui::SetTooltip("%s%s", files[index].c_str(), exists ? "" : "\nFile not found");
        }

        ImGui::PopID();
    }

    ImGui::Separator();

    if (ImGui::MenuItem("Clear Recent"))
    {
        recent.Clear();
    }
}

void EditorWorkspace::DrawMenus(EditorContext& context)
{
    if (!m_menuBar.IsEnabled())
    {
        EditorActions& registry                       = context.editor.GetActions();

        const bool customTitleBar                     = context.windowChrome.IsEnabled();

        const platform::WindowTitleBarLayout titleBar = context.windowChrome.GetTitleBarLayout();

        const float scale                             = EditorScale();

        const ImVec2 padding                          = ImGui::GetStyle().FramePadding;

        // A native title-bar height keeps the platform's window buttons centered on the row.
        const float titlePadding =
            titleBar.height > 0 ? std::max(padding.y, 0.5f * (titleBar.height - ImGui::GetFontSize())) : 10 * scale;

        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(padding.x, customTitleBar ? titlePadding : padding.y));

        if (ImGui::BeginMainMenuBar())
        {
            // Keep clear of window buttons the platform draws at the leading edge.
            if (titleBar.leadingInset > ImGui::GetCursorPosX())
            {
                ImGui::SetCursorPosX(titleBar.leadingInset);
            }

            if (context.appIcon.value != 0)
            {
                const float size =
                    customTitleBar ? std::min(28 * scale, ImGui::GetWindowHeight() - 6 * scale) : ImGui::GetTextLineHeight();

                const float x = ImGui::GetCursorScreenPos().x;

                const float y = ImGui::GetWindowPos().y + (ImGui::GetWindowHeight() - size) * 0.5f;

                // The engine texture loader flips image rows; restore the artwork's orientation.
                ImGui::GetWindowDrawList()->AddImage(ui::ImGuiRenderer::GetTextureID(context.appIcon), ImVec2(x, y),
                                                     ImVec2(x + size, y + size), ImVec2(0, 1), ImVec2(1, 0));

                ImGui::Dummy(ImVec2(size, ImGui::GetTextLineHeight()));
            }

            if (ImGui::GetWindowWidth() > 640 * scale)
            {
                static const std::string title = platform::BuildApplicationTitle("ZenEditor");
                ImGui::TextColored(GetEditorPalette().brand, "%s", title.c_str());

                ImGui::TextDisabled("  |  ");
            }
            else
            {
                ImGui::TextDisabled("[%s]", platform::BuildConfiguration);
            }

            if (ImGui::BeginMenu("File"))
            {
                DrawActionMenuItem(registry, actions::Open);

                if (ImGui::BeginMenu("Open Recent", !context.editor.GetPreferences().recentFiles.Get().empty()))
                {
                    DrawRecentFiles(context);

                    ImGui::EndMenu();
                }

                ImGui::Separator();

                DrawActionMenuItem(registry, actions::Save);
                DrawActionMenuItem(registry, actions::Preprocess);

                ImGui::Separator();

                DrawActionMenuItem(registry, actions::Exit);

                ImGui::EndMenu();
            }

            if (ImGui::BeginMenu("Edit"))
            {
                DrawActionMenuItem(registry, actions::Undo);

                DrawActionMenuItem(registry, actions::Redo);

                ImGui::EndMenu();
            }

            if (ImGui::BeginMenu("View"))
            {
                if (ImGui::BeginMenu("Panels"))
                {
                    for (const UniquePtr<EditorPanel>& panel : m_panels)
                    {
                        ImGui::MenuItem(panel->GetDesc().title, nullptr, &panel->visible);
                    }

                    ImGui::EndMenu();
                }

                DrawActionMenuItem(registry, actions::ShowRenderGraph);
                DrawActionMenuItem(registry, actions::ResetLayout);

                ImGui::EndMenu();
            }

            if (ImGui::BeginMenu("Scene"))
            {
                DrawActionMenuItem(registry, actions::Recook);
                ImGui::Separator();
                DrawActionMenuItem(registry, actions::FrameAll);

                DrawActionMenuItem(registry, actions::FrameSelection);

                ImGui::EndMenu();
            }

            if (ImGui::BeginMenu("Help"))
            {
                ImGui::TextUnformatted("ZenEditor | Scene Viewer");

                ImGui::TextUnformatted("RMB + WASD/QE: fly | Alt+LMB: orbit | MMB: pan | Wheel: dolly");

                ImGui::TextUnformatted("F: frame selection | Home: frame all | Escape: release navigation");

                ImGui::EndMenu();
            }

            const float menuEnd       = ImGui::GetCursorPosX() + 12 * scale;

            const float buttonWidth   = 46 * scale;

            const float controlsWidth = titleBar.drawsControls ? 3 * buttonWidth : 0;

            const LoadedScene* scene  = context.editor.GetScene().Get();

            if (scene != nullptr)
            {
                const std::string name = PathToUtf8(std::filesystem::u8path(scene->path).stem());

                const float position =
                    ImGui::GetWindowWidth() - controlsWidth - ImGui::CalcTextSize(name.c_str()).x - 24 * scale;

                if (position > menuEnd + 30 * scale)
                {
                    ImGui::SetCursorPosX(position);

                    ImGui::TextDisabled("%s", name.c_str());
                }
            }

            if (customTitleBar)
            {
                const float height = ImGui::GetWindowHeight();

                if (titleBar.drawsControls)
                {
                    const ImVec2 origin                 = ImGui::GetWindowPos();

                    const float start                   = origin.x + ImGui::GetWindowWidth() - controlsWidth;

                    const bool maximized                = context.windowChrome.IsMaximized();

                    const EditorWindowAction controls[] = {EditorWindowAction::Minimize, EditorWindowAction::ToggleMaximize,
                                                           EditorWindowAction::Close};

                    const char* labels[]                = {"Minimize", maximized ? "Restore" : "Maximize", "Close"};

                    for (int index = 0; index < 3; ++index)
                    {
                        if (DrawWindowButton(labels[index], controls[index], maximized,
                                             ImVec2(start + float(index) * buttonWidth, origin.y), ImVec2(buttonWidth, height)))
                        {
                            context.windowChrome.RequestAction(controls[index]);
                        }
                    }
                }

                const bool blocked = ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel)
                                  || ImGui::IsAnyItemActive();

                context.windowChrome.SetTitleBarRegion({menuEnd, height, controlsWidth, blocked});
            }

            ImGui::EndMainMenuBar();
        }

        ImGui::PopStyleVar();
    }
}

void DrawEditorToolbar(EditorActions& registry)
{
    // Keep Open labeled: it is the first thing to do in an empty editor.
    DrawActionButton(registry, actions::Open, EditorIcon::Open, true);

    ImGui::SameLine();

    DrawActionButton(registry, actions::Save, EditorIcon::Save);

    EditorToolbarSeparator();

    DrawActionButton(registry, actions::Undo, EditorIcon::Undo);

    ImGui::SameLine();

    DrawActionButton(registry, actions::Redo, EditorIcon::Redo);

    const float scale                = EditorScale();

    const float runWidth             = ToolbarButtonsWidth(3);

    const float editEnd              = ImGui::GetItemRectMax().x - ImGui::GetWindowPos().x;

    const float padding              = ImGui::GetStyle().WindowPadding.x;

    const float         gap          = 12 * scale;
    const EditorAction* graphAction  = registry.Find(actions::ShowRenderGraph);
    const std::string   graphCaption = graphAction != nullptr ? GetActionCaption(*graphAction) : std::string{};
    const float         labelWidth   = EditorToolButtonWidth(graphCaption.c_str());
    const float         right        = ImGui::GetWindowWidth() - padding;
    const float         runStart     = editEnd + gap;
    const bool          labeled      = right - runStart - runWidth - gap >= labelWidth;
    const float         graphWidth   = labeled ? labelWidth : EditorToolButtonWidth();
    const float         graphX       = right - graphWidth;
    const float runX = std::max(runStart, std::min((ImGui::GetWindowWidth() - runWidth) * 0.5f, graphX - gap - runWidth));
    if (runX + runWidth + gap <= graphX)
    {
        ImGui::SameLine(runX);
        DrawActionButton(registry, actions::Play, EditorIcon::Play);
        ImGui::SameLine();
        DrawActionButton(registry, actions::Pause, EditorIcon::Pause);
        ImGui::SameLine();
        DrawActionButton(registry, actions::Stop, EditorIcon::Stop);
    }
    ImGui::SameLine(graphX);
    DrawActionButton(registry, actions::ShowRenderGraph, EditorIcon::Graph, labeled);
}

void EditorWorkspace::DrawStatusBar(EditorContext& context)
{
    EditorController& editor     = context.editor;

    const SceneLoadState& load   = editor.GetLoadState();

    const EditorPalette& palette = GetEditorPalette();

    if (load.IsActive())
    {
        ImGui::TextDisabled("%s %s...", load.recook ? "Recooking" : "Opening",
                            PathToUtf8(std::filesystem::u8path(load.path).filename()).c_str());
    }
    else if (load.stage == SceneLoadStage::Failed)
    {
        // Matches the failure dialog: dismissing it returns to the scene that stayed open.
        ImGui::TextColored(palette.error, "Could not %s scene", load.recook ? "recook" : "open");

        if (ImGui::IsItemHovered())
        {
            ImGui::SetTooltip("%s", editor.GetError().c_str());
        }
    }
    else
    {
        const HeapVector<asset::SceneImportDiagnostic>& diagnostics = editor.GetImportDiagnostics();
        if (!context.pipelineError.empty())
        {
            context.retryPipelines = ImGui::SmallButton("Retry pipelines");
            ImGui::SameLine();
            ImGui::TextUnformatted(context.pipelineError.c_str());
        }
        else if (!context.pipelineStatus.empty())
        {
            ImGui::TextDisabled("%s", context.pipelineStatus.c_str());
        }
        else if (diagnostics.empty())
        {
            ImGui::TextDisabled("Ready");
        }
        else
        {
            ImGui::TextDisabled("Ready (%zu import messages)", diagnostics.size());
            if (ImGui::IsItemHovered())
            {
                ImGui::BeginTooltip();
                ImGui::PushTextWrapPos(ImGui::GetFontSize() * 40);
                for (const asset::SceneImportDiagnostic& diagnostic : diagnostics)
                {
                    ImGui::TextWrapped("%s: %s", diagnostic.object.c_str(), diagnostic.message.c_str());
                }
                ImGui::PopTextWrapPos();
                ImGui::EndTooltip();
            }
        }
    }

    const EditorSelection& selection = editor.GetSelection();

    std::string selected;

    if (selection.GetAsset().generation != 0)
    {
        selected = std::string(GetAssetKindName(selection.GetAsset().kind, false)) + ": "
                 + GetInspectionTargetName(editor.GetScene(), {{}, selection.GetAsset()});
    }
    else if (selection.GetNode().generation != 0)
    {
        selected = "Node: " + GetInspectionTargetName(editor.GetScene(), {selection.GetNode(), {}});
    }

    // Right side: the rendering path actually drawn and rendering problems to act on.
    const EditorRenderSnapshot& snapshot    = GetRenderSnapshot(context);

    const EditorRenderingState& rendering   = editor.GetRenderingState();

    const EditorRenderingApplyStatus status = rendering.GetApplyStatus();

    // PBR frames while Compute GI prepares are not a fallback; the Scene view reports them.
    const bool fallback = snapshot.requestedMode != snapshot.renderedMode && !snapshot.preparingGI;

    const char* mode    = editor.GetViewport().HasScene() ? GetRenderAlgorithmName(snapshot.status.effective) : "";

    // An automatic HW tier that could not build this scene renders with the Compute tier.
    const bool tierFallback  = !snapshot.giTierFallbackReason.empty();

    const char* notice       = fallback                                            ? "PBR fallback"
                             : status == EditorRenderingApplyStatus::Failed        ? "Rendering settings error"
                             : status == EditorRenderingApplyStatus::AwaitingApply ? "Rendering changes await Apply"
                             : tierFallback                                        ? "Compute GI fallback"
                                                                                   : "";

    const ImGuiStyle& style  = ImGui::GetStyle();

    const float spacing      = 2 * style.ItemSpacing.x;

    const float rightWidth   = ImGui::CalcTextSize(mode).x + (notice[0] != 0 ? ImGui::CalcTextSize(notice).x + spacing : 0);

    const float rightX       = ImGui::GetWindowWidth() - style.WindowPadding.x - rightWidth;

    const float stateEnd     = ImGui::GetItemRectMax().x - ImGui::GetWindowPos().x;

    const bool showRight     = rightWidth > 0 && rightX >= stateEnd + spacing;

    const float selectionEnd = showRight ? rightX - spacing : ImGui::GetWindowWidth() - style.WindowPadding.x;

    if (!selected.empty() && selectionEnd > stateEnd + 2 * spacing)
    {
        ImGui::SameLine(0, spacing);

        // Clip a long name before the right-hand readout instead of overlapping it.
        const float width = ImGui::GetWindowPos().x + selectionEnd - ImGui::GetCursorScreenPos().x;

        DrawClippedText(selected.c_str(), ImVec2(width, ImGui::GetTextLineHeight()), ImGui::GetColorU32(ImGuiCol_TextDisabled));
    }

    if (showRight)
    {
        ImGui::SameLine(rightX);

        if (notice[0] != 0)
        {
            ImGui::TextColored(palette.warning, "%s", notice);

            const std::string& reason = fallback                                     ? snapshot.status.fallbackReason
                                      : status == EditorRenderingApplyStatus::Failed ? rendering.GetError()
                                      : tierFallback                                 ? snapshot.giTierFallbackReason
                                                                                     : rendering.GetError();

            if (!reason.empty() && ImGui::IsItemHovered())
            {
                ImGui::SetTooltip("%s", reason.c_str());
            }

            ImGui::SameLine(0, spacing);
        }

        ImGui::TextDisabled("%s", mode);
    }
}

void EditorWorkspace::DrawDialogs(EditorContext& context)
{
    // Fallback for window backends without a platform file picker.
    if (!context.nativeFileDialog && context.editor.TakeFileOpenRequest())
    {
        m_path[0] = 0;

        ImGui::OpenPopup("Open Scene");
    }

    if (ImGui::BeginPopupModal("Open Scene", nullptr, ImGuiWindowFlags_AlwaysAutoResize))
    {
        ImGui::TextWrapped("Enter an absolute scene path (%s):", asset::GetSourceSceneFileFilterExtensions().c_str());

        ImGui::SetNextItemWidth(520 * ImGui::GetStyle().FontScaleMain);

        const bool enter = ImGui::InputText("Path", m_path, sizeof(m_path), ImGuiInputTextFlags_EnterReturnsTrue);

        if (ImGui::Button("Open") || enter)
        {
            context.editor.RequestLoad(m_path);

            ImGui::CloseCurrentPopup();
        }

        ImGui::SameLine();

        if (ImGui::Button("Cancel") || ImGui::IsKeyPressed(ImGuiKey_Escape))
        {
            ImGui::CloseCurrentPopup();
        }

        ImGui::EndPopup();
    }

    const SceneLoadingAction loadAction = DrawSceneLoadingDialog(context.editor.GetLoadState(), context.editor.GetError());
    if (loadAction == SceneLoadingAction::Dismiss)
    {
        context.editor.DismissLoadError();
    }
    else if (loadAction == SceneLoadingAction::Cancel)
    {
        context.editor.CancelSceneLoad();
    }
}

void EditorWorkspace::Draw(EditorContext& context)
{
    context.sceneVisible = false;

    HandleShortcuts(context);

    DrawMenus(context);

    DrawDialogs(context);

    ImGuiViewport* viewport = ImGui::GetMainViewport();

    const float scale       = EditorScale();

    // Thin bars leave the height to the dock space: one row of controls in the toolbar,
    // one line of text in the status bar.
    const ImVec2 toolbarPadding(10 * scale, 6 * scale);

    const ImVec2 statusPadding(10 * scale, 0.5f * (ImGui::GetFrameHeight() - ImGui::GetTextLineHeight()));

    const float toolbarHeight = ImGui::GetFrameHeight() + 2 * toolbarPadding.y;

    const float statusHeight  = ImGui::GetFrameHeight();

    const ImGuiWindowFlags barFlags =
        ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings;

    ImGui::SetNextWindowPos(viewport->WorkPos);

    ImGui::SetNextWindowSize(ImVec2(viewport->WorkSize.x, toolbarHeight));

    PushBarStyle(toolbarPadding);

    const bool toolbar = ImGui::Begin("Toolbar###Toolbar", nullptr, barFlags);

    ImGui::PopStyleVar(kBarStyleCount);

    if (toolbar)
    {
        DrawEditorToolbar(context.editor.GetActions());
    }

    ImGui::End();

    const ImVec2 dockSize(viewport->WorkSize.x, std::max(1.0f, viewport->WorkSize.y - toolbarHeight - statusHeight));

    ImGui::SetNextWindowPos(ImVec2(viewport->WorkPos.x, viewport->WorkPos.y + toolbarHeight));

    ImGui::SetNextWindowSize(dockSize);

    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));

    ImGui::Begin("Workspace###Workspace", nullptr,
                 barFlags | ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoNavFocus);

    ImGui::PopStyleVar();

    const ImGuiID dockspace = ImGui::GetID("ZenEditorDockspaceV2");

    if (m_resetLayout || !HasEditorLayout(dockspace))
    {
        BuildDefaultEditorLayout(dockspace, dockSize.x, dockSize.y, m_panels);

        m_resetLayout = false;
    }

    ResizeEditorLayout(dockspace, dockSize.x, dockSize.y);

    ImGui::DockSpace(dockspace);

    ImGui::End();

    for (const UniquePtr<EditorPanel>& panel : m_panels)
    {
        panel->Draw(context);
    }

    ImGui::SetNextWindowPos(ImVec2(viewport->WorkPos.x, viewport->WorkPos.y + viewport->WorkSize.y - statusHeight));

    ImGui::SetNextWindowSize(ImVec2(viewport->WorkSize.x, statusHeight));

    PushBarStyle(statusPadding);

    const bool status = ImGui::Begin("Status###Status", nullptr, barFlags);

    ImGui::PopStyleVar(kBarStyleCount);

    if (status)
    {
        DrawStatusBar(context);
    }

    ImGui::End();

    // Closing a dock panel or applying Reset Layout also updates native checks.
    UpdateNativeMenus(context);
}
} // namespace zen::editor
