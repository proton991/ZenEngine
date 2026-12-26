# ZenApp native 4K GI · Bounded reflections · 23 December 2026

**All 18 paired mean frame times improved. Neither 4K30 nor 4K60 passed.** Across three warmed pairs per workload the combined candidate saved 1.70–10.86 ms per frame. It improved p95 in 17 pairs. The first fixed New pair regressed by 1.27 ms at p95. The fastest route, New repeat 3, delivered 30.30 rendered FPS but its p95 was 36.29 ms. All 15,219 scored candidate intervals exceeded the 60 FPS budget.

Keep this as a working candidate. Fixed Bistro and Cyberpunk show the clearest throughput gains, with mean reductions of 8.00–8.88 and 8.00–10.86 ms respectively. The isolated queue results have mixed tails, the city views use more VRAM and the existing visual failures still block quality sign-off. Display pacing could not be measured. The results below supersede the first candidate’s timing for the current checkout.

[All paired timing and gaps](../../build/gi-4k-5ec349ec/pin-pairs.csv) · [Frame data and source snapshots](../../build/gi-4k-5ec349ec/reflection-evidence.zip) · [Earlier experiments](ZenApp4KPerformance20261223.md)

## Paired native 4K application timing

Same six workloads and cameras as the [first measurement series](ZenApp4KPerformance20261223.md). Windows Release, RTX 5080, driver 621.47, hardware RT, threaded RHI, fullscreen. All three extents were 3840 × 2160. TAA, full-rate GI, one sample per eligible lobe, ReSTIR, diffuse cache, reflections, REBLUR, shadow reuse and GPU culling were enabled. Async compute, VSync, UI and validation were disabled. Settings and fallback checks use the matching diagnostic runs. All timing used the standalone in-place ZenApp executable.

A is a rebuilt P0. B includes the earlier changes and the bounded reflection queue. Launch order by repeat was BA, AB, BA, with rotated scenes. Each launch used 128 hidden frames. Fixed views scored 101–300. Routes scored 2–336 in Bistro and 2–2070 in each city. The preceding present is the left boundary. FPS uses rendered frames divided by elapsed seconds. Percentiles use the ascending sample at floor((N − 1) × p). Gaps subtract the exact 1000 / target FPS budget from unrounded times. Positive gaps exceed budget.

The per-process Vulkan layer recorded entry and exit timestamps for successful calls on one swapchain. PresentMon failed to start a separate trace on this account. Displayed intervals, drops and display latency remain unknown. Graphics serial depth in the RDG runs is a separate measurement.
### Best repeat by mean for each workload

| Workload and repeat | FPS | Mean / p95 / p99 ms | To 30, mean / p95 ms | To 60, mean / p95 ms | 30 FPS passes |
| --- | ---: | ---: | ---: | ---: | ---: |
| Bistro fixed 1 | 22.46 | 44.53 / 45.94 / 52.96 | +11.19 / +12.60 | +27.86 / +29.27 | 0 / 3 |
| Bistro route 3 | 25.83 | 38.71 / 46.31 / 47.97 | +5.38 / +12.98 | +22.05 / +29.65 | 0 / 3 |
| New fixed 1 | 26.68 | 37.49 / 52.66 / 70.13 | +4.15 / +19.33 | +20.82 / +36.00 | 0 / 3 |
| New route 3 | 30.30 | 33.00 / 36.29 / 39.25 | -0.33 / +2.95 | +16.34 / +19.62 | 0 / 3 |
| Cyberpunk fixed 2 | 25.81 | 38.75 / 40.76 / 41.14 | +5.42 / +7.42 | +22.09 / +24.09 | 0 / 3 |
| Cyberpunk route 1 | 26.17 | 38.20 / 41.14 / 42.39 | +4.87 / +7.80 | +21.54 / +24.47 | 0 / 3 |

### All paired launches

Times are in ms. Miss columns show the fraction above budget and the longest consecutive streak. The [full ledger](../../build/gi-4k-5ec349ec/pin-pairs.csv) includes each pair’s executable, setup, command and interval hashes, per-repeat memory references and both sets of timing gaps. The [route comparison](../../build/gi-4k-5ec349ec/pin-motion.csv) includes the requested frame indices, each run’s worst frame and the same seven-frame windows in both builds.

| Workload | FPS A → B | Mean / p95 / p99 A → B | Δ mean | 30 miss / streak | 60 miss / streak | B to 30, mean / p95 | B to 60, mean / p95 |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Bistro fixed 1 | 19.04 → 22.46 | 52.53 / 64.93 / 86.15 → 44.53 / 45.94 / 52.96 | -8.00 | 100.0% / 200 → 100.0% / 200 | 100.0% / 200 → 100.0% / 200 | +11.19 / +12.60 | +27.86 / +29.27 |
| Bistro fixed 2 | 18.71 → 22.44 | 53.45 / 62.18 / 83.71 → 44.57 / 45.85 / 51.21 | -8.88 | 100.0% / 200 → 100.0% / 200 | 100.0% / 200 → 100.0% / 200 | +11.24 / +12.51 | +27.90 / +29.18 |
| Bistro fixed 3 | 18.74 → 22.22 | 53.35 / 69.23 / 91.26 → 45.00 / 46.52 / 52.97 | -8.35 | 100.0% / 200 → 100.0% / 200 | 100.0% / 200 → 100.0% / 200 | +11.67 / +13.18 | +28.34 / +29.85 |
| Bistro route 1 | 22.05 → 24.25 | 45.36 / 58.98 / 77.54 → 41.24 / 55.00 / 67.83 | -4.12 | 68.1% / 225 → 67.5% / 225 | 100.0% / 335 → 100.0% / 335 | +7.90 / +21.67 | +24.57 / +38.34 |
| Bistro route 2 | 21.80 → 25.64 | 45.87 / 64.13 / 74.80 → 39.00 / 46.58 / 48.09 | -6.87 | 68.1% / 225 → 67.2% / 225 | 100.0% / 335 → 100.0% / 335 | +5.66 / +13.24 | +22.33 / +29.91 |
| Bistro route 3 | 22.00 → 25.83 | 45.46 / 60.88 / 72.84 → 38.71 / 46.31 / 47.97 | -6.74 | 67.8% / 225 → 67.2% / 225 | 100.0% / 335 → 100.0% / 335 | +5.38 / +12.98 | +22.05 / +29.65 |
| New fixed 1 | 25.52 → 26.68 | 39.19 / 51.40 / 74.51 → 37.49 / 52.66 / 70.13 | -1.70 | 100.0% / 200 → 95.0% / 56 | 100.0% / 200 → 100.0% / 200 | +4.15 / +19.33 | +20.82 / +36.00 |
| New fixed 2 | 22.85 → 26.42 | 43.75 / 75.16 / 79.67 → 37.85 / 50.41 / 71.13 | -5.91 | 100.0% / 200 → 95.5% / 66 | 100.0% / 200 → 100.0% / 200 | +4.51 / +17.07 | +21.18 / +33.74 |
| New fixed 3 | 22.72 → 26.40 | 44.01 / 74.41 / 79.84 → 37.88 / 52.57 / 70.01 | -6.13 | 100.0% / 200 → 96.5% / 71 | 100.0% / 200 → 100.0% / 200 | +4.55 / +19.23 | +21.21 / +35.90 |
| New route 1 | 26.86 → 29.50 | 37.22 / 41.50 / 71.95 → 33.90 / 36.80 / 43.05 | -3.33 | 92.4% / 1221 → 62.2% / 72 | 100.0% / 2069 → 100.0% / 2069 | +0.56 / +3.47 | +17.23 / +20.13 |
| New route 2 | 26.18 → 29.47 | 38.20 / 42.11 / 73.41 → 33.94 / 36.63 / 42.29 | -4.26 | 97.9% / 1535 → 60.8% / 113 | 100.0% / 2069 → 100.0% / 2069 | +0.60 / +3.30 | +17.27 / +19.97 |
| New route 3 | 26.24 → 30.30 | 38.11 / 41.10 / 61.05 → 33.00 / 36.29 / 39.25 | -5.10 | 100.0% / 1633 → 40.1% / 72 | 100.0% / 2069 → 100.0% / 2069 | -0.33 / +2.95 | +16.34 / +19.62 |
| Cyberpunk fixed 1 | 20.12 → 25.74 | 49.71 / 57.93 / 80.47 → 38.85 / 40.42 / 40.92 | -10.86 | 100.0% / 200 → 99.5% / 154 | 100.0% / 200 → 100.0% / 200 | +5.52 / +7.08 | +22.18 / +23.75 |
| Cyberpunk fixed 2 | 21.39 → 25.81 | 46.76 / 50.32 / 51.07 → 38.75 / 40.76 / 41.14 | -8.00 | 100.0% / 200 → 100.0% / 200 | 100.0% / 200 → 100.0% / 200 | +5.42 / +7.42 | +22.09 / +24.09 |
| Cyberpunk fixed 3 | 20.22 → 25.33 | 49.45 / 58.12 / 83.94 → 39.48 / 41.09 / 41.69 | -9.97 | 100.0% / 200 → 100.0% / 200 | 100.0% / 200 → 100.0% / 200 | +6.15 / +7.75 | +22.81 / +24.42 |
| Cyberpunk route 1 | 21.69 → 26.17 | 46.10 / 49.89 / 51.53 → 38.20 / 41.14 / 42.39 | -7.90 | 100.0% / 2069 → 100.0% / 2069 | 100.0% / 2069 → 100.0% / 2069 | +4.87 / +7.80 | +21.54 / +24.47 |
| Cyberpunk route 2 | 21.61 → 25.47 | 46.27 / 50.05 / 57.44 → 39.26 / 41.70 / 44.74 | -7.02 | 100.0% / 2069 → 100.0% / 2069 | 100.0% / 2069 → 100.0% / 2069 | +5.92 / +8.37 | +22.59 / +25.04 |
| Cyberpunk route 3 | 21.58 → 25.48 | 46.33 / 50.45 / 52.57 → 39.25 / 41.89 / 42.93 | -7.08 | 100.0% / 2069 → 100.0% / 2069 | 100.0% / 2069 → 100.0% / 2069 | +5.91 / +8.55 | +22.58 / +25.22 |

### Isolating the change

[Nine fixed-view pairs](../../build/gi-4k-5ec349ec/reflection-pairs.csv) compared the first candidate with and without the queue. Each of the nine means fell. Bistro’s p95 rose by 8.84 and 8.65 ms in the first two pairs. Cyberpunk’s p95 rose by 2.91 ms in one pair. New’s p95 fell in all three. The incremental tail benefit remains uncertain. The 36-launch comparison above measures the whole set against P0.

| View | Δ mean / p95 pair 1 | Pair 2 | Pair 3 |
| --- | ---: | ---: | ---: |
| Bistro | -1.65 / +8.84 | -1.15 / +8.65 | -3.55 / -3.22 |
| New | -0.49 / -1.78 | -1.04 / -1.28 | -4.87 / -16.13 |
| Cyberpunk | -2.79 / -11.79 | -0.59 / +2.91 | -1.34 / -1.61 |

### What is still limiting the frame

By the best observed mean, Bistro fixed needs the largest cut. Even its fastest run is 11.19 ms over the 30 FPS budget. The fixed New camera has the largest p95 gap among the best-mean runs. Its median performance improved, but even the best of its three p95s is above 50 ms. The first Bistro walk also had a 55.00 ms p95. New’s fastest route averaged under the 30 FPS budget and still missed it on 40.07% of frames, with up to 72 consecutive misses.

The [overlap of slow frames](../../build/gi-4k-5ec349ec/pin-spikes.csv) compares the slowest 5% by index within each build and workload. New route repeats 1 and 2 shared 44 of 103 slow candidate frames. The third shared 17 and 12 respectively. The worst indices were 194, 190 and 2. The fixed Bistro candidate peaked at 231, 231 and 229. On the walk its peaks occurred at 136, 187 and 31. These observations separate repeatable stretches from isolated stalls. They do not establish that any particular camera pose, reflection or shadow caused the stalls.

Prioritize Bistro diffuse-hit visibility and its two high-traversal primary traces. Diffuse shading is now its largest single marker. On Cyberpunk the two specular stages still total about 15 ms at base clocks. On New, inspect the fixed-view stalls and the recurring route section across frames 190–194. The next controlled measurement should isolate diffuse visibility scheduling with the same per-receiver weights and seeds, and capture an actual slow interval with reliable counters. The added CPU recording cost also warrants a measurement of repeated strip bindings. Keep both frame targets, display pacing and visual quality open.

## Reflection work

The first candidate still spent 15.52–19.08 ms in one specular shader in the standard traces. The new path keeps the primary trace and receiver grid. Only a surviving reflected segment on a binary-visibility surface is deferred. Transmission, media, unfiltered rendering and unsupported storage or dispatch limits use the original path.

- [Recording](../../ZenRender/Source/Features/GI/PerPixelLighting.cpp) divides the sampled grid into four strips at 4K. Each strip has capacity for every receiver to continue once. One 80-byte record per receiver takes 159.375 MiB at 3840 × 544. The cap is 160 MiB per graph, further limited by the device. The counter and indirect arguments share 16 bytes. A separate clear defines the scatter output before the first strip. The graph orders setup, producer, indirect consumer and reuse of the same storage.
- [Emission](../../ZenRender/Shaders/GI/reflection_work.glsl) reserves one contiguous range per nonempty 8 × 8 workgroup. All invocations participate in barriers, including the partial edge. The indirect launch uses 256 groups per row. The count guards unused slots. [The initial pass](../../ZenRender/Shaders/GI/per_pixel_specular_shade.comp) computes the original pixel address for deterministic mirror and cache samples. It retains the receiver factor, first distance, current hit radiance, origin, direction, roughness, throughput, residual flag and next seed at full precision.
- [The terminal pass](../../ZenRender/Shaders/GI/per_pixel_specular_last.comp) runs the original bounded ray query and shades the last hit with the shared surface shader. An escape contributes reflected radiance while preserving the primary distance. The ray limit, cutoff, sampling dimensions, analytic sources, exposure, invalid value and valid-zero semantics stay unchanged. No upscaling, frame generation, skipped pixels, depth-of-queue increase or change to reference tolerances.
- [The existing graph test](../../ZenTest/RenderCore/GPU/Modules/HybridGIPassListTests.inl) changes half-alpha layers from blended to cutout. It checks selection of the inline path, delivery of tasks and indirect arguments to the last strip, and subsequent dependencies into reconstruction or REBLUR. It also covers a disabled specular lobe.

The full-frame queue prototype cost 14.92 GiB peak in Bistro, up from 13.07 GiB on the first candidate. Its diagnostic mean was 44.30 ms. Bounded strips reduced the peak to 13.53 GiB. Compiling the queued path specifically for REBLUR reduced reported first-pass registers from 158 to 128. The terminal shader reported 122. The original shader used 128. A separate environment interpolation experiment gave 46.88 / 33.09 / 35.90 ms diagnostic means in Bistro / New / Cyberpunk, with no consistent advantage. Removed both the unbounded queue and the interpolation variant.

## Diagnostic evidence

### GPU execution

Standard 12-frame Nsight Graphics captures via `Tools/profile_hybrid_gi.py` at base clocks, starting after 150 presents. All three native extents and the main settings were verified. Columns use median marker durations in ms. Repeated instances of the same marker are added within each frame before taking the median. Active lanes are duration-weighted within each marker group. The whole-frame value comes directly from the trace. Overlapping intervals limit what can be inferred from individual durations.

| Fixed view | Frame P0 → first → strips | First specular shader → producer + terminal | Active lanes % | Diffuse shade | Both primary traces, diffuse / specular | L1 / RT stall % on producer |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Bistro | 67.36 → 62.53 → 54.21 | 19.08 → 10.31 + 2.08 | 34.35 → 48.74 / 48.80 | 13.80 | 4.84 / 4.49 | 36.07 / 25.36 |
| New | 53.32 → 47.88 → 39.50 | 17.13 → 7.02 + 2.68 | 35.59 → 47.86 / 45.70 | 7.26 | 1.52 / 1.57 | 43.29 / 7.08 |
| Cyberpunk | 56.57 → 48.35 → 47.77 | 15.52 → 9.75 + 5.25 | 51.15 → 60.15 / 57.48 | 9.66 | 1.55 / 1.52 | 35.28 / 5.73 |

Each setup group and the initial image clear individually cost under 0.02 ms in the medians. The full frame includes the task traffic, indirect dispatches, barriers, cache effects and output writes. Estimated frame memory traffic was 14.37 / 12.22 / 13.60 GB. The [trace comparison](../../build/gi-4k-5ec349ec/reflection-gpu.csv) links capture hashes to the stage and counter values. [Local-memory counters](../../build/gi-4k-5ec349ec/shader-local-memory.csv) show a median 630,592 local sectors on Cyberpunk's producer against 772,880 in the first candidate. The other producer and terminal medians were zero. Counter sampling and pipeline register counts do not identify individual spills. The shader-profiler capture did not supply a usable instruction listing.

| View | Guides | Prepare / NRD / resolve ms | Source centers / source evaluation ms | OffScreen / coverage ms | Forward opaque ms |
| --- | --- | ---: | ---: | ---: | ---: |
| Bistro | Joint | 0.76 / 6.72 / 1.75 | 1.28 / 0.24 | 2.81 / 1.14 | Deferred |
| New | Split | 0.79 / 5.60 / 1.83 | 2.29 / 0.38 | 1.80 / 0.59 | 3.48 |
| Cyberpunk | Split | 0.79 / 6.69 / 1.37 | 0.74 / 0.24 | 1.79 / 0.59 | 5.13 |

Per-dispatch data for [Bistro](../../build/gi-4k-5ec349ec/rebstrip-trace1-Bistro/medians-parts.csv), [New](../../build/gi-4k-5ec349ec/rebstrip-trace1-New/medians-parts.csv) and [Cyberpunk](../../build/gi-4k-5ec349ec/rebstrip-trace1-Cyberpunk/medians-parts.csv) include classify, pre-pass, temporal accumulation, history repair, blur, post-blur and stabilization. The longer overlapping RDG preparation spans include waits.

The [raster counters](../../build/gi-4k-5ec349ec/rastercheck.csv) show about 1.76 / 0.92 / 0.73 million input primitives for OffScreen and similar counts for ReceiverCoverage. In Bistro the two intervals saw about 1.09 and 0.37 GB. Early depth counters for OffScreen reported 21.76 million inputs with 17.72 million passing. Coverage used late depth with 32.19 million inputs and 23.14 million passing. It uses four samples, alpha-to-coverage, a separate depth attachment and the single-sample center surface to identify plane mismatches. A single center ID would lose edge information. Hardware pixel counters have different sampling and aggregation units across these passes. Exact fragment invocations and the cost removable without changing coverage remain unverified.

### Paths and frame spikes

Separate instrumented runs counted eight sampling phases on held and moving views. The [per-phase counters](../../build/gi-4k-5ec349ec/pathcounts-paths.csv) and [means](../../build/gi-4k-5ec349ec/reflection-paths.csv) separate rejected and accepted unresolved alpha candidates, shadow queries, mirror sky, pixel-integrated GGX calls and resolve rings. Counts below are per held frame. Multiple candidates can occur along one ray. The mirror filter column is an eligibility count derived at resolve.

| View | Primary diffuse reject / accept | Primary specular reject / accept | Secondary specular reject / accept | Mirror sky | Pixel GGX | Eligible finite mirrors | Nonzero edge rings |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Bistro | 153,671 / 194,223 | 117,642 / 157,540 | 24,036 / 30,312 | 3 | 0 | 2,091 | 2.95 M |
| New | 27,276 / 14,218 | 27,365 / 14,078 | 8,828 / 4,632 | 82,186 | 22,142 | 277,729 | 2.28 M |
| Cyberpunk | 19,142 / 10,919 | 25,610 / 13,870 | 20,660 / 8,551 | 221,577 | 1 | 851,245 | 1.44 M |

The 150-frame [normal-clock New capture](../../build/gi-4k-5ec349ec/queuewave-tracelong254-New/marker-only.csv) dropped performance counter samples. Only complete marker durations are used. Its median was 33.82 ms and maximum 39.45 ms. The eight slowest frames had a median 37.91 ms against 33.72 ms for the middle 80. The four producer strips together rose from 6.20 to 10.26 ms. This capture did not reproduce the more severe stalls.

In the separate New diagnostic around frames 204–207, diffuse shading rose from about 7.2 to 27.6 ms while the GBuffer stayed near 1.5 ms. Completion waits rose from about 12 to 52 ms and graph compile stayed near 7.5 ms. Another [GPU-engine sample](../../build/gi-4k-5ec349ec/rebstrip-engine1-New/engine-pacing.csv) showed little competing engine time near a spike. These samples are too coarse to assign a root cause to power, a specific shader or another process.

### Geometry and hit storage

The Bistro package has 1,296 meshes, 1,591 triangle sections and 2,832,101 triangles. A read-only comparison of the frozen asset normalized each primitive’s indices by its first vertex. It compared ordered full vertex bytes, topology, counts, material ID and material slot. The [mesh inventory](../../build/gi-4k-5ec349ec/reflection-bistro-meshes.csv) found 1,255 distinct mesh records under those criteria. The 41 repeats account for 21,954 triangles, or 0.78%. Comparing [individual sections](../../build/gi-4k-5ec349ec/reflection-bistro-sections.csv) gave 1,513 distinct records with 32,416 extra triangles, or 1.14%. These counts overlap. Neither is a runtime savings estimate. Masks, fixture status, enclosure variants, skinning, material edits and opacity mappings can further restrict sharing. The render path retains mesh identity and variant checks.

The portable [acceleration structure contract](../../ZenRHI/Include/ZenRHI/RHIAccelerationStructure.h) exposes update support. There is no compacted-size query or compact copy in the current recording and Vulkan paths. Compaction would require a separate query after build, simultaneous source and destination storage during copy, replacement TLAS references and retirement of the old generation. The small duplicate share and the earlier inconclusive immutable-build screen left the existing refit and instancing policy in place. Hardware compaction savings are unmeasured.

The original 16-byte receiver record still carries triangle identity, guide selection and packed barycentrics through shading and diffuse cache update. The last segment reuses the first segment’s sampled throughput and distance instead of rereading a receiver and repeating sampling. The task record uses 20 words. Reducing it by quantizing directions or material weights would change traversal or energy. The [single-stream experiment](ZenApp4KPerformance20261223.md) measured no reliable end-to-end benefit from separating secondary material data. No savings from narrower records are assumed.

### CPU work and residency

Separate normal-clock profiles aligned by RDG execution ID. CPU work is the median per-frame sum of compile, execute and submission. Completion waits, translation and startup-inclusive peaks use independent counters. Each pair compares P0 with the strip build. The [diagnostic ledger](../../build/gi-4k-5ec349ec/reflection-rdg.csv) includes the intermediate candidate. The largest observed graphics submitted-minus-completed serial count was two in all 18 runs.

| Workload | CPU work ms | Translation ms | Completion wait ms | Steady / peak / minimum free GiB |
| --- | ---: | ---: | ---: | ---: |
| Bistro fixed | 9.90 → 12.40 | 0.89 → 0.87 | 26.60 → 24.27 | 12.17 / 13.82 / 2.04 → 11.73 / 13.53 / 2.41 |
| Bistro route | 9.12 → 12.53 | 0.90 → 1.02 | 27.58 → 22.25 | 12.17 / 13.82 / 2.00 → 11.73 / 13.53 / 2.41 |
| New fixed | 5.88 → 9.13 | 2.47 → 7.29 | 22.93 → 12.33 | 6.50 / 8.18 / 7.98 → 6.81 / 8.65 / 7.67 |
| New route | 5.84 → 9.11 | 2.33 → 7.40 | 20.60 → 10.39 | 6.50 / 8.18 / 7.98 → 6.81 / 8.65 / 7.64 |
| Cyberpunk fixed | 4.63 → 7.20 | 2.13 → 6.12 | 33.33 → 19.57 | 6.36 / 8.10 / 8.12 → 6.67 / 8.57 / 7.81 |
| Cyberpunk route | 4.63 → 7.17 | 2.17 → 6.14 | 30.21 → 19.38 | 6.36 / 8.10 / 8.12 → 6.67 / 8.57 / 7.78 |

The two live task buffers add about 0.31 GiB steady compared with the first candidate. Bistro retains a net saving against P0. The two cities pay the increase. Completion waits fell, but repeated strip recording and compilation increased CPU work. The measurements show available heap budget. They cannot establish absence of all paging or scheduler interference.

### Separate pressure controls

Windowed, async compute enabled, TAA off, 32 hidden and 64 visible frames. Timed with the diagnostic profiler over 9–64. Values are single launches. NewSponza recorded one specular shade per frame and used the inline path.

| Pressure case | Mean / p95 ms | Steady / peak / minimum free GiB |
| --- | ---: | ---: |
| Perf_ManyLights | 23.96 / 24.16 → 20.52 / 20.63 | 5.26 / 6.88 / 9.17 → 5.57 / 7.35 / 8.86 |
| Perf_NormalMappedRoughGlossy | 15.32 / 15.84 → 14.75 / 15.18 | 5.26 / 6.88 / 9.17 → 5.57 / 7.35 / 8.86 |
| Perf_ThinGeometryOverlap | 13.75 / 14.08 → 12.98 / 13.38 | 5.26 / 6.88 / 9.17 → 5.57 / 7.35 / 8.86 |
| NewSponza | 41.53 / 42.32 → 41.65 / 42.35 | 11.31 / 13.16 / 2.84 → 11.31 / 13.16 / 2.77 |

## Validation and unresolved quality

The filtered graph test passed all four execution variants. Full-matrix pre-landing checks passed policy, 20 unit targets and 12 GPU targets, including the material-mode transition, out-of-order graph recording, cache rejection and retry. [PG08](../../build/gi-4k-5ec349ec/checkedwave-perf/report.json) passed 3/3. The visual step kept [the pre-landing run](../../build/gi-4k-5ec349ec/checkedwave-pr.log) red.

| Unmodified thresholds | P0 | Candidate | Failed checks by playground |
| --- | ---: | ---: | --- |
| [Standard PG01–PG07](../../build/gi-4k-5ec349ec/checkedwave-pr/visual/report.json) | 111/182 | 111/182 | PG02 × 3, PG03 × 57, PG04 × 7, PG06 × 4 |
| [REBLUR with required Vulkan validation](../../build/gi-4k-5ec349ec/checkedwave-reblur/report.json) | 144/182 | 144/182 | PG02 × 3, PG03 × 24, PG04 × 7, PG06 × 4 |

PG05 passed 18/18 in both modes. [Standard](../../build/gi-4k-5ec349ec/checkedwave-pr/visual-differences.csv) and [REBLUR](../../build/gi-4k-5ec349ec/checkedwave-reblur-differences.csv) comparisons matched the same failing checks and metric names. The [numeric deltas](../../build/gi-4k-5ec349ec/reflection-quality.csv) include increases and decreases. In PG04, the studio tile at roughness 0.08 had an energy error of 0.19737 → 0.19773 in the standard run and 0.19761 → 0.19800 with REBLUR. The limit remains 0.12.

[Repeated PG04 checks](../../build/gi-4k-5ec349ec/pin-ladder.csv) ran separately at each switch. 0 of 270 checks changed their set of failed metrics. The table reports the energy error of the same studio tile.

| Mode | Runs | Minimum | Median | Maximum |
| --- | ---: | ---: | ---: | ---: |
| stock P0 | 6 | 0.197614 | 0.197633 | 0.197647 |
| stock candidate | 6 | 0.197610 | 0.197625 | 0.197666 |
| reblur P0 | 3 | 0.197767 | 0.197770 | 0.197771 |
| reblur candidate | 3 | 0.197645 | 0.197663 | 0.197699 |

The stock repeat ranges overlap, and the candidate's REBLUR repeat range was lower than P0's. The small increase in the first full visual run did not recur consistently. Both builds remain above the same reference limit in every repeat.

### Matched captures

The [image and signal summary](../../build/gi-4k-5ec349ec/reflection-signals.csv) covers four fixed frames per scene and 22 route frames. The [fixed](../../build/gi-4k-5ec349ec/P0-rebstrip-signals.csv) and [moving](../../build/gi-4k-5ec349ec/P0-queuewave-signals.csv) validation captures used required sync checks. A [second route capture](../../build/gi-4k-5ec349ec/P0-samewave-signals.csv) matched P0’s validation setting. The two route captures used the same candidate executable. Each file includes full-frame linear and 8-bit errors plus 28 cropped signals. The 512 × 512 crop cannot establish full-frame signal parity. Forward direct-light channels unavailable in capture are excluded from parity claims.

| Largest frame RMS, 8-bit levels | Fixed with validation | Route with validation | Route matched to P0 | P0 route repeat | Same candidate, validation changed |
| --- | ---: | ---: | ---: | ---: | ---: |
| Bistro | 0.154 | 0.255 | 0.291 | 0.245 | 0.208 |
| New | 0.151 | 1.003 | 0.471 | 0.314 | 1.127 |
| Cyberpunk | 0.194 | 0.826 | 0.814 | 0.784 | 1.081 |

The fixed step controls simulation. NRD 4.18 still measures elapsed time when `timeDeltaBetweenFrames` is zero and uses it in the REBLUR history weight. Changing validation changes that timing. Normal-clock differences exceeded the P0 repeat in some frames. Cyberpunk reached a peak 103-level difference on the matched route, compared with 86 on the P0 repeat.

An additional [diagnostic](../../build/gi-4k-5ec349ec/reflection-raw-probe/probe.json) forced the same NRD time step in the first candidate and strip build and exposed pre-resolve specular values. This was isolated from benchmarks and oracle runs. Both edits were removed. Across 5,767,168 sampled pixels there were no class changes between invalid, zero, sky and finite. Seven finite distances in New changed by one half-precision step. Raw RGB changed on 41,993 Bistro, 170 New and 35 Cyberpunk pixels. Maximum absolute channel deltas were 0.10645, 0.11716 and 0.00391. [Raw differences](../../build/gi-4k-5ec349ec/raw-reflections.csv) and [final differences](../../build/gi-4k-5ec349ec/iprobe-qprobe-signals.csv) show peak frame RMS of 0.118, 0.233 and 0.260 levels. The timing effect explains some variation. Exact equivalence and full visual acceptance remain open.


## Reproduction

P0 was ZenEngine #5ec349ec#, ZenRender #6d0ab11#, ZenTest #bf0f464#, ZenRHI #eecf64b#. Rebuilds used the same Release path. Rebuilt executable hashes differ. All P0 switches checked the clean submodule deltas, 328 SPIR-V hashes, configuration and scene inputs. Candidate switches checked saved source deltas and 337 SPIR-V hashes, including the compiled queue variants. The [source manifest](../../build/gi-4k-5ec349ec/pin-source/manifest.json) covers reference and candidate copies of the edited files, including new shader sources. No application executable was copied. The editor and test harness ran only for validation.

| Manifest | Shaders | ZenApp SHA-256 |
| --- | ---: | ---: |
| [P0](../../build/gi-4k-5ec349ec/P0.json) | 328 | `e0819995cf0b77e8c01de82c039e508ca0eb4e82103bdbf0d294f656ab42f70c` |
| [final](../../build/gi-4k-5ec349ec/final.json) | 328 | `47fbd56ea3bcaa7a4878a7cb0ca2911c0f530d79fd3909e891205a8523f66649` |
| [rebstrip](../../build/gi-4k-5ec349ec/rebstrip.json) | 337 | `0daee11a321eb0c7fd1ad008298f59397cbdca5ed9501d6b4b64a0717429e68a` |
| [queuewave](../../build/gi-4k-5ec349ec/queuewave.json) | 337 | `e9adf73c6523bb1c5164d7af156f15ee307bc287aabbe408394337894f5629df` |
| [checkedwave](../../build/gi-4k-5ec349ec/checkedwave.json) | 337 | `09101f4b73fd2fd9cb4dab47945f178bb048db7286316dfed2f5c7fbce68bb6a` |
| [pinref1](../../build/gi-4k-5ec349ec/pinref1.json) | 328 | `b77d687cd869ad71c1f9375d996a926606905df042e162bc243d370107693720` |
| [pinq2](../../build/gi-4k-5ec349ec/pinq2.json) | 337 | `21b6235b9cab15151dc677f6ae82ce7ff91dc74d8bd6c4d51a5198bb98dc3cd5` |
| [pinref3](../../build/gi-4k-5ec349ec/pinref3.json) | 328 | `cf76e6874c8948a7e0cc5329bf5f44f5e92b288502da8bef7c0b878fdae25d2b` |
| [landwave](../../build/gi-4k-5ec349ec/landwave.json) | 337 | `7f650fa0db0f5128fc9a28d0ee96cc38f4c5170908c967be5a39801dccd99193` |

Use the corresponding `application-command.json` and `timing.json` from the [evidence archive](../../build/gi-4k-5ec349ec/reflection-evidence.zip) with fresh output paths from the engine root. Preserve the sibling scene packages, camera and light paths. In the [measurement directory](../../build/gi-4k-5ec349ec/), each run’s `inputs.json` identifies its build and setup. All frame intervals and raw process-local present samples for the paired launches are included. The larger GPU captures and image buffers remain local with hashes in their manifests. The first report and archive describe the earlier candidate.
