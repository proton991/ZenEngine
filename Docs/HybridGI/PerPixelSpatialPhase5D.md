# Phase 5D · Spatial reconstruction

**Keep both filters optional.** Two diffuse passes and one rough reflection pass remove much of the snowflake noise. They also soften some fine detail. The moving Bistro view still has a measurable block reversal, and some newly visible surfaces flicker after the camera stops. This candidate has neither whole-frame approval.

[60 fps replay](../../build/per-pixel-diffuse/phase5d/review/play/bistro-60fps.mp4) · [Lossless frames](../../build/per-pixel-diffuse/phase5d/review/play/index.html) · [Side-by-side crops](../../build/per-pixel-diffuse/phase5d/compare.png) · [Results and run hashes](../../build/per-pixel-diffuse/phase5d/results.json)

## Reproduce in ZenEditor

Open **Rendering → GI settings**. Enable GI and choose **Custom → Per-pixel diffuse → Hardware RT pipeline**. Enable **Diffuse GI**, **Specular GI** and **Trace reflections**. Set **Samples per pixel** to **1**. Leave **Higher bounces** and **Freeze diffuse sampling** off. TAA stays off automatically.

1. Enable **Per-pixel history** and set **History frames** to **32**. Leave both spatial filters off for the temporal control.
2. Enable **Diffuse spatial filter** and set **Spatial passes** to **2** for diffuse.
3. Enable **Rough reflection spatial filter** for reflections. It requires per-pixel history and specular GI and works with either diffuse setting. Click **Apply** if pending.

The [ZenApp launch](../../build/per-pixel-diffuse/phase5d/review/play/zen.run.json) records the complete command. The [GI switches](GIConfiguration.md) have the same names in the shared UI. The startup defaults are unchanged.

## What the filter reads

The [reflection filter](../../ZenRender/Shaders/VoxelGI/per_pixel_specular_spatial.comp) reads a 3×3 neighborhood of the current temporal residual. It uses sample count, receiver identity, both tangent planes, normals, roughness and reflection direction. It pools valid zeros and positive observations using the same weights. It skips metals, coats, anisotropic materials and roughness at or below 0.50. One observation receives a flat spatial kernel. At four observations the kernel reaches separable [1, 2, 1] weights. Neither hit distance nor the stochastic brightness selects a reflection sample.

The [temporal pass](../../ZenRender/Shaders/VoxelGI/per_pixel_specular_history.glsl) leaves the current compact light in the transient image for eligible receivers. The spatial pass adds the filtered residual at the center and restores zero alpha. Other pixels retain their complete temporal result. This avoids subtracting from a rounded or saturated sum. Only one invocation accesses each transient pixel. All neighbor fetches use the separate, immutable temporal image. The [graph](../../ZenRender/Source/Features/GI/PerPixelDiffuse.cpp) adds one optional compute pass, no new images, no probes and no extra rays. Diffuse keeps the existing variance-guided kernel. Neither spatial result enters the next frame's history. See [capture slots](GICapture.md#per-pixel-diffuse).

## Turn and stop

All runs use advancing samples, the same projection matrices and sample indices, 32-frame histories, native 2240×1260 rendering, no higher bounces and TAA off. Motion uses frames 10–12 in the 2240×448 band at (0, 410). Each contributing reprojection tap must match the receiver, depth and normal. Require full coverage, valid diffuse trials and at least 75% support per block. RMS measures signed changes in display luminance on a 0–255 scale. A reversal requires opposite changes of at least ten levels each way.

| Spatial filters | 1 px RMS | 8×8 RMS | 16×16 RMS | Reversals at 1 / 8 / 16 px | Right-edge flashes |
| --- | ---: | ---: | ---: | ---: | ---: |
| Off | 8.019 | 2.184 | 1.784 | 4,396 / 0 / 0 | 9,865 |
| Rough reflection | 7.785 | 2.108 | 1.721 | 4,034 / 1 / 0 | 9,262 |
| Diffuse ×2 | 5.445 | 1.291 | 0.826 | 3,701 / 1 / 0 | 1,343 |
| **Diffuse ×2 and rough reflection** | **5.203** | **1.250** | **0.789** | **3,357 / 1 / 0** | **1,046** |
| Diffuse ×3 and rough reflection | 4.951 | 1.179 | 0.760 | 3,246 / 1 / 0 | 664 |

The RMS sample counts were 1,235,058, 13,479 and 2,933. The reversal denominators were 526,437, 5,822 and 1,192. The two intervals had 1,636 and 1,527 new receivers and 247,864 and 246,220 other rejected projections. The last column counts changes of at least 30 levels on 111,756 fully covered receivers in the separate 336×384 right-edge crop on frames 34→35. Among 11,928 receivers starting at one diffuse sample, that count fell from 4,051 to 390 with both filters.

Across the full image, 8×8 changes of at least ten levels on 34→35 fell from 895 to 207. On 35→36 they fell from 231 to 27. Both runs had zero on 42→43. Full-frame pixel RMS fell from 13.89 to 6.63 on 34→35 and from 2.20 to 0.88 on 71→72. The original right-edge patch at (2224, 144) rose from 151 to 164 to 168 on frames 34, 35 and 42, compared with 73, 116 and 161 under temporal reconstruction alone. The largest remaining 8×8 step on 34→35 was 24.11 levels at (1016, 816).

### The remaining reversal

All 64 samples in the [8×8 reversal](../../build/per-pixel-diffuse/phase5d/review/walk/outliers.json) at (1768, 570) belong to receiver 1143. The changes were −15.63 and +11.90 levels. The same footprint under temporal-only operation changed by −15.50 and +9.91. Spatial filtering pushed an existing excursion across the threshold. A trial that narrowed the filter with increasing sample count retained one reversal and raised moving pixel RMS to 5.42. It was discarded.

The geometric normal is constant, but the mapped normal's dot product with the fitted bright sky direction spans −0.419 to +0.546. A [fit on 2,532 other samples](../../build/per-pixel-diffuse/phase5d/review/walk/source.json) predicts raw sky luminance on all 179 positive-distance taps in the tracked patch to within 8.3×10⁻⁸. The modeled compact source accounts for −0.00711 and +0.00566 of the observed diffuse changes of −0.01025 and +0.00684 in linear luminance. Slot 22 also changes by −0.258 and +0.206 before the specular material response. The compact source bypasses spatial reconstruction. This finding applies to that patch alone. Material and source antialiasing remain open.

## Static noise and detail

On 79,649 covered pavement receivers in the user's bollard view, compare frames 60–67 with the [1,024-sample raw Zen mean](PerPixelConvergencePhase5B.md). This measures reconstruction drift and noise within Zen. The outlier count uses positive errors above 0.05 linear luminance across 637,192 observations.

| Channel | RMS temporal → both | Positive outliers temporal → both | Mean drift with both |
| --- | ---: | ---: | ---: |
| Diffuse | 0.00384 → 0.00101 | 59 → 0 | −0.074% |
| Specular | 0.00719 → 0.00341 | 239 → 27 | +0.238% |
| Composed | 0.00816 → 0.00348 | 348 → 25 | +0.140% |

The [matched 1920×1080 checks](../../build/per-pixel-diffuse/phase5d/matched.json) use RTXGI path-traced total color as the only external reference. Neither renderer supplies ground truth. On poses 7 and 8, paving shadow contrast was 0.5774 and 0.5776 with both filters, 0.5777 and 0.5780 with temporal only, and 0.5665 and 0.5652 in RTXGI. Projecting the Zen two-pixel luminance gradients onto the RTXGI gradients gives grille gains of 0.903 and 0.906 with both filters, down from 0.953 and 0.954. A third diffuse pass lowers these to 0.878 and 0.881. This detail loss and the extra pass favor two for review. The shop remains about 17% darker and foliage about 60% brighter than RTXGI. These comparisons cannot establish diffuse bias.

## Verification

Release ZenApp `ED925E880D94`, editor `E832E60AAA62`, [shader manifest](../../build/per-pixel-diffuse/phase5d/review/play/shaders.json) `748E9B0E7154`. The 23 retained launches used an RTX 5080, driver 621.47, hardware RT pipeline, threaded recording, async compute disabled, native windowed extents and required Vulkan validation. No validation errors were reported. The video repeats 72 frames four times at 60 fps. Measurements used linear captures and lossless display pixels. Timing and memory qualification belong to Phase 5E.

The temporal-only replay matched all 72 Phase 5C display frames. The [independence check](../../build/per-pixel-diffuse/phase5d/independence.json) found identical raw trials, temporal estimates and history counts across five filter configurations on three motion and seven right-edge frames. Toggling one spatial filter left the other lobe intact. The first diffuse-only edge run differed in temporal specular RGB on up to 224 pixels. Repeating that same command reproduced the other configurations exactly. Peak display variation between repeats was one channel level and the flash count was unchanged. Its cause remains unresolved.

The combined CTest GPU run reached its 180-second limit during captures. Separate runs with the same full matrix passed [92 raster tests](../../build/per-pixel-diffuse/phase5d/gpu-raster.log) and [60 ray tests](../../build/per-pixel-diffuse/phase5d/gpu-ray.log). [Other suites](../../build/per-pixel-diffuse/phase5d/unit.log) passed 665 RenderCore units, 15 shader reflection tests and 18 UI tests. [Six shader variants](../../build/per-pixel-diffuse/phase5d/spirv.log) passed SPIR-V validation. Landing checks and user visual approval remain outstanding.

[Launch script](../../build/per-pixel-diffuse/spatial_run.py) · [Measurements](../../build/per-pixel-diffuse/spatial_measure.py) · [Component checks](../../build/per-pixel-diffuse/spatial_independent.py) · [Source model](../../build/per-pixel-diffuse/spatial_source.py) · [Detail checks](../../build/per-pixel-diffuse/spatial_detail.py) · [Verified archives](../../build/per-pixel-diffuse/phase5d/archives.json). Restore the required captures with `validate.restore` before rerunning the analyses.
