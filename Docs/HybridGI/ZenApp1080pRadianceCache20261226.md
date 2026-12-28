# Native 1080p radiance cache and frame cost

**The 144 FPS target remains open.** The budget is 6.94 ms per frame. The latest fixed views took 13.89–15.13 ms between presents. The measured GPU spans alone still exceed the budget.

## Does the cache reduce GPU time?

The [1080p comparison](../../build/checks/cache1080/scheckpoint.json) used Release ZenApp `b43b48bdb1df` on an RTX 5080 with driver 621.47. Each GPU span runs from the first graph timestamp to the last. Results are medians of 97 frames after 128 warmup frames and 15 more discarded frames. The range covers two normal launches. Each control ran once. All used the same fixed camera and sampling sequence, hardware RT, one sample, temporal ReSTIR, REBLUR, TAA, threaded RHI, windowed presentation, VSync off and async compute off.

| View | Normal hash grid | Fresh receiver shading | Backend off | Normal FPS without graph profiling |
| --- | ---: | ---: | ---: | ---: |
| Bistro Exterior | 12.95 ms | 16.00 ms | 13.18 ms | 72.01 |
| Harbor Ward New | 13.53–13.57 ms | 13.84 ms | 12.58 ms | 70.05 |
| Harbor Ward Cyberpunk | 14.90–15.04 ms | 14.70 ms | 13.08 ms | 66.10 |

Fresh receiver shading bypassed only the outgoing early return in the receiver shaders. It kept the same cache update and resolve binaries, lookup of indirect light, and reflection queue. Outgoing reuse saved 3.05 ms in Bistro and 0.26–0.31 ms in New. It cost 0.20–0.34 ms in Cyberpunk despite the lower ray count. These controls can produce different samples. Switching the backend off also drops finite multi-bounce lighting, changes sampling and changes reflection scheduling. No equivalent-quality uncached full path was timed.

The largest common cost is the final reflection pass. Its four strips overlap diffuse shading. The elapsed span covering both paths was 5.08 ms in Bistro, 5.91–5.92 ms in New and 8.04–8.08 ms in Cyberpunk. A scratch trial of four-way sky CDF search and hit-local texture coordinates measured 4.94, 5.42 and 7.79 ms respectively. It awaits repeat timings and image comparisons. The production shader set was restored and all 310 hashes verified.

## Finite light ranges after the Bistro ghost fix

The 32-light Harbor Ward Cyberpunk view spends time evaluating distant lights at GI surface hits, including the sparse cache update. [SceneLights](../../ZenRender/Source/Scene/SceneLighting.cpp) now projects each finite light's support sphere onto three world axes as it writes the frame's enabled slots. The new data takes 544 bytes in the existing scene uniform block. The [shader](../../ZenRender/Shaders/Common/scene_lighting.glsl) intersects three 32-bit masks, visits the surviving lights in slot order and visits the camera light last. The exact attenuation, visibility, random seeds, sampling PDFs, cache acceptance and denoiser history rules are unchanged. Directional and unlimited lights remain eligible everywhere. Lists of four lights or fewer and unrepresentable grid extents bypass the grid.

The [counter run](../../build/checks/cache1080/runs/gfinal-Cyberpunk/counts.csv) measured GI sampling indices 152 and 160. Each row averages both frames. The full list column counts the 32 scene slots per call to sample hit lighting. Both columns exclude the separate camera light. Forward shading also uses the filter and is outside these counts.

| Cyberpunk work per frame | Full list | Filtered candidates | Checks saved |
| --- | ---: | ---: | ---: |
| Diffuse hits | 45.97 M | 8.81 M | 80.8% |
| Reflection hits | 88.16 M | 14.47 M | 83.6% |
| Sparse cache update | 11.14 M | 2.42 M | 78.3% |
| Total | 145.27 M | 25.70 M | 82.3% |

The filter saves light evaluations. The earlier outgoing cache measurements below cover rays and full surface evaluations. The two percentages measure different work and cannot be added.

### Timing and controls

The [matched measurements](../../build/checks/cache1080/gsummary.json) used public-desktop Release ZenApp, native 1920 × 1080, RTX 5080, 128 warm-up frames and the settings under Reproduction. Each throughput run measures the last 300 Vulkan present intervals. GPU times are medians of 97 graph spans from separate runs. The initial build and the candidate both include the Bistro history correction. The original-loop replay restores the prior hit and forward shaders on the candidate executable, retaining the same scene uniform layout and CPU grid construction. This isolates the GPU change. The two candidate Cyberpunk and New measurements bracket the replay.

| Fixed camera | Earlier build FPS | Original loops on current build FPS | Current FPS | Current p95 ms | Current GPU ms |
| --- | ---: | ---: | ---: | ---: | ---: |
| Harbor Ward Cyberpunk | 65.73 | 63.80 | 65.88 / 66.11 | 16.76 / 16.86 | 15.14 / 15.14 |
| Harbor Ward New | 75.06 | 70.22 | 70.56 / 73.25 | 15.62 / 15.25 | 13.44 |
| Bistro Exterior | 71.39 | — | 72.03 | 15.15 | 12.77 |

Cyberpunk's original-loop replay measured 15.68 ms on the GPU and 17.42 ms at p95 between presents. Filtering saved 0.54–0.55 ms of GPU time. Forward opaque fell from 1.71 to 1.43–1.45 ms, diffuse shading from 2.33 to 2.21 ms and the final reflection stage from 7.57 to 7.36–7.39 ms. These ranges overlap. The median CPU graph compile time was 1.35 ms for the replay and 1.35–1.38 ms with filtering. RHI translation measured 2.34 and 1.89–1.95 ms, frame completion waits 8.94 and 8.40–8.42 ms. Device-local peaks were unchanged across the builds at 2,870 MiB in Cyberpunk, 3,056 MiB in New and 8,126 MiB in Bistro.

The earlier build recorded GPU spans of 14.67 ms in Cyberpunk, 13.12 ms in New and 13.11 ms in Bistro. New and Bistro have short light lists. The variability between builds and runs precludes a claim of a general frame-rate gain. The final reflection stage alone still exceeds the whole 144 FPS budget in Cyberpunk. The next target is the material and continuation work on its roughly 2.75 million fully shaded reflection hits per frame.

Two reflection strips cost 120 MiB more peak allocation for a 0.10–0.25 ms improvement in GPU span and no consistent throughput gain. Four strips remain in use. Subgroup unions of light candidates, a separate standard-material path, carrying triangle indices in the queue and two variants of four-wide cache key reads did not improve all tested views consistently. Those experiments were removed.

### Image checks

Across [32 full frames](../../build/checks/cache1080/gsummary.json) at identical view matrices and GI samples, 228,862 of 66,355,200 pixels differed from the ghost-fixed initial build. [One pixel](../../build/checks/cache1080/gdisplay.json) changed by three levels in the Bistro walk. The remaining changes were at most two levels and the largest per-frame RGB RMS difference was 0.089 levels. All eight Sponza turn frames stayed within one level.

The [same-executable Cyberpunk comparison](../../build/checks/cache1080/gc-Cyberpunk-q_g1-Cyberpunk-q.json) changed two display pixels by one level in six frames. The 393,216 raw reflection samples in the center crops matched exactly. The maximum raw diffuse difference was 0.00000191. The [separate-build comparison](../../build/checks/cache1080/goutliers.json) again found a raw reflection difference of 11.49 at (922, 522) on frame 29. Both shader configurations on the current executable gave the same raw value there. All three versions displayed (27, 21, 30). The underlying build variation remains unexplained.

The [run records](../../build/checks/cache1080/runs) use `g0` for the previous build (`dbb30d4bda1d`), `gc` for the original-loop replay, and `g1` and `g2` for the filtered build (`b43b48bdb1df`). The [final verification](../../build/checks/cache1080/gverified.json) validated 181 changed SPIR-V modules and the three new std140 offsets and array stride. Only five test probes changed during the test build. The application executable and all runtime shader hashes matched the timed build.

The [focused PR run](../../build/checks/cache1080/gpr.log) passed policy, 20 unit targets, 12 GPU targets and [six PG06 cache checks](../../build/checks/cache1080/gpr/visual/report.json). All [28 GPU cases](../../build/checks/cache1080/gmatrix.json) passed across inline and threaded recording with async compute off and on. All [14 motion checks](../../build/checks/cache1080/gmotion/report.json) passed. The Bistro strafe retained the [baseline](../../build/checks/cache1080/gbase-ghost/report.json) peak window shift of 4.73/255 against a limit of 8 with TAA off. Sponza wall drift was 1.93/255 against 2, floor brightening was 4.25/255 against 8 and 4K crossbar shadow coverage was 100%. The full PG01–PG07 suite and new moving-route FPS measurements remain outside this pass.

## Follow-up on graphics pipeline switches

The Harbor Ward views issue many ordered draw batches. Each graphics variant switch rebuilt local descriptor state and copied the same pass parameters. RDG already validates the variants against one descriptor interface. It now asks the RHI to keep the pass bindings during a compatible switch. An explicit shader value override or an unsupported context uses the full bind and parameter replay. Vulkan checks the previous pipeline identity, bind point, shared set layouts and uniform block sizes. The normal draw still checks descriptor lifetimes, dynamic offsets, uniform generations and global heap epochs. Draw order stays the same.

These are [matched follow-up measurements](../../build/checks/cache1080/r2summary.json) against the first pass. The fixed camera ran twice in opposite scene orders on the new build. Both control and candidate use the same 310 shader hashes. The GPU and CPU columns are medians from separate profiling runs, in milliseconds. The p95 column measures ordinary presentation intervals.

| Fixed scene | FPS before | FPS after | p95 ms before → after | RHI translation ms before → after | GPU span ms before → after |
| --- | ---: | ---: | ---: | ---: | ---: |
| Bistro Exterior | 71.88 | 71.25, 71.98 | 15.40 → 15.87, 15.40 | 0.58 → 0.52, 0.46 | 12.80 → 12.95, 12.68 |
| Harbor Ward New | 59.07 | 74.68, 76.73 | 18.11 → 14.95, 14.75 | 9.35 → 2.45, 2.55 | 12.85 → 12.73, 12.88 |
| Harbor Ward Cyberpunk | 62.59 | 65.54, 65.32 | 17.64 → 16.95, 16.75 | 8.01 → 2.13, 2.40 | 15.31 → 15.24, 15.08 |

New's median CPU frame completion wait fell from 9.62 to 5.39 and 5.29 ms. Cyberpunk's fell from 8.71 to 8.42 and 8.32 ms. Bistro's rose from 6.02 to 6.43 and 6.68 ms. These waits overlap other stages. Peak device-local allocations were unchanged in each scene. The [timed Release build](../../build/checks/cache1080/r2build.json) has SHA-256 prefix `47329704984b`. In the local run directories, `final` is the first pass present control, `r1` the GPU control, and `r2` and `r3` the follow-up runs.

| Complete path | FPS before → after | Mean ms before → after | p95 ms before → after |
| --- | ---: | ---: | ---: |
| Bistro walk | 80.24 → 78.64 | 12.46 → 12.72 | 14.95 → 15.55 |
| New travel and moving light | 58.63 → 72.08 | 17.06 → 13.87 | 18.07 → 15.78 |
| Cyberpunk travel and moving light | 60.62 → 61.72 | 16.50 → 16.20 | 18.38 → 18.16 |

A second Bistro walk after relinking the same sources reached 79.32 FPS, 12.61 ms mean and 15.60 ms p95. Both walks were slightly slower than the first pass. There is only one moving control run per scene. The two fixed Bistro results bracket its previous FPS.

### Follow-up image checks

To separate build differences from the change in binding behavior, a temporary diagnostic executable (`de701a8549b3`) ran the same 32 frames with reuse disabled and enabled. It used the same pass declarations, camera matrices, sampling indices and shader binaries. The [paired comparison](../../build/checks/cache1080/abreport.json) found 369,059 changed pixels out of 66,355,200. Only two pixels differed by more than two 8-bit levels in any channel. The maximum was three levels and the worst frame's RGB RMS difference was 0.102 levels. Comparing the enabled diagnostic run with the timed build also showed a maximum of three levels. All eight Sponza turn frames were within one level.

Of the 393,216 raw specular pixels checked in each fixed scene, Cyberpunk matched exactly between the two diagnostic modes. New had one difference larger than 0.01, a 0.0132 difference at (855, 644) on frame 25. The displayed pixel remained (59, 53, 46). The [separate-build comparison](../../build/checks/cache1080/r2outliers.json) against the first pass reproduced a larger Cyberpunk difference at (922, 522) on frame 29. Both diagnostic modes matched the new raw value at that pixel and every version displayed (27, 21, 30). The cause of that build variation remains open.

The [follow-up PR run](../../build/checks/cache1080/r2pr.log) passed policy checks, 20 unit targets, 12 GPU targets and the six selected PG06 cache cases. The [13 motion and Sponza checks](../../build/checks/cache1080/r2motion/report.json) passed. The Sponza floor peak remained 4.25/255 with TAA off and wall drift remained 1.93/255. Moving reflection drift remained 0.38 px without TAA and 0.72 px with TAA. These checks cover selected views. The full seven-playground suite was not run.

All [28 focused GPU cases](../../build/checks/cache1080/r2-matrix.txt) passed across inline and threaded recording with async compute on and off. [Final verification](../../build/checks/cache1080/r2verified.json) confirmed that the relinked executable (`912868717923`) was built after removing the diagnostic switch and that the production source, configuration and all 310 shader hashes match the timed version. The timed and diagnostic runs used the same in-place Release executable path. Their separate manifests retain the commands, input hashes and actual render state.

## First pass present intervals

Each row compares the committed renderer and the working changes at the same camera and light settings. FPS is the reciprocal of the mean interval between successful Vulkan present calls. This measures application throughput. It does not measure display latency.

| Scene | Camera | FPS before → after | Mean ms before → after | p95 ms before → after |
| --- | --- | ---: | ---: | ---: |
| Bistro Exterior | Fixed | 61.65 → 71.88 | 16.22 → 13.91 | 17.87 → 15.40 |
| Bistro Exterior | Walk | 69.88 → 80.24 | 14.31 → 12.46 | 17.24 → 14.95 |
| Harbor Ward New | Fixed | 33.02 → 59.07 | 30.28 → 16.93 | 31.55 → 18.11 |
| Harbor Ward New | Travel and moving light | 32.92 → 58.63 | 30.38 → 17.06 | 31.73 → 18.07 |
| Harbor Ward Cyberpunk | Fixed | 41.98 → 62.59 | 23.82 → 15.98 | 24.89 → 17.64 |
| Harbor Ward Cyberpunk | Travel and moving light | 41.17 → 60.62 | 24.29 → 16.50 | 25.87 → 18.38 |

The other fixed-view run of the same candidate measured 72.00, 58.98 and 60.40 FPS respectively. Each moving path ran once per version. Treat the differences as measurements of those runs. There is no repeat estimate for the moving paths.

## GPU and CPU measurements

These are separate instrumented fixed-view runs. GPU spans cover the earliest graph start through the latest graph end. Other columns show medians in ms from the baseline and the first candidate run. Recording, translation, waiting and GPU execution overlap.

| Scene | GPU before | GPU after, two runs | CPU graph compile | RHI translation | CPU frame completion wait | Peak device-local MiB, both versions |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Bistro Exterior | 14.76 | 12.95, 12.81 | 3.31 → 1.88 | 0.89 → 0.57 | 5.79 → 6.20 | 8,126 |
| Harbor Ward New | 13.48 | 12.89, 12.85 | 7.19 → 1.44 | 10.62 → 9.47 | 10.83 → 9.74 | 3,056 |
| Harbor Ward Cyberpunk | 15.38 | 15.47, 15.28 | 5.68 → 1.33 | 8.48 → 7.95 | 8.65 → 8.77 | 2,870 |

The Bistro first specular shade marker fell from 3.37 to 0.96 ms. The final reflection marker fell from 5.38 to 4.60 ms there and increased from 7.27 to 7.54 ms in Cyberpunk. Each marker sums the four strip occurrences within a frame before taking the median. Overlap makes their sum unsuitable as a frame-time estimate. The cache update and resolve still take about 1.06 and 0.17 ms in Bistro. The cache retains its 56 MiB allocation.

## What changed

* ZenRender already stored outgoing radiance and indirect irradiance separately. A valid outgoing hit can end a path before full material evaluation, light visibility and a continuation. Short segments, narrow cones, directional cells, stale lighting, transmission and incompatible materials still require the existing checks. The approach follows RTXGI's SHaRC update and query split and UE Lumen's compaction of rays that need hit lighting.
* In the binary REBLUR path, cached specular hits finish in the first pass. Only unresolved first hits enter the existing indirect work queue. The second shader resumes shading at the recorded surface without tracing that segment again. It retains the pixel address, seed, full precision hit geometry and the original reflected-segment distance convention. Cache-off paths still queue continuations. Layered paths stay inline. There is no extra pass, larger queue, ray-budget change or sampling-rate reduction.
* Both recorded and inline hits keep their original facing, avoiding a second triangle reconstruction for single-sided tests. Coverage and the metallic-roughness texel still gate reuse.
* The graph avoids formatting successful texture diagnostics, resolves binding names once per array and validates uniform texture contents without filling a hash map per mip. It retains separate entries for partial initialization, discards and depth/stencil aspects. Vulkan checks each bindless slot's identity, transaction and retirement state once per group. A group that already matches needs no individual registrations.
* Earlier completion polling did not reduce Harbor Ward's wait. Alternative hash layouts, carrying extra triangle data, changing material-check order and specializing guide PDFs gave no consistent additional frame improvement. These experiments were discarded.

## How much work the cache avoids

Two instrumented Bistro frames at GI indices 152 and 160 separate the benefit of outgoing reuse from the effect of packing the remaining work. The fresh-shading control bypassed only receiver outgoing termination. It retained the sparse update and indirect lookup. The baseline column uses the original receiver shaders on the same executable. Each number is the mean per frame, rounded to a whole count. These launches used validation and shader counters and are excluded from the timing tables.

| Count | Fresh shading control | Baseline shaders | New queue |
| --- | ---: | ---: | ---: |
| Initial rays | 3,577,179 | 3,577,179 | 3,577,179 |
| Receiver lighting visibility queries | 2,733,063 | 878,007 | 878,007 |
| Reflected continuations | 326,433 | 143,137 | 143,137 |
| Temporal reconnections | 2,651,408 | 2,654,188 | 2,654,188 |
| Cache update queries | 327,252 | 327,252 | 327,252 |
| Total rays in these paths | 9,615,334 | 7,579,763 | 7,579,763 |
| Successful outgoing returns | 0 | 2,115,975 | 2,115,975 |
| Full receiver surface evaluations | 3,439,357 | 1,164,913 | 1,164,913 |
| Specular subgroups doing full shading | 49,100 | 65,908 | 17,423 |

The existing cache accepted 90.7% of attempted outgoing lookups. Against the fresh-shading control it saved 66.1% of full evaluations and 21.2% of counted rays. The new scheduling reduced subgroups entering full specular shading by 73.6% relative to baseline while preserving the same number of rays and evaluations in this sample. Queue traffic increased from about 143,000 to 557,486 tasks per frame. Primary rays and temporal visibility remain substantial costs.

### How the fixed views differ

The two [Harbor Ward counter comparisons](../../build/checks/cache1080/cities.json) use the same two GI indices, a matched Release executable (`f3107a7f2c73`) and the same fresh-shading control. Each percentage is the reduction in work against that control. The acceptance column counts successful outgoing returns divided by attempted outgoing lookups. It excludes hits rejected by material and footprint checks before lookup.

| Scene | Acceptance | Full evaluations saved | Receiver visibility queries saved | Continuations saved | Counted rays saved |
| --- | ---: | ---: | ---: | ---: | ---: |
| Bistro Exterior | 90.7% | 66.1% | 67.9% | 56.2% | 21.2% |
| Harbor Ward New | 67.6% | 28.2% | 31.1% | 13.4% | 9.1% |
| Harbor Ward Cyberpunk | 35.5% | 5.2% | 5.6% | 2.6% | 1.9% |

New averaged 2.48 million full evaluations and 9.32 million counted rays per frame. Cyberpunk still required 4.19 million full evaluations and 12.31 million rays, including 1.48 million reflection continuations. It returned cached outgoing light at only about 52,000 of 1.64 million recorded first reflection hits. Reusing diffuse outgoing light for directional or narrow glossy paths would change the estimator. The measurements leave these safeguards in place.

The follow-up screened full-precision storage of the generated directions and sampling weights, workgroup compaction of secondary rays, two ways of grouping hits by metallic factor, an interior-segment clipping shortcut and a specialized terminal sampling branch. Storing the samples cost an additional 202–220 MiB at 1080p for 0.13–0.20 ms of GPU savings. Local compaction slowed all three views. The other attempts showed inconsistent gains across runs or views. None of these shader changes are in the follow-up build.

[Aggregate counts](../../build/checks/cache1080/work-counts.json) and per-pass records for [fresh shading](../../build/checks/cache1080/runs/count-fresh/counts.csv), [baseline](../../build/checks/cache1080/runs/count-stock/counts.csv) and [new scheduling](../../build/checks/cache1080/runs/count-cache/counts.csv) cover the two receiver ray generators, diffuse ReSTIR, both specular stages and the sparse update. Scene visibility and forward glass are outside those counters.

## Image comparison

Across 32 matched full frames, 10,214 of 66,355,200 pixels changed. The largest absolute channel change was one 8-bit level. The largest per-frame RGB RMS difference was 0.014 levels. Camera matrices, sampling indices and reconstruction settings matched. The comparison includes six fixed frames per performance scene, six walking frames in Bistro and eight points on New Sponza's 360-frame floor return with TAA on. Earlier Bistro and Sponza reference images used the private desktop. The final captures and all performance results in the tables used the public desktop.

The [256 × 256 center crops](../../build/checks/cache1080/signal-errors.json) also expose the raw diffuse and specular samples before filtering. In Cyberpunk, ten of 393,216 raw reflection pixels changed by more than 0.01 in any RGB channel. The largest difference was 11.49 at (922, 522) on frame 29. The final display bound above includes that frame. A repeat on the same build reproduced the raw reflections exactly. Replaying the [baseline runtime shader set on the new executable](../../build/checks/cache1080/final-Cyberpunk-q_cross-Cyberpunk-q.json) changed the new raw reflections by at most 0.00049 and retained the larger difference against the original build. The source of that cross-build variation remains unisolated. These samples do not establish equivalence on untested scenes or resolve older absolute quality failures.

The [focused PR run](../../build/checks/cache1080/pr.log) passed policy checks, 20 unit targets, 12 GPU targets and [six native PG06 checks](../../build/checks/cache1080/pr/visual/report.json). These cover visible and previously unvisited stale indirect light, directional materials with and without ReSTIR, transmission and diffuse lighting seen in a polished mirror. The latter two recovered the expected 1, 0.5, 0.25 channel ratios. The full seven-playground suite remains outside this comparison.

All [13 motion and New Sponza checks](../../build/checks/cache1080/motion/report.json) passed. At native 1080p with TAA off, peak 20 × 20 floor brightening matched the prior result of 4.25/255 against an 8/255 limit. Wall drift was 1.93/255 against a 2/255 limit. Moving reflection drift measured 0.38 px without TAA and 0.72 px with TAA. The suite's separate 4K lantern-shadow check retained full crossbar coverage. The [28 focused GPU cases](../../build/checks/cache1080/gpu-matrix.txt) passed across inline and threaded recording with async compute on and off.

## Reproduction and evidence

Windows MSVC Release, in-place `build/x64-windows-msvc-release/bin/ZenApp.exe`, RTX 5080 driver 621.47, hardware RT, threaded RHI, windowed, VSync off, async compute off, GPU culling on. Actual framebuffer, render and GI extents were all 1920 × 1080. Full-rate diffuse and glossy GI used one sample per eligible lobe, hash-grid stride 4, temporal ReSTIR, no spatial reuse, REBLUR, TAA and native shadow reuse. UI and validation were off for timing.

All performance runs used fixed step and 128 warm-up frames. The fixed comparison kept the last 300 present intervals from 400 frames. The moving runs included all 335 Bistro and 2,069 Harbor Ward intervals. A process-local Vulkan layer recorded QPC at present and copied existing graph timestamps during separate profile runs. Those runs used frames 16–112. No Nsight trace or clock lock was used.

The baseline is ZenEngine `240d52ff`, ZenRender `5b793d86`, ZenRHI `dfe506cb`, ZenTest `a71cf310`. The timed executable hashes begin with `3b2ea78fde92` and `0c6824651db0`. [Local provenance](../../build/checks/cache1080/provenance.json) records SHA-256 identities of the two executables, shader manifests, timing layer, configuration and changed source files. [Results](../../build/checks/cache1080/summary.json) reference the [run directories](../../build/checks/cache1080/runs) with exact commands, actual state and input manifests. The local [driver](../../build/checks/cache1080/bench.py) uses `stock` for the baseline, `integrated` and `second` for the two GPU runs and `final` for the reported presents.

[Final verification](../../build/checks/cache1080/verified.json) checked the executable, configuration and all 310 generated shader hashes after restoring the diagnostic variants. The [ten raw reflection outliers](../../build/checks/cache1080/raw-reflection-outliers.json) include the corresponding values from the repeat and shader swap. Redundant captures, scratch modules and verbose logs were removed after analysis.
