# ZenApp GI latency and coherence on 28 December 2026

**Specular and diffuse lighting are still the largest costs.** Together they take 4.61 ms of the moving atrium’s 10.76 ms GPU span. The biggest individual instruction hotspot in Bistro is the temporal visibility loop. Its second traversal runs about two useful lanes in a warp. The distinction matters when choosing between reducing live state and reorganizing the work.

## Capture scope

The [projected sky blocker build](../../build/checks/fps1080/skyref.json) runs the [same cameras and settings as the paired presentation tests](ZenApp1080pBistroNewSponza20261226.md). The capture executable is the in-place release ZenApp with SHA-256 e51eb1fdd395353357061f3350cd7a4cf16531dc819d41ce96b3ec8c1e6065d0. Each run uses 1920 × 1080 for the framebuffer, rendering and GI, Vulkan hardware rays on the RTX 5080, threaded RHI, windowed presentation, vsync off, unaltered clocks, async compute off, one sample per receiver lobe, hash-grid cache, REBLUR and TAA. There is no scaling or frame generation.

Tools/profile_hybrid_gi.py recorded 16 moving frames after 128 warmup frames with Nsight Graphics 2026.3.1. The expected motion window is 136–151. [Atrium](../../build/checks/fps1080/trace/skytest3/Hall-pm/tracecheck.json), [Floor](../../build/checks/fps1080/trace/skytest3/Sponza-pm/tracecheck.json), [Bistro](../../build/checks/fps1080/trace/skytest3/Bistro-pm/tracecheck.json) retain the commands and extent checks. Each sibling inputs.json records the executable, setup, asset, path and shader hashes. Raw trace files and spreadsheets were retired after preserving the [individual marker samples](../../build/checks/fps1080/trace/skytest3/pressure-frames.csv), compressed counters, [compiler and time data](../../build/checks/fps1080/trace/skytest3/latency.csv) and trace hashes. The build passed [332 GPU cases](../../build/checks/fps1080/skytest3-matrix/results.json) and [three PG08 budgets](../../build/checks/fps1080/skyperf/report.json).

## Where the GPU spends time

The two timings are the median GPU Trace marker in ms and the median duration with explicit serialization in a separate timestamp run. Keep the full 16 samples even when another workload overlaps. SM, RT, occupancy, register file use and L1/L2/DRAM throughput are percentages. Lanes gives active and predicated-on threads per warp. Ready and selected are sampling estimates per elapsed cycle at TPC scope. These counters do not provide an exact per-scheduler issue rate. Long M/R gives the share of sampled warp states waiting on the L1TEX or RT long scoreboard. The last column lists barrier, branch resolution, wait and no-instruction shares in percent. Local MB counts L1TEX local traffic in decimal MB per frame.

| Route and pass | Trace / isolated | SM/RT | Occ/RF | Regs | Lanes/on | Ready/sel | L1/L2/DRAM | Local MB | Long M/R | Barrier/branch/wait/no inst |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| **Atrium** | | | | | | | | | | |
| Specular | 2.363 / 2.439 | 32.5/21.1 | 31.1/93.7 | — | 20.9/19.8 | 1.81/1.29 | 18.5/51.6/32.0 | 239.6 | 28.0/11.1 | 0.3/3.3/15.7/21.6 |
| Diffuse | 2.013 / 2.010 | 30.2/24.8 | 31.7/95.8 | — | 22.8/21.4 | 1.63/1.20 | 22.6/53.2/50.8 | 178.4 | 39.4/14.9 | 0.2/3.0/15.1/9.3 |
| Temporal | 0.652 / 0.649 | 14.8/49.4 | 29.7/84.6 | 117 | 25.9/24.8 | 0.66/0.58 | 21.3/38.2/68.3 | 0.2 | 18.2/44.1 | 17.9/1.6/6.3/1.1 |
| Update | 0.670 / 0.668 | 23.4/12.3 | 24.3/95.8 | 168 | 14.8/14.2 | 1.15/0.94 | 19.1/36.9/32.3 | 1.4 | 37.5/13.0 | 0.0/5.6/16.0/6.4 |
| Visibility | 0.496 / 0.496 | 45.2/58.8 | 38.3/86.2 | 96 | 24.3/23.1 | 2.85/1.80 | 15.0/9.3/13.4 | 0.0 | 14.6/21.0 | 10.9/3.5/14.1/4.9 |
| Classify | 0.011 / 0.011 | 18.8/0.0 | 46.8/43.0 | 18 | 31.7/30.7 | 1.70/0.95 | 17.7/19.0/79.5 | 0.0 | 57.8/0.0 | 12.7/0.6/5.9/0.5 |
| Accumulate | 0.327 / 0.324 | 55.7/0.0 | 32.2/95.4 | 128 | 31.2/30.9 | 4.36/2.26 | 27.5/24.4/57.6 | 0.0 | 49.4/0.0 | 5.3/0.4/6.4/0.9 |
| Blur | 0.331 / 0.346 | 46.0/0.0 | 19.9/29.9 | 64 | 32.0/31.7 | 3.36/2.01 | 14.3/18.6/19.0 | 82.3 | 32.1/0.0 | 1.9/0.1/14.3/0.4 |
| Resolve | 0.393 / 0.391 | 55.4/0.0 | 55.6/83.2 | 63 | 18.2/17.5 | 4.11/2.27 | 43.4/26.3/39.3 | 0.0 | 57.7/0.0 | 0.6/2.2/18.0/1.2 |
| **Floor** | | | | | | | | | | |
| Specular | 2.315 / 2.461 | 31.5/21.6 | 30.8/92.9 | — | 21.9/20.7 | 1.71/1.25 | 18.2/50.1/25.8 | 258.1 | 27.1/10.4 | 0.3/3.2/15.4/23.9 |
| Diffuse | 1.883 / 1.881 | 31.5/26.4 | 31.5/95.2 | — | 23.5/22.1 | 1.74/1.26 | 22.6/54.1/41.9 | 188.4 | 36.8/13.4 | 0.3/3.0/15.7/11.9 |
| Temporal | 0.580 / 0.607 | 14.2/41.9 | 29.1/83.4 | 117 | 26.4/25.3 | 0.66/0.58 | 19.6/36.6/67.2 | 0.2 | 22.5/38.0 | 18.9/1.5/6.3/1.3 |
| Update | 0.665 / 0.665 | 22.7/11.8 | 24.2/95.2 | 168 | 15.4/14.8 | 1.12/0.92 | 17.2/35.9/27.6 | 1.4 | 38.6/12.0 | 0.0/5.4/15.4/8.5 |
| **Bistro** | | | | | | | | | | |
| Specular | 2.903 / 2.592 | 21.9/25.4 | 28.3/85.2 | 74–128 | 19.5/18.2 | 1.07/0.87 | 21.0/54.3/27.5 | 530.8 | 26.7/23.5 | 0.2/3.6/13.2/18.3 |
| Diffuse | 1.929 / 1.744 | 27.4/33.9 | 36.3/82.4 | 71–96 | 19.8/18.6 | 1.42/1.10 | 27.8/62.2/37.2 | 0.0 | 28.3/27.3 | 0.2/3.4/12.8/12.4 |
| Temporal | 0.906 / 0.907 | 11.2/50.3 | 27.6/79.0 | 117 | 22.8/21.8 | 0.47/0.43 | 31.8/54.0/47.4 | 0.0 | 12.0/60.2 | 11.5/1.5/5.1/1.2 |
| Update | 0.610 / 0.609 | 16.8/13.7 | 23.2/91.5 | 168 | 12.4/12.0 | 0.75/0.67 | 20.1/48.2/29.6 | 0.0 | 31.8/24.2 | 0.0/5.3/11.9/13.8 |

Bistro’s ray-generation register ranges are from the Shader Profiler. A dash means unavailable. Neither Vulkan ray pipeline returned executable statistics. The compute shader register counts come from the matching pipeline executable. See [all marker medians](../../build/checks/fps1080/trace/skytest3/latency.csv) for the remaining REBLUR passes, sky centers and raster intervals.

### Distinguishing elapsed time from shader work

| View | GPU span regular / serial ms | Classify regular / serial ms | Specular ∩ visibility ms | Marker excess ms | Frame gap ms | CPU graph compile / execute / RHI translation ms | CPU wait ms | Local allocation MiB |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| [Atrium](../../build/checks/fps1080/trace/skytest3/Hall-aux/normal-time.json) | 10.539 / [10.727](../../build/checks/fps1080/trace/skytest3/Hall-aux/isolate-time.json) | 0.213 / 0.011 | 0.496 | 3.467 | 0.032 | 1.136 / 0.411 / 0.474 | 7.25 | 5523 |
| [Floor](../../build/checks/fps1080/trace/skytest3/Sponza-aux/normal-time.json) | 9.812 / [10.150](../../build/checks/fps1080/trace/skytest3/Sponza-aux/isolate-time.json) | 0.214 / 0.010 | 0.491 | 3.562 | 0.031 | 1.004 / 0.396 / 0.458 | 7.13 | 5523 |
| [Bistro](../../build/checks/fps1080/trace/skytest3/Bistro-aux/normal-time.json) | 9.495 / [10.254](../../build/checks/fps1080/trace/skytest3/Bistro-aux/isolate-time.json) | 0.188 / 0.010 | 0.129 | 3.226 | 0.029 | 0.833 / 0.526 / 0.517 | 5.67 | 6936 |

The short frame gaps and long CPU completion waits point to GPU work on the critical path. Classify uses 18 registers and takes about 11 µs in isolation. The larger regular interval includes synchronization and other work. Treating all of that interval as removable shader cost would overstate the opportunity. See the [same-shader scheduling control](ZenApp1080pGPUTrace20261227.md#same-shader-scheduling-control).

The next table partitions the full moving timestamp route by successive completion times, avoiding double-counting overlapping intervals. NRD includes preparation and resolve. The last columns compare the slowest 5% of GPU frames with the whole run. They measure excess **means**, distinct from the presentation p95.

| View | Span | Specular | Diffuse | Cache | Temporal | NRD | Slow-frame excess | Specular / diffuse / temporal excess |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| [Atrium](../../build/checks/fps1080/trace/skytest3/Hall-aux/critical-results.json) | 10.760 | 2.508 | 2.105 | 0.694 | 0.659 | 1.890 | 1.078 | 0.193 / 0.331 / 0.049 |
| [Floor](../../build/checks/fps1080/trace/skytest3/Sponza-aux/critical-results.json) | 9.535 | 2.483 | 1.971 | 0.687 | 0.613 | 1.760 | 1.222 | 0.105 / 0.180 / 0.029 |
| [Bistro](../../build/checks/fps1080/trace/skytest3/Bistro-aux/critical-results.json) | 9.149 | 2.369 | 1.704 | 0.541 | 0.776 | 1.793 | 1.985 | 0.555 / 0.338 / 0.049 |

## Why the latency is high

The [Bistro Shader Profiler](../../build/checks/fps1080/trace/skytest3/Bistro-aux/shader-pc.json) contains 9,121,606 Vulkan samples across 167.10 ms. We matched the displayed IL locations to the [exact disassembly](../../build/checks/fps1080/trace/skytest3/Bistro-aux/instruction-sites.json). No high-level symbols were present.

1. **Specular** accounted for about 18% of the samples. The shader object had 74–128 registers, up to 123 live. Primary TraceRay at IL 19165 carried 25 bytes. The three material regroup calls at IL 26384 carried 72, 84 and 244 bytes. The three continuation regroup calls at IL 28103 carried 80, 104 and 248. The larger sites are in the general continuation path. Their invocation frequency is unknown. Shadow transmittance at IL 19717 and ray query at 19447 had 88% and 92% long-scoreboard stalls. In the eight [continuous compute intervals](../../build/checks/fps1080/trace/skytest3/pressure.csv), register file use was 94%, RT was 28%, SM was 24% and duration was 2.589 ms. Instruction availability and dependent work limit progress even without overlapping raster activity.
2. **Diffuse** accounted for about 11%, with 71–96 registers, up to 95 live. The material regroup carried 45 bytes and there was no measurable local traffic in Bistro. At IL 18439, shadow transmittance had 91% long-scoreboard stalls. In NewSponza local traffic was material on both lobes. Reorganizing all raygen stages identically could impose extra work on the cheaper path.
3. **Temporal** accounted for about 9%. Its OpRayQueryProceedKHR at IL 2832 alone accounted for 6.21% of trace samples. The top stall there was long scoreboard (94%). The site had 41.93% of dependency-attributed samples. The barrier label at IL 1424 maps to the entry load of the invocation ID. There is no explicit workgroup barrier there in the source. No scheduling change was justified by that label alone.
4. **Cache update** accounted for about 7%, with 168 registers and a live peak of 164. Its traversal and transmittance loops at IL 19111 and 19205 had 95% and 93% long-scoreboard stalls. With about 12 enabled lanes in Bistro and 14–15 in NewSponza, the cache is a candidate for separating common updates from complex continuations. Its entire critical contribution is under 0.7 ms on average.

There were 14,374,800 dependency attributions to RT, 1,938,650 to texture loads, 1,847,489 to global loads and 80,490 to local loads. Dependency attributions can exceed the number of samples. Local loads and stores include [state saved across calls](https://developer.nvidia.com/sites/default/files/akamai/gameworks/ser-whitepaper.pdf#page=12) and addressable storage. No explicit spill count was available. Of the 531 MB observed in Bistro specular, about 321 MB was read and 209 MB written. About 278 MB of the reads missed L1. Neither the high local traffic nor the static live byte counts uniquely identify compiler spills.

## Temporal visibility

A diagnostic recorded both possible outcomes of the reverse test and counted the actual winner. The [census](../../build/checks/fps1080/pcc2-results.csv) covers two fixed and four moving frames per route. All 32,400 workgroups per frame were checked. Figures are per-frame averages. The last column is the fraction of second waves removable by assigning guaranteed second queries to unused lanes of participating pairs. It excludes shuffle cost and therefore favors that proposal.

| Route | Queries | Reverse | Second | Blocked second | Second waves | Lanes per second wave | Waves saved |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Atrium fixed | 2,087,895 | 460,820 | 113,101 | 180 | 52,580 | 2.15 | 0.28% |
| Atrium moving | 2,099,906 | 465,004 | 112,248 | 127 | 52,267 | 2.15 | 0.28% |
| Floor fixed | 2,117,774 | 447,582 | 98,886 | 90 | 50,437 | 1.96 | 0.27% |
| Floor moving | 1,587,874 | 341,370 | 74,946 | 79 | 37,971 | 1.97 | 0.27% |
| Bistro fixed | 1,723,641 | 409,872 | 75,168 | 399 | 40,332 | 1.86 | 1.95% |
| Bistro moving | 1,612,968 | 383,836 | 64,630 | 436 | 36,284 | 1.78 | 2.52% |

The second test is rare per pixel yet widespread across warps. Idle lanes can remove at most 2.52% of the second waves in these moving samples. Occlusions occur on all three routes, including hundreds of blocked second segments per frame in Bistro. We keep both the reverse and conditional forward tests.

## Experiments

[RTXGI’s shadow path](../../../RTXGI/Samples/Pathtracer/Shaders/Pathtracer.hlsl#L179) uses an early-terminating visibility ray. [Lumen’s compact reflection dispatch](../../../UE5/Engine/Shaders/Private/Lumen/LumenReflectionTracing.usf#L260) collects unresolved work and [Lumen’s temporal gather](../../../UE5/Engine/Shaders/Private/Lumen/LumenReSTIRGather.usf#L902) separates reuse from gathering. These inform the dispatch designs. ZenEngine keeps its own sample distribution, full visibility support and estimator.

* A [standalone ray-generation pipeline](../../build/checks/fps1080/tpipe1-scope-provenance.json) kept the temporal pair, alpha test and first-hit visibility. It [matched to two levels](../../build/checks/fps1080/tpipe1-quality.json). In [Bistro](../../build/checks/fps1080/trace/tpipe1/latency.csv), isolated temporal time rose from 0.907 to 1.038 ms, occupancy fell from 27.6% to 22.8%, enabled lanes fell from 21.8 to 19.8, and local traffic increased by 31.5 MB. Ready warps rose to 0.65 while RT use fell to 41.5%. Atrium temporal time rose from 0.652 to 0.739 ms in GPU Trace. All three full routes slowed in the [single-run screen](../../build/checks/fps1080/latency-summary.csv). Rejected.
* Dispatching unresolved glossy hits through an [indirect ray-generation pipeline](../../build/checks/fps1080/rgs2-scope-provenance.json) produced Vulkan device loss on Bistro validation frame 1, reported at vkDeviceWaitIdle on driver 621.47. No validation ID identified the cause. We stopped before timing and did not retry the dispatch. [The original source and shader set were restored](../../build/checks/fps1080/rgs2check.json) and the [same six images](../../build/checks/fps1080/skyrecheck-quality.json) were within one display level in validation.

### Compacting the second visibility query

We placed only the conditional second query in a separate compute dispatch. We kept the exact endpoint, the original winning weight and the fallback for a blocked winner. The [28 validation and motion frames](../../build/checks/fps1080/pairq3-quality.json) differed by at most one display level. In [GPU Trace](../../build/checks/fps1080/trace/pairq3/latency.csv) the first stage in Bistro improved from 0.906 to 0.827 ms, from 21.8 to 23.7 enabled lanes and from 50.3% to 52.3% RT use. The corresponding atrium stage improved from 0.652 to 0.641 ms and from 24.8 to 27.5 enabled lanes. Its second stage took 0.041 ms. The short Bistro follow-up marker reported 0.007 ms with no RT activity, so it cannot represent the full query cost.

Across the full routes we measured the extra time to completion of both dispatches. This includes contention and synchronization. Atrium rose from 0.659 to 0.739 ms, floor from 0.613 to 0.679 ms and Bistro from 0.776 to 0.805 ms. The in-flight buffers added 63.3 MiB. Mean and p95 increased on all three moving routes. Rejected.

### Moving unshaded glossy hits to compute

We separated cache termination from the first material evaluation. A 48-byte record occupied a pending reservoir slot until the compute pass consumed it. Both stages used the same material specialization. The [atrium trace](../../build/checks/fps1080/trace/qgs1/latency.csv) shows the two stages together at 2.295 ms, down from 2.363 ms, with local traffic falling from 240 MB to zero. Enabled lanes averaged 21.0 in the producer and 10.4 in the consumer. The latter used 168 registers at 23.3% occupancy with 1.02 ready warps, 22.5% SM busy, 9.6% RT busy and 30.8% of samples on the memory long scoreboard. The subsequent diffuse stage increased from 2.013 to 2.081 ms.

Using one loop for all following layers reduced the compiled compute binary from [614,400](../../build/checks/fps1080/trace/qgs1/Hall-aux/executables.csv) to [413,952 bytes](../../build/checks/fps1080/trace/qgs2/Hall-aux/executables.csv). Register usage held at 168. [Both](../../build/checks/fps1080/qgs1-quality.json) [versions](../../build/checks/fps1080/qgs2-quality.json) had a peak difference of 17 levels in Bistro validation. Neither showed a reliable end-to-end benefit. Rejected.

### Queue only paths that reach a second surface or escape

The first shader retained the first material and its shadow. Only surviving straight or reflected paths consumed queue entries. Refractive paths kept their original medium stack in ray generation. Each task used a pending reservoir slot and 48 additional bytes per possible receiver, increasing the measured in-flight allocation by 189.8 MiB. The [28 image comparisons](../../build/checks/fps1080/ctsp1-quality.json) stayed within one level.

The [atrium measurements](../../build/checks/fps1080/trace/ctsp1/latency.csv) show why removing local traffic alone was insufficient. The producer used zero local bytes, 19.7 enabled lanes, 31.6% occupancy, 1.92 ready warps, 34.2% SM and 21.7% RT. Its time fell from 2.363 to 2.147 ms. The 0.176 ms consumer used 159 registers, 8.1 lanes, 22.9% occupancy, 0.82 ready warps, 17.6% SM and 20.5% RT. Memory and RT dependencies accounted for 44.4% and 22.1% of its samples. Diffuse time rose by another 0.032 ms. Over the full atrium path, the three passes together took 4.635 ms to complete against 4.613 ms for the original pair. The additional allocation and worse atrium tail ruled this out.

### Fetch positions and texture coordinates together

The [RTXGI attribute loader](../../../RTXGI/Samples/Shared/Shaders/PathtracerUtils.hlsli#L173) and [UE5 local vertex factory](../../../UE5/Engine/Shaders/Private/LocalVertexFactory.ush#L159) separate vertex attributes by need. ZenEngine's cache decision often requires both position and the first texture coordinates. A 64-byte record per triangle allowed a direct load of both at full precision. Other texture sets and unaligned starts used the normal indexed lookup. This increased allocation by 228.7 MiB on NewSponza and 172.9 MiB on Bistro.

In the [atrium trace](../../build/checks/fps1080/trace/truv1/latency.csv), the diffuse memory long scoreboard fell from 39.4% to 37.7% and diffuse time from 2.013 to 1.968 ms. The specular result was mixed. Trace time rose from 2.363 to 2.381 ms while the isolated median fell from 2.439 to 2.359 ms. The [28 images](../../build/checks/fps1080/truv1-quality.json) were within two levels. The floor and Bistro both slowed. Rejected.

### Collect second queries within a workgroup

A 16 × 8 temporal group shared only ray segments and their visibility bits. The owning invocation still wrote its own reservoir and image. This avoided the global queue, kept [28 frames](../../build/checks/fps1080/pairwg1-quality.json) within one level and increased [Bistro occupancy](../../build/checks/fps1080/trace/pairwg1/latency.csv) from 27.6% to 32.0%. RT dependency stalls fell from 60.2% to 37.4% but barrier stalls rose from 11.5% to 40.9%. Ready warps fell from 0.47 to 0.42. Isolated time increased from 0.907 to 1.052 ms. Rejected.

### Moving route comparison

| Moving present, mean / p95 ms | Atrium | Floor | Bistro |
| --- | ---: | ---: | ---: |
| Projected sky blocker control | 10.784 / 11.887 | 9.565 / 10.807 | 9.230 / 11.153 |
| Separate second visibility query | 10.864 / 12.096 | 9.605 / 11.128 | 9.302 / 11.315 |
| Defer glossy hits | 10.777 / 12.049 | 9.586 / 10.686 | 9.200 / 11.370 |
| Defer glossy hits with shared loop | 10.794 / 12.136 | 9.602 / 10.876 | 9.188 / 11.431 |
| Queue continuations | 10.881 / 12.330 | 9.533 / 10.927 | 9.204 / 11.236 |
| Position and UV record | 10.736 / 11.967 | 9.641 / 11.016 | 9.275 / 11.483 |
| Workgroup visibility queue | 10.811 / 12.046 | 9.658 / 10.864 | 9.297 / 11.054 |
| Separate mirror receivers | 10.978 / 12.257 | 9.734 / 11.098 | 9.392 / 11.607 |
| Test sky occlusion after light selection | 10.874 / 12.037 | 9.607 / 10.938 | 9.269 / 11.132 |

The [timestamped route screens](../../build/checks/fps1080/latency-summary.csv) use one pass over the same warmed camera paths for each version. The [paired presentation results](ZenApp1080pBistroNewSponza20261226.md#native-presentation) remain the acceptance measurements.

## Separating rare material layers from diffuse lighting

A single-sided backface or a partially covered surface can need several more intersections. Carrying that loop in every diffuse invocation made the common first hit expensive. The [UE5 Lumen tracing path](../../../UE5/Engine/Shaders/Private/Lumen/LumenReflectionTracing.usf) compacts work that still needs tracing. The [RTXGI path tracer](../../../RTXGI/Samples/IndirectDiffuse/Shaders/Pathtracer.hlsl) keeps per-path state through continuation and uses separate visibility queries. For ZenEngine the useful boundary was the first material crossing. Separating every cache miss or every mirror paid substantially more for dispatch and data movement.

The candidate only changes fused diffuse lighting for standard thin materials. Each deferred draw preserves the original hit, direction, PDF and mixture weight in the pending reservoir. A 32-bit index identifies the pixel. A compute dispatch continues the original path before temporal reuse, preserving the local term, first distance and count. The two in-flight index lists add **15.82 MiB** at 1080p. The other material modes retain their existing programs. No extra primary ray is required.

The [first prototype](../../build/checks/fps1080/trace/lyq1/latency.csv) bound the primary hit image again during completion. Removing the unused dependency allowed the graph to schedule the cache update before completion. The apparent layer cost changed from 0.002 to 0.145 ms and temporal time fell. Attribution depends on neighboring dispatches, so the comparison includes both stages and the full presentation interval.

| Moving pass | Trace / isolated ms | SM/RT % | Occ % | Enabled lanes | Ready/sel | Local MB | Long M/R % | No inst % |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Atrium diffuse before | 2.013 / 2.010 | 30.2/24.8 | 31.7 | 21.37 | 1.63/1.20 | 178.36 | 39.4/14.9 | 9.3 |
| Atrium diffuse after | 1.721 / 1.697 | 35.5/29.4 | 39.0 | 21.29 | 2.17/1.43 | 5.62 | 37.3/14.9 | 10.8 |
| Atrium layers | 0.145 / 0.150 | 4.5/1.7 | 5.1 | 7.71 | 0.18/0.17 | 0.18 | 35.1/13.5 | 8.4 |
| Floor diffuse before | 1.883 / 1.881 | 31.5/26.4 | 31.5 | 22.06 | 1.74/1.26 | 188.37 | 36.8/13.4 | 11.9 |
| Floor diffuse after | 1.594 / 1.541 | 37.1/31.7 | 39.0 | 21.98 | 2.28/1.49 | 6.85 | 35.6/13.5 | 12.3 |
| Floor layers | 0.144 / 0.145 | 5.9/2.6 | 6.6 | 8.26 | 0.25/0.23 | 0.21 | 35.3/11.9 | 9.9 |

The matched [control](../../build/checks/fps1080/trace/skytest3/latency.csv) and [candidate](../../build/checks/fps1080/trace/lyq2/latency.csv) traces show higher occupancy, more eligible warps and substantially less local traffic with essentially unchanged enabled-lane counts. The sparse kernel has low utilization. Its cost is small enough that isolating the loop still saves time. These measurements support better latency hiding. They cannot establish a ray-generation register count or the number of spills.

In [four alternating pairs](../../build/checks/fps1080/lymix-report/compare.json) every NewSponza mean improved. Fixed and moving savings were 0.234 and 0.290 ms on the floor and 0.264 and 0.238 ms in the atrium. The p95 savings ranged from 0.176 to 0.237 ms. Bistro runs the original binary shader. Its fixed mean improved 0.034 ms and its moving mean regressed 0.088 ms. The latter warrants a separate control.

The [28 initial image pairs](../../build/checks/fps1080/lyq2-quality.json) differed by at most one display level. The [64-frame windows](../../build/checks/fps1080/window-skytest3-lywindow-qnoise.json) covered direct display output, both lobes, denoised signals and grazing receivers. The largest absolute mean change over the seven tracked signals was 0.00291%. Grazing atrium post-TAA variance rose 0.34%, corresponding to an RMS change from 0.09121 to 0.09136 on the 0–255 luminance scale.

### Queue integrity and motion

The diagnostic stamped each reserved slot with the receiver index and reservation number. It marked the destination weight with a value outside the legal range and checked for that marker before temporal reuse. There were no stale weights or mismatched records in 1,876,212 completions across 1,126 frames. The [moving atrium](../../build/checks/fps1080/runs/lycons1-Hall-pm/layercounts.json) averaged 2,190 continuations and the [moving floor](../../build/checks/fps1080/runs/lycons1-Sponza-pm/layercounts.json) averaged 1,178. A [stress dispatch](../../build/checks/fps1080/runs/lydense1-Hall-p/layercounts.json) routed every valid surface hit into the queue, including opaque surfaces. The dispatch covered all 327,995,310 records in 163 frames with no mismatches. In [20 stress images](../../build/checks/fps1080/lydense1-quality.json), four pixels changed by more than two levels, with a peak of four.

The [360-frame floor replay](../../build/checks/fps1080/floors/lyq2return/results.json) reproduced the original worst patch of 4.266724 against the limit of 8. In the separate [floor motion comparison](../../build/checks/fps1080/lyview1-report/Sponza-pm.csv), the largest difference was at (1899, 742) on frame 138. RGB changed from (20, 12, 10) to (18, 9, 3). The maximum absolute 20 × 20 luminance change was 0.335 levels. Frame peaks from 136 through 140 were 1, 1, 7, 3, 2.

The [complete comparison](../../build/checks/fps1080/lyview1-report/views.md) covered 144 stationary and 1,056 moving frames. In the stationary views the peak absolute channel difference was two display levels. In motion, 36 pixels on the floor and one in the atrium exceeded two levels. None exceeded eight. The largest change in mean absolute consecutive-frame difference was 0.000003 levels. The existing temporal detector found no new or lost events. The saved summaries retain extremes and coordinates. Both sets of raw replay images were removed.

### Bistro repeats

The [pooled eight-pair result](../../build/checks/fps1080/lymix-pooled.json) was 10.454 → 10.438 ms fixed and 9.345 → 9.374 ms moving. The moving p95 went from 11.386 to 11.437 ms. The moving mean and p95 differences were both below one standard error (0.032 and 0.076 ms). The additional four instrumented pairs produced the same 416 markers in the same order, identical device-local allocations of 6,936.28 MiB, and 0.030 / 0.029 ms of gaps. Their mean GPU span increased 0.086 ms with changes spread across the G-buffer, coverage and both lobes. There was no diffuse layer dispatch. Treat the Bistro impact as unresolved and claim no speedup on this route.

## Validation of the projected sky blocker control

The [PR comparison](../../build/checks/fps1080/pr4-visual-review.json) passed policy, 20 unit tests and 12 GPU tests. Visual checks passed 159 of 188. The same 22 PG03 and seven PG04 checks failed as on the original reference. The suite remains red. The 742 comparable PPM images contained 5,072 pixels above eight levels against that original reference. The previous build had 5,074 against the same reference. Both peaked at 174 in the same PG06 bright turn on frame 156. These are separate comparisons to the original images. The 384 HDR comparisons peaked at 0.083% relative L1. Raw captures were retired after preserving hashes, scores and location details.

## Visibility and cache work actually avoided

The [diagnostic](../../build/checks/fps1080/cntswdiag2-detail.csv) counts the original hardware traversals at the same sampled vertices. It applies the projected sky test **after** the original light reservoir selects its winner and then checks the prediction against the actual transmittance. A proof only counts as a saving if the control issued a query. All predictions across the six fixed and twelve moving sampled frames matched fully opaque occlusion. The performance screen disabled the counters and paid the full proof cost, including misses. The moving census uses phases 152, 160, 277 and 392. The floor had no temporal reconnections at 392, so these four-frame means should not be extrapolated to the complete replay.

| Moving route | GI ray starts/frame | Light visibility | Chosen sky rays | Avoidable traversals | Share of light visibility | Forward + reverse alpha candidates |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Bistro | 6,150,479 | 909,387 | 311,838 | 238,999 | 26.3% | 34,922 |
| Floor | 7,791,648 | 1,749,254 | 361,217 | 342,756 | 19.6% | 0 |
| Atrium | 8,029,907 | 1,525,834 | 438,707 | 384,551 | 25.2% | 0 |

The post-selection test raised moving frame means by 0.039, 0.042 and 0.090 ms respectively. For example, the atrium critical intervals for specular, diffuse and cache update went from 2.508 / 2.105 / 0.694 to 2.552 / 2.129 / 0.708 ms. The extra branch and lookup did not recover their cost. The zero alpha candidate samples on the two indoor routes only describe those rays. Both scenes still require the real coverage and material tests.

The same census found 79,791 / 196,960 / 317,451 duplicate indirect lookups on diffuse hits. A [single eager lookup](../../build/checks/fps1080/trace/jdh1/latency.csv) carried the indirect term through the material reorder. That also required earlier queries for some hits that never needed the value. The atrium diffuse marker fell from 2.013 to 1.946 ms. Mean presentation improved by 0.012–0.049 ms, with worse p95 on all three motion screens. Neither experiment is in the retained build.

## Limiting binary reflection state

The [RTXGI sample](../../../RTXGI/Samples/Pathtracer/Shaders/Pathtracer.hlsl) completes lighting before ending a path at its bounce limit. [Lumen](../../../UE5/Engine/Shaders/Private/Lumen/LumenHardwareRayTracingCommon.ush) tracks reflection and refraction limits separately. In ZenEngine each surviving binary crossing must be a reflection. Glossy receivers have one extra reflection, deterministic mirrors have two. After two continuations any surviving binary path has exactly one endpoint left to shade and no remaining reflection. A thin or volumetric path can still need more layers.

| Bistro experiment | Traced / isolated specular ms | SM / RT % | Occupancy % | Enabled lanes | Ready / selected | Local / DRAM MB | Memory / RT scoreboard % |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| [Control](../../build/checks/fps1080/trace/skytest3/latency.csv) | 2.903 / 2.592 | 21.9 / 25.4 | 28.3 | 18.24 | 1.07 / 0.87 | 530.8 / 762 | 26.7 / 23.5 |
| [Explicit terminal shading](../../build/checks/fps1080/trace/sbin1/latency.csv) | 2.764 / 2.511 | 22.7 / 26.4 | 28.4 | 17.83 | 1.11 / 0.91 | 15.0 / 600 | 24.5 / 23.1 |
| [Reuse existing layer routine](../../build/checks/fps1080/trace/sbin2/latency.csv) | 2.602 / 2.592 | 24.0 / 28.0 | 30.0 | 17.83 | 1.18 / 0.96 | 15.0 / 578 | 24.6 / 23.1 |
| [Compute continuation](../../build/checks/fps1080/trace/sgly1/latency.csv) | 2.669 / 2.636 | 23.3 / 27.2 | 28.4 | 17.90 | 1.15 / 0.93 | 1.9 / 541 | 24.5 / 23.5 |

The compute version queued only real crossings and remaining third hits, preserving full precision. Its consumer took 0.002–0.003 ms but required 189.84 MiB more scratch for two frames in flight. Moving mean changed by −0.141 ms in Bistro, +0.056 ms on the floor and +0.037 ms in the atrium. The simpler bounded version explicitly sets the exhausted budget and calls the existing lighting routine. It changes no pass or buffer assignments. In [four pairs](../../build/checks/fps1080/bin1bp-report/compare.json) the explicit prototype saved 0.082 ± 0.043 ms fixed and 0.071 ± 0.038 ms moving, with p95 savings of 0.135 ± 0.154 and 0.146 ± 0.080 ms. Uncertainties are paired standard errors.

The local traffic reduction is reproducible at the specular marker. Its source cannot be attributed solely to register spills. In the second trace the unchanged overlapping diffuse module also picked up 106 MB of attributed local traffic, and isolated specular time matched the control. The full-frame replay matters more than a single marker.


## Combined diffuse and specular changes

We combined the [sparse diffuse continuation](../../ZenRender/Shaders/GI/diffuse_layer_queue.glsl) with the [bounded reflection path](../../ZenRender/Shaders/GI/receiver_hit_transport.glsl). Both reuse the same material and lighting routines as the original path. A continuing diffuse hit keeps its exact proposal and packed primary hit until the second pass completes it. The indirect dispatch addresses only the queued pixels, with one extra 32-bit address per possible receiver. Receiver count and dispatch size must fit the device limits. The binary reflection path has no new dispatch. Neither change reduces the sampling rate or skips a ray. This also keeps cache hit selection and the separate ReSTIR history unchanged.

The [paired runs](../../build/checks/fps1080/lysp-paired-all.json) alternate both orders with native presentation. Each arm has 300 fixed or 335/359 moving frame intervals after warmup. These are means of run means and means of run p95s in ms. Savings use control minus trial with one paired standard error. FPS is the reciprocal of the mean. The [first four pairs](../../build/checks/fps1080/lysp-report/compare.json) gave only 0.016 ± 0.030 ms benefit for fixed Bistro and a 0.132 ms increase in p95. The table keeps all four and [four additional pairs](../../build/checks/fps1080/lysbp-report/compare.json) in each Bistro view. The NewSponza views each have four pairs.

| Route | Pairs | Mean control → trial | Mean saving | p95 control → trial | p95 saving | Trial FPS |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Bistro fixed | 8 | 10.489 → 10.397 | 0.092 ± 0.034 | 11.823 → 11.719 | 0.103 ± 0.130 | 96.18 |
| Bistro moving | 8 | 9.417 → 9.294 | 0.123 ± 0.029 | 11.521 → 11.385 | 0.136 ± 0.060 | 107.59 |
| Floor fixed | 4 | 9.656 → 9.424 | 0.233 ± 0.033 | 10.923 → 10.756 | 0.167 ± 0.046 | 106.12 |
| Floor moving | 4 | 9.676 → 9.447 | 0.229 ± 0.035 | 10.923 → 10.798 | 0.125 ± 0.152 | 105.86 |
| Atrium fixed | 4 | 10.533 → 10.376 | 0.157 ± 0.048 | 11.825 → 11.834 | −0.009 ± 0.198 | 96.37 |
| Atrium moving | 4 | 10.900 → 10.662 | 0.238 ± 0.010 | 12.203 → 11.964 | 0.239 ± 0.030 | 93.79 |

The trial won 30 of 32 mean comparisons and 23 of 32 p95 comparisons. The p95 changes for fixed Bistro, moving floor and fixed atrium are unresolved. The largest remaining mean and p95 shortfalls from the 6.944 ms target are 3.718 and 5.020 ms on moving atrium.

The combined [1,200 paired images](../../build/checks/fps1080/lysview-report/views.md) gave the same worst change on the floor as the diffuse-only split. Zero pixels exceeded eight levels. Of the 37 above two, 36 were on the floor and one in the atrium. There were no new or lost temporal events. The [360-frame TAA-off replay](../../build/checks/fps1080/floors/lys2return/results.json) peaked at 4.266724/8. The [64-frame windows](../../build/checks/fps1080/window-skytest3-lys2sig-qnoise.json) use matching positions, sample phases and history metadata for frames 33–96, each a 256 × 256 crop of the native image. In the valid and grazing groups, the largest change in mean energy among final luminance, diffuse, filtered diffuse, specular, raw specular, filtered specular and post-TAA was 0.00291%. Post-TAA variance changed by −0.116% to +0.340% across those groups. The grazing floor and atrium account for the two increases above 0.3%. All temporary paired images and raw windows were retired after scoring.


## New GPU Trace measurements after qualification

The new [manifest](../../build/checks/fps1080/lyref.json) records release ZenApp 2c73ca51c8cf648a35505ba532d098805ddbc6d5360c1739de596695952daa59. All 363 production modules passed both [validation targets](../../build/checks/fps1080/lyst2-spirv-val.json). All 20 unit tests and 48 focused GPU cases passed. The [GPU Trace table](../../build/checks/fps1080/trace/lyst2/latency.csv) uses the same camera phase, 128 warmup frames, 16 frame samples, native 1920 × 1080 and counter definitions as the first capture. The per-route links below lead to the exact capture commands and extent checks.

| Route and pass | Trace / isolated ms | SM / RT % | Occupancy % | Lanes on | Ready / selected | Local / DRAM MB | L1 / L2 / DRAM % | Memory / RT long % | No instruction % |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| [Atrium](../../build/checks/fps1080/trace/lyst2/Hall-pm/tracecheck.json) Specular | 2.628 / 2.378 | 29.3 / 19.0 | 28.1 | 19.8 | 1.64 / 1.17 | 240.0 / 743 | 16.7 / 47.1 / 30.5 | 27.9 / 11.0 | 21.8 |
| Diffuse | 1.714 / 1.708 | 35.3 / 29.3 | 39.0 | 21.3 | 2.12 / 1.41 | 5.6 / 847 | 25.5 / 60.0 / 51.1 | 37.4 / 14.8 | 11.2 |
| Layers | 0.146 / 0.146 | 4.4 / 1.8 | 5.3 | 7.8 | 0.18 / 0.17 | 0.2 / 5 | 3.5 / 10.2 / 3.3 | 34.3 / 13.3 | 8.0 |
| Update | 0.669 / 0.667 | 23.5 / 12.3 | 24.3 | 14.2 | 1.15 / 0.94 | 1.5 / 203 | 19.2 / 36.5 / 31.7 | 37.7 / 13.2 | 6.1 |
| Temporal | 0.555 / 0.556 | 16.2 / 57.4 | 30.0 | 26.1 | 0.75 / 0.65 | 0.0 / 422 | 20.8 / 38.7 / 79.8 | 21.6 / 47.3 | 0.9 |
| Visibility | 0.498 / 0.494 | 45.2 / 58.9 | 38.3 | 23.1 | 2.86 / 1.81 | 0.0 / 66 | 14.9 / 9.3 / 13.5 | 14.7 / 21.0 | 4.9 |
| Classify | 0.012 / 0.011 | 17.3 / 0.0 | 44.9 | 30.6 | 1.57 / 0.90 | 0.0 / 10 | 16.6 / 17.6 / 83.3 | 58.3 / 0.0 | 0.5 |
| Resolve | 0.393 / 0.394 | 55.4 / 0.0 | 55.7 | 17.5 | 4.14 / 2.28 | 0.0 / 146 | 43.5 / 26.3 / 38.9 | 57.7 / 0.0 | 1.2 |
| [Floor](../../build/checks/fps1080/trace/lyst2/Sponza-pm/tracecheck.json) Specular | 2.477 / 2.370 | 30.2 / 20.2 | 28.6 | 20.6 | 1.70 / 1.21 | 258.5 / 608 | 17.1 / 46.6 / 26.1 | 27.3 / 10.4 | 23.1 |
| Diffuse | 1.611 / 1.576 | 36.7 / 31.4 | 39.0 | 22.0 | 2.24 / 1.46 | 6.9 / 670 | 25.8 / 58.6 / 41.6 | 35.0 / 13.3 | 13.7 |
| Layers | 0.145 / 0.146 | 5.6 / 2.4 | 6.3 | 8.3 | 0.23 / 0.21 | 0.2 / 4 | 4.2 / 12.0 / 3.2 | 35.2 / 12.2 | 9.9 |
| Update | 0.660 / 0.663 | 22.9 / 11.9 | 24.2 | 14.8 | 1.12 / 0.92 | 1.4 / 171 | 17.4 / 35.7 / 27.2 | 38.1 / 12.1 | 8.1 |
| Temporal | 0.481 / 0.487 | 15.5 / 49.7 | 29.6 | 27.4 | 0.72 / 0.63 | 0.0 / 368 | 20.5 / 38.3 / 79.7 | 24.8 / 43.4 | 0.9 |
| Visibility | 0.497 / 0.494 | 38.9 / 79.0 | 38.6 | 22.3 | 2.36 / 1.54 | 0.0 / 61 | 13.2 / 7.5 / 11.6 | 13.0 / 21.8 | 4.1 |
| Classify | 0.011 / 0.010 | 18.8 / 0.0 | 42.8 | 30.9 | 1.61 / 0.82 | 0.0 / 9 | 17.1 / 18.1 / 80.3 | 55.1 / 0.0 | 0.7 |
| Resolve | 0.264 / 0.262 | 49.4 / 0.0 | 56.0 | 18.3 | 3.64 / 2.03 | 0.0 / 134 | 41.0 / 28.7 / 53.3 | 62.3 / 0.0 | 1.1 |
| [Bistro](../../build/checks/fps1080/trace/lyst2/Bistro-pm/tracecheck.json) Specular | 2.610 / 2.612 | 24.0 / 27.9 | 29.8 | 17.8 | 1.16 / 0.94 | 14.9 / 584 | 21.2 / 54.3 / 23.3 | 24.9 / 23.4 | 19.1 |
| Diffuse | 1.771 / 1.873 | 29.5 / 36.7 | 39.1 | 18.6 | 1.54 / 1.19 | 0.0 / 651 | 30.1 / 67.4 / 38.1 | 28.0 / 27.4 | 12.7 |
| Update | 0.611 / 0.609 | 16.8 / 13.7 | 23.2 | 12.0 | 0.76 / 0.68 | 0.0 / 176 | 20.1 / 48.3 / 30.0 | 31.9 / 24.2 | 13.8 |
| Temporal | 0.907 / 0.899 | 11.2 / 50.1 | 27.6 | 21.7 | 0.46 / 0.42 | 0.0 / 415 | 31.7 / 53.8 / 47.8 | 11.9 / 60.2 | 1.2 |
| Visibility | 0.142 / 0.136 | 44.8 / 47.9 | 47.3 | 19.8 | 2.94 / 1.79 | 65.0 / 52 | 23.4 / 23.5 / 36.1 | 26.1 / 17.0 | 2.9 |
| Classify | 0.011 / 0.010 | 15.4 / 0.0 | 44.9 | 30.7 | 1.45 / 0.93 | 0.0 / 8 | 18.3 / 18.8 / 79.9 | 60.2 / 0.0 | 1.2 |
| Resolve | 0.454 / 0.452 | 58.3 / 0.0 | 54.4 | 17.2 | 4.44 / 2.41 | 0.0 / 156 | 43.3 / 23.2 / 35.7 | 54.1 / 0.0 | 1.3 |

The moving atrium diffuse dispatch went from 2.010 to 1.708 ms in isolation. The continuation costs another 0.146 ms. Counting both, isolated savings are 0.156 ms. In the full route the two stages together saved 0.154 ms. The cache update marker overlapped the new continuation in regular timestamps, so attributing all 0.819 ms of the continuation interval to its compute shader would overstate that cost. The new kernel uses 128 registers and averages fewer than nine enabled lanes. Its sparse work limits occupancy.

Specular remains the largest lighting dispatch. In Bistro its isolated median was 2.612 ms versus 2.592 despite the large reduction in local traffic. The atrium specular marker went the opposite way from its isolated duration. Both observations limit how much can be inferred from a single run. Temporal reuse shows two distinct constraints. In Bistro only 0.46 warps were sampled ready and 60.2% of warp samples were waiting on RT. In the atrium and floor captures, temporal DRAM throughput also reached about 80%. The cache update still uses 168 registers and has 12–15 active predicated lanes.

These whole-route instrumented means include CPU graph compilation, execution, RHI translation and completion waits in ms. The first two GPU columns compare elapsed GPU spans in the same timestamp mode. The last column is the change in device-local allocation. The three CPU columns and waits can overlap GPU execution.

| Route | GPU before | GPU after | Gaps | CPU compile / execute / translate | CPU wait | Allocation change MiB |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| [Atrium](../../build/checks/fps1080/trace/lyst2/Hall-aux/critical-results.json) | 10.760 | 10.464 | 0.033 | 1.075 / 0.402 / 0.454 | 7.05 | +15.82 |
| [Floor](../../build/checks/fps1080/trace/lyst2/Sponza-aux/critical-results.json) | 9.535 | 9.228 | 0.030 | 1.033 / 0.406 / 0.474 | 6.71 | +15.82 |
| [Bistro](../../build/checks/fps1080/trace/lyst2/Bistro-aux/critical-results.json) | 9.149 | 9.195 | 0.029 | 0.822 / 0.501 / 0.537 | 6.39 | +0.00 |

The one instrumented Bistro run rose 0.046 ms even though the eight uninstrumented moving pairs favored the new path. Use the latter for the presentation claim. On both NewSponza routes the new addresses cost 15.82 MiB across two frames in flight.

## Shader dependencies after the layer split

The [332 GPU cases](../../build/checks/fps1080/lyMatrix.log) across both recording modes and both async settings and the [PG08 checks](../../build/checks/fps1080/lyperf/report.json) passed. The following Nsight Shader Profiler readings cover the entire moving capture for each route. The [atrium record](../../build/checks/fps1080/trace/lyst2/Hall-aux/shader-pc.json) covers 9,544,709 Vulkan samples over 175.19 ms and the [Bistro record](../../build/checks/fps1080/trace/lyst2/Bistro-aux/shader-pc.json) covers 9,032,854 over 164.19 ms. Each includes shader hashes, SPIR-V checks, call sites and the underlying PC counts. Shader Object sample shares are rounded. Register ranges and peak live values come from Shader Pipelines. A warp limit differs from measured occupancy.

| Route | Object | Samples | Registers | Peak live | Warps | Bytes live at material / continuation reorder |
| --- | --- | ---: | ---: | ---: | ---: | --- |
| Atrium | Specular | 18% | 99–128 | 126 | 16 | 76, 68, 76 / 76, 73, 81 |
| | Opaque first | 12% | 39–96 | 96 | 20–48 | 20 / — |
| | Cache update | 8% | 168 | 161 | 12 | — |
| | Temporal | 6% | 117 | 114 | 16 | — |
| Bistro | Specular | 18% | 78–128 | 123 | 16–24 | 53, 44, 48 / 53, 60 |
| | Diffuse | 11% | 71–96 | 95 | 20–28 | 45 / — |
| | Temporal | 9% | 117 | 114 | 16 | — |
| | Cache update | 7% | 168 | 164 | 12 | — |

Bistro previously kept up to 244 bytes live at the material reorder and 248 bytes at continuation. The shorter path strongly reduced this state and the local byte count while leaving peak live registers unchanged at 123. No dynamic spill count was available. The local-load dependency counts of 8,368 in Bistro and 71,647 in the atrium cover the whole trace. They include dependencies from other passes. They cannot establish how much local traffic served register spills.

The largest single hotspot remains the temporal visibility loop at IL 2832, verified as OpRayQueryProceedKHR. Bistro measured 6.27% of self samples, 94% long scoreboard at the site and 41.62% of dependency-attributed samples. Atrium measured 3.09%, 90% and 24.82%. The associated barrier label again maps to invocation ID at entry. The dependency view can attribute the same stall to more than one instruction. These shares do not imply equivalent frame-time savings.

The next large Bistro ray sites are the cache update closest query and shadow (0.94% and 0.92% self), the specular shadow and continuation (0.92% and 0.80%) and the diffuse shadow (0.65%). In the atrium the two roughness sample consumers at IL 18849 and 20636 together account for 0.85% of self samples, almost entirely long scoreboard. They both feed cache eligibility. Avoiding traffic across the diffuse-to-temporal handoff and removing provably constant material reads have measurable work to target. A pure change to reorder state alone has a weak case given the isolated Bistro timing.


## Regression check on the retained build

The [PR suite](../../build/checks/fps1080/pr5/visual/report.json) passed policy, all 20 unit tests and 12 GPU cases. The visual result remains **159 of 188**. The same 22 PG03 and seven PG04 checks fail on the original reference, with every other check passing, including all 29 PG06 motion checks. No thresholds were changed. The [image comparison](../../build/checks/fps1080/pr5-visual-review.json) covers 742 paired PPM images and 384 HDR comparisons against that reference. Both this and the prior build had 5,072 pixels above eight display levels, a maximum of 174 in the same bright wall turn on frame 156 and a worst HDR relative L1 of 0.083%. These aggregate figures do not imply identical images. The raw candidate capture set (4.788 GiB) and both remaining GPU Trace binaries have been removed after verification.


## Work between the primary hit and reuse

Two experiments kept the same rays, endpoints, random dimensions and estimator. The reference in this section is `lyst2`. Timings here are separate instrumented screens. Counter rows use the same moving atrium frames 136–151 as above.

* [Reservoir handoff](../../build/checks/fps1080/fsurf1-scope-provenance.json) wrote the final receiver plane early where the local term was zero and the weight could make an exact half round trip. The temporal shader could skip one 16-byte plane on these paths. Its [time](../../build/checks/fps1080/fsurf1compare.log) moved from 0.555 to 0.550 ms while the trace frame rose from 11.028 to 11.229 ms. The 28 checks differed by at most one display level. Dropped.
* [Cache continuation](../../build/checks/fps1080/cflow3-scope-provenance.json) queued only opaque second hits that actually needed shading after the outgoing test. First-stage misses and successful terminations needed no queue entry. The producer is write-only and the consumer read-only, with one 144-byte record per possible update and the original deposit addresses. Graph validation caught two incompatible declarations before execution during development. The [corrected run](../../build/checks/fps1080/cflow3-quality.json) passed validation and differed by at most two levels across 28 images.

| Atrium cache work | Trace ms | Isolated ms | SM / RT % | Occupancy % | Lanes | Ready | Local / DRAM MB | Memory / RT stalls % |
| --- | ---: | ---: | --- | ---: | ---: | ---: | --- | --- |
| [Original](../../build/checks/fps1080/trace/lyst2/latency.csv) | .669 | .667 | 23.5 / 12.3 | 24.3 | 14.2 | 1.15 | 1.5 / 203 | 37.7 / 13.2 |
| [First stage](../../build/checks/fps1080/trace/cflow3/latency.csv) | .385 | .387 | 22.3 / 12.9 | 24.3 | 17.9 | 1.11 | 0 / 163 | 39.9 / 13.2 |
| Continuation | .226 | .227 | 12.6 / 7.3 | 24.3 | 16.1 | .63 | 0 / 68 | 38.2 / 9.1 |

The split improved active lanes and saved about 0.058 ms in the sum of the two cache markers. Temporal reuse rose from .555 to .623 ms in that trace. The [route measurements](../../build/checks/fps1080/cflow3tim.log) charged .639 ms for both stages in the atrium, .747 on the floor and .441 in Bistro, against .682, .699 and .545 ms. Local allocation increased by 36 MiB. Moving means changed by +.069, +.118 and −.219 ms respectively. No consistent frame gain. The [restore check](../../build/checks/fps1080/cflow3back.json) verified all 374 modules and 20 external files. All scored raw frames and binary traces from both experiments were removed.


## Eliminating constant metallic and roughness samples

Bistro uses 131 metallic-roughness maps in the [material census](../../build/checks/fps1080/mrbounds.log). The upload probe found 128 with constant G and B across the selected layer and every supplied mip. NewSponza's 24 views all vary. UE5 recognizes constant material expressions in `HLSLMaterialTranslator.cpp` near 1943. RTXGI gates the metal-rough texture access by attribute, index and flags in `Samples/Shared/Shaders/PathtracerUtils.hlsli` near 308. ZenEngine can derive the fact at upload even when the original asset names a texture.

The [candidate](../../build/checks/fps1080/mrc3-scope-provenance.json) reads the existing synchronous upload view once. Only original, full, non-streamed, linear RGBA8 views with no atlas, no border contribution and conventional metal-rough semantics qualify. Red and alpha remain available to all their other users. GPU material uploads multiply edited factors by the two constants and mark that slot folded. The CPU binding and the policy requiring an originally untextured glass receiver are preserved. Physical slot remaps and texture versioning use the original path.

### Native presentation and motion checks

[Four paired runs per case](../../build/checks/fps1080/mrpair3-paired-all.json), 48 launches, alternating order, with 300 warmed fixed intervals or 335 / 359 moving intervals. Each entry averages the same statistic across runs. SE is the standard error of the paired mean difference, in ms. Positive savings favor folding.

| Route | Mean ms | Saved ± SE | p95 ms | FPS after | Mean / p95 wins |
| --- | ---: | ---: | ---: | ---: | ---: |
| Bistro fixed | 10.444 → 10.117 | .326 ± .019 | 11.920 → 11.414 | 98.84 | 4 / 4 |
| Bistro moving | 9.343 → 9.108 | .235 ± .047 | 11.573 → 11.307 | 109.79 | 4 / 3 |
| Floor fixed | 9.405 → 9.425 | −.020 ± .034 | 10.633 → 10.532 | 106.10 | 1 / 4 |
| Floor moving | 9.406 → 9.434 | −.028 ± .021 | 10.703 → 10.706 | 106.00 | 1 / 2 |
| Atrium fixed | 10.363 → 10.355 | .008 ± .039 | 11.702 → 11.591 | 96.57 | 2 / 3 |
| Atrium moving | 10.688 → 10.667 | .022 ± .021 | 12.026 → 11.972 | 93.75 | 2 / 3 |

[Two additional moving timestamp pairs](../../build/checks/fps1080/mrv3-markers.json) measured Bistro's GPU span at 9.063 → 8.851 ms. Specular accounted for .097 ms, diffuse .079, GBuffer .023 and cache .016. Graph compilation, execution, translation and CPU wait averaged .887 → .834, .542 → .516, .401 → .401 and 5.490 → 5.331 ms. Local allocation was unchanged at 6,936 MiB for Bistro and 5,539 MiB for NewSponza. Floor measured 9.356 → 9.288 ms and atrium 10.556 → 10.554. For those two views the only changed shader in use was forward translucent, .143 → .142 and .369 → .369 ms. The floor present means warrant monitoring. There is no repeatable NewSponza improvement.

[All 1,200 cold and moving frames](../../build/checks/fps1080/mrv3-report/views.md) had zero added or removed flicker events. Six pixels in cold Bistro and one in moving atrium differed by three levels, none by more. The largest 20×20 change was .047. The [360-frame floor replay](../../build/checks/fps1080/floors/mrc3return/results.json) reproduced all four prior peaks. Over 64 matched frames per view the [signal check](../../build/checks/fps1080/window-lyst2-mrc3sig-qnoise.json) measured a maximum absolute energy change below .00005% across the seven radiance and display channels. The upload readback test also covers edits, a single changed texel, a changed mip and a border sampler.

### Bistro counters

[Before](../../build/checks/fps1080/trace/lyst2/latency.csv) and [after](../../build/checks/fps1080/trace/mrc3/latency.csv) use the same warmed motion window as above. Long M/R and Ready use the definitions in the first table.

| Pass | Trace / isolated ms | SM / RT % | Occ % | Enabled | Ready | Local / DRAM MB | Long M/R % |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Specular before | 2.610 / 2.612 | 24.0 / 27.9 | 29.8 | 17.83 | 1.16 | 14.9 / 584 | 24.9 / 23.4 |
| Specular after | 2.547 / 2.409 | 24.4 / 28.6 | 29.2 | 17.75 | 1.20 | 14.9 / 578 | 22.6 / 24.1 |
| Diffuse before | 1.771 / 1.873 | 29.5 / 36.7 | 39.1 | 18.56 | 1.54 | 0 / 651 | 28.0 / 27.4 |
| Diffuse after | 1.681 / 1.660 | 30.7 / 38.6 | 38.8 | 18.54 | 1.60 | 0 / 631 | 25.4 / 28.4 |
| Cache before | .611 / .609 | 16.8 / 13.7 | 23.2 | 12.00 | .76 | 0 / 176 | 31.9 / 24.2 |
| Cache after | .591 / .589 | 17.0 / 14.1 | 23.2 | 11.97 | .75 | 0 / 174 | 31.0 / 24.9 |

The reduced wait for memory matches the omitted samples. Occupancy and lane counts hardly moved. A single instrumented trace had a slower overall frame, 10.161 → 10.627 ms, with longer idle and acquire intervals. Presentation and route timing above were measured separately to include real frame costs without capture overhead.


The [retained build](../../build/checks/fps1080/mrnewref.json) has SHA-256 `a62244acd0e78d537d8a75780865547b6a162b31891a8241eeaa8769c4734622`. It matched all 374 pilot shader hashes, passed the 20 unit and [48 focused GPU cases](../../build/checks/fps1080/mrtest3focus.log), and passed both validation targets for [363 production modules](../../build/checks/fps1080/mrtest3-spirv-val.json).

### Two rejected alternatives on the same base

Both alternatives ran on `lyst2` with an expanded source manifest, before retaining the change above. Each matched 28 validation and motion images to within one level. Their [first](../../build/checks/fps1080/gmr8back.json) and [second](../../build/checks/fps1080/rech1back.json) restore checks covered 374 modules and 21 external files. All large experiment outputs were retired.

* **Classify mixed texture footprints.** A 2-bit entry covered an 8×8 texel region plus the repeated bilinear apron. Mixed and near-threshold footprints sampled the original texture. At phases 152, 160, 277 and 392 an independent run checked the original sample on every hit. It could skip 8,178,789 of 14,171,461 reads in the [atrium](../../build/checks/fps1080/runs/maskdiaggmr8-Hall-pm/mask.csv) and 6,880,324 of 13,699,895 on the [floor](../../build/checks/fps1080/runs/maskdiaggmr8-Sponza-pm/mask.csv), with zero disagreements. These were eligibility reads, with no traversal savings. The [atrium trace](../../build/checks/fps1080/trace/gmr8/latency.csv) showed 108 and 96 MB less DRAM traffic on specular and diffuse. Isolated specular time increased 2.378 → 2.538 ms. Every mixed region paid the lookup plus the real sample. On the [full route](../../build/checks/fps1080/gmr8tim.log) GPU time rose 10.464 → 10.538 in the atrium and 9.228 → 9.369 on the floor. Allocation grew 1.4 MiB.
* **Resolve triangle addresses in closest hit.** UE5's `RayTracingDeferredMaterials.usf` exports a material sort key. RTXGI's `Samples/Pathtracer/Shaders/Pathtracer.hlsl` carries the hit identity and decodes it later. A 16-byte payload in ZenEngine instead carried resolved geometry and material addresses plus the original packed barycentrics to share between ray generation and cache update. All primary traces stayed in place. In the [atrium](../../build/checks/fps1080/trace/rech1/latency.csv), local traffic fell 240 → 230 MB on specular and 5.6 → 0 on diffuse. Isolated specular stayed at 2.38 ms, diffuse increased 1.708 → 1.859. Diffuse occupancy fell 39.0% → 31.5%, ready warps 2.12 → 1.77 and SM / RT busy 35.3 / 29.3% → 31.8 / 26.3%, while enabled lanes stayed near 21.3. [Moving GPU time](../../build/checks/fps1080/rech1tim.log) rose to 10.694 ms in the atrium and 9.500 on the floor.


### Updated critical path

[Three warmed camera traces with 73 rows of counters and source manifests](../../build/checks/fps1080/trace/mrtest3/routes.md) cover the retained binary. [The full GPU matrix](../../build/checks/fps1080/mrMatrix.log) passed 336 of 336 cases, with zero skips. [PG08](../../build/checks/fps1080/mrPgperf.log) also passed. Trace windows and serialized pass times remain separate from the presentation comparisons.

1. **Specular and diffuse.** The atrium costs 2.375 + 1.705 ms in isolation, plus .149 ms of diffuse layer work. Specular has 1.73 ready warps per scheduler, 19.8 enabled lanes and 240 MB of local traffic. Bistro still takes 2.395 ms for specular with just 15 MB local. Its RT and memory dependencies account for 24.1% and 22.4% of samples. Measure the distribution of hit paths before changing what survives across a traversal.
2. **ReSTIR temporal.** Bistro spends .898 ms in isolation with .46 ready warps and 60.5% RT dependency samples. The atrium takes .553 ms and reaches 80% of peak DRAM. A second traversal in just a few lanes can hold up a whole wave. Scheduling by the existing draw before any visibility work would avoid a queue round trip. Verify query counts, coherence and locality together.
3. **Cache update.** The atrium takes .666 ms with 14.2 lanes, 168 registers and 24.3% occupancy. The earlier continuation queue lost its savings to memory traffic and neighboring work. Reducing the need for hit evaluations is preferable to another transfer of live state.
4. **Denoiser input.** In the atrium, Prepare reads and writes 156.5 MB at 81.7% of peak DRAM and takes .200 ms. REBLUR Classify alone takes .011 ms. The larger overlapping marker cannot be credited to a change in classification.

Median inter-frame GPU gaps are .028–.032 ms. CPU waits of 5.2–7.2 ms largely coincide with GPU execution. These observations give no evidence for a comparable saving from making the submitting thread faster.

[PR comparison](../../build/checks/fps1080/pr6-visual-review.json) stayed red at 159/188 visual checks. The same 22 material and seven reflection checks failed on the original control. All 29 dynamic temporal checks passed. Across 742 images, 5,074 pixels differed from the original by more than eight levels, compared with 5,072 on the preceding build. The peak stayed 174 on frame 156 of the Sponza bright wall turn. These are separate measurements against a common older control. The 384 HDR comparisons peaked at .08294% on both builds. All thresholds were held fixed. The 4.79 GiB of candidate outputs were retired after scoring.

## Moving-ray census and scheduling

The [retained path counts](../../build/checks/fps1080/pcdiagmrtest3-results.json) use camera phases 152, 160, 277 and 392. Every producer invocation was counted, including misses. Counts are thousands per frame. The first-hit column excludes misses, geometric rejections and skipped receivers. Cache returns include later vertices. The shadow column counts light visibility intervals, including the separate sky ray when required. Sampling diagnostics ran separately from all timed launches.

| Route | Glossy primary / first hit | First-hit exceptions | Further glossy queries / second reflections | Glossy cache / light | Diffuse primary | Diffuse cache / light |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Atrium | 2,002 / 1,951 | 10.89 | 152.6 / 2.35 | 1,595 / 502 | 2,063 | 1,304 / 687 |
| Floor | 2,016 / 2,005 | 2.46 | 173.0 / .68 | 1,573 / 585 | 2,073 | 1,222 / 819 |
| Bistro | 1,664 / 1,455 | 35.63 | 161.3 / 2.50 | 1,097 / 367 | 1,692 | 998 / 358 |

### Specialize the remaining reflection budget

For standard thin materials an opaque first hit from a rough launch spends the only reflection before it can reach another surface. The experiment sent only mirrors, single-sided backfaces and blend hits to a general compute continuation. It kept subsequent ordinary rays inline. It carried the original hit, weight and sampled direction through the pending history allocation, following the separation of exceptional work in UE5's `LumenReflectionTracing.usf` and the explicit per-segment path state in RTXGI's `IndirectDiffuse/Shaders/Pathtracer.hlsl`.

[Counts on both routes](../../build/checks/fps1080/pcdiagspdepth1-results.json) matched queued and consumed entries exactly, with no repeat of the primary query. Secondary counts differed by at most one query per frame on average. No second reflection occurred on the specialized route. The [28 images](../../build/checks/fps1080/spdepth1-quality.json) peaked at four levels.

The [atrium counters](../../build/checks/fps1080/trace/spdepth1/latency.csv) showed isolated specular time 2.375 → 2.345 ms, occupancy 29.8 → 31.0%, enabled lanes 19.75 → 19.81, ready warps 1.73 → 1.80, SM / RT busy 31.1 / 20.1 → 32.4 / 21.2% and local traffic 240 → 239 MB. Long memory / RT shares went 28.0 / 11.0 → 27.7 / 11.0%. The extra marker reported .002 ms, but adjacent diffuse grew 1.705 → 1.800 ms. Across the full moving route, specular plus continuation plus diffuse increased 4.287 → 4.330 ms. [GPU frame mean / p95](../../build/checks/fps1080/spdepth1tim.log) moved 10.525 / 11.634 → 10.476 / 11.098 ms in the atrium and 9.251 / 10.207 → 9.357 / 10.415 ms on the floor. Bistro used its existing binary path. Rejected.

### Order whole pixels before reconnection

The temporal pair's existing replacement draw predicts which pixels may need two visibility tests. Only 61 of 64,630 such pixels per frame in Bistro and 46 of 112,248 in the atrium had a draw of 3/8 or greater. The trial partitioned each 8×8 tile before fetching any receiver or tracing any rays. The threshold affected execution order only. All supported paths kept the original random numbers, density calculations, visibility, replacement and storage addresses.

| Four moving phases | First queries | Reverse subset | Second queries | Second occluded | Warps issuing a second query | Active queries per such warp |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Bistro [before](../../build/checks/fps1080/runs/rbdiagmrtest3-Bistro-pm/order.csv) / [after](../../build/checks/fps1080/runs/rbdiagrbr1-Bistro-pm/order.csv) | 1,548,339 | 383,836 | 64,630 | 436 | 36,284 → 23,771 | 1.78 → 2.72 |
| Atrium [before](../../build/checks/fps1080/runs/rbdiagmrtest3-Hall-pm/order.csv) / [after](../../build/checks/fps1080/runs/rbdiagrbr1-Hall-pm/order.csv) | 1,987,657 | 465,005 | 112,248 | 127 | 52,267 → 30,733 | 2.15 → 3.65 |

All first, reverse, second and blocked counts matched separately in each phase. [Images](../../build/checks/fps1080/rbr1-quality.json) differed by at most one level. In the [Bistro trace](../../build/checks/fps1080/trace/rbr1/latency.csv) enabled lanes rose 21.84 → 22.57, occupancy fell 27.6 → 26.8% and ready warps fell .462 → .448. SM / RT fell 11.2 / 50.0 → 11.0 / 49.3%, local traffic stayed zero and long memory / RT moved 11.8 / 60.5 → 12.3 / 59.6%. Isolated time rose .898 → .921 ms. The [moving GPU frame](../../build/checks/fps1080/rbr1tim.log) was 8.868 / 10.374 ms in Bistro, 10.605 / 11.765 ms in the atrium and 9.239 / 10.071 ms on the floor. The smaller number of sparse warps did not compensate for partitioning and the first traversal in most waves. Rejected.

### Cost of separating infrequent material paths

The [BLAS input list for NewSponza](../../build/checks/fps1080/runs/rtgeom1-Hall-qvalid/rt-geometry.csv) contains one remaining two-triangle blend primitive. The existing coplanar decal exclusion already handles three other meshes. Even in this nearly opaque workload, a general renderer must retain exact coverage, backface handling and shadow transmittance.

The first two tests kept the original primary trace. A backface, blend or unresolved alpha candidate could resume from the saved first hit with full material handling. Across [four moving phases](../../build/checks/fps1080/pcdiagsac1-results.json) only 450 of 1.95 million glossy first hits in the atrium and 650 of 2.01 million on the floor took this path per frame. Every queued entry was consumed. Compared with the [original census](../../build/checks/fps1080/pcdiagmrtest3-results.json), resuming added 62 / 117 secondary queries and 67 / 126 light visibility queries in the atrium / floor, with no additional primary traversals. No incomplete alpha candidate occurred in these phases. These captures therefore do not validate that rare branch.

UE5's `PathTracingDecals.ush` calls a separate shader for material evaluation. RTXGI's `Samples/IndirectDiffuse/Shaders/Pathtracer.hlsl` carries the ray and throughput explicitly. Three further tests used Vulkan callable shaders to measure the cost of that boundary without a second dispatch. The sparse glossy version carried the hit, direction and path roughness in 32 bytes. The diffuse version removed the layer dispatch and address list. The last version regrouped unresolved glossy hits by material after cache lookup and called the full shader for every survivor.

| Atrium pass | Isolated ms | SM / RT % | Occupancy % | Enabled lanes | Ready | Local MB | Long memory / RT % | No instruction % |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| [Glossy control](../../build/checks/fps1080/trace/mrtest3/latency.csv) | 2.375 | 31.1 / 20.1 | 29.8 | 19.75 | 1.73 | 240 | 28.0 / 11.1 | 21.3 |
| [Sparse compute, borrowed storage](../../build/checks/fps1080/trace/sac1/latency.csv) | 2.301 | 32.8 / 21.5 | 31.0 | 19.58 | 1.83 | 27 | 26.5 / 11.1 | 22.4 |
| [Sparse compute, separate storage](../../build/checks/fps1080/trace/sac2/latency.csv) | 2.423 | 33.1 / 21.7 | 30.9 | 19.59 | 1.86 | 27 | 26.9 / 11.1 | 21.4 |
| [Call for glossy exceptions](../../build/checks/fps1080/trace/calpha1/latency.csv) | 2.319 | 32.5 / 21.3 | 30.9 | 19.51 | 1.81 | 428 | 29.1 / 11.3 | 19.6 |
| [Call after glossy cache misses](../../build/checks/fps1080/trace/cshade1/latency.csv) | 3.216 | 25.7 / 16.1 | 29.1 | 18.17 | 1.37 | 762 | 28.2 / 9.9 | 28.1 |
| Diffuse control | 1.705 | 35.0 / 29.1 | 38.9 | 21.28 | 2.11 | 5.6 | 37.3 / 14.7 | 11.7 |
| [Call for diffuse layers](../../build/checks/fps1080/trace/dcall1/latency.csv) | 1.876 | 31.7 / 26.2 | 31.5 | 21.15 | 1.74 | 1.2 | 37.6 / 14.9 | 8.6 |

These are single moving GPU route screens in ms, with individual image comparisons linked. The binary Bistro route acts as an unchanged workload for the thin-material changes. Local bytes include stack and scratch. A drop in that counter alone gives no evidence of faster frame delivery.

| Method | Atrium mean / p95 | Floor mean / p95 | Bistro mean / p95 | Images / peak code difference |
| --- | ---: | ---: | ---: | ---: |
| Control | 10.525 / 11.634 | 9.251 / 10.207 | 8.756 / 10.369 | — |
| [Sparse, borrowed](../../build/checks/fps1080/sac1tim.log) | 10.592 / 11.516 | 9.334 / 10.210 | 8.826 / 10.305 | [28 / 4](../../build/checks/fps1080/sac1-quality.json) |
| [Sparse, separate](../../build/checks/fps1080/sac2tim.log) | 10.579 / 11.481 | 9.340 / 10.157 | 8.787 / 10.492 | [20 / 4](../../build/checks/fps1080/sac2-quality.json) |
| [Glossy exceptions](../../build/checks/fps1080/calpha1tim.log) | 10.513 / 11.633 | 9.198 / 10.046 | 8.808 / 10.360 | [28 / 4](../../build/checks/fps1080/calpha1-quality.json) |
| [Diffuse layers](../../build/checks/fps1080/dcall1tim.log) | 10.656 / 11.783 | 9.453 / 10.759 | 8.825 / 10.594 | [28 / 1](../../build/checks/fps1080/dcall1-quality.json) |
| [All unresolved glossy hits](../../build/checks/fps1080/cshade1tim.log) | 11.204 / 12.141 | 9.922 / 10.746 | 8.816 / 10.551 | [28 / 1](../../build/checks/fps1080/cshade1-quality.json) |

For sparse compute, the continuation marker lasted only .002 ms in the sampled window. With borrowed storage, adjacent diffuse time grew by .096 ms. Allocating a separate queue added 190 MiB with two frames in flight and moved the cost to the [interval before cache update](../../build/checks/fps1080/trace/sac2/Hall-aux/normal-passes.csv). The diffuse callable saved a .149 ms layer dispatch at a cost of .171 ms in the producer alone. Sparse glossy calls had a small floor signal, with the atrium moving only .012 ms and local traffic increasing 78%. None qualified for retention.

The [8×4 temporal and cache trial](../../build/checks/fps1080/rtiles1tim.log) improved Bistro isolated reconnection from .898 to .875 ms. Moving GPU means went to 8.809, 9.220 and 10.541 ms for Bistro, floor and atrium. Kept the original distribution.


## Sparse cache input and first-hit lookups

UE5's `LumenReflectionTracing.usf` reads a stored ray direction at line 90. RTXGI's `Samples/IndirectDiffuse/Shaders/Pathtracer.hlsl` returns the sampled ray and throughput together at line 517. Here the sparse update replays a direction at up to 129,600 rotating receiver locations per frame. Two pilots passed the direction and weight at full precision to avoid rebuilding the sample. They retained the separate noncompact path for lighting changes. The first used adjacent texels in each lobe's hit image, the second put the draws in a separate plane of the image. Both kept the original full-resolution traces.

A third pilot stored just the physical guide index and the other emitters' total power in a dense eight-byte buffer before specular traversal. Diffuse still selected its own direction. Mirrors, coat normals, absent specular draws and virtual sources retained independent selection.

| Single moving screen | Atrium GPU mean / p95 | Floor | Bistro | Atrium isolated specular / diffuse / cache update |
| --- | ---: | ---: | ---: | ---: |
| Control | 10.525 / 11.634 | 9.251 / 10.207 | 8.756 / 10.369 | 2.375 / 1.705 / .666 |
| [Interleaved draws](../../build/checks/fps1080/prdraw1tim.log) | 10.531 / 11.441 | 9.273 / 10.115 | 8.671 / 10.209 | 2.376 / 1.767 / .628 |
| [Planar draws](../../build/checks/fps1080/prdraw2tim.log) | 10.553 / 11.552 | 9.242 / 10.107 | 8.747 / 10.544 | 2.372 / 1.765 / .625 |
| [Shared physical guide](../../build/checks/fps1080/rankout1tim.log) | 10.646 / 11.358 | 9.473 / 10.352 | 8.900 / 10.727 | 2.403 / 1.839 / .665 |
| [Paired cache values](../../build/checks/fps1080/headp1tim.log) | 10.532 / 11.429 | 9.218 / 10.080 | 8.829 / 10.486 | 2.360 / 1.697 / .668 |
| [One diffuse query](../../build/checks/fps1080/fdhit1tim.log) | 10.559 / 11.804 | 9.274 / 10.170 | 8.794 / 10.373 | 2.397 / 1.683 / .667 |

All five compared 28 frames with a maximum difference of one level. None advanced to a presentation qualification. The [cache update binary](../../build/checks/fps1080/trace/prdraw1/Hall-aux/executables.csv) shrank from 789,632 to 580,480 bytes. It still used 168 registers. [Ready warps](../../build/checks/fps1080/trace/prdraw1/latency.csv) fell from 1.15 to 1.08 at 24.3% occupancy. Diffuse DRAM traffic in that trace rose 848 → 930 MB. With the [shared ranking](../../build/checks/fps1080/trace/rankout1/latency.csv), diffuse occupancy fell 38.9 → 31.5%, enabled lanes 21.3 → 19.3, ready warps 2.11 → 1.38 and SM / RT utilization 35.0 / 29.1 → 26.9 / 26.7%. Local traffic rose 5.6 → 95.4 MB and long memory / RT shares rose 37.3 / 14.6 → 42.2 / 15.6%.

### A second lookup after a rejected outgoing estimate

RTXGI's `Libraries/Sharc/include/HashGridCommon.h` probes a bounded contiguous bucket, while UE5's `LumenRadianceCacheInterpolation.ush` separates probe indirection from atlas addresses. In ZenEngine the first two ways accounted for 98–99% of matches in an [older fixed view](../../build/checks/fps1080/runs/way1-Hall-p/pass-data.csv). The [current moving census](../../build/checks/fps1080/pcdiaghd1-results.json) found much greater use of later ways in Bistro. A physical layout test grouped pairs of values into planes, putting the first pair for all 65,536 buckets into 2 MiB. A [permutation check](../../build/checks/fps1080/headp1-layout.json) verified that every slot was represented once. The change preserved all 16 ways, keys, confidence, age, lighting epochs and allocation size. The [counter trace](../../build/checks/fps1080/trace/headp1/latency.csv) showed only 4.2 / 3.3 MB less DRAM on atrium specular / diffuse.

| Four phases, per frame | Specular / diffuse queries | First two ways among matches, S / D | Same-key diffuse retries | Net queries removed | Diffuse outgoing returns |
| --- | ---: | ---: | ---: | ---: | ---: |
| Atrium | 1,928,630 / 2,322,506 | 94.9 / 95.2% | 317,451 | 307,633 | 1,304,423 |
| Floor | 1,965,561 / 2,256,337 | 99.1 / 99.3% | 196,960 | 192,419 | 1,221,966 |
| Bistro | 1,406,136 / 1,534,674 | 84.8 / 85.1% | 79,792 | 75,937 | 997,516 |

Counts include the sparse layer pass. The [one-query pilot](../../build/checks/fps1080/pcdiagfdhit1-results.json) read the whole entry once on opaque diffuse hits in ray generation and carried two packed words across material reordering. It kept confidence and footprint checks separate. As a result, it sometimes looked up surfaces with no eventual diffuse response. The net column charges these lookups. Every phase retained the same number of outgoing returns and indirect uses. No ray savings are attributed to this change.

[Atrium diffuse](../../build/checks/fps1080/trace/fdhit1/latency.csv) improved by .022 ms in isolation, with unchanged lane count and occupancy, 2.11 → 2.15 ready, 35.0 / 29.1 → 35.5 / 29.6% SM / RT and 37.3 / 14.6 → 37.4 / 15.0% long memory / RT shares. Local traffic rose 5.6 → 16.9 MB. None of the three GPU route means improved.


### Last two screens before the pause

Moving outgoing-cache hits into the [closest-hit shader](../../build/checks/fps1080/trace/chfast1/latency.csv) raised isolated specular time from 2.375 to 2.462 ms in the atrium and from 2.395 to 2.471 ms in Bistro. The trusted build keeps the original decision point.

The [combined update](../../build/checks/fps1080/trace/joinc1/latency.csv) assigned queued diffuse layer work to cache workers before their usual deposits. In the atrium the serialized layer and update passes took .149 and .666 ms separately, versus .643 ms combined. Temporal reuse rose from .553 to .629 ms. The [345-frame moving GPU mean and p95](../../build/checks/fps1080/joinc1tim.log) went from 10.525 / 11.634 to 10.353 / 11.056 ms in the atrium and 9.251 / 10.207 to 9.116 / 9.956 ms on the floor. The unchanged 321-frame Bistro route moved from 8.756 / 10.369 to 8.805 / 10.458 ms. All [28 sampled comparisons](../../build/checks/fps1080/joinc1-quality.json) were within one display level. The experiment was removed at the pause before paired presentation or full motion qualification. The retained performance figures remain those under [Native presentation and motion checks](#native-presentation-and-motion-checks).
