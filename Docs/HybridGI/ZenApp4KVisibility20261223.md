# Native 4K secondary visibility on the RTX 5080

The [RTXGI comparison](RTXGIBistro20261223.md) identified a large volume of visibility work in ZenApp. The [restored control](../../build/gi-4k-5ec349ec/visbase.json) matches the [accepted queue implementation](ZenApp4KReflections20261223.md), its configuration and all 337 shaders. Both 30 and 60 FPS gates remain open. Results here use the same full-rate diffuse and specular trials, continuation and visibility budgets, random dimensions, estimator, TAA, temporal ReSTIR, diffuse cache and REBLUR.

## What actually traversed

I measured the binary query after [scene clipping](../../ZenRender/Shaders/GI/hardware_ray_interval.glsl). The instrumented build traced the original segment even when the hint predicted occlusion. It counted [selected-hit light queries](../../ZenRender/Shaders/GI/diffuse_hit_lighting.glsl) from diffuse, first and terminal specular shading. [Temporal reuse](../../ZenRender/Shaders/GI/per_pixel_restir.glsl) tests the previous winner from the current receiver and also tests the fresh hit from the previous receiver for the reverse density. Primary rays, receiver shadows and sparse cache updates are outside these counts.

The [per-stage counters](../../build/gi-4k-5ec349ec/vischeck-events.csv) cover eight visible frames per launch after 128 hidden frames. Each traversal column gives millions of queries / blocked results per frame. The last column gives the mean elapsed subgroup clock ticks across the binary query, in the same order as the three columns. These intervals include candidate processing, waits and concurrent scheduling. They cannot be summed to give GPU frame time.

| View | Selected light | Reconnect | Reverse | Ticks per active subgroup |
| --- | ---: | ---: | ---: | ---: |
| Bistro fixed | 10.375 / 8.921 | 5.567 / 0.034 | 5.470 / 0.052 | 27,589 / 28,360 / 30,023 |
| New fixed | 9.819 / 7.265 | 6.285 / 0.031 | 5.376 / 0.037 | 6,383 / 6,726 / 6,960 |
| Cyberpunk fixed | 12.983 / 10.135 | 6.494 / 0.025 | 5.677 / 0.031 | 6,514 / 6,237 / 6,625 |
| Bistro moving | 10.566 / 9.120 | 5.741 / 0.029 | 5.633 / 0.045 | 27,408 / 28,155 / 29,627 |
| New moving | 9.819 / 7.265 | 0.787 / 0.004 | 0.670 / 0.005 | 6,499 / 6,734 / 6,974 |
| Cyberpunk moving | 12.996 / 10.147 | 0.814 / 0.002 | 0.709 / 0.004 | 6,546 / 6,140 / 6,574 |

Only the first of eight city route frames entered these temporal visibility branches. [History eligibility](../../ZenRender/Source/Features/GI/PerPixelLighting.cpp) requires the same recorded lighting revision. Both routes include light animation. These counts describe the sampled windows only. No selected reconnection had an exactly equal offset origin in the 48 frames. Treating nearby endpoints as interchangeable would weaken visibility.

## One opaque blocker per active subgroup

The [experiment](../../build/gi-4k-5ec349ec/screen-source/vispilot/ZenRender/Shaders/GI/hardware_ray_query.glsl) takes the first active lane's committed shadow hit. The [geometry builder](../../build/gi-4k-5ec349ec/screen-source/vispilot/ZenRender/Source/Scene/SceneRayQuery.cpp) uses an unused metadata word to mark valid, non-fixture geometry classified opaque by the BLAS builder. This excludes masked, blended and transmitting materials even when a micromap accepts the pilot hit. No key or triangle survives the subgroup. The original query uses the shadow-caster mask and accepts both faces. The retest uses the current lane's origin, direction and clipped endpoint with the corresponding two-sided intersection. Uncertain transforms, grazing angles, edges, endpoints, invalid hints and all layered paths retain hardware traversal. No extra queue or workgroup barrier was added.

Across 926,260,152 calls, 926,260,078 reached traversal. The [reference check](../../build/gi-4k-5ec349ec/vischeck-means.csv) found **zero false occlusions among 15,654,016 proposed skips**. Parity applies to the measured samples. It required 22,051,286 committed-hit metadata lookups, 20,968,742 eligible triangle loads and 383,550,462 interior tests. These are logical accesses, independent of physical cache hits. Only 1.69% of traversals could be avoided. Temporal tests almost always saw an open segment.

| View | Light retests M | Light skip % | All queries skipped % | Active lanes during light queries → retests % | Diffuse cache key hit % |
| --- | ---: | ---: | ---: | ---: | ---: |
| Bistro fixed | 7.70 | 0.86 | 0.42 | 63.0 → 60.7 | 99.07 |
| New fixed | 6.62 | 2.69 | 1.23 | 53.5 → 51.4 | 98.74 |
| Cyberpunk fixed | 9.42 | 4.63 | 2.39 | 60.9 → 59.6 | 98.49 |
| Bistro moving | 7.96 | 1.30 | 0.63 | 63.2 → 60.7 | 99.08 |
| New moving | 6.62 | 2.69 | 2.34 | 53.5 → 51.4 | 98.74 |
| Cyberpunk moving | 9.43 | 4.62 | 4.13 | 60.8 → 59.5 | 98.52 |

Branch fill counts only subgroups entering each branch. Nsight's active lanes are instruction-weighted. A successful [diffuse cache](../../ZenRender/Shaders/GI/diffuse_cache.glsl) lookup supplies incident finite diffuse light divided by π. The high hit rate cannot justify skipping direct, sky, emission or glossy work. RTXGI's SHaRC can terminate on outgoing radiance because its stored quantity and estimator differ.

## Reject the shared hint

[Release timing build](../../build/gi-4k-5ec349ec/vispilot.json) with the probe and shader clock removed. Present cells show mean / p95 in ms from the first matched pair. The GPU columns show medians in ms at about 2,293 MHz. Each arrow runs from the control to the experiment.

| View | Ordinary present | GPU frame | Diffuse shade | First specular | Last specular |
| --- | ---: | ---: | ---: | ---: | ---: |
| Bistro fixed | 47.91 / 62.04 → 53.61 / 68.11 | 55.09 → 61.30 | 13.90 → 18.65 | 10.31 → 12.22 | 2.08 → 2.22 |
| New fixed | 36.57 / 42.02 → 40.79 / 53.16 | 41.21 → 44.27 | 7.27 → 9.89 | 7.19 → 8.08 | 2.87 → 2.86 |
| Cyberpunk fixed | 38.94 / 42.77 → 44.31 / 58.49 | 49.14 → 49.52 | 11.83 → 11.30 | 8.72 → 9.56 | 5.52 → 5.68 |
| Bistro moving | 39.14 / 49.75 → 46.54 / 70.09 | 54.89 → 61.94 | 14.34 → 18.80 | 10.19 → 12.12 | 2.55 → 2.71 |
| New moving | 35.37 / 40.89 → 38.07 / 48.49 | 39.28 → 42.70 | 5.61 → 6.98 | 6.95 → 7.79 | 2.86 → 3.06 |
| Cyberpunk moving | 39.23 / 44.14 → 43.52 / 55.98 | 44.38 → 58.89 | 7.87 → 15.16 | 7.88 → 13.58 | 5.35 → 5.37 |

The pilot adds a dependent traversal before other lanes can fall back. Almost all still need to trace. In fixed Bistro, active lanes went from 68.5% to 64.6% in diffuse and from 48.7% to 46.6% in first specular. Warp activity fell from 29.2% to 27.0% and 27.6% to 24.0%, while registers rose from 118 to 128 and 128 to 162. The terminal shader stayed at 122 registers. Sampled local sectors in these three stages had zero medians in both Bistro captures. Spills could not be identified separately. Frame traffic rose from 14.66 to 14.77 GB. These measurements cannot isolate the cost of each change. Cyberpunk moving shows an especially large slowdown within the captured segment. Its ordinary full-route mean rose by 4.29 ms.

Peak device-local allocations stayed at 13.53 / 8.65 / 8.57 GiB. The second fixed runs with the hint averaged 51.08 / 39.27 / 41.78 ms. Both diagnostic and timing builds ran with required Vulkan validation in Bistro. PG08 passed 3/3 at 1080p. At the requested change of priority, the visual suite stopped during PG03 between child jobs. PG01 passed and PG02 passed 12/15. The motion captures were saved without a fresh control comparison. No image or motion sign-off is claimed. The proposed light-table follow-up was cancelled before launch.

The [restoration](../../build/gi-4k-5ec349ec/visreturn-safe.log) rebuilt all Release targets. [Source and shader verification](../../build/gi-4k-5ec349ec/visreturn.json) matched the control, including 337 shader hashes. The relinked executable has a new SHA-256. [Evidence archive](../../build/gi-4k-5ec349ec/visibility-evidence.zip) includes the manifests, measured counters, logs, experimental sources and raw trace identities.

## Measurement protocol

Release ZenApp ran in place on Windows with Vulkan hardware RT, driver 621.47, fullscreen, threaded RHI, GPU culling, fixed step, VSync and UI off, async compute off. Actual framebuffer, render and GI extents were all 3840 × 2160. No scaling or generated frames. Scene packages, model inputs, settings, routes and binary identities are in the build manifests. No reference repository was modified.

* [Ordinary presentation](../../build/gi-4k-5ec349ec/visibility-runs.csv) uses QPC at successful Vulkan present calls with profiling and validation off. Fixed intervals end at frames 101–300. Routes exclude frame one and cover 335 Bistro intervals and 2,069 in each city. Percentiles use zero-based rank floor((n−1)p). These are application intervals. Displayed intervals, drops and display latency remain unverified.
* [Nsight Graphics GPU Trace](../../build/gi-4k-5ec349ec/visibility-nsight.csv) ran separately with [the project profiler](../../Tools/profile_hybrid_gi.py), base clocks, 150-present trigger and 12 frames per view. Moving traces cover short sections of the saved routes. City traces include the matching light keys. Stage times sum strips per frame before taking medians. Counter percentages use duration weighting across strips. Overlapping markers cannot be added to estimate total savings.
* [Device allocations and waits](../../build/gi-4k-5ec349ec/visibility-memory.csv) come from separate profiled launches. Board peaks in the ordinary ledger include other processes. [Pipeline statistics](../../build/gi-4k-5ec349ec/visibility-stats.csv) use a separate diagnostic launch.
