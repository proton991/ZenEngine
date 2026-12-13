#include "Editor/ImGui/FeatureGraphView.h"
#include "Editor/ImGui/EditorTheme.h"
#include "RenderGraphDrawing.h"
#include <algorithm>
#include <cmath>

namespace zen::editor
{
namespace
{
using namespace graph_drawing;
using Style            = RenderGraphStyle;
constexpr float Width  = 240;
constexpr float Header = 46;
constexpr float Row    = 24;

struct Card
{
    NameID                name;
    FeatureNodeLayout&    layout;
    FeaturePorts          ports;
    const rc::RenderStep* step{nullptr};
    bool                  inactive{false};
    bool                  failed{false};

    float Height() const
    {
        return Header + Row * float(std::max(ports.inputs.size(), ports.outputs.size())) + 8;
    }
    ImVec2 Screen(ImVec2 origin, float scale, float x = 0, float y = 0) const
    {
        return {origin.x + (layout.x + x) * scale, origin.y + (layout.y + y) * scale};
    }
    ImVec2 Pin(ImVec2 origin, float scale, bool input, size_t index) const
    {
        return Screen(origin, scale, input ? 0 : Width, Header + (float(index) + 0.5f) * Row);
    }
};

struct Hit
{
    const Card*           card{nullptr};
    const rc::RenderPort* pin{nullptr};
    bool                  input{false};
};

Hit HitTest(const HeapVector<Card>& cards, ImVec2 origin, float scale)
{
    Hit hit;
    for (const Card& card : cards)
    {
        if (ImGui::IsMouseHoveringRect(card.Screen(origin, scale, -10), card.Screen(origin, scale, Width + 10, card.Height())))
        {
            hit = {&card};
            for (bool input : {true, false})
            {
                const std::span<const rc::RenderPort> pins = input ? card.ports.inputs : card.ports.outputs;
                for (size_t i = 0; i < pins.size(); ++i)
                {
                    const ImVec2 p     = card.Pin(origin, scale, input, i);
                    const ImVec2 mouse = ImGui::GetMousePos();
                    if (std::abs(mouse.x - p.x) <= 11 * scale && std::abs(mouse.y - p.y) <= 11 * scale)
                    {
                        hit = {&card, &pins[i], input};
                    }
                }
            }
        }
    }
    return hit;
}

void Wire(ImDrawList& draw, ImVec2 a, ImVec2 b, ImU32 color, float width)
{
    const float dx = std::max(35.0f, std::abs(a.x - b.x) * 0.45f);
    draw.AddBezierCubic(a, ImVec2(a.x + dx, a.y), ImVec2(b.x - dx, b.y), b, color, width);
}

const rc::RenderPort* FindSource(const HeapVector<Card>& cards,
                                 rc::RenderSource        source,
                                 ImVec2                  origin,
                                 float                   scale,
                                 ImVec2&                 point)
{
    const rc::RenderPort* result = nullptr;
    const auto            card   = std::ranges::find(cards, source.instance, &Card::name);
    if (card != cards.end())
    {
        const std::span<const rc::RenderPort> outputs = card->ports.outputs;
        const auto                            pin     = std::ranges::find(outputs, source.port, &rc::RenderPort::name);
        if (pin != outputs.end())
        {
            result = &*pin;
            point  = card->Pin(origin, scale, false, size_t(pin - outputs.begin()));
        }
    }
    return result;
}

void DrawWires(const HeapVector<Card>& cards, ImVec2 origin, float scale, NameID selected)
{
    for (const Card& card : cards)
    {
        if (card.step)
        {
            for (const rc::RenderConnection& connection : card.step->inputs)
            {
                const std::span<const rc::RenderPort> inputs = card.ports.inputs;
                const auto                            pin = std::ranges::find(inputs, connection.name, &rc::RenderPort::name);
                ImVec2                                a;
                const rc::RenderPort*                 output = FindSource(cards, connection.source, origin, scale, a);
                if (output && pin != inputs.end())
                {
                    const ImVec2 b    = card.Pin(origin, scale, true, size_t(pin - inputs.begin()));
                    const bool active = !selected.IsNone() && (card.name == selected || connection.source.instance == selected);
                    const ImU32 color = pin->Accepts(*output)
                                          ? (connection.source.instance.IsNone() ? Style::Queues[0] : Style::Queues[1])
                                          : ImGui::GetColorU32(GetEditorPalette().error);
                    Wire(*ImGui::GetWindowDrawList(), a, b,
                         Alpha(color, active              ? 1.0f
                                      : selected.IsNone() ? 0.50f
                                                          : 0.18f),
                         active ? 2.5f : 1.5f);
                }
            }
        }
    }
}

void DrawCard(const Card& card, ImVec2 origin, float scale, const FeatureGraphDocument& document, const rc::RenderPort* source)
{
    ImDrawList&  draw     = *ImGui::GetWindowDrawList();
    const ImVec2 a        = card.Screen(origin, scale);
    const ImVec2 b        = card.Screen(origin, scale, Width, card.Height());
    const bool   selected = card.step && document.selected == card.name;
    const ImU32  error    = ImGui::GetColorU32(GetEditorPalette().error);
    const ImU32  accent   = card.failed   ? error
                          : selected      ? Style::Brand
                          : card.inactive ? Style::Secondary
                          : card.step     ? Style::Queues[1]
                                          : Style::Queues[0];
    draw.AddRectFilled(a, b, selected ? Style::SelectedBody : Style::Body, 7 * scale);
    draw.AddRectFilled(a, card.Screen(origin, scale, Width, Header), Mix(Style::Body, accent, 0.19f), 7 * scale,
                       ImDrawFlags_RoundCornersTop);
    draw.AddRect(a, b, accent, 7 * scale, 0, selected || card.failed ? 2.0f : 1.0f);
    const std::string title = !card.layout.label.empty() ? card.layout.label : card.step ? card.name.ToString() : "Inputs";
    if (Header * scale >= ImGui::GetFontSize() + 2)
    {
        const float allowed = (Width - 20) * scale;
        Text(draw, nullptr, card.Screen(origin, scale, 10, 4), Style::Text, Shorten(nullptr, title, allowed).c_str());
        if (Header * scale >= ImGui::GetFontSize() * 2 + 6)
        {
            std::string subtitle = card.step == nullptr ? "Graph boundary"
                                 : card.step->disabled  ? "Bypassed"
                                 : card.inactive        ? "Inactive in capture"
                                                        : card.step->type.ToString();
            if (!card.layout.group.empty())
            {
                subtitle = card.layout.group + " / " + subtitle;
            }
            Text(draw, nullptr, card.Screen(origin, scale, 10, 24), accent, Shorten(nullptr, subtitle, allowed).c_str());
        }
    }
    for (bool input : {true, false})
    {
        const std::span<const rc::RenderPort> pins = input ? card.ports.inputs : card.ports.outputs;
        for (size_t i = 0; i < pins.size(); ++i)
        {
            const rc::RenderPort& pin = pins[i];
            const ImVec2          p   = card.Pin(origin, scale, input, i);
            const bool            missing =
                input && std::ranges::find(card.step->inputs, pin.name, &rc::RenderConnection::name) == card.step->inputs.end();
            const ImU32 color = card.failed && pin.name == document.diagnostic.port ? error
                              : input && source ? (pin.Accepts(*source) ? Style::Queues[1] : Style::Secondary)
                              : missing         ? Style::Queues[2]
                              : input           ? Style::Brand
                                                : accent;
            draw.AddCircleFilled(p, 5 * scale, color);
            if (missing)
            {
                draw.AddCircleFilled(p, 2.6f * scale, Style::Body);
            }
            if (Row * scale >= ImGui::GetFontSize() + 1)
            {
                const std::string label = Shorten(nullptr, pin.name.ToString(), (Width * 0.5f - 15) * scale);
                const float       x     = input ? p.x + 11 * scale : p.x - 11 * scale - ImGui::CalcTextSize(label.c_str()).x;
                Text(draw, nullptr, ImVec2(x, p.y - ImGui::GetFontSize() * 0.5f), color, label.c_str());
            }
        }
    }
}

HeapVector<Card> Cards(FeatureGraphDocument& document, const rc::RDGDebugSnapshot& capture)
{
    FeatureGraphLayout& layout = document.Layout();
    HeapVector<Card>    cards;
    cards.reserve(document.Steps().size() + 1);
    cards.push_back({{}, layout.nodes[""], {{}, document.Inputs(), {}}});
    // First placement follows producer columns. Saved and manually positioned
    // cards keep their coordinates even if the wiring is changed afterwards.
    HashMap<NameID, size_t> columns;
    HashMap<size_t, float>  nextY;
    for (const rc::RenderStep& step : document.Steps())
    {
        size_t column = 1;
        for (const rc::RenderConnection& input : step.inputs)
        {
            const auto producer = columns.find(input.source.instance);
            if (producer != columns.end())
            {
                column = std::max(column, producer->second + 1);
            }
        }
        columns[step.name]         = column;
        const std::string id       = step.name.ToString();
        const std::string instance = document.Instance(step.name);
        const bool        inactive =
            capture.accepted && std::ranges::none_of(capture.passes, [&instance](const rc::RDGDebugPass& pass) {
                return MatchesFeature(pass.featureInstance, instance);
            });
        FeatureNodeLayout& node =
            layout.nodes.try_emplace(id, FeatureNodeLayout{float(column) * 316, nextY[column]}).first->second;
        cards.push_back(
            {step.name, node, document.Ports(step.type), &step, inactive, instance == document.diagnostic.instance});
        nextY[column] = std::max(nextY[column], node.y + cards.back().Height() + 36);
    }
    return cards;
}

void Fit(FeatureGraphLayout& layout, const HeapVector<Card>& cards, ImVec2 size)
{
    ImVec2 first(FLT_MAX, FLT_MAX), last(-FLT_MAX, -FLT_MAX);
    for (const Card& card : cards)
    {
        first.x = std::min(first.x, card.layout.x);
        first.y = std::min(first.y, card.layout.y);
        last.x  = std::max(last.x, card.layout.x + Width);
        last.y  = std::max(last.y, card.layout.y + card.Height());
    }
    layout.zoom = std::clamp(std::min((size.x - 40) / (last.x - first.x), (size.y - 40) / (last.y - first.y)) / EditorScale(),
                             0.05f, 1.0f);
    layout.x    = (size.x - (first.x + last.x) * layout.zoom * EditorScale()) * 0.5f;
    layout.y    = (size.y - (first.y + last.y) * layout.zoom * EditorScale()) * 0.5f;
}
} // namespace

void FeatureGraphView::DrawCanvas(const rc::RDGDebugSnapshot& capture)
{
    FeatureGraphLayout& layout = document.Layout();
    const bool          fit    = ImGui::Button("Fit");
    ImGui::SameLine();
    const bool reset = ImGui::Button("100%");
    ImGui::SameLine();
    ImGui::TextDisabled("%d%%", int(layout.zoom * 100));
    const ImVec2 top       = ImGui::GetCursorScreenPos();
    const ImVec2 available = ImGui::GetContentRegionAvail();
    m_canvasSize           = ImVec2(std::max(1.0f, available.x), std::max(1.0f, available.y));
    const ImVec2 bottom(top.x + m_canvasSize.x, top.y + m_canvasSize.y);
    ImGui::InvisibleButton("CanvasInput", m_canvasSize,
                           ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight
                               | ImGuiButtonFlags_MouseButtonMiddle);
    const bool     hovered = ImGui::IsItemHovered();
    const ImGuiIO& io      = ImGui::GetIO();
    if (ImGui::BeginDragDropTarget())
    {
        if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("FEATURE_TYPE"))
        {
            const float scale = layout.zoom * EditorScale();
            document.Add(*static_cast<const NameID*>(payload->Data), (io.MousePos.x - top.x - layout.x) / scale - Width / 2,
                         (io.MousePos.y - top.y - layout.y) / scale - Header / 2);
        }
        ImGui::EndDragDropTarget();
    }
    HeapVector<Card> cards = Cards(document, capture);
    if (fit)
    {
        Fit(layout, cards, m_canvasSize);
    }
    if (document.focus || reset)
    {
        const auto card = std::ranges::find(cards, document.selected, &Card::name);
        if (card != cards.end())
        {
            layout.zoom = 1;
            layout.x    = m_canvasSize.x / 2 - (card->layout.x + Width / 2) * EditorScale();
            layout.y    = m_canvasSize.y / 2 - (card->layout.y + card->Height() / 2) * EditorScale();
        }
        document.focus = false;
    }
    if (hovered && io.MouseWheel != 0)
    {
        const float zoom  = std::clamp(layout.zoom * std::pow(1.15f, io.MouseWheel), 0.05f, 2.0f);
        layout.x         += (io.MousePos.x - top.x - layout.x) * (1 - zoom / layout.zoom);
        layout.y         += (io.MousePos.y - top.y - layout.y) * (1 - zoom / layout.zoom);
        layout.zoom       = zoom;
    }
    if (ImGui::IsItemActive() && ImGui::IsMouseDragging(ImGuiMouseButton_Middle))
    {
        layout.x += io.MouseDelta.x;
        layout.y += io.MouseDelta.y;
    }
    const ImVec2 origin(top.x + layout.x, top.y + layout.y);
    const float  scale = layout.zoom * EditorScale();
    const Hit    hit   = hovered ? HitTest(cards, origin, scale) : Hit{};
    if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
    {
        document.selected = hit.card ? hit.card->name : NameID{};
        if (hit.pin && !hit.input)
        {
            m_wire = {hit.card->name, hit.pin->name};
        }
        else if (hit.card && !hit.pin)
        {
            m_dragHost = hit.card->name.IsNone();
            m_dragged  = hit.card->name;
        }
    }
    if (hit.pin && hit.input && ImGui::IsMouseClicked(ImGuiMouseButton_Right))
    {
        document.Connect({}, hit.card->name, hit.pin->name);
    }
    if ((m_dragHost || !m_dragged.IsNone()) && ImGui::IsMouseDragging(ImGuiMouseButton_Left))
    {
        FeatureNodeLayout& node  = layout.nodes[m_dragged.ToString()];
        node.x                  += io.MouseDelta.x / scale;
        node.y                  += io.MouseDelta.y / scale;
        document.dirty           = true;
    }
    ImVec2                wireStart;
    const rc::RenderPort* source = m_wire.port.IsNone() ? nullptr : FindSource(cards, m_wire, origin, scale, wireStart);
    if (hit.pin)
    {
        const NameID type = document.graph.registry.HostName(hit.pin->type);
        ImGui::SetTooltip("%s   %s", hit.pin->name.CStr(), type.IsNone() ? hit.pin->type.name() : type.CStr());
    }
    if (!ImGui::IsMouseDown(ImGuiMouseButton_Left))
    {
        if (source && hit.pin && hit.input && ImGui::IsMouseReleased(ImGuiMouseButton_Left))
        {
            if (hit.pin->Accepts(*source) && m_wire.instance != hit.card->name)
            {
                document.Connect(m_wire, hit.card->name, hit.pin->name);
                document.selected = hit.card->name;
            }
            else
            {
                document.status     = "Connection rejected. The previous wire is unchanged.";
                document.diagnostic = {NameID(document.Instance(hit.card->name)), hit.pin->name,
                                       "Choose a compatible output from a different node."};
            }
        }
        m_wire     = {};
        m_dragged  = {};
        m_dragHost = false;
    }
    ImDrawList& draw = *ImGui::GetWindowDrawList();
    draw.PushClipRect(top, bottom, true);
    draw.AddRectFilled(top, bottom, Style::Canvas);
    const float pitch = std::max(16.0f, 32 * scale);
    for (float x = top.x + std::fmod(layout.x, pitch); x < bottom.x; x += pitch)
    {
        for (float y = top.y + std::fmod(layout.y, pitch); y < bottom.y; y += pitch)
        {
            draw.AddCircleFilled({x, y}, 1, Alpha(Style::Secondary, 0.16f), 4);
        }
    }
    DrawWires(cards, origin, scale, document.selected);
    for (const Card& card : cards)
    {
        DrawCard(card, origin, scale, document, source);
    }
    if (source && !m_wire.port.IsNone())
    {
        Wire(draw, wireStart, io.MousePos, Style::Brand, 2);
    }
    draw.PopClipRect();
}
} // namespace zen::editor
