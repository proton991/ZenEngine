# Independent diffuse field and compact fallback at native 4K

**Reject the prototype.** Replacing receiver work with a separate producer reduced the median Bistro GPU frame by 0.72 ms in a short screen. The ordinary run lost to the second control, filtered variance rose and a thin partition leaked light. The [restored renderer](../../build/gi-4k-5ec349ec/atlasreturn.json) measured **44.81 ms mean, 50.87 ms p95, 22.32 FPS**. It missed every measured deadline. P95 still needs 17.53 ms for 30 FPS and 34.20 ms for 60. The [six-view gates](ZenApp4KArchitecture20261223.md) and [earlier visual failures](ZenApp4KReflections20261223.md) remain open.

## Decision and scope

The previous [paired receiver experiment](ZenApp4KField20261223.md) still ran the full grid. This experiment scheduled an independent producer, then generated indirect ray and compute work for uncovered receivers. A second diagnosis counted unresolved alpha tests in the actual primary any-hit shaders. Of 13.728 million diffuse and specular rays per held frame, 560,380 reached any-hit, 59,889 did so at least twice, 176 at least four times and none eight times. The corresponding [moving counts](../../build/gi-4k-5ec349ec/travelprobe-events.csv) were 584,093, 66,423, 156 and zero on 13.944 million rays. The small population with repeated tests gave little reason to pursue alpha shader changes. Counts cannot establish a cycle fraction.

Read-only references included RTXGI v2.9.0's `CanQuerySharc` and `TraceSharcIndirectDiffuseUpdateRays` in `Samples/IndirectDiffuse/Shaders/SharcIndirectDiffuse.hlsli`, and `SharcUpdateHit` and `SharcResolveEntry` in `Libraries/Sharc/include/SharcCommon.h`. They separate population from use and gate reuse by segment footprint. In UE5 5.9.0, `Engine/Shaders/Private/Lumen/SurfaceCache/LumenSurfaceCacheSampling.ush` filters card samples by depth in `SampleLumenCard` and consumes accumulated samples in `EvaluateRayHitFromSurfaceCache`. `LumenScreenProbeGather.usf` uses tangent-plane weights and directional probe interpolation. See [checkout revisions](ZenApp4KCoherence20261223.md) and the [Bistro workload comparison](RTXGIBistro20261223.md). None guarantees visibility across a ZenEngine pixel footprint.

ZenEngine retained the [world-space finite irradiance cache](../../ZenRender/Shaders/GI/diffuse_cache.glsl), its native seed records, full-rate specular path, compact environment sources, receiver material evaluation, REBLUR and TAA. The [producer](../../build/gi-4k-5ec349ec/atlasupdate.py) scheduled one rotating anchor per 4×4 region in the binary visibility configuration. It drew a guided segment and reused the ordinary hit path for direct lighting, visibility, emission and cached continuation. It tracked finite transport and residual sky separately before the receiver material response, plus a luminance-weighted first directional moment, second moment, hit distance, minimum segment, position, packed normals, surface, material and age. The two 80-byte histories at 960×540 consumed 79.10 MiB. No lower-resolution color image was upscaled.

The [gather](../../build/gi-4k-5ec349ec/atlasc.py) ran on every native receiver. It required matching surface and material guides, normal cosines of at least 0.999 and 0.9999, plane error at most ⅛ pixel width, distance within six pixel widths, valid prior receiver, a compatible lighting epoch, four compatible updates, a variance check and at least eight pixel widths to the closest sampled endpoint. Anchor identity, nonopaque hits, transmission, short paths and changed lighting could invalidate history. Cache seeds always used the native path. The gather projected the directional moment onto the receiver normal. It reserved a compact job list by workgroup and issued separate indirect trace and shade dispatches. The list held at most 31.64 MiB plus 32 bytes of arguments. Native fallback retained original random dimensions and temporal visibility. Field consumers cleared their finite reservoir while preserving receiver data. This changes subsequent fallback history.

This was an optimistic cost experiment. Conditioning reuse on sampled endpoint properties, reusing a distance from another position and projecting one broadband moment do not establish unbiased transport. A surface match cannot prove there is no partition. Layered, independently moving geometry and long-term history correctness were never qualified.

## Work actually displaced

[Producer and fallback counters](../../build/gi-4k-5ec349ec/atlascount-events.csv) and [original counters](../../build/gi-4k-5ec349ec/fieldprobe-events.csv) used eight jitter phases after 128 warmup frames. Moving covers the first eight measured route frames. Values are millions per frame except where indicated. Counter runs were separate from timing.

| Work | Held | Moving |
|---|---:|---:|
| Update candidates / actual rays | 0.458 / 0.451 | 0.468 / 0.462 |
| Rejected nonopaque / too short | 0.044 / 0.015 | 0.038 / 0.015 |
| Retained / fresh or reset sites | 0.184 / 0.216 | 0.188 / 0.227 |
| At least four / sixteen updates | 0.095 / 0.030 | 0.094 / 0.032 |
| Valid receivers / matching field / prior support | 7.338 / 3.035 / 2.961 | 7.493 / 3.086 / 3.016 |
| Served / compact fallback | 1.292 / 6.046 | 1.285 / 6.209 |
| Fallback wave capacity before / after compaction | 6.971 / 6.046 | 7.115 / 6.209 |
| Launched fallback lanes including padding | 6.052 | 6.218 |
| Original rays → fallback rays + producer | 7.222 → 5.942 + 0.451 | 7.395 → 6.120 + 0.462 |
| Original finite shading → fallback + producer | 6.360 → 5.176 + 0.397 | 6.526 → 5.342 + 0.408 |
| Original hit visibility → fallback + producer | 5.173 → 4.161 + 0.323 | 5.302 → 4.290 + 0.331 |
| Original temporal visibility → forward + reverse | 11.037 → 4.091 + 4.138 | 11.373 → 4.269 + 4.315 |
| Net visibility queries avoided | 3.497 | 3.470 |

Wave capacity sums device subgroup widths whenever at least one lane enters the branch. On the held grid, 93.1% of the original valid wave capacity still had fallback work before compaction. Afterward, **every active compact subgroup still contained finite shading**. The launch also padded to rows of 16,384. Zero trials below the surface were not counted as traced rays. The fallback request sums matched measured shadow-query initializations. In the producer one counter bin included both new sites and light requests. The [decoder](../../build/gi-4k-5ec349ec/atlascount.py) derives new sites from all valid sites minus retained sites, checks valid sites against both rejection counts and verifies the residual against the independent query initialization count in all 24 frames. New sites include jitter and incompatible samples, not just camera reveals. On both light changes all eligible sites lost history and no receiver consumed the field during the first three updates.

## Cost screen

Release ZenApp on the RTX 5080 with threaded Vulkan, hardware tracing, fixed step, fullscreen, no VSync, async compute off and verified 3840×2160 framebuffer, render and GI. [Ordinary presents](../../build/gi-4k-5ec349ec/atlas-presents.csv) used 200 scored intervals after warmup with no application profiling. [Nsight](../../build/gi-4k-5ec349ec/atlas-nsight.csv) used separate 12-frame base-clock traces through Tools/profile_hybrid_gi.py. Each cell below uses ms except peak device-local GiB.

| Bistro fixed | Present mean / p95 / p99 | GPU median / p95 | Update / gather | Diffuse trace / shade | Peak |
|---|---:|---:|---:|---:|---:|
| A · original | 48.50 / 54.16 / 55.29 | 55.14 / 59.93 | — | 4.84 / 14.02 | 13.53 |
| B · update and original receivers | 48.74 / 65.00 / 83.33 | 55.31 / 55.64 | 0.86 / — | 4.92 / 13.77 | 13.61 |
| C · update, gather and compact fallback | 46.51 / 55.54 / 61.70 | 54.42 / 55.32 | 0.86 / 1.62 | 4.79 / 11.08 | 13.86 |
| [A restored](../../build/gi-4k-5ec349ec/atlasreturn-trace1-Bistro/summary.json) | 44.81 / 50.87 / 52.52 | 55.36 / 60.45 | — | — | 13.53 |

The fixed-view mean shifted 3.69 ms between controls. C lost p95 to both. The summed update, setup, gather, trace and shade medians were 18.34 ms versus 18.86 ms for the first control's trace and shade. Overlap and run variance limit attribution. Whole-frame traffic rose from 14.69 to 15.21 GB. C's update / gather / fallback trace / fallback shade used 67.2 / 84.2 / 75.0 / 67.9% active lanes. The shade interval showed 49.9% RT stalls and 30.3% L1 stalls, versus 50.5 and 29.6% in A. Neither shade interval recorded local traffic. In the [separate profiling runs](../../build/gi-4k-5ec349ec/atlas-timestamps.csv), engine means were 42.36 / 42.80 / 42.80 ms and completion waits were 19.80 / 22.76 / 20.59 ms. Treat overlapping timestamps as diagnostics. C's graph count was missing from the original-pass timing parser. Its new markers were present in the trace.

## Image rejection

[Fixed angle comparison](../../build/gi-4k-5ec349ec/atlasc-diffuse.json) against the retained shader reference covered eight consecutive frames and 130,166 stable receiver pixels in the central 512² crop. Values are percent changes in linear RGB means and per-pixel temporal variance. Raw combines residual sky and bounce. Filtered is the demodulated estimate.

| View cosine | Raw mean / variance | Filtered mean / variance |
|---|---:|---:|
| 0 to 0.2 | −0.03 / +0.24 | +0.23 / −0.25 |
| 0.2 to 0.5 | +0.57 / +13.41 | +0.50 / +4.28 |
| Above 0.5 | +0.36 / −36.68 | +1.12 / +23.90 |
| All | +0.35 / −34.70 | +0.99 / +19.09 |

Material-applied diffuse rose 0.82% fixed and [1.39% moving](../../build/gi-4k-5ec349ec/atlasc-routeimage-angles.csv). Six consecutive frame pairs supplied [810 clear reveals](../../build/gi-4k-5ec349ec/atlas-route.csv) where every contributing previous tap was nearer. Their raw mean changed 0.00010% but filtered diffuse rose 0.91%. Direct and emission matched. Independent specular shader binaries matched, although the filtered specular output was not bit-identical. On [sun-off and sun-on](../../build/gi-4k-5ec349ec/atlasc-toggle-components.csv), raw and filtered diffuse matched exactly at frames 65–66 and 89–90. Differences returned by 72 and 96.

The [partition scene](../../build/gi-4k-5ec349ec/atlaswall.py) puts one continuous matte backdrop behind a 0.001-unit-thick opaque divider and a one-sided emissive panel. Four frames of [matched measurements](../../build/gi-4k-5ec349ec/atlas-wall.csv) found dark-side material diffuse rising from 0.0000071 to 0.001816 at columns 10–63 right of center. The corresponding raw estimate stayed near 0.0000023. The lit side changed from 0.12323 to 0.12243. The regression extends beyond the divider after filtering. The measurement cannot isolate the relative contributions of shared radiance, hit-distance guides and reconstruction. This is sufficient to stop before city runs or an exhaustive visual suite.

The first B setup needed a descriptor fix before measurement. Both measured variants and the [restored build](../../build/gi-4k-5ec349ec/atlasreturn-required-Bistro/control.json) completed a required-validation smoke run. The [restoration script](../../build/gi-4k-5ec349ec/atlasrestore.py) rebuilt all Release targets and verified the 337 shader files, pinned sources, submodule deltas and engine configuration. The [evidence archive](../../build/gi-4k-5ec349ec/atlas-evidence.zip) contains profiles, commands, input and output hashes, scripts, experimental source and a verified manifest. Original GPU traces and image buffers stay separate. No experimental field or alpha changes remain in the renderer.
