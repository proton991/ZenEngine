# Lumen-mirror screen probes (plan, 2026-12-03)

A second mode of the screen-probe method that follows Lumen's screen probe gather: probes re-placed on a jittered
grid every frame with no probe lighting history, a wide probe filter, a per-ray clamp, per-pixel short-range AO, and
one 32-frame per-pixel history. Today's world-anchored probes stay the default until the user's eye check decides.

Status: stage P, L1 (`8f4b986a`), L2 (`cf6cce46`), L3 (`a796779b`), L4 (`238c3c8f`), L5 (`821e359d`), L6 (`f843ec07`),
L7 (`53cebf3f`) and the code-finished checks done; the user's eye check (E) is prepared. M1, Lumen's radiance cache
for the still-camera noise, is done; M2 measured what noise remains; M3, Lumen's cache update budget and a 32-frame
pixel history, is done.
The Lumen mode places its probes, updates Lumen's radiance cache around them, traces 64 importance-sampled rays per
probe to the cache's handoff distance and reads the cache beyond it, composites and filters them, and gathers
them per pixel through SH3, with the glossy reflections below roughness 0.4. A 32-frame per-pixel history gives the
final sky, bounce and specular, occluded by a half-resolution hardware-ray short-range AO that the history accumulates;
the raw images stay the un-occluded gather.

## Plan progress

| Stage | Status | Notes |
|---|---|---|
| P · Commit the cleanup, record the anchored SPIR-V | Done | Cleanup `2bfb8480`, plan `f0a0c46f`. Hashes of 73 anchored SPIR-V modules (627 in all) and the pinned anchored pass lists in `build/lumen-probe/stage-p/` |
| L1–L7 · Code stages, no measurements | Done | L1 (`8f4b986a`): `probeMode` setting, `--gi-probe-mode`, editor combo, setup round trip; `LumenProbe*` record path, uniform and adaptive placement. L2 (`cf6cce46`): one fused generate pass (BRDF SH PDF, lighting PDF from last frame's probe luminance with the world-cache fallback, refinement), Lumen variants of the shared trace and shade passes (64 rays), composite with the per-ray clamp `voxel_gi_lumen_max_ray_intensity` (10) and the minimum hit distance; last frame's probes count only behind a shader flag. L3: Lumen's 3-pass spatial filter (position and 10° angle weights, relaxed for probes no previous probe covers, unused moving-lighting hook); the lighting PDF reads the filtered luminance; untraced and invalid rays leave their texel without a sample; the cache-gap fallback is the probe's mean. L3 (`a796779b`). L4: the composite and filter carry each texel's escape fraction; SH3 per probe of sky, bounce and escape fraction; per-pixel gather (plane-weighted 2 × 2 plus adaptive probes and fallback weights, random pick, lookup jitter from `HybridSample`); diffuse at the normal, rough specular at the off-specular direction mapped to the anchored `rgb` + escape `a`; per-pixel environment sources; glossy reflections below 0.4; raw outputs. L4 (`238c3c8f`). L5: Lumen's pixel history for sky, bounce and rough specular in one pass (bilinear 2 × 2 reprojection with depth and normal tests, `α = 1 / (1 + n)` up to 10 frames, `1 / (1 + 4n)` without lighting, no clamp, fast-update hook), per-pixel frame counts, the sources kept out of the history, the final images from the history; the filter relaxes by Lumen's 40% / 4-frame rule. L5 (`821e359d`). L6: short-range AO traced at half resolution with 4 cosine visibility rays (`lumen_probe_ao.rgen`, Lumen's length rule, bent normal), upsampled stochastically and accumulated in the history pass with a neighbourhood clamp (scale 1), applied there to the final sky, bounce (`AOMultiBounce`) and rough specular (bent-normal specular occlusion); the history keeps only the sky's sources out, as the anchored history does, and the gather is L4's again. L6 (`f843ec07`). L7: the Lumen pass lists pinned in `HybridGIPassListTests.inl` (two tiers: specular with sky and temporal accumulation, and diffuse only without temporal accumulation; 54 probes in the 96 × 96 fixture; the history reads the gather's three signals and the AO and feeds scene lighting's sky and bounce), a [GIConfiguration.md section](GIConfiguration.md#screen-probe-layout), a tooltip on the editor's **Probe layout** combo (`ZenApp --help` already lists both options). Anchored SPIR-V 73/73 identical after each stage |
| Code-finished checks | Done | Records in `build/lumen-probe/checks/`. Release and debug builds of every target (only the known gli C4005 warning). RenderCore 661, Common 20, RuntimeLaunch 25, ConfigLoader 20, EditorRendering 77 and UIDrawPacket 18 tests pass; the pass-list pins pass in all four submission modes with both Lumen tiers. `--validation=required` launches of `anchored` and `lumen`: exit 0, no validation errors. Anchored SPIR-V 73/73 and the other 554 files identical to stage P; the anchored pins are unchanged. Every file the stages touched is LF without a BOM |
| E · The user's eye check | Prepared | Commands and checklist in section E; not run |
| M · Captures for problems the user names | M1–M3 done | |
| M1 · Noise fix: Lumen's radiance cache | Done | The Lumen mode was far noisier than anchored probes on a still camera; the plan had dropped Lumen's radiance cache as a performance feature. It now always uses the probe radiance cache with its far field (section 4): mark, update, lighting PDF, then rays that stop at the handoff. Still camera, junction view, light 3 on, 1080p, 7 × 7 box (`build/sra-near/still_noise.py`); wall band / bench band in %, one-frame step and 40-frame deviation. Raw gather (debug 7,2): step 38.9 / 47.8 → 32.3 / 37.5, deviation 27.7 / 34.1 → 26.5 / 29.3. After history (debug 8,2): step 2.79 / 3.60 → 2.52 / 3.13, deviation 3.20 / 4.29 → 4.85 / 9.58. The deviation rises because the bands drift over the 40 frames (bench +21%, wall −4%); without each pixel's linear trend it is 3.66 / 5.24 against 2.91 / 3.91. Wall-band level: raw 0.063 (unchanged), after history 0.060 (0.061 before; anchored 0.067). The target, anchored probes' 0.14 / 0.22 step after history, is not reached. Records in `build/lumen-probe/m1/` |
| M3 · Noise fix: Lumen's cache budget, 32-frame history | Done | M2 (measurements only, `build/lumen-probe/m2/`) split the still-camera noise left after M1: about 70% of the raw gather's frame-to-frame change is the per-frame ray seeds, which Lumen leaves to TSR; the rest is last frame's probes in the lighting PDF and the two caches' updates, whose noise is slow and survives the pixel history as drift. M3: the radiance cache spends Lumen's update budget (every new cell, then at most 100 updates a frame, oldest first; section 4), and the pixel history keeps 32 frames instead of Lumen's 10 (section 10). Same view, box and regions as M1; wall band / bench band in %. The junction view marks 137 cache cells, so the budget re-traces each about every 1.4 frames instead of every frame; alone it changes nothing measurable: raw step 32.4 / 35.9, after history 2.64 / 3.49 (M1: 2.52 / 3.13). With the 32-frame history, after history: step 0.94 / 1.24, deviation 2.88 / 6.80 (M1: 4.85 / 9.58); wall-band level 0.060, unchanged. What remains is mostly slow drift (deviation / step 3.1 / 5.5; the bench band rises 14% over the 40 frames). The anchored target, step 0.14 / 0.22 and deviation 0.93 / 1.70, is not reached. Measured only, not kept: Lumen's high-quality 8-pixel probe spacing on top gives step 0.75 / 0.91 and deviation 1.85 / 3.09 after history, for four times the probes. Records in `build/lumen-probe/m3/` |
| D · Default decision | Not started | The user decides |

## Working rule

- Code first, then the user's eye check, then captures only for a problem the user names. No captures, image dumps
  or profiling runs while the code stages are open.
- One ZenApp job at a time. The world cache is sized from free VRAM, so concurrent runs change each other's results.
- The hardware RT tier is the target (devices with a ray-tracing pipeline). Other tiers keep anchored probes.
- The anchored mode stays byte-identical: its SPIR-V and its pass list do not change.
- Performance is reported from reasoning only. No FPS, `--profile` or Nsight runs unless the user asks.

## Why

**Anchored probes draw a band that drifts along concave junctions while the camera turns.** Re-measured on
2026-12-03 after the cleanup (`build/sra-near/cleanup-post-dense.txt`, five sampling phases, after the pixel
history). The values are the change that repeats across phases, in percent RMS of the band's level:

| Measure | Wall–floor | Bench foot |
|---|---:|---:|
| 30-frame turn (300 → 330) | 3.06 | 4.10 |
| Still camera, 30 frames | 0.73 | 1.34 |
| 30 frames after the camera stops | 6.86 (mean −3.9%) | 7.40 (mean −3.7%) |

Each anchored probe keeps its world position and a 32-frame light history for hundreds of frames. The error that
comes from where a probe sits therefore persists, and it moves only when the layout slowly changes during a turn.

**Lumen has no persistent layout.** Its probes move to a new jittered position every frame, keep no lighting history,
and each pixel reads one probe picked at random. The layout error is redrawn at random every frame and becomes noise
that the per-pixel history averages away.

**The 2026-12-02 attempt copied only the placement.** It moved probes every frame and dropped their history, but kept
our 8-px spacing, our narrow filter and our gather, and it had no short-range AO
([ProbeJitterPlan.md in checkpoint e4898fe7](#references)). One-frame probes stayed about 50% noisy in the dark
junction band, and pixels whose history reset during motion showed that noise:

| Gate | Anchored | Jittered (E7 / E10) |
|---|---|---|
| Still junction band, pixels drifting > 5% over 64 frames | 10.95–12.43% | 9.23% / 7.78% |
| Wall pan blotch, continuous / stop-go | 0.488% / 0.459% | 0.872% / 0.653% |
| Walk band, arrival / +50 frames | 1.062 / 0.991 | 1.169 / 1.040 (E10: 1.016 / 0.999) |
| 4K turn, bright specks at landing (first visit / return / revisit) | 60 / 23 / 20 | 1,132 / 896 / 1,102 |

Lumen keeps one-frame probes quiet with two parts we did not copy: a filter about ±48 px wide and a per-ray clamp.
That filter blurs contact shading, which Lumen restores per pixel with short-range AO. This plan copies all of it.

## What Lumen does

Source: the local UE5 checkout, `E:\Dev\UE5`. Shader paths are under `Engine/Shaders/Private/Lumen`, C++ paths under
`Engine/Source/Runtime/Renderer/Private/Lumen`. Defaults are the console-variable values in that checkout.

| Part | Lumen default | Where |
|---|---|---|
| Uniform placement | One probe per 16 × 16 tile (`DownsampleFactor` 16). One offset for the whole grid each frame: `Hammersley16(frame % 8, 8) × 16`. Re-placed every frame, also on a still camera (`FixedJitterIndex` −1) | `LumenScreenProbeCommon.ush` `GetScreenTileJitter`; `LumenScreenProbeGather.cpp` |
| Adaptive placement | 8 candidate points per uniform probe (`NumAdaptiveProbes`). A probe is spawned where the uniform probes' summed interpolation weight is below 0.01. At most 50% of the uniform count (`AdaptiveProbeAllocationFraction`) | `LumenScreenProbeGather.usf` `ScreenProbeAdaptivePlacementMarkCS`, `MIN_PROBE_INTERPOLATION_WEIGHT` |
| Probe lighting history | None (`TemporalFilterProbes` 0) | `LumenScreenProbeGather.cpp` |
| Ray directions | 64 rays on an 8 × 8 octahedral grid (`TracingOctahedronResolution` 8). Importance sampled from a BRDF PDF (SH of the tile's pixel normals) times a lighting PDF (luminance of last frame's probe radiance at the reprojected position, or the radiance cache). Directions below PDF 0.1 are dropped and their rays refine the highest-PDF directions | `LumenScreenProbeImportanceSampling.usf`, `LumenScreenProbeGatherScreenData.usf` |
| Composite | One frame of rays per octahedral texel. Each ray's largest colour channel is clamped to 10 after pre-exposure (`MaxRayIntensity`). The minimum hit distance per texel is kept for the filter | `LumenScreenProbeFiltering.usf` `ScreenProbeCompositeTracesWithScatterCS`; `.cpp` |
| Spatial filter | 3 passes (`SpatialFilterNumPasses`). Per octahedral texel: self plus the 4 cross neighbours. Position weight `exp2(−1000 · (Δdepth / depth)²)`. Angle weight `1 − angle / 10°`, where the angle is between this texel's direction and the neighbour's hit point, with the neighbour's hit distance clamped to our own. Relaxed angle test where the probe was disoccluded; wider kernel where traced lighting moves | `LumenScreenProbeFiltering.usf` `GatherNeighborRadiance`, `ScreenProbeFilterGatherTracesCS` |
| Irradiance | Preintegrated per probe: octahedral irradiance (`IrradianceFormat` 1) or SH3 (0) | `LumenScreenProbeGather.cpp` |
| Per-pixel gather | 2 × 2 nearest uniform probes, bilinear weights over a tile expanded by one pixel, times `exp2(−10000 · (plane distance / depth)²)`. Adaptive probes in the tile add their own weights. A fallback weight (−1000) fills pixels with no support. One probe is picked at random by weight (`StochasticInterpolation` 1). The lookup position is jittered by up to one tile with blue noise (`FullResolutionJitterWidth` 1). Diffuse from the preintegrated irradiance at the normal; rough specular from the probe at the off-specular reflection direction | `LumenScreenProbeGather.usf` `CalculateUniformUpsampleInterpolationWeights`, `ScreenProbeIntegrateCS` |
| Short-range AO | On (`ShortRangeAO` 1), half resolution (`DownsampleFactor` 2), bent normal on. Default tracer: screen-space horizon search. Option: hardware rays (`ShortRangeAO.HardwareRayTracing` 1), 4 cosine rays per pixel (8 or 16 at higher quality), first-hit visibility, length `2 × MaxScreenTraceFraction` projected at the pixel's depth, with `MaxScreenTraceFraction = 2 × 16 / view size`. Bent normal = sum of visible directions / length of the sum of all directions; AO = its length | `LumenScreenSpaceBentNormal.cpp`, `LumenShortRangeAOHardwareRayTracing.usf` |
| AO application | After the temporal filter, in the composite: diffuse × `AOMultiBounce(albedo, AO)`, specular × occlusion from the bent normal (`ApplyDuringIntegration` 0) | `DiffuseIndirectComposite.usf` `GetShadingOcclusion` |
| Pixel history | Diffuse, rough specular and AO in one pass. Bilinear 2 × 2 reprojection with per-tap validity. `α = 1 / (1 + n)`, `n ≤ 10` (`MaxFramesAccumulated`). If this frame's lighting is invalid, `α = 1 / (1 + 4n)`. No neighbourhood clamp on lighting (the fast-update clamp is off); the AO history has its own clamp. Fast-update mode shortens `n` where traced lighting moves (hits on moving geometry) | `LumenScreenProbeGatherTemporal.usf` `ScreenProbeTemporalReprojectionCS` |
| Not used by default | Short-range GI (experimental, off), probe temporal filter, extra AO | `LumenScreenSpaceBentNormal.cpp`, `LumenScreenProbeGather.cpp` |

## What we keep, reuse, replace and add

**Kept from today's renderer, shared by both modes:**
- The hit trace and shading passes (`ScreenProbeTraceHits`, `ScreenProbeShadeHits`) with the world cache at hits.
  They take Lumen's hardware hit-lighting role. The Lumen mode builds its own variants of them (`lumen_probe_trace_hits`,
  `lumen_probe_shade_hits`) and replaces `ScreenProbeSampleHits` with its own ray generation.
- The probe radiance cache (`ProbeRadianceCache`, [RadianceCachePlan.md](RadianceCachePlan.md)) and its far-field
  lookup, as Lumen's radiance cache (M1). The Lumen mode builds variants of its mark, trace and shade passes with the
  Lumen probes' bindings (`lumen_probe_cache_*`).
- Per-pixel rays for compact environment sources (`RecordSources`, `residualEnvironment`). The probes keep leaving
  those sources out, so nothing is counted twice.
- `GlossyReflections` below roughness 0.4, which matches Lumen's split between traced and probe reflections.
- The outputs: sky, bounce and specular images plus the raw sky and bounce, so `HybridGIRenderer`, deferred lighting,
  debug views 7 and 8 and the capture tools work unchanged.

**Reused from checkpoint e4898fe7** (the 2026-12-02 attempt; ported, not restored as switches):
- `ProbeJitterOffset` and `ProbePlacementWord` (`ScreenProbeGI.cpp`), and the placement branches of
  `screen_probe_place.comp`: the per-frame Hammersley offset. Only the spacing changes, from 8 to 16 px.
- Stateless probes: one frame of rays, no predecessor.
- `ProbeJitteredGuide` (`screen_probe_proposal.comp`): last frame's radiance from the 2 × 2 probes around the
  reprojected position, with a binary plane test. It becomes the lighting PDF.
- No neighbourhood clamp on validly reprojected pixel history, and rough reflections inside the pixel history
  (`screen_probe_history.glsl`).

**Replaced: rules the old attempt changed to pass gates under the narrow filter:**

| Old attempt | This plan |
|---|---|
| 8-px spacing, 48 rays | 16-px spacing, 64 rays |
| One 24–40 px filter, junction angle test removed | Lumen's 3-pass filter with the 10° angle test |
| Our outlier limit | Per-ray clamp |
| Cubic B-spline gather with slope fit | Lumen's plane-weighted bilinear gather, random pick, lookup jitter |
| Two pixel-history stages (32 then 10 frames) | One 32-frame stage |
| Translation cap on pixel history | Not ported. It fixed the walk band; it returns only if M shows the walk-band lag |
| Proposal held through the 64-frame block | Fresh directions every frame |

**New:** BRDF PDF per probe, the composite with clamp and hit distance, the filter, SH irradiance, the gather, the
short-range AO pass, the Lumen pixel history and the AO application.

## Design

### 1. Switch and scope

- Setting `probeMode` in `rendering.gi.cone`: `anchored` (default) or `lumen`. Command line `--gi-probe-mode=`.
  An editor combo under the screen-probe method.
- It applies only with `--gi-method=screen-probes` on the RT pipeline tier. Elsewhere the mode reads as anchored,
  chosen by device capability, never by device or driver IDs.
- Older setups without the field load as anchored.

### 2. Code structure

- `ScreenProbeGI::Record` branches to a second record path for the Lumen mode. It owns its buffers and programs,
  named `LumenProbe*` with shaders `lumen_probe_*.comp` / `.glsl`, and shares `Bind`, `BindTrace`, `AddTracePass`,
  `RecordSources` and the hit passes.
- The anchored programs are not edited. Shared shader includes that need a change get a define the anchored
  programs do not set, so their SPIR-V stays byte-identical.
- The spacing is a compile-time constant of the Lumen programs (`ZEN_LUMEN_PROBE_SPACING` 16). The anchored
  `ZEN_SCREEN_PROBE_SPACING` stays 8.

### 3. Placement

- Uniform probes at `tile × 16 + Hammersley16(frame % 8, 8) × 16`, one offset for the whole grid. The frame counter
  advances on a still camera too.
- Depth and normal come from the jittered pixel. A tile with no geometry there has no probe.
- Adaptive probes: 8 candidate points per tile. A candidate becomes a probe where the uniform probes' summed gather
  weight (section 7) is below 0.01. The cap is 50% of the uniform count.

### 4. Ray directions

- 64 rays per probe, as four of today's 16-ray batches (`ZEN_LUMEN_PROBE_BATCHES` 4), traced and shaded by Lumen
  variants of the shared hit passes.
- One fused pass (`lumen_probe_generate_rays.glsl`, one 64-lane group per probe) computes both PDFs, refines and
  writes the ray list and the hit records. Lumen uses separate passes.
- BRDF PDF: SH of the cosine lobes of the tile's pixel normals.
- Lighting PDF: luminance of last frame's filtered probe radiance read at the reprojected position
  (`ProbeJitteredGuide`), one float per texel. For the share no previous probe covers (Lumen's `Transparency = 1 −
  accepted / 4`), the radiance cache gives the luminance where it covers the probe: the cache bin of 2 × 2 atlas
  texels holding the texel's direction, trilinear over the cache probes already traced. Where it does not, the world
  cache's lookup stands in. Where neither cache has a usable cell, Lumen uses 1; here the texel takes the probe's own
  mean instead (last frame's mean where last frame's probes count, else the mean of the texels a cache covers), so the
  share does not depend on the scene's brightness. With neither, the lighting PDF is uniform (BRDF only). Last frame's
  probes count only behind a shader flag: never on the first frame after the buffers are (re)created, after a mode
  switch or after a history reset. Nothing clears them.
- Directions whose combined PDF is below 0.1 are dropped; their rays subdivide the highest-PDF directions, as in
  `ScreenProbeGenerateRaysCS`.
- The texel jitter of the ray directions uses Lumen's non-LUT alternative (Hammersley16 with Rand3DPCG16) in place
  of its blue-noise texture.
- Directions below the probe's geometric surface are not traced. Their records carry no valid flag, and the composite
  leaves them out like a direction Lumen culls.
- Today's lamp lobes and learned lobes are not used: Lumen's lighting PDF covers the same bright directions.
- **Radiance cache (M1).** As in Lumen (`r.Lumen.ScreenProbeGather.RadianceCache` 1, the default), the Lumen mode
  always uses the probe radiance cache with its far field, whatever the anchored probes' `probeRadianceCache` setting.
  The order follows `LumenScreenProbeGather.cpp` (2478–2673):
  1. after placement, this frame's probes mark the eight cache cells around them (`lumen_probe_cache_mark.comp`, the
     anchored mark shader with the Lumen probes' bindings);
  2. the marked cells update: schedule, trace, shade and integrate, with Lumen's budget (M3,
     `lumen_probe_cache_budget.comp` and `lumen_probe_cache_schedule.comp`, as `LumenRadianceCacheUpdate.usf`):
     every new cell traces and counts its full cost, and what new cells leave of 100 updates re-traces the oldest
     cells, those this frame's probes marked first. New cells trace all 256 texels while the new cells' cost, one
     block of 64 rays each plus three more for each full trace, stays within the budget of 400 blocks (Lumen's
     `MinNewProbeTraceCost` rule); the rest trace one ray per 2 × 2 bin. Up to 100 new cells all trace in full,
     more than 100 leave nothing for re-traces, and only more than 400 exceed the budget, as in Lumen;
  3. the generate pass reads the cache in the lighting PDF (`lumen_probe_generate_rays_cache*.comp`);
  4. the trace (`lumen_probe_trace_far.rgen`) stops each ray at the handoff distance, two cell diagonals
     (Lumen's `TMin` + cell diagonal), and on a miss reads the cache beyond it with the anchored far-field lookup
     (`ProbeCacheFar`). The share the lookup cannot assign continues the trace from the handoff.
  - A surface read gives the composite the distance along the ray to the surface the lookup reprojected, for the
    filter's angle test; a sky read keeps the miss distance.
  - Without the cache's memory, the probes keep full-length rays and the world-cache lighting PDF (the programs
    without the cache, unchanged).

### 5. Composite

- One frame only. Per 8 × 8 octahedral texel: the weighted sum of its rays for two signals (sky and bounce, the
  split our deferred lighting needs) and the minimum hit distance. Each ray is dithered into a neighbouring texel as
  in Lumen, with the same Hammersley alternative half a period on. Rays without a valid result (untraced, invalid)
  add nothing; a texel no ray landed in gets hit distance −1, which the filter skips, as in Lumen.
- Per-ray clamp of the largest colour channel, as Lumen's `MaxRayIntensity`: setting `lumenMaxRayIntensity`
  (`voxel_gi_lumen_max_ray_intensity`, `--gi-lumen-max-ray-intensity`, the setup field), default 10, no editor
  control. Our renderer applies no exposure before its Reinhard tone map, so Lumen's pre-exposure is 1 here and its
  value carries over directly.
- Stored per texel as sky RGBE, bounce RGBE and the share of escaped rays (weighted like the radiance, so a texel
  covered by one escaped ray holds 1), with the distance as a float in a second buffer, both transient. The escape
  fraction exists for the specular image's alpha (section 7); Lumen keeps one radiance signal and has no such share.

### 6. Spatial filter

- 3 passes (`lumen_probe_filter.glsl`, one 64-lane group per probe), each per texel over the probe and the uniform
  probes of its 4 cross neighbour tiles, with Lumen's position weight `exp2(−1000 · (Δdepth / depth)²)` and 10° angle
  weight, the neighbour's hit distance clamped to our own. Adaptive probes filter with the uniform probes around their
  own tile, as in Lumen (`FILTER_SEARCH_ADAPTIVE_PROBES` 0). Sky, bounce and the escape fraction share the weights.
  Each pass reads the previous pass's radiance and the composite's hit distances.
- Relaxed angle test for disoccluded probes, by Lumen's rule (`ScreenProbeComputeBRDFProbabilityDensityFunctionCS`):
  the fused generate pass counts the probe tile's pixels that it accepts for the BRDF PDF, and among them those with no
  valid reprojected history tap or fewer than 4 accumulated frames (section 9's reprojection on last frame's pixel
  history). The probe is disoccluded when that count reaches 40% of the accepted pixels. Without a pixel history
  (temporal off, a reset, or the first frame) every pixel counts, so every probe relaxes, as in Lumen.
- The wider kernel for moving traced lighting needs hit velocity. Our scenes move lights, not geometry, so this
  starts as an unused hook (see section 9).
- The last pass also writes the luminance of the filtered radiance, which guides the next frame's rays, as Lumen
  keeps its filtered radiance for importance sampling.

### 7. Irradiance and gather

- SH3 per probe of the last filter pass's sky, bounce and escape fraction (`lumen_probe_irradiance.comp`, Lumen's
  `ScreenProbeConvertToIrradianceCS` with `IrradianceFormat` 0): each coefficient is the mean over the 64 texel
  centres of basis × value. SH3 also serves rough specular.
- Per pixel (`lumen_probe_gather.glsl`, Lumen's `ScreenProbeIntegrateCS`, 8 × 8 groups) on pixels with a receiver:
  - Lumen's plane-weighted bilinear 2 × 2 over the uniform probes (`exp2(−10000 · (plane distance / depth)²)` on a tile
    expanded by one pixel); each corner below 0.01 takes the adaptive probe of its tile with the largest weight; the
    fallback weights (−1000) where the sum is below 0.01; no support below 0.01 after that.
  - One probe picked at random by weight (`StochasticInterpolation` 1).
  - Lookup jitter of up to one tile (`FullResolutionJitterWidth` 1), halved from 5 m to 10 m of depth (Lumen's 500 to
    1000 units in centimetres; the scene's `unitScale` converts our depth to metres), kept only where the jittered
    pixel lies on the receiver's plane (`exp2(−10⁶ · (plane distance / depth)²) > 0.01`).
  - Noise for the jitter and the pick: `HybridSample` (Owen-scrambled Sobol rotations in Morton order per pixel, which
    spreads error as blue noise, and the R2 sequence over frames) at the Lumen frame index, with one dimension each.
    Lumen reads its blue-noise texture at `SCREEN_PROBE_JITTER_INDEX`.
- Diffuse sky and bounce from the picked probe's SH3 at the shading normal: Lumen's `EvaluateSHIrradiance` with AO 1,
  times 4π, over π, so the images hold the cosine-weighted mean radiance that deferred lighting multiplies by albedo.
  Bounce is scaled by the indirect intensity (`gi.volume.w`) as in the anchored gather. A receiver without support
  gets bounce age −1, as in the anchored gather; the Lumen probes have no history, so the age is 0 elsewhere.
- Rough specular, in the anchored specular image's convention:
  - Deferred lighting computes `max(env(R, roughness) · environment scale · a + rgb, 0)` with R the mirror direction
    (`deferred_lighting.glsl`); the forward path uses `a` for its other lobes. The anchored gather writes `a` = the
    probe lobe's escape fraction and `rgb` = the traced lobe minus `a · env(R, roughness) · scale`; glossy samples
    carry hit radiance in `rgb` and their escape fraction in `a`, so the two mix linearly.
  - Here: `R' = normalize(GetOffSpecularPeakReflectionDir(N, R, roughness))`. From the picked probe's SH3 at `R'`, with
    the same cosine lobe and factor 4 as diffuse: `S = sky(R') + bounce(R') · (reflections on ? gi.volume.w : 0)` (the
    anchored prefilter's hit gain), `a = clamp(escape(R'), 0, 1)` and `rgb = S − a · env(R, roughness) · scale` where
    the GI sky is on (`gi.lighting.y`), exactly as the anchored gather subtracts it.
  - Lumen's `ROUGH_SPECULAR_ALONG_REFLECTION_DIRECTION` path; Lumen's default (0) leaves rough specular to the
    diffuse SH or to BRDF-sampled probe reads.
  - With per-pixel environment sources, their specular is added where the probe lobe applies, as in the anchored gather.
- Glossy reflections (`GlossyReflections`) below roughness 0.4, blended over 0.35–0.4 exactly as in the anchored gather;
  receivers neither covers are marked for `GlossyUncovered` (`a` = −1).
- Per-pixel environment sources: with `residualEnvironment`, `RecordSources` resolves them and the gather adds them to
  sky (and specular), so each source tile is lit once.
- Outputs go to the raw sky, bounce and specular images, as the anchored gather writes them. The pixel history
  (section 9) gives the final images; without it (temporal off) the raw gather is final.

### 8. Short-range AO

- Lumen's hardware-ray option, on our RT pipeline: half resolution, 4 cosine rays per pixel, first-hit visibility,
  Lumen's length rule with 16-px tiles, bent normal and AO as in Lumen. Lumen's default tracer is a screen-space
  horizon search; the hardware option needs no thickness heuristics here.
- The AO is accumulated in the pixel history (section 9) with its own neighbourhood clamp (scale 1).
- Applied after the history inside the Lumen path's last pass: sky and bounce × `AOMultiBounce(albedo, AO)`,
  specular (`rgb` and `a`) × the bent-normal specular occlusion. Deferred lighting is not changed.
- Done in L6:
  - Trace (`lumen_probe_ao.rgen`, Lumen's `LumenShortRangeAOHardwareRayTracing.usf`), one launch per pixel of the
    half-resolution image (`(extent + 1) / 2`): the traced pixel stands for the full-resolution pixel
    `2 · traced + jitter`, Lumen's `GetDownsampledCoordJitter` 4-rooks pattern that cycles with the Lumen frame, kept
    on screen. Four cosine directions around the shading normal (`HybridSample` at the frame's four sample indices)
    from `HybridTraceOrigin` on the geometric normal; visibility through `HardwareOccluded` (first hit, closest-hit
    skipped, the shadow rays' miss and alpha-tested any-hit, the shadow-caster mask). Length:
    `MaxScreenTraceFraction · 2 · (half the view width at the pixel's depth)`, with
    `MaxScreenTraceFraction = 2 · 16 / view width`, the world size of 32 pixels. Output: the bent normal
    `Σ visible directions / |Σ directions|`, whose length is the AO, packed as unorm 11/11/10 (`PackRGB111110`);
    pixels without a receiver are unoccluded.
  - Upsampling, where Lumen does it: Lumen's temporal pass reads the half-resolution AO at
    `(pixel − 1) / 2 + StochasticBilinearOffset`, an offset its tile classification picks per pixel from
    `ComputeUpsampleWeights`. Our history pass computes those weights itself (no tile classification pass): per
    corner, the triangle weight from the pixel to the full-resolution pixel the traced pixel stands for, times
    `exp2(−5000 · (plane distance / depth)²)` and Lumen's upsampling normal weight; valid at a sum of 0.01, or 0.0001
    without any history tap; one corner picked by weight with `HybridSample`. An invalid sample reads the first
    corner and counts as invalid lighting (Lumen's `bValidReconstruction`).
  - Accumulation in the history pass: the group's traced AO with a one-pixel border in shared memory; last frame's AO
    over the valid taps (direction and length averaged apart, Lumen's `TShortRangeAO`), clamped to the mean ± one
    standard deviation of the 3 × 3 traced neighbourhood, then blended with the picked traced AO at the lighting's
    alpha. The history keeps it as a packed bent normal per pixel (R32UI, both sides).
  - Application in the same pass, from the accumulated AO: final sky and bounce × `AOMultiBounce(min(albedo, 0.5), AO)`
    (albedo: the G-buffer's `offscreen_albedo`; the probe path always runs at full resolution), and the final specular
    × `CalculateSpecularOcclusion(N, roughness, AO, V, bent normal)`, faded in with the rough share
    (`smoothstep(0.35, 0.4, roughness)`) so the traced glossy reflections stay un-occluded, as Lumen occludes only its
    rough specular. Receivers marked for `GlossyUncovered` keep their mark. Per-pixel sources are added to the final
    sky after the AO, since their visibility is traced per pixel.

### 9. Pixel history

- Lumen's rule for diffuse sky, bounce, rough specular and AO in one pass: bilinear 2 × 2 reprojection with per-tap
  depth and normal validity, `α = 1 / (1 + n)` with `n ≤ 10` (`n ≤ 32` here, section 10), `α = 1 / (1 + 4n)` when
  this frame's lighting is invalid, and no neighbourhood clamp on lighting.
- Fast-update mode is ported with its rule, driven by hit velocity. Our hits carry no velocity yet, so it stays at
  zero; light edits rely on the 32-frame window, Lumen's 10 frames in Lumen.
- Done in L5 (`lumen_probe_history.glsl`, `lumen_probe_reprojection.glsl`, one 8 × 8 group pass after the gather):
  - Reprojection as Lumen's `REPROJECT_LUMEN` tile classification: the history position from the G-buffer motion
    (camera and object motion together), exact where the CPU reports no change; per tap a depth test against last
    frame's view depth with threshold `previous clip w · 0.01 · mix(0.5, 1.5, noise) / mix(0.1, 1, N·V)` and a 45°
    normal test; taps of bilinear weight 0.01 or less are left out. Lumen's FinalWeights are the bilinear weights times
    validity, renormalized.
  - `n = min(weighted mean of (tap count + 1), 32)` limited by the fast-update amount, 0 without a valid tap (10
    until M3).
    `α = 1 / (1 + n)`, or `1 / (1 + 4n)` where the gather found no probe support (bounce age −1). Sky and bounce are
    clamped at 0, as Lumen clamps its lighting.
  - Per pixel, a 12-byte record holds the view depth, the encoded normal and the count and fast-update amount as two
    halves. The images and records are double-buffered (two sides × three RGBA16F + 12 B, 72 B per pixel; L6 adds
    the AO's R32UI, 80 B per pixel).
  - Rough specular blends with its history above the glossy band (`smoothstep(0.35, 0.4, roughness)`, as `e4898fe7`'s
    `screen_probe_history.glsl`), never on receivers marked for `GlossyUncovered`, whose marks also never serve as
    history. Its `rgb` is not clamped, since it may hold the subtracted environment term.
  - With per-pixel environment sources, the history keeps the sky without them, as the anchored history keeps the
    residual sky, and this frame's sources are added to the final sky after the blend. Specular keeps them, as the
    anchored path does (its sky-only source split, `SCREEN_PROBE_DIFFUSE_ONLY`, and no specular pixel history).
  - Sky and bounce ages (alpha) are the accumulated count `n`, as the anchored history writes its age; −1 marks only
    appear in the raw images.
  - Resets: `pixelReset`, a submitted reset, the mode switch, a resize and a change of the residual-sources setting
    clear the history (`hybrid.sampling.w` = 0: no tap is valid, every count starts at 0). The history needs
    `settings.temporal`; without it, the raw gather is final and every probe relaxes in the filter.

### 10. Deliberate differences from Lumen

| Lumen | Here | Why |
|---|---|---|
| One radiance signal | Sky and bounce kept apart | Deferred lighting and the compact environment sources need the split |
| Screen traces before the hardware rays, surface cache at hits | Hardware rays only, shaded with the world cache at hits | Our tracer; these are Lumen performance features |
| Screen-space horizon AO by default | Lumen's hardware-ray AO option | Simpler in our engine, no thickness tuning |
| AO applied in the final composite | Applied in the Lumen path's last pass | Keeps deferred lighting and the anchored path unchanged |
| Octahedral irradiance by default | SH3 | One representation for diffuse and rough specular |
| Fast update from moving geometry | Hook without velocity | Our scenes have no moving geometry yet |
| Lumen's own radiance cache: 32 × 32 texels per probe with mips and its own clipmap extents | The anchored probes' cache: 4 clipmaps of 48³ cells (level-0 cell = scene extent / 32), 16 × 16 texels with a sky or surface class and hit distance, a 4-update window (RadianceCachePlan.md), with Lumen's update budget (section 4) | One cache for both layouts, as the M1 task asks |
| Cache trace cost by camera distance (downsampled 1, normal 4, supersampled 16); re-trace priority by the frames between a probe's last trace and its last use, over clipmap + 1 | Every update traces 256 rays, one per texel; new cells that do not fit the budget in full trace 64, one per 2 × 2 bin. Cells this frame's probes marked re-trace before unmarked ones, each by the frames since its last trace over level + 1 | The anchored scheduler's priority buckets and job blocks, with Lumen's budget of 100 updates a frame (M3) |
| Pixel history `MaxFramesAccumulated` 10; TSR hides the stateless probes' per-frame noise | 32 frames, the anchored probes' probe window | No TSR here, so the history stands in for it: M2 found about 70% of the still-camera noise in the per-frame ray seeds. Light changes and disocclusions settle over up to 32 frames, the lag the anchored mode already has (M3) |
| Radiance cache sampled over one tracing texel's cone (a mip) for the lighting PDF | The cache bin of 2 × 2 atlas texels holding the texel's direction | The atlas has no mips; one bin is about one tracing texel's solid angle |
| Trilinear cache radiance in the ray's direction at the handoff | The anchored far-field lookup: each corner's surface texels reprojected along the ray, sky and surface drawn by their interpolated mass, the unassigned share traced on from the handoff | Reused as is (`ProbeCacheFar`); it keeps light from leaking through the cell |
| A cache read's hit distance from the cache probe's depth | The distance along the ray to the reprojected surface; a sky read keeps the miss distance | The lookup already reprojects onto the ray; the distance feeds only the filter's angle test |
| Blue-noise texture for ray jitter and composite dither | Lumen's Hammersley16 + Rand3DPCG16 alternative | No blue-noise texture in the engine |
| Float probe radiance textures | RGBE words per signal | Two signals in the memory of one |
| Separate BRDF PDF, lighting PDF and ray generation passes | One fused generate pass | Fewer passes, same arithmetic |
| Lighting PDF 1 where the radiance cache does not cover the probe | The world cache's lookup, then the probe's mean: last frame's, else that of the texels a cache covers | The share no longer depends on the scene's brightness |
| Below-horizon directions traced | Not traced; their texels count as without a ray | They point into the probe's own surface |
| History tap rejection by depth only (`RejectBasedOnNormal` 0) | Depth and a 45° normal test (`NormalThreshold`) | The plan asks for per-tap depth and normal validity |
| History taps rejected on foliage and hair; pre-exposure ratio applied to history | Neither | No such shading-model flags and no pre-exposure in our lighting images |
| Frame count and fast-update amount packed into the tile classification's pixel data | Exact counts as two halves in a 12-byte record per pixel, beside view depth and normal | No classification pass to pack them into; the record also feeds the next frame's taps |
| Reprojection computed once per pixel in the tile classification | Computed in the history pass and again in the generate pass (for the filter's disocclusion count) from the same inputs and noise | No tile classification pass; both see the same taps |
| Rough specular history for every pixel | Only above the glossy band (`smoothstep(0.35, 0.4, roughness)`, from `e4898fe7`); receivers marked for `GlossyUncovered` neither blend nor serve as history | The glossy reflections keep their own history, and the uncovered trace completes those receivers after the pass |
| No per-pixel sources | The history keeps the sky without the per-pixel environment sources; they are added back after the blend and the AO. Specular keeps them, so the specular occlusion also applies to them | As the anchored history: the sky's hard source shadows are never resampled, and both modes treat the source tiles alike |
| Temporal history always on (`Temporal` 1) | Follows `settings.temporal`; off gives the raw gather without short-range AO, and every probe relaxes in the filter | The setting gates the anchored history too; without a history Lumen's rule marks every probe disoccluded. The AO is accumulated and applied by the history pass |
| AO upsampling offsets from the tile classification's downsampled depth and normal | Computed in the history pass from the full-resolution guides at the pixels the traced pixels stand for | No tile classification pass or downsampled guide images |
| AO ray origin by camera-relative depth bias and `NormalBias` 0.1 | `HybridTraceOrigin` on the geometric normal | The offset every hardware ray of this tier uses |
| Specular occlusion on all rough specular | Faded in over the glossy band with the rough share (`smoothstep(0.35, 0.4, roughness)`) | Below the band the specular is the traced glossy reflections, which Lumen does not occlude either |
| All indirect sky light under the short-range AO | The sky's per-pixel environment sources are added after the AO, un-occluded; the specular keeps its sources under the specular occlusion | The sources' rays are traced per pixel to full length and already carry contact occlusion; the AO on top would count it twice. Lumen has no such split |
| One radiance signal | An escape fraction per texel, filtered and projected to SH3 with the radiance | The specular image's alpha (section 7) needs it |
| Blue-noise texture for the lookup jitter, probe pick, AO ray directions and AO upsampling pick | `HybridSample` | No blue-noise texture in the engine |
| Rough specular from the diffuse SH or BRDF-sampled probe reads (default) | SH3 at the off-specular direction (`ROUGH_SPECULAR_ALONG_REFLECTION_DIRECTION`) | The plan's choice: one representation for diffuse and rough specular |
| Jitter fade at 500–1000 units (cm) | 5–10 m, through the scene's world units per metre (`unitScale`) | Our scenes may be normalized to other units |
| One integrate shader | The Lumen gather repeats the anchored gather's 2 × 2 glossy read and blend instead of sharing an include | A shared include would change the anchored SPIR-V; the C++ setup is shared (`BeginGather`, `FinishGather`) |

## Stages

### P · Prerequisites (the user's go)

- Commit the cleanup on `gi-cleanup` (ZenTest's test edit on ZenTest main), so the mode builds on a clean tree.
- Record hashes of the anchored screen-probe SPIR-V and the anchored pass list for the code-finished check.

### L · Code stages (no measurements)

Each stage builds and leaves the anchored mode untouched.

| Stage | Content |
|---|---|
| L1 | `probeMode` setting, command line, editor combo and setup round-trip test. Lumen record path skeleton with its buffers sized for 16-px tiles plus 50% adaptive probes. Placement and adaptive placement |
| L2 | BRDF PDF, lighting PDF from last frame's probes, direction refinement, 64 rays through the shared hit passes, composite with clamp and hit distance |
| L3 | The 3-pass spatial filter |
| L4 | SH3 irradiance, the per-pixel gather, rough specular, raw outputs |
| L5 | The Lumen pixel history |
| L6 | Short-range AO pass and its application |
| L7 | Pass-list pin for the Lumen mode (`HybridGIPassListTests.inl`), `GIConfiguration.md` section, editor help text |

### Code-finished checks

- Release and debug builds through `tools/check_common.build`.
- RenderCore, Common, RuntimeLaunch, ConfigLoader, EditorRendering and UIDrawPacket tests.
- `--validation=required` launches of both modes. Every declared descriptor must be bound, which mock-RHI tests miss.
- Anchored screen-probe SPIR-V and pass list identical to stage P.
- Repository line endings stay LF.

### E · The user's eye check

Prepared, not yet run. The setup is the New Sponza setup of the earlier GI eye checks
([ProbeFreeGatherPlan.md](ProbeFreeGatherPlan.md#e-the-users-eye-check)) with the optimal preset: screen probes on the
RT pipeline at native resolution. `--gi-probe-mode` is not a configuration key, so the preset stays on. Close RTSS
first.

**Lumen layout** (windowed 1080p; for the 4K check use `--width=3840 --height=2160 --fullscreen`):

```powershell
build/x64-windows-msvc-release/bin/ZenApp.exe --setup=build/checks/pass-fusion-20261129/A1/setup.zenrender --width=1920 --height=1080 --windowed --gi-probe-mode=lumen
```

**Anchored probes, for the A/B check** (the same command with the other layout):

```powershell
build/x64-windows-msvc-release/bin/ZenApp.exe --setup=build/checks/pass-fusion-20261129/A1/setup.zenrender --width=1920 --height=1080 --windowed --gi-probe-mode=anchored
```

- **Compare in one launch.** Press F1, expand **GI settings** and switch **Probe layout**. A switch resets the GI
  history, so wait a few seconds before judging.
- **Scripted motion.** Add `--fixed-step --camera-path=Docs/HybridGI/ProbeFreeEyeCheck/turn-10.json`; the
  [eye-check inputs](ProbeFreeEyeCheck/) also hold `turn-45.json`, `turn-180.json`, `stop.json`, `walk.json`,
  `pan.json` and `pan-stop-go.json`. For the junction turns, stop and walk, add
  `--light-path=Docs/HybridGI/ProbeFreeEyeCheck/light-3-on.json` (the lantern intensity of the reproduction).
- **Free navigation** works as in any ZenApp run.

**Checklist:**
- concave junctions during turns (wall–floor lines, bench feet);
- bright specks and flashes when a turn lands, and on lantern trim;
- wall pan blotches, walking toward a wall;
- the still camera: any 8-frame shimmer from the jitter cycle;
- softness against anchored probes, and how dark the lantern surroundings get under the clamp;
- contact shading from the short-range AO: corners, bench feet and column bases against anchored probes, and any
  dark halo or crawling at depth edges.

### M · Captures, only for a problem the user names

| Problem | Measure | Anchored now | Target |
|---|---|---|---|
| Junction band moves while turning | `build/sra-near/pan.py stopdense` five phases, `redraw_dense.py` with the 300 → 330 pair | 3.06 / 4.10 | Near the still level, 0.73 / 1.34 |
| Still junction band | `bandflicker.py` | 10.95–12.43% | ≤ anchored |
| Wall pan blotches | `wallpan.py` | 0.488% / 0.459% | ≤ anchored |
| Walk band | `score2.py` walk | 1.062 / 0.991 | ≤ anchored |
| Specks at turn landings | `tools/gi_turn_noise.py` | 60 / 23 / 20 | ≤ anchored |

Misses within 1% of a limit count as passes.

### D · Default decision

The user decides after E and any M rounds. Removing the anchored mode is not part of this plan.

## Cost, reasoned (no profiling)

- Probe rays per pixel: 64 / 256 = 0.25, up to 0.375 with adaptive probes, against 0.5–0.75 for anchored probes.
- Short-range AO: 4 visibility rays at half resolution, one per pixel, with first-hit termination.
- Filter: 3 passes × 5 taps × 64 texels × 2 signals per probe, on a quarter of the anchored probe count.
- Hit records at 4K, adaptive slots included: about 48,600 probes × 64 rays × 24 bytes, about 75 MB, against
  194,400 × 48 × 24 bytes, about 224 MB, for anchored probes with reflections.
- Pixel history with rough specular and AO: two sides × (three RGBA16F images + an R32UI AO + a 12-byte record) =
  80 bytes per pixel, about 664 MB at 4K, against 56 bytes, about 464 MB, for the anchored pixel history's two images.
  Each frame adds transients: the half-resolution AO trace (1 byte per pixel) and the final sky, bounce and specular
  images (8 bytes per pixel each).
- Radiance cache (M1), memory: at its full 16,384 slots, the atlas holds 16,384 × 256 texels × 8 bytes = 32 MiB, the
  cell grid 4 × 48³ × 4 bytes = 1.7 MiB, the update's hit records 262,144 × 24 bytes = 6 MiB, and the slots and work
  lists about 0.6 MB: 42.2 MB in all, the same at every resolution (the launch log reports 42,207,840 bytes). Under
  memory pressure it shrinks by halves or is not allocated, and the Lumen probes then trace without it. Rays: with
  Lumen's budget (M3), 100 × 256 = 25,600 cache rays a frame once the cells are traced, under 1% of the 4K probe
  rays; new cells take the budget first, 256 rays each while they fit (all of them up to 100) and 64 for the rest. The probe rays stop at two cell diagonals
  (about 3.9 m at level 0 in New Sponza).

## Risks and abandon criteria

- **The premise.** If the eye check still sees the junction band move, M measures it. If the 30-frame turn drift
  stays above two thirds of anchored (2.0 / 2.7), placement is not the visible cause here: stop.
- **Motion noise, the old failure.** If wall pan or landing specks stay worse than anchored beyond the 1% tolerance
  after M rounds with Lumen's own controls (passes, clamp, AO rays), stop and keep anchored probes.
- **Remaining turn drift.** About 2.4% of the mid-turn deviation appeared with anchored and jittered probes alike in
  the 2026-12-02 work, so placement does not cause it. It may remain.
- **Softer GI.** 16-px probes and the wide filter blur bounce light. The AO restores contact shadow, not contact
  colour bleeding.
- **Darker bright bounce.** The clamp of 10 removes specks and also loses energy near the lanterns. The user has
  accepted darker results when an artifact goes, but the eye check decides.
- **Jitter cycle.** The 8-frame placement cycle fits four times into the 32-frame history (M3); with Lumen's
  10 frames a still camera could shimmer where probes disagree.

## Open decisions for the user

1. Start: commit the cleanup (stage P) and begin L1.
2. Clamp: Lumen's 10, as planned, or another value.
3. AO tracer: hardware rays, as planned, or Lumen's default screen-space horizon search.

## References

- Lumen: `E:\Dev\UE5\Engine\Shaders\Private\Lumen\` (`LumenScreenProbeCommon.ush`, `LumenScreenProbeGather.usf`,
  `LumenScreenProbeImportanceSampling.usf`, `LumenScreenProbeGatherScreenData.usf`, `LumenScreenProbeFiltering.usf`,
  `LumenShortRangeAOHardwareRayTracing.usf`, `LumenScreenProbeGatherTemporal.usf`, `../DiffuseIndirectComposite.usf`)
  and `E:\Dev\UE5\Engine\Source\Runtime\Renderer\Private\Lumen\` (`LumenScreenProbeGather.cpp`,
  `LumenScreenProbeImportanceSampling.cpp`, `LumenScreenProbeFiltering.cpp`, `LumenScreenSpaceBentNormal.cpp`,
  `LumenShortRangeAOHardwareRayTracing.cpp`).
- The 2026-12-02 attempt: `git show e4898fe7:Docs/HybridGI/ProbeJitterPlan.md` (design, gates, E7–E10).
- Junction drift findings: [GIConfiguration.md](GIConfiguration.md#screen-probe-junction-drift-investigated-2026-12-02).
- Screen probes today: [ScreenProbeGI.cpp](../../ZenRender/Source/Features/GI/ScreenProbeGI.cpp),
  [ScreenProbeGI.h](../../ZenRender/Include/ZenRender/Features/Shared/ScreenProbeGI.h),
  [HybridGIRenderer.cpp](../../ZenRender/Source/Features/GI/HybridGIRenderer.cpp),
  [deferred_lighting.glsl](../../ZenRender/Shaders/SceneRenderer/deferred_lighting.glsl).
- Pixel gather, the other method: [ProbeFreeGatherPlan.md](ProbeFreeGatherPlan.md).
