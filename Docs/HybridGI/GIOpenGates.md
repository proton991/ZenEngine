# GI verification · Open gates

**Visual review accepted · 26 December 2026.** Xinyu reviewed the comparisons, found the static differences acceptable and reported no visible flicker or shimmer. The stationary MaterialPlayground regression for nodes 28, 29 and 36 also passed.

**Phase 10 correctness checked · 1920×1080.** Dynamic lighting, true camera cuts, cache access, ReSTIR, REBLUR and submission lifetimes were checked. [See the focused results](#phase-10-correctness) and [scope of sign-off](#sign-off). The accepted visual baseline and earlier numerical failures remain recorded. Optimization has not started.

[Comparison pictures](#comparison-pictures) · [Temporal checks](#temporal-checks) · [Architecture](#architecture) · [All static misses](#all-static-misses) · [Sign-off](#sign-off)

## Phase 10 correctness

**26 December 2026 · Release ZenApp on RTX 5080.** The scoped repeat passed **16/16 native PG06 checks** and the **remote-light control**. Six unit suites passed **559 focused tests**. These results cover the requested correctness work. Keep the historical image scores below unchanged. No performance, presentation latency or optimization work was included.

The final executable SHA-256 begins with `e32b7981b539` and the 310-module manifest begins with `d487956267bb`. The [final report](../../build/checks/gi-closeout/finalpg/report.json) and [identity](../../build/checks/gi-closeout/finalpg/remote/id.json) describe the standalone, windowed hardware ray-tracing path at one sample per pixel. The [test log](../../build/checks/gi-closeout/finalpg.log) retains the original oracles. The [remote-light regression](../../build/checks/gi-closeout/regression/report.json) is available through PG06 with `--view-filter remote_light_edge_1080p`. It scales the original edge probes, retains the image thresholds and separately rejects a cache reset on the moving frames.

### Lighting and display history

| Event | First response | Later response | Result |
| --- | ---: | ---: | --- |
| Dim the lamp | F41 100.0% | F64 100.0% | Pass |
| Brighten the lamp | F41 97.9% | F64 101.5% | Pass |
| Dim while away | F42 100.0% | F58 100.0% | Pass |
| Brighten while away | F42 99.2% | F58 102.3% | Pass |
| Combined step with GI, REBLUR and TAA | 102.63% | Mirror return error 0.05% | Pass |

The calibrated step fixture requires at least 50% immediately and an error within 12% at F64. The moving blocker changed the occupied region by 0.1471 while the control drifted 5.0%. Reflection drift was 0.38 px with TAA off and 0.72 px with it on. Thin bar width errors were 0.06 and 0.17 px respectively.

In the separate [lamp replay](../../build/checks/gi-closeout/taasteps/lamp_default/audit.json), the immediate history kept 96.875% of its processed prior on each edit. Settled weight was zero. Clipping that prior to the current local color envelope on lighting-only revisions restored both directions without resetting supported history.

| Stabilization | Pre-TAA change at F48 / F70 | Original display change | Revised display change |
| --- | ---: | ---: | ---: |
| Default | +0.010201 / −0.011740 | +0.004165 / −0.004008 | +0.006968 / −0.008357 |
| Off | +0.010388 / −0.011489 | +0.004161 / −0.003980 | +0.006992 / −0.008346 |

All 34 pre-TAA crop hashes, poses, timestamps and jitter phases matched across this edit. Earlier linear HDR hashes matched 13/17 with stabilization and 15/17 without it. The comparison isolates the display input. It cannot establish equality of all upstream lighting. Reconstructing the immediate blend from the captured prior, observation and weight agreed within 1.8 × 10⁻⁷. The same-frame settled contribution was available before blending, so both stages could be inspected separately.

The [independent settled-history replays](../../build/checks/gi-closeout/taaPaired/summary.json) used cache-off controls so the input could be verified across launches. All **102/102** cropped HDR and pre-TAA hashes matched, as did pose, time, GI sample and jitter. Each of lamp, combined step and returning mirror contributed 17 frames with stabilization on and 17 off. With settled history on versus bypassed, mirror return RMS from F32 to F80 was 0.01488 versus 0.01564 by default and 0.01423 versus 0.01514 without stabilization. Keep the settled stage. The earlier mismatched cache-on replays remain excluded.

### Continuous turns and hard cuts

The earlier 43° return is continuous under [the engine’s 60° rule](../../ZenRender/Include/ZenRender/Features/SceneInputs.h). The new runs repeat that turn and also turn 90° during F73–80. Compare each return with a separate replay held at the original pose over those eight frames. The setup, light path, submitted sample, frame time, return pose and raster jitter matched. The [return records](../../build/checks/gi-closeout/returns/) use a 96-frame warmup.

| Scene | Continuous 43° p99 F81 → F105 | Hard cut 90° p99 F81 → F105 | Hard cut F105 above 20 levels |
| --- | ---: | ---: | ---: |
| Harbor Ward New | 23.86 → 6.43 | 34.14 → 8.92 | 0.071% |
| Harbor Ward Cyberpunk | 40.89 → 12.73 | 62.29 → 19.31 | 0.921% |
| Sponza | 13.22 → 6.78 | 14.06 → 7.21 | < 0.001% |
| Bistro | 25.14 → 5.64 | 30.99 → 6.42 | 0.009% |

All four 90° returns reported `camera_cut_or_projection`, age 1 and zero immediate weight at F81. World-space cache entries remained eligible. Continuous turns retained age 8. The table measures full-frame absolute display-luminance error in 8-bit levels. It is a recovery diagnostic without an authored pass threshold. Sponza’s pre-event p99 was 0.72 levels. The other three were zero.

A separate 1920×96 central strip checks receiver identity and depth against the held view. A one-pixel identity or depth boundary marks an edge. Projection outside the prior frustum marks newly visible interiors. The classification cannot detect every in-frustum occlusion. At F105 Cyberpunk’s continuous return gave 9.88 / 7.50 / 10.38 levels p99 on shared interiors, edges and newly visible interiors. The 90° return had no shared interiors in the strip and measured 8.72 on edges and 21.22 on newly visible interiors.

A [second Cyberpunk control](../../build/checks/gi-closeout/opposite/) returned from opposite 90° views instead of comparing a cold history with a continuously accumulated one. At F81 → F105, p99 was **4.937 → 0.715** with world caching and **0.000 → 0.000** without it. Both returns discarded immediate screen history. The larger cold-versus-held difference includes the missing accumulation. The world cache can retain different samples from each view.

### Cache and reservoir correctness

* **Glass reads.** A [fragment probe](../../build/checks/gi-closeout/glass3/) marked visits to the actual key and value reads in the forward glass shader. Each sampled 1080p frame recorded 6,712 key searches when enabled. F18 had 6,712 matching keys and 5,574 accepted output pixels. With the cache disabled, 11,289 eligible fallback pixels produced **zero reads**. A [controlled footprint split](../../build/checks/gi-closeout/glassctrl/) gave **zero** searches on mirror-rejected columns and **6,655** on eligible columns. Inline with async off and threaded with async enabled agreed at F1, F6 and F18. Counts cover visible fragment outputs.
* **Color storage.** All four GPU execution modes reproduced lost green and clipping at 65,408 before the fix. [All four passed afterward](../../build/checks/gi-closeout/fixfixture.log). The six-word reservoir keeps RGB9E5 where appropriate and uses independent exponents when necessary. The test retains (512, 0.5, 0), (131072, 0.25, 65536) and (1/1024, 0, 512) through 1, 4 and 120 pack cycles respectively. A balanced color survives 127. The encoding is still finite precision.
* **Visibility.** The GPU patch fixture checked counts 1, 4, 120 and 127 against 2.6384 for open transport and 1 for split visibility. Temporal reuse always checks reverse visibility where required. Spatial reuse does so by default. The explicit forward-only spatial option remains biased, giving 0.379 at count 4 for the split control. Exclude that option from the qualified configuration.
* **Unaffected history.** When the moved lamps have unchanged parameters and finite ranges entirely outside the geometry bounds at both endpoints, the cache, denoiser and reservoirs can keep their history. The remote lamp previously triggered a discontinuity on each move, now zero over F33–48. Edge step RMS was 0.90 held and 0.61 moving against a 2-level ceiling. Minimum contrast was 101.5 against 64. In-range edits still restart reservoirs because a changed indirect path can reach a distant receiver.

In the [moving blocker replay](../../build/checks/gi-closeout/reuse/report.json), toggling spatial reverse visibility during temporal-only operation left all eight raw crops and full display images bit-identical. With spatial reuse active, the biased switch changed all eight. Default spatial results matched between threaded recording with async off and inline recording with async on. Default temporal results also matched across inline and threaded recording and the tested async settings.

### Reconstruction and ownership

The [filter comparison](../../build/checks/gi-closeout/reconstruction.json) used the same 1080p poses, time, sample phases, guides and jitter, with world caching disabled to isolate the filters. The new [capture slots](GICapture.md) distinguish original specular trials, prepared color, confidence and both SDK outputs with age. Each bypass changed only the stage under test.

| Stage retained | Matched input frames | Evidence for its role |
| --- | ---: | --- |
| FilterMirror | 60/61 | The GPU prefilter changed 14/16 prepared mirror-card frames and their SDK specular outputs. It left blocker and thin-bar outputs unchanged. One sphere frame had a different raw reflection. Exclude that frame and avoid attributing the complete sphere history to the filter. |
| ResolveMirror | 31/31 | Both raw and SDK hashes matched. Mean absolute mirror-card center error was 0.00718 px with the resolve and 0.00830 px without it. This stage uses filtered history age and the current hit. |
| ResolveEdge | 61/61 | Both raw and SDK hashes matched, including all 15 blocker frames. All 15 blocker images changed, with mean HDR 0.180620 versus 0.180619. The thin bars and mirror card stayed identical. This stage gathers compatible neighbors at silhouettes. |

These samples support separate stage ownership and show where each affects the image. Small differences do not establish a general quality improvement or justify removing a stage. Diagnostic shader variants and the embedded bypass were restored after use.

[Ownership tests](../../build/checks/gi-closeout/arch.log) cover allocation failure, decline, rejected and partial submissions, reset, resize, retry, pending retirement and teardown. The six suites passed 110 RHI core, 40 Vulkan, 41 render graph, 358 RenderCore, 1 ownership and 9 shader reflection tests. Fault injection exercises transactions and lifetime rules. No physical device loss was induced.

The [architecture record](GIFrameArchitecture.md#phase-10-correctness-follow-up) reconciles these tests with the prior graph inventory and current bindings. The [verification index](../../build/checks/gi-closeout/verification.json) separates eight initial launches before the desktop instruction from 97 later launches with verified private-desktop windows. All ZenApp replays used 1920×1080. There were no Vulkan validation or synchronization errors. Consumed raw images and floating-point dumps were released.



## Qualification status

The standard run passed **154 of 185 checks**. The 31 strict failures comprise **29 accepted static differences** and **two temporal measurements** outside their limits. The table preserves the numerical classification at the time of the run. A whole-frame check can overlap a material check.

| Standard suite | Strict passes | Provisional | Deferred | Open |
| --- | ---: | ---: | ---: | ---: |
| PG03 · Materials | 53/76 | 3 | 2 | **18** |
| PG04 · Reflections | 8/15 | 0 | 0 | **7** |
| PG06 · Temporal | 26/27 | 1 | 0 | **0** |
| PG01, PG02, PG05 and PG07 | 67/67 | 0 | 0 | **0** |
| **Total** | **154/185** | **4** | **2** | **25** |

The [roadmap bands](GIVerificationRoadmap.md#phase-10-qualification-record) describe the worst relative miss per check. Up to 10% was provisional, above 10% through 20% was deferred, and larger misses stayed open. These historical counts include differences accepted in the visual review. The original thresholds and test results are unchanged.

**Historical native material qualification.** This separate run used build 17, before the shimmer fix. The current repeat covers dynamic and architectural correctness. It passed 60/63 checks. The three misses below are 1920×1080 studio views. Keep these results separate from the standard suite.

| Native material | Measured | Original gate | Relative miss | Status |
| --- | ---: | ---: | ---: | --- |
| Polished metal | Local error 0.28125 | ≤ 0.2000 | 40.63% | **Open** |
| Rough metal | SSIM 0.8964 | ≥ 0.9000 | 0.40% | Provisional |
| Anisotropy | SSIM 0.8334 | ≥ 0.9000 | 7.40% | Provisional |

## Comparison pictures

These are the original ZenTest sheets from the latest standard run. Each strip reads left to right as **Mitsuba reference → ZenApp → FLIP heatmap → 4× absolute difference → anomaly mask**. The images show crops of 960×540 frames. Scores come from the original measurement masks. Open any [sheet in the register](#all-static-misses) for the full image.

### Missing light through glass

**Appearance accepted · Phases 5 and 9.** Look at the lower half of the IOR 1.5 sphere. The reflected and refracted details darken and lose contrast. The studio local error is **0.7266** against 0.2000. The [sunlit view](GIOpenGates/dielectrics-sun-sphere-ior-1-5.png) also fails at **0.6445**.

![Studio IOR 1.5 sphere showing missing brightness below the midline in ZenApp](GIOpenGates/dielectrics-studio-sphere-ior-1-5.png)

Build 17 measured the 16×16 refracted floor patch near (888, 296) at linear RGB **(0.0586, 0.0589, 0.0571)** against **(0.1208, 0.1297, 0.1241)**. The earlier attempt to restore that energy caused flashes on reversal and was reverted. [Glass reversal measurements](GIVerificationRoadmap.md#glass-reversal-control)

**Technical follow-up.** The measured energy deficit remains documented. If transport changes, compare endpoint radiance with the final linear HDR patch and repeat the moving glass control.

### Polished metal

**Appearance accepted · Phases 5 and 8.** The small colored sphere and its shadow on the lower left of the reflection lose detail. The sunlit crop has **0.6914** local error and **0.5156** p99 FLIP, above 0.2000 and 0.3000. The separate native studio result appears in the table above.

![Polished metal in sunlight with the reflected colored sphere and floor shadow softened in ZenApp](GIOpenGates/metals-sun-sphere-metal-polished.png)

**Regression control.** Preserve the reflected object and contact shadow when changing cached lighting or filtering. Check the stationary and moving mirror views together.

### Rough reflections and the mapped floor

**Appearance accepted · Phases 5 and 8.** On the 0.08 tile the bright reflected features spread and merge. Local error reaches **0.9102** against 0.2000. The 99.5th-percentile channel difference is **103** against 48 levels.

![Roughness 0.08 tile showing wider, merged highlights in the engine compared with Mitsuba](GIOpenGates/roughness-studio-tile-r08.png)

On the [normal-mapped floor](GIOpenGates/floor-sun-glossy-stone-floor.png), the masked local error reaches **0.7111** and SSIM falls to **0.8795**. Use matched raw and filtered specular signals to distinguish sampling error from reconstruction blur.

**Regression control.** Track highlight width, local contrast and energy when changing the reflection path. Keep the stationary shimmer regression passing.

## Temporal checks

### MaterialPlayground camera strafes

**PG03 · `metal_strafe` · 1920×1080.** The camera starts at the reported eye `[-0.3399679, -0.08545074, 0.055676907]` and target `[0.70404977, -0.50761294, 0.015153268]`. The replay translates both sideways at a 70° vertical field of view. Each comparison pairs the last moving frame with the same projection and view 16 frames later. ZenApp ran on a private desktop with hardware tracing, one sample per pixel, ReSTIR, REBLUR, TAA off and Vulkan synchronization validation enabled.

![Left and right strafes beside the polished sphere, showing the original flashes, the fixed moving frame and the fixed hold](GIOpenGates/metal-strafe.png)

| Moving frame and hold | Peak floor pixel before | Peak floor pixel after | Peak 8×8 block at the lower rim after |
| --- | ---: | ---: | ---: |
| Left · F51 and F67 | 99.42 | 3.64 | 4.29 |
| Right · F104 and F120 | 81.77 | 3.93 | 7.65 |
| Limit in 8-bit display luminance | 12 | 12 | 8 |

Two effects coincided at the trailing edge of node 28.

- **Bright pixels on the exposed floor.** After refraction the diffuse path read the full-resolution sun. A single observation could dominate the newly revealed floor. With only the diffuse escape lookup changed, the red channel of the two raw sky samples fell from 18,992 to 2.01 and from 4,624 to 0.91. [Transport](../../ZenRender/Shaders/GI/receiver_hit_transport.glsl) now samples the full environment at the incoming lobe's roughness. This approximates the angular spread of refracted illumination and can soften sharp caustics. Straight paths retain analytic source separation.
- **Delayed reflected shadow.** REBLUR reads confidence at the previous coordinates. After the silhouette moves, those coordinates can contain a different receiver. [Guide preparation](../../ZenRayDenoiser/Shaders/Prepare.hlsl) rejects the old reflection when the receiver changes and the normal sweep exceeds the mirror filter's angular support. A separate left strafe at 0.001 world units per frame isolated the change with the mirror prefilter active in both builds. At (940, 579), reflection history fell from 22.88 frames to zero. The largest 8×8 change in the lower-left rim region fell from 20.15 to 3.80 levels between F56 and F72.

**Wider motion diagnostic.** At 0.001 and 0.0023 world units per frame, each of eight poses in each direction was compared with a separate hold. Within the captured region, 4 of 184,702 newly revealed floor pixels differed by over 12 levels. The largest difference was 15.64. In the first ten pixels inside the mirror, 1,591 of 153,600 differed by over 12, with a peak of 48.27. These are individual moving-to-held differences across the reflected scene. The regression scores coherent 8×8 changes at the lower rim. It does not establish pixel equality throughout the reflection.

The [PG03 regression](../../ZenTest/Playgrounds/PG03_MaterialPlayground/spec.py) uses the existing metal pixel and block limits. Local records in `build/checks/pg03-motion/` include the original and fixed reports under `pgbefore/` and `matched/`, the isolated sky samples in `spots.json` and the build and sweep checks in `verification.json`.

### Iridescence during early convergence

**Phases 8 and 9 · Recorded numerical miss.** At 640×360 the original `iridescence_static_sun` test fails on the 56,989-pixel sphere mask. The worst step occurs between F36 and F37 near (338, 309). The visual review found no perceptible flicker or shimmer.

![Maximum pixel step and jitter exceed 12 and 8 levels during the scored window and fall below both limits in later windows](GIOpenGates/iridescence.svg)

| Stationary window | Worst pixel step ≤ 12 | Worst jitter ≤ 8 | Interpretation |
| --- | ---: | ---: | --- |
| F36–55 | **20.67** | **8.26** | Original test fails |
| F97–192 | 11.09 | 4.72 | Later diagnostic |
| F361–408 | 5.78 | 2.89 | Later diagnostic |

Keep F36–55 as the scoring window. If visible flicker returns, trace the affected pixels through raw lighting, REBLUR and composition.

### Wall return and moving lights

| Case | Evidence | What would close it |
| --- | --- | --- |
| Sponza lit brick · Phase 8 · Provisional | At 960×540, F12/F73 p99 drift is **2.1404/2.0**, a 7.02% miss. | Recover the original limit with stable wall energy and contrast. Verify the specular guide and history confidence on the returning view. |
| Immediate TAA response · Phase 9 · Verified | On the revised default lamp replay, input changes of **+0.010201 / −0.011740** reached **+0.006968 / −0.008357** on the first display frame. | [Both step directions and settled-history controls](#lighting-and-display-history) passed the focused checks. |

### Recovery after a camera cut

**Historical build 16 comparison.** The 43° return below is continuous. Its reference was F8, which includes a different accumulation age. The [new matched controls](#continuous-turns-and-hard-cuts) separately measure continuous turns and true camera cuts.

![Camera return residuals across four scenes, with Harbor Ward Cyberpunk highest throughout recovery](GIOpenGates/camera-return.svg)

Harbor Ward Cyberpunk fell from **42.04** levels at F81 to **15.27** at F105 against F8. At F105, **0.508%** of pixels still differed by more than 20 levels. [Earlier paths and frame IDs](GIVerificationRoadmap.md#phase-10-qualification-record)

### Closed control for stationary metals

**Keep this regression passing.** The 1920×1080 `metal_hold` view reproduces the reported pose with a fitted camera, Kloofendal HDR and the imported lantern. Its test measures the largest 8×8 interior brightness span over 20 captured frames and the largest individual pixel step in the F112–120 burst.

| Node | Surface | Block span before → after · limit 8 | Pixel step before → after · limit 12 |
| --- | --- | ---: | ---: |
| 28 | Polished metal | 66.83 → **4.98** | 52.05 → **2.72** |
| 29 | Rough metal | 20.45 → **1.17** | 7.55 → **2.20** |
| 36 | Iridescent metal | 111.33 → **5.84** | 3.20 → **2.99** |

| Before the fix | After the fix |
| --- | --- |
| ![Temporal variation before the fix](GIOpenGates/metal-hold-before.png) | ![Temporal variation after the fix](GIOpenGates/metal-hold-after.png) |

These companion maps come from a separate 48-frame diagnostic at the fitted pose over F97–192. Brighter pixels indicate more variation. Both maps use luminance standard deviation ×16, clipped to 255. The table uses the regression’s own samples and masks.

## Architecture

[Current evidence and decisions](#reconstruction-and-ownership) cover the original access, visibility, weak-channel, unaffected-history, reconstruction, display and submission questions. The [ownership record](GIFrameArchitecture.md#phase-10-correctness-follow-up) identifies each producer, consumer and lifetime. Presentation latency remains outside this correctness check.

## All static misses

**All 29 static differences were accepted in the visual review.** Each region link opens the original comparison sheet. The numerical band and the review decision are recorded separately. The two temporal failures are [listed separately](#temporal-checks).

| Metric | Original threshold | Meaning |
| --- | ---: | --- |
| Local / global | ≤ 0.2000 / 0.0500 | Fraction of masked pixels with any sRGB channel off by more than 24 levels, in the worst eligible 16×16 block or the entire mask |
| Mean / p99 FLIP | ≤ 0.0950 / 0.3000 | Average and 99th-percentile perceptual error |
| SSIM | ≥ 0.9000 | Structural similarity |
| p99.5 | ≤ 48 | 99.5th percentile of the largest absolute channel difference per pixel, in 8-bit levels |

### PG03 under studio light

| View | Comparison sheet | Failed measurements | Original band | Visual review |
| --- | --- | --- | --- | --- |
| Metals | [Full frame](GIOpenGates/metals-studio-frame.png) | Local 0.2305 | Deferred | Accepted |
| Dielectrics | [Full frame](GIOpenGates/dielectrics-studio-frame.png) | Local 0.7266 | Open | Accepted |
| Dielectrics | [IOR 2.0](GIOpenGates/dielectrics-studio-sphere-high-ior-2.png) | p99 FLIP 0.3301 · Local 0.2734 · p99.5 52 | Open | Accepted |
| Dielectrics | [IOR 1.5](GIOpenGates/dielectrics-studio-sphere-ior-1-5.png) | p99 FLIP 0.3961 · Local 0.7266 · Global 0.0519 · p99.5 59 | Open | Accepted |
| Cards and emission | [Full frame](GIOpenGates/cards-studio-frame.png) | Local 0.4922 | Open | Accepted |
| Transmission | [Full frame](GIOpenGates/transmission-studio-frame.png) | Local 0.3242 | Open | Accepted |
| Transmission | [Diffuse transmission](GIOpenGates/transmission-studio-pane-diffuse-trans.png) | Mean FLIP 0.1270 | Open | Accepted |
| Transmission | [Rough thin pane](GIOpenGates/transmission-studio-pane-thin-rough.png) | Mean FLIP 0.1065 | Deferred | Accepted |
| Transmission | [Beer slab](GIOpenGates/transmission-studio-slab-closed-beer.png) | Mean FLIP 0.0955 | Provisional | Accepted |
| Transmission | [Scaled slab](GIOpenGates/transmission-studio-slab-non-unit-scale.png) | p99.5 50 | Provisional | Accepted |
| Shells and lantern | [Full frame](GIOpenGates/shells-studio-frame.png) | Local 0.5938 | Open | Accepted |

### PG03 under Kloofendal sun

| View | Comparison sheet | Failed measurements | Original band | Visual review |
| --- | --- | --- | --- | --- |
| Metals | [Full frame](GIOpenGates/metals-sun-frame.png) | Mean FLIP 0.0964 · p99 FLIP 0.4347 · Local 1.0000 | Open | Accepted |
| Metals | [Polished metal](GIOpenGates/metals-sun-sphere-metal-polished.png) | p99 FLIP 0.5156 · Local 0.6914 · p99.5 49 | Open | Accepted |
| Dielectrics | [Full frame](GIOpenGates/dielectrics-sun-frame.png) | p99 FLIP 0.5231 · Local 1.0000 · p99.5 62 | Open | Accepted |
| Dielectrics | [IOR 2.0](GIOpenGates/dielectrics-sun-sphere-high-ior-2.png) | Mean FLIP 0.1157 · p99 FLIP 0.3241 · Local 0.3190 | Open | Accepted |
| Dielectrics | [IOR 1.5](GIOpenGates/dielectrics-sun-sphere-ior-1-5.png) | Mean FLIP 0.1139 · p99 FLIP 0.4690 · SSIM 0.8990 · Local 0.6445 · p99.5 59 | Open | Accepted |
| Cards and emission | [Full frame](GIOpenGates/cards-sun-frame.png) | Local 0.9018 | Open | Accepted |
| Transmission | [Full frame](GIOpenGates/transmission-sun-frame.png) | Local 0.7812 | Open | Accepted |
| Transmission | [Beer slab](GIOpenGates/transmission-sun-slab-closed-beer.png) | Mean FLIP 0.1073 · p99 FLIP 0.4201 | Open | Accepted |
| Shells and lantern | [Full frame](GIOpenGates/shells-sun-frame.png) | Local 0.5938 | Open | Accepted |
| Shells and lantern | [Lantern lower cap](GIOpenGates/shells-sun-lantern-cap-bot.png) | p99 FLIP 0.3182 | Provisional | Accepted |
| Shells and lantern | [Outer nested shell](GIOpenGates/shells-sun-nested-shell-outer.png) | Local 0.2773 | Open | Accepted |

### PG04 reflections

| View | Comparison sheet | Failed measurements | Original band | Visual review |
| --- | --- | --- | --- | --- |
| Roughness ladder | [Full frame](GIOpenGates/roughness-studio-frame.png) | Local 0.9102 | Open | Accepted |
| Roughness ladder | [Sphere 0.25](GIOpenGates/roughness-studio-sphere-r25.png) | Mean FLIP 0.1529 · p99 FLIP 0.4606 · SSIM 0.8795 · Local 0.4688 · Global 0.0542 | Open | Accepted |
| Roughness ladder | [Sphere 0.40](GIOpenGates/roughness-studio-sphere-r40.png) | Mean FLIP 0.1188 · p99 FLIP 0.3079 | Open | Accepted |
| Roughness ladder | [Tile 0.08](GIOpenGates/roughness-studio-tile-r08.png) | Mean FLIP 0.1155 · p99 FLIP 0.7538 · Local 0.9102 · p99.5 103 | Open | Accepted |
| Roughness ladder | [Tile 0.15](GIOpenGates/roughness-studio-tile-r15.png) | Mean FLIP 0.1270 | Open | Accepted |
| Normal-mapped floor | [Full frame](GIOpenGates/floor-sun-frame.png) | Local 0.4509 | Open | Accepted |
| Normal-mapped floor | [Glossy stone floor](GIOpenGates/floor-sun-glossy-stone-floor.png) | Mean FLIP 0.1053 · SSIM 0.8795 · Local 0.7111 | Open | Accepted |

## Sign-off

- [x] **Visual review · 26 December 2026.** The reviewed static differences are acceptable. No visible flicker or shimmer was reported.
- [x] **10A · Requested 1080p correctness checks.** Lighting response, tracking and reset behavior verified. The four held-out recovery paths remain diagnostics without numerical acceptance limits. The earlier iridescence and Sponza results remain in the historical record.
- [x] **10B · Scoped architecture checks.** Ownership, fragment access, reuse, reconstruction and execution modes checked. The optional biased spatial mode is excluded.
- [ ] **Phase 11.** Stopped before optimization. The full mixed-resolution PR suite, renewed static qualification and presentation measurements are outside this repeat.

### Evidence and scope

This is a snapshot of retained measurements. The latest standard run used Release ZenApp on an RTX 5080. It added the stationary metal check and the sunlit rough metal check moved to pass. No previously passing standard check regressed. All 20 unit tests and all 12 GPU tests passed across runs. The combined run timed out on `RenderCoreGPUTest` at 180 seconds. Its isolated rerun passed in 142.47 seconds with the same limit. Technical qualification remains open.

- [Roadmap and build 17 results](GIVerificationRoadmap.md#final-build-17-results) and [frame architecture](GIFrameArchitecture.md#phase-10-qualification) contain the earlier qualification decisions. The [cache access review](RadianceCacheModulePlan.md) describes the earlier fragment binding question.
- [PG03 test definitions](../../ZenTest/Playgrounds/PG03_MaterialPlayground/spec.py) and [score definitions](../../ZenTest/Runner/metrics.py) give the fixture and mask rules.
- Local records under `build/checks/pg03-shimmer/` include `final-pr/visual/report.json`, `verification.json` and `sun_long/iridescence.json`. ZenApp SHA-256 starts with `c789fe54a5e1` and the standard report’s shader hash starts with `fbafaa924260`.
- Earlier records under `build/checks/gi-roadmap/` include `phase10-final/report.json`, `energy17.log`, `guides2/scores16.log` and `guides2/restir-review.md`. The pictures are retained comparison sheets and diagnostic maps. The two charts use the recorded measurements. No raw frame dumps are required to read this document.
