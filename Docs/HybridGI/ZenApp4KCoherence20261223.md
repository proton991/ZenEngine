# Native 4K hit shading and ray coherence

The [validated reflection build](ZenApp4KReflections20261223.md) is the control. The [CPU and RDG experiment](ZenApp4KScheduling20261223.md) ended before these runs. The decision criterion is a repeatable improvement in whole-frame time with preserved quality, motion tails and memory. Lane utilization helps locate wasted work. An increase alone does not qualify a change.

## Reference implementations inspected

These are observations from the two local trees. Both were read only. The experiments use ZenEngine's own material, sampling, visibility and history functions.

### Unreal Engine 5.9.0

Local checkout `E:\Dev\UE5`, `ue5-main` at `821fa3e7e3e5c66ddcd2d66d0603704f52e09fcc`. Version from `Engine/Build/Build.version`. The C++ paths below are relative to `Engine/Source/Runtime/Renderer/Private/Lumen` and shaders to `Engine/Shaders/Private/Lumen`.

* `LumenReflectionHardwareRayTracing.cpp` lines 39–44 and 633–653 enable material bucketing by default through `r.Lumen.Reflections.HardwareRayTracing.BucketMaterials`. The hit-lighting pass requests sorting in `LumenReflections::CompactTraces`. The shader execution reordering permutation is chosen separately according to support.
* `LumenReflectionTracing.cpp` lines 95–110 and 888–1031 define `r.Lumen.Reflections.TraceCompaction.GroupSizeInTraceTiles` and `r.Lumen.Reflections.TraceCompaction.WaveOps` with defaults 16 and 1. Compaction emits 32-bit packed coordinates. When sorting runs, the sorted buffer replaces the input before creating the shader resource view. `LumenReflectionTracing.usf` uses wave prefix counts or a shared-memory fallback. Its `ReflectionSortTracesByMaterialCS` groups coordinates in local bins keyed by material ID.
* `LumenReflectionHardwareRayTracing.usf` lines 112–159, 236–249 and 413 complete the data flow. The consumer checks the allocator, decodes the indexed coordinate, recovers screen and ray state, and calls `TraceAndCalculateRayTracedLighting` for hit lighting. The surface cache path records a material shader index and flags for the later pass. In `LumenHardwareRayTracingPlatformCommon.ush`, `TraceLumenShadingRay` uses an NVIDIA hit object, reorder and invoke when enabled. UE's surface-cache retrace, platform controls and material shader indices are specific to that renderer.

### NVIDIA RTXGI 2.9.0

Local checkout `E:\Dev\RTXGI`, `main` at `04372d7f91bb3a0444f9fd95d3f34381ea4e3b39`. The revision message identifies v2.9.0. Paths below start at `Samples`.

* `IndirectDiffuse/GlobalCb.h` selects `SHADOW_RAY_USE_RAY_QUERY` by default. In `IndirectDiffuse/Shaders/Pathtracer.hlsl` lines 126–187 and 764–768, both the inline candidate loop and `AnyHitShadow` call `EvaluateShadowHit` for non-opaque intersections. The shared function checks alpha and can modify visibility for transmission. Reusing the same decision in each path matters more than the API used for traversal.
* `TracePathRay` at lines 738–748 handles path rays separately. Its Vulkan SER variant uses `TraceRayReorderNV` in `Shared/Shaders/HitObjectNV.hlsli`. The Direct3D variant uses its own hit-object operations. The default shadow query does not automatically reorder path shading.
* `IndirectDiffuse/Shaders/SharcIndirectDiffuse.hlsli` uses `CanQuerySharc` and `TraceSharcIndirectDiffuseQueryRays` to check distance, lobe and roughness before terminating eligible paths on cached radiance. The update path and `NrcIndirectDiffuse.hlsli` also use `TracePathRay`. The inspected sample traces path segments in the shader. It does not establish a material-sorted wavefront queue for ZenEngine. Changing when ZenEngine terminates on a cache hit would change the estimator.

## ZenEngine constraints

[Primary tracing](../../ZenRender/Shaders/GI/per_pixel_trace.glsl) already records a compact hit. [Guide decoding](../../ZenRender/Shaders/GI/per_pixel_sampling.glsl) strips the guide bits from the instance word before geometry lookup. Invalid, rejected and sky trials have distinct sentinel values. A permutation must restore the original pixel for direction samples, cache jitter, history and output. No new ray is needed to identify the first material.

For secondary rays, [hardware queries](../../ZenRender/Shaders/GI/hardware_ray_query.glsl) and the [radiance any-hit stage](../../ZenRender/Shaders/GI/ray_alpha.glsl) both use `RayCandidateAccepted`. Preserve the scene interval, all-geometry mask, opaque and micromap behavior, and full-precision barycentrics on this segment. The primary record's packed barycentrics would lose precision here. The existing shadow query still uses the shadow-caster mask. Layered transmission retains its own continuation and medium state. The [bounded queue](../../ZenRender/Shaders/GI/reflection_work.glsl) only schedules one remaining segment under binary visibility.

## Where lanes diverge

A diagnostic build counted active invocations at individual branches with subgroup ballots. Each participating subgroup contributed its actual size once per dynamic branch visit. Branch fill is the ratio of active invocations to these available lanes. A subgroup that skips the branch contributes neither. Light loops can visit the same branch multiple times per path. This differs from Nsight's instruction-weighted lane metric. The instrumented executable supplied no timing results.

The [eight-phase counters](../../build/gi-4k-5ec349ec/waveprobe-waves.csv) cover the first eight visible frames of each fixed view and route after warm-up. The [aggregate](../../build/gi-4k-5ec349ec/waveprobe-counts.csv) includes the six runs, 23 events per stage, invocation counts and denominators. The checks require all 8,294,400 primary receivers in every frame to be accounted for and all finite hits to map to one class. The table gives fixed-view means in **millions of invocations per frame**. The reject column combines ineligible and below-surface trials. Alpha counts describe the accepted material. An individual ray may have tested other alpha candidates along its segment.

| View and stage | Reject | Miss | Opaque | Alpha mask | Selected visibility | Glossy work | Spawn |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Bistro diffuse | 1.08 | 0.86 | 5.66 | 0.70 | 5.17 | | |
| Bistro first | 1.79 | 0.76 | 5.22 | 0.53 | 4.42 | 1.30 | 1.07 |
| Bistro terminal | | 0.12 | 0.85 | 0.10 | 0.78 | 0.24 | |
| New diffuse | 0.93 | 1.73 | 5.36 | 0.27 | 4.35 | | |
| New first | 1.22 | 1.76 | 5.06 | 0.26 | 3.37 | 3.22 | 3.04 |
| New terminal | | 0.68 | 2.28 | 0.08 | 2.09 | 1.46 | |
| Cyberpunk diffuse | 0.64 | 1.54 | 5.94 | 0.17 | 4.77 | | |
| Cyberpunk first | 0.53 | 1.32 | 6.23 | 0.21 | 3.97 | 5.62 | 5.39 |
| Cyberpunk terminal | | 0.93 | 4.35 | 0.12 | 4.25 | 3.82 | |

No accepted blend or transmissive material appeared in these short windows. No speedup for layered materials can be inferred. In moving windows, the first stage spawned 1.16, 3.04 and 5.41 million tasks respectively. Full-length motion timing is a separate test.

| Fixed view and stage | Finite % | Alpha % | Punctual % | Compact source % | Residual sky % | Glossy % | Selected visibility % |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Bistro diffuse | 85 | 12 | 46 | 47 | 51 | | 69 |
| Bistro first | 73 | 9 | 36 | 40 | 34 | 17 | 56 |
| Bistro terminal | 89 | 10 | 41 | 46 | 40 | 22 | 73 |
| New diffuse | 73 | 7 | 31 | 36 | 45 | | 56 |
| New first | 70 | 8 | 33 | 34 | 20 | 42 | 45 |
| New terminal | 78 | 6 | 34 | 39 | 19 | 48 | 69 |
| Cyberpunk diffuse | 75 | 6 | 14 | 33 | 47 | | 59 |
| Cyberpunk first | 81 | 11 | 22 | 41 | 15 | 71 | 51 |
| Cyberpunk terminal | 83 | 6 | 14 | 45 | 8 | 71 | 79 |

Almost all finite hits in Bistro and Cyberpunk shared a subgroup with another material ID. Grouping the relatively small alpha fraction alone leaves lobe selection and visibility divergence. In New the first stage evaluated 10.06 million compact-source contributions at 34% branch fill. Cyberpunk diffuse evaluated 11.79 million punctual contributions at 14% fill. Bistro diffuse requested another 5.57 million visibility checks for temporal reuse beyond the fresh sample. These observations motivated separate tests of receiver order, light order within a hit, and secondary shading.

## Capture method

All launches use in-place Release ZenApp on a GeForce RTX 5080, driver 621.47, fullscreen Vulkan hardware RT, threaded RHI, GPU culling, fixed step, TAA, async compute off, VSync off and UI off. GI, render and framebuffer are all 3840 × 2160. No upscaling, frame generation or changes to the ray or temporal budgets were used.

* Ordinary runs record successful presentation intervals at `vkQueuePresentKHR` with the process-local QPC layer. Each fixed run warms for 128 hidden frames, then presents 300 visible frames. The 200 measured intervals end on frames 101 through 300. A p95 uses zero-based rank floor((N − 1) × 0.95). Displayed intervals, actual drops and display latency remain unavailable.
* Diagnostic runs enable engine profiling to check resolved paths, residency and CPU waits. Some GPU timestamp ranges overlap other work. Adding them would overstate the cost. Ordinary runs alone determine pacing.
* Nsight Graphics 2026.3.1 captures use [the profiling tool](../../Tools/profile_hybrid_gi.py), base clocks and 12 frames after frame 150. [GPU metrics](../../build/gi-4k-5ec349ec/coherent-nsight.csv) sum the four strips per frame before taking the median. Percentage counters use duration weighting within the frame. Trace p95 covers only 12 samples. The parser checks actual extents, queue mode, inputs, marker coverage and dropped samples.
* Active lanes use `smsp__average_thread_inst_executed_per_inst_executed.pct`. RT and L1/TEX columns are long-scoreboard shares of sampled warp issue states. RT core activity is a separate percentage of peak. Warp and register-file activity are elapsed-cycle percentages of peak for the compute queue. These counters include overlapping work. They do not directly measure theoretical occupancy. [Pipeline statistics](../../build/gi-4k-5ec349ec/coherent-registers.csv) report compiler registers and shared storage. Local sectors indicate memory traffic. The available trace cannot separate spills from other thread-local data, and the earlier shader profiler supplied no usable instruction listing.

## Restored control and class grouping

The [fresh control](../../build/gi-4k-5ec349ec/wavecontrol.json) has the validated sources and shader hashes. Measured peak device-local allocations were 13.53, 8.65 and 8.57 GiB respectively. The class experiment grouped opaque, alpha-tested, blended or transmitting, sky, below-surface and invalid records within 32 × 8 tiles. It permuted only local indices. Padded invocations took part in all barriers. Original addresses selected pixel, surface, random dimensions, mirror cache jitter, history and destination. The [permutation check](../../build/gi-4k-5ec349ec/coherent-order.csv) covers 54 grid, tile and key-count combinations including partial edges.

| Fixed view and stage | GPU ms before → after | Active lanes % before → after | Control RT / L1 stalls % | Control warps / registers % |
| --- | ---: | ---: | ---: | ---: |
| Bistro diffuse | 15.38 → 19.89 | 68.83 → 74.65 | 50.74 / 29.18 | 25.90 / 79.21 |
| Bistro first | 10.40 → 13.86 | 48.36 → 58.66 | 25.30 / 35.80 | 25.30 / 87.55 |
| Bistro terminal | 2.09 → 2.09 | 48.75 → 49.33 | 49.04 / 30.70 | 27.92 / 84.39 |
| New diffuse | 8.79 → 7.91 | 65.09 → 75.83 | 20.55 / 42.80 | 23.88 / 80.63 |
| New first | 7.49 → 7.34 | 47.47 → 58.87 | 7.26 / 42.39 | 23.19 / 90.16 |
| New terminal | 2.85 → 2.67 | 45.55 → 46.08 | 19.34 / 48.08 | 29.37 / 87.03 |
| Cyberpunk diffuse | 11.74 → 10.42 | 62.19 → 72.49 | 15.40 / 41.07 | 24.15 / 81.53 |
| Cyberpunk first | 8.65 → 8.70 | 59.88 → 67.16 | 5.74 / 33.09 | 24.49 / 96.00 |
| Cyberpunk terminal | 5.50 → 5.31 | 57.63 → 57.62 | 16.96 / 38.53 | 30.03 / 86.68 |

Base-clock frame medians changed from 56.62 to 64.49 ms, 42.64 to 40.78 ms and 49.78 to 47.18 ms. Whole-frame lane utilization exceeded 80% in both city traces. Their individual heavy shading stages remained below 80%. The producer used 21,536 bytes of shared memory per group, up from 5,648. Register counts held at 128 for first, 122 for terminal and 118 for diffuse. Bistro's diffuse warp activity fell from 25.90% to 19.16%. In the cities, higher lane use coincided with better L2 hit rates, yet the first ordinary comparisons slowed by 2.50 and 3.44 ms. Sorting, larger groups and barriers cost time outside the useful shading work. The comparison changes all three and cannot isolate their individual costs.

## Scheduling and dedicated tracing screens

The first [paired fixed runs](../../build/gi-4k-5ec349ec/coherent-pairs.csv) use identical setup bytes, startup arguments apart from the setup path, scene packages and driver. Each pair includes SHA-256 identities for binaries, build manifests, commands and raw present data. The [launch ledger](../../build/gi-4k-5ec349ec/coherent-frames.csv) separates profiled runs from ordinary ones. Screens share a control and are sensitive to intermittent stalls. They can reject large losses, but a single positive difference cannot establish a gain.

* **Material ID bins.** Eight bins by accepted material ID plus separate sentinel bins reached 76.26% active lanes for New diffuse and 59.95% for first specular. The first stage still needed 21,568 bytes of shared storage. New's ordinary mean rose by 2.17 ms. Bistro and Cyberpunk lost more.
* **Finite hits.** A 16 × 8 specular group used subgroup counts and prefix positions to pack finite hits from one end and other trials from the other. It avoided the material lookup. Bistro and New reached 55.45% and 56.20% in first shading. Median local sectors there increased to 23.75 and 21.99 million respectively. The median ordinary intervals also rose by 1.82, 1.72 and 3.18 ms across the three views. Long tails explain only part of the loss.
* **Punctual light iteration.** Each lane advanced to its next eligible light before entering the expensive BRDF branch. The original light index, selection order and seeds were preserved, including the camera light. The [order check](../../build/gi-4k-5ec349ec/coherent-light-order.csv) covered 0–32 scene lights. Different search lengths and indices made the overall shader much less coherent. Cyberpunk's diffuse / first / terminal lane metrics fell to 31.74 / 36.83 / 30.41%. The first shader needed 155 registers. The frame cost 11.35 ms more in the ordinary run.
* **Compact environment sources.** A per-hit bit mask collected eligible sources before evaluating them in ascending order. New's diffuse and first stages reached 64.41% and 48.13%. The extra loop failed to recover its cost with only four possible sources.
* **Secondary traversal and shading.** A separate compute stage traversed the existing tasks, completed the misses and emitted only finite hits. Each record used 24 bytes for the original slot, three intersection IDs and two full floats for barycentrics. One bounded strip required another 47.81 MiB plus indirect arguments. Peak allocations rose by 0.14 GiB in both measured views. Both queues were consumed before the next strip. New's ordinary mean improved once, but the combined GPU stages cost 2.81 ms against 2.85 ms inline. Their estimated memory traffic rose from 1.05 to 1.37 GB. Cyberpunk rose from 5.50 to 5.55 ms including traversal, and its ordinary p95 rose by 17.79 ms. Reducing compiler registers from 122 to 67 for traversal and 96 for lighting did not yield a repeatable win.
* **Indirect ray pipeline.** The second ray used the same bounded continuation records. The new pipeline checked indirect capability and dispatch limits, retained the original scene interval, mask and radiance any-hit group, and returned the three intersection IDs and both full-precision barycentrics. It reloaded the continuation by slot after traversal. Visibility still used the original query. A separate build enabled the same ray generation shader with a hit object and seven hint bits for hit versus miss and material ID modulo 64. [Plain SPIR-V](../../build/gi-4k-5ec349ec/coherent-termrt-spirv.log) and [SER SPIR-V](../../build/gi-4k-5ec349ec/coherent-termser-spirv.log) show the different operations in the actual modules selected by the driver. Both used opacity micromaps where available. Vulkan reported no executable statistics for the ray pipelines. No register count was inferred.

| Terminal variant | New ms | New active % | Cyberpunk ms | Cyberpunk active % |
| --- | ---: | ---: | ---: | ---: |
| Inline query | 2.85 | 45.55 | 5.50 | 57.63 |
| Split traversal + lighting | 0.65 + 2.16 | 55.23 / 56.39 | 1.19 + 4.36 | 59.27 / 66.92 |
| Dedicated without SER | 3.03 | 45.46 | 6.47 | 56.68 |
| Dedicated with SER | 2.69 | 65.14 | 5.51 | 73.59 |

The dedicated no-SER trace reported 48.88 and 129.78 million median local sectors at this marker. With SER both medians were zero. This is an observation about sampled traffic. Neither a zero sample nor the pipeline stack query rules out spills. New's SER frame also contained an unrelated first-stage range of 6.75–13.08 ms. Only the terminal stage changed. Its improvement over the dedicated control did not carry into faster ordinary frames versus inline in any view.

## Last three screens and decision

* Subgroup ballots reserved continuation slots without three workgroup barriers. First shading used 128 registers and 6,144 bytes of shared memory per group, up from 5,648 bytes. Bistro changed from 10.40 to 10.62 ms at 48.55% lanes. Cyberpunk changed from 8.65 to 7.73 ms at 59.63% lanes. Ordinary means rose in all views.
* Grouping the selected diffuse and glossy lobes after material evaluation used 128 threads and 16,392 shared bytes. Terminal registers fell from 122 to 110. New went from 45.55% to 58.46% active lanes but took 4.13 ms versus 2.85. Cyberpunk reached 63.23% versus 57.63% while increasing from 5.50 to 7.93 ms.
* The fused primary ray generation pipeline used the same specular sample, visibility and packed hit cache, with subgroup emission of the same secondary tasks. The separate initialization cost 0.0124 ms in both traces. Including initialization, primary traversal plus first shading went from 14.88 to 15.41 ms in Bistro and 9.07 to 8.58 ms in New. Fused lane use reached 53.22% and 54.78%. The marker recorded 1.808 billion and 747 million local sectors. This much local traffic warrants checking live state and ray stack costs before considering this design again. The [traces](../../build/gi-4k-5ec349ec/coherent-nsight.csv) gave lower frame medians of 54.54 and 39.44 ms, with other stages varying too. Ordinary means rose by 3.50, 2.37 and 3.57 ms. All three tails worsened. Reject this version.

Each entry below is mean / p95 in ms for 200 warmed present intervals in one fixed run. The shared control is specific to this screen.

| Variant | Bistro | Harbor Ward New | Cyberpunk |
| --- | ---: | ---: | ---: |
| Control | 44.52 / 46.08 | 34.17 / 35.64 | 38.15 / 40.36 |
| Hit class | 46.58 / 47.98 | 36.66 / 37.79 | 41.60 / 42.95 |
| Material | 49.76 / 55.00 | 36.34 / 37.63 | 41.65 / 43.07 |
| Finite | 47.87 / 56.03 | 35.82 / 37.10 | 42.71 / 52.17 |
| Light index | 45.36 / 46.95 | 35.45 / 37.03 | 49.50 / 52.61 |
| Source mask | 44.96 / 46.43 | 35.19 / 36.72 | 39.86 / 41.03 |
| Split traversal | 44.75 / 45.97 | 32.68 / 34.63 | 41.23 / 58.14 |
| Terminal RT | 46.77 / 48.67 | 37.85 / 49.97 | 38.83 / 42.12 |
| Terminal SER | 47.50 / 60.71 | 35.73 / 37.16 | 42.81 / 53.17 |
| Ballot | 45.53 / 47.73 | 35.02 / 36.72 | 42.17 / 56.75 |
| Lobe grouping | 49.86 / 61.76 | 38.36 / 49.69 | 43.62 / 54.28 |
| Fused primary | 48.02 / 62.28 | 36.54 / 45.91 | 41.72 / 49.35 |

The last six screens each ran required Vulkan validation in Bistro with no VUIDs or logged errors. The switch to RTXGI ended the queue after the two fused captures. No fused SER, reverse repeats, moving replays or additional image gates were run for these rejected designs. They have no visual acceptance claim. No coherence change was retained. The [restoration log](../../build/gi-4k-5ec349ec/coherentfinish.log) records the Release rebuild, checked source snapshot, accepted shader set and configuration. The [evidence archive](../../build/gi-4k-5ec349ec/coherence-evidence.zip) contains manifests, logs, measurements, source deltas, exported counters and identities for separately retained raw traces. **Native 4K 30 and 60 FPS remain open.**
