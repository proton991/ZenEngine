# Native 4K Bistro hit lighting and lobe allocation

**The outgoing cache missed the performance target.** In the fixed view the sampler could avoid only 11,958 of 4,422,671 first-hit visibility traversals per frame. Matching the surface and keeping it current cost more than the avoided work saved in ordinary presentation runs. Both the 30 and 60 FPS milestones remain open. See the [retained configuration and six-workload results](ZenApp4KReflections20261223.md).

## Matched application runs

Release ZenApp on RTX 5080, Vulkan hardware RT, threaded RHI, fullscreen, fixed step, async compute off, GPU culling on, VSync and UI off. Framebuffer, render and GI were each 3840 × 2160. TAA, REBLUR, temporal ReSTIR, native shadows and full-resolution output stayed enabled. No scaling or frame generation. All timed launches used the same Street setup, asset, environment and saved camera inputs. See [run identities and results](../../build/gi-4k-5ec349ec/out-presents.csv).

| Bistro | Fixed mean / p95 / p99 ms | Fixed FPS | Walk mean / p95 / p99 ms | Walk FPS |
|---|---:|---:|---:|---:|
| Retained full rate | 44.91 / 51.16 / 52.03 | 22.27 | 39.24 / 50.62 / 53.04 | 25.48 |
| Outgoing cache, full rate | 48.12 / 58.73 / 66.23 | 20.78 | 41.10 / 57.20 / 59.96 | 24.33 |
| Paired broad specular | 45.65 / 54.47 / 57.46 | 21.91 | 39.66 / 53.08 / 56.57 | 25.21 |

Each row is one short screen per view. A process-local QPC layer timed successful Vulkan present calls, with engine profiling and validation off. After 128 hidden frames the fixed run measured 200 intervals ending at frames 101–300 and the walk measured all 335 intervals after the first visible frame. Percentile ranks use floor((N−1)p). The layer cannot measure displayed pacing or drops. Timing variation between controls is substantial. A small difference in this screen cannot establish a repeatable speedup.

## What can terminate

The [existing four-way cache](../../ZenRender/Shaders/GI/diffuse_cache.glsl) has 262,144 slots. It stores irradiance divided by π from finite indirect hits. Its key and confidence cannot establish the outgoing contribution of a particular triangle. The hit still needs local direct, sky, emission and the actual material response. Of 4.057 million fixed-view diffuse hits passing an optimistic cache mask, 3.947 million also had a punctual specular term. The diffuse reservoir needs a reconnectable Lambert component separate from the local term.

[Eight-phase instrumentation](../../build/gi-4k-5ec349ec/irrwork-means.csv) counted these populations in millions per frame. The optimistic mask uses binary opaque material, non-mirror transport, sufficient segment length and footprint, diffuse without a selected glossy continuation and a matching incident key. Mature means at least five history increments. The last column counts selected shadow connections on that subset before interval clipping.

| Stage | Hits fixed / walk | Mature fixed / walk | Shadow connections fixed / walk |
|---|---:|---:|---:|
| Diffuse | 6.360 / 6.526 | 4.000 / 4.157 | 3.398 / 3.502 |
| First specular | 5.745 / 5.789 | 2.680 / 2.658 | 2.246 / 2.216 |
| Terminal specular | 0.950 / 1.040 | 0.394 / 0.426 | 0.321 / 0.352 |

Even granting that optimistic mask every lookup, only about 20,265 fixed first-hit visibility lanes per frame were in groups where all the visibility work could disappear, and only 2,235 shading lanes were in groups that could entirely bypass light work. These are counts for that lattice. The redesigned lookup below has its own finer lattice and eligibility counts.

### Outgoing representation

The read-only local [RTXGI v2.9.0 comparison](RTXGIBistro20261223.md) identifies the checkout and modes. In `E:\Dev\RTXGI\Samples\IndirectDiffuse\Shaders\SharcIndirectDiffuse.hlsli`, `CanQuerySharc` tests segment length and GGX footprint. On a successful `SharcGetCachedRadiance` query the path can end before local light sampling. The update path uses `SharcUpdateHit`, `SharcSetThroughput` and `SharcUpdateMiss`. In `Libraries\Sharc\include\SharcCommon.h`, `SharcResolveEntry` merges new samples, limits history and evicts stale entries. Zen's first reflected hit has a different ownership boundary because the directional lobe may still continue. The trial kept those paths intact.

* The existing fresh diffuse stage proposed one in eight samples before temporal reuse. It evaluated the cosine component of the same weighted draw with its true visibility, unit reflectance and zero emission. This yields a demodulated outgoing diffuse estimate containing shadowed and unshadowed direct light, compact and residual sky, and the finite indirect term exactly once. Emission stays local. The diffuse estimator and both primary lobe rates stayed unchanged.
* The prototype appended a separate direct-mapped table to the two existing buffers. Each slot used 48 bytes of history, 48 bytes of staging and a four-byte claim. The 262,144 slots request 25 MiB extra. At most one producer wins the atomic claim each frame. The existing resolve dispatch publishes the new history after all reads and writes. A gap or collision restarts confidence. The moving average caps at 32 samples and queries require six consecutive samples.
* The hash addresses a slot. Acceptance compares the full first index, node, material, packed shading normal, signed world cell and level. Cell width is one quarter of the incident lattice. The test excludes backfaces, near-edge barycentrics, strongly deviating normals, iridescence, alpha, material layers and transmission. It checks the segment against the cell diagonal and the projected launch footprint against the cell width. The original material lookup, lobe selection and emission precede termination. The selected diffuse response includes the existing lobe probability. A successful return skips light selection, the separate incident lookup and visibility. No eligible path had a pending glossy continuation.
* The previous temporal receiver must be nonempty and pass the engine's reprojection, identity, plane and normal checks. Scene replacement, geometry, surface, environment, origin, camera cuts and setting changes follow the existing history invalidation. Lighting revisions also disable reads on the change frame and prevent old color from entering the new average. A light-set change clears the buffers. The table approximates shading within a cell. Even exact primitive identity cannot prove uniform visibility across a shadow edge.

### Measured reuse

The [counter build](../../build/gi-4k-5ec349ec/outcounts-means.csv) continued through the original shader after a would-be return. It counted queries reaching the hardware interval test with a nonempty interval in binary visibility mode. The timing build returned immediately. Atomic update winners may differ between launches. Counts measure the counterfactual in the instrumented run.

| Per frame | Fixed | Walk |
|---|---:|---:|
| Training proposals / unique writes | 541,400 / 221,550 | 569,644 / 224,938 |
| First-hit candidates | 4,148,029 | 4,096,553 |
| Long and broad enough | 3,323,287 | 3,319,103 |
| Surface eligible | 2,655,046 | 2,669,737 |
| Exact key matches | 187,467 | 172,345 |
| Mature | 14,315 | 12,194 |
| Would return after receiver validation | 13,627 | 11,616 |
| Avoided / original first-hit queries | 11,958 / 4,422,671 | 9,838 / 4,401,540 |
| Avoided fraction | 0.270% | 0.224% |

Each fixed frame produced about 18.5 slot writes per avoided traversal. The avoided lanes filled only 3.58% of their participating subgroup capacity. Just 0.625 visibility lanes per frame on average were in subgroups losing the entire visibility branch. Reconnection and reverse temporal tests were untouched. Surface matches and sustained sample coverage limit this design long before receiver validation. Relaxing identity or allowing stale lighting would undermine the reason for the guards.

## Separate Nsight Graphics measurements

[GPU Trace measurements](../../build/gi-4k-5ec349ec/out-nsight.csv) used [the project profiler](../../Tools/profile_hybrid_gi.py) with base clocks, 150-present trigger and 12 fixed-view frames each. Median GPC clock was about 2293 MHz. Both render extents and the framebuffer were verified in every export. Four reflection strips are summed per frame and counters are duration weighted within a frame. Ranges can overlap. The paired capture sessions exported all 12 frames before the profiler terminated ZenApp and logged a connection teardown message.

| Median ms unless stated | Full rate | Outgoing | Sparse specular |
|---|---:|---:|---:|
| Frame median / mean / p95 | 56.02 / 57.22 / 62.76 | 55.72 / 56.48 / 57.25 | 53.03 / 55.52 / 61.37 |
| Diffuse / specular trace | 5.08 / 5.10 | 4.83 / 4.96 | 5.09 / 5.33 |
| Diffuse shade | 14.28 | 14.06 | 13.72 |
| First / terminal specular shade | 10.39 / 2.48 | 10.79 / 2.10 | 9.50 / 1.47 |
| Cache update / resolve | 0.0013 / 0.0132 | 0.0506 / 0.0585 | 0.0013 / 0.0131 |
| REBLUR hit-distance reconstruction / pre-pass | off / 0.951 | off / 0.951 | 0.346 / 0.960 |
| Active lanes, diffuse / first / terminal % | 68.01 / 48.84 / 48.73 | 67.76 / 48.28 / 48.79 | 68.52 / 34.61 / 48.11 |
| First specular L1 / RT stalls % | 36.42 / 25.35 | 36.52 / 24.24 | 35.05 / 23.37 |
| First specular active warps % of peak | 27.28 | 27.89 | 26.83 |
| Frame traffic GB | 14.81 | 14.96 | 13.99 |

Outgoing training runs inside diffuse shading. Its extra writes order the original cache update after diffuse. The standalone cache markers alone cannot isolate its cost. First-hit traffic rose from 2.63 to 2.76 GB. The 0.30 ms median frame improvement is smaller than the variation in unchanged work. Both ordinary routes were slower. First-hit and terminal compiler register counts were 128 and 122 in all three configurations. The outgoing path raised diffuse from 118 to 120 and resolve from 21 to 27. The full-rate control and outgoing shader ranges reported zero median local sectors for the three shading stages. Sparse first-hit shading reported 31.24 million. The trace cannot identify spills separately. Active warps include overlapping work.

[Normal-clock diagnostic runs](../../build/gi-4k-5ec349ec/out-timestamps.csv) used engine profiling. Mean engine interval / p95 in ms was 42.43 / 43.08, 43.31 / 43.89 and 41.77 / 42.40 respectively. Completion waits were 18.18, 23.83 and 17.13 ms. These waits can overlap GPU work. RDG reported 0.362 ms for sparse hit-distance reconstruction and 1.159 ms for its pre-pass against 0.861 ms for the control pre-pass. Timestamp scopes overlap, especially the terminal reflection strips. Use Nsight for the stage comparison. Peak VMA device-local allocation was 13.53 GiB in each ordinary and diagnostic run. The allocation peak hides the additional requested cache bytes.

## Independent estimator screens

1. **Compensated light sampling.** On an eligible first diffuse branch of a reflection, always retain emission and the incident cache contribution. Stop half the remaining direct and sky trials and double the survivors. The first fixed control / trial gave 48.14 / 46.58 ms. Reversing order gave 46.23 ms for the trial against 45.31 ms for the control. Their p95 values were 47.91 and 46.25 ms. The [complementary draws](../../build/gi-4k-5ec349ec/irrhalf-linear.csv) averaged −0.0124% in final linear energy after filtering. The maximum moving RMS difference was 0.000294. The gain did not repeat.
2. **Shared primary intersection.** A broad isotropic non-coat receiver could use one common diffuse proposal with its actual PDF for both lobes. The reflection used its own density over that proposal. Both lobes had a sampled segment and its original physical hit distance. This required no sparse reconstruction. Mean / p95 was 46.80 / 54.25 ms versus 45.31 / 46.25 ms. [Fixed energy](../../build/gi-4k-5ec349ec/irrshared-linear.csv) changed by +0.00334% and maximum walk RMS was 0.000084. Removed before testing outgoing reuse.
3. **Sparse broad specular.** The original full-rate diffuse, temporal reservoir and cache update remained. Only pairs of adjacent rough dielectrics with compatible receiver identity, normals, roughness and two supported directions were eligible. A separately hashed frame phase picked one member of a horizontal pair on a two-dimensional alternating pattern. Both original direction proposals were evaluated to establish support. The surviving path used twice the radiance weight for its residual and any queued continuation. The analytic compact source stayed full rate. Hit distance was never multiplied. The extra direction work and reduced lane utilization limited the benefit.

The installed NRD 4.18.0 README describes probabilistic selection in “Noisy inputs”. `Shaders/REBLUR_HitDistReconstruction.cs.hlsl` reconstructs distances and copies input radiance. The sparse experiment used a distinct skipped record, zero residual radiance and zero NRD distance on a valid receiver, keeping the sky sentinel for an actual miss and the usual invalid-receiver state. It enabled `AREA_3X3` in the joint REBLUR chain, retaining nonzero diffuse and specular pre-pass radii of 30 and 50. The true miss and mirror branches in [resolve](../../ZenRender/Shaders/GI/per_pixel_reblur.glsl) stayed intact. The resolved result still changed materially.

[Pair instrumentation](../../build/gi-4k-5ec349ec/outpairs-events.csv) found 2,270,904 skipped first rays per fixed frame and 2,345,968 per walking frame. Skipped and sampled member counts agreed in each phase, with zero unmatched pairs. Of the surviving paired samples, 286,481 and 289,470 respectively were real sky misses.

## Energy and motion

The comparisons used full linear RGB at fixed frames 101–108 and walking frames 71–73, 127–129 and 203–205. A 512 × 512 center crop also captured the lighting record. [Fixed crop variance](../../build/gi-4k-5ec349ec/out-crop-variance.csv) uses the resolved specular contribution at index 3 in the 28-component realtime layout. Indices 4 and 5 in the initial diagnostic tables describe emission and escaped diffuse. All camera matrices, sample frames, history reset metadata and quality settings were matched.

| Change relative to retained output | Outgoing | Sparse specular |
|---|---:|---:|
| Fixed whole-image mean RGB | +0.00351% | +0.24505% |
| Fixed whole-image temporal variance | +0.00092% | −0.02067% |
| Fixed crop specular mean / temporal variance | +0.00208% / −0.00151% | +3.12242% / +0.51689% |
| Walk crop specular mean | +0.00154% | +1.89942% |
| Maximum walk frame RMS | 0.000065 | 0.000502 |
| Maximum walk specular RMS on rejected reprojections | 0.000159 | 0.001155 |
| Maximum light-toggle frame RMS | 0.000116 | 0.001449 |

[Outgoing differences](../../build/gi-4k-5ec349ec/outgoing-crop.csv) and [sparse differences](../../build/gi-4k-5ec349ec/outsparse-crop.csv) use 198,430 in-crop receiver samples with a failed motion, identity, plane or normal check over six adjacent-frame pairs. This is a disocclusion proxy. The light sequence disabled Bistro's directional light at frame 65 and restored it at 89. The outgoing direct component matched on every sampled frame. The largest full-frame single-channel difference reached 0.148 on frame 89. In a separate warmed [counter sequence](../../build/gi-4k-5ec349ec/outcounts-events.csv), every query was disabled on both change frames, and all entries stayed below maturity on subsequent sampled frames. These short checks cannot establish absence of bias, leakage or ghosting. Neither design proceeded to broader validation.

## Second coverage study without early exits

The local SHaRC implementation uses logarithmic distance levels, floored world coordinates and three biased geometric-normal sign bits in `Libraries/Sharc/include/HashGridCommon.h`. `HashGridTypes.h` sets a 16-entry search bucket. `Samples/IndirectDiffuse/Shaders/Pathtracer.hlsl` enables material demodulation. `CreateSharcHitData` derives its factor from albedo and the Fresnel response. The spatial hash does not require matching the triangle or material ID. The sample's `UI.h` sets update downscale 5, scene scale 50, accumulation 20 and stale limit 60. `Pathtracer.cpp` dispatches 768 × 432 updates at 4K. `TraceSharcIndirectDiffuseUpdateRays` selects sparse GBuffer roots, deposits their own lighting and propagates later vertex and miss radiance to earlier entries with per-segment throughput. This gives it a source of samples even before a secondary hit. Zen's demodulated cosine term cannot be inferred from the combined primary color without separating directional response, direct light and emission.

The [coverage build](../../build/gi-4k-5ec349ec/outcoverage.json) kept every query, original shading result and both full-rate lobes. It recorded four independent 262,144-slot diagnostic histories together. There was no timing inference from this instrumented build. The original guards stayed enabled. A live slot accepts only a compatible producer until a missed frame clears it. A different light revision clears confidence. The fixed and moving screens used eight frames after 128 warmup frames.

* **Protected** keeps the strict triangle and normal key, diffuse proposals and fine lattice. Protection prevents unrelated claims from evicting an active key before its own update.
* **Matched** additionally proposes one in eight eligible first-hit diffuse selections, demodulating their actual result where all response channels are positive. Those draws always pay the original lighting cost. Specular producers precede diffuse producers.
* **Patch** keeps the same node and material, groups shading normals in 1/31 steps and allows another triangle only if it shares an indexed edge with the original anchor and their geometric normal dot product exceeds 0.999999. The anchor stays fixed to prevent chains of small changes from crossing a surface. This is a potential coverage bound. Adjacency cannot prove uniform lighting across the patch.
* **Wide** applies the patch rules at four times the cell width. The length and footprint tests use that larger width, reducing the fixed eligible population to 2.302 million.

The diagnostic tracks first and second moments of demodulated luminance. The screen requires at least six consecutive samples and standard deviation no greater than half the mean, then checks receiver reprojection and reserves training samples. That extra stability screen is a diagnostic assumption. It cannot certify color or visibility agreement.

| Fixed, thousands per frame | Writes / refreshed | Key / guarded | Age ≥6 / stable | Potential exits | Skippable traversals fixed / walk |
|---|---:|---:|---:|---:|---:|
| Protected | 129 / 18 | 236 / 236 | 153 / 92 | 87 | 66.6 / 51.1 |
| Matched | 141 / 27 | 288 / 288 | 213 / 116 | 96 | 71.7 / 57.9 |
| Patch | 151 / 53 | 759 / 662 | 510 / 218 | 176 | 131.5 / 123.0 |
| Wide | 141 / 55 | 1,103 / 690 | 549 / 169 | 134 | 96.4 / 94.2 |

[Producer and consumer counts](../../build/gi-4k-5ec349ec/outcoverage-means.csv) include the age distribution, occupancy, blocked insertions, and [per-phase results](../../build/gi-4k-5ec349ec/outcoverage-events.csv). With the fine patch key, 541,400 diffuse and 331,931 reflection proposals filled about 57.6% of the table. About 452,096 fixed queries found entries with at least 16 updates. Only 24,511 potential exits crossed a triangle boundary. The wide arm rejected 413,197 superficial matches at its connectivity test alone. More raw matches did not yield more stable reuse.

**Stop before another timing build.** The fine patch arm would avoid 2.97% of first-hit visibility traversals fixed and 2.79% moving. Its saved lanes occupied 5.41% and 4.80% of participating subgroup capacity. Only 4.75 and 4.50 lanes per frame were in groups that could drop the entire visibility branch. At a proportional cost, even eliminating 176,357 complete first-hit invocations out of 5.745 million corresponds to about 0.32 ms of the 10.39 ms producer. This optimistic estimate ignores live material evaluation, divergent survivors and the additional connectivity checks. The earlier simpler lookup already showed a 0.40 ms producer increase and a 0.095 ms increase in cache markers. There is insufficient evidence for a whole-frame benefit. No validity or maturity thresholds were relaxed in the retained build.

## Restoration

Both timing candidates and the coverage build passed short Bistro runs with required Vulkan validation. The initial outgoing attempt bound the history to the terminal shader as well and failed graph construction. The corrected binding was limited to the first shader before any timings. [Full-rate restoration](../../build/gi-4k-5ec349ec/outstable-safe.log) verified the NRD source and rebuilt all Release targets. [Post-coverage restoration](../../build/gi-4k-5ec349ec/outcovered-safe.log) again verified the original source deltas, configuration and 337 shader hashes. The [evidence archive](../../build/gi-4k-5ec349ec/outgoing-evidence.zip) stores variant sources, run identities, inputs, counters, diagnostics and trace hashes. Raw traces and image buffers remain local. The six-workload gates and prior visual failures are unchanged.
