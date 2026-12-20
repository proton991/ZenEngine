#include "AssetLib/WorldLanding.h"
#include "AssetLib/WorldStream.h"
#include <glm/gtc/quaternion.hpp>
#include <array>
#include <algorithm>
#include <cmath>

namespace zen::asset
{
namespace
{
glm::dmat4 Local(const zenasset::NodeAsset& node)
{
    const zenasset::Vec3& p        = node.translation;
    const zenasset::Quat& q        = node.rotation;
    const zenasset::Vec3& s        = node.scale;
    const glm::dmat4      rotation = glm::mat4_cast(glm::dquat(q.w, q.x, q.y, q.z));
    glm::dmat4            trs      = glm::scale(rotation, glm::dvec3(s.x, s.y, s.z));
    trs[3]                         = glm::dvec4(p.x, p.y, p.z, 1);
    return trs * ToWorldMatrix(node.baseMatrix);
}

glm::dvec3 Point(const glm::dmat4& matrix, const zenasset::Vec4& p)
{
    return glm::dvec3(matrix * glm::dvec4(p.x, p.y, p.z, 1));
}

// Clipping a triangle against four half-spaces adds at most four corners.
// Work relative to the destination, including for million-meter offsets.
struct Polygon
{
    std::array<glm::dvec3, 7> points;
    size_t                    size{0};

    bool Append(const glm::dvec3& point)
    {
        const bool valid = size < points.size()
                        && glm::all(glm::lessThanEqual(glm::abs(point), glm::dvec3(std::numeric_limits<double>::max())));
        if (valid)
        {
            points[size++] = point;
        }
        return valid;
    }

    bool Clip(const Polygon& source, int axis, double sign, double radius)
    {
        size = 0;
        bool valid = true;
        if (source.size)
        {
            glm::dvec3 a  = source.points[source.size - 1];
            double     da = sign * a[axis] - radius;
            for (size_t i = 0; valid && i < source.size; ++i)
            {
                const glm::dvec3 b  = source.points[i];
                const double     db = sign * b[axis] - radius;
                if ((da < 0 && db > 0) || (da > 0 && db < 0))
                {
                    valid = Append(a + (b - a) * (da / (da - db)));
                }
                if (valid && db <= 0)
                {
                    valid = Append(b);
                }
                a  = b;
                da = db;
            }
        }
        return valid;
    }
};

struct LandingProbe
{
    const sys::WorldTravel& target;
    double                  floor{-std::numeric_limits<double>::infinity()};
    double                  ceiling{std::numeric_limits<double>::infinity()};

    bool Overlaps(const glm::dvec3& low, const glm::dvec3& high) const
    {
        const double r = target.radius;
        return low.x <= r && high.x >= -r && low.z <= r && high.z >= -r && high.y >= -target.step
            && low.y <= target.height + target.step;
    }

    bool Overlaps(const zenasset::Bounds& bounds, const glm::dmat4& transform) const
    {
        const glm::dvec3 lo(bounds.min.x, bounds.min.y, bounds.min.z);
        const glm::dvec3 hi(bounds.max.x, bounds.max.y, bounds.max.z);
        const glm::dvec3 center(transform * glm::dvec4(.5 * (lo + hi), 1));
        const glm::dvec3 extent = .5 * (hi - lo);
        const glm::dvec3 spread = glm::abs(glm::dvec3(transform[0])) * extent.x + glm::abs(glm::dvec3(transform[1])) * extent.y
                                + glm::abs(glm::dvec3(transform[2])) * extent.z;
        return Overlaps(center - spread, center + spread);
    }

    void Sample(const glm::dvec3& a, const glm::dvec3& b, const glm::dvec3& c)
    {
        if (Overlaps(glm::min(glm::min(a, b), c), glm::max(glm::max(a, b), c)))
        {
            // Vertical support at the actor center, independent of winding.
            const glm::dvec3 n = glm::cross(b - a, c - a);
            const double     u = b.z * c.x - b.x * c.z, v = c.z * a.x - c.x * a.z, w = a.z * b.x - a.x * b.z;
            if (n.y != 0 && ((u >= 0 && v >= 0 && w >= 0) || (u <= 0 && v <= 0 && w <= 0)))
            {
                const double y = glm::dot(n, a) / n.y;
                if (std::abs(y) <= target.step)
                {
                    floor = std::max(floor, y);
                }
            }
            Polygon shape{{a, b, c}, 3}, scratch;
            for (int axis : {0, 2})
            {
                if (!scratch.Clip(shape, axis, 1, target.radius) || !shape.Clip(scratch, axis, -1, target.radius))
                {
                    // Reject numerically degenerate coverage instead of clearing a landing through it.
                    ceiling    = -std::numeric_limits<double>::infinity();
                    shape.size = 0;
                    break;
                }
            }
            if (shape.size)
            {
                double lo = shape.points[0].y, hi = lo;
                for (size_t i = 1; i < shape.size; ++i)
                {
                    lo = std::min(lo, shape.points[i].y);
                    hi = std::max(hi, shape.points[i].y);
                }
                if (hi > target.step)
                {
                    ceiling = std::min(ceiling, lo);
                }
            }
        }
    }
};

struct Branch
{
    uint32_t   node;
    glm::dmat4 parent;
};

zenasset::Status CheckModel(const zenasset::Scene&        scene,
                            const glm::dmat4&             placement,
                            const zenasset::Cancellation& cancel,
                            HeapVector<Branch>&           pending,
                            LandingProbe&                 probe)
{
    zenasset::Status status;
    for (const zenasset::NodeId root : scene.roots)
    {
        pending.push_back({root.value, placement});
    }
    while (!pending.empty() && !cancel.IsCancelled() && status.Succeeded())
    {
        const Branch current = pending.back();
        pending.pop_back();
        const zenasset::NodeAsset& node   = scene.nodes[current.node];
        const glm::dmat4           matrix = current.parent * Local(node);
        for (const zenasset::NodeId child : node.children)
        {
            pending.push_back({child.value, matrix});
        }
        if (node.renderMesh && node.mesh.IsValid())
        {
            const zenasset::MeshAsset& mesh = scene.meshes[node.mesh.value];
            for (const zenasset::MeshPrimitiveAsset& primitive : mesh.primitives)
            {
                if (primitive.topology != zenasset::MeshTopology::Triangles || !probe.Overlaps(primitive.bounds, matrix))
                {
                    continue;
                }
                if (node.skin.IsValid() || !mesh.morphWeights.empty() || !scene.animations.empty())
                {
                    status = {zenasset::StatusCode::UnsupportedFeature, "Animated ground needs a collision proxy"};
                    break;
                }
                // Validated native scenes index their global vertex streams.
                const size_t end = size_t(primitive.firstIndex) + primitive.indexCount;
                for (size_t i = primitive.firstIndex; i + 2 < end; i += 3)
                {
                    if (((i - primitive.firstIndex) & 1023u) == 0 && cancel.IsCancelled())
                    {
                        break;
                    }
                    const glm::dvec3 a = Point(matrix, scene.vertices[scene.indices[i]].pos);
                    const glm::dvec3 b = Point(matrix, scene.vertices[scene.indices[i + 1]].pos);
                    const glm::dvec3 c = Point(matrix, scene.vertices[scene.indices[i + 2]].pos);
                    probe.Sample(a, b, c);
                }
            }
        }
    }
    if (status.Succeeded() && cancel.IsCancelled())
    {
        status = {zenasset::StatusCode::Cancelled, "Travel collision check cancelled"};
    }
    return status;
}
} // namespace

zenasset::Status CheckLanding(const zenasset::WorldIndex&   world,
                              const WorldSnapshot&          snapshot,
                              const sys::WorldTravel&       travel,
                              const zenasset::Cancellation& cancel,
                              WorldLanding&                 landing)
{
    zenasset::Status   status;
    LandingProbe       probe{travel};
    HeapVector<Branch> pending;
    for (const WorldActivation& selected : snapshot.selection)
    {
        if (!(selected.uses & WorldCollision))
        {
            continue;
        }
        const zenasset::WorldCell&     cell   = world.cells[selected.cell];
        const glm::dvec3               offset = RelativeCellOrigin(world, cell, travel.feet);
        const zenasset::SceneAssembly& local  = *snapshot.cells.find(selected.cell)->second.assembly;
        for (const zenasset::AssemblyInstance& instance : local.instances)
        {
            const auto it =
                std::lower_bound(local.models.begin(), local.models.end(), instance.model,
                                 [](const zenasset::AssemblyModel& a, const std::string& key) { return a.key < key; });
            if (it == local.models.end() || it->key != instance.model)
            {
                status = {zenasset::StatusCode::InvalidData, "Missing world collision model"};
                break;
            }
            glm::dmat4 matrix  = ToWorldMatrix(instance.transform);
            matrix[3]         += glm::dvec4(offset, 0);
            if (it->hasBounds && probe.Overlaps(it->bounds, matrix))
            {
                const uint32_t id = cell.models[it - local.models.begin()];
                status            = CheckModel(*snapshot.models.find(id)->second.scene, matrix, cancel, pending, probe);
                if (!status.Succeeded())
                {
                    break;
                }
            }
        }
        if (!status.Succeeded())
        {
            break;
        }
    }
    if (status.Succeeded())
    {
        const bool valid = std::isfinite(probe.floor) && probe.ceiling >= probe.floor + travel.height;
        landing          = {travel.revision, valid, valid ? travel.feet.y + probe.floor : 0};
    }
    return status;
}
} // namespace zen::asset
