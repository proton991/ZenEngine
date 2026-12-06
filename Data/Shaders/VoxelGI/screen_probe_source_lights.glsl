layout(std430, set = 1, binding = 131) readonly buffer ScreenProbeSourceLights
{
    vec4  sourceLights[2u * ZEN_ENVIRONMENT_MAX_SOURCES];
    uvec4 sourceDispatch[2];
};
