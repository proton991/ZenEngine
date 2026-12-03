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
#endif
