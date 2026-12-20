#pragma once

#include "Graphics/RenderCore/TextureStreaming.h"
#include "ZenRender/Scene/SceneResources.h"

namespace zen::rc
{
// Render owner only. The scene and the order of streamed images remain stable
// for the estimator's lifetime. Results are borrowed until the next evaluation.
class TextureDemand
{
public:
    TextureDemand(const RenderScene& scene, const sg::Scene& source);
    // Called for every outgoing range of one committed immutable page batch.
    void                                ReleaseGeometryRange(uint32_t firstIndex, uint32_t indexCount);
    const HeapVector<TextureMipDemand>& Evaluate(const Mat4& view,
                                                 const Mat4& projection,
                                                 const Vec3& eye,
                                                 uint32_t    width,
                                                 uint32_t    height);

private:
    struct Use
    {
        uint32_t image;
        float    texelsPerUnit;
        bool     coverage;
    };
    struct Group
    {
        uint32_t instance;
        uint32_t part;
        size_t   start;
        size_t   end;
    };
    struct History
    {
        uint32_t published{UINT32_MAX};
        uint32_t previous{UINT32_MAX};
        bool     visible{false};
    };

    float UVDensity(const ScenePrimitive& primitive, uint32_t set);
    void  Bind(const ScenePrimitive&           primitive,
               int32_t                         texture,
               uint32_t                        set,
               const sg::TextureTransformData& transform,
               bool                            coverage);
    void  CollectUses();
    void  Stabilize(bool cut);

    const RenderScene&                   m_scene;
    HeapVector<uint32_t>                 m_imageForSlot;
    HeapVector<Vec2>                     m_sizes;
    HashMap<uint64_t, HeapVector<float>> m_uvDensity;
    HeapVector<Use>                      m_uses;
    HeapVector<Group>                    m_groups;
    HeapVector<TextureMipDemand>         m_demand;
    HeapVector<History>                  m_history;
    uint64_t                             m_vertexGeneration{UINT64_MAX};
    uint64_t                             m_geometryRevision{UINT64_MAX};
    uint64_t                             m_surfaceRevision{UINT64_MAX};
    Vec3                                 m_previousEye{0};
    Vec3                                 m_previousForward{0};
    bool                                 m_haveEye{false};
};
} // namespace zen::rc
