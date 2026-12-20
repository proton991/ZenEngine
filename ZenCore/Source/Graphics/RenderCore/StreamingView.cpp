#include "Graphics/RenderCore/StreamingView.h"
#include "ZenRender/Scene/Frustum.h"
#include "ZenAsset/Reader/GeometryPages.h"
#include <algorithm>
#include <cmath>
#include <glm/gtc/matrix_access.hpp>

namespace zen::rc
{
namespace
{
Vec3 HalfExtent(const Mat4& matrix, const Vec3& extent)
{
    return glm::abs(Vec3(matrix[0])) * extent.x + glm::abs(Vec3(matrix[1])) * extent.y + glm::abs(Vec3(matrix[2])) * extent.z;
}

float MaximumScale(const Mat4& matrix)
{
    // The largest absolute row sum of A^T A bounds its largest eigenvalue.
    // This handles shear and is exact for rotated nonuniform scales.
    const Mat3 linear(matrix);
    const Mat3 gram = glm::transpose(linear) * linear;
    const Vec3 sums = glm::abs(gram[0]) + glm::abs(gram[1]) + glm::abs(gram[2]);
    return std::sqrt(std::max({sums.x, sums.y, sums.z}));
}
} // namespace

StreamingView::StreamingView(const Mat4& view, const Mat4& projection, uint32_t width, uint32_t height) :
    m_view(view), m_projection(projection), m_width(width), m_height(height)
{
    const FrustumCullUniformData frustum(view, projection);
    m_eye            = Vec3(frustum.eye);
    const Mat4& clip = frustum.projectionRotation;
    const Vec4 w    = glm::row(clip, 3);
    const Vec4 z    = glm::row(clip, 2);
    m_planes[0]     = w + glm::row(clip, 0);
    m_planes[1]     = w - glm::row(clip, 0);
    m_planes[2]     = w + glm::row(clip, 1);
    m_planes[3]     = w - glm::row(clip, 1);
    m_planes[4]     = z;
    m_planes[5]     = w - z;
    forward         = -Vec3(glm::row(view, 2));
    pixels = width && height ? 0.5f * std::max(std::abs(projection[0][0]) * width, std::abs(projection[1][1]) * height) : 0;
    ortho  = projection[3][3] > 0.5f;
}

bool StreamingView::IsCameraCut(Vec3 movement, Vec3 priorForward, float sceneScale) const
{
    return glm::dot(forward, priorForward) < 0.8f || !(sceneScale > 0) || !std::isfinite(sceneScale)
        || glm::length(movement) > sceneScale * 0.125f;
}

StreamingView StreamingView::Predict(Vec3 eye, Vec3 shift, Vec3 priorForward) const
{
    // Extrapolate the most recent direction change in world space. Limit
    // the arc so a quick turn cannot request the opposite view.
    const Vec3  axis      = glm::cross(priorForward, forward);
    const float sine      = glm::length(axis);
    const float advance   = std::min(glm::radians(30.0f), 12.0f * std::atan2(sine, glm::dot(priorForward, forward)));
    Mat4        predicted = Mat4(Mat3(m_view));
    if (advance > 0 && sine > 0)
    {
        predicted = glm::rotate(predicted, -advance, axis / sine);
    }
    return StreamingView(glm::translate(predicted, -eye - shift), m_projection, m_width, m_height);
}

bool StreamingView::Intersects(const Vec3& center, const Vec3& halfSize) const
{
    bool inside = true;
    const Vec3 relative = center - m_eye;
    for (const Vec4& p : m_planes)
    {
        // Match Common/frustum_bounds.glsl. A load decision must include
        // geometry that survives the GPU's conservative plane test.
        const Vec3  support   = relative + glm::mix(-halfSize, halfSize, glm::greaterThanEqual(Vec3(p), Vec3(0)));
        const float tolerance = 1e-5f * (glm::dot(glm::abs(Vec3(p)), glm::abs(support)) + std::abs(p.w) + 1.f);
        if (glm::dot(Vec3(p), support) + p.w < -tolerance)
        {
            inside = false;
            break;
        }
    }
    return inside;
}

GeometryDemand StreamingView::SelectGeometry(std::span<const zenasset::GeometryLevel> levels,
                                             const Mat4&                              instance,
                                             uint32_t                                 previous,
                                             float                                    maxErrorPixels) const
{
    GeometryDemand result;
    if (!levels.empty())
    {
        const zenasset::Bounds& bounds = levels.front().bounds;
        const Vec3              minimum(bounds.min.x, bounds.min.y, bounds.min.z);
        const Vec3              maximum(bounds.max.x, bounds.max.y, bounds.max.z);
        const Vec3              center = (minimum + maximum) * 0.5f;
        const Vec3              extent = (maximum - minimum) * 0.5f;
        result.visible                 = Intersects(Vec3(instance * Vec4(center, 1)), HalfExtent(instance, extent));

        const Mat4  modelView          = m_view * instance;
        const Vec3  position           = Vec3(modelView * Vec4(center, 1));
        const Vec3  radius             = HalfExtent(modelView, extent);
        const float scale              = MaximumScale(modelView);
        const float depth              = -position.z - radius.z;
        float       projected          = scale * pixels;
        if (!ortho)
        {
            if (result.visible && depth > 0)
            {
                // Bound the perspective derivative over the entire box, including
                // depth changes near the edge of a wide field of view.
                const Vec2 slope  = (glm::abs(Vec2(position)) + Vec2(radius)) / depth;
                projected        *= std::sqrt(1.0f + glm::dot(slope, slope)) / depth;
            }
            else
            {
                // Off-screen geometry can still cast shadows or contribute to
                // reflections. Keep its nearest-distance detail as a baseline.
                const float distance = glm::length(glm::max(glm::abs(position) - radius, Vec3(0)));
                projected            = !result.visible && distance > 0 ? projected / distance : 0;
            }
        }
        result.fallbackError = std::isfinite(projected) && projected > 0 ? levels.back().objectError * projected
                                                                         : std::numeric_limits<float>::max();
        if (std::isfinite(projected) && projected > 0 && std::isfinite(maxErrorPixels) && maxErrorPixels > 0)
        {
            for (uint32_t level = 1; level < levels.size(); ++level)
            {
                const float error = levels[level].objectError * projected;
                // Promote immediately above budget. Coarsen only after clearing
                // the hysteresis band, including when moving several levels.
                const float limit = level > previous ? maxErrorPixels * 0.8f : maxErrorPixels;
                if (!(error <= limit))
                {
                    break;
                }
                result.level          = level;
                result.projectedError = error;
            }
        }
    }
    return result;
}
} // namespace zen::rc
