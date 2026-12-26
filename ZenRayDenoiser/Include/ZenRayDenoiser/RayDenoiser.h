#pragma once
#include "ZenFoundation/Utils/UniquePtr.h"
#include "ZenRender/RDG/RDGDefs.h"
#include "ZenRender/Features/Shared/ReblurSettings.h"
#include <span>

namespace zen::rc
{
class RenderDevice;
class RenderGraph;
} // namespace zen::rc

namespace zen
{
struct DenoiserFrame
{
    uint32_t width;
    uint32_t height;
    // Column-major, unjittered. Projection includes Vulkan's Y flip.
    std::span<const float, 16> projection;
    std::span<const float, 16> view;
    float                      worldUnitsPerMeter;
    uint64_t                   lightingRevision; // Changes on a light switch, stays stable during motion
    bool                       specular;
    bool                       separateSpecularGuide;
    ReblurSettings             settings;
    bool                       reset;
    // Projection offset in raster pixels. Positive X/Y move geometry right/down.
    float rasterJitter[2]{};
    float frameIntervalMs{0}; // Zero lets the SDK sample elapsed time.
};

struct DenoiserInputs
{
    rc::RDGTexture position; // World XYZ, positive W for valid reprojection
    rc::RDGTexture motion;   // Previous minus current raster NDC, including jitter
    rc::RDGTexture normal;   // Octahedral UNORM
    rc::RDGTexture receiver; // Packed geometric normal and receiver identity
    rc::RDGTexture material; // Metallic and linear roughness
    rc::RDGTexture albedo;   // Coat roughness in alpha when a separate guide is needed
    rc::RDGTexture sky;      // Residual irradiance/pi, valid in alpha
    rc::RDGTexture bounce;   // Irradiance/pi, first diffuse distance in alpha
    rc::RDGTexture specular; // Demodulated radiance, first distance or -1 for skipped
};

struct DenoiserOutputs
{
    rc::RDGTexture diffuse;
    rc::RDGTexture specular;
    rc::RDGTexture footprint; // R8_UINT, missing neighbors [0:3], repair rings [4:6], invalid diffuse [7]
    // Borrowed by the optional cropped capture during this graph only.
    rc::RDGTexture preparedSpecular;
    rc::RDGTexture specularConfidence;
};

// One instance per view, owned by the render thread. Prepare validates the
// entire dispatch list before the caller changes the raw lighting layout.
class RayDenoiser
{
public:
    RayDenoiser();
    ~RayDenoiser();
    RayDenoiser(const RayDenoiser&)            = delete;
    RayDenoiser& operator=(const RayDenoiser&) = delete;

    bool Prepare(rc::RenderDevice& device, const DenoiserFrame& frame);
    // Lighting uses REBLUR YCoCg with history length in alpha. The caller restores compact lighting after decoding.
    DenoiserOutputs Record(rc::RenderGraph& graph, const DenoiserInputs& inputs);
    void            FinishFrame(bool submitted);
    void            Reset();

private:
    struct State;
    UniquePtr<State> m_state;
};
} // namespace zen
