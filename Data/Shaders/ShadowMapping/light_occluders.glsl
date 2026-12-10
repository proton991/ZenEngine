#ifndef ZEN_LIGHT_OCCLUDERS
#define ZEN_LIGHT_OCCLUDERS
// This table stores candidate triangles, never an interpolated visibility result.
// A cache hit must intersect the receiver's actual finite segment, strictly inside an opaque triangle.
const int LIGHT_OCCLUDER_SIZE = 64;
struct LightOccluder
{
    vec4 origin; // xyz world vertex, w valid
    vec4 edge1;  // xyz edge, w twice the triangle area
    vec4 edge2;
};
ivec2 LightOccluderAxes(int axis)
{
    return axis == 0 ? ivec2(1, 2) : (axis == 1 ? ivec2(0, 2) : ivec2(0, 1));
}
uint LightOccluderIndex(int light, int face, ivec2 pixel)
{
    return uint(((light * 6 + face) * LIGHT_OCCLUDER_SIZE + pixel.y) * LIGHT_OCCLUDER_SIZE + pixel.x);
}
#ifdef ZEN_SCENE_RAY_GEOMETRY
LightOccluder LightOccluderTriangle(uvec4 triangle)
{
    uvec3 vertexIndices = RayVertexIndices(triangle);
    mat4  model         = nodesData[triangle.y].modelMatrix;
    vec3  a             = (model * vec4(vertices[vertexIndices.x].position.xyz, 1.0)).xyz;
    vec3  b             = (model * vec4(vertices[vertexIndices.y].position.xyz, 1.0)).xyz;
    vec3  c             = (model * vec4(vertices[vertexIndices.z].position.xyz, 1.0)).xyz;
    vec3  e1            = b - a;
    vec3  e2            = c - a;
    return LightOccluder(vec4(a, 1.0), vec4(e1, length(cross(e1, e2))), vec4(e2, 0.0));
}
// Precompute Möller-Trumbore triple-product axes for a fixed local-light origin so each
// receiver segment test reduces to 3 dot products and 1 reciprocal with zero cross/sqrt.
LightOccluder LocalLightOccluderTriangle(uvec4 triangle, vec3 lightOrigin)
{
    uvec3 vertexIndices = RayVertexIndices(triangle);
    mat4  model         = nodesData[triangle.y].modelMatrix;
    vec3  a             = (model * vec4(vertices[vertexIndices.x].position.xyz, 1.0)).xyz;
    vec3  b             = (model * vec4(vertices[vertexIndices.y].position.xyz, 1.0)).xyz;
    vec3  c             = (model * vec4(vertices[vertexIndices.z].position.xyz, 1.0)).xyz;
    vec3  e1            = b - a;
    vec3  e2            = c - a;
    vec3  planeN        = cross(e1, e2);
    float area2         = length(planeN);
    vec3  offset        = lightOrigin - a;
    vec3  uAxis         = cross(e2, offset);
    vec3  vAxis         = cross(offset, e1);
    float tNum          = dot(e2, vAxis);
    return LightOccluder(vec4(-planeN, tNum), vec4(uAxis, area2), vec4(vAxis, 1.0));
}
#endif
bool SegmentHitsLocalOccluder(LightOccluder occluder, vec3 delta, float segmentLength, float maxCoord)
{
    bool occluded = false;
    if (occluder.edge2.w > 0.0)
    {
        float determinant = dot(delta, occluder.origin.xyz);
        float scale       = segmentLength * occluder.edge1.w;
        if (abs(determinant) > max(scale * 1e-6, 1e-20))
        {
            float invDet = 1.0 / determinant;
            float u      = dot(delta, occluder.edge1.xyz) * invDet;
            float v      = dot(delta, occluder.edge2.xyz) * invDet;
            float t      = occluder.origin.w * invDet;
            if (u > 1e-4 && v > 1e-4 && u + v < 1.0 - 1e-4 && t > 0.0 && t < 1.0)
            {
                float epsilon = 1e-5 * maxCoord / max(segmentLength, 1e-20);
                occluded      = t > epsilon && t < 1.0 - epsilon;
            }
        }
    }
    return occluded;
}
bool SegmentHitsOccluder(LightOccluder triangle, vec3 origin, vec3 delta)
{
    bool occluded = false;
    if (triangle.origin.w > 0.0)
    {
        vec3  crossDirection = cross(delta, triangle.edge2.xyz);
        float determinant    = dot(triangle.edge1.xyz, crossDirection);
        float segmentLength  = length(delta);
        float scale          = segmentLength * triangle.edge1.w;
        if (abs(determinant) > max(scale * 1e-6, 1e-20))
        {
            vec3  offset      = origin - triangle.origin.xyz;
            vec3  crossOffset = cross(offset, triangle.edge1.xyz);
            float invDet      = 1.0 / determinant;
            float u           = dot(offset, crossDirection) * invDet;
            float v           = dot(delta, crossOffset) * invDet;
            float t           = dot(triangle.edge2.xyz, crossOffset) * invDet;
            if (u > 1e-4 && v > 1e-4 && u + v < 1.0 - 1e-4 && t > 0.0 && t < 1.0)
            {
                // Borderline hits use the original HW query, including nearly parallel rays and endpoints.
                float epsilon = 1e-5 * max(max(length(origin + delta), length(origin)), 1.0) / max(segmentLength, 1e-20);
                occluded      = t > epsilon && t < 1.0 - epsilon;
            }
        }
    }
    return occluded;
}
#ifndef BUILD_LIGHT_OCCLUDERS
layout(std430, set = 6, binding = 6) readonly buffer LightOccluders
{
    LightOccluder lightOccluders[];
};
bool CachedLightOccludedSegment(int lightIndex, vec3 delta, float segmentLength, float maxCoord)
{
    bool occluded = false;
    if (lightIndex < MAX_SCENE_LIGHTS)
    {
        vec3          magnitude = abs(delta);
        int           axis      = magnitude.x >= magnitude.y && magnitude.x >= magnitude.z ? 0 : (magnitude.y >= magnitude.z ? 1 : 2);
        int           face      = axis * 2 + int(delta[axis] < 0.0);
        ivec2         axes      = LightOccluderAxes(axis);
        vec2          uv        = vec2(delta[axes.x], delta[axes.y]) / max(magnitude[axis], 1e-30);
        ivec2         pixel     = clamp(ivec2((uv * 0.5 + 0.5) * float(LIGHT_OCCLUDER_SIZE)), ivec2(0), ivec2(LIGHT_OCCLUDER_SIZE - 1));
        LightOccluder occluder  = lightOccluders[LightOccluderIndex(lightIndex, face, pixel)];
        occluded                = SegmentHitsLocalOccluder(occluder, delta, segmentLength, maxCoord);
    }
    return occluded;
}
bool CachedLightOccluded(int lightIndex, vec3 position, vec3 normal, SceneLight light)
{
    bool occluded = false;
    if (lightIndex < MAX_SCENE_LIGHTS && int(light.directionType.w) != 0)
    {
        vec3  toLight  = light.positionRange.xyz - position;
        vec3  receiver = HybridTraceOrigin(position, dot(normal, toLight) >= 0.0 ? normal : -normal, 0.0);
        vec3  delta    = receiver - light.positionRange.xyz;
        float maxCoord = max(max(length(receiver), length(light.positionRange.xyz)), 1.0);
        occluded       = CachedLightOccludedSegment(lightIndex, delta, length(delta), maxCoord);
    }
    return occluded;
}
#endif
#endif
