# ZenRender integration record

This record covers the initial extraction through ZenEngine `ec2d4682`. The [scene feature integration](ZenRenderFeatures.md) describes the subsequent switch to `ZenRender::Renderer`.

The [architecture plan](ZenRenderPlan.md) describes the starting code and the extraction sequence. See the [graph guide](https://github.com/proton991/ZenRender/blob/5658903/docs/RDG.md) and [typed renderer guide](https://github.com/proton991/ZenRender/blob/5658903/docs/Renderer.md) for the application APIs.

## Initial revisions

ZenEngine uses [ZenRHI `71aa6dc`](https://github.com/proton991/ZenRHI/commit/71aa6dc), [ZenRender `5658903`](https://github.com/proton991/ZenRender/commit/5658903) and [ZenTest `cf90514`](https://github.com/proton991/ZenTest/commit/cf90514). The default install exports only `ZenRender::RDG`. The engine consumes that target directly. The engine scene renderer still chooses its passes, materials and GI algorithms.

| Optional capability | What the checks exercise |
| --- | --- |
| Renderer | Setup validates typed inputs, connections, formats, capabilities, parameter values, cycles and alternate producers. Two views reuse one definition with independent feature instances. Tests resize one view, bypass a filter and decline a frame. |
| Scene and Features | An application can pass packed geometry and visible indexed draws. The texture copy runs through a native builder or through a configured feature. Draw and copy share one graph. |
| Pipeline preparation | A bounded set of requests reuses a job for the same descriptor. Tests cover cancellation, retry, queue pressure and invalidation of a single shader. The option defaults to off. The existing RHI worker serializes driver calls. Long compilation can delay unrelated submissions. |
| Shader replacement | A generation token protects against late compilation results. Tests retain the prior shader when reflection or preparation fails and cover replacement during a queued frame. File watching, compilation, installation of compiled assets and semantic compatibility remain application responsibilities. |

Two regressions found during review have dedicated checks. A requested result or persistent history that a later feature overwrites now fails before handoff. A static viewport or scissor now contributes its render rectangle to both cache lookup and serialization. Dynamic viewport and scissor together still permit reuse across a resize. Warmup schema 2 rejects schema 1 because the old format could not recover that rectangle. Applications can discard the old data and collect it again.

The optional build passed 51 cases in each of Debug and Release. An independent Release client passed 21 cases using the installed headers and libraries. The final graph-only suite passed 35 cases and the graph with preparation enabled passed 40. ZenRHI passed 162 Core and 82 Vulkan unit cases. Nine ticket cases and five preparation cases also passed 40 consecutive iterations during development. Four offline shader-tool cases covered include resolution, relocation, variants, corruption and failed compilation.

An archive of `5658903` built from scratch against installed dependencies. Its installed headless client passed with just `ZenRender::RDG`. The graph's public links were `ZenRHI::Core` and `ZenFoundation::Foundation`. Both the compute and presentation examples passed in inline and threaded modes. Six additional validated readbacks passed across Debug and Release with optional preparation enabled and Release with it disabled. The tests ran on the RTX 5080. Presentation checks successful presentation only. Compute checks the actual bytes. Evidence is under `build/checks/zenrender-1212/` in `proof-verified/`, `pkg/verified-*`, `pso/` and `shader-verified.log`.

The C++ `RenderPipeline` definition is the boundary for future language work. Syntax, parsers and language tooling remain open. GI refinement also remains open. Select the scene, camera and target artifact with the user before starting that work. No shading algorithm or oracle threshold changed here.

## Graph-only cutover

The first standalone checkpoint is ZenRender `42b4f8c`. Its only exported target is `ZenRender::RDG`. ZenTest `3692532` consumes the same graph through ZenCore and keeps engine integration coverage. The comparison starts at ZenEngine `d98bed19`, ZenTest `f2a16e6`, ZenFoundation `4891003` and ZenRHI `707e843`.

The engine declares passes and owns frame slots, staging payloads, viewport recreation, persistent histories and shader selection. The graph context borrows the executor, owns graph resource state and shares one pipeline cache between preparation and warmup. It distinguishes CPU handoff, native acceptance and GPU completion. The editor can follow the consumer that retained a producer, distinguish repeated instances and inspect content requirements.

## Independent consumers

- The standalone library passed 34 cases in Debug and Release. The cases include a dead compute writer with no allocation or pipeline creation, the same writer retained by a copy to an imported buffer, foreign-device rejection, listener conflicts, delayed submission and extraction.
- A clean archive of the graph-only commit built with installed dependencies. The installed headless consumer passed without ZenEngine, a scene or a Vulkan backend. ZenRHI Core still requires the SDK's SPIRV-Tools library. The engine also configured with installed ZenRender and source checkouts of ZenRHI and ZenFoundation.
- The two examples ran in inline and threaded modes on the RTX 5080. Across source Debug, source Release, installed examples and an installed compute-only client, all 14 runs passed with validation active. Compute verified 256 values. The presentation test verified successful presentation without a pixel oracle.
- An isolated Vulkan warmup test used two fresh executors per mode. The cold graph created one compute PSO. A 48-byte description database warmed one PSO on the second device. Its graph recorded one hit and zero creations, with identical readback. This tests reuse. It makes no startup performance claim. A layout requiring a view to select a subset of depth/stencil aspects is skipped during import and remains available for normal creation.

## Engine verification

The Release build and an isolated Debug build completed using MSVC. Debug used separate shader outputs. The engine test fixture now flushes queued submissions before reading the last accepted graphics and transfer serials. This fixes a race in the threaded staging test. Thirty repetitions passed without adding a production wait.

The Debug run at the renderer integration checkpoint passed 20 unit and policy suites across the main run and a shader-reflection rerun. The scratch build initially lacked the source directory adjacent to the compiled shaders. The rerun used a byte-matched mirror of the 510 shader sources and passed under the original 60-second timeout. The two subsequent fixes for overwritten histories and static rectangles were checked in both standalone configurations and in the integrated Release build.

The Release runs used `ZEN_UPDATE_SUBPROJECTS=OFF`, `ZENTEST_GPU_FULL_MATRIX=1` and the same 1,392 shader files. The initial executable SHA-256 starts with `41c8f92b5077` and the extracted executable with `c590ee5685c2`. The engine executable was rebuilt in place. All four policy checks, all 11 GPU suites and the unit suites passed on both sides. The unit count increased from 17 to 18 with the addition of ZenRender.

Each directory contains revision logs, binary and shader hashes, CTest logs and ZenTest reports. The runner includes the working tree's dirty flag in provenance. The integration runs included the engine changes before their parent commit.

| Evidence directory | ZenRender | ZenRHI | ZenTest | ZenApp SHA-256 prefix |
| --- | --- | --- | --- | --- |
| `baseline/` | In ZenEngine `d98bed19` | `707e843` | `f2a16e6` | `41c8f92b5077` |
| `after/` | `47b85ce` | `707e843` | `3692532` integration sources | `c590ee5685c2` |
| `final/` | `84e18e7` before the two review fixes | `71aa6dc` | `3692532` | `acb50f938991` |
| `verified/` | `5658903` | `71aa6dc` | `cf90514` | `9fc4e617b979` |

### Images and controls

**The PR tier failed on visuals in all four runs.** The table reports passing checks. All four policy suites, all 18 unit suites, all 11 GPU suites and all three PG08 performance and memory checks passed at the published revisions.

| Playground | Original | Extraction | Before review fixes | Published |
| --- | ---: | ---: | ---: | ---: |
| PG01 furnace | 22/22 | 22/22 | 22/22 | 22/22 |
| PG02 Cornell | 14/14 | 14/14 | 14/14 | 14/14 |
| PG03 materials | 42/71 | 42/71 | 42/71 | 42/71 |
| PG04 reflections | 6/14 | 5/14 | 6/14 | 6/14 |
| PG05 HDR sun | 12/13 | 12/13 | 12/13 | 12/13 |
| PG06 temporal | 18/18 | 17/18 | 18/18 | 17/18 |
| PG07 transmission | 11/11 | 11/11 | 11/11 | 11/11 |
| **Total** | **125/163** | **123/163** | **125/163** | **124/163** |

All 38 baseline failures persisted. Two more checks failed on the extraction run. The build before the review fixes matched all baseline check outcomes. The published build had one extra failure in PG06. All 205 corresponding floating-point image pairs matched on inputs and runtime metadata in each comparison. None were bit-identical. See `visual-comparison.json`, `final-visual-comparison.json` and `verified-visual-comparison.json` for each pair.

To investigate the two changes, the control rebuilt ZenCore, ZenUI and ZenApp from `d98bed19` against the original dependencies. It used the same Release flags, generated version metadata from the current build and the same shader set. The control linked directly to the canonical ZenApp path. Its executable hash starts with `2350955549a8`. Source and link inputs are in `control/compile.json`. No threshold changed.

| Check | Limit | Baseline | Extracted | Further failures on the control | Further failures on the extraction |
| --- | ---: | ---: | ---: | ---: | ---: |
| PG04 roughness ladder, studio, `tile_r15` mean FLIP | 0.095 | 0.09422 | 0.09676 | 1/5 | 1/5 |
| PG06 static material wall, `slab_non_unit_scale` peak patch in 8-bit levels | 2 | 1.839 | 2.181 | 1/5 | 1/3 |

The published PR run measured 5.066 on the static PG06 slab, above both the 2.0 limit and the largest static control observation of 2.687. All five targeted repeats on the published sources passed the static check, with peaks of 0.880 to 1.447. One of those repeats failed the moving slab check. The control also failed the moving slab once and failed a different moving region once.

The controls establish pre-existing variation. The sample sizes cannot rule out a change in frequency or severity. The full visual tier remains red. Values and hashes are in `verified-thresholds.json`, with both static and moving cases in the individual `*-PG06-*/report.json` files. GI refinement remains a separate task.

### Matched graph captures

The full-detail diagnostic builds enabled transfer rows and increased capture limits. The original, extraction and published builds each recorded 224 executions with no missing node rows, no omitted diagnostics or dependency details and no Vulkan validation errors. These comprised 83 staging uploads, one environment preprocessing graph with 205 nodes, one transfer-only frame graph and 139 frame graphs. For each stream the recorded counts, node order and labels, queue assignment, group dependencies, barrier counts and pool sizes matched. See `snapshot-comparison.json`, `verified-snapshot-comparison.json` and each `snapshot.complete.log`. The diagnostic builds were excluded from timing measurements.

### 4K timing

`tools/profile_hybrid_gi.py` ran New Sponza with hardware screen probes, fixed step, GPU culling, threaded RHI, fullscreen, VSync off and no UI. The RTX 5080 used driver 621.47. Nsight requested base clocks. All ten runs verified 3840 × 2160 framebuffer, render and GI extents. Each warmed 192 frames and captured 48 frames. Each timing cell contains the two run results in milliseconds.

| Revision | Async compute | GPU median | GPU p95 |
| --- | --- | ---: | ---: |
| Original | Enabled | 23.735, 23.069 | 30.008, 30.178 |
| Extraction | Enabled | 23.616, 23.643 | 30.567, 30.949 |
| Published | Enabled | 24.080, 24.544 | 27.991, 28.244 |
| Original | Disabled | 24.897, 24.739 | 25.881, 25.207 |
| Extraction | Disabled | 24.912, 24.831 | 25.952, 25.480 |

The published async runs had higher medians and lower p95 values than the original. Two runs per revision cannot isolate a cause. The final pair repeated the async-enabled configuration only. After the diagnostic capture, relinking the ordinary objects to the original ZenApp path produced SHA-256 prefix `4186e56deb39` for this pair and the final PG06 repeats.

The measured frame had 65 live nodes and zero culled nodes. These cover the entire frame, including 19 ScreenProbe-labelled nodes. The queue plan had 13 groups with async enabled and one with it disabled. The application reported 12,484.878 MiB of peak allocated GPU memory in every run. The published pair matched baseline inputs, queue topology and resource counts. Some Nsight periodic counter samples were dropped. The counters cannot support a precise overlap comparison. See `verified-traces.json` and `verified-queue-health.json`.

The async captures showed higher CPU preparation times after extraction. Separate matched runs without Nsight measured CPU costs with async compute enabled. The published code uses a private lookup keyed by immutable shader binding names. The public ZenRHI lookup still accepts `std::string_view`. Each cell contains the two run medians in milliseconds.

| CPU metric | Original-source control | Extraction | Published |
| --- | ---: | ---: | ---: |
| Preparation | 3.200, 3.194 | 3.062, 3.373 | 3.136, 3.115 |
| Recording | 4.572, 4.757 | 4.378, 4.789 | 4.699, 4.840 |
| Submission | 0.109, 0.121 | 0.097, 0.122 | 0.079, 0.072 |
| RHI wait | 6.890, 8.368 | 7.273, 6.907 | 6.876, 6.066 |
| Translation | 1.069, 0.827 | 1.048, 1.098 | 1.114, 1.286 |

The median caller-blocked time was zero for all six runs. CPU and GPU work overlap. The run pairs do not establish a speedup. The full traces, hashes, arguments and summaries are in the `*-sp-*` and `cpu-*` directories, `traces.json` and `queue-health.json`.
