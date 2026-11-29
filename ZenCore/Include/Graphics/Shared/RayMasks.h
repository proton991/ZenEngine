#ifndef ZEN_RAY_MASKS
#define ZEN_RAY_MASKS
// Scene TLAS instance masks, shared by SceneRayQuery and the ray shaders. Shadow and
// light-visibility rays trace only shadow casters; GI and reflection rays trace everything,
// including light fixtures (sg::SubMesh::castsShadows), which sit in instances of their own.
#define ZEN_RAY_MASK_SHADOW_CASTER 0x01u
#define ZEN_RAY_MASK_LIGHT_FIXTURE 0x02u
#define ZEN_RAY_MASK_ALL 0xffu
#endif
