# Higher-bounce review

**Decision** — carry the single-bounce estimator into Phase 5. Keep both experimental modes out of the replacement candidate. Persistence returns some energy but the small change to resolved diffuse stability does not justify retaining its table. The existing default is unchanged.

## Stored quantity

A [sparse path update](../../ZenRender/Shaders/VoxelGI/world_cache_shade.glsl) stores the incident indirect irradiance divided by π at a world vertex. The auxiliary sky record for reflections stays separate. The [projection](../../ZenRender/Shaders/VoxelGI/world_cache_accumulate.glsl) excludes sky escaping immediately from that vertex and direct light at the vertex. [Resolve](../../ZenRender/Shaders/VoxelGI/world_cache_resolve.glsl) counts valid black observations and rejects conflicting surface stamps. [Lookup](../../ZenRender/Shaders/VoxelGI/world_cache.glsl) checks scale, position, orientation and age. The [hit evaluator](../../ZenRender/Shaders/VoxelGI/diffuse_hit_lighting.glsl) applies the hit's response once. No world record initializes receiver history.

[Three matched modes](../../build/per-pixel-diffuse/phase4-checked/review.json) use the same executable and shaders, eight receiver frames, two spatial passes, advancing samples and TAA off. Slot 25 isolates the added raw signal. Across the two RTXGI poses, motion band and turn crop, raw sky never changed, raw bounce never changed on a lookup miss, and subtracting slot 25 recovered single bounce within half-precision rounding. All tested reveals and changed-ID footprints rejected prior light.

## Motion and energy

Each row averages frames 10–12 over about 980,000 eligible trials per frame on the HDR walk. Hits include black records. The percentage measures the mean additional incident bounce relative to off. RMS columns use signed changes over tracked 8 × 8 blocks. The stop column covers frames 35–37 in the smaller crop.

| Mode | Hits | Nonzero | Extra bounce | Resolved diffuse RMS | Display RMS | Reversals / 5,822 | Stop display RMS |
|---|---:|---:|---:|---:|---:|---:|---:|
| [Off](../../build/per-pixel-diffuse/phase4-checked/off/walk/stability.json) | 0 | 0 | 0.00% | 0.0052693 | 1.874 | 3 | 1.082 |
| [Fresh](../../build/per-pixel-diffuse/phase4-checked/fresh/walk/stability.json) | 16,842 | 4,202 | 0.24% | 0.0052701 | 1.941 | 4 | 1.535 |
| [Persistent](../../build/per-pixel-diffuse/phase4-checked/persistent/walk/stability.json) | 36,012 | 13,592 | 0.64% | 0.0052700 | 1.695 | 3 | 1.087 |

[World-record measurements](../../build/per-pixel-diffuse/phase4-checked/bounces.json) show a mean of 5,109 persistent hits before movement, 5,310 immediately after stopping and 5,385 by frames 39–42. The [per-frame breakdown](../../build/per-pixel-diffuse/phase4-checked/persistent/detail/indirect.json) tracks missing lookups and abrupt changes. The table is sparse. These measurements cannot rule out all cell-boundary leaks. Reflections share its lifetime, so total-color movement also includes changes in specular lighting.

[Matched RTXGI total-color measurements](../../build/per-pixel-diffuse/phase4-checked/persistent/pt/metrics.json) used the non-emitting setup. Relative errors in mean scene-linear luminance at the two poses were +0.489% and +0.461% with off, +0.492% and +0.472% with fresh, +0.620% and +0.598% with persistent. The reference cannot isolate diffuse bias.

## Capture-free cost

Release ZenApp on the RTX 5080 at 2240 × 1260, windowed, hardware pipeline, threaded RHI and async compute disabled. Each [profile](../../build/per-pixel-diffuse/profile_candidate.py) excludes 24 hidden frames and the first four of 60 visible frames. Times are milliseconds. The CPU column measures the application's render callback including waits. The wait column measures the RHI worker. GPU values sum pass timestamps, which may overlap. They do not measure presentation latency. Peaks are device allocations across the whole scene.

| Profile | Cells | CPU median | Wait median | GPU median / p95 | Peak MiB |
|---|---:|---:|---:|---:|---:|
| [Off](../../build/per-pixel-diffuse/phase4-checked/off/cost/cost.json) | 524,288 | 44.93 | 0.103 | 18.39 / 19.36 | 8621.9 |
| [Fresh](../../build/per-pixel-diffuse/phase4-checked/fresh/cost/cost.json) | 524,288 | 46.64 | 0.199 | 17.60 / 18.06 | 8645.9 |
| [Persistent](../../build/per-pixel-diffuse/phase4-checked/persistent/cost/cost.json) | 1,048,576 | 46.58 | 0.196 | 17.45 / 18.93 | 8825.9 |

One run per mode supports a memory comparison and identifies timing variation. It cannot establish a speed improvement. See the [review script](../../build/per-pixel-diffuse/higher.py) and [walk manifest](../../build/per-pixel-diffuse/phase4-checked/off/walk/zen.run.json). These runs supersede the first build after a packed singleton surface could be read as a brightness peak during persistence. [Focused GPU checks](../../build/per-pixel-diffuse/phase4-impl/gpu-summary.log), [settings and setup tests](../../build/per-pixel-diffuse/phase4-impl/unit-summary.log) and [SPIR-V validation](../../build/per-pixel-diffuse/phase4-impl/spirv.log) passed.
