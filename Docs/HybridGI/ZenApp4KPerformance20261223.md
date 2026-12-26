# ZenApp native 4K GI measurements · 23 December 2026

**Both milestones remain open.** GeForce RTX 5080, driver 621.47, Windows Release, Vulkan hardware rays. Framebuffer, render and GI were 3840 × 2160. Fullscreen, threaded RHI, GPU culling, fixed step, TAA, temporal ReSTIR, diffuse cache, full-rate reflections and REBLUR stayed enabled. VSync, UI and async compute were off on the six main workloads. The standalone application rendered every sample. No change to sampling budgets, mips, render scale, queue depth or reference tolerances.

PresentMon exited with code 1 without recording a trace. The application measurements describe calls to present. Displayed intervals, drops, compositor queue growth and display latency remain unverified.

Mean present intervals improved in every pair on five workloads. The largest reliable gain was 6.32–6.73 ms on the Cyberpunk route. Fixed New remains inconclusive. Its mean improved in three pairs and worsened in three, and its p95 worsened in five of six. The combined changes remain a working candidate pending a resolution of that tail and the quality checks. The best route result was 29.25 FPS in New with a 37.52 ms p95. [Download the measurement bundle](../../build/gi-4k-5ec349ec/evidence.zip) for the paired intervals and hashes.

## Paired application timing

A is the rebuilt baseline. B is the combined candidate. Each run uses the same camera, light, setup, shader configuration and sampling schedule for its workload. The first three pairs run AB, BA and AB. Three additional fixed New pairs run BA, AB and BA after the initial tail discrepancy. Each rebuild has its own executable hash. The comparisons check each source diff, shader manifest, configuration and asset hashes against its pinned version.

The Vulkan layer records the entry and return timestamps of each call to `vkQueuePresentKHR` in a fixed array. File output occurs at device teardown. A single ZenApp process, one swapchain and successful results are required. The first 128 hidden presents are excluded. Fixed views score 101–300 against 100–299. Motion scores 2–336 or 2–2,070 against the previous present, including camera and lighting changes. Throughput is the interval count divided by elapsed time. Quantiles use zero-based floor((N − 1) × p). The mean and p95 must both meet 1,000 / FPS on every repeat.

### Best run by mean per workload

Times are milliseconds. Both gaps use the same repeat and subtract the exact budget. Positive gaps indicate missed budgets. The last column shows the full range of paired changes in mean frame time.

| Workload | Pair | FPS | Mean / p95 / p99 | 30 gap mean / p95 | 60 gap mean / p95 | Mean Δ across pairs |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Bistro fixed | 1 | 20.31 | 49.24 / 50.60 / 55.14 | 15.91 / 17.26 | 32.57 / 33.93 | -3.55 to -2.53 |
| Bistro walk | 2 | 22.99 | 43.50 / 54.08 / 62.01 | 10.17 / 20.75 | 26.84 / 37.41 | -2.16 to -1.72 |
| New fixed | 5 | 25.55 | 39.14 / 52.96 / 78.32 | 5.81 / 19.62 | 22.47 / 36.29 | -2.70 to 1.95 |
| New route | 2 | 29.25 | 34.19 / 37.52 / 43.44 | 0.86 / 4.19 | 17.53 / 20.86 | -3.23 to -1.97 |
| Cyberpunk fixed | 3 | 25.14 | 39.78 / 41.95 / 42.98 | 6.44 / 8.61 | 23.11 / 25.28 | -6.94 to -3.06 |
| Cyberpunk route | 1 | 25.18 | 39.72 / 45.18 / 48.15 | 6.38 / 11.85 | 23.05 / 28.52 | -6.73 to -6.32 |

### All warmed runs

Columns show A → B. Each miss column gives percent of intervals above budget and longest consecutive miss streak in frames. Gaps are for B. [All paired metrics](../../build/gi-4k-5ec349ec/pairs.csv) include A and B gaps, source manifests, present trace hashes, worst frames and executable identities. The [run ledger](../../build/gi-4k-5ec349ec/index.html) links each pair to the timestamp and interval files. VRAM and quality come from independent matched runs below.

| Workload | Order | FPS | Mean / p95 / p99 | Δ mean | 30 misses | 60 misses | 30 gaps | 60 gaps |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Bistro fixed 1 | AB | 18.94 → 20.31 | 52.79 / 72.36 / 76.03 → 49.24 / 50.60 / 55.14 | -3.55 | 100.0% / 200 → 100.0% / 200 | 100.0% / 200 → 100.0% / 200 | 15.91 / 17.26 | 32.57 / 33.93 |
| Bistro fixed 2 | BA | 19.07 → 20.09 | 52.44 / 61.22 / 89.08 → 49.77 / 50.84 / 65.19 | -2.67 | 100.0% / 200 → 100.0% / 200 | 100.0% / 200 → 100.0% / 200 | 16.44 / 17.51 | 33.11 / 34.18 |
| Bistro fixed 3 | AB | 19.01 → 19.97 | 52.60 / 61.59 / 89.14 → 50.07 / 51.94 / 53.66 | -2.53 | 100.0% / 200 → 100.0% / 200 | 100.0% / 200 → 100.0% / 200 | 16.74 / 18.61 | 33.41 / 35.28 |
| Bistro walk 1 | AB | 22.06 → 22.92 | 45.34 / 59.95 / 78.12 → 43.62 / 55.39 / 61.26 | -1.72 | 67.2% / 225 → 67.8% / 226 | 100.0% / 335 → 100.0% / 335 | 10.29 / 22.06 | 26.95 / 38.72 |
| Bistro walk 2 | BA | 22.05 → 22.99 | 45.34 / 60.75 / 73.16 → 43.50 / 54.08 / 62.01 | -1.84 | 67.8% / 225 → 67.5% / 225 | 100.0% / 335 → 100.0% / 335 | 10.17 / 20.75 | 26.84 / 37.41 |
| Bistro walk 3 | AB | 21.80 → 22.88 | 45.87 / 62.70 / 79.67 → 43.71 / 57.89 / 67.30 | -2.16 | 67.8% / 225 → 67.8% / 226 | 100.0% / 335 → 100.0% / 335 | 10.38 / 24.55 | 27.04 / 41.22 |
| New fixed 1 | AB | 26.14 → 24.88 | 38.25 / 40.38 / 62.06 → 40.20 / 56.56 / 74.70 | +1.95 | 99.5% / 187 → 99.5% / 101 | 100.0% / 200 → 100.0% / 200 | 6.87 / 23.23 | 23.53 / 39.89 |
| New fixed 2 | BA | 26.34 → 25.36 | 37.97 / 40.50 / 47.63 → 39.43 / 52.64 / 73.43 | +1.46 | 100.0% / 200 → 99.5% / 167 | 100.0% / 200 → 100.0% / 200 | 6.10 / 19.31 | 22.77 / 35.97 |
| New fixed 3 | AB | 25.92 → 25.45 | 38.59 / 41.38 / 42.98 → 39.29 / 55.58 / 73.22 | +0.70 | 100.0% / 200 → 99.5% / 182 | 100.0% / 200 → 100.0% / 200 | 5.96 / 22.24 | 22.62 / 38.91 |
| New fixed 4 | BA | 23.84 → 25.48 | 41.95 / 57.29 / 80.47 → 39.25 / 54.38 / 77.50 | -2.70 | 100.0% / 200 → 98.5% / 169 | 100.0% / 200 → 100.0% / 200 | 5.91 / 21.05 | 22.58 / 37.72 |
| New fixed 5 | AB | 25.47 → 25.55 | 39.26 / 41.08 / 58.69 → 39.14 / 52.96 / 78.32 | -0.12 | 100.0% / 200 → 99.0% / 170 | 100.0% / 200 → 100.0% / 200 | 5.81 / 19.62 | 22.47 / 36.29 |
| New fixed 6 | BA | 24.10 → 24.84 | 41.49 / 54.30 / 76.08 → 40.26 / 60.40 / 78.03 | -1.23 | 100.0% / 200 → 100.0% / 200 | 100.0% / 200 → 100.0% / 200 | 6.92 / 27.07 | 23.59 / 43.73 |
| New route 1 | AB | 27.19 → 28.72 | 36.78 / 40.38 / 52.76 → 34.81 / 38.21 / 51.63 | -1.97 | 93.2% / 665 → 73.5% / 118 | 100.0% / 2069 → 100.0% / 2069 | 1.48 / 4.88 | 18.15 / 21.55 |
| New route 2 | BA | 26.72 → 29.25 | 37.42 / 40.87 / 55.82 → 34.19 / 37.52 / 43.44 | -3.23 | 98.0% / 1505 → 66.4% / 151 | 100.0% / 2069 → 100.0% / 2069 | 0.86 / 4.19 | 17.53 / 20.86 |
| New route 3 | AB | 27.00 → 29.12 | 37.04 / 40.27 / 58.05 → 34.35 / 37.86 / 42.01 | -2.70 | 91.9% / 1016 → 65.8% / 118 | 100.0% / 2069 → 100.0% / 2069 | 1.01 / 4.53 | 17.68 / 21.20 |
| Cyberpunk fixed 1 | AB | 21.65 → 23.19 | 46.18 / 47.80 / 50.12 → 43.12 / 52.19 / 75.75 | -3.06 | 100.0% / 200 → 100.0% / 200 | 100.0% / 200 → 100.0% / 200 | 9.79 / 18.86 | 26.45 / 35.52 |
| Cyberpunk fixed 2 | BA | 21.41 → 24.79 | 46.70 / 50.08 / 50.69 → 40.34 / 43.15 / 43.76 | -6.35 | 100.0% / 200 → 100.0% / 200 | 100.0% / 200 → 100.0% / 200 | 7.01 / 9.81 | 23.68 / 26.48 |
| Cyberpunk fixed 3 | AB | 21.40 → 25.14 | 46.72 / 50.20 / 51.06 → 39.78 / 41.95 / 42.98 | -6.94 | 100.0% / 200 → 100.0% / 200 | 100.0% / 200 → 100.0% / 200 | 6.44 / 8.61 | 23.11 / 25.28 |
| Cyberpunk route 1 | AB | 21.72 → 25.18 | 46.04 / 49.42 / 52.06 → 39.72 / 45.18 / 48.15 | -6.32 | 100.0% / 2069 → 100.0% / 2069 | 100.0% / 2069 → 100.0% / 2069 | 6.38 / 11.85 | 23.05 / 28.52 |
| Cyberpunk route 2 | BA | 21.38 → 24.98 | 46.76 / 51.01 / 52.82 → 40.04 / 43.78 / 45.36 | -6.73 | 100.0% / 2069 → 100.0% / 2069 | 100.0% / 2069 → 100.0% / 2069 | 6.70 / 10.44 | 23.37 / 27.11 |
| Cyberpunk route 3 | AB | 21.48 → 24.86 | 46.55 / 51.21 / 55.35 → 40.22 / 43.88 / 48.47 | -6.33 | 100.0% / 2069 → 100.0% / 2069 | 100.0% / 2069 → 100.0% / 2069 | 6.89 / 10.55 | 23.56 / 27.22 |

## CPU intervals and memory

Normal clocks, separate `--profile` launches. These intervals include CPU waits and omit some logging and presentation time. The first fixed P0 launch and route are paired here with their candidate diagnostics. Each fixed view also had a second P0 diagnostic. Bistro’s second overlapped a separate CPU build, so its slow tail is confounded. Memory shows median committed device-local GiB, startup peak and minimum scored heap budget less usage. Those are distinct from live resources, residency and physical paging.

| Workload | Mean / p95 / p99 | Completion wait | Translation | RDG compile / execute | Steady / peak / free GiB |
| --- | ---: | ---: | ---: | ---: | ---: |
| Bistro fixed | 45.87 / 46.57 / 46.81 → 45.14 / 45.80 / 46.00 | 26.60 → 32.43 | 0.89 → 0.75 | 4.90 / 2.80 → 4.13 / 2.32 | 12.17 / 13.82 / 2.04 → 11.42 / 13.07 / 2.75 |
| Bistro walk | 41.69 / 57.78 / 91.28 → 39.62 / 46.97 / 58.81 | 27.58 → 30.78 | 0.90 → 0.71 | 4.54 / 2.54 → 4.15 / 2.34 | 12.17 / 13.82 / 2.00 → 11.42 / 13.07 / 2.73 |
| New fixed | 37.36 / 43.37 / 56.95 → 33.42 / 34.30 / 34.65 | 22.93 → 20.65 | 2.47 → 6.80 | 4.67 / 0.91 → 4.53 / 1.03 | 6.50 / 8.18 / 7.98 → 6.50 / 8.18 / 7.98 |
| New route | 33.99 / 36.43 / 37.08 → 32.38 / 34.22 / 43.26 | 20.60 → 19.62 | 2.33 → 6.53 | 4.65 / 0.89 → 4.53 / 1.03 | 6.50 / 8.18 / 7.98 → 6.50 / 8.18 / 7.98 |
| Cyberpunk fixed | 46.60 / 63.14 / 71.02 → 36.15 / 37.50 / 37.82 | 33.33 → 25.82 | 2.13 → 5.55 | 3.60 / 0.80 → 3.52 / 0.92 | 6.36 / 8.10 / 8.12 → 6.36 / 8.10 / 8.12 |
| Cyberpunk route | 41.35 / 44.16 / 45.17 → 36.33 / 38.80 / 48.12 | 30.21 → 25.36 | 2.17 → 5.62 | 3.60 / 0.79 → 3.64 / 0.96 | 6.36 / 8.10 / 8.12 → 6.36 / 8.10 / 8.12 |

The [diagnostic data](../../build/gi-4k-5ec349ec/scores.csv) match delayed GPU timestamps by graph execution ID. [Telemetry](../../build/gi-4k-5ec349ec/telemetry.csv) separates the slowest 5% from all-frame medians. [Route samples](../../build/gi-4k-5ec349ec/route-spikes.csv) cover the selected spikes and adjacent indices. Graphics submission serials describe RHI progress. Display queue depth is unknown.

## GPU traces

Median durations from independent 12-frame Nsight Graphics traces at base clocks, triggered at 150 presents with `Tools/profile_hybrid_gi.py`. The rows report the two P0 captures and the candidate for each view. NRD is the median per-frame sum of its internal dispatches. Other markers can overlap. The early 122-present walk trace starts during hidden warm-up and is excluded from motion analysis.

| Capture | Guides | Frame | Spec / diffuse shade | Spec lanes % | Forward / visibility | Prepare / NRD / resolve | Source centers / GBuffer / coverage |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Bistro P0-trace1 | joint | 67.36 | 23.71 / 15.36 | 34.35 | – / 1.38 | 0.76 / 6.70 / 1.75 | 1.26 / 2.82 / 1.14 |
| Bistro P0-trace2 | joint | 66.79 | 23.49 / 15.36 | 34.35 | – / 1.39 | 0.75 / 6.66 / 1.85 | 1.26 / 2.81 / 1.14 |
| Bistro final-trace1 | joint | 62.53 | 19.08 / 14.99 | 34.35 | – / 1.38 | 0.77 / 6.73 / 1.75 | 1.27 / 2.81 / 1.13 |
| New P0-trace1 | split | 53.32 | 19.63 / 7.83 | 35.63 | 6.53 / 1.03 | 0.79 / 5.61 / 1.66 | 2.29 / 1.80 / 0.59 |
| New P0-trace2 | split | 51.52 | 17.83 / 7.81 | 35.63 | 6.51 / 1.03 | 0.80 / 5.62 / 1.67 | 2.29 / 1.81 / 0.59 |
| New final-trace1 | split | 47.88 | 17.13 / 7.80 | 35.59 | 3.46 / 1.03 | 0.79 / 5.62 / 1.67 | 2.29 / 1.80 / 0.73 |
| Cyberpunk P0-trace1 | split | 56.57 | 17.08 / 10.51 | 51.54 | 11.37 / 1.60 | 0.81 / 5.87 / 1.18 | 0.73 / 1.80 / 0.59 |
| Cyberpunk P0-trace2 | split | 58.77 | 18.58 / 10.51 | 51.54 | 11.15 / 1.54 | 0.80 / 6.63 / 1.37 | 0.73 / 1.79 / 0.59 |
| Cyberpunk final-trace1 | split | 48.35 | 15.52 / 9.92 | 51.15 | 5.29 / 1.55 | 0.80 / 5.86 / 1.18 | 0.73 / 1.80 / 0.59 |

Specular shade remains the longest marker. In the candidate, RT stalls accounted for about 36% in Bistro, and L1 stalls reached 40% in New. Tackle divergent continuation and material reads first. The measured preparation cost stayed below 0.81 ms at base clocks. Its much longer overlapping diagnostic interval cannot be charged independently. [Trace summary](../../build/gi-4k-5ec349ec/trace-summary.csv) and [REBLUR stages](../../build/gi-4k-5ec349ec/denoise.csv) retain the breakdown.

### Pressure controls

Windowed, TAA off, async compute requested, visible frames 9–64. The timing and content differ from the six workloads. [One-factor controls](../../build/gi-4k-5ec349ec/scores.csv) toggle TAA, async compute and fullscreen individually for ManyLights and NewSponza. Queue assignments are in each diagnostic run’s `passes.csv`.

| Pressure scene | Mean / p95 ms | Peak / free GiB |
| --- | ---: | ---: |
| Perf_ManyLights | 23.96 / 24.16 → 22.93 / 23.04 | 6.88 / 9.17 → 6.88 / 9.17 |
| Perf_NormalMappedRoughGlossy | 15.32 / 15.84 → 15.45 / 15.81 | 6.88 / 9.17 → 6.88 / 9.17 |
| Perf_ThinGeometryOverlap | 13.75 / 14.08 → 13.78 / 14.08 | 6.88 / 9.17 → 6.88 / 9.17 |
| NewSponza | 41.53 / 42.32 → 41.29 / 41.57 | 13.16 / 2.84 → 13.16 / 2.95 |

## Decisions and remaining work

### Memory and graph recording

- The render thread shares immutable opacity bakes by cache key during mesh preparation. Each mesh retains its own triangle mapping. Whole-object reuse also checks the mapping and any pending material dependency. Submitted inputs remain live until the retirement condition holds. A declined recording can be retried. Cache publication checks acceptance before mapping the completed readback. Deferred destruction stays in the memory budget.
- Bistro had 70 mappings, 37 distinct bake keys and 41 key/mapping pairs. The original logical totals included 687.72 MiB of state, 0.11 MiB of triangle descriptors, 688.03 MiB of structures and 1.09 MiB of mappings in addition to BLAS and TLAS storage. Shared structures use 371.81 MiB. The live acceleration category fell from 1,555.24 to 551.18 MiB. Allocator commitment fell by 768 MiB. [Per-mesh accounting](../../build/gi-4k-5ec349ec/final-fixed1-Bistro/micromaps.csv) retains the identities and bytes.
- A graph allocation remembers the latest recording node and access index. An older pass recorder can still be edited out of order. On Bistro the sum of ten recurring pass medians for declaring bindings dropped from 5.55 to 1.23 ms. The acceleration-structure part went from 3.41 to 0.87 ms. [Before](../../build/gi-4k-5ec349ec/timeBefore-time-Bistro/bindings.csv) and [after](../../build/gi-4k-5ec349ec/timeAfter-time-Bistro/bindings.csv) use a separate 16-frame CPU probe. These savings overlap GPU execution.
- The [Bistro pool](../../build/gi-4k-5ec349ec/timeAfter-time-Bistro/pool.csv) assigned 2,184.03 MiB to 44 transients and reused 191.25 MiB across three allocations. Two sets of 1,992.78 MiB account for the measured 3,985.55 MiB. The two simultaneous hit images are included. The two 48-byte-per-pixel reservoir histories total 759.38 MiB of logical storage. Adding them again to total allocation would double count them.
- RG32F motion is 63.28 MiB logical and 63.75 MiB in the pool probe. The two city guides retain separate motion images. The [late-clear experiment](../../build/gi-4k-5ec349ec/lateclear-time-Bistro/pool.csv) kept sky initialization and delayed scratch clears to first use. Reuse stayed at 191.25 MiB for Bistro and Cyberpunk. The original clear order and independent rejection remain in place.

### Shading and shadow work

These are separate normal-clock screens unless explicitly identified as traces. The [complete ledger](../../build/gi-4k-5ec349ec/index.html) includes the controls, settings and rejected builds. A single screen selects experiments and cannot establish a production speedup.

| Experiment | Result and decision |
| --- | --- |
| Compact secondary hit stream | Alternated both layouts on all three fixed scenes. The stream cost extra ring storage and failed to show a consistent whole-frame gain. Kept the default layout. |
| Short opaque transport and group-local continuation queue | Bistro measured 50.53 and 51.81 ms. Registers rose from 128 to 158 and 162. The queue preserved original sample coordinates and used workgroup barriers. Removed both variants. |
| Shader execution reordering | Confirmed the SPIR-V reorder instruction in the ray-generation variants. Bistro and Cyberpunk measured 49.40 and 47.07 ms. Kept the original policy. |
| Zero-light rejection | The guard skips BRDF work after attenuation. Three alternating ManyLights pairs saved 1.19–1.39 ms. Cyberpunk had mixed results in isolation. Selection order, weights and sample seeds stay unchanged. |
| Range, cone and world-space light masks | The mask prototype intersected three conservative world-space axes and retained scene order. ManyLights reached 21.94 ms. Main-scene gains were inconclusive. Removed the extra list and separate range and cone variants. |
| Early below-surface exit and reflection factor ordering | Neither produced a consistent gain. The valid zero, invalid, mirror-sky and finite-distance semantics remain intact. |
| Forward material specialization | The cache classified 3,433 of 3,897 New draws and 4,835 of 5,318 Cyberpunk draws as basic. Replaying the global bindless heap on every switch made translation alone take 51.7 and 32.9 ms. Registering it once per pass reduced the screen to 6.7 and 5.4 ms. Local parameters still rebind and original depth order is retained. |
| Mixed deferred and forward routing | A separate R8 surface tag preserved packed GBuffer fields. New reached 31.53 ms mean and 32.56 ms p95. Peak 8-bit image differences reached 217 in New and 224 in Cyberpunk. Rejected. |
| Indirect opaque culling | The GPU path retained draw order and culled none of the 3,897 / 5,318 draws in these fixed views. No reliable frame gain. Removed. |
| BLAS update flags and early reservoir tests | A rebuild-only immutable screen measured 46.00 ms in Bistro and 35.62 ms in New. Early history rejection gave 47.43 and 39.11 ms. Kept refit behavior, position equality and reverse visibility. |
| Split guides and raw write suppression | Forcing a split in Bistro raised peak allocation and measured 48.03 ms. Suppressing the raw write while preserving its read, capture and debug consumers measured 47.30 / 42.81 ms in Bistro / Cyberpunk. Neither variant was retained. |

The [path counters](../../build/gi-4k-5ec349ec/probe-counts.csv) are separate from timing. An example held Bistro frame had 5.55 million reverse tests, 5.64 million reconnections and 3.46 million pixels with all three visibility queries. Cyberpunk evaluated 544.77 million light entries across both lobes, with 47.69 million positive incoming values. Skipping a zero contribution does not necessarily remove a ray.

Both city views used receiver coverage. A separate fragment counter observed 7.79 / 8.19 million reconstructed matches and 76,520 / 29,558 restored transition bits in New / Cyberpunk. Shader atomics affect early depth rejection. Counts include overdraw and cannot stand in for visible pixels or net savings. The two captures are [New](../../build/gi-4k-5ec349ec/coverage-checks-New/launch.log) and [Cyberpunk](../../build/gi-4k-5ec349ec/coverage-checks-Cyberpunk/launch.log).


## Validation and limitations

| Check | P0 | Combined candidate |
| --- | ---: | ---: |
| PG01–PG07, stock strict oracles | 111 / 182 | 111 / 182 |
| PG01–PG07, REBLUR override and required validation | 144 / 182 | 144 / 182 |
| PG05 shadow checks in each run | 18 / 18 | 18 / 18 |
| PG08 performance budgets | 3 / 3 | 3 / 3 |

The [stock comparison](../../build/gi-4k-5ec349ec/final-stock-differences.csv) and the [REBLUR comparison](../../build/gi-4k-5ec349ec/final-reblur-differences.csv) preserve the inputs, check identities and thresholds. Neither added failed checks. Stock failures by playground were PG02 × 3, PG03 × 57, PG04 × 7 and PG06 × 4. Forcing REBLUR reduced PG03 failures to 24 in both builds. Numeric results varied, including a failing PG04 studio energy error of 0.19757 on the candidate versus 0.19737 and 0.19769 on P0 and its repeat. The limit is still 0.12. These failures remain unresolved.

The performance runner now joins visible scene frames to GPU timestamps by RDG execution ID. It checks actual framebuffer, render and GI resolution and incomplete profiles. Each PG08 case had 56 scored GPU samples for 56 steady frames. The test suite exercised declined and retried builds, cache writes and invalidation, shared structures with different mappings, material edits and out-of-order graph recording.

The initial pre-landing run hit a timing-dependent editor test. The same assertion failed in four of five inline repeats on P0 and five of five on the candidate. An old frame's pool could be entirely reassigned. The revised test verifies a nonempty allocation before resize, an increase in evictions and the original empty-pool checks after resize. It passed five repeats in both modes. The full rerun passed 20 unit and 12 GPU CTest targets with `ZENTEST_GPU_FULL_MATRIX=1`. All four policy tests passed. The [pre-landing visual rerun](../../build/gi-4k-5ec349ec/verified-pr/visual/report.json) remains red at 111 / 182 with the same individual failing metrics as P0.

### Image review

Compared 34 matched frames per build, including the fixed frames 101 and 149–151, the three-frame neighborhoods of Bistro 72, 128, 204 and 300, New 36 and Cyberpunk 304, plus 128 and 300 in both cities. Checks cover full-frame linear RGB, 8-bit output, camera and sampling state, and 28 signal slots over a central 512 × 512 region. The crop does not supply separate forward direct-light components in HarborWard. Zero-filled channels do not demonstrate parity.

An earlier basic-material version changed a bright Cyberpunk highlight from 3.457 to 0.031 in linear blue. The same material won in both builds. Preserving the original opaque tangent basis in the pixel-integrated GGX evaluation restored that sample. The largest per-frame 8-bit RMS differences from P0 were 0.256, 0.437 and 0.548 levels for Bistro, New and Cyberpunk. Repeating P0 gave 0.245, 0.314 and 0.784. The largest New route difference exceeded that repeat. Image equality and full quality sign-off remain open. [Candidate signals](../../build/gi-4k-5ec349ec/P0-final-signals.csv) and [P0 repeat signals](../../build/gi-4k-5ec349ec/P0-ref1-signals.csv) retain per-channel RMS, peak errors and changed sample counts.

### Pacing investigation

Three additional fixed New pairs reversed the apparent direction of the mean change. The p95 concern persisted. A separate two-launch screen held the graph and micromap changes fixed. With the guard alone it measured 38.95–39.14 ms, opaque specialization alone 36.93–39.33 ms, both off 41.30–41.37 ms, and both on 35.82–36.04 ms. The slow cluster can appear without either shader change. The fixed-view issue has no established cause. In one diagnostic at frames 186–188 the CPU waited about 63 ms for completion, while translation stayed near 6.3 ms. The overlapping specular marker expanded to 31 ms. A [12-frame unaltered-clock replay](../../build/gi-4k-5ec349ec/verified-tracetail-New/summary.json) after 298 presents measured 36.03 ms median and 42.43 ms maximum and did not reproduce the worst intervals.

On the [Bistro walk](../../build/gi-4k-5ec349ec/verified-tracewalk-Bistro/summary.json), triggering after 250 presents accounts for 128 hidden frames and targets the stretch around visible frame 129. The base-clock trace measured 67.03 ms median, including 26.06 ms specular shade and 15.67 ms diffuse shade. A [separate four-frame shader profile](../../build/gi-4k-5ec349ec/verified-traceshader-Bistro/summary.json) used Blackwell GB20x sampling. The exported tables did not expose spill counts.

### Follow-up measurements

- Across [eight jitter phases](../../build/gi-4k-5ec349ec/phase8.csv), the held Bistro view issued 5.36–5.58 million reverse tests and 5.50–5.68 million reconnections. Between 3.37 and 3.48 million pixels performed all three visibility queries. The start of the walk reached 3.48–3.60 million. The probe separated primary and layer queries and counted all 8,294,400 pixel addresses for both lobes in each phase.
- [Geometry fingerprints](../../build/gi-4k-5ec349ec/geometries.csv) found 1,252 distinct ordered position streams among 1,296 Bistro BLAS candidates. At most 88,116 of 8,496,303 indexed corners matched the same position, part lengths, opacity flags and fixture class beyond the first occurrence. Material mappings, transforms and deformation can rule out additional sharing. No geometry IDs or refit rules changed.
- Reordering specular workgroups in 16-group-wide strips preserved pixel-derived sample coordinates. The diagnostic means were 47.15, 35.99 and 40.27 ms. The screen gave no consistent gain, so it was removed.
- Additional work remains on fixed-view New tails, shader spills, alpha traversal, compact-source integration, static BLAS compaction costs, material record traffic and the longer motion and projection coverage of independent denoiser rejection. Full-resolution 30 and 60 FPS require substantially less work in the specular and diffuse paths. Keep the visibility terms, sampling weights, temporal history limits and ray budgets intact.



## Provenance and reproduction

ZenEngine `5ec349ecd8999ac89f8f90f1dbbdb62b271b6f72`, ZenRender `6d0ab11`, ZenRHI `eecf64b`, ZenTest `bf0f464`. [P0](../../build/gi-4k-5ec349ec/P0.json) and [candidate](../../build/gi-4k-5ec349ec/final.json) record all submodules, patches, settings, 328 SPIR-V files, scenes, model references, environments and motion inputs. Relinking changed executable hashes. Shader sets and tracked source changes were checked on every switch.

| Build | ZenApp SHA-256 |
| --- | ---: |
| P0 | `e0819995cf0b77e8c01de82c039e508ca0eb4e82103bdbf0d294f656ab42f70c` |
| final | `47fbd56ea3bcaa7a4878a7cb0ca2911c0f530d79fd3909e891205a8523f66649` |
| ref1 | `420c95f1067232c72bfbbc30119377b5d71e644a26b54831daa326434a08c6be` |
| test1 | `8595eb61536430564e74f27f346ad374f74f1b1cf30e2ee6d6a50e03d73ed6a8` |
| ref2 | `cf0b0af48a60db9c67c737aba41516edc49ace33952700aa80e264c2e06ce77a` |
| test3 | `d9911a6070e310f36fac42577ea59986d74af02f11c4f7894c3610a95de71268` |
| test4 | `af6a72b2380336bbcf901ba5c5bd405300fc95a1534876f0f2cd662f7f9fb8ed` |
| ref4 | `1ea38883c6ee23f917376b48c1452f3c4d8d4f0cf2860360cf8fad3db22a7481` |
| test5 | `a4e54fe2de1cf196ee5622a367017d5280cfa331bdd6ffcaff17b1ada069e2bf` |
| ref6 | `b50a6057d259e843b04aeba35e7dad30f35b934f1e6b4c80db2bdc9b6b61f029` |
| retained | `f4d8fc077447030ad55b9465b9e743e8b680369cda38203a55ce34b14675e789` |
| verified | `f4d8fc077447030ad55b9465b9e743e8b680369cda38203a55ce34b14675e789` |

Only `build/x64-windows-msvc-release/bin/ZenApp.exe` was used for application timing. The test runner and the editor tests were separate correctness checks. Replay `application-command.json` from the engine root with new output paths. Preserve the sibling Bistro and HarborWard inputs. The paired timing environment is stored in each run’s `timing.json`. The layer is process-local and unregistered. The [raw measurement directory](../../build/gi-4k-5ec349ec/) is local build output, excluded from Git.
