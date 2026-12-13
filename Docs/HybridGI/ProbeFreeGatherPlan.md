# Probe-free diffuse gather for the hardware RT tier (plan, 2026-12-02)

**Implementation status.** The release baseline was rebuilt with the existing round-5 edits. K1–K7 are implemented
behind `pixel-gather`. The visual acceptance decision belongs to the user at [stage E](#e-the-users-eye-check).
The optimal RT preset continues to select screen probes until that decision.

**Two acceptance issues remain open.** The user saw warm blocks appear and fade while turning in
ZenEditor at half GI resolution. On 2026-12-03 a half-resolution replay traced the squares on flat brick
to the young-receiver world-cache seed; the seed bound removes them, and the user confirmed that. The
flashes the user still saw in many places were mostly single-pixel sun glints on shadowed glossy stone.
The material added the unoccluded environment for every escaped reflection ray, so the sun leaked into
shadow. [Traced specular sky](#specular-sun-glints-on-shadowed-stone-corrected-awaiting-eye-check)
corrects this and waits for the user's eye check. Small flashes on trim and lanterns remain. A
full-resolution 4K ZenApp run also hung as the world-cache budget fell to zero. See the
[4K fallback hang](#4k-zero-capacity-fallback-hang-open) and the
[camera-turn flashes](#bright-blocks-during-camera-rotation-g3-open). The [diagnosis by GI method](#camera-motion-artifacts-by-gi-method)
explains what the captures establish about the drifting junction edges and the fading bright blocks.

The [implemented settings](GIConfiguration.md#pixel-gather) list the initial sampling and denoising values.
Two shared shader changes affect binaries used by screen probes. Placement declares its churn-counter writes
as write-only so the render graph can initialize the buffer on the first frame. World-cache fill can accumulate
a shading normal when the gather allocates its fourteenth record. Screen probes use the existing twelve records.

## Plan progress

| Stage | Status | Result or remaining work |
|---|---|---|
| P · Baseline | Complete | Rebuilt the working tree with the round-5 edits and checked both RT methods at 1080p. |
| K1–K7 · Implementation | Implemented | Pixel gather is selectable. The bundle includes sample and reservoir limits, young-receiver sampling and seeding, secondary specular, temporal and spatial denoising, and reflection reprojection. |
| Code verification | Completed for the bundle | Release and debug builds, shader validation and the suites listed below passed. The optional asset suite has the pre-existing Compute discrepancy described below. |
| E · User eye check | Failed G3; squares pass; glint fix awaiting check | The user saw bright blocks appear during camera rotation and fade afterward. Half-resolution GI and quick turns in a maximized ZenEditor are the reproduction conditions. On 2026-12-03 the user confirmed the squares on flat brick are gone in the current tree; flashes still appear in many places. The traced specular sky that addresses those flashes needs the next eye check. |
| M · Diagnose and correct | Squares and sun glints corrected; trim flashes and hang open | The world-cache seed bound, first checked at full resolution, also removes the flat-brick squares at half resolution (2026-12-03 replay). Most remaining flashes were sun glints from the material's unoccluded environment term; `tracedSpecularSky` cut the replay's frame-to-frame pops from 1,411 to 348 (screen probes 293). Half-resolution captures traced the remaining trim flashes to fresh and temporally reused near-lantern samples. Neither sampling experiment was adopted. The 4K fallback hang prevents a 4K result. See [known issues](#known-issues-in-the-pixel-gather-implementation). |
| D · RT default switch | Pending | The optimal RT preset still selects screen probes. Switching it requires a passing eye check and a passing capture gate for the reported defect. |
| Optional cleanup | Done in the working tree (2026-12-03), uncommitted | The user paused the flash work for it. See [cleanup status](#cleanup-status-2026-12-03). |

**Verification on the RTX 5080.** Release and debug builds passed. `spirv-val` accepted all 202 new or changed
SPIR-V modules. Separate log-only ZenApp launches with required Vulkan validation confirmed a 1920 × 1080
framebuffer and GI extent for both RT-pipeline methods, with no validation errors or render-graph warnings.
The render-core, common, runtime launch, Vulkan RHI and editor rendering suites passed, along with the native
pass-list, world-cache, ReSTIR and denoiser cases (872 tests in total). The subpixel glossy-history regression
passed in all four submission modes.
The optional asset suite has one existing Compute failure in each execution mode. Under the tracked
`papermill.ktx` lighting fixture, the standalone and atlas-packed alpha scene differed in 1,420 channels by up
to 3 byte levels against a limit of 2. The pre-change renderer reproduced both results with all 839 baseline
shader hashes verified. Repeating the same standalone package was byte-exact.

**Roles.**
- This session writes the code.
- The parent session reviews the code, the build, the tests and the validation log.
- The user eye-checks the result.
- The parent session measures only after the user's eye check reports a problem, and then only for that problem.

## Working rule

The user's words: "Do not capture or dump any data while building this plan. Finish code first and I will do an eye
check, if problem exists, then capture."

**Not allowed while the code is being written:**
- any ZenApp launch with capture arguments (`--capture`, `--capture-frames`, `--capture-start`, `--capture-linear`);
- debug-view or buffer dumps, and capture metadata files (`--hybrid-ray-counts`, `--hybrid-hit-stream`,
  `--pipeline-statistics`);
- the harness in `build/sra-near`, `tools/gi_turn_noise.py` and every other capture or scoring tool;
- ground-truth or reference renders (`--ground-truth`, `referenceSamples`);
- Nsight, `Tools/profile_hybrid_gi.py` and `--profile` traces.

**Allowed (our reading; the user can overrule it):**
- the build through `tools/check_common.build`, and `spirv-val` on the compiled shaders;
- comparing the SPIR-V files' hashes before and after a change, to show that the default method's shaders are
  unchanged. These are build outputs, not captured data.
- the existing unit, settings and launch tests, run with the dump switches unset:
  - with `ZEN_EDITOR_SPATIAL_GI_DIR`, `ZEN_EDITOR_SPATIAL_RAY_DIR`, `ZEN_EDITOR_GI_SWITCH_CSV` and the
    `ZEN_FIELD_LANTERN_*` paths unset, the tests that read them write no images or data;
  - `DistanceFieldProfiling.inl` and `SceneUploadBenchmark.cpp` are profiling and benchmark code and are left out;
  - asset tests that write temporary scene files write no GI data and stay in;
- one launch per build with `--validation=required` and no capture arguments, of which only the log is read. Close
  RTSS first: its hook causes present hazards in native runs.

## Goal, scope and premise

**Goal, in priority order:**
1. Remove the soft shading that drifts along concave junctions while the camera turns
   ([GIConfiguration.md](GIConfiguration.md#screen-probe-junction-drift-investigated-2026-12-02)).
2. Do it without screen probes on devices with a usable ray-tracing pipeline: rays from pixels, reuse across pixels
   and frames, and a denoiser.
3. Keep artifacts near zero everywhere: flicker, drift, blotches, specks, pops, bias and leaks. Noise is acceptable,
   because the denoiser removes it ([Acceptance](#acceptance-the-yardstick-for-a-capture-round)).

**Scope.**
- Devices with a usable ray-tracing pipeline (RTX 5080 class first).
- Ray-query-only and Compute devices keep exactly their current methods and defaults. They are not touched and not
  measured, and neither is the per-pixel fallback used when the world cache has zero capacity.
- GI resolution stays the user's choice (`pixelResolutionDivisor`), as for the other GI methods.
- The upscaler belongs to other sessions.
- The cleanup to two GI methods is separate from this plan ([appendix](#cleanup-to-two-gi-methods-not-part-of-this-plan)).

**Why try per-pixel sampling.** A camera turn changes which screen probes contribute to a junction pixel.
Tracing from the receiver removes that source of variation. At a fixed eye, the same diffuse surface point
should retain the same lighting through a turn. Finite ray counts, half-resolution reconstruction and
resampling the history can still change its displayed value. The slower junction drift remains unexplained.

**What the working rule costs.**
- This premise is tested first by the user's eye, not by a measurement.
- If it is wrong, that is found after the code is written, not before. The brute-force check that would have tested
  it first ([M1](#m-captures-only-for-a-problem-the-eye-check-found)) is now a diagnostic, used on demand.
- **Optional first look at no cost.** The probe-free method's base already exists and can be selected. Before any
  code, the user can look at it as it is today, interactively and without capturing ([E](#e-the-users-eye-check)).
  It will be noisier and will sparkle more than the finished method. The question is only whether the junction
  shading still slides during a turn.

## Camera-motion artifacts by GI method

### Screen probes — drifting pixels along junction edges

At a wall–floor junction or bench foot, the probes on the receiver's plane lie mostly on one side of the
edge. Moving the camera changes which probe anchors project into the gather and how heavily each counts.
Where lighting changes sharply across that footprint, reweighting even long-lived probes moves the shading
along the edge. In the wall–floor capture, 92% of band pixels used only probe histories at least 400 frames
old. Those pixels carried 78% of the repeatable frame-to-frame change. [Age and motion measurements](GIConfiguration.md#screen-probe-junction-drift-investigated-2026-12-02)
· [Gather weights](../../ZenRender/Shaders/VoxelGI/screen_probe_gather.glsl)

Stabilizing anchor placement and filtering, removing duplicate taps and ramping in new anchors cut the
repeatable **one-frame** change from 4.56% to 1.09% at the wall–floor joint and from 3.18% to 0.30% at
the bench foot. Yet over a **30-frame turn**, wall–floor drift after pixel history changed only from
3.10% to 2.96%, and the user still saw it. The leading remaining suspects are the filter's noise-dependent
edge weights and the gather's slope estimate on that one-sided footprint. Persistent sampling error in
individual probes can add visible drift as their weights change. A distinguishing check would hold each
anchor's irradiance fixed and compare the same surface points over 30 frames with each weighting rule
enabled separately. [Measurements and removed candidates](GIConfiguration.md#screen-probe-junction-drift-investigated-2026-12-02)

### Pixel gather — warm blocks that appear during a turn and fade

The half-resolution captures explain several **trim flashes**. A diffuse ray occasionally hits a small
piece of lantern glass lit strongly by a nearby point light. The sky-guided sampler rarely selects that
surface. A bright hit can dominate a texel's fresh estimate, as it did at frame 108, or temporal ReSTIR
can carry a previous hit into a dim receiver, as it did at frames 18 and 25. At frame 25, spatial reuse
actually lowered the patch mean. Half-resolution reconstruction can spread a bright estimate across
several display pixels, and its contribution can fade as subsequent frames replace it.
[Per-pass measurements](#bright-blocks-during-camera-rotation-g3-open) · [Ray sampling](../../ZenRender/Shaders/VoxelGI/hybrid_trace.glsl)
· [Reservoir reuse](../../ZenRender/Shaders/VoxelGI/restir_reuse.glsl)

The **larger squares on flat brick** came from the young-receiver world-cache seed. Receivers younger
than four frames mix their bounce with their cache cell's indirect estimate, and every receiver in a cell
gets the same value. A cell whose short-window estimate holds a rare bright path, for example one that
hit lantern glass, paints its whole footprint. The square keeps the cell's straight edges and fades over
the 60-frame window. The seed bound limits the prior to the range of the receiver's 3 × 3 current-frame
bounce. A full-resolution wall capture reduced the square's peak warm excess from 24.5 to 3.6 display
levels.

On 2026-12-03 the half-resolution fast sweep (960 × 540 GI, maximized editor, 3.4375° per frame) ran
three ways: with the seed before the bound, with the current tree, and with the seed off. Each moving
frame was compared with a held frame at the identical camera matrix, over eight pairs from the warm
sweeps. A window counts when its 16 × 16 display-pixel luminance and red-minus-blue excess both exceed
6 levels.

| Half-resolution sweep | Windows above 6 levels | Peak warm excess |
|---|---:|---:|
| Seed before the bound | 8,873 | 34.9 |
| Current tree (bounded seed) | 977 | 8.3 |
| Seed off | 2,386 | 9.5 |

With the old seed the replay shows warm patches with straight cell edges on flat brick, like the user's
screenshot. In the current tree they are gone, and the moving frames match the held frames at those
points. The remaining windows are the trim and edge flashes described above, which also appear with
the seed off. Averaged over the screen, revealed areas in the current tree are within about 1–4% of
the settled image, by history age. The user's eye check of the current build decides whether the
reported blocks are gone. [Half-resolution comparison](../../build/checks/probe-free/editor-stages/seed-squares-half-res.png)
· [Counts](../../build/checks/probe-free/editor-stages/seed-squares-half-res.json)
· [Full-resolution seed comparison](../../build/checks/probe-free/editor-doorway-final/comparison.json)
· [Receiver seed](../../ZenRender/Shaders/VoxelGI/gi_denoise_temporal.glsl)

## Why not direction A or a junction-only hybrid

- **Direction A (distance split): measured short.** Dividing the probes' far field by its share
  (`probeNearField=3`) cut the slow band movement after the pixel history only from 2.94% to 2.23% at
  `nearFieldSpacing=2`, and to 2.56% at 4 (wall–floor; the bench foot went from 3.74% to 2.89% and 3.17%). The
  probes still carry a layout-dependent field once the near part is divided out, and a wider radius does not help.
- **Junction-only hybrid:** probes everywhere, and a per-pixel gather in a band around junctions.
  - It needs the same per-pixel machinery as a full gather, plus a band classifier and a seam.
  - Its band is 27.5–44% of the pixels in the two test boxes, so it saves only part of the per-pixel cost.
  - It keeps all of the probe path's complexity.
  - The user chose the probe-free version.

## Stages

The order follows the working rule:
1. **P:** make the build consistent (no captures).
2. **K1–K7:** code, written without measurements.
3. **Code finished:** the parent session reviews the code, the build, the tests and the validation log.
4. **E:** the user's eye check.
5. **M:** captures, only for a problem the eye check found; then a fix and another eye check.
6. **D:** the default switch, after the eye check passes.

### P. Make the build consistent (no captures)

- **The executable and the shaders are out of step.**
  - The working tree's source holds the previous session's round-5 edits. They were never built into `ZenApp.exe`
    (sha256 starting `26f29db1`, built 19:29).
  - A shader build at 20:21 on 2026-12-02 made the round-5 SPIR-V of `screen_probe_place`, `screen_probe_filter`
    and `screen_probe_filter_vertical` live.
  - Before anything else the tree must be made consistent, by the user's choice of either:
    - a full build with `tools/check_common.build`; or
    - reverse-applying `build/sra-near/patches/round5-unbuilt.patch` and rebuilding the shaders.
  - Then one `--validation=required` launch per GI method used, log only.
- **All captures were deleted** at the user's request at 21:31 (`build/cleanup-gi-captures-20261202-213138.csv`).
  - Deleted: every frame dump, capture image, Nsight trace and raw render dump outside the ground-truth folders, in
    `build/` and in both worktree builds.
  - Every probe baseline in this plan now exists only as numbers. A capture round (M) re-measures the baseline of the
    one measure it needs, on the same build.
  - Kept: the harness scripts, their mask inputs (`build/sra-near/diag-share4`, `t-on-p0`,
    `checks/light3-approach-20261201/fast-base-*`), the setups and the ground truth.
- **When captures do happen** (M only), one capture job runs at a time.
  - Two ZenApp launches at once resize the world cache, which is sized from free VRAM, and invalidate both runs.
  - `redraw_verify.py` and `redraw_dense.py` refuse to compare runs whose `worldCacheCapacity` differs.

### K. Code stages (no measurements)

**Why this scope.** It comes from evidence already on record:
- **2026-11-18:** per-pixel ReSTIR against probes.
  - Moving sparks 9.0 (11.6 with the cache) against the probes' 0.9.
  - Noisier motion with the world cache, from cells that enter the view and restart short histories.
  - Light recovery 2.3–4.1× slower with the cache.
  - The world-cache seed experiment and its untried next steps ([GIConfiguration.md](GIConfiguration.md)).
- **The probe path's spark and turn-recovery work:**
  - sun light split out of the history;
  - bounds on young estimates;
  - a clamp that keeps energy;
  - warm-up bias from clamping to raw neighbours.
- **Lumen-style histories:**
  - a window that shortens on an observed change makes noise jump and flicker, so windows stay constant;
  - low flicker comes first, even if fades take seconds.
- **Lumen's ReSTIR gather:** a per-ray intensity limit (`MaxRayIntensity`), temporal and spatial resampling, then a
  temporal and a bilateral filter.
- **RTXGI's ReLAX:** 60 accumulated frames, a 4-frame history fix and an anti-firefly option.

The stages are in priority order of the artifact classes in [Acceptance](#acceptance-the-yardstick-for-a-capture-round).
- **Every item is behind its own setting.** Its default is today's per-pixel behaviour, so the zero-capacity fallback
  and the other per-pixel methods do not change.
- **One method value** (K1) turns the probe-free configuration on as a bundle.

**K1. One switch.**
- A new `GIMethod` value (working name `pixel-gather`; `--gi-method`, `voxel_gi_method`, and the runtime overlay's
  Method list) selects the probe-free configuration as a bundle:
  - per-pixel ReSTIR with world-cache hit shading;
  - the RT pipeline and shadow reuse;
  - spatial visibility on;
  - K2–K7 at their bundle values.
- On a device without a usable RT pipeline it resolves exactly as `per-pixel-restir-cache` does today.
- The optimal preset is unchanged.
- Settings, launch and pass-list tests cover the new value. The capture metadata names it, for later capture rounds.

**K2. Specks that survive the denoiser (G3, the main risk).**
- **A per-sample radiance limit** at trace and shade time, for diffuse and reflection samples (Lumen's
  `MaxRayIntensity`).
  - It is relative to the world cache's estimate at the hit, so a real bright light is not cut.
  - An absolute ceiling is the fallback setting.
- **A cap on a reservoir's contribution weight,** so spatial reuse cannot spread one bright sample into a bright
  patch.
- **More rays on young receivers.** `youngReceiverSamples` today doubles the diffuse samples below four accepted
  frames; the count and the age threshold become settings.
- **Anti-firefly** stays on. The spark lesson applies: clamping toward raw neighbours biases warm-up, so the bound
  uses the history-fixed neighbourhood.

**K3. Revealed receivers and walk arrival (G3, G2, G5).** Seed receivers without history from the world cache, as
GIConfiguration.md proposed after the first seed experiment:
- weighted by cell maturity and by normal agreement;
- blended into young histories (age under 4), not only into missing ones.

**K4. Blotches and slow wandering (G2).** Denoiser settings, with the bundle values taken from the Lumen-histories
rules:
- a constant temporal window, with data-driven anti-lag off or bounded in the bundle;
- the diffuse window: 32 today, 60 as in ReLAX;
- the history-fix length;
- à-trous pass count and edge-stopping strength, so leftover noise is not spread into patches;
- the diffuse temporal M cap (4 today).

**K5. Pops on stop and start (G4).**
- A still camera switches the denoiser to exact reuse (`unchangedReceivers`), and a moving one to bicubic
  reprojection.
- Check in the code that the switch does not change the estimate: the same weights, history length and clamp on
  both sides. If it does, add a setting that keeps them continuous.

**K6. Reflections (assumption 1).** The per-pixel reflection signal serves every roughness. K2's limit and weight cap
apply to it too; the reflection M cap of 20 is reviewed for the same patch risk.

**K7. Bias and leaks (G5).** No new code is expected: the same world-cache transport as probes, spatial reuse with
visibility, and footprint receivers for divisors above 1. The parent's code review checks each of these in the
bundle.

**Code finished** means all of:
- `tools/check_common.build` builds release and debug, and `spirv-val` passes on every changed shader;
- the tests pass: `RenderCoreTest` (including `VoxelGIRuntimeSettings.*`), `CommonTest` (including
  `HybridGIPassListTests`, `HybridDenoiseIntegrationTests` and the ReSTIR tests), `RuntimeLaunchTest`, the editor
  rendering tests and `VulkanRHITest`, with the dump switches unset;
- one `--validation=required` launch each of `pixel-gather` and of the default method is clean, log only;
- `pixel-gather` is selected by one switch on devices with a usable RT pipeline;
- **the default is unchanged:**
  - the optimal preset still selects screen probes (settings test);
  - the default method's pass list is unchanged (pass-list tests);
  - every `.spv` the default method uses is byte-identical to the pre-change build. If a shared include had to
    change, the parent session reviews that shader diff instead.

### E. The user's eye check

The eye check is the primary gate. It needs no capture arguments, and the user can stop it at any time.

**Launch** (windowed 1080p; fullscreen 3840 × 2160 for the 4K check; close RTSS first):

```powershell
build/x64-windows-msvc-release/bin/ZenApp.exe --setup=build/checks/pass-fusion-20261129/A1/setup.zenrender --width=1920 --height=1080 --windowed --gi-method=pixel-gather
```

- **Today's probes:** the same command without `--gi-method` (the optimal preset).
- **Before K1 exists** (the optional first look): `--gi-method=per-pixel-restir-cache --gi-pixel-resolution-divisor=1`.
- **Compare in one launch.** Press F1, expand **GI settings** and use **Method** to switch between screen probes
  and **Pixel gather**. A switch resets GI history, so wait a few seconds before judging.
- **Scripted motion.** Add `--fixed-step --camera-path=Docs/HybridGI/ProbeFreeEyeCheck/turn-10.json`.
  The [eye-check inputs](ProbeFreeEyeCheck/) also include `turn-45.json`, `stop.json`, `walk.json`, `pan.json`,
  `pan-stop-go.json` and `turn-180.json`. For the junction turns, stop and walk, add
  `--light-path=Docs/HybridGI/ProbeFreeEyeCheck/light-3-on.json` to use the lantern intensity from the reproduction.
  For the stepped lantern, use `stop.json` with
  `--light-path=Docs/HybridGI/ProbeFreeEyeCheck/light-3-step.json`. Use the junction reproduction setup above for
  these scene-specific paths. Both junction turns start at frame 300, and the 180° turn takes six frames.
- **Free navigation** works as in any ZenApp run.
- **Divisor:** the user may set `--gi-pixel-resolution-divisor` to 1, 2 or 4 to judge each.

**Checklist**, each item with the artifact class it checks:

| Look at | What would be a problem | Class |
|---|---|---|
| Wall–floor line and bench foot during a fixed-eye turn (±10° and ±45°) | Soft shading sliding along the junction, or redrawn from frame to frame | G1 |
| The first frames after the turn stops, and when it starts | A jump in shading | G4 |
| A still camera for 30–60 s | Patches that wander or breathe. Fine grain that does not move as patches is noise and acceptable. | G2 (grain: noise) |
| A walk toward the bench and the lantern | Areas arriving too dark or too bright and fading slowly. Grain on newly revealed surfaces that clears is acceptable. | G2, G5 |
| A continuous and a stop-go pan along a lit wall | Blotches, bright flicker | G2, G3 |
| A light change (light 3 stepped, or analytic lights toggled in the overlay) | A slower response than the probes, or light through walls | light response, G5 |
| A fast 180° turn at 4K fullscreen | Bright specks or sparkles that survive the first frames | G3 |
| The settled image against today's probes | Overall brightness or contact shading clearly different; glow at thin walls | G5 |
| Glossy floors and marble | Sparkle or crawling in reflections | G3 (assumption 1) |

**Outcome:**
- If nothing is a problem, D follows.
- Otherwise the user names the problem and where it showed, and M measures that one thing.

### M. Captures, only for a problem the eye check found

- **One problem, one gate.** Each problem the user names maps to its gate in
  [Acceptance](#acceptance-the-yardstick-for-a-capture-round). Only that measure is captured, for `pixel-gather`
  and for the probe baseline on the same build, one capture job at a time.
- **Then a fix** (code, behind a setting), the code-finished checks, and another eye check.
- **Diagnostics available on demand** (the former S1–S3):
  - **M1, brute force:** is the premise wrong? Use it if the eye check sees junction drift.
    - Run `--gi-method=per-pixel-cache` with `referenceSamples=64` (or 256) and `referenceTileStride=1` at 1080p,
      on the turn330 and hold330 paths, five phases, debug 7/2.
    - The reference restarts on every camera change, so each turn frame is a fresh 64-ray-per-pixel gather with no
      reuse and no denoiser: about 160 rays per pixel and 0.3–0.5 s a frame.
    - **Premise holds:** G1 at the still level (≤ still + 0.3 points).
    - **Premise fails:** ≳ 1%. Then the drift is not probe layout; look at the world cache next. Its cells are
      updated from on-screen tiles, so its contents follow the view.
  - **M2, reuse or denoiser:** if junction drift appears in `pixel-gather` but not in M1, split it with
    `--gi-restir-spatial=false` and `--gi-denoiser=temporal` at divisor 1 (7/2 and 8/2).
  - **M3, resolution:** if a problem appears only at a divisor above 1 or only at 4K, measure the same gate at
    divisors 1, 2 and 4.

### D. Default switch

- After the eye check passes, and after any M round has passed its gate, the optimal preset selects `pixel-gather`
  on devices with a usable RT pipeline. This is capability-based, as the preset already decides.
- Every other tier keeps its current choice.
- The code-finished checks run again, this time expecting the default pass list to change on RT-pipeline devices
  only.

**Upscaler:** other sessions own it ([UpscalerPlan.md](../UpscalerPlan.md)). From this gather they need:
- GI at render resolution times the divisor;
- histories that accept jittered sub-pixel reprojection (U3);
- the noisy-signal-plus-guides interface in [Denoiser](#denoiser), for Ray Reconstruction (U7).

**Cleanup to two GI methods:** outside this plan's scope; done in the working tree on 2026-12-03
([appendix](#cleanup-to-two-gi-methods-not-part-of-this-plan)).

## Acceptance: the yardstick for a capture round

The primary gate is the user's eye check. The classes and thresholds below are used only when a capture round (M) is
triggered. They then decide whether the problem the user saw is fixed, and whether a fix broke another gate.

The user's rule: noise is acceptable, because a denoiser can remove it. Flicker, drifting pixels and other artifacts
are flaws in the GI implementation. They must be nearly zero, hard to notice.

**So:**
- **A result may be noisier than the probes before the denoiser and still pass.**
- **Anything that still flickers, drifts or sparkles after the denoiser fails.**

### The two classes

**Artifacts (gated).** Each must be at or near the still-camera value of the same measure, taken with the same method
and setup:
- **G1, surface drift:** shading that moves on the surface in a way that repeats across sampling phases.
  - Measured over 1, 10 and 30 frames of the fixed-eye turn with `redraw_verify.py` and `redraw_dense.py`: the
    covariance between disjoint phase sets on 7 × 7 box means.
  - On the raw trace (debug 7/2) and on the denoised output (8/2).
  - In the wall–floor and bench junction bands, and in the rest of each box.
- **G2, single-run low-frequency change after the denoiser:** blotches and slow wandering.
  - In one run (the eye sees one run), on the denoised output, at 7 × 7-box scale or coarser.
  - Measures: the redraw scripts' one-run figure on 8/2, the still-band drift (`bandflicker.py`) and the wall-pan
    blotch (`wallpan.py`).
- **G3, bright specks and fireflies that survive the denoiser:** the 4K turn tool's bright-speck count and the wall-pan
  bright flicker.
- **G4, pops:** the change on the first frame after the camera stops or starts, against the same frame of a camera
  that never moved.
- **G5, energy bias and light leaks:**
  - the settled still image against the in-engine per-pixel reference (`referenceSamples=1024`, the same world-cache
    transport);
  - no 7 × 7 region brighter than the reference beyond the limit, a leak, or darker beyond it, an over-occlusion.

**Noise (reported, not gated on its own):**
- **N1, before the denoiser:** fine-grained per-pixel variation that is random across sampling phases. Per-pixel RMS
  of the raw trace about its five-phase mean, on the still camera.
- **N2, after the denoiser:** what is left of it at pixel scale. The per-pixel RMS of the denoised output minus its
  own 7 × 7 box mean, between two phases on the still camera. Anything at 7 × 7 scale or coarser counts under G2.

**Also gated:** light-change response time (the light-3 step harness) no slower than the probes.

### Measures that mix the two classes and need splitting

The engine needs no change for this; the scripts do, and only when a capture round needs that measure.
- **One-run totals in `redraw_verify.py` and `redraw_dense.py`** include repeatable drift and random change.
  - On the raw trace the random part is noise (N1).
  - On the denoised output at 7 × 7 scale it is G2.
  - Report repeatable, random √(total² − repeatable²) and total separately.
- **`bandflicker.py`** counts 7 × 7 means that move more than 5% over 64 frames. Per-pixel noise that survives the
  7 × 7 average adds to that count.
  - Add a 15 × 15 variant: the part that remains at the wider scale is blotch (G2); the part that disappears is
    fine noise (N2).
  - Run two phases to see how much of it repeats.
- **`tools/gi_turn_noise.py`** "% noisy" (pixels more than N levels off the settled image) mixes per-pixel noise,
  blotches and specks.
  - Add a low-pass version (15 × 15 box means at 4K) as the G2 figure.
  - Keep the per-pixel percentage as noise (N2) and the speck count as G3.
- **`gi_quick_gates.py`** "static flicker" and "pan" (pixels above 4/255 against their own reference) mix both
  classes. They are history only and not used here.

### Proposed thresholds

The parent session and the user may change these. The probe values are from earlier builds. A capture round
re-measures the probe value of its measure on the same build.

| Gate | Measure | Today's probes (recorded) | Still camera | Proposed pass |
|---|---|---|---|---|
| G1 | Repeatable band movement, 1 frame, raw (7/2) | 4.56 / 3.18% | 0.18 / 0.12% | ≤ still + 0.3 points |
| G1 | Same, 10 and 30 frames, raw and denoised | 30 frames after history: 2.94 / 3.74% | measured with the same method (hold330) | ≤ still + 0.3 points and ≤ 0.5% |
| G1 | Same, outside the bands | 0.2–0.8% per frame | measured | ≤ still + 0.2 points |
| G2 | One-run random part at 7 × 7, 30 frames, denoised | √(3.71² − 2.94²) = 2.26 / 4.30% | measured with the same method | ≤ still + 0.5 points |
| G2 | Still-band drift, 7 × 7 means moving > 5% over 64 frames | 10.7–13.6% | — | ≤ 5%; target ≤ 2% at 15 × 15 |
| G2 | Wall-pan blotch, continuous / stop-go | 0.487 / 0.375% | — | ≤ probes; target ≤ 0.25% |
| G3 | 4K turn bright specks, landing frame 1, first visit / return / revisit | 41–143 / 19–23 / 17–47 over repeats | about 0 | ≤ probes' lowest repeat; target ≤ 10 |
| G3 | Wall-pan bright flicker, continuous / stop-go | 0.089 / 0.033% | — | ≤ probes |
| G4 | First stopped-frame step, final image band | 0.45 / 0.82% | control 0.16 / 0.22% | ≤ control + 0.1 points; the start step likewise |
| G5 | Settled still image against the per-pixel reference | — | — | box means within 2%; no 7 × 7 region outside ±5% beyond 2 px from a depth or normal edge |
| — | Light-3 step response | up about 15 frames to 5% | — | no slower than probes |

Two pairs are wall–floor / bench foot.

### Expected differences, read in these terms

The evidence is from 2026-11-18: per-pixel ReSTIR against probes at 960 × 540 GI, before the probe path's later work.
- Static flicker: 0.0167 against 0.0364.
- Slow / fast pan: 0.145 / 0.203 against 0.580 / 0.605.
- Moving sparks: 9.0 (11.6 with the cache) against 0.9.

| Gate | Expectation | Class of the expected difference |
|---|---|---|
| Junction drift over 10–30 turn frames (G1) | Near the still level at divisor 1. A coarser divisor adds a small screen-locked reconstruction error at 2–4 px. | Artifact, expected to pass; this is the purpose |
| Still camera before the denoiser (N1) | Much noisier per pixel than the probes' filtered gather | Noise: allowed |
| Still camera after the denoiser (N2, G2) | Fine residual noise is allowed. Low-frequency wandering at 7 × 7 or coarser is the risk (K4): the à-trous footprint reaches about 14 px. | Mostly noise; the blotch part is an artifact |
| Walk band at arrival (G2, G5) | Disocclusions restart per-pixel histories. The first frames are noisy (allowed); a level offset during convergence is an artifact (K3). | Both |
| Wall pan (G2, G3) | Per-pixel pans measured quieter than probes then | Artifact measures; expected to pass |
| Light response | The world cache dominates, as with probes | Lag; gated as no slower |
| 4K turn frames 1–3 % noisy | Revealed pixels start with 1–4 frames of history | Mostly noise: allowed after the split |
| 4K turn bright specks (G3) | 10× the moving sparks then (K2) | **Artifact: the main risk** |
| Camera stop and start (G4) | No probe re-centring, so no stop jump (K5) | Artifact; expected to pass |
| Energy and leaks (G5) | Multi-bounce through the same cache | Artifact; expected to pass |

## What the screen probes feed today

Nothing below may be dropped by accident. The right-hand column says where each signal comes from in the probe-free
method.

| Signal or duty | Screen-probe path today | Probe-free method |
|---|---|---|
| Diffuse sky | Probes integrate the residual environment (`screen_probe_trace.glsl`, `ProbeMissRadiance`); the gather interpolates it | Per-pixel rays (the per-pixel `HybridTrace` already traces sky with environment importance sampling) |
| Environment sources (sun tiles) | Exact per-pixel visibility (`screen_probe_sources.comp`, coarse 8 px plus refinement), added in the gather and again after the pixel history (`ScreenProbeSkySources`) | The per-pixel trace already lights sources with its own source rays (`hybrid_trace.glsl`, `sourceRays`) |
| Diffuse bounce | Probe hits shaded from the world cache (`ProbeShadeRecorded`), filtered and gathered | Per-pixel hits shaded from the world cache (`WorldCacheTrace*` programs) |
| Rough specular above roughness 0.4 | Probe radiance atlas (`ScreenProbeSpecular`, `ProbeSpecular` in the gather) | Per-pixel specular ray and reflection signal (`rawSpecular`, `rawReflection`), ReSTIR reflection reuse for roughness ≥ 0.3, and the denoiser |
| Glossy reflections below 0.4 | `GlossyReflection` (owned by `ScreenProbeGI`): traced rays, glossy history, uncovered-receiver trace | The per-pixel reflection signal; `GlossyReflection` stays unchanged with the probe method (assumption 1) |
| Pixel history | `screen_probe_history.glsl`: 10 frames, Catmull-Rom reprojection, 3σ clamp | `GIDenoise` temporal accumulation (32 frames, data-driven anti-lag, bicubic history, history fix) and the output stabilizer |
| Disocclusion prior | Probe chains and inherited footprints; `ScreenProbePrior` seeds probes from the world cache | `worldCacheSeed` for the denoiser (exists, measured no gain; K3 extends it), young-receiver samples (exists; K2 extends it) |
| World cache feed | Cache paths start from screen tiles, independent of probes | Unchanged |
| Probe radiance cache (`probeRadianceCache`, `probe_cache_*`) | Guide or far-field for probe rays | Not used (probe-only) |
| Direct-light shadow reuse | `nativeShadowReuse` | `shadowReuse`; `voxel_gi_shadows` sets both |
| Debug outputs 7 and 8 | Gather before and after the pixel history | Raw trace or ReSTIR output, and denoised output, same faces (0 sky, 1 reflection, 2 bounce) |
| Capture metadata | `gather: screen_probes`, probe diagnostics | `gather: pixel`, `giDenoiser: true`, `giWidth` / `giHeight`, and the method name (K1) |

## What exists and is usable

All of this is live and selectable today.

| Piece | Where | Usable as is? |
|---|---|---|
| Methods `per-pixel`, `per-pixel-restir`, `per-pixel-cache`, `per-pixel-restir-cache` | `voxel_gi_method` / `--gi-method`; the runtime overlay's Method list | Yes. The world cache needs the RT pipeline. |
| Per-pixel trace with a learned per-tile direction guide | `HybridGuidePrepare`, `HybridTrace*`, `HybridGuideFinish` | Yes |
| World-cache hit shading, multi-bounce through feedback | `WorldCacheTrace*` programs, `WorldRadianceCache.cpp` | Yes |
| ReSTIR GI (`restirGI`) | `ReSTIRTemporal`, `ReSTIRSpatial*` (details below) | Yes, opt-in. Tuned before the probe-path work of 2026-11-21 onward. |
| GI denoiser (`giDenoiser`: spatiotemporal, temporal, spatial, off) | `GIDenoise*`: preblur, temporal, history fix, three à-trous passes, stabilizer; `HybridReconstruct` upsamples from the GI resolution | Yes |
| GI resolution `pixelResolutionDivisor` 1, 2, 4 or auto (at least 540 lines) | `--gi-pixel-resolution-divisor` | Yes; it stays the user's setting |
| `referenceSamples` 64–4,096, `referenceTileStride` 1 or 8 | `HybridTemporalReference` | Yes: M1's brute force and G5's reference. Not used outside a capture round. |

ReSTIR details ([ReSTIRGIImplementation.md](ReSTIRGIImplementation.md)):
- the trace keeps one selected hit per pixel from its diffuse proposals;
- temporal reuse is capped at 4 frames for diffuse and 20 for rough reflections;
- spatial reuse takes up to four neighbours within 32 px at 1080 lines, with pairwise MIS and visibility checks.

## References

- **UE5 Lumen ReSTIR gather** (`LumenReSTIRGather.cpp`) is Lumen's own probe-free option:
  `r.Lumen.FinalGatherMethod=2`, hardware RT only. Its defaults:
  - reservoirs at half resolution;
  - temporal resampling;
  - two spatial passes of four samples within 5% of the screen;
  - upsample, then a 10-frame temporal filter and a bilateral filter;
  - a per-ray intensity limit (`MaxRayIntensity`);
  - its own short-range AO for contact detail.
  It is not Lumen's default; screen probes are (method 0).
- **RTXGI** (`E:\Dev\RTXGI`, sample `Samples/IndirectDiffuse`):
  - per-pixel indirect diffuse with `samplesPerPixel` rays;
  - SHaRC cache lookups at hits for early termination (our world cache has the same role);
  - NRD ReLAX or ReBLUR (60 accumulated frames, 4-frame history fix), or DLSS Ray Reconstruction.
- **Our own record:** [GIConfiguration.md](GIConfiguration.md) (per-pixel against probes, 2026-11-18),
  [NativeGIPlan.md](../NativeGIPlan.md) (why native 4K moved to probes, 2026-11-15) and
  [ReSTIRGIImplementation.md](ReSTIRGIImplementation.md).

## Architecture

The probe-free method is the existing per-pixel path (`per-pixel-restir-cache`), completed by K1–K7.

**Passes per frame** (RT pipeline):
1. **Guide prepare:** per-tile learned direction guide (exists).
2. **Trace** at the GI resolution:
   - per texel: diffuse rays from the guide mixture, one specular (GGX) ray and the source rays;
   - hits shaded as emission + reflectance × world-cache irradiance, within K2's limit;
   - misses take the residual environment, and sources get exact visibility.
3. **ReSTIR temporal:** reproject the reservoir; validate receiver identity, plane, normals and roughness; cap M and
   the contribution weight (K2).
4. **ReSTIR spatial:** neighbours within a radius that scales with render height; pairwise MIS; reverse and final
   visibility. Two passes by default (one per checkerboard parity).
5. **Denoiser:** preblur, temporal accumulation (K3 seeding, K4 window), history fix, à-trous (K4), then reconstruct
   to the output resolution and stabilize (K5).
6. **Composite** into `SceneLighting` as today.

**Buffers:**
- GI histories: two sides of seven per-texel textures (160 bytes per texel in the original layout,
  [README.md](README.md); the denoiser's current layout differs).
- Two reservoir records per texel (diffuse and reflection), 24 bytes each, current and previous.
- The guide buffers.
- The 2026-11-10 per-pixel ReSTIR configuration at a 4K output allocated 7.85 GB of device-local memory for the
  whole renderer. Per-texel memory scales with the divisor the user picks. Probe buffers are freed.

**GI resolution:** the user's setting, with its current default behaviour. The junction band is about 40–80 px wide at
1080p, so divisor 2 still covers it with 20–40 texels across.

**Hit shading:** the world cache with feedback, exactly as probe hits use it, so energy matches today's multi-bounce
probe path. Measured: per-pixel energy is within 1.5–1.6% of the 16-vertex CUDA reference with the cache, and 57%
short without it.

**Reuse validation and bias:**
- **Temporal reuse:**
  - reprojection checks the receiver and uses motion vectors for moving objects;
  - the M cap bounds lag after light changes;
  - a reservoir whose hit changed (geometry or lighting) loses weight through the shading recheck, so it never
    stays as stale radiance.
- **Spatial reuse:** pairwise MIS in the center's solid-angle measure, with back-side reconnections rejected and
  visibility on the shifted sample. This keeps it unbiased up to the Jacobian and visibility approximations.
- **Junction drift:** all reuse is per pixel and random. A view change moves the neighbours' positions, not the
  expected value, so it should add noise (allowed), not drift (an artifact).

**Denoiser:** the in-engine `GIDenoise` (ReLAX-style), on every device in scope (assumption 2).

**Sky:** traced per texel, with exact per-pixel sources (as now). Without probes, the `residualEnvironment` split
between probes and per-pixel sources does not apply; the per-pixel trace's own split (sources plus residual
environment) does.

**Specular** (assumption 1):
- the per-pixel reflection signal covers every roughness, with ReSTIR reflection reuse (roughness ≥ 0.3), the
  denoiser's reflection history, and K6;
- escaped reflection rays carry the environment they reach in a separate trace output, because reservoir reuse
  replaces the hit radiance. The preblur adds it to the specular signal, and a final pass keeps the signed
  difference from the material's unoccluded environment term, as screen probes do (`tracedSpecularSky`);
- `GlossyReflection` stays as it is, with the probe method.

## Ray counts and reasoned cost (information only, no profiling)

Cost does not decide anything in this plan: the user picks the divisor.

**Screen probes today:**
- ceil(W/8) × ceil(H/8) base probes (32,400 at 1080p, 129,600 at 4K), plus half as many adaptive slots;
- `ZEN_SCREEN_PROBE_RAYS` = 16 rays per batch: 2 batches when mature, 3 when young, 5 when probes serve no specular
  (`ZEN_SCREEN_PROBE_*_BATCHES`).

| Rays per frame | 1080p | 4K |
|---|---:|---:|
| Screen probes (about 46k probes at 1080p turn frame 330; about 162k at 4K) | about 1.5M | about 5.2M (measured) |
| Per-pixel, divisor 1, one diffuse ray per pixel | 2.07M | 8.29M |
| Per-pixel, divisor 2, one ray per texel | 0.52M | 2.07M |
| Per-pixel, divisor 4, one ray per texel | 0.13M | 0.52M |
| Per-pixel default today | four diffuse rays per texel | ×4 |

Each per-pixel texel also traces a specular ray, its source rays, and up to four ReSTIR visibility rays per spatial
pass. Cache update paths (one per 8 × 8 tile) are shared by both methods.

**Cost**, from measured passes on the RTX 5080 (other dates and builds; estimates, not profiles):
- **Probe passes at 4K** ([RadianceCachePlan.md](RadianceCachePlan.md), Nsight): sample 1.41 ms, trace 1.21,
  shade 2.57, proposal 1.28, temporal 1.10, spatial 0.32, gather 4.7, history 0.69, sources 0.42. About 13.7 ms in
  total, then in a 27.3 ms frame; the frame has since dropped to 19.7–20.5 ms holding still.
- **Per-pixel at full 4K, four rays per pixel** ([NativeGIPlan.md](../NativeGIPlan.md), 2026-11-15): trace 33.1 ms,
  ReSTIR 24.5, denoiser 26.4. That is about 7 ns per pixel at one ray per pixel.
- **Per-pixel at 960 × 540 GI for a 4K output** (2026-11-18): 15.3 ms frame with one bounce, 18.6 ms with the cache.

| Estimated GI cost | 1080p output | 4K output |
|---|---:|---:|
| Screen probes today | about 3.5 ms (a quarter of 4K) | about 13.7 ms (older build) |
| Per-pixel, divisor 1, one ray | 15–21 ms | 60–85 ms |
| Per-pixel, divisor 2 | 4–5 ms | 15–21 ms |
| Per-pixel, divisor 4 | about 1–1.5 ms | 4–5 ms |

Cheaper levers, later and only if the user asks: one diffuse ray per texel, two spatial ReSTIR passes instead of four,
and fewer à-trous passes. No timing runs are made under the working rule.

## Denoiser

- **Baseline on every device in scope:** the in-engine `GIDenoise` (ReLAX-style), as today. It is our own compute
  code with no vendor dependency, already wired to the per-pixel path's guides.
- **Later option:** NRD ReLAX or ReBLUR, as in RTXGI's sample, only if an artifact gate cannot be met with
  `GIDenoise` (assumption 2). It is vendor-neutral compute, at the price of an external library.
- **DLSS Ray Reconstruction** belongs to the upscaler sessions (UpscalerPlan U7). It is selected by capability, never
  by vendor or device ID.
- **Interface they need:** after ReSTIR, the noisy diffuse and specular radiance, hit distance and the guides (depth,
  normals, roughness, motion) in one place. The denoiser behind it is chosen at runtime.

## Migration

- **The setting:** `voxel_gi_method` / `--gi-method`, with the new value from K1.
  - K2–K7 go behind settings that default to today's per-pixel behaviour. The per-pixel path is also the fallback
    when the world cache has zero capacity, so its default must not change silently.
  - The optimal preset stays on screen probes until D, and other tiers never change.
- **Nothing is deleted** within this plan.

## Known issues in the Pixel gather implementation

### 4K zero-capacity fallback hang (open)

The New Sponza G3 fast-turn run requested fullscreen ZenApp, hardware Pixel gather, GI divisor 1 and
async compute off. The log confirms a 3840 × 2160 framebuffer. It first reports 2,097,152 world-cache
cells (981,469,584 bytes). Immediately after the scene loaded, it reports **0 cells, 0 bytes, memory
pressure true**. That is the last recorded event. The run hung before producing its first scheduled
capture at frame 306. There is no usable 4K quality score from this run.

At zero capacity the renderer is intended to fall back to per-pixel ReSTIR without cached hit shading.
The log establishes the budget transition. It contains neither a completed frame on the fallback nor
a CPU or GPU trace identifying the stalled pass. The cause remains open. The 1080p editor captures
had a working cache and exercise a different path. Closing this issue requires a 4K run that
enters the zero-capacity fallback and continues presenting frames. The 4K Pixel gather quality
gate separately requires a run with a working cache.

The [run log](../../build/checks/probe-free/g3-turn/before/pixel-gather/zenapp.log) and
[launch arguments and input hashes](../../build/checks/probe-free/g3-turn/before/pixel-gather/provenance.json)
identify the affected run. The current fallback decision is in
[HybridGIRenderer.cpp](../../ZenRender/Source/Features/GI/HybridGIRenderer.cpp).

### Specular sun glints on shadowed stone (corrected, awaiting eye check)

**Symptom.** After the seed bound, the user still saw flashes in many places during fast turns. In the
half-resolution fast sweep they were mostly isolated one- to three-pixel white glints on sun-shadowed
stone, the upper arcade wall especially. They appear and vanish from frame to frame as the camera moves by
a fraction of a pixel.

**Cause.** Deferred lighting reconstructs the reflection as `prefiltered(R) × a + rgb`, where `a` is the
traced escape fraction and `rgb` the reflected hit radiance. Screen probes store `rgb` minus `a` times the
material's environment term, so the result is the environment their rays actually reached. Pixel gather
stored only the escape fraction. On glossy stone (roughness about 0.43–0.6) with a detailed normal map,
some texels' mirror direction points at the sun. The material then added the sun's prefiltered radiance
times the fraction of rays that escaped to open sky, even where the sun itself is blocked. At glint pixels
the GI signal (`rgb` and `a`) stayed steady while the material's specular term rose about a hundredfold.

**Correction.** `tracedSpecularSky` (pixel-gather bundle, default off elsewhere) follows the probe
convention:
- The ReSTIR trace accumulates the lobe-filtered environment that each escaped reflection ray reaches. GGX
  rays carry it with unit weight; rough receivers that estimate reflection from diffuse rays use lobe
  density over proposal density, and source tiles use their own rays. The total goes to a separate
  output, because reservoir reuse replaces the specular hit radiance.
- The preblur adds that output to the raw specular signal, so the sky is denoised and kept in history like
  the hit radiance.
- After the output history, a full-resolution pass subtracts `a` times the material's environment term
  (same map, level and roughness clamp as `SamplePrefiltered`). The mirror direction follows the camera,
  so this runs every frame and leaves the histories untouched.
[Trace](../../ZenRender/Shaders/VoxelGI/hybrid_trace.glsl) · [Preblur](../../ZenRender/Shaders/VoxelGI/gi_denoise_preblur.comp)
· [Difference pass](../../ZenRender/Shaders/VoxelGI/hybrid_specular_difference.comp)

**Replay result (2026-12-03).** The instrumented editor replayed the half-resolution fast sweep (960 × 540
GI, 3.4375° per frame) over nine consecutive warm-sweep frame pairs (frames 205–214). The eye position is
fixed, so each frame reprojects exactly onto the previous one. A pop is a display-luminance rise of at least
12 levels over the 3 × 3 maximum of the reprojected previous frame. Its component comes from the largest
rise in the lighting capture.

| Run | Rising pops | ≥ 24 levels | From specular | Mean combined (moving / held) | Mean specular (held) |
|---|---:|---:|---:|---:|---:|
| Pixel gather before | 1,411 | 888 | 1,245 | 0.00496 / 0.00849 | 0.00048 |
| Pixel gather, traced specular sky | 348 | 147 | 178 | 0.00500 / 0.00861 | 0.00059 |
| Screen probes | 293 | 124 | 106 | 0.00545 / 0.00948 | 0.00130 |

The spray of glints on the shadowed upper wall is gone. The remaining pops sit on the lit arch edge and the
lanterns, where screen probes also show them. Mean light rose 0.8% in motion and 1.4% on the held frames
(316, 519, 551 and 584), all in specular. Pixel gather still reflects less than screen probes. About 0.2% of
pixels carry a negative difference, against 0.3–0.4% for probes; the material clamps the sum at zero.
[Pop comparison, frames 213→214](../../build/checks/probe-free/editor-stages/specular-sky-pops-213-214.png)
· [Run](../../build/checks/probe-free/editor-stages/rapid-pops-sky/provenance.json)
· [Validation launch log](../../build/checks/probe-free/specular-sky-validation/zenapp.log)

**Checks.** Release build; `spirv-val` on the 113 rebuilt modules; the pinned pass lists in all four
execution modes (the pixel-gather tier now includes `HybridSpecularDifference`); the GI settings and runtime
launch suites; and a ZenApp launch with required Vulkan validation at 1920 × 1080 with a 960 × 540 GI
extent and a live world cache (no validation messages). The screen-probe shaders are unchanged.

### Bright blocks during camera rotation (G3, open)

Open New Sponza in ZenEditor, switch the GI method to **Pixel gather**, select **half** GI resolution,
maximize the editor and turn quickly left and right under the arcade. Look at the dark brick above the
central arch, the back wall around the lantern and the ends of the projecting stone trim. Compare the
moving view with the same angle after holding still. The user reports that the blocks stand out more
at higher frame rates and supplied a screenshot showing compact warm patches on flat brick.

The editor replay used the imported scene lights, a 3840 × 2088 maximized framebuffer, a 1920 × 1080
scene and a 960 × 540 GI buffer. The RT pipeline had 2,097,152 world-cache cells. The fast sweep
covered 110° between −55° and +55° at 3.4375° per rendered frame, about 200°/s. It included an
immediate reversal. A second sweep used 5° per frame between −25° and +25°.

The following patches were measured on projecting trim. Each value is the mean linear bounced
irradiance over a 4 × 4 GI-texel patch (8 × 8 scene pixels). Capturing between passes matters because
the ordinary “raw GI” debug view already includes temporal and spatial reservoir reuse.

| Stock half-resolution capture | Fresh rays | After temporal reuse | After spatial reuse | Same angle on another visit |
|---|---:|---:|---:|---:|
| Narrow turn, frame 18, plaster at (882, 524) | 0.0009 | 0.0259 | 0.0255 | 0.0019 after spatial reuse |
| Fast turn, frame 25, stone trim at (196, 532) | 0.0017 | 0.0731 | 0.0438 | 0.0009 after spatial reuse |
| Fast turn, frame 108, cornice at (1852, 588) | 0.1134 | 0.1132 | 0.1139 | 0.0038 from fresh rays |

- **Reservoir reuse can carry a rare bright hit into a dark receiver.** At frame 25 one GI texel went
  from 0.00012 in its fresh estimate to 1.14 after temporal reuse. Its selected hit was about 0.11 m
  from an imported lantern, with a normalized reservoir weight of 0.76. The K2 weight limit of 16
  therefore allowed the sample through. At frame 18 bounced diffuse supplied 96% of the display
  patch's excess linear luminance. Its accepted history was already about 16 frames old, beyond the
  four-frame young-receiver protection.
- **A fresh ray can produce the same visible symptom.** At frame 108 a single fresh GI texel reached
  1.78 near another lantern and supplied about 97% of the patch's raw bounced light. A change confined
  to temporal reuse cannot prevent this case. In all four inspected events the selected secondary
  hit lay on illuminated, nonemissive `lamp_glass_01`. The measured receiver-to-glass and
  glass-to-light segments were clear. These cases expose a sampling limitation in K2. The sky guide
  favors directions that reach the environment, while a small illuminated fixture subtends little
  solid angle. A rare hit can carry substantial real indirect energy even with a reservoir weight
  below 2. Simply capping the hit can darken the receiver.
- **The full-resolution seed correction addressed a different source.** At full resolution a cache
  cell's bounce estimate lit a larger patch of dark wall. Bounding the seed using completed,
  surface-compatible observations reduced the measured peak warm excess there from 24.5 to 3.6
  display levels out of 255. At half resolution, switching seeding off left the frame-18 flash.
  All 64 scene pixels in each of the four sampled trim patches had matching reconstruction support.
  At the three screenshot locations, the fast half-resolution sweep found changes of 4.2, 2.1 and
  2.5 display levels between camera-aligned frames, each across 8 pixels. In the user's single image,
  local contrast against the surrounding brick was 7.4 levels across 40 pixels and 14.7 and 8.4
  across 16 pixels. The still shows the squares' shape and extent. Measuring their fade requires a
  frame sequence of the same event. A later half-resolution replay with the seed from before the bound
  reproduced the flat-wall squares, and the current tree does not show them
  ([comparison](#pixel-gather--warm-blocks-that-appear-during-a-turn-and-fade)).

The stage data and run configuration are available in the local [narrow-turn capture](../../build/checks/probe-free/editor-stages/narrow-stock/stage-summary.json)
and [fast-turn capture](../../build/checks/probe-free/editor-stages/rapid-stock/stage-summary.json).

**Sampling experiments.** Neither experiment below has been adopted in the renderer.

| Isolated change | Observed result | Reason it remains experimental |
|---|---|---|
| Bound reused diffuse light using fresh observations from the receiver and nearby matching surfaces | At frame 25 the 8 × 8 patch's excess fell from 24.8 to 19.2 display luminance levels. The fresh-ray spike at frame 108 remained. | The patch was still visible. This bound can discard light from a real fixture when fresh neighboring rays miss it. |
| Give cosine-weighted diffuse rays half the budget, with the rest assigned to the existing guided proposal and the corresponding mixture density | The frame-25 excess fell from 24.8 to less than one display level in magnitude. At frame 108 it fell from 15.8 to 4.5. | Changing the ray directions also changes which texels see the fixture. Improvement at the original locations does not establish a reduction across other locations or sampling phases. Lighting accuracy against an independent reference remains open. |

The [fresh-observation experiment](../../build/checks/probe-free/editor-rapid-retest/rapid-candidate/stage-summary.json)
and [equal-budget experiment](../../build/checks/probe-free/editor-cosine-mix/rapid-stockmix/proposal-points.json)
used private shader overrides in the instrumented editor.

### Other observed limitations

- **Young reflection repair can import light from distant texels on the same surface.** Its coarsest
  kernel steps eight mip texels between taps, or 128 scene pixels at half GI resolution. At the same
  view angle, a strip on the right arcade wall had reconstructed reflection luminance of 0.114 during
  a turn and 0.0035 after settling, although the raw values were 0.0021 and 0.0031. Restricting
  observed-signal repair to nearby texels removed the warm strip in that replay. It left the compact
  trim flashes. [Repair shader](../../ZenRender/Shaders/VoxelGI/gi_denoise_history_fix.glsl)
- **Sky history can stay bright on newly revealed walls.** On the upper facade, a 16 × 16 display
  patch was about 14 luminance levels brighter during a turn. Its reconstructed sky irradiance was
  0.126 during motion and 0.058 after settling. The corresponding raw estimates were 0.054 and
  0.061. The wall entered from outside the previous view. Broad sky brightness changes and compact
  orange flashes need separate comparisons.
- **Unsupported thin geometry still borrows the nearest half-resolution texel.** When every
  reconstruction candidate fails, that texel can belong to another face. The output history clamp
  can also take its limits from a bright neighboring face. This is an edge failure path; the
  recorded trim patches above all had support. [Reconstruction](../../ZenRender/Shaders/VoxelGI/hybrid_reconstruct.comp)
  · [Output history](../../ZenRender/Shaders/VoxelGI/gi_denoise_stabilize.comp)
- **Acceptance coverage.** Earlier full-resolution and settled-frame comparisons missed the half-rate
  motion defect. A frame average or the largest luminance delta alone can select broad sky shading,
  a lantern silhouette or reflection trim. G3 still needs same-angle comparisons during fast motion
  and after stopping, with separate checks for compact warm patches on flat brick and on small
  faces. The RT default switch in stage D awaits the user's eye check.
- **Measurement flaw in the experimental energy comparison.** The script used a different frame-584
  camera pose for its arcade and courtyard masks than the one in the stage capture. The provisional
  region-wide brightness percentages are unreliable. The point measurements above compare identical
  camera matrices and do not use those masks. The clean replay supplied the turn cadence; readbacks
  on diagnostic frames interrupt playback and cannot establish frame rate.
- **Pre-existing Compute test failure.** In the optional asset suite, atlas-packed and standalone
  alpha rendering differ by up to three byte levels against a tolerance of two under the
  `papermill.ktx` fixture. The pre-change renderer reproduced it in both execution modes.

## Risks and abandon criteria

- **The premise is tested late.** If the eye check sees the junction drift with `pixel-gather`, M1 tests the premise.
  If the brute force also moves the band ≳ 1% repeatably, the drift is not probe layout: abandon this method.
- **Abandon or rethink if an artifact gate cannot be met** after the fixes from M rounds with `GIDenoise`, and NRD
  (the named later option) does not meet it either. The likeliest is G3 (specks at turn landings), then G2
  (blotches).
- **Noise alone is never a reason to abandon.**
- **Cost** is reported, not gated. Divisor 1 at 4K is far above today's probes (estimate 60–85 ms of GI); the user
  picks the divisor.
- **Memory:** reservoirs and seven histories per texel. The 2026-11-10 per-pixel configuration at a 4K output
  allocated 7.85 GB for the whole renderer. Fine on 16 GB, tight on 8 GB.
- **Tuning debt:** the per-pixel path has not had the probe path's work since 2026-11-21 (turn recovery, spark fixes,
  Lumen-style histories). K2–K5 port the parts on record; more may show up in the eye check.
- **Jitter (UpscalerPlan U3):** per-pixel histories assume exact reuse on a still camera, as the probes' pixel history
  does.

## Assumptions

The user can overrule each of these.

1. **Glossy reflections below roughness 0.4:** `GlossyReflection` stays as it is, with the probe method. The
   probe-free method uses the per-pixel path's existing reflection signal for every roughness (K6). If the eye check
   prefers today's glossy look, running `GlossyReflection` in the probe-free method becomes extra code work.
2. **Denoiser:** the in-engine `GIDenoise` only. NRD is named as a later option, used only if an artifact gate cannot
   be met. DLSS Ray Reconstruction is left to the upscaler sessions.
3. **The method:** the probe-free method is `per-pixel-restir-cache`, completed by K1–K7. New behaviour sits behind
   settings that default to today's per-pixel behaviour, and one new method value (working name `pixel-gather`) turns
   the bundle on.
4. **Scope:** devices with a usable RT pipeline only. Ray-query-only and Compute devices, and the zero-capacity
   world-cache fallback, keep their current behaviour and are not measured.
5. **Resolution:** `pixelResolutionDivisor` keeps its current default behaviour. The eye check can look at divisors
   1, 2 and 4; a capture round measures only the divisor where a problem was seen (M3).
6. **Working-rule reading:** the allowed list under [Working rule](#working-rule) is our reading. In particular:
   - comparing SPIR-V hashes of build outputs counts as build verification, not a capture;
   - camera, scene and light path key files written for the eye check are inputs, not captures;
   - tests run with their dump switches unset.
7. **Eye-check setup:** the junction reproduction setup (`build/checks/pass-fusion-20261129/A1/setup.zenrender`,
   [GIConfiguration.md](GIConfiguration.md#screen-probe-junction-drift-investigated-2026-12-02)) at 1080p, and 4K fullscreen for the fast turn.
8. **Code scope:** K1–K7 come from evidence on record, without measurement. Their bundle values are first choices,
   judged by the eye check and corrected through M rounds.
9. **Thresholds:** the [proposed thresholds](#proposed-thresholds) are the yardstick for capture rounds, compared with
   the same method's still camera and with the probe baseline re-measured on the same build.
10. **Probe baseline:** "today's probes" means the current working tree's default after P. That includes the
    uncommitted 2026-12-02 changes to the default path: the eight-frame stationary re-centring and the youth-scaled
    angle test.
11. **No timing runs:** no frame-time, Nsight or `--profile` runs; cost figures are estimates.
12. **Light response** is gated as no slower than the probes; it is neither noise nor one of the listed artifacts.
13. **The cleanup is deferred.**

## Cleanup to two GI methods (not part of this plan)

The engine offers two GI methods, today's screen probes and the probe-free gather. Removal happens one feature per
step, and commits happen only when the user asks. The inventory and questions below are the 2026-12-02 state.

### Cleanup status (2026-12-03)

Taken up on 2026-12-03 while the pixel-gather flashes stay open. The work is uncommitted on the local branch
`gi-cleanup`; its checkpoint commit `e4898fe7` holds the tree before the cleanup.

**Decisions** (the questions below):
1. Compute backend: kept.
2. Other per-pixel methods and the ray-query tier: hidden from the panel and help, kept as fallbacks.
3. In-engine reference and ground truth: kept.
4. Probe radiance cache: kept.
5. Jittered placement and near-field split: removed.
6. The 2026-12-02 default-path changes: kept.
7. Configs and setups that name an old preset: load as custom and log a warning.
8. Documents of removed features: conclusions folded into the kept documents, then deleted.

| Step | Outcome |
|---|---|
| C1 | Junction diagnostics and churn counters removed; conclusions in [GIConfiguration.md](GIConfiguration.md#screen-probe-junction-drift-investigated-2026-12-02). |
| C2, C3 | Near-field split and jittered placements removed, with their documents. |
| C4 | Setup-only probe experiments removed. |
| C5, C6 | Native probe benchmark and the rejected hit cache removed. The world cache keeps the shared hash (`gi_radiance_cache.glsl`). Their record is in [GIRefinementPlan.md](../GIRefinementPlan.md#phase-2-record-2026-11-14). |
| C7 | Kept (decision 4). |
| C8 | Presets are `optimal` and `custom`; the alias keys and `--gi-history-response` are gone. The lower-level keys stay because the pixel-gather fallback controls are read through them. |
| C9, C10 | Hidden, not removed: `IsGIMethodOffered` and `IsGITracingOffered` limit the Method and Tracing lists, the All combinations matrix (Compute and RT pipeline columns) and the help text. Configs that name a hidden method or tier still load. |
| C11 | Nothing removed. Every denoiser program is reachable from a kept setting: the Denoiser details toggles, validation, and the world-cache seed (young-frame variants for pixel gather, the older variant when the seed is enabled with zero young frames). |
| C12, C13 | Kept (decisions 1 and 3). |
| C14 | [GIConfiguration.md](GIConfiguration.md), the Hybrid GI and editor READMEs updated. Setups that carry removed GI fields load with those fields ignored. |

**Builds and tests (2026-12-03).** Release and debug builds pass. RenderCore (661), Common (20), RuntimeLaunch (24),
ConfigLoader (20), VulkanRHI (15), EditorRendering (77), UIDrawPacket (18) and UIRendering (6) pass. RayQueryIntegration
passes 136 of 140; the four failures are the known forward-blend case
(`TransparentLayersKeepTheirShadowsAndOpaqueReceiverGuides`, pixel 4084 in every mode). It failed the same way before the
cleanup. EditorPreview's panel tests pass (16). Its render-graph window test cannot create a Win32 surface
(`VK_KHR_win32_surface` is not enabled on its instance); the cleanup does not touch instance creation. Launches of both
kept methods with `--validation=required` report no validation messages, at a 1920 × 1080 framebuffer and GI extents
of 1920 × 1080 (screen probes) and 960 × 540 (pixel gather).

**Unchanged-output check** (1080p fixed-step pan, frames 150 and 200 held, 230, 260 and 289 mid-pan; relative RMS of
the 8-bit frames; `build/checks/gi-cleanup/compare.py`):
- **SPIR-V.** Steps C5–C14 left every kept module byte-identical. C1–C4 changed the screen-probe modules as expected
  (the near-field stride and the removed switches), and `spirv-val` accepts all 733 modules.
- **Pixel gather:** within the launch-to-launch spread on every frame (largest excess 0.0001).
- **Screen probes:** held frames are within the spread and the mean level is unchanged (within 0.05%). On the
  three mid-pan frames, all eight before/after pairs exceed all seven same-build pairs of four launches: about 0.3%
  RMS beyond the spread (0.0077–0.0093 against 0.0068–0.0086). The difference is zero-mean and lies in probe-scale
  patches at junctions. A review of every default-path shader change found each one exact under the default
  settings (removed branches were off, removed factors were 1.0). So it is attributed to code-generation
  differences that the history-dependent placement amplifies during motion. The user's eye check decides.

### Inventory (from the code, 2026-12-02)

**Selection today** ([VoxelGISettings.h](../../ZenCore/Include/Graphics/RenderCore/VoxelGISettings.h),
`VoxelGISettings.cpp`):
- render algorithm `ePBR` (no GI) or `eVoxelGI`;
- `GIMethod`: `Pixel`, `PixelReSTIR`, `PixelCache`, `PixelReSTIRCache`, `ScreenProbes`;
- `GITracing`: `Automatic`, `Compute`, `RayQueries`, `RayTracingPipeline`;
- `GIDenoiser`: spatiotemporal, temporal, spatial, off;
- `GIShadows`: maps, ray-traced, ray-traced reuse;
- presets: custom, low, medium, high, ultra, native, balanced, optimal.

The optimal preset chooses by capability:
- an RT pipeline: screen probes on the RT pipeline;
- otherwise: screen probes on Compute (distance field).

Fallbacks:
- A forced hardware request on a ray-query-only device takes `PixelReSTIR` at automatic resolution.
- When the world cache has zero capacity, screen probes fall back to per-pixel GI on the selected tier.
- The capture metadata's `gather` is `screen_probes`, `pixel` or `inactive`.

Class: **P** = part of the kept probe method, **F** = part of the probe-free method, **S** = shared, **R** = remove,
**Q** = the user decides (questions below).

| # | Item | Files, passes and settings it owns | Class |
|---|---|---|---|
| 1 | Screen probes (`ScreenProbes`: `screenProbeGI` + `worldRadianceCache`) | `ScreenProbeGI.cpp/.h` (935 lines); `screen_probe_*` (53 shader files, 5,144 lines); `probe_hit_records.glsl`, `stochastic_half.glsl`; passes `ScreenProbe*`; `nativeShadowReuse` | P |
| 2 | Glossy reflections inside the probe method | `GlossyReflections.cpp/.h` (233 lines); `glossy_*` (14 files, 596 lines); passes `Glossy*` | P |
| 3 | Per-pixel ReSTIR + world cache (`PixelReSTIRCache`), the probe-free method's base | per-pixel half of `HybridGIRenderer.cpp` (1,837 lines in total); `hybrid_*` trace, guide, reconstruct and downsample shaders; `restir_*` (10 files, 743 lines); `gi_denoise_*` (24 files, 1,758 lines); passes `HybridGuide*`, `WorldCacheTrace*`, `ReSTIR*`, `GIDenoise*`, `HybridReconstruct`; `restirSpatial*`, `restirSpecular`, `pixelResolutionDivisor`, `shadowReuse` | F |
| 4 | Denoiser modes and switches | `giDenoiser`, `filter`, `temporal`, `historyFrames`, `samples`, `dataDrivenAntiLag`, `youngReceiverSamples`, `bicubicHistory`, `antiFirefly`, `footprintReceivers`; their program variants | F; variants the bundle does not use become R |
| 5 | Other per-pixel methods: `Pixel` (exact hit shading), `PixelReSTIR`, `PixelCache` | about 20 trace program variants without the cache (`HybridTrace*Pipeline`, `HybridTrace*Hardware*`, `HybridTrace*Field*`); method plumbing in `VoxelGISettings.cpp`. Used by both fallbacks above. | Q |
| 6 | `RayQueries` tracing tier | `HybridTrace*Hardware*`, the non-pipeline `ReSTIR*` programs, compute trace dispatch branches, `rayTracingPipeline` (a prototype switch); tests `RayQueryIntegrationTests.cpp` (990 lines), `ReSTIRRayQueryTests.inl` (430). The RT-pipeline tier keeps using ray queries inside compute passes (probe sources, shading), so `SceneRayQuery` stays. | Q |
| 7 | Compute backend (GPUs without hardware RT) | `DistanceFieldScene.cpp/.h` (2,468 lines), `DistanceFieldScheduler.h`; `distance_field_*` (26 files, 2,679 lines); `native_field`/`native_path` (242); `screen_probe_trace_field*`; voxelization and voxel lighting (`ComputeVoxelizer`, `VoxelizerBase`, `VoxelResourcePlanning`; `voxel*`, `inject_*`, `resolve_*`, `filter_*`, `clear_*`); `fieldResolution`, `resolution`, `normalBiasVoxels`, `averagedReflectance`; debug outputs `eVoxels`, `eVoxelSlice` | Q |
| 8 | Shared ray, lighting and receiver infrastructure | `SceneRayQuery.cpp` (899), `hardware_*` (297), `ray_*` (624: alpha, shadow, radiance, triangle), opacity micromaps, `environment_*` (930), hybrid shared includes, `HybridReceiver*`, sky irradiance, light cache, direct-light shadows (`GIShadows`, `rtShadows`, `shadows`), `VoxelGIRenderer` lighting inputs | S |
| 9 | World radiance cache | `WorldRadianceCache.cpp/.h` (407); `world_cache_*` (35 files, 1,101 lines); `worldCacheFeedback`, `worldCacheTileSize`, `worldCacheHistory`, `worldCacheUnusedFrames` | S |
| 10 | `worldCacheSeed` | `ScreenProbePrior` pass, `GIDenoiseTemporal*Seed*` variants; measured no gain | F (K3 extends it) |
| 11 | Rejected hardware hit cache (`radianceCache`, 2026-11-14) | `gi_cache_*` (15 files, 226 lines), `gi_radiance_cache.glsl`; passes `InitializeGICache`, `GICacheUpdate`, `GICacheResolve`, `GICacheTrace*`; `RecordRadianceCache`, `BindRadianceCache`; `GICacheTests.inl` (686); `RadianceCache.md` | R |
| 12 | Native probe benchmark (`nativeProbeBenchmark`) | `NativeProbeBenchmark` pass, `native_probe_*` programs, `GetNativeProbeRaySlots`, metadata `nativeProbeRaySlots` | R |
| 13 | Probe radiance cache (`probeRadianceCache` guide or far field; staged, off by default) | `ProbeRadianceCache.cpp/.h` and the shared header (272+); `probe_cache_*` (22 files, 851 lines); `Calibration/probe_cache_scroll_check.comp`; passes `ProbeCache*`; `probeCacheRefine`, `probeCachePrefetch`, `probeCacheMatureMix`; metadata `probeCache*`; `RadianceCachePlan.md` | Q |
| 14 | Jittered and reprojected placements (`probePlacement` 1, 2; `probeJitterIndex`; uncommitted) | stateless paths in `screen_probe_place.comp`, `_proposal`, `_integrate`, `_filter`; the second pixel-history stage and its smoothed textures in `screen_probe_history.glsl` and `ScreenProbeGI.cpp`; `ProbeJitterPlan.md` (untracked) | Q |
| 15 | Near-field split (`probeNearField` 1–3, `nearFieldSpacing`; uncommitted) | `kHitNear`, `ProbeNearFieldRadius`, the far-share vector (lighting stride 12 → 13), filter normalization | Q |
| 16 | 2026-12-02 junction diagnostics and churn counters | `probeSpatialFilter`, `probeGatherDiagnostic` (1–12), `probeAnchorOwnership`, `probeFilterAnchors`, `probeStillRecenter`, `probeGatherSlope`, `probeAnchorPersist`, `probeGatherDedupe`, `probeAdaptive` (Off, Stable), `probeStableAnchors`, `probeFilterDirect`, `probeFilterFast`, `probeStableGather`, `probeAnchorRamp`; `ScreenProbeChurnCounts` (binding 116), `ReadChurnCounts`, metadata `probeChurn`; round-5 patch; `uScreenProbeData.diagnostics` | R |
| 17 | Measurement fixes from that work | the debug 7/8 raw-gather fix and the `giSamplingFrame` capture field | S |
| 18 | Default-path behaviour changes from that work (in the tree, uncommitted) | eight-frame stationary re-centring (`screen_probe_place.comp`); the youth-scaled junction angle test (`screen_probe_filter.glsl`) | Q |
| 19 | Setup-only probe experiments, off by default | `probeSamplingPattern` tile and birth-tile modes (`ScreenProbeBlueNoise.inl` 517 lines, `uProbeBlueNoise`, `SampleTileHits*` variants), `glossySurfaceHistory`, `roughFootprintHistory` | R once confirmed that none was adopted |
| 20 | Path-traced reference and ground truth | `referenceSamples`, `referenceTileStride`, `HybridTemporalReference`; tools `ground_truth_*` (8 files, 2,922 lines), `environment_reference.py`, `*_reference.py` (868 lines in total); `GroundTruthWorkflow*.md`. M1 and G5 need the in-engine reference. | Q |
| 21 | Denoiser validation (`denoiserValidation`) | `HybridCaptureValidation`, the `GIDenoise*Validation*` variants, debug output `eGIValidation` | F while tuning; then Q |
| 22 | Presets low, medium, high, ultra, native, balanced | `ApplyVoxelGIPreset`, preset detection; archived setups and the `--gi-preset` values that use them | R (the archived-setup cost is a question) |
| 23 | Legacy configuration keys (15) and removed options (`voxel_gi_history_response`) | `kLegacyConfigurationKeys`, `kRemovedOptions`, their tests | R |
| 24 | Measurement infrastructure | `samplingPhase`, capture metadata, debug outputs, `LightingCapture`, `profile_hybrid_gi.py`, `gi_turn_noise.py`, `gi_quick_gates.py`, replay tools | S |
| 25 | GI tools (58 files, 11,758 lines) and GI documents | Docs/HybridGI (50 files, 14,842 lines), Docs/ComputeGI (13 files, 2,979), `DynamicVoxelGI*` (18 files), `VoxelGI*`, `NativeGI*`, `GroundTruth*` | Each file follows the item it belongs to |

### Questions to settle if the cleanup is taken up

1. **The probe method's Compute backend** (item 7).
   - Tier selection is capability-based. Removing the backend leaves every GPU without hardware RT with no GI (PBR
     only).
   - It touches about 150 files and about 20,000 lines, including the voxelizer, the distance field, their tests,
     tools and the ComputeGI and DynamicVoxelGI documents.
2. **The ray-query tier and the other per-pixel methods** (items 5 and 6). Both fallbacks depend on them:
   - the zero-capacity world cache (for example, when Vulkan memory-budget reporting is unavailable);
   - a forced hardware request on a ray-query-only device.
   Removing them means choosing new fallbacks: screen probes on Compute, or no GI.
3. **The in-engine reference and the ground-truth tooling** (item 20). They are not shipping GI, but every energy
   and bias gate uses them (CUDA and Mitsuba comparisons, M1, G5).
   - Removing them saves about 4,200 lines and leaves future changes with no in-repo ground truth.
4. **The probe radiance cache** (item 13): the user's own staged work, off by default. Removing it is about 1,800–
   2,400 lines across about 45 files.
5. **Jittered placement and the near-field code** (items 14 and 15): uncommitted experiments in the working tree.
   - Removing the near-field split restores lighting stride 12, which recompiles every screen-probe shader.
6. **The default-path changes from 2026-12-02** (item 18): keep them as part of the probe method, or revert them to
   the committed behaviour. Either way the default output changes, so this must be decided before the cleanup's
   unchanged-output checks have a baseline.
7. **Archived setups** that name the old presets (item 22): load them as custom, or reject them.
8. **Historical documents** of removed methods: delete them (git keeps them), or fold their conclusions into the
   kept methods' documents first.

### Order and safety

- **Precondition:** D is done, the parent session has verified the probe-free method, and the user has eye-checked
  it.
- **The baseline is the tree after D,** with the decisions on questions 5 and 6 applied.
- **One method or feature per step.** Each step deletes its own passes, shaders, C++, settings, launch arguments,
  tests, tools and documents.
- **Checks after every step:**
  1. **Build:** release and debug through `tools/check_common.build`; `spirv-val` on every compiled shader.
  2. **Tests:** `RenderCoreTest`, `CommonTest`, `RuntimeLaunchTest`, the editor rendering tests and
     `VulkanRHITest`. Settings and launch tests drop the removed options, and a test pins what an old key now does.
  3. **Unchanged output for both kept methods:**
     - **SPIR-V identity:** every `.spv` that a kept method's pass list uses is byte-identical before and after.
     - **Pass-list identity:** each kept method's RDG pass list is identical (`HybridGIPassListTests.inl` pins,
       plus an RDG metrics dump at 1080p and 4K).
     - **Images:** fixed-step ZenApp launches of each kept method at 1080p (turn path, five poses, fixed
       `samplingPhase`) and the 4K turn tool.
       - Bit-identical frames where the method is deterministic.
       - Screen-probe launches are not bit-identical run to run. Run two launches per build and accept a difference
         within the A/A spread of the nine-pose sums.
     - **A `--validation=required` launch** of each kept method.
  4. **Exception:** a step that must change kept SPIR-V (the near-field stride, if it is removed) is checked with
     images and A/A spread only, and says so.
- **Order:** isolated, default-off code first; method-level removals last.

| Step | Removes | Rough size |
|---|---|---|
| C1 | 2026-12-02 junction diagnostics and churn counters (item 16); `JunctionDriftInvestigation.md` once its conclusions live in the kept methods' documents | 17 files with 306 matching lines; about 1,000–1,800 lines of code plus about 1,500 of documentation |
| C2 | Near-field split (item 15), if removed | about 15 files, 200–400 lines; every screen-probe shader recompiles |
| C3 | Jittered and reprojected placements (item 14), if removed | about 14 files, 300–600 lines plus `ProbeJitterPlan.md` |
| C4 | Setup-only probe experiments (item 19) | about 20 files, about 700 lines (the blue-noise table is 517) plus `gi_probe_stbn.py` |
| C5 | Native probe benchmark (item 12) | about 11 files, 200–300 lines |
| C6 | Rejected hardware hit cache (item 11) | about 30 files, 1,300–1,700 lines including its 686-line test file and its document |
| C7 | Probe radiance cache (item 13), if removed | about 45 files, 1,800–2,400 lines |
| C8 | Old presets and legacy keys (items 22 and 23) | about 6 files, 300–500 lines including tests |
| C9 | Other per-pixel methods (item 5), with the new fallbacks | about 15 files, 800–1,500 lines |
| C10 | `RayQueries` tracing tier (item 6), if removed | about 20 files, 1,500–2,500 lines including about 1,400 of tests |
| C11 | Denoiser variants the bundle does not use (item 4) | about 10 files, 300–800 lines |
| C12 | Compute backend (item 7), if removed | about 150 files, about 20,000 lines: shaders 3,800, C++ 4,100, tests 3,900, tools 1,600, documents 6,700 |
| C13 | Reference and ground truth (item 20), if removed | about 15 files, about 4,200 lines |
| C14 | Final sweep | tools and documents that only referenced removed items; `GIConfiguration.md`, `README.md` and the option table rewritten for two methods |

The sizes come from file sizes and from grep matches of each item's settings and identifiers in shaders, C++ and
tests. A matching line usually guards a block, so the code ranges are about 3–6× the matches. They are estimates of
scope, not commitments.
