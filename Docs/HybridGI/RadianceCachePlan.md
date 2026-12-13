# World radiance cache for screen probes (plan, 2026-12-01)

**R0–R5 completed on `claude/radiance-cache-4b1146`. The optimal preset keeps the cache off.** The directional guide missed the turn gate, refinement missed the night spark target, and off-screen prefetch improved first visits while worsening revisits. Far field with prefetch exceeded the frame-time and flicker limits. [Rendered quality measurements](#rendered-quality-measurements) · [R5 closure and per-pass timings](#r5-closure)

The goal is directional radiance in world space for the screen probes, following Lumen's radiance cache. Probes
use it to choose ray directions, and later, if a stage below earns it, for far-field radiance.

## Where we stand

The starting point is main at `d260598c`, with New Sponza, 3840 × 2160, the HW RT pipeline and native screen probes (the optimal preset). The historical Nsight comparison is the saved `head2` capture. Its recorded ZenEngine revision is `32ba3c49`; the R5 cache-off repeats provide the same-build comparison.

| Measure | Now | Done means |
|---|---|---|
| Night sparks, film take 19-23, sparks per still frame (`bound_checks.py sparks`) | 11.6–13.7 | about 5 or fewer (the level before `d260598c`) |
| Entrance bounce energy against the CUDA reference (`bound_checks.py energy`) | 0.72 overall, room shadowed 0.81 | at or above about 0.70 |
| 180° turn, stable error over frames 1–3 (first visit / return / revisit) | 6.54 / 3.23 / 6.65% | clearly lower; long-term target under 1% |
| Same turn, specks on landing frame 1 (first visit / return / revisit) | 441 / 133 / 90 | lower |
| Light-edit flicker (`lantern_edit_flicker.py`) | ≤ 0.01% | ≤ 0.01% |
| Frame time, Nsight, native 4K (`frametime.py`, run `head2`) | 27.3 ms | measured and reported |

What the numbers say about the causes:

- **Sparks come from mature probes in still frames.** The spark map (`showcase-gt-20261201/sparks-split-map`) puts
  them on walls, window bars and doors 2–5 m from the hanging lantern. `d260598c` let lantern interiors and the
  patches lit through gaps in the lantern glass carry their real energy: about 57,000 irradiance/π on an interior,
  against the old bound of 40. Rays reach those small, very bright patches rarely, and each such ray carries a
  large inverse PDF.
- **Nothing in the probe's sampling can point at such a patch.** The CDF lane is built from the predecessor's L1 SH,
  which cannot localize a source. The lamp lanes aim at the lamp itself and at the analytic closest lit point
  (`ProbeReflectedGuide`), not at what the opaque glass actually lets through. At night, a batch of 16 rays has 12
  lamp lanes, 2 uniform lanes and 2 CDF lanes.
- **The turn error is stable, not flicker.** On frames 1–3 only 0.14–0.20% of pixels change between frames. The
  first-visit and revisit legs carry 2.8–3.2% *dark* stable error. New probes do not find rare bright directions
  in their first frames: per [TurnRecoveryPlan.md](TurnRecoveryPlan.md), about 60% of the error is sky through
  openings. A new probe's CDF has only the cosine and the lamp prior.

## How Lumen does it (local UE5 checkout, `E:\Dev\UE5`)

**Order in a frame** (`LumenScreenProbeGather.cpp:2478–2673`):
1. Screen probes mark the radiance-cache probes they will read.
2. The cache updates, tracing its new probes in this frame.
3. Screen probes build their importance sampling.
4. Screen probes trace and filter.

**Lighting PDF of a screen probe** (`LumenScreenProbeImportanceSampling.usf:63–148`):
- It reprojects into last frame's probes and takes the 2 × 2 history probes around that point. A probe is accepted
  only if `exp2(-10000 (planeDistance / depth)²) > 0.1`.
- It averages their filtered radiance (`HistoryScreenProbeRadiance`) per octahedral texel.
- `Transparency = 1 − accepted / 4` of the lighting comes from `SampleRadianceCacheInterpolated` in the texel's
  direction. Without a cache, that share is 1.
- PDF = luminance, normalized per probe, multiplied by the BRDF PDF of the pixels that use the probe.
- **Structured importance sampling:** 64 rays (8 × 8). Rays with PDF below `MinPDFToTrace` (0.1) are reassigned
  to split the highest-PDF texels into 2 × 2 sub-texels, one refinement level. The composite weighs each ray by
  its texel's solid angle (`LumenScreenProbeFiltering.usf:77`). A wrong PDF therefore wastes rays but adds no
  bias. The BRDF alone, never the lighting, decides which texels go untraced.

**The radiance cache.** C++ in `LumenRadianceCache.cpp` and `LumenScreenProbeGather.cpp:602–676`; shaders in
`LumenRadianceCacheUpdate.usf` and `LumenRadianceCacheInterpolation.ush`.

| Property | Lumen default |
|---|---|
| Placement | 4 clipmaps around the camera, 48³ cells each, each level twice the size of the previous. Level 0 is 50 m across, so a cell is 1.04 m. |
| Allocation | Sparse: a probe exists only in a cell a screen probe marked. Atlas of 128 × 128 probes. |
| Probe | 32 × 32 octahedral radiance, 1,024 rays per update, one mip; depth atlas for occlusion. |
| Budget | `NumProbesToTraceBudget` 100 normal-cost probes a frame (× lighting update speed, × 10 while editing). Probes far from the camera trace downsampled, near ones supersampled. |
| Priority | Bucket 0 holds new probes: always traced, downsampled if they exceed the budget. Then log₂ buckets of (frames between last traced and last used) / (clipmap + 1) (`LumenRadianceCacheUpdate.usf:267`). |
| History | `MaxFramesAccumulated` 4. There are no resets. |
| Retention | Unused probes are kept 8 frames, then freed. |
| Ray start | `ProbeTMin` = cell diagonal (`LumenRadianceCache.cpp:1371`). |
| Far field | A screen-probe ray traces to `TMin + cell diagonal`, then reads the cache interpolated in its direction (`LumenRadianceCacheInterpolation.ush:189–204`, `LumenScreenProbeHardwareRayTracing.usf:137–144`). |

Lumen also clamps each screen-probe ray to `MaxRayIntensity`. That is the same fixed bound `d260598c` removed from
our world cache, so this plan does not adopt it.

## What ZenEngine has

- **Screen probes.** About 162,000 at 4K: an 8-pixel grid plus adaptive probes. Each batch traces 16 rays; mature
  probes trace 2 batches, young ones 3.
- **Ray lanes.** Rays are drawn from a mixture of lanes: uniform, lamp, learned lobe, environment and a 64-bin CDF.
  Each ray carries the full mixture PDF, which makes it one-sample MIS, so any CDF stays unbiased
  (`screen_probe_trace.glsl:89`).
- **The CDF** is world-aligned 8 × 8 full-sphere octahedral (`ProbeOctBin`) and built in
  `screen_probe_proposal.comp`. A mature probe keeps it frozen over a scrambled 64-frame block.
- **The radiance atlas** (`screen_probe_prefilter.glsl`) already is Lumen's history radiance: 64 cells per probe in
  the *same* bins as the CDF, RGBA16F. Each cell holds a 32-frame running mean of incoming radiance from that
  cell's rays. Today only reflections read it.
- **Probe rays have one segment.** A hit shades as emission plus reflectance × the world cache (`WorldLookup`). A
  miss shades as the environment (`ScreenProbeShadeHits`).
- **The world cache** (`world_cache*.glsl`, `WorldRadianceCache.cpp`) is a SHaRC-like hash grid of surface cells.
  Each cell holds six indirect and six direct axis-aligned irradiance records: 2,097,152 cells, 847 MB. It
  remains the hit-lighting cache. It cannot guide rays: it stores irradiance on surfaces, not radiance arriving
  at a point.
- **Cost at HEAD** (Nsight, 27.3 ms frame): `ScreenProbeSampleHits` 1.41 ms, `TraceHits` 1.21 ms, `ShadeHits`
  2.57 ms and `Proposal` 1.28 ms. About 5.2M probe rays a frame, roughly 1 ns per ray end to end.
- **Name clash.** `radianceCache` was the rejected 2026-11-14 hit cache, removed on 2026-12-03
  ([Phase 2 record](../GIRefinementPlan.md#phase-2-record-2026-11-14)). The new option is `probeRadianceCache`, with
  values off / guide / farField.

## Design

### 1. Neighbouring history first: guide by the radiance atlas (no new memory)

This is Lumen's `PROBE_RADIANCE_HISTORY` path. Our atlas already holds the data.

- In `screen_probe_proposal.comp`, the bin value comes from the history radiance `H(bin)` instead of the L1 SH.
  `H(bin)` is the mean of the source probes' atlas cells:
  - a probe with a predecessor reads it, plus the predecessor's 3 × 3 neighbours (aligned cells, as the specular
    spatial filter does), so a single lucky or unlucky cell does not freeze the CDF for a 64-frame block;
  - a relocated probe reads its 18-tap footprint (`ProbeHistoryFootprint`);
  - a probe without a predecessor reads the 2 × 2 previous probes around its reprojected position, accepted by
    Lumen's plane-distance test only. The cells are world-aligned, so no normal test is needed.
- `support(bin)` is the share of accepted taps that saw `bin` above their horizon (Lumen's `accepted / 4`).
- **Lanes.** When the probe's mean support is at least 0.5, the CDF lanes take over most of the lamp lanes, and
  the environment lanes when the history already holds the sky. The initial split per batch of 16, to be
  measured in R1, is: uniform 3, CDF 7, lamp 4, environment 2.
  - The 3 uniform lanes bound every ray's weight to at most 16 / 3 × 2π.
  - The 4 lamp lanes still react to a light edit at once: the CDF of a mature probe is frozen for its block.
- The 0.02 × mean floor and the cosine factor stay as they are.

### 2. The world radiance cache: probes with little history

**Placement.**
- Lumen's clipmaps: 4 levels, 48³ cells each, each level twice the size of the previous, centred on and snapped
  around the camera.
- Level-0 cell = scene maximum extent / 32, which is 1.13 m in New Sponza (bounds 1 × 0.55 × 0.66 normalized,
  1 m = 0.0276). Level 0 is then 54 m across and holds the whole scene. The outer levels serve larger scenes and
  cost nothing until something is marked there.
- R0 decides between /32 and /64 (0.57 m): the cell size sets the far-field handoff distance.
- The probe sits at the cell centre. As in Lumen, its rays start at `TMin` = cell diagonal (1.96 m).

**Allocation.**
- A pass after `ScreenProbeAdaptive` marks the 8 cells of each screen probe's trilinear footprint at its level, in
  an indirection buffer (4 × 48³ words).
- Marked cells without a probe take an atlas slot from a free list.
- Capacity is 16,384 probes (Lumen's 128²).

**Storage.**
- 16 × 16 full-sphere octahedral texels per probe, in the screen probes' mapping (`DecodeGBufferNormal`). Each
  screen-probe bin is then exactly 2 × 2 cache texels.
- RGBA16F: RGB radiance and the mean hit distance. Rounding is stochastic (`StochasticPackHalf`) so the running
  mean keeps converging.
- 16 is half of Lumen's 32. Screen probes resolve 8 × 8 per sphere, so 16 gives Lumen's one level of refinement
  (R2b) and per-texel parallax for the far field without 4× the rays and memory.
- Per-probe metadata (16 B): cell, level, last traced, last used, update count.

**Update.**
- **Budget:** 1,024 normal updates a frame × 256 rays (one stratified, jittered ray per texel) = 262,144 rays.
  That is 5% of the screen probes' rays. With an expected 3,000–8,000 marked probes per 4K view (R2 logs the real
  count), each visible probe is refreshed every few frames.
- **Priority** is Lumen's histogram:
  - Bucket 0 holds new probes. They are always traced, at 8 × 8 (64 rays) when they exceed the budget.
  - Visible probes follow log₂((frame − last traced) / (level + 1)).
- **Off-screen refresh.** Unlike Lumen's 8-frame retention, unused probes stay until a new probe needs their slot
  (least recently used first), or until the clipmap scrolls past them. A retained probe's importance is divided
  by 16, so it is refreshed only from budget the visible probes leave, roughly every 1.5–3 s.
  - A turn back to a view seen before finds its cache warm.
  - On a first visit, the probes are created in the frame that first marks them. They are traced before the
    proposal reads them, as in Lumen's order, so landing frame 1 already has guidance.
  - Proactive marking from world-cache cells behind the camera is R4, built only if the first visit still lags
    the revisit.
- **Tracing and shading.** The rays reuse the record-only RT pipeline of `ScreenProbeTraceHits`. Shading is the
  same function as `ScreenProbeShadeHits`, factored out:
  - a hit gives emission plus reflectance × `WorldLookup`, with `WorldMissDiffuse` on cold cells;
  - a miss gives the environment, the residual one when the screen probes use residual sky.

  The cache therefore estimates exactly what a screen-probe ray beyond `TMin` would see, at the same expected
  value.
- **History.** Each texel keeps a constant window of 4 updates (Lumen's `MaxFramesAccumulated`). Nothing resets it,
  and there are no light-edit rules. If R3's flicker guard fails, the window rises to 8 (the world cache's indirect
  window).

### 3. The sampling distribution of new and relocated probes

The proposal combines the history radiance `H` from section 1 and the cache radiance `C`:

```
L(bin) = support(bin) · H(bin) + (1 − support(bin)) · C(bin)
w(bin) = (L(bin) + 0.02 · mean L) · max(n · ω_bin, 0.02) · Ω_bin       (normalized into the 64-bin CDF)
```

- `C(bin)` is the trilinear mean over the 8 surrounding cache probes of the bin's 2 × 2 texels. Probes not yet
  traced get weight zero. Where no cache probe is valid, `C` falls back to today's lamp-cone prior and cosine.
- Only probes whose support is below 1 read the cache: new, relocated, and cells below their source's horizon. A
  mature probe with full history uses `H` alone, as in Lumen. R2 measures one variant that mixes `C` into mature
  probes, and keeps it only if sparks remain after R1.
- **Why it stays unbiased:**
  - `H` and `C` come from earlier frames, or from cache rays this frame with their own sequences. The CDF is fixed
    before the probe draws its rays.
  - Every ray is weighted by the full mixture PDF, so any CDF gives an unbiased estimate.
  - The uniform lanes bound the weights (defensive importance sampling). A source the cache has not yet found costs
    variance, never bias.
  - The 64-frame frozen block and the quantized CDF evaluation stay as they are.
- **R2b, if R0 shows that sources smaller than a bin remain.** After a CDF bin is chosen, a second step picks one of
  its 2 × 2 cache texels by the cache's values, and the PDF includes that factor. This is Lumen's one-level
  subdivision, done as sampling instead of reassigning rays.

### 4. Should probe rays stop and read the cache? Yes, but only as stage R3, behind its gate

- **For:**
  - Lumen does it for every screen-probe ray.
  - The turn error is dark stable error from rare bright far sources (sky through openings, sunlit patches). A
    cache texel has already averaged them over 256 rays × 4 updates × 8 interpolated probes.
  - Shorter screen rays make `TraceHits` cheaper.
  - The cache shades hits exactly as the screen probes do, so it does not change the expected energy except
    through parallax, interpolation and lag.
- **Against:**
  - Leaks and parallax near thin walls.
  - Cache noise is shared by every probe that reads a cell, so it shows as area flicker rather than specks.
  - Far-field light lags a light edit by the refresh period × 4 updates.
- **Design:**
  - A screen-probe ray traces to `TMin + cell diagonal` (3.9 m at /32, 2.0 m at /64).
  - On a miss within that distance, it reads `C` in its exact direction: bilinear over the 16 × 16 texels,
    trilinear over the 8 probes.
  - Each probe is weighted by its stored hit distance, as in Lumen's depth-tested sphere parallax.
  - Hits within the distance shade as today. Reflections read the same per-ray values, so they follow.
- **Sparks:** far field reaches the sparks only if they come from rays longer than the handoff. R0 measures that.

### 5. VRAM against the planner

| Resource | Size |
|---|---|
| Radiance atlas, 16,384 × 256 × 8 B | 32.0 MiB |
| Cache ray records, 262,144 × 24 B (`ZEN_SCREEN_PROBE_HIT_WORDS`) | 6.0 MiB |
| Indirection, 4 × 48³ × 4 B | 1.7 MiB |
| Metadata, free list and priority histogram | 0.3 MiB |
| **Total** | **about 40 MiB** |

- **The world cache is at the edge of its keep rule.** At 4K in New Sponza it holds 2,097,152 cells (847 MB). Its
  32-frame replan already grants only 524,288, which is exactly `live / 4` in `ChooseGIRadianceCacheCapacity`. If
  40 MiB came out of the headroom the planner sees, the plan could fall to 262,144, and the world cache would shrink
  8× on the next replan.
- **So both caches count as one GI-cache allocation.** `WorldRadianceCache::Allocate` passes the radiance cache's
  bytes together with its own as `existingBytes` to `PlanGIRadianceCache`, so adding the radiance cache cannot
  change the world cache's plan.
- **Under real memory pressure** the keep rule does not apply. The radiance cache then falls back to 8,192, then
  4,096 probes, then off. With the cache off, the probes keep today's behaviour.
- **Gate in R2:** the log shows `World radiance cache: 2097152 cells`, and the replan does not drop below 524,288.

### 6. Expected cost (to be measured in R5)

| Item | Estimate |
|---|---|
| Steady cache: 262,144 rays, plus mark, allocation, priority and integration | about 0.4–0.5 ms |
| Turn landings: new probes over budget trace at 64 rays | up to about +0.5 ms on those frames |
| Cache reads in the proposal (only probes with support below 1) | about 0.1–0.3 ms while moving |
| R3 far field: shorter `TraceHits`; cache reads replace `WorldLookup` for misses | about neutral |

The target is at most +1 ms steady at 4K, the turn test's cost guard.

## Stages and gates

Each stage has one deciding measurement, repeated once, because native launches are not bit-identical. Guards run
once. No run takes over about 20 minutes without asking first.

| Stage | Change | Deciding measurement | Guards |
|---|---|---|---|
| R0 | **Variance attribution, no rendering change.** A debug build packs each ray's hit distance into its resolved record. Two captures: night take frame 100, and the turn's first-visit landing frame 1, with the same poses' settled atlases. The script attributes each probe's squared deviation by hit distance (0–1, 1–2, 2–4, > 4 m) and by whether the ray fell in the settled atlas's brightest bins (8 × 8) or brightest sub-cells (16 × 16). | Share of variance that perfect 8 × 8 guidance, 16 × 16 guidance, and a 2 m or 4 m handoff could remove. This sets the R1 lane split, the cell size (/32 or /64), R2b, and whether R3 targets sparks. | none |
| R1 | Section 1: CDF from neighbouring history atlases, and lanes rebalanced toward the CDF | Night sparks per still frame (`bound_checks.py TAG sparks`): kept if at least 25% lower | Energy (`bound_checks.py TAG energy`) within ±2% |
| R2 | Section 2 and 3: clipmap cache, allocation, priority, 16 × 16 traces, history; the proposal mixes `H` and `C` | Turn (`gi_turn_noise.py`): first-visit and revisit stable error over frames 1–3 at or below 4.9% (from 6.54 / 6.65) | World cache keeps 2,097,152 cells; a validation launch is clean (every declared descriptor bound) |
| R2b | Sub-texel refinement of the chosen bin (only if R0 shows sources smaller than a bin) | Night sparks | — |
| R3 | Section 4: far-field handoff | Turn frames 1–3, further down from R2 | Energy at or above 0.70; night sparks about 5 or fewer |
| R4 | Proactive off-screen marking (only if first-visit frame 1 is still clearly worse than revisit after R3) | First-visit against revisit, frame 1 | — |
| R5 | Close | Light-edit flicker ≤ 0.01% (`lantern_edit_flicker.py`), then Nsight at native 4K (`frametime.py`) against 27.3 ms, per pass | — |

- **Code checks** stay focused (`AGENTS.md`):
  - clipmap and indirection index math, including negative coordinates and scrolling;
  - the planner case where the world cache keeps its capacity with the radiance cache present;
  - pass-list pins for the new passes (`HybridGIPassListTests.inl`).

  The option stays off by default until R3 or R2 is accepted. The optimal preset switches then.
- **Scope:** HW RT tier only. The Compute tier keeps today's behaviour.
- **Effort, roughly:** R0 2 h; R1 half a day; R2 2–3 days; R3 1 day; R5 an hour of runs.

### R0 measurements, 2026-12-01

Each pair below comes from two independent native 4K hardware RT launches. Night uses frame 100 of take 19-23. The turn uses first-visit landing frame 306. After 256 held frames the diagnostic accumulated an independent directional atlas for another 256 frames. More than 99.99% of the target anchors matched the settled anchors exactly.

| Probe population | Estimated variance reduction with 25% ideal 8 × 8 guidance | With 25% ideal 16 × 16 guidance | Squared deviation beyond 2 m | Beyond 4 m |
|---|---:|---:|---:|---:|
| Night, 3,127 probes around the spark-map tiles | 27.0 / 36.4% | 36.2 / 47.1% | 11.8 / 10.7% | 7.0 / 6.2% |
| Turn landing, 164,726 probes | 44.5 / 44.5% | 53.4 / 54.1% | 76.3 / 75.8% | 72.5 / 72.3% |

The ideal guidance calculation uses the settled flux distribution at the target probe and preserves 75% of its production PDF. The measured distance shares include escaped sky. These results motivated the 16 × 16 R2b experiment and a level-zero cell width of scene extent / 32 (1.13 m). The handoff is twice the cell diagonal, about 3.9 m. Rays beyond 4 m account for a much larger share of per-ray squared deviation at the turn than around the night spark-map tiles. Rendered spark counts and turn errors are measured separately below.

Local evidence lives in `build/r0/`. It includes the diagnostic patch against `d260598c`, launch manifests, raw ray records, scorer, per-distance and per-bin breakdowns, and `results.json`.

### R1 measurements, 2026-12-01

The night replay did not reach the 25% spark reduction required to keep R1. The default retains the original sampler. The later world-cache experiments reuse the history guide on new and relocated probes.
All three candidates built the CDF from neighbouring atlas history. With four local-light lanes and three uniform lanes,
the initial split assigned both unused environment lanes to the CDF at night (nine CDF lanes). The second split gave
those two lanes to learned directions when available (seven CDF lanes). The last run kept that split and divided
mean support by the actual number of bin centers above the receiver horizon. The earlier runs assumed 32 such bins,
while a +Z receiver has 24 bin centers strictly above its horizon and 16 exactly on it.

| Candidate | Guide off, sparks/frame (A, B) | Guide on, sparks/frame (A, B) | Change in mean sparks | Entrance energy, on / off |
|---|---:|---:|---:|---:|
| Initial atlas split | 16.75, 10.28 | 14.86, 16.36 | +15.5% | 0.712 / 0.713 |
| Two learned lanes at night | 15.36, 13.67 | 14.89, 12.53 | -5.6% | 0.717 / 0.713 |
| Two learned lanes, corrected support | 10.69, 14.61 | 14.58, 12.72 | +7.9% | 0.714 / 0.723 |

Each spark measurement scores 36 still frames from take 19-23 with the original `bound_checks.py` metric.
Each spark launch used the optimal preset, hardware RT, fullscreen 3840 × 2160 framebuffer and GI, async compute off,
and 2,097,152 world-cache cells. Each spark on/off pair used matching executable and shader hashes. Energy uses the N1
entrance CUDA reference, a 3840 × 2160 render and a 1280 × 720 window. The initial and learned splits shared the
first energy control. The corrected build has its own.

The local worktree’s `build/r1/` directory holds `results.json`, the per-launch argument lists and SHA-256 hashes,
frame metadata, spark counts, maps and the three tested patches against `d260598c`.

### Implemented configurations

The experimental modes are exposed through `--gi-probe-radiance-cache=off|guide|farField` and the numeric `rendering.gi.cone.probeRadianceCache` setting (0, 1 or 2). They use the hardware screen-probe path with temporal and glossy history available. `probeCacheMatureMix`, `probeCacheRefine` and `probeCachePrefetch` are independent boolean setup fields. Their defaults are false.

* **Guide.** New and relocated probes combine directional atlas history with the current frame's world-probe traces. Retained mature probes keep the original proposal after R1's rejection. The optional mature experiment halves the history coefficient in each bin, so an available world-cache estimate supplies at least half that bin's radiance blend before PDF normalization. A 16,384-slot cache allocated 42,207,840 bytes in the native run. The world cache kept 2,097,152 cells over a replan of 524,288. Both revised far-field runs without prefetch marked 878 distinct cells, allocated 300 new cells, updated 1,024 probes and traced 262,144 rays on the first landing.
* **Refinement.** Four two-bit weights per coarse bin encode the conditional distribution for the aligned 2 × 2 texels. All 64 sets of weights are frozen alongside the coarse proposal. Each history side needs 16 additional words per screen probe, totaling 47.46 MiB at this resolution. The additional resident storage counts toward the combined cache allocation in the world-cache planner. A check of 3,145,728 frozen draws found zero draws into a zero-weight texel after constraining the stored octahedral coordinate to its selected texel.
* **Far field.** The original handoff accepted only homogeneous neighborhoods and continued the original ray on disagreement. The stored classifications covered four recent samples, while the running radiance mean still contained earlier sky or surface contributions. The revised version tracks whether a texel has ever seen sky or surface for the lifetime of its slot. A mixed texel remains ineligible for far-field substitution. Pure-sky taps and depth-consistent, parallax-corrected surface taps accumulate separately. The shader selects each channel with its interpolation weight and traces the original ray for the remaining probability. A synthetic mixed-footprint check reproduced the interpolated channel energy to within 0.0000012. Spatial interpolation can still move energy across real occluders.
* **Off-screen prefetch.** Recent world-cache path vertices provide candidate world positions behind or outside the camera frustum. The stage verifies the cell key and resolved record before scheduling up to 16 free-slot updates (1,024 extra rays) after visible work. `probeCachePrefetchCount` records the number actually scheduled.

### Rendered quality measurements

**R2 through R4 turn.** Each triple is first visit / return / revisit on the 3,387-frame native replay. The stable column compares the mean of landing frames 1–3 with the settled view. The frame-1 column counts pixels above the fixture's relative and absolute thresholds. Specks are counted separately.

| Configuration | Stable error, frames 1–3 (%) | Frame-1 noisy pixels (%) | Frame-1 specks |
|---|---:|---:|---:|
| Historical optimal | 6.54 / 3.23 / 6.65 | 8.62 / 4.05 / 8.77 | 441 / 133 / 90 |
| Guide A | 6.06 / 1.94 / 6.12 | 8.45 / 2.51 / 8.38 | 119 / 33 / 50 |
| Guide B | 6.07 / 2.01 / 6.00 | 8.55 / 2.54 / 8.17 | 7 / 17 / 3 |
| Original far field A | 10.09 / 2.84 / 7.20 | 12.17 / 3.30 / 9.14 | 124 / 59 / 46 |
| Original far field B | 10.69 / 2.85 / 8.91 | 12.98 / 3.14 / 10.62 | 85 / 46 / 39 |
| Revised far field A | 13.85 / 3.10 / 7.76 | 16.19 / 3.69 / 9.67 | 22 / 41 / 4 |
| Revised far field B | 15.68 / 2.94 / 6.32 | 18.31 / 3.49 / 8.11 | 27 / 6 / 53 |
| Revised + prefetch A | 10.32 / 2.75 / 8.42 | 12.19 / 3.15 / 10.45 | 3 / 43 / 9 |
| Revised + prefetch B | 12.22 / 6.19 / 8.49 | 14.11 / 6.64 / 10.52 | 134 / 43 / 74 |

R2 improved the three stable-error scores relative to the historical run but missed the 4.9% requirement on first visit and revisit in both repeats. Both far-field variants worsened first-visit error. R4 narrowed the revised far field's frame-1 first-visit/revisit gap from 6.52 to 1.73 percentage points in A and from 10.20 to 3.59 in B. First visit improved by 4.01 and 4.20 points, while revisit worsened by 0.78 and 2.41 points. Visible first-landing allocations fell from 300 in both runs to 25 and 22 at identical demand (878 cells). Prefetch improved its targeted measure twice. First-visit error still exceeded the guide-only runs and the historical optimal preset. The revised far field with prefetch is the opt-in experimental configuration measured in R5.

**R2 and R2b night replay.** Each observation is the original 36-still-frame score from take 19-23. The four rows below use the same release executable and shaders; each pair is two separate launches. Frame sidecars verify the effective mode and flags, native fullscreen 3840 × 2160 hardware RT, async compute off and 2,097,152 world-cache cells.

| Configuration | Sparks/frame A | B | Mean |
|---|---:|---:|---:|
| Cache off | 10.33 | 11.69 | 11.01 |
| Guide, baseline proposal on retained mature probes | 14.36 | 14.50 | 14.43 |
| Guide, mature mix, coarse 8 × 8 PDF | 17.81 | 14.47 | 16.14 |
| Guide, mature mix, 2 × 2 refinement | 15.97 | 17.72 | 16.85 |

Refinement reduced the first score and increased the second. Its paired mean was 4.4% above the same mature-mix coarse guide. The rendered results give no basis to enable mature mixing or refinement by default.

**R3 entrance and night guards.** The CUDA comparison uses a 3840 × 2160 render in a 1280 × 720 window. The direct-light ratio is 1.002 in all three configurations.

| Configuration | Overall indirect / reference | Shadowed room / reference | Receivers 2–4 m from lamp / reference | Night sparks/frame |
|---|---:|---:|---:|---:|
| Historical reference build, cache off | 0.720 | 0.806 | 0.808 | 11.6–13.7 |
| Original far-field lookup | 1.046 | 2.206 | 2.504 | 11.69 |
| Revised far-field lookup | 0.980 | 1.912 | 2.101 | 11.08 |

Both handoffs exceeded the 0.70 overall energy floor and missed the target of about five sparks per still frame. The entrance ratio maps show broad overlighting in shadow. The matched direct-light levels and the disabled entrance environment locate the excess in the indirect response. A plausible mechanism is interpolation across different surfaces at similar depths. The aggregate ratios do not identify individual leaking rays. In the held arcade view, the cache-off and revised images had mean display levels of 12.06 and 12.11 on the 0–255 scale at 600 × 338. Visually, the large shadow excess was clearer in the entrance ratio maps. The matched arcade thumbnails are in `build/radiance-plan/held-landing.png`.

### R5 closure

**Frame time.** Each Nsight trace contains 30 native 3840 × 2160 ZenApp frames at locked base clocks. The captured process used hardware RT, native GI, fullscreen, threaded RHI, GPU culling and async compute available, matching `head2`. Image-quality replays used async compute disabled. Each of the six branch measurements retains its raw trace and manifest with executable and shader hashes, exact arguments, setup and input hashes, and effective mode. The historical reference retains its exported tables and manifest.

| Configuration | Median frame time (ms), A / B | p95 (ms), A / B |
|---|---:|---:|
| Historical head2 | 27.308 | 27.895 |
| Cache off | 28.822 / 28.311 | 29.101 / 28.945 |
| Guide only | 28.323 | 28.774 |
| Revised far field | 30.032 | 30.978 |
| Revised far field + prefetch | 29.919 / 29.553 | 30.228 / 29.717 |

Far field plus prefetch cost 1.097 and 1.242 ms over matched cache-off runs, exceeding the +1 ms target twice. Its deltas against historical head2 were 2.611 and 2.244 ms. The near-segment and cache lookup raised ScreenProbeTraceHits from 1.207 ms in both off runs to 3.071 / 3.072 ms. ScreenProbeShadeHits fell from 2.826 / 2.631 to 1.783 / 1.782 ms. Guide-only and prefetch-off far field each have one diagnostic trace.

<details>
<summary>All GPU pass medians at native 4K (ms)</summary>

The profiler sums repeated GPU markers per frame before taking the 30-frame median. Pass intervals can overlap. A dash indicates an absent marker.

| Pass | Historical head2 | Off A / B | Guide | Far field | Far field + prefetch A / B |
|---|---:|---:|---:|---:|---:|
| ScreenProbeGather | 4.717 | 4.814 / 4.882 | 4.612 | 5.079 | 4.607 / 4.650 |
| ScreenProbeTraceHits | 1.205 | 1.207 / 1.207 | 1.209 | 3.068 | 3.071 / 3.072 |
| ScreenProbeShadeHits | 2.569 | 2.826 / 2.631 | 2.631 | 1.783 | 1.783 / 1.782 |
| ReceiverVisibility | 2.392 | 2.389 / 2.393 | 2.390 | 2.391 | 2.392 / 2.391 |
| ScreenProbeSpecularSpatial | 2.121 | 2.103 / 2.163 | 2.066 | 2.138 | 2.127 / 2.126 |
| OffScreen | 1.528 | 2.045 / 2.007 | 2.016 | 2.004 | 2.005 / 2.003 |
| ForwardTranslucent | 1.547 | 1.661 / 1.536 | 1.535 | 1.550 | 1.664 / 1.549 |
| ScreenProbeSampleHits | 1.409 | 1.428 / 1.404 | 1.415 | 1.408 | 1.413 / 1.409 |
| ScreenProbeAdaptive | 1.109 | 1.408 / 1.176 | 1.110 | 1.151 | 1.109 / 1.150 |
| ScreenProbeProposal | 1.279 | 1.329 / 1.264 | 1.167 | 1.166 | 1.166 / 1.166 |
| ScreenProbeTemporal | 1.097 | 1.150 / 1.097 | 1.095 | 1.208 | 1.211 / 1.208 |
| SceneLighting | 1.030 | 1.031 / 1.028 | 1.028 | 1.032 | 1.031 / 1.032 |
| ScreenProbeHistory | 0.685 | 0.681 / 0.871 | 0.677 | 0.712 | 0.676 / 0.678 |
| ScreenProbePrefilter | 0.550 | 0.552 / 0.552 | 0.552 | 0.554 | 0.556 / 0.551 |
| WorldCacheShade | 0.489 | 0.473 / 0.493 | 0.544 | 0.543 | 0.544 / 0.543 |
| ReceiverVisibilityCoarse | 0.429 | 0.430 / 0.430 | 0.431 | 0.432 | 0.430 / 0.430 |
| ScreenProbeSources | 0.336 | 0.295 / 0.352 | 0.334 | 0.349 | 0.335 / 0.348 |
| WorldCacheTraceHits | 0.292 | 0.324 / 0.294 | 0.232 | 0.231 | 0.233 / 0.233 |
| GlossyTrace | 0.266 | 0.265 / 0.268 | 0.266 | 0.267 | 0.267 / 0.267 |
| ScreenProbeSpatial | 0.195 | 0.234 / 0.228 | 0.226 | 0.228 | 0.228 / 0.228 |
| GlossyUncovered | 0.225 | 0.224 / 0.224 | 0.225 | 0.225 | 0.225 / 0.225 |
| WorldCacheResolve | 0.193 | 0.215 / 0.196 | 0.195 | 0.198 | 0.196 / 0.195 |
| ProbeCacheShade | — | — | 0.171 | 0.171 | 0.170 / 0.171 |
| GlossyTemporal | 0.163 | 0.163 / 0.162 | 0.163 | 0.162 | 0.162 / 0.163 |
| ScreenProbePlacement | 0.150 | 0.152 / 0.149 | 0.151 | 0.149 | 0.150 / 0.150 |
| ForwardBackground | 0.149 | 0.150 / 0.148 | 0.148 | 0.150 | 0.150 / 0.151 |
| ScreenProbeSpatialHorizontal | 0.106 | 0.123 / 0.123 | 0.123 | 0.123 | 0.123 / 0.123 |
| ProbeCacheTrace | — | — | 0.101 | 0.102 | 0.114 / 0.117 |
| ProbeCacheMark | — | — | 0.096 | 0.092 | 0.092 / 0.093 |
| WorldCacheStart | 0.088 | 0.086 / 0.088 | 0.086 | 0.087 | 0.088 / 0.087 |
| ScreenProbeSourcesCoarse | 0.086 | 0.086 / 0.087 | 0.087 | 0.085 | 0.087 / 0.085 |
| ForwardHiZ | 0.084 | 0.083 / 0.084 | 0.083 | 0.084 | 0.083 / 0.083 |
| ScreenProbeSkySources | 0.075 | 0.075 / 0.075 | 0.075 | 0.075 | 0.075 / 0.075 |
| SkyboxDraw | 0.070 | 0.071 / 0.071 | 0.071 | 0.071 | 0.071 / 0.071 |
| GlossyHistoryFix | 0.055 | 0.063 / 0.044 | 0.055 | 0.054 | 0.063 / 0.054 |
| ProbeCacheRequests | — | — | 0.054 | 0.055 | 0.054 / 0.053 |
| ForwardToneMap | 0.049 | 0.048 / 0.049 | 0.049 | 0.049 | 0.048 / 0.049 |
| ScreenProbeSpread | 0.047 | 0.046 / 0.043 | 0.045 | 0.047 | 0.046 / 0.047 |
| GlossyClamp | 0.045 | 0.046 / 0.044 | 0.046 | 0.045 | 0.046 / 0.045 |
| LightOccluders | 0.042 | 0.042 / 0.042 | 0.042 | 0.042 | 0.042 / 0.042 |
| ScenePresentation | 0.040 | 0.039 / 0.041 | 0.041 | 0.041 | 0.039 / 0.041 |
| GlossySpatial | 0.028 | 0.030 / 0.032 | 0.022 | 0.024 | 0.040 / 0.026 |
| ProbeCacheIntegrate | — | — | 0.036 | 0.036 | 0.036 / 0.036 |
| InitializeScattering | 0.026 | 0.026 / 0.026 | 0.008 | 0.008 | 0.008 / 0.008 |
| ProbeCacheClear | — | — | 0.022 | 0.023 | 0.022 / 0.023 |
| WorkspaceClear | 0.003 | 0.006 / 0.006 | 0.005 | 0.005 | 0.005 / 0.006 |
| ProbeCachePrefetch | — | — | — | — | 0.006 / 0.005 |
| ForwardCull | 0.004 | 0.004 / 0.004 | 0.004 | 0.004 | 0.004 / 0.004 |
| ForwardPrefix | 0.002 | 0.002 / 0.002 | 0.002 | 0.002 | 0.002 / 0.002 |
| ProbeCacheAllocate | — | — | 0.002 | 0.002 | 0.002 / 0.002 |
| ForwardEmit | 0.002 | 0.002 / 0.002 | 0.002 | 0.002 | 0.002 / 0.002 |
| ForwardCullScan | 0.001 | 0.001 / 0.001 | 0.001 | 0.001 | 0.001 / 0.001 |
| GBufferFrustumCull | 0.001 | 0.001 / 0.001 | 0.001 | 0.001 | 0.001 / 0.001 |
| ProbeCacheSchedule | — | — | 0.001 | 0.001 | 0.001 / 0.001 |
| ProbeCacheBudget | — | — | 0.001 | 0.001 | 0.001 / 0.001 |
| ProbeCacheRemap | — | — | 0.001 | 0.001 | 0.001 / 0.001 |
| WorldCacheLighting | 0.001 | 0.001 / 0.001 | 0.001 | 0.001 | 0.001 / 0.001 |
| ProbeCachePartition | — | — | 0.001 | 0.001 | 0.001 / 0.001 |
| ScreenProbeSourceSetup | 0.001 | 0.001 / 0.001 | 0.001 | 0.001 | 0.001 / 0.001 |
| InitializeRefraction | 0.001 | 0.001 / 0.001 | 0.001 | 0.001 | 0.001 / 0.001 |

</details>

**Lantern-edit flicker.** Each entry is the peak percentage of pixels over the fixture threshold after the named event. Each A/B observation compares two independent launches with byte-identical camera and light paths (213 beauty and 54 repeat captures). The acceptance limit is 0.01000% for each event. The archived split-lantern run peaked at 0.01020% on switch-on. Cache-off on this build also exceeded the limit, so an active-mode failure alone cannot establish how much flicker the cache caused.

| Configuration | Stop (%), A / B | Dim (%), A / B | Switch-on (%), A / B |
|---|---:|---:|---:|
| Cache off | 0.00796 / 0.00596 | 0.00018 / 0.00014 | 0.01194 / 0.01182 |
| Far field + prefetch, four updates | 0.00943 / 0.01072 | 0.00008 / 0.00014 | 0.01268 / 0.01391 |
| Far field + prefetch, eight updates | 0.01309 / 0.01327 | 0.00013 / 0.00017 | 0.01173 / 0.01108 |

The eight-update fallback missed the stop and switch-on limits in both repeats. It used the same executable, camera and inputs as the four-update runs, with only the cache scheduling and RGB-integration shaders changed. The local experimental mode retains the four-update implementation used in the full quality and timing comparisons. Both histories remain reproducible from `build/radiance-plan/history8-trial/`.

### Verification and local evidence

The release ZenApp and focused test targets built in the branch worktree. All 48 focused cases passed (31 settings and planner, nine runtime setup, eight Vulkan integration). The Vulkan cases cover negative and scrolled clipmap coordinates, the one-time initialization pass and the steady pass order with inline/threaded execution and async off/auto.

The final four-update validation launch used `VK_LAYER_KHRONOS_validation` with sync validation requested. It exercised far field, mature mixing, refinement and prefetch together at native fullscreen 4K. Every declared binding resolved, and the run emitted zero Vulkan validation errors and zero render-graph diagnostics. It retained 2,097,152 world-cache cells, allocated 16,384 directional slots and scheduled off-screen probes. The initial prototype's five render-graph initialization warnings were resolved by the one-time full-write pass.

The branch worktree's `build/radiance-plan/results.json` indexes scores, frame metadata, manifests and hashes. Regenerate that index with `python build/radiance-plan/collect_results.py`. The original quality fixtures, native launches and Nsight exports are identified in those manifests. The branch `build/r2-scheduler/final-*.log` files contain the test output. The R0 diagnostic patch, captures and scorer are under `build/r0/`. The three rejected R1 source patches, hashes and measurement results are under `build/r1/`. These paths refer to local build artifacts.

## Risks

- **Sources smaller than a bin.** A gap-lit patch can cover a few percent of an 8 × 8 bin (about 0.1–0.2 sr), and
  guidance then helps only by that factor. R0 measures it; R2b and R3 are the follow-ups.
- **Shared far-field noise** shows as area flicker, not specks. The history window is constant (4, then 8). The
  flicker guard decides.
- **Leaks and parallax.** Thin walls between a screen probe and a cache probe beyond `TMin`. The defences are
  Lumen's: start rays at `TMin`, hand off only after `TMin + diagonal`, weight probes by hit distance. The energy
  guard, plus an eye check of the entrance and the arcade.
- **Light-edit lag in the far field.** About (refresh period × 4) frames, comparable to the probe window of 32.
  This is accepted, as in Lumen. There are no per-edit rules.
- **Cost spikes at turn landings** while many new probes appear: capped by downsampling new probes over budget.
- **A frozen 64-frame CDF** after a light edit: the lamp lanes stay for that reason.
- **The 1% turn target is unlikely to be reached by this plan alone.** Lumen also relies on 16-pixel probes and
  heavier filtering. This plan aims at the dark stable error, not at the young filters' 192-frame settle.

## Not chosen

- **Dense DDGI-style volumes** (RTXGI): every probe is refreshed round robin, including off-screen ones. New Sponza
  at 1 m would have about 17,000 probes, many inside geometry and read by no screen probe. Lumen's marking spends
  the rays where probes read them.
- **Directional records in the world cache:** at 2M cells, any extra bytes per cell cost hundreds of MB.
- **A per-ray intensity clamp** (Lumen's `MaxRayIntensity`): that is the bound `d260598c` removed for energy.
- **World-space reservoirs and segment reuse:** T3 in [TurnRecoveryPlan.md](TurnRecoveryPlan.md) gained 18% at
  higher cost and was set aside.

## Sources

- UE5 at `E:\Dev\UE5`:
  - `Engine/Shaders/Private/Lumen/LumenScreenProbeImportanceSampling.usf`
  - `LumenScreenProbeFiltering.usf`
  - `LumenRadianceCacheUpdate.usf`
  - `LumenRadianceCacheInterpolation.ush`
  - `LumenScreenProbeHardwareRayTracing.usf`
  - `Engine/Source/Runtime/Renderer/Private/Lumen/LumenRadianceCache.cpp`
  - `LumenScreenProbeGather.cpp`
  - `LumenScreenProbeImportanceSampling.cpp`
- D. Wright, *Radiance Caching for Real-Time Global Illumination*, SIGGRAPH 2021 Advances (the design these files
  implement).
- AMD GI-1.0 ([arXiv 2310.19855](https://arxiv.org/abs/2310.19855)), section 2.1: screen probes with an 8 × 8
  atlas and CDF-picked cells.
- T. Hesterberg, *Weighted average importance sampling and defensive mixture distributions*, Technometrics 1995:
  why the uniform lanes keep any CDF safe.
- Evidence used here:
  - `build/checks/showcase-gt-20261201` (energy, sparks, spark map, turn at `d260598c`);
  - `build/checks/light-response-20261201/frametime/head2` (HEAD per-pass Nsight);
  - [TurnRecoveryPlan.md](TurnRecoveryPlan.md);
  - [ProbeRadianceAtlasPlan.md](ProbeRadianceAtlasPlan.md);
  - [LumenHistories.md](LumenHistories.md).
