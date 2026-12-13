#pragma once
#include "Editor/Model/FeatureGraphDocument.h"
#include "ZenRender/RDG/RDGDebugSnapshot.h"
#include "imgui.h"

namespace zen::editor
{
class FeatureGraphView
{
public:
    // Returns the qualified instance to highlight in the execution inspector.
    std::string          Draw(const rc::RDGDebugSnapshot& capture);
    FeatureGraphDocument document;

private:
    void        DrawToolbar();
    void        DrawLibrary();
    void        LibraryItem(NameID type);
    void        DrawCanvas(const rc::RDGDebugSnapshot& capture);
    std::string DrawInspector(const rc::RDGDebugSnapshot& capture);
    void        DrawParameters(rc::RenderStep& step, const FeaturePorts& type);
    void        DrawConnections(rc::RenderStep& step, const FeaturePorts& type);
    void        DrawSource(HeapVector<rc::RenderConnection>& bindings, const rc::RenderPort& port, NameID target);

    ImGuiTextFilter  m_filter;
    ImVec2           m_canvasSize;
    NameID           m_dragged;
    rc::RenderSource m_wire;
    bool             m_dragHost{false};
};
} // namespace zen::editor
