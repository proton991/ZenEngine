#pragma once
#include "ZenRender/Scene/Math.h"
#include "ZenRender/Runtime/RenderDevice.h"
#include "ZenRender/Scene/SceneDefs.h"
#include "Graphics/RenderCore/SpatialTextureSampling.h"
#include <functional>

namespace zen::asset
{
struct ImagePixels;
} // namespace zen::asset

namespace zen::sg
{
class Scene;
class Texture;
} // namespace zen::sg

namespace zen::rc
{
using SceneTextureVisitor = std::function<void(const sg::Texture&, const sg::Texture&)>;

struct MaterialMipSkipStats
{
    uint32_t requestedSkip{0};
    uint32_t uniqueImages{0};
    uint32_t reducedImages{0};
    uint32_t reducedAuthoredImages{0};
    uint32_t reducedGeneratedImages{0};
    uint32_t excludedSpatialAtlasImages{0};
    uint32_t excludedOpacityImages{0};
    uint32_t excludedSingleLevelBCImages{0};
    uint32_t excludedSingleLevelImages{0};
    uint32_t excludedInvalidImages{0};
    // Original and reduced image sizes use logical block footprints. The
    // allocation size is the native storage for the uploaded images.
    uint64_t allocationBytes{0};
    uint64_t originalImageBytes{0};
    uint64_t actualImageBytes{0};
    uint64_t originalUploadBytes{0};
    uint64_t actualUploadBytes{0};
    // Count successful payload requests once per pixel owner during selective loading.
    // Excludes scene-open validation, staging, trace capture and built-in defaults.
    uint32_t indexedReads{0};
    uint64_t indexedStoredBytes{0};
    uint64_t indexedDecodedBytes{0};
    uint32_t wholeReads{0};
    uint64_t wholeStoredBytes{0};
    uint64_t wholeDecodedBytes{0};
    uint64_t maxReadBytes{0};
};

enum class MaterialMipTransitionStatus : uint8_t
{
    eSucceeded,
    eInvalidRequest,
    eUnsupportedStorage,
    eAllocationFailed,
    eUploadFailed,
    eSubmissionFailed,
};

struct MaterialMipTransitionRequest
{
    const sg::Texture*                                      source{nullptr};
    RHITextureView*                                         currentView{nullptr};
    uint32_t                                                currentFirstLevel{0};
    uint32_t                                                targetFirstLevel{0};
    SharedPtr<const asset::ImagePixels, MultiThreadCounter> missingLevels;
    uint64_t                                                maxAllocationBytes{UINT64_MAX};
};

struct MaterialMipTransitionResult
{
    MaterialMipTransitionStatus status{MaterialMipTransitionStatus::eInvalidRequest};
    std::string                 reason;
    RHITextureView*             view{nullptr};
    uint32_t                    copiedLevelCount{0};
    uint64_t                    uploadedBytes{0};
    uint64_t                    allocationBytes{0};
    bool                        reusedFallback{false};
    ResourceRetirement          retirement{};
};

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
    // An output list opts into streaming. Each returned scene component index
    // represents a shared, reloadable image initialized at reduced detail.
    // With no list the optional skip is the whole-scene startup diagnostic.
    void LoadSceneTextures(const sg::Scene*             pScene,
                           HeapVector<RHITextureView*>& outTextures,
                           const SceneTextureVisitor&   visitTexture        = {},
                           uint32_t                     materialMipSkip     = 0,
                           HeapVector<uint32_t>*        outStreamableImages = nullptr);

    // Additional models borrow the scene defaults. Upload only authored views.
    void LoadModelTextures(const sg::Scene& model, const HeapVector<sg::Texture*>& sources, HeapVector<RHITextureView*>& views);

    const MaterialMipSkipStats& GetLastMaterialMipSkipStats() const
    {
        return m_lastMaterialMipSkipStats;
    }

    // Issues one standalone opaque indexed 2D material mip transition, returning a new
    // manager-owned view on success without mutating scene slots or releasing the old texture.
    MaterialMipTransitionResult TransitionMaterialTextureMips(const MaterialMipTransitionRequest& request);

    bool LoadTextureEnv(const std::string& file, EnvTexture* pOutTexture, bool fallbackToBlack = true);

    void LoadSceneEnvironment(const sg::Scene* scene, EnvTexture* environment);

    // Scene instances are independent; cached file textures keep their shared owner.
    bool ReleaseSceneTexture(RHITexture* texture);

    void ReleaseSceneEnvironment(EnvTexture* environment);

private:
    void LoadTextureSet(const sg::Scene*                scene,
                        HeapVector<RHITextureView*>&    views,
                        const SceneTextureVisitor&      visit,
                        uint32_t                        skip,
                        HeapVector<uint32_t>*           streamable,
                        const HeapVector<sg::Texture*>& sources);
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
    MaterialMipSkipStats                        m_lastMaterialMipSkipStats{};
};
} // namespace zen::rc
