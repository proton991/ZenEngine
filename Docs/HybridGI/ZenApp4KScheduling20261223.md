# Native 4K GI scheduling and visibility experiments

The [bounded reflection queue](ZenApp4KReflections20261223.md) is the control for this series. Its six-workload comparison with P0 still governs both milestones. These fixed views examine the unresolved frame-time variation and screen individual changes. None of the instrumentation runs qualifies a workload.

## Effect of collecting timestamps

Full profiling changed actual present intervals. On the same executable, profiling reduced Bistro's mean by 2.74–3.98 ms and Cyberpunk's by 2.52–3.77 ms. In New it could coincide with a much worse tail. This makes the profiling mode important when choosing a reference for an optimization.

Each cell shows mean / p95 in ms from the same process-local QPC layer at `vkQueuePresentKHR`. These are application present intervals. Displayed intervals, latency and dropped frames remain unavailable. Runs use the three fixed setups with 128 hidden warm-up frames, then visible frames 101–300 scored against their preceding presents. Percentiles select zero-based rank floor((N − 1) × p). Launch order was left to right for repeat 1 and reversed for repeat 2.

| Fixed view | Repeat | Ordinary launch | Setup GPU timings | Full profile |
| --- | --- | --- | --- | --- |
| Bistro | 1 | 46.58 / 48.57 | 44.51 / 45.53 | 42.60 / 43.75 |
| Bistro | 2 | 44.89 / 46.17 | 45.64 / 47.92 | 42.15 / 43.09 |
| New | 1 | 34.11 / 35.38 | 37.85 / 50.29 | 34.04 / 49.35 |
| New | 2 | 34.49 / 36.01 | 35.69 / 37.56 | 31.20 / 32.43 |
| Cyberpunk | 1 | 39.21 / 41.02 | 42.48 / 54.69 | 35.44 / 36.87 |
| Cyberpunk | 2 | 38.13 / 40.25 | 42.43 / 56.25 | 35.60 / 37.01 |

ZenApp enables GPU and CPU node timing together. The setup flag alone uses the normal [RDG sampling cadence](../../ZenRender/Source/RDG/RDGMetrics.cpp). The diffuse shading marker had a pending GPU timestamp on 3 graphs in Bistro, 1 in New and 2 in Cyberpunk. The [full profiler](../../ZenApp/RuntimeApplication.cpp) requests a sample every execution, captures worker and memory statistics and writes completed GPU results. It recorded all 428 graphs.

For a separate [frequency experiment](../../build/gi-4k-5ec349ec/screen-timers.csv), both modes logged every graph without the full profiler. Enabling node and GPU timing changed Bistro's mean from 44.81 to 42.46 ms and from 45.04 to 42.47 ms. New changed from 34.86 to 34.12 ms and from 35.58 to 34.07 ms, but its p95 rose from 36.36 to 49.40 ms and from 37.16 to 48.86 ms. Each timed New run had four intervals above 60 ms. The controls had none. This experiment does not separate CPU node timing from GPU query commands.

## A slow interval in New

In [the first full-profile run](../../build/gi-4k-5ec349ec/clockbase-combined1-New/split-times.csv), visible frames 195–214 had diffuse shading spans over 1.25 times the run median. Four exceeded three times the median. The table compares those four with the 180 frames below the first cutoff. Values are medians in ms except for outstanding submissions. Frame IDs join to the RDG execution through the memory log. A present or CPU wait at the same index may reflect earlier GPU work.

| Metric | Ordinary frames | Frames 205–208 |
| --- | --- | --- |
| Graph compile / worker translation | 7.22 / 7.63 | 7.21 / 7.83 |
| Completion wait / outstanding graphics submissions | 12.79 / 2 | 54.28 / 2 |
| GBuffer / diffuse trace / specular trace | 1.54 / 1.22 / 1.25 | 1.53 / 1.22 / 1.24 |
| Diffuse shade / second reflection strip's terminal stage | 7.13 / 1.91 | 27.52 / 7.33 |

The [per-run breakdown](../../build/gi-4k-5ec349ec/screen-stalls.csv) retains each strip separately. Timestamp spans can include dependencies and concurrent execution. They cannot be added to attribute whole-frame time. The spike appeared with a stable outstanding count and nearly unchanged primary traversal times. The second launch did not reproduce the same interval.

An execution-only Vulkan barrier from compute to compute before every direct and indirect dispatch still left New at 37.69 / 51.24 ms and 37.84 / 50.72 ms without profiling. Bistro measured 45.92 / 47.16 ms and 44.64 / 45.89 ms. The barrier did not reliably reduce stalls and was removed.

## Shading experiments

All screens use in-place ZenApp Release on the RTX 5080, fullscreen Vulkan hardware rays, threaded RHI, async compute off, GPU culling on, TAA on, fixed step, VSync off and UI off. The framebuffer, render and GI extents are 3840 × 2160. Diagnostic launches verify REBLUR, temporal ReSTIR, diffuse cache, shadow reuse, reflections, the hardware pipeline and one sample per eligible lobe. No threshold, mip level, continuation budget or frame queue depth was changed.

* **Sobol direction evaluation.** Five XOR folds and a bit reversal produced the same second dimension for [4,161 scalar inputs](../../build/gi-4k-5ec349ec/sobol-proof.csv), including all 32 basis vectors of the linear map. New's mean fell from 37.91 to 34.99 ms and from 37.49 to 33.47 ms in reversed pairs. Bistro moved from 44.63 to 46.29 ms and from 46.42 to 44.86 ms. Cyberpunk moved from 42.21 to 39.46 ms and from 38.99 to 42.21 ms. The signs disagreed across repeats. Reverted.
* **Diffuse ray order.** A 32 × 32 tile permutation retained original receiver addresses and random dimensions. The [CPU check](../../build/gi-4k-5ec349ec/ray-sort-proof.csv) covered partial edges, three tile sizes and both scramble dimensions. The extra setup cost about 0.13 ms. Bistro's trace span fell from about 4.17 to 3.94 ms, while New's rose from 1.22 to 1.47 ms. Carrying the order through shading increased its spans from about 12.82 to 13.68 ms and from 7.21 to 7.93 ms. Both variants were removed.
* **Fresh lighting and temporal reconnection.** A separate dispatch consumed an unquantized intermediate stored in the write-side reservoir and an extra 16 bytes per receiver. The fresh and temporal spans were 7.62 / 5.21 ms in Bistro and 5.08 / 1.82 ms in New. Ordinary launches averaged 44.91 and 37.46 ms. Steady and peak allocations grew by about 0.25 and 0.38 GiB. Reverted.
* **Ray clipping.** A vectorized slab test matched the scalar reference on [600,000 CPU cases](../../build/gi-4k-5ec349ec/interval-proof.csv), including zero directions and boundary origins. The compiler reported 96 registers for the terminal reflection shader, down from 122. Ordinary mean / p95 was 45.23 / 52.58 ms in Bistro, 36.50 / 49.92 ms in New and 41.53 / 55.10 ms in Cyberpunk. The p95 values exceeded both ordinary controls in each view. Reverted.
* **Binary visibility in a ray-generation shader.** The test used the existing alpha any-hit test, terminated at the first accepted blocker and skipped closest hit. It kept the original compute path for material layers. Diffuse shading rose to 15.20 ms in Bistro and 9.04 ms in New. Ordinary launches measured 46.67 / 48.23 ms and 38.16 / 45.15 ms. Reverted.
* **Diffuse before specular.** Reversing recording order also reversed the primary trace and initial shade order. Bistro's diffuse shade span fell to 11.95 ms. The ordinary frame measured 45.95 / 47.23 ms, New 33.50 / 35.24 ms and Cyberpunk 42.20 / 57.35 ms. The change did not improve all views and was removed.

## CPU recording and translation

The [CPU breakdown](../../build/gi-4k-5ec349ec/screen-bindings.csv) measures the render thread in `DeclarePassBindingAccess` on passes binding acceleration structures. Its short diagnostic launches used the same native setup with 16 hidden and 48 visible frames. For the last 32 complete graphs, sum each frame's 17 calls before taking the median. The 17 calls include four producer and four terminal strip bindings. Counts include repeated declarations across passes. The per-binding texture probe adds logging, so compare only like-for-like instrumentation.

| Isolated change and view | Before / after ms | Work measured |
| --- | --- | --- |
| Cache the most recent hierarchy, Bistro | 1.383 / 0.829 | Acceleration-structure portion |
| Cache the most recent hierarchy, New | 0.075 / 0.049 | Acceleration-structure portion |
| Defer layout-error formatting, Bistro | 1.534 / 1.535 | All bindings in the 17 passes |
| Defer layout-error formatting, New | 7.012 / 2.704 | All bindings in the 17 passes |

The hierarchy test retained the original per-pass accesses and reused the sorted list of imported allocations during recording. Ordinary Bistro and New launches measured 44.74 / 46.91 ms and 34.30 / 35.64 ms. The extra mutable state did not show a clear whole-frame benefit and was removed.

New bound 1,681 views through the material texture heap. They added 147 distinct texture accesses on the diffuse shade pass. Bistro bound 410 views with 410 new accesses. Previously each repeated access built a layout-conflict error message on the success path. Formatting only after detecting the conflict reduced the median time for that array on New's diffuse shade pass from 426 to 156 µs. The texture slots, views, subresource declarations, layout checks and error code remain intact. New's completion wait increased while GPU work remained outstanding.

The Vulkan batch experiment holds the heap lock across validation and claims. Each occupied slot must still match its resource, epoch and transaction. Only requests for vacant slots need duplicate detection. The batch checks them before any claim, preserves the original allocation order and collects retired slots once. The [experimental Vulkan integration case](../../build/gi-4k-5ec349ec/screen-source/batchtest/ZenRHI/Tests/VulkanBindlessRetirementIntegrationTests.cpp) checks rejection of conflicting duplicate claims, repeat registration in the same transaction and reference release on rollback.

## CPU and graph checkpoint

The combined experiment used lazy error formatting and batched claims. All 337 compiled shaders matched the validated reflection build. Repeat 1 launched the candidate first and repeat 2 launched the control first. The first two columns of timings are ordinary present intervals. The last two come from separate profiled runs and report median worker translation and completion wait. Each cell uses milliseconds.

| Fixed view | Control mean / p95 | Candidate mean / p95 | Translation before → after | Wait before → after |
| --- | ---: | ---: | ---: | ---: |
| Bistro 1 | 46.03 / 47.21 | 44.74 / 46.49 | 0.96 → 0.73 | 24.72 → 24.12 |
| Bistro 2 | 44.66 / 45.76 | 44.37 / 45.94 | 0.99 → 0.79 | 24.24 → 24.36 |
| New 1 | 34.69 / 36.74 | 37.33 / 49.44 | 7.11 → 5.95 | 12.89 → 17.54 |
| New 2 | 34.36 / 35.73 | 37.51 / 50.40 | 7.24 → 6.07 | 12.81 → 17.13 |
| Cyberpunk 1 | 42.46 / 55.58 | 38.36 / 40.73 | 5.95 → 5.08 | 20.64 → 24.12 |
| Cyberpunk 2 | 38.60 / 40.62 | 42.53 / 56.49 | 5.77 → 5.58 | 21.18 → 23.10 |

The [paired runs](../../build/gi-4k-5ec349ec/screen-cpu-pairs.csv) include executable, setup and interval hashes. New saved about 1.17 ms of translation in both runs while median waits rose by more than 4 ms. The two Cyberpunk comparisons had opposite signs. These data cannot attribute each stall to descriptor handling.

The [PR run](../../build/gi-4k-5ec349ec/cpuagain-pr.log) passed policy, all 20 unit and all 12 GPU entries with the full execution matrix. [PG08](../../build/gi-4k-5ec349ec/cpuagain-perf/report.json) passed 3/3. The PR tier stayed red on the standard [visual checks](../../build/gi-4k-5ec349ec/cpuagain-pr/visual-differences.csv), with 111/182 passing. [Forced REBLUR with required validation](../../build/gi-4k-5ec349ec/cpuagain-reblur-differences.csv) passed 144/182. Neither run changed which cases passed relative to its P0 reference. Numerical differences remained. Across [34 fixed and motion captures](../../build/gi-4k-5ec349ec/P0-cpuagain-signals.csv), maximum frame RMS differences from P0 were 0.6662 RGB8 levels and 0.005952 in linear RGB. The [12 fixed captures versus the reflection control](../../build/gi-4k-5ec349ec/rebstrip-cpuagain-signals.csv) reached 0.2283 and 0.001123 respectively.

The four pressure diagnostics produced mean / p95 of 20.51 / 20.75 ms on ManyLights, 14.67 / 15.06 on NormalMappedRoughGlossy, 12.97 / 13.38 on ThinGeometryOverlap and 43.69 / 48.80 on NewSponza. NewSponza was slower than P0's 41.53 / 42.32. It peaked at 13.16 GiB with 2.63 GiB free.

The [additional reversed pairs in New](../../build/gi-4k-5ec349ec/screen-new-repeat.csv) changed the interpretation. Pair 3 went from 37.30 / 52.19 to 35.75 / 37.21 ms. Pair 4 went from 34.95 / 36.13 to 34.57 / 35.97 ms. Long intervals also occurred in the control. Across four pairs the candidate lost twice and won twice. The translation savings were repeatable, but the whole-frame outcome was inconclusive. The CPU experiment and its test were removed together.

| Workload | Diagnostic mean / p95 ms | Steady / peak GiB | Fixed Nsight frame ms |
| --- | ---: | ---: | ---: |
| Bistro fixed | 44.85 / 47.23 | 11.73 / 13.53 | 54.30 |
| Bistro walk | 38.73 / 52.53 | 11.73 / 13.53 | |
| New fixed | 30.95 / 31.68 | 6.81 / 8.65 | 39.78 |
| New travel | 29.82 / 31.60 | 6.81 / 8.65 | |
| Cyberpunk fixed | 35.02 / 36.11 | 6.67 / 8.57 | 49.15 |
| Cyberpunk travel | 35.18 / 37.36 | 6.67 / 8.57 | |

These six profiled application runs report CPU frame intervals and residency separately from ordinary QPC and base-clock GPU traces. None awards a milestone. All three 12-frame Nsight Graphics traces verified 3840 × 2160 GI, render and framebuffer extents. Median active lanes for first specular / terminal specular / diffuse were 48.74 / 48.82 / 68.51% in Bistro, 47.94 / 45.70 / 64.10% in New and 59.96 / 57.60 / 62.20% in Cyberpunk.

The [restored build](../../build/gi-4k-5ec349ec/coherentbase.json) passed a full in-place rebuild. Its source, configuration and 337 compiled shaders match the validated reflection build. Relinking changed the ZenApp SHA-256 to `d2aaddb097f53e25a22a935da45a3c8d3b3b7378e5bb8415574d3927a1c4d1bb`. The [scheduling evidence](../../build/gi-4k-5ec349ec/scheduling-evidence.zip) includes the [run ledger](../../build/gi-4k-5ec349ec/screen-runs.csv), archived experimental sources, command and input identities, timing data, validation results and trace exports. The [shader coherence study](ZenApp4KCoherence20261223.md) starts at this checkpoint.
