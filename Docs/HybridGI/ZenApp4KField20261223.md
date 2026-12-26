# Native 4K diffuse lighting fields in Bistro

**Keep the [validated renderer](ZenApp4KReflections20261223.md).** The paired field removed 1.77 million hit evaluations and 7.53 million net visibility traversals per fixed frame. It still cost 0.22 ms more per GPU frame and increased filtered diffuse temporal variance by 16.6%. Using only fresh lighting saved 5.97 GPU ms but increased filtered variance by 14.8%. A two-frame prefilter recovered little of that loss. No variant advances to the cities or to acceptance testing.

The [restored control](../../build/gi-4k-5ec349ec/fieldreturn-light1-Bistro/pacing.json) measured 45.59 ms mean, 51.94 ms p95 and 21.94 FPS. It needs another **12.25 ms at the mean and 18.60 ms at p95** for 30 FPS, or 28.92 and 35.27 ms for 60 FPS. Both gates remain open across the [six retained workloads](ZenApp4KArchitecture20261223.md). The existing visual failures remain open.

## What was populated

ZenEngine's [world-space cache](../../ZenRender/Shaders/GI/diffuse_cache.glsl) estimates finite incident irradiance divided by π. The [previous outgoing cache](ZenApp4KOutgoing20261223.md) rarely found mature samples at the queried secondary hits. This study instead scheduled work directly from the native receiver grid. The independent reflection sampler, reflection queues, first-hit records, world cache, TAA, receiver material response and REBLUR configuration stayed in place.

Two read-only references informed the design. Local RTXGI v2.9.0 uses segment length versus voxel diagonal and lobe eligibility in `Samples/IndirectDiffuse/Shaders/SharcIndirectDiffuse.hlsli` (`CanQuerySharc`). Its update rays and `SharcUpdateHit` / `SharcResolveEntry` in `Libraries/Sharc/include/SharcCommon.h` propagate and resolve lighting from traced paths. Local UE5 5.9.0 uses depth and tangent-plane support around four probe taps in `Engine/Shaders/Private/Lumen/LumenScreenProbeGather.usf`. Its integration consumes directional irradiance using `InterpolateScreenProbeIrradiance`. The [reference review](ZenApp4KCoherence20261223.md) and [RTXGI comparison](RTXGIBistro20261223.md) record the revisions and workload differences. Neither system establishes the visibility of a shifted ZenEngine segment.

### Receiver history budget

The [baseline counter run](../../build/gi-4k-5ec349ec/fieldprobe-events.csv) measured the full grid over eight jitter phases after 128 warmup frames. Motion here means the first eight measured frames of the Bistro route. Values are millions per frame. Hardware counts occur at the query initialization after interval clipping. Counters were off during timing.

| Work or eligibility | Fixed | Moving |
|---|---:|---:|
| Valid diffuse trials including zero trials | 7.338 | 7.493 |
| Finite endpoints | 6.360 | 6.526 |
| Hard opaque endpoints | 5.661 | 5.913 |
| Existing receiver geometry agreement | 6.853 | 7.036 |
| Identical reprojected position | 0 | 0 |
| Near receiver with tight normals | 3.726 | 3.700 |
| Near plus eligible endpoint and footprint | 2.986 | 3.044 |
| Optimistic half-rate consumers | 1.493 | 1.522 |
| Remaining finite shading budget | 4.867 | 5.004 |
| Their potentially avoided light queries | 1.284 | 1.304 |
| Their potentially avoided temporal queries | 2.594 | 2.651 |

The stricter screen required matching nonzero node and facing, valid motion and history, separation within one projected pixel, plane deviation within a quarter pixel radius and the engine threshold, shading normal dot ≥ 0.999 and geometric dot ≥ 0.9999. The segment had to span eight pixel radii. Coated, anisotropic, mirror, nonopaque and layered cases were excluded from the skip. Lighting changes invalidate the reservoir read in [PerPixelLighting.cpp](../../ZenRender/Source/Features/GI/PerPixelLighting.cpp). Geometry, surface, origin, environment, camera and settings invalidation belong to [PerPixelGIFeature.cpp](../../ZenRender/Source/Features/GI/PerPixelGIFeature.cpp).

The [free-observation diagnostic](../../build/gi-4k-5ec349ec/screen-source/fieldfloor/manifest.json) kept the real first ray and paid for the eligibility checks. Alternating 8×8 regions skipped hit lighting and temporal resampling on the qualifying lanes. The omitted observations were black and unavailable to the next reservoir. The counts above are potential skips measured on the original history. Subsequent history and activity can change in the diagnostic. Even without a radiance producer or connection test this saved only 1.55 GPU ms. A nearby position alone cannot prove visibility. This design stopped at the work estimate.

### Current-frame producer and consumer

The [second diagnostic](../../build/gi-4k-5ec349ec/screen-source/fieldpair/manifest.json) priced current hit shading on one side of a compatible vertical pair, a real all-geometry visibility traversal to the partner and a shared-memory exchange. It omitted the second angular response, correct estimator weights and unrelated temporal work. Its 51.28 ms GPU median was already 1.66 ms slower than full fresh lighting without temporal reuse. Both diagnostics produce invalid images.

The [paired prototype](../../build/gi-4k-5ec349ec/screen-source/fieldshare/manifest.json) kept both original native diffuse rays. The receiver pair had to agree on surface, orientation, plane, motion validity and material eligibility before a hash selected the producer independently of its sampled hit. The producer shaded its hard opaque, non-iridescent point. A compatible receiving neighbor could consume that point only after a current segment test with the full geometry mask and alpha handling. Misses retained their own residual sky. Nonshareable endpoints paid for their own lighting. Layered transport, unsupported grids and spatial reuse stayed on the original path. New lighting invalidated pairing. Paired lanes cleared temporal reservoir confidence. No lighting sample from an earlier frame entered the pair.

For a sampled point, let a and b be the receiver cosines, and J the solid-angle Jacobian from producer to neighbor. The producer share is s = a / (a + J b), with s = 1 outside mutually visible support. Multipliers 2s and 2(1 − s) include the one-half producer selection probability. Each applies to the corresponding outgoing response with the producer's mixture weight. The two views share the incident lighting sample and its visibility. They evaluate directional albedo, energy compensation and punctual BRDF separately. The light selection uses the combined unoccluded mass and the selected inverse probability. Finite cached irradiance, emission and hit-side sky enter at the lit point. Compact receiver sky stays in resolve and deferred material weighting stays at the receiver. Probability factors never scale distances.

This changes the estimator and the correlation of its samples. In particular a receiver may have its own nonshared response and a partner response. The experiment carries one guide distance, using the visible partner distance when present. Correctness at silhouettes, overlap of the two domains and motion quality were not established. No production path uses this rule.

| [Actual work](../../build/gi-4k-5ec349ec/fieldmeasure-events.csv), millions per frame | Fixed | Moving |
|---|---:|---:|
| Paired receivers | 4.334 | 4.345 |
| Eligible finite producers | 1.773 | 1.804 |
| Skipped finite evaluations | 1.774 | 1.804 |
| Remaining finite evaluations | 4.586 | 4.722 |
| New partner traversals | 1.772 | 1.803 |
| Visible partner contributions with nonzero signal | 1.740 | 1.770 |
| Remaining hit-light traversals | 3.662 | 3.778 |
| Remaining temporal traversals | 3.245 | 3.513 |
| Total visibility before → after | 16.210 → 8.680 | 16.675 → 9.095 |

The producer, visibility and resolve share one dispatch, 1 KiB of workgroup storage and one barrier on complete 8×8 groups. There is no separate update pass, persistent field allocation or global queue. The full pass time includes those costs. The [moving reference crops](../../build/gi-4k-5ec349ec/field-reveals.csv) contained 1,392,183 valid receiver samples over six consecutive pairs. The [reprojection check](GICapture.md#offline-comparison) found 810 clear reveals with nearer geometry at every contributing tap. Only 274 could satisfy the geometry and motion portion of the pair rule. The missing coat and anisotropy byte and endpoint visibility make this an upper bound. Another 287,724 samples with uncertain history were counted separately. This is a coverage study on retained output, not motion validation of the rejected experiment.

### Independent temporal alternatives

The [fresh-only screen](../../build/gi-4k-5ec349ec/screen-source/fieldnative/manifest.json) kept every real hit and local connection. It populated the history buffer but used no prior temporal pair in the full-rate binary REBLUR variant. The [one-lag screen](../../build/gi-4k-5ec349ec/screen-source/fieldmoment/manifest.json) used the same 48-byte storage to retain one unfiltered Lambert observation, including zeros, and receiver guides. It averaged current and previous finite diffuse observations only on close matching surfaces with matching packed material and tight normals. Local directional terms, residual sky and physical distances remained current. No filtered value fed back. Both experiments changed the temporal estimator inside the shader even though the setup still requested temporal reuse.

## Matched fixed Bistro measurements

Release ZenApp, RTX 5080, Vulkan hardware RT, threaded RHI, fullscreen 3840 × 2160 framebuffer, render and GI, one sample per eligible lobe, TAA, fixed step, GPU culling, async compute and VSync off. No upscaling or frame generation. The [ordinary runs](../../build/gi-4k-5ec349ec/fieldsummary-runs.csv) used 128 hidden warmup frames and 200 scored present intervals after lead-in. Busy graphics clocks were 2985–3000 MHz. The [Nsight traces](../../build/gi-4k-5ec349ec/field-nsight.csv) used 12 frames near 2293 MHz. [Profiled application timestamps](../../build/gi-4k-5ec349ec/field-timestamps.csv) are separate and can overlap. These are single screens bracketed by controls. Tail samples are variable. None of the rejections requires inferring a repeatable improvement from one run.

| Screen | Present mean / p95 / p99 ms | GPU median / p95 ms | Diffuse shade ms | Active lanes | Diffuse DRAM GB |
|---|---:|---:|---:|---:|---:|
| Control | 45.04 / 50.07 / 53.85 | 55.59 / 62.46 | 14.18 | 68.4% | 3.98 |
| Free observation diagnostic | 46.44 / 58.42 / 63.65 | 54.04 / 54.44 | 12.59 | 56.6% | 3.36 |
| Fresh only | 43.10 / 55.34 / 61.04 | 49.62 / 57.28 | 8.31 | 68.0% | 3.33 |
| Pair cost diagnostic | 44.47 / 55.79 / 60.93 | 51.28 / 51.51 | 10.20 | 60.6% | 2.79 |
| Two-view pair | 47.52 / 58.90 / 64.87 | 55.81 / 56.54 | 14.06 | 56.7% | 3.10 |
| One-lag Lambert | 43.26 / 53.92 / 60.93 | 49.59 / 56.05 | 8.40 | 68.4% | 3.76 |
| Restored | 45.59 / 51.94 / 54.81 | — | — | — | — |

The complete pair cut diffuse RT stall share from 49.6% to 38.0% and L1 stall share from 30.0% to 27.0%. The register metric rose from 81.6 to 90.1 and active warp occupancy from 29.0% to 30.0%. No local sectors were reported for diffuse shading. Additional angular work, less uniform execution, communication and the remaining temporal fallback together consumed the apparent savings. The traces cannot isolate each cost. Whole-frame traffic fell from 14.75 to 13.86 GB. [Application allocations](../../build/gi-4k-5ec349ec/fieldsummary-memory.csv) were 13.53 GiB peak and 11.73 GiB steady, with at least 2.17 GiB of heap headroom. Board-wide samples reached 15,525 MiB and include other allocations.

## Energy and variance

Frames 101–108 used the same central 512×512 crop and [matched receiver checks](GICapture.md#compare-diffuse-lighting-before-and-after-reblur). The retained reference matched scene inputs, renderer and RHI source changes, configuration and all compiled shaders. Energy covers 1,947,619 valid trials. Temporal population variance covers 130,166 stable raster positions. Each entry gives percentage change in mean linear RGB and variance. Raw combines residual sky and finite bounce. Filtered is the demodulated resolved combination.

| Screen and view cosine | Raw energy / variance | Filtered energy / variance |
|---|---:|---:|
| [Fresh](../../build/gi-4k-5ec349ec/fieldnative-diffuse.json), (0, 0.2] | +0.96 / +106.0 | +0.43 / +6.6 |
| Fresh, (0.2, 0.5] | −0.23 / +194.4 | +0.60 / +11.1 |
| Fresh, >0.5 | +0.08 / +20.4 | +1.69 / +16.6 |
| [Pair](../../build/gi-4k-5ec349ec/fieldshare-diffuse.json), (0, 0.2] | +0.45 / +104.7 | −0.26 / +3.6 |
| Pair, (0.2, 0.5] | −0.55 / +195.8 | −0.22 / +19.5 |
| Pair, >0.5 | +0.08 / +23.1 | +0.58 / +19.0 |
| [One-lag](../../build/gi-4k-5ec349ec/fieldmoment-diffuse.json), (0, 0.2] | +1.01 / +104.8 | +0.40 / +5.8 |
| One-lag, (0.2, 0.5] | −0.37 / +145.9 | +0.47 / +9.1 |
| One-lag, >0.5 | +0.13 / +7.9 | +1.65 / +15.4 |

Direct, emitted, compact sky and raw residual sky crop samples matched exactly. Aggregate specular energy differed by less than 0.01% in each screen. [Pair component data](../../build/gi-4k-5ec349ec/fieldshare-fixedimage-angles.csv) shows why the small aggregate raw change (+0.04%) did not qualify it. The filtered variance increase survived material application (+1.83%). Short tests measure disagreement with retained output. They cannot determine absolute bias against a converged oracle. No thresholds were changed.

## Restoration and remaining leverage

The [restore log](../../build/gi-4k-5ec349ec/fieldreturn-run.log) records a full build, required Vulkan validation and the final control. Relinking changed the executable hash. The [restored manifest](../../build/gi-4k-5ec349ec/fieldreturn.json) matches the [frozen inputs](../../build/gi-4k-5ec349ec/fieldref.json) for renderer and RHI source changes, pinned source files, all 337 shaders and configuration. The comparison tool passed the [runner test](../../build/gi-4k-5ec349ec/field-runner-unit.log) and reproduced [45 signal and angle groups](../../build/gi-4k-5ec349ec/fieldcheck-run.log). The [archive](../../build/gi-4k-5ec349ec/field-evidence.zip) contains experimental source, inputs, trace exports, measurement scripts, tables and capture hashes. Original images and traces remain separate.

Even the 6.00 ms base-clock saving from removing temporal traversal leaves the frame far over budget. The two primary traces alone occupy 9.65 ms at 74–84% RT activity. The next quality-preserving target is traversal shared by both lobes and the temporal visibility tests. Establish how much cost comes from actual alpha candidate handling versus crossing the acceleration structure before investing in a different geometry layout. Retain full per-hit material evaluation and tested temporal visibility as the control.
