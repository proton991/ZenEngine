# Bistro replacement review

## Current review build

**Phase 5 failed visual review.** After viewing this revision at normal speed, the user confirmed that both snowflakes and larger shimmering blocks remain visible. Technical validation has not passed. Cross-session work is paused for manual inspection. Keep screen probes as the default and defer removal of the other methods.

[Watch the 60 fps replay](../../build/per-pixel-diffuse/phase5-review/off/playback/bistro-60fps.mp4) · [Step through original frames](../../build/per-pixel-diffuse/phase5-review/off/playback/index.html) · [Raw diagnostic](../../build/per-pixel-diffuse/phase5-review/raw/playback/index.html) · [Run and file hashes](../../build/per-pixel-diffuse/phase5-review/review.json)

The 72-frame sequence runs four times in the video. The camera moves after frame 10, reverses at 22 and stops at 34. The H.264 export was decoded to verify its 288 frames, 2240 × 1260 extent and 60 Hz timeline. Measurements use the lossless source frames. Browser playback and display latency could not be verified here. Video playback speed does not measure renderer throughput.

### Reproduction

The [command and input hashes](../../build/per-pixel-diffuse/phase5-review/off/playback/zen.run.json) identify ZenApp `2b15eab219f1…` and [shader manifest](../../build/per-pixel-diffuse/phase5-review/off/playback/shaders.json) `864e69a942f0…`. The same executable and shaders were verified across ten runs. Use the following GI overrides with the recorded setup and camera path.

```text
--gi-method=per-pixel-diffuse --gi-denoiser=spatiotemporal --gi-history-frames=16
--gi-atrous-passes=3 --gi-higher-bounces=off --gi-world-cache-reuse=false
--gi-rough-reflection-spatial=true --gi-freeze-diffuse-sampling=false --taa=0
```

[Young estimates](../../ZenRender/Shaders/VoxelGI/per_pixel_diffuse_spatial.comp) can use an outer ring of compatible taps on the last pass. Plane checks limit lending across parallel surfaces. At the same eight-frame, two-pass settings, this reduced 8 × 8 changes of at least ten levels between identical poses 10 and 34 from 954 to [808](../../build/per-pixel-diffuse/phase5-young/off/playback/return.json). With 16 frames and three passes this fell to [330](../../build/per-pixel-diffuse/phase5-young/16x3/playback/return.json).

[Optional rough reflections](../../ZenRender/Shaders/VoxelGI/screen_probe_specular_filter.comp) average current compatible probe radiance and sky visibility together without the isolated-probe limiter. In the eight-frame, two-pass experiment, all captured diffuse words matched for the [walk](../../build/per-pixel-diffuse/phase5-rough/off/walk/change.json) and [RTXGI pair](../../build/per-pixel-diffuse/phase5-rough/off/pt/change.json). The three original moving 8 × 8 reversals fell to one. This control does not address diffuse noise.

### What is still visible

The [combined replay](../../build/per-pixel-diffuse/phase5-review/off/playback/return.json) still shows residual fluctuation around fine details during motion. At identical poses 10 and 34 there were 329 block changes of at least ten display levels and 2,179 pixel changes of at least 60. On frames 15 and 29 there were 475 and 3,947 respectively. These counts include all complete blocks and all pixels. They measure differences between visits, independently of reversal rates.

| Frames | Pixel RMS | Pixel changes ≥60 | 8 × 8 changes ≥10 | 16 × 16 changes ≥10 |
|---|---:|---:|---:|---:|
| 10 and 34 | 6.67 | 2,179 | 329 | 11 |
| 34 and 35 | 3.82 | 697 | 57 | 3 |
| 42 and 43 | 1.34 | 9 | 0 | 0 |
| 71 and 72 | 0.92 | 0 | 0 | 0 |

The [tracked central band](../../build/per-pixel-diffuse/phase5-review/off/walk/stability.json) uses the independent receiver criteria below. The two motion steps identified 1,636 and 1,527 newly visible pixels and 247,864 and 246,220 other rejections. None of the 3,132 eligible nearer-footprint trials in the band or the 2,199 in the [turn crop](../../build/per-pixel-diffuse/phase5-review/off/detail/stability.json) accepted stale history.

| Size | Signed changes | Display RMS | Opposite changes ≥10 | Rate |
|---|---:|---:|---:|---:|
| Pixel | 1,235,058 | 4.064 | 1,857 / 526,437 | 0.353% |
| 8 × 8 | 13,479 | 1.424 | 1 / 5,822 | 0.017% |
| 16 × 16 | 2,933 | 1.019 | 0 / 1,192 | 0% |

The [top](../../build/per-pixel-diffuse/phase5-review/off/top/classified.json) and [bottom](../../build/per-pixel-diffuse/phase5-review/off/bottom/classified.json) crops had no 8 × 8 or 16 × 16 reversals. The [remaining central reversal](../../build/per-pixel-diffuse/phase5-review/off/walk/outliers.png) moved to (1768, 570). All 64 pixels contributed. [Sky and specular changed together](../../build/per-pixel-diffuse/phase5-review/off/walk/outliers.json), producing a display change of −13.56 followed by +10.95. Direct illumination was constant in this block. The location and terms matter because the count alone obscures that change.

### Follow-up after visual rejection

[Eleven identical camera pairs](../../build/per-pixel-diffuse/phase5-review/off/playback/repeat.json) spanning the walk produced 38,700 pixel changes of at least 60 display levels and 4,560 complete 8 × 8 block changes of at least ten. These count events across pairs. The 11/33 pair is excluded because its recorded projection-view matrices differ. [Repeated regions](../../build/per-pixel-diffuse/phase5-review/off/playback/repeat-regions.png) include plants, wall trim and the arch.

The [plant basket](../../build/per-pixel-diffuse/phase5-review/off/lower/regional.json), [right wall](../../build/per-pixel-diffuse/phase5-review/off/side/regional.json) and [arch](../../build/per-pixel-diffuse/phase5-review/off/arch/regional.json) crops cover frames 10–36. Direct and specular lighting stayed constant at the severe pixel events on matched receivers when the camera revisited the same pose. In the plant crop, 2,271 of 2,573 severe events had at most two compatible immediate neighbors on the brighter frame. In 907 events the dominant diffuse term still matched its raw sample exactly. This indicates sparse support on thin surfaces. It does not establish a single cause for all flicker.

The moving block at (1768, 570) has a different signature. The [held-out compact-source fit](../../build/per-pixel-diffuse/phase5-review/analysis/compact_source.json) used 2,532 surrounding samples. A constant light and varying material normals predicted the 179 positive-distance taps within 8.3 × 10⁻⁸ raw luminance. The geometric normal stayed constant. The fitted compact sky explains much of the joint diffuse and specular excursion. Compact lighting is applied after filtering. This local result does not explain the repeated-pose noise. The [reproduction script](../../build/per-pixel-diffuse/phase5-review/analysis/compact_source.py) uses retained samples. No material or thin-surface correction was applied after this review.

### Matching, integration and cost

- [Matched RTXGI total luminance](../../build/per-pixel-diffuse/phase5-review/off/pt/metrics.json) was 0.565% and 0.561% higher in Zen. The diagonal road steps were 0.09352 and 0.09351 versus 0.08653 and 0.08636. [Pose 7 gradient gains](../../build/per-pixel-diffuse/phase5-review/off/pt/edges.json) were 0.859 for shop details and 0.806 for grilles, below the 0.881 and 0.833 at two passes. Foliage correspondence remains weak. There is no diffuse-only RTXGI oracle.
- [Zero capacity](../../build/per-pixel-diffuse/phase5-review/off/zero/cache-independence.json) preserved the checked diffuse words across 984,699 trials. [Wider filter](../../build/per-pixel-diffuse/phase5-impl/gpu-wide-summary.log), [rough reflection](../../build/per-pixel-diffuse/phase5-impl/gpu-rough-summary.log), [settings](../../build/per-pixel-diffuse/phase5-impl/unit-rough-summary.log) and [shader](../../build/per-pixel-diffuse/phase5-impl/spirv-rough.log) checks passed. No pre-landing claim is made.
- The [first](../../build/per-pixel-diffuse/phase5-review/off/cost/cost.json) and [second](../../build/per-pixel-diffuse/phase5-review/off/cost2/cost.json) capture-free runs measured median diffuse pass sums of 5.108 and 5.114 ms. Total pass sums were 18.40 and 18.41 ms, with p95 of 19.01 and 19.05 ms. Median CPU frame callbacks took 43.61 and 45.44 ms, including waits. Median RHI worker waits were 0.182 and 0.201 ms. Both runs peaked at 8,622 MiB. The [Phase 4 protocol](PerPixelDiffusePhase4.md#capture-free-cost) and latency limitations apply.

## A region missed by the band

A [full-frame return check](../../build/per-pixel-diffuse/phase3-main/playback/return.json) uses the candidate's own repeated camera poses. It compares frames 10 and 34 at identical transforms and tracks the same pixels after the stop. This measures self-consistency only. RTXGI remains the sole image reference. Most of the original band looked stable after reconstruction, but 2,095 full-frame 8 × 8 blocks changed by at least ten display levels between those poses. The largest difference was 63.1 levels near (2232, 960).

[Right wall, frames 10, 34 and 35](../../build/per-pixel-diffuse/phase3-main/playback/edge-strip.png) · [Strip measurements](../../build/per-pixel-diffuse/phase3-main/reveal/strip.json) · [Edge breakdown](../../build/per-pixel-diffuse/phase3-main/detail/stop-contrast.json)

For x = 2208–2239 and y = 820–1107 on frame 34, motion was 23.94 pixels and 90.6% of eligible receivers were fully covered. History support averaged 0.228. Returned raw sky was 0.0816, filtered sky was 0.0692, and display luminance was 106.3. By frame 42 these values were 0.0811, 0.0807 and 129.4. Specular was unchanged. The same short-history problem also affects moving silhouettes around the arch. At identical poses, 662 of 664 bright excursions of at least 60 display levels in that crop had less than 99% footprint support.

## First correction and whole-frame diagnosis

**Technical decision — fail. User approval withheld.** The user reported fine bright specks and larger shimmering blocks across the frame. The existing method stays the default. No cleanup is authorized.

The first [filter correction](../../ZenRender/Shaders/VoxelGI/per_pixel_diffuse_weights.glsl) makes geometry and effective sample count guide young estimates. Luminance and hit distance gain influence as both taps mature. On the [same returning wall](../../build/per-pixel-diffuse/phase5-first/off/reveal/settling.png), filtered sky rose to 0.0806 at frame 34. Display luminance reached 126.9, settling to 129.4. That local improvement did not resolve the whole-screen defect.

The [filtered replay](../../build/per-pixel-diffuse/phase5-first/off/playback/index.html) uses eight frames and two spatial passes. Its [manifest](../../build/per-pixel-diffuse/phase5-first/off/playback/zen.run.json) identifies Release ZenApp `599d450a88a3…` and the [shader set](../../build/per-pixel-diffuse/phase5-first/off/playback/shaders.json) with manifest hash `34fa918ae9c2…`. The [unfiltered sequence](../../build/per-pixel-diffuse/phase5-first/raw/playback/zen.run.json) uses the same build. Both run the original 2240 × 1260 camera path with the HDR environment, emission enabled, advancing samples, no higher bounces and no TAA. Measurements use lossless frames, independently of player or video encoding.

### Two distinct signals

- [Advancing band](../../build/per-pixel-diffuse/phase5-first/off/walk/stability.json), frames 10–12. Signed change RMS was 4.89, 1.83 and 1.29 display levels for pixels, 8 × 8 and 16 × 16, over 1,235,058, 13,479 and 2,933 pairs. Ten-level reversals numbered 2,235 / 526,437, 2 / 5,822 and 0 / 1,192 respectively. The two steps rejected 1,636 and 1,527 newly visible pixels and 247,864 and 246,220 others. None of the 3,132 nearer prior footprints with a fresh trial retained history.
- Three adjacent crops extended the [tracked motion test](../../build/per-pixel-diffuse/phase5-first/off/attribution.json) to all rows. Only blocks wholly in one crop and with at least 75% valid support count. All three 8 × 8 reversals in 16,904 tracked triples occurred on the same rough window surface. Specular lighting dominated both steps. The [two central examples](../../build/per-pixel-diffuse/phase5-first/off/walk/outliers.png) have roughness 0.737 and no glossy lattice samples. Pixel changes also included direct-light and mixed causes.
- A separate [full-frame test](../../build/per-pixel-diffuse/phase5-first/off/playback/return.json) compares the same transforms without excluding mixed coverage. Frames 10 and 34 had 3,922 pixel changes of at least 60 levels and 954 complete 8 × 8 blocks changing by at least 10. Of 917 blocks with at least 75% same lit receiver IDs and valid trials, all had their largest opaque linear change in diffuse. Direct, specular and emission were constant there. On frames 34–35, 145 of 149 affected blocks had enough support. Diffuse dominated all 145 and 134 had at least half their valid pixels below four effective sky samples.
- The [specular control](../../build/per-pixel-diffuse/phase5-first/isolated/playback/return.json) reduced the return count to 266 blocks. Disabling specular GI restores unoccluded environment reflections in [deferred lighting](../../ZenRender/Shaders/SceneRenderer/deferred_lighting.glsl). That brighter base compresses display variation, so this switch alone cannot attribute the changes to reflections.

| History / spatial passes | Pixel RMS, 10→34 | 8 × 8 changes ≥10, 10→34 | 8 × 8 changes ≥10, 15→29 | Pixel RMS, 71→72 | Matched grille gradient gain at pose 7 |
|---|---:|---:|---:|---:|---:|
| [8 / 2](../../build/per-pixel-diffuse/phase5-first/off/playback/return.json) | 9.23 | 954 | 1,245 | 2.59 | 0.833 |
| [8 / 3](../../build/per-pixel-diffuse/phase5-first/8x3/playback/return.json) | 6.87 | 482 | 708 | 1.84 | 0.799 |
| [16 / 3](../../build/per-pixel-diffuse/phase5-first/16x3/playback/return.json) | 6.90 | 433 | 624 | 0.92 | 0.806 |

### Accuracy and cost

On the [matched non-emitting RTXGI poses](../../build/per-pixel-diffuse/phase5-first/off/pt/metrics.json), total luminance exceeded 1,024 spp by 0.489% at each pose. The 256 spp versus 1,024 spp reference means differed by less than 0.01%. Road steps were 0.09293 and 0.09286 versus 0.08653 and 0.08636. [Two-pixel contrast](../../build/per-pixel-diffuse/phase5-first/off/pt/edges.json) still differed on shop details, grilles, pavement and especially foliage. The reference is total color only.

[Two](../../build/per-pixel-diffuse/phase5-first/off/cost/cost.json) [runs](../../build/per-pixel-diffuse/phase5-first/off/cost2/cost.json) with the Phase 4 measurement protocol gave median diffuse pass sums of 4.86 and 5.37 ms. GPU pass sums were 17.83 and 19.21 ms and median CPU frame callbacks took 44.55 and 45.28 ms, including waits. Median RHI worker waits were 0.182 and 0.180 ms. Both peaked at 8,622 MiB. End-to-display latency was unavailable. PresentMon exited before collecting events. The [focused GPU tests](../../build/per-pixel-diffuse/phase5-first/validation/gpu-summary.log) and [shader checks](../../build/per-pixel-diffuse/phase5-first/validation/spirv.log) passed.

## Tracing providers before replacement

[Visibility selection](../../ZenRender/Source/Features/GI/VisibilityFeature.cpp), [method resolution](../../ZenRender/Source/Features/GI/VoxelGISettings.cpp) and [world storage preparation](../../ZenRender/Source/Features/GI/WorldRadianceCacheFeature.cpp) currently make different decisions. The following is a migration plan. Only the hardware pipeline runs the candidate today.

| Situation | Existing selection | Requirement before deleting that selection |
|---|---|---|
| Hardware RT pipeline and usable scene acceleration structures | Probes by default. Pixel gather can use its separate trace and reservoirs. | Dispatch the same native receiver generator and one hit connection. Retain source visibility, glossy probes and anisotropic reflections. Check dispatch limits and split oversized grids with absolute pixel coordinates. |
| Ray queries without a usable pipeline | Forced hardware and older setups can reach per-pixel or per-pixel ReSTIR. The world cache requires the pipeline or Compute. | Use a compute dispatch with the same direction, ray-query traversal, material decoding and visibility. Feed the same sky and bounce outputs to the receiver filter. Allow no world table. |
| Compute, including automatic hardware failure | Distance-field traversal can drive probes or older pixel methods. Pixel gather can fall back to the cache path. | Retain field generation, voxel material lookup and field visibility as the traversal provider. Share transport, sampling units, compact-source partition and filtering. Verify alpha, emission, transmission and specular capability differences explicitly. |
| Zero capacity, unsupported budget reporting, range or allocation failure | Probes and pixel gather can revert to older pixel methods. The explicit candidate already keeps its standalone diffuse estimator, but shared reflections can be disabled. | Ensure single-bounce diffuse is sufficient on each tier. Separate required specular work from optional record allocation, or establish the supported degradation before rollout. |
| Missing receiver coverage or history storage | The candidate skips temporal reuse. | Preserve a valid fresh trial, report the effective filter and retry when resources return. |
| No usable acceleration structures, field still preparing, or unsupported hardware requested | Automatic persistent hardware failures can select Compute. Explicit unsupported requests diagnose failure. PBR remains available outside GI. | Keep the capability distinction and preparation diagnostics. Avoid publishing incomplete work or using a second GI estimator. |

Saved `per-pixel`, `per-pixel-restir`, `per-pixel-cache`, `per-pixel-restir-cache`, `screen-probes` and `pixel-gather` selections need import-only handling. Preserve authored lighting and tracing choices. Exercise zero-capacity, tier changes, declined submissions, reference rendering and ray-count instrumentation before removing dispatches, graph resources or shader build entries. No lower-tier parity is claimed.
