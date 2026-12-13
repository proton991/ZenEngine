#pragma once
#include "ZenFoundation/Templates/HashMap.h"
#include "ZenRender/Renderer/RenderPipeline.h"
#include <filesystem>

namespace zen::editor
{
// The draft is the renderer's graph. Layout belongs to the definition, while
// selection and pass attribution use a fully qualified instance path.
struct FeatureNodeLayout
{
    float       x{0};
    float       y{0};
    std::string label;
    std::string comment;
    std::string group;
};

struct FeatureGraphLayout
{
    float                                   x{24};
    float                                   y{24};
    float                                   zoom{0.85f};
    HashMap<std::string, FeatureNodeLayout> nodes;
};

struct FeaturePorts
{
    std::span<const rc::RenderPort>      inputs;
    std::span<const rc::RenderPort>      outputs;
    std::span<const rc::RenderParameter> defaults;
};

class FeatureGraphDocument
{
public:
    bool New(bool empty = false);
    bool Load();
    bool Save();
    bool PollReload();
    bool CanWatch() const
    {
        return !file.empty() && m_trackedFile == file;
    }
    void Edited();
    void RequestPreview();
    void PreviewResult(bool installed, rc::RenderDiagnostic result);

    rc::RenderSubgraph*               Group();
    HeapVector<rc::RenderStep>&       Steps();
    const HeapVector<rc::RenderPort>& Inputs();
    FeaturePorts                      Ports(NameID type);
    FeatureGraphLayout&               Layout();
    rc::RenderStep*                   Selected();
    // A trailing slash opens a group. An empty path opens the root.
    bool        Select(std::string_view path);
    std::string Instance(NameID name) const;
    void        Add(NameID type, float x, float y);
    void        RemoveSelected();
    void        WrapSelected();
    void        Connect(rc::RenderSource source, NameID target, NameID input);
    void        SetSource(HeapVector<rc::RenderConnection>& connections, NameID port, rc::RenderSource source);

    rc::RenderPipeline   graph;
    rc::RenderDiagnostic diagnostic;
    std::string          file{"Scene.zenpipeline"};
    std::string          status;
    bool                 watch{false};
    bool                 dirty{false};
    bool                 previewRequested{false};
    bool                 focus{false};
    NameID               selected;
    std::string          scope;

private:
    void                                     Reset(rc::RenderPipeline pipeline);
    void                                     TrackFile(std::filesystem::file_time_type stamp);
    NameID                                   m_definition;
    HashMap<std::string, FeatureGraphLayout> m_layouts;
    std::string                              m_trackedFile;
    std::filesystem::file_time_type          m_modified{};
};

// Nested instances are delimited by '/'. A prefix alone could confuse
// 'Lighting' with 'Lighting2' when both emit passes with the same name.
bool MatchesFeature(std::string_view label, std::string_view instance);
} // namespace zen::editor
