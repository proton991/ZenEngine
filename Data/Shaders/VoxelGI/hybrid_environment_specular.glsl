#ifndef ZEN_HYBRID_ENVIRONMENT_SPECULAR
#define ZEN_HYBRID_ENVIRONMENT_SPECULAR
// The environment reflection deferred lighting adds for a lobe (SamplePrefiltered): the prefiltered map at the
// level selected by roughness, before the scene's environment scale. The includer declares coneEnvironmentMap,
// which GI passes bind to the same prefiltered map.
vec3 MaterialEnvironment(vec3 direction, float roughness)
{
    float lod = roughness * float(textureQueryLevels(coneEnvironmentMap) - 1);
    return textureLod(coneEnvironmentMap, EnvironmentDirection(direction), lod).rgb;
}
#endif
