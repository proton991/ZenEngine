# Constant GI histories (Lumen's approach)

Since 2026-11-30 every GI history keeps one constant window. Nothing detects light edits, and no edit shortens,
resets or predicts a history. A light that moves, dims or switches on reaches the image through the same windows as
any other change. Lumen does the same with its world cache enabled. In `E:\Dev\UE5`:
- `LumenWorldCacheUpdate.usf:81-86` blends with `1 - 1/min(N + 1, 16)`.
- `LumenSceneRendering.cpp:2709` skips the global lighting-change test when the world cache is on.
- UE documents that lighting changes take seconds to propagate.

## Windows

| History | Window | Lumen counterpart |
|---|---|---|
| World-cache cell, indirect records (`world_cache_resolve.glsl`) | 8 resolves (`VoxelGISettings::worldCacheHistory`) | `r.Lumen.WorldCache.MaxFramesAccumulated` 16 |
| World-cache cell, direct records | 4 resolves (`kWorldDirectHistory`) | surface-cache direct lighting is recomputed without history |
| Screen-probe sky and bounce (`kProbeHistoryFrames`, `screen_probe.glsl`) | 32 frames | probe temporal filter off; the per-pixel filter carries the history |
| Probe radiance atlas (`screen_probe_prefilter.glsl`) | the probe window | — |
| Per-pixel diffuse (`kPixelHistoryLimit`, `screen_probe_history.glsl`) | 10 frames | `r.Lumen.ScreenProbeGather.Temporal.MaxFramesAccumulated` 10 |
| Glossy reflections (`kGlossyHistoryFrames`) | 12 frames | `r.Lumen.Reflections.Temporal.MaxFramesAccumulated` 12 |

**Probe maturity and probe window are separate.**
- A screen probe's statistics age is its *maturity*: the frames it has been observed, up to its lifetime cap (64,
  or 256 once recentred).
- The young-probe spatial filtering, the ray budget, the edge-stopping confidence and the specular filter's youth
  all read maturity, as they did before.
- The blend and the noise model (`ProbeHistoryWindow`) use the window. A variance of the mean divides by the frames
  the mean actually averages.

A new world-cache cell inherits its coarser parent's records and resolve count, as Lumen's entries do.

## What still resets

These resets come from data that is no longer valid, not from lighting:
- camera cuts and projection changes;
- settings, provider and resolution changes;
- a new environment texture;
- geometry changes on the per-pixel path;
- renderer lighting toggles (analytic, emissive, shadows), which change what a history estimates and clear the
  cache the way a Lumen settings change does.

Light, material and environment intensity or rotation edits reset nothing.

## Removed

All of these existed only to make long histories follow light edits:
- the GPU light-edit log and its holds, windows, floors and schedules (`kWorldEdit*`, `kWorldAdded*`);
- the removal feedback cut and stale-cell skipping;
- direct-light prediction (`world_light_response.glsl`) and signed cell corrections;
- per-cell and per-probe change evidence, and `WorldHistoryCap` (`history_response.glsl`);
- the global/local response modes (`voxel_gi_history_response`, which still loads and is ignored);
- probe sky prediction;
- the separate moving-light estimator: the moving cache record, the probe moving lanes, `screen_probe_moving.comp`
  and the moving filters;
- surface-edit logs;
- the glossy change chain;
- the per-pixel path's eight responsive frames (`bounce.z`, `reflection.z`).

Probe light guides now re-rank from the current lights every frame instead of after detected edits.

## Measurements

Each light edit is scored against a cold start at the new light level, not against the run's own later frames. A run
that is still recovering from the edit makes a biased reference (`build/checks/partial-edit-20261130`).

All runs use New Sponza at 3840x2160, hardware RT, with a still camera; one launch each. The sun dims from 1.0 to 0.4.

| Windows (cache / probe / pixel) | No-edit noisy pixels | Still RMS | Dim error at +64 / +128 / +256 |
|---|---|---|---|
| HEAD (edit-driven) | ~0.002% | 0.03 | vs cold start: +0.41 / +0.44 / +0.41; +0.17 at 1,024 |
| 16 / 16 / 10 | 0.40% | 0.32 | +0.26 / +0.02 / ~0 (own reference; vs cold start +0.03 at 128) |
| 16 / 16 / 32 | 0.15% | 0.24 | +0.58 / +0.14 / +0.02 |
| 16 / 64 / 10 | 0.045% | 0.17 | +0.84 / +0.37 / +0.08 |
| 64 / 16 / 10 | 0.36% | 0.31 | +0.86 / +0.45 / +0.15 |

- **The probe window sets the still-camera flicker.** The cache window adds lag and barely changes the noise.
- **Light-edit flicker is gone.** In the lantern scenario at 16/16/10, a launch-pair comparison measures 0.000% for a
  1,300x dim and 0.004% for a switch-on, against 0.51% and 0.31% at HEAD.
- **The cost is lag on large changes.** The same 1,300x dim reads +139 / +87 / +25 levels at +16 / +64 / +128, against
  +22 / +1 / +0.4 at HEAD. A lamp moving at walking speed leaves its bounce 47 levels behind mid-move.
- **The frame-time doubling was a profiler artifact.** With `RDGMetricsOptions::maxNodeDetails` at 32, profiled runs of
  this pass order took 28–38 ms. With the cap at 128, the same code takes 17.7 ms profiled and 18.4 ms per frame unprofiled,
  against about 19.5 ms at HEAD. The cap is now 128, so every pass of a frame is timed.

**Current windows: cache 16, probe 64 with the fast/slow history (`kProbeFastFrames` 4, three-sigma margin), pixel 10.**

| Check | HEAD | Current |
|---|---|---|
| Still camera, noisy pixels / RMS | ~0.002% / 0.03 | 0.05% / 0.17 |
| Sun dim vs cold start, +128 / +256 / +1,024 | +0.44 / +0.41 / +0.17 | +0.32 / +0.06 / 0.00 |
| 180° turn, first visit frames 1/2/3 | 7.49 / 4.81 / 3.49% | 7.99 / 5.29 / 3.97% |
| Lantern 1,300x dim, +128 / +256 | +0.4 / 0 levels | +80 / +31 |
| Light-edit flicker, frames +1..3 | 0.3–0.5% | ~0% |
| `NativeProbesRecoverLightingWithoutCPURevisionHint` | pass | fails: 17–21% of the light remains 160 frames after switch-off |

**Direct/indirect split (later the same day).** Each cache cell now holds six indirect records (16-update window) and six
direct records (`kWorldDirectHistory` = 4). Readers sum the two sets before the directional reconstruction. No rays were
added. With the larger cells, the planner fits 2M cells instead of 4M in about the same memory.

| Probe window (split on) | Still noisy px / RMS | Sun dim +64 / +128 | `NativeProbesRecoverLighting` | Lantern 1,300x dim +128 / +256 |
|---|---|---|---|---|
| 64 | 0.05% / 0.17 | +0.68 / +0.27 | fails: probes keep 12% (cache passes) | +64 / +21 |
| 32 | 0.16% / 0.24 | +0.36 / +0.07 | passes (mode 0) | not measured |

Frame time is 18–20 ms in both, HEAD-level. The turn test at window 64 is 7.99 / 5.35 / 4.05%.

**The per-probe fast/slow test rarely fires on big changes.** A single probe's per-frame variance is large, so the
three-sigma margin hides the drop. The world cache drain is also slow: cells read each other's stale bounce, and every
update keeps 15/16 of it.

## Final configuration and results (2026-11-30)

**Settings and why:**
- **Cache:** indirect window 16, direct window 4. The indirect window is now 8; "Cache window 8" below compares the two.
- **Probes:** a constant 32-frame window and no fast/slow test. The test shortened windows on observed changes, and
  each shortening made the probe's noise jump: a lamp switch-on showed 3.5% of pixels flickering for one frame.
- **Pixels:** 10 frames. **Glossy:** 12.
- **User requirement:** low flicker in every situation, and a fade that takes a reasonable time.

| Check | HEAD (edit rules) | Final |
|---|---|---|
| Still camera, noisy pixels / RMS | ~0.002% / 0.03 | 0.13–0.15% / 0.23 |
| Sun dim vs cold start, +64 / +128 / +256 frames | +0.41 / +0.44 / +0.41 (+0.17 at 1,024) | +0.30 / +0.02 / −0.03 |
| Light-edit flicker, launch pairs, frames +1…16 | up to 0.51% | ≤ 0.008% |
| One-frame sparks after the lantern dim | 11–13 | 0 |
| Lantern switch-on / motion stop, settled at | 128 / 384 frames | 96 / 64 frames |
| Lantern 1,300× dim, +128 / +256 frames | +0.4 / 0 levels | +41 / +5 levels |
| Moving lamp, mid-move | −5 levels | −46 levels |
| 180° turn, first visit, frames 1/2/3 | 7.49 / 4.81 / 3.49% | 8.29 / 5.59 / 4.25% |
| Camera-move flicker, frames 1–3 | 0.19% | 0.20% |
| Frame time, 4K hold | 19.5–21 ms | 17.8–20 ms (18.4 ms unprofiled) |

**Tests:**
- `RenderCoreTest` 659/659, `RuntimeLaunchTest` 23/23 and the hybrid denoiser suite 56/56.
- RayQuery GI: cache inherit/expire, light recovery, compute receivers and pass lists all pass.
- The recovery test was noise-limited at that point; "Cache window 8" below gives the fix and the reruns.
- `zen_editor` builds.

## Cache window 8 (2026-11-30, later)

Light that bounces between cells drains slowly. Each resolve keeps (N−1)/N of a cell's history, and the new
samples read neighbouring cells that still hold the old light. Halving the indirect window doubles that drain rate.
Measured at 4K, hardware RT, one launch each, against the final configuration above:

| Check | Window 16 | Window 8 |
|---|---|---|
| Still camera, noisy pixels / RMS / frames 1–3 flicker | 0.13–0.15% / 0.230 / 0.001% | 0.13–0.15% / 0.234 / 0.001% |
| 180° turn, first visit frames 1/2/3 | 8.29 / 5.59 / 4.25% | 8.54 / 5.83 / 4.45% |
| 180° turn, return frames 1/2/3 | 3.56 / 2.48 / 2.00% | 3.85 / 2.71 / 2.20% |
| Camera-move flicker, frames 1–3 | 0.202% | 0.214% |
| Lantern 1,300× dim, mean error +64 / +128 / +256 / +512 | +94 / +41 / +5.0 / +0.47 levels | +87 / +31 / +1.45 / +0.07 levels |
| Lantern dim, pixels still off at +256 / +512 | 83% / 1.4% | 14% / 0.02% |
| Lantern dim, settled at | not within 512 frames | 384 frames |
| Lantern switch-on, pixels off at +64 / settled at | 7.8% / 96 | 1.0% / 96 |
| Lantern motion stop, settled at | 64 | 48 |
| Moving lamp, mid-move | −45.5 levels | −44.7 levels |
| Light-edit flicker, launch pairs (stop / dim / switch-on) | 0.008 / 0.0002 / 0.008% | 0.026 / 0.0001 / 0.007% |
| Frame time, 4K hold | 17.8 ms | 17.7 ms |

- **Light edits:** window 8 shows several times fewer wrong pixels one to four seconds after an edit. The first
  two seconds of a 1,300× dim still glow: the probe (32) and pixel (10) windows and the remaining bounce
  circulation hold them.
- **Camera turns:** turns land 3–10% worse in relative terms, because newly visible cells average fewer samples.
  Flicker stays at its earlier level.
- **The raw cache is about twice as noisy per frame.** In the recovery test's fixture, the per-frame
  cache-mean SD was 7.4% / 4.7% against 3.9% / 2.4% at 16. The probe and pixel filters hide it in the image.
- **The recovery test was noise-limited at both windows.** With 289 cache paths a frame, two 16-frame cache means
  differed by about 4% from noise alone. At window 16 three of four modes failed one run, each on a different
  5% check; at window 8 every mode failed one run, while a single-mode run passed.
  - The fixture now traces about 8× more paths a frame (a 385-pixel view). The 5% limits are unchanged.
  - The phase-6 check now compares the cache rebuilt after the lighting toggle with phase 4's settled window.
    Phase 4's earlier window still rose 2–3% in every run.
  - In 12 mode runs at window 8, the switch-off drain read 1.7–1.8% (it was at the 5% edge at window 16). The
    rebuilt cache read 0.999–1.023 of the settled level, and every steadiness check stayed within 3.6%.
  - The GI test set then passed twice (28/28) and the recovery test once more (4/4). `RenderCoreTest` passed 659/659.

## Still-probe ray budget (fix 1 of `build/checks/gi-review-6ce0b7eb/GIQualityFixPlan.md`)

Probes held for 128 or 256 frames dropped from the mature budget of two 16-ray batches to one. With the constant
32-frame window, that left a held probe about 32 batches. The candidate keeps the mature budget.

A/B used one ZenApp build and swapped only `screen_probe_proposal.comp.spv` (evidence: `build/checks/gi-fix-01-still`).
Runs were 4K, hardware RT, with every compared run at 2,097,152 cache cells.

| Check | One batch (6ce0b7eb) | Mature budget |
|---|---|---|
| Paired 16-frame RMS once probes are past the tier (frames 415-479) | 0.268 | 0.229 / 0.229 (two launch pairs) |
| Same, before the tier (frames 159-223) | 0.217-0.223 | 0.218-0.223 |
| Held control leg, noisy pixels at +64 / +128 / +256 / +512 | 0.153 / 0.147 / 0.153 / 0.139% | 0.045 / 0.052 / 0.055 / 0.044% |
| Held control leg, RMS / adjacent-frame flicker | 0.234 / 0.001% | 0.199 / 0.001% |
| Frame time, timing run / held control leg | 18.17 / 18.46 ms | 20.60 / 20.53 ms |
| Probe sample + trace + shade hits, temporal | 2.93, 1.67 ms | 5.06, 2.77 ms |

- The held view meets the 0.1% settled target, which it missed at 6ce0b7eb.
- It costs about 2.1-2.4 ms per frame. That is back at ccdec886's 19.5-21 ms, which still had the edit-tracking passes.
- **Decision (2026-11-30): every held probe keeps the mature budget.** The variance-targeted rule below found no cheap
  subset. After the change, `RenderCoreTest` passed 659/659 and the GI ray-query set 28/28.
- **Variance-targeted variant.** A held probe kept the second batch only when its windowed mean would keep more than
  a threshold relative standard error at one batch. That is the larger of its two signals, sqrt(w × batches /
  window) / mean, ignoring signals below the .005 floor. Cost follows noise almost linearly; there is no cheap
  subset of noisy probes:

  | Second batch for | Held noisy pixels (+64 … +512) | Frame time, timing run | Probe trace pass |
  |---|---|---|---|
  | no held probe (6ce0b7eb) | 0.14-0.15% | 18.17 ms | 1.04 ms |
  | error above 25% | 0.085-0.103% (cache shrank mid-run) | 19.36 ms | 1.37 ms |
  | error above 9% | 0.053-0.065% | 20.26 ms | 1.67 ms |
  | error above 5% | 0.047-0.071% (cache shrank mid-run) | 20.34 ms | 1.67 ms |
  | every held probe | 0.044-0.055% | 20.60 ms | 1.76 ms |

- **Cache size varied during testing (since fixed, below).** The planner re-plans every 32 frames from free VRAM. Four of the five
  6ce0b7eb launches shrank to 524,288 cells about a second in, as did none of the candidate's. Compare only runs
  with matching capacity (the capture state's `worldCacheCapacity`).

## World cache no longer shrinks after startup

**The problem.** The cache plans its size from a quarter of the free headroom, which is 90% of the device-local
budget minus other usage. The first plan runs on frame 0, before the frame's other resources exist. Before the fix, a
replan every 32 frames kept a live cache only while the new grant was at least half its size. New Sponza at 4K uses
about 12.2 GB of a 16 GB card. By frame 32 the grant fell to 524,288 or 1,048,576 cells, so the 2,097,152-cell cache
(0.85 GB) was cleared and rebuilt smaller about a second in. Usage was flat from frame 1 and never reached memory
pressure.

**The fix.** `ChooseGIRadianceCacheCapacity` (`VoxelResourcePlanning.cpp`) decides the size after each plan.
- A live cache keeps its size while device memory is not under pressure (`RHIGPUMemoryStats::IsUnderPressure`, usage at
  90% of the budget) and the plan still grants at least a quarter of it. That leaves free headroom of about the
  cache's own size, a margin for GPUs with less memory to spare.
- A new or re-budgeted cache still takes the plan, and a live cache never grows in place.
- The experimental per-pixel radiance cache uses the same rule; it used to shrink on any smaller plan.
- The log reports each plan and, once per allocation, a plan the cache was kept over.

**Verification** (`build/checks/gi-cache-shrink`):
- Ten 300-frame 4K launches of the lantern and still setups all kept 2,097,152 cells. In four of them the log shows a
  replan of 524,288 or 1,048,576 cells that the cache was kept over.
- None raised the device's memory-pressure warning.
- `RenderCoreTest` 660/660, with `LiveRadianceCacheKeepsItsSizeUntilMemoryPressure` new. The GI ray-query set passed
  28/28.

## Turn landing (fix 2 of the plan)

`gi_turn_noise.py` on the default `noball-local` setup: 4K, hardware RT, cache held at 2,097,152 cells unless stated
(`build/checks/gi-fix-02-turn`). ccdec886's baseline used the same setup and arguments; its only setting difference
was a world-cache window of 128, which a static scene never shortened. Frames 1/2/3 after landing, percent of pixels
off:

| Variant | First visit | Return | Revisit |
|---|---|---|---|
| ccdec886 | 7.49 / 4.81 / 3.49 | 3.25 / 2.23 / 1.77 | 7.44 / 4.72 / 3.44 |
| current (cache window 8) | 8.23 / 5.49 / 4.15 | 3.69 / 2.52 / 2.03 | 8.18 / 5.36 / 4.10 |
| every probe at the maximum ray budget | 8.18 / 5.44 / 4.12 | 3.69 / 2.57 / 2.07 | 8.26 / 5.42 / 4.13 |
| cache direct window 8 | 8.21 / 5.50 / 4.15 | 3.86 / 2.70 / 2.22 | 8.14 / 5.32 / 4.04 |
| 1,048,576 cells | 8.51 / 5.77 / 4.44 | 3.78 / 2.66 / 2.18 | 8.45 / 5.67 / 4.41 |
| 4,194,304 cells | 8.20 / 5.45 / 4.13 | 3.69 / 2.56 / 2.08 | 8.26 / 5.45 / 4.12 |
| cache window 16 | 8.06 / 5.39 / 4.05 | 3.62 / 2.49 / 2.03 | 7.98 / 5.13 / 3.86 |
| cache window 32 | 7.90 / 5.19 / 3.90 | 3.46 / 2.34 / 1.90 | 7.86 / 5.12 / 3.87 |
| cache window 128 | 7.82 / 5.14 / 3.83 | 3.33 / 2.27 / 1.82 | 7.69 / 4.94 / 3.69 |

- **Ray budget and capacity are not the cause.** More rays changed nothing and cost 2.3 ms. Capacity matters only
  below 2M cells.
- **The cache window is.** Most of the landing error is stable over frames 1-3: 6.1 of the 8.2 points on the first
  visit. The cache's own noise changes over its window, so over three frames it reads as stable error, seen as
  probe-sized blotches. At window 128 the return leg matches ccdec886. The first visit and revisit stay about 0.3
  points above it, which is close to launch-to-launch variation.
- **The trade-off.** A longer cache window lands turns better but fades large light changes more slowly. The lantern's
  1,300× dim reads +1.4 levels at +256 frames with window 8 and +5.0 with window 16. Flicker during turns is about
  0.20% for every window.
- **Decision (2026-11-30): the cache window stays at 8.** Faster fades come first; turns stay at the levels above.

## Where the lantern fade lags (fix 3 of the plan)

**Fix 3 does not help.** The fix sent the fresh direct sample at an extending cache hit, with only the cell's
indirect records, instead of the cell's direct records. The 1,300× dim read +89 / +34 / +2.4 levels at +64 / +128 /
+256 frames, against +87 / +31 / +1.4 without it. The fix was reverted; the patch is
`build/checks/gi-fix-03-drain/fix3.patch`. This comparison is not perfectly matched: every run without the fix
shrank its cache to 524,288 cells after about a second, while the fix's runs kept 2,097,152.

**Expiring unsampled cells sooner does not help either.** With unused cells expiring after 64 frames instead of 240,
the bounce view matched to within 0.6 levels.

**The probes hold the lag.** Dim error at each checkpoint, in display levels:

| View | +16 | +32 | +64 | +128 | +256 frames |
|---|---|---|---|---|---|
| World cache at the visible surfaces (`eGICache`, Reinhard) | +139 | +77 | +14 | +2.5 | +0.9 |
| Probe bounce (raw bounce view) | +190 | +178 | +142 | +65 | +4.4 |
| Final image | +137 | +122 | +87 | +31 | +1.4 |

The cache has mostly drained by about 64 frames. The probe bounce decays with a time constant of about 30-40
frames in linear light, which is the probes' constant 32-frame window. A moving lamp's trail goes through the same
window. So fresh direct light at probe hits (fix 4) would remove only the small cache part.

## Review fixes (before the commit)

- **Re-placed probes:** a probe whose retained age fell below one frame discounted its prior batches twice, because
  the previous window was floored at one frame. It now keeps all of them, as before the change. Turn checks are
  within launch noise of the earlier run.
- **Probe light guides:** guides follow dense light indices, and the camera light comes after the scene lights. A
  light added, removed or switched on or off now restarts every guide. Before this fix, the camera light could keep
  another light's guide until the camera moved.
- **`--gi-history-response`:** ZenApp still accepts the argument, and the value is ignored like the config key.
  Saving engine.cfg drops the line.

**Open:**
- Large drops in multi-bounce-lit rooms still glow for about 2 s and are clean after about 6 s.
- Turns land 10-25% worse than at ccdec886 on frames 1-3, a cost of the 8-update cache window kept for faster fades
  ("Turn landing" above).
- **Per-pixel GI with the world cache lags.** The production per-pixel denoiser (`RecordDenoiser`) has a fast history
  and anti-lag. Without the cache it follows a lamp switch-off (+2.9 / +0.5 levels at +32 / +128 frames). With the cache
  it reads +68.6 / +10.9, which is the cache drain above (`build/checks/gi-review-6ce0b7eb`). `hybrid_temporal.glsl`,
  whose bounce history no longer reacts to light edits, runs only for the reference diagnostic.
- A moving lamp's bounce trails it.
- Still-camera noise is above HEAD's. The planned DLSS/FSR accumulation, or neighbourhood-aggregated statistics, would
  lower it without shortening the windows' effect on lag.
