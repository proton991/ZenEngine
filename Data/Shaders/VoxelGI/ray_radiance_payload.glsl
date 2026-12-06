#ifndef ZEN_RAY_RADIANCE_PAYLOAD
#define ZEN_RAY_RADIANCE_PAYLOAD
#include "hybrid_ray_result.glsl"
// Sampled-rough and direct-cone rays store UNORM8 receiver roughness in bits 16..23.
// Direct-cone rays also store the path length before the current segment in seed.
const uint kGlossySampledRough   = 256u;
const uint kGlossyDirectCone     = 512u;
const uint kGlossyMirrorEndpoint = 4u;
const uint kGlossyCoverageOnly   = 128u;
const uint kGlossyReturnLobe     = 64u;
struct HybridRadiancePayload
{
    // Raygen consumes shaded radiance and the geometry used for reservoir reuse.
    // Triangle indices and barycentrics stay local to closest-hit material evaluation.
    vec3 position;
    vec3 normal;
    vec3 radiance;
    vec3 continuationTransmittance;
    uint material;
    uint seed;
    uint skipNormalMap;
    uint continuation;
    // Opaque glossy hits can return a shading normal and integrated RGB response/roughness to raygen.
    uvec2 reflectedLobe;
    uvec2 reflectedGeometry; // TLAS instance and geometry index.
#ifdef HYBRID_COUNT_RAYS
    uvec4 breakdown;
    uvec4 rays;
    uvec4 candidates;
    uint  primaryFeature;
    uint  lightingFeature;
#endif
};
#endif
