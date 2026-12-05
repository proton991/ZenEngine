#version 460
#extension GL_GOOGLE_include_directive : require
#extension GL_EXT_ray_tracing : require
#include "ray_shadow_payload.glsl"
layout(location = 1) rayPayloadInEXT RayShadowPayload shadowPayload;
void main()
{
    // The low bit is occlusion; any-hit shaders accumulate RGB transmittance and candidate counts.
    shadowPayload.state &= ~1u;
}
