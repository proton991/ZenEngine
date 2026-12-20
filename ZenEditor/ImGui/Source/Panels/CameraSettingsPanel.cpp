#include "Panels/EditorPanels.h"
#include "EditorWidgets.h"
#include "misc/cpp/imgui_stdlib.h"
#include <locale>
#include <sstream>

namespace zen::editor
{
namespace
{
std::string FormatPoint(Vec3 point)
{
    return fmt::format("{}, {}, {}", point.x, point.y, point.z);
}

bool ReadPoint(const std::string& text, Vec3& point)
{
    std::istringstream input(text);
    input.imbue(std::locale::classic());
    input >> std::ws;
    const bool bracketed = input.peek() == '[';
    if (bracketed)
    {
        input.get();
    }
    char first = 0, second = 0, end = 0;
    bool valid = static_cast<bool>(input >> point.x >> first >> point.y >> second >> point.z) && first == ',' && second == ',';
    if (bracketed)
    {
        valid = valid && (input >> end) && end == ']';
    }
    input >> std::ws;
    return valid && input.eof();
}

class CameraSettingsPanel final : public EditorPanel
{
public:
    CameraSettingsPanel() : EditorPanel({"CameraSettings", "Camera Settings", EditorDockArea::Right, true}) {}

private:
    void DrawPose(EditorCamera& camera)
    {
        const runtime::NavigationCameraState state = camera.GetState();
        if (state.eye != m_lastEye || state.target != m_lastTarget)
        {
            m_lastEye    = state.eye;
            m_lastTarget = state.target;
            m_position   = FormatPoint(state.eye);
            m_lookAt     = FormatPoint(state.target);
            m_poseFrame  = ImGui::GetFrameCount();
            m_edited     = false;
            m_poseError  = nullptr;
        }

        // End any active text edit when navigation replaces its underlying pose.
        ImGui::PushID(m_poseFrame);
        ImGui::TextUnformatted("Position (X, Y, Z)");
        ImGui::SetNextItemWidth(-1.0f);
        const bool positionEdited = ImGui::InputText("##Position", &m_position);
        ImGui::TextUnformatted("Look at (X, Y, Z)");
        ImGui::SetNextItemWidth(-1.0f);
        const bool targetEdited = ImGui::InputText("##LookAt", &m_lookAt);
        ImGui::PopID();
        if (positionEdited || targetEdited)
        {
            m_edited    = true;
            m_poseError = nullptr;
        }

        ImGui::BeginDisabled(!m_edited);
        if (ImGui::Button("Apply view"))
        {
            Vec3 eye, target;
            if (!ReadPoint(m_position, eye) || !ReadPoint(m_lookAt, target))
            {
                m_poseError = "Enter three comma-separated numbers in each field.";
            }
            else if (!camera.SetEyeTarget(eye, target))
            {
                m_poseError = "Use distinct, finite points for the position and look at.";
            }
            else
            {
                m_edited = false;
            }
        }
        ImGui::EndDisabled();

        SameLineIfFits(ImGui::CalcTextSize("Copy camera pose").x + 2 * ImGui::GetStyle().FramePadding.x);
        if (ImGui::Button("Copy camera pose"))
        {
            const std::string pose =
                fmt::format(R"({{"eye": [{}], "target": [{}]}})", FormatPoint(state.eye), FormatPoint(state.target));
            ImGui::SetClipboardText(pose.c_str());
        }
        ImGui::SetItemTooltip("Copy the current Scene view's eye and target in scene coordinates.");
        if (m_poseError != nullptr)
        {
            DrawStatusText(GetEditorPalette().warning, m_poseError);
        }
    }

    void DrawSpeed(EditorController& editor)
    {
        EditorPreferences& preferences = editor.GetPreferences();
        ImGui::TextUnformatted("Move speed");

        ImGui::Checkbox("Automatic speed", &preferences.automaticCameraSpeed);
        ImGui::SetItemTooltip("Follow the opening view or framed bounds. Frame a selection to slow down for detail work.");
        ImGui::TextDisabled("Scene units per second");

        ImGui::Spacing();

        float speed = editor.GetCameraMoveSpeed();
        ImGui::BeginDisabled(preferences.automaticCameraSpeed);

        ImGui::SetNextItemWidth(EditorControlWidth(196));

        if (ImGui::InputFloat("##MoveSpeed", &speed, 0.01f, 0.1f, "%.5f"))
        {
            preferences.cameraMoveSpeed = ClampEditorCameraMoveSpeed(speed);
        }

        if (ImGui::IsItemHovered())
        {
            ImGui::SetTooltip("Type a speed (0.001 to 100), or use -/+ to change it by 0.01 (Ctrl: 0.1).\n"
                              "Applies immediately to RMB + WASD/QE.");
        }

        SameLineIfFits(ImGui::CalcTextSize("Reset").x + ImGui::GetStyle().FramePadding.x * 2);

        ImGui::BeginDisabled(preferences.cameraMoveSpeed == kDefaultEditorCameraMoveSpeed);

        if (ImGui::Button("Reset"))
        {
            preferences.cameraMoveSpeed = kDefaultEditorCameraMoveSpeed;
        }

        ImGui::EndDisabled();
        ImGui::EndDisabled();

        ImGui::Spacing();

        ImGui::TextDisabled("Shift boost: %.5f units/s", editor.GetCameraMoveSpeed() * 3.0f);
    }

    void DrawShortcuts()
    {
        ImGui::TextUnformatted("Navigation shortcuts");

        ImGui::Spacing();

        if (ImGui::BeginTable("Shortcuts", 2, ImGuiTableFlags_SizingStretchProp))
        {
            ImGui::TableSetupColumn("Keys", ImGuiTableColumnFlags_WidthStretch, 1.4f);

            ImGui::TableSetupColumn("Action", ImGuiTableColumnFlags_WidthStretch, 1.0f);

            const char* shortcuts[][2] = {
                {"RMB + WASD / QE", "Fly"}, {"Shift", "Speed boost"}, {"Alt + LMB", "Orbit"}, {"MMB / wheel", "Pan / zoom"}};

            for (const char* const* shortcut : shortcuts)
            {
                ImGui::TableNextRow();

                ImGui::TableNextColumn();

                ImGui::TextWrapped("%s", shortcut[0]);

                ImGui::TableNextColumn();

                ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyle().Colors[ImGuiCol_TextDisabled]);

                ImGui::TextWrapped("%s", shortcut[1]);

                ImGui::PopStyleColor();
            }

            ImGui::EndTable();
        }
    }

    void DrawContents(EditorContext& context) override
    {
        const float width = EditorControlWidth(360);
        ImGui::TextUnformatted("Scene camera");
        if (ImGui::BeginChild("Pose", ImVec2(width, 0), ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY))
        {
            DrawPose(context.editor.GetCamera());
        }
        ImGui::EndChild();
        ImGui::Spacing();

        ImGui::TextColored(GetEditorPalette().brand, "CAMERA NAVIGATION");

        ImGui::TextDisabled("Fly speed and controls");

        ImGui::Spacing();

        if (ImGui::BeginChild("Movement", ImVec2(width, 0), ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY))
        {
            DrawSpeed(context.editor);
        }

        ImGui::EndChild();

        ImGui::Spacing();

        if (ImGui::BeginChild("Navigation", ImVec2(width, 0), ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY))
        {
            DrawShortcuts();
        }

        ImGui::EndChild();

        ImGui::Spacing();

        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + width);

        ImGui::TextDisabled("One scene unit is the model's longest extent. Framing a selection keeps your chosen speed.");

        ImGui::Spacing();

        ImGui::TextDisabled("Move speed is saved between sessions.");

        ImGui::PopTextWrapPos();
    }

    // Resizing the dock can change the projection while the user is typing a point.
    Vec3        m_lastEye{0.0f};
    Vec3        m_lastTarget{0.0f};
    int         m_poseFrame{0};
    std::string m_position;
    std::string m_lookAt;
    bool        m_edited{false};
    const char* m_poseError{nullptr};
};
} // namespace

UniquePtr<EditorPanel> CreateCameraSettingsPanel()
{
    return MakeUnique<CameraSettingsPanel>();
}
} // namespace zen::editor
