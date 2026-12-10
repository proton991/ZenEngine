
#include "../Common/bindless_heap.glsl"
#include "../Common/material.glsl"
#include "../Common/material_uv_layout.glsl"

#ifdef GPU_FORWARD_DRAW
#    include "../Common/scene_vertex.glsl"
#    include "transparency_draw.glsl"
layout(std430, set = 1, binding = 6) readonly buffer ForwardVertices
{
    Vertex forwardVertices[];
};
layout(std430, set = 1, binding = 7) readonly buffer ForwardSourceIndices
{
    uint forwardSourceIndices[];
};
layout(location = 16) flat out uvec2 outForwardIdentity;
#else
layout(location = 0) in vec4 inPos;
layout(location = 1) in vec4 inNormal;
layout(location = 2) in vec4 inTangent;
layout(location = 3) in vec2 inUV0;
layout(location = 4) in vec2 inUV1;
layout(location = 5) in vec4 inJoint0;
layout(location = 6) in vec4 inWeight0;
layout(location = 7) in vec4 inColor;
#endif

#include "material_camera.glsl"

// scene graph node data
struct NodeData
{
    mat4 modelMatrix;
    mat4 normalMatrix;
    vec4 surfaceScale;
};

layout(std140, set = 1, binding = 1) readonly buffer NodeBuffer
{
    NodeData nodesData[];
};
layout(std140, set = 1, binding = 2) readonly buffer MaterialBuffer
{
    Material materialData[];
};
layout(std430, set = 1, binding = 3) readonly buffer UVBuffer
{
    vec2 uvValues[];
};

#ifdef GPU_CULLED_DRAW
#    include "gbuffer_draw.glsl"
// Every indirect batch uses one material, keeping texture selection uniform
// across both shader stages while the instance selects only its node.
layout(push_constant) uniform uMaterialPushConstant
{
    layout(offset = 0) uint uMaterialIndex;
};
#    ifdef HYBRID_RECEIVER
// Only receivers output their node, past the 64 components every device guarantees.
layout(location = 18) flat out uint outNodeIndex;
layout(std430, set = 1, binding = 6) readonly buffer GBufferPreviousModels
{
    mat4 gbufferPreviousModels[];
};
#    endif
#elif !defined(GPU_FORWARD_DRAW)
layout(push_constant) uniform uNodePushConstant
{
    uint uNodeIndex;
    uint uMaterialIndex;
#    ifdef HYBRID_RECEIVER
    uvec2 reserved;
    mat4  previousModel;
#    endif
};
#endif

layout(location = 0) out vec3 outNormal;
layout(location = 1) out vec4 outColor;
layout(location = 2) out vec3 outWorldPos;
layout(location = 3) out vec4 outTangent;
layout(location = 4) flat out float outOrientation;
layout(location = 5) out vec4 outPackedBindingUV[materialUVVectorCount];
out gl_PerVertex
{
    vec4  gl_Position;
    float gl_PointSize;
};
// Forward passes depth-test against the hybrid receivers' depth.
invariant gl_Position;

#ifdef HYBRID_RECEIVER
#    include "../Common/scene_vertex.glsl"
layout(set = 1, binding = 4) uniform uPreviousCamera
{
    mat4  previousProjectionView;
    uvec4 previousCameraFlags;
};
// Previous geometry can remain on a different ring slot when animation pauses.
layout(std430, set = 3, binding = 0) readonly buffer PreviousVertices
{
    Vertex previousVertices[];
};
layout(location = 16) out vec4 outPreviousClip;
layout(location = 17) out vec4 outCurrentClip;
#endif
void main()
{
#ifdef GPU_FORWARD_DRAW
    ForwardTriangle triangle       = forwardTriangles[uint(gl_VertexIndex) / 3u];
    uint            vertexIndex    = forwardSourceIndices[triangle.identity.z + uint(gl_VertexIndex) % 3u];
    Vertex          vertex         = forwardVertices[vertexIndex];
    vec4            inPos          = vertex.position;
    vec4            inNormal       = vertex.normal;
    vec4            inTangent      = vertex.tangent;
    vec4            inColor        = vertex.color;
    uint            uNodeIndex     = triangle.identity.x;
    uint            uMaterialIndex = triangle.identity.y & 0x7fffffffu;
    outForwardIdentity             = triangle.identity.xy;
#else
    uint vertexIndex = uint(gl_VertexIndex);
#endif
#ifdef GPU_CULLED_DRAW
    uint uNodeIndex = gbufferDraws[gl_InstanceIndex].indices.x;
#    ifdef HYBRID_RECEIVER
    outNodeIndex       = uNodeIndex;
    mat4 previousModel = gbufferPreviousModels[gl_InstanceIndex];
#    endif
#endif
    vec4 locPos  = nodesData[uNodeIndex].modelMatrix * vec4(inPos.xyz, 1.0);

    gl_Position  = uProjViewMatrix * vec4(locPos.xyz, 1.0);
    gl_PointSize = 1.0;
#ifdef HYBRID_RECEIVER
    // Both positions use the same arithmetic and interpolation. Their difference cancels
    // interpolation rounding that dividing the previous position alone amplifies near the camera.
    vec3 previousPos = previousCameraFlags.x != 0u ? inPos.xyz : previousVertices[gl_VertexIndex].position.xyz;
    outPreviousClip  = previousProjectionView * previousModel * vec4(previousPos, 1.0);
    outCurrentClip   = uProjViewMatrix * nodesData[uNodeIndex].modelMatrix * vec4(inPos.xyz, 1.0);
#endif

    // Vertex position in world space
    outWorldPos = locPos.xyz / locPos.w;

    // Normal in world space
    mat3 mNormal   = mat3(nodesData[uNodeIndex].normalMatrix);
    outNormal      = mNormal * inNormal.xyz;
    mat3 mModel    = mat3(nodesData[uNodeIndex].modelMatrix);
    outTangent     = vec4(mModel * inTangent.xyz, inTangent.w * sign(determinant(mModel)));

    outOrientation = nodesData[uNodeIndex].surfaceScale.w;

    // Currently just vertex color
    outColor    = inColor;
    uint stride = uint(uvValues[0].x);
    if (materialUVSetCount != 0u)
    {
        for (int slot = 0; slot < int(materialUVVectorCount * 2u); ++slot)
        {
            uint set         = uint(slot);
            vec2 coordinates = stride > set ? uvValues[1u + vertexIndex * stride + set].xy : vec2(0.0);
            if ((slot & 1) == 0)
            {
                outPackedBindingUV[slot / 2].xy = coordinates;
            }
            else
            {
                outPackedBindingUV[slot / 2].zw = coordinates;
            }
        }
    }
    else
    {
        int sets[5] = int[5](materialData[uMaterialIndex].bcTexSet, materialData[uMaterialIndex].mrTexSet,
                             materialData[uMaterialIndex].normalTexSet, materialData[uMaterialIndex].aoTexSet,
                             materialData[uMaterialIndex].emissiveTexSet);
        for (int slot = 0; slot < int(materialUVVectorCount * 2u); ++slot)
        {
            uint set = uint(
                max(slot < 5 ? sets[slot] : int(materialData[uMaterialIndex].featureTextures[slot - 5].properties.y), 0));
            vec2 coordinates = stride > set ? uvValues[1u + vertexIndex * stride + set].xy : vec2(0.0);
            if ((slot & 1) == 0)
            {
                outPackedBindingUV[slot / 2].xy = coordinates;
            }
            else
            {
                outPackedBindingUV[slot / 2].zw = coordinates;
            }
        }
    }
}
