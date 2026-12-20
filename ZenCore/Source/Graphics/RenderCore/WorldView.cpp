#include "Graphics/RenderCore/WorldStreaming.h"
#include "SceneGraph/Camera.h"
#include "Utils/Errors.h"
#include <cmath>

namespace zen::rc
{
bool RenderScene::SetWorldEye(const glm::dvec3& meters)
{
    return m_worldStreaming && m_worldStreaming->SetEye(meters);
}

bool WorldStreaming::SetEye(const glm::dvec3& meters)
{
    const bool valid = std::isfinite(meters.x) && std::isfinite(meters.y) && std::isfinite(meters.z);
    if (valid)
    {
        m_requestedEye = meters;
    }
    return valid;
}

bool WorldStreaming::Rebase(RenderScene& scene, const asset::WorldFrame& next)
{
    // Validate the whole change before modifying shared node data. The
    // absolute translations survive a round trip even when the old frame
    // could not represent small details of a distant placement.
    bool             valid = m_positions.size() == scene.m_nodesData.size();
    const glm::dvec3 shift = (next.reference - next.origin) * next.scale;
    const sg::AABB   bounds(Vec3(glm::dvec3(m_baseBounds.GetMin()) + shift), Vec3(glm::dvec3(m_baseBounds.GetMax()) + shift));
    for (uint32_t i = 0; valid && i < m_positions.size(); ++i)
    {
        Mat4 matrix = scene.GetInstanceTransform(i);
        matrix[3]   = Vec4(next.Relative(m_positions[i]), 1);
        Mat4 normal;
        valid = RenderScene::ValidateInstanceTransform(matrix, normal);
    }
    if (valid && scene.SetVoxelBounds(bounds))
    {
        for (uint32_t i = 0; i < m_positions.size(); ++i)
        {
            Mat4 matrix       = scene.GetInstanceTransform(i);
            matrix[3]         = Vec4(next.Relative(m_positions[i]), 1);
            const bool placed = scene.SetRenderTransform(i, matrix);
            VERIFY_EXPR_MSG(placed, "Prevalidated instance could not be rebased");
        }
        m_previousEye              = next.Relative(m_frame.Absolute(m_previousEye));
        m_frame                    = next;
        m_stats.renderOriginMeters = next.origin;
        m_stats.originRevision     = ++scene.m_originRevision;
        m_lightRevision            = UINT64_MAX;
    }
    else
    {
        valid = false;
    }
    return valid;
}

bool WorldStreaming::BeginView(RenderScene& scene)
{
    const sg::Camera& camera = *scene.m_pCamera;
    const glm::dvec3  meters = m_requestedEye.value_or(m_frame.reference + glm::dvec3(camera.GetPos()) / m_frame.scale);
    asset::WorldFrame next   = m_frame;
    bool              valid  = next.Follow(meters, m_view.rebaseMeters);
    if (valid && next.origin != m_frame.origin)
    {
        valid = Rebase(scene, next);
    }
    if (valid)
    {
        const bool translated = m_frame.origin != m_frame.reference;
        m_cameraData          = *reinterpret_cast<const sg::CameraUniformData*>(camera.GetUniformData());
        m_eyePosition         = camera.GetPos();
        if (translated || m_requestedEye)
        {
            m_eyePosition = m_frame.Relative(meters);
            // Keep the camera's actual axes including roll and orthographic projection.
            m_cameraData.view[3]        = Vec4(-Mat3(m_cameraData.view) * m_eyePosition, 1);
            m_cameraData.projViewMatrix = m_cameraData.proj * m_cameraData.view;
        }
        if (translated && m_lightRevision != scene.m_lights.GetRevision())
        {
            m_lights = scene.m_lights;
            for (const LightEntry& entry : scene.m_lights.GetEntries())
            {
                if (entry.light.type != SceneLightType::eDirectional)
                {
                    SceneLight light = entry.light;
                    light.position   = FromReference(light.position);
                    if (!m_lights.Update(entry.id, light))
                    {
                        valid = false;
                        break;
                    }
                }
            }
            if (valid)
            {
                m_lightRevision = scene.m_lights.GetRevision();
            }
        }
        scene.m_frameLights = translated ? &m_lights : nullptr;
    }
    m_hasView = valid;
    m_requestedEye.reset();
    return valid;
}
} // namespace zen::rc
