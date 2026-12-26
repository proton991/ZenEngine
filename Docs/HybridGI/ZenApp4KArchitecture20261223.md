# Native 4K GI architecture budget

23 December 2026 · ZenApp Release · Vulkan hardware RT · GeForce RTX 5080

## Decision

Keep the validated reflection strips and independent primary estimators. **Both native 4K30 and 4K60 remain open on all six workloads.** Fixed Bistro needs 11.24 ms less at the mean and 12.60 ms less at p95 to pass 30 FPS.

Sharing a segment and a light connection saved 6.64 ms in the Bistro GPU trace, but grazing specular energy dropped 5.6–6.3% across fixed, moving and light-change samples. Preserving the marginal reflection proposal reduced that discrepancy and saved only 2.00 ms, with mixed ordinary frame results. Neither prototype ships. The next architecture worth screening is deliberately populated diffuse lighting that can replace both hit shading and temporal visibility work while retaining independent directional reflections. The [paired measurements](#end-to-end-decision) and [coverage study](#3-deliberately-populate-a-directional-field-for-compatible-receivers) explain the limits.

## What has to change

The [retained renderer](ZenApp4KReflections20261223.md) runs one trial per eligible lobe at native 3840 × 2160. These are medians of three run means and of three per-run percentiles from the [18 retained samples](../../build/gi-4k-5ec349ec/pin-pairs.csv). Intervals are consecutive present entries with profiling off, fixed step, TAA, threaded RHI, async compute off, fullscreen, VSync off. Fixed scores use 200 intervals after warmup and lead-in. Routes use their original full paths. The two gaps in each column give the time to remove from the mean and p95 respectively, in ms. A faster average alone cannot pass.

| Workload | Mean (range) | p95 (range) | p99 | Gap to 30 | Gap to 60 |
|---|---:|---:|---:|---:|---:|
| Bistro fixed | 44.57 (44.53–45.00) | 45.94 (45.85–46.52) | 52.96 | 11.24 / 12.60 | 27.90 / 29.27 |
| Bistro moving | 39.00 (38.71–41.24) | 46.58 (46.31–55.00) | 48.09 | 5.66 / 13.24 | 22.33 / 29.91 |
| Harbor Ward New fixed | 37.85 (37.49–37.88) | 52.57 (50.41–52.66) | 70.13 | 4.51 / 19.23 | 21.18 / 35.90 |
| New moving | 33.90 (33.00–33.94) | 36.63 (36.29–36.80) | 42.29 | 0.56 / 3.30 | 17.23 / 19.97 |
| Harbor Ward Cyberpunk fixed | 38.85 (38.75–39.48) | 40.76 (40.42–41.09) | 41.14 | 5.52 / 7.42 | 22.18 / 24.09 |
| Cyberpunk moving | 39.25 (38.20–39.26) | 41.70 (41.14–41.89) | 42.93 | 5.91 / 8.37 | 22.58 / 25.04 |

The fixed New tail is especially expensive. A change saving 5 ms uniformly could cover its average and still miss p95 by more than 14 ms. [CPU and memory diagnostics](../../build/gi-4k-5ec349ec/reflection-rdg.csv) separately report fixed recording / translation / completion wait of 12.40 / 0.87 / 24.27 ms for Bistro, 9.13 / 7.29 / 12.33 for New and 7.20 / 6.12 / 19.57 for Cyberpunk. CPU and GPU activity overlap. Charging the waits again as recoverable CPU time would double count work. Peak device-local allocations are 13.53 / 8.65 / 8.57 GiB, with minimum free budgets around 2.41 / 7.67 / 7.81 GiB in these fixed samples.

## GPU work and limits

The [budget](../../build/gi-4k-5ec349ec/arch-budget.csv) and [72 individual frames](../../build/gi-4k-5ec349ec/arch-frames.csv) use separate Nsight Graphics base-clock captures of the retained shader set. Each row is the median of 12 frames at a fixed view or a short route window. For each frame all strips and marker occurrences in a category are added first. Independent medians need not sum. The signed median difference between the frame and the sum of all marked ranges is 0.10–0.11 ms. The ranges can overlap or contain waits. A route window cannot explain all route tails.

| Workload | Frame ms | Diffuse / spec trace | Diffuse / spec shade | Last reflection | Scratch, prepare, resolve | REBLUR | Other | Frame DRAM GB |
|---|---:|---:|---:|---:|---:|---:|---:|---:|
| Bistro fixed | 55.09 | 4.84 / 4.75 | 13.90 / 10.31 | 2.08 | 2.67 | 6.70 | 9.25 | 14.66 |
| Bistro moving | 54.89 | 4.79 / 4.94 | 14.34 / 10.19 | 2.55 | 2.62 | 6.65 | 8.72 | 14.79 |
| New fixed | 41.21 | 1.53 / 1.55 | 7.27 / 7.19 | 2.87 | 2.73 | 6.14 | 11.47 | 12.49 |
| New moving | 39.28 | 1.54 / 1.55 | 5.61 / 6.95 | 2.86 | 2.74 | 5.66 | 11.73 | 12.07 |
| Cyberpunk fixed | 49.14 | 1.58 / 1.54 | 11.83 / 8.72 | 5.52 | 2.34 | 6.58 | 11.83 | 13.93 |
| Cyberpunk moving | 44.38 | 1.57 / 1.56 | 7.87 / 7.88 | 5.35 | 2.21 | 5.87 | 11.62 | 13.41 |

Other work includes raster and receiver coverage (2.39–3.96 ms), source extraction and preparation (0.98–2.68), receiver visibility (1.39–1.78), opaque forward or scene lighting (0.54–5.01), output including TAA (0.94–1.25), setup, background and the separate cache update/resolve markers. Cache read cost remains inside hit shading. Short marker durations alone cannot establish the marginal cost of the cache. The city forward path and terminal reflection work are both significant. Eliminating all primary trace cost in either city would save at most about 3–3.5 base-clock ms at these shares.

### Work counts per frame, millions

These [lobe counters](../../build/gi-4k-5ec349ec/waveprobe-waves.csv) and [actual visibility traversals](../../build/gi-4k-5ec349ec/vischeck-means.csv) come from separate, instrumented eight-frame windows after 128 hidden frames. Primary counts use finite and miss records, excluding invalid and below-surface trials. They proxy submitted rays and do not establish that every interval entered the hardware. Queued reflection work includes terminal misses. The last column adds primary slots, terminal work and the three visibility columns. It excludes receiver visibility, cache producers and unrelated rendering.

| Workload | Primary slots | Finite diffuse / spec hits | Queued / finite last | Light | Reconnect | Reverse | Approx. sum |
|---|---:|---:|---:|---:|---:|---:|---:|
| Bistro fixed | 13.73 | 6.36 / 5.74 | 1.07 / 0.95 | 10.38 | 5.57 | 5.47 | 36.21 |
| Bistro moving | 13.94 | 6.53 / 5.79 | 1.16 / 1.04 | 10.57 | 5.74 | 5.63 | 37.05 |
| New fixed | 14.44 | 5.63 / 5.32 | 3.04 / 2.36 | 9.82 | 6.29 | 5.38 | 38.96 |
| New moving | 14.44 | 5.63 / 5.32 | 3.04 / 2.36 | 9.82 | 0.79 | 0.67 | 28.76 |
| Cyberpunk fixed | 15.41 | 6.11 / 6.45 | 5.39 / 4.47 | 12.98 | 6.49 | 5.68 | 45.96 |
| Cyberpunk moving | 15.43 | 6.11 / 6.46 | 5.41 / 4.48 | 13.00 | 0.81 | 0.71 | 35.36 |

Camera and scene paths can change history validity. The early city moving samples have much less temporal work. Extrapolating those rates to all frames would understate costs. A query count is not a duration. The [reverse visibility test](ZenApp4KReverse20261223.md) eliminated 2.74 million queries a frame and lost time in ordinary runs.

### Estimated leverage

For [planning only](../../build/gi-4k-5ec349ec/arch-scenarios.csv), scale a category's base-clock median by the ordinary median mean divided by the trace median. Each column estimates how much ordinary time that entire category represents under proportional scaling. Costs and clocks vary by pass. This does not predict actual millisecond savings, particularly for moving paths. The last two columns subtract all work outside tracing and shading from the target. Negative entries mean changing transport alone is insufficient under this model.

| Workload | Hit work | Primary traces | Reconstruction | Other | Transport left at 30 | At 60 |
|---|---:|---:|---:|---:|---:|---:|
| Bistro fixed | 21.42 | 7.95 | 7.59 | 7.48 | 18.13 | 1.46 |
| Bistro moving | 19.35 | 7.00 | 6.59 | 6.20 | 20.68 | 4.01 |
| New fixed | 16.16 | 3.25 | 8.05 | 10.53 | 14.90 | −1.77 |
| New moving | 13.47 | 2.87 | 7.25 | 10.12 | 15.78 | −0.89 |
| Cyberpunk fixed | 20.03 | 2.47 | 7.23 | 9.35 | 16.98 | 0.31 |
| Cyberpunk moving | 18.60 | 2.78 | 7.16 | 10.27 | 15.46 | −1.20 |

Fixed Bistro would need to remove about 38% of the combined trace and shading budget for 30 FPS at the mean. Keeping all other work intact would leave only about 5% of that budget for 60 FPS. Even a hypothetical 25% reduction of all preparation, filtering and reconstruction buys roughly 1.65–2.01 ms at ordinary-clock shares. A similar cut to raster, source, visibility, output and opaque work together buys 1.55–2.63 ms. These examples set the scale of additional work required. They are neither measured gains nor independently additive guarantees.

## What can the two lobes share?

The [paired record probe](../../build/gi-4k-5ec349ec/archjoint-events.csv) read both original hit images in diffuse shading and left both output estimators intact. It stripped guide bits and compared instance, geometry, primitive and the packed 16-bit barycentrics. For a spatial estimate it reconstructed the two geometric normals facing the receiver, then compared unjittered incident-cache keys. Keys can collide. Even equal packed barycentrics cannot prove direction, visibility or optical state equivalence. Eight samples per view after warmup give these frame means.

| Pair condition | Fixed | Moving |
|---|---:|---:|
| Both eligible, including zero trials | 7,337,856 | 7,493,467 |
| Both miss | 148,407 | 146,081 |
| Both finite | 4,671,666 | 4,837,058 |
| Same material | 861,077 | 868,123 |
| Same instance | 751,489 | 750,001 |
| Same primitive | 207,454 | 218,822 |
| Same incident key and material | 246,481 | 261,499 |
| Same primitive and quantized point | 7.4 | 8.3 |

A join on original records would need to read up to 133 MB of additional hit data per frame to find about seven fixed coincidences. Only 4.44% of finite pairs even hit the same primitive. A second computation of the receiver's position or normal is much cheaper to share, but the two full-rate trace markers together consume about 0.97 GB of DRAM traffic on fixed Bistro, including traversal and distinct results. A new 16-byte per-pixel receiver record would occupy 126.6 MiB and move 398 MB per frame for a write and two reads before cache effects. The measured aggregate frame rate of about 266 GB/s puts that traffic in the same order as 1.5 ms. That ratio is a scale check, not a prediction of incremental latency.

[PerPixelGIFeature.cpp](../../ZenRender/Source/Features/GI/PerPixelGIFeature.cpp) already uses joint REBLUR when the guides agree. Bistro shares the normal, preparation, and diffuse/specular filter dispatches. In [ResolveEdge](../../ZenRender/Shaders/GI/per_pixel_reblur.glsl) the identity, footprint, depth-plane and geometric tests are shared. The specular component also weights roughness and alignment. Distinct coat normals can require split denoisers. A fresh fixed Bistro control spent 0.78 ms preparing and 1.75 resolving, moving 568 and 524 MB. Even removing both passes completely falls far short. An additional RGBA16F write/read costs 133 MB of logical traffic and 63.3 MiB of storage. A 32-byte directional basis costs 531 MB for the same round trip. Additional full-screen intermediates would spend much of the possible saving before scheduling or filtering.

## Controlled fixed Bistro screens

[Ordinary present intervals](../../build/gi-4k-5ec349ec/arch-presents.csv) are separate from [12-frame Nsight captures](../../build/gi-4k-5ec349ec/arch-nsight.csv) at about 2293 MHz and separate [application GPU timestamps](../../build/gi-4k-5ec349ec/arch-timestamps.csv). Profiling, counters and image capture were off for ordinary intervals. Each trial used the original Street setup. Framebuffer, render and GI extents were all verified at 3840 × 2160. No scaling or generated frames. Interleaved commands and waits make the long application timestamp ranges unsuitable to sum as pass execution times.

| Build | Mean / p95 / p99 ms | GPU median / p95 ms | Spec trace / first / last | Diffuse trace / shade | GB per frame |
|---|---:|---:|---:|---:|---:|
| Initial restored control | 47.98 / 61.51 / 90.17 | — | — | — | — |
| Free local lighting diagnostic | 43.16 / 50.71 / 52.13 | 51.13 / 51.77 | 4.85 / 8.78 / 1.87 | 4.84 / 11.73 | 13.58 |
| Free broad reflection diagnostic | 35.01 / 45.56 / 52.81 | 39.78 / 40.99 | 0.59 / 1.39 / 0.29 | 5.20 / 13.85 | 10.16 |
| Restored control | 49.35 / 63.54 / 88.67 | 55.51 / 55.89 | 4.50 / 10.50 / 2.22 | 4.84 / 13.90 | 14.73 |
| Shared segment | 41.67 / 49.19 / 50.78 | 48.88 / 49.18 | 0.70 / 7.53 / 2.55 | 5.34 / 14.24 | 13.27 |
| Shared segment repeat | 41.68 / 50.18 / 51.45 | — | — | — | — |

The ordinary controls had much longer tail intervals than the retained repeats. The fresh fixed GPU median was within 0.43 ms of the retained trace. Report the paired timings as observed and avoid extrapolating the larger ordinary deltas to the original baseline. The two diagnostic rows have missing lighting. They change the inputs to subsequent work, including temporal history and filters. They indicate leverage, with no claim of strict bounds, usable images or milestone progress.

## Structural alternatives

### 1. Populate reusable material-independent incident lighting

The read-only references use different units. In [RTXGI v2.9.0](RTXGIBistro20261223.md), the local SharcIndirectDiffuse.hlsli query uses CanQuerySharc and SharcGetCachedRadiance to terminate a path. TraceSharcIndirectDiffuseUpdateRays seeds sparse GBuffer roots and propagates local radiance and misses through segment throughputs. SharcResolveEntry accumulates and ages the estimates. Its demodulation and footprint rules are tied to that path tracer. The Bistro sample omits Zen's second full-rate indirect lobe and matching denoising workload.

In UE5 main at 821fa3e7, under Engine/Shaders/Private/Lumen, LumenSceneDirectLighting.usf builds the final lighting atlas with CombineFinalLighting. SurfaceCache/LumenSurfaceCacheSampling.ush samples cards using depth and footprint weights in SampleLumenCard. EvaluateRayHitFromSurfaceCache follows SampleLumenMeshCards through EvaluateRayHitFromCardSampleAccumulator. In LumenScreenProbeGather.usf, InterpolateScreenProbeIrradiance and the rough-specular integration path can use directional probe samples weighted by the material BSDF, with a roughness-dependent blend. The four samples in the inspected permutation are probe texture lookups. These are design references only.

Zen's [four-way incident cache](../../ZenRender/Shaders/GI/diffuse_cache.glsl) stores finite incident diffuse irradiance divided by π. Direct light, residual and compact sky, emission and material response still belong to the actual hit. The [earlier outgoing cache](ZenApp4KOutgoing20261223.md) achieved just 13.6 thousand fixed terminations from 2.65 million eligible hits. A deliberately populated alternative would allocate stable surface patches by projected demand from both previous hit streams and visible receivers. Populate demodulated Lambert irradiance with independent shadowed direct, sky and finite indirect terms. Retain emission and view-dependent punctual and glossy residuals at query. Resolve bounded samples before use with a scene and light epoch, front-side identity, plane, normal, footprint, confidence and depth support. Reject boundaries, stale or unstable entries, newly visible surfaces, transmission and mirrors. Fill and maintenance costs must count.

Before building that producer, the first diagnostic gave broad, hard opaque, non-glossy hits free local light selection and visibility while leaving the incident lookup, material, emission and directional work in place. This omits lighting and changes reservoir contents. Even this optimistic change saved only 4.38 ms of GPU time, about 3.5 ms at the fixed Bistro planning scale. Local traffic increased in the first reflection stage. At 50% effective coverage a linear model allows just 2.19 base-clock ms to break even on population, resolution and extra queries. Partial waves can do worse. This argues against another key change or building a full atlas solely to accelerate this subset.

### 2. Share a segment and its light connection

The previous shared-intersection screen retained two separate hit evaluations. The new isolated [prototype source](../../build/gi-4k-5ec349ec/screen-source/archpair/manifest.json) also shares lighting. The diffuse pass goes first. For full-rate binary, REBLUR, temporal sampling with reflections enabled, eligible nonmetallic, isotropic, uncoated receivers of roughness at least 0.5 draw one real direction for both lobes. Each still supplies a full-resolution sample. This changes the proposal and correlation between lobes. The diagnostic that entirely removed this receiver class saved 15.73 GPU ms. Recovering even one third of that would be material to the frame budget.

* Diffuse retains its mixture PDF and cosine response. The reflection uses the GGX response for the same direction divided by the actual mixture PDF, with Fresnel and split-sum demodulation applied once. The common proposal covers the positive shading and geometric hemisphere. Directional receiver lobes outside the class use their original proposal. A miss retains the residual sky and sky distance. Rejected directions remain zero trials. There is no untraced lobe passed off as a miss.
* At a finite hit, repeat the specular path's discrete BSDF choice using its own seed. Only a supported opaque Lambert outcome can use the diffuse pass's fresh demodulated light draw with its selection PDF and actual visibility. Apply the energy-limited Lambert reflectance divided by its discrete probability and add emission once. This consumes the fresh connection before temporal resampling. The reflection never inherits a shifted diffuse reservoir. No probability factor scales a hit distance.
* Other outcomes forward the recorded intersection to the original reflection shader at the sampled direction, retaining glossy selection and continuation. The cache updater can still replay the diffuse record. A tagged packed radiance and distance or an unresolved hit fits the existing RGBA32UI reflection record. The tracing pass preserves completed records and fills independent rays. The original bounded strips and joint or separate REBLUR work stay in place. This imposes a diffuse-to-specular dependency and moves a write into the diffuse pass. No additional full-resolution image or dispatch was introduced.

#### Savings and losses

[Separate counters](../../build/gi-4k-5ec349ec/archcounts-events.csv) count the actual binary shadow query initializations after interval clipping, including both temporal directions. The original and shared fixed samples saw 7.22 million diffuse primary slots. Independent reflection slots fell from 6.505 to 0.454 million. Of 7.333 million shared trials, 5.050 million were completed in diffuse shading and 2.168 million forwarded finite hits. The balance consists of below-surface trials. Visibility queries fell from 21.413 to 18.832 million. Queued rays **rose** from 1.071 to 1.267 million. On the walk, 5.150 million samples completed early, visibility fell from approximately 21.94 to 19.31 million and queued work rose from 1.163 to 1.358 million. These are short windows, separate from timed runs.

In Bistro the prototype saved 6.64 ms per GPU frame, about 42% of the idealized free-reflection reduction. Diffuse shading grew by 0.34 ms and its traffic rose by 153 MB. Reflection tracing saved 3.80 ms. First reflection shading saved 2.97 ms and 1.27 GB despite dropping to 24.0% active lanes from 48.7%. The remaining scattered calls were expensive. Terminal work cost another 0.33 ms. The new dependency also shifted the apparent timing of cache updates. The three shading stages showed zero median local-memory sectors in both traces. The separate compiler reports for [control](../../build/gi-4k-5ec349ec/visbase-compiler-Bistro/launch.log) and [prototype](../../build/gi-4k-5ec349ec/archpair-compiler-Bistro/launch.log) show diffuse / first / terminal register counts 118 / 128 / 122 and 122 / 128 / 122. The anomalous driver local-memory size values are unsuitable as byte counts. Peak Bistro device-local allocation stayed at 13.53 GiB.

Fresh fixed city captures of the same source and shaders saw New move from 41.21 to 38.86 ms GPU and Cyberpunk from 49.14 to 46.50 ms. New first reflection shading went from 7.19 to 5.64 ms and terminal stayed about 2.86 ms. Cyberpunk first shading went from 8.72 to 7.63 ms and terminal stayed at 5.52 ms. The first ordinary city means / p95 were 37.29 / 40.99 and 39.25 / 48.79. The [REBLUR PG04 comparison](../../build/gi-4k-5ec349ec/arch-oracle.csv) had the same seven failing checks and failing metric names out of 15. The original studio tile at roughness 0.08 remained outside its 0.12 limit, with error 0.19800 → 0.19816.

#### Why the first estimator fails

[Matched full-frame linear RGB](../../build/gi-4k-5ec349ec/archpair-linear.csv) over frames 101–108 changed by +0.102% in mean energy and +0.021% in temporal variance. The maximum moving full-frame RMS difference was 0.000283. The [512 × 512 crop](../../build/gi-4k-5ec349ec/archpair-crop.csv) showed +0.742% mean specular and [0.30% more temporal variance](../../build/gi-4k-5ec349ec/archpair-temporal.csv) in the fixed view, +0.311% specular on the route and +0.150% over 198,430 receiver samples with failed reprojection or geometry checks. The light turned off at 65 and on at 89. The direct crop matched throughout, and the largest toggle full-frame RMS difference was 0.000725. These checks can hide offsetting errors.

The [angle split](../../build/gi-4k-5ec349ec/archpair-angular.csv) uses the inverse projection-view camera center verified against the original fixed setup, GBuffer shading normals, roughness and a zero metallic channel. The crop does not expose every eligibility flag. It includes nearby filter effects and is a receiver comparison, not a record of individual shared draws. The values below are signed changes in aggregate material-weighted specular energy relative to the matched baseline within roughness [0.65, 0.80).

| View | 0 < N·V ≤ 0.2 | 0.2 < N·V ≤ 0.5 | N·V > 0.5 |
|---|---:|---:|---:|
| Fixed | −6.31% | −0.58% | +2.53% |
| Moving | −5.61% | −0.03% | +2.41% |
| Light toggle | −5.91% | −1.54% | +1.13% |

The fixed grazing bin has 175,844 pixel samples, the moving bin 186,507 and the light sequence 197,398. The direction-dependent shift repeats. An unbiased raw weight under ideal sampling does not imply equal energy after nonlinear reconstruction. A diffuse proposal has poor support in practice for some grazing highlights. The original broad trial could also forward a different distance guide for back-facing shading normals. Neither a raw-estimator proof nor an isolated causal attribution to the denoiser follows from this data.

The first prototype could apply the secondary specular albedo calculation to a surface with zero RGB F0. The original code skips that calculation there. A [separate guarded build](../../build/gi-4k-5ec349ec/archsafe.json) required positive F0 for the fast path and repeated the fixed comparison. It [still lost 6.31% at grazing](../../build/gi-4k-5ec349ec/archsafe-angular.csv). Reject this allocation even where the GPU benefit is large. No full oracle run was warranted for it.

#### Preserve the two proposal distributions

The [second experiment](../../build/gi-4k-5ec349ec/screen-source/archcouple/manifest.json) uses an independence Metropolis step. Let x be the unchanged diffuse draw with density p and y the original GGX, cosine, guide and sky mixture with density q. Accept x for the reflection with probability min(1, p(y)q(x) / (p(x)q(y))). Otherwise trace y. The transferred mass min(p(x)q(y), p(y)q(x)) is symmetric, so the reflection retains marginal q for independent draws with consistent densities. This is a single bounded test. It needs neither rejection loops nor an untraced-lobe guide. Invalid directions stay in their own estimators. Use the GGX response over q even for accepted x.

The two original pixel sequences use the same digital step with different shifts. The experiment used the engine's rotated R2 sequence for y on eligible pixels and a separate hashed acceptance variate. This changes correlation and sequence order. The continuous-distribution argument does not guarantee finite-frame equivalence. The diffuse shader evaluates both mixture densities and publishes a tagged hit or completed contribution for accepted samples. Otherwise reflection tracing reads the tag and generates y. A replay bit shares the stored guide byte with the 48 possible guide indices.

The [fixed angle test](../../build/gi-4k-5ec349ec/archcouple-angular.csv) improved to −0.60%, −0.47% and −0.24% for the same bins. GPU median / p95 was 53.51 / 54.37 ms. The 2.00 ms median saving against the fresh control is only 3.6% of the frame. Diffuse shading rose to 16.23 ms, specular tracing cost 2.81 ms and first reflection shading cost 8.33 ms at 25.36% active lanes. Its median local-memory sector count went from zero to about 30 million. Total frame traffic was 13.77 GB. The normal fixed runs averaged 45.11 and 45.12 ms. Their p95 values were 53.25 and 53.99 ms. The route measured 39.36 / 52.08 ms. Those results are slower than the retained three-run medians, but contemporaneous controls are needed to judge repeatability.

### 3. Deliberately populate a directional field for compatible receivers

A [spatial support test](../../build/gi-4k-5ec349ec/arch-footprints.csv) uses only retained 512 × 512 capture buffers, 8 fixed / 9 moving Bistro frames and 4 fixed / 5 moving frames per city. Each fully populated block must agree with a center receiver on nonzero identity, both plane tests using the engine's distance-scaled tolerance, shading normal and geometric normal (dot at least 0.9) and have a diffuse component. The narrower mask also requires positive prior projection W, zero metal, roughness at least 0.5 and roughness range no more than 0.1. The last two roughness constraints are screening assumptions. W alone cannot prove temporal validity. Surface IDs, material data and plane proximity cannot prove common visibility. These percentages of all crop pixels are coverage estimates only.

| View | Geometry and normals, 4×4 | Broad, 2×2 | Broad, 4×4 | Broad, 8×8 |
|---|---:|---:|---:|---:|
| Bistro fixed | 37.41% | 60.73% | 37.15% | 18.42% |
| Bistro moving | 48.72% | 61.89% | 44.03% | 29.34% |
| New fixed | 44.41% | 47.04% | 16.20% | 2.45% |
| New moving | 45.87% | 47.39% | 16.55% | 2.69% |
| Cyberpunk fixed | 63.57% | 10.65% | 2.54% | 0.20% |
| Cyberpunk moving | 67.37% | 9.25% | 2.73% | 0.31% |

A fixed 4×4 block layout tied to broad dielectrics would miss most of the city work. Even replacing the central Bistro crop's broad 4×4 blocks by their exact block mean changes filtered demodulated bounce by 1.89% in relative L2 norm. The corresponding city capture signal was zero and cannot support a lighting error comparison. No images were changed or used as a substitute for native rendering.

### Next architectural decision

Investigate a surface-aligned directional representation **for the diffuse transport itself**, with independent GGX transport at grazing angles and for directional materials. This would replace both the per-receiver diffuse hit lighting and its two temporal visibility tests wherever a valid estimate is available. It is a different target from terminating only the local-light step of an already traced ray. In particular, the 4×4 geometry-only column suggests potential even where the broad-material column is small. The representation would need geometry-driven population across both hit streams, light and geometry invalidation, confidence, footprint filtering and a directional residual at the original receiver. No reuse across a thin wall, changed light, failed visibility, unsupported material or disocclusion. Keep native per-pixel material response, guide ownership and histories. No upsampling of a lower-resolution image.

Start with full-frame support and visibility disagreement counters before allocating an atlas. At the original six-view shares, replacing half the entire diffuse trace and shade path for free would give a planning allowance of 7.64 / 6.82 ms in Bistro, 4.20 / 3.19 in New and 5.39 / 4.18 in Cyberpunk fixed / moving. Real population and residual work have to fit within substantially less. Compare against the retained raw and filtered estimates by view angle. A joint low-frequency representation by itself cannot justify dropping a separate specular estimator, or eliminating material-specific guide history. Getting to 60 also requires reducing the remaining filters and city forward work.

## End-to-end decision

The [application comparisons](../../build/gi-4k-5ec349ec/arch-paired.csv) use the **first** post-restore control for each row, with canonical arguments identical except for setup copy locations. [All runs](../../build/gi-4k-5ec349ec/archsummary-runs.csv) include the reverse-order repeats, board-wide peak, median graphics clock above 90% GPU utilization and present trace identities. The earlier fixed matrix and the new controls differ materially in their tails. Entries below are mean / p95 in ms. The guarded common-direction build used the extra F0 check. The exchange build includes that guard. Only the guarded build completed all six views. No result in this table changes the retained renderer.

| Workload | Restored | Guarded common direction | Distribution exchange |
|---|---:|---:|---:|
| Bistro fixed | 46.76 / 53.01 | 41.74 / 49.42 | 45.11 / 53.25 |
| Bistro moving | 41.31 / 56.25 | 37.00 / 48.18 | 39.36 / 52.08 |
| New fixed | 37.11 / 42.12 | 36.13 / 41.01 | 37.33 / 40.97 |
| New moving | 35.53 / 41.41 | 36.11 / 41.70 | — |
| Cyberpunk fixed | 42.13 / 59.44 | 39.35 / 47.94 | 40.25 / 50.02 |
| Cyberpunk moving | 39.52 / 45.00 | 39.53 / 48.11 | — |

The reverse-order fixed repeats were 48.00 / 53.90 for Bistro, 36.52 / 42.91 for New and 42.24 / 57.33 for Cyberpunk. Exchange beat both fresh fixed controls on Bistro and Cyberpunk mean time but trailed both in New. New thus disagrees with the historical mean comparison. Across these trials median busy graphics clocks were near 3 GHz. Process peak allocations were identical across variants in each scene. A single Cyberpunk control board sample reached 10,478 MiB during startup. That includes allocations outside ZenApp. The application reported the same 8.57 GiB device-local peak.

Guarded common sampling lost time on both city routes and changed angular energy. Exchange reduced the angular difference but its fixed New mean regressed by 0.22 ms against the first restored control, and fixed Bistro p95 regressed by 0.24 and 0.97 ms. Do not infer a repeatable improvement from a single faster trace. Stop here before adding city routes, moving Nsight captures or full visual and PR suites for the discarded exchange path. The existing [quality failures](ZenApp4KReflections20261223.md) remain open. No oracle limits changed.

## Reproduction and restoration

Run [compare_specular_gi.py](../../Tools/compare_specular_gi.py) as described in [GICapture](GICapture.md) to reproduce the angle comparison. The reference is irrref-fixedimage-Bistro and the first test is archpair-fixedimage-Bistro in the [measurement directory](../../build/gi-4k-5ec349ec/). The [runner unit test](../../build/gi-4k-5ec349ec/arch-runner-unit.log) passed, including opposite shifts with equal total energy and rejection of a changed receiver. The tool also reproduced the route, toggle, F0 guard and exchange results. Each image directory has frame metadata and a control manifest with raw payload hashes. Replaying captures requires the original sibling scene packages. The crop and angle tests supplement the official visual checks.

The [evidence archive](../../build/gi-4k-5ec349ec/architecture-evidence.zip) includes commands, input and shader hashes, present samples, exported metrics, prototype source snapshots and a SHA-256 manifest. The earlier matrix and six source traces are preserved with the [reflection](ZenApp4KReflections20261223.md) and [visibility](ZenApp4KVisibility20261223.md) evidence. Raw trace binaries and image buffers remain separate. The [trace identity ledger](../../build/gi-4k-5ec349ec/architecture-evidence-trace-sha.csv) covers the additional GPU traces. All GPU measurements used the in-place Release ZenApp. Only Tools/profile_hybrid_gi.py launched Nsight captures.

[Restoration](../../build/gi-4k-5ec349ec/archreturn.json) compared all 337 shader hashes, engine configuration, submodule deltas and the pinned source bytes after rebuilding all Release targets. The rebuilt ZenApp SHA-256 is 34aa25651e8227449d71a2b225b257dd771bb3b20b8f4f34b7b54b43b505b4a7. Required Vulkan validation passed the Bistro smoke sequence. Only the offline capture analysis, its regression test and documents were added after the rendering trials. No change to the accepted renderer, UE5, RTXGI or scene assets was retained.