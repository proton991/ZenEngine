# Junction drift while looking around (investigation, 2026-12-02)

**Status: not solved.** A measure that sees the mid-turn drift now exists: every turn frame, the gather draws a new
pattern in the junction band, and the pattern repeats across sampling phases
([Redraw measure](#the-junction-band-is-redrawn-every-turn-frame-redraw-measure)). It follows the gather's tap set,
which is redrawn every turn frame on every surface: duplicated anchors and extra taps come and go. The slope
correction and anchor persistence do not move it. Switches that keep the tap set stable are built but not yet
measured ([Tap-set switches](#tap-set-switches-built-not-yet-measured)). Lumen-style jittered probes are in the tree as an opt-in setting. They fix the still camera and the walk,
but not motion flicker. A near-field split (per-pixel short rays, probes carry the far field) stopped at its first
stage: the drift sits within about 10 cm of the junctions but is carried by far light
([Near-field split](#near-field-split-2026-12-02-stopped-at-stage-1)). Nothing is committed.

**Update from the ZenApp stop test.** Spreading stationary probe re-centering over eight frames reduces the
visible jump when the turn ends. The band still moves during the turn. See [Camera-stop measurements](#camera-stop-measurements).

Related: [ProbeJitterPlan.md](ProbeJitterPlan.md) (the jittered-probe plan and its stage results).

## Summary

- **The artifact:** soft dark shading drifts along concave junctions (wall–floor lines, the foot of a bench) while
  the camera turns from a fixed eye. It disappears with Diffuse GI off.
- **Where it starts:** in the screen probes' gathered diffuse light, before the pixel history.
- **What it is** (the [redraw measure](#the-junction-band-is-redrawn-every-turn-frame-redraw-measure), raw gather):
  - each turn frame redraws the junction band. The change that repeats across sampling phases is 3.5–4.9% RMS
    (wall–floor) and 3.0–5.5% (bench foot) per frame. A still camera gives 0.13–0.18%; just outside the wall–floor
    band the turn gives 0.2–0.8%;
  - it does not accumulate. Consecutive one-frame changes correlate about −0.5, so each frame draws a new pattern. The
    10-frame pixel history smooths that into the wandering shading;
  - it sits in pixels that gather only from old probe chains, not in re-placed or young probes;
  - on a noise-free known field the gather changes by only 0.4–0.7% per frame in the band;
  - it follows the gather's total tap weight, which on a turn changes by 0.28 RMS per frame on every surface (0 on a
    still camera). Duplicated anchors, mostly an adaptive probe keeping an anchor a base probe holds, come and go.
    That is harmless on smooth surfaces and redraws the junction band's steep, noisy values. **The fix is not
    found yet.**
- **What the earlier score saw** (frame 330 of a ±10° look-around against a settled or held view):
  - mostly ordinary probe sampling noise;
  - an artefact of comparing 458-frame-old probe chains with 700-frame ones;
  - against a same-age hold, a turn bias of about +1.2% in the wall–floor band and none at the bench foot.

  That score cannot see the per-frame redraw.
- **Ruled out with the frame-330 score** (so not tested against the redraw):
  - gather interpolation;
  - the probe filter's age rules;
  - the history discount when probes are re-placed;
  - the sampling sequence and proposal;
  - world-cache bounce feedback;
  - world-cache contents;
  - anchor re-placement;
  - adaptive probes;
  - near-field light;
  - the 64-frame sampling-block restart;
  - the filter's tile-index geometry and shared anchors (candidates A and B).
- **Never isolated:** the screen-space search for each probe's junction distance.
- **Camera stop:** spreading still-camera re-centring over eight frames (in the tree, unstaged) cuts the final-image
  stop jump from 1.75 / 2.39% to 0.45 / 0.82%. Mid-turn is unchanged.
- **Jittered probes** (Lumen-style, `probePlacement=1`):
  - remove the placement dependence;
  - pass the still-camera and walk-band gates;
  - fail the wall-pan gate (motion flicker +80%);
  - add about 20× bright specks at turn landings and about +4.7 ms at 4K.

## The artifact and how to reproduce it

**Scene:**
- New Sponza (`NewSponza_Main_glTF_003.gltf`) from `build/checks/pass-fusion-20261129/A1/setup.zenrender`;
- the optimal GI preset and HW RT;
- light 3 (the entrance lantern) at intensity 1.0 (imported about 0.00076) and the camera light off;
- 1920 × 1080.

**Camera:**

| | glTF metres | Setup coordinates |
|---|---|---|
| Eye (fixed) | (13.0, 2.2, −0.9) | (0.3068, −0.1824, −0.0933) |
| Target at yaw −45° | | (0.3117, −0.2473, 0.0033) |
| Target at yaw 0° | aims at the wall base (15.6, −0.15, 1.45) | (0.3786, −0.2473, −0.0284) |
| Target at yaw +45° | | (0.4034, −0.2473, −0.0982) |

Setup coordinates are (glTF − normalizationCenter) × 0.027588582. Vertical field of view: 58.5°.

**Motion:** hold at −45° for 300 frames, turn to +45° over 60 frames (1.5° per frame), then hold for 160 frames.
`--swing=10` runs the same pan over ±10°, which keeps the junctions in view the whole time.

**Where to look** at frame 330 (yaw 0, 1080p pixels): the wall–floor junction in box (700, 410)–(1090, 730), and the
bench foot in box (1320, 870)–(1660, 1080).

**Harness:** `build/sra` in the worktree, `build/sra-jitter` in main. Run it with `build/venv/Scripts/python.exe`
from that folder.

| Command | Purpose |
|---|---|
| `pan.py dense NAME 60 debug=7,2 [--swing=10] [key=value ...]` | every frame of the turn; debug 7/2 is the raw diffuse bounce |
| `pan.py stopmid NAME debug=7,2` | turn from −10° to 0°, then hold to frame 730 |
| `spread.py run NAME [key=value]` | settled yaw-0 reference (frames 636/668/700) |
| `stagecheck.py PREFIX` | frame 330 against the settled reference, per region |
| `midturn.py DENSE REF` | frame 330 against the settled reference |
| `flicker.py run NAME 70 wall [--cone k=v]` then `bandflicker.py NAME` | still-camera junction-band drift |
| `band.py run NAME [k=v]` then `score2.py NAME` | walk band |
| `wallpan.py NAME --pattern continuous\|stopgo [--cone k=v] [--debug O F]` | wall-pan flicker |
| `tools/gi_turn_noise.py` | 4K turn test |

## Current GI implementation

### Screen probes, anchored (the default)

| Stage | File | Behaviour |
|---|---|---|
| Placement | `screen_probe_place.comp` | One base probe per 8 × 8 tile at its centre, plus adaptive probes that fill uncovered pixels. Anchors are world points kept while they stay near their tile (0.75 tile, or 2 tiles when moving fast and coplanar); otherwise they are re-placed. Still cameras re-centre them. |
| Proposal | `screen_probe_proposal.comp` | Ray guide from the predecessor's SH, learned direction lobes and local lights. The proposal is held through a scrambled 64-frame block while the anchor is unchanged. Young probes trace 3 batches, mature ones 2. |
| Trace | `screen_probe_trace.glsl` | HW RT, 16 rays per batch, sample sequence seeded by the anchor position. Hits are shaded with the world radiance cache. |
| Integrate | `screen_probe_integrate.glsl` | Mean of a constant 32-frame window. A re-placed probe inherits an 18-tap footprint of its predecessors, discounted where they disagree. A screen-space search finds each probe's nearest junction. |
| Filter | `screen_probe_filter.glsl` | Separable. The radius is 512/√age pixels (8–192). Mature probes get a luminance edge stop. Young ones get the junction angle test (scaled by youth, from the junction patch) and an outlier limit whose removed light is spread to neighbours. |
| Gather | `screen_probe_gather.glsl` | Cubic B-spline over probes within 2 tiles, plane agreement, and a slope fit. |
| Pixel history | `screen_probe_history.glsl` | 10-frame mean of sky and bounce with Catmull-Rom reprojection and a 3σ / 20% neighbourhood clamp. Rough reflections have no pixel history; the probes' reflection atlas keeps theirs. |
| World cache | `WorldRadianceCache.cpp` | SHaRC-like hash grid with 6 indirect records (window 8) and 6 direct records per cell. It lights probe hits. |

### What the trees contain (uncommitted)

**Main** (`E:\Dev\ZenEngine`):
- staged: the revert of `d260598c` and the radiance-cache code from `e4bb26bd` (cache off);
- unstaged: the youth-scaled junction angle test, plus the jittered-probe code;
- `Doc/HybridGI/ProbeJitterPlan.md` and this doc.

The jittered-probe code adds:
- `probePlacement`: 0 anchored (the default, unchanged), 1 jittered stateless, 2 reprojected;
- `probeJitterIndex`: 0–7 fixes the placement, 8 cycles it every frame.

Jittered mode (E10):
- an 8-point Hammersley jitter, with no probe lighting history;
- the sampling guide from the previous frame's 2 × 2 probes, and the 64-frame CDF held per slot;
- a fixed 24-pixel filter with no angle test;
- 3 batches per probe;
- two pixel stages (32 frames, then 10), with no clamp on reprojected history;
- a translation cap: while the eye moves, the first stage keeps only the frames in which the eye covered 10% of the
  surface distance;
- rough reflections in the pixel history, with a parallax cap using the real eye.

**Worktree** (`.claude/worktrees/probe-jitter-plan-afa640`): the same, plus a diagnostic fix. On the probe path,
debug output 7 now shows the gather **before** the pixel history; 8 shows it after. Before the fix both showed the
after-history texture.

## Current GI quality (measured 2026-12-02, same build, anchored unless noted)

| Measure | Anchored | Jittered (E10, or E7 where marked) |
|---|---|---|
| Still junction-band drift, pixels >5% over 64 frames (`bandflicker.py`) | 12.43% (repeats 10.95%, 13.60%) | 7.78% (main 9.27%) |
| Still band frame step | 0.29% | 0.17% |
| Still image drift >5% | 3.53% | 4.32% |
| Junction-band level | 0.00739 | 0.00799 (+8%, less contact darkening) |
| Walk band, arrival / +10 / +50 frames (`score2.py`) | 1.062 / 1.005 / 0.991 | 1.016 / 1.010 / 0.999 (main 1.031 / 0.999) |
| Wall-pan blotch, continuous / stop-go (`wallpan.py`) | 0.488% / 0.459% | 0.893% / 0.663% (E9) |
| Wall-pan bright flicker, continuous | 0.089% | 0.237% |
| 4K turn, frames 1–3 noisy %: first visit / return / revisit | 7.99/5.28/3.95, 3.52/2.46/2.01, 7.85/5.18/3.95 | E7: 5.60/3.98/3.17, 3.81/2.74/2.16, 5.65/4.03/3.23 |
| 4K turn, settled | first visit not within the hold, return 2.9 s, revisit not settled | E7: 3.7 / 1.8 / 3.7 s |
| 4K turn, bright specks on landing frame 1 | 60 / 23 / 20 | E7: 1132 / 896 / 1102 |
| 4K hold frame time (turn tool's profile) | 22.8–24.1 ms | E7: 27.5–28.8 ms |
| Placement spread, grid offset 0 vs 4 (A/A) | 1.60% / p95 4.81% (0.80%) | two launches 0.97% |
| Vulkan validation | — | clean (60 frames, sync validation) |

## Investigation 1: Lumen-style jittered probes

The probe grid is re-placed with a jitter every frame and probes keep no lighting history; screen-space history
averages over the placements. All variants use `probePlacement=1` unless noted. The still band (`bandflicker.py`)
was the first screen for each.

| Run | Change | Still band drift | Other results | Verdict |
|---|---|---|---|---|
| Baseline | anchored | 12.43% | step 0.29%, image 3.53% | — |
| E1 (Stage 1) | stateless; pixel window 10; full angle test; 40 px filter; 3 batches | 61.95% | step 11.3%; reflections one-frame | far too noisy |
| B32 | pixel window 32; rough reflections in pixel history | 47.95% | band −14% | noisy |
| A | jittered, probe-space reprojected history (`probePlacement=2`) | 54.23% | step 9.0% | reflections lose their history |
| E1′ | no angle test | 36.66% | band +9% | better |
| E1′ fixed | E1′ with `probeJitterIndex=0` | 30.71% | — | statelessness, not jitter, is the main loss |
| E2 | block-held CDF per slot | 33.92% | — | small gain |
| **E3** | **no clamp on reprojected pixel history** | **11.34%** | band +14%, image 4.81% | the clamp was pulling history toward a ~50%-noisy frame |
| E4 | E3 + full-strength angle test | 32.24% | band −6% | the angle test starves one-frame probes |
| E5a / E5b | 24 px filter / 40° angle limit | 13.93% / 27.13% | band +9% / −3% | no middle ground |
| E6 | two pixel stages (32, 10) + 2-batch budget | 13.98% | step 0.19%; wall pan 0.866% | steps fixed, budget too low |
| E7 | two stages + 3-batch budget | 9.23% | wall pan 0.872%; walk 1.169 / 1.040; turn test above | still passes; motion fails |
| E8 | 24 px filter | 7.98% | walk 1.134 / 1.022 | — |
| E9 | translation cap 0.5 + reset-pixel history fix | 12.13% | walk 1.116 / 1.014; wall pan 0.892% | the history fix changed nothing |
| **E10** | translation cap 0.1 (history fix removed) | **7.78%** | **walk 1.016 / 0.999**; wall pan 0.893% | still and walk pass; wall pan fails |

**Wall-pan diagnosis** (continuous pan, debug views):

| Component | Anchored | E6 |
|---|---|---|
| Reflection | 3.66% | 0.55% |
| Bounce | 0.31% | 0.28% |
| Sky | 0.67% | 0.58% |
| Final image | 0.49% | 0.87% |

The debug views are Reinhard-mapped, so bright flicker is compressed in them. During a pan the pixel history resets at
the same rate in both designs (1.5–4% of pixels). Anchored probes hide those resets behind converged probes; stateless
probes show a one-frame estimate. A history fix that rebuilds reset pixels from older neighbours (ReBLUR-style)
changed nothing, so resets are not the whole story. The untested guess: screen-locked probe slots lose their
stratified 64-frame sample sequence once the camera moves.

**Placement gates:**
- Settled placement dependence is gone (two launches 0.97%).
- Mid-turn wall–floor p95 against settled falls 7.79 → 5.05% (±45°) and 5.76 → 4.22% (±10°).
- About 2.4% of mid-turn deviation remains in both designs.

The iteration stopped at E10, as the user asked.

## Investigation 2: locating the drift (anchored probes)

All measures are frame 330 of the look-around against a settled yaw-0 render of the same view, using the 7 × 7-blurred
diffuse bounce. "Raw" is before the pixel history (debug 7/2 with the fix); "post" is after it (8/2).

### Step 1: which stage

| Frame 330 vs settled (mean %) | ±45° | ±10° |
|---|---|---|
| Raw, wall–floor / bench foot | 2.39 / 5.64 | 1.97 / 4.42 |
| Post, wall–floor / bench foot | 2.13 / 3.97 | 1.64 / 3.32 |

The drift is present before the pixel history; the history reduces it. The old conclusion "same before and after
pixel history" came from debug 7 and 8 showing the same texture.

### Step 2: probes given a known world-space field (no ray noise)

| Field and path | Wall–floor ±45° / ±10° | Bench foot ±45° / ±10° | Image ±45° |
|---|---|---|---|
| Smooth (0.3 m height falloff, 0.6 m floor ripple), filter + gather | 1.29 / 0.76 | 0.54 / 0.45 | 2.51 |
| Same field, gather only | 0.37 / 0.22 | 0.30 / 0.22 | 0.33 |
| Same field, jittered probes | 0.17 | 0.28 | 0.26 |
| Contact-sharp (5 cm height falloff), gather only | 0.12 / 0.08 | 0.20 / 0.12 | — |

Launches of the known field differ by at most 0.08%. Gather interpolation barely moves. The smooth field slides
through the filter because re-placed young probes take a wider filter footprint. Test A shows that is not what moves
real light.

### Steps 3–4: candidate mechanisms

All raw stage, ±45° / ±10°:

| Test | Change | Wall–floor | Bench foot | Verdict |
|---|---|---|---|---|
| Baseline | — | 2.39 / 1.97 | 5.64 / 4.42 | — |
| A | every probe filters with settled rules (age fixed at 700) | 2.30 / 2.02 | 5.51 / 4.80 | not the cause |
| B | re-placed probes keep their whole inherited history | 2.43 / 1.90 | 5.46 / 4.58 | not the cause |
| C | the sample seed and proposal follow the history chain | 2.58 / 2.22 | 5.53 / 5.00 | not the cause |
| D | world-cache feedback off (one bounce; settled 0.57×) | 5.33 / 4.13 (still 2.19) | 11.22 / 10.00 (still 4.47) | same turn/still ratio |
| E | fixed eye: anchors kept up to 2 tiles, never re-centred | 2.46 / 2.10 | 5.90 / 4.65 | not the cause |

### Noise or bias?

Two launches with the same sample phase correlate +0.82 to +0.92, but they draw identical samples. With
`samplingPhase=21`, the correlation drops:

| Region | ±10° | ±45° |
|---|---|---|
| Image | +0.21 | +0.30 |
| Wall–floor | +0.67 | +0.34 |
| Bench foot | +0.26 | +0.24 |

The deviation is mostly sampling noise. Probes stay old through the ±10° turn (junction-region ages ≥ 256; under 2.4%
younger than 32 frames).

Against an independent-phase settled reference (mean %):

| | Image | Wall–floor | Bench foot |
|---|---|---|---|
| Settled single frame | 1.64 | 1.25 | 2.9 |
| ±10° turn | 3.1 | 2.0 | 4.4 |
| ±45° turn | 4.2 | 2.25 | 5.5 |

### Decomposition: turn, stop, hold

With Test E's rules the anchors are kept, so frame 330 and the hold after it use the same anchors.

| Comparison (other phase) | Image | Wall–floor | Bench foot |
|---|---|---|---|
| Settled with the turn's anchors vs a cold settle | 1.73 | 1.67 | 2.82 |
| Floor: two settled means | 2.05 | 1.31 | 2.66 |
| Frame 330 vs the same anchors held | 2.94 | 1.60 | 3.96 |
| Floor: one held frame | 1.64–1.91 | 1.19–1.42 | 3.06–3.26 |

So placement adds about 1% at both regions, and a transient adds about 1.1% (wall–floor) and 2.3% (bench foot) beyond
noise even with identical anchors.

| Test | Change | Frame 330 vs same anchors held (image / wall–floor / bench foot) | Verdict |
|---|---|---|---|
| F | no adaptive probes | 3.83 / 1.67 / 5.90 | worse; not the cause |
| G | `worldRadianceCache=false` | settled level 0.999× | no effect on the HW probe path; invalid test |
| H | world cache frozen from about 30 frames before the turn (temporary env switch) | 2.94 / 1.79 / 4.41 (floor 2.04 / 1.82 / 3.36) | the transient persists; not the cache |

## Measurement pitfalls found

1. **Debug 7 and 8 on the probe path showed the same texture.** Both displayed the after-history output. This is
   fixed in the worktree only.
2. **Same-phase launches share sample sequences.** Floors from them are too low and make noise look like bias. Use
   `samplingPhase` for independent floors.
3. **The optimal preset silently resets cone fields** that `ApplyOptimalDefaults` does not copy, such as
   `worldCacheFeedback` and `worldRadianceCache`. Check the settled level or the capture metadata.
4. **`worldRadianceCache=false` has no effect** on the HW screen-probe path.
5. **The warped 20-frame span measures more than drift.** It includes warp and interpolation error and young history.
   Compare the exact-yaw frame with a settled render instead.
6. **The ±45° swing brings the junctions in from the screen edge** with young history. Use `--swing=10` for drift.
7. **Debug views are Reinhard-mapped,** so bright-region flicker shows only in the linear final image.
8. **The `.age.f32` capture is the gather's probe age,** not the pixel-history age.

## Open questions and next steps

1. **The transient's cause.** Probes at fixed anchors read differently right after a turn, about 1–2% beyond noise.
   It is not the filter rules, history inheritance, the sampling sequence, the world cache, adaptive probes or
   re-placement. Never isolated: the screen-space junction-distance search (`ProbeNearSurfaceSample` in
   `screen_probe_integrate.glsl`), which feeds the angle test and the contact weighting of inherited history.
   - **Next test:** freeze each probe's junction distance from before the turn, and repeat the turn-stop-hold.
2. **The placement part (about 1%).** Jittered probes remove it. Fixed world-space surface samples are another way.
3. **Jittered mode's motion flicker** (wall pan 0.89% vs 0.49%). Test world-seeded sampling sequences, so a world
   point keeps its stratified sequence while the screen-locked probe slots move.
4. **Jittered mode's cost.** About 20× more turn specks and about +4.7 ms at 4K; the junction band is about 8%
   brighter, with less contact darkening.

## Near-field split (2026-12-02, stopped at stage 1)

The plan: per-pixel short rays carry light from within a radius R of each receiver, and the probes carry only the
far field. Stage 1 had to show that far-only probes no longer drift. They do, so stages 2–4 were not built.

### Stage 0 (main build, `build/sra-near`)

**Frame mapping** (new capture field `giSamplingFrame` = `uHybridData.sampling.x`):
- Pan runs (128 hidden warm-up frames): `sampling.x` = frame + 127 + 1024 × `samplingPhase`.
- Settled runs (no warm-up): `sampling.x` = frame − 1.
- So frame 330 is 9 frames into its 64-frame block (blocks start at frames 321, 385, 449). The settled captures
  636/668/700 sit at block positions 59/27/59.

**Block position:** five phases (0, 7, 21, 42, 55; 20 ordered pairs), `pan.py stopdense` (the stopmid path, captured
every frame from 300 to 460, then every second frame from 602 to 730).

| Raw 7/2 against the other phase's late-hold mean | Image | Wall–floor | Bench foot |
|---|---|---|---|
| Frame 330 | 2.98 ± 0.02 | 1.92 ± 0.03 | 4.35 ± 0.06 |
| Frame 330, signed | +0.16 ± 0.09 | +0.66 ± 0.08 | −0.01 ± 0.12 |
| Late hold by block position (lowest to highest) | 1.42–1.50 | 1.10–1.19 | 2.58–2.74 |
| Late frames 650 / 714 (frame 330's block position) | 1.46 / 1.51 | 1.13 / 1.17 | 2.73 / 2.71 |

- There is no 64-frame sawtooth, so the transient is not the synchronized block restart. The per-anchor
  block-offset fix is not warranted.
- At the wall–floor the transient is partly a bias (0.66% brighter). At the bench foot it is extra variance only.
- After the stop, frame 331 is worse than frame 330 (image 3.82, wall–floor 3.51, bench 6.83). The still-camera
  re-centring re-places the anchors there. The deviation then decays over about 60 frames (frame 394: 1.57 / 1.49 /
  3.24).

**Age split:** existing worktree captures `st-raw`/`ph-raw` ±10°, each against the other phase's settled view. The
15.7% of pixels that were off screen at frame 300 are excluded.

| | Old probes (≥ 192 frames) | Young probes |
|---|---|---|
| Wall–floor | 2.05 / 1.90% (98.6% of pixels) | 6.5 / 5.8% (1.4%) |
| Bench foot | 3.61 / 3.99% (92%) | 12.1 / 10.3% (8%) |
| Single-frame floor | wall–floor 1.24–1.27%, bench foot 2.89–2.92% | |

The excess is in old probes, so the junction-distance freeze was skipped.

### Stage 1

**Settings** (cone fields, kept by the optimal preset, written to the capture metadata):
- `probeNearField`: 0 off, 1 far only, 2 near only, 3 far normalized.
- `nearFieldSpacing`: 1, 2 or 4 (default 2).

**The radius:** R = max(scene extent / 360, `nearFieldSpacing` × the on-surface probe spacing).
- The fixed part is 10 cm in New Sponza.
- The spacing term is the 8-pixel footprint at the point's clip depth, divided by the view cosine (at most 4×).
- Lumen's short-range reach is two probe spacings in screen space: `MaxScreenTraceFraction`,
  `LumenScreenProbeGather.cpp:2677`.

**How the modes work:**
- Probe hits within R of the probe are flagged near when they are shaded (`kHitNear`).
- The integrate pass drops the near or the far samples from the diffuse moments. Misses are far.
- Far normalized also divides each probe's far field by its cosine-weighted far share (lighting vector 12). The filter
  weights probes by that share. It is a diagnostic of stage 2's probe signal: no pixel pass multiplies the share back.

**The radius is correct.** With every near hit's light replaced by a constant, the probes' near share forms a band
about 40 px wide (k = 2) or 80 px wide (k = 4) along the junction, peaking at 0.3.

**Results:** frame 330 against the other phase's cold settled view, and one settled frame against it as the floor
(two phases, mean %):

| Raw 7/2 | Wall–floor turn | Floor | Bench foot turn | Floor |
|---|---|---|---|---|
| Off | 2.24 | 1.31 | 4.83 | 2.98 |
| Far only | 2.09 | 1.19 | 4.78 | 2.81 |
| Near only, in units of the full level | 0.18 | 0.13 | 0.19 | 0.14 |
| Far normalized | 1.80 | 1.13 | 4.49 | 2.55 |

| Still band (`bandflicker.py`) | Band drift >5% | Step | Image drift | Band level |
|---|---|---|---|---|
| Off | 10.72% | 0.29% | 3.24% | 0.00739 |
| Far only | 10.44% | 0.29% | 3.38% | 0.00721 |
| Near only | 32.90% | 0.70% | 15.71% | 0.00180 |

**Where the excess sits:** turn minus floor, inside the probes' near band (k = 4 mask: 27.5% of the wall–floor box,
44% of the bench box) and outside it.

| | Wall–floor inside / outside | Bench foot inside / outside |
|---|---|---|
| Off | +2.44 / +0.36 | +4.18 / +0.67 |
| Far only | +2.69 / +0.22 | +3.66 / +1.16 |
| Far normalized | +1.61 / +0.31 | +3.59 / +1.26 |

**Verdict: the prediction fails.**
- Light from within R is only about 2.4% of the band's level, 0.2–0.4% of the regions' bounce, and up to 8% on the
  junction line itself.
- Far-only probes drift like today's (0.9 / 2.0 points above the floor) and leave the still band unchanged.
- The drift is concentrated within about R of the junctions, but it is carried by far light.
- Normalizing the probes by their far share removes about a third of it at the wall–floor and a seventh at the bench
  foot. It stays at 1.80 / 4.49, against the stage 2 gate of ≤ 1.4 / ≤ 3.3.
- So the per-pixel pass would not reach the turn gate and was not built. It would have traced one ray per pixel: 2.1M
  rays per frame at 1080p, 8.3M at 4K.

**Left in the tree, all opt-in or diagnostic:**
- the two settings;
- the near-hit flag and the far-share vector, which raises the probe lighting stride from 12 to 13 vectors (about
  12 MB more at 4K);
- the raw-gather debug fix (debug 7 is before the pixel history, 8 after);
- the `giSamplingFrame` capture field.

Off is unchanged by construction. Its gate numbers were not re-run beyond the stage 1 baselines above.

### What carries the junction-band excess (carrier checks)

**Hypothesis:** the excess depends on where anchors sit relative to their tiles, not on their histories, and the
spatial filter carries it.

**Setup:**
- Two opt-in diagnostics, kept by the optimal preset and written to the capture metadata:
  - `probeSpatialFilter=false` skips the diffuse probe filter (placement-word bit 18). Reflections keep theirs.
  - `probeGatherDiagnostic` 1–7 makes the gather record one gather-weighted quantity in place of the probe age (the
    capture's `.age.f32`):
    - 1, 2: anchor offset in pixels, the projected anchor minus (`source.yz` + 0.5);
    - 3: chain age `probe.normal.w`;
    - 4, 5: the gather's support centre `first / total`, in spacings;
    - 6: the share of probes whose chain age is below 300 (every anchor kept since the hold is at least 458 at frame
      330);
    - 7: the share of probes whose anchor another tap also holds.
- Turns: `pan.py turn330`, the ±10° look-around up to frame 330. Settled views: `spread.py`. Both raw 7/2, five
  phases (0, 7, 21, 42, 55).
- Placement does not depend on lighting: chain age at frame 330 is identical between phases 0 and 21 for 100% of
  pixels. So the diagnostics come from phase-0 runs.
- Each frame 330 is scored against the other four phases' settled means, and the floor is one settled frame (700)
  against the same means. Values are mean ± standard error over the five turn runs.
- The band is the k = 4 near-share mask. Pixels off screen at frame 300 are excluded.
- **Read signed values, not the excess, across filter states.** With the filter off the floor is noisier (wall–floor
  2.40% against 1.30%), and noise hides a bias in |·|.

**Check 1: spatial filter off**

| Raw 7/2, % | Filter on | Filter off |
|---|---|---|
| Wall–floor, signed | +1.07 ± 0.14 | +0.76 ± 0.07 |
| Wall–floor, signed inside the band | +2.81 ± 0.23 | +1.56 ± 0.11 |
| Wall–floor excess, inside / outside the band | +2.33 ± 0.21 / +0.31 ± 0.04 | +1.12 ± 0.10 / +0.12 ± 0.03 |
| Bench foot, signed | +0.62 ± 0.27 | −0.09 ± 0.42 |
| Bench foot, signed inside the band | +1.84 ± 0.75 | +0.31 ± 0.70 |
| Bench foot excess, inside / outside the band | +3.67 ± 0.40 / +0.89 ± 0.07 | +3.07 ± 0.46 / +1.31 ± 0.08 |
| Floor, wall–floor / bench foot | 1.30 / 2.96 | 2.40 / 4.46 |

- With the filter off, its neighbour loop does not run. No age rule acts in it: the angle test, edge stops, the
  young-probe outlier limit (it needs three supported groups), the isolated-probe ceiling (no neighbour peak) and
  the spread all stay off.
- Age rules elsewhere still apply:
  - integrate's inherited footprint and its contact discount (`ProbeContactConfidence`);
  - the proposal's batch count, 3 for young probes and 2 for mature;
  - the cold ray layout.
- The gather has no age rule.
- **Reading:** the filter carries about half of the wall–floor band bias (+2.81 → +1.56). The rest is in the probe
  values or the gather: the band still holds 9× the outside excess. At the bench foot the bias is not resolved
  (±0.7).

**Check 2: frame 330, filter on, inside the band**

Wall–floor (34,375 pixels):
- the re-placed share is 4.9% of the gather weight, and 16% of pixels have any re-placed probe;
- the shared-anchor share is 20.6%, and 74% of pixels have one.

| Wall–floor bin | Pixels | Excess, filter on | Signed, filter on | Signed, filter off |
|---|---|---|---|---|
| Offset toward the junction < −2 px | 11.5% | +0.89 ± 0.30 | +0.45 ± 0.40 | +1.51 ± 0.45 |
| −2 to −0.5 px | 26.9% | +1.62 ± 0.26 | +1.75 ± 0.32 | +1.08 ± 0.25 |
| −0.5 to 0.5 px | 24.6% | +2.40 ± 0.21 | +3.03 ± 0.26 | +1.72 ± 0.17 |
| 0.5 to 2 px | 26.5% | +2.85 ± 0.25 | +3.90 ± 0.24 | +1.81 ± 0.16 |
| > 2 px | 10.4% | +4.32 ± 0.18 | +4.93 ± 0.17 | +1.82 ± 0.24 |
| Offset magnitude 0–0.5 / 0.5–1 / 1–2 / 2–4 px | 4 / 9 / 35 / 51% | +3.14 / +2.81 / +2.24 / +2.19 | +2.41 / +3.57 / +2.93 / +2.63 | +1.61 / +2.33 / +1.58 / +1.43 |
| Chain age ≤ 64 | 1.3% | +6.97 ± 0.55 | −4.58 ± 0.82 | −5.32 ± 1.86 |
| Chain age 65–256 | 2.5% | +4.63 ± 0.44 | −1.00 ± 0.46 | +0.04 ± 0.37 |
| Chain age > 256 | 96.2% | +2.21 ± 0.22 | +3.01 ± 0.25 | +1.69 ± 0.12 |
| Support centre < 0.1 / 0.1–0.25 / 0.25–0.5 / > 0.5 spacing | 55 / 31 / 12 / 2.5% | +1.64 / +2.60 / +4.42 / +4.59 | +2.36 / +3.30 / +4.03 / +1.06 | +1.24 / +1.84 / +2.60 / +0.44 |
| Shared-anchor share 0 / 0–0.2 / 0.2–0.5 / > 0.5 | 26 / 35 / 25 / 15% | +1.39 / +2.35 / +2.95 / +2.91 | +0.60 / +3.20 / +4.15 / +3.55 | +0.25 / +1.54 / +2.42 / +2.54 |

Bench foot (31,376 pixels):
- the re-placed share is 12.3% of the gather weight, and 48% of pixels have any re-placed probe;
- the shared-anchor share is 48.5%, and 91% of pixels have one.

| Bench foot bin | Pixels | Excess, filter on | Excess, filter off |
|---|---|---|---|
| Chain age ≤ 64 / 65–256 / > 256 | 1.5 / 6.5 / 92% | +15.0 / +9.97 / +2.88 | +17.9 / +10.4 / +2.11 |
| Support centre < 0.1 / 0.1–0.25 / 0.25–0.5 / > 0.5 spacing | 30 / 50 / 16 / 3.9% | +2.29 / +3.52 / +5.96 / +9.85 | +1.78 / +2.56 / +6.69 / +10.95 |
| Offset toward the junction < −2 / −2 to −0.5 / ±0.5 / 0.5–2 / > 2 px | 3 / 27 / 32 / 31 / 7% | +1.58 / +2.82 / +4.82 / +3.51 / +3.46 | +1.11 / +2.24 / +4.65 / +2.62 / +2.32 |

The bench foot's signed values are within ±1% in nearly every bin; their errors reach ±1–3%.

**Reading, wall–floor:**
- The excess and the bright bias rise with the anchor's offset toward the junction (signed +0.45 → +4.93) and with
  one-sided gather support.
- They do not rise with the offset's magnitude.
- With the filter off, the dependence on the toward-junction offset disappears (signed flat at +1.1 to +1.8), so the
  filter carries that part. This supports the placement-geometry hypothesis for the filter's share.
- The bias sits in old chains (96% of pixels, +3.01). Re-placed chains are few and read darker. So it is not
  re-placement inheritance.
- **The remaining bias follows shared anchors in both filter states.** Pixels whose support holds no anchor that
  another tile also holds read +0.60 (filter on) and +0.25 (filter off). The others read +1.5 to +4.2.
- Shared anchors, one-sided support and the offset direction are correlated: a tile that adopts a predecessor
  another tile kept leaves its own area without a probe. These bins cannot separate them.

**Reading, bench foot:**
- The excess is mostly variance.
- It concentrates in re-placed chains: 8% of pixels carry about a quarter of it, in both filter states.
- It also concentrates where support is one-sided.
- The offset direction shows no clear trend.

**Not measured:**
- Per-probe counts. The shares are gather-weighted per pixel, and offsets are gather-weighted vector means, so they
  partly cancel. An adaptive probe's offset is measured from its own placement pixel.
- The junction direction where the near-share map is flat. The direction is that map's gradient, so those pixels are
  left out of the toward/away bins.
- Causation. The bins are correlational.

**Smallest next changes (not built), each measured on its own:**
1. **Filter offsets in pixels.** In `screen_probe_filter.glsl`, take the kernel offset and the slope-fit offsets
   (`firstOffset`, `secondOffset`, `offsetIrradiance`) from the projected anchor displacement along the filter axis,
   in spacings, instead of the tile index `offset`. This is aimed at the half of the bias the filter carries.
2. **No anchor kept by two tiles.** In `screen_probe_place.comp`, keep an old anchor only if its projected pixel lies
   in this tile, so that two tiles cannot keep one predecessor. This is aimed at the shared-anchor bias.

### Candidate changes A and B, with a no-turn control (stopped: neither moves the turn's bias)

**Correction to the carrier checks above.** The no-turn control shows that most of the filter-on band bias is a
measurement artefact, not turn drift. The filter does not carry the turn's own excess.

**Settings** (opt-in, default off, kept by the optimal preset, written to the capture metadata). Patches per change are
in `build/sra-near/patches`: `0-settings`, `A-*`, `A2-*`, `A3-*`, `A4-*`, `B-*`, `C-*`.
- **A, `probeAnchorOwnership`** (`screen_probe_place.comp`): a probe keeps a predecessor's anchor only if it owns it.
  - 1, strict: the owner is the tile the anchor projects into.
  - 2, surface: the owner is the nearest tile centre among the 3 × 3 tiles around the anchor whose receivers lie on
    the anchor's surface.
  - Adaptive probes never keep an anchor that the owning tile's base probe holds.
  - 3: strict for base probes only, adaptive probes unchanged.
- **B, `probeFilterAnchors`** (`screen_probe_filter.glsl`): the kernel distance and the slope-fit offsets come from the
  projected anchor displacement along the filter axis, in spacings. Neighbours are still selected by tile.
- **C, `probeStillRecenter=false`**: a still camera keeps anchors where they are. Built and validated only; not
  measured, because A + B did not pass the turn.

**Protocol:**
- Frame 330 of the ±10° turn, raw 7/2, five phases (0, 7, 21, 42, 55), mean ± standard error over the turn runs.
- Inside the k = 4 near band, pixels on screen at frame 300.
- **The control** (`pan.py hold330`): the same 128 warm-up frames and frame 330, held at yaw 0 with no turn.
- Settled references:
  - Off and A use `s-on` / `s-off` from the previous build. The default path is unchanged by construction.
  - B uses its own settled views, `sB-on`.
- Windows paths ignore case, so `tb-on` and `tB-on` were one folder. The filter-on baseline was rerun as `base-on`.

**The control:** frame 330 with no turn, against the settled views.

| Wall–floor, % | Filter on | Filter off | B |
|---|---|---|---|
| \|deviation\| (floor) | 1.50 (1.30) | 2.57 (2.40) | 1.48 (1.34) |
| Signed inside the band | +1.46 ± 0.26 | +0.48 ± 0.21 | +0.89 ± 0.14 |

Bench foot: filter on 2.99 (floor 2.96); filter off 4.49 (floor 4.46).

- The signed band bias with no turn is a protocol artefact. At frame 330 the chains are about 458 frames old, against
  about 700 in the settled views, and the filter radius is 512/√age.
- The wall–floor control alone (1.50%) is above the turn target of 1.4%. Against settled views, that target cannot be
  met at frame 330.
- The open question from the carrier checks, the zero-offset bin reading +3.03 with the filter on against +1.72 with
  it off, belongs to this control.

**Diagnostics in the band** (re-placed share / shared-anchor share of the gather weight):

| | Wall–floor | Bench foot |
|---|---|---|
| Off | 4.9 / 20.6% | 12.3 / 48.5% |
| A strict, base probes only (first version) | 10.6 / 19.7% | 48.4 / 20.9% |
| A strict, adaptive probes also limited to their slot's tiles | 69 / 0% | 70 / 0% |
| A strict (mode 1) | 28.6 / 11.2% | 54.6 / 7.9% |
| A surface (mode 2) | 26.3 / 12.3% | 52.3 / 8.5% |

- Ownership always re-places more probes.
- Surface ownership does not help. A neighbour tile cannot keep an anchor across its tile boundary under the
  0.75-spacing keep limit.
- With base-only ownership the remaining shared anchors involve adaptive probes.

**Three-way table**, filter on unless marked. "Same-age" is frame 330 against the other phases' no-turn control at
frame 330 (the B rows against the B control). It removes the artefact.

| | Wall–floor \|dev\|, settled | Bench foot \|dev\|, settled | Band signed, settled | Band signed, same-age | Wall–floor / bench \|dev\|, same-age |
|---|---|---|---|---|---|
| Baseline | 2.03 | 4.62 | +2.56 ± 0.21 | +1.16 ± 0.20 | 1.79 / 4.36 |
| Baseline, filter off | 2.89 | 6.43 | +1.88 ± 0.18 | +1.45 ± 0.14 | 2.68 / 6.18 |
| A strict | 2.10 | 5.05 | +2.52 ± 0.13 | +1.15 ± 0.19 | 1.96 / 4.87 |
| A strict, filter off | 3.05 | 7.07 | +1.73 ± 0.28 | +1.31 ± 0.29 | 2.86 / 6.73 |
| A base only | 2.37 | 5.06 | +3.19 ± 0.54 | +1.77 ± 0.56 | 2.06 / 4.86 |
| A base only, filter off | 2.91 | 7.06 | +1.59 ± 0.22 | — | — |
| B | 1.96 | 4.83 | +2.11 ± 0.26 | +1.33 ± 0.28 | 1.84 / 4.56 |
| A strict + B | 1.98 | 5.03 | +2.04 ± 0.22 | +1.29 ± 0.23 | 1.92 / 4.83 |
| A base only + B | 2.02 | 5.11 | +1.99 ± 0.34 | +1.22 ± 0.38 | 1.87 / 4.90 |

Band signed is the wall–floor. The settled floor is wall–floor 1.30–1.34 and bench foot 2.96–2.97 (filter off: 2.40
and 4.46). The same-age floor, one control frame against the other phases' controls, is 1.12 / 2.50 (filter off 2.31 /
3.99).

**Wall–floor signed bias by the anchor's offset toward the junction**, against the settled views. The bins run from
more than 2 px away from the junction to more than 2 px toward it:

| | < −2 px | −2 to −0.5 | ±0.5 | 0.5 to 2 | > 2 px |
|---|---|---|---|---|---|
| Baseline | +0.20 | +1.57 | +2.83 | +3.61 | +4.44 |
| B | +0.45 | +1.24 | +2.31 | +2.90 | +3.78 |
| Baseline, filter off | +1.76 | +1.35 | +2.14 | +2.18 | +2.04 |

B flattens the trend only slightly.

**Verdict:**
- Against the same-age control, the turn's own wall–floor band bias is about +1.2% with the filter on and +1.45% with
  it off. A, B and A + B leave it within its error (+1.15 to +1.77).
- B's apparent gain against the settled views (+2.56 → +2.11) is its smaller artefact: its control reads +0.89
  against +1.46.
- A removes about half of the shared anchors (all of them in the slot-limited version) without moving the bias, and
  it raises re-placement and the bench foot's excess (3.34 → 4.1–4.4 against the settled views).
- No candidate reaches the turn target: the best is 1.96 / 4.83 against ≤ 1.4 / ≤ 3.3.
- Per the rule, the other gates (still band, walk band, wall pan, 4K turn) and change C were not run.
- Two validation launches were clean: A surface + B + C on, and the filter-off diagnostic.

**Not verified:**
- The surface mode on the turn (diagnostics only).
- A control for A. A does not change a still camera's placement, so it was taken as equal to Off.
- The settled references from the previous build.
- Same-age scores for A base only with the filter off.

**What this leaves:**
- The turn's own junction bias, about +1.2% in the band, does not come from the filter's geometry or from shared
  anchors.
- Its dependence on drift direction with the filter on is real: the control has no drift. It averages to the same
  bias as with the filter off.
- **Score future gates against a same-age reference** (a hold to the same frame with the same warm-up), not against
  700-frame settled views. Otherwise filter changes move the score through their age artefact.

## Camera-stop measurements

At the end of the fixed-eye turn the camera has the same pose on frames 330 and 331. The old placement shader
re-centered displaced, coplanar anchors together on the first stationary frame. This changed the spatial support
and histories for many pixels along a junction at once. Keeping the anchors in place suppressed the immediate jump
but left a larger persistent difference from a view held at the same pose from startup.

The default anchored path in `screen_probe_place.comp` now assigns each probe slot one of eight re-centering frames
by hashing its index. Eligible probes gradually return to their tile centers. A four-frame schedule left a larger
first-frame jump. A 32-frame schedule reduced it further but took longer to settle.

The stop test uses the New Sponza light-3 setup, 128 warm-up frames, a 30-frame turn from −10° to 0°, then a
stationary hold. The five sampling phases are 0, 7, 21, 42 and 55. The final-image measurements use linear scene
luminance, a 7 × 7 spatial mean, and the existing wall–floor and bench band masks. For the first stopped-frame
step, the numerator is the absolute change from frame 330 to 331. A same-age no-turn view supplies the reference
level. The raw diffuse diagnostic is scored separately.

| Final-image band measurement, wall–floor / bench foot | Original | Eight-frame schedule |
|---|---:|---:|
| First stopped-frame absolute step | 1.75% / 2.39% | 0.45% / 0.82% |
| Same step in the stationary control | 0.16% / 0.21% | 0.16% / 0.22% |
| Signed mid-turn difference from same-age control | +1.27% / +0.50% | +1.50% / +0.95% |
| Absolute difference 64 frames after stopping | 2.70% / 3.35% | 3.08% / 3.69% |

The first stopped-frame step fell by 74% and 65% in the two bands. Both still drift while the camera turns.
At frame 330, raw gathered bounce with the change differs from the same-age control by 1.86% over the wall–floor
region and 4.32% over the bench region. The stationary floors are 1.05% and 2.45%. Spreading the moves over time
also leaves slightly more error 64 frames into the hold.

| Additional 1080p check | Original | Eight-frame schedule |
|---|---:|---:|
| Still band pixels with >5% drift over 64 frames | 13.28% | 12.67% |
| Still band mean frame step | 0.29% | 0.29% |
| Walk band relative to the held pose, arrival / +10 / +50 | 1.061 / 0.997 / 0.986 | 1.052 / 0.997 / 0.983 |
| Wall-pan blotch, continuous / stop-go | 0.487% / 0.459% | 0.487% / 0.375% |
| Wall-pan bright flicker, continuous / stop-go | 0.089% / 0.034% | 0.089% / 0.033% |

Each of these checks used one run per configuration. The still-camera drift is within the historical repeat range.

At 3840 × 2160 fullscreen the first landing frame had 7.83% noisy pixels originally and 7.81% with the change.
The full turn's first-visit / return / revisit bright-pixel counts were 41 / 19 / 47 and 123 / 22 / 17.
Two fresh paired first-visit repeats gave 58 and 143 bright pixels originally, and 71 and 82 with the change.
Three runs per shader leave the effect on rare bright specks inconclusive. Both shaders missed the existing 4K
first-three-frame noise and one-second settling targets. The release build and SPIR-V validation passed, and
ZenApp completed the 1080p turn and stop with Vulkan validation required and no validation errors.

The mid-turn experiments tested preferring the newest available history bank, snapping receivers to a surface
lattice, periodically re-centering while moving, sharing ray scrambles within surface cells, and spending one extra
batch near a detected junction. None brought both regions down to their independent no-turn floors. A jittered
variant with short reprojected probe histories and two stages of pixel history also increased final-image noise.
These experiments used scratch shaders. Only the stationary scheduling change was retained.

One separate experiment increased the anchored diffuse pixel-history cap from 10 to 64 frames during a fixed-eye
rotation. Across five phases, the signed wall-band bias in the final image at frame 330 fell from +1.35% to +0.51%.
The post-history diffuse band still deviated by 2.40% at the wall and 3.79% at the bench, against stationary floors
of 1.70% and 2.31%. It also softened fine detail. At the strongest four-pixel bench edges the diffuse gradient
fell from 84.9% to 81.5% of its independently sampled stationary value. Turning off the lantern at frame 315
exposed a second cost. At frame 330 the rendered wall band retained 89% of the on-minus-off signal with the longer
history, against 81% with the original history, across two sampling phases. The production pixel-history cap stays
at 10 frames for anchored probes.

Capture records, camera paths, settings and scoring scripts are under `build/sra-near`. The release executable
was `build/x64-windows-msvc-release/bin/ZenApp.exe`. The `cx-original` and `cx-final` runs use the original and
retained placement shaders. The frame metadata records the actual windowed 1920 × 1080 framebuffer and GI extents,
hardware ray tracing and disabled async compute for the junction turn. `cx-inputs.json` holds the scene input
hashes. The 4K turn reports have their own provenance records.

## The junction band is redrawn every turn frame (redraw measure)

The frame-330 scores compare one frame with a reference. Sampling noise dominates them, and they cannot see how the
band changes from one frame to the next. This measure takes the one-frame change and keeps only the part that repeats
across sampling phases.

**The measure** (`redraw_verify.py score`, `redraw_step_by_switch.py`):
1. For each of the five sampling phases (0, 7, 21, 42, 55), take a 7 × 7 box mean of frames t and t + 1. Warp frame
   t onto frame t + 1 with `drift.warp`; the eye is fixed, so the warp is exact.
2. Take the change map in percent of the phase-mean level of frame t + 1.
3. Average the maps over two disjoint phase sets (two phases against three, all ten splits). Take the covariance of
   the two averages over a region, mean removed. Sampling noise is independent between phases and drops out; the
   change that repeats across phases stays.
4. Report sign × √covariance as RMS percent.

The runs are `pan.py turn330` (the ±10° look-around: frames 300, 329 and 330, raw gather `debug=7,2`) and
`pan.py hold330` (the same frames on a still camera). The regions are the junction band (the k = 4 near-share mask)
within the wall–floor and bench-foot boxes, and the rest of each box.

**Results** (raw gather, RMS %, wall–floor / bench foot):
- **One frame of the turn:** 3.5–4.9 / 3.0–5.5 in the band. A still camera gives 0.13–0.18. Just outside the
  wall–floor band the turn gives 0.2–0.8.
- **It does not grow with the span:** 3.5 over one frame, 5.0 over 20 frames. Consecutive one-frame changes
  correlate about −0.5. Each frame draws a new pattern in the band rather than moving the old one. The 10-frame pixel
  history then turns it into the soft wandering shading.
- **By switch** (329 → 330):

  | Run | Wall–floor band | Bench-foot band |
  |---|---:|---:|
  | Baseline | 4.2–4.5 | 2.5–3.5 |
  | `probeSpatialFilter=false` | 3.1 | about 0 (noisy) |
  | Ownership A | 4.2 | 4.5 |
  | Filter by projected anchors B | 4.2 | 3.5 |
  | A + B | 4.0 | 5.3 |

- **Old chains carry it** (`redraw_by_age.py`): 92% of wall–floor band pixels gather only from old chains (gather age
  ≥ 400). They carry 78% of the repeatable change: RMS 4.1 inside, 2.8 with the filter off. Re-placed or young
  probes do not carry it.
- **The gather is steady on a noise-free field** (`redraw_known_field.py`): the worktree's known-field turn captures
  (`ga-a-swing10-view`, `gs-a-swing10-view`; [step 2](#step-2-probes-given-a-known-world-space-field-no-ray-noise))
  change by only 0.4–0.7 per frame in the band.
- **The old score is blind to it.** Frame 330 against a hold cannot see this redraw. That is why the earlier
  worktree candidates and A, B and C all read "no change".

**Working hypothesis (untested).** Kept anchors inherit their history exactly (`relocated` is false in
`screen_probe_integrate.glsl`). The gather weights taps by projected distance. A fixed set of old anchors with old
values should therefore give a steady result. What can still change every frame is which anchors hold a slot:
- A base slot only accepts a predecessor that matches its tile-centre receiver (`alignment > .98`, same surface
  identity). A floor anchor whose tile centre lies on the wall has no base slot that frame, unless an adaptive slot
  adopts it.
- The tile grid slides about 0.7 tile per frame here. The set of junction anchors present therefore changes every
  frame, and anchors can come back from an older history bank a frame later.
- In the gather, the slope correction is scaled by `confidence`: explained variance minus measured noise. With real
  light the result then follows the tap set's centroid. A noise-free known field gets the full correction and stays
  steady.

**Where a kept anchor can lose its slot** (code reading of `screen_probe_place.comp`; not measured):
1. **Receiver gate.** A predecessor is a candidate only if its surface identity equals that of the slot's receiver
   (the tile-centre pixel) and its normal is within `alignment > .98` of it. When the anchor's nearest tile centres
   lie across the junction or on another mesh (the bench), no base slot can keep it. It survives only if an adaptive
   slot's receiver falls on its surface within 0.75 spacing.
2. **One-pixel visibility.** The keep also requires `ProbeReceiver(floor(pixel))` at the anchor's projection to show
   the anchor's surface. An anchor within about 0.7 pixel of the junction edge can land in a pixel whose centre
   rasterizes the other surface. It is then rejected for that frame, and it returns once the sub-pixel phase changes.
   By estimate, this affects about one in ten of the anchors next to the edge. A still camera re-centres anchors on
   pixel centres, so it does not trigger there.
3. **Two slots, one anchor.** Without ownership, two slots can pick the same anchor as their nearest predecessor.
   The anchor then counts twice, and the anchor beside it can be left without a slot.
4. **Adaptive receivers move.** An adaptive slot chooses its receiver anew each frame from its tiles' support
   deficit. It keeps its old anchor only if that anchor is aligned with, and within 0.75 spacing of, the new receiver.
   The slot can also be empty for a frame (no gain).
5. **Revival from older banks.** The search reads up to three previous frames. An anchor dropped at frame t is found
   again at t + 1 in the older bank, with that frame's history. Drop and revival alternate the band's tap set. That
   fits the −0.5 step correlation.

Gates 1 and 4 depend on the receiver's surface. Gate 2 depends on sub-pixel phase. Gate 3 depends on nearest-slot
ties. All of these change as the grid slides. Away from edges, mainly gate 3 applies, which fits the low change just
outside the band.

**Diagnostics built for it** (default off; built, SPIR-V validated and settings-tested; not yet measured):
- **New `probeGatherDiagnostic` modes**, read from the age capture:
  - 8: the total tap weight;
  - 9: the bounce slope confidence as measured, before `probeGatherSlope`;
  - 10: the number of taps with weight.

  The footprint centroid is the existing modes 4 and 5 (x and y in spacings, bias 4); 8–10 carry no bias.
- **`probeGatherSlope`:** 0 measured (today), 1 confidence forced to one, 2 forced to zero (no slope correction).
- **`probeAnchorPersist`:** where a probe would be re-placed or start fresh, it keeps instead the nearest predecessor
  anchor it cannot keep today (another surface or orientation). That anchor must still pass the visibility check at
  its own pixel, lie within the keep distance (0.75 spacing) and be owned by this probe: it projects into the base
  probe's tile, or for an adaptive probe, no base probe holds it. The probe stores that anchor's position, normal and
  surface identity, and its receiver pixel stays the tile centre. It does not apply while the camera turns faster than
  eight spacings a frame, or where a coplanar anchor is being re-centred. With `probeAnchorOwnership=1` as well, every
  anchor is kept by at most one base probe.
- **Frame 329's age file:** `pan.py turn330` and `hold330` keep it, so `redraw_verify.py diag` can take a gather
  diagnostic's one-frame change.

### Scores of those diagnostics: the tap set is redrawn

Repeatable 329 → 330 change, RMS %, wall–floor band / bench band; the still camera gives 0.18 / 0.12.

| Run | Wall–floor band | Bench band |
|---|---:|---:|
| Default (`v-base`) | 4.50 | 3.39 |
| `probeGatherSlope=1` | 3.96 | 2.38 |
| `probeGatherSlope=2` | 4.94 | 2.99 |
| `probeAnchorPersist=true` | 4.61 | 3.01 |
| Persist + `probeAnchorOwnership=1` | 4.29 | 3.82 |

The default matches the previous build's 4.2–4.5. Neither the slope correction nor anchor persistence drives the
redraw.

**Gather diagnostics** (phase 0, frame 329 warped onto 330, `redraw_verify.py diag`):
- **Total tap weight (mode 8).**
  - Still camera: 1.00 almost everywhere (open wall 0.99 ± 0.10), unchanged between frames.
  - Turn: mean 1.14–1.18, std 0.25–0.31, 99th percentile 2.0. It changes by 0.28 RMS per frame, on the open wall and
    floor as much as in the band. Bright spots scattered over flat surfaces move between consecutive frames.
- **The spots are duplicated anchors.** They coincide with mode 7. Taps whose anchor another tap also holds carry 15% of
  the weight on the open wall, 21% in the wall–floor band and about 50% at the bench foot. Their correlation with the
  total weight is +0.6 to +0.8.
- **Ownership raises the total weight.** With `probeAnchorOwnership=1` the mean is 1.25–1.34 and the change
  0.32–0.37 per frame; persist adds nothing.
- **Tap count (mode 10):** mean 17–21, changing by about 2.5 per frame.
- **The redraw follows the tap-weight change** (`redraw_by_weight.py v-base d8`). In the quarter of band pixels whose
  tap weight changed least, the repeatable change is 2.1% (wall–floor) and 0.4% (bench foot); in the rest it is
  4.3–5.6% and 3.0–4.1%.
- **Geometry.** After the 10° turn, the anchors placed at yaw −10° are compressed on screen over most of the
  wall–floor region: a pitch of about 7.0 × 7.5 px at its left edge and 8.1 px at its right. More anchors survive
  there than there are base slots.

**Reading.** During a turn, the set of taps a surface point gathers from is redrawn every frame as duplicates and
extra taps come and go. On a smooth surface that is harmless. In the junction band it re-weights steep, noisy values.

**Why duplicates appear on an open wall** (code reading):
- Base–base duplicates are possible where two tile centres share a nearest anchor. In a compressed lattice adjacent
  centres almost never do, because the anchors are denser than the tiles.
- The likelier pair is an adaptive probe keeping an anchor that a base probe also keeps:
  - Adaptive probes activate when a candidate receiver's support deficit exceeds 0.1. The deficit
    (`ProbeBaseSupport`) counts missing tent support and also the offset of the support's centroid.
  - On a still camera, anchors sit on their tile centres: the tents sum to one with a centred centroid, so the
    deficit is zero.
  - During a turn, anchors are displaced and some are dropped. The resulting holes and uneven support push many
    receivers past 0.1.
  - The adaptive probe then searches predecessors around its receiver, like a base probe, and keeps the nearest
    aligned old anchor within 0.75 spacing. In a dense lattice that is almost always one a base probe already keeps.
    So it adds a duplicate instead of filling the hole.
- Without ownership, nothing stops this.
- The new modes 11 and 12 separate the two kinds of tap.

**Why ownership raises the total weight** (code reading):
- Each anchor then has one base owner (the tile it projects into). Adaptive probes may keep only anchors that no
  base probe holds.
- Where the lattice is compressed, many tiles contain two anchors: the base probe keeps one, and the other is an
  orphan that an adaptive probe can now keep.
- When an adaptive probe's nearest anchor is base-held, it is re-placed at its receiver, which adds another distinct
  anchor.
- More distinct anchors survive. The cubic weights then sum to about the lattice density, (8/7) × (8/7.5) ≈ 1.2–1.3,
  which matches the measured 1.25–1.34.
- The sum still changes per frame because orphans are adopted only near deficit-chosen receivers, which move every
  frame.

### Tap-set switches (built, not yet measured)

All are off by default and written to capture metadata. The placement word had no free bits left, so the last three
live in a new uniform word, `uScreenProbeData.diagnostics.x`.
- **`probeGatherDiagnostic` 11 / 12:** the total weight of the adaptive taps / of the base taps, without bias.
- **`probeGatherDedupe`:** the gather and both diffuse filter passes count an anchor that several probes hold only
  through its holder with the lowest index (`ProbeAnchorHeldBelow`).
  - Every holder lies within one tile of the anchor's own tile, so the same probe represents the anchor in every
    workgroup and both passes. There are no seams between gather tiles, and separable passes cannot count it twice.
  - This assumes the 0.75-spacing keep distance; anchors kept in fast motion (2 spacings) can escape it.
  - Mode 7 reads zero with dedupe on.
- **`probeAdaptive`:**
  - 0 = today (by support deficit);
  - 1 = no adaptive probes;
  - 2 = stable:
    - an adaptive probe keeps last frame's anchor while that anchor passes the existing one-pixel visibility check,
      projects into one of its tiles and is held by no base probe this frame (the 3 × 3 base probes around it), and
      the camera turns by at most 8 spacings a frame;
    - otherwise it is placed by deficit, but only where a candidate's deficit exceeds 0.5, not 0.1. It then never
      keeps an anchor a base probe holds.
- **`probeStableAnchors`** (my candidate for "a surface point keeps the same taps with the same weights while the
  camera only rotates"):
  - **Base probes:** each keeps the highest-ranked anchor of the previous frame that now projects into its own tile,
    on any surface. The rank is the chain age, with a world-position hash breaking ties, so the same anchor wins
    every frame while two share a tile.
  - **Adaptive probes:** each keeps the highest-ranked anchor in its tiles that no base probe holds. While the
    camera only rotates, every anchor thus stays with exactly one probe, as long as each tile group has room
    (1.5 probes per tile against a density of about 1.2 here).
  - **Visibility:** tested on the 2 × 2 pixels around the projection, not one pixel. The receiver pixel is the one
    that passed, inside the anchor's tile.
  - **No re-centring, no revival:** anchors are not re-centred, and only last frame's probes are searched. An anchor
    that loses its slot is gone for good, not revived a frame later from an older bank.
  - **Empty tiles:** a base probe whose tile holds no anchor stays empty while a coplanar anchor of the previous
    frame lies within one spacing of its receiver, since that anchor soon moves into a tile. Only a real hole gets a
    new anchor, with history from the nearest coplanar predecessor, as today. Adaptive probes are placed only where
    a candidate's deficit exceeds 0.5.
  - **Overrides:** this setting overrides persist. `probeAdaptive=1` still removes adaptive probes.
  - **Expected effect:** no duplicates, no flicker of present anchors, and a tap set that changes only where an anchor
    is dropped (more than 1.5 per tile) or a hole opens.
  - **Risks:** after long motion the lattice stays irregular, which changes per-pixel probe density. Pixels with no
    anchor can appear where the receiver's surface lost its only anchor to a higher-ranked one on another surface,
    until an adaptive probe adopts or spawns one.

### Round-3 scores: the cause is tap churn

Two launches with `--validation=required` (default, and all switches on) completed without validation errors.
Repeatable 329 → 330 change, RMS %, wall–floor band / bench band; one-run total in brackets. The still camera gives
0.18 (0.63) / 0.12 (0.79).

| Run | Wall–floor band | Bench band |
|---|---:|---:|
| Default (`w-base`) | 4.58 (5.25) | 2.97 (8.58) |
| `probeGatherDedupe` | 3.56 (4.43) | 2.88 (8.20) |
| `probeAdaptive=1` | 7.08 (8.59) | 4.54 (14.2) |
| `probeAdaptive=2` | 4.30 | 4.69 |
| `probeStableAnchors` | 4.20 (6.15) | 4.84 |
| Stable + dedupe | 3.88 | 4.85 |
| Dedupe + `probeSpatialFilter=false` | 2.53 (4.29) | about 0 (9.0) |
| Dedupe + `probeFilterAnchors` | 3.24 | 2.81 |
| Stable + dedupe + filter off | 2.36 (7.35) | 4.10 |
| Dedupe + filter off + `probeGatherSlope=1` | 2.43 | about 0 |

Adaptive probes are needed: without them the band is far worse.

**Tap-weight change per frame** (mode 8, wall–floor band / open wall; the still camera gives exactly 0):

| Run | Band | Open wall |
|---|---:|---:|
| Default | 0.28 | 0.28 |
| Dedupe | 0.11 | 0.06 |
| `probeAdaptive=2` | 0.23 | 0.22 |
| `probeStableAnchors` | 0.18 | 0.14 |

With `probeStableAnchors` the still camera is unchanged (total weight 1.00, no change). In the default build,
adaptive taps carry 0.21–0.27 of the weight on the wall during the turn and base taps 0.87–0.97. Both change by
0.21–0.42 per frame.

**The decisive split.** With duplicates counted once and the filter off (`redraw_by_weight.py w-dedupeoff
e8dedupeoff`), the wall–floor band pixels split by how much their tap weight changes per frame:

| Tap-weight change | Share of band pixels | Repeatable change |
|---|---:|---:|
| Under 0.04 | 75% | −0.2 to 0.2, zero within error |
| 0.04–0.17 | 15% | 3.7% |
| 0.17–0.61 | 10% | 6.6% |

Where a surface point keeps its taps there is no redraw at all. What remains sits where taps appear or disappear.

**The filter adds its own share:** 3.56 with it against 2.53 without. `probeFilterAnchors` recovers only a third,
and at the bench foot the filter carries everything. Stored probe light is steady.

**Requirements for a fix**, in priority order:
1. An anchor that stays visible keeps exactly one probe from frame to frame. Anchors are dropped or created only where
   the lattice density requires it, and never dropped and then revived.
2. No anchor is counted twice in the gather or the filter.
3. The filter's neighbourhood and weights follow anchors, not slots.
4. Remaining churn does not pop: a new anchor's weight ramps in.

The turn compresses or stretches the anchor lattice by at most about 0.3% per frame per axis here. Under 1% of
anchors should change per frame.

### Why `probeStableAnchors` still churned (code reading)

1. **Deficit spawning during motion.** While the view moves, an adaptive probe without an orphan to adopt was still
   placed by support deficit (above 0.5).
   - That deficit counts only base probes and the offset of their centroid.
   - Stable anchors are not re-centred, and orphans held by adaptive probes do not count as support. Many groups
     therefore spawned a new adaptive anchor every frame or two.
   - A new anchor is young, so it ranks lowest. It was dropped as soon as it shared a group with an older orphan.
     The result was a spawn-and-drop cycle.
2. **Junction adaptive anchors cycle between groups.** Junction adaptive anchors from the still-camera state slide
   through two-tile groups that hold one adaptive probe each. When two meet in one group, one is dropped, and the
   group they left re-spawns by deficit: again a cycle, at every junction group, about every second frame.
3. **Empty base tiles feed the spawning.** Base tiles left empty by the "covered" rule lower the base support further,
   which adds to the deficit spawning.

### Round 4 (built, not yet measured)

All off by default; written to capture metadata.

- **Churn counters**, always available on frames that write a summary, as `probeChurn` in the frame metadata. The
  temporal pass counts them per slot after placement.

  | Field | Values |
  |---|---|
  | `base`, `adaptive` | anchors kept in the same slot, kept from another slot of the last frame, revived from an older frame while no probe of the last frame held them, new |
  | `dropped` | last frame's anchors that no probe holds now: base, of those still visible, adaptive, still visible |
  | `totals` | valid base and adaptive probes now, distinct base and adaptive anchors of the last frame |

  A last-frame anchor held by several slots counts once. "Visible" uses the two-by-two G-buffer test.
- **`probeStableAnchors`, revised.** While the view moves (the candidate's world point moved on screen), a new
  adaptive probe goes only into a hole: a receiver with no anchor of its surface from the last frame within one
  spacing. A still view places adaptive probes by deficit as before, so coverage returns when the camera stops. The
  rest is unchanged:
  - ranked adoption per tile and per tile group;
  - no re-centring;
  - no revival;
  - empty base tiles while covered.
- **`probeAnchorRamp`** (frames, 0 = off, at most 32): a new anchor's weight in the gather and in the diffuse filter
  is multiplied by min(1, (frames it has existed + 1) / ramp).
  - The temporal pass stores the anchor's age in the far-share vector's y: zero for a new or re-placed anchor, else
    last frame's plus one, following the anchor across slots.
  - Drops cannot fade out.
- **`probeFilterDirect`:** the separable passes cannot be slot-independent.
  - **Why separable fails:** a neighbour enters the horizontal pass only through the row of the slot that holds it,
    and the vertical pass combines rows by slot. The effective two-dimensional weight of an anchor therefore depends
    on which slots hold it and its neighbours.
  - **What the switch does:** the horizontal pass passes its input through. The vertical pass gathers in two
    dimensions over every anchor whose projected offset from the probe's own anchor lies within the kernel. Its
    window is 11 × 11 tiles around the anchor's own tile; every holder of an anchor lies within one tile of that
    anchor's tile.
  - **Weights:** each anchor is weighted by projected distance only: the product of the two passes' kernels and sky
    falloffs, the same edge, plane, angle and age weights, and a two-axis slope fit.
  - **Radius:** capped at 3 spacings. Old chains at frame 330 have about 3 anyway; young probes lose their wider
    footprint.
  - **Invariance:** with `probeGatherDedupe` the result depends only on which anchors lie near and on their histories.
  - **Cost:** up to 242 slots per probe. This is a diagnostic. A production form would be one or two invariant
    two-dimensional passes over a 5 × 5 tile window at radius ≤ 2 spacings.

**Expected churn of the revised `probeStableAnchors` on this turn:**
- **Base probes:** about 70% of anchors change slot each frame, since they move 0.7 tile, and nearly all of them are
  kept.
- **New anchors:** only at the screen's entering edge, about 0.3% of base probes per frame. Pure rotation opens no
  disocclusions, and tiles in the stretched region stay empty while covered.
- **Drops:** at the trailing edge, plus capacity overflow where compression pushes a two-tile group past three
  anchors. Both are well under 1% per frame once the start of the turn has passed.
- **Adaptive probes:** junction anchors thin once, within about 3 frames of the turn starting, to at most one per
  group as they slide. They are not re-spawned while moving.
- **Expected total:** new plus dropped below 1% of anchors per frame at frame 330, and a band tap-weight change near
  0.03.
- **Risk:** during motion, junctions keep fewer adaptive probes than at a fresh start. When the camera stops, deficit
  placement adds them back, which `probeAnchorRamp` should smooth.

### Round-4 scores: stable placement plus the anchor-space filter work on the turn

Two launches with `--validation=required` (default, and all four switches on) completed without validation errors.
Both raised one new warning: the RDG could not tell how `ScreenProbeChurnCounts` is initialized in
`ScreenProbePlacement`.

**Redraw** (repeatable 329 → 330, RMS %, one-run total in brackets):

| Run | Wall–floor band | Bench band |
|---|---:|---:|
| Default (`y-base`) | 4.56 (5.23) | 3.18 (8.26) |
| `probeStableAnchors` | 2.56 (3.74) | 3.40 (6.68) |
| + `probeGatherDedupe` | 2.52 (3.77) | 3.47 (7.10) |
| + `probeAnchorRamp=8` | 2.53 (3.35) | 2.90 (5.25) |
| + `probeFilterDirect` (`y-full`) | 1.09 (2.09) | 0.30 (3.73) |
| Dedupe + `probeFilterDirect`, default placement | 2.74 (3.46) | 2.38 (6.58) |
| Still camera, stable + dedupe | 0.04 (0.56) | about 0 (0.87) |

Outside the bands, the default gives 0.82 (1.15) / 0.81 (4.41) and `y-full` 0.06 (0.52) / 0.60 (1.88). Stable
placement and the anchor-space filter are both needed. The ramp mainly lowers the one-run total.

**Churn counters at frame 330, phase 0** (the same for every stable variant):

| Counter | Default (base / adaptive) | Stable (base / adaptive) |
|---|---:|---:|
| New | 844 / 324 | 684 / 1086 |
| Revived | 1377 / 948 | 0 / 0 |
| Dropped, of them visible | 2214 (2028) / 1029 (1002) | 788 (631) / 1139 (1053) |
| Valid probes | 32371 / 14071 | 28835 / 9582 |
| Distinct anchors | 29480 / 6010 | no duplicates |

Stable placement still replaces about 5% of anchors per frame. Tap weight with stable + dedupe changes by 0.11 per
frame in the wall–floor band and 0.09 on the open wall; with everything on, 0.08 and 0.06.

**Side effects:**
- On a still camera, `probeStableAnchors` fills all 16200 adaptive slots (the default fills 7898), and the tap weight
  is 1.33–1.46 instead of 1.00. That is about 20% more probes to trace at rest.
- `probeFilterDirect` costs up to 242 slots per probe.

### Round 5 (written, not yet built)

**Reading the counters:**
- **Necessary churn is small.** Drops of anchors that are no longer visible (157 base, 86 adaptive) and new anchors
  at the entering edge are under 1% together.
- **The rest is two cycles:**
  1. **Capacity overflow.** A two-tile group holds at most three anchors. Wherever two lattice rows fall into one
     tile row, four to six arrive and the extra visible anchors are dropped. The lattice slides 0.7 tile per frame,
     so a different set of groups overflows every frame.
  2. **A hole reach shorter than the gaps.** The one-spacing hole reach is shorter than the gaps beside junctions and
     after drops, so new anchors were spawned there and then lost to older ones.
- **The still-camera fill is a ratchet.** An adopted orphan was kept forever, whether or not a deficit still needed
  it, so every transient deficit left a permanent adaptive probe.

**Changes:**
- **Still view:** `probeStableAnchors` applies only while the view moves (the projection changed). A still view keeps
  the rules without the switch, re-centring included. It therefore settles to the same probes as without it, and a
  still camera from startup is unchanged.
- **Hole reach 1.5 spacings:** new adaptive probes while moving go only into holes with no anchor of their surface
  from the last frame within 1.5 spacings (tested over 5 × 5 old tiles, only where base support is missing). An empty
  base tile also stays empty while a coplanar anchor lies within 1.5 spacings. One dropped anchor then no longer opens
  a hole.
- **Overflow slack:** an adaptive group with no orphan of its own takes the second-ranked orphan of the group below
  it, else the third-ranked of the group above. Each group offers its second only upward and its third only downward,
  so no anchor is kept twice. The receiver pixel stays in the taking group's tiles, and the holder lies within one
  tile row of the anchor, so dedupe and the direct filter still find it.
- **RDG warning:** the base placement clears the counters every frame and binds them as a full write.
- **`probeFilterFast`** (the production form; `probeFilterDirect` stays as the reference and wins when both are on):
  - **Old probes** (radius ≤ 4 spacings, sample age ≥ about 256 frames, which covers the turn's junction chains)
    gather by anchor in the vertical pass, uncapped. The window is sized to the radius plus two tiles (at most 13 × 13
    at radius 4, 11 × 11 at 3). The kernel is cut at a disc, and tiles beyond the disc plus a holder tile are skipped
    without reading their probes.
  - **Young probes** keep both separable passes with their full footprint (up to 24 spacings). Their horizontal pass
    reads old neighbours' raw values, and the old probes read young neighbours' row-filtered values.
  - **Cost:** two separable passes cannot be slot-independent, and two smaller two-dimensional passes need the same
    window for the same footprint, since variances add. The savings come from the disc cut (about a third of the
    window) and from leaving young probes separable.
- **`probeStableGather`:** one switch that turns on `probeStableAnchors` and `probeGatherDedupe`, plus
  `probeFilterFast` (unless `probeFilterDirect` is set) and `probeAnchorRamp` 8 (unless set).

**Expected churn** (estimate, not measured):
- **New anchors:** about 0.6–1% of anchors per frame, mostly at the entering edge plus real junction holes beyond
  1.5 spacings.
- **Drops:** the not-visible ones, plus the overflow the slack cannot absorb, where both neighbouring groups are
  already full (roughly a third of today's).
- **Total:** about 1–1.5% replaced per frame, against 5% now. Getting under 1% would need a third adaptive slot per
  group or a world-stable minimum spacing between anchors of one surface.
- **When the camera stops:** re-centring and deficit placement return the probes to the startup state over about 8
  frames, like the default stop.

### Closing (2026-12-02): tap-set candidate set aside

**Eye check:** the user saw no improvement with the round-4 candidate. The one-frame redraw fell, but the slow drift,
which is what the eye sees, did not.

With all four round-4 switches on, the wall–floor band still moved 4.14% raw and 2.96% after the pixel history between
frames 300 and 330, against 4.79% and 3.10% by default.

**Other gates** (one run each):

| Gate | Candidate | Default |
|---|---:|---:|
| Wall-pan blotch, stop-go | 0.305 | 0.375 |
| Wall-pan blotch, continuous | 0.413 | 0.487 |
| Still band drift over 5% | 9.51% | 12.06% |
| Walk band, arrival / +10 / +50 | 0.982 / 0.963 / 0.974 | 1.064 / 1.006 / 0.986 |
| Pixels outside the band still off at +50 | 0.27% | 0.00% |
| Camera stop, first stopped-frame step (final image) | 0.23% / 0.44% | 0.45% / 0.82% |

**Next approach:** the user chose a redesign. Probes carry a normalised far field, and a per-pixel short-range term
carries the contact shading. Another session implements it in this checkout.

**Round 5** was written but never deliberately built or measured.
- **Patch:** `build/sra-near/patches/round5-unbuilt.patch`, relative to the round-4 sources. `git apply -R` restores
  them, and the reconstruction behind it compiles to the recorded round-4 SPIR-V hashes (place, both filter passes).
- **Mixed build:** a shader build in this checkout at 20:21 compiled round 5's shader edits into the live SPIR-V,
  while `ZenApp.exe` stayed the round-4 binary (sha256 `26f29db1…`). Captures made after 20:21 with these switches
  therefore ran round-5 placement and filter shaders under round-4 settings: stable placement only while moving,
  1.5-spacing holes, overflow slack. With all switches off, the output should be the same as round 4 by construction
  (not measured).

## Removing the junction drift: direction A and per-pixel options (design, 2026-12-02, not built)

**Status: design only.** No source is edited and nothing is built until the user has reviewed this plan. The options
are ranked first by how certainly they remove the soft shading that drifts along concave junctions during a turn,
then by cost, noise and scope.

**Conclusion.**
- **Direction A as a distance split is dropped.**
  - Dividing the probes' far field by its share removes 24% of the slow band movement that the eye sees at
    `nearFieldSpacing=2`, and 13% at 4.
  - A larger radius brightens the band but moves it no less. Whatever the probes still carry depends on their
    layout, and a per-pixel share cannot take it back out.
- **Recommended: a band-only per-pixel gather.**
  - The probes stay as they are everywhere except in a world-stable band around concave junctions.
  - Inside that band each pixel gathers its own diffuse light: per-pixel rays, reservoir reuse and a temporal
    history. The result is blended into the probe result at the band's edge.
  - Inside the band the result then no longer depends on the probe layout at all.
- **One capture decides it before any code is written** (measurement C0 below). It runs the engine's existing
  per-pixel method on the same fixed-eye turn. If that method's band moves near the still-camera level over 30
  frames, the recommendation stands. If it drifts like the probes, the recommendation falls.

### What Lumen does (local checkout `E:\Dev\UE5`)

- **Trace** (`LumenShortRangeAOHardwareRayTracing.usf`):
  - one raygen thread per pixel, at half resolution by default (`ShortRangeAO.DownsampleFactor` 2);
  - 4 cosine-hemisphere rays per half-res pixel (8 at final-gather quality ≥ 2, 16 at ≥ 6), so about one ray per
    full-resolution pixel;
  - blue noise indexed by pixel and frame;
  - visibility only: the first hit ends the ray and nothing is shaded. The output is the unblocked fraction or a
    bent normal.
- **Reach** (`LumenScreenProbeGather.cpp:2677`; `GetScreenRayLengthMultiplierForProjectionType` in `Common.ush`):
  - `MaxScreenTraceFraction × 2 × tan(hFOV/2) × depth` = the world width of 32 pixels at the pixel's depth;
  - that is two Lumen probe spacings (`DownsampleFactor` 16 px), with no grazing correction;
  - our probes are 8 px apart, so Lumen's reach is four of our spacings, the reach of `nearFieldSpacing=4`.
- **Denoise** (`LumenScreenProbeGatherTemporal.usf`): its own history in the screen-probe temporal pass, with the
  diffuse history's reprojection and frame count, clamped to the current 3 × 3 mean ± 1σ.
- **Composite** (`DiffuseIndirectComposite.usf`, default `ApplyDuringIntegration=0`): after the temporal filter,
  diffuse = probe irradiance × `AOMultiBounce(albedo, AO)`.
- **What Lumen does not do:**
  - Its probes keep every hit, so contact occlusion is counted twice.
  - Short-range light exists only as experimental screen-space `ShortRangeGI`.
  - The AO adds detail finer than Lumen's 16-px probes. It is not what makes Lumen independent of probe layout:
    Lumen re-jitters its probes every frame and lets the temporal filter average the layouts.
  - Here that route was tried as jittered probes ([Investigation 1](#investigation-1-lumen-style-jittered-probes)).
    It failed the wall pan and cost about 4.7 ms at 4K.

### Premise checks (parent session, 2026-12-02)

Five sampling phases, fixed-eye turn, junction band, wall–floor / bench foot. The values are the repeatable change on
the surface in RMS % of the band's own level; the one-run total is in brackets. Runs are in `build/sra-near`
(`-p{0,7,21,42,55}`).

| Run | Band level | 1 frame, raw | 300 → 330, raw | 300 → 330, after pixel history |
|---|---|---|---|---|
| Default (`y-base`, `z-post-base`) | 0.0676 / 0.0273 | 4.56 (5.23) / 3.18 (8.26) | 4.79 (5.78) / 4.82 (9.76) | 2.94 (3.71) / 3.74 (5.70) |
| `probeNearField=3`, spacing 2 (`n-far3`, `n-far3post`) | 0.0745 / 0.0339 | 3.29 (4.22) / 2.24 (7.89) | 3.92 (5.09) / 4.10 (8.92) | 2.23 (3.06) / 2.89 (4.90) |
| `probeNearField=3`, spacing 4 (`n-far3s4`, `n-far3s4post`) | 0.0806 / 0.0365 | 3.57 (4.26) / 2.31 (8.08) | 4.19 (5.28) / 3.88 (8.99) | 2.56 (3.30) / 3.17 (5.02) |
| `probeNearField=1` (`n-far1`) | 0.0660 / 0.0262 | 4.87 (5.46) / 4.12 (8.80) | not scored | not scored |

**Reading:**
- **Most of the dark band is light from beyond the radius.** Normalizing raises the band level by only 10% / 24%
  at spacing 2 and 19% / 34% at spacing 4.
- **The gain does not grow with the radius.** The slow movement after the pixel history falls from 2.94 to 2.23 at
  spacing 2, but only to 2.56 at spacing 4. The earlier straight-line prediction was 1.5–1.8, and the saturation
  threshold 2.0.
- **Far-only without normalization (mode 1) is no better than the default.** What helps is the division by the
  share, not dropping near hits.

### What still depends on layout once near occlusion is divided out

The candidates, ranked by the evidence already in this document:

1. **The reconstruction near the junction: the probe filter and the gather.**
   - **Where the support is one-sided.** At the junction a pixel's coplanar support lies on one side only. Two
     rules then decide the result, and both depend on measured noise:
     - the filter's luminance edge stop, `exp(-Δ² / (8 · noise variance))`, phased in by sample age;
     - the gather's slope correction, scaled by explained variance minus measured noise.
   - **The evidence:**
     - On a noise-free known field, gather-only reconstruction moved 0.1–0.4%, even with a 5 cm contact falloff
       ([step 2](#step-2-probes-given-a-known-world-space-field-no-ray-noise)).
     - Adding the filter raised a smooth field to 1.29%.
     - With real light, turning the filter off cut the one-frame redraw from 3.56 to 2.53; forcing the full slope
       cut 4.50 → 3.96 (wall–floor) and 3.39 → 2.38 (bench foot).
     - The excess grows with one-sided support (carrier checks).
   - **Why a larger radius does not help.** The normalized field still has a gradient across the band: it brightens
     toward the line, because the near hits it drops are darker than the rest. Normalization changes the gradient's
     shape, not its existence.
2. **Per-probe persistent sampling error, reshuffled when the layout changes.**
   - Phases draw independent samples, so this error cannot enter the repeatable figure, but the eye sees it in one
     run.
   - Over 30 frames after the pixel history, the non-repeatable part √(total² − repeatable²) is about as large as
     the repeatable part, and the split does not touch it:

     | | Wall–floor | Bench foot |
     |---|---:|---:|
     | Default | 2.26 | 4.30 |
     | Mode 3, spacing 2 | 2.10 | 3.96 |
     | Mode 3, spacing 4 | 2.08 | 3.89 |

     The still camera's own 30-frame one-run total has not been scored. Part of these values is ordinary noise.
3. **Inputs that change with the view, even for a fixed layout.**
   - The filter radius and the gather's cubic are in projected pixels, so their world footprint changes as a surface
     crosses the screen.
   - The junction-distance search (`ProbeNearSurfaceSample`) works in pixels.
   - Modes 1–3 take the radius from clip depth.
   - The world cache allocates by visibility.
   - Each of these is small, and none has been tested on the slow measure.
4. **Hit shading: unlikely.** Probe hits have no camera-dependent term except through the world cache. Freezing
   the cache (test H) changed nothing on the older score.

**Fewest captures to separate these.** They are needed only if the probes stay in the band, so they run after C0:
- **C1:** `probeSpatialFilter=false probeGatherSlope=1`, which removes both noise-gated reconstruction rules. If the
  repeatable 30-frame band movement falls near the still level, item 1 carries it. The one-run total will rise with
  the noise.
- **Still floor:** the still camera's 30-frame one-run total, from the existing hold330 runs (scoring only). It
  calibrates item 2.

### Options ranked by how certainly they remove the drift

| Rank | Option | Why the band stops depending on the probe layout | Expected band movement over 10–30 frames | Cost, 1080p / 4K native | Cheapest decisive measurement |
|---|---|---|---|---|---|
| 1 | Probe-free per-pixel gather | No probes. Each pixel's estimate does not depend on the view, and a fixed-eye turn reprojects its history exactly. | Repeatable ≲ 0.5%; one-run total set by its noise | about 10–15 ms GI / not viable (84 ms measured at 4 spp) | C0 |
| 2 | **Band-only per-pixel gather** (recommended) | The same as rank 1 inside the band. The band's edge comes from a world-stable geometric classifier, not from the probes. | ≲ 0.5% inside the band; at the seam, the probes' level outside the band (0.2–0.8% per frame) | +1.2–5 ms / +5–20 ms | C0, then the band share |
| 3 | Changed direction A: normalized probes plus layout-invariant reconstruction (`probeNearField=3` + `probeStableGather`) | Removes tap churn and slot-space filtering, and flattens part of the gradient. The probes still carry the band. | unknown; each part alone gave 2.96 and 2.23, so about 2% if they add | small (switches exist) | one capture set of that combination |
| 4 | Probes four times denser in the band | Halves the interpolation, churn and slope errors | about 1.5% after the pixel history | about +1.2 / +5 ms | not worth a capture |
| 5 | Direction A as briefed | — | 2.2–2.6% after the pixel history (measured as mode 3) | +0.5–0.8 / +2.0–3.1 ms | already measured (spacing 4) |

The 4K costs fall to about 44% at DLSS/FSR Quality render scale.

Ranks 1 and 2 rest on the same mechanism. Rank 2 adds a seam, placed where the probes are already stable. It keeps
what the probes do best: few specks at turn landings, a 0.000% still floor at 4K, and native-resolution cost.

### The band-only per-pixel gather (recommended)

- **The band (world-stable).**
  - Each pixel traces short visibility rays to a fixed world radius R_b: one ray per pixel per frame, accumulated
    over 32 frames. This is direction A's share pass, reused as a classifier.
  - R_b: Lumen's 32-pixel reach (`nearFieldSpacing=4`) or a fixed 25 cm. The radius uses eye distance, not clip
    depth, so a turn does not change it.
  - Blend weight w(x) = smoothstep(0.03, 0.10, 1 − s̄(x)), where s̄ is the accumulated unblocked fraction.
  - The classifier depends on neither the probes nor a screen-space search, so the band's edge cannot drift with
    the layout. That rules out the probes' near share as the classifier, since it depends on the layout.
- **Inside the band (w > 0)**, each pixel gathers its full diffuse light, sky and bounce:
  - full-length rays shaded like probe hits: emission plus reflectance × world cache, multi-bounce;
  - temporal and spatial reservoir reuse (the existing ReSTIR GI);
  - the existing GIDenoise history and filters, restricted to band tiles by tile classification.
- **Composite:** diffuse = w · pixel + (1 − w) · probe gather, written into the gather's output before the 10-frame
  pixel history. Debug outputs 7 and 8 and the redraw scripts then score the result unchanged.
- **Turn landings and disocclusion.** A band pixel without per-pixel history starts from the probe gather, as a
  history seed weighted like four frames.
  - The landing frames are then as clean as today.
  - The probes' bias fades out over the window, near the entering screen edge.
- **Rays.**
  - To match the probes' cleanliness after the pixel history without reuse, a band pixel needs about 5–10 rays per
    frame.
    - The probes put about 32 rays × 32 frames × 4–8 effective probes ≈ 4,000–8,000 samples behind a band pixel.
    - A per-pixel estimate gets n rays × 32 frames × 25 coplanar pixels.
  - With reservoir reuse, about one ray per pixel should do. C0 measures whether it does.
- **Cost.**
  - The existing per-pixel pipeline cost about 7 ns per pixel at one sample per pixel. That figure comes from the
    full-4K baseline in [NativeGIPlan.md](../NativeGIPlan.md): trace 33.1 ms at 4 spp, ReSTIR 24.5, denoiser 26.4.
  - The band share of a full frame is not measured. It is 27.5% of the wall–floor box and 44% of the bench box; my
    estimate for the frame is 20–35%.
  - That gives +3–5 ms at 1080p and +12–20 ms at 4K native.
  - A lean band variant (one spatial neighbour without visibility rays, two à-trous passes), aiming at about 3 ns
    per pixel, gives +1.2–2.2 ms and +5–9 ms.
  - Render scale under the upscaler takes these to about 44%.
- **Keeping the seam invisible.**
  - w comes from a smooth world-space quantity and ramps over at least one probe spacing.
  - The ramp sits where the probes already move only 0.2–0.8% per frame, so the two estimates agree there.
  - Both estimates are taken for the same receiver and normal.
  - Noise texture can differ between the per-pixel band and the smooth probes. The still-band and wall-pan gates
    check it, and then the user's eye.
- **Sky and specular.**
  - Inside the band, both sky and bounce come from the per-pixel gather.
  - The per-pixel environment sources (the sun) are unchanged.
  - Rough specular stays with the probes' reflection atlas, and glossy traced reflections are unchanged. Specular is
    not part of the artifact.
- **Stages and what "done" means:**
  - **B0:** C0. No code.
  - **B1:** the classifier alone, with a debug view. Done when the band mask moves no more than the still level
    during the turn.
  - **B2:** the band gather and the composite. Done when:
    - the slow band movement after the pixel history is ≲ 0.5% in both bands (2.94 / 3.74 today);
    - still band, walk band, wall pan, camera stop and the 4K turn are no worse;
    - energy is within 2% of the default outside the band;
    - the user's eye sees no seam.
  - **B3:** cost, and only after the eye check:
    - the lean reuse settings;
    - a half-resolution classifier;
    - probe hits reused as reservoir candidates, which costs only visibility rays.
      - Risk: probes cannot sample directions toward the contact zone next to a pixel, so coverage there needs
        checking.

### Probe-free diffuse gather (compared)

- **What exists.** All of the following are live, and C0 can use them as they are:
  - **Methods:** `per-pixel`, `per-pixel-restir`, `per-pixel-cache` and `per-pixel-restir-cache` (`--gi-method`).
    They are the fallback when the world cache has zero capacity.
  - **ReSTIR GI** (`restirGI`): temporal and spatial reuse, `restirSpatialSamples` 1–4 neighbours,
    `restirSpatialVisibility` (visibility rays for the pairwise MIS weights), and specular reuse for roughness
    ≥ 0.3.
  - **The GIDenoise ReLAX-style denoiser** (`giDenoiser`: spatiotemporal, temporal, spatial or off): temporal
    accumulation, history fix, three à-trous passes and an output stabilizer.
  - **`pixelResolutionDivisor`:** 1, 2, 4 or auto. Auto keeps at least 540 GI lines.
  - **The world cache,** for multi-bounce hit shading.
  - **`referenceSamples`** is a diagnostic: a static per-pixel mean of 64–4,096 samples with no filter. It is a
    reference image, not a renderer.
- **Rays.**
  - Per-pixel defaults to 4 samples per GI texel: 2.07M rays at 1080p with auto divisor 2, 8.3M at native 1080p,
    and 2.07M at 4K with divisor 4. Spatial reuse adds one visibility ray per neighbour.
  - Screen probes today:
    - ceil(W/8) × ceil(H/8) base probes (32,400 at 1080p, 129,600 at 4K), plus half as many adaptive slots;
    - 16 rays per batch: 2 batches when mature, 3 when young, 5 when the probes serve no specular;
    - about 1.5M rays at 1080p (about 46k probes at frame 330) and 5.2M at 4K (measured,
      [RadianceCachePlan.md](RadianceCachePlan.md)).
- **Cost** (measured, other dates):
  - per-pixel at full 4K: 84 ms of GI (2026-11-15, 4 spp);
  - 960 × 540 GI at 4K output: 15.3 ms frame with one bounce, 18.6 ms with the cache (2026-11-18);
  - screen probes today: 19.7–20.5 ms per frame at 4K holding still.
  - Scaled to native 1080p, per-pixel would be about 10–15 ms of GI at one sample per pixel.
- **Behaviour against what the probes do well** (2026-11-18 harness at 960 × 540 GI, before the probe path's later
  work):

  | Measure | Per-pixel ReSTIR | Per-pixel ReSTIR + cache | Screen probes (then) |
  |---|---:|---:|---:|
  | Static flicker | 0.0167 | 0.0224 | 0.0364 |
  | Slow pan | 0.145 | 0.229 | 0.580 |
  | Fast pan | 0.203 | 0.449 | 0.605 |
  | Moving sparks | 9.0 | 11.6 | 0.9 |

  - Today's probes reach a 0.000% noisy still floor at 4K, which per-pixel GI at one sample per pixel has not shown.
  - A walk restarts per-pixel histories at disocclusions.
  - Specks at turn landings are the main expected regression: 10× the probes' moving sparks.
  - Exact hit shading follows a light change on the next frame; with the cache, recovery was 2.3–4.1× slower.
- **Verdict.**
  - It is the most certain fix for the drift.
  - It gives up the probes' landing and still-camera quality, and it cannot run at native 4K.
  - At reduced GI resolution it loses the native-resolution detail that the native GI plan was built for.

### Fit with the upscaler phase and capability-based selection

- **Render scale.** Every option's per-pixel cost scales with render pixels. At DLSS/FSR Quality (2560 × 1440 for 4K)
  it is 44% of native, and the probes' cost scales too ([UpscalerPlan.md](../UpscalerPlan.md), decision 6 keeps
  probes 8 render pixels apart).
- **Ray Reconstruction (U7)** is built for noisy per-pixel GI and could denoise the band or a probe-free signal on
  NVIDIA. It cannot be the only denoiser: the capability rule needs every GPU to work, so GIDenoise stays.
- **Jitter (U3)** is a shared risk. Per-pixel histories assume exact reuse on a still camera, as the pixel history
  does.
- **Capability, never vendor.**
  - Band and share rays need hardware ray queries or an RT pipeline. They are selected by those capabilities, as
    the optimal preset already decides.
  - The Compute tier keeps probes everywhere: per-pixel distance-field rays are too slow there.
  - Direction A has the same limit.

### Measurements, in order

1. **C0, which decides the recommendation.**
   - Run `--gi-method=per-pixel-restir-cache --gi-pixel-resolution-divisor=1` at 1080p on the turn330 and hold330
     paths, five phases, with debug 7/2 and 8/2.
   - Score the repeatable and one-run band movement over 1 and 30 frames.
   - The optimal preset selects screen probes, so `--gi-method` must be given explicitly. Energy differs between
     methods and is not scored here.
   - **Confirms the recommendation:** a repeatable 30-frame band movement after the denoiser of ≲ 0.5% in both
     bands, with a one-run total no worse than the probes' 3.71 / 5.70.
   - **Kills it:** ≳ 1.5%. Then per-pixel estimation is not enough on its own, and C1 comes next.
2. **Band share (no capture):** the share of the full 1080p frame inside the `nearFieldSpacing=4` near-share mask,
   from the existing `diag-share*` maps. It fixes the cost estimate.
3. **C1 and the still floor,** only if the probes stay in the band.
4. **Optional:** rank 3 (`probeNearField=3` + `probeStableGather`), if rank 2's cost is unacceptable.

### Recommendation

- **Rank 2, the band-only per-pixel gather, gated by C0.**
  - **Evidence:** the drift lives in the band (excess +2.4 / +4.2 inside against +0.4 / +0.7 outside). It follows the
    probe layout, and no layout change tried so far has removed it. Per-pixel estimation has no layout.
  - **First measurement:** C0.
- **Not direction A as briefed.** The spacing-4 run killed it: 13% less movement, where reaching the target needs 80%
  less or more.
- **Not the changed direction A as the main route.** It keeps the probes in the band, and both of its parts were
  already measured short of the target (2.23 and 2.96). It stays as the fallback if rank 2's cost is unacceptable.
- **Not probe-free everywhere.** It is equally certain for the drift, but it loses the probes' landing and
  still-camera quality and is not affordable at native 4K. It becomes a candidate again only if the upscaler's
  render scale and Ray Reconstruction change those numbers.

### Direction A as first designed (superseded, kept for the record)

- **Probes:** mode 3's normalized far field, plus normalized near light in a 14th lighting vector (stride 13 → 14,
  about +12 MB at 4K).
- **Per pixel:**
  - one visibility-only cosine ray per pixel per frame within R, blue-noise directions, R from the eye distance;
  - a 3 × 3 coplanar mean and a 32-frame reprojected history.
- **Gather:** sky = s · F̂_sky; bounce = s · F̂_bounce + (1 − s) · N̂, with ratio-of-sums weights.
- **Settings:** modes 4 (split) and 5 (split without near light).
- **Cost:** +0.5–0.8 ms at 1080p and +2.0–3.1 ms at 4K. These rest on measured 4K rates: `ScreenProbeTraceHits`
  about 0.23 ns per ray, `ScreenProbeShadeHits` about 0.49 ns per shaded hit.
- **Files:**
  - C++: `ScreenProbeGI.h` (shared header), `VoxelGIRenderer.h/.cpp`, `ScreenProbeGI.h/.cpp` (renderer),
    `ShaderProgram.cpp`, the settings tests;
  - shaders: `screen_probe.glsl`, `screen_probe_integrate.glsl`, `screen_probe_filter.glsl`,
    `screen_probe_gather.glsl`, `screen_probe_history.glsl`, and two new passes.
- Its per-pixel share pass survives as the band classifier of rank 2.

## Data

- Near-field runs: `build/sra-near` (`sd-p*` five-phase stop and hold, `sd-m*`/`set-m*` stage 1 modes, `fl-*` still
  band, `diag-share*` near-share maps, `near-share-set.png`, `diag-share.png`; scripts `stage0.py`, `blocks.py`,
  `lateblocks.py`, `stage1.py`, `run_stage1.sh`). Carrier checks: `t-{on,off}-p*` turns, `s-{on,off}-p*` settled
  views, `q1`–`q7` gather diagnostics, `q3-p21`; scripts `checks.py filter|placement [on|off]`, `run_checks.sh`.
  Candidates: `ctl-*`/`ctlB-*` no-turn controls, `base-on-*`, `tb-off-*`, `tA-*`, `tR-*`, `tB-*` (also `tb-on-*`,
  the same folder), `tAB-*`, `tRB-*`, `sB-on-*`, diagnostics `qA*`, `qR*`, `qS*`; scripts `cand.py`, `run_abc*.sh`;
  per-change patches in `patches/`. Redraw measure: scripts `redraw_verify.py` (capture, hold, score, diag),
  `redraw_step_by_switch.py`, `redraw_surface_drift.py`, `redraw_surface_drift2.py`, `redraw_by_age.py`,
  `redraw_known_field.py`, `redraw_layout_course.py`; build log `validation/build-redraw-diagnostics.log`. Tap-set
  builds: logs `validation/build-redraw-round3.log`, `validation/build-redraw-round4.log`; SPIR-V and ZenApp hashes
  `validation/redraw-round3-spv.sha256`, `validation/redraw-round4-spv.sha256`.
- Worktree harness and runs: `.claude/worktrees/probe-jitter-plan-afa640/build/sra` (prefixes `st-`, `an-`, `ga-`,
  `gs-`, `ta-`, `tb-`, `tc-`, `td-`, `te-`, `tf-`, `tg-`, `th-`, `ph-`, `age-`, `e1`–`e10`).
- Turn tests: `.claude/worktrees/probe-jitter-plan-afa640/build/turn/{s0,e7}`.
- Main harness and runs: `build/sra-jitter`, including the user's `junction-check-20261202-114259` baseline.
- Eye-check sheet: `.claude/worktrees/probe-jitter-plan-afa640/build/sra/eye-check-main.png`.
- Slide map: `.claude/worktrees/probe-jitter-plan-afa640/build/sra/step2-slide-map.png`.

**Next plan (2026-12-02):** the user chose a probe-free per-pixel diffuse gather for the hardware RT tier; see
[ProbeFreeGatherPlan.md](ProbeFreeGatherPlan.md). Direction A and the junction-only hybrid are not pursued further.
