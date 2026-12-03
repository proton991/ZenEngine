# Jittered screen probes (plan, 2026-12-02)

**Status (2026-12-02, stopped at E10 as the user asked):**
- Final candidate E10 passes Stages 0, 3 and 5.
- It fails Stage 2 (wall pan) and Stage 1 as specified.
- Stage 4 is mixed.
- The anchored path stays the default and is not deleted, since §10 waits for Stage 2. The jittered design is in the
  tree as the opt-in setting `probePlacement=1`.
- Nothing is committed.

See [Results](#results).

The goal is diffuse GI from the screen probes that does not depend on where the probe grid lands. This follows
Lumen: re-place the probes every frame on a jittered grid, even when the camera is still. Probes keep no lighting
history. A short screen-space history averages over the placements.

The starting tree is main at `d260598c`, with that commit reverted, the radiance-cache code from `e4bb26bd`, and
`junction-young-fix.patch` applied. All of this is uncommitted; tree before the patch: `d3676eaa`.

## The artifact and its cause

Soft dark shading drifts along concave junctions (wall–floor lines, the foot of a bench) while the camera looks
around from a fixed eye. It is gone with Diffuse GI off (`indirectDiffuse`).

Measured with the harness in `radiance-cache-4b1146/build/sra` (1080p, light 3 on):

| Measure | Value | Reference |
|---|---|---|
| Two settled stills 10° apart, warped onto each other: bounce view (debug 7/2) | 2.0% mean / 6.4% p95, probe-sized blobs, largest at junctions | — |
| Same pair, final image | 3.0% mean | 0.95% between two launches of one view |
| 90° turn over 60 frames: change of the gathered diffuse (7/2) over 20 frames | 3.9% | about 1% on a still camera |
| Left wall–floor junction during that turn | darkens by more than 8% | — |
| Before and after the pixel history (8/2) | same drift | the pixel history is not the cause |

Also not the cause: keeping anchors through a rotation (it made the lines persist longer, 1.18 → 1.13 over 160
frames), adaptive probes (removing them is worse), and filter footprints.

**The settled diffuse GI depends on where the screen-locked grid sits relative to a surface.** Probes keep world
anchors (`screen_probe_place.comp:138-231`) and long, age-dependent histories:

- the probe mean has a 32-frame window (`kProbeHistoryFrames`, `screen_probe.glsl:27`);
- a re-placed probe inherits its footprint (`ProbeHistoryFootprint` / `ProbePastValue`, `screen_probe.glsl:397-543`);
- the filter radius is `512/sqrt(age)` (`screen_probe_filter.glsl:136`), and the junction angle test is scaled by
  youth (`ProbeHitAngleStrength`, `screen_probe.glsl:366`);
- the young-probe limit and the spread depend on age (`screen_probe_filter.glsl:286`);
- the ray budget and the cold ray layout depend on age (`screen_probe_proposal.comp:88-121`,
  `screen_probe_trace.glsl:82`);
- the reflection atlas inherits history (`screen_probe_prefilter.glsl:64-125`), and the specular filter's footprint
  depends on youth (`screen_probe_specular_filter.comp:81-98`).

Interpolating between probes has an error that depends on their positions, and it is largest where irradiance
bends fastest: at a junction. On a still camera that error is a fixed pattern. During a turn the grid slides over
the surface, so the pattern moves. The age rules add a second dependence: the same surface settles differently
depending on how old its probes are.

## What Lumen does

Lumen (`E:\Dev\UE5`). Paths are under `Engine/Shaders/Private/Lumen` and
`Engine/Source/Runtime/Renderer/Private/Lumen`.

| | Lumen | Ours now |
|---|---|---|
| Placement | One global jitter per frame for the whole grid: `Hammersley16(frame % 8, 8) × DownsampleFactor`. The 8 positions cover the 16-px tile once per row and column. Probes are re-placed every frame, even on a still camera (`LumenScreenProbeCommon.ush:67-75, 122-130`). Debug override: `r.Lumen.ScreenProbeGather.FixedJitterIndex` (`LumenScreenProbeGather.cpp:307`). | World anchors at the tile centre, kept while they stay near their tile; recentred or re-placed by fast/turning rules. |
| Rays per probe | 8 × 8 octahedron = 64 (`.cpp:70`), 16-px tiles (`.cpp:86`), adaptive probes up to +50% (`.cpp:54`). | 16 per batch; 2 batches mature, 3 young (`ScreenProbeGI.h:26-27`); 8-px tiles, +50% adaptive slots. |
| Probe history (lighting) | None by default. `TemporalFilterProbes` = 0 (`.cpp:265`). When on: reproject to the previous frame's 2 × 2 probes, binary plane test, fixed weight 0.5 (`LumenScreenProbeFiltering.usf:201-283`, `LumenScreenProbeFiltering.cpp:86`). | 32-frame window, inheritance on relocation, age kept for up to 1152 frames. |
| Probe history (sampling) | The previous frame's probe radiance, read from 2 × 2 probes around the reprojected position with a binary plane test, shapes the importance-sampling PDF only. Where support is missing it falls back to the radiance cache (`LumenScreenProbeImportanceSampling.usf:63-121`). | The predecessor's L1 SH (or the atlas guide) through the anchor chain; CDF reused across frames while the anchor holds (`screen_probe_proposal.comp:197-215`). |
| Spatial filter | 3 passes of 3 × 3 probes (`LumenScreenProbeFiltering.cpp:13, 36`); plane weight scale 1000; 10° hit-angle test; same rule for every probe. Per-ray clamp `MaxRayIntensity` 10 (`.cpp:68`). | Separable, radius from age; luminance edge stop with age confidence; young-probe outlier limit and spread. |
| Gather | Bilinear over the 4 nearest uniform probes plus adaptive ones, with plane-distance weights (`LumenScreenProbeGather.usf:149-211`). Per-pixel blue-noise lookup jitter of ±1 tile (`FullResolutionJitterWidth`, `.usf:1171-1198`). Stochastic choice of one probe (`StochasticInterpolation`, `.usf:1232` ff.). | Cubic B-spline over projected anchors, plane agreement, slope fit. |
| Screen history | 10 frames (`MaxFramesAccumulated`, `.cpp:227`), α = 1/(1+n), bilinear reprojection with distance and normal validity. **No neighbourhood clamp unless the traced lighting moves** (fast-update mode, triggered by moving geometry in the traces, `LumenScreenProbeGatherTemporal.usf:488-532`). Rough specular shares this pass (`RoughSpecularIndirectHistory`). | 10 frames, Catmull-Rom reprojection, a neighbourhood clamp at 3σ (`screen_probe_history.glsl:388-391`). Diffuse only; rough specular has no pixel history. |

Lumen gets placement independence from two things working together: the grid moves every frame, and the only
lighting history lives at pixels, which do not move with the grid.

## Design

### 1. Placement

- Each base probe sits on the receiver at `tile × spacing + J(t)`. `J(t)` is one offset for the whole grid:
  `Hammersley16(t % 8, 8) × spacing`. At our 8-px spacing that gives x = 0…7 with y = {0, 4, 2, 6, 1, 5, 3, 7},
  covering every row and column of the tile once.
- `t` is the frame counter. It also advances on a still camera.
- Adaptive probes are chosen every frame against the jittered base support. `ProbeAdaptiveReceiver` already does
  that; it only sees different base probes.
- No predecessor search, no anchor keeping, no recentring. The fast and turning rules are deleted, and so is the
  `previousProjectionViews` loop in `screen_probe_place.comp`.
- Probes stay 8 px apart. Lumen's 16-px tiles with 64 rays would halve our rays, but they give up the junction
  resolution the 8-px grid buys, and they change every spacing-sized constant (for example, the gather workgroup is
  one tile). This is kept as a cost fallback only (§8).

### 2. Probe state

A probe carries nothing from frame to frame that changes its lighting.

- `integrate` keeps this frame's rays only, with α = 1. The statistics vectors hold this frame's moments; there is
  no maturity count.
- Every rule that reads age or maturity gets one constant setting. In the list below, a "young" rule means the
  setting used today for a 1-frame probe, unless the stage says otherwise:
  - filter radius, edge-stop confidence and the cold-sky falloff;
  - `ProbeHitAngleStrength`: Lumen applies the angle test to every probe at full strength;
  - the young outlier limit, the isolated-probe ceiling and the spread;
  - the cold ray layout and the ray budget;
  - `ProbeContactConfidence`.
- The world-cache prior (`ScreenProbePrior`, `worldCacheSeed`) does not run. It is already off in the optimal
  preset. Every probe would count as fresh every frame, so it would blend the cache into all of them and become a
  second estimator.

### 3. How history survives the jitter

There are two choices for what happens to history when the grid moves under it:

- **(A) Probe-space reprojection.** Each new probe resamples the previous frame's probes around its reprojected
  position. Our relocation path (`ProbeHistoryFootprint` + `ProbePastValue`) already does this. With jitter it would
  run for every probe, every frame.
- **(B) Screen-space only.** Probes are stateless. The 10-frame pixel history (`screen_probe_history.glsl`) is the
  only lighting history.

**Decision: (B) for lighting, (A) only to guide sampling.** This is Lumen's default.

Why not (A) for lighting:

- **It brings the placement dependence back.** The history at a new probe is the previous grid's values
  interpolated to it. That interpolation has the same position-dependent error the jitter is meant to average
  away, and the error feeds back every frame.
- **It blurs cumulatively.** Every frame resamples the history through a tent of ±1.25 spacings, a variance of about
  0.26 spacing² per frame. Over the 32-frame window that is about 2.9 spacings RMS (23 px). Along a surface it
  carries light from the open area into the concave corner, which is the junction brightening the band tests
  already caught. The comment above `ProbeHistoryFootprint` records the same problem.
- **It stacks two temporal layers** (probe and pixel). The rough-specular pixel history showed that this re-weights
  young estimates and raises the turn landing (2026-11-29: frames 1–3 went from 7.43/4.78/3.55 to
  7.90/5.84/4.64).
- Lumen ships with its probe temporal filter off.

Why (B) works:

- The pixel history lives on the surface point, not on the grid. On a still camera its reprojection is exact (the
  `stationary` path).
- During a pure rotation its reprojection is exact as well, so the 10-frame mean is a mean over about 8
  independent placements.

Sampling history (A, Lumen's `ImportanceSample.ProbeRadianceHistory`):

- The proposal reprojects the new probe into the previous frame. It reads the 2 × 2 previous base probes, plus
  adaptive ones in those tiles, with Lumen's binary plane test. The `!anchored` branch of `ProbeAtlasFootprint`
  already implements that test.
- The SH guide, the learned lobes and the atlas guide all come from that footprint.
- "Cold" (twice the environment lanes, half the lamp lanes) means this footprint has no support. That is an
  observation about this frame, not an age.
- The guide only shapes the PDF. Each ray is still weighted by its mixture PDF, so the estimate stays unbiased and
  independent of the placement.
- Only the previous frame is needed: `ZEN_SCREEN_PROBE_HISTORY_FRAMES` drops from 4 to 2.

Fallback, only if §8 cannot meet the still-camera gate with rays and filtering: Lumen's optional probe temporal
filter, one frame back with a fixed weight of 0.5. Its blur is bounded: the lags are weighted 0.5^(k+1), so the
expected blur totals about 0.26 spacing², about half a spacing RMS. It is tested as an A/B in Stage 3.

### 4. Spatial filter: one rule for every probe

Every probe now holds one frame of rays, so the filter has a single setting:

- a fixed radius in tiles (§8 picks it);
- plane weight;
- the hit-angle test (`ProbeHitAngleWeight`) at full strength, as Lumen applies it to every probe;
- the interleaved-group outlier limit with the spread at full strength.

The outlier limit stays because it compares independent sample groups. It does not read age, and Lumen's
exposure-relative `MaxRayIntensity` would remove nearly all lamp bounce in this dark scene.

The luminance edge stop goes; Lumen has none. Its confidence came from probe age.

The filter outputs this frame's noise as the per-ray variance divided by the rays and by the filter's effective
count (Σw)²/Σw². The gather and the pixel-history clamp read that in place of the window-divided statistics.

### 5. Gather

- Keep the cubic B-spline with plane agreement. The jittered base probes now form a regular grid shifted by `J(t)`,
  so the slope fit, written for drifting anchors, stays correct and simply has less to do.
- If a still camera shows the 8-frame cycle (§9), the fallback is to add Lumen's per-pixel lookup jitter
  (`FullResolutionJitterWidth` 1, with the coplanarity check of `.usf:1171-1198`). It turns the cycle into per-pixel
  noise for the history to average.

### 6. Pixel history

- The window stays at 10 frames and α stays at 1/age.
- The clamp is the risk. On a still camera, consecutive frames differ by the placement change (6.4% p95 at
  junctions). If the clamp pulls history toward the current placement, the average falls apart and drift returns.
- Stage 1 counts how often the clamp fires on the still wall pose. If it fires in the junction band, follow Lumen:
  no neighbourhood clamp on history that passes reprojection validation. Lighting changes then fade through the
  10-frame window.
- Light edits get faster as a side effect, because the probes' 32-frame lag goes away (memory: "the lag is the
  probes' 32-frame window").

### 7. Rough specular

The probes' reflection atlas (`ScreenProbeSpecular`, 64 cells) also inherits history through the anchor chain.
Stateless probes leave it about 0.5 rays per cell per frame. Lumen's answer is to temporally filter rough specular
in the same screen-space pass as diffuse.

Our earlier rough-specular pixel history was dropped on 2026-11-29 for three reasons. Each is handled here:

- **It stacked on the atlas history.** Here the atlas history is removed, so there is one layer.
- **A still/moving rule toggled the history** (stop-go wall flicker 1.90%). Here one rule holds on both still and
  moving frames.
- **The parallax cap used the near-plane centre (`hybrid.worldOrigin`) as the eye.** It must use the real eye
  (`sceneUbo.viewPosition`), and `uScreenProbeHistory` gains the previous eye.

What it costs and reuses:

- The diffs in `build/checks/l3l24-turn-20261129/patches` hold the NRD-style parallax cap. Reuse them.
- 8 B/px per side, two sides: about 133 MB at 4K.
- Dropping the atlas history saves about 300 MB at 4K: 194,400 slots × 64 cells × 8 B for three of the four sides.
  The current frame's atlas stays.
- The glossy path below the roughness band keeps its own history and does not change.

### 8. Rays per probe and cost

- At 4K there are 480 × 270 base tiles plus 64,800 adaptive slots: 194,400 probe slots.
- Today, about 5.2M probe rays per frame cost about 5.2 ms end to end in `SampleHits`, `TraceHits` and `ShadeHits`
  (about 1 ns per ray, `RadianceCachePlan.md`). `Proposal` adds 1.28 ms.
- Per pixel, our budget already exceeds Lumen's: 32 rays per 64 px plus adaptive probes is 0.5–0.75 rays/px.
  Lumen's 64 rays per 256 px plus adaptive probes is 0.25–0.375.
- What Lumen has and we lack is a wide filter: 3 passes of 3 × 3 at 16 px is about ±48 px. That is ±6 of our tiles.

| Budget | Rays/probe | Ray cost against today's still frame (4K, estimate) | Memory |
|---|---|---|---|
| A (try first) | 32 (2 batches) | ±0: today's held-view budget; cheaper than today's motion (young probes take 3) | none |
| B | 48 (3 batches) | about +2.6 ms | none (buffers are already sized for 3) |
| C (Lumen's count) | 64 (4 batches) | about +5.2 ms | `MAX_BATCHES` 3 → 4, hit buffer +75 MB |
| D (fallback) | 64 at 16-px tiles | about −2.6 ms | layout change (§1) |

Other passes:

- **Cheaper:** placement drops its 3-frame × 9-tile × 2-kind predecessor search; integrate and the prefilter drop
  the 18-tap footprint; the prior pass stops running.
- **More expensive:** the proposal builds a CDF every frame, which is today's cost during motion.
- **Net:** the ray budget delta.
- Per the standing rule, no frame-time captures are run unless you ask. These are estimates from rays per frame.

Order in Stage 3: widen the fixed filter at budget A first, since that is free. Then try A + probe temporal 0.5,
then B, then C. Stop at the first that passes.

### 9. What to expect on a still camera

- **Noise.** Today the probe mean is an EMA with α = 1/32, which keeps about 1/63 of one frame's variance. The pixel
  history barely helps, because the probe mean it averages changes slowly. Stateless probes keep only the pixel
  EMA (α = 0.1, about 1/19), and now every frame is independent, so it works at full strength. To match today's
  variance, each frame needs about 3.3× more effective samples from rays and filter. Without them, the still image
  is about 1.8× noisier (std). Stage 3 sizes this.
- **Placement cycle.** The fixed pattern becomes a cycle of 8 frames. The 10-frame EMA passes about 14% of that
  cycle's fundamental (|H| at ω = 2π/8 with α = 0.1). Against the measured 2.0% mean / 6.4% p95 differences between
  placements, that is roughly 0.3% / 0.9% at junctions, far below `flicker.py`'s 5% threshold.
- **Slow drift.** No probe keeps noise for 32+ frames, so slow wandering shadows (the youth-fix finding) should not
  appear.
- **Sparks.** A rare bright hit is no longer spread thin over 32 frames. It shows at 1/10 weight for about 10
  frames. The outlier limit stays at full strength for this reason. If it shows, `bound_checks.py sparks` is the
  check.

### 10. Deleted once accepted (Stage 5)

- Anchor keeping, recentring, and the fast/turning rules (`screen_probe_place.comp:138-231`).
- `ProbeHistoryFootprint`, `ProbePastValue` and `ProbeRelocatedBatches` in lighting.
- The probe temporal blend in `integrate`, and `retainedFrames` / cold age in the proposal.
- Age-driven radius, confidence, limits and angle strength in both filters.
- `ProbeContactConfidence` and the world-cache prior pass.
- Atlas history, `PreviousScreenProbeSpecular`, and history frames 4 → 2.
- Tests that pin anchored behaviour are updated, not duplicated. The pass-list pins in `HybridGIPassListTests.inl`
  lose `ScreenProbePrior`.

## Stages and gates

Every stage runs in this worktree with the harness copied from `radiance-cache-4b1146/build/sra` to
`build/sra`; `ROOT` resolves from the script's location. Python is `build/venv/Scripts/python.exe`; the build is
`tools/check_common.build`; the app is ZenApp at 1080p, as the harness sets it up.

Each stage has one deciding measurement. A guard is rerun only at the stage that risks it. No stage's checks
exceed 20 minutes; anything longer is asked first. Ask before captures if RTSS is running.

New settings (cone fields, which `pan.py` / `band.py` take as `key=value`):

- `probePlacement`: `anchored` | `jittered`.
- `probeJitterIndex`: −1 = per frame; 0–7 = fixed, like `FixedJitterIndex`.

`ApplyOptimalDefaults` must preserve both. Otherwise the optimal preset silently drops them, as it did with
`worldCacheHistory`. Each run checks the logged value.

### Stage 0 — Switch, fixed index, placement spread

**Changes**
- Add the two settings: parsing, `ApplyOptimalDefaults`, and `RuntimeLaunchSettings`.
- `anchored` with `probeJitterIndex = k` shifts today's placement centre by `J(k)`. With a still camera, anchors
  recentre onto it (the `recenter` rule), so the whole grid sits at a known offset.
- Add `spread.py`. It takes two settled still runs of one pose and compares their 7 × 7-blurred diffuse (7/2): mean
  and p95 relative difference, overall and in `drift.py`'s junction regions.
- Extend the existing settings tests (`VoxelGISettingsTests.cpp`, `RuntimeLaunchTests.cpp`) for the new keys.

**Deciding measurement:** placement spread, anchored, index 0 against index 4 at the wall pose. It must reproduce
the warp result (about 2.0% mean / 6.4% p95) and sit clearly above the index-0 A/A pair. This validates a direct,
warp-free measure of placement dependence for the later stages.

**Baselines, once each:** the Stage 3 guard (`flicker.py run base 70 wall`; known 12.4%) and the Stage 2 reflection
measure (`wallpan.py`). The turn-drift (3.9%) and walk-band (1.06× / 1.00×) baselines are already measured.

### Stage 1 — Jittered stateless probes, diffuse through screen-space history

**Changes**
- `jittered` mode with §1–§6: placement, stateless integrate, the reprojected sampling guide, constant filter
  rules (start from the young settings), the filter's noise output, and the prior pass off.
- Reflections are not judged in this stage; they are noisy until Stage 2.
- Add a counter or debug face for how often the pixel-history clamp fires.

**Deciding measurement:** turn drift.
- Run `pan.py dense jit1 60 debug=7,2`, then `drift.py`'s warped 20-frame span on the diffuse view.
- Pass: the 20-frame drift falls from 3.9% to the still-camera level, about 1% (at most 1.5%), and the wall–floor
  junction no longer darkens beyond the still level.

**Recorded alongside (no new launches):**
- The clamp firing rate on the still frames of the same run. If it fires in the junction band, apply §6 (Lumen's
  validated history without a clamp) and repeat the decision once.
- The placement spread in `jittered` mode with per-frame jitter, run with two sequence starts, against A/A.
- The mid-turn brightness against settled (`pan.py score`), which today is 1.15–1.17 in every version. A cold start
  reads 1.03, which points at probe history, so this may close as well.

### Stage 2 — Rough specular in the screen-space history

**Changes**
- Rough specular joins the pixel-history pass, Lumen-style: the same reprojection and validity, plus the parallax
  cap with the real eye (§7).
- Remove the atlas history.
- The specular filter takes one constant rule, as in §4.

**Deciding measurement:** `wallpan.py` (`build/checks/l3l24-turn-20261129`), stop-go and continuous pans of the
sky-lit upper walls. This is the case that sank the previous attempt.
- Pass: blotch at or below the committed `8688ccda` level, 0.34 / 0.46%. The earlier failures were 0.65/0.83%
  (layer stacking) and 1.90% (still rule).

### Stage 3 — Noise budget: rays and filter

**Changes:** the fixed filter radius and pass count, then the ray budget, in the order of §8.

**Deciding measurement:** still-camera junction drift.
- Run `flicker.py run NAME 70 wall` and score the junction band.
- Pass: band pixels drifting more than 5% over 64 frames ≤ 12.4% (today). Pick the cheapest configuration that
  passes.
- If one launch lands within the launch spread of the limit, repeat that one candidate once.

**Recorded alongside:**
- the same run's frame-to-frame flicker numbers, and the reflection view (`--debug`) for Stage 2's signal;
- the mean diffuse level against Stage 0, because the full-strength outlier limit can darken;
- the chosen budget's ray count per frame, from which the cost estimate in §8 follows.

### Stage 4 — Turn landing

**Changes:** none planned. Stateless probes behave the same on a landing frame as on any other frame.

Expected:
- **Landing frames:** each landing frame has the same per-frame quality as a still frame, before the pixel history
  has built up.
- **Settle time:** it should drop from 128–256 frames to about the pixel window. The probes' 32-frame window and
  the young rules that held the settle are gone.

If the landing regresses, the option is a third batch for probes whose receivers have no valid pixel history. That
is a rule on this frame's state, not on age.

**Deciding measurement:** the turn test.
- Run `tools/gi_turn_noise.py` (one launch, about 3 minutes).
- Pass: frames 1–3 noisy % on every leg are not worse than same-day main beyond the ±20% launch spread, and the
  settle frame is no later.
- Baseline at `d69f51af`: first visit 7.56/4.83/3.63, settled at 256 frames.

### Stage 5 — Walk band, then delete the anchored path

**Deciding measurement:** walk band.
- Run `band.py run jit5` + `score2.py jit5`.
- Pass: arrival ≤ 1.06× and +50 frames ≤ 1.00× (today 1.06 / 1.00). With no young probes, the youth-dependent band
  has no source.

**Then:**
- Delete everything in §10. `jittered` becomes the only placement.
- Update the tests that pin anchored behaviour.
- Format C++ and GLSL with clang-format, run the GI tests named by the touched files, and do one ZenApp validation
  launch, since new passes need their descriptors bound.
- Show you before/after images for the eye check, which is the final gate.
- Nothing is committed until you ask.

## Risks

| Risk | Where it shows | Response |
|---|---|---|
| Still-camera noise rises (§9) | Stage 3 | widen the filter → probe temporal 0.5 → 48 → 64 rays |
| The clamp undoes placement averaging | Stage 1 counter | Lumen: no clamp on validated history |
| 8-frame cycle visible on a still camera | Stage 1 spread, Stage 3 flicker | per-pixel lookup jitter (`FullResolutionJitterWidth`) |
| Rough reflections too noisy at about 0.5 rays/cell/frame | Stage 2 / 3 | budget B or C, judged on the reflection view |
| Sparks flash for about 10 frames instead of spreading over 32 | Stage 3 still runs | outlier limit at full strength; `bound_checks.py sparks` if seen |
| Full-strength angle test darkens junctions on a still camera | Stage 3 | Lumen's 10° vs our 20° (`kProbeFilterMaxHitAngle`): test the angle, not youth scaling |

## Results

Measured in worktree `probe-jitter-plan-afa640`, which has its own release build and shaders. The harness copy is in
`build/sra`, at 1920 × 1080 unless noted. Every comparison is against anchored probes from the same build.

Settings (cone fields, preserved by the optimal preset):
- `probePlacement`:
  - 0, anchored: the default, unchanged;
  - 1, jittered and stateless: this plan;
  - 2, reprojected: jittered, with probe-space history.
- `probeJitterIndex`: 0–7 fixes the placement; 8 cycles it every frame.

New scripts:
- `spread.py`: placement spread at one view.
- `bandflicker.py`: still drift in score2's junction-band mask. It reproduces the 12.43% baseline.
- `midturn.py`: the mid-turn frame against the settled view.
- `drift.py --span 20`: the turn-drift gate measure.
- `pan.py dense --swing=10`: the turn-drift run with a small swing.
- `wallpan.py --debug`: the wall pan in a debug view.

### What the measured candidate (E7) is

It keeps the plan's design, with four changes that measurements forced:

1. **No neighbourhood clamp on pixel history that passed reprojection**, for stateless probes, as in Lumen. The clamp
   pulled the history toward the noisy one-frame estimate. Still junction-band drift was 34% with the clamp and 11%
   without it.
2. **Two pixel-history stages**: 32 frames (`kProbeHistoryFrames`, the probes' former window), then 10. This is
   today's probe-then-pixel temporal response, moved to the screen. One 32-frame stage left frame-to-frame steps
   1.7× anchored; two stages bring them to 0.6×.
3. **No junction angle test.** Lumen's full-strength test left one-frame probes too few neighbours: band drift 32%,
   against 11% without it. A 40° limit still gave 27%. Without the test the junction band is 13% brighter than
   anchored.
4. **The young budget, 3 batches (48 rays).** The held-view budget of 2 batches raised band drift to 14%.

Also:
- a fixed 40-pixel filter;
- the reprojected 2 × 2 sampling guide;
- the slot's CDF held through the 64-frame block (little effect);
- rough reflections in the pixel history, with the parallax cap using the real eye;
- no world-cache prior.

### Gates

| Stage | Gate | Anchored | Jittered (E7) | Verdict |
|---|---|---|---|---|
| 0 | Placement spread, offset 0 vs 4 (A/A) | 1.60% mean / 4.81% p95 (0.80 / 2.44) | — | Pass: the dependence is measured without a warp |
| 1 | Turn drift, 20-frame warped span, turning (still hold) | 3.24% (2.16) | 2.90% (1.55), E3 | Fail as specified (see below) |
| 2 | `wallpan.py` blotch, continuous / stop-go | 0.488% / 0.459% | 0.872% / 0.653% (E6/E7) | Fail |
| 3 | Still junction-band drift >5% over 64 frames | 12.43%, repeat 10.95% | 9.23% | Pass. Image drift 3.78% vs 3.53%; band 13% brighter |
| 4 | 4K turn, frames 1–3 noisy %, first visit | 7.99 / 5.28 / 3.95 | 5.60 / 3.98 / 3.17 | Mixed (see below) |
| 5 | Walk band, arrival / +50 frames | 1.062 / 0.991 | 1.169 / 1.040 | Fail |

**Stage 1.** Jitter removes the settled placement dependence: two E3 launches differ by 0.97%, near the 0.75% A/A,
where anchored offsets 0 and 4 differ by 1.60%. Against the settled view at the exact yaw:
- the mid-turn wall–floor p95 falls 7.79 → 5.05% (±45° swing) and 5.76 → 4.22% (±10°);
- about 2.4% of mid-turn deviation remains in both designs, above a single-frame noise floor of about 1.1–1.4%.

That remainder is not placement, so the "still level" target cannot be met by placement alone. With the ±45° swing,
the junctions also enter from the screen edge with young pixel history.

**Stage 4** (`build/turn/s0`, `build/turn/e7`):
- Return leg: 3.52 / 2.46 / 2.01 anchored, 3.81 / 2.74 / 2.16 jittered.
- Revisit: 7.85 / 5.18 / 3.95 anchored, 5.65 / 4.03 / 3.23 jittered.
- Settled first visit / return / revisit: anchored not settled / 2.9 s / not settled; jittered 3.7 / 1.8 / 3.7 s.
- Bright specks at landing: 60 / 23 / 20 anchored, 1132 / 896 / 1102 jittered.
- Hold frame time: 22.8–24.1 ms anchored, 27.5–28.8 ms jittered. Here the turn tool's own profile is the frame-time
  measurement; no separate capture was made.

### Why the jittered design falls short here

A stateless probe's one-frame estimate is noisy: about 50% per frame in the dark junction band. On a still camera the
two pixel-history stages average it as well as anchored probes do, which is why Stage 3 passes. But the pixel history
resets wherever reprojection fails: camera motion, edges, normal detail, and walking toward a wall. A diagnostic run
found the same reset rate in both designs, about 1.5–4% of pixels during a pan. Anchored probes fill those pixels
with their converged history; stateless probes show the one-frame estimate. That is what the wall-pan, walk-band and
speck failures measure.

The reprojected mode (A, probe-space history every frame) was also measured. Its diffuse steps were close to
anchored, but rough reflections lost most of their history, and junctions brightened during turns. Its band drift was
54%, and the wall–floor turning change was 3.86%.

### Open options (not started)

1. **History fix for reset pixels**, as in ReBLUR: rebuild a short-history pixel from converged neighbours or a
   blurred history before its first frame shows. This targets the remaining motion failures.
2. **Keep anchored probes** and take only the placement-spread measure and the angle-test findings from this work.

Deleting the anchored path (§10) waits for a passing Stage 2 and Stage 5, and for the user's eye check.

### Final iterations (E8–E10) and stop

The user set E10 as the last iteration. Each step changed one thing:

| Run | Change | Still band drift | Walk band arrival / +10 / +50 | Wall pan continuous / stop-go |
|---|---|---|---|---|
| Anchored | — | 10.95–12.43% | 1.062 / 1.005 / 0.991 | 0.488% / 0.459% |
| E7 | as above | 9.23% | 1.169 / 1.124 / 1.040 | 0.872% / 0.653% (E6) |
| E8 | filter radius 40 → 24 px | 7.98% | 1.134 / 1.095 / 1.022 | 0.875% / — |
| E9 | + translation cap (0.5) + history fix | 12.13% | 1.116 / 1.065 / 1.014 | 0.892% / 0.663% |
| E10 | translation cap 0.5 → 0.1 | 7.78% | **1.016 / 1.010 / 0.999** | 0.893% / — |

- **Translation cap** (`DiffuseHistoryCap` in `screen_probe_history.glsl`). The first stage keeps only the frames in
  which the eye moved 10% of the distance to the surface, like the reflection's NRD-style parallax cap; rotation and
  still frames keep the whole window. This fixed the walk band: its excess was history lag from farther views,
  because the filter and gather footprints are in pixels. During the walk, more band pixels land above 1.25×: 1.09%,
  against 0.41% anchored.
- **History fix** (a ReBLUR-style pass: reset pixels take the mean of older neighbours on the same surface). It
  changed none of the measures and was removed. The wall-pan excess is therefore not reset pixels.
- **Wall pan, unresolved.** Screen-locked probe slots slide over the world during a pan. Their stratified 64-frame
  sample sequence then no longer revisits the same surface, while world-anchored probes keep theirs. This is untested.
- Validation launch of `probePlacement=1` with synchronization validation: clean.

The final code is E10 without the history fix: stateless probes, the reprojected 2 × 2 sampling guide, the block-held
CDF, a 24-pixel filter, no angle test, the young 3-batch budget, no clamp on pixel history that passed reprojection,
two pixel stages (32 then 10 frames), the translation cap, and rough reflections in the pixel history. Stage 1 and
Stage 4 were not re-measured for E10; their figures above are E3 and E7.
