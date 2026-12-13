#include "ZenRender/Scene/Math.h"
#include "CameraPath.h"
#include "RuntimeJson.h"
#include <cmath>

namespace zen::runtime
{
namespace
{
constexpr uint64_t kMaxCameraPathBytes = 16ull * 1024 * 1024;

bool ReadKey(simdjson::dom::element entry, CameraPathKey& key)
{
    uint64_t frame = 0;
    bool     valid = !entry["frame"].get_uint64().get(frame) && frame > 0 && ReadJsonVector(entry, "eye", key.eye)
                  && ReadJsonVector(entry, "target", key.target);
    key.frame      = frame;
    return valid;
}
} // namespace

bool ReadCameraPath(const std::string& path, HeapVector<CameraPathKey>& keys, std::string& error)
{
    simdjson::dom::parser   parser;
    simdjson::padded_string json;
    simdjson::dom::element  document;
    simdjson::dom::array    entries;
    keys.clear();
    bool valid = LoadJsonDocument(std::filesystem::u8path(path), kMaxCameraPathBytes, parser, json, document)
              && !document["keys"].get_array().get(entries);
    if (valid)
    {
        for (simdjson::dom::element entry : entries)
        {
            CameraPathKey key;
            valid = valid && ReadKey(entry, key) && (keys.empty() || key.frame > keys.back().frame);
            if (valid)
            {
                keys.push_back(key);
            }
        }
    }
    valid = valid && keys.size() >= 2;
    if (!valid)
    {
        keys.clear();
        error = "Camera path needs at least two keys with increasing frames and finite eye/target: " + path;
    }
    return valid;
}

NavigationCameraState CameraPathState(const HeapVector<CameraPathKey>& keys, uint64_t frame, NavigationCameraState base)
{
    size_t next = 0;
    while (next < keys.size() && keys[next].frame < frame)
    {
        ++next;
    }
    if (next == 0 || next == keys.size())
    {
        const CameraPathKey& held = keys[next == 0 ? 0 : keys.size() - 1];
        base.eye                  = held.eye;
        base.target               = held.target;
    }
    else
    {
        const CameraPathKey& a = keys[next - 1];
        const CameraPathKey& b = keys[next];
        const float          t = float(double(frame - a.frame) / double(b.frame - a.frame));
        // Preserve each held coordinate exactly, including a fixed eye during yaw.
        for (uint32_t axis = 0; axis < 3; ++axis)
        {
            base.eye[axis]    = std::lerp(a.eye[axis], b.eye[axis], t);
            base.target[axis] = std::lerp(a.target[axis], b.target[axis], t);
        }
    }
    return base;
}
} // namespace zen::runtime
