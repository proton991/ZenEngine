#ifndef ZEN_MATERIAL_CAMERA_GLSL
#define ZEN_MATERIAL_CAMERA_GLSL
layout(set = 1, binding = 0) uniform uCameraData
{
    mat4 uProjViewMatrix;
    mat4 uProjMatrix;
    mat4 uViewMatrix;
};

vec3 MaterialViewDirection(vec3 position)
{
    mat3 inverseRotation = transpose(mat3(uViewMatrix));
    vec3 view            = uProjMatrix[3][3] > 0.5 ? vec3(0, 0, 1) : -(uViewMatrix * vec4(position, 1.0)).xyz;
    return normalize(inverseRotation * view);
}
#endif
