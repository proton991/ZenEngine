# ZenApp at native 1080p on BistroExterior and NewSponza

26–28 December 2026 UTC · [GI roadmap, Phase 11](GIVerificationRoadmap.md#phase-11--optimize-the-qualified-renderer) · [Latest GPU trace and latency experiments](ZenApp1080pLatency20261228.md)

The slowest route, moving through the NewSponza atrium, now averages **91.87 FPS** at 10.885 ms mean and 12.070 ms p95. All six tests exceed 90 FPS on average. Only the two floor views meet the 11.111 ms p95 budget. The next targets are 8.333 ms for 120 FPS and 6.944 ms for 144 FPS, each on both mean and p95. All measurements use native rendering without upscaling or frame generation.

These are the two requested scenes and 1080p targets. Phase 10 still has open reference-image gates. This experiment does not qualify the roadmap's 4K scenes or its 4K30 and 4K60 milestones.

## Native presentation

| View | Mean ms | p95 ms | FPS | Miss 90 / 120 / 144 | Mean saved range, ms |
| --- | ---: | ---: | ---: | ---: | ---: |
| BistroExterior fixed | 10.499 | 11.764 | 95.24 | 17.8% / 99.8% / 100.0% | -0.029 to +0.106 |
| NewSponza floor fixed | 9.578 | 10.614 | 104.41 | 1.2% / 98.4% / 100.0% | +0.022 to +0.173 |
| NewSponza atrium fixed | 10.568 | 11.750 | 94.63 | 17.6% / 99.9% / 100.0% | -0.009 to +0.117 |
| BistroExterior moving | 9.380 | 11.506 | 106.61 | 9.6% / 69.9% / 95.7% | -0.046 to +0.124 |
| NewSponza floor moving | 9.646 | 10.927 | 103.67 | 3.1% / 98.3% / 99.9% | -0.037 to +0.125 |
| NewSponza atrium moving | 10.885 | 12.070 | 91.87 | 33.9% / 99.9% / 99.9% | +0.071 to +0.288 |

At the start of this work the fixed [Bistro](../../build/checks/fps1080/runs/orig-Bistro-p/metrics.json), [floor](../../build/checks/fps1080/runs/orig-Sponza-p/metrics.json) and [atrium](../../build/checks/fps1080/runs/orig-Hall-p/metrics.json) measures were 71.89, 44.44 and 43.45 FPS. These early samples covered 300 intervals per fixed view. They give context for the overall change. The individual paired comparisons below supply the evidence for each decision.

The [64 launches](../../build/checks/fps1080/skychosenB-pooled.json) compare [the preceding build](../../build/checks/fps1080/vgref.json) with the [projected opaque blocker test](ZenApp1080pGPUTrace20261227.md#finding-a-common-blocker-behind-a-thin-silhouette). Each NewSponza route has four pairs. The [initial set](../../build/checks/fps1080/skychosen-pooled.json) was inconclusive on fixed Bistro, so we added [four pairs on both Bistro routes](../../build/checks/fps1080/skyBcp-report/compare.json), keeping all results. FPS is 1,000 divided by the mean frame interval. The p95 column averages launch percentiles. Miss rates count individual intervals across the optimized runs. The range gives the smallest and largest paired mean saving for this change.

The mean improved in 26 of 32 pairs and p95 in 21. Fixed Bistro saved 0.030 ± 0.020 ms and moving Bistro 0.054 ± 0.019 ms (mean ± standard error). The strongest case was the moving atrium, which saved 0.193 ± 0.045 ms. Its previous [four-pair qualification](../../build/checks/fps1080/vgchosen-pooled.json) measured the same shader set at 10.864 ms. During this batch that build measured 11.077 ms. Compare the two arms within each batch to account for run-to-run variation.

[GPU Trace analysis](ZenApp1080pGPUTrace20261227.md) records the GPU costs, sampled stalls, overlap controls, ray populations and counter limitations on all three routes.

## How to repeat the measurement

The [starting snapshot](../../build/checks/fps1080/initial/identity.json) includes the working changes on ZenEngine `240d52ff74bc`, ZenRender `5b793d862c2e`, ZenTest `a71cf3107724` and ZenRHI `dfe506cb4447`. It includes the previous session's mirror history and NewSponza floor fixes. Rebuilds used only `build/x64-windows-msvc-release/bin/ZenApp.exe` in place. The runner checks that `Data/engine.cfg` and assets stay unchanged. The executable hash can change on relink. Use the per-launch hashes, [paired source hashes](../../build/checks/fps1080/skycp-manifest.json) and [retained build manifest](../../build/checks/fps1080/skyref.json) to identify each arm.

| Setup | Fixed camera | Motion |
| --- | --- | --- |
| [BistroExterior](../../build/checks/fps1080/Bistro.zenrender) | Exterior, 56° vertical field of view, San Giuseppe Bridge | [Walk](../../build/checks/fps1080/trace/sepT/Bistro-pm/camera-path.json), 336 frames |
| [NewSponza floor](../../build/checks/fps1080/Sponza.zenrender) | Floor return view, lamp 3 at 63 cd, Kloofendal | [Turn and return](../../build/checks/sponza-flash/pgfloor/camera.json), 360 frames |
| [NewSponza atrium](../../build/checks/fps1080/Hall.zenrender) | Wider 70° view, same 24 lights and environment | [Atrium motion](../../build/checks/fps1080/atrium.json), 360 frames |

The RTX 5080 ran Vulkan driver 621.47. Verify actual framebuffer, render and GI extents of 1920×1080, windowed immediate presentation, hardware ray tracing, threaded RHI, GPU culling, async compute off and validation off. Use a fixed time step, TAA, independent diffuse and specular samples at one sample per eligible pixel, temporal ReSTIR, joint REBLUR and the 48.5 MiB hash grid at stride four.

```powershell
$exe = 'build/x64-windows-msvc-release/bin/ZenApp.exe'
$setup = (Resolve-Path 'build/checks/fps1080/Bistro.zenrender').Path
& $exe "--setup=$setup" --backend=hardware --windowed --width=1920 --height=1080 `
  --rhi=threaded --async-compute=0 --gpu-culling=1 --vsync=0 --validation=0 `
  --fixed-step --no-ui --taa=1 --gi-per-pixel-samples=1 --gi-cache-backend=hash-grid `
  --warmup-frames=128 --frames=400
```

- The [measurement runner](../../build/checks/fps1080/bench.py) uses a process-local [Vulkan timing layer](../../build/frame-breakdown-20261224/timing-layer) to timestamp entry to `vkQueuePresentKHR` using QPC. These intervals measure application presentation cadence. They do not measure input-to-display latency. An [example launch](../../build/checks/fps1080/runs/vgcpall1-Hall-pm/args.json) has separate [inputs](../../build/checks/fps1080/runs/vgcpall1-Hall-pm/inputs.json), [runtime state](../../build/checks/fps1080/runs/vgcpall1-Hall-pm/actual.json) and [results](../../build/checks/fps1080/runs/vgcpall1-Hall-pm/metrics.json).
- [Paired runs](../../build/checks/fps1080/mapab.py) alternate the two builds in AB, BA, AB, BA order. Each launch warms 128 hidden frames. The latest fixed runs measure the last 300 intervals of 400 frames. Some earlier comparisons used 900 intervals of 1,000 frames. Moving runs measure the whole route, 335 or 359 intervals. The [analysis](../../build/checks/fps1080/allpairs.py) uses 1000 divided by mean milliseconds for FPS. A deadline miss exceeds 1000 divided by the target rate.
- Separate `--profile` launches record Vulkan timestamps and CPU metrics. Drop the first 15 visible frames for timing and keep 97 fixed frames or the rest of the moving route. GPU span runs from the first marker start to the last marker end. Times for groups of passes are interval unions. Different groups can overlap. Keep validation, images, debugging counters and timing in separate runs. The presentation runs do not load Nsight. GPU Trace has its own matched 1080p captures.

## Changes and evidence

### Receiver tracing and graph order

[PerPixelGIFeature.cpp](../../ZenRender/Source/Features/GI/PerPixelGIFeature.cpp) selects two ray generation passes when invocation reordering, the active radiance cache, REBLUR and temporal reservoir writes are available. The refresh path still shades against the newly resolved cache. Other configurations keep separate tracing and shading. Both paths use the same samplers, material layer rules, first hit representation and bounded transport. The fused path uses standard `traceRayEXT` for first hits and inline queries for shadows and subsequent segments. Shaders group remaining work by material *after* successful cache lookups have terminated. The diffuse pass leaves a full-precision sample for the compute pass that owns temporal reprojection. This preserves independent seeds, including for surfaces behind glass.

The old first-hit images held two 16-byte records for each of 2,073,600 pixels. The [producer](../../ZenRender/Shaders/GI/per_pixel_trace.glsl) now emits only the two hits requested by each rotating cache block. The [consumer](../../ZenRender/Shaders/GI/RadianceCache/HashGrid/hash_grid_update.comp) uses that same block address and rotation, including clipped blocks and invalid samples. With stride four this reduces the logical first-hit writes from **63.28 to 3.96 MiB/frame**. The full-screen shading loads of those records also go away. These are layout calculations. Device memory transactions can differ.

[RenderGraph.cpp](../../ZenRender/Source/RDG/RenderGraph.cpp) maintains FIFO order for ready raster passes and for other ready work on a single queue. It starts with the class of the first ready pass and drains that class while possible. Only passes whose producers have all been scheduled can run. The change keeps short independent compute chains and consecutive raster work together and leaves the multi-queue planner alone.

### Visibility, sampling and scene memory

- [Environment source centers](../../ZenRender/Shaders/GI/environment_sources.glsl) test one potential opaque blocker per tile and source from the far end of the clipped segment. Each lane must prove its own segment intersects that triangle in the interior. Uncertain cases use the full original transmittance test. Solid media bypass the shortcut. An instrumented pass rechecked every shortcut against the ordinary test over eight frames for each fixed view. Of 118,448,214 original traversals, 104,666,254 were proved blocked, **zero** were incorrectly classified and the probes cost 2,312,390 traversals. The net reduction was 102,353,864 traversals for this pass.
- [Emitter selection](../../ZenRender/Shaders/GI/guided_sampling.glsl) accumulates the power of other proposals in the same order as a separate traversal. A new leader makes all previous scores part of the remainder. This avoids a second full scan and cancellation from subtracting the largest power. The joint PDF skips emitters whose bounding sphere cannot overlap the drawn direction. It still evaluates competing, overlapping emitters and the chosen aperture.
- [Receiver coverage](../../ZenRender/Shaders/SceneRenderer/receiver_coverage.glsl) can run depth tests before shading a fully opaque surface. Mask and blended-core draws still evaluate alpha before depth writes. Fixed-view fragment invocations in this pass went from 14,318,144 to 12,544,208 on Bistro, 3,939,819 to 3,456,999 on the floor and 4,800,195 to 4,165,439 in the atrium. The GBuffer continues to use the original draw order.
- [SceneOpacityMicromap.cpp](../../ZenRender/Source/Scene/SceneOpacityMicromap.cpp) orders identical coverage patterns by their exact UV and alpha representations and remaps the triangle indices before sharing. The original corner orientation and texture rules stay intact. Bistro’s 70 eligible geometry records use 23 unique micromaps, down from 37. Their live native storage fell from 371.81 to 231.64 MiB. Treat this as a memory change.


### Geometry and hit shading

- [SceneVertex](../../ZenRender/Include/ZenRender/Scene/SceneVertex.h) keeps position, normal, tangent and color in a 64-byte GPU record. CPU scene data retains its original format. UVs use their existing stream and the engine applies skinning before staging. [Geometry checks](../../build/checks/fps1080/vstage3-layout.log) measured savings of 131.97 MiB for Bistro and 93.80 MiB for NewSponza against 112-byte records. Both upload routes pack into the staging allocation.
- [Static BLAS construction](../../ZenRender/Source/Scene/SceneRayQuery.cpp) partitions compatible meshes using surface area and primitive count, with a batch limit of 262,144 primitives or the device limit, whichever is smaller. Individual input meshes stay intact. [Four Bistro pairs](../../build/checks/fps1080/sapair-report/measured.md) saved 0.174 ms fixed and 0.114 ms moving on average.
- [Receiver transport](../../ZenRender/Shaders/GI/receiver_hit_transport.glsl) handles the first diffuse layer and first two glossy layers outside the general continuation loop. Subsequent layers use the same bounded path. [Material specialization](../../ZenRender/Shaders/GI/scene_ray_transmittance.glsl) distinguishes scenes whose hit materials use only the standard response. Extended and volume paths retain the required texture and lobe evaluations. In [four timing pairs](../../build/checks/fps1080/cs2mpair-report/measured.md) the material change saved 0.089, 0.231 and 0.049 ms in fixed views and 0.085, 0.130 and 0.160 ms moving.

### Camera shadow validation

[The receiver shader](../../ZenRender/Shaders/ShadowMapping/receiver_visibility_compute.glsl) tests a 16×16 blocker candidate against an 8×8 group, then resolves individual uncertain segments against the original vertices. The plane tests account for transformed edge lengths and rounding near both endpoints. A candidate alone never establishes occlusion.

In [1,440 instrumented frames](../../build/checks/fps1080/cs2proof.log), the group tests produced no disagreements with hardware. Individual segment checks disagreed 1,136 times on the floor and 523 in the atrium. Recomputing each segment from its input vertices, transforms and finite ray interval in FP64 confirmed an interior hit in every disagreement. The [timing comparison](../../build/checks/fps1080/cs2spair-report/measured.md) saved 0.134/0.131 ms for fixed floor/atrium and 0.188/0.128 ms moving. Bistro timing differences varied in sign.

### Where the rays went

The [instrumented passes](../../build/checks/fps1080/crcount.py) count a primary at the hardware trace call and a query at initialization after interval clipping. The counters distinguish receiver hits, short and directional rejections, full outgoing cache exits, subsequent incident lookups, sampled light visibility, temporal reconnection and the cache walk. A first-hit cache exit has already paid for primary traversal. These totals include the two receiver passes and the cache update. Separate direct-light and environment passes are outside those counts. The static figures sample phases 152 and 160. The motion figures also sample phases 277 and 392. Presentation and GPU timings use uninstrumented builds.

### Visibility before light selection

The [shadow proof](../../ZenRender/Shaders/ShadowMapping/light_occluders.glsl) uses translated triangle edges and compensated products. A candidate blocker must cover the segment interior including margins for both endpoints. The [cell builder](../../ZenRender/Shaders/ShadowMapping/light_occluders_build.glsl) checks the extrema over an expanded axis-aligned box. Its candidate comes from a light view. Only a proof covering the whole cell allows [hit lighting](../../ZenRender/Shaders/GI/diffuse_hit_lighting.glsl) to omit a shadowed local light before selection. The renderer rebuilds the field when the occluder inputs change. Directional lights and out-of-volume samples keep their normal path.

At 64³ cells the field adds 1 MiB. The two NewSponza views skipped 41.37 and 36.16 million candidate evaluations per sampled fixed frame. Only 37.3 and 34.8 thousand actual light visibility queries disappeared, since the original estimator already selected a single connection. The timing gain comes mainly from shortening the light loop. The [four paired repeats](../../build/checks/fps1080/guardpair1-report/measured.md) saved 0.452 and 0.449 ms in the fixed views, 0.435 and 0.425 ms in motion. Bistro's mean difference was within run variation and its fixed p95 worsened by 0.190 ms. The [recheck](../../build/checks/fps1080/countroutet-p-per-pass.md) traces potentially contributing skipped lights against the same geometry in diagnostic builds.

### ReSTIR visibility on the temporal pair

The [temporal resolve](../../ZenRender/Shaders/GI/restir_pair.glsl) uses one fresh trial and one history proposal. Both directions retain visibility tests. The choice of which direction needs a test first follows from the reservoir replacement variate. This applies only to temporal reuse without a weight limit. The spatial and limited paths keep their ordinary tests.

For one pair, let A be the full fresh mass when the reverse path is blocked, C the fresh mass on an open reverse path, B the history mass before the forward test and S = C + B. The tested interval has probability p at least C/S. The complement already gives history (1−p)S in expectation. When the reverse path is blocked the tested interval uses fresh mass A/p and history mass B−C(1−p)/p, with the random number rescaled to that interval. Integrating the two intervals gives A and B, and an occluded forward connection still contributes zero. The second lower bound on p limits the conditional total to twice A+B. Rounding p upward to the 24-bit sampling grid keeps the history mass nonnegative. A missing proposal or a zero extra mass takes the corresponding degenerate path.

The [numerical check](../../build/checks/fps1080/rpairproof.json) integrated 4,194,304 cases per precision including disjoint visibility. The maximum normalized FP32 error was 1.24×10⁻⁷. The GPU regression varies history count and checks the expected contributions under independent occlusion in each direction. See the [GRIS treatment of support](https://graphics.cs.utah.edu/research/projects/gris/sig22_GRIS.pdf#page=13) and [spatiotemporal reservoir resampling](https://research.nvidia.com/sites/default/files/pubs/2020-07_Spatiotemporal-reservoir-resampling/ReSTIR.pdf#page=9) for background on the estimator.

In [fixed views](../../build/checks/fps1080/countroutet-p-per-pass.md), the change removed 0.931, 1.554 and 1.460 million reconnections per sampled frame on Bistro, floor and atrium. In [motion](../../build/checks/fps1080/countroutet-pm-per-pass.md) it removed 0.857, 1.159 and 1.460 million. Primary, light visibility and continuation counts stayed the same. The [timing pairs](../../build/checks/fps1080/routepair2-report/measured.md) saved 0.285, 0.084 and 0.059 ms fixed and 0.170, 0.102 and 0.154 ms moving. The smaller fixed-view gains varied in sign. The [1,200-frame comparison](../../build/checks/fps1080/streamroute-report/views.md) found no new isolated temporal changes above 20 display levels where the other arm changed by at most two.

### Outgoing radiance at mixed material hits

The previous cache stored a single resolved signal. A single directional sample blocked all reuse of the outgoing term for every material in that cell. The new [resolve](../../ZenRender/Shaders/GI/RadianceCache/HashGrid/hash_grid_resolve.comp) retains the indirect estimate from *all* samples. In a mixed batch it also forms an outgoing estimate from eligible diffuse observations, each with its own response, direct lighting and the mature same-epoch indirect signal. It decays the number of contributing observations separately. The mixed result is available only to the reflection receiver under the existing material, footprint and lighting checks. The diffuse receiver, feedback walk and directional hits cannot consume that estimate. The pure-material estimates keep their previous interpretation. The design takes inspiration from RTXGI SHaRC's separation of cache updates and path termination and UE5 Lumen's separate hit-lighting policy.

The staging buffer uses a slot-to-record map. Each update path can make at most three deposits. Each deposit has a distinct record it can offer to the first writer for its cell. All writers accumulate at the winning index. The separate resolve dispatch retires the record and clears the values. This bounds storage at 393,216 records for 131,072 updates. With 1,048,576 keys this takes 24.5 MiB of staging, down from 32 MiB. The persistent field stays at 24 MiB. Both native floating-point atomics and the compare-and-swap path use this layout.


In the [four paired repeats](../../build/checks/fps1080/mhpair-report/measured.md), the mean saving was 0.177/0.394/0.593 ms fixed and 0.100/0.459/0.604 ms moving for Bistro, floor and atrium. All 24 differences in mean time favored the change. Across separate GPU timestamp runs the median reflection times changed from 2.866/3.735/3.834 ms to 2.673/3.312/3.081 ms fixed, and from 2.875/3.722/3.915 ms to 2.697/3.211/3.226 ms moving. Cache update medians rose by 0.015–0.034 ms. Timestamps on overlapping passes are not additive.

Relative to the preceding temporal-resampling build, [fixed cameras](../../build/checks/fps1080/countmassT-p-per-pass.md) saved 90/284/368 thousand light visibility rays and 13/65/67 thousand continuations per sampled frame. [Moving cameras](../../build/checks/fps1080/countmassT-pm-per-pass.md) saved 69/254/374 thousand light rays and 10/58/68 thousand continuations. Primary and reconnection counts stayed unchanged.

Across 64 warmed frames in each fixed 256×256 crop, the mean specular signal at stable receivers changed by +0.01/−0.11/−0.45%. At grazing angles the differences were +0.39/−0.52/+0.24%. Specular REBLUR luminance variance fell by 3.32/5.52/5.48%. Atrium's final post-TAA frame-step RMS rose from 0.053 to 0.054 display levels. The [1,200-frame motion and startup check](../../build/checks/fps1080/mhstream-report/views.md) showed two new isolated changes and three removed ones in moving Bistro, at a threshold of 20 levels versus at most two in the other arm. One disocclusion at frame 113 changed from 57 to 32 against a settled value of 61. Over the twelve selected Bistro motion frames, pixels changing by more than eight levels got closer to the held reference on average (14.81 to 11.77). Held poses test convergence and cannot establish ground truth. Peak 20×20 brightening in the [exact floor return](../../build/checks/fps1080/floors/massTreturn/results.json) was 4.27 levels against the existing limit of eight.


### Keeping the order of the source distribution

The previous proposal loop considered a rectangular area shape for every emitter. [PerPixelLighting](../../ZenRender/Source/Features/GI/PerPixelLighting.cpp) records the end of the last possible rectangle when constructing the guide array. [Sampling](../../ZenRender/Shaders/GI/guided_sampling.glsl) uses the full evaluator through that index and the cone evaluator for the rest. All four operations, ranking, replay, selection and competing density, see the same sequence. Coincident lights retain their individual weights and the finite inverse-square core. A precise direction calculation in [direction sampling](../../ZenRender/Shaders/GI/direction_sampling.glsl) keeps the same cone boundary when contracting the chord calculation would change support. A discarded version lost support once and gained it once in motion.

The [18-frame audit](../../build/checks/fps1080/coneax-verified.json) measured 77,240,333 rank, 2,132,076 replay and 6,545,367 selection calls without mismatches. Among 75,614,538 density comparisons, 1,657,011 changed by at most eight units in the last place. None changed support. [All 24 paired trials](../../build/checks/fps1080/axcomp-report/measured.md) reduced mean time. In Bistro, floor and atrium order they saved 0.326, 0.279 and 0.193 ms fixed and 0.292, 0.372 and 0.256 ms moving. The [1,200-frame comparison](../../build/checks/fps1080/axviews-report/views.md) peaked at two display levels across the first 48 stationary frames and one across all 1,056 moving frames. The [360-frame floor return](../../build/checks/fps1080/floors/coneaxreturn/results.json) peaked at 4.27 against the limit of eight.

### Visibility inputs and guide paths

[Visibility passes](../../ZenRender/Source/Scene/SceneRayQuery.cpp) can restrict the material textures declared to the graph when ray traversal only needs alpha. The [texture selection](../../ZenRender/Include/ZenRender/Features/RendererUtils.h) uses committed base color or specular-glossiness diffuse indices and preserves the physical texture slots. Transmission retains its complete binding set. The raster coverage pass uses the same alpha selection. The [sampling code](../../ZenRender/Shaders/GI/per_pixel_sampling.glsl) distinguishes a diffuse receiver, glossy receiver and glossy continuation. Glossy rays never select virtual diffuse guides. The choice of guides, mixture weights and sample sequence are unchanged.

### Implementation references

- UE5 `821fa3e7e3e5` uses compact lists and separate hit lighting in `LumenReflectionHardwareRayTracing.usf` and `LumenRadianceCacheHardwareRayTracing.usf`. Its `DepthOnlyPixelShader.usf` separates coverage decisions from expensive material evaluation. `RenderGraphBuilder.cpp` schedules from resource dependencies.
- RTXGI `04372d7` separates footprint eligibility and termination in `SharcIndirectDiffuse.hlsli`. `Samples/IndirectDiffuse/Shaders/Pathtracer.hlsl` shows both resampled light connections and shader execution reordering. ZenEngine uses its own hit records, visibility rules and history. The cache still rejects unsuitable directional materials and keeps exact local transport on misses.

## Frame costs

The [previous moving atrium trace](ZenApp1080pGPUTrace20261227.md#visibility-inputs-and-guide-paths) measured 2.357 ms for specular, 2.015 ms for diffuse, 0.657 ms for temporal reuse and 0.671 ms for the cache update. The median frame moved 4.14 GB through DRAM. The specular and diffuse marker medians accounted for 1.71 GB. The trace used the same setup and route as the normal application run. Trace overhead and overlapping dispatches make the presentation run the acceptance test.

## Image and execution checks

With projected sky blockers the [1,200 paired frames](../../build/checks/fps1080/skyviews-report/views.md) peaked at 2 display levels with no new flashes. The [360-frame replay with TAA off](../../build/checks/fps1080/floors/skykeep3return/results.json) peaked at 4.267 against the 8-level limit. The retained build passed [unit tests](../../build/checks/fps1080/skytest3unit.log) and [48 GPU checks](../../build/checks/fps1080/skytest3focus.log), including reuse, caster edits, decline and retry. [Another 46 comparisons](../../build/checks/fps1080/skytest3-quality.json) on this build differed by at most 1 display levels. See the [before and after windows](../../build/checks/fps1080/window-vgtt2-skytest3-qnoise.json) for seven energy and temporal noise signals.

The [previous 1,200 paired frames](../../build/checks/fps1080/vgcviews-report/views.md) had one pixel above two display levels. The peak was three. The [exact 360-frame floor return](../../build/checks/fps1080/floors/vgt2return/results.json) with TAA disabled measured 4.267 against the unchanged 8-level limit. After the full build, [46 more frames](../../build/checks/fps1080/vgtt2-quality.json) matched within one level. The [64-frame windows](../../build/checks/fps1080/window-gct2-vgtt2-qnoise.json) cover energy and temporal variance in all three views. The previous source passed [20 unit tests](../../build/checks/fps1080/vgtt2unit.log) and [44 focused GPU tests](../../build/checks/fps1080/vgtt2focus.log) in the four execution modes. Earlier [temporal split results](../../build/checks/fps1080/segviews-report/views.md) remain available.

In the native cache checks the initial and mixed-reflection runs both passed [60 of 63 checks](../../build/checks/fps1080/mwnative.log). Polished local error and the rough and anisotropic SSIM checks remained outside their limits. The [earlier PR run](../../build/checks/fps1080/pr2.log) still had 29 failures in PG03 and PG04. Thresholds are unchanged.

### Expanded motion check on the build with shared visibility inputs

The [PR run](../../build/checks/fps1080/pr3-status.json) passed policy, 20 unit tests and 12 GPU suites. Its visual tier remains red. The [original and updated builds](../../build/checks/fps1080/pr3-visual-vs--basevis.json) passed the same 159 of 188 checks, with 22 failures in PG03 and seven in PG04. Six regenerated packages differed in path metadata. Their normalized setups and [98 other records](../../build/checks/fps1080/pr3-visual-fixturematch.json) matched. The separate [expanded execution matrix](../../build/checks/fps1080/vgtt2-matrix/results.json) passed 332 of 332 with no skips or validation errors. [PG08](../../build/checks/fps1080/vgperf/report.json) passed all three microbenchmarks.

In [742 visual captures](../../build/checks/fps1080/pr3frames.log), 5,074 of 671,933,952 pixels changed by more than eight display levels in at least one channel. Of these, 4,621 were in the bright NewSponza wall turn and walk with TAA off. Both sequences passed their existing checks. We held each exact projection for 96 frames using the updated renderer and averaged eight samples from frames 82–96. The table reports mean absolute luma difference in display levels against those held views. A held view measures convergence under that renderer and does not establish ground truth.

| PG06 route | Poses | All pixels, original → updated | Subset over eight levels | Subset error, original → updated |
| --- | ---: | ---: | ---: | ---: |
| [Turn](../../build/checks/fps1080/poseStudy/vgtt2-turn/evidence.json) | 24 | 2.449 → 2.470 | 2,449 | 31.606 → 31.648 |
| [Walk](../../build/checks/fps1080/poseStudy/vgtt2-walk/evidence.json) | 17 | 0.647 → 0.646 | 2,172 | 26.765 → 24.578 |

The largest difference was 174 levels in red at (1296, 470) on turn frame 156. Luma went from 0 to 139.8 against a held 63.4. The [20×20 window centered there](../../build/checks/fps1080/poseStudy/detail.json) went from 85.7 to 86.9. The largest change among aligned 20×20 blocks was elsewhere, at top left (1300, 580), from 218.77 to 213.88 against a held 210.8.

[Bypassing mixed-cell outgoing reuse for specular paths](../../build/checks/fps1080/vgturnm.log) reduced the counts over eight versus the original to 204 on the turn and 29 on the walk. [Earlier guide shaders](../../build/checks/fps1080/vgturng.log) and [full reverse visibility](../../build/checks/fps1080/vgturnp.log) left the peak. The [lighting capture](../../build/checks/fps1080/poseStudy/vgtt2-raw/difference.json) shows identical raw specular at the peak pixel on frame 156. Specular history after REBLUR differed. Earlier raw inputs also changed. Restricting mixed reuse to [first hits](../../build/checks/fps1080/vginitialhit.log) or [non-mirror launches](../../build/checks/fps1080/vgroughhit.log) left the peak. Local temporal differences remain a limitation on this route.

## Experiments excluded from the renderer

- The separate [position stream](../../build/checks/fps1080/pos1.log) was a diagnostic for fetching 16 bytes per hit vertex. The ordinary versus experimental fixed-view pairs ran at 83.65 → 83.92, 84.54 → 83.31 and 78.07 → 75.69 FPS. The pilot duplicated positions in another allocation. No extra position buffer ships.
- The first [depth prepass](../../build/checks/fps1080/zpre2.log) changed the original winner at equal depths. 2,599 Bistro pixels differed by over 2/255 across the first pair of cold captures. A [conservative depth prepass](../../build/checks/fps1080/zbound.log) seeded the next representable depth and replayed the original comparison and draw order. Bistro GBuffer fragment invocations fell from 9.82 to 4.81 million and all 40 warmed and moving captures were within 1/255 of the unmodified depth path. The floor gained little and the atrium needed additional geometry work. The extra pass and attachments are excluded.
- [Tracing flags](../../build/checks/fps1080/rtflags.log), combining static acceleration structures, moving guide selection to an intermediate image, extra invocation regrouping and passing fewer light candidates to the sampling loop did not establish consistent frame savings. [Removing the diffuse sky dependency](../../build/checks/fps1080/free3.log) permitted earlier diffuse lighting. Async compute gained 1.41 FPS on the atrium in one pair and lost 1.59 on the floor. Kept the original visibility dependency. Mirror highlights on sky misses need the specular read.
- **Two discarded prototypes lost the Vulkan device.** Both ran on NewSponza on the same GPU and driver. One accessed [hit objects directly](../../build/checks/fps1080/runs/obpcvs-Sponza-p/launch.log) at 13:57 UTC, the other used [inline primary queries in the reordered ray generation shader](../../build/checks/fps1080/runs/bdquery-Sponza-t/launch.log) at 14:35 UTC on December 26. [NVIDIA event 13](../../build/checks/fps1080/device-events.json) logged an illegal instruction parameter for both. This does not identify the underlying compiler or hardware cause. The runner restored the 12 original module hashes after each experiment. Subsequent validation and performance runs kept the standard primary trace and completed without device loss.

## Remaining work

Recovering 3.940 ms of average time and 5.126 ms at p95 on the moving atrium requires more than a single pass improvement. Keep exact light epochs, disjoint occlusion support, thin walls and independent mirror history in the validation path. Compare against held poses at disocclusions and repeat the raw floor oracle for a retained change.
