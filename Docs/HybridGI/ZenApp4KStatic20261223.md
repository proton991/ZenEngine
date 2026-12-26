# Bounded static BLAS grouping in ZenApp

## Retention decision

The user accepted the Cyberpunk travel regression in exchange for repeated Bistro savings. The [initial experiments](ZenApp4KAcceleration20261223.md) tested both a common decoder and separate layouts. The retained implementation uses **separate layout pipelines**. The 30 and 60 FPS milestones remain open. This decision applies to the performance tradeoff only. All quality thresholds remain unchanged.

The [restoration check](../../build/gi-4k-5ec349ec/retain.py) verified the original bytes and successive changes for 14 paths against the archive before applying them. The [new source snapshot](../../build/gi-4k-5ec349ec/retaincheck-pin/files.json) includes the launch override and the extended integration tests. The Release [build manifest](../../build/gi-4k-5ec349ec/retaincheck.json) records the ZenApp SHA-256 as `25a9ac743ca3388ef690d473cb290a45a3c8e9b1ad1e502c982f454fa2502bee`. The rebuilt 337 shader binaries match the separate-layout screen.

## Selection and fallback

- In [ZenApp](../../ZenApp/Main.cpp), `--static-blas-grouping=0` requests the original per-mesh policy. The default, `--static-blas-grouping=1`, permits grouping. It does not force a group or change stored setups. [VisibilityFeature](../../ZenRender/Source/Features/GI/VisibilityFeature.cpp) passes that policy to [SceneRayQuery](../../ZenRender/Source/Scene/SceneRayQuery.cpp). See the [off](../../build/gi-4k-5ec349ec/retainstatic-off-Bistro/launch.log) and [on](../../build/gi-4k-5ec349ec/retainstatic-on-Bistro/launch.log) validation runs.
- The first snapshot must have no explicit acceleration memory budget, one placement per physical input structure, static instance masks and unpaged geometry. Only identical transform bits and ray masks share a group. Ordering within a placement uses the longest scene axis. Merged groups respect hardware geometry and primitive limits and a cap of 524,288 triangles. Input meshes stay intact. If the candidate cannot reduce the structure count, the original build descriptions and shaders remain active.
- Bistro formed 44 BLASes from 1,296, retaining 1,591 geometry entries. The largest was 521,038 triangles. The largest BLAS build scratch requirement was 26,239,488 bytes. Both city scenes used individual structures. The selection has no dependency on scene names.
- [RayTriangle](../../ZenRender/Shaders/GI/scene_ray_inputs.glsl) reads the original primitive base, material, logical instance and renderable from grouped geometry metadata. The original path keeps the logical instance in the TLAS custom index. The shader selected for a generation matches the metadata and TLAS bound for that generation. Each input geometry keeps its own indices, opacity flags and micromap reference. [Inline hits](../../ZenRender/Shaders/GI/hardware_ray_query.glsl), [any-hit](../../ZenRender/Shaders/GI/ray_alpha.glsl) and [deferred hit reconstruction](../../ZenRender/Shaders/GI/receiver_hit_transport.glsl) share that decoder.
- [Stock shader registration](../../ZenRender/Source/Renderer/ShaderPrograms.cpp) specializes constant 11. External programs can use the default decoder for either layout. The [compiler sample](../../build/gi-4k-5ec349ec/solid-cost.csv) registered 100 additional program names using the existing module set. The module set grew by 39,264 bytes over the common decoder. Eleven of 29 observed programs used the grouped layout on Bistro, zero of 35 on either city. Registration count and the number of created native pipelines are distinct.
- Grouped BLASes disable updates for both sizing and recording. A geometry or surface edit builds individual structures. A grouped structure cannot supply an in-place refit or a single mesh's opacity mapping. Selection changes publish on accepted submission. Discarded recordings leave the previous generation selected. The existing reference, slot and deferred release rules protect TLAS, BLAS, metadata, scratch and micromap lifetimes until GPU completion. A later per-mesh deformation can reuse or refit that mesh under the usual constraints.

## Original repeated runs

The [history](../../build/gi-4k-5ec349ec/retain-history.csv) averages two run means and, separately, two per-run p95 values from the [present ledger](../../build/gi-4k-5ec349ec/solid-presents.csv). The controls are solidbase and solidcontrol. The candidate runs are solidlayout 1 and 2. Values are milliseconds at normal clocks. Positive differences indicate slower frames.

| Workload | Control mean / p95 | Separate layouts mean / p95 | Mean change |
|---|---:|---:|---:|
| Bistro fixed | 46.59 / 50.33 | 40.94 / 46.50 | −12.13% |
| Bistro walk | 39.71 / 50.62 | 36.76 / 46.26 | −7.43% |
| New fixed | 37.59 / 48.88 | 35.18 / 37.19 | −6.41% |
| New travel | 35.34 / 41.40 | 33.60 / 36.62 | −4.91% |
| Cyberpunk fixed | 42.21 / 56.01 | 41.48 / 49.32 | −1.73% |
| Cyberpunk travel | 38.31 / 41.94 | 39.20 / 41.98 | +2.32% |

Cyberpunk travel took 38.89 and 39.52 ms versus controls of 37.96 and 38.66 ms. Both repetitions were slower. Its average p95 increased by 0.04 ms. No merges took place in either city. The data does not establish a cause for the city differences. Individual p95 values varied substantially, including a slower first fixed Bistro p95 versus the last control.

## Rebuilt candidate at native 4K

Release ZenApp on the RTX 5080, threaded Vulkan hardware ray tracing, fullscreen, fixed step, TAA, REBLUR, one sample per eligible lobe, ReSTIR, diffuse cache and GPU culling. VSync, async compute and validation were off during normal-clock measurement. All three measured extents were 3840×2160. No upscaling or frame generation. There were 128 hidden warm-up frames. Fixed scoring used visible frames 101–300. Motion covered every interval from frame 2 through the end of each path. Times are application present intervals measured by the lightweight layer. The [ledger](../../build/gi-4k-5ec349ec/retain-presents.csv) links each sample stream to its command, setup and executable hashes. Each gap uses unrounded mean / p95 minus the exact frame budget in milliseconds.

| Workload | FPS | Mean / p95 / p99 ms | Over 30 FPS budget | Gap to 30 | Gap to 60 |
|---|---:|---:|---:|---:|---:|
| Bistro fixed | 24.55 | 40.73 / 47.31 / 47.92 | 200/200 | +7.40 / +13.98 | +24.07 / +30.64 |
| Bistro walk | 27.28 | 36.65 / 44.55 / 46.32 | 225/335 | +3.32 / +11.22 | +19.98 / +27.89 |
| New fixed | 26.49 | 37.75 / 51.05 / 70.13 | 168/200 | +4.41 / +17.71 | +21.08 / +34.38 |
| New travel | 29.47 | 33.93 / 36.84 / 41.95 | 1,259/2,069 | +0.59 / +3.51 | +17.26 / +20.18 |
| Cyberpunk fixed | 25.37 | 39.42 / 43.36 / 48.36 | 197/200 | +6.08 / +10.02 | +22.75 / +26.69 |
| Cyberpunk travel | 25.49 | 39.23 / 42.27 / 47.43 | 2,057/2,069 | +5.90 / +8.93 | +22.57 / +25.60 |

The [same-executable Bistro comparison](../../build/gi-4k-5ec349ec/retain-toggle.csv) ran the opt-out first for the fixed view and last for motion. The opt-out averaged 48.53 / 65.01 ms mean / p95 fixed and 40.34 / 50.49 ms moving. Grouping saved 7.80 and 3.69 ms respectively on the means. The large fixed control tail warrants caution. The direction of the mean change agrees with the earlier repeats. New travel's longest run over budget was 86 intervals. **No view passed either milestone.**

## Integration and quality

[Twelve focused GPU cases](../../build/gi-4k-5ec349ec/retaincheck-narrow.log) passed across the inline/threaded and async on/off combinations. The [grouped triangle test](../../ZenTest/RenderCore/GPU/SceneGeometryAndTLASTests.cpp) pairs a masked hole with an opaque hit, checks both query paths and the physical-to-logical mapping, declines a replacement with one member disabled, then checks a transform edit and vertex refit. The [two-cell test](../../ZenTest/RenderCore/GPU/Modules/WorldStreamingTests.inl) reuses the adjacent-world fixture. A ray at the east model misses, hits the streamed material and misses again after actual eviction. The TLAS references one, two and one BLASes respectively, with zero BLAS updates. This tests the paged fallback. The grouped transition has its own coverage. The raster-only fixture logs its pre-existing missing-skybox-renderer diagnostic. The new hardware test initializes the renderer server. No Vulkan VUID was logged by the focused run.

[Policy checks, 20 unit targets and 12 GPU targets](../../build/gi-4k-5ec349ec/retaincheck-pr.log) passed in the full execution matrix. [PG08](../../build/gi-4k-5ec349ec/retaincheck-perf/report.html) passed 3/3. The [standard visual run](../../build/gi-4k-5ec349ec/retaincheck-pr/visual/report.html) failed 71/182, with no changed pass/fail outcomes or failure categories against the retained reference or P0. PG02 failed three, PG03 failed 57, PG04 failed seven and PG06 failed four. PG05 passed 18/18. Numeric results changed on 96 checks versus the retained reference. The [oracle comparison](../../build/gi-4k-5ec349ec/retaincheck-quality.csv) preserves thresholds and individual results. Visual acceptance remains open.

The [separate REBLUR run](../../build/gi-4k-5ec349ec/retaincheck-reblur/report.html) passed 145/182. The reference passed 144/182. There were no new failures. PG02 wide_box right_green_wall moved from 0.095290 to 0.094513 mean FLIP against the unchanged 0.095 limit. This single marginal pass is insufficient evidence of a quality improvement. Numeric values changed on 156 checks. The [per-check record](../../build/gi-4k-5ec349ec/retaincheck-oracles.csv) includes metric pairs and failure reasons.

## Native image comparisons

The Bistro comparison used a 512×512 diagnostic crop within native 3840×2160 images, preserving jitter and sampling indices. It covered [eight fixed frames](../../build/gi-4k-5ec349ec/retaincheck-fixedimage-angles.csv), [three moving triplets](../../build/gi-4k-5ec349ec/retaincheck-routeimage-angles.csv) and [nine frames around a light toggle](../../build/gi-4k-5ec349ec/retaincheck-toggle-angles.csv). Receiver guides were bitwise equal. Direct lighting matched in all three crops. The [capture tool](../../Tools/compare_diffuse_gi.py) independently reproduced all 15 fixed diffuse bins.

| Sample | Raw diffuse mean change | Filtered mean change | Filtered temporal variance change |
|---|---:|---:|---:|
| Fixed | −0.00004% | −0.00867% | −0.01780% |
| Moving | +0.00005% | −0.00720% | — |
| Light toggle | −0.00080% | −0.00789% | — |

Fixed filtered energy differed by −0.00770% at grazing angles and −0.00921% front-facing. Stable-pixel variance changed by −0.04772% and −0.01560%, respectively. At frames 65 and 89, the [full-image linear RMS differences](../../build/gi-4k-5ec349ec/retaincheck-crop.csv) were 0.0000994 and 0.0001160. Across 810 [revealed samples](../../build/gi-4k-5ec349ec/retain-route.csv), filtered energy changed by +0.01890%. The [partition check](../../build/gi-4k-5ec349ec/retain-wall.csv) found identical raw samples on the lit and dark sides. Filtered dark-side mean changed from 0.000009878 to 0.000009874. These observations cover the captured regions and frames only.

## Startup investigation

In the [standard PG03 runs](../../build/gi-4k-5ec349ec/retain-startup.csv), median time from window open to scene ready across 24 launches was 10.145 seconds versus 0.158 seconds on the prior common decoder. That earlier build also had one launch above ten seconds. All PG03 launches on the rebuilt separate layout took at least 9.89 seconds in this interval. PG03 takes place at the suite's 1920×1080 resolution and does not count toward native 4K performance.

The [same-binary startup test](../../build/gi-4k-5ec349ec/retain-precaching.csv) replayed the polished dolly view with grouping off, on, on and off. The RHI worker reported 9.564, 9.613, 9.539 and 9.622 seconds in pipeline work, respectively, during startup. Grouping changed 59 structures to five in the two middle runs. Turning off grouping retained the same registered shader set and selected the per-mesh layout. It did not remove the delay. This comparison isolates the physical merge and pipeline selection from common startup work. It cannot distinguish changed shader code from system or driver cache behavior.

## Memory and CPU diagnostics

The [profiled runs](../../build/gi-4k-5ec349ec/retain-memory.csv) used the same fixed views in separate launches with ZenApp profiling enabled. The device-local peak includes startup. The transient and acceleration categories show maximum sampled allocation over visible frames. Peak above steady is the difference between the device high-water mark and median steady allocation. These quantities overlap. Minimum free uses the heap budget and usage during scoring.

| Scene | Steady / peak GiB | Peak above steady MiB | Transient MiB | Acceleration MiB | Min free GiB |
|---|---:|---:|---:|---:|---:|
| Bistro | 11.94 / 13.74 | 1,848.75 | 4,304.30 | 637.11 | 2.07 |
| New | 6.81 / 8.65 | 1,880.63 | 4,336.76 | 104.50 | 7.67 |
| Cyberpunk | 6.67 / 8.57 | 1,944.38 | 4,479.14 | 26.92 | 7.81 |

Bistro's steady and peak allocations each grew by 215.80 MiB. The acceleration category grew by 85.93 MiB. The transient category held steady. Reported pipeline creation work during startup was 84, 102 and 101 ms, respectively. The ten-second PG03 startup delay did not appear on these three native scenes.

Median graph compile / worker translation / frame completion wait were 3.69 / 0.97 / 27.60 ms in Bistro, 7.55 / 7.42 / 12.13 ms in New and 8.14 / 7.42 / 14.71 ms in Cyberpunk. CPU and GPU work overlap. The large city translation cost motivates a bounded ordered draw experiment following the [opaque ownership analysis](ZenApp4KPrimary20261223.md).

## GPU traces on the retained layout

[Nsight Graphics](../../build/gi-4k-5ec349ec/retain-nsight.csv) collected 12 base-clock frames after 150 presents through Tools/profile_hybrid_gi.py. Numbers are milliseconds. Trace p95 uses the eleventh sorted sample. The reference column uses the earlier ungrouped visbase traces. Each route trace covers a short section of travel. Individual marker medians can overlap and are unsuitable for predicting a new frame time by addition.

| Workload | Reference GPU median | Retained GPU median / p95 | Diffuse trace / shade | Specular trace / shade / last | ForwardOpaque |
|---|---:|---:|---:|---:|---:|
| Bistro fixed | 55.09 | 48.88 / 50.71 | 3.73 / 12.23 | 3.91 / 9.50 / 1.87 | — |
| Bistro walk | 54.89 | 48.77 / 50.84 | 3.97 / 12.48 | 3.55 / 9.36 / 1.95 | — |
| New fixed | 41.21 | 41.04 / 42.10 | 1.53 / 7.66 | 1.57 / 6.89 / 2.70 | 3.81 |
| New travel | 39.28 | 40.56 / 41.81 | 1.69 / 6.00 | 1.60 / 7.18 / 2.67 | 3.79 |
| Cyberpunk fixed | 49.14 | 46.10 / 47.59 | 1.55 / 9.67 | 1.52 / 7.91 / 5.46 | 5.33 |
| Cyberpunk travel | 44.38 | 45.79 / 46.68 | 1.55 / 8.23 | 1.53 / 8.12 / 5.64 | 5.27 |

Both Bistro GPU medians fell by more than 6 ms. The two short city travel medians rose. New travel improved in the longer application runs. The short trace window alone cannot characterize a whole route. The retained measurements freeze the starting point for the next opaque pass experiment.

## City images and evidence

The [city image comparison](../../build/gi-4k-5ec349ec/retaincheck-matched.csv) covers four fixed and five moving frames per scene. Against rebstrip fixed and samewave moving, the measured diffuse, specular and receiver guide crops matched. Maximum full-image display RMS / peak differences in levels were 0.106 / 5 and 0.316 / 63 for New and 0.157 / 19 and 0.744 / 75 for Cyberpunk. The [same-executable route repeat](../../build/gi-4k-5ec349ec/retaincheck-retainrepeat-signals.csv) reached 0.381 / 62 and 0.757 / 75. Similar variation without a code change limits attribution. It does not establish equality of the displayed images.

The [retained evidence archive](../../build/gi-4k-5ec349ec/retained-evidence.zip) preserves the program and input manifests, source snapshot, controls, samples, tests, image metrics and trace exports. [Native trace identities](../../build/gi-4k-5ec349ec/retained-evidence-traces.csv) cover the separate Nsight captures. Raw images and trace binaries remain outside the archive. The startup investigation stops at the measured pipeline work. The streaming and grouped edit checks above used the small integration fixtures. The full-size Bistro memory figures cover initial build and steady frames. There is no measurement of a large live-edit overlap peak.
