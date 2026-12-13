#include "Editor/ImGui/FeatureGraphView.h"
#include "Editor/ImGui/EditorTheme.h"
#include "RenderGraphDrawing.h"
#include "misc/cpp/imgui_stdlib.h"
#include <algorithm>

namespace zen::editor
{
namespace
{
std::string SourceLabel(rc::RenderSource source)
{
    return (source.instance.IsNone() ? std::string("Inputs") : source.instance.ToString()) + "." + source.port.ToString();
}

bool EditParameter(rc::RenderParameter& parameter)
{
    ImGui::SetNextItemWidth(-1);
    bool changed = false;
    if (bool* flag = std::get_if<bool>(&parameter.value))
    {
        changed = ImGui::Checkbox("Enabled", flag);
    }
    else if (float* number = std::get_if<float>(&parameter.value))
    {
        changed = ImGui::InputFloat("##value", number);
    }
    else if (uint32_t* count = std::get_if<uint32_t>(&parameter.value))
    {
        changed = ImGui::InputScalar("##value", ImGuiDataType_U32, count);
    }
    else
    {
        std::string text = std::get<NameID>(parameter.value).ToString();
        if (ImGui::InputText("##value", &text, ImGuiInputTextFlags_EnterReturnsTrue) && text.size() <= 4096)
        {
            parameter.value = NameID(text);
            changed         = true;
        }
    }
    return changed;
}

void ShowSourceChoices(const rc::RenderPort&           pin,
                       std::span<const rc::RenderPort> outputs,
                       NameID                          producer,
                       rc::RenderSource&               source,
                       bool&                           changed)
{
    for (const rc::RenderPort& output : outputs)
    {
        if (pin.Accepts(output))
        {
            const rc::RenderSource choice{producer, output.name};
            if (ImGui::Selectable(SourceLabel(choice).c_str(), producer == source.instance && output.name == source.port))
            {
                source  = choice;
                changed = true;
            }
        }
    }
}
} // namespace

void FeatureGraphView::DrawToolbar()
{
    const bool compact = ImGui::GetContentRegionAvail().x < 500 * EditorScale();
    if (ImGui::Button("New"))
    {
        ImGui::OpenPopup("NewGraph");
    }
    if (ImGui::BeginPopup("NewGraph"))
    {
        if (document.dirty)
        {
            ImGui::TextColored(GetEditorPalette().warning, "This replaces your unsaved draft.");
        }
        if (ImGui::MenuItem("Scene pipeline"))
        {
            document.New();
        }
        if (ImGui::MenuItem("Empty with scene inputs"))
        {
            document.New(true);
        }
        ImGui::EndPopup();
    }
    ImGui::SameLine();
    ImGui::SetNextItemWidth(std::max(70.0f, ImGui::GetContentRegionAvail().x - (compact ? 130 : 300) * EditorScale()));
    if (ImGui::InputTextWithHint("##asset", "Path to .zenpipeline", &document.file))
    {
        document.watch = false;
    }
    ImGui::SameLine();
    if (ImGui::Button("Load"))
    {
        if (document.dirty)
        {
            ImGui::OpenPopup("ReplaceDraft");
        }
        else
        {
            document.Load();
        }
    }
    if (ImGui::BeginPopup("ReplaceDraft"))
    {
        if (ImGui::MenuItem("Discard local edits and load"))
        {
            document.Load();
        }
        ImGui::EndPopup();
    }
    ImGui::SameLine();
    if (ImGui::Button(document.dirty ? "Save*" : "Save"))
    {
        std::error_code error;
        if (std::filesystem::exists(std::filesystem::u8path(document.file), error))
        {
            ImGui::OpenPopup("ReplaceAsset");
        }
        else
        {
            document.Save();
        }
    }
    if (ImGui::BeginPopup("ReplaceAsset"))
    {
        ImGui::TextWrapped("%s", document.file.c_str());
        if (ImGui::MenuItem("Overwrite graph and layout"))
        {
            document.Save();
        }
        ImGui::EndPopup();
    }
    if (!compact)
    {
        ImGui::SameLine();
    }
    ImGui::BeginDisabled(!document.CanWatch());
    ImGui::Checkbox("Watch", &document.watch);
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
    {
        ImGui::SetTooltip("Reload and preview external changes after saving or loading this asset.");
    }
    ImGui::SameLine();
    if (ImGui::Button("Preview"))
    {
        document.RequestPreview();
    }
    if (!document.scope.empty())
    {
        if (ImGui::Button("Up"))
        {
            document.Select(std::string_view(document.scope).substr(0, document.scope.size() - 1));
        }
        ImGui::SameLine();
        ImGui::TextDisabled("%s", document.scope.c_str());
    }
    ImGui::TextWrapped("%s", document.status.c_str());
    if (!document.diagnostic.message.empty())
    {
        ImGui::PushStyleColor(ImGuiCol_Text, GetEditorPalette().error);
        ImGui::TextWrapped("%s", document.diagnostic.message.c_str());
        ImGui::PopStyleColor();
    }
}

void FeatureGraphView::LibraryItem(NameID type)
{
    if (m_filter.PassFilter(type.CStr()))
    {
        if (ImGui::Selectable(type.CStr()))
        {
            const FeatureGraphLayout& layout = document.Layout();
            const float               scale  = layout.zoom * EditorScale();
            document.Add(type, (m_canvasSize.x * 0.5f - layout.x) / scale - 120,
                         (m_canvasSize.y * 0.5f - layout.y) / scale - 40);
        }
        if (ImGui::BeginDragDropSource())
        {
            ImGui::SetDragDropPayload("FEATURE_TYPE", &type, sizeof(type));
            ImGui::TextUnformatted(type.CStr());
            ImGui::EndDragDropSource();
        }
    }
}

void FeatureGraphView::DrawLibrary()
{
    ImGui::SeparatorText("Library");
    m_filter.Draw("##filter", -1);
    for (const rc::RenderFeatureType& type : document.graph.registry.Types())
    {
        LibraryItem(type.name);
    }
    if (!document.graph.subgraphs.empty())
    {
        ImGui::SeparatorText("Subgraphs");
        for (const rc::RenderSubgraph& group : document.graph.subgraphs)
        {
            LibraryItem(group.name);
        }
    }
    ImGui::SeparatorText("Instances");
    ImGui::PushID("instances");
    for (const rc::RenderStep& step : document.Steps())
    {
        if (m_filter.PassFilter(step.name.CStr()) && ImGui::Selectable(step.name.CStr(), step.name == document.selected))
        {
            document.Select(document.Instance(step.name));
        }
    }
    ImGui::PopID();
}

void FeatureGraphView::DrawParameters(rc::RenderStep& step, const FeaturePorts& type)
{
    for (const rc::RenderParameter& parameter : type.defaults)
    {
        ImGui::PushID(parameter.name.CStr());
        ImGui::TextUnformatted(parameter.name.CStr());
        const auto          current = std::ranges::find(step.parameters, parameter.name, &rc::RenderParameter::name);
        rc::RenderParameter value   = current == step.parameters.end() ? parameter : *current;
        if (!value.exposed.IsNone())
        {
            ImGui::TextDisabled("From parent  %s", value.exposed.CStr());
        }
        else if (EditParameter(value))
        {
            if (current == step.parameters.end())
            {
                step.parameters.push_back(value);
            }
            else
            {
                *current = value;
            }
            document.Edited();
        }
        if (parameter.minimum)
        {
            ImGui::TextDisabled("Min %g", *parameter.minimum);
        }
        if (parameter.maximum)
        {
            ImGui::TextDisabled("Max %g", *parameter.maximum);
        }
        ImGui::PopID();
    }
}

void FeatureGraphView::DrawSource(HeapVector<rc::RenderConnection>& bindings, const rc::RenderPort& port, NameID target)
{
    const auto       current = std::ranges::find(bindings, port.name, &rc::RenderConnection::name);
    rc::RenderSource source  = current != bindings.end() ? current->source : rc::RenderSource{};
    ImGui::TextUnformatted(port.name.CStr());
    const std::string preview = source.port.IsNone() ? "Unconnected" : SourceLabel(source);
    ImGui::PushID(port.name.CStr());
    ImGui::SetNextItemWidth(-1);
    if (ImGui::BeginCombo("##producer", preview.c_str()))
    {
        bool changed = ImGui::Selectable("Unconnected", source.port.IsNone());
        if (changed)
        {
            source = {};
        }
        ShowSourceChoices(port, document.Inputs(), {}, source, changed);
        for (const rc::RenderStep& producer : document.Steps())
        {
            if (target != producer.name)
            {
                ShowSourceChoices(port, document.Ports(producer.type).outputs, producer.name, source, changed);
            }
        }
        if (changed)
        {
            document.SetSource(bindings, port.name, source);
        }
        ImGui::EndCombo();
    }
    ImGui::PopID();
}

void FeatureGraphView::DrawConnections(rc::RenderStep& step, const FeaturePorts& type)
{
    if (ImGui::CollapsingHeader("Inputs"))
    {
        ImGui::PushID("inputs");
        for (const rc::RenderPort& input : type.inputs)
        {
            DrawSource(step.inputs, input, step.name);
        }
        ImGui::PopID();
    }
    bool edited = ImGui::Checkbox("Bypass", &step.disabled);
    ImGui::TextDisabled("Enable when");
    ImGui::SetNextItemWidth(-1);
    if (ImGui::BeginCombo("##gate", step.enabledBy.IsNone() ? "Always" : step.enabledBy.CStr()))
    {
        if (ImGui::Selectable("Always", step.enabledBy.IsNone()))
        {
            edited         = true;
            step.enabledBy = {};
        }
        for (const rc::RenderPort& host : document.Inputs())
        {
            if (host.type == typeid(bool) && ImGui::Selectable(host.name.CStr(), step.enabledBy == host.name))
            {
                edited         = true;
                step.enabledBy = host.name;
            }
        }
        ImGui::EndCombo();
    }
    if (edited)
    {
        if (!step.disabled && step.enabledBy.IsNone())
        {
            step.bypass.clear();
        }
        document.Edited();
    }
    if (step.disabled || !step.enabledBy.IsNone())
    {
        ImGui::SeparatorText("Bypass sources");
        ImGui::PushID("bypass");
        for (const rc::RenderPort& output : type.outputs)
        {
            DrawSource(step.bypass, output, step.name);
        }
        ImGui::PopID();
    }
    if (!document.Group())
    {
        for (const rc::RenderPort& output : type.outputs)
        {
            if (output.type == typeid(rc::RDGTexture) || output.type == typeid(rc::RDGBuffer))
            {
                HeapVector<rc::RenderSource>& results = document.graph.results;
                const auto result    = std::ranges::find_if(results, [&step, &output](const rc::RenderSource& source) {
                    return source.instance == step.name && source.port == output.name;
                });
                bool       requested = result != results.end();
                if (ImGui::Checkbox(("Result   " + output.name.ToString()).c_str(), &requested))
                {
                    if (requested)
                    {
                        results.push_back({step.name, output.name});
                    }
                    else
                    {
                        results.erase(result);
                    }
                    document.Edited();
                }
            }
        }
    }
}

std::string FeatureGraphView::DrawInspector(const rc::RDGDebugSnapshot& capture)
{
    std::string inspect;
    ImGui::SeparatorText("Inspector");
    if (rc::RenderStep* step = document.Selected())
    {
        const std::string path = document.Instance(step->name);
        ImGui::TextWrapped("%s", path.c_str());
        ImGui::TextDisabled("Type   %s", step->type.CStr());
        if (capture.accepted)
        {
            const size_t passes = std::ranges::count_if(
                capture.passes, [&path](const rc::RDGDebugPass& pass) { return MatchesFeature(pass.featureInstance, path); });
            if (passes == 0)
            {
                ImGui::TextDisabled("Inactive in capture");
            }
            else if (ImGui::Button(("Show RDG passes (" + std::to_string(passes) + ")").c_str()))
            {
                inspect = path;
            }
        }
        FeatureNodeLayout& layout = document.Layout().nodes[step->name.ToString()];
        ImGui::SetNextItemWidth(-1);
        document.dirty |= ImGui::InputTextWithHint("##label", "Display name", &layout.label);
        if (ImGui::CollapsingHeader("Notes"))
        {
            ImGui::SetNextItemWidth(-1);
            document.dirty |= ImGui::InputTextWithHint("##group", "Group", &layout.group);
            document.dirty |= ImGui::InputTextMultiline("##notes", &layout.comment, ImVec2(-1, 70 * EditorScale()));
        }
        const FeaturePorts type = document.Ports(step->type);
        DrawParameters(*step, type);
        DrawConnections(*step, type);
        ImGui::Separator();
        if (document.graph.registry.Find(step->type))
        {
            if (ImGui::Button("Make subgraph"))
            {
                document.WrapSelected();
            }
        }
        else if (ImGui::Button("Open subgraph"))
        {
            document.Select(path + "/");
        }
        if (ImGui::Button("Remove instance"))
        {
            document.RemoveSelected();
        }
    }
    else
    {
        ImGui::TextWrapped("Drag a feature onto the canvas. Drag an output to an input. Right-click an input to disconnect.");
        ImGui::Spacing();
        ImGui::TextWrapped("Wheel to zoom. Middle drag to pan. Select an instance in the library to locate it.");
    }
    if (rc::RenderSubgraph* group = document.Group())
    {
        ImGui::SeparatorText("Group outputs");
        ImGui::TextWrapped("Changes affect all instances of %s.", group->name.CStr());
        ImGui::PushID("results");
        for (const rc::RenderPort& output : group->outputs)
        {
            DrawSource(group->results, output, {});
        }
        ImGui::PopID();
    }
    return inspect;
}

std::string FeatureGraphView::Draw(const rc::RDGDebugSnapshot& capture)
{
    DrawToolbar();
    const float width = ImGui::GetContentRegionAvail().x;
    const float left  = std::min(190 * EditorScale(), width * 0.23f);
    const float right = std::min(300 * EditorScale(), width * 0.29f);
    ImGui::BeginChild("FeatureLibrary", ImVec2(left, 0));
    DrawLibrary();
    ImGui::EndChild();
    ImGui::SameLine();
    ImGui::BeginChild("FeatureCanvas", ImVec2(-right, 0), ImGuiChildFlags_Borders,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    DrawCanvas(capture);
    ImGui::EndChild();
    ImGui::SameLine();
    ImGui::BeginChild("FeatureInspector", ImVec2(0, 0));
    const std::string inspect = DrawInspector(capture);
    ImGui::EndChild();
    return inspect;
}
} // namespace zen::editor
