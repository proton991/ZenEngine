#pragma once
#include "Math/Math.h"
#include "AABB.h"
#include "Material.h"
#include "AssetLib/SceneData.h"

namespace zen::sg
{
using MeshTopology = asset::MeshTopology;

class SubMesh : public Component
{
public:
    MeshTopology topology{MeshTopology::Triangles};

    uint32_t assetMesh{UINT32_MAX};

    uint32_t assetPrimitive{UINT32_MAX};

    // False for a light fixture's emitting surface (RenderScene::MarkLightFixtures): hardware
    // shadow and light-visibility rays and shadow maps pass through it, while it still renders
    // and GI and reflection rays still hit it. The compute tier's software BVH ignores this.
    bool castsShadows{true};

    SubMesh(std::string name) : Component(std::move(name)) {}

    SubMesh(std::string name, uint32_t firstIndex, uint32_t indexCount, uint32_t vertexCount) :
        Component(std::move(name)), m_firstIndex(firstIndex), m_indexCount(indexCount), m_vertexCount(vertexCount)
    {
        if (m_indexCount != 0)
        {
            m_hasIndices = true;
        }
    }

    TypeId GetTypeId() const override
    {
        return typeid(SubMesh);
    }

    void SetMaterial(uint32_t materialIndex, Material* pMaterial)
    {
        if (m_pDefaultMaterial == nullptr)
        {
            m_pDefaultMaterial = pMaterial;
        }

        m_pMaterial     = pMaterial;
        m_materialIndex = materialIndex;
    }

    Material* GetDefaultMaterial() const
    {
        return m_pDefaultMaterial;
    }

    void SetFirstIndex(uint32_t firstIndex)
    {
        m_firstIndex = firstIndex;
    }

    void SetIndexCount(uint32_t indexCount)
    {
        m_indexCount = indexCount;
        m_hasIndices = indexCount != 0;
    }

    void SetVertexCount(uint32_t vertexCount)
    {
        m_vertexCount = vertexCount;
    }

    uint32_t GetVertexCount() const
    {
        return m_vertexCount;
    }

    uint32_t GetIndexCount() const
    {
        return m_indexCount;
    }

    uint32_t GetFirstIndex() const
    {
        return m_firstIndex;
    }

    Material* GetMaterial() const
    {
        return m_pMaterial;
    }

    void SetAABB(const Vec3& min, const Vec3& max)
    {
        m_aabb.SetMin(min);
        m_aabb.SetMax(max);
    }

    void SetBounds(const AABB& bounds)
    {
        m_aabb = bounds;
    }

    const AABB& GetAABB() const
    {
        return m_aabb;
    }

    AABB& GetAABB()
    {
        return m_aabb;
    }

    bool HasIndices() const
    {
        return m_hasIndices;
    }

    uint32_t GetMaterialIndex() const
    {
        return m_materialIndex;
    }

private:
    uint32_t m_firstIndex{0};
    uint32_t m_indexCount{0};
    uint32_t m_vertexCount{0};

    AABB m_aabb;

    uint32_t  m_materialIndex{0};
    Material* m_pMaterial{nullptr};
    Material* m_pDefaultMaterial{nullptr};

    bool m_hasIndices{false};
};

inline bool operator==(const SubMesh& lhs, const SubMesh& rhs)
{
    return lhs.GetAABB() == rhs.GetAABB() && lhs.GetFirstIndex() == rhs.GetFirstIndex()
        && lhs.GetIndexCount() == rhs.GetIndexCount() && lhs.GetVertexCount() == rhs.GetVertexCount()
        && lhs.GetMaterial() == rhs.GetMaterial() && lhs.GetMaterialIndex() == rhs.GetMaterialIndex()
        && lhs.HasIndices() == rhs.HasIndices();
}

inline bool operator!=(const SubMesh& lhs, const SubMesh& rhs)
{
    return !(lhs == rhs);
}
} // namespace zen::sg
