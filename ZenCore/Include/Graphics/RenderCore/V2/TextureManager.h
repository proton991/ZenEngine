#pragma once
#include "Math/Math.h"
#include "Graphics/RenderCore/V2/RenderDevice.h"

namespace zen::rc
{
class SkyboxRenderer;

class TextureManager
{
public:
    TextureManager(RenderDevice* pRenderDevice, StagingUploadQueue* pUploadQueue) :
        m_pRenderDevice(pRenderDevice), m_pUploadQueue(pUploadQueue)
    {
        // m_RHI = m_renderDevice->GetRHI();
    }

    void Destroy();

    void FlushPendingTextureUpdates();

    // RHITexture* CreateTexture(const TextureInfo& textureInfo);
    //
    // RHITexture* CreateTextureProxy(const RHITexture* baseTexture,
    //                                       const TextureProxyInfo& proxyInfo);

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

    // RHITexture* GetBaseTextureForProxy(const RHITexture* handle) const;
    //
    // bool IsProxyTexture(const RHITexture* textureHandle) const;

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

    // void UpdateTexture(const RHITexture* textureHandle,
    //                    const RHIOffset3D& textureSize,
    //                    uint32_t dataSize,
    //                    const uint8_t* pData);
    //
    // void UpdateTextureCube(const RHITexture* textureHandle,
    //                        const std::vector<RHIBufferTextureCopyRegion>& regions,
    //                        uint32_t dataSize,
    //                        const uint8_t* pData);

    // DynamicRHI* m_RHI{nullptr};

    RenderDevice* m_pRenderDevice{nullptr};

    StagingUploadQueue* m_pUploadQueue{nullptr};

    void OwnTexture(RHITexture*& texture);

    void OwnEnvironmentTextures(EnvTexture* environment);

    HashMap<NameID, std::array<RHITexture*, 2>> m_textureCache;
    HashMap<uint64_t, RHITexture*>              m_ownedTextures;

    HashMap<RHITexture*, RHITexture*> m_textureProxyMap; // proxy tex -> base tex
};
} // namespace zen::rc
