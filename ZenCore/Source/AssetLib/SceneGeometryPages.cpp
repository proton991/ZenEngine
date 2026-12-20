#include "AssetLib/SceneGeometryPages.h"
#include "AssetLib/SceneLoader.h"
#include "AssetLib/ProcessedSceneIO.h"
#include "ZenFoundation/Templates/HashMap.h"
#include "AssetLib/AssetPaths.h"
#include "ZenAsset/Format/Utf8.h"
#include <filesystem>

namespace zen::asset
{
namespace
{
bool Matches(const SceneAsset& scene, const zenasset::GeometryLevel& level)
{
    bool valid = level.mesh < scene.meshes.size() && level.primitive < scene.meshes[level.mesh].primitives.size();
    if (valid)
    {
        const MeshPrimitiveAsset& section = scene.meshes[level.mesh].primitives[level.primitive];
        valid = section.material.value == level.material.value && section.materialSlot == level.materialSlot
             && section.topology == MeshTopology::Triangles && section.vertexCount == level.vertexCount
             && section.indexCount == level.indexCount && section.influences.empty() && !section.flatNormals;
    }
    return valid;
}
} // namespace

zenasset::Status SceneGeometryPages::AddModel(const std::string&               path,
                                              zenasset::PackageIdentity        revision,
                                              const SceneAsset&                model,
                                              const zenasset::SceneReadLimits& limits,
                                              const zenasset::Cancellation&    cancellation,
                                              uint32_t                         firstMesh,
                                              const HeapVector<uint32_t>*      uvSlots)
{
    zenasset::Status status;
    GeometryModel    candidate;
    if (directory.empty() || directory.find('\0') != std::string::npos || !zenasset::IsValidUtf8(directory))
    {
        status = {zenasset::StatusCode::InvalidArgument, "Invalid geometry page directory"};
    }
    else
    {
        std::filesystem::path file = std::filesystem::u8path(path).filename();
        file.replace_extension(".zengeo");
        const std::string             location = PathToUtf8(std::filesystem::u8path(directory) / file);
        const zenasset::PackageResult opened   = zenasset::OpenPackage(location, limits.package, &cancellation);
        status                                 = opened.status;
        if (status.Succeeded())
        {
            status                 = candidate.pages.Open(opened.package, revision, limits, &cancellation);
            candidate.pageRevision = opened.package->Identity();
        }
        if (!status.Succeeded())
        {
            status.message = "Geometry pages " + location + ": " + status.message;
        }
    }
    if (status.Succeeded() && !candidate.pages.Levels().empty())
    {
        candidate.firstMesh = firstMesh;
        candidate.revision  = revision;
        if (uvSlots)
        {
            candidate.uvSlots.fill(UINT32_MAX);
            for (size_t i = 0; i < candidate.uvSlots.size() && i < uvSlots->size(); ++i)
            {
                candidate.uvSlots[i] = (*uvSlots)[i];
            }
        }
        for (const zenasset::GeometryLevel& level : candidate.pages.Levels())
        {
            if (level.mesh > UINT32_MAX - firstMesh || (!level.level && !Matches(model, level)))
            {
                status = {zenasset::StatusCode::InvalidData, "Geometry pages disagree with the model section"};
                break;
            }
        }
        if (status.Succeeded())
        {
            models.push_back(std::move(candidate));
        }
    }
    return status;
}
namespace
{
uint64_t SectionKey(uint32_t mesh, uint32_t primitive)
{
    return (uint64_t(mesh) << 32) | primitive;
}

struct FixedBinding
{
    sg::SubMesh* part;
    uint32_t     firstIndex;
};

// Build the unpaged prefix once. Never duplicate a range for an instance
// that overrides its materials, or a vertex used in multiple fixed ranges.
struct FixedGeometry
{
    HeapVector<FixedBinding>    bindings;
    HashMap<uint64_t, uint32_t> ranges;
    HeapVector<uint32_t>        remap;

    bool Append(sg::SubMesh& part, const LoadedScene& source, GeometryStreams& output)
    {
        const uint32_t first = part.GetFirstIndex();
        const uint32_t count = part.GetIndexCount();
        bool           valid = first <= source.indices.size() && count <= source.indices.size() - first;
        const uint64_t key   = (uint64_t(first) << 32) | count;
        const auto     found = ranges.find(key);
        uint32_t       start = 0;
        if (found != ranges.end())
        {
            start = found->second;
        }
        else if (valid && count <= UINT32_MAX - output.indices.size())
        {
            start = static_cast<uint32_t>(output.indices.size());
            ranges.emplace(key, start);
            const HeapVector<sg::VertexTextureCoordinates>& coordinates = source.scene->GetAssetData().vertexTexCoords;
            for (uint32_t i = 0; valid && i < count; ++i)
            {
                const uint32_t old = source.indices[first + i];
                valid              = old < remap.size();
                if (valid)
                {
                    if (remap[old] == UINT32_MAX)
                    {
                        remap[old] = static_cast<uint32_t>(output.vertices.size());
                        output.vertices.push_back(source.vertices[old]);
                        if (!coordinates.empty())
                        {
                            output.coordinates.push_back(coordinates[old]);
                        }
                    }
                    output.indices.push_back(remap[old]);
                }
            }
        }
        else
        {
            valid = false;
        }
        if (valid)
        {
            bindings.push_back({&part, start});
        }
        return valid;
    }
};

HashMap<uint64_t, uint32_t> IndexSections(SceneGeometryPages& catalog)
{
    HashMap<uint64_t, uint32_t> bySection;
    for (uint32_t model = 0; model < catalog.models.size(); ++model)
    {
        const GeometryModel&                           source = catalog.models[model];
        const std::span<const zenasset::GeometryLevel> levels = source.pages.Levels();
        for (uint32_t i = 0; i < levels.size(); ++i)
        {
            const zenasset::GeometryLevel& level = levels[i];
            if (!level.level)
            {
                const uint64_t key = SectionKey(source.firstMesh + level.mesh, level.primitive);
                bySection.emplace(key, static_cast<uint32_t>(catalog.sections.size()));
                GeometrySection section;
                section.model     = model;
                section.firstPage = i;
                catalog.sections.push_back(std::move(section));
            }
            ++catalog.sections.back().levelCount;
        }
    }
    return bySection;
}
} // namespace

void GeometrySection::Bind(GeometryRange range, const zenasset::GeometryLevel& level) const
{
    for (sg::SubMesh* part : bindings)
    {
        part->SetFirstIndex(range.firstIndex);
        part->SetIndexCount(level.indexCount);
        part->SetVertexCount(level.vertexCount);
    }
}

bool GeometryStreams::Append(const GeometryModel& model, const zenasset::GeometryPage& page, HeapVector<Vec2>* packed)
{
    const bool fits =
        page.vertices.size() <= UINT32_MAX - vertices.size() && page.indices.size() <= UINT32_MAX - indices.size();
    if (fits)
    {
        const uint32_t base = static_cast<uint32_t>(vertices.size());
        for (const zenasset::Vertex& native : page.vertices)
        {
            Vertex     vertex = AdaptProcessedVertex(native);
            const Vec2 uv[2]  = {vertex.uv0, vertex.uv1};
            vertex.uv0        = Vec2(0);
            vertex.uv1        = Vec2(0);
            Vec2* row         = nullptr;
            if (uvRowSize)
            {
                if (packed)
                {
                    const size_t start = packed->size();
                    packed->resize(start + uvRowSize);
                    row = packed->data() + start;
                }
                else
                {
                    row = coordinates.emplace_back(uvRowSize).data();
                }
                std::fill_n(row, uvRowSize, Vec2(0));
            }
            for (size_t local = 0; local < 2; ++local)
            {
                const uint32_t slot = model.uvSlots[local];
                if (slot < uvRowSize)
                {
                    row[slot] = uv[local];
                }
                if (slot == 0)
                {
                    vertex.uv0 = uv[local];
                }
                else if (slot == 1)
                {
                    vertex.uv1 = uv[local];
                }
            }
            vertices.push_back(vertex);
        }
        for (uint32_t local : page.indices)
        {
            indices.push_back(base + local);
        }
    }
    return fits;
}

zenasset::Status SceneGeometryPages::PrepareFallbacks(LoadedScene& loaded, const zenasset::Cancellation& cancellation)
{
    zenasset::Status    status;
    sg::SceneAssetData& data = loaded.scene->GetAssetData();
    if (!models.empty() && data.deformations.empty())
    {
        const HashMap<uint64_t, uint32_t> lookup = IndexSections(*this);
        GeometryStreams                   output;
        output.uvRowSize = data.vertexTexCoords.empty() ? 0 : static_cast<uint32_t>(data.vertexTexCoordSets.size());
        FixedGeometry fixed;
        fixed.remap = HeapVector<uint32_t>(loaded.vertices.size(), UINT32_MAX);
        for (sg::SubMesh* part : loaded.scene->GetComponents<sg::SubMesh>())
        {
            const auto found = lookup.find(SectionKey(part->assetMesh, part->assetPrimitive));
            if (cancellation.IsCancelled())
            {
                status = {zenasset::StatusCode::Cancelled, "Geometry startup cancelled"};
                break;
            }
            if (found != lookup.end())
            {
                sections[found->second].bindings.push_back(part);
            }
            else if (!fixed.Append(*part, loaded, output))
            {
                status = {zenasset::StatusCode::InvalidData, "Invalid static geometry range"};
                break;
            }
        }
        for (const sg::Node* node : loaded.scene->GetRenderableNodes())
        {
            for (const sg::SubMesh* part : node->GetComponent<sg::Mesh>()->GetSubMeshes())
            {
                const auto found = lookup.find(SectionKey(part->assetMesh, part->assetPrimitive));
                if (found != lookup.end())
                {
                    sections[found->second].placements.push_back(node->GetRenderableIndex());
                }
            }
        }
        for (GeometrySection& section : sections)
        {
            if (!status.Succeeded())
            {
                break;
            }
            const GeometryModel&   model = models[section.model];
            zenasset::GeometryPage page;
            status           = model.pages.Read(section.firstPage + section.levelCount - 1, page, {}, &cancellation);
            section.fallback = {static_cast<uint32_t>(output.vertices.size()), static_cast<uint32_t>(output.indices.size())};
            if (status.Succeeded() && !output.Append(model, page))
            {
                status = {zenasset::StatusCode::ResourceLimit, "Coarse geometry exceeds 32-bit ranges"};
            }
        }
        if (status.Succeeded())
        {
            // All reads succeeded. Switch every alias together before the
            // scene becomes visible to either rendering or editing.
            for (const FixedBinding& fixedPart : fixed.bindings)
            {
                fixedPart.part->SetFirstIndex(fixedPart.firstIndex);
            }
            for (const GeometrySection& section : sections)
            {
                // Stable bounds cover all versions. A later page read verifies
                // the directory bounds against the actual decoded positions.
                for (sg::SubMesh* binding : section.bindings)
                {
                    for (const zenasset::GeometryLevel& level : Levels(section))
                    {
                        binding->GetAABB().SetMin(Vec3(level.bounds.min.x, level.bounds.min.y, level.bounds.min.z));
                        binding->GetAABB().SetMax(Vec3(level.bounds.max.x, level.bounds.max.y, level.bounds.max.z));
                    }
                }
                section.Bind(section.fallback, Levels(section).back());
            }
            loaded.vertices      = std::move(output.vertices);
            loaded.indices       = std::move(output.indices);
            data.vertexTexCoords = std::move(output.coordinates);
        }
    }
    return status;
}
} // namespace zen::asset
