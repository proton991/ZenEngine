#pragma once
#include "ZenRender/Scene/Math.h"
#include <cstdint>
#include <span>

namespace zenasset
{
struct GeometryLevel;
}

namespace zen::rc
{
struct GeometryDemand
{
    uint32_t level{0};
    float    projectedError{0};
    float    fallbackError{0};
    bool     visible{true};
};

// Unjittered view for texture and geometry residency. Extents are the actual
// shading resolution, including dynamic resolution or supersampling.
class StreamingView
{
public:
    StreamingView(const Mat4& view, const Mat4& projection, uint32_t width, uint32_t height);
    bool          IsCameraCut(Vec3 movement, Vec3 priorForward, float sceneScale) const;
    StreamingView Predict(Vec3 eye, Vec3 shift, Vec3 priorForward) const;
    bool          Intersects(const Vec3& center, const Vec3& halfSize) const;

    // One ordered section from a validated page directory. Use UINT32_MAX
    // on a cut or first observation to ignore the previous choice.
    GeometryDemand SelectGeometry(std::span<const zenasset::GeometryLevel> levels,
                                  const Mat4&                              instance,
                                  uint32_t                                 previous,
                                  float                                    maxErrorPixels) const;

    Vec3  forward;
    float pixels;
    bool  ortho;

private:
    Mat4     m_view;
    Mat4     m_projection;
    uint32_t m_width;
    uint32_t m_height;
    Vec3     m_eye;
    Vec4     m_planes[6];
};
} // namespace zen::rc
