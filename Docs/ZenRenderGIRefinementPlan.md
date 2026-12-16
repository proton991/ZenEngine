# ZenRender GI refinement

## Reproducing the checks

This log follows successive builds. Each result describes the build in its section. The original captures, traces and generated scene packages live in local `build/checks/` and `Cache/` directories. A fresh checkout can reproduce the horizon test with the Release tools and the full PR suite with the playground assets and references.

```powershell
build/venv/Scripts/python.exe ZenTest/Runner/zen_test.py run --tier visual --playground PG04 --view-filter horizon
build/venv/Scripts/python.exe ZenTest/Runner/zen_test.py run --tier pr --playground all
```

## Reference frame

On 2026-12-13 we selected the Sponza opening camera and the complete editor frame. Preserve the rendered result while reducing work. Keep both GI providers, sampling settings and existing oracle thresholds.

Use the [original camera, settings and capture command](ZenRenderFeatureGraphPlan.md#gi-pass-count-in-zeneditor) with a fresh settings directory for each capture. Compare live passes by feature, name and occurrence. IDs change after removal. Check the image separately in Release ZenApp at 1920 × 1080, fixed step, frame 150, using the same setup, native screen probes, hardware RT, GPU culling, threaded recording and async compute off. Compare repeated runs and verify camera, sampling phase and cache capacity in the capture metadata.

## First reductions

| Live passes in the settled opening view | Original | Updated |
| --- | ---: | ---: |
| GI features | 46 | 44 |
| Other features | 18 | 16 |
| RDG present transition | 1 | 1 |
| **Total** | **65** | **61** |

- [LightOccluders](../ZenRender/Source/Features/GI/VoxelRadianceFeature.cpp) reuses the last submitted table for the same scene geometry, surfaces, lights and tracing path. Scene replacement and leaving the hardware provider release it. A changed light list rebuilds it. The camera light bypasses it. The 24 enabled lights in this view use 27 MiB of persistent storage in place of a 36 MiB transient table. This describes the table alone, independent of peak device memory.
- [GlossyResetArgs](../ZenRender/Source/Features/GI/GlossyReflectionsFeature.cpp) initializes all five independent counters in one transfer pass on the split edge path. The three edge copies remain. The separate reset pass is gone.
- [Forward](../ZenRender/Source/Features/ForwardFeature.cpp) creates and clears scattering and refraction targets only when materials request them. Inactive sampler bindings reuse the BRDF lookup texture. Scenes using those effects still receive their own targets.
- [World cache tracing](https://github.com/proton991/ZenRender/blob/fb7032bd2a70f004ae9c3ffcc3e51f55f15cde9f/Shaders/VoxelGI/world_cache_trace.rgen) writes the 16-byte hit field. [Shading](../ZenRender/Shaders/VoxelGI/world_cache_shade.glsl) stores the next path only on bounces 0–2. The four trace/shade pairs each advance a distinct bounce. For 32,400 paths this removes 8,294,400 bytes of shader stores per frame before compiler or hardware optimizations.

The [frame pass test](../ZenTest/RenderCore/GPU/Modules/HybridGIPassListTests.inl) checks steady frames, a light edit, the following frame, inactive material clears and ordering between counter resets and atomic updates. Use the GPU matrix to exercise inline and threaded recording with async compute on and off.

## Verification on 2026-12-13

The final editor manifest preserved the 61 remaining declarations in order. Both editor logs show the same two initialization-coverage warnings in the screenshot path. The standalone Sponza validation run reported no Vulkan validation errors.

Two paired 1080p captures matched all recorded frame metadata. The mean absolute channel differences were 0.00117 and 0.00127 on the 0–255 scale. The largest change in both pairs was four levels at (839, 388). Repeating either build alone gave a maximum of two levels. Keep this pixel open for inspection.

All 19 unit tests, 11 GPU suites and four frame-list configurations passed. The visual suite passed 124 of 163 checks. Compared with the preceding 125/163 report, 37 failures persisted, PG06's moving-camera material check passed and two PG03 `slab_closed_beer` checks failed. Including two focused repeats, the studio case failed three times and the sunlit case failed twice. Both had also failed before refinement. The cause remains open.

Two RTX 5080 ZenApp GPU traces confirmed the four passes were absent after warm-up. Both used 3840 × 2160 fullscreen hardware RT, threaded recording, GPU culling, base clocks, async compute off and 30 frames after 180 presents. The original trace settled at 262,144 world-cache cells and both new traces retained 2,097,152. This prevents an equivalent frame-time comparison.

Local evidence is under `build/checks/gi-audit-1213` and `build/checks/gi-refine-1213`. The latter includes `comparison.html`, `final/graph.ppm.passes.txt`, `pr/visual/report.html`, `glass-checks.json` and `timings.json`.

## Forward background and screen-probe sources

Use two camera positions for quality checks. The opening camera remains the pass-count reference. The central hall shows indirect light on the shaded arches, sunlit stone and reflected light on the columns. In a copy of the opening setup, set `camera.eye` to `[0.245, -0.215, -0.075]` and `camera.target` to `[-0.3, -0.135, -0.065]`. Keep the 70° vertical field of view, 16:9 aspect ratio and clipping planes.

- [Skybox](../ZenRender/Source/Features/SkyboxFeature.cpp) still prepares pending environment textures and publishes visibility. In a full-target forward frame, `ForwardBackground` initializes HDR color and depth. The unblended [tone map](../ZenRender/Source/Features/ToneMappingFeature.cpp) overwrites the display target. Skip the earlier `SkyboxDraw` or `SkyboxClear` and the target load. Keep the background for deferred-only, voxel, standalone and partial views. `WorkspaceClear` clears a separate editor back buffer.
- [ScreenProbeSourceSetup](../ZenRender/Source/Features/GI/ScreenProbeFeature.cpp) initializes 160 bytes of source data and indirect arguments. Reuse them after submission for the same scene identity, environment revision and view extent. The two visibility passes still trace current receivers. Rotating the environment rebuilds the table once. Editing an analytic light rebuilds the occluder table independently.
- [Glossy reflections](../ZenRender/Source/Features/GI/GlossyReflectionsFeature.cpp) always use the hit list for hardware primary rays. Removed the unreachable monolithic hardware trace, its query fallback and the edge ray-generation shader. The edge path uses compute hit shading and a query continuation. Field traces, uncovered-pixel fallbacks and overflow handling remain. All 37 rebuilt glossy SPIR-V modules matched their previous SHA-256 hashes.

The 61-pass editor manifest has one `SkyboxDraw` and one `ScreenProbeSourceSetup`. Their removal predicts **59 settled passes** in that view, including 43 GI passes, 15 other feature passes and one present transition. Confirm this with a fresh editor capture. The offscreen test omits editor presentation work.

### Follow-up verification

The RTX 5080 ran the checks on a private Windows desktop with idle GPU scheduling priority. Two 1920 × 1080 central hall captures on the 61-pass build matched in metadata, including frame 150 and 2,097,152 cache cells. Mean absolute repeat variation was 0.1564 levels per RGB channel on the 0–255 scale. The 99th percentile was one level. A validation run timed out, and the next two attempts dropped to zero cache cells under memory pressure. Exclude those runs. Opening and interior image parity on the revised build remain unverified.

The frame-list test passed all four modes, including independent light and environment edits and the next frame after each edit. The 19 unit tests, 27 RenderCore GPU cases and 39 editor rendering cases passed during this round. Across matched subsets of PG01–PG05 and PG07, 81 of 96 checks passed on each build. The 14 shared failures concern glass, reflections and foliage. PG02 passed both interior views (14/14). PG03 passed the sunlit closed-slab check this time. PG04's studio roughness tile at 0.15 went from a mean FLIP of 0.0869 to 0.0981 against a limit of 0.095. Two repeats gave 0.0961 and 0.0882. Prior runs also crossed that threshold. Keep the discrepancy open.

Evidence is under `build/checks/gi-interior-1213`. See `index.html`, `frame-diffs.json`, `spv-diff.json`, `roughness-history.json` and the per-run commands and hashes. These were targeted checks. Run the full PR tier before landing.

## World cache and mirror work

The main hardware path now initializes the receiver in the first [world-cache ray generation shader](https://github.com/proton991/ZenRender/blob/fb7032bd2a70f004ae9c3ffcc3e51f55f15cde9f/Shaders/VoxelGI/world_cache_trace.rgen). The hit-only shader does not read other tiles' newly allocated cells. The first trace writes the complete path including its hit. Later traces update only the hit field. [WorldRadianceCache](../ZenRender/Source/Features/GI/WorldRadianceCache.cpp) keeps the standalone `WorldCacheStart` dispatch for field traversal. All four hardware trace and shade pairs still execute.

The [shade shader](../ZenRender/Shaders/VoxelGI/world_cache_shade.glsl) writes one segment plane on each of bounces 0–2, including an inactive record for every dead path. The final shader reads those three planes in reverse and leaves the path buffer untouched. The graph now tracks the produced records. This removes three 32-byte clears per path on both providers. Combining initialization and tracing also removes a dummy 16-byte hit write and the intervening path load on hardware. At 32,400 paths the hardware shaders issue **3,628,800 fewer bytes of explicit stores per frame** compared with the preceding version. Actual memory traffic and frame time require profiling. Specializing the final bounce adds 20 compiled shade modules across all build variants and the first trace adds two key-width variants. The shade binaries total 9,334,640 bytes on disk, up from 4,775,616.

[GlossyTraceHits](../ZenRender/Shaders/VoxelGI/glossy_reflection_trace_hits.rgen) now sends eligible perfect mirrors directly to `GlossyBounce`. Previously the first ray only decided whether to send the same ray to the full lighting shader. The bounce shader handles both hits and sky misses. This removes one traversal per mirror hit and adds a queue entry per mirror miss. The [shared queue](../ZenRender/Shaders/VoxelGI/glossy_reflection.glsl) receives each cell at most once, either from the mirror path or from material shading. A row holds 256 rays or eight 32-thread query groups. The query fallback now uses both indirect launch dimensions. The three hardware stages declare the `GlossyRaw` elements they write. Consumers read those elements after the final producer. Field tracing retains its full write. With the probe-light table absent, history repair previously bound the raw observations a second time as a placeholder. The stricter declarations caught this undeclared read in all four modes. Glossy passes now share the existing read-only previous-history binding in that case.

| Settled Sponza opening frame | Original capture | Previous editor capture | Current editor capture |
| --- | ---: | ---: | ---: |
| GI | 46 | 44 | 42 |
| Other features | 18 | 16 | 15 |
| Present | 1 | 1 | 1 |
| **Total** | **65** | **61** | **58** |

The editor captured **58 passes** with both the original glTF in a fresh settings directory seeded only with the Vulkan pipeline cache, and the prepared `.zenasset`. The two pass lists match by name and occurrence. Compared with the 61-pass frame, `SkyboxDraw`, `ScreenProbeSourceSetup` and `WorldCacheStart` are absent from the settled hardware frame. No new pass appeared. See `build/checks/asset-load-1213/{final-gltf,final-sponza}/graph.ppm.passes.txt`.

### World-cache and reflection checks

All 69 affected SPIR-V modules passed Vulkan 1.3 validation. Disassembly confirmed the first trace writes paths and does not bind segments. Intermediate shade modules write segments and the final modules only read them. The RTX 5080 uses 64-bit keys and indirect ray tracing. The 32-bit and query fallback variants were checked offline.

The Release build passed all 19 unit tests, 27 RenderCore GPU cases, policy checks and the four pass-list modes spanning inline and threaded recording with async compute off and on. In each mode, the settled offscreen hardware fixture with separate rough and glossy gathers recorded 56 passes. Comparing by name and occurrence gives 55 common passes. Only the test has `ForwardOpaqueDisplay`. Only the editor graph has `WorkspaceClear`, `UI` and `RDG.PresentState`. See `graph-comparison.json` and `source-matrix/zenapp.log`.

The private-desktop ZenApp comparison used eight matching 960 × 540 hardware frames with async compute off. Camera and capture metadata and setup, scene, package and environment hashes matched the preceding build. The first comparison used the new shaders before the final graph declaration correction.

| Matched checks | Previous | First run | Repeat |
| --- | ---: | ---: | ---: |
| PG02 Cornell | 14/14 | 14/14 | — |
| PG03 transmission bays | 17/22 | 16/22 | 16/22 |
| PG04 reflections | 5/14 | 6/14 | 5/14 |
| PG05 sunlight | 12/13 | 12/13 | — |

Two checks changed status in the first comparison. No thresholds changed.

- PG03 sunlit `slab_closed_beer` failed twice. Mean FLIP went from 0.0768 to 0.1095, then 0.0840. The repeat still exceeded the 0.3000 limit for the 99th percentile at 0.3033. The first run was worse than the 25 earlier captures with matching frame metadata. The cause remains open.
- PG04 `tile_r15` went from 0.0981 to 0.0925, then 0.0974 against 0.095. At (141, 378) on the normal-mapped floor the largest difference was 89 channel levels. The first and second new samples were (124, 186, 194) and (126, 186, 195). Earlier matching inputs produced both (80, 97, 110) and (128, 187, 195). Investigate the reflection edge across repeated frames.

After correcting the graph bindings, the final Release build passed PG02 (14/14) and PG04 (6/14). The same roughness tile passed at 0.0865. The other eight PG04 failures persisted. All four capture records and input hashes matched the earlier comparison and the shader set was unchanged. PG03 and PG05 were measured before the final binding change. See `post/report.html` and `post-diffs.json`.

See `build/checks/gi-world-1213/index.html` for the comparison slider and reports. `frame-diffs.json`, `comparison-ranges.json`, `outliers.json`, `glass-history.json`, `shader-checks.json` and the per-run logs retain the evidence.

The later RTX 5080 comparisons used Release ZenApp at 1920 × 1080, frame 150. Each view matched its earlier capture metadata, including 2,097,152 world-cache cells. The mean absolute differences below are in 8-bit RGB channel levels. Individual pixels still vary. These are image comparisons only.

| Sponza view | Earlier repeat | Current vs earlier | Largest current delta |
| --- | ---: | ---: | ---: |
| Opening | 0.00117 | 0.00117 | 5 |
| Interior hall | 0.15640 | 0.15311 | 61 |

The hall run with the editor's pipeline cache gave a mean of 0.14827 and a maximum of 63. The first hall run reported a 10.95-second RHI shutdown wait after capture. The repeat exited without that warning. See `build/checks/asset-load-1213/results.json` and the associated launch records.

## Glossy edge investigation

The six late passes in the settled editor frame serve three purposes. [Specular gather](../ZenRender/Shaders/VoxelGI/screen_probe_gather_specular.glsl) writes the lists. `GlossyUncovered` supplies missing reflection samples. For mirror edges, `GlossyEdgeCoverage` measures the reflected footprint, `GlossyEdgeShadeHits` shades recorded hits, `GlossyEdgeBounce` handles continuations and `GlossyEdgeCombine` sums their contributions. `GlossyUncoveredEdges` handles the portion beyond the compact list's capacity. Removing the group would leave unfinished pixels. These passes operate on full-resolution receivers after reconstruction from a 2 × 2 glossy sampling grid.

PG04's normal-mapped-floor view at 960 × 540 exposed a flickering pixel at (141, 378) on the chrome trim. In frames 31–33 the same four sample rays hit instance 5, geometry 0, primitive 0 with the same barycentrics. A brightness comparison between neighboring coarse reflections changed the pixel from interpolation to local shading and back. The green channel jumped 186 → 95 → 186. That diagnostic run reused neighbors in 38 frames and shaded the hit in 10, with six transitions across 48 frames. It already included the probe vote and center-ray fixes below. This pixel was marked as a mirror edge every frame. It never entered the ordinary missing-sample list.

- [Mirror coverage](../ZenRender/Shaders/VoxelGI/glossy_reflection_edges.glsl) now groups actual coverage hits by instance and geometry. A center sample can represent all four only if it hits that same surface. The compact path, overflow query and ray-generation fallback share this rule. The split path can shade more hits. The direct paths can issue an extra center visibility query for a fully covered group. The [graph bindings](../ZenRender/Source/Features/GI/GlossyReflectionsFeature.cpp) no longer require neighboring raw observations or glossy history for these coverage decisions.
- Separately, the specular gather's workgroup shared a non-atomic probe-request flag with an unordered clear. All eight shader variants now synchronize the clear before combining subgroup requests atomically. This is independent of the chrome pixel.

The revised diagnostic shaded the measured group in all 48 frames. In frames 25–48 the largest adjacent-frame channel change at the pixel fell from 91 to 2. In three ordinary runs per build, the green channel at frame 32 ranged from 95 to 187 before and 96 to 105 after. The Mitsuba reference is 143. **Brightness accuracy remains open.** PG04 retained the same 6/14 passing checks. Mean FLIP moved from 0.19487 to 0.19309 on the trim and 0.09519 to 0.09642 over the floor view. These single-run differences do not establish an overall quality gain.

The Release build passed SPIR-V validation for 28 changed modules and the four GPU pass-list modes. A Vulkan validation run of the Sponza editor graph retained 58 passes. At frame 150 with matching 2,097,152-cell Sponza metadata, the mean absolute 8-bit channel differences were 0.00124 in the opening and 0.15324 in the hall. Local maxima were 21 and 73. No GPU timing improvement has been measured. The local diagnostic comparison links to the traces, uninstrumented repeats and visual report.

## Rough secondary reflections through mirrors (December 14)

The dim trim pixel above reflects the metallic tile at instance 5. Its four GGX directions all hit the same checker wall at instance 16. The shader already calculated a solid angle for each sample to filter the sky. On a surface hit it discarded that information for the base color, reading level zero even though the 128 × 128 texture has eight levels. The projected samples cover areas equivalent to squares about 7, 10, 17 and 53 texels wide. A check is 16 texels wide.

The [query](../ZenRender/Shaders/VoxelGI/glossy_reflection_query.glsl) and [ray-generation](../ZenRender/Shaders/VoxelGI/glossy_reflection_trace.glsl) paths mark these rough secondary samples in the [existing payload](../ZenRender/Shaders/VoxelGI/ray_radiance_payload.glsl). For a sample with reflection density `pdf` and sample count `N`, the packed equivalent roughness `r` represents a solid angle `min(1 / (N × pdf), 4π) ≈ 4πr⁴`. [Hit shading](../ZenRender/Shaders/VoxelGI/ray_hit_lighting.glsl) projects an equal-area square through the hit triangle and the material UV transform to supply explicit texture gradients. This uses the current ray segment length. It adds arithmetic and vertex reads on textured bounces, without adding a pass, ray, binding or history surface. Sharp reflections, single-level atlas regions and alpha visibility keep their existing sampling. Other material maps and the angular coverage of separate objects are outside this correction.

Three Release ZenApp runs per build used the same RTX 5080, scene, executable, 960 × 540 render and framebuffer, threaded hardware path, async compute off and 4,194,304 cache cells. The geometry-based coverage fix was active on both sides. These are averages across the three runs unless a range is given.

| PG04 normal-mapped floor | Level zero | Filtered |
| --- | ---: | ---: |
| Green at (141, 378), frame 32, reference 143 | 96–105 | 140–144 |
| Red at the same pixel, reference 122 | 78–89 | 106–112 |
| Mean absolute channel error over all 11,403 trim pixels, frames 25–48, 8-bit | 11.127 | 10.757 |
| Mean absolute adjacent-frame channel change over the trim, 8-bit | 0.146 | 0.150 |
| Trim FLIP mean, frame 32 | 0.19432 | 0.19206 |
| Trim FLIP p99, frame 32 | 0.58798 | 0.57894 |

The trim remains outside its reference limits. The measurements support a modest improvement in brightness accuracy. They do not establish better temporal stability or GPU performance. The local comparison includes the repeated renders, Mitsuba reference, diagnostics and run metadata.

Matched New Sponza frame 150 pairs at 1920 × 1080 used 2,097,152 cache cells and identical executable, setup and scene hashes. The opening had mean absolute 8-bit channel difference 0.00126 and maximum 4. Hall means were 0.15936–0.16440 against the preceding build and 0.15382–0.16563 between three new runs. The largest before/after difference was 73 at (857, 359). That pixel was dark in the preceding capture and lit in all three new runs and two older captures. The cause remains open.

All 226 changed SPIR-V modules validated. Policy checks, 19 unit tests and all four GPU pass-list modes passed. A private-desktop editor retry with Vulkan validation active captured the Sponza graph at 58 nodes with no reported validation errors. Two subsequent editor launches accepted the warmed cache and prepared all 36 startup pipelines.

The full visual run passed 122/163 checks with unchanged thresholds. PG01, PG02 and PG07 passed all checks. PG03 passed 41/71 and PG05 passed 12/13.

- PG04 passed 5/14, then 6/14 on repeat one and repeat two. The roughness 0.15 tile had mean FLIP 0.09926, 0.09492 and 0.09324 against a limit of 0.095.
- PG06 passed 17/18, then 18/18 in a repeat. The scaled glass slab at matched camera frames 17 and 55 had peak 6 × 6 luminance change 3.61, then 2.07 against a limit of 3. Its own base color is untextured. Indirect contributions and run-to-run variation remain unresolved.

## Material and reflection errors, December 14

Use the largest relative miss against a check's own limits for triage. Defer checks within 10% of every limit. Keep all checks in the suite and leave their thresholds intact.

### Unlit display color

The [reference BSDF](../ZenTest/Runner/mitsuba_gltf.py) shows unlit color to the camera at depth zero. [Ray hit lighting](../ZenRender/Shaders/VoxelGI/ray_hit_lighting.glsl) was also using that color as emitted radiance on secondary hits. The surface still blocks rays, but supplies zero emission and reflectance. [Bounce lighting](../ZenRender/Shaders/VoxelGI/ray_hit_bounce.glsl) also skips the additive part of the split-sum BRDF for unlit hits. [Voxel reflectance](../ZenRender/Shaders/VoxelGI/voxel_surface.glsl) and [voxel emission](../ZenRender/Shaders/VoxelGI/resolve_surface.glsl) apply the same rule while retaining occupancy. An isolated compute capture with voxel lighting enabled was identical before and after. It did not exercise active voxel gathering.

### Reflections beneath the smooth surface (experiment reverted)

In isolated frame 32 captures with only the unlit change applied, 97.4% of the 10,297 out-of-tolerance glossy floor pixels in the PG04 ladder view had a reconstructed mirror direction below the smooth surface. In the other view, 92.5% of the 2,799 affected matte pad pixels had a back-facing mapped normal.

The experiment reflected invalid mirror directions across the smooth plane and reconstructed a half-vector for the GBuffer and opaque forward shading. That improved the static PG04 floor but changed the material response with the view and increased peak temporal variation. The Sponza correction below restores the original mapped normals in both shaders. The following material comparison records the experiment.

### Smooth glass

The sharp highlight at (479, 58) in the studio dielectric-spheres view lands on the clear pane. At normal incidence an IOR of 1.5 gives a front-face reflectance of 0.04. With light intensity 3 the expected contribution is 0.12. Integrating the rendered red channel against pixel solid angle over 17 × 17 pixels gives 0.11984, versus 0.00041 in the reference. As a diagnostic, the rest of the frame has a maximum relative channel bias of 2.23%, compared with 71.96% for the full frame. The official score includes the highlight.

The [reference](../ZenTest/Runner/reference.py) selects an ideal thin dielectric for this 0.02 roughness pane. [Forward shading](../ZenRender/Shaders/SceneRenderer/forward_material.glsl) integrates a finite GGX lobe over the pixel. The difference in light models warrants an independent finite-roughness reference comparison before changing the shader or oracle. This diagnostic does not explain all glass errors.

### Matched captures and verification of the experiment

The local comparisons include before and after images, individual metrics and the prioritized failure list. The table uses the previous and current full suites at 960 × 540, with a 24-level maximum channel difference on the eligible floor or eroded material mask.

| Pixels outside tolerance | Previous | Current |
| --- | ---: | ---: |
| Studio cards, neutral floor | 11,931 | 579 |
| Sunlit cards, neutral floor | 1,471 | 1,472 |
| Roughness ladder, glossy stone | 10,216 | 2,341 |
| Sunlit floor, glossy stone | 5,932 | 4,317 |
| Sunlit floor, matte pad | 2,735 | 478 |

All 26,803 unlit card interior pixels were identical in both lighting setups. Studio whole-frame FLIP mean fell from 0.0978 to 0.0715 and p99 from 0.3644 to 0.2664. Blocks outside the local limit fell from 56 to 4. The worst remaining block is on the white wall at (432, 112). In the sunlit floor view the number of failing blocks fell from 67 to 47, but the worst block rose from 60.94% to 73.66% on the roughness 0.08 tile at (0, 160). That tile was already variable in the unlit-only control.

Three Release ZenApp runs per version on the RTX 5080 compared the normal correction against an unlit-only control. Each run used 64 warm-up frames and 23 matching camera pairs at 960 × 540 with the hardware backend, threaded RHI and async compute off.

- The glossy floor's average absolute 8-bit luminance change in the floor view was 0.418–0.422 before and 0.413–0.422 after. Its peak 6 × 6 patch at (258, 312) increased from 7.26–7.33 to 8.24–8.51 at frames 18 and 54. The ladder floor mean increased from 0.697–0.715 to 0.714–0.730. Treat the normal correction as provisional.
- The roughness 0.08 tile in the ladder view reproduced a larger 33-level swing at (0, 294) in all six runs at frames 17 and 55. Turning the mapped normal toward the camera or limiting the slope to the horizon also left that swing intact. Those alternatives produced lower peak changes on the sunlit floor in one trial each, but left over 6,100 ladder floor pixels outside tolerance compared with 2,339 in the isolated direction correction trial.
- The moving scaled glass slab in PG06 passed with a peak of 1.77 against a limit of 3. The previous shaders measured 3.61 and 2.07 on the same path. The intermittent failure remains open.

Matched Sponza captures used frame 150, 1920 × 1080, 2,097,152 cache cells and identical executable, scene and setup hashes per camera. The opening mean absolute channel difference was 0.00116 of 255, maximum 5. Hall means were 0.17278–0.17906 against the old capture, compared with 0.14954–0.15902 between three new runs. The pixel at (566, 70) changed from RGB (110, 109, 109) to (24, 22, 22) in all three pairs. Restoring the old normal calculation alone restored the previous value. The interior difference needs a reference check.

The rebuilt PR tier passed policy, 19 unit tests and 12 GPU tests. The visual suite passed 123/163. Only the intermittent moving glass check changed status. Of the 40 misses, 11 are within 10% and deferred. The other 29 comprise 22 in PG03, 6 in PG04 and 1 in PG05. All 206 changed SPIR-V modules validated. The editor graph still has 58 nodes with no reported Vulkan validation errors. The next editor launch accepted the generated cache and prepared 36/36 startup pipelines. These checks do not establish a GPU speedup.

## Sponza flickering dots, December 14

The matched-frame report includes the normal rollback, separate trials of both history changes and the combined result. The 34 affected scene shader binaries match the pre-experiment control byte for byte. The unlit fix remains active. The PG04 glossy floor peak returned from 8.41 to 7.29, within the previous 7.26–7.33 range. Hall pixel (566, 70) returned to RGB (110, 109, 109). Rolling back the normals alone left other dots flickering.

- **Stationary reflections.** At (1061, 572) and (1406, 14), diagnostics showed 31 missed probe updates followed by a switch from accumulated radiance to the uncovered path. Small receivers can go an entire history window without a sample. [Probe reflection history](../ZenRender/Shaders/VoxelGI/screen_probe_reflection_history.glsl) now retains the last validated estimate and its weight across gaps when the camera, surfaces, lights and environment are unchanged. It still tracks misses for expiry when the scene or camera changes. Existing depth, identity, roughness and history validity checks remain active.
- **Moving silhouettes.** At (802, 269) the diffuse bounce term grew almost to white during a short strafe. With only part of the bilinear footprint valid, a one-sided slope extrapolated radiance beyond the valid samples each frame. [Diffuse history](../ZenRender/Shaders/VoxelGI/screen_probe_history.glsl) now normalizes the valid taps without extrapolation. The full-footprint cubic path is unchanged. The matched return difference at this pixel fell from 253 to 10.35–10.43 levels.

Release ZenApp on the RTX 5080 used a private desktop, 1920 × 1080 native output, hardware ray tracing, threaded RHI, async compute off and 2,097,152 world cache cells. The setup, package, executable and camera path hashes matched within each view. Each run compared 23 consecutive stationary frame pairs and 24 same-pose pairs on a strafe. Each event counts a single pixel in one frame pair above the stated absolute luminance difference on the 8-bit output. These are diagnostics, independent of suite pass limits.

| View and measurement | Before | Old normals alone | Both fixes with old normals |
| --- | ---: | ---: | ---: |
| Interior, stationary above 8 | 280 | 246 | 35–42 |
| Interior, stationary above 48 | 7 | 7 | 0 |
| Interior, same pose above 64 | 449 | 417 | 67–70 |
| Opening, stationary above 8 | 1 | 1 | 1 |
| Opening, same pose above 24 | 55 | 52 | 21–22 |

Final ranges cover three interior and two opening runs. Some flashes persist. The pixel at (1278, 402) fell from about 47 to 4 between frames 137 and 138 before and after these changes. Retaining history cannot stabilize a receiver that has never acquired an estimate. No render passes, rays or resources were added.

The new [PG06 interior check](../ZenTest/Playgrounds/PG06_DynamicTemporal/wall_flicker.py) measures two 32 × 32 regions during the stationary hold and the arch after a camera strafe. The held limit is the existing 8 levels. The arch check detects a flash exceeding half the 8-bit display range inside the shadowed region. The original diagnostic capture measured 63 and 253 respectively. The focused run passed all six Sponza checks and measured 2.0 and 32.0.

The PR runner had loaded the test registry before the new check was added. Policy, 19 unit tests, 12 GPU tests and all 18 existing temporal checks passed. The visual suite passed 124/163, including every previously passing check. Of the 39 misses, 8 are within 10% and 31 remain priorities. Restoring the old normals cost static accuracy on the PG04 ladder floor, from 2,341 to 10,190 pixels outside tolerance against 10,216 before the experiment. The PG03 studio neutral floor still improved from 11,931 to 628. All eight changed history modules passed SPIR-V validation. The editor graph remained at 58 nodes with no reported Vulkan validation errors. A second editor launch accepted the generated cache and prepared 36/36 pipelines.

## New Sponza in motion, December 14

The frame comparison covers the passage by point light 3 at intensity 100. The camera turns through 30° of yaw and 48° of pitch in 24 steps, then reverses. A second path strafes past the lantern. A third repeats the turn at 6× indirect intensity. Each capture has 23 consecutive stationary pairs followed by 24 outbound and return pairs with bit-identical projection and view matrices. Use the return pairs to distinguish inconsistent shading from geometry moving through a pixel.

### What changed

- In the original turn, 114 of 134 large isolated specular changes coincided with a switch between reconstructed lighting and a single uncovered ray. A separate surface capture placed most flashes on changes of geometric normal within one object. Testing the maximum distance to either tangent plane rejected samples across small bevels. The [diffuse](../ZenRender/Shaders/VoxelGI/screen_probe_gather.glsl) and [specular](../ZenRender/Shaders/VoxelGI/screen_probe_gather_specular.glsl) gathers now share [a spatial test](../ZenRender/Shaders/VoxelGI/screen_probe.glsl) based on the bisector of the normals. It allows for an unknown crease position along the segment between samples. A separation outside the two tangent planes is still subject to the original plane tolerance. Parallel planes get no extra tolerance. Receiver identity, backface rejection and temporal history tests remain in force.
- Mirror coverage already records the alpha-tested triangle and barycentrics. Tracing again with a packed normal sometimes selected a different mesh. The [query shader](../ZenRender/Shaders/VoxelGI/glossy_reflection_query.glsl) consumes the coverage record for the first optical layer. Subsequent layers, secondary rays and paths without a record still traverse the scene. Reusing the record alone did not resolve the near-white flashes on the grille.
- Separating the first hit, specular bounce and diffuse bounce into color channels localized the grille spikes to the diffuse bounce. Its samples covered broad angles but evaluated intercepted highlights at mirror sharpness. Both [ray generation](../ZenRender/Shaders/VoxelGI/glossy_reflection_trace.glsl) and ray queries now filter intercepted radiance over the solid angle implied by the combined cosine and environment sampling density. Open-sky visibility still uses the original sample directions and environment map. The [mirror lighting calculation](../ZenRender/Shaders/VoxelGI/glossy_hit_lighting.glsl) also takes the residual contribution continuously to zero at the existing cache coverage cutoff used by the compact shading pass.

No graph passes, ray samples or image resources were added. The [PG06 fast-turn check](../ZenTest/Playgrounds/PG06_DynamicTemporal/wall_flicker.py) compares five matching pairs around the shadowed doorway below the lantern. It checks individual pixels so a local average cannot hide a flash. The original capture peaked at 119.8 levels in that region. The test flags a change above one third of the display range.

### Motion results

Release ZenApp ran on the RTX 5080 on a private desktop at 1920 × 1080 for both rendering and presentation. The hardware path used threaded RHI, async compute off and 2,097,152 cache cells. The scene, setup, executable, path hashes and frame metadata matched for each comparison. Two revised runs followed each control. These are output checks only.

The measurement script counts pixel pairs. An isolated flash requires a luminance change above 16, a change in contrast to the median of the eight neighbors above 64, and a range below 32 among the neighbors in each image. All values are on the 8-bit display scale. The last two columns include every pixel whose luminance changed by more than 64, regardless of neighborhood.

| Camera | Original isolated | Revised isolated | Original all | Revised all |
| --- | ---: | ---: | ---: | ---: |
| Fast turn | 60 | 5 in both runs | 613 | 171–203 |
| Sideways walk | 84 | 10 in both runs | 706 | 168–171 |
| Fast turn, 6× indirect intensity | 234 | 44–46 | 12,476 | 2,766–2,812 |

The pure turn allows reprojection by the rotational homography. In the tracked ceiling patch at 6× GI the maximum same-pose change fell from 50.57 to 37.15–38.15. The count above 40 fell from 38 to zero. The wall and floor patches remained below 24. Smaller changes remain. The wall peak at 6× rose from 19.78 to 21.92–22.92. These patches exclude the doorway, where the peak at 6× rose from 161.79 to 180.22–180.94 even though the count above 40 fell from 2,213 to 1,298–1,305.

The original opening path also had mixed results. Changes above 8 fell from 7,385–7,395 to 258. Above 24 they rose from 21–22 to 38 and above 40 from 6 to 9. There were none above 64. The seven held-frame differences above 40 versus the prior image were brighter in the new image, on detail at rows 386–393.

The PR run passed policy, 19 unit tests, 12 GPU tests and all 20 temporal checks. The new turn check measured 64.1 at the doorway. The 4K floor test retained the full crossbar shadow. All 206 rebuilt shader modules passed SPIR-V validation. The comparison shows 126/165 visual checks passed and the same 39 failures as the prior 124/163 run. Seven misses are within 10% and 32 are larger. The normal-mapped floor's local error increased from 0.633 to 0.871, then measured 0.656 and 0.645 on repeats. The sunlit transmission view went from 0.305 to 0.527 and measured 0.277 on repeat. The existing PG04 roughness 0.15 tile exceeded its mean FLIP limit by 10.6% in the suite and by less than 10% in both repeats. All thresholds are unchanged for existing checks.

## World cache, reflection coverage and translucent sorting, December 14

The editor capture for the original 1920 × 1080 New Sponza opening view shows 50 live passes and zero culled. This is down from 58 immediately before this change and 65 at the start of refinement. The pass lists include the UI and presentation. The three changes below do not increase the ray count or change the GI quality settings.

| Work | Before | After | What changed |
| --- | ---: | ---: | --- |
| [World radiance cache](../ZenRender/Source/Features/GI/WorldRadianceCache.cpp) | 10 | 7 | Both providers initialize the paths first. Each of the four subsequent passes traces and shades its own segment. Lighting and resolve remain separate. |
| [Glossy reconstruction after gathering](../ZenRender/Source/Features/GI/GlossyReflectionsFeature.cpp) | 6 | 1 | One invocation owns each uncovered pixel, including the coverage test, shading and weighted combination for mirror edges. |
| [Translucent sort](../ZenRender/Source/Features/ForwardDepthSort.cpp) when the order changes | 24 | 12 | Four stable 8-bit radix rounds replace eight 4-bit rounds. The opening hold reuses the order and incurs zero sorting passes. |

**World cache.** The four shading dispatches depend on different vertices. The initial pass publishes cell claims before any segment looks up its neighbors. The last pass still propagates radiance through all three prior segments. Removing the hit handoff saves 16 bytes per active tile in the path buffer, reducing its stride from 64 to 48 bytes. A separate diagnostic stopped extending paths after two or three segments. It counted 47 and 49 isolated changes above 64 in the 6× GI turn, against 44 and 46 with four segments. These results did not support a quality cut.

**Glossy reflections.** [Continuation shading](../ZenRender/Shaders/VoxelGI/glossy_reflection_query.glsl) consumes the same alpha-tested primary and direct intersections as fast shading. It evaluates the material and optical interface again to recover the reflected lobe and transmission. A primary miss keeps the sky written by the trace even when a direct hit still needs shading. Mirrors have no recorded hit at that point and trace their sole primary ray. Subsequent optical layers and reflected rays still traverse the scene. Primary distance is measured from the receiver surface on both shading paths.

In the first reuse trial the turn at (845, 513) changed from a contrast swing of 63 levels to 72 between frames 151 and 197. Sampling the original direction restored 63 while keeping the recorded intersection. Retracing the first segment gave the same result. The [hit record](../ZenRender/Shaders/VoxelGI/glossy_reflection.glsl) now stores the original octahedral sample in two 32-bit components. The direct cone direction is deterministic and can be reconstructed from the receiver. Both shaders evaluate the sampling density before the geometric correction and use the corrected direction for transport. The record stays at 32 bytes. Both final runs measured 63 at this pixel.

The [coverage test](../ZenRender/Shaders/VoxelGI/glossy_reflection_edges.glsl) retains four subpixel samples and the center-ray check. Each group reuses its own first intersection. The separate edge pixel list, hit records, continuation queue, combine pass and overflow dispatch are gone. The single list can hold a full image. Indirect dispatches use two dimensions and the actual shader group size. If the packed list cannot fit, the same shader dispatches over the image. Field traversal retains its own shading code. The [GPU graph test](../ZenTest/RenderCore/GPU/Modules/HybridGIPassListTests.inl) checks both recorded-hit dependencies and the two remaining reset counters.

**Sorting.** The Sponza path had 8,140 translucent triangles. [Scatter](../ZenRender/Shaders/SceneRenderer/transparency_radix_scatter.comp) ranks equal digits with one bit per input position, independent of subgroup width. The additional histogram and offset storage for 32 groups is 62,400 bytes. At the supported maximum of 8,192 groups the two tables require about 16 MiB in total, up from about 1 MiB. The GPU tests compared output with a stable CPU sort through 2,097,152 keys, including repeated and extreme keys.

### Measurements

All ZenApp runs used the Release executable in place on the RTX 5080, Vulkan hardware RT, native screen probes, GPU culling, threaded recording, async compute off and windowed fixed step on a private desktop. Each capture directory retains the executable and input hashes, launch arguments, driver and frame metadata. The motion comparison includes the editor output and full frames. The graph tests and sorting tests passed in all four inline or threaded and async on or off combinations.

The 3840 × 2160 profiles used 64 warm-up frames. Each view has two original runs, isolated changes, two runs with all structural changes and one final run after the sampled-direction correction. The baseline and reduced graph recorded 58 → 50 nodes while held and 84 → 64 during the turn. The latter includes depth-key generation, all sort rounds and `GlossyClamp`. Median ZenApp CPU frame time over moving frames 151–194 was 20.16–20.18 ms before and 20.12–20.14 ms after the structural changes. The final run measured 20.27 ms with a 95th percentile of 20.88 ms. The RDG pool estimate during the turn fell from 1,604,304,576 to 1,430,611,696 bytes. Peak device-local allocation fell from 12,517 to 11,965 MiB. The world cache settled at 262,144 cells before and 2,097,152 after. Capacity responds to memory pressure. These measurements do not establish a whole-frame speedup.

In an isolated world-cache run at the original 262,144 cells, the median sum of world-cache GPU node timestamps during the turn was 0.61 ms versus 0.79 ms in both controls. A separate trial with the same capacity and a separate edge list reduced the median `GlossyBounce` timestamp from 1.54–1.56 ms to 0.73 ms. GPU node intervals can overlap. On the 4K PG04 normal-mapped floor and roughness ladder, the combined query path changed the median sum of glossy node times from 6.76 to 6.88 ms and 8.14 to 8.10 ms respectively. These single comparisons are sensitive to the view and run variation.

The editor prepared 27 startup pipelines, previously 36. The first launch accepted the previous Vulkan cache but needed 83 seconds from cache acceptance to readiness with the changed shaders and validation enabled. The next launch with the saved cache and validation off took 1.3 seconds for that interval. After the sampled-direction change, the validation run took 27.6 seconds and the warm launch took 1.2 seconds. This is a startup observation with different validation settings. No Vulkan validation errors were reported. Two existing RDG warnings remain for initialization coverage during scene capture.

### Motion checks

The paired 1920 × 1080 captures all retained 2,097,152 cache cells. Each count spans the same 24 pairs, with point light 3 at intensity 100. The isolated measure requires a change over 16 in luminance and over 64 in contrast to the eight-neighbor median, with both neighbor ranges under 32. The raw count includes every luminance change over 64. The columns give both runs.

| Camera | Isolated before | Isolated after | Raw before | Raw after |
| --- | ---: | ---: | ---: | ---: |
| Fast turn | 5 / 5 | 7 / 5 | 171 / 203 | 186 / 141 |
| Sideways walk | 10 / 10 | 10 / 11 | 168 / 171 | 159 / 171 |
| Fast turn, 6× GI | 46 / 44 | 42 / 45 | 2,766 / 2,812 | 2,818 / 2,855 |

The hold had zero events over 64. The opening camera also had none during motion, with 10 changes over 40 against 9 before. The frame 150 mean absolute channel difference against the pre-change opening was 0.00132 on the 8-bit scale, with a maximum of 4. The tracked brick wall, floor and ceiling stayed below 40 even in the 6× GI turn. The doorway still exceeded 160. The strongest isolated changes still occur at (907, 587) on the walk and (351, 1045) on the turn in frames 171 and 177. The isolated count rose slightly in the regular turn and walk. At 6× GI the isolated count fell slightly while raw changes rose. The pass reductions do not solve flicker.

The first PR run passed policy, 19 unit tests, 12 GPU tests and all 20 temporal checks. It passed 125 of 165 visual checks versus 126 before. The only difference in pass status was the intermittent PG03 sunlit glass slab. Its FLIP 99th percentile measured 0.3315 against the 0.3000 limit and 0.2625 on repeat. On the previous build it measured 0.2235 in the suite and 0.5449 on repeat.

The final visual run after the sampled-direction correction passed 127 of 165 checks, including all 20 temporal checks and all 11 transmission and media checks. Compared with the previous build, the PG04 roughness 0.15 tile changed from failing to passing. All 38 remaining failures also failed before. Seven missed their limits by 10% or less and 31 by more than 10%. The latter include specular materials, glass, the normal-mapped floor and foliage. The sunlit glass slab passed on this run. All thresholds are unchanged. All 84 changed SPIR-V modules passed validation.

## Reflection coverage during camera motion, December 14

The frame comparison shows the same view on the outward and return paths. The measurements contain the values from both runs of the immediately preceding build and both runs of the revised shaders. All four used the same Release ZenApp executable, setup, scene and camera-path hashes. The camera matrices matched for each pair. Captures used the RTX 5080 on a private desktop at 1920 × 1080, Vulkan hardware RT, threaded RHI, async compute off, 2,097,152 cache cells and light 3 at intensity 100. The opening path used the original lighting.

### Causes and changes

- At (351, 1045) on the turn, frames 171 and 177 had no reusable history. The glossy lattice sampled that exact pixel, giving it a bilinear weight of one. The spatial filter retained only 0.0374 observations per kernel footprint. The two 6× GI rays returned luminance 0.20 and 12.46. In a separate lighting trace the brighter ray reached material 19. The diffuse part was 2.345 of 2.627 before the 6× gain. The paired direct cone contributed zero at the receiver. This was a poorly sampled primary hit. No extra secondary bounce was needed to produce it.
- The [specular gather](../ZenRender/Shaders/VoxelGI/screen_probe_gather_specular.glsl) now uses the observation mass already passed through both spatial filters. For a sparse isotropic glossy footprint the directional probe supplies the missing fraction in proportion to the overlap of the two GGX lobes. A fully supported footprint keeps the original blend. The history of the fine estimate is limited by both spatial support and observation mass. Mirrors and anisotropic lobes keep their dedicated paths.
- At (907, 587) on the walk, frame 171 carried a dim reflection with reprojected mass 0.0065. Frame 177 had neither a probe center in the old kernel nor valid history. Its single ray hit material 11 with luminance 26.57. A compatible adaptive probe was 2.38 spacings away vertically. The new gather integrates the cubic kernel over a cell and projects the actual probe anchor into the current view. It combines compatible outer taps with their weights inside the existing five-by-five tile search. Zero diffuse point support no longer rules out directional coverage. Surface identity and plane tests still apply.
- At (935, 585) on the walk, a single history tap covered only 0.00224 of the footprint after plane weighting. Its mass of 0.00000012 was normalized to the entire reflection. With no current observation, the [reflection history](../ZenRender/Shaders/VoxelGI/screen_probe_reflection_history.glsl) now requires the same quarter-footprint coverage as diffuse reprojection during motion. The stationary retention rule remains intact.

No additional passes, ray samples, image resources or scene-specific rules were added. A diagnostic changing adaptive probe placement left the walk flash intact and was discarded. All eight modified shader modules passed SPIR-V validation. Diagnostic shader builds stayed under the capture directory and were removed from the live shader set after each run.

### Matched poses

Each entry counts events over 24 matched pairs and lists both runs. The isolated and raw metrics are unchanged from the preceding section.

| Camera | Isolated before | Isolated after | Raw before | Raw after |
| --- | ---: | ---: | ---: | ---: |
| Fast turn | 7 / 5 | 1 / 1 | 186 / 141 | 81 / 83 |
| Sideways walk | 10 / 11 | 4 / 3 | 159 / 171 | 67 / 62 |
| Fast turn, 6× GI | 42 / 45 | 33 / 35 | 2,818 / 2,855 | 2,511 / 2,463 |

In the first matched run the walk pixel changed by 11 levels, previously 173. The turn pixel changed by 17 levels, previously 92, and by 32 levels at 6× GI, previously 143. At 6× GI the tracked doorway peak fell from 165–181 to 117–119. The tracked wall, floor and ceiling stayed below 40. The floor peak rose slightly in both runs. The opening camera had 8 events above 40 instead of 10 and none above 64. Its held frame 150 changed by 0.00129 levels per channel on average, with a maximum of 31. Four pixels changed by over 16 in any channel. All held captures had zero frame-to-frame events above 64.

The [PG06 test](../ZenTest/Playgrounds/PG06_DynamicTemporal/wall_flicker.py) now checks the lower-left detail in addition to the doorway on the existing turn. A separate strafe covers the lantern detail that lost all probe support. Both check the maximum per-pixel luminance change over five matched pairs. The new regions have a 64-level limit and the doorway retains its original limit. The previous build measured 82 on the lower-left detail in the suite and 173 at the lantern in the controlled walk.

### Validation and cost

Policy, 19 unit tests and 12 GPU tests passed. The PR visual suite passed 126 of 166 checks. All 21 temporal checks passed. The turn measured 49.8 at the door and 41.0 at the lower-left detail. The walk measured 44.5. The moving wall test measured 5.6 levels of changing-dot contrast versus 27.5 previously. Stationary bright wall drift increased from 2.1 to 3.4 against an 8-level limit.

The comparison lists 40 failed checks. There were 31 misses larger than 10% and nine within 10%. The count of larger misses held steady. The studio glass slab moved below 10% while the studio lantern cap moved above it. The cap had a FLIP 99th percentile of 0.3230 before and 0.3327 after, against 0.3000. Focused repeats measured 0.3235 before and 0.3245 after.

Two previously passing checks missed their limits this time. The sunlit glass slab had a FLIP 99th percentile of 0.3175 versus the 0.3000 limit, then passed with 0.2736. The roughness 0.15 tile had a mean FLIP of 0.0955 versus 0.0950. Two repeats measured 0.0960 and 0.0943. Repeating the same view with the exact preceding shader hashes gave 0.0952 and 0.0915. Both sets straddle the limit. A small accuracy cost on this tile remains possible. No existing thresholds changed.

The 4K comparison uses Release ZenApp with 64 warm-up frames and two runs per build. The captures match on setup, asset, camera, executable, 3840 × 2160 render and framebuffer dimensions, 2,097,152 cells, GPU culling and disabled async compute. The graph held at 50 passes while still and 64 moving. Peak device-local allocation was 12,579,510,432 bytes in all four runs. During frames 151–194 the rough specular gather GPU timestamp median was 2.11–2.12 ms before and 2.09–2.12 ms after. The mixed glossy gather was 0.79–0.83 ms before and 0.78 ms after. Median CPU frame time was 20.27–20.42 ms before and 20.17–20.23 ms after. These measurements do not establish a whole-frame GPU speedup.

### Further motion findings

In the revised 6× GI trace, pixel (1008, 508) retained a reflection of 31.88 from a tap with 87.5% geometric coverage in frame 159. It had no history and measured 0.52 in frame 189. The previous tap's observation mass was only 0.0023. This case passes the footprint test and remains visible on an edge. At (1173, 231), the held rough glossy estimate had 25.4 effective samples and dominated the probe. On return it had one and contributed nothing. At (896, 326) the large change was mainly diffuse. The revised walk still shows a grazing reflection at (1053, 569) and a diffuse change at (854, 548). These traces diagnose separate paths. They do not imply that all visible flicker is resolved.

## Thin surfaces and the first frames of motion, December 14

The frame viewer compares the preceding shaders with the revised build. Details include the held and moving measurements, sample coordinates and results from both runs. The executable, asset, setup and camera hashes matched for each comparison. Release ZenApp ran on the RTX 5080 on a private desktop at native 1920 × 1080, windowed, hardware RT, threaded RHI, async compute off and 2,097,152 world-cache cells. The interior paths use light 3 at intensity 100. The opening path keeps the original lighting.

### What produced the flashes

- Tracing the incoming rays showed multiple bright hits on material 11 at probe 3543. In frame 158, the only contributing probe at (1025, 481) returned specular luminance 33.86. Its geometric normal had a dot product of 0.35 with the receiver. Frame 159 reprojected that value onto (1008, 508). The previous surface covered 87.5% of the footprint, so changing the history coverage threshold alone would miss this case.
- The [surface agreement function](../ZenRender/Shaders/VoxelGI/screen_probe.glsl) now accounts for uncertainty in crease orientation using the length of the chord and the change in normal. Parallel planes retain their previous tolerance. Reflections have a narrower angular weight because a small normal rotation can turn the reflection through twice the angle. Applying the entire correction as a sixteenth power lost every direction at (1051, 614), where the normal dot products were below 0.0005. The final weight keeps the diffuse cosine term and applies the additional falloff in the tangent plane of the bisector. It matches the small-angle response and avoids that underflow. The door-edge patch changed by 84.4 levels in the first trial and 5.1–10.1 in the final captures. The [specular gather](../ZenRender/Shaders/VoxelGI/screen_probe_gather_specular.glsl) uses its own accumulated weight in reflection history. At (1053, 569) on the walk, the incoming tap had weight 0.000000015 but the diffuse pass supplied 0.00926. If the inner footprint represents less than one ray per covered probe batch, the gather now checks the existing outer ring.
- At (1173, 231), one neighboring rough sample covered 26% of the footprint. Its effective count was 24.2 after the hold and one on return. Scaling all weights leaves effective sample count unchanged. [Rough reflection reconstruction](../ZenRender/Shaders/VoxelGI/screen_probe_reflection_history.glsl) now counts only the fraction represented at this receiver and bounds the replacement fraction by coverage. The reprojected footprint also has to pass the existing quarter-area test when a current observation exists. A trial showed why this matters. At (1156, 283) only 9.5% of the old footprint survived but it overwhelmed a current weight of 0.0000664.
- At (854, 548) and (859, 564), a single adaptive probe supplied most of the diffuse lighting. On its second visit two grazing rays reached a brightly lit floor. [Cold probes](../ZenRender/Shaders/VoxelGI/screen_probe_sampling.glsl) now index their initial sequence by observation age. A new visit to an identical anchor starts at the same phase. Relocated anchors can still have a different scramble. Learned proposals keep advancing with the global frame, and single-frame integration retains its configured phase.

These changes use the existing passes, ray budgets, buffers and dispatches. The [PG06 lantern test](../ZenTest/Playgrounds/PG06_DynamicTemporal/wall_flicker.py) now also captures frames 150 and 198 on both paths and the 156/192 and 159/189 pairs on the turn. It measures the rough surface, silhouette, grazing reflection door edge and diffuse detail in addition to the original regions. No existing thresholds changed.

### Camera checks

Each cell gives two runs over 24 matched poses with identical projection matrices. Isolated events use the same eight-neighbor contrast test as the previous section. Raw events count every luminance change above 64 levels on the 8-bit output.

| Camera | Isolated before | Isolated after | Raw before | Raw after |
| --- | ---: | ---: | ---: | ---: |
| Fast turn | 1 / 1 | 0 / 0 | 81 / 83 | 24 / 29 |
| Sideways walk | 4 / 3 | 1 / 0 | 67 / 62 | 11 / 11 |
| Fast turn, 6× GI | 33 / 35 | 11 / 10 | 2,511 / 2,463 | 1,109 / 973 |

In the first run the change at (1008, 508) fell from 156.5 to 12.8 levels. The rough reflection at (1173, 231) fell from 106.8 to 1.1, the grazing reflection at (1053, 569) from 99.9 to 3.4 and the diffuse detail at (854, 548) from 79.4 to 1.0. At 6× GI the change at (896, 326) fell from 109.8 to 11.8. The matched brick wall, floor and ceiling peaks remained below 25 in both boosted runs.

The original opening camera had two changes above 40, previously eight, and none above 64. Held frame 150 changed by 0.00374 levels per channel on average. Six pixels on row 387 changed by over 64 in a channel, with a maximum of 87. In the original interior lighting the old change at (1278, 402) did not reproduce in frames 137–138 on either build.

### Remaining changes in the captures

The walk crossed the isolated threshold once at (1027, 590) in the first final run. The grazing reflection at (1047, 585) still changed by about 80 levels. The normal turn had no isolated events above the threshold but the peak change on a high-contrast edge exceeded 100 in both runs. At 6× GI the tracked doorway peak fell from 117–119 to 85–87. The diagnostic trace at (1328, 260) found no current diffuse sample on either visit. Only the return had reprojected lighting. The same pattern appeared at (974, 387) in the opening view.

In one intermediate held turn, (1424, 342) moved from 58 to 1. The preceding build displayed the same two values on the held and return views. The traced surface had zero roughness, outside the rough-sample blend. The jump did not reproduce with diagnostics enabled or in either final hold. It is unconfirmed whether the mirror path is stable. The largest adjacent-frame changes during frames 127–150 in the two final runs were 2.1 and 3.1 on the turn, 5.2 and 10.6 on the walk, and 3.7 and 14.2 on the boosted turn.

The final walk trace separates two remaining issues. At (1027, 590) the new estimates of reflected luminance were 0.0420 and 0.0425. Reprojection changed the first to 2.73. At (1047, 585) the estimates already differed at the probe, 1.31 and 0.073. The final turn trace confirmed stable current reflection estimates of 0.058 and 0.061 at (844, 661), but the first frame acquired a history value of 3.29. The boosted trace shows the opposite problem at (958, 593). A dark history replaced a bright current observation. Both signs of the error matter for an energy-preserving fix.

### Validation and cost

All 13 changed modules passed SPIR-V validation. Policy checks, 19 unit tests and 12 GPU tests passed. The full PR visual run passed 126 of 166 checks, including 20 of 21 temporal checks and every New Sponza check. The turn measured 18.8 on the rough reflection, 4.9 at the door edge and 49.6 on the silhouette. The walk measured 43.4 for the grazing reflection and 17.7 for the diffuse patch. The comparison shows 39 persistent failures, one new failure on the stationary material wall and one new pass on the roughness 0.15 tile. Seven failures were within 10% of a limit and 33 were outside it, up from 31.

The stationary material-wall check failed on the nonuniformly scaled slab in frames 7–8. Its worst 6 × 6 patch changed by 2.59 levels against a limit of 2. All six focused checks passed on repeat. The previous shader hashes measured 1.33, 1.24 and 0.96. The revised shaders measured 1.69, 1.90 and 1.44. The miss did not repeat, but the higher drift did.

Two existing transmission failures exceeded 10% in this run. On the studio beer glass slab, mean FLIP rose from 0.0971 to 0.1051 against 0.0950. A focused control and final repeat measured 0.0980 and 0.1038. This is a small repeatable accuracy loss. The sunlit slab's FLIP 99th percentile moved from 0.3175 to 0.3368 against 0.3000, but the focused control and repeat measured 0.4297 and 0.3217. The direction did not repeat.

The isolated shader comparisons used the revised build with one set of previous shader binaries at a time. Restoring the old probe proposal gave a studio mean FLIP of 0.0980. Restoring only diffuse gathering gave 0.1011. Restoring only the specular gather shaders gave 0.0942 and both slab checks passed on that run. A separate trial starting cold sampling at index zero still measured 0.1027 on the studio slab. These single trials narrow the investigation but do not identify one cause. The production build retains the motion corrections.

The 4K measurements used two runs per version, 64 warm-up frames and matched Release ZenApp, asset, setup, camera, framebuffer and render resolution of 3840 × 2160. The graph kept 50 passes at rest and 64 in motion. Peak device-local allocation stayed at 12,579,510,432 bytes. During frames 151–194, median rough specular gather GPU timestamps changed from 2.09–2.12 ms to 2.17–2.35 ms, mixed glossy gather from 0.78 ms to 0.85–0.99 ms and uncovered shading from 1.08 ms to 1.17–1.42 ms. Median CPU frame time changed from 20.17–20.23 ms to 20.18–20.75 ms. The GPU intervals may overlap. These data show additional cost in the reflection passes.

## Reflection confidence on moving surfaces, December 14

The camera comparison shows both visits to each receiver, with trial records and per-pixel results. Each interior path used two runs of Release ZenApp on the RTX 5080 on a private desktop. The before and after executable, setup, scene and camera hashes matched for each path. The framebuffer and render extent were 1920 × 1080, windowed, hardware RT, threaded RHI, async compute off. Light 3 was at intensity 100 in the interior. Raw events exceed 64 levels of 8-bit luminance across 24 matched pose pairs. The isolated count uses the eight-neighbor contrast test above.

| Camera | Raw before | Raw after | Isolated before | Isolated after |
| --- | ---: | ---: | ---: | ---: |
| Fast turn | 24 / 29 | 6 / 6 | 0 / 0 | 0 / 0 |
| Sideways walk | 11 / 11 | 4 / 4 | 1 / 0 | 0 / 0 |
| Fast turn, 6× GI | 1,109 / 973 | 811 / 737 | 11 / 10 | 6 / 7 |

The [PG06 test](../ZenTest/Playgrounds/PG06_DynamicTemporal/wall_flicker.py) now measures four additional regions using the existing 64-level limit. In the two camera runs, the walk peak at frame 153 fell from 70.4–70.5 to 24.3–25.0. At frame 167 the bright history region fell from 99.4–105.5 to 28.8–31.1. At frame 162 the dark history region fell from 93.3–95.3 to 37.5–40.6 and the adjacent edge from 80.2–86.7 to 45.4–46.4. The opening view with original lighting retained two events above 40 and none above 64. Its held image differed from the control by at most two levels per channel and 0.0011 on average.

### Why retain the existing windows

Two probe buffers hold the current and previous data. The previous estimate already includes earlier samples. These runs used a 32-frame window for probe integration. The diffuse pixel filter can accumulate 10 observations in motion and 20 at rest. The separate glossy estimator allows 12 with parallax and 64 at a fixed viewing direction, including rotation about the eye. These overlapping averages have no single expiry frame.

- Cutting the probe window to eight raised mean adjacent-frame change on the held turn from 0.0053 to 0.0330 and left 25 raw events in motion. The final shader measured 0.00527 and 0.00524 at rest. One-frame mode also switches to fixed quadrature and nearly doubled mean walk error from 0.717 to 1.435.
- Halving the stationary glossy limit to 32 left 24 raw events on the turn and 1,088 at 6× GI. Disabling both moving pixel histories while keeping probe integration increased the latter count to 2,236. Each alternative was measured once.

### Correcting the weighting

At (1027, 590) the walk trace showed fresh reflection estimates of 0.0420 and 0.0425. Only 41% of the old footprint survived at frame 153, yet its weight of 0.109 outweighed the current 0.000000544 by about 200,000 to one. The turn trace showed a dark history replacing a bright observation at (958, 593).

- [Reflection history](../ZenRender/Shaders/VoxelGI/screen_probe_reflection_history.glsl) now bounds reprojected mass and scales its radiance by the same fraction. Repeated observations of mass m with retention t contribute at most m × t / (1 − t) from earlier frames. The estimate of t accounts for surviving area, the existing decay and independent reprojection, and the fraction of a full observation represented over the window. Below one ray of support the bound blends in a window of observations weighted by ray coverage. A diagnostic build showed why. At (649, 887) one dominant probe supplied luminance 0.23 outbound and 2.39 on return. At (742, 1074) the only probe supplied 1.62 and 0.117. Discarding nearly all history exposed the noise in both cases. A true miss retains the existing policy.
- During reprojection the [specular gather](../ZenRender/Shaders/VoxelGI/screen_probe_gather_specular.glsl) checks the existing outer ring if the inner estimate represents less than one ray over the whole window. At (952, 582) the diffuse footprint shrank from 0.000883 to 0.00000268. A single directional tap of weight 0.000000232 passed the old relative test, skipping the outer ring on only one visit. The incoming luminance changed from 0.104 to 7.47. The revised search can increase lookups. It adds no rays, passes, textures or dispatches.
- Diffuse accumulation stays unchanged. On the walk, the same single diffuse probe at (1149, 594) returned 0.394 and 0.0155. Its weight rounded to zero in FP16 on both visits. Prioritizing this observation over history exposed a new 67-level jump.
- The rough path resolves incident radiance before subtracting escaped sky once. Previously it subtracted the sky, added it back for reprojection, then subtracted it again. The mixed glossy path still processes separate estimates.

### Remaining changes

The full-frame comparison uses run A of the original shaders as its reference. On the turn and walk at standard GI intensity there were no cases where a change below 32 became a change above 64 on either new run. In the boosted turn, some changes still increased. At (649, 887) the two original changes were 9 and 11 levels, the first correction gave 70 in both runs and the final version gave 35 and 36. At (742, 1074) the corresponding values were 29 and 29, then 69 and 67, then 37 and 34. At (973, 562) a change of 23–27 became 62–67. These are regressions despite the lower totals.

At 6× GI the tracked brick wall and floor stayed under 14 and 6 respectively. The ceiling peaked at 25.5–26.5 compared with 24.7–24.8 before. The doorway peak remained around 87. The missing-coverage case at (1328, 260) and the variable probe at (1047, 585) remain. The held turn's worst adjacent-frame change rose from 2.1–3.1 to 14.6–16.5 at (1443, 285). One intermediate run reproduced a 57-level jump at the previously identified mirror pixel (1424, 342). The motion weighting is inactive in a stationary view. The source of the mirror variation remains unresolved.

### Cost and validation

The 4K measurements use the matched 3840 × 2160 Release ZenApp path with 64 warm-up frames and 2,097,152 cache cells. Pass counts remained 50 at rest and 64 during motion. Peak device-local allocation stayed at 12,579,510,432 bytes. Across two runs, median GPU time for the held rough pass was 1.96 ms before, 2.09 ms for the first correction, 1.96 ms after removing the redundant sky calculation and 1.96 ms in the final build. During frames 151–194, the rough gather measured 2.17–2.35 ms before and 2.17 ms after, mixed glossy gather 0.85–0.99 ms before and 0.85–0.86 ms after, and uncovered shading 1.17–1.42 ms before and 1.18–1.19 ms after. Median moving CPU frame times were 20.18–20.75 ms before and 20.62–20.63 ms after. These ranges do not demonstrate a whole-frame speedup.

All eight changed modules passed SPIR-V validation. Policy checks, 19 unit tests and 12 GPU tests passed. The PR visual suite passed 128 of 166 checks including all 21 temporal checks. The added PG06 regions measured 28.8 for bright history, 41.4 on the neighboring edge, 37.5 for dark history and 24.1 on the walk. The comparison shows no new failures. Eight existing failures were within 10% and 30 exceeded a limit by more than 10%. The sunlit beer glass and the stationary material wall passed this run. Both have varied between runs.

## 14 December 2026 · Probe coverage, silhouettes and mirror lighting

The matched camera comparison uses the two previous `hmShip` runs and two Release captures with the revised shaders. The RTX 5080 ran ZenApp with hardware RT enabled and async compute disabled on a private desktop. The interior runs set light 3 to 100. Each 1920 × 1080 path uses 128 warm-up frames, a held camera through frame 150 and a return from frame 174. Counts measure changes in 8-bit display luminance above 64 over 24 pairs with identical projection and view matrices. A pixel can contribute more than once. An isolated event requires a luminance change above 16, a change in contrast to the eight neighbors’ median above 64 and a neighbor range below 32 on both visits.

### What the traces showed

- **Cold probes.** In the proposal trace, a probe inherited a fraction of a frame and skipped its first quadrature on one visit. A retained position could then jump directly to the age of a much older chain. [Proposal scheduling](../ZenRender/Shaders/VoxelGI/screen_probe_proposal.glsl) now advances the stored sequence at a retained position. A relocated probe still uses retained energy for its ray budget. If it is still cold, it starts the sequence at its new world anchor. The existing proposal word stores whole observations. History settings and the maximum batch count are unchanged.
- **Missing coverage.** [Adaptive placement](../ZenRender/Shaders/VoxelGI/screen_probe_place.comp) now checks whether any base in the existing stencil can contribute through the diffuse gather. It spends the existing slot on a receiver with no such support before refining an already lit crease. Prioritizing every strict plane mismatch instead caused 40 large changes on the turn. At (1328, 260), the first trace showed zero current diffuse mass on both visits. The placement trial trace showed 0.019 on both. The first ranking change lost an important contact on the lantern when two candidates were both uncovered. In the placement trace, tile 1632 chose (1153, 209) on the larger patch over (1157, 223) on the crease. This left pixel (1174, 230) with a directional weight of only 0.000000245. Its region failed PG06 at 66.9 levels. The final rule preserves the area and contact score within each coverage group.
- **Partial history.** At (879, 607), the current diffuse values were 0.109 and 0.108. The return frame inherited 2.41 from a partial footprint. A single reflection tap supplied 6.55 against a fresh 0.11. [Diffuse history](../ZenRender/Shaders/VoxelGI/screen_probe_history.glsl) bounds the old mass of a partial footprint by what the observations can sustain. A true absence of current coverage, identified separately from weight rounding to zero, needs a complete footprint for moving reprojection. At (974, 387) on the opening camera this prevents a single tap of mass 0.0000018 from lighting an unsupported pixel. Both visits remain unlit there. [Reflection history](../ZenRender/Shaders/VoxelGI/screen_probe_reflection_history.glsl) gives sub-ray estimates extra support only when all four bilinear taps are valid.
- **Direct reflections.** At (1690, 762), the direct cone gave about 8.2 on both visits. The stochastic blend reduced its contribution to 6.87 after the hold and 0.188 on return. [Specular reconstruction](../ZenRender/Shaders/VoxelGI/screen_probe_gather_specular.glsl) now applies the material transition to the direct cone independently of history loss. Mirror refinement uses the reflected hit distance spread, hit or miss state and surface guides. Estimated luminance no longer switches a stationary pixel between edge tracing and interpolation.
- **Secondary mirror lighting.** The fixed camera trace at (1443, 285) kept the same position and cache slot 122429. Its direct record changed from 11.05 to 16.58. That one cache entry controlled the entire secondary sample. A trial evaluating visibility at the exact endpoint returned nearly 80,000 near the lamp. One point was unrepresentative of the broad angular stratum. Even with the projected area correction this variant created ten pixels above 128 on the grille where neither earlier run had any. The [final endpoint](../ZenRender/Shaders/VoxelGI/ray_hit_lighting.glsl) filters the direct and indirect records over the [same surface footprint](../ZenRender/Shaders/VoxelGI/world_cache.glsl), fills missing support from the parent and normalizes both with the same accumulated weight. Keeping the records separate preserves the local specular estimator.
- **Independent rough observations.** The variance estimate previously used a shorter window than the radiance estimate. [Temporal accumulation](../ZenRender/Shaders/VoxelGI/glossy_reflection_temporal.glsl) now measures both over the actual observation age for sparse rough receivers, retaining the original distance filter. Beyond one probe batch, the independent share grows as (effective count − batch size) / effective count. Doubling the batch no longer replaces the entire probe estimate.

### Results and limits

| View | All before | All after | Isolated before | Isolated after | Mean before | Mean after | Held peak before | Held peak after |
|---|---:|---:|---:|---:|---:|---:|---:|---:|
| Turn | 6 / 6 | 0 / 0 | 0 / 0 | 0 / 0 | 1.076 / 1.076 | 1.054 / 1.05 | 16.6 / 14.6 | 1.9 / 2.0 |
| Walk | 4 / 4 | 1 / 0 | 0 / 0 | 0 / 0 | 0.714 / 0.707 | 0.681 / 0.679 | 7.1 / 8.6 | 2.2 / 1.9 |
| Turn at 6× GI | 811 / 737 | 247 / 229 | 6 / 7 | 5 / 10 | 1.925 / 1.921 | 1.871 / 1.869 | 7.2 / 8.1 | 8.8 / 3.0 |

The means cover every pixel and all 24 pairs. Held peaks are the largest changes between successive frames 127–150. The trial results include rejected shaders. The per-pixel comparison lists both improvements and regressions against run A.

- In the normal turn at (1690, 762), changes fell from 99.4 / 100.4 to 2.0 / 2.0. At (879, 607) they fell from 100.4 / 78.0 to 2.9 / 5.4. On the walk, (1915, 317) went from 82.1 / 81.9 to 0.2 / 0.7 and (1047, 585) from 81.8 / 77.9 to 46.4 / 45.5.
- At 6× GI the change at (1328, 260) fell from 121.2 / 119.6 to 10.7 / 10.5. Changes at (649, 887), (742, 1074) and (973, 562) now measure 30.0 / 29.1, 1.9 / 1.9 and 8.2 / 9.6.
- The grille measurements cover x = 1360–1479 and y = 255–488. In the held normal turn the patch peak was 94–95 before, 252 with the rejected exact endpoint and 94 in both final runs. The largest adjacent-frame jump at (1443, 285) fell from 16.6 / 14.6 to 1.9 / 0.0. At 6× GI it reached 2.1 / 0.0. Pixel (1424, 342) stayed constant in these intervals.
- On the opening camera the number of changes over 40 fell from two to zero. Both builds had zero over 64. The held image comparison at frame 150 measured a mean absolute RGB difference of 0.0021 display levels. Five pixels changed by more than 64 in at least one channel. The corresponding normal interior turn figures were 0.130 and one pixel.
- A lower total does not eliminate isolated regressions. The 6× GI runs had 5 and 10 isolated events compared with 6 and 7 before. At (749, 740) a change of 51.0 / 51.3 became 77.6 / 85.4. The probe trace shows very different current light at the same surface, with a single probe supplying most of the weight. At (1433, 1066) a change of 23 in the first old run became 98 / 97. At (1124, 544) it went from 7 to 102 / 103. Across the frame 102 / 97 boosted changes went from below 32 to above 64. No such transitions occurred on the normal turn or walk. The lantern highlight at (1174, 230) changed by 1.2 / 2.1. It now changes by 5.1 / 2.1. The walk still had one 66-level change at (927, 511) in run A.

### Cost and validation

The matched 4K Release runs used ZenApp on the same RTX 5080, 3840 × 2160 render and framebuffer, 64 warm-up frames and 2,097,152 world-cache cells. The graph kept 50 passes at rest and 64 in motion. Peak device-local allocation remained 12,579,510,432 bytes. The changes add no ray loops, passes or persistent buffers. The filtered secondary lookup reads additional cache records.

| Median time | Previous two runs | Revised two runs |
|---|---:|---:|
| Held GlossyUncovered, GPU | 1.136 / 1.137 ms | 1.556 / 1.557 ms |
| Moving GlossyUncovered, GPU | 1.180 / 1.187 ms | 1.434 / 1.502 ms |
| Moving rough gather, GPU | 2.166 / 2.166 ms | 2.224 / 2.223 ms |
| Moving frame, CPU | 20.62 / 20.63 ms | 21.55 / 21.98 ms |

CPU frame time includes waits. The GPU rows use per-pass timestamps. They do not isolate every cause of the CPU frame time increase.

The [PG06 motion checks](../ZenTest/Playgrounds/PG06_DynamicTemporal/wall_flicker.py) revisit four additional regions using the existing 64-level limit. The turn measured 7.1 at the direct reflection and 25.9 at the partial history. The previously failing rough reflection measured 17.7. The walk measured 37.6 at the cold probe and 46.4 at the lantern rim.

All 30 changed shader modules compiled and passed SPIR-V validation. The final PR run passed policy, 19 unit tests, 12 GPU tests and all 21 temporal checks. The overall visual suite failed at 126/166 compared with 128/166 before. The comparison shows 38 shared failures and two additional misses. Nine of the 40 misses were within 10% of their thresholds. All limits are unchanged.

- PG04 studio roughness tile r15 measured 0.1009 mean FLIP against a limit of 0.0950. The focused rerun passed this check at 0.0934.
- PG03 sunlit closed beer glass measured 0.3707 p99 FLIP against a limit of 0.3000 and repeated at 0.3407. In six interleaved controls, the exact original shaders scored 0.2797 and 0.3420, the prior placement ranking scored 0.2888 and 0.2881, and the final shaders scored 0.2853 and 0.2872. The original shaders can fail this check too. The source of the variation and the effect of the changes on its frequency remain unresolved.

## GI pass responsibilities, 2026-12-14

The reference is the accepted New Sponza build at ZenEngine `aa8359e0`, ZenRender `2b44b2f` and ZenTest `2800e8a`. This review covers the screen-probe graph with the hardware and field providers. Per-pixel GI and pixel gather are separate routes. The graph test exercises those routes too.

### From observations to scene lighting

| Stage | Inputs, outputs and reason for keeping it |
|---|---|
| [World cache](../ZenRender/Source/Features/GI/WorldRadianceCache.cpp) | `WorldCacheLighting` builds the light sampling data. `WorldCacheStart` publishes claimed cells and starts paths. The first three `WorldCacheShade` calls advance paths and write different segment planes. The last consumes them. `WorldCacheResolve` updates cells for secondary lighting. Dropping a repeated name would shorten the light path. |
| [Probe placement and sampling](../ZenRender/Source/Features/GI/ScreenProbeFeature.cpp) | `ScreenProbeResetArgs` clears the counters that this configuration appends to. `ScreenProbePlacement` and `ScreenProbeAdaptive` select base and additional receivers. `ScreenProbeProposal` builds the sampling distribution and work list. Hardware splits `ScreenProbeTraceHits`, `ScreenProbeShadeHits` and `ScreenProbeShadeMiss` by intersection work and lighting. The field provider uses `ScreenProbeTrace`. |
| [Probe integration](../ZenRender/Shaders/VoxelGI/screen_probe_integrate.glsl) and [diffuse filtering](../ZenRender/Shaders/VoxelGI/screen_probe_filter.glsl) | `ScreenProbeTemporal` integrates active observations and owns probe history. With spatial filtering, `ScreenProbeSpatialHorizontal` and `ScreenProbeSpatialVertical` filter separate axes. The vertical stage finishes the normal response, noise and age. `ScreenProbeSpread` redistributes clipped energy to supported neighbors. Without spatial taps there is no such contribution. `ScreenProbeResolve` uses the first shader to finish coefficients directly, skipping the second axis, spread, their scratch buffers and counter reset. |
| Source visibility and rough reflections | For a compact environment source, `ScreenProbeSourceSetup` updates the source table when necessary. `ScreenProbeSourcesCoarse` and `ScreenProbeSources` resolve coarse visibility and refine disagreement for pixel lighting. `ScreenProbePrefilter` updates the directional atlas. `ScreenProbeSpecularSpatial` builds the roughness levels the gather needs even with neighbor filtering off. |
| [Glossy sampling](../ZenRender/Source/Features/GI/GlossyReflectionsFeature.cpp) | Hardware `GlossyResetArgs` initializes shade and continuation counters. `GlossyTraceHits`, `GlossyShadeHits` and `GlossyBounce` collectively produce radiance, hit distances and direct light. Continuation consumes recorded hits. The field provider uses `GlossyTrace`. These stages have no history inputs. |
| [Glossy history](../ZenRender/Shaders/VoxelGI/glossy_reflection_temporal.glsl) | `GlossyTemporal` owns reprojection, surface and disocclusion rejection, support, fast and slow estimates, moments, and the active tile mask. Reset or rejected history starts at one observation. A missing sparse observation can carry a guide with zero mass. Disabling temporal accumulation still requires constructing this frame's signal and guides. |
| [Glossy correction](../ZenRender/Shaders/VoxelGI/glossy_reflection_clamp.comp) | `GlossyClamp` bounds lag for changed lighting, surfaces or outgoing directions when previous history is eligible. It needs the finished 3×3 fast neighborhood across workgroups. Each invocation reads only immutable neighbor guides and fast radiance and owns its slow estimate and age. It also rejects isolated bright observations on young histories, even when the camera is held. After 12 unchanged submitted frames, the whole pass can be skipped. |
| [Glossy reconstruction](../ZenRender/Shaders/VoxelGI/glossy_reflection_filter_common.glsl) | The former `GlossyHistoryFix` was a horizontal filter. `GlossyFilterHorizontal` separates the sky residual and direct term, then filters along X. Its emitted rows cover the vertical halo. `GlossyFilterVertical` consumes only those rows and completely defines the output, including empty tiles. With spatial filtering off, `GlossyResolve` writes the final signal directly. The first dispatch resets the uncovered list in both cases. |
| [Full-resolution gather](../ZenRender/Source/Features/GI/ScreenProbeGatherFeature.cpp) | `ScreenProbeGather` reconstructs diffuse sky, bounce and noise. `ScreenProbeHistory` validates pixel history and composes the source term when temporal processing is enabled. With tile lists, `ScreenProbeGatherSpecularRough` and `ScreenProbeGatherSpecularGlossy` visit complementary tiles. Otherwise `ScreenProbeGatherSpecular` handles the full view. Pixel reflection history accounts for support already reprojected on the coarse grid. `GlossyUncovered` completes missing coverage and marked mirror edges before lighting. |

The initialization passes clear histories when required by allocation. A cache hit on a held view does not remove the need to advance stochastic measurements. Light edits and environment rotations invalidate different tables. The [GPU graph test](../ZenTest/RenderCore/GPU/Modules/HybridGIPassListTests.inl) checks the two edits separately and checks the following steady frame.

### What changes in the graph

- Keep the existing `GlossyClamp` schedule on the default preset. A perspective turn about the eye preserves the outgoing direction at a fixed surface but can expose new receivers. A translation or an orthographic direction change can also require lag correction. The CPU and shaders now share the direction decision and the 12-frame horizon. The hold count travels with the submitted history side, so a declined graph cannot advance it.
- Without spatial filtering, two diffuse stages and one glossy stage disappear. The resolve names label existing first-axis shaders. These changes add no shader programs, dispatches, rays or persistent GPU allocations. The unused monolithic glossy filter and its pass parameter are gone.
- The horizontal glossy buffer and clipped probe coefficients only promise the elements actually produced. The old in-place clamp loaded whole neighboring structs in SPIR-V, including fields owned by other invocations. The revised module has zero whole-history loads. Only temporal integration samples the previous glossy history. The read-only descriptor fallback for absent source lights remains valid.

### Quality checks and rejected changes

The matched 1920 × 1080 New Sponza captures use Release ZenApp on the RTX 5080, hardware RT, 2,097,152 world-cache cells, threaded recording, windowed with async compute off. The setup and path hashes, camera matrices and sampling phases match the reference for all 72 frames of each path. The opening run used Vulkan validation. For each of 24 pairs, compare frame `f` with `348 − f`, for `f` from 150 through 173. Count pixel-pair observations whose absolute luminance change exceeds 64 display levels. A location can contribute in multiple pairs.

| Camera | Previous counts | Revised count | Mean absolute luminance change | Largest adjacent change during hold, frames 127–150 |
|---|---:|---:|---:|---:|
| Opening | 0 | 0 | 0.008 | 1.00 |
| Interior turn | 0 / 0 | 0 | 1.044 | 1.72 |
| Interior walk | 1 / 0 | 0 | 0.677 | 6.70 |
| Turn at 6× GI | 247 / 229 | 222 | 1.875 | 9.48 |

The opening at frame 150 changed by 0.0012 RGB levels on average. On the iron door at frame 161, the peak luminance in x = 1395–1576, y = 882–1003 remained 204.4. The walk's held peak rose from 2.2 / 1.9 to 6.7 and the boosted turn's from 8.8 / 3.0 to 9.5. The counts vary across runs.

In the boosted turn comparison, 185 pixel-pair observations exceeded 64 in all three runs. Thirteen exceeded it only in the revised run. None of those thirteen were below 32 in both reference runs. The largest event was at (1124, 544) on frames 161 and 187 in all three runs, measuring 102.3 / 103.2 before and 105.6 after. The remaining flash survives the pass changes.

The temporal-only control uses the boosted video path and seven return pairs from frames 158–164 and 184–190. ZenApp's optimal preset overrode the initial setup-only attempts, which are excluded. All comparisons below use explicit `--gi-denoiser` overrides and recorded `giSpatialFilter=false`.

- Temporal-only baseline measured 3,011 changes. Removing the isolated-sample limit measured 3,345 and 3,330. Retaining it for young temporal-only history measured 2,916 and 3,125. The door crop measured 279 originally, 319 / 309 without the limit and 285 / 291 after restoring it. The temporal-only path kept that behavior through the remaining changes.
- With both temporal and spatial denoising off, the counts were 110,356 before and 110,777 after. This path is intrinsically noisy. Its purpose here is to check the two direct resolves.

A second control exposed a dependency in spatially filtered views with parallax. The moving brick wall at 960 × 540 changed from 1.93 to 2.14 at the worst 99th percentile over 23 matched pairs. The limit is 2.00. A focused rerun repeated the miss. Reinstating the existing isolated-sample limit on the moving path measured 1.93 in replay A and replay B. Peak 6 × 6 patch changes fell from 5.22 / 5.29 to 2.04 / 1.50. The final clamp module matches the tested shader byte for byte.

Skipping the clamp during initial accumulation also hurt the PG04 studio roughness ladder. On `sphere_r40`, the accepted build measured 0.0960 mean FLIP and 0.2828 p99. Skipping the young-history check measured 0.1042 / 0.1059 mean and 0.3073 / 0.3043 p99 in trial A and trial B. Restoring the original schedule recovered 0.0955 / 0.0969 mean and 0.2820 / 0.2881 p99 in run A and run B. The 0.0950 mean limit still fails. Removing this heuristic requires a solution for high-variance samples in young histories as well as in motion.

The editor comparison uses the frame-150 opening camera at 1920 × 1080. The captured graph retains 50 passes, 34 in GI. This is the same count as the accepted build. It already skipped the clamp after settling. The pass savings apply to other states. The final editor capture with Vulkan validation showed the same ordered passes after three label changes. The mean absolute RGB difference was 0.0045 display levels. Ten pixels changed by more than 64 in at least one channel.

### Final validation

All 35 changed shader modules passed SPIR-V validation. The pass-list test passed all four inline/threaded and async-compute combinations, including hardware and field GI, cold and mature histories, edited lights, rotated environments and the direct resolve dependencies. ZenApp and ZenEditor ran on the RTX 5080 on a private Windows desktop.

The PR run passed policy, 19 unit tests and 12 GPU tests. The visual suite passed 126/166, including 21/21 temporal checks. The moving brick wall measured 1.93 against 2.00. The same 40 checks failed as on the accepted build. No thresholds changed.

The per-check comparison shows 33 misses beyond the 10% margin, up from 31. Studio closed glass rose from 0.1001 to 0.1078 mean FLIP against 0.0950. Studio lantern cap rose from 0.3296 to 0.3324 p99 against 0.3000. The roughness ladder returned to 0.0961 mean on `sphere_r40`. Sunlit closed glass varied from 0.3707 p99 on the reference to 0.5195 in this run, then 0.2713 and 0.4579 on focused repeats. Studio glass measured 0.1037 and 0.1029 on those repeats. The glass variation remains unresolved.

## New Sponza lamp transmission, 2026-12-14

The entrance fixture is a confirmed source of variance. The original `lamp_glass_01` is a double-sided gray dielectric with roughness 0.39 and no transmission. The engine already excludes the emissive bulb from shadow casting. The [global and per-light shade switches](../ZenEditor/ImGui/Source/Panels/RenderSettingsPanel.cpp#L260) exclude enclosure geometry from ray visibility when switched off. Neither switch authors glass.

For imported point light 3, a geometric check cast 524,288 equal-solid-angle directions from the glTF light through the entrance fixture alone. Metal intercepts 47.43% of directions, panes alone intercept 49.23% and 3.34% miss both, all below the bulb. Halving both grid dimensions measured 3.35% open. This describes geometric openings before Fresnel and tint. With opaque panes the lamp creates a small, intensely lit patch on the floor. Moving GI samples can pick up or miss that patch. Direct-only rendering had no entrance changes over 64, while bypassing just that shade at similar image brightness cut the count to seven. These controls identify a lighting input that amplifies GI variance. They do not establish which estimator produces every remaining flash.

### Rebuild the corrected asset

Keep the original package as the opaque control. The [authoring tool](../Tools/prepare_transmissive_gltf.py) requires an explicit, unique nonmetallic material and a new destination. The derivative preserves color, roughness, coverage, other materials and geometry. It adds only `KHR_materials_transmission` with factor 1 to all uses of the selected material and points back to the original buffers and images. The tool reproduced the tested glTF byte for byte.

```powershell
$derived = 'Cache/SceneAssets/NewSponza_Transmissive/NewSponza_Transmissive.gltf'
build/venv/Scripts/python.exe Tools/prepare_transmissive_gltf.py ../main_sponza/NewSponza_Main_glTF_003.gltf $derived --material lamp_glass_01
build/x64-windows-msvc-release/bin/zenassetc.exe cook $derived --output Cache/SceneAssets --profile reference --layout directory --workers 4
```

Open the generated reference package under `Cache/SceneAssets/NewSponza_Transmissive/` in ZenEditor. Keep **Enable lamp shades in GI**, **Include lamp shade in GI** and **Casts shadows (GI path)** enabled. The local ZenApp setups `Entrance.zenrender`, `Stairs.zenrender` and `Scroll.zenrender` use 6× indirect intensity and 0.09 normalized intensity for light 3, about 118 cd in this scene. The test package passed `zenassetc validate`. The Vulkan validation replay reported no validation errors. No changes to passes, renderer defaults, source assets or test thresholds.

### Motion checks with the lamp lit

Release ZenApp ran on the RTX 5080 at native 1920 × 1080 with hardware screen probes, threaded recording, async compute off and fixed steps. Each count is a pixel observation with an absolute Rec. 709 display-luma change above 64 out of 255 at the same pose. A pixel can contribute in more than one pair. The entrance run compares frames 150–173 with 348 minus the frame. The turn and scroll compare from frame 128 with 296 minus the frame. Four interpolated turn pairs had different projection-view bits and were excluded for every variant. The stop check compares the first frame back at rest (168) with frame 198.

| Motion | Original stress, opaque | Opaque at 118 cd | Transmitting at 118 cd |
| --- | ---: | ---: | ---: |
| Entrance, 24 pairs | 226 | 70 | 21 |
| Fast turn, 8 pairs | 98 | 23 | 0 |
| Scroll, 8 pairs | 295 | 0 | 0 |
| First frame after turn | 15 | 3 | 0 |
| First frame after scroll | 272 | 0 | 0 |

The local comparison shows the opening directions and both videos. The equal-light replay isolates the pane change. The stress comparison uses the original 100 normalized intensity (about 131,384 cd) on the opaque side and 0.09 on the transmitting side. Frame 161 mean luma was 93.12 and 91.47 respectively. Light redistribution changes local brightness and shadow patterns. Lowering intensity alone also clears the scroll threshold. At equal 118 cd the mean absolute scroll change fell from 0.318 to 0.127 levels per pixel with transmission.

At the original 100 intensity the transmitting image clips heavily. In linear data at the same intensity, the entrance pixel (1124, 544) changed from 0.276 to 0.0069 on frames 161 and 187 with opaque panes, and 201.05 to 194.45 with transmission. Across all entrance pairs, observations changing by more than a factor of two fell from 102,344 to 419. The same test measured 113,238 to 2,373 on the fast turn and 51,879 to 1,047 on scroll. It includes pixels whose brighter frame exceeds 0.01 linear luminance in both variants. Absolute linear errors grew with the extra light. These are relative stability measurements.

Both transmitting entrance runs at 118 cd had 21 residual changes, all on the first three entrance pairs. Twenty cluster near the lantern and chain, one at (767, 237). The prior (1124, 544) change fell from 104.4 to 24.8 display levels in the stress comparison. The iron-door region from the earlier investigation peaked at 45.4 versus 9.6 levels across frames 161 and 187. Its local brightness also dropped. Keep persistent material highlights separate from temporal errors.

## Contact and reflection stability, 2026-12-14

The matched-pixel comparison uses the transmitting entrance setup above on both sides. The frame pairs have bit-identical projection-view matrices. We compared the same ZenApp executable, scene, point light, GI intensity, camera path and native 1920 × 1080 resolution on the RTX 5080. Only the shaders changed.

### What the traces showed

- **Lower lamp frame.** At (1186, 194), frames 150 and 198 had identical surface ID, depth, geometric normal and roughness. Both saw an inner directional weight of 0.000324. The gather trace showed that a nearly empty diffuse footprint reduced the search threshold at rest. Only the moving frame included the outer probes on the same metal face. The incoming red channel had already diverged before temporal blending. [Specular gathering](../ZenRender/Shaders/VoxelGI/screen_probe_gather_specular.glsl) now enforces the same minimum support of one directional observation over the configured history window in both cases, including the first frame.
- **Window frame and trim.** The apparent chain flashes at (1149, 15) and (1125, 55) are on the window frame where it meets the plaster behind the lamp. The other sample at (767, 237) is on the stone trim against a wall. At these points the anchor trace measured displacements of 0.12 and 0.25 pixels. The old anchor passed the same-pixel and receiver-plane tests but crossed the plane of an adjacent face. The hit trace showed very different near-field occlusion on opposite visits. The [placement shader](../ZenRender/Shaders/VoxelGI/screen_probe_place.comp) now checks the four cardinal neighbors of a moving adaptive probe before keeping its anchor. When the old and current positions straddle an adjoining plane, it discards that predecessor, including its lighting history. This local plane test approximates contact and can conservatively discard a history near an edge.
- **Remaining metal rim.** At (1169, 173) the rough receiver trace recorded about 40 effective observations after settling and one on return. The mature local estimate contributed about 60% of the incident reflection. The returning single observation could not establish its distribution, so surrounding probes provided the estimate. This source of disagreement remains. Increasing history or trusting a single bright observation would need separate evidence.

### Verification

| Transmitting lamp, 24 entrance pairs | Above 64 | Above 32 | Above 16 | Mean absolute change |
| --- | ---: | ---: | ---: | ---: |
| Before | 21 | 105 | 1,300 | 0.5154 |
| Same reflection search only | 8 | 80 | 1,342 | 0.5163 |
| Both fixes | 1 | 52 | 1,167 | 0.5190 |

Twenty of the original 21 large changes disappeared and no new ones crossed 64 in this run. The remaining rim change increased from 71.4 to 75.3, and the all-pixel mean increased slightly. The seven affected SPIR-V modules passed validation. The changes can read more neighboring probes and G-buffer samples. Pass count, ray budget, resource layout and history limits are unchanged. No timing claim is made.

On the validated hold, the metal rim was at 105.0 display levels before the turn and 33.7 when the camera returned. It reached 34.6 after 24 held frames, 70.4 after 32, 98.2 after 64 and 103.0 after 96. The samples list frame number and luma at (1149, 15), (1169, 173) and (1186, 194), respectively. Vulkan validation reported no errors.

The fast turn and scroll retained zero changes above 64 over eight pairs each. Above 32 they rose from 130 to 165 and 23 to 26. On the opaque stress case, the count above 64 fell from 226 to 203. There were 45 removals and 22 new crossings. The count above 32 went from 19,724 to 20,305 and the mean went from 1.871 to 1.877. This case still has significant variance.

The PR run passed policy, 19 unit tests and 12 GPU tests. The visual suite passed 125/166 including 19/21 temporal checks. The [two new regions](../ZenTest/Playgrounds/PG06_DynamicTemporal/wall_flicker.py#L216) extend the existing normal-intensity turn on the original package. Window and trim peaked at 21.9 and 24.0 levels against 32, down from 37.4 and 35.5 on the original replay. No existing threshold changed.

The suite comparison retains 39 previous misses. Sunlit closed beer glass passed this time. Two PG06 checks failed on the nonuniformly scaled slab. Static and moving peak patch differences were 2.35 and 3.34 against limits of 2 and 3. In four focused repeats per build the original binaries passed both checks four times. The revised binaries passed both three times and missed the moving limit once at 3.08. In a separate instrumented slab replay both shaders reported all 169 frames but no contact rejection or additional outer search occurred. The variance remains unresolved. A change in failure frequency cannot be ruled out.

## Lantern recovery and frame audit, 2026-12-15

The local comparison plots the recovery samples and links the earlier and current reference checks. Captures, traces, instrumented shaders and derived assets remain local.

### Why the rim stayed dark

At (1169, 173) the surrounding probes had only 0.000310 support. At 16 rays per batch over 32 frames that represents about 0.16 rays. The first local estimate on return had just one effective sample. Its red channel was 33.07 against 0.65 from the probes. Giving it control would have made the highlight depend on one ray. Waiting for a full effective batch kept its contribution at zero through frame 225, even though the local estimate had already settled near 13.

[Rough reconstruction](../ZenRender/Shaders/VoxelGI/screen_probe_reflection_history.glsl) now discounts the first effective sample and weights the rest against one batch, capped by the ratio of effective to nominal sample counts. Only the deficit below one expected probe ray over the window increases the local share, and only with a stationary camera. Motion, well-supported receivers and the ray budget are unchanged. The frame trace pairs separate instrumented runs with display luma from an uninstrumented shader. Sampling varies between runs.

| Held frames after 198 | Effective samples, old → new | Local share, old → new | Display luma, old → new |
| ---: | ---: | ---: | ---: |
| 0 | 1.0 → 1.0 | 0 → 0 | 33.7 → 33.6 |
| 8 | 5.3 → 5.6 | 0 → 0.187 | 33.7 → 63.4 |
| 16 | 10.7 → 10.9 | 0 → 0.322 | 34.4 → 79.9 |
| 28 | 16.4 → 18.1 | 0.025 → 0.454 | 57.4 → 89.8 |
| 32 | 18.9 → 20.9 | 0.155 → 0.504 | 70.4 → 92.2 |
| 64 | 35.9 → 37.4 | 0.554 → 0.583 | 98.2 → 102.1 |
| 96 | 35.0 → 36.8 | 0.542 → 0.574 | 103.1 → 104.3 |

The first frame back still flashes. Initial luma was 105.1 before the change and 107.0 after it. The new capture first exceeded 90 at +30 and reached 101.1 by +48. No extra rays, passes, history textures or per-material exceptions were added.

### Matched camera replays

Release ZenApp ran on the RTX 5080 on a private desktop, windowed, hardware RT, native 1920 × 1080 render and framebuffer, fixed steps, threaded recording and async compute off. The transmitting setup retained light 3 at 118 cd and 6× GI. Each run directory has the command and input hashes. Use equal projection-view bits only. Pair frames 150–173 with 348 minus the frame number. For the fast paths use 296 minus the frame number, starting at 128, through 139 for the turn and 135 for scroll. Four turn pairs had different matrices and were excluded on both builds.

| Replay | Pairs | Mean absolute luma change | Observations >64 | Observations >32 |
| --- | ---: | ---: | ---: | ---: |
| Transmitting entrance | 24 | 0.5190 → 0.5139 | 1 → 1 | 52 → 49 |
| Fast turn | 8 | 0.5790 → 0.5746 | 0 → 0 | 165 → 135 |
| Scroll | 8 | 0.1286 → 0.1279 | 0 → 0 | 26 → 22 |
| Opaque lamp, 6× GI | 24 | 1.8771 → 1.8620 | 203 → 216 | 20,305 → 20,152 |
| Walk | 24 | 0.6769 → 0.6727 | 0 → 2 | 405 → 434 |
| Opening | 24 | 0.00791 → 0.00795 | 0 → 0 | 0 → 0 |

Counts include repeat observations at the same pixel. On the opaque stress case, three runs measured RMS change of 3.403–3.418 against 3.434, mean absolute change of 1.862–1.868 and 215–227 observations above 64. The sum of excess above 64 fell from 1,706 to 1,522–1,626 levels. The outliers were less severe in aggregate but more numerous. The one earlier capture gives no estimate of baseline run-to-run variation.

| Receiver | Evidence and remaining risk |
| --- | --- |
| Opaque (1124, 544) | Neither frame 161 nor 187 had a current diffuse estimate. In the old footprint, a tap with 0.00032 mass supplied red 3.725 at 0.466 spatial weight. Interpolating color separately from age gave this tap the confidence of its neighbors. [Diffuse history](../ZenRender/Shaders/VoxelGI/screen_probe_history.glsl) now reconstructs the positive taps by their individual sky and bounce masses. Holes require complete support and skip cubic extrapolation. Partial histories are bounded by projected area and sustainable mass. Peak change fell from 103.7 to 51.2–53.3. |
| Opaque (749, 740) and (1433, 1066) | In the path trace probe 13727 received red 7.85 on ray 6 of batch index 2 and probe 16049 received 11.44 on ray 7 of batch index 1. The reprojection trace shows a two-frame probe versus a cold probe at the first point. At the second, directional radiance was already different before pixel history, which amplified the difference. Peaks of 83.6 and 94.8 still need work. |
| Held (1443, 285) | Over consecutive frames 127–150 the original opaque capture peaked at 37.4. The new captures peaked at 1.0, 6.2 and 13.3. A single quiet hold does not establish cache stability. |
| Walk (927, 511) | Frames 173 and 175 had the same fresh red bounce of 0.388 but inherited 2.03 and 9.47. Display change rose from 55.3 to 58.2. Two other observations exceeded 64, peaking at 66.5. |
| Opening (974, 387) | Frames 161 and 187 differ by only 0.21 levels, but both lack diffuse coverage. The stratified adaptive placement missed this subpixel face and the nearby same-ID probes failed plane agreement. A low difference here does not demonstrate correct illumination. |

### PG06 slab isolation

The original static peak was 2.35 at patch origin (768, 318), frames 1/2. The moving peak was 3.34 at (780, 282), frames 14/58. A separate instrumented replay followed the worst pixels in those patches. At (772, 318) the off-screen hit, front reflection and Fresnel weight were fixed. Cached green changed from 0.6151 to 0.6223. At (784, 286) the hit again matched, the Fresnel weight stayed at 0.079692, and cache support changed from 0.737 to 0.759. Neither pair read the on-screen opaque color at those hits.

Disabling only the [off-screen indirect lookup](../ZenRender/Shaders/SceneRenderer/forward_glass_refraction.glsl) in a diagnostic control reduced static and moving peaks to 0.22 and 0.72 with transmission and direct lighting intact. This implicates variation in cached lighting seen through the glass. The sampled branch bypasses the primary pixel history. A wider cache lookup still missed the moving limit in one trial. Neither experiment ships. This isolates a contribution, without proving that a change to probe placement caused the original intermittent failures.

### Triage of the 39 continuing reference failures

The per-check analysis uses the earlier PR captures, reference images, node masks, original erosion, exclusions and block eligibility. A whole-frame failure and a specimen failure can cover the same pixels. The table groups the 39 failed checks by diagnostic area. A worst block identifies a visible receiver, which may reflect or transmit another object.

| Area | Checks | Discriminating evidence |
| --- | ---: | --- |
| PG03 polished metals and anisotropy | 6 | Both studio worst blocks land on the corresponding spheres. The polished sphere has just −0.4% worst-channel bias. Investigate highlight shape and locality. The sunlit whole-frame block lands on the neutral floor. |
| PG03 dielectric spheres | 6 | Both whole frames have their largest positive linear error on the clear pane. The [finite GGX and ideal dielectric comparison](#smooth-glass) is separate from the four sphere failures, which include spatial and high-IOR energy errors. |
| PG03 emission and cards | 3 | Both frame peaks land on the neutral floor. The transformed vertex-color card itself fails two tail metrics in studio light. Separate receiver lighting from texture reconstruction. |
| PG03 panes and slabs | 5 | Both whole-frame blocks land on the nested outer shell. The three studio specimens fail mean FLIP for rough thin glass and the beer slab, and the display tail for the scaled slab. These static image errors are distinct from PG06 temporal variation. |
| PG03 shells and lantern | 9 | Both frame peaks land on the beer slab. Three cap checks fail spatial or tail metrics. The wall is overlit by up to 12.6% in studio and 11.7% in sun. Two nested-shell checks remain. Separate indirect energy from cap edges and multilayer transmission. |
| PG04 roughness ladder | 5 | The 0.25 sphere fails spatial metrics with only +0.4% worst-channel bias. The 0.40 sphere narrowly misses mean FLIP. The 0.08 tile loses 17.3% in one channel and the 0.15 tile misses mean FLIP. The whole-frame peak straddles stone and chrome. |
| PG04 floor and trim | 4 | The frame peak is on the 0.25 tile. Chrome, glossy floor and matte pad all show positive bias and spatial errors. Check grazing reflection reconstruction and shared incident lighting separately. |
| PG05 foliage | 1 | Only the 99.5th percentile fails on the first foliage card. Worst-channel bias is −0.2%. Inspect edge coverage before changing light intensity. |

### GI and whole-frame dependencies

The settled editor graph still has **50 passes, 34 in GI**. Compared with the preceding editor capture, only the frame number line differs in the graph dump. At 1920 × 1080 the mean absolute RGB change in the rendered scene was 0.00108 levels. No pixel changed by more than 64 in any channel. The editor still reports two unknown initialization-coverage warnings for the capture back buffer and scene capture color. No Vulkan validation error was reported.

- **Allocation.** [ScreenProbeInitialize](../ZenRender/Shaders/VoxelGI/screen_probe_clear.glsl) initializes the previous glossy buffer by grid stride over its own binding length. [GlossyTemporal](../ZenRender/Shaders/VoxelGI/glossy_reflection_temporal.glsl) writes every current cell, including empty cells. Removing the separate initialization program saves one startup dispatch and 518,400 redundant 80-byte stores at 1080p. Both sides remain necessary for simultaneous reads and writes. Only a submitted frame rotates them. The diffuse-only path has no glossy binding.
- **Motion and edits.** The moving graph includes the clamp and four radix histogram/scan/scatter rounds. The transmitting view has a different translucent draw list. After 12 unchanged submissions the clamp drops out. The [pass-list test](../ZenTest/RenderCore/GPU/Modules/HybridGIPassListTests.inl) distinguishes the light-occluder rebuild on a light edit from an environment rotation. Both restart young history. The field and hardware paths, two bounce stages, orthogonal filter axes and complementary rough/glossy tiles retain distinct producers and consumers.
- **Coverage.** Counts from the indirect list at frames 150, 161, 198 and 230 gave 7,577 / 5,517 / 7,577 / 7,577 mirror edges and 18 / 11 / 15 / 14 receivers without a resolved signal. The sums match the dispatch counts. Keep `GlossyUncovered` and the mirror footprint evaluation. Removing either would leave live work undone.
- **Isolated samples.** The seven-pair temporal-only control measured 2,965 changes above 64 and mean 4.235. The previous no-limit trials had 3,345 and 3,330 and missed the moving brick limit. Retain the isolated-sample limit for young and reprojected estimates. No additional storage was introduced. Diffuse and reflection reprojection now share the five-tap cubic kernel while retaining distinct validity and range tests.

### PR checkpoint

The PR run passed policy, 19/19 unit and 12/12 GPU tests. It exited with status 1 because the visual suite passed **128/166**. The remaining 38 failures are 29 material checks, 8 reflection checks and 1 foliage check. No new check failed. The 0.15 roughness tile and both slab checks passed this time. No oracle, mask or threshold changed.

PG06 passed **21/21**. On the original package at normal intensity the window and trim peaked at 22.1 and 24.3 against 32. The moving brick wall measured 1.93 against 2.00. Static and moving slab peaks were 1.98 and 2.64 against 2 and 3. The static result remains close to the limit.

Review covered the pending engine documentation and material tool, the ZenRender pass declarations and shader consumers, and the ZenTest contact regions and pass-list assertions. The focused graph test passed all four inline/threaded and async-compute combinations. The 69 active glossy and probe modules passed SPIR-V validation and matched the hashes used for the replays. The opt-in tool reproduced the test derivative byte for byte, preserved data URIs, resolved relative resources and rejected missing, duplicate, metallic or already transmitting/volumetric materials and existing destinations.

## Silhouette coverage and first-frame recovery, 2026-12-15

The matched replays compare the preceding checkpoint with two shader changes. The executable, scene packages, camera paths, render and framebuffer extents, projection matrices, GI sampling frames and cache capacity matched on all seven replays. This is a comparison of the same Release build with different shader modules.

### Thin surfaces

The fixed lower-right sample of each 2 × 2 candidate region missed the visible face at (974, 387). A same-ID receiver at (965, 387) won the adaptive slot but failed the plane test at the target. Staggering the entire grid changed unrelated anchors and reduced rim luma after 32 held frames to 63.4. That experiment was discarded.

[Adaptive placement](../ZenRender/Shaders/VoxelGI/screen_probe_place.comp) now gathers the four surface IDs for a 2 × 2 candidate. Only a mixture of background and visible surfaces changes the choice. Select a covered row and alternate the preferred column by row, using the other column if the preferred one is empty. This keeps the sampling pattern fixed in time and leaves the candidate count and probe allocation unchanged. A previously empty slot can now do useful tracing work. The extra texture gather and any additional active probes have a cost.

On opening frames 161 and 187, the earlier shader had 24 visible pixels with no current diffuse sample on each visit. The boundary experiment had 17. At the target the gather weight rose from zero to 0.4414 on both visits. The final display values were 44.4 and 42.2, previously 27.4 and 27.2. The former winner still received a weak sample. Some other edges remain unstable. At (1108, 386) the new peak change was 30.1.

### First-frame reflections

The [rough reflection estimator](../ZenRender/Shaders/VoxelGI/screen_probe_reflection_history.glsl) distinguishes how much a local sample can change today's color from how much confidence the next frame inherits. Where probes represent less than one ray per history window, one local observation can refine an existing estimate against the batch prior. That observation cannot supply an empty footprint alone or independently increase the stored history mass. Repeated measurements at a held receiver can still increase it.

In a diagnostic run, allowing the first observation to add history mass produced 88 entrance observations above 32. Separating the weights reduced this to 52 in the final replay, compared with 49 at the earlier checkpoint. The count above 64 fell from one to zero. At (1169, 173) return luma rose from 33.6 to 53.1. It dipped to 42.5 after three frames and reached 90.0 at +32 and 100.2 at +96. The original settled value was 107.0. The remaining dip is visible in the measurements.

The [PG06 turn](../ZenTest/Playgrounds/PG06_DynamicTemporal/wall_flicker.py) now holds the original camera for one additional 32-frame history window. It compares the largest luma difference on the metal rim with the same 32-level tolerance used for thin contacts. All earlier motion pairs and thresholds remain in place. This check runs on the original material at normal intensity, separately from the 6× transmitting entrance.

### Verification and trade-offs

The repeat runs confirmed a brighter return at the transmitting entrance. The second run measured 63.2 at return, 91.9 at +32 and 103.1 at +96. Both runs had zero changes above 64, but 52 and 54 above 32 versus 49 previously. Counts include repeated observations of the same pixel across matched camera poses.

The improvement is local. Changes above 32 rose from 135 to 148 on the fast turn, 22 to 26 on the scroll and 434 to 437 on the walk. The opaque lamp had 236, 209 and 218 changes above 64 compared with 216 at the preceding checkpoint. Mean absolute change ranged from 1.865 to 1.868 levels, previously 1.862. These results leave visible flashes possible on camera return and under strong light. Neither change adds a pass or increases the ray budget per probe.

The PR run passed policy, 19/19 unit tests and 12/12 GPU tests. All 69 active glossy and probe modules passed SPIR-V validation. PG06 passed **21/21** with a rim difference of 27.0 against 32 after the hold. The visual suite passed **127/166**, so the PR run exited with status 1. The 39 misses comprise 29 material, 9 reflection and 1 foliage checks. Only the 0.15 roughness tile changed from passing to failing. Its mean FLIP error was 0.09623 with a limit of 0.095. Repeat A measured 0.09711 and repeat B measured 0.09536. All reference thresholds are unchanged.

The PG08 GPU and memory budgets passed **3/3** at 1920 × 1080 on the RTX 5080. This establishes budget compliance only. The 4K performance comparison remains deferred.

Cleanup removed 5,796 obsolete frame dumps and pipeline caches totaling 38.95 GiB, including discarded trials. The earlier captures manifest and trial manifest list the removed files. The comparison captures, run metadata, reference images and scene packages remain available.

## Final P0 and P1 review, 2026-12-15

The comparison report compares the coverage checkpoint with the revised Release build. It preserves the sampling budget, reference images, masks and thresholds. The changes apply to the existing screen probe renderer.

### P0 · Reflection reconstruction

The [spatial filter and gather](../ZenRender/Shaders/VoxelGI/glossy_reflection.glsl) allowed coplanar texels to contribute even when their reflected directions saw different highlights. The isotropic kernel now weights neighboring directions by the GGX distribution at half the angle between them, relative to its peak. Each texel already represents a distribution of reflected directions. To approximate their combined footprint, the kernel adds their median GGX slope radii and caps the result at a uniform normal distribution. This allows a coplanar normal map to reject an unrelated highlight. The separate history tests and anisotropic kernel keep their previous rules.

The first kernel used only the receiving texel's radius. The stationary brick wall exposed the cost of ignoring the other texel. Peak local contrast at (649, 541) rose from 38.6 to 44.4 against a limit of 40. Two repeats measured the same 44.4. Removing the horizon correction alone kept the peak at 44.4. Restoring the previous spatial weighting alone gave 39.3. Combining both radii measured 39.5 with zero pixels above 40. The eight filter and gather shader hashes in the focused run matched the rebuilt modules.

When the reflection axis points under the triangle, tracing lifts the ray to the tangent plane to avoid self-intersection. The [specular gather](../ZenRender/Shaders/VoxelGI/screen_probe_gather_specular.glsl) now estimates the remaining visible energy from the projected GGX slope distribution. Its weight approaches one at the horizon. Apply it to reconstructed base reflections after temporal accumulation and before the separately tested compact sources. This preserves incident history, coating and anisotropy handling, mirror edges and uncovered markers.

Applying a horizon correction to directions already above the surface hurt a sunlit textured card. Mean FLIP measured 0.1033 against 0.095 and fell to 0.0928 when that correction alone was removed. The revised condition keeps those above-horizon directions intact. The first focused run measured 0.0953 and the repeat measured 0.0905.

### P0 · Glass and indirect light

The independent integration evaluates a directional light of intensity 3 over the 17 × 17 clear-pane highlight at (479, 58). The material has IOR 1.5 and roughness 0.02. The calculation uses exact dielectric Fresnel, Smith masking, the finite GGX distribution and the camera's pixel solid angles. Doubling the integration grid from 32 to 64 samples per pixel axis changed the integrated value by less than 0.000000002. This offline calculation does not run in ZenApp.

The predicted red-channel contribution is 0.11946. The final image including other lighting measured 0.11984, and the reference measured 0.00041. The reference uses an ideal thin dielectric. Keep the finite highlight and the failing check. This accounts for the large energy discrepancy on the pane, with the separate high-IOR sphere errors still open.

The lantern wall experiment compared 49,477 interior pixels at the same sampling frame and camera. With indirect intensity at one, the largest channel bias was +13.1% in the studio and +11.5% under the sun. With indirect lighting disabled, the channels were 35–41% low in the studio and 52–56% low under the sun. The wall depends strongly on indirect light. The measurements alone cannot separate errors in its source lighting, transport, and reconstruction. The global intensity and the reference limits remain unchanged.

### P1 · Complete frame

The 49-pass inventory lists each scheduled pass, owner, resource accesses, outputs and consumers. The settled editor capture used the same 1920 × 1080 Sponza opening and configuration as the earlier capture. They reached the settled graph at different frame numbers. Use the fixed-step ZenApp replays for image comparisons.

| Area | Passes | Decision |
|---|---:|---|
| Workspace, culling, GBuffer | 3 | Keep the workspace clear for UI composition. Culling supplies indirect arguments. The eight GBuffer outputs supply material data, geometry and reprojection to downstream consumers. |
| World radiance cache | 7 | Keep the independent lighting setup and four path stages. They update different path segments and resolve the cache used by the next lighting evaluations. |
| Screen probes | 15 | Batch the glossy argument resets with probe resets. Retain separate placement, tracing, integration and filtering dependencies. Compact light visibility is computed once and shared across gathers. |
| Glossy reflections | 6 | Keep trace, shade, continuation, temporal integration and the two filter axes. Young or changed histories still need the conditional clamp outside the settled frame. |
| Probe gathering | 5 | Rough and glossy tiles are disjoint. The final sparse pass consumes unresolved pixels and mirror edges. The diffuse and reflection histories have separate producers. |
| Lighting | 4 | Coarse visibility guides refinement. Background and opaque lighting supply color and depth for subsequent draws. |
| Forward transparency | 6 | Depth reduction feeds culling. Prefix, scan and emit build ordered arguments and indices before the translucent draw. |
| Tone mapping, UI, presentation | 3 | HDR composition finishes before tone mapping. UI consumes the mapped scene and writes the presentation target. The final node declares its required state. |

[ScreenProbeResetArgs](../ZenRender/Source/Features/GI/ScreenProbeFeature.cpp) now initializes both hardware glossy lists from the first 16 bytes of the existing reset buffer, which contain (0, 1, 1, 0). The lists retain separate storage and indirect usages. Field and diffuse-only rendering allocate neither list. This removes the standalone transfer pass and the persistent GlossyIndirectReset buffer and upload. Both reset copies remain necessary. The settled graph went from 50 to 49 passes, 34 to 33 GI passes and 327 to 326 named resources.

The graph comparison matched all 674 edges by producer, consumer, resource and reason after mapping the old reset to its new owner. The [pass test](../ZenTest/RenderCore/GPU/Modules/HybridGIPassListTests.inl) checks both write dependencies before the first atomic appends. It passed in all four execution modes. In the async matrix captures, the glossy trace remained on compute, with the two common schedules going from 13 to 12 and 11 to 10 submission groups. The graphics-only schedules retained one group. These counts do not establish a GPU speedup. The editor still reports the two previously recorded initialization coverage warnings on the capture targets.

### P0 · Motion and remaining flicker

The matched replays used Release ZenApp on the RTX 5080 at native 1920 × 1080, hardware RT, threaded recording, fixed steps and async compute disabled. The comparison checks the inputs, camera matrices, sampling phase, GI frame index and extents. Counts below are pixel observations over the same camera pairs. Luma differences use a 0–255 scale. Each arrow goes from the coverage checkpoint to the first run of the final build.

| View | Pairs | Above 32 | Above 64 | Peak |
|---|---:|---:|---:|---:|
| Transmitting entrance | 24 | 52 → 47 | 0 → 0 | 56.9 → 58.1 |
| Opaque lamp | 24 | 20,551 → 19,781 | 236 → 195 | 99.1 → 103.7 |
| Walk | 24 | 437 → 404 | 2 → 1 | 65.4 → 66.2 |
| Opening | 24 | 0 → 0 | 0 → 0 | 30.1 → 30.1 |
| Fast turn | 8 | 148 → 116 | 0 → 0 | 59.9 → 54.8 |
| Scroll | 8 | 26 → 12 | 0 → 0 | 46.2 → 43.9 |
| Temporal only | 7 | 65,937 → 65,850 | 2,908 → 2,688 | 182.8 → 183.5 |

The three final runs measured 61.3–63.2 on the first frame back at (1169, 173), up from 53.1. The highlight had been at 106.0–109.1 before departure. Four frames after returning it still dipped to 44.9–46.2. It reached 90.0–92.2 after 32 frames and 103.1–104.1 after 96. The entrance count above 32 varied from 42 to 56, spanning the previous 52. The walk silhouette at (927, 511) changed by 45.5–56.2. The walk and temporal-only mean changes increased slightly. The lamp's worst flash also grew, even though fewer observations exceeded 64. Visible outliers remain.

The two additional entrance runs used validation. One reported a 10.1 second wait at shutdown and recovered. The measurements above compare image samples only. No GPU frame-time conclusion follows from them.

### Final verification and limits

The PR run passed policy, 19/19 unit tests and 12/12 GPU tests. All 69 glossy and probe modules passed SPIR-V validation. The visual suite passed **127/166**, including **21/21 temporal playground checks**. The PR tier remains red. The 39 misses comprise 30 material checks, 8 reflection checks and 1 foliage check. The stationary brick wall measured 39.5 against 40, with held drift of 1.9 against 8. Moving-dot contrast measured 19.2 against 40.

The comparison found 38 common failures. The 0.40 sphere passed in the full run and narrowly missed in the reflection repeat. Its mean FLIP measured 0.0941 and 0.0959 against 0.095. The sunlit absorbing slab passed at the preceding checkpoint and missed this time. Its p99 FLIP measured 0.3143 in the full run and 0.5144 in the transmission repeat, against 0.300. The 0.15 tile missed mean FLIP by 0.0006 in the full run. The sunlit UV card passed at 0.0915.

| Specimen | Mean FLIP before → after | Pixels outside tolerance before → after |
|---|---:|---:|
| 0.25 roughness sphere | 0.1752 → 0.1477 | 7.68% → 3.02% |
| Glossy stone | 0.1706 → 0.1509 | 8.11% → 6.52% |
| Matte stone | 0.1057 → 0.1023 | 1.95% → 1.13% |
| Chrome trim | 0.1929 → 0.1918 | 13.21% → 13.07% |

The mean FLIP limit is 0.095 and the outlier limit is 5%. The sphere and floor improved in both runs. The chrome trim, high-IOR sphere and foliage remain substantial misses. The studio high-IOR sphere's energy error measured 27.9% against 12%. The foliage's 99.5th percentile channel error was 64.8 against 48.

The PG08 budget run passed **3/3** at 1920 × 1080 on the RTX 5080. It used 56 steady frames per scene. Many lights, rough glossy surfaces and thin overlap measured summed GPU pass times of 5.33, 6.11 and 4.68 ms, median CPU times of 3.50, 3.44 and 4.22 ms, and peak VRAM of 3045 MB each. Their 42-pass graphs differ from the editor opening. The run establishes budget compliance only.

This closes the bounded P0 and P1 review. Visible outliers and the reference misses above remain open. The cleanup removed 9.61 GiB of intermediate frames and copied caches. The final captures, replay data, configuration records and comparison sheets remain available locally.

### Horizon continuity on uncovered pixels, 2026-12-15

The [PG04 horizon test](../ZenTest/Playgrounds/PG04_SpecularReflections/spec.py) places a one-pixel strip of metal between two wider pieces of the same plane. All three pieces share a normal map tilted 60 degrees, roughness 0.30 and a uniform white sky. The strip falls between glossy samples and has a distinct surface identity, so it exercises the uncovered path.

At 640 × 360 in Release ZenApp, the strip returned 1.0000 linear RGB against 0.0432 on its neighbors. Both the hardware and compute backends now measure 0.0432 on the strip and on the neighbors. The [shared visibility calculation](../ZenRender/Shaders/VoxelGI/glossy_reflection.glsl) uses the original reflection axis and scales both reflected radiance and the sky escape weight. It runs after reconstruction or uncovered tracing and leaves mirror, coat and anisotropic lobes unchanged. This fixes the measured discontinuity without adding rays or passes.

The PR run after the fix passed policy, 19 unit tests and 12 GPU suites. It passed 130 of 168 visual checks, including both new horizon checks and all 21 temporal checks. All 38 failures also occurred in the preceding run. They include 29 material checks, eight reflection checks and one foliage check. The sunlit absorbing slab passed at 0.2615 p99 FLIP against 0.300, within its previous run-to-run variation. The PR tier remains red. All four GPU pass-list modes, 69 SPIR-V modules and three PG08 budgets passed separately.

### Native 4K performance and image review, 2026-12-16

The glossy temporal pass now clamps history using a one-cell border. A single spatial dispatch performs both filter directions. Depth-writing glass draws before sorted blend layers. The [GI controls](HybridGI/GIConfiguration.md) keep **Fast probe gather** and **Sample local lights** off by default. The 768 MiB world cache budget held 2,097,152 cells in this scene.

Release ZenApp ran New Sponza Transmissive on an RTX 5080 using Vulkan hardware RT. The framebuffer, rendering and GI were all 3840 × 2160. Runs used a window, threaded RHI, GPU culling, fixed steps, the same camera and light paths, and disabled VSync and async compute. Each configuration ran twice for 725 frames, excluding the first 223 frames per run. FPS uses the reciprocal of mean frame time. Peak allocation counts device-local VMA allocations. These measurements used prebuilt packages before the raw-import default changed.

| Texture package | GI settings | Mean FPS | Range of run means | P95 frame time | Peak allocation |
|---|---|---:|---:|---:|---:|
| Reference | Full quality | 33.54 | 33.32–33.77 | 31.63 ms | 10.75 GiB |
| Desktop4K | Full quality | 33.77 | 33.32–34.24 | 31.64 ms | 9.25 GiB |
| Reference | Both options enabled | 41.23 | 40.01–42.54 | 26.16 ms | 10.75 GiB |
| Desktop4K | Both options enabled | 41.24 | 40.04–42.51 | 26.15 ms | 9.25 GiB |

Desktop4K kept the original dimensions and compressed 26 of 72 images. The remaining images retained their original formats. Only the two optional settings together were measured above 40 FPS in this comparison. The 60 FPS target remains open. A dedicated mirror view and large translucent draw list still need separate profiling.

On the reviewed build, validation captures of Desktop4K used the same camera and light path for each mode. From frames 621–668 both were fixed. Over 47 transitions, full quality had a maximum absolute luma change of 5 on an 8-bit scale. With both options enabled, six pixel changes exceeded 8, peaking at 25. Each persisted into the following frame. In motion (frames 445–492), the average absolute difference between modes was 0.244 levels, but one 8 × 8 block averaged 37.4 levels on frame 492. Moving edges can expose local differences. These windows cannot rule out rare flicker.

The PR run passed policy, 19 unit targets and 12 GPU targets. PG08 passed all three budgets. **The visual suite remains red at 129/168.** All 38 misses from the preceding push recurred. No thresholds changed.

| Playground | Passed | Remaining gaps |
|---|---:|---|
| PG01, PG02 | 36/36 | All energy and multi-bounce checks passed. |
| PG03 | 42/71 | The studio dielectric scene measured 71.92% relative energy error against 12%. The pane highlight discussed above accounts for part of the difference. The high-IOR sphere alone measured 27.75%. |
| PG04 | 7/16 | Glossy stone SSIM measured 0.733 against 0.900. Seven checks failed on all four runs. Both horizon checks passed. |
| PG05 | 12/13 | Foliage card 1 measured 64.8 against a 48-level limit for 99.5th percentile error. |
| PG06, PG07 | 32/32 | All temporal and transmission checks passed. |

The extra failure was the 0.40 roughness sphere. Its mean FLIP was 0.09529 against 0.095. Three PG04 repeats on the same build measured 0.09253, 0.09392 and 0.09386. The 0.15 roughness tile also crossed the threshold in both directions. To repeat the checks, run `build/venv/Scripts/python.exe ZenTest/Runner/zen_test.py run --tier pr --playground all`, then use `--tier visual --playground PG04` for the reflection repeats and `--tier perf` for PG08.
