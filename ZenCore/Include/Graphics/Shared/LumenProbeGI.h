#ifndef ZEN_LUMEN_PROBE_CONSTANTS
#define ZEN_LUMEN_PROBE_CONSTANTS
// The Lumen-mirror screen probes (probeMode lumen, Doc/HybridGI/LumenProbeModePlan.md). One uniform probe per tile of
// this many pixels (r.Lumen.ScreenProbeGather.DownsampleFactor). The anchored probes keep ZEN_SCREEN_PROBE_SPACING.
#define ZEN_LUMEN_PROBE_SPACING 16u
// Candidate points per uniform probe for adaptive probes (r.Lumen.ScreenProbeGather.NumAdaptiveProbes).
#define ZEN_LUMEN_PROBE_ADAPTIVE_SAMPLES 8u
// Adaptive probes are capped at the uniform count divided by this (AdaptiveProbeAllocationFraction 0.5).
#define ZEN_LUMEN_PROBE_ADAPTIVE_DIVISOR 2u
// The jitter cycles through this many Hammersley offsets (Lumen's SCREEN_TEMPORAL_INDEX, StateFrameIndex % 8).
#define ZEN_LUMEN_PROBE_JITTER_FRAMES 8u
// Words of the per-frame adaptive placement buffer per uniform tile: the candidate mask, the adaptive probe count and
// one adaptive probe index per candidate. The buffer starts with one word holding the spawned count.
#define ZEN_LUMEN_PROBE_TILE_WORDS (2u + ZEN_LUMEN_PROBE_ADAPTIVE_SAMPLES)
// Each probe traces one ray per texel of an 8 x 8 equal-area octahedron of directions
// (r.Lumen.ScreenProbeGather.TracingOctahedronResolution), as four of the shared hit passes' 16-ray batches.
#define ZEN_LUMEN_PROBE_OCTAHEDRON 8u
#define ZEN_LUMEN_PROBE_RAYS       (ZEN_LUMEN_PROBE_OCTAHEDRON * ZEN_LUMEN_PROBE_OCTAHEDRON)
#define ZEN_LUMEN_PROBE_BATCHES    4u
// Importance sampling refines a direction once (r.Lumen.ScreenProbeGather.ImportanceSample.NumLevels 1): a refined
// ray covers one texel of this finer octahedron.
#define ZEN_LUMEN_PROBE_REFINED_OCTAHEDRON (2u * ZEN_LUMEN_PROBE_OCTAHEDRON)
// Words per probe of the transient ray list: two 16-bit ray infos (texel and level) per word.
#define ZEN_LUMEN_PROBE_RAY_WORDS (ZEN_LUMEN_PROBE_RAYS / 2u)
// Words per probe texel of the composited and filtered radiance: sky RGBE and bounce RGBE.
#define ZEN_LUMEN_PROBE_RADIANCE_WORDS 2u
// Spatial filter passes over the probes (r.Lumen.ScreenProbeGather.SpatialFilterNumPasses).
#define ZEN_LUMEN_PROBE_FILTER_PASSES 3u
#endif
