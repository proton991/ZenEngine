# ZenRender GI refinement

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
- [World cache tracing](../ZenRender/Shaders/VoxelGI/world_cache_trace.rgen) writes the 16-byte hit field. [Shading](../ZenRender/Shaders/VoxelGI/world_cache_shade.glsl) stores the next path only on bounces 0–2. The four trace/shade pairs each advance a distinct bounce. For 32,400 paths this removes 8,294,400 bytes of shader stores per frame before compiler or hardware optimizations.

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

The main hardware path now initializes the receiver in the first [world-cache ray generation shader](../ZenRender/Shaders/VoxelGI/world_cache_trace.rgen). The hit-only shader does not read other tiles' newly allocated cells. The first trace writes the complete path including its hit. Later traces update only the hit field. [WorldRadianceCache](../ZenRender/Source/Features/GI/WorldRadianceCache.cpp) keeps the standalone `WorldCacheStart` dispatch for field traversal. All four hardware trace and shade pairs still execute.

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

The Release build passed SPIR-V validation for 28 changed modules and the four GPU pass-list modes. A Vulkan validation run of the Sponza editor graph retained 58 passes. At frame 150 with matching 2,097,152-cell Sponza metadata, the mean absolute 8-bit channel differences were 0.00124 in the opening and 0.15324 in the hall. Local maxima were 21 and 73. No GPU timing improvement has been measured. The local [diagnostic comparison](../build/checks/gi-edges-1213/index.html) links to the traces, uninstrumented repeats and visual report.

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

The trim remains outside its reference limits. The measurements support a modest improvement in brightness accuracy. They do not establish better temporal stability or GPU performance. The [local comparison](../build/checks/gi-secondary-1214/index.html) includes the repeated renders, Mitsuba reference, diagnostics and run metadata.

Matched New Sponza frame 150 pairs at 1920 × 1080 used 2,097,152 cache cells and identical executable, setup and scene hashes. The opening had mean absolute 8-bit channel difference 0.00126 and maximum 4. Hall means were 0.15936–0.16440 against the preceding build and 0.15382–0.16563 between three new runs. The largest before/after difference was 73 at (857, 359). That pixel was dark in the preceding capture and lit in all three new runs and two older captures. The cause remains open.

All 226 changed SPIR-V modules validated. Policy checks, 19 unit tests and all four GPU pass-list modes passed. A private-desktop editor retry with Vulkan validation active captured the [Sponza graph](../build/checks/asset-load-1213/sec-editor-retry/graph.png) at 58 nodes with no reported validation errors. Two subsequent editor launches accepted the warmed cache and prepared all 36 startup pipelines.

The [full visual run](../build/checks/gi-secondary-1214/visual/report.html) passed 122/163 checks with unchanged thresholds. PG01, PG02 and PG07 passed all checks. PG03 passed 41/71 and PG05 passed 12/13.

- PG04 passed 5/14, then 6/14 on [repeat one](../build/checks/gi-secondary-1214/repeat1/report.html) and [repeat two](../build/checks/gi-secondary-1214/repeat2/report.html). The roughness 0.15 tile had mean FLIP 0.09926, 0.09492 and 0.09324 against a limit of 0.095.
- PG06 passed 17/18, then 18/18 in a [repeat](../build/checks/gi-secondary-1214/motion-repeat/report.html). The scaled glass slab at matched camera frames 17 and 55 had peak 6 × 6 luminance change 3.61, then 2.07 against a limit of 3. Its own base color is untextured. Indirect contributions and run-to-run variation remain unresolved.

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

The [local comparisons](../build/checks/gi-unlit-1214/index.html) include before and after images, individual metrics and the prioritized failure list. The table uses the previous and current full suites at 960 × 540, with a 24-level maximum channel difference on the eligible floor or eroded material mask.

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

The rebuilt PR tier passed policy, 19 unit tests and 12 GPU tests. The [visual suite](../build/checks/gi-unlit-1214/pr2/visual/report.html) passed 123/163. Only the intermittent moving glass check changed status. Of the 40 misses, 11 are within 10% and deferred. The other 29 comprise 22 in PG03, 6 in PG04 and 1 in PG05. All 206 changed SPIR-V modules validated. The [editor graph](../build/checks/asset-load-1213/unlit-editor/graph.png) still has 58 nodes with no reported Vulkan validation errors. The next editor launch accepted the generated cache and prepared 36/36 startup pipelines. These checks do not establish a GPU speedup.

## Sponza flickering dots, December 14

The [matched-frame report](../build/checks/gi-dots-1214/index.html) includes the normal rollback, separate trials of both history changes and the combined result. The 34 affected scene shader binaries match the pre-experiment control byte for byte. The unlit fix remains active. The PG04 glossy floor peak returned from 8.41 to 7.29, within the previous 7.26–7.33 range. Hall pixel (566, 70) returned to RGB (110, 109, 109). Rolling back the normals alone left other dots flickering.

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

The new [PG06 interior check](../ZenTest/Playgrounds/PG06_DynamicTemporal/wall_flicker.py) measures two 32 × 32 regions during the stationary hold and the arch after a camera strafe. The held limit is the existing 8 levels. The arch check detects a flash exceeding half the 8-bit display range inside the shadowed region. The original diagnostic capture measured 63 and 253 respectively. The [focused run](../build/checks/gi-dots-1214/pg06/report.html) passed all six Sponza checks and measured 2.0 and 32.0.

The PR runner had loaded the test registry before the new check was added. Policy, 19 unit tests, 12 GPU tests and all 18 existing temporal checks passed. The [visual suite](../build/checks/gi-dots-1214/pr/visual/report.html) passed 124/163, including every previously passing check. Of the 39 misses, 8 are within 10% and 31 remain priorities. Restoring the old normals cost static accuracy on the PG04 ladder floor, from 2,341 to 10,190 pixels outside tolerance against 10,216 before the experiment. The PG03 studio neutral floor still improved from 11,931 to 628. All eight changed history modules passed SPIR-V validation. The [editor graph](../build/checks/asset-load-1213/dots-editor/graph.png) remained at 58 nodes with no reported Vulkan validation errors. A second editor launch accepted the generated cache and prepared 36/36 pipelines.

## New Sponza in motion, December 14

The [frame comparison](../build/checks/gi-bright-1214/index.html) covers the passage by point light 3 at intensity 100. The camera turns through 30° of yaw and 48° of pitch in 24 steps, then reverses. A second path strafes past the lantern. A third repeats the turn at 6× indirect intensity. Each capture has 23 consecutive stationary pairs followed by 24 outbound and return pairs with bit-identical projection and view matrices. Use the return pairs to distinguish inconsistent shading from geometry moving through a pixel.

### What changed

- In the original turn, 114 of 134 large isolated specular changes coincided with a switch between reconstructed lighting and a single uncovered ray. A separate surface capture placed most flashes on changes of geometric normal within one object. Testing the maximum distance to either tangent plane rejected samples across small bevels. The [diffuse](../ZenRender/Shaders/VoxelGI/screen_probe_gather.glsl) and [specular](../ZenRender/Shaders/VoxelGI/screen_probe_gather_specular.glsl) gathers now share [a spatial test](../ZenRender/Shaders/VoxelGI/screen_probe.glsl) based on the bisector of the normals. It allows for an unknown crease position along the segment between samples. A separation outside the two tangent planes is still subject to the original plane tolerance. Parallel planes get no extra tolerance. Receiver identity, backface rejection and temporal history tests remain in force.
- Mirror coverage already records the alpha-tested triangle and barycentrics. Tracing again with a packed normal sometimes selected a different mesh. The [query shader](../ZenRender/Shaders/VoxelGI/glossy_reflection_query.glsl) consumes the coverage record for the first optical layer. Subsequent layers, secondary rays and paths without a record still traverse the scene. Reusing the record alone did not resolve the near-white flashes on the grille.
- Separating the first hit, specular bounce and diffuse bounce into color channels localized the grille spikes to the diffuse bounce. Its samples covered broad angles but evaluated intercepted highlights at mirror sharpness. Both [ray generation](../ZenRender/Shaders/VoxelGI/glossy_reflection_trace.glsl) and ray queries now filter intercepted radiance over the solid angle implied by the combined cosine and environment sampling density. Open-sky visibility still uses the original sample directions and environment map. The [mirror lighting calculation](../ZenRender/Shaders/VoxelGI/glossy_hit_lighting.glsl) also takes the residual contribution continuously to zero at the existing cache coverage cutoff used by the compact shading pass.

No graph passes, ray samples or image resources were added. The [PG06 fast-turn check](../ZenTest/Playgrounds/PG06_DynamicTemporal/wall_flicker.py) compares five matching pairs around the shadowed doorway below the lantern. It checks individual pixels so a local average cannot hide a flash. The original capture peaked at 119.8 levels in that region. The test flags a change above one third of the display range.

### Motion results

Release ZenApp ran on the RTX 5080 on a private desktop at 1920 × 1080 for both rendering and presentation. The hardware path used threaded RHI, async compute off and 2,097,152 cache cells. The scene, setup, executable, path hashes and frame metadata matched for each comparison. Two revised runs followed each control. These are output checks only.

The [measurement script](../build/checks/gi-bright-1214/measure.py) counts pixel pairs. An isolated flash requires a luminance change above 16, a change in contrast to the median of the eight neighbors above 64, and a range below 32 among the neighbors in each image. All values are on the 8-bit display scale. The last two columns include every pixel whose luminance changed by more than 64, regardless of neighborhood.

| Camera | Original isolated | Revised isolated | Original all | Revised all |
| --- | ---: | ---: | ---: | ---: |
| Fast turn | 60 | 5 in both runs | 613 | 171–203 |
| Sideways walk | 84 | 10 in both runs | 706 | 168–171 |
| Fast turn, 6× indirect intensity | 234 | 44–46 | 12,476 | 2,766–2,812 |

The pure turn allows reprojection by the rotational homography. In the tracked ceiling patch at 6× GI the maximum same-pose change fell from 50.57 to 37.15–38.15. The count above 40 fell from 38 to zero. The wall and floor patches remained below 24. Smaller changes remain. The wall peak at 6× rose from 19.78 to 21.92–22.92. These patches exclude the doorway, where the peak at 6× rose from 161.79 to 180.22–180.94 even though the count above 40 fell from 2,213 to 1,298–1,305.

The [original opening path](../build/checks/gi-bright-1214/opening-bright.json) also had mixed results. Changes above 8 fell from 7,385–7,395 to 258. Above 24 they rose from 21–22 to 38 and above 40 from 6 to 9. There were none above 64. The seven held-frame differences above 40 versus the prior image were brighter in the new image, on detail at rows 386–393.

The [PR run](../build/checks/gi-bright-1214/pr/visual/report.html) passed policy, 19 unit tests, 12 GPU tests and all 20 temporal checks. The new turn check measured 64.1 at the doorway. The 4K floor test retained the full crossbar shadow. All 206 rebuilt shader modules passed SPIR-V validation. The [comparison](../build/checks/gi-bright-1214/comparison.json) shows 126/165 visual checks passed and the same 39 failures as the prior 124/163 run. Seven misses are within 10% and 32 are larger. The normal-mapped floor's local error increased from 0.633 to 0.871, then measured 0.656 and 0.645 on repeats. The sunlit transmission view went from 0.305 to 0.527 and measured 0.277 on repeat. The existing PG04 roughness 0.15 tile exceeded its mean FLIP limit by 10.6% in the suite and by less than 10% in both repeats. All thresholds are unchanged for existing checks.

## World cache, reflection coverage and translucent sorting, December 14

The [editor capture](../build/checks/gi-pass-1214/graph.png) for the original 1920 × 1080 New Sponza opening view shows 50 live passes and zero culled. This is down from 58 immediately before this change and 65 at the start of refinement. The [pass lists](../build/checks/gi-pass-1214/graph-diff.json) include the UI and presentation. The three changes below do not increase the ray count or change the GI quality settings.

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

All ZenApp runs used the Release executable in place on the RTX 5080, Vulkan hardware RT, native screen probes, GPU culling, threaded recording, async compute off and windowed fixed step on a private desktop. Each capture directory retains the executable and input hashes, launch arguments, driver and frame metadata. The [motion comparison](../build/checks/gi-pass-1214/index.html) includes the editor output and full frames. The [graph tests and sorting tests](../build/checks/gi-pass-1214/matrix.log) passed in all four inline or threaded and async on or off combinations.

The [3840 × 2160 profiles](../build/checks/gi-pass-1214/profiles.json) used 64 warm-up frames. Each view has two original runs, isolated changes, two runs with all structural changes and one final run after the sampled-direction correction. The [baseline](../build/checks/asset-load-1213/pass-control-interior/run.json) and [reduced graph](../build/checks/asset-load-1213/pass-steady-interior/run.json) recorded 58 → 50 nodes while held and 84 → 64 during the turn. The latter includes depth-key generation, all sort rounds and `GlossyClamp`. Median ZenApp CPU frame time over moving frames 151–194 was 20.16–20.18 ms before and 20.12–20.14 ms after the structural changes. The final run measured 20.27 ms with a 95th percentile of 20.88 ms. The RDG pool estimate during the turn fell from 1,604,304,576 to 1,430,611,696 bytes. Peak device-local allocation fell from 12,517 to 11,965 MiB. The world cache settled at 262,144 cells before and 2,097,152 after. Capacity responds to memory pressure. These measurements do not establish a whole-frame speedup.

In an isolated [world-cache run](../build/checks/asset-load-1213/pass-world-interior/run.json) at the original 262,144 cells, the median sum of world-cache GPU node timestamps during the turn was 0.61 ms versus 0.79 ms in both controls. A [separate trial](../build/checks/asset-load-1213/pass-query-interior/run.json) with the same capacity and a separate edge list reduced the median `GlossyBounce` timestamp from 1.54–1.56 ms to 0.73 ms. GPU node intervals can overlap. On the 4K PG04 normal-mapped floor and roughness ladder, the combined query path changed the median sum of glossy node times from 6.76 to 6.88 ms and 8.14 to 8.10 ms respectively. These single comparisons are sensitive to the view and run variation.

The editor prepared 27 startup pipelines, previously 36. The [first launch](../build/checks/asset-load-1213/pass-editor/zenapp.log) accepted the previous Vulkan cache but needed 83 seconds from cache acceptance to readiness with the changed shaders and validation enabled. The [next launch](../build/checks/asset-load-1213/pass-warm/zenapp.log) with the saved cache and validation off took 1.3 seconds for that interval. After the sampled-direction change, the [validation run](../build/checks/asset-load-1213/final-pass-editor/zenapp.log) took 27.6 seconds and the [warm launch](../build/checks/asset-load-1213/final-pass-warm/zenapp.log) took 1.2 seconds. This is a startup observation with different validation settings. No Vulkan validation errors were reported. Two existing RDG warnings remain for initialization coverage during scene capture.

### Motion checks

The [paired 1920 × 1080 captures](../build/checks/gi-pass-1214/motion.json) all retained 2,097,152 cache cells. Each count spans the same 24 pairs, with point light 3 at intensity 100. The isolated measure requires a change over 16 in luminance and over 64 in contrast to the eight-neighbor median, with both neighbor ranges under 32. The raw count includes every luminance change over 64. The columns give both runs.

| Camera | Isolated before | Isolated after | Raw before | Raw after |
| --- | ---: | ---: | ---: | ---: |
| Fast turn | 5 / 5 | 7 / 5 | 171 / 203 | 186 / 141 |
| Sideways walk | 10 / 10 | 10 / 11 | 168 / 171 | 159 / 171 |
| Fast turn, 6× GI | 46 / 44 | 42 / 45 | 2,766 / 2,812 | 2,818 / 2,855 |

The hold had zero events over 64. The [opening camera](../build/checks/gi-bright-1214/opening-finalPass.json) also had none during motion, with 10 changes over 40 against 9 before. The frame 150 mean absolute channel difference against the pre-change opening was 0.00132 on the 8-bit scale, with a maximum of 4. The tracked brick wall, floor and ceiling stayed below 40 even in the 6× GI turn. The doorway still exceeded 160. The strongest isolated changes still occur at (907, 587) on the walk and (351, 1045) on the turn in frames 171 and 177. The isolated count rose slightly in the regular turn and walk. At 6× GI the isolated count fell slightly while raw changes rose. The pass reductions do not solve flicker.

The first [PR run](../build/checks/gi-pass-1214/pr/visual/report.html) passed policy, 19 unit tests, 12 GPU tests and all 20 temporal checks. It passed 125 of 165 visual checks versus 126 before. The only difference in pass status was the intermittent PG03 sunlit glass slab. Its FLIP 99th percentile measured 0.3315 against the 0.3000 limit and [0.2625 on repeat](../build/checks/gi-pass-1214/bays/report.html). On the previous build it measured 0.2235 in the suite and 0.5449 on repeat.

The [final visual run](../build/checks/gi-pass-1214/final/visual/report.html) after the sampled-direction correction passed 127 of 165 checks, including all 20 temporal checks and all 11 transmission and media checks. [Compared with the previous build](../build/checks/gi-pass-1214/final-comparison.json), the PG04 roughness 0.15 tile changed from failing to passing. All 38 remaining failures also failed before. Seven missed their limits by 10% or less and 31 by more than 10%. The latter include specular materials, glass, the normal-mapped floor and foliage. The sunlit glass slab passed on this run. All thresholds are unchanged. All 84 changed SPIR-V modules passed validation.

## Reflection coverage during camera motion, December 14

The [frame comparison](../build/checks/gi-motion-1214/index.html) shows the same view on the outward and return paths. The [measurements](../build/checks/gi-motion-1214/comparison.json) contain the values from both runs of the immediately preceding build and both runs of the revised shaders. All four used the same Release ZenApp executable, setup, scene and camera-path hashes. The camera matrices matched for each pair. Captures used the RTX 5080 on a private desktop at 1920 × 1080, Vulkan hardware RT, threaded RHI, async compute off, 2,097,152 cache cells and light 3 at intensity 100. The opening path used the original lighting.

### Causes and changes

- At (351, 1045) on the turn, [frames 171 and 177](../build/checks/asset-load-1213/bright-traceA-interior-turn_gi/zenapp.log) had no reusable history. The glossy lattice sampled that exact pixel, giving it a bilinear weight of one. The spatial filter retained only 0.0374 observations per kernel footprint. The two 6× GI rays returned luminance 0.20 and 12.46. In a [separate lighting trace](../build/checks/asset-load-1213/bright-traceB-interior-turn_gi/zenapp.log) the brighter ray reached material 19. The diffuse part was 2.345 of 2.627 before the 6× gain. The paired direct cone contributed zero at the receiver. This was a poorly sampled primary hit. No extra secondary bounce was needed to produce it.
- The [specular gather](../ZenRender/Shaders/VoxelGI/screen_probe_gather_specular.glsl) now uses the observation mass already passed through both spatial filters. For a sparse isotropic glossy footprint the directional probe supplies the missing fraction in proportion to the overlap of the two GGX lobes. A fully supported footprint keeps the original blend. The history of the fine estimate is limited by both spatial support and observation mass. Mirrors and anisotropic lobes keep their dedicated paths.
- At (907, 587) on the walk, [frame 171](../build/checks/asset-load-1213/bright-traceA-interior-walk/zenapp.log) carried a dim reflection with reprojected mass 0.0065. Frame 177 had neither a probe center in the old kernel nor valid history. Its [single ray](../build/checks/asset-load-1213/bright-traceB-interior-walk/zenapp.log) hit material 11 with luminance 26.57. A [compatible adaptive probe](../build/checks/asset-load-1213/bright-traceD-interior-walk/zenapp.log) was 2.38 spacings away vertically. The new gather integrates the cubic kernel over a cell and projects the actual probe anchor into the current view. It combines compatible outer taps with their weights inside the existing five-by-five tile search. Zero diffuse point support no longer rules out directional coverage. Surface identity and plane tests still apply.
- At (935, 585) on the walk, a [single history tap](../build/checks/asset-load-1213/bright-traceF-interior-walk/zenapp.log) covered only 0.00224 of the footprint after plane weighting. Its mass of 0.00000012 was normalized to the entire reflection. With no current observation, the [reflection history](../ZenRender/Shaders/VoxelGI/screen_probe_reflection_history.glsl) now requires the same quarter-footprint coverage as diffuse reprojection during motion. The stationary retention rule remains intact.

No additional passes, ray samples, image resources or scene-specific rules were added. A diagnostic changing adaptive probe placement left the walk flash intact and was discarded. All [eight modified shader modules](../build/checks/gi-motion-1214/modules.json) passed SPIR-V validation. Diagnostic shader builds stayed under the capture directory and were removed from the live shader set after each run.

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

Policy, [19 unit tests](../build/checks/gi-motion-1214/pr/ctest-unit.log) and [12 GPU tests](../build/checks/gi-motion-1214/pr/ctest-gpu.log) passed. The [PR visual suite](../build/checks/gi-motion-1214/pr/visual/report.html) passed 126 of 166 checks. All 21 temporal checks passed. The turn measured 49.8 at the door and 41.0 at the lower-left detail. The walk measured 44.5. The moving wall test measured 5.6 levels of changing-dot contrast versus 27.5 previously. Stationary bright wall drift increased from 2.1 to 3.4 against an 8-level limit.

The [comparison](../build/checks/gi-motion-1214/suite-diff.json) lists 40 failed checks. There were 31 misses larger than 10% and nine within 10%. The count of larger misses held steady. The studio glass slab moved below 10% while the studio lantern cap moved above it. The cap had a FLIP 99th percentile of 0.3230 before and 0.3327 after, against 0.3000. Focused repeats measured [0.3235 before](../build/checks/gi-motion-1214/old-light/report.html) and [0.3245 after](../build/checks/gi-motion-1214/light/report.html).

Two previously passing checks missed their limits this time. The sunlit glass slab had a FLIP 99th percentile of 0.3175 versus the 0.3000 limit, then [passed with 0.2736](../build/checks/gi-motion-1214/repeat-PG03/report.html). The roughness 0.15 tile had a mean FLIP of 0.0955 versus 0.0950. Two repeats measured [0.0960](../build/checks/gi-motion-1214/repeat-PG04/report.html) and [0.0943](../build/checks/gi-motion-1214/repeat2-PG04/report.html). Repeating the same view with the exact preceding shader hashes gave [0.0952](../build/checks/gi-motion-1214/old-PG04/report.html) and [0.0915](../build/checks/gi-motion-1214/old2-PG04/report.html). Both sets straddle the limit. A small accuracy cost on this tile remains possible. No existing thresholds changed.

The [4K comparison](../build/checks/gi-motion-1214/4k.json) uses Release ZenApp with 64 warm-up frames and two runs per build. The captures match on setup, asset, camera, executable, 3840 × 2160 render and framebuffer dimensions, 2,097,152 cells, GPU culling and disabled async compute. The graph held at 50 passes while still and 64 moving. Peak device-local allocation was 12,579,510,432 bytes in all four runs. During frames 151–194 the rough specular gather GPU timestamp median was 2.11–2.12 ms before and 2.09–2.12 ms after. The mixed glossy gather was 0.79–0.83 ms before and 0.78 ms after. Median CPU frame time was 20.27–20.42 ms before and 20.17–20.23 ms after. These measurements do not establish a whole-frame GPU speedup.

### Further motion findings

In the [revised 6× GI trace](../build/checks/asset-load-1213/bright-traceG-interior-turn_gi/zenapp.log), pixel (1008, 508) retained a reflection of 31.88 from a tap with 87.5% geometric coverage in frame 159. It had no history and measured 0.52 in frame 189. The previous tap's observation mass was only 0.0023. This case passes the footprint test and remains visible on an edge. At (1173, 231), the held rough glossy estimate had 25.4 effective samples and dominated the probe. On return it had one and contributed nothing. At (896, 326) the large change was mainly diffuse. The [revised walk](../build/checks/asset-load-1213/bright-traceG-interior-walk/zenapp.log) still shows a grazing reflection at (1053, 569) and a diffuse change at (854, 548). These traces diagnose separate paths. They do not imply that all visible flicker is resolved.

## Thin surfaces and the first frames of motion, December 14

The [frame viewer](../build/checks/gi-p0-1214/index.html) compares the preceding shaders with the revised build. [Details](../build/checks/gi-p0-1214/details.json) include the held and moving measurements, sample coordinates and results from both runs. The executable, asset, setup and camera hashes matched for each comparison. Release ZenApp ran on the RTX 5080 on a private desktop at native 1920 × 1080, windowed, hardware RT, threaded RHI, async compute off and 2,097,152 world-cache cells. The interior paths use light 3 at intensity 100. The opening path keeps the original lighting.

### What produced the flashes

- [Tracing the incoming rays](../build/checks/asset-load-1213/bright-p0hit-interior-turn_gi/zenapp.log) showed multiple bright hits on material 11 at probe 3543. In frame 158, the [only contributing probe](../build/checks/asset-load-1213/bright-p0dbg-interior-turn_gi/zenapp.log) at (1025, 481) returned specular luminance 33.86. Its geometric normal had a dot product of 0.35 with the receiver. Frame 159 reprojected that value onto (1008, 508). The previous surface covered 87.5% of the footprint, so changing the history coverage threshold alone would miss this case.
- The [surface agreement function](../ZenRender/Shaders/VoxelGI/screen_probe.glsl) now accounts for uncertainty in crease orientation using the length of the chord and the change in normal. Parallel planes retain their previous tolerance. Reflections have a narrower angular weight because a small normal rotation can turn the reflection through twice the angle. Applying the entire correction as a sixteenth power lost every direction at (1051, 614), where the [normal dot products](../build/checks/asset-load-1213/bright-p0FinalDbg-interior-turn/zenapp.log) were below 0.0005. The final weight keeps the diffuse cosine term and applies the additional falloff in the tangent plane of the bisector. It matches the small-angle response and avoids that underflow. The door-edge patch changed by 84.4 levels in the first trial and 5.1–10.1 in the final captures. The [specular gather](../ZenRender/Shaders/VoxelGI/screen_probe_gather_specular.glsl) uses its own accumulated weight in reflection history. At (1053, 569) on the [walk](../build/checks/asset-load-1213/bright-p0dbg-interior-walk/zenapp.log), the incoming tap had weight 0.000000015 but the diffuse pass supplied 0.00926. If the inner footprint represents less than one ray per covered probe batch, the gather now checks the existing outer ring.
- At (1173, 231), one neighboring rough sample covered 26% of the footprint. Its effective count was 24.2 after the hold and one on return. Scaling all weights leaves effective sample count unchanged. [Rough reflection reconstruction](../ZenRender/Shaders/VoxelGI/screen_probe_reflection_history.glsl) now counts only the fraction represented at this receiver and bounds the replacement fraction by coverage. The reprojected footprint also has to pass the existing quarter-area test when a current observation exists. A [trial](../build/checks/asset-load-1213/bright-p0dbg2-interior-turn_gi/zenapp.log) showed why this matters. At (1156, 283) only 9.5% of the old footprint survived but it overwhelmed a current weight of 0.0000664.
- At (854, 548) and (859, 564), a single adaptive probe supplied most of the diffuse lighting. On its second visit [two grazing rays](../build/checks/asset-load-1213/bright-p0hit-interior-walk/zenapp.log) reached a brightly lit floor. [Cold probes](../ZenRender/Shaders/VoxelGI/screen_probe_sampling.glsl) now index their initial sequence by observation age. A new visit to an identical anchor starts at the same phase. Relocated anchors can still have a different scramble. Learned proposals keep advancing with the global frame, and single-frame integration retains its configured phase.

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

The walk crossed the isolated threshold once at (1027, 590) in the first final run. The grazing reflection at (1047, 585) still changed by about 80 levels. The normal turn had no isolated events above the threshold but the peak change on a high-contrast edge exceeded 100 in both runs. At 6× GI the tracked doorway peak fell from 117–119 to 85–87. The [diagnostic trace](../build/checks/asset-load-1213/bright-p0ReleaseDbg-interior-turn_gi/zenapp.log) at (1328, 260) found no current diffuse sample on either visit. Only the return had reprojected lighting. The same pattern appeared at (974, 387) in the [opening view](../build/checks/asset-load-1213/bright-p0FinalDbg-opening-normal/zenapp.log).

In one intermediate held turn, (1424, 342) moved from 58 to 1. The preceding build displayed the same two values on the held and return views. The traced surface had zero roughness, outside the rough-sample blend. The jump did not reproduce with diagnostics enabled or in either final hold. It is unconfirmed whether the mirror path is stable. The largest adjacent-frame changes during frames 127–150 in the two final runs were 2.1 and 3.1 on the turn, 5.2 and 10.6 on the walk, and 3.7 and 14.2 on the boosted turn.

The [final walk trace](../build/checks/asset-load-1213/bright-p0ReleaseDbg-interior-walk/zenapp.log) separates two remaining issues. At (1027, 590) the new estimates of reflected luminance were 0.0420 and 0.0425. Reprojection changed the first to 2.73. At (1047, 585) the estimates already differed at the probe, 1.31 and 0.073. The [final turn trace](../build/checks/asset-load-1213/bright-p0ReleaseDbg-interior-turn/zenapp.log) confirmed stable current reflection estimates of 0.058 and 0.061 at (844, 661), but the first frame acquired a history value of 3.29. The [boosted trace](../build/checks/asset-load-1213/bright-p0ReleaseDbg-interior-turn_gi/zenapp.log) shows the opposite problem at (958, 593). A dark history replaced a bright current observation. Both signs of the error matter for an energy-preserving fix.

### Validation and cost

All [13 changed modules](../build/checks/gi-p0-1214/modules.json) passed SPIR-V validation. Policy checks, [19 unit tests](../build/checks/gi-p0-1214/final/ctest-unit.log) and [12 GPU tests](../build/checks/gi-p0-1214/final/ctest-gpu.log) passed. The [full PR visual run](../build/checks/gi-p0-1214/final/visual/report.html) passed 126 of 166 checks, including 20 of 21 temporal checks and every New Sponza check. The turn measured 18.8 on the rough reflection, 4.9 at the door edge and 49.6 on the silhouette. The walk measured 43.4 for the grazing reflection and 17.7 for the diffuse patch. The [comparison](../build/checks/gi-p0-1214/suite-diff.json) shows 39 persistent failures, one new failure on the stationary material wall and one new pass on the roughness 0.15 tile. Seven failures were within 10% of a limit and 33 were outside it, up from 31.

The stationary material-wall check failed on the nonuniformly scaled slab in frames 7–8. Its worst 6 × 6 patch changed by 2.59 levels against a limit of 2. All six focused checks passed on repeat. The previous shader hashes measured [1.33](../build/checks/gi-p0-1214/wall-control1/report.html), [1.24](../build/checks/gi-p0-1214/wall-control2/report.html) and [0.96](../build/checks/gi-p0-1214/wall-control3/report.html). The revised shaders measured [1.69](../build/checks/gi-p0-1214/wall-shipped1/report.html), [1.90](../build/checks/gi-p0-1214/wall-shipped2/report.html) and [1.44](../build/checks/gi-p0-1214/wall-shipped3/report.html). The miss did not repeat, but the higher drift did.

Two existing transmission failures exceeded 10% in this run. On the studio beer glass slab, mean FLIP rose from 0.0971 to 0.1051 against 0.0950. A [focused control](../build/checks/gi-p0-1214/controlSlab2/report.html) and [final repeat](../build/checks/gi-p0-1214/releaseSlab2/report.html) measured 0.0980 and 0.1038. This is a small repeatable accuracy loss. The sunlit slab's FLIP 99th percentile moved from 0.3175 to 0.3368 against 0.3000, but the focused control and repeat measured 0.4297 and 0.3217. The direction did not repeat.

The [isolated shader comparisons](../build/checks/gi-p0-1214/slab-cases.json) used the revised build with one set of previous shader binaries at a time. Restoring the old probe proposal gave a studio mean FLIP of 0.0980. Restoring only diffuse gathering gave 0.1011. Restoring only the specular gather shaders gave 0.0942 and both slab checks passed on that run. A separate trial starting cold sampling at index zero still measured 0.1027 on the studio slab. These single trials narrow the investigation but do not identify one cause. The production build retains the motion corrections.

The [4K measurements](../build/checks/gi-p0-1214/4k.json) used two runs per version, 64 warm-up frames and matched Release ZenApp, asset, setup, camera, framebuffer and render resolution of 3840 × 2160. The graph kept 50 passes at rest and 64 in motion. Peak device-local allocation stayed at 12,579,510,432 bytes. During frames 151–194, median rough specular gather GPU timestamps changed from 2.09–2.12 ms to 2.17–2.35 ms, mixed glossy gather from 0.78 ms to 0.85–0.99 ms and uncovered shading from 1.08 ms to 1.17–1.42 ms. Median CPU frame time changed from 20.17–20.23 ms to 20.18–20.75 ms. The GPU intervals may overlap. These data show additional cost in the reflection passes.

## Reflection confidence on moving surfaces, December 14

The [camera comparison](../build/checks/gi-history-1214/index.html) shows both visits to each receiver, with [trial records](../build/checks/gi-history-1214/trials.json) and [per-pixel results](../build/checks/gi-history-1214/details.json). Each interior path used two runs of Release ZenApp on the RTX 5080 on a private desktop. The before and after executable, setup, scene and camera hashes matched for each path. The framebuffer and render extent were 1920 × 1080, windowed, hardware RT, threaded RHI, async compute off. Light 3 was at intensity 100 in the interior. Raw events exceed 64 levels of 8-bit luminance across 24 matched pose pairs. The isolated count uses the eight-neighbor contrast test above.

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

At (1027, 590) the [walk trace](../build/checks/asset-load-1213/bright-p0ReleaseDbg-interior-walk/zenapp.log) showed fresh reflection estimates of 0.0420 and 0.0425. Only 41% of the old footprint survived at frame 153, yet its weight of 0.109 outweighed the current 0.000000544 by about 200,000 to one. The [turn trace](../build/checks/asset-load-1213/bright-hmTrace-interior-turn/zenapp.log) showed a dark history replacing a bright observation at (958, 593).

- [Reflection history](../ZenRender/Shaders/VoxelGI/screen_probe_reflection_history.glsl) now bounds reprojected mass and scales its radiance by the same fraction. Repeated observations of mass m with retention t contribute at most m × t / (1 − t) from earlier frames. The estimate of t accounts for surviving area, the existing decay and independent reprojection, and the fraction of a full observation represented over the window. Below one ray of support the bound blends in a window of observations weighted by ray coverage. A [diagnostic build](../build/checks/asset-load-1213/bright-hmTraceF-interior-turn_gi/zenapp.log) showed why. At (649, 887) one dominant probe supplied luminance 0.23 outbound and 2.39 on return. At (742, 1074) the only probe supplied 1.62 and 0.117. Discarding nearly all history exposed the noise in both cases. A true miss retains the existing policy.
- During reprojection the [specular gather](../ZenRender/Shaders/VoxelGI/screen_probe_gather_specular.glsl) checks the existing outer ring if the inner estimate represents less than one ray over the whole window. At (952, 582) the diffuse footprint shrank from 0.000883 to 0.00000268. A single directional tap of weight 0.000000232 passed the old relative test, skipping the outer ring on only one visit. The incoming luminance changed from 0.104 to 7.47. The revised search can increase lookups. It adds no rays, passes, textures or dispatches.
- Diffuse accumulation stays unchanged. On the [walk](../build/checks/asset-load-1213/bright-hmTraceW-interior-walk/zenapp.log), the same single diffuse probe at (1149, 594) returned 0.394 and 0.0155. Its weight rounded to zero in FP16 on both visits. Prioritizing this observation over history exposed a new 67-level jump.
- The rough path resolves incident radiance before subtracting escaped sky once. Previously it subtracted the sky, added it back for reprojection, then subtracted it again. The mixed glossy path still processes separate estimates.

### Remaining changes

The [full-frame comparison](../build/checks/gi-history-1214/tails.json) uses run A of the original shaders as its reference. On the turn and walk at standard GI intensity there were no cases where a change below 32 became a change above 64 on either new run. In the boosted turn, some changes still increased. At (649, 887) the two original changes were 9 and 11 levels, the first correction gave 70 in both runs and the final version gave 35 and 36. At (742, 1074) the corresponding values were 29 and 29, then 69 and 67, then 37 and 34. At (973, 562) a change of 23–27 became 62–67. These are regressions despite the lower totals.

At 6× GI the tracked brick wall and floor stayed under 14 and 6 respectively. The ceiling peaked at 25.5–26.5 compared with 24.7–24.8 before. The doorway peak remained around 87. The missing-coverage case at (1328, 260) and the variable probe at (1047, 585) remain. The held turn's worst adjacent-frame change rose from 2.1–3.1 to 14.6–16.5 at (1443, 285). One intermediate run reproduced a 57-level jump at the previously identified mirror pixel (1424, 342). The motion weighting is inactive in a stationary view. The source of the mirror variation remains unresolved.

### Cost and validation

The [4K measurements](../build/checks/gi-history-1214/4k.json) use the matched 3840 × 2160 Release ZenApp path with 64 warm-up frames and 2,097,152 cache cells. Pass counts remained 50 at rest and 64 during motion. Peak device-local allocation stayed at 12,579,510,432 bytes. Across two runs, median GPU time for the held rough pass was 1.96 ms before, [2.09 ms for the first correction](../build/checks/gi-history-1214/first-4k.json), [1.96 ms after removing the redundant sky calculation](../build/checks/gi-history-1214/rough-experiment.json) and 1.96 ms in the final build. During frames 151–194, the rough gather measured 2.17–2.35 ms before and 2.17 ms after, mixed glossy gather 0.85–0.99 ms before and 0.85–0.86 ms after, and uncovered shading 1.17–1.42 ms before and 1.18–1.19 ms after. Median moving CPU frame times were 20.18–20.75 ms before and 20.62–20.63 ms after. These ranges do not demonstrate a whole-frame speedup.

All [eight changed modules](../build/checks/gi-history-1214/modules.json) passed SPIR-V validation. Policy checks, [19 unit tests](../build/checks/gi-history-1214/ship/ctest-unit.log) and [12 GPU tests](../build/checks/gi-history-1214/ship/ctest-gpu.log) passed. The [PR visual suite](../build/checks/gi-history-1214/ship/visual/report.html) passed 128 of 166 checks including all 21 temporal checks. The added PG06 regions measured 28.8 for bright history, 41.4 on the neighboring edge, 37.5 for dark history and 24.1 on the walk. The [comparison](../build/checks/gi-history-1214/suite-diff.json) shows no new failures. Eight existing failures were within 10% and 30 exceeded a limit by more than 10%. The sunlit beer glass and the stationary material wall passed this run. Both have varied between runs.

## 14 December 2026 · Probe coverage, silhouettes and mirror lighting

The [matched camera comparison](../build/checks/gi-probes-crease-1214/index.html) uses the two previous `hmShip` runs and two Release captures with the revised shaders. The RTX 5080 ran ZenApp with hardware RT enabled and async compute disabled on a private desktop. The interior runs set light 3 to 100. Each 1920 × 1080 path uses 128 warm-up frames, a held camera through frame 150 and a return from frame 174. Counts measure changes in 8-bit display luminance above 64 over 24 pairs with identical projection and view matrices. A pixel can contribute more than once. An isolated event requires a luminance change above 16, a change in contrast to the eight neighbors’ median above 64 and a neighbor range below 32 on both visits.

### What the traces showed

- **Cold probes.** In the [proposal trace](../build/checks/asset-load-1213/bright-zpFirst-interior-turn_gi/zenapp.log), a probe inherited a fraction of a frame and skipped its first quadrature on one visit. A retained position could then jump directly to the age of a much older chain. [Proposal scheduling](../ZenRender/Shaders/VoxelGI/screen_probe_proposal.glsl) now advances the stored sequence at a retained position. A relocated probe still uses retained energy for its ray budget. If it is still cold, it starts the sequence at its new world anchor. The existing proposal word stores whole observations. History settings and the maximum batch count are unchanged.
- **Missing coverage.** [Adaptive placement](../ZenRender/Shaders/VoxelGI/screen_probe_place.comp) now checks whether any base in the existing stencil can contribute through the diffuse gather. It spends the existing slot on a receiver with no such support before refining an already lit crease. Prioritizing every strict plane mismatch instead caused 40 large changes on the turn. At (1328, 260), the [first trace](../build/checks/asset-load-1213/bright-zpDeep-interior-turn/zenapp.log) showed zero current diffuse mass on both visits. The [placement trial trace](../build/checks/asset-load-1213/bright-zpGuides-interior-turn/zenapp.log) showed 0.019 on both. The first ranking change lost an important contact on the lantern when two candidates were both uncovered. In the [placement trace](../build/checks/asset-load-1213/bright-zrProbe-interior-turn/zenapp.log), tile 1632 chose (1153, 209) on the larger patch over (1157, 223) on the crease. This left pixel (1174, 230) with a directional weight of only 0.000000245. Its region failed PG06 at 66.9 levels. The final rule preserves the area and contact score within each coverage group.
- **Partial history.** At (879, 607), the current diffuse values were 0.109 and 0.108. The return frame inherited 2.41 from a partial footprint. A single reflection tap supplied 6.55 against a fresh 0.11. [Diffuse history](../ZenRender/Shaders/VoxelGI/screen_probe_history.glsl) bounds the old mass of a partial footprint by what the observations can sustain. A true absence of current coverage, identified separately from weight rounding to zero, needs a complete footprint for moving reprojection. At (974, 387) on the opening camera this prevents a single tap of mass 0.0000018 from lighting an unsupported pixel. Both visits remain unlit there. [Reflection history](../ZenRender/Shaders/VoxelGI/screen_probe_reflection_history.glsl) gives sub-ray estimates extra support only when all four bilinear taps are valid.
- **Direct reflections.** At (1690, 762), the direct cone gave about 8.2 on both visits. The stochastic blend reduced its contribution to 6.87 after the hold and 0.188 on return. [Specular reconstruction](../ZenRender/Shaders/VoxelGI/screen_probe_gather_specular.glsl) now applies the material transition to the direct cone independently of history loss. Mirror refinement uses the reflected hit distance spread, hit or miss state and surface guides. Estimated luminance no longer switches a stationary pixel between edge tracing and interpolation.
- **Secondary mirror lighting.** The [fixed camera trace](../build/checks/asset-load-1213/bright-zpSec-interior-turn_gi/zenapp.log) at (1443, 285) kept the same position and cache slot 122429. Its direct record changed from 11.05 to 16.58. That one cache entry controlled the entire secondary sample. A trial evaluating visibility at the exact endpoint [returned nearly 80,000](../build/checks/asset-load-1213/bright-zpCase-interior-turn/zenapp.log) near the lamp. One point was unrepresentative of the broad angular stratum. Even with the projected area correction this variant created ten pixels above 128 on the grille where neither earlier run had any. The [final endpoint](../ZenRender/Shaders/VoxelGI/ray_hit_lighting.glsl) filters the direct and indirect records over the [same surface footprint](../ZenRender/Shaders/VoxelGI/world_cache.glsl), fills missing support from the parent and normalizes both with the same accumulated weight. Keeping the records separate preserves the local specular estimator.
- **Independent rough observations.** The variance estimate previously used a shorter window than the radiance estimate. [Temporal accumulation](../ZenRender/Shaders/VoxelGI/glossy_reflection_temporal.glsl) now measures both over the actual observation age for sparse rough receivers, retaining the original distance filter. Beyond one probe batch, the independent share grows as (effective count − batch size) / effective count. Doubling the batch no longer replaces the entire probe estimate.

### Results and limits

| View | All before | All after | Isolated before | Isolated after | Mean before | Mean after | Held peak before | Held peak after |
|---|---:|---:|---:|---:|---:|---:|---:|---:|
| Turn | 6 / 6 | 0 / 0 | 0 / 0 | 0 / 0 | 1.076 / 1.076 | 1.054 / 1.05 | 16.6 / 14.6 | 1.9 / 2.0 |
| Walk | 4 / 4 | 1 / 0 | 0 / 0 | 0 / 0 | 0.714 / 0.707 | 0.681 / 0.679 | 7.1 / 8.6 | 2.2 / 1.9 |
| Turn at 6× GI | 811 / 737 | 247 / 229 | 6 / 7 | 5 / 10 | 1.925 / 1.921 | 1.871 / 1.869 | 7.2 / 8.1 | 8.8 / 3.0 |

The means cover every pixel and all 24 pairs. Held peaks are the largest changes between successive frames 127–150. The [trial results](../build/checks/gi-probes-crease-1214/trials.json) include rejected shaders. The [per-pixel comparison](../build/checks/gi-probes-crease-1214/tails.json) lists both improvements and regressions against run A.

- In the normal turn at (1690, 762), changes fell from 99.4 / 100.4 to 2.0 / 2.0. At (879, 607) they fell from 100.4 / 78.0 to 2.9 / 5.4. On the walk, (1915, 317) went from 82.1 / 81.9 to 0.2 / 0.7 and (1047, 585) from 81.8 / 77.9 to 46.4 / 45.5.
- At 6× GI the change at (1328, 260) fell from 121.2 / 119.6 to 10.7 / 10.5. Changes at (649, 887), (742, 1074) and (973, 562) now measure 30.0 / 29.1, 1.9 / 1.9 and 8.2 / 9.6.
- The [grille measurements](../build/checks/gi-probes-crease-1214/mirrors.json) cover x = 1360–1479 and y = 255–488. In the held normal turn the patch peak was 94–95 before, 252 with the rejected exact endpoint and 94 in both final runs. The largest adjacent-frame jump at (1443, 285) fell from 16.6 / 14.6 to 1.9 / 0.0. At 6× GI it reached 2.1 / 0.0. Pixel (1424, 342) stayed constant in these intervals.
- On the opening camera the number of changes over 40 fell from two to zero. Both builds had zero over 64. The [held image comparison](../build/checks/gi-probes-crease-1214/held.json) at frame 150 measured a mean absolute RGB difference of 0.0021 display levels. Five pixels changed by more than 64 in at least one channel. The corresponding normal interior turn figures were 0.130 and one pixel.
- A lower total does not eliminate isolated regressions. The 6× GI runs had 5 and 10 isolated events compared with 6 and 7 before. At (749, 740) a change of 51.0 / 51.3 became 77.6 / 85.4. The [probe trace](../build/checks/asset-load-1213/bright-zpTail-interior-turn_gi/zenapp.log) shows very different current light at the same surface, with a single probe supplying most of the weight. At (1433, 1066) a change of 23 in the first old run became 98 / 97. At (1124, 544) it went from 7 to 102 / 103. Across the frame 102 / 97 boosted changes went from below 32 to above 64. No such transitions occurred on the normal turn or walk. The lantern highlight at (1174, 230) changed by 1.2 / 2.1. It now changes by 5.1 / 2.1. The walk still had one 66-level change at (927, 511) in run A.

### Cost and validation

The [matched 4K Release runs](../build/checks/gi-probes-crease-1214/4k.json) used ZenApp on the same RTX 5080, 3840 × 2160 render and framebuffer, 64 warm-up frames and 2,097,152 world-cache cells. The graph kept 50 passes at rest and 64 in motion. Peak device-local allocation remained 12,579,510,432 bytes. The changes add no ray loops, passes or persistent buffers. The filtered secondary lookup reads additional cache records.

| Median time | Previous two runs | Revised two runs |
|---|---:|---:|
| Held GlossyUncovered, GPU | 1.136 / 1.137 ms | 1.556 / 1.557 ms |
| Moving GlossyUncovered, GPU | 1.180 / 1.187 ms | 1.434 / 1.502 ms |
| Moving rough gather, GPU | 2.166 / 2.166 ms | 2.224 / 2.223 ms |
| Moving frame, CPU | 20.62 / 20.63 ms | 21.55 / 21.98 ms |

CPU frame time includes waits. The GPU rows use per-pass timestamps. They do not isolate every cause of the CPU frame time increase.

The [PG06 motion checks](../ZenTest/Playgrounds/PG06_DynamicTemporal/wall_flicker.py) revisit four additional regions using the existing 64-level limit. The turn measured 7.1 at the direct reflection and 25.9 at the partial history. The previously failing rough reflection measured 17.7. The walk measured 37.6 at the cold probe and 46.4 at the lantern rim.

All [30 changed shader modules](../build/checks/gi-probes-crease-1214/modules.json) compiled and passed SPIR-V validation. The final PR run passed policy, [19 unit tests](../build/checks/gi-probes-crease-1214/ship/ctest-unit.log), [12 GPU tests](../build/checks/gi-probes-crease-1214/ship/ctest-gpu.log) and all 21 temporal checks. The overall [visual suite](../build/checks/gi-probes-crease-1214/ship/visual/report.html) failed at 126/166 compared with 128/166 before. The [comparison](../build/checks/gi-probes-crease-1214/suite-diff.json) shows 38 shared failures and two additional misses. Nine of the 40 misses were within 10% of their thresholds. All limits are unchanged.

- PG04 studio roughness tile r15 measured 0.1009 mean FLIP against a limit of 0.0950. The [focused rerun](../build/checks/gi-probes-crease-1214/repeat-PG04/report.html) passed this check at 0.0934.
- PG03 sunlit closed beer glass measured 0.3707 p99 FLIP against a limit of 0.3000 and [repeated at 0.3407](../build/checks/gi-probes-crease-1214/repeat-PG03/report.html). In [six interleaved controls](../build/checks/gi-probes-crease-1214/glass.json), the exact original shaders scored 0.2797 and 0.3420, the prior placement ranking scored 0.2888 and 0.2881, and the final shaders scored 0.2853 and 0.2872. The original shaders can fail this check too. The source of the variation and the effect of the changes on its frequency remain unresolved.

## Remaining work

1. Investigate single-probe radiance variance on thin geometry at 6× GI, including (749, 740), (1124, 544) and (1433, 1066), and the remaining held cache changes at (1443, 285). Check the walk silhouette at (927, 511). The opening silhouette at (974, 387) still needs real coverage.
2. Investigate the glass slab accuracy and material wall variation alongside the finite-roughness highlight reference, trim, foliage and indirect-lighting errors. Keep the thresholds intact.
3. Profile a miss-heavy mirror view and a large translucent draw list at 3840 × 2160. Check GPU queue overlap, shader time, bandwidth and peak memory before changing more pass boundaries.
