#pragma once
#include "AssetLib/SceneAssetIO.h"
#include "ZenAsset/Reader/Assembly.h"
#include "ZenFoundation/Templates/HashMap.h"

namespace zen::asset
{
bool             SameModelSummary(const zenasset::AssemblyModel& a, const zenasset::AssemblyModel& b);
zenasset::Status ReadAssemblyModel(const std::string&                        path,
                                   const zenasset::AssemblyModel&            model,
                                   const zenasset::SceneReadLimits&          limits,
                                   const zenasset::Cancellation&             cancellation,
                                   zenasset::SceneReadResult&                result,
                                   std::shared_ptr<const zenasset::Package>& packageOut);

struct CachedCookedImage
{
    std::shared_ptr<const zenasset::Package>         package;
    const zenasset::ResourceRecord*                  record{nullptr};
    SharedPtr<const ImagePixels, MultiThreadCounter> pixels;
};

struct CookedImageCache
{
    uint64_t                             maxCompareBytes{0};
    HashMap<uint64_t, CachedCookedImage> images;
};

zenasset::Status ShareCookedImages(CookedImageCache&                               cache,
                                   const std::shared_ptr<const zenasset::Package>& package,
                                   SceneAsset&                                     target,
                                   size_t                                          firstImage,
                                   const zenasset::Cancellation&                   cancellation);

class WorldStream;
struct SceneGeometryPages;
SceneImportResult ReadSceneAssemblyAsset(const std::string&                         path,
                                         const SceneAssetReadLimits&                limits,
                                         SceneImportControl*                        control,
                                         SharedPtr<SceneAsset, MultiThreadCounter>* runtimeOwner  = nullptr,
                                         SceneGeometryPages*                        geometryPages = nullptr,
                                         WorldStream*                               world         = nullptr);
}
