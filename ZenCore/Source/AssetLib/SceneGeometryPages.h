#pragma once
#include "AssetLib/SceneAsset.h"
#include "ZenAsset/Reader/GeometryPages.h"
#include "SceneGraph/SubMesh.h"
#include <array>

namespace zen::asset
{
struct LoadedScene;

struct GeometryRange
{
    uint32_t firstVertex{0};
    uint32_t firstIndex{0};
};

struct GeometrySection
{
    uint32_t      model{0};
    uint32_t      firstPage{0};
    uint32_t      levelCount{0};
    GeometryRange fallback;
    // Borrowed from the loaded scene. Only the render owner may update
    // ranges. Decode workers use the immutable model data exclusively.
    HeapVector<sg::SubMesh*> bindings;
    HeapVector<uint32_t>     placements;
    void                     Bind(GeometryRange range, const zenasset::GeometryLevel& level) const;
};

struct GeometryModel
{
    zenasset::PackageIdentity revision;
    zenasset::PackageIdentity pageRevision;
    zenasset::GeometryPages   pages;
    // Model-local mesh indices follow manifest order. Vertex and index
    // offsets in the assembled model instead follow decoder completion.
    uint32_t                firstMesh{0};
    std::array<uint32_t, 2> uvSlots{0, 1};
};

struct GeometryStreams
{
    HeapVector<Vertex>                   vertices;
    HeapVector<uint32_t>                 indices;
    HeapVector<VertexTextureCoordinates> coordinates;
    uint32_t                             uvRowSize{0};
    bool Append(const GeometryModel& model, const zenasset::GeometryPage& page, HeapVector<Vec2>* packed = nullptr);
};

// Filled by a single importer, then immutable for all page readers. The
// directory is selected explicitly and is never taken from model metadata.
struct SceneGeometryPages
{
    std::string                 directory;
    HeapVector<GeometryModel>   models;
    HeapVector<GeometrySection> sections;

    zenasset::Status                         PrepareFallbacks(LoadedScene& loaded, const zenasset::Cancellation& cancellation);
    std::span<const zenasset::GeometryLevel> Levels(const GeometrySection& section) const
    {
        return models[section.model].pages.Levels().subspan(section.firstPage, section.levelCount);
    }

    zenasset::Status AddModel(const std::string&               path,
                              zenasset::PackageIdentity        revision,
                              const SceneAsset&                model,
                              const zenasset::SceneReadLimits& limits,
                              const zenasset::Cancellation&    cancellation,
                              uint32_t                         firstMesh = 0,
                              const HeapVector<uint32_t>*      uvSlots   = nullptr);
};
} // namespace zen::asset
