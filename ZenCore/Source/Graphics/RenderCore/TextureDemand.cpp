#include "Graphics/RenderCore/TextureDemand.h"
#include "Graphics/RenderCore/RenderScene.h"
#include "SceneGraph/Texture.h"
#include <algorithm>
#include <cmath>
#include "Graphics/RenderCore/StreamingView.h"

namespace zen::rc
{
namespace
{
uint64_t DensityKey(uint32_t firstIndex, uint32_t indexCount)
{
    return (uint64_t(firstIndex) << 32) | indexCount;
}

float TriangleDensity(const RenderScene& scene, const ScenePrimitive& primitive, uint32_t set)
{
    const HeapVector<asset::Vertex>& vertices   = scene.GetVertices();
    const HeapVector<uint32_t>&      indices    = scene.GetIndices();
    double                           uvArea     = 0;
    double                           objectArea = 0;
    bool valid = primitive.topology == sg::MeshTopology::Triangles && primitive.firstIndex <= indices.size()
              && primitive.indexCount <= indices.size() - primitive.firstIndex && primitive.indexCount % 3 == 0;
    // Sum triangle areas instead of the UV bounding box, which can span seams
    // or repeated tiles. This is cached once per index range and UV set.
    for (size_t i = 0; valid && i < primitive.indexCount; i += 3)
    {
        Vec3 position[3];
        Vec2 uv[3];
        for (size_t corner = 0; corner < 3; ++corner)
        {
            const uint32_t v = indices[primitive.firstIndex + i + corner];
            if (v >= vertices.size())
            {
                valid = false;
                break;
            }
            position[corner] = Vec3(vertices[v].pos);
            uv[corner]       = set >= 2 ? scene.GetVertexUV(v, set) : set == 1 ? vertices[v].uv1 : vertices[v].uv0;
        }
        if (valid)
        {
            const float area = glm::length(glm::cross(position[1] - position[0], position[2] - position[0]));
            if (area > 0)
            {
                const Vec2 a  = uv[1] - uv[0];
                const Vec2 b  = uv[2] - uv[0];
                objectArea   += area;
                uvArea       += std::abs(a.x * b.y - a.y * b.x);
            }
        }
    }
    return valid && objectArea > 0 && std::isfinite(uvArea) ? static_cast<float>(std::sqrt(uvArea / objectArea)) : 0.0f;
}

float TexelScale(const sg::TextureTransformData& transform, const Vec2& dimensions)
{
    // Smallest singular value of the authored 2x2 UV transform in texels.
    // Offsets, page codes and sampler indices do not affect derivatives.
    const Vec2  u           = Vec2(transform.row0) * dimensions.x;
    const Vec2  v           = Vec2(transform.row1) * dimensions.y;
    const float trace       = glm::dot(u, u) + glm::dot(v, v);
    const float determinant = std::abs(u.x * v.y - u.y * v.x);
    const float largest =
        std::sqrt(0.5f * (trace + std::sqrt(std::max(0.0f, trace * trace - 4.0f * determinant * determinant))));
    return largest > 0 && std::isfinite(largest) ? determinant / largest : 0.0f;
}
} // namespace

TextureDemand::TextureDemand(const RenderScene& scene, const sg::Scene& source) : m_scene(scene)
{
    const HeapVector<uint32_t>&                  logical  = scene.GetStreamableTextureIndices();
    const HeapVector<sg::Texture*>               textures = source.GetComponents<sg::Texture>();
    HashMap<const asset::ImagePixels*, uint32_t> images;
    m_sizes        = HeapVector<Vec2>(logical.size(), Vec2(0));
    m_imageForSlot = HeapVector<uint32_t>(textures.size(), UINT32_MAX);
    m_history.resize(logical.size());
    m_demand.resize(logical.size());
    for (uint32_t i = 0; i < logical.size(); ++i)
    {
        const sg::Texture* texture = logical[i] < textures.size() ? textures[logical[i]] : nullptr;
        if (texture && texture->UsesSharedPixels())
        {
            images.emplace(texture->pixels.Get(), i);
            m_sizes[i] = Vec2(texture->width, texture->height);
        }
    }
    for (size_t i = 0; i < textures.size(); ++i)
    {
        if (textures[i] && textures[i]->UsesSharedPixels())
        {
            const auto it = images.find(textures[i]->pixels.Get());
            if (it != images.end())
            {
                m_imageForSlot[i] = it->second;
            }
        }
    }
    CollectUses();
}

float TextureDemand::UVDensity(const ScenePrimitive& primitive, uint32_t set)
{
    float density = 0;
    if (set < 2 || set < m_scene.GetUVSetCount())
    {
        const uint64_t     key    = DensityKey(primitive.firstIndex, primitive.indexCount);
        HeapVector<float>& cached = m_uvDensity[key];
        if (set >= cached.size())
        {
            const size_t previous = cached.size();
            cached.resize(size_t(set) + 1);
            std::fill(cached.begin() + previous, cached.end(), -1.0f);
        }
        if (cached[set] < 0)
        {
            cached[set] = TriangleDensity(m_scene, primitive, set);
        }
        density = cached[set];
    }
    return density;
}

void TextureDemand::Bind(const ScenePrimitive&           primitive,
                         int32_t                         texture,
                         uint32_t                        set,
                         const sg::TextureTransformData& transform,
                         bool                            coverage)
{
    if (texture >= 0 && static_cast<size_t>(texture) < m_imageForSlot.size())
    {
        const uint32_t image = m_imageForSlot[texture];
        if (image != UINT32_MAX)
        {
            const float density = UVDensity(primitive, set) * TexelScale(transform, m_sizes[image]);
            m_uses.push_back({image, density, coverage});
        }
    }
}

void TextureDemand::ReleaseGeometryRange(uint32_t firstIndex, uint32_t indexCount)
{
    // The geometry revision still rebuilds material uses. Unrelated page
    // ranges retain their UV density because their vertices are immutable.
    m_uvDensity.erase(DensityKey(firstIndex, indexCount));
    m_vertexGeneration = m_scene.GetVertexGeneration();
}

void TextureDemand::CollectUses()
{
    if (m_vertexGeneration != m_scene.GetVertexGeneration())
    {
        m_uvDensity.clear();
        m_vertexGeneration = m_scene.GetVertexGeneration();
    }
    m_geometryRevision = m_scene.GetGeometryRevision();
    m_surfaceRevision  = m_scene.GetSurfaceRevision();
    m_uses.clear();
    m_groups.clear();
    const HeapVector<sg::MaterialData>& materials = m_scene.GetMaterialsData();
    for (uint32_t instance = 0; instance < m_scene.GetInstanceCount(); ++instance)
    {
        const uint32_t count = m_scene.GetPrimitiveCount(instance);
        for (uint32_t part = 0; part < count; ++part)
        {
            const ScenePrimitive    primitive = m_scene.GetPrimitive(instance, part);
            const sg::MaterialData* material =
                primitive.material < materials.size() ? &materials[primitive.material] : primitive.fallback;
            if (!material)
            {
                continue;
            }
            const sg::MaterialData& m         = *material;
            const size_t            start     = m_uses.size();
            const bool              coverage  = m.surfaceProperties.y != 0;
            const bool              specGloss = m.surfaceProperties.w > 0.5f;
            const int32_t textures[] = {m.bcTexIndex, m.mrTexIndex, m.normalTexIndex, m.occlusionTexIndex, m.emissiveTexIndex};
            const int32_t sets[]     = {m.bcTexSet, m.mrTexSet, m.normalTexSet, m.aoTexSet, m.emissiveTexSet};
            for (uint32_t i = 0; i < std::size(textures); ++i)
            {
                Bind(primitive, textures[i], static_cast<uint32_t>(std::max(0, sets[i])), m.textureTransforms[i],
                     coverage && !specGloss && i == 0);
            }
            for (uint32_t i = 0; i < std::size(m.featureTextures); ++i)
            {
                const sg::MaterialTextureData& feature = m.featureTextures[i];
                const float                    index   = feature.properties.x;
                const float                    uv      = feature.properties.y;
                if (index >= 0 && index < static_cast<float>(m_imageForSlot.size()) && index < 2147483648.0f
                    && index == std::floor(index) && uv >= 0 && uv < 4294967296.0f && uv == std::floor(uv))
                {
                    Bind(primitive, static_cast<int32_t>(index), static_cast<uint32_t>(uv), feature.transform,
                         coverage && specGloss && i == static_cast<uint32_t>(sg::MaterialFeatureTexture::Diffuse));
                }
            }
            if (start != m_uses.size())
            {
                m_groups.push_back({instance, part, start, m_uses.size()});
            }
        }
    }
}

void TextureDemand::Stabilize(bool cut)
{
    for (size_t i = 0; i < m_demand.size(); ++i)
    {
        TextureMipDemand& request = m_demand[i];
        History&          history = m_history[i];
        const uint32_t    level   = request.firstLevel;
        // Require two views for a marginal one-level promotion. New visibility,
        // camera cuts and large deficits bypass the delay. Eviction is delayed
        // separately by the scheduler.
        if (!cut && request.visible == history.visible && history.published != UINT32_MAX && level < history.published
            && history.published - level == 1 && history.previous > level)
        {
            request.firstLevel = history.published;
        }
        history = {request.firstLevel, level, request.visible};
    }
}

const HeapVector<TextureMipDemand>& TextureDemand::Evaluate(const Mat4& view,
                                                            const Mat4& projection,
                                                            const Vec3& eye,
                                                            uint32_t    width,
                                                            uint32_t    height)
{
    if (m_scene.GetSurfaceRevision() != m_surfaceRevision || m_scene.GetGeometryRevision() != m_geometryRevision
        || m_vertexGeneration != m_scene.GetVertexGeneration())
    {
        CollectUses();
    }
    std::fill(m_demand.begin(), m_demand.end(), TextureMipDemand{});
    const StreamingView volume(view, projection, width, height);
    const Vec3          velocity  = eye - m_previousEye;
    const float         scale     = m_scene.GetVoxelSceneBounds().GetScale();
    const bool          cut       = !m_haveEye || volume.IsCameraCut(velocity, m_previousForward, scale);
    const Vec3          lookAhead = cut ? Vec3(0) : velocity * 4.0f;
    const StreamingView future    = cut ? volume : volume.Predict(eye, lookAhead, m_previousForward);
    m_previousEye                 = eye;
    m_previousForward             = volume.forward;
    m_haveEye                     = true;
    for (const Group& group : m_groups)
    {
        if (!m_scene.GetInstanceMask(group.instance))
        {
            continue;
        }
        const sg::AABB bounds    = m_scene.GetSubMeshWorldBounds(group.instance, group.part);
        const Vec3     center    = bounds.GetCenter();
        const Vec3     halfSize  = bounds.GetExtent3D() * 0.5f;
        const Vec3     relative  = center - eye;
        const bool     valid     = glm::all(glm::lessThanEqual(bounds.GetMin(), bounds.GetMax()))
                                && std::isfinite(glm::length(relative) + glm::length(halfSize));
        const bool     visible   = !valid || volume.Intersects(center, halfSize);
        const bool     predicted = valid && !cut && future.Intersects(center, halfSize);
        const float    distance  = valid ? glm::length(glm::max(glm::abs(relative) - halfSize, Vec3(0))) : 0;
        float          nearDepth = glm::dot(volume.forward, relative) - glm::dot(glm::abs(volume.forward), halfSize);
        if (predicted)
        {
            const float predictedDepth =
                glm::dot(future.forward, relative - lookAhead) - glm::dot(glm::abs(future.forward), halfSize);
            nearDepth = visible ? std::min(nearDepth, predictedDepth) : predictedDepth;
        }
        const Mat4& model = m_scene.GetInstanceTransform(group.instance);
        const float worldScale =
            std::max({glm::length(Vec3(model[0])), glm::length(Vec3(model[1])), glm::length(Vec3(model[2]))});
        // Offscreen contributors to indirect lighting and reflections keep a
        // quarter of the linear density. Alpha coverage always needs full detail.
        const bool  indirect  = !visible && !predicted;
        const float depth     = volume.ortho ? 1.0f : indirect ? distance : std::max(0.0f, nearDepth);
        const float unitRatio = valid && worldScale > 0 && volume.pixels > 0 ? depth / (worldScale * volume.pixels) : 0;
        for (size_t i = group.start; i < group.end; ++i)
        {
            const Use&        use     = m_uses[i];
            TextureMipDemand& request = m_demand[use.image];
            const float       ratio   = use.texelsPerUnit * unitRatio;
            const uint32_t    mip =
                ratio > 1 && std::isfinite(ratio) ? static_cast<uint32_t>(std::min(31.0f, std::floor(std::log2(ratio)))) : 0u;
            const uint32_t level = use.coverage ? 0u : mip + (indirect ? 2u : 0u);
            request.firstLevel   = std::min(request.firstLevel, level);
            const bool important = visible || use.coverage;
            if (important && !request.visible)
            {
                request.distance = distance;
            }
            else if (important == request.visible)
            {
                request.distance = std::min(request.distance, distance);
            }
            request.visible |= important;
        }
    }
    Stabilize(cut);
    return m_demand;
}
} // namespace zen::rc
