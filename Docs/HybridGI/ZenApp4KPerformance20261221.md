# ZenApp GI performance at native 4K

21 December 2026 · RTX 5080 · Vulkan · Release · 3840 × 2160

[Interactive report and pass explorer](../../build/gi-4k-20261221/dashboard.html) · [Pass data](../../build/gi-4k-20261221/passes.csv) · [Evidence directory](../../build/gi-4k-20261221/)

## What limits the frame

**The current 4K preset misses 30 FPS in all three fixed views.** Every one of 1,800 warmed frames took longer than 33.33 ms. At normal clocks, reaching that budget on the mean requires cutting frame time by 28% in Bistro, 13% in HarborWard New and 27% in Cyberpunk. These percentages describe the gaps to a reference budget.

**Start with hit shading.** The two per-pixel shade markers together span 40–51% of the measured GPU frame. Specular shading is the longest individual marker in each standard trace. Its active-lane efficiency is only 34–50%. Bistro also spends substantially more time in ray traversal. Both HarborWard versions pay a separate opaque forward pass that deserves its own investigation.

**VRAM risk is concentrated in Bistro.** Minimum observed local heap headroom in the steady window was 1.42 GiB. The other two scenes retained at least 7.9 GiB. Frame-wide DRAM throughput in standard captures was 23–29% of peak. Some short denoiser kernels approached peak rates.

## Application frame times

Three independent launches per scene at normal clocks. Each run rendered 128 hidden warm-up frames and 300 visible frames. Statistics use visible frames 101–300. FPS is 1,000 divided by the pooled mean of ZenApp’s CPU-side frame interval, including waits. An independent wall-time check follows below.

| Setup and view | Mean ms | Median ms | p95 ms | p99 ms | Max ms | FPS | Run means, ms | Gap to 30 FPS, ms |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Bistro · Street | 46.37 | 44.90 | 57.69 | 64.49 | 88.75 | 21.57 | 44.82–47.60 | 13.03 |
| HarborWard New · Junction | 38.27 | 37.13 | 45.59 | 56.81 | 74.45 | 26.13 | 36.66–40.06 | 4.93 |
| HarborWard Cyberpunk · Junction | 45.86 | 44.37 | 56.23 | 76.55 | 78.61 | 21.81 | 44.77–46.44 | 12.52 |

| Scene and run | Mean ms | p95 ms | Log wall ms | Startup s | Hidden s | GPU MHz | Board W | GPU busy % |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Bistro 1 | 44.82 | 46.12 | 45.08 | 6.90 | 6.73 | 2,992 | 360 | 100 |
| Bistro 2 | 47.60 | 62.21 | 47.86 | 6.74 | 7.62 | 2,974 | 359 | 100 |
| Bistro 3 | 46.69 | 48.08 | 47.01 | 6.76 | 10.49 | 2,977 | 360 | 100 |
| New 1 | 38.08 | 41.35 | 38.22 | 6.45 | 4.83 | 3,000 | 327 | 100 |
| New 2 | 36.66 | 38.32 | 36.80 | 6.42 | 5.28 | 2,985 | 342 | 100 |
| New 3 | 40.06 | 51.85 | 40.23 | 6.49 | 4.87 | 2,992 | 327 | 100 |
| Cyberpunk 1 | 44.77 | 46.26 | 44.85 | 5.18 | 5.77 | 3,000 | 319 | 100 |
| Cyberpunk 2 | 46.36 | 56.23 | 46.52 | 5.20 | 5.76 | 2,992 | 331 | 100 |
| Cyberpunk 3 | 46.44 | 58.17 | 46.61 | 5.19 | 5.77 | 2,992 | 330 | 100 |

ZenApp measures through rendering and the memory query. Some later profile serialization falls outside that timer. Observing log output from frame 99 through 299 gives a second, approximate elapsed time per frame that includes that overhead. It differs by about 0.08–0.32 ms. Neither measurement includes display latency. Startup and hidden warm-up are separate. Clock, power and busy values are adapter-wide medians from 250 ms sampling inside each interval.

## GPU execution at locked base clocks

Nsight Graphics GPU Trace measured the same fixed views at about 2,293 MHz. The application runs above used roughly 3,000 MHz. All pass and bandwidth comparisons below use the locked-clock captures only. These results describe GPU work under instrumentation.

| Scene | Median ms | Mean ms | p95 ms | Max ms | HES median ms | SM % | RT % | Lanes % | L1TEX % | L2 % | L2 hit % |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Bistro | 58.25 | 59.78 | 62.85 | 63.21 | 58.13 | 27.2 | 36.9 | 72.7 | 25.9 | 42.5 | 86.3 |
| New | 46.56 | 46.97 | 47.79 | 50.27 | 47.18 | 35.4 | 19.5 | 74.2 | 19.6 | 34.8 | 82.1 |
| Cyberpunk | 55.78 | 55.98 | 56.92 | 57.09 | 72.00 | 39.3 | 16.2 | 73.5 | 17.6 | 29.8 | 80.8 |

| Scene | Read GB/s | Write GB/s | Total GB/s | DRAM % | GB/frame | L1 wait % | RT wait % | PCIe % |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Bistro | 195.9 | 54.3 | 249.5 | 26.0 | 14.58 | 31.5 | 28.9 | 6.2 |
| New | 184.2 | 65.9 | 250.1 | 26.1 | 11.65 | 38.3 | 9.2 | 6.2 |
| Cyberpunk | 167.5 | 58.0 | 225.4 | 23.5 | 12.58 | 34.9 | 8.0 | 6.2 |

Whole-frame throughput is below the [RTX 5080’s 960 GB/s rating](https://www.nvidia.com/en-us/geforce/graphics-cards/50-series/rtx-5080/). REBLUR preparation, classification and stabilization have much higher local traffic rates. A high rate on a short pass is less important to the budget than the total traffic and time of a long pass. Read, write and total values are independent medians.

### Cyberpunk varies with capture mode

The two standard captures agree on frame time within 0.44 ms. The two short hardware-event captures are consistently slower. Specular shading accounts for most of the observed difference and active compute warps drop substantially. The change coincides with both instrumentation and capture length. Its cause remains unresolved. The repeat also shows that similar frame times can mask large counter differences. Treat the Cyberpunk traffic and occupancy numbers as capture-specific.

| Capture | Frames | GPU ms | Spec shade ms | Diffuse shade ms | Spec CS warps % | GB/s | GB/frame | MHz |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| [Standard 1](../../build/gi-4k-20261221/Cyberpunk-counters/summary.json) | 12 | 55.78 | 15.92 | 9.77 | 31.3 | 225.4 | 12.58 | 2,293 |
| [Standard 2](../../build/gi-4k-20261221/Cyberpunk-repeat12/summary.json) | 12 | 56.22 | 15.61 | 9.90 | 45.8 | 279.7 | 16.23 | 2,293 |
| [HES 1](../../build/gi-4k-20261221/Cyberpunk-events4/summary.json) | 4 | 72.00 | 27.46 | 12.55 | 15.9 | 175.2 | 12.60 | 2,293 |
| [HES 2](../../build/gi-4k-20261221/Cyberpunk-repeat4/summary.json) | 4 | 71.35 | 27.58 | 12.54 | 15.8 | 176.8 | 12.62 | 2,293 |

The main tables use the first complete capture in each mode for all three scenes. The [Cyberpunk repeat data](../../build/gi-4k-20261221/cyberpunk-check.csv) retain all markers from both pairs. The normal-clock application results come from separate runs.

### Where GPU time goes

| Scene | Trace pair ms | Trace % | Shade pair ms | Shade % | REBLUR ms | REBLUR % | Opaque lighting ms |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Bistro | 9.81 | 16.3% | 29.71 | 50.8% | 10.38 | 17.3% | 0.52 |
| New | 3.15 | 6.8% | 18.68 | 40.0% | 8.56 | 18.4% | 9.51 |
| Cyberpunk | 3.06 | 5.5% | 25.65 | 46.0% | 8.75 | 15.7% | 13.96 |

These are sums of marker durations within each frame, followed by medians. REBLUR includes scratch initialization, preparation, filter stages and resolve. Groups are diagnostic and can overlap. Only the GPU frame interval determines frame time. The opaque column shows SceneLighting in Bistro and ForwardOpaque in HarborWard. Their responsibilities differ.

**Bistro.** Diffuse and specular trace markers reach 84% and 75% RT activity. Their L2 hit rates are near 95% and both spend over half of sampled warp states on RT long-scoreboard waits. Diffuse shading still reaches 61% RT activity and 50% RT waits. Its 4.02 GB of interval traffic is the largest of the frame. The two explicit ray dispatches account for only part of ray work.

**HarborWard.** Cyberpunk takes 9.22 ms longer than New in the standard GPU median. Specular shading rises by 4.58 ms, diffuse shading by 2.45 ms and ForwardOpaque by 4.44 ms. EnvironmentSourceCenters falls by 1.56 ms. The primary trace pair stays near 3.1 ms. These are separate marker differences. Content, lighting, camera height and materials differ, so the measurements cannot isolate a single cause.

**Different lighting paths.** [LightingFeature](../../ZenRender/Source/Features/LightingFeature.cpp) consults a [scene-wide material test](../../ZenRender/Source/Features/ForwardDrawCache.cpp) for opaque deferred eligibility. Bistro records receiver visibility and SceneLighting. HarborWard records ClearLightVisibility and ForwardOpaque. [PerPixelGIFeature](../../ZenRender/Source/Features/GI/PerPixelGIFeature.cpp) selects separate normal and roughness guides for clearcoat with reflections. The traces confirm separate diffuse and specular REBLUR chains in both HarborWard scenes and a combined chain in Bistro.

### Hot marker counters

| Scene and marker | ms | SM % | RT % | Lanes % | CS warps % | CS RF % | L1 wait % | RT wait % | GB/s |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Bistro · PerPixelSpecularShade | 15.64 | 21.0 | 21.1 | 34.1 | 29.9 | 89.7 | 32.4 | 34.9 | 195.4 |
| Bistro · PerPixelDiffuseShade | 14.04 | 14.0 | 60.9 | 69.2 | 29.2 | 82.1 | 29.6 | 50.3 | 286.6 |
| Bistro · PerPixelDiffuseTrace | 4.85 | 16.1 | 84.0 | 76.3 | 39.0 | 73.2 | 12.9 | 52.0 | 99.8 |
| Bistro · PerPixelSpecularTrace | 4.72 | 18.7 | 75.4 | 77.8 | 37.2 | 69.7 | 13.9 | 56.0 | 111.3 |
| New · PerPixelSpecularShade | 11.34 | 31.7 | 12.4 | 34.6 | 31.7 | 95.0 | 38.4 | 11.6 | 164.4 |
| New · PerPixelDiffuseShade | 7.32 | 27.0 | 33.2 | 65.0 | 30.9 | 86.9 | 44.8 | 19.3 | 364.2 |
| New · PerPixelDiffuseTrace | 1.55 | 41.9 | 67.7 | 90.5 | 42.3 | 79.3 | 21.0 | 29.6 | 207.6 |
| New · PerPixelSpecularTrace | 1.60 | 43.5 | 63.6 | 87.8 | 42.3 | 79.2 | 21.0 | 27.8 | 187.9 |
| New · ForwardOpaque | 9.51 | 16.8 | 9.9 | 88.7 | 0.0 | 0.0 | 37.0 | 8.4 | 67.5 |
| Cyberpunk · PerPixelSpecularShade | 15.92 | 43.2 | 14.5 | 50.0 | 31.3 | 93.8 | 27.3 | 9.3 | 161.3 |
| Cyberpunk · PerPixelDiffuseShade | 9.77 | 37.4 | 25.8 | 63.1 | 32.3 | 90.8 | 37.7 | 15.2 | 299.7 |
| Cyberpunk · PerPixelDiffuseTrace | 1.54 | 39.5 | 73.2 | 90.2 | 42.0 | 78.8 | 20.6 | 31.2 | 209.1 |
| Cyberpunk · PerPixelSpecularTrace | 1.51 | 41.5 | 77.2 | 87.2 | 42.2 | 79.0 | 20.3 | 28.3 | 195.6 |
| Cyberpunk · ForwardOpaque | 13.96 | 20.3 | 8.8 | 89.1 | 0.0 | 0.0 | 22.2 | 5.8 | 35.7 |

SM and RT show throughput or executed cycles relative to sustained peak. Lanes is average executed threads per instruction as a percentage of warp width. CS warps and RF measure active compute warps and compute register-file allocation. ForwardOpaque is graphics work. L1 and RT waits are shares of sampled warp issue states, including selected and unselected states in the denominator. They cannot be interpreted as fractions of frame time.

## Pass explorer

All 99 named ranges are in graph order. Use the exact label to find a range in its trace. The standard column uses 12 frames. HES is a separate short run with [hardware events](https://docs.nvidia.com/nsight-graphics/UserGuide/gpu-trace-overview.html) for compute boundaries. Prefer HES for short compute dispatches such as DiffuseCacheUpdate, where standard marker timing understates execution. HES measured the cache update at 0.166 ms in Bistro, 0.094 ms in New and 0.102 ms in Cyberpunk. Standard and HES times are kept separate.

Scope traffic and throughput belong to the interval. Overlap and sampling can mix work from nearby passes, particularly below 0.1 ms. The [complete CSV](../../build/gi-4k-20261221/passes.csv) includes cache hit rates, warp and register metrics, CPU recording time, barriers and separate RDG timestamp spans. RDG spans may include preceding work and must never be added. Persistent allocations are shared across passes, so per-pass DRAM traffic and resident VRAM are reported separately.

### Bistro · standard GPU markers and HES comparison

| Order and marker | ms | p95 ms | HES ms | SM % | RT % | Lanes % | Read GB/s | Write GB/s | MB |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 01 WorkspaceClear | 0.003 | 0.004 | 0.003 | 0.0 | 0.0 | 49.8 | 5.0 | 465.5 | 1.5 |
| 02 GBufferFrustumCull | 0.003 | 0.003 | 0.005 | 0.1 | 0.0 | 102.4 | 9.7 | 442.7 | 1.6 |
| 03 REBLURInitializeScratch | 0.156 | 0.157 | 0.155 | 0.0 | 0.0 | 99.6 | 11.4 | 179.4 | 29.8 |
| 04 OffScreen | 2.754 | 2.762 | 2.752 | 49.9 | 0.0 | 89.2 | 181.1 | 205.4 | 1,063.6 |
| 05 EnvironmentSourceCenters | 1.264 | 1.484 | 1.275 | 9.7 | 93.5 | 88.0 | 108.6 | 14.8 | 156.1 |
| 06 PerPixelSpecularTrace | 4.716 | 6.231 | 4.463 | 18.7 | 75.4 | 77.8 | 85.1 | 25.0 | 508.3 |
| 07 PerPixelDiffuseTrace | 4.849 | 4.866 | 4.845 | 16.1 | 84.0 | 76.3 | 75.0 | 24.7 | 485.9 |
| 08 ReceiverCoverage | 1.135 | 1.142 | 1.130 | 55.5 | 0.0 | 88.3 | 207.0 | 114.8 | 364.8 |
| 09 ReceiverVisibilityCoarse | 0.001 | 0.001 | 0.054 | 3.1 | 0.0 | 94.6 | 227.7 | 3.0 | 0.3 |
| 10 ForwardBackground | 0.210 | 0.238 | 0.157 | 15.5 | 4.8 | 99.3 | 87.6 | 207.4 | 61.5 |
| 11 EnvironmentSources | 0.244 | 0.245 | 0.246 | 53.0 | 3.1 | 88.3 | 26.8 | 12.2 | 9.6 |
| 12 DiffuseCacheUpdate | 0.001 | 0.001 | 0.166 | 33.8 | 0.0 | 86.7 | 144.9 | 22.5 | 0.2 |
| 13 ReceiverVisibility | 1.612 | 1.643 | 1.595 | 17.2 | 57.7 | 71.8 | 168.4 | 16.5 | 297.3 |
| 14 PerPixelSpecularShade | 15.643 | 16.892 | 15.552 | 21.0 | 21.1 | 34.1 | 191.2 | 4.4 | 3,068.5 |
| 15 PerPixelDiffuseShade | 14.044 | 14.796 | 13.922 | 14.0 | 60.9 | 69.2 | 252.5 | 35.0 | 4,022.5 |
| 16 REBLURPrepare | 0.877 | 1.516 | 0.831 | 23.8 | 3.5 | 95.9 | 425.7 | 304.9 | 643.2 |
| 17 DiffuseCacheResolve | 0.013 | 0.016 | 0.011 | 11.0 | 0.0 | 80.1 | 367.7 | 402.1 | 10.3 |
| 18 REBLUR_DiffuseSpecular - Classify tiles | 0.038 | 0.038 | 0.036 | 10.5 | 0.0 | 96.8 | 643.5 | 201.1 | 32.1 |
| 19 REBLUR_DiffuseSpecular - Pre-pass | 0.948 | 0.949 | 0.995 | 88.0 | 0.0 | 99.6 | 163.0 | 139.5 | 286.1 |
| 20 REBLUR_DiffuseSpecular - Temporal accumulation | 1.338 | 2.894 | 1.337 | 62.5 | 0.0 | 96.8 | 383.7 | 157.9 | 729.1 |
| 21 REBLUR_DiffuseSpecular - History fix | 1.199 | 1.309 | 1.206 | 48.1 | 0.0 | 74.3 | 167.7 | 121.6 | 347.5 |
| 22 REBLUR_DiffuseSpecular - Blur | 1.827 | 1.848 | 1.852 | 42.0 | 0.0 | 99.6 | 80.5 | 78.4 | 288.4 |
| 23 REBLUR_DiffuseSpecular - Post-blur | 0.845 | 1.315 | 0.846 | 86.9 | 0.0 | 99.7 | 171.2 | 154.1 | 275.3 |
| 24 REBLUR_DiffuseSpecular - Temporal stabilization | 0.596 | 0.597 | 0.599 | 49.9 | 0.0 | 99.7 | 612.8 | 231.2 | 503.2 |
| 25 REBLURResolve | 1.749 | 1.800 | 1.840 | 60.1 | 0.0 | 59.5 | 208.4 | 85.2 | 513.3 |
| 26 SceneLighting | 0.523 | 0.525 | 0.490 | 22.2 | 0.0 | 89.9 | 590.8 | 95.9 | 359.3 |
| 27 ForwardToneMap | 0.668 | 0.670 | 0.667 | 69.3 | 0.0 | 46.8 | 128.9 | 23.7 | 102.1 |
| 28 TemporalAA | 0.540 | 0.542 | 0.540 | 81.6 | 0.0 | 99.4 | 449.0 | 91.9 | 291.1 |
| 29 ScenePresentation | 0.042 | 0.043 | 0.042 | 19.0 | 0.0 | 100.0 | 304.7 | 231.0 | 22.8 |

### HarborWard New · standard GPU markers and HES comparison

| Order and marker | ms | p95 ms | HES ms | SM % | RT % | Lanes % | Read GB/s | Write GB/s | MB |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 01 WorkspaceClear | 0.003 | 0.004 | 0.003 | 0.3 | 0.0 | 100.0 | 22.8 | 470.8 | 1.7 |
| 02 GBufferFrustumCull | 0.003 | 0.003 | 0.005 | 0.3 | 0.0 | 101.8 | 22.8 | 481.9 | 1.7 |
| 03 REBLURInitializeScratch | 0.152 | 0.152 | 0.151 | 0.0 | 0.0 | 100.8 | 35.0 | 110.8 | 22.3 |
| 04 ClearLightVisibility | 0.005 | 0.005 | 0.005 | 0.0 | 0.0 | 45.9 | 26.6 | 129.1 | 0.8 |
| 05 OffScreen | 1.793 | 1.804 | 1.782 | 43.0 | 0.0 | 93.4 | 168.9 | 268.0 | 782.9 |
| 06 EnvironmentSourceCenters | 2.293 | 2.294 | 2.295 | 15.5 | 93.8 | 91.8 | 60.3 | 10.3 | 161.9 |
| 07 PerPixelSpecularTrace | 1.600 | 1.606 | 1.583 | 43.5 | 63.6 | 87.8 | 126.1 | 61.8 | 300.9 |
| 08 PerPixelDiffuseTrace | 1.549 | 1.550 | 1.547 | 41.9 | 67.7 | 90.5 | 127.5 | 80.2 | 321.0 |
| 09 ReceiverCoverage | 0.576 | 0.581 | 0.579 | 47.9 | 0.0 | 91.6 | 211.7 | 179.5 | 225.8 |
| 10 ForwardBackground | 0.204 | 0.446 | 0.152 | 16.0 | 0.0 | 99.6 | 38.5 | 182.8 | 45.2 |
| 11 EnvironmentSources | 0.382 | 0.810 | 0.383 | 46.3 | 18.2 | 68.8 | 51.3 | 15.5 | 25.6 |
| 12 DiffuseCacheUpdate | 0.001 | 0.002 | 0.094 | 33.7 | 0.3 | 88.3 | 80.4 | 32.2 | 0.1 |
| 13 PerPixelSpecularShade | 11.335 | 11.365 | 11.310 | 31.7 | 12.4 | 34.6 | 157.8 | 6.6 | 1,862.6 |
| 14 PerPixelDiffuseShade | 7.321 | 7.552 | 7.214 | 27.0 | 33.2 | 65.0 | 297.4 | 66.7 | 2,661.9 |
| 15 REBLURPrepare | 0.858 | 0.862 | 0.832 | 24.6 | 1.1 | 98.3 | 434.3 | 336.3 | 661.2 |
| 16 DiffuseCacheResolve | 0.013 | 0.013 | 0.010 | 10.6 | 0.0 | 77.5 | 406.6 | 420.1 | 10.4 |
| 17 REBLUR_Diffuse - Classify tiles | 0.033 | 0.034 | 0.030 | 12.9 | 0.0 | 97.8 | 605.9 | 246.3 | 28.1 |
| 18 REBLUR_Diffuse - Pre-pass | 0.391 | 0.392 | 0.410 | 87.6 | 0.0 | 99.8 | 213.5 | 159.3 | 145.7 |
| 19 REBLUR_Diffuse - Temporal accumulation | 0.477 | 0.480 | 0.509 | 66.2 | 0.0 | 99.6 | 666.3 | 184.1 | 406.4 |
| 20 REBLUR_Diffuse - History fix | 0.360 | 0.367 | 0.368 | 72.1 | 0.0 | 82.4 | 259.0 | 156.0 | 149.7 |
| 21 REBLUR_Diffuse - Blur | 0.394 | 0.395 | 0.374 | 84.8 | 0.0 | 99.8 | 159.2 | 187.3 | 136.9 |
| 22 REBLUR_Diffuse - Post-blur | 0.393 | 0.394 | 0.375 | 86.3 | 0.0 | 99.9 | 165.2 | 154.0 | 125.5 |
| 23 REBLUR_Diffuse - Temporal stabilization | 0.347 | 0.350 | 0.351 | 39.6 | 0.0 | 99.9 | 655.2 | 197.5 | 295.8 |
| 24 REBLUR_Specular - Classify tiles | 0.034 | 0.035 | 0.032 | 14.5 | 0.0 | 99.9 | 639.3 | 234.5 | 29.5 |
| 25 REBLUR_Specular - Pre-pass | 0.585 | 0.586 | 0.595 | 85.5 | 0.0 | 99.8 | 182.5 | 131.2 | 183.5 |
| 26 REBLUR_Specular - Temporal accumulation | 1.042 | 1.044 | 1.052 | 71.6 | 0.0 | 97.0 | 381.5 | 125.9 | 528.7 |
| 27 REBLUR_Specular - History fix | 0.384 | 0.388 | 0.381 | 71.4 | 0.0 | 81.8 | 332.5 | 182.7 | 198.1 |
| 28 REBLUR_Specular - Blur | 0.510 | 0.512 | 0.506 | 85.6 | 0.0 | 99.8 | 169.3 | 155.1 | 165.6 |
| 29 REBLUR_Specular - Post-blur | 0.502 | 0.502 | 0.506 | 87.2 | 0.0 | 99.9 | 177.2 | 175.7 | 177.0 |
| 30 REBLUR_Specular - Temporal stabilization | 0.435 | 0.437 | 0.432 | 50.7 | 0.0 | 99.9 | 679.4 | 178.1 | 372.8 |
| 31 REBLURResolve | 1.662 | 1.667 | 1.822 | 60.6 | 0.0 | 57.4 | 226.3 | 87.8 | 522.9 |
| 32 ForwardOpaque | 9.514 | 10.412 | 9.392 | 16.8 | 9.9 | 88.7 | 56.9 | 10.1 | 639.0 |
| 33 ForwardToneMap | 0.520 | 0.521 | 0.521 | 68.8 | 0.0 | 53.7 | 145.4 | 45.6 | 99.2 |
| 34 TemporalAA | 0.541 | 0.543 | 0.539 | 81.4 | 0.0 | 99.5 | 439.6 | 101.8 | 292.8 |
| 35 ScenePresentation | 0.044 | 0.044 | 0.044 | 18.5 | 0.0 | 100.0 | 349.5 | 231.0 | 25.6 |

### HarborWard Cyberpunk · standard GPU markers and HES comparison

| Order and marker | ms | p95 ms | HES ms | SM % | RT % | Lanes % | Read GB/s | Write GB/s | MB |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 01 WorkspaceClear | 0.003 | 0.004 | 0.003 | 1.8 | 0.0 | 99.4 | 0.8 | 361.8 | 1.2 |
| 02 GBufferFrustumCull | 0.014 | 0.016 | 0.005 | 3.2 | 0.0 | 91.4 | 20.2 | 176.6 | 3.0 |
| 03 REBLURInitializeScratch | 0.151 | 0.151 | 0.150 | 0.0 | 0.0 | 98.7 | 30.1 | 160.7 | 28.9 |
| 04 ClearLightVisibility | 0.005 | 0.005 | 0.005 | 0.3 | 0.0 | 98.8 | 48.5 | 28.9 | 0.6 |
| 05 OffScreen | 1.785 | 1.797 | 1.790 | 42.3 | 0.0 | 95.5 | 141.7 | 298.8 | 786.1 |
| 06 EnvironmentSourceCenters | 0.735 | 0.736 | 0.742 | 19.1 | 92.0 | 96.2 | 179.7 | 32.1 | 155.7 |
| 07 PerPixelSpecularTrace | 1.512 | 1.517 | 1.530 | 41.5 | 77.2 | 87.2 | 128.0 | 67.5 | 295.8 |
| 08 PerPixelDiffuseTrace | 1.544 | 1.552 | 1.571 | 39.5 | 73.2 | 90.2 | 124.6 | 84.4 | 323.1 |
| 09 ReceiverCoverage | 0.591 | 0.594 | 0.590 | 42.7 | 0.0 | 93.1 | 104.1 | 171.5 | 162.8 |
| 10 ForwardBackground | 0.152 | 0.154 | 0.153 | 12.3 | 0.0 | 99.2 | 50.8 | 235.3 | 43.4 |
| 11 EnvironmentSources | 0.244 | 0.244 | 0.245 | 54.0 | 1.7 | 87.1 | 28.3 | 10.9 | 9.6 |
| 12 DiffuseCacheUpdate | 0.001 | 0.001 | 0.102 | 23.7 | 0.0 | 83.7 | 173.0 | 20.3 | 0.2 |
| 13 PerPixelSpecularShade | 15.919 | 16.171 | 27.465 | 43.2 | 14.5 | 50.0 | 156.0 | 5.2 | 2,565.7 |
| 14 PerPixelDiffuseShade | 9.771 | 9.860 | 12.555 | 37.4 | 25.8 | 63.1 | 250.0 | 49.8 | 2,931.1 |
| 15 REBLURPrepare | 0.894 | 0.907 | 0.848 | 24.6 | 1.1 | 97.4 | 425.3 | 325.2 | 672.6 |
| 16 DiffuseCacheResolve | 0.012 | 0.013 | 0.010 | 11.5 | 0.0 | 79.6 | 424.1 | 366.3 | 9.6 |
| 17 REBLUR_Diffuse - Classify tiles | 0.032 | 0.034 | 0.031 | 13.3 | 0.0 | 97.6 | 617.0 | 221.3 | 27.3 |
| 18 REBLUR_Diffuse - Pre-pass | 0.408 | 0.410 | 0.427 | 87.8 | 0.0 | 99.8 | 214.7 | 152.2 | 150.3 |
| 19 REBLUR_Diffuse - Temporal accumulation | 0.499 | 0.502 | 0.582 | 66.4 | 0.0 | 99.6 | 665.1 | 189.9 | 426.2 |
| 20 REBLUR_Diffuse - History fix | 0.374 | 0.377 | 0.635 | 71.1 | 0.0 | 84.2 | 276.0 | 205.7 | 179.4 |
| 21 REBLUR_Diffuse - Blur | 0.414 | 0.416 | 0.493 | 84.6 | 0.0 | 99.8 | 179.8 | 201.8 | 159.0 |
| 22 REBLUR_Diffuse - Post-blur | 0.412 | 0.413 | 0.486 | 86.2 | 0.0 | 99.9 | 183.9 | 158.7 | 141.4 |
| 23 REBLUR_Diffuse - Temporal stabilization | 0.371 | 0.773 | 0.369 | 38.8 | 0.0 | 99.9 | 646.9 | 201.1 | 316.0 |
| 24 REBLUR_Specular - Classify tiles | 0.034 | 0.036 | 0.032 | 14.6 | 0.0 | 99.9 | 630.8 | 239.7 | 30.1 |
| 25 REBLUR_Specular - Pre-pass | 0.611 | 1.018 | 0.651 | 85.8 | 0.0 | 99.8 | 165.2 | 131.7 | 182.6 |
| 26 REBLUR_Specular - Temporal accumulation | 1.083 | 1.086 | 1.400 | 71.9 | 0.0 | 97.0 | 362.7 | 124.7 | 528.9 |
| 27 REBLUR_Specular - History fix | 0.393 | 0.396 | 0.537 | 71.3 | 0.0 | 83.8 | 327.0 | 184.8 | 200.9 |
| 28 REBLUR_Specular - Blur | 0.535 | 0.536 | 0.611 | 85.7 | 0.0 | 99.8 | 157.7 | 153.1 | 167.3 |
| 29 REBLUR_Specular - Post-blur | 0.524 | 0.525 | 0.610 | 87.5 | 0.0 | 99.9 | 165.1 | 164.6 | 174.0 |
| 30 REBLUR_Specular - Temporal stabilization | 0.441 | 0.444 | 0.442 | 52.2 | 0.0 | 99.9 | 671.2 | 187.0 | 378.1 |
| 31 REBLURResolve | 1.171 | 1.174 | 1.399 | 52.4 | 0.0 | 56.2 | 326.8 | 141.0 | 547.8 |
| 32 ForwardOpaque | 13.956 | 14.123 | 13.782 | 20.3 | 8.8 | 89.1 | 28.5 | 7.1 | 497.8 |
| 33 ForwardToneMap | 0.444 | 0.447 | 0.447 | 65.0 | 0.0 | 64.1 | 176.9 | 52.4 | 102.1 |
| 34 TemporalAA | 0.388 | 0.389 | 0.543 | 86.9 | 0.0 | 100.0 | 651.0 | 156.8 | 313.9 |
| 35 ScenePresentation | 0.043 | 0.044 | 0.043 | 19.6 | 0.0 | 100.0 | 345.7 | 258.5 | 26.3 |

## VRAM and allocation pressure

Numbers below are MiB. The RHI tracks device-local allocations. Vulkan heap usage and budget are separate driver estimates. The peak allocation counter includes startup. Minimum headroom uses simultaneous budget minus usage in each warmed frame. A static budget minus a launch peak would mix different times.

| Scene | Local steady | Local peak | Heap usage | Heap budget | Min free | Nsight committed | Demoted |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Bistro | 12,586 | 14,339 | 12,910 | 14,718 | 1,458 | 12903 | 0 |
| New | 6,658 | 8,379 | 7,038 | 15,209 | 8,171 | 7049 | 0 |
| Cyberpunk | 6,387 | 8,108 | 6,767 | 15,209 | 8,442 | 6778 | 0 |

| Live device-local category, MiB | Bistro | New | Cyberpunk |
| --- | ---: | ---: | ---: |
| Material | 4,747.7 | 438.3 | 462.8 |
| Geometry | 384.5 | 394.7 | 83.7 |
| Acceleration | 1,555.2 | 105.7 | 27.9 |
| GI history | 1,104.7 | 1,185.5 | 1,219.2 |
| Transient | 4,113.1 | 4,016.5 | 4,016.6 |
| Render targets | 255.0 | 255.0 | 255.0 |
| Lighting | 87.9 | 63.9 | 63.9 |
| Other | 72.2 | 73.3 | 73.7 |
| Total live | 12,320.2 | 6,533.0 | 6,202.8 |

Materials and acceleration account for about 5.76 GiB of Bistro’s extra live storage versus New. The acceleration category includes more than the BLAS and TLAS payload. All three scenes hold roughly 4 GiB of transients and 1.08–1.19 GiB of GI history. The live category totals exclude allocator slack. The graph’s assigned transient estimate is about 2 GiB per graph and overlaps this accounting.

Bistro is the capacity stress case. Zero bytes demoted in the standard trace and stable heap usage during slow frames give little evidence for paging as the primary cause of those spikes. The measured headroom applies to this desktop session only.

## CPU work, waits and submission

| Scene | Compile ms | Execute ms | Submit ms | RHI translate ms | RHI submit ms | RHI wait ms | RHI idle ms | Completion wait ms | Slow 5% wait ms |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Bistro | 4.46 | 2.57 | 2.07 | 0.95 | 0.06 | 27.25 | 17.02 | 27.36 | 42.59 |
| New | 4.12 | 0.82 | 0.24 | 2.22 | 0.08 | 23.02 | 11.85 | 25.08 | 39.63 |
| Cyberpunk | 3.20 | 0.76 | 0.19 | 2.04 | 0.07 | 32.79 | 9.53 | 34.76 | 53.70 |

**High-confidence inference.** GPU completion dominates frame pacing. In the slowest 5% of frames, median completion waits grow by about 15–19 ms while graph compile and execute stay near their usual costs. Adapter utilization is near 100%. No warmed frame creates a pipeline. The data do not identify whether scheduling, other GPU clients or a particular kernel caused each spike.

CPU figures are medians. Compile, execute and submit are graph timings. RHI worker categories overlap the calling thread. Completion is the difference of cumulative frame retirement waits. Acceptance wait deltas were zero. Do not add these columns. Each graph planned one graphics group, with a median of two graphics submission serial increments per visible frame and zero compute or transfer serial increments. Transfers in the graph ran on graphics.

| RDG counters per frame | Bistro | New | Cyberpunk |
| --- | ---: | ---: | ---: |
| Graph nodes | 30 | 36 | 36 |
| Draw commands | 269 | 5,327 | 6,958 |
| Indirect commands | 266 | 1,428 | 1,638 |
| Dispatch commands | 18 | 23 | 23 |
| Trace commands | 2 | 2 | 2 |
| Graph resources | 1,865 | 292 | 263 |
| Dependency edges | 73 | 112 | 112 |
| Barrier calls | 38 | 43 | 43 |
| Texture transitions | 150 | 163 | 163 |
| Buffer transitions | 10 | 8 | 8 |
| Pipeline creations | 0 | 0 | 0 |

| Scene | Renderables | Cull candidates | BLAS | TLAS | Setup lights | Shadow flags | Material images |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Bistro | 1,296 | 1,591 | 1,296 | 1 | 1 | 1 | 410 |
| New | 1,074 | 3,897 | 49 | 1 | 2 | 2 | 147 |
| Cyberpunk | 1,013 | 5,318 | 60 | 1 | 32 | 8 | 108 |

Draw commands include indirect draws. The effective number of GPU-generated draws is unknown. Setup light counts refer to the saved rendering settings. The initial package-load log precedes application of these settings. A light’s shadow flag does not establish how many visibility rays were traced.

## Camera routes

One fixed-step pass per authored route, after hidden warm-up. Frame 1 is excluded. Bistro uses walk.json. Both HarborWard scenes use their own Travel.json and Light.json, including holds, cuts and light changes. Results describe those paths only. The isolated runs do not establish repeatability across routes.

| Route | Frames used | Mean ms | Median ms | p95 ms | p99 ms | Max ms | FPS | Over 33.33 ms | Worst frame |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Bistro | 335 | 40.33 | 43.69 | 50.13 | 63.64 | 87.06 | 24.80 | 70.1% | 204 |
| New | 2,069 | 35.23 | 35.22 | 37.73 | 38.98 | 46.59 | 28.39 | 82.2% | 36 |
| Cyberpunk | 2,069 | 42.78 | 41.99 | 46.39 | 55.99 | 82.76 | 23.38 | 100.0% | 304 |

All three routes averaged above 33.33 ms. Bistro and New included some faster frames, while every Cyberpunk sample exceeded that budget. None of the 4,473 motion samples met 16.67 ms. No image-quality settings were adjusted.

## Priorities before freezing the pipeline

**1 · Profile specular hit shading first.** [The shader](../../ZenRender/Shaders/GI/per_pixel_specular_shade.comp) re-evaluates reflection data and calls hit lighting. [Continuation](../../ZenRender/Shaders/GI/receiver_hit_transport.glsl) can issue additional hardware queries. High register allocation, modest active warps and low lane efficiency justify checking live ranges, divergent material paths and hit coherence. Use instruction sampling to locate the expensive branches before splitting work. Any compaction experiment should include the extra gather and scatter traffic.

**2 · Investigate the HarborWard opaque path.** It spans 20–25% of the GPU frame with modest SM and DRAM throughput. Break down material batches, early depth rejection, direct visibility queries and time between draws. Check how much opaque work can stay deferred while preserving clearcoat and other material responses. Keep denoised specular GI shared. The scene-wide gate and draw counts suggest where to look, without proving a specific cause.

**3 · Separate traversal from reuse in Bistro.** Profile primary rays, secondary visibility and temporal reconnection independently. Check acceleration structure locality, alpha-tested candidates and ray coherence. Hold sampling, denoising and image-quality criteria fixed. Re-test across the walk and both city routes.

**4 · Audit memory lifetimes.** Start with the transient pool and full-resolution history overlap, then check material and acceleration allocations during Bistro startup. Track peak and resident memory together. Focus bandwidth work on high-volume shading and REBLUR loads and stores. The short cache stages are a lower priority.

These are investigation priorities. No implementation change or speedup has been measured. A repeat should keep the cameras, light paths, GPU settings and build fixed, measure normal-clock mean and tail times, then use locked traces to explain any change.

## Evidence and reproducibility

Windows 11 25H2, Ryzen 9 9950X3D, RTX 5080 GB203, driver 621.47, Nsight Graphics 2026.3.1. The Release ZenApp target was checked in place. ZenEngine 81fbb694 and ZenRender c0f89253 included local changes, as did ZenTest. The binary and shader hashes identify the measured state more precisely than those commits.

ZenApp SHA-256 `9f7b95c2bbc48e00cf8170732df9a3f0741c425c1970123909619f82667c64e2`

All launches used the same executable, original setup bytes, fixed simulation, fullscreen, GPU indirect culling, threaded RHI, async compute disabled, no overlay, validation off, VSync off and TAA resolved. Actual framebuffer, render and GI extents were all 3840 × 2160. Runtime summaries confirm Optimal, hardware ray tracing, perPixelSamples = 1, temporal ReSTIR with zero spatial samples, diffuse cache, specular GI, ray shadow reuse and NRD REBLUR. One primary sample per eligible lobe does not cap visibility or continuation queries.

Standard GPU traces used [profile_hybrid_gi.py](../../Tools/profile_hybrid_gi.py), 150 presents before capture, base clocks, 12 frames, top-level triage and no multipass collection. Hardware event repeats used seven frames for Bistro and New and four for Cyberpunk. The repeat windows are short and serve as boundary checks. No results from the initial 48-frame Bistro pilot with dropped samples, hardware-event overflows or rejected buffer requests enter the comparison.

GPU Trace provides marker names and frame intervals. It does not provide frame-debugger event IDs, native API call inventories, exact per-pass VRAM ownership or input-to-photon latency in these tables. The graph counters cover recorded work. CPU profile data, GPU timestamps and desktop telemetry have different scopes. Normal-clock runs enable runtime profiling and include its overhead.

GPU durations use FRAME and D3DPERF_EVENTS. Frame counters use GPUTRACE_FRAME. Pass counters use the first full set of per-frame vectors per label in GPUTRACE_REGIMES, excluding duplicated export rows. Percentiles use sorted index floor(p × (N − 1)). Counter summaries use finite medians. The exported dram__sectors.sum values are already byte-scaled. Total GB/s was checked against bytes divided by frame time and against read plus write rates. On three roughly 0.01 ms cache-resolve samples, scaling DRAM percent by the rated peak differed from the exported rate by 2.2–2.7 GB/s. Tables use the exported rates directly.

| Workload | 12-frame GPU Trace | HES check | Inputs | Normal-clock profiles | Route |
| --- | ---: | ---: | ---: | ---: | ---: |
| Bistro | [Trace](../../build/gi-4k-20261221/Bistro-counters/ZenApp_2026_12_21_15_31_40.ngfx-gputrace) · [Summary](../../build/gi-4k-20261221/Bistro-counters/summary.json) | [Trace](../../build/gi-4k-20261221/Bistro-events/ZenApp_2026_12_21_15_45_08.ngfx-gputrace) · [Summary](../../build/gi-4k-20261221/Bistro-events/summary.json) | [Hashes](../../build/gi-4k-20261221/Bistro-verified.json) | [Run 1](../../build/gi-4k-20261221/Bistro-app1/runtime.summary.json) · [Run 2](../../build/gi-4k-20261221/Bistro-app2/runtime.summary.json) · [Run 3](../../build/gi-4k-20261221/Bistro-app3/runtime.summary.json) | [Paths](../../build/gi-4k-20261221/Bistro-route.json) · [Profile](../../build/gi-4k-20261221/Bistro-motion/runtime.summary.json) |
| New | [Trace](../../build/gi-4k-20261221/New-counters/ZenApp_2026_12_21_15_29_47.ngfx-gputrace) · [Summary](../../build/gi-4k-20261221/New-counters/summary.json) | [Trace](../../build/gi-4k-20261221/New-events/ZenApp_2026_12_21_15_43_38.ngfx-gputrace) · [Summary](../../build/gi-4k-20261221/New-events/summary.json) | [Hashes](../../build/gi-4k-20261221/New-verified.json) | [Run 1](../../build/gi-4k-20261221/New-app1/runtime.summary.json) · [Run 2](../../build/gi-4k-20261221/New-app2/runtime.summary.json) · [Run 3](../../build/gi-4k-20261221/New-app3/runtime.summary.json) | [Paths](../../build/gi-4k-20261221/New-route.json) · [Profile](../../build/gi-4k-20261221/New-motion/runtime.summary.json) |
| Cyberpunk | [Trace](../../build/gi-4k-20261221/Cyberpunk-counters/ZenApp_2026_12_21_15_30_40.ngfx-gputrace) · [Summary](../../build/gi-4k-20261221/Cyberpunk-counters/summary.json) | [Trace](../../build/gi-4k-20261221/Cyberpunk-events4/ZenApp_2026_12_21_15_46_03.ngfx-gputrace) · [Summary](../../build/gi-4k-20261221/Cyberpunk-events4/summary.json) | [Hashes](../../build/gi-4k-20261221/Cyberpunk-verified.json) | [Run 1](../../build/gi-4k-20261221/Cyberpunk-app1/runtime.summary.json) · [Run 2](../../build/gi-4k-20261221/Cyberpunk-app2/runtime.summary.json) · [Run 3](../../build/gi-4k-20261221/Cyberpunk-app3/runtime.summary.json) | [Paths](../../build/gi-4k-20261221/Cyberpunk-route.json) · [Profile](../../build/gi-4k-20261221/Cyberpunk-motion/runtime.summary.json) |

Every capture directory retains the setup, executable and input identities, exact application arguments and logs. The verified manifests also fingerprint the 49 New and 62 Cyberpunk referenced model files. Normal-clock runs retain runtime.rdg.log, resolved settings, adapter samples and summaries. Large raw files remain in the local build directory.

[All passes](../../build/gi-4k-20261221/passes.csv) · [GPU samples](../../build/gi-4k-20261221/counters-samples.csv) · [HES samples](../../build/gi-4k-20261221/events-samples.csv) · [Launch statistics](../../build/gi-4k-20261221/launches.csv) · [Fixed-view frames](../../build/gi-4k-20261221/app-frames.csv) · [Route frames](../../build/gi-4k-20261221/route-frames.csv) · [RDG markers](../../build/gi-4k-20261221/rdg-passes.csv) · [Raw evidence](../../build/gi-4k-20261221/.)
