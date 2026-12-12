#pragma once
#include "Graphics/RenderCore/V2/RenderCoreDefs.h"
#include "Math/Math.h"
#include "Graphics/RenderCore/V2/RenderView.h"
#include "ZenRender/RDG/RenderGraph.h"

namespace zen::rc
{
class RenderScene;
class RenderDevice;

class SkyboxRenderer
{
public:
    explicit SkyboxRenderer(RenderDevice* pRenderDevice);

    void Init();

    void BuildRenderGraph(const RenderView& view);

    bool PrepareEnvironment(const EnvTexture& environment);

    // Restore one-time work when the frame is rejected before submission.
    void OnRenderGraphExecuted(RenderFrameResult result);

    void Destroy();

    void PreprocessEnvTexture(EnvTexture* pTexture);

    void CancelEnvironmentPreprocessing(const EnvTexture* environment);

    void SetRenderScene(RenderScene* pRenderScene)
    {
        m_pScene = pRenderScene;
    }

private:
    enum CubmapTarget
    {
        IRRADIANCE      = 0,
        PREFILTERED_MAP = 1,

    };

    void RecordPendingEnvironment(RenderGraph& graph, const EnvTexture& environment);

    void PrepareTextures();

    void PrepareEnvCubemaps(EnvTexture* pTexture);

    void PrepareLutBRDF(EnvTexture* pTexture);

    struct SkyboxVertex
    {
        Vec3 position{0.0f, 0.0f, 0.0f};
    };

    RenderDevice* m_pRenderDevice{nullptr};

    RenderScene* m_pScene{nullptr};

    // Each environment owns independent one-time work until execution or cancellation.
    HeapVector<EnvTexture*> m_pendingPreprocessEnvironments;
    HeapVector<EnvTexture*> m_recordedPreprocessEnvironments;

    struct
    {
        RHITexture* pIrradiance{nullptr};
        RHITexture* pPrefiltered{nullptr};
    } m_offscreenTextures;

    RHIBuffer* m_pVertexBuffer;
    RHIBuffer* m_pIndexBuffer;

    struct PushConstantIrradiance
    {
        glm::mat4 mvp;
        float     deltaPhi   = 2.0f * glm::pi<float>() / 180.0f;
        float     deltaTheta = 0.5f * glm::pi<float>() / 64.0f;
    };

    struct PushConstantPrefilterEnv
    {
        glm::mat4 mvp;
        float     roughness;
        uint32_t  numSamples = 256u;
    };

    const DataFormat cIrradianceFormat = DataFormat::eR32G32B32A32SFloat;
    // GI reads level zero directly. HDR sun texels can exceed half-float range;
    // clipping them here loses energy in both sky lighting and secondary bounce.
    const DataFormat cPrefilteredFormat            = DataFormat::eR32G32B32A32SFloat;

    const HeapVector<SkyboxVertex> cSkyboxVertices = {
        {Vec3(-1.0f, 1.0f, -1.0f)}, // Front face
        {Vec3(1.0f, 1.0f, -1.0f)},  {Vec3(1.0f, -1.0f, -1.0f)}, {Vec3(-1.0f, -1.0f, -1.0f)},

        {Vec3(-1.0f, 1.0f, 1.0f)}, // Back face
        {Vec3(1.0f, 1.0f, 1.0f)},   {Vec3(1.0f, -1.0f, 1.0f)},  {Vec3(-1.0f, -1.0f, 1.0f)}};

    const HeapVector<uint32_t> cSkyboxIndices = {
        0, 1, 2, 2, 3, 0, // Front face
        5, 4, 7, 7, 6, 5, // Back face
        4, 0, 3, 3, 7, 4, // Left face
        1, 5, 6, 6, 2, 1, // Right face
        4, 5, 1, 1, 0, 4, // Top face
        3, 2, 6, 6, 7, 3  // Bottom face
    };
};
} // namespace zen::rc
