#pragma once
#include "ZenRender/Scene/Math.h"
#include "ZenRender/Runtime/RenderDevice.h"
#include "ZenRender/Scene/SceneDefs.h"
#include "Graphics/RenderCore/SpatialTextureSampling.h"
#include <functional>

namespace zen::sg
{
class Scene;
class Texture;
} // namespace zen::sg

namespace zen::rc
{
using SceneTextureVisitor = std::function<void(const sg::Texture&, const sg::Texture&)>;

class TextureManager
{
public:
    TextureManager(RenderDevice* pRenderDevice, StagingUploadQueue* pUploadQueue) :
        m_pRenderDevice(pRenderDevice), m_pUploadQueue(pUploadQueue)
    {}

    TextureManager(const TextureManager&)            = delete;
    TextureManager& operator=(const TextureManager&) = delete;
    TextureManager(TextureManager&&)                 = default;
    ~TextureManager()
    {
        if (!m_ownedTextures.empty())
        {
            Destroy();
        }
    }
    void Destroy();

    bool QualifySpatialTextureSampling();
    Vec4 GetTextureSamplingParameters() const;

    // Returned textures are borrowed until Destroy. File loads reuse identical path/mip policy;
    // scene and environment loads create independent instances owned by this manager.
    RHITexture* LoadTexture2D(const std::string& file, bool requireMipmap = false);

    // Logical bindings borrow texture-owned views. Array pages share one native
    // image within this call; separate calls retain independent image owners.
    void LoadSceneTextures(const sg::Scene*             pScene,
                           HeapVector<RHITextureView*>& outTextures,
                           const SceneTextureVisitor&   visitTexture = {});

    bool LoadTextureEnv(const std::string& file, EnvTexture* pOutTexture, bool fallbackToBlack = true);

    void LoadSceneEnvironment(const sg::Scene* scene, EnvTexture* environment);

    // Scene instances are independent; cached file textures keep their shared owner.
    bool ReleaseSceneTexture(RHITexture* texture);

    void ReleaseSceneEnvironment(EnvTexture* environment);

private:
    void UploadEnvironmentCube(uint32_t                               size,
                               uint32_t                               mipLevels,
                               DataFormat                             storageFormat,
                               const HeapVector<HeapVector<Vec4>>&    faces,
                               const HeapVector<HeapVector<uint8_t>>& blockFaces,
                               const char*                            name,
                               RHITexture*&                           texture);

    // Failed uploads retire the unpublished texture and clear the caller's handle.
    void UpdateTexture(RHITexture*& pTexture, uint32_t dataSize, const uint8_t* pData, bool generateMipmaps = false);

    void UpdateTextureCube(RHITexture*&                                  pTexture,
                           const HeapVector<RHIBufferTextureCopyRegion>& regions,
                           uint32_t                                      dataSize,
                           const uint8_t*                                pData);

    SpatialTextureRounding m_spatialTextureRounding{SpatialTextureRounding::eUnqualified};
    RenderDevice*          m_pRenderDevice{nullptr};

    StagingUploadQueue* m_pUploadQueue{nullptr};

    void OwnTexture(RHITexture*& texture);

    void OwnEnvironmentTextures(EnvTexture* environment);

    HashMap<NameID, std::array<RHITexture*, 2>> m_textureCache;
    HashMap<uint64_t, RHITexture*>              m_ownedTextures;
};
} // namespace zen::rc
