# Native 4K ray traversal in shared static geometry

**Decision update.** The [subsequent implementation and validation](ZenApp4KStatic20261223.md) supersede the rejection below. The separate-layout variant was selected for its repeated Bistro gains with the measured Cyberpunk travel cost accepted. The original screen and restoration record are preserved here.

## Why change the acceleration structure

The [independent diffuse producer](ZenApp4KIncident20261223.md) reduced visibility work but leaked light across a thin partition. The original ray count is expensive even with perfect coherence. On Bistro, each held frame launches 13.73 million primary GI rays and another 16.21 million shadow and temporal queries for diffuse alone. A change in traversal cost affects both lobes and their visibility work without estimating another surface's radiance.

The [previous geometry census](ZenApp4KPerformance20261223.md) found little duplicate vertex data. Different meshes can still have identical placements and spatially overlapping bounds. [Source analysis](../../build/gi-4k-5ec349ec/islandinput.py) found 1,230 meshes in a common chain of transforms. They contained 2,779,440 triangles. Their position bounds intersected a mean of 15.30 and a median of ten other mesh boxes in that chain. Those overlaps include touching faces. This is a reason to measure grouping, not a count of hardware traversal steps.

In the read-only RTXGI v2.9.0 checkout, `Samples/Shared/Scene/AccelStructBuilder.cpp` builds per-mesh structures, updates skinned meshes separately and passes original instance IDs and transforms into the top level. In UE5 5.9.0, `Engine/Source/Runtime/Renderer/Private/RayTracing/RayTracingScene.cpp` exposes `r.RayTracing.Scene.CompactInstances` for filtering the active instance buffer. These mechanisms are distinct from grouping independently authored static meshes into a bottom-level acceleration structure (BLAS). See [reference revisions](ZenApp4KCoherence20261223.md).

## Implementation and controls

The [initial screen](../../build/gi-4k-5ec349ec/islands.py) retained each geometry's original vertex/index ranges, flags, material, micromap and primitive numbering. It compared all 12 runtime transform floats bitwise and required the same ray mask. It reduced 1,296 physical structures to 39 while retaining all 1,591 geometry entries. The largest build covered 2.78 million triangles. Peak device allocation rose by 351 MiB.

The [bounded experiment](../../build/gi-4k-5ec349ec/shore.py) sorted by placement and then mesh center on the longest scene axis. It limited merged groups to 524,288 triangles and the advertised geometry and primitive limits. An individual mesh remains intact. Runtime logs confirmed 44 BLASes with at most 521,038 triangles. The [static build](../../build/gi-4k-5ec349ec/solid.py) then disabled refits on grouped structures only. Sizing and recording share the same build description. The scratch requirement rose from 20.01 to 25.02 MiB. The motivation for evaluating this build is its lower tracing time.

Grouping was limited to the initial static snapshot with one placement per mesh and no explicit acceleration memory budget. Shared meshes, paged revisions, dynamic scenes and later edits use the ordinary builder. A grouped structure cannot be reused for a single member. A geometry or surface revision rebuilds the separate structures, after which normal per-mesh reuse and bounded refits resume. This costs more on the first edit. Generation publication, retirement, declined submissions and the active TLAS lifetime stay with SceneRayQuery.

The grouped metadata stores original logical instance and renderable IDs beside the primitive base and material. Inline queries, any-hit, dedicated closest-hit and deferred hit reconstruction all use the same triangle mapping. No change to the light estimator, visibility tests, hit-distance encoding, ray dimensions, per-lobe sampling, world cache, denoiser or temporal history settings. Different acceleration trees can resolve coincident intersections differently. Neither identical images nor invariant tie-breaking can be inferred from these settings.

## Bistro cost screen

Release ZenApp, RTX 5080, threaded Vulkan hardware RT, 3840×2160 framebuffer, render and GI extents, fullscreen, TAA, fixed step, GPU culling, no VSync or async compute. [Normal-clock presents](../../build/gi-4k-5ec349ec/solid-presents.csv) are mean / p95 in ms. The [Nsight Graphics data](../../build/gi-4k-5ec349ec/solid-nsight.csv) are median ms over 12 base-clock frames at 150 presents through Tools/profile_hybrid_gi.py. Trace and application runs are separate.

| Build | Fixed | Moving | GPU frame | Diffuse trace / shade | Specular trace / shade / last | Peak GiB |
|---|---:|---:|---:|---:|---:|---:|
| Original, first control | 44.81 / 50.87 | — | 55.36 | 4.91 / 13.90 | 4.92 / 10.47 / 2.11 | 13.53 |
| Equal transforms | 43.30 / 49.94 | 38.04 / 47.38 | 50.57 | 3.71 / 12.78 | 3.81 / 10.02 / 1.93 | 13.88 |
| Original, reverse order | 47.46 / 53.56 | 39.25 / 50.27 | — | — | — | 13.53 |
| Bounded | 43.48 / 48.12 | 38.16 / 47.53 | 52.03 | 4.26 / 12.79 | 4.31 / 10.36 / 1.92 | 13.74 |
| Bounded, rebuild only | 41.81 / 45.99 | 37.07 / 45.79 | 48.89 | 3.71 / 11.78 | 3.57 / 9.39 / 1.85 | 13.74 |
| Same executable, repeat | 42.93 / 50.06 | 37.55 / 47.85 | — | — | — | 13.74 |

Total frame traffic increased from 14.73 to 14.91 GB in the rebuild-only trace. RT stalls in diffuse shade fell from 50.53 to 40.80% and in specular shade from 25.25 to 17.38%. L1 stalls increased from 29.49 to 35.42% and 35.87 to 40.36% respectively. Active lanes moved from 68.57 to 67.40% and 48.73 to 48.42%. Both stages reported zero local sectors. Less traversal work helped even with slightly worse lane utilization.

The [normal-clock diagnostics](../../build/gi-4k-5ec349ec/solid-diagnostics.csv) show graph compilation medians falling from 8.70 to 4.92 ms and worker translation near 1.1 ms. Median completion wait rose from 17.93 to 25.88 ms. In the ten slowest diagnostic frames it reached 42.69 ms while graph compilation fell to 3.67 ms. CPU waits and GPU spans overlap. These measurements do not isolate the cause of the [slow intervals](../../build/gi-4k-5ec349ec/solid-slow.csv). The acceleration category grew from 551.18 to 637.11 MiB. Steady / peak device-local allocation changed from 11.73 / 13.53 to 11.94 / 13.74 GiB, with 2.06 GiB minimum free in the candidate diagnostic.

## Six-view trace check

The independent control for this table is visbase. The candidate is solid for held Bistro and solidsuite for the other five captures. Both candidate names identify the same ZenApp binary. Each [trace](../../build/gi-4k-5ec349ec/solid-nsight.csv) contains 12 frames starting after 150 presents. A route trace covers a short section of the walk. The p95 here uses the sorted eleventh sample, so a single larger sample falls outside it.

| View | GPU median ms | GPU p95 ms | Frame traffic GB | Grouped |
|---|---:|---:|---:|---|
| Bistro fixed | 55.09 → 48.89 | 56.58 → 56.51 | 14.66 → 14.91 | Yes |
| Bistro walk | 54.89 → 47.37 | 55.20 → 55.14 | 14.79 → 14.77 | Yes |
| New fixed | 41.21 → 41.09 | 43.07 → 42.63 | 12.49 → 12.50 | No |
| New travel | 39.28 → 38.83 | 39.52 → 41.06 | 12.07 → 12.09 | No |
| Cyberpunk fixed | 49.14 → 47.64 | 50.65 → 47.91 | 13.93 → 14.02 | No |
| Cyberpunk travel | 44.38 → 44.53 | 45.07 → 44.84 | 13.41 → 13.41 | No |

The city scenes use repeated placements and kept the original acceleration structures. They still run the modified hit decoder. Their peak allocations were unchanged at 8.65 and 8.57 GiB. The two Bistro GPU medians improved by more than 6 ms each, but the trace p95 values barely moved. Interpret these results alongside the full route intervals.

## Matched application runs

The sequence was solidsuite, solidbase in reverse order, then solidlive. Both candidates use the same [source snapshot](../../build/gi-4k-5ec349ec/solidlive-pin/files.json) and shader hashes. Relinking in place produced different executable hashes. The middle control is shared across both comparisons. Each cell shows mean / p95 / p99 in ms. The [per-run ledger](../../build/gi-4k-5ec349ec/solid-pairs.csv) also includes the earlier controls, FPS, exact mean and p95 budget gaps, misses and longest streaks, device allocation, board usage and clocks. Positive time deltas mean slower.

| View | First candidate | Control | Rebuilt candidate | Rebuilt FPS |
|---|---:|---:|---:|---:|
| Bistro fixed | 42.93 / 50.06 / 61.82 | 46.90 / 52.92 / 54.94 | 42.72 / 51.72 / 58.72 | 23.41 |
| Bistro walk | 37.55 / 47.85 / 58.08 | 39.49 / 50.35 / 53.76 | 37.38 / 45.09 / 46.38 | 26.75 |
| New fixed | 38.45 / 41.70 / 44.47 | 37.39 / 45.50 / 48.65 | 37.95 / 41.66 / 46.23 | 26.35 |
| New travel | 37.56 / 42.47 / 47.10 | 35.99 / 42.98 / 47.45 | 37.03 / 42.02 / 45.45 | 27.00 |
| Cyberpunk fixed | 40.25 / 49.95 / 58.09 | 42.09 / 56.09 / 79.84 | 40.47 / 50.47 / 56.49 | 24.71 |
| Cyberpunk travel | 39.68 / 47.72 / 52.59 | 37.96 / 41.60 / 46.52 | 39.48 / 47.75 / 52.04 | 25.33 |

All runs used 128 hidden warm-up frames. The fixed scores cover intervals ending on visible frames 101–300. Motion covers 2–336 in Bistro and 2–2,070 in each city. Every sample came from the application swapchain with successful present status. The measurements cover application present calls. Display drops, displayed intervals and presentation latency remain unverified.

Both candidate walks improved the Bistro mean and p95. Fixed Bistro p99 got worse on both sides of the fresh control. New lost 1.57 and 1.04 ms on the moving mean. Cyberpunk lost 1.72 and 1.52 ms on the moving mean and over 6 ms at p95. In [consecutive blocks of up to 100 frames](../../build/gi-4k-5ec349ec/solid-blocks.csv), 20 of 21 Cyberpunk blocks were slower in each comparison. New was slower in 18 and 17 of 21 blocks. [Individual intervals](../../build/gi-4k-5ec349ec/solid-events.csv) at Bistro 72, 128, 204 and 300 improved in the rebuild, while New 36 and Cyberpunk 304 got worse. This rejects a common per-hit decoder as the combined candidate. The comparisons alone cannot attribute those regressions to a specific shader instruction.

## Identity, edits and image checks

The [integration case](../../ZenTest/RenderCore/GPU/SceneGeometryAndTLASTests.cpp) exercises two different materials with the same placement. It checks the grouped structure, original instance and material IDs, ray distances, the transition to separate structures after a transform edit and a later vertex refit. The first test harness assumed one query after recording two. The corrected fixture verifies the exact number recorded. All 52 [targeted ray query cases](../../build/gi-4k-5ec349ec/solidsuite-gpu.log) passed across inline and threaded execution with both async settings.

* The [held Bistro crop](../../build/gi-4k-5ec349ec/solidsuite-fixedimage-angles.csv) includes 1,947,619 valid pixel samples in eight frames, of which 130,166 pixels were stable over the sequence. Raw, filtered and material-applied diffuse energy changed by −0.000086%, −0.00859% and −0.00807%. Corresponding temporal variances changed by −0.00115%, −0.00600% and −0.00226%. Specular energy changed by −0.00628%. Direct, emission, compact and residual terms were unchanged in the sample.
* On the [walk](../../build/gi-4k-5ec349ec/solidsuite-routeimage-angles.csv), material-applied diffuse changed by −0.00732% and specular by +0.00079%. The [reprojection check](../../build/gi-4k-5ec349ec/solid-route.csv) isolated 810 newly visible samples with a closer previous surface at every tap. Their material-applied diffuse changed by +0.0161%. The [thin partition](../../build/gi-4k-5ec349ec/solid-wall.csv) grouped three structures into one. Dark-side diffuse stayed at 0.00000710206 → 0.00000710194. The [light toggle](../../build/gi-4k-5ec349ec/solidsuite-crop.csv) used directional light off at frame 65 and on at 89. Full-frame linear mean changed by −0.00410% with peak frame RMS 0.000116.
* The [city comparison](../../build/gi-4k-5ec349ec/solidimage-matched.csv) verifies camera matrices, jitter frame, denoising, history, setup and capture controls. There are four fixed samples with required Vulkan validation and five motion samples for each scene, including New 35–37 and Cyberpunk 303–305. Against the pre-grouping renderer, the largest 8-bit frame RMS was 0.127 / 0.180 fixed and 0.625 / 0.711 moving for New / Cyberpunk. The peak moving channel differences were 78 and 77 levels. Against P0 the moving RMS reached 0.360 and 1.051 with peaks of 63 and 103 levels. Linear frame RMS against the pre-grouping renderer peaked at 0.00100 and 0.00299 moving. Geometry guides matched. Empty forward lighting channels were excluded from parity claims. [NRD timing variation](ZenApp4KReflections20261223.md) affects these comparisons. The checks do not establish pixel identity or visual sign-off.

The [PR run](../../build/gi-4k-5ec349ec/solidlive-pr.log) used the full GPU matrix. Policy, 20 unit and 12 GPU test targets passed. The [standard visual result](../../build/gi-4k-5ec349ec/solidlive-pr/visual/report.json) failed 71 of 182 checks. The separate [REBLUR result](../../build/gi-4k-5ec349ec/solidlive-reblur/report.json) failed 38 of 182. Each matched the previous renderer and P0 on pass status and failing criteria. PG01, PG05 and PG07 passed in both modes. [PG08](../../build/gi-4k-5ec349ec/solidlive-perf/report.json) passed all three microbenchmarks. These checks used their existing thresholds and resolutions.

The [individual checks](../../build/gi-4k-5ec349ec/solidlive-oracles.csv) changed numerically on 93 standard and 155 REBLUR results relative to the retained build. Among [previously failing checks](../../build/gi-4k-5ec349ec/solidlive-failvalues.csv), standard mean FLIP changes spanned −0.000889 to +0.000133, and SSIM changes spanned −0.000232 to +0.000043. With REBLUR those ranges were −0.000528 to +0.000097 and −0.000173 to +0.000014. A single comparison cannot establish whether those small changes persist across launches. Visual acceptance remains open.

An additional [Bistro capture](../../build/gi-4k-5ec349ec/solidscope-matched.csv) used the rebuilt candidate at fixed frames 101 and 149–151 and four three-frame windows centered on 72, 128, 204 and 300. Against the pre-grouping renderer the largest fixed / moving 8-bit RMS was 0.143 / 0.188 levels with peak differences of 5 / 21. Compared with P0 these were 0.170 / 0.308 levels and peaks of 5 / 62. The guide channels matched. All results above concern the common decoder.

## Isolating the geometry layout

The [separate pipeline experiment](../../build/gi-4k-5ec349ec/screen-source/solidlayout/) sets a flag only when the completed grouping actually reduces the structure count. The flag belongs to the pending, active or cached acceleration generation and resets on preparation. The renderer selects the corresponding named program when binding that generation, including the two reflection strip programs and the alternative forward pipeline. This keeps the ordinary hit identity path for ineligible scenes. The shared SPIR-V uses specialization constant 11. Unregistered shaders such as the standalone calibration shaders keep the generic mapping. No scene name controls the choice.

The [offline SPIR-V check](../../build/gi-4k-5ec349ec/solid-fold.csv) froze the constant in both modes for the diffuse ReSTIR shader, the two reflection shaders and the alpha any-hit shader. After constant propagation, RayTriangle had zero conditional branches or selects in all eight cases. All eight modules passed spirv-val. This demonstrates that both layouts can be folded. It does not prove which instructions a driver emitted.

The [compiler runs](../../build/gi-4k-5ec349ec/solid-cost.csv) used a separate three-frame ZenApp process with pipeline statistics. Registration added 100 specializations to the 210 base programs. The number of compiled SPIR-V files stayed at 337. Their total size increased by 39,264 bytes. The number of shader names reported by pipeline statistics was unchanged at 29 in Bistro and 35 in each city. Eleven names used the grouped layout in Bistro and zero in the cities. The reported binaries with size data totaled 1,075,456 → 1,075,072 bytes in Bistro, 1,104,128 → 1,103,872 in New and 1,104,512 → 1,104,256 in Cyberpunk. Three names per scene lacked size data. This does not include driver allocations for unused program variants. The [register counts](../../build/gi-4k-5ec349ec/solid-pipeline.csv) in Bistro were unchanged at 118 in diffuse shade, 128 in first reflection shade and 122 in last reflection shade. The [52 targeted GPU tests](../../build/gi-4k-5ec349ec/solidlayout-gpu.log) and required Vulkan smoke run passed.

The [startup measurements](../../build/gi-4k-5ec349ec/solid-startup.csv) include package I/O and initialization. From the first log to the loaded scene, the separate pipeline took 6.44 s versus 6.27 s for the shared decoder in fixed Bistro, 6.69 versus 8.53 s on New travel and 5.13 versus 7.34 s on Cyberpunk travel. These timings do not isolate pipeline setup. Peak application device-local memory was unchanged relative to the shared decoder. Board memory includes other allocations. During the first fixed Bistro launch the [adapter sample](../../build/gi-4k-5ec349ec/solid-board.csv) peaked at 15,563 MiB in warm-up, then reached 13,792 MiB during visible rendering. That transient warrants attention on a 16 GiB board.

## Decision and restored build

The first screen measured fixed Bistro and the two city routes. Both city route tails improved against the common decoder, which warranted finishing the other three views and repeating all six in reverse order. The [specialized build](../../build/gi-4k-5ec349ec/solidlayout.json) was unchanged throughout. The last column is a fresh Release rebuild of the original renderer. Times are mean / p95 / p99 in milliseconds.

| View | First separate layout | Reverse repeat | Restored control |
|---|---:|---:|---:|
| Bistro fixed | 42.37 / 51.68 / 59.60 | 39.50 / 41.32 / 46.03 | 46.28 / 47.73 / 53.01 |
| Bistro walk | 37.59 / 47.01 / 48.75 | 35.94 / 45.51 / 47.40 | 39.93 / 50.88 / 53.22 |
| New fixed | 35.75 / 37.78 / 41.15 | 34.62 / 36.59 / 38.52 | 37.79 / 52.26 / 74.69 |
| New travel | 33.98 / 37.07 / 40.86 | 33.22 / 36.17 / 38.87 | 34.68 / 39.82 / 45.63 |
| Cyberpunk fixed | 42.33 / 55.95 / 73.58 | 40.63 / 42.69 / 43.84 | 42.33 / 55.92 / 81.40 |
| Cyberpunk travel | 38.89 / 41.93 / 44.88 | 39.52 / 42.04 / 45.54 | 38.66 / 42.29 / 47.02 |

**Keep the original renderer.** The grouped arrangement saved 3.91–6.78 ms on the fixed Bistro mean and 2.35–3.99 ms on the walk against the restored control. The fixed p95 improved in only one comparison. The New results also improved, despite no groups being formed in New. The [historical controls](../../build/gi-4k-5ec349ec/solid-history.csv) show similar New travel means at 33.00–33.94 ms, so the recovery cannot all be credited to specialization. On Cyberpunk travel, both separate-layout means were slower than both recent controls (37.96 and 38.66 ms). Relative to the last control, 58% and 71% of individual intervals were slower. The tail improvements on that route against the common decoder did not establish a safe combined win. The older control, first separate layout and reverse repeat also had clusters exceeding 60 ms around frames 227, 226 and 161 respectively. The worst interval in the last control was 116.77 ms on frame 960. None of those intervals was removed.

Stop this architecture here. The full PR, image suites and [separate Nsight captures](../../build/gi-4k-5ec349ec/solid-pass-times.csv) apply to the common decoder. The specialized variant only received the targeted integration, validation, compiler and ordinary present checks above. It was discarded before repeating the full suites. The first causal finding is that compatible grouping can substantially reduce Bistro traversal. The measurements do not establish that the ungrouped shader was responsible for the remaining city slowdown.

Both milestones are open. The best New route repeat reached 30.10 FPS, but 998 of 2,069 intervals exceeded 1,000 / 30 ms, including 67 consecutive misses. Its p95 was 2.84 ms above that threshold. No run met both criteria. For the restored control the following gaps use unrounded times minus the exact budgets. Each cell shows mean / p95.

| Workload | Rendered FPS | Gap to 30 FPS (ms) | Gap to 60 FPS (ms) |
|---|---:|---:|---:|
| Bistro fixed | 21.61 | +12.94 / +14.40 | +29.61 / +31.07 |
| Bistro walk | 25.04 | +6.60 / +17.55 | +23.27 / +34.22 |
| New fixed | 26.46 | +4.45 / +18.92 | +21.12 / +35.59 |
| New travel | 28.83 | +1.35 / +6.49 | +18.01 / +23.16 |
| Cyberpunk fixed | 23.62 | +9.00 / +22.59 | +25.66 / +39.25 |
| Cyberpunk travel | 25.86 | +5.33 / +8.95 | +22.00 / +25.62 |

The [restoration record](../../build/gi-4k-5ec349ec/solidcontrol.json) matches the earlier control's shader hashes, submodule source deltas, configuration and inputs. The pinned source bytes were verified. All Release targets rebuilt and the [Vulkan synchronization smoke run](../../build/gi-4k-5ec349ec/solidcontrol-required-Bistro/launch.log) passed. ZenApp SHA-256 is `8e85829e49ef041fe5889650ddeffbdd02a3b8ab7ea6d38a831d6da3c19e634b`. The [evidence archive](../../build/gi-4k-5ec349ec/solid-evidence.zip) includes source snapshots, scripts, frame samples, commands, controls, trace exports, test reports and hash manifests. Raw images and Nsight binaries remain separate with recorded identities. The [trace ledger](../../build/gi-4k-5ec349ec/solid-evidence-trace-sha.csv) covers the new traces. The six visbase reference captures remain with their original [visibility evidence](ZenApp4KVisibility20261223.md).
