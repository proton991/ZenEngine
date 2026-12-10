#ifndef ZEN_SCREEN_PROBE_CONSTANTS
#define ZEN_SCREEN_PROBE_CONSTANTS
// The horizontal glossy filter maps one 8 x 8 workgroup onto a single row.
#define ZEN_GLOSSY_HORIZONTAL_GROUP_WIDTH 64u

#define ZEN_GLOSSY_RECEIVER_SPACING     2
#define ZEN_SCREEN_PROBE_SPACING        16u
#define ZEN_SCREEN_PROBE_RAYS           16
#define ZEN_SCREEN_PROBE_SPECULAR_RAYS  (ZEN_SCREEN_PROBE_RAYS * 4)
#define ZEN_SCREEN_PROBE_ADAPTIVE_TILES 1
#define ZEN_SCREEN_PROBE_HISTORY_FRAMES 2
// 64 cumulative probabilities, eight six-bit light indices and the scheduled diffuse batch count. Six words store three learned direction distributions.
#define ZEN_SCREEN_PROBE_PROPOSAL_WORDS 40u
// The filtered reflection levels per probe: the 8x8 octahedral radiance atlas, then three broad GGX levels
// of 4x4 directions. A single octahedral texel would erase hemisphere visibility and directional response
// on rough surfaces.
#define ZEN_SCREEN_PROBE_SPECULAR_TEXELS 112
// The radiance atlas each probe keeps as reflection history: one cell per 8x8 octahedral direction.
#define ZEN_SCREEN_PROBE_ATLAS_CELLS 64u
// The vertical filter appends one statistics vector per probe after the lighting coefficients.
#define ZEN_SCREEN_PROBE_FILTER_COEFFICIENTS 8u
// Eight lighting vectors; per signal: luminance moments, history age and ray variance;
// then the two source signatures and three incident direction distributions.
#define ZEN_SCREEN_PROBE_LIGHTING_VECTORS 12
// Each active probe receives at most this many batches, including the first frame.
// Diffuse-only probes spend the directions otherwise used for specular on diffuse lighting.
#define ZEN_SCREEN_PROBE_MATURE_BATCHES  2u
#define ZEN_SCREEN_PROBE_MAX_BATCHES     3u
#define ZEN_SCREEN_PROBE_DIFFUSE_BATCHES 5u
#define ZEN_SCREEN_PROBE_HIT_WORDS       6u
// Pixel stride of the coarse environment-source visibility; finer pixels trace only where it disagrees.
#define ZEN_SCREEN_PROBE_SOURCE_STRIDE 8u
// Receivers below this roughness take traced glossy reflections, which keep their own history. Above it the screen
// probes supply the reflection, fading in over the 0.05 below.
#define ZEN_GLOSSY_ROUGHNESS_LIMIT 0.50
#endif
