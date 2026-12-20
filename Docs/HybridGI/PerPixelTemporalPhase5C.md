# Phase 5C · Temporal reconstruction

**Retain the opt-in temporal path for review. Motion approval remains open.** Reusing light on matching surfaces reduces snowflakes. Newly visible surfaces still brighten over several frames after a stop. The [right-edge close-up](../../build/per-pixel-diffuse/phase5c/review/edge.png) shows why a longer history alone cannot fix this. The default method stays unchanged. No spatial filtering, TAA, world cache or higher bounces ran in this comparison.

[32-frame replay, 60 fps](../../build/per-pixel-diffuse/phase5c/review/32/play/bistro-60fps.mp4) · [Lossless playback](../../build/per-pixel-diffuse/phase5c/review/32/play/index.html) · [Bollard components](../../build/per-pixel-diffuse/phase5c/review/bollards.png) · [Measurements](../../build/per-pixel-diffuse/phase5c/review/results.json)

## Receiver histories

**Per-pixel history** in the GI panel enables temporal accumulation for diffuse and enabled specular lighting. Use `--gi-method=per-pixel-diffuse --gi-denoiser=temporal --gi-history-frames=32 --gi-higher-bounces=off --taa=0` for this review. Switching to `--gi-denoiser=off` exposes the raw path. See [capture slots](GICapture.md#per-pixel-diffuse) for inspecting the raw and resolved estimates during the same frame.

- The [combined pass](../../ZenRender/Source/Features/GI/PerPixelDiffuse.cpp) reprojects one validated receiver footprint. The [shader](../../ZenRender/Shaders/VoxelGI/per_pixel_diffuse_moments.glsl) checks node and facing, coverage masks, plane depth and normals at each tap. Missing taps reduce the prior weight. Sky, bounce and reflection have separate counts. A valid below-horizon zero counts. Metal receivers can keep specular history without a diffuse trial.
- [Reflection reuse](../../ZenRender/Shaders/VoxelGI/per_pixel_specular_history.glsl) checks the effective material, coat, anisotropy, roughness and reflected direction. The narrower GGX slope limits the allowed angular shift. Moving mirrors use a fresh observation. This is receiver reprojection. The method has no reflected-object tracking, so it may reject useful history or miss a reflected disocclusion. Compact environment sources are evaluated with the current visibility after accumulation.
- Exact stationary matches with unchanged lighting use a running mean until the configured cap. Subsequent full-support observations receive weight `1 / cap`. Explicit half rounding prevents systematic truncation on history writes. At pose 7 the mean drift over frames 60–67 fell from −0.459% in the first build to −0.016% after the rounding and stationary-history changes. On 133,036 stationary receivers with zero compact contribution, replaying the specular update reproduced the first build exactly with truncation and the revised build exactly with nearest rounding.
- The [accepted frame](../../ZenRender/Source/Features/GI/HybridGIRenderer.cpp) advances both histories together. A declined recording leaves the submitted side intact. Cuts, extent, method, provider, origin, scene or lighting changes invalidate incompatible history. Unavailable receiver storage disables temporal reuse. Specular adds one RGBA16F estimate and one R32UI material per side, or 24 bytes per pixel across both sides. This amounts to 64.6 MiB at 2240×1260 and 189.8 MiB at 3840×2160 before padding. These are storage calculations. The raw observation is completed in place, and no extra rays or spatial passes were added.

## Fixed cameras

For the user-supplied Bistro view, compare frames 60–67 on the same 79,649 fully covered pavement pixels as [Phase 5B](PerPixelConvergencePhase5B.md). The first two columns measure RMS difference from the corresponding unfiltered 1,024-sample Zen mean in linear luminance. This measures convergence of the current lighting model. It cannot establish physical accuracy.

| Lighting | Raw frame | 32-frame cap | Temporal mean drift |
| --- | ---: | ---: | ---: |
| Diffuse | 0.03595 | 0.00384 | +0.077% |
| Specular | 0.06995 | 0.00719 | +0.017% |
| Composed | 0.07866 | 0.00816 | +0.035% |

Disabling reflections left raw and reconstructed diffuse values, coverage support and counts bit-identical on frames 5, 12, 28 and 60. On the two matched 1920×1080 cameras, temporal total color differed from Zen's 1,024-sample means by −0.016% and −0.012%. Paving shadow contrast was 0.578 at both poses, versus 0.576 in the raw means. All four regional means stayed within 0.25% of Zen's corresponding estimates.

The matched RTXGI path tracer remains the only external reference. The shop is still about 17% darker and the foliage about 60% brighter than RTXGI. The direct-light and material investigation from Phase 5B remains open.

## Motion and the stop

The band at (0,410), 2240×448, uses the same frames 10–12, advancing samples, reprojection checks and 75% block support in both runs. RMS measures signed adjacent changes in display luminance on a 0–255 scale. A reversal changes by at least ten levels in opposite directions over both intervals.

| Width | Pair samples | RMS raw → temporal | Raw → temporal reversals | Tracked triples |
| --- | ---: | ---: | ---: | ---: |
| 1 | 1,235,058 | 64.48 → 8.02 | 202,710 → 4,396 | 526,437 |
| 8 | 13,479 | 8.41 → 2.18 | 504 → 0 | 5,822 |
| 16 | 2,933 | 4.16 → 1.78 | 8 → 0 | 1,192 |

The two intervals contained 1,636 and 1,527 newly visible receivers and 247,864 and 246,220 other failed reprojections. Further checks excluded mixed coverage and missing diffuse trials. No prior reflection weight survived on the 3,163 newly visible receivers, or on the 6,895 receivers whose contributing taps all had different IDs. The corresponding diffuse checks also found no reuse. These tests cover primary receiver visibility only.

The full-frame result includes new surfaces. The camera returns to the frame 10 pose on frame 34 and holds through 72. All four runs use the same projections and sample indices.

| History cap | 34→35 RMS | 8×8 changes ≥10 on 34→35 | 42→43 RMS | 71→72 RMS |
| --- | ---: | ---: | ---: | ---: |
| Off | 67.06 | 8,088 | 66.96 | 67.55 |
| 16 | 14.10 | 893 | 5.11 | 4.28 |
| 32 | 13.89 | 895 | 4.45 | 2.20 |
| 64 | 13.88 | 895 | 4.37 | 1.49 |

At the 32-frame cap, the strongest 8×8 change after stopping was 42.87 levels at (2224,144). Every pixel projected to X between 2248 and 2256 on the previous frame, outside the 2240-pixel image. The history correctly restarted. Mean display luminance rose from 73 to 116 to 161 on frames 34, 35 and 42 as the three histories grew from one to two to nine samples. The raw scene-linear mean and the mean after tone mapping respond differently to sparse bright observations. No 8×8 changes of ten levels remained on 42→43, but fine noise is still visible. This one block does not explain every excursion.

Use 32 as the review setting. A higher cap helped late stationary noise and did little for the first few frames after stopping. Further work should target newly visible receivers and verify that any proposed filtering preserves contact detail and avoids correlated flashes. No Phase 5D work or default change is included here.

## Verification

The [launch record](../../build/per-pixel-diffuse/phase5c/review/32/play/zen.run.json) and [shader manifest](../../build/per-pixel-diffuse/phase5c/review/32/play/shaders.json) identify Release ZenApp `F7568EFB480A` and shader inventory `F7C8C3B541EA`. All 13 review launches used the hardware RT pipeline on an RTX 5080, threaded recording, async compute disabled, native windowed extents and required Vulkan validation. No validation errors were reported. The H.264 file repeats 72 frames four times at 60 fps. All measurements used linear capture data or lossless display frames. Playback rate makes no GPU timing claim.

[Launch](../../build/per-pixel-diffuse/temporal_run.py) · [Motion analysis](../../build/per-pixel-diffuse/temporal_motion.py) · [Report script](../../build/per-pixel-diffuse/temporal_report.py) · [Verified compressed capture inventories](../../build/per-pixel-diffuse/phase5c/review/archives.json). Restore individual capture directories with `validate.restore` before rerunning the analysis.

The [RenderCore GPU suite](../../build/per-pixel-diffuse/phase5c/gpu-suite.log) passed 152 tests with `ZENTEST_GPU_FULL_MATRIX=1`. The [focused history check](../../ZenTest/RenderCore/GPU/Modules/HybridGIPassListTests.inl) exercises a declined recording, prior mass, the source contribution and ordering of the in-place reflection update. [RenderCore units](../../build/per-pixel-diffuse/phase5c/unit-final.log) passed 665 tests, [UI](../../build/per-pixel-diffuse/phase5c/ui-final.log) passed 18, [shader reflection](../../build/per-pixel-diffuse/phase5c/shader-reflection.log) passed 15, and [runner self-tests](../../build/per-pixel-diffuse/phase5c/runner.log) passed 28. The new temporal shaders and updated diffuse and specular variants compiled and passed SPIR-V validation. Full landing checks and performance qualification remain outstanding.
