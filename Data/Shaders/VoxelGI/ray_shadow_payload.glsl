#ifndef ZEN_RAY_SHADOW_PAYLOAD
#define ZEN_RAY_SHADOW_PAYLOAD
struct RayShadowPayload
{
    vec3 transmittance;
    vec3 opticalDepth;
    vec3 openSigma;
    uint state; // bit 0: occluded (cleared by miss shader), bits 1..31: candidate count
};
#endif
