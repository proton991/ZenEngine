#include "Editor/Model/FeatureGraphDocument.h"
#include "ZenRender/Renderer/ScenePipeline.h"
#include "Runtime/RuntimeLaunchSettings.h"
#include <algorithm>
#include <cmath>
#include <fstream>
#include <iomanip>
#include <limits>
#include <sstream>

namespace zen::editor
{
namespace
{
namespace fs  = std::filesystem;
using Layouts = HashMap<std::string, FeatureGraphLayout>;

template <class T> T* Find(HeapVector<T>& values, NameID name)
{
    const auto it = std::find_if(values.begin(), values.end(), [name](const T& item) { return item.name == name; });
    return it == values.end() ? nullptr : it;
}

template <class T> FeaturePorts Contract(const T& type)
{
    return {type.inputs, type.outputs, type.defaults};
}

void Disconnect(HeapVector<rc::RenderConnection>& connections, NameID instance)
{
    const auto removed = std::remove_if(connections.begin(), connections.end(), [instance](const rc::RenderConnection& value) {
        return value.source.instance == instance;
    });
    connections.erase(removed, connections.end());
}

bool ReadFile(const fs::path& file, std::string& data)
{
    // Check the file size before allocating from a path entered in the editor.
    std::error_code error;
    const uintmax_t size = fs::file_size(file, error);
    bool            ok   = !error && size > 0 && size <= rc::RenderPipeline::kMaxAssetBytes;
    if (ok)
    {
        std::ifstream stream(file, std::ios::binary);
        data.resize(static_cast<size_t>(size));
        ok = bool(stream.read(data.data(), static_cast<std::streamsize>(size)))
          && stream.peek() == std::char_traits<char>::eof();
    }
    return ok;
}

fs::path LayoutFile(fs::path file)
{
    file += ".layout";
    return file;
}

std::string SerializeLayout(const Layouts& layouts)
{
    std::ostringstream text;
    text.imbue(std::locale::classic());
    text << "ZenFeatureLayout1\n" << std::setprecision(std::numeric_limits<float>::max_digits10);
    for (const Layouts::value_type& entry : layouts)
    {
        const std::string&        name   = entry.first;
        const FeatureGraphLayout& layout = entry.second;
        text << "graph " << std::quoted(name) << ' ' << layout.x << ' ' << layout.y << ' ' << layout.zoom << '\n';
        for (const HashMap<std::string, FeatureNodeLayout>::value_type& item : layout.nodes)
        {
            const std::string&       id   = item.first;
            const FeatureNodeLayout& node = item.second;
            text << "node " << std::quoted(id) << ' ' << node.x << ' ' << node.y << ' ' << std::quoted(node.label) << ' '
                 << std::quoted(node.comment) << ' ' << std::quoted(node.group) << '\n';
        }
    }
    return text.str();
}

bool Position(std::istream& stream, float& x, float& y)
{
    return (stream >> x >> y) && std::abs(x) < 1e7f && std::abs(y) < 1e7f;
}

void LoadLayout(const fs::path& file, Layouts& layouts)
{
    std::string data;
    if (ReadFile(LayoutFile(file), data))
    {
        std::istringstream text(data);
        text.imbue(std::locale::classic());
        std::string         token;
        bool                valid = text >> token && token == "ZenFeatureLayout1";
        Layouts             candidate;
        FeatureGraphLayout* layout = nullptr;
        while (valid && text >> token)
        {
            std::string name;
            valid = bool(text >> std::quoted(name));
            if (valid && token == "graph")
            {
                layout = &candidate[name];
                valid =
                    Position(text, layout->x, layout->y) && text >> layout->zoom && layout->zoom >= 0.05f && layout->zoom <= 3;
            }
            else if (valid && layout && token == "node")
            {
                FeatureNodeLayout& node = layout->nodes[name];
                valid                   = Position(text, node.x, node.y)
                                       && text >> std::quoted(node.label) >> std::quoted(node.comment) >> std::quoted(node.group);
            }
            else
            {
                valid = false;
            }
        }
        if (valid && text.eof())
        {
            layouts = std::move(candidate);
        }
    }
}
} // namespace

bool MatchesFeature(std::string_view label, std::string_view instance)
{
    return !instance.empty() && label.starts_with(instance)
        && (label.size() == instance.size() || label[instance.size()] == '/');
}

void FeatureGraphDocument::Reset(rc::RenderPipeline pipeline)
{
    graph = std::move(pipeline);
    m_layouts.clear();
    Select({});
    diagnostic       = {};
    dirty            = false;
    previewRequested = false;
}

bool FeatureGraphDocument::New(bool empty)
{
    rc::RenderPipeline pipeline;
    const bool         valid = rc::CreateScenePipeline(pipeline);
    if (valid)
    {
        if (empty)
        {
            pipeline.steps.clear();
            pipeline.results.clear();
            pipeline.subgraphs.clear();
        }
        Reset(std::move(pipeline));
        m_trackedFile.clear();
        watch  = false;
        dirty  = empty;
        status = "Preview applies the draft to the scene and Play.";
    }
    else
    {
        status = "Could not register the scene features.";
    }
    return valid;
}

void FeatureGraphDocument::TrackFile(fs::file_time_type stamp)
{
    m_trackedFile = file;
    m_modified    = stamp;
}

bool FeatureGraphDocument::Save()
{
    std::string    bytes;
    const fs::path path  = fs::u8path(file);
    bool           saved = graph.Save(bytes, status);
    if (saved)
    {
        saved = !file.empty() && runtime::WriteRuntimeFileAtomically(path, bytes);
        if (saved)
        {
            std::error_code error;
            TrackFile(fs::last_write_time(path, error));
            const std::string layout = SerializeLayout(m_layouts);
            saved                    = layout.size() <= rc::RenderPipeline::kMaxAssetBytes
                                    && runtime::WriteRuntimeFileAtomically(LayoutFile(path), layout);
            dirty                    = !saved;
            status                   = saved ? "Saved graph and layout." : "Graph saved. Layout write failed.";
        }
        else
        {
            status = "Could not write the graph file.";
        }
    }
    return saved;
}

bool FeatureGraphDocument::Load()
{
    const fs::path path = fs::u8path(file);
    // A replacement during parsing must still be visible to the next poll.
    std::error_code          error;
    const fs::file_time_type stamp = fs::last_write_time(path, error);
    std::string              bytes;
    rc::RenderPipeline       candidate;
    bool                     loaded = !error && ReadFile(path, bytes);
    if (!loaded)
    {
        status = "Cannot read the asset. Check the file path and size.";
    }
    else
    {
        loaded = candidate.Load(bytes, graph.registry, status);
        if (loaded)
        {
            Reset(std::move(candidate));
            TrackFile(stamp);
            LoadLayout(path, m_layouts);
            status = "Loaded draft. Preview to install.";
        }
    }
    return loaded;
}

bool FeatureGraphDocument::PollReload()
{
    bool changed = false;
    if (watch && CanWatch())
    {
        std::error_code          error;
        const fs::file_time_type stamp = fs::last_write_time(fs::u8path(file), error);
        if (!error && stamp != m_modified)
        {
            if (dirty)
            {
                changed = true;
                watch   = false;
                status  = "File changed with local edits. Watch stopped. Save or load to resolve.";
            }
            else
            {
                // Retry incomplete writes without repeatedly reporting the same error.
                const std::string previous = status;
                const bool        loaded   = Load();
                changed                    = loaded || status != previous;
                if (loaded)
                {
                    RequestPreview();
                }
            }
        }
    }
    return changed;
}

void FeatureGraphDocument::Edited()
{
    dirty            = true;
    diagnostic       = {};
    previewRequested = false;
    status           = "Draft modified. Preview to install.";
}

void FeatureGraphDocument::RequestPreview()
{
    previewRequested = graph.Validate(diagnostic);
    status           = previewRequested ? "Waiting for the next frame." : "Validation failed. Current preview retained.";
    if (!previewRequested && !diagnostic.instance.IsNone())
    {
        Select(diagnostic.instance);
    }
}

void FeatureGraphDocument::PreviewResult(bool installed, rc::RenderDiagnostic result)
{
    previewRequested = false;
    diagnostic       = std::move(result);
    status           = installed ? "Applied to the scene and Play." : "Install failed. Current preview retained.";
    if (!installed && !diagnostic.instance.IsNone())
    {
        Select(diagnostic.instance);
    }
}

rc::RenderSubgraph* FeatureGraphDocument::Group()
{
    return m_definition.IsNone() ? nullptr : Find(graph.subgraphs, m_definition);
}

HeapVector<rc::RenderStep>& FeatureGraphDocument::Steps()
{
    rc::RenderSubgraph* group = Group();
    return group ? group->steps : graph.steps;
}

const HeapVector<rc::RenderPort>& FeatureGraphDocument::Inputs()
{
    rc::RenderSubgraph* group = Group();
    return group ? group->inputs : graph.inputs;
}

FeaturePorts FeatureGraphDocument::Ports(NameID type)
{
    FeaturePorts ports{};
    if (const rc::RenderFeatureType* feature = graph.registry.Find(type))
    {
        ports = Contract(*feature);
    }
    else if (const rc::RenderSubgraph* group = Find(graph.subgraphs, type))
    {
        ports = Contract(*group);
    }
    return ports;
}

FeatureGraphLayout& FeatureGraphDocument::Layout()
{
    return m_layouts[m_definition.ToString()];
}

rc::RenderStep* FeatureGraphDocument::Selected()
{
    return Find(Steps(), selected);
}

bool FeatureGraphDocument::Select(std::string_view path)
{
    std::string_view    remaining = path;
    rc::RenderSubgraph* group     = nullptr;
    NameID              selection;
    bool                valid = true;
    while (valid && !remaining.empty())
    {
        const size_t                      slash = remaining.find('/');
        const std::string_view            part  = remaining.substr(0, slash);
        const HeapVector<rc::RenderStep>& steps = group ? group->steps : graph.steps;
        const auto                        step =
            std::find_if(steps.begin(), steps.end(), [part](const rc::RenderStep& value) { return part == value.name; });
        valid = !part.empty() && step != steps.end();
        if (valid)
        {
            selection = step->name;
            if (slash != std::string_view::npos)
            {
                group = Find(graph.subgraphs, step->type);
                valid = group != nullptr;
                remaining.remove_prefix(slash + 1);
                selection = {};
            }
            else
            {
                break;
            }
        }
    }
    if (valid)
    {
        scope        = std::string(path.substr(0, path.size() - remaining.size()));
        selected     = selection;
        m_definition = group ? group->name : NameID{};
        focus        = !selected.IsNone();
    }
    return valid;
}

std::string FeatureGraphDocument::Instance(NameID name) const
{
    return scope + name.ToString();
}

void FeatureGraphDocument::Add(NameID type, float x, float y)
{
    HeapVector<rc::RenderStep>& steps = Steps();
    NameID                      id    = type;
    for (size_t i = 2; Find(steps, id); ++i)
    {
        id = NameID(type.ToString() + std::to_string(i));
    }
    rc::RenderStep step{id, type};
    // Host pins with an unambiguous name and contract can be wired immediately.
    for (const rc::RenderPort& input : Ports(type).inputs)
    {
        for (const rc::RenderPort& host : Inputs())
        {
            if (input.name == host.name && input.Accepts(host))
            {
                step.inputs.push_back({input.name, {{}, host.name}});
            }
        }
    }
    steps.push_back(std::move(step));
    Layout().nodes[id.ToString()] = {x, y};
    selected                      = id;
    Edited();
}

void FeatureGraphDocument::RemoveSelected()
{
    rc::RenderStep* step = Selected();
    if (step)
    {
        HeapVector<rc::RenderStep>& steps = Steps();
        steps.erase(step);
        for (rc::RenderStep& other : steps)
        {
            Disconnect(other.inputs, selected);
            Disconnect(other.bypass, selected);
        }
        if (rc::RenderSubgraph* group = Group())
        {
            Disconnect(group->results, selected);
        }
        else
        {
            const auto removed = std::remove_if(graph.results.begin(), graph.results.end(),
                                                [this](const rc::RenderSource& output) { return output.instance == selected; });
            graph.results.erase(removed, graph.results.end());
        }
        Layout().nodes.erase(selected.ToString());
        selected = {};
        Edited();
    }
}

void FeatureGraphDocument::WrapSelected()
{
    rc::RenderStep*              step    = Selected();
    const rc::RenderFeatureType* feature = step ? graph.registry.Find(step->type) : nullptr;
    if (feature)
    {
        rc::RenderSubgraph group;
        const std::string  base = step->type.ToString() + "Group";
        group.name              = NameID(base);
        for (size_t i = 2; Find(graph.subgraphs, group.name) || graph.registry.Find(group.name); ++i)
        {
            group.name = NameID(base + std::to_string(i));
        }
        group.inputs   = feature->inputs;
        group.outputs  = feature->outputs;
        group.defaults = feature->defaults;
        rc::RenderStep child{feature->name, feature->name};
        for (const rc::RenderPort& input : group.inputs)
        {
            child.inputs.push_back({input.name, {{}, input.name}});
        }
        for (const rc::RenderPort& output : group.outputs)
        {
            group.results.push_back({output.name, {child.name, output.name}});
        }
        for (const rc::RenderParameter& parameter : group.defaults)
        {
            child.parameters.push_back({parameter.name, parameter.value, {}, {}, parameter.name});
        }
        group.steps.push_back(std::move(child));
        step->type = group.name;
        graph.subgraphs.push_back(std::move(group));
        Edited();
    }
}

void FeatureGraphDocument::Connect(rc::RenderSource source, NameID target, NameID input)
{
    if (rc::RenderStep* step = Find(Steps(), target))
    {
        SetSource(step->inputs, input, source);
    }
}

void FeatureGraphDocument::SetSource(HeapVector<rc::RenderConnection>& connections, NameID port, rc::RenderSource source)
{
    rc::RenderConnection* binding = Find(connections, port);
    if (source.port.IsNone())
    {
        if (binding)
        {
            connections.erase(binding);
            Edited();
        }
    }
    else
    {
        if (binding)
        {
            binding->source = source;
        }
        else
        {
            connections.push_back({port, source});
        }
        Edited();
    }
}
} // namespace zen::editor
