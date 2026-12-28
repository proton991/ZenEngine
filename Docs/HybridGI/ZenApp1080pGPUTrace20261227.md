# Native 1080p GPU Trace on RTX 5080

For the projected sky blocker build, see the [28 December latency and coherence measurements](ZenApp1080pLatency20261228.md).

On 27 December 2026, the moving atrium spent **5.37 ms** in the two per-pixel ray pipelines alone. Diffuse lighting made the most visibility queries. Specular lighting had the largest local-memory traffic. Both ran short of ready warps. A scheduling control moved most of the apparent tile-classification delay to another dispatch. This made separating the reconnection queries from first-hit lighting the first intervention to test.

## Capture and measurement

The Release [ZenApp build](../../build/checks/fps1080/axref.json) used the cone-guide split after the 1,200-frame comparison, 360-frame floor return and 24 focused GPU checks. Its SHA-256 was `2f7b58f6b428fbe2e55df4176a966ac860a6f62339d5c3e07ffc2c2b89833650`. The same executable path, shader set, setup content and animated camera files were checked for all launches of this build. GPU Trace used [profile_hybrid_gi.py](../../Tools/profile_hybrid_gi.py), Nsight Graphics 2026.3.1, driver 621.47 and a GeForce RTX 5080 on Windows 11. The GPU clocks were unaltered. Each run used a fresh process, 128 warm-up frames at the first pose and a trigger after 263 presents. Each window covers 16 moving frames, nominally route frames 136–151. Use the full paths for acceptance. Frame-triggered sampling does not identify the camera pose independently.

The recorded framebuffer, render and GI extents were all 1920×1080, windowed. Vulkan ran threaded with hardware RT, GPU culling, fixed time steps, no UI, no VSync and async compute disabled. The runs kept 1 spp per lobe, temporal ReSTIR, specular GI, hash-grid cache, combined REBLUR and native TAA. No upscaling or generated frames. An earlier launch hit a ReShade loader error and was discarded. Both overlay layers were disabled for these captures.

Top-Level Triage and the real-time shader profiler ran together. Warp-state sampling interval was 4,096 cycles. Hardware events and multi-pass collection were off. No dropped-sample warning appeared. All times in this first table are instrumented GPU frame times, in ms. The p95 is the tool export over this short window.

| Route and launch record | Trace SHA prefix | Setup / camera SHA prefixes | Metrics | Mean | Median | p95 | Clock MHz | SM / RT % | DRAM GB/s |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| [NewSponza atrium](../../build/checks/fps1080/trace/axisT/Hall-pm/tracecheck.json) | 7f305d3ecd2a67 | 5cd2296897f7 / fa842fccafe6 | 730 | 11.633 | 11.549 | 12.283 | 2997 | 32.9/17.6 | 359.0 |
| [NewSponza floor](../../build/checks/fps1080/trace/axisT/Sponza-pm/tracecheck.json) | 7ea622d3359cc9 | a629f0a66943 / b64293dbaefd | 730 | 10.602 | 10.502 | 11.365 | 2995 | 34.2/17.8 | 330.9 |
| [BistroExterior](../../build/checks/fps1080/trace/axisT/Bistro-pm/tracecheck.json) | 983e2c8006e78e | 202102215aff / 1b895d79e818 | 716 | 10.438 | 10.263 | 10.933 | 2977 | 30.6/20.9 | 323.9 |

Each local capture folder contains the exact profiler and application commands, inputs and hashes, copied setup and path, actual runtime state, driver report and compact per-frame counter tables. The original trace binaries and expanded regime sheets were retired after saving hashes and verifying that the compressed marker data round-tripped. The [combined pass table](../../build/checks/fps1080/trace/axisT/by-route.csv) includes the other stall reasons, hit rates, per-stage occupancy, compiler counts, throughput, CPU recording time and timing controls.

## Execution counters

Each cell is a median across marker intervals. SM is Nsight throughput relative to sustained peak. RT is the percentage of elapsed cycles with RT-core execution. L1TEX, L2 and DRAM are throughput percentages. They can be busy at the same time. Occupancy and register-file allocation (RF) are elapsed percentages for synchronous compute including ray tracing, or pixel shaders in graphics passes. Lanes gives participating and predicate-enabled threads per warp out of 32. Missing lanes can also reflect partial work and termination. The compiler register column reports registers per thread when available.

Ready/sel gives the sampled Selected plus Not Selected population and the Selected subset in warps per elapsed cycle at the exported TPC scope. These estimate eligibility and issue. Exact scheduler counts were unavailable. Long M/R separates L1TEX and RT-core long scoreboards. Barrier, resolving a branch, waiting on a fixed-latency dependency and missing an instruction are also percentages of all sampled active warp states including Selected and Not Selected. They do not represent fractions of wall time. Local MB measures traffic to the L1TEX local path, including stack and addressable storage. It does not identify spills or off-chip bytes. See [NVIDIA’s Shader Profiler definitions](https://docs.nvidia.com/nsight-graphics/UserGuide/shader-profiler.html) and [GPU Trace view](https://docs.nvidia.com/nsight-graphics/UserGuide/gpu-trace-ui.html).

### NewSponza atrium

| Marker | ms | SM/RT | Occ/RF | Regs | Lanes/on | Ready/sel | L1/L2/DRAM | Local MB | Long M/R | Barrier | Branch | Wait | No inst |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| OffScreen | 0.899 | 23.8/0.0 | 15.2/30.8 | — | 27.6/26.4 | 1.45/1.01 | 20.2/33.8/38.6 | 0.0 | 35.9/0.0 | 0.1 | 7.4 | 21.2 | 4.3 |
| ReceiverCoverage | 0.216 | 26.3/0.0 | 16.6/12.8 | — | 27.9/26.7 | 2.05/1.30 | 28.0/72.3/53.8 | 0.0 | 36.8/0.0 | 0.0 | 1.7 | 20.5 | 1.5 |
| EnvironmentSourceCenters | 0.307 | 30.7/75.0 | 37.9/84.8 | 96 | 23.9/23.2 | 1.74/1.23 | 10.0/6.7/21.0 | 0.0 | 18.4/28.6 | 18.5 | 2.3 | 9.7 | 2.3 |
| EnvironmentSources | 0.084 | 31.5/6.2 | 30.6/80.4 | 113 | 27.1/22.0 | 1.77/1.32 | 26.8/21.1/4.8 | 0.0 | 23.8/8.3 | 22.5 | 3.2 | 14.7 | 2.4 |
| ReceiverVisibility | 0.525 | 42.8/56.7 | 34.6/77.9 | 96 | 24.3/23.1 | 2.59/1.69 | 14.1/9.1/12.8 | 0.0 | 15.3/21.1 | 10.8 | 3.6 | 14.5 | 4.9 |
| PerPixelSpecularLighting | 2.570 | 32.1/19.8 | 30.7/92.7 | 99–128 | 21.4/20.1 | 1.76/1.27 | 17.7/51.9/33.4 | 685.6 | 28.4/10.4 | 0.3 | 3.7 | 16.7 | 21.2 |
| PerPixelDiffuseLighting | 2.801 | 28.4/31.2 | 31.9/96.2 | 90–128 | 24.2/22.8 | 1.46/1.12 | 23.9/67.5/49.5 | 355.1 | 32.7/19.0 | 0.2 | 3.1 | 14.3 | 14.3 |
| REBLURPrepare | 0.179 | 29.9/0.0 | 72.9/82.3 | 48 | 31.3/30.8 | 1.81/1.22 | 15.2/29.9/86.2 | 0.0 | 82.6/0.0 | 0.1 | 0.8 | 6.4 | 0.6 |
| DiffuseCacheUpdate | 0.727 | 23.7/11.4 | 24.5/96.0 | 168 | 15.3/14.8 | 1.18/0.96 | 17.6/33.8/35.0 | 2.3 | 37.8/12.1 | 0.2 | 5.8 | 16.4 | 6.7 |
| Classify tiles | 0.156 | 4.9/1.5 | 48.7/42.6 | 18 | 9.9/9.3 | 0.22/0.20 | 4.3/10.2/7.4 | 0.4 | 8.7/1.2 | 84.7 | 0.5 | 1.7 | 0.8 |
| DiffuseCacheResolve | 0.014 | 27.6/0.0 | 67.8/65.0 | 40 | 9.9/9.4 | 2.25/1.37 | 16.3/28.2/65.4 | 0.0 | 72.4/0.0 | 4.9 | 1.1 | 7.5 | 0.4 |
| Pre-pass | 0.213 | 84.1/0.0 | 63.9/95.4 | 62 | 31.8/31.4 | 12.62/3.62 | 53.6/81.6/30.9 | 0.0 | 38.6/0.0 | 0.4 | 0.3 | 9.4 | 1.1 |
| Temporal accumulation | 0.329 | 55.9/0.0 | 32.4/96.0 | 128 | 31.2/30.9 | 4.41/2.31 | 28.0/24.7/57.2 | 0.0 | 49.0/0.0 | 5.6 | 0.4 | 6.4 | 0.9 |
| History fix | 0.147 | 65.1/0.0 | 45.5/77.3 | 72 | 28.4/28.3 | 7.55/2.80 | 61.9/26.7/52.2 | 0.0 | 36.8/0.0 | 7.3 | 0.4 | 5.6 | 1.5 |
| Blur | 0.210 | 76.0/0.0 | 53.8/80.9 | 64 | 31.9/31.6 | 14.13/3.33 | 28.4/36.6/30.6 | 81.2 | 16.3/0.0 | 2.3 | 0.1 | 9.2 | 0.5 |
| Post-blur | 0.186 | 85.0/0.0 | 53.8/90.4 | 72 | 32.0/31.7 | 15.17/3.58 | 31.5/51.6/36.8 | 1.7 | 13.7/0.0 | 1.6 | 0.1 | 8.9 | 0.5 |
| Temporal stabilization | 0.141 | 44.9/0.0 | 79.2/89.9 | 48 | 32.0/31.1 | 4.10/1.86 | 22.3/34.0/85.2 | 0.0 | 75.6/0.0 | 3.6 | 0.1 | 3.7 | 0.1 |
| REBLURResolve | 0.431 | 45.4/0.0 | 58.9/77.2 | 56 | 20.4/19.7 | 2.86/1.83 | 41.6/56.3/35.0 | 0.0 | 69.6/0.0 | 0.5 | 1.6 | 13.4 | 1.0 |
| SceneLighting | 0.241 | 15.7/0.0 | 19.6/70.0 | — | 29.1/28.0 | 0.71/0.63 | 17.0/20.3/45.8 | 0.0 | 74.5/0.0 | 0.0 | 1.7 | 10.0 | 2.7 |
| ForwardTranslucent | 0.374 | 22.8/4.2 | 14.1/57.9 | — | 20.0/18.9 | 1.08/0.93 | 5.7/5.4/6.5 | 6.2 | 28.7/6.7 | 3.3 | 6.3 | 23.4 | 5.4 |
| ForwardToneMap | 0.129 | 60.8/0.0 | 51.6/70.3 | — | 16.7/16.3 | 5.20/2.56 | 12.6/9.4/18.0 | 0.0 | 34.7/0.0 | 0.0 | 5.3 | 21.8 | 9.5 |
| TemporalAA | 0.160 | 74.5/0.0 | 54.2/90.9 | — | 31.7/31.3 | 8.90/3.01 | 30.6/25.1/56.4 | 0.0 | 42.5/0.0 | 0.0 | 0.9 | 8.4 | 3.0 |

### NewSponza floor

| Marker | ms | SM/RT | Occ/RF | Regs | Lanes/on | Ready/sel | L1/L2/DRAM | Local MB | Long M/R | Barrier | Branch | Wait | No inst |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| OffScreen | 0.453 | 34.9/0.0 | 20.9/48.6 | — | 28.7/27.5 | 2.15/1.48 | 29.8/43.3/52.2 | 0.0 | 36.5/0.0 | 0.0 | 7.6 | 20.6 | 4.0 |
| EnvironmentSourceCenters | 0.208 | 46.6/31.9 | 38.0/85.3 | 96 | 26.4/25.8 | 3.17/1.86 | 12.1/7.5/23.3 | 0.0 | 22.4/11.2 | 20.1 | 3.0 | 13.8 | 3.4 |
| ReceiverVisibility | 0.510 | 38.1/79.6 | 35.1/79.1 | 96 | 23.3/22.2 | 2.27/1.54 | 12.9/7.6/10.5 | 0.0 | 13.3/22.9 | 12.2 | 3.1 | 12.7 | 4.1 |
| PerPixelSpecularLighting | 2.485 | 32.2/20.8 | 31.0/93.5 | — | 22.2/20.9 | 1.77/1.29 | 17.9/52.0/28.2 | 745.0 | 27.9/9.8 | 0.3 | 3.6 | 16.5 | 22.6 |
| PerPixelDiffuseLighting | 2.650 | 29.4/29.6 | 31.8/95.9 | — | 24.8/23.3 | 1.53/1.17 | 22.3/66.7/40.8 | 374.5 | 32.0/16.8 | 0.2 | 3.1 | 14.6 | 16.1 |
| REBLURPrepare | 0.179 | 28.1/0.0 | 72.7/82.2 | 48 | 31.6/31.2 | 1.60/1.12 | 14.9/29.1/85.3 | 0.0 | 84.2/0.0 | 0.1 | 0.8 | 5.6 | 0.5 |
| DiffuseCacheUpdate | 0.721 | 22.9/10.9 | 24.4/95.5 | 168 | 16.0/15.5 | 1.13/0.92 | 15.7/32.7/29.7 | 2.5 | 39.0/11.5 | 0.2 | 5.6 | 15.8 | 8.2 |
| Classify tiles | 0.154 | 6.2/2.3 | 47.7/46.5 | 18 | 10.1/9.5 | 0.28/0.25 | 4.9/12.2/7.0 | 0.5 | 9.2/1.5 | 81.9 | 0.8 | 2.2 | 1.3 |
| Temporal accumulation | 0.309 | 57.3/0.0 | 32.3/95.5 | 128 | 31.2/30.8 | 4.56/2.34 | 22.1/23.4/55.1 | 0.0 | 46.9/0.0 | 6.2 | 0.4 | 6.3 | 1.1 |
| History fix | 0.280 | 66.8/0.0 | 37.3/63.1 | 72 | 30.2/30.2 | 7.05/2.81 | 34.7/19.5/26.9 | 0.0 | 24.7/0.0 | 3.9 | 0.2 | 9.7 | 2.7 |
| Blur | 0.275 | 59.6/0.0 | 38.3/57.7 | 64 | 31.9/31.7 | 8.28/2.68 | 32.3/53.0/24.1 | 81.6 | 28.5/0.0 | 2.8 | 0.1 | 9.9 | 0.4 |
| REBLURResolve | 0.335 | 39.5/0.0 | 53.9/70.5 | 56 | 21.3/20.5 | 2.45/1.61 | 35.1/45.9/42.5 | 0.0 | 71.1/0.0 | 0.7 | 1.5 | 12.7 | 1.1 |
| SceneLighting | 0.251 | 18.4/0.0 | 19.5/70.0 | — | 29.1/27.9 | 0.85/0.75 | 16.2/19.1/44.4 | 0.0 | 70.9/0.0 | 0.0 | 1.9 | 11.4 | 2.9 |

### BistroExterior

| Marker | ms | SM/RT | Occ/RF | Regs | Lanes/on | Ready/sel | L1/L2/DRAM | Local MB | Long M/R | Barrier | Branch | Wait | No inst |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| OffScreen | 0.854 | 26.9/0.0 | 20.2/45.0 | — | 28.6/27.5 | 1.79/1.16 | 21.5/28.8/39.8 | 0.0 | 36.5/0.0 | 0.0 | 7.7 | 20.4 | 4.1 |
| EnvironmentSourceCenters | 0.147 | 29.4/43.9 | 51.8/87.4 | 72 | 17.4/16.6 | 1.74/1.17 | 12.2/10.6/34.0 | 0.0 | 28.0/21.6 | 27.1 | 1.9 | 7.8 | 1.5 |
| ReceiverVisibility | 0.134 | 47.8/49.8 | 51.4/86.9 | 72 | 21.0/19.7 | 3.22/1.94 | 25.0/23.6/31.5 | 65.3 | 26.0/16.6 | 10.5 | 1.9 | 11.0 | 3.0 |
| PerPixelSpecularLighting | 2.619 | 24.0/28.1 | 31.1/93.9 | — | 19.5/18.3 | 1.16/0.95 | 23.1/59.8/29.0 | 551.0 | 26.3/23.2 | 0.2 | 3.6 | 13.2 | 19.1 |
| PerPixelDiffuseLighting | 2.894 | 21.8/40.2 | 31.8/95.7 | — | 21.4/20.0 | 1.02/0.87 | 29.0/70.4/29.4 | 0.0 | 23.6/35.5 | 0.1 | 3.0 | 11.3 | 13.8 |
| REBLURPrepare | 0.156 | 28.9/0.0 | 71.9/81.2 | 48 | 30.2/29.9 | 1.72/1.18 | 15.2/30.4/86.5 | 0.0 | 82.7/0.0 | 0.3 | 0.9 | 6.0 | 0.6 |
| DiffuseCacheUpdate | 0.650 | 16.0/12.9 | 23.5/91.9 | 168 | 12.5/12.1 | 0.72/0.64 | 18.9/46.5/33.0 | 0.0 | 33.3/23.3 | 0.2 | 4.9 | 11.5 | 14.2 |
| Classify tiles | 0.158 | 5.6/2.5 | 45.0/48.5 | 18 | 7.2/6.7 | 0.26/0.23 | 4.7/15.0/7.4 | 0.0 | 9.8/3.6 | 78.3 | 0.9 | 2.2 | 2.5 |
| Temporal accumulation | 0.310 | 56.9/0.0 | 32.4/95.6 | 128 | 31.0/30.6 | 4.47/2.29 | 19.6/24.3/55.0 | 0.0 | 46.9/0.0 | 6.7 | 0.4 | 6.3 | 1.1 |
| REBLURResolve | 0.498 | 50.3/0.0 | 64.8/85.0 | 56 | 19.0/18.5 | 3.33/2.02 | 45.8/61.5/32.5 | 0.0 | 69.1/0.0 | 0.4 | 1.7 | 13.5 | 1.0 |

## Shader evidence

The atrium Shader Profiler contained 10,424,339 Vulkan samples. [Shader hashes and compiled callsites](../../build/checks/fps1080/trace/axisT/Hall-aux/shader-pc.json) were matched to disassembly of the exact SPIR-V. The release modules lacked high-level debug symbols. The driver returned no executable-statistics entries for the two RT programs. Nsight supplied their ranges. Vulkan executable statistics supplied compute registers in separate runs. The local-memory-size field included implausible values of at least 64 GiB per thread and was excluded. There was no reliable spill count.

| Shader | Rounded samples | Registers / max live | Key observation |
| --- | ---: | ---: | ---: |
| Diffuse RGEN 7ba745f2e7c717d3 | 20% | 90–128 / 126 | IL 18568 was the top visible hotspot, a query advance in HardwareTraverse. IL 18838 calls transmittance. The traversal helper has several callers. |
| Specular RGEN e5b724208c6f5317 | 18% | 99–128 / 126 | IL 19089 and 19359 also map to traversal and transmittance. Instruction fetch and dependency stalls dominate the unready population. |
| Cache update cb1de8031e5c4776 | 7% | 168 / 165 | IL 18897 and 18743 advance ray queries. The workgroup uses 7,936 B shared memory. The driver reports 824,960 B machine code. |
| Receiver visibility d2f6c1a63b3471ac | 5% | 96 / 92 | IL 5060 advances the visibility query. |
| Resolve 2e46f67eeaf6f424 | 5% | 56 / 54 | IL 3274 and 3295 fall in ResolveEdge. IL 1204 decodes a normal. |

The diffuse material reorder at IL 25411 kept 77–81 bytes live. Continuations at 26768 kept 85–89 B. Restoring screen order at 5385 needed 9 B. Specular kept 68–76 B at 26024 and 73–77 B at 27743. Turning off repeated material grouping in the tail raised specular local sectors from 686 to 960 MB without improving any fixed-view screen. That test also had elevated desktop GPU use, so no timing gain is inferred. It was reverted.

## Separating barriers and overlapping work

[RenderGraph.cpp](../../ZenRender/Source/RDG/RenderGraph.cpp) begins a node timer before emitting that node’s barriers. [VulkanCommandRecorders.cpp](../../ZenRHI/Source/Vulkan/VulkanCommandRecorders.cpp) uses top and bottom pipeline stages. The intervals overlap even on one queue. A measurement-only Vulkan layer inserted all-command execution dependencies around each starting timestamp and moved it to the bottom of the pipeline, outside render passes. A separate synchronization-validation run intercepted 5,380 starts without reported validation errors. The control changes scheduling. Times include dependencies still inside each node.

| View | GPU span | Sum excess | Gap | Graph compile / execute | RHI translation | CPU completion wait | Local MiB | S ∩ visibility | Classify ∩ cache | Classify regular / serial | Cache regular / serial |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| NewSponza atrium | 11.115 | 3.008 | 0.032 | 1.146/0.426 | 0.510 | 7.622 | 5492 | 0.496 | 0.723 | 0.883 / 0.156 | 0.908 / 0.730 |
| NewSponza floor | 10.197 | 2.960 | 0.031 | 1.002/0.407 | 0.401 | 7.323 | 5492 | 0.490 | 0.727 | 0.881 / 0.158 | 0.894 / 0.725 |
| BistroExterior | 11.046 | 2.571 | 0.029 | 1.173/0.713 | 0.563 | 5.866 | 6904 | 0.128 | 0.643 | 0.802 / 0.154 | 0.798 / 0.645 |

Times are medians in ms from matched application runs. The gap is from the end of the last measured node to the first on the following frame. The CPU completion wait overlaps GPU execution. There was no observed async compute and the two ray markers did not overlap in the application timestamps. The atrium front end reported 2.71M wait-for-idle cycles and 0.123M semaphore-acquire cycles. The largest labeled idle-command counts were in forward translucency and scene lighting. Front-end waits can coincide with useful execution. They cannot be added to pass durations.

### Same-shader scheduling control

A diagnostic scheduler could move an already-ready pass before the adjacent ready pass. Prioritizing cache update changed no shader binary. It moved the long barrier signature from Classify tiles to Prepare. The delay tracks the dispatch following cache update. Neither the raw application timer nor the first isolated value is a portable measure of classification cost. The counters cannot identify a particular Vulkan barrier as the cause.

| Atrium run | Diffuse | Cache update | Temporal reuse | Prepare | Classify | Classify barrier % | Block median | Block mean | Whole trace median |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Trusted | 2.801 | 0.727 | — | 0.179 | 0.156 | 84.7 | 3.882 | 3.978 | 11.549 |
| Order control | 2.820 | 0.701 | — | 0.309 | 0.012 | 10.0 | 3.887 | 4.109 | 12.021 |
| Separate temporal | 2.049 | 0.698 | 0.667 | 0.199 | 0.012 | 13.1 | 3.676 | 3.843 | 11.675 |

Block times are per-frame sums over these contiguous marker windows including cache resolve. The 16-frame whole-trace median varied in the opposite direction from the block. Full-route paired presentation tests decide acceptance.

## What to change first

1. **Separate temporal reconnection from material shading.** The diffuse path has 1.63M forward and 0.46M reverse tests per atrium frame in the [moving census](../../build/checks/fps1080/countmassT-pm-per-pass.md), sampled separately from these traces. A dedicated pass can consume the fresh draw without carrying the optical shader through reuse. In the first controlled split, diffuse plus reuse took 2.049 + 0.667 ms on the atrium trace. Diffuse local traffic fell from 355 to 178 MB. No-instruction samples fell from 14.3% to 9.2% in diffuse and measured 1.1% in reuse. Whole-frame DRAM traffic rose from 4.16 to 4.20 GB. The normal two-frame allocation increased by 15.82 MiB. The split retains the original estimator and both conditional visibility checks.
2. **Separate the highest-cost specular continuation state.** At 2.57 ms, 21.4 active lanes, 21.2% no-instruction states and 686 MB local traffic, this is the largest remaining candidate for reducing state and branch divergence. Compare the complete path including scratch and compaction. A 10% reduction in the measured time would be 0.26 ms before overhead. The timing sensitivity is illustrative.
3. **Reduce the cache update tail.** Low lane participation, high register allocation and a following dispatch sensitive to order point to uneven work. Measure update and its successors together. A 20% reduction of the 0.73 ms marker would save about 0.15 ms before overhead. Simply moving Classify earlier has little headroom.
4. **Target visibility and denoiser work selectively.** Receiver visibility was RT-heavy, particularly on the floor. The pre-pass and blur reached high SM throughput, while preparation and stabilization reached high DRAM throughput. Resolve was primarily waiting for data. Its active footprint and redundant inputs deserve more attention than isolated tuning of the tile shader.

The comparison used RTXGI’s local path segment and SER implementation in `E:/Dev/RTXGI/Samples/IndirectDiffuse/Shaders/Pathtracer.hlsl` and UE5’s deferred material traversal in `E:/Dev/UE5/Engine/Shaders/Private/Lumen/LumenHardwareRayTracingCommon.ush`. Neither renderer supplies a matched speed target. The native 144 FPS threshold is 6.944 ms for mean and p95 on each fixed and moving route.

## Separate temporal reuse in the retained build

The ray-generation pass now writes a fresh candidate into the pending reservoir slot. Four full-precision vectors fit in the existing 48 bytes. A separate weight distinguishes a zero-weight trial from no trial. The temporal pass reads and publishes only its own pixel and reads immutable previous history. It keeps the conditional forward and reverse tests, all disjoint cases and their original weights. The two-frame allocation grew by 15.82 MiB.

The [retained build](../../build/checks/fps1080/sepref.json) has SHA-256 `43519e69fe43c18e2a50221a4779d05d561301c77210f94b5a631c0178a7f0cc`. The [repeated traces](../../build/checks/fps1080/trace/sepT/by-route.csv) used the same capture recipe. Paired values below show diffuse / temporal, except the combined column which compares original → split. Local traffic is decimal MB. The last two long-scoreboard pairs show memory then RT dependencies. In the atrium the temporal shader uses 128 registers, has little local traffic and waits mainly for ray queries.

| Route | Diffuse / temporal ms | Combined ms | SM % | RT % | Occ % | Lanes | Local MB | No inst % | Long M/R % | DRAM % |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| [NewSponza atrium](../../build/checks/fps1080/trace/sepT/Hall-pm/tracecheck.json) | 2.049 / 0.670 | 2.801 → 2.719 | 32.1 / 15.9 | 24.7 / 48.1 | 31.8 / 29.8 | 23.4 / 26.5 | 178.40 / 0.35 | 9.7 / 1.2 | 36.6 / 17.2 and 14.1 / 42.8 | 47.8 / 66.6 |
| [NewSponza floor](../../build/checks/fps1080/trace/sepT/Sponza-pm/tracecheck.json) | 1.967 / 0.603 | 2.650 → 2.570 | 32.8 / 15.5 | 25.8 / 41.3 | 31.6 / 29.3 | 24.1 / 27.0 | 188.38 / 0.45 | 11.4 / 1.4 | 34.8 / 21.6 and 13.0 / 37.1 | 38.7 / 65.5 |
| [BistroExterior](../../build/checks/fps1080/trace/sepT/Bistro-pm/tracecheck.json) | 1.777 / 0.926 | 2.894 → 2.704 | 29.6 / 11.9 | 36.6 / 49.2 | 39.3 / 27.7 | 19.8 / 23.6 | 0.00 / 0.00 | 11.2 / 1.3 | 28.8 / 11.7 and 27.9 / 59.4 | 38.9 / 46.5 |

The longer Resolve windows in the trace also appeared in a scheduling control with unchanged shaders. Normal runs showed stable timings between adjacent GPU end timestamps for the same NRD chain. These are timing intervals with overlap, so no isolated slowdown can be inferred. All entries below are medians in ms over the matching 16 frames. The block spans diffuse through the last of cache resolve and tile classification. Their order changes between builds.

| Moving view | Trace frame | Trace block | Trace resolve | Normal history fix | Normal blur | Normal resolve |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| NewSponza atrium | 11.549 → 11.478 | 3.882 → 3.663 | 0.431 → 0.601 | 0.138 → 0.138 | 0.192 → 0.192 | 0.401 → 0.402 |
| NewSponza floor | 10.502 → 10.505 | 3.704 → 3.491 | 0.335 → 0.415 | 0.264 → 0.263 | 0.210 → 0.207 | 0.266 → 0.267 |
| BistroExterior | 10.263 → 10.442 | 3.879 → 3.584 | 0.498 → 0.774 | 0.171 → 0.170 | 0.190 → 0.189 | 0.477 → 0.477 |

### Presentation and image checks

[Four paired launches per route](../../build/checks/fps1080/segcomp-report/compare.json) alternated which arm ran first. ZenApp warmed for 128 frames. A lightweight Vulkan layer timed successive present calls outside Nsight. Fixed runs kept 900 intervals out of 1,000 frames. Motion covered 336 Bistro and 360 NewSponza frames, giving 335 and 359 intervals. FPS is the reciprocal of the average of run means. The p95 column averages the per-run percentiles. Saving ranges are paired differences, positive when faster. All 24 means improved. Moving atrium p95 remains variable and well above 6.944 ms.

| Route | FPS | Mean ms | Mean saving range ms | p95 ms | p95 saving range ms |
| --- | ---: | ---: | ---: | ---: | ---: |
| BistroExterior fixed | 92.07 → 94.22 | 10.862 → 10.614 | +0.227 to +0.267 | 12.529 → 12.244 | +0.175 to +0.408 |
| NewSponza floor fixed | 98.22 → 101.01 | 10.181 → 9.900 | +0.100 to +0.372 | 11.712 → 11.400 | -0.030 to +0.492 |
| NewSponza atrium fixed | 90.42 → 91.55 | 11.059 → 10.923 | +0.109 to +0.156 | 12.591 → 12.480 | -0.012 to +0.284 |
| BistroExterior moving | 103.10 → 104.54 | 9.699 → 9.565 | +0.098 to +0.174 | 12.010 → 11.844 | -0.008 to +0.536 |
| NewSponza floor moving | 98.24 → 100.23 | 10.180 → 9.977 | +0.133 to +0.310 | 11.577 → 11.459 | -0.098 to +0.592 |
| NewSponza atrium moving | 87.25 → 88.51 | 11.461 → 11.298 | +0.092 to +0.225 | 13.049 → 13.005 | -0.196 to +0.275 |

The [1,200 paired frames](../../build/checks/fps1080/segviews-report/views.md) included 144 cold and 1,056 moving frames. The largest display error was 3/255. Two samples exceeded 2/255. The largest 20×20 mean change was 0.154/255 and the largest change in mean temporal absolute difference was 0.0000032/255. No new large excursions were detected. Three 48-frame held-pose controls covered the atrium outlier. The [exact 360-frame floor return](../../build/checks/fps1080/floors/sepw2return/results.json) passed at 4.26672 against 8 with TAA disabled. These are incremental comparisons against the cone-guide build. The release rebuild reproduced all 343 application shaders and passed 20 unit checks and 24 focused GPU checks across four execution modes.

## Which rays remain after the split

Separate counter builds counted hardware ray starts after clipping and eligibility. Each number is a mean in millions. The [fixed runs](../../build/checks/fps1080/cntSep1-p-per-pass.md) sample phases 152 and 160. The [moving runs](../../build/checks/fps1080/cntSep1-pm-per-pass.md) add 277 and 392. Those links group the temporal dispatch with diffuse. The [four dispatch records](../../build/checks/fps1080/runs/cntSep1-Hall-pm/pass-data.csv) separate the two. Cache exits save shading or another segment after the hit. They cannot be subtracted from primary traversal counts. Shadow counts cover hit lighting in these three paths. They exclude camera direct-light and sky visibility outside them.

| Route | Diffuse primary | Glossy primary | Continuation | Hit shadows | Reconnect forward / reverse | Starts | Cache exits |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Bistro fixed | 1.793 | 1.784 | 0.255 | 0.990 | 1.314 / 0.410 | 6.546 | 2.298 |
| Floor fixed | 2.073 | 2.016 | 0.365 | 1.766 | 1.670 / 0.448 | 8.338 | 2.876 |
| Atrium fixed | 2.057 | 1.996 | 0.333 | 1.534 | 1.627 / 0.461 | 8.008 | 2.974 |
| Bistro moving | 1.692 | 1.664 | 0.272 | 0.909 | 1.229 / 0.384 | 6.150 | 2.168 |
| Floor moving | 2.073 | 2.016 | 0.365 | 1.749 | 1.247 / 0.341 | 7.792 | 2.893 |
| Atrium moving | 2.063 | 2.002 | 0.339 | 1.526 | 1.635 / 0.465 | 8.030 | 2.996 |

All six totals stayed within 0.001M of the earlier counter build. The speedup came from separating execution. A reverse test still protects the fresh contribution when visibility differs between receivers. The counter build cannot attribute that test to a specific cache return after the dispatch split.

## Follow-up experiments

The following medians use moving atrium GPU Trace windows. Additional dispatches are shown separately in execution cost comparisons. These short measurements screened designs for longer trials.

| Change | Before → candidate (ms) | What limited the result |
| --- | ---: | --- |
| [Defer all unresolved glossy hits](../../build/checks/fps1080/trace/gtask1/Hall-pm/medians.csv) | 2.556 → 1.418 + 1.489 | The consumer ran about 11 lanes per warp and the first prototype did not inherit the material specialization. |
| [Defer continuations](../../build/checks/fps1080/trace/gnext1/Hall-pm/medians.csv) | 2.556 → 2.193 + 0.296 | Diffuse rose to 2.096 ms and the extra two-frame allocation was about 190 MiB. |
| [Separate cache roots](../../build/checks/fps1080/trace/croot2/Hall-pm/medians.csv) | 0.694 → 0.073 + 0.622 | There was no net pass saving. |
| [Queue after the first cache vertex](../../build/checks/fps1080/trace/cwalk1/Hall-pm/medians.csv) | 0.694 → 0.363 + 0.928 | The consumer ran about nine active lanes per warp. |
| [Stage the resolve neighborhood](../../build/checks/fps1080/trace/rtile1/Hall-pm/medians.csv) | 0.601 → 0.830 | Occupancy fell from 32.6% to 19.3%. |
| [Specialize the cache update](../../build/checks/fps1080/trace/cmself1/Hall-pm/medians.csv) | 0.694 → 0.679 | Allocation remained at 168 registers and the isolated whole-frame time did not improve. |

Allowing diffuse receivers to read mixed directional cells traded noise for speed. The first variant saved about 0.29 ms on atrium diffuse. On the floor the [filtered diffuse variance](../../build/checks/fps1080/window-sepT-mixw1-qnoise.json) rose by 4.71%. [Requiring more observations](../../build/checks/fps1080/window-sepT-mixw2-qnoise.json) left a 4.98% increase. Both comparisons used the same stable receivers in a 256×256 crop across 64 warmed frames. The diffuse eligibility rule stayed unchanged.

On the [Bistro trajectory](../../build/checks/fps1080/trace/sepT/Bistro-aux/slowdown.csv) the slowest tenth of frames took 1.708 ms longer than the middle tenth. The incremental GBuffer and four-sample coverage spans accounted for 0.596 and 0.178 ms. The same frame indices in the serialized run added 0.404 and 0.174 ms in those passes. A selective opaque prepass used positive [hardware depth bias](https://docs.vulkan.org/spec/latest/chapters/primsrast.html#primsrast-depthbias-computation) to preserve the original draw order at depth ties. Across [two paired trials](../../build/checks/fps1080/fast2p-report/compare.json) it saved 0.113 and 0.054 ms on fixed and moving Bistro. Fixed floor regressed by 0.040 ms. Atrium moving p95 regressed by 0.158 ms. Neither the selective nor the full opaque prepass was retained.

### Hit scheduling, reuse and light selection

I used the separated temporal pass as the control for these tests. The percentages below refer to the original populations in each comparison. Instrumented ray counts, isolated GPU dispatch times and ordinary present intervals measure different things.

| Experiment | Measurement | Decision |
| --- | --- | --- |
| [Queue only the longer glossy paths](../../build/checks/fps1080/trace/gtail1/Hall-pm/medians.csv) | Atrium glossy went from 2.556 to 2.359 ms, local traffic from 686 to 459 MB and missing-instruction samples from 21.2% to 18.7%. Diffuse rose to 2.164 ms. | [Moving the consumer after diffuse](../../build/checks/fps1080/trace/gpost1/Hall-pm/medians.csv) brought diffuse back to 2.051 ms. Cache update rose to 0.804 ms and the queue cost about 190 MiB. Dropped. |
| [Generate both primary directions before traversal](../../build/checks/fps1080/runs/ngprepSD1isolate-Hall-tm/metrics.json) | The isolated atrium dispatches went from 2.551 + 2.049 to 1.200 + 1.924 + 1.744 ms including the producer. | The extra pass cost more than the savings. |
| [Adapt first cache vertex refresh to sample count](../../build/checks/fps1080/cntcadapt1-p-per-pass.md) | Atrium starts fell from 8.008M to 7.860M. Isolated cache time went from 0.681 to 0.666 ms and the whole GPU frame from 11.361 to 11.359 ms. | [Floor filtered diffuse variance](../../build/checks/fps1080/window-sepT-cadapt1-qnoise.json) rose 3.8% and display variance rose 8.6%. |
| [Use diffuse rays for broad glossy receivers](../../build/checks/fps1080/cntddon1-p-per-pass.md) | Fixed atrium primary starts went from 4.053M to 3.339M. Total starts went from 8.008M to 7.262M. Moving atrium isolated glossy rose from 2.551 to 3.183 ms. | [Grazing filtered glossy variance](../../build/checks/fps1080/window-sepT-ddon1-qnoise.json) rose 88.6%. Kept separate samples. |
| [Group light bounds four at a time](../../build/checks/fps1080/gcp1-report/compare.json) | Two paired orders saved 0.120 ms on the moving floor and 0.110 ms in the moving atrium. Fixed Bistro lost 0.103 ms on average, with opposite signs between runs. | Limited benefit. Extending the same grouping to selection changed the sample within the chosen aperture. Both changes were dropped. |

The conservative light test projected the ray and each sphere onto two coordinate planes. It retained the drawn guide and evaluated the original probability in order for survivors. At fixed phases 152 and 160, the [atrium](../../build/checks/fps1080/runs/spfgcbase1-Hall-p/counts.csv) skipped 316,544,182 of 319,110,813 individual tests, and the [floor](../../build/checks/fps1080/runs/spfgcbase1-Sponza-p/counts.csv) skipped 321,433,428 of 324,695,847. No sampled probability changed. Those numbers describe arithmetic in a proposal loop. Hardware traversal counts do not fall by those amounts.

For [grouped fixtures](../../build/checks/fps1080/window-sepT-esine1-qnoise.json), I tested a distribution proportional to inverse squared distance at the ray's closest approach to the light. It kept the physical emitter and visibility evaluation intact. Filtered diffuse variance fell 9.49% on the floor, but grazing filtered glossy variance rose 10.87%. A [moving floor disocclusion](../../build/checks/fps1080/runs/spotesine1-Sponza-pmfull/patch.json) at frame 265 rose from 6.71 to 25.75 display levels. At [frame 102](../../build/checks/fps1080/runs/ringesine1-Sponza-pmfull/patch.json) the tracked pixel rose from 30.12 to 62.66. Its TAA history weight was zero in both captures and the diffuse signal on the adjacent fixture had already diverged. Neither result justifies changing temporal rejection or the reference thresholds.

### Resolve work distribution

The end of REBLUR gathers neighbors for a subset of pixels. I tested grouping the pixels by footprint within the workgroup. A control kept the existing per-pixel code and changed only the tile size. The device-aware trial uses pipeline specialization for 16×16 where supported, keeping 8×8 on smaller devices. These are trial builds. All three Nsight captures use the same moving atrium route and counter settings.

| Atrium resolve | Median ms | SM % | Occupancy % | Register file % | Enabled lanes | L1 / L2 / DRAM % | DRAM MB |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| [8×8](../../build/checks/fps1080/trace/sepT/Hall-pm/medians.csv) | 0.601 | 32.3 | 32.6 | 42.7 | 19.65 | 20.4 / 21.8 / 25.9 | 146.3 |
| [16×16](../../build/checks/fps1080/trace/tileopt/Hall-pm/medians.csv) | 0.392 | 55.6 | 55.7 | 83.2 | 17.55 | 43.5 / 26.2 / 38.9 | 146.1 |
| [16×16 with explicit grouping](../../build/checks/fps1080/trace/epref1/Hall-pm/medians.csv) | 0.380 | 47.4 | 52.7 | 78.7 | 21.96 | 38.2 / 32.8 / 40.1 | 147.0 |

The larger group improved occupancy and throughput even with fewer enabled lanes. It moved practically the same number of bytes. Grouping cost extra shared memory and barriers for 0.012 ms further time reduction. The simpler control saved 0.309 / 0.147 / 0.242 ms on isolated resolve timestamps in Bistro, floor and atrium. With normal overlap, median GPU frame times changed by just 0.038 / 0.011 / 0.024 ms in the device-aware build. The [fixed 16×16 control](../../build/checks/fps1080/etab-report/compare.json) saved 0.056 / 0.093 / 0.083 ms fixed and 0.051 / 0.015 / 0.058 ms moving on mean present across two paired orders. Several individual launches reversed. The device-aware shader passed the [24-image screen](../../build/checks/fps1080/tileoptout.log) within one display level. No grouping code was retained.

### Why diffuse cache termination still fails the motion check

A mixed cell contains both diffuse-compatible and directional samples. The trusted build can use its diffuse estimate for eligible rough reflection hits. Extending it to diffuse rays saved roughly 0.28 ms in the atrium diffuse dispatch. It also changed which samples entered the diffuse reservoir. A [conditional moment variant](../../build/checks/fps1080/dc1views-report/views.md) improved fixed filtered diffuse variance slightly in all three views. In motion, its worst 20×20 patch changed by 9.02 display levels on Bistro frame 113. Across the 712 pixels on that frame whose luma changed by more than eight levels, the [mean absolute difference from a held view](../../build/checks/fps1080/dc1views-report/Bistro-pm-held.json) rose from 2.7 to 11.0 levels. The held view averages frames 65–112 after warming at the exact same pose. It measures stability and carries the control renderer's biases.

I isolated the propagation with two diagnostic runs changing only the diffuse lookup. The [fresh-hit probe](../../build/checks/fps1080/runs/wcache1-Bistro-pmfull/summary.json) found only three mixed lookups in the 400 pixels starting at (619,956). The [temporal probe](../../build/checks/fps1080/pairaudit.json) showed 388 compatible reprojected pixels drawing from 12 previous receivers. A single reservoir at (948,687) contributed to 81 pixels and explained 97% of the patch's change in linear diffuse luminance. The fresh patch means were 0.02609 and 0.02614. After temporal reuse they were 0.01706 and 0.08061.

I tested two ways to reduce confidence when one previous pixel projects across several current receivers. Both used the ratio of projected surface areas before pairwise weighting. Each retained the existing forward and reverse visibility rules. The full 336-frame Bistro motion run exposed regressions away from this patch.

| History experiment | Frame 113 MAE on pixels changing by >8 | New / removed abrupt changes | Frame 287 worst affected pixel, absolute error |
| --- | ---: | ---: | ---: |
| [Stochastic count](../../build/checks/fps1080/mf1views-report/Bistro-pm-held.json) | 12.51 → 4.19 | [46 / 1](../../build/checks/fps1080/mf1views-events/Bistro-pm.json) | 1.65 → 26.24 |
| [Deterministic limit](../../build/checks/fps1080/mf2views-report/Bistro-pm-held.json) | 12.46 → 4.19 | [50 / 1](../../build/checks/fps1080/mf2views-events/Bistro-pm.json) | 1.65 → 26.24 |

Both experiments were rejected. The numbers above compare each trial against the trusted build. Each changed-pixel mask belongs to that trial. The [restored shader manifest](../../build/checks/fps1080/mf2vsret.json) matches the control. The frame dumps were retired after comparison.

### GPU completion and present timing

I matched each RDG event list to its Vulkan timestamps by the full sequence of node durations. The [pacing analysis](../../build/checks/fps1080/track1.json) uses the trusted split build and the instrumented moving routes, with 128 warm-up frames and measured frames 18 to the end. Each pair is mean and p95 in milliseconds. GPU completion here is the last measured GPU marker in the graph. Present intervals use the end of the queue present call. Neither measures scan-out.

| Moving route | Present interval | GPU span | Between GPU completions | CPU frame less completion wait | CPU graph compile | Present call |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Bistro | 9.363 / 11.608 | 9.326 / 11.114 | 9.354 / 11.141 | 4.571 / 5.349 | 1.308 / 1.669 | 0.156 / 0.228 |
| Floor | 9.822 / 11.376 | 9.792 / 10.737 | 9.821 / 10.764 | 2.765 / 3.634 | 0.741 / 1.238 | 0.155 / 0.229 |
| Atrium | 11.111 / 12.484 | 11.080 / 12.001 | 11.114 / 12.032 | 3.233 / 3.826 | 1.143 / 1.435 | 0.165 / 0.234 |

The interval between GPU completions two frames earlier correlated with the present interval at 0.87 / 0.57 / 0.63. The frame-to-frame change in CPU time outside completion waits correlated at 0.42 / 0.69 / 0.68. These are overlapping effects and their percentiles cannot be added. The mean gap between GPU frames was only 0.028–0.034 ms. Even eliminating every such gap leaves all three routes well above the target.

### Separating ordinary glossy paths

The [inline two-hit trial](../../build/checks/fps1080/trace/opchain1/Hall-pm/medians.csv) handled opaque, non-mirror paths with one reflection continuation in a specialized prefix. A layered or mirror path kept its current throughput and segment index and used the full loop. The atrium glossy dispatch fell from 2.556 to 2.499 ms, local traffic from 686 to 663 MB and samples classified as no instruction from 21.2% to 21.1%. Full trace median changed from 11.478 to 11.529 ms. The [four-image screen](../../build/checks/fps1080/opchain1out.log) stayed within one display level. The improvement did not justify keeping the new branches.

I also tested moving optical paths to a [Vulkan callable shader](https://docs.vulkan.org/spec/latest/chapters/raytracing.html). Both variants kept the original primary ray and hit record. The first variant passed exceptional materials, layered paths and mirror paths to the callable shader. The second also moved ordinary shading after a failed cache query. The latter grouped those hits by material before calling the shader. The local examples in UE5’s `PathTracingHeterogeneousVolumeMaterialShader.usf` and RTXGI's `Samples/IndirectDiffuse/Shaders/Pathtracer.hlsl` illustrate different ways to separate material and continuation work.

| Atrium motion, same trace window | Glossy ms | Local MB | No instruction | Enabled lanes | Trace frame ms |
| --- | ---: | ---: | ---: | ---: | ---: |
| [Separate temporal pass](../../build/checks/fps1080/trace/sepT/Hall-pm/medians.csv) | 2.556 | 686 | 21.2% | 20.1 | 11.478 |
| [Exceptional paths](../../build/checks/fps1080/trace/cgl1/Hall-pm/medians.csv) | 2.494 | 475 | 21.2% | 19.5 | 11.402 |
| [All cache misses](../../build/checks/fps1080/trace/cgl2/Hall-pm/medians.csv) | 2.807 | 849 | 25.4% | 18.8 | 11.611 |

The first variant's isolated glossy time on the longer moving run was 2.556 ms against 2.551 ms. The [Bistro check](../../build/checks/fps1080/cgl1out.log) also found a pixel that changed by nine levels. The second slowed all three ordinary moving runs. Both variants were removed.

### Combining aligned reservoir loads with larger resolve tiles

The [two-order comparison](../../build/checks/fps1080/pwab2-report/compare.json) used 24 uninterrupted launches with the same 48-byte reservoir organized as three aligned groups of four words. The resolve chose a 16×16 tile when supported. Fixed mean savings were 0.133 / 0.061 / 0.082 ms for Bistro, floor and atrium. Moving mean savings were 0.098 / 0.064 / −0.013 ms and p95 savings were 0.307 / 0.051 / 0.030 ms. The [short image comparison](../../build/checks/fps1080/prows1out.log) stayed within one level. The moving atrium remains inconclusive. These figures exclude an earlier incomplete batch.

### Shared transport and visibility controls

The [joint launch](../../build/checks/fps1080/jg2.log) reused GBuffer work and kept both primary samples, their separate weights and their histories. In the atrium the two stages took 4.600 ms in isolation and the joint stage took 6.208 ms. All six short checks stayed within one display level. Sharing that launch cost more than it saved.

Two changes to mixed cache cells reduced isolated diffuse time from 2.049 to about 1.76 ms in the atrium. [Keeping the reflected component local](../../build/checks/fps1080/locgroup1.log) raised filtered diffuse variance 4.14% there and lost 2.02% grazing energy on the floor. [Transferring only the eligible share](../../build/checks/fps1080/masssupport1.log) raised post-TAA floor variance 7.35% and changed the frame 113 Bistro patch mean from 69.36 to 77.35. Both were rejected.

The [shadow launch](../../build/checks/fps1080/trace/shrt1/Hall-pm/medians.csv) used [incoming ray flags](https://docs.vulkan.org/refpages/latest/refpages/source/IncomingRayFlagsKHR.html) and [any-hit and miss behavior](https://docs.vulkan.org/spec/latest/chapters/raytraversal.html) to retain thin transmission without running closest-hit shading. References were RTXGI `Pathtracer.hlsl` near line 144 and UE5 `LumenHardwareRayTracingCommon.ush` near line 458. Local traffic rose from 686 / 178 to 815 / 598 MB for specular / diffuse. The stages slowed from 2.556 / 2.049 to 2.656 / 2.188 ms. The inline queries remain.

In the [tiled blocker trial](../../build/checks/fps1080/trace/sw2/Hall-pm/medians.csv), a separate dispatch produced opaque triangle candidates for each sky source and each 8×8 tile. Center-pass barrier samples fell from 18.0% to 3.1% and enabled lanes rose from 23.2 to 27.1. The center dispatch dropped from 0.311 to 0.262 ms with 0.013 ms of additional work. The extra pass also changed the order of nearby work. An [order-only control](../../build/checks/fps1080/ocontrol1-scope-provenance.json) kept all 354 original shaders and reproduced that order. Savings over this control in single moving runs were 0.052 / 0.019 / 0.091 ms in median GPU frame time for Bistro / floor / atrium. Peak memory rose about 12 MiB and Bistro present p95 rose from 11.04 to 11.19 ms. Neither change was adopted.

### Adding direct and compact sky visibility to the ray census

Two temporary counter builds used the same arguments, inputs, poses and sample phases as the four GI dispatches. Each reported a dense sequence of workgroup IDs. Both confirmed the device frame number matched the receiver sampling phase. The [table generator](../../build/checks/fps1080/lighttable.py) joins the dispatches by phase. Entries are millions of ray starts per frame. The last column counts only these eight measured dispatches. Forward material, initialization and unrelated work are outside this measurement.

| Route | Light seeds | Receiver queries | Sky seeds | Sky centers | Sky corners | Direct subtotal | GI subtotal | Combined |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Bistro fixed | 0.003 | 0.579 | 0.031 | 0.228 | 0.005 | 0.846 | 6.546 | 7.392 |
| Floor fixed | 0.023 | 3.089 | 0.130 | 0.466 | 0.001 | 3.708 | 8.338 | 12.046 |
| Atrium fixed | 0.018 | 2.875 | 0.129 | 1.030 | 0.009 | 4.061 | 8.008 | 12.068 |
| Bistro moving | 0.004 | 0.601 | 0.028 | 0.215 | 0.004 | 0.851 | 6.150 | 7.002 |
| Floor moving | 0.023 | 3.089 | 0.130 | 0.466 | 0.001 | 3.708 | 7.792 | 11.499 |
| Atrium moving | 0.017 | 2.640 | 0.129 | 1.412 | 0.012 | 4.210 | 8.030 | 12.240 |

The [per-pass counts](../../build/checks/fps1080/lightc-full.csv) separate tests already proved blocked from queries returning blocked, open or partial. The moving atrium proved 12.234M finite segments blocked before traversal. Of the remaining direct and sky queries, 2.566M returned black and 1.498M returned open. These figures charge 0.146M extra opaque triangle searches. They exclude tests culled for the whole tile. The two later poses alone had 2.514M receiver queries and 1.693M sky center queries. Direct queries are coherent enough that their time share is much smaller than their share of the count.

A private diagnostic tally of loop visits reported 64 corners per workgroup. A [second instrument](../../build/checks/fps1080/runs/lightc2-Hall-pm/direct.csv) incremented shared counters at each ray initialization, each opaque seed search and each visit. It observed all 81 corners, including the 17 second visits. Query and seed counts agreed per workgroup on all 12 moving samples and the geometry proof totals also agreed. The private visit count was discarded. Neither instrument is used to measure speed. Launch arguments, shader manifests, actual state, log hashes and the compact tables were preserved. Raw printf output was retired.

### Moving work between the ray pipeline stages

These follow-up screens used the same native moving atrium route. Each timing is the median GPU Trace window in ms. Local traffic is measured at L1TEX in decimal MB. The first row includes the retained separation of temporal reuse. Every alternative below was restored after the test.

| Work placement | Specular | Diffuse | Frame | Specular local MB | Enabled lanes | No instruction % |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| [Retained ray generation](../../build/checks/fps1080/trace/sepT/Hall-pm/medians.csv) | 2.556 | 2.049 | 11.478 | 686 | 20.1 | 21.2 |
| [Full glossy lighting in closest hit](../../build/checks/fps1080/trace/ghit1/Hall-pm/medians.csv) | 5.746 | 2.088 | 14.681 | 2,735 | 11.5 | 30.0 |
| [Mirror hit group only](../../build/checks/fps1080/trace/ghit2/Hall-pm/medians.csv) | 2.582 | 2.089 | 11.520 | 723 | 20.1 | 21.4 |

The larger split made instruction availability and lane participation worse. The smaller one preserved participation but saved no time. Both kept primary traversal, barycentric packing, alpha coverage, secondary visibility and the two independent histories. The experiments followed the [Vulkan ray pipeline](https://docs.vulkan.org/spec/latest/chapters/raytracing.html) and [inline query](https://docs.vulkan.org/refpages/latest/refpages/source/VK_KHR_ray_query.html) contracts. The comparison used UE5’s `RayTracingMaterialHitShaders.usf` and RTXGI’s `Samples/IndirectDiffuse/Shaders/Pathtracer.hlsl`. Their division of work depends on the shading and reordering performed after a hit.

Reusing the original sample direction in the sparse cache update also failed to save a whole frame. With the same two sparse records the isolated update fell by 0.044–0.048 ms, while diffuse lighting rose by as much as 0.060 ms. The [trace](../../build/checks/fps1080/trace/sdrec1/Hall-pm/medians.csv) shows the additional diffuse memory traffic. Sharing the per-pixel emitter ranking through the sky pass cost 68 MiB and moved about 0.086 ms into that pass. Its [isolated timings](../../build/checks/fps1080/trace/srank1/Hall-aux/isolate-time.json) show a slightly longer GPU frame.

### Exact cone rejection and aligned reservoir transfers

The lighting passes rank the same finite lights and add the PDF of every overlapping proposal. The previous code did a full three-component segment test on each sphere separately. For long lists this trial tests two perpendicular components for four spheres together, using the original full test on surviving bits in the same order. Each component is bounded by the length of the cross product. The radius allowance exceeds the diagonal bound, with an additional guard for cancellation when the receiver is far from the origin. The chosen aperture is always visited. Rectangle groups and list ends are masked by absolute guide index. Short lists keep their direct loop.

The new transposed data costs 768 bytes per guide block. The 48-byte reservoir and its ray-generation payload use three aligned 16-byte groups and preserve every bit of the original twelve words. All three REBLUR resolve paths choose a 16×16 tile on hardware supporting its dimensions and invocation count, or 8×8 otherwise. No sampling rate, cache cell, history length, visibility test or ray limit changes.

An [instrumented comparison](../../build/checks/fps1080/gcpf-proof.json) evaluated the original and proposed PDF in the same invocation on two fixed and four moving phases per view. All 75,614,538 evaluations matched, including 14,660,233 positive densities. The new pretest ruled out 1,915,978,512 of 1,933,546,028 individual checks on long lists. Bistro used the direct loop. The count measures avoided PDF tests, with no reduction in ray initiations.

The [first four pairs](../../build/checks/fps1080/gcfgpair-report/compare.json) and [four more on both moving NewSponza paths](../../build/checks/fps1080/gcfx4-report/compare.json) gave 64 separate ZenApp launches. Order alternated within each pair. The [combined results](../../build/checks/fps1080/gcf-pooled.json) include every measured interval, 10,684 per arm. Each launch warmed 128 frames. Fixed runs kept the final 300 intervals of 400 frames. Moving runs kept all 335 or 359 intervals. FPS is 1,000 divided by mean frame time. Each p95 is averaged over launches. Uncertainty is one standard error across paired differences. The last column is the number of pairs faster on mean and p95 respectively.

| Route | Pairs | FPS before → after | Mean ms | p95 ms | Mean saving ms | Wins, mean / p95 |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Bistro fixed | 4 | 95.14 → 95.88 | 10.511 → 10.430 | 11.642 → 11.342 | 0.080 ± 0.019 | 4 / 4 |
| Bistro moving | 4 | 106.22 → 106.86 | 9.414 → 9.358 | 11.357 → 11.157 | 0.056 ± 0.016 | 4 / 4 |
| Floor fixed | 4 | 101.78 → 102.56 | 9.825 → 9.751 | 10.823 → 10.608 | 0.075 ± 0.003 | 4 / 4 |
| Floor moving | 8 | 101.26 → 102.00 | 9.876 → 9.804 | 10.917 → 10.764 | 0.072 ± 0.077 | 7 / 7 |
| Atrium fixed | 4 | 92.66 → 93.31 | 10.792 → 10.717 | 11.834 → 11.712 | 0.075 ± 0.021 | 4 / 4 |
| Atrium moving | 8 | 89.78 → 90.80 | 11.138 → 11.014 | 12.241 → 11.919 | 0.124 ± 0.007 | 8 / 8 |

Two [floor intervals in the second trial](../../build/checks/fps1080/runs/gcfgpairall2-Sponza-pm/present.csv) lasted 170.25 and 60.57 ms. The immediate cause remains unresolved. The initial four pairs for this route averaged 9.868 → 9.874 ms and the next four 9.883 → 9.733 ms. The pooled mean is uncertain despite the consistent direction of seven pairs.

A [360-frame replay with validation](../../build/checks/fps1080/floors/gcpfreturn/results.json) measured the brightest 20×20 floor change at 4.27/255, identical to the previous build and below the 8/255 limit.

The [paired image check](../../build/checks/fps1080/gcfviews-report/views.md) covered 48 cold frames per view, all 336 moving Bistro frames and both 360-frame NewSponza paths. The only pixel over two display levels was (491, 386) on atrium frame 231. Its maximum channel difference was 3/255. At that pixel, luma changed from 31.11 to 28.97 against 33.19 in a [48-frame held reference](../../build/checks/fps1080/gcfviews-report/Hall-pm-held.json). The frame-wide mean absolute luma error against that reference was 0.702/255 in both builds. The largest 20×20 patch difference across all six tests was 0.0352/255. No flash events were added or removed. The maximum change in average frame-to-frame absolute difference was 0.00000245 display levels.

The expanded shader reflection test requires 3,744 bytes across all eight cache-update layouts. The original test correctly rejected the additional 768 bytes until its expected layout included the matrix array. The existing connection-energy test now compares a full PDF scan with the screened path for mixed rectangle runs, partially filled groups and overlapping apertures on both sides of a 32-bit mask boundary.

## Matched traces after cone screening and reservoir alignment

The [retained Release build](../../build/checks/fps1080/gcref.json) has SHA-256 `01f093286c41a9f8362491d43a08d4afdd89a71dcc844a58ad229ef5d80bd6bb`. Its application shaders match the 64 paired launches. A full build added the updated overlap test and regenerated five instrumented ZenTest cache probes. Two full runs passed all 20 unit checks and 24 selected GPU checks, including the four combinations of recording and async compute. The second reproduced the exact six changed test hashes. All 343 application modules passed SPIR-V and Vulkan validation with spirv-val.

I repeated the three GPU Trace captures using the [original method](#capture-and-measurement), 128 warm-up frames and the same nominal 16-frame moving interval at native 1920×1080. All times below are in ms. The three trace statistics cover those 16 frames. Dispatches use medians. Route GPU spans and mean inter-frame gaps come from separate normal timestamp runs after the first 15 measured frames. They exclude presentation delay. Use [paired present intervals](ZenApp1080pBistroNewSponza20261226.md#native-presentation) for the FPS goals.

| Moving view | Trace SHA-256 prefix | Mean/median/p95 | Spec/diff | Update/reuse | Classify/resolve | Route GPU mean/p95 | Gap |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| [NewSponza atrium](../../build/checks/fps1080/trace/gct2/Hall-pm/tracecheck.json) | 8a9a53a67299 | 11.283/11.110/11.882 | 2.518/2.010 | 0.677/0.662 | 0.011/0.394 | 10.893/11.512 | 0.034 |
| [NewSponza floor](../../build/checks/fps1080/trace/gct2/Sponza-pm/tracecheck.json) | b4ddd46c9986 | 10.313/10.216/11.121 | 2.433/1.878 | 0.676/0.577 | 0.012/0.267 | 9.575/10.361 | 0.030 |
| [BistroExterior](../../build/checks/fps1080/trace/gct2/Bistro-pm/tracecheck.json) | bd52119723ff | 10.386/10.307/11.153 | 2.724/1.762 | 0.629/0.907 | 0.012/0.452 | 9.109/10.714 | 0.028 |

| Atrium marker | ms | SM/RT | Occ/RF | Regs | Lanes/on | Ready/sel | L1/L2/DRAM | Local MB | Long M/R | Barrier/branch/wait/no inst |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| OffScreen | 0.869 | 24.5/0.0 | 15.8/32.0 | — | 27.5/26.4 | 1.53/1.05 | 20.8/34.9/39.8 | 0.0 | 35.9/0.0 | 0.0/7.5/21.2/4.1 |
| ReceiverCoverage | 0.219 | 25.7/0.0 | 16.4/12.8 | — | 27.9/26.7 | 1.96/1.27 | 27.4/70.8/53.0 | 0.0 | 38.1/0.0 | 0.0/1.7/20.8/1.4 |
| EnvironmentSourceCenters | 0.308 | 30.7/75.1 | 37.8/84.7 | 96 | 23.9/23.2 | 1.77/1.23 | 10.1/6.7/21.2 | 0.0 | 18.4/28.5 | 18.4/2.3/9.8/2.3 |
| ReceiverVisibility | 0.524 | 42.9/57.0 | 34.6/77.9 | 96 | 24.3/23.1 | 2.62/1.74 | 14.1/9.1/13.0 | 0.0 | 15.5/21.2 | 10.8/3.6/14.9/4.9 |
| PerPixelSpecularLighting | 2.518 | 30.9/20.0 | 30.9/93.3 | — | 20.9/19.8 | 1.69/1.23 | 18.1/53.1/34.8 | 621.4 | 29.3/10.7 | 0.3/3.1/15.2/22.4 |
| PerPixelDiffuseLighting | 2.010 | 30.3/24.9 | 31.7/95.8 | — | 22.8/21.4 | 1.63/1.20 | 22.6/53.2/50.6 | 178.4 | 39.4/14.9 | 0.2/3.0/15.2/9.3 |
| DiffuseCacheUpdate | 0.677 | 23.3/12.2 | 24.3/95.7 | 168 | 14.7/14.1 | 1.14/0.94 | 18.8/36.8/32.0 | 1.4 | 37.2/12.8 | 0.0/5.7/16.1/7.2 |
| PerPixelReSTIRTemporal | 0.662 | 14.8/48.7 | 29.7/84.6 | 117 | 25.8/24.7 | 0.67/0.59 | 21.0/38.0/68.1 | 0.2 | 18.0/43.7 | 18.3/1.6/6.3/1.2 |
| REBLURPrepare | 0.198 | 27.0/0.0 | 74.1/83.2 | 48 | 31.1/30.6 | 1.57/1.10 | 16.4/28.0/82.0 | 0.0 | 83.6/0.0 | 1.0/0.8/5.6/0.5 |
| Classify tiles | 0.011 | 15.5/0.0 | 47.6/45.1 | 18 | 31.7/30.4 | 1.37/0.93 | 17.7/17.1/83.4 | 0.0 | 60.1/0.0 | 9.7/0.5/5.5/0.3 |
| Pre-pass | 0.203 | 85.4/0.0 | 63.4/94.6 | 62 | 32.0/31.6 | 13.87/3.66 | 46.5/70.9/35.0 | 0.0 | 33.7/0.0 | 0.0/0.3/9.6/1.1 |
| Temporal accumulation | 0.327 | 55.5/0.0 | 32.2/95.4 | 128 | 31.2/30.9 | 4.35/2.27 | 27.4/24.3/57.6 | 0.0 | 49.7/0.0 | 5.4/0.3/6.4/0.9 |
| History fix | 0.213 | 44.5/0.0 | 22.3/38.1 | 72 | 28.4/28.3 | 2.61/1.84 | 43.0/17.6/37.6 | 0.0 | 51.9/0.0 | 3.2/0.5/7.1/1.6 |
| Blur | 0.335 | 45.3/0.0 | 19.6/29.4 | 64 | 32.0/31.7 | 3.29/1.96 | 14.3/18.3/19.4 | 82.3 | 32.0/0.0 | 1.6/0.1/14.2/0.4 |
| Post-blur | 0.179 | 84.4/0.0 | 53.7/90.4 | 72 | 32.0/31.7 | 15.21/3.47 | 28.6/44.0/37.4 | 0.6 | 13.3/0.0 | 1.5/0.1/9.0/0.6 |
| Temporal stabilization | 0.141 | 44.4/0.0 | 79.2/90.0 | 48 | 32.0/31.1 | 3.98/1.81 | 22.0/32.1/85.6 | 0.0 | 75.9/0.0 | 3.2/0.1/3.6/0.1 |
| REBLURResolve | 0.394 | 55.5/0.0 | 55.6/83.2 | 63 | 18.2/17.6 | 4.18/2.32 | 43.5/26.3/39.3 | 0.0 | 57.6/0.0 | 0.7/2.2/17.9/1.2 |
| SceneLighting | 0.235 | 16.1/0.0 | 20.0/71.6 | — | 29.0/28.0 | 0.73/0.65 | 17.1/20.6/46.0 | 0.0 | 74.4/0.0 | 0.0/1.7/10.1/2.7 |
| ForwardTranslucent | 0.374 | 22.7/4.3 | 14.0/57.5 | — | 20.1/19.0 | 1.07/0.92 | 5.7/5.5/6.8 | 6.2 | 28.9/6.6 | 3.2/6.4/23.6/5.3 |
| ForwardToneMap | 0.129 | 60.9/0.0 | 51.8/70.5 | — | 16.7/16.3 | 5.30/2.61 | 12.6/9.4/18.1 | 0.0 | 35.1/0.0 | 0.0/5.2/21.6/9.4 |
| TemporalAA | 0.160 | 74.5/0.0 | 53.9/91.1 | — | 31.7/31.3 | 8.90/3.02 | 30.7/25.3/56.3 | 0.0 | 42.7/0.0 | 0.0/0.9/8.4/3.1 |

The [full per-pass table](../../build/checks/fps1080/trace/gct2/by-route.csv) covers all three routes, with the [same counter definitions and limits](#execution-counters). Vulkan supplied no executable entries for the RT programs. No register ranges or live counts from the earlier builds were carried forward. For temporal reuse the compiler reported 117 registers, down from 128. The atrium cache update still used 168 registers with an 835,584-byte executable and 8,192 bytes of shared memory. The new traces and raw export sheets were removed after compressing the per-frame counter data and saving the capture identities.

**Separating work from waiting.** Atrium Classify tiles measured 0.209 in normal timestamps, 0.0108 with isolation and 0.011 in GPU Trace. The floor measured 0.213 and 0.0105 in the first two tests, Bistro 0.191 and 0.0098. Prepare overlaps the classification marker. Specular also covers 0.496 / 0.490 / 0.128 of the receiver visibility marker in normal atrium / floor / Bistro scheduling. The marker durations double-count that time. Warp barrier samples describe stalls inside the dispatch and cannot establish a queue wait.

**Where the slow frames occur.** I partitioned the GPU span by successive completion times, counting overlap once. This assigns time to completion intervals, without isolating a causal cost. In [Bistro](../../build/checks/fps1080/trace/gct2/Bistro-aux/critical-results.json) the slowest 5% averaged 1.886 above the mean. Specular, diffuse and GBuffer accounted for 0.503, 0.430 and 0.335 of the difference. The [floor](../../build/checks/fps1080/trace/gct2/Sponza-aux/critical-results.json) added 0.942, including 0.169 diffuse and 0.146 direct visibility. The [atrium](../../build/checks/fps1080/trace/gct2/Hall-aux/critical-results.json) added 0.779, including 0.136 sky centers, 0.128 diffuse and 0.114 cache update.

**Work in priority order**

1. Simplify the common glossy route while keeping exceptional paths exact. Local traffic fell from 686 to 621 MB in the atrium, but only 19.8 lanes were enabled and 22.4% of sampled warp states lacked an instruction. Low ready-warp counts with 93% register allocation and modest throughput point to latency and divergence. Local traffic alone cannot identify spills.
2. Reduce diffuse material and lighting work after a hit, subject to the motion and mixed-cell checks. Diffuse has 39.4% long memory scoreboard samples and 14.9% long RT scoreboard samples. The cache update has especially poor lane use. Check the cost of exceptional material continuations there as well.
3. Temporal reuse shows RT dependency and memory traffic together. It still spends 43.7% of sampled states waiting on the RT long scoreboard and reaches 68% of DRAM throughput. A reduction in query count must pay for any additional proof or scheduling work.
4. Within denoising, prepare and stabilization approach memory throughput limits. Pre-pass and post-blur instead reach over 84% SM throughput. Removing classification alone can recover very little. The principal opportunity here is to avoid exchanging unnecessary full-frame signals.

### Later scheduling and lighting trials

These trials used the same 16 moving atrium frames as the retained build. The table reports GPU Trace medians in ms. No change in this table met the criteria for adoption.

| Trial | Specular | Diffuse | Whole frame | Other costs |
| --- | ---: | ---: | ---: | --- |
| [Reference](../../build/checks/fps1080/trace/gct2/Hall-pm/medians.csv) | 2.518 | 2.010 | 11.110 | Specular enabled 19.8 lanes and transferred 621 MB of local data |
| [Regroup by material before vertex fetch](../../build/checks/fps1080/trace/hmat1/Hall-pm/medians.csv) | 3.205 | 2.379 | 12.176 | 17.9 lanes and 979 MB. Samples with no instruction rose from 22.4% to 32.1% |
| [Defer the exceptional cache paths](../../build/checks/fps1080/trace/replayc3/Hall-pm/medians.csv) | 2.501 | 2.018 | 11.240 | The ordinary update still used 168 registers. Isolated update plus replay took 0.688 ms versus 0.676 ms |
| [Tabulate sky sampling](../../build/checks/fps1080/trace/skygrid1/Hall-pm/medians.csv) | 2.511 | 1.971 | 11.150 | Precomputing nine nodes and rounded CDF intervals for 512² × 6 cells added 66 MiB |

A separate test used mixed cache cells for diffuse receivers with a new estimate of direct light and reflectance. It also checked that reprojecting the previous receiver returned to the current pixel. Diffuse lighting saved 0.302 ms on the moving atrium route and 0.303 ms with isolated timestamps. The floor's [64-frame variance check](../../build/checks/fps1080/rrmix1var.log) failed the quality requirement. Post-TAA variance rose 8.07% across valid pixels and 9.78% at grazing angles.

A [48-frame hold at the exact projection of Bistro frame 113](../../build/checks/fps1080/runs/gct2mark113-Bistro-pmfull/mark.json) separated two effects. For a 20×20 patch at (120, 1060), checking the round trip alone changed luma from 55.25 to 35.68 against a settled 38.52. At (619, 956), it changed 69.36 to 75.31 against 68.80. Adding cache reuse produced 35.49 and 75.33 respectively. Neither change was retained.

### Reusing a diffuse hit for rough specular transport

The diffuse path kept its sampling distribution. Qualifying rough receivers split the specular integral between the diffuse draw and an independent glossy draw. The shared draw carried the traced hit or a compatible cached response. Sharp, anisotropic and layered paths stayed independent. The [split weights](../../build/checks/fps1080/partmeasure.py) conserve the target integral in quadrature. This test also measured variance after filtering.

The [control](../../build/checks/fps1080/cntgct2-pm-per-pass.md) and [trial](../../build/checks/fps1080/cntsplitdon1-pm-per-pass.md) used the same moving camera phases 152, 160, 277 and 392. Counts include the two lighting passes, temporal reconnections and cache updates. Direct receiver lighting is separate. These are millions of ray initiations per frame from diagnostic runs. The numbers exclude attempts that skip traversal.

| Route | GI before | GI after | Saved glossy primary | Saved shadow | Net saved |
| --- | ---: | ---: | ---: | ---: | ---: |
| Bistro | 6.150 | 5.362 | 0.779 | 0.008 | 0.789 |
| Floor | 7.792 | 7.283 | 0.517 | −0.008 | 0.509 |
| Atrium | 8.030 | 7.402 | 0.603 | 0.020 | 0.628 |

The [atrium trace](../../build/checks/fps1080/trace/splitdon1/Hall-pm/medians.csv) took 11.697 ms versus 11.110 ms. The glossy pass increased from 2.518 to 2.963 ms, with 14.9 enabled lanes versus 19.8. Samples with no instruction rose from 22.4% to 37.9%. Diffuse rose from 2.010 to 2.116 ms. The extra handoff occupied 31.64 MiB per frame in flight. On Bistro, [64-frame variance](../../build/checks/fps1080/splitdon1var.log) rose 49.12% for raw specular and 13.76% after filtering. We rejected the trial.

### Can diffuse hits use the mixed outgoing estimate?

The [survey](../../build/checks/fps1080/mixsurvey.py) left hit lighting and the ReSTIR estimator intact. On each fixed view it sampled one pixel in 16 by hash for phases 145–160, recording opaque first hits that passed the diffuse material and footprint checks but had a mixed cache cell. It evaluated the outgoing estimate and the current shading for the same direction and weight. All percentages below refer to this subset. Visible draws have a nonzero transmittance for the sampled connection. The local share is the part of the fresh result that stays at the receiver when ReSTIR shifts the endpoint.

| View | Sampled hits | Visible draws | Energy in those draws | Local share | Change in hit energy with cache |
| --- | ---: | ---: | ---: | ---: | ---: |
| [Bistro](../../build/checks/fps1080/runs/cellsD1-Bistro-p/cellstudy.json) | 104,576 | 13.62% | 78.61% | 13.82% | −4.41% |
| [Floor](../../build/checks/fps1080/runs/cellsD1-Sponza-p/cellstudy.json) | 211,088 | 2.54% | 31.44% | 23.64% | −3.31% |
| [Atrium](../../build/checks/fps1080/runs/cellsD1-Hall-p/cellstudy.json) | 300,332 | 10.20% | 72.71% | 23.00% | −0.41% |

Bistro had no eligible local point or spot light in the sampled set. A minimum distance to those lights cannot by itself make this transfer safe. A small net error can also hide cancellation between visible and blocked estimates. We kept the exact diffuse path. These diagnostics measure the sampled estimator before temporal reuse and denoising. They do not measure a change in final pixel brightness.

### Scheduling the first cache vertex

Deferring the first vertex's lighting until after the bounce walk reduced the moving atrium cache pass from 0.676 to [0.660 ms](../../build/checks/fps1080/trace/crootd1/Hall-pm/medians.csv). The trace frame median rose from 11.110 to 11.150 ms. A [separate first-vertex dispatch](../../build/checks/fps1080/trace/crootp1/Hall-pm/medians.csv) ran with 23.7 enabled lanes against 13.4 for the remaining walk. The two markers cost 0.123 and 0.573 ms, the handoff required 1.98 MiB per frame in flight, and the frame median was 11.184 ms. Neither schedule earned a longer timing run.

## Visibility inputs and guide paths

On 28 December the [Release build](../../build/checks/fps1080/vgref.json) kept the virtual guide calculation on diffuse paths and removed unused texture dependencies from alpha-only visibility. The implementation follows the per-pass inputs in UE5's RenderGraphBuilder.cpp and RTXGI's separate resource sets in Samples/IndirectDiffuse. A pending material edit still exposes all textures. A [GPU regression test](../../ZenTest/RenderCore/GPU/Modules/SceneGeometryUpdatesTests.inl) changes a material with permuted texture slots and checks the physical alpha slot before and after the change of material workflow.

The [fixed Bistro profile](../../build/checks/fps1080/vgtime1.log) recorded 2,693 read declarations against 5,093 in the previous build. Mean CPU time outside the completion wait fell from 4.725 to 3.469 ms, including graph compilation from 1.348 to 0.892 ms. This comparison uses 300 measured intervals per launch. CPU headroom does not translate directly into GPU frame time.

The same capture conditions and counter definitions apply as above. The three captures used SHA-256 `6109ae5cdc497747daffec5daa3cc0dbbfd4a7c6c033f4acfec5ce4db79c00ea`. The [per-pass CSV](../../build/checks/fps1080/trace/vgtt2/by-route.csv) joins GPU Trace, compiler and isolated timing measurements. See the [atrium table](../../build/checks/fps1080/trace/vgtt2/digest.md) and [paired counter changes](../../build/checks/fps1080/trace/vgtt2/compare-gct2.csv). Times are in ms.

| Moving view | Trace SHA-256 prefix | Mean/median/p95 | Spec/diff | Update/reuse | Classify/resolve | Route GPU mean/p95 | Gap |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| [NewSponza atrium](../../build/checks/fps1080/trace/vgtt2/Hall-pm/tracecheck.json) | 92c8f615e04b | 11.235/11.160/11.660 | 2.357/2.015 | 0.671/0.657 | 0.012/0.394 | 10.834/11.584 | 0.033 |
| [NewSponza floor](../../build/checks/fps1080/trace/vgtt2/Sponza-pm/tracecheck.json) | e19d0317eceb | 10.208/10.202/10.960 | 2.389/1.913 | 0.668/0.574 | 0.011/0.266 | 9.518/10.317 | 0.032 |
| [BistroExterior](../../build/checks/fps1080/trace/vgtt2/Bistro-pm/tracecheck.json) | 475d5c21427b | 11.046/10.615/12.751 | 2.933/1.754 | 0.611/0.916 | 0.012/0.454 | 9.188/10.907 | 0.031 |

The 16-frame specular medians on atrium and floor fell from 2.518 and 2.433 ms. Local traffic fell from 621 to 240 MB and from 678 to 258 MB. Bistro's specular trace rose from 2.724 to 2.933 ms. [Isolated timestamps](../../build/checks/fps1080/trace/vgtt2/Bistro-aux/isolate-time.json) in the Bistro window fell from 2.706 to 2.592 ms. Across the full route the non-overlapping specular portion was nearly flat at 2.351 to 2.349 ms. The corresponding portions fell by 0.105 ms on the floor and 0.102 ms in the atrium. Timing variation in the short window limits attribution on Bistro. The [24 presentation pairs](../../build/checks/fps1080/vgcp-report/compare.json) measure the end result.

[Moving atrium timing](../../build/checks/fps1080/trace/vgtt2/Hall-aux/front-end-breakdown.json) shows a mean 0.051 ms gap immediately after G-buffer culling. That gap averaged 0.181 ms on the slowest 5% of frames. Frame 183 had 1.129 ms between the end of culling and the first sort marker. Treat this as time outside the pass markers. These timestamps alone cannot distinguish scheduling, synchronization or external activity. Sorting cannot recover the entire interval.

### Static geometry across transforms

A trial baked compatible static transforms into a position stream before grouping geometry into larger BLASes. It respected ray masks and material metadata. UE5's VulkanRayTracing.cpp and RTXGI's AccelStructBuilder.cpp provided the local references. For 81,677 sampled ray segments across the fixed views, mean bounding-box intersections fell from 5.55/5.59/6.14 to a projected 2.95/2.97/3.65 on Bistro, floor and atrium. This models overlap, not the number of hardware traversal operations.

[Measured moving views](../../build/checks/fps1080/trace/aw1/compare-gct2.csv) showed lower RT activity but higher DRAM traffic. Bistro added 557 MB per frame and went from 10.307 to 10.589 ms. The atrium went from 11.110 to 11.232 ms. [Bistro startup](../../build/checks/fps1080/aw1-quality.json) also changed by up to 78 display levels. We rejected the geometry change.

### Calibrated submission timing

[The calibrated runs](../../build/checks/fps1080/vgqcal.log) used the same native camera routes on the build with separate guide paths and narrower visibility inputs. These are mean milliseconds. CPU excludes the frame completion wait. Queued runs from the end of the CPU submit call to the first GPU timestamp. Submit to end runs from the start of that call to the last GPU timestamp, so it includes the queued interval. The gap spans successive GPU frames.

| Route | CPU | Submit | Queued | GPU | Submit to end | Gap |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| [Bistro, fixed](../../build/checks/fps1080/runs/lagvg-Bistro-tc/latency.json) | 4.036 | 0.050 | 5.631 | 10.192 | 15.873 | 0.028 |
| [Bistro, moving](../../build/checks/fps1080/runs/lagvg-Bistro-tcm/latency.json) | 3.430 | 0.045 | 5.213 | 9.127 | 14.384 | 0.032 |
| [Floor, fixed](../../build/checks/fps1080/runs/lagvg-Sponza-tc/latency.json) | 2.192 | 0.036 | 6.828 | 9.476 | 16.340 | 0.030 |
| [Floor, moving](../../build/checks/fps1080/runs/lagvg-Sponza-tcm/latency.json) | 2.481 | 0.040 | 6.451 | 9.499 | 15.990 | 0.028 |
| [Atrium, fixed](../../build/checks/fps1080/runs/lagvg-Hall-tc/latency.json) | 2.348 | 0.038 | 7.617 | 10.402 | 18.056 | 0.029 |
| [Atrium, moving](../../build/checks/fps1080/runs/lagvg-Hall-tcm/latency.json) | 3.132 | 0.037 | 7.247 | 10.858 | 18.141 | 0.037 |

All 1,302 matched submissions occurred during execution of the prior GPU frame. The maximum reported calibration deviation was 8.864 microseconds. GPU work determines throughput on these runs. The submit-to-end interval excludes display scanout and input sampling.

### Limits of shared shadow bounds

The [local-light diagnostic](../../build/checks/fps1080/shadowgap.py) sampled one in sixteen clear, traced local connections in the moving receiver visibility pass. It used the same shadow mask and forced opaque intersections in the diagnostic extension so alpha-tested and thin geometry also constrain the clearance. The real connection kept its original result. Frames 152, 160, 277 and 392 had 32,400 complete group records each.

- On the [floor](../../build/checks/fps1080/runs/clearv1-Sponza-pm/clearance.json), 28,449 of 523,184 sampled clear rays (5.44%) had more than the endpoint margin beyond the receiver.
- In the [atrium](../../build/checks/fps1080/runs/clearv2-Hall-pm/clearance.json), 11,954 of 221,967 (5.39%) met this condition. [Bistro](../../build/checks/fps1080/runs/clearv2-Bistro-pm/clearance.json) had no traced local shadows in these frames.

This projects to about 114,000 and 48,000 queries per frame respectively before testing coverage of an entire beam. These are opportunities for a clearance test using that margin. The diagnostic itself saves no queries.

A separate [sky trial](../../build/checks/fps1080/skydepth.py) replaced the reverse ray per tile and light with four 1024² world-space orthographic maps. A common opaque triangle had to cover all four expanded cell corners and the receiver had to lie below its plane bound. Uncertain cells used the full query. The extra storage was 16 MiB plus projection axes. The [28 comparisons](../../build/checks/fps1080/skybound2out.log) differed by at most one display level. From [reference](../../build/checks/fps1080/vgRoute.log) to [trial](../../build/checks/fps1080/skybound2timing.log), the non-overlapping sky center interval fell from 0.143/0.205/0.314 to 0.107/0.179/0.302 ms in Bistro/floor/atrium order. The moving GPU frame means rose from 9.188/9.518/10.834 to 9.190/9.532/10.853 ms. With no observed frame gain in the screen, we kept the tile method.

### Finding a common blocker behind a thin silhouette

The first triangle seen from the sky often covers only part of the footprint. The second trial considers later intersections along the same beam until it finds a hard opaque face covering all four expanded corners. Only that proof can shorten the search. A triangle is convex and its depth in an orthographic projection is affine, so the smallest corner depth bounds the entire interior. The bound is rounded inward with a plane and position error margin. An uncertain cell, receiver outside the projection, or refractive volume retains the ordinary visibility query. This does not replace any of the light proposals or alter a PDF. Using the bounds to change secondary light selection produced [large startup differences](../../build/checks/fps1080/skytransfer1out.log) and was rejected.

One stable geometry and source pair builds the grid on the next submitted view. Subsequent frames import its contents. The 1024² cap costs 16 MiB and 192 bytes of axes per view for four source slots. The reference points were the projected directional depths and slope checks in UE5’s VirtualShadowMapProjectionCommon.ush and material-aware traversal in RTXGI’s Pathtracer.hlsl.

The [instrumented run](../../build/checks/fps1080/mapproof3-totals.json) also executed each real hardware query, even for a proven shadow. All 1,689 frames reported a completion marker and zero false occlusion reports. We collected every workgroup at 18 phases across the six runs, including 88,345,657 in-scene segments. Including the former tile probes, the number of queries fell from 13,542,594 to 6,431,075 in those phases. The [512² variant](../../build/checks/fps1080/mapproof2-totals.json) required 10,673,882. Its smaller footprint cost additional hardware work on the floor. These are counts from the continuous, warmed path. The separate one-time grid build is charged in application runs.

| Moving view | Tile queries | 512² queries | 1024² queries | Tile ms | 1024² ms |
| --- | ---: | ---: | ---: | ---: | ---: |
| BistroExterior | 242,958 | 232,292 | 166,038 | 0.143 | 0.080 |
| NewSponza floor | 595,362 | 1,022,097 | 466,995 | 0.205 | 0.154 |
| NewSponza atrium | 1,540,751 | 570,418 | 484,104 | 0.314 | 0.192 |

Query counts average the four sampled moving frames per view. The [trial](../../build/checks/fps1080/skykeep3tim.log) and [reference](../../build/checks/fps1080/vgRoute.log) timings cover the moving route. The [28 image pairs](../../build/checks/fps1080/skykeep3out.log) stayed within one 8-bit step. The [64-frame windows](../../build/checks/fps1080/mapproof3chk.log) changed mean energy by at most 0.000026% and variance by at most 0.016% over seven signals, including the grazing subset.

### Separating ray work from mixed GPU intervals

The [16 moving Bistro samples](../../build/checks/fps1080/trace/vgtt2/pressure-frames.csv) from the previous build have a 2.933 ms median specular marker. Six samples had at least 99% synchronous compute activity and zero screen-pipe activity. The other ten included a gap or raster work. This split is a diagnostic for overlap. All samples remain in frame timing. The counters cannot identify which process caused a gap.

| Specular sample set | Count | ms | SM % | RT % | Occupancy % | RF % | Ready / selected | Enabled lanes | RT active ms | Local read / write MB |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| All | 16 | 2.933 | 22.0 | 25.0 | 27.8 | 83.7 | 1.04 / 0.85 | 18.3 | 0.733 | 321.5 / 209.6 |
| Continuous compute | 6 | 2.581 | 24.2 | 28.4 | 31.2 | 94.2 | 1.18 / 0.97 | 18.2 | 0.733 | 321.4 / 209.5 |
| Other | 10 | 3.144 | 21.2 | 23.3 | 25.8 | 77.7 | 0.96 / 0.79 | 18.5 | 0.732 | 321.5 / 209.6 |

RT active ms is the median of each sample’s duration multiplied by its RT busy fraction. It overlaps other work. The stable RT activity and local traffic help explain how a longer marker can reduce elapsed-cycle utilization with the same shader. The [isolated timestamp median](../../build/checks/fps1080/trace/vgtt2/Bistro-aux/isolate-time.json) was 2.592 ms. Continuous intervals still show a nearly full register file and only about 18 enabled lanes. Ready and selected are PC sampler estimates at TPC scope. The local path includes addressable storage and [state preserved across trace and reorder calls](https://developer.nvidia.com/sites/default/files/akamai/gameworks/ser-whitepaper.pdf#page=12). Its byte count cannot by itself identify register spills.
