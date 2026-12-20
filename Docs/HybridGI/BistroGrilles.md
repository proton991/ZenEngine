# Bistro window grilles and hanging baskets

19 December 2026 · [Play the four matched moves](../../build/gi-quality/grilles/Comparison.html) · [Baseline](BistroTemporalReconstruction.md) · [Camera setup](../../build/gi-quality/grilles/fixed/view.zenrender) · [Path](../../build/gi-quality/grilles/fixed/walk.json)

The two metal grilles and both baskets flicker as the camera moves along the street. They sit near the center of the view and move by fractions of a pixel per frame. The near grille travels about 0.47 pixels horizontally in the first step. The [lighting capture](../../build/gi-quality/grilles/baseline) shows rough metal with varying indirect specular response on the bars. The foliage fluctuates mainly with indirect skylight. These are different sources of variation at the input to TAA.

## What changed

The old resolve refreshed up to one quarter of the display history per frame to keep contrast during fractional shifts. Reducing that weight alone softened the bars. The [new resolve](../../ZenRender/Shaders/SceneRenderer/temporal_aa.frag) instead adjusts the interpolation weights and the refresh rate together. On static rough surfaces with reliable history, the adjustment is strongest for translation up to half a pixel per frame. It fades out at one pixel. Existing disocclusion, age and reflection controls still apply.

At half-pixel phase, a cubic resample retains 88.4% of a four-pixel sinusoid's amplitude. With full correction it retains 95.0%. This offsets the change from ¼ to ⅛ renewal for that frequency. The symmetric correction preserves the sum and centroid of the taps. A [numerical sweep](../../build/gi-quality/grilles/verify.py) checked those properties and the nonnegative luma guide. No additional texture samples, passes or rays are needed.

When the settled view projects within three pixels of the current location, a well-supported rough surface can reuse more of the settled estimate. The weight tapers with displacement and depends on depth overlap, scale and shading agreement. Beyond three pixels the older view still contributes at most one observation. GI sampling and denoising are unchanged.

## Marked areas

The starting view uses the supplied eye `[-0.09277433, -0.063816786, 0.06501299]` and target `[-0.21065336, -0.06647953, -0.001877205]`. The 56° vertical field of view and 2240 × 1260 render area match the screenshot. The camera moves 2.4 m along the viewing direction in 24 frames and returns in 24. This is 6 m/s at 60 Hz. The slow variant moves 0.72 m each way.

| Forward first | Jump rate, before → after | Outbound vs return RMS | Edge response at turn |
|---|---:|---:|---:|
| Near grille | 1.126 → 0.503% | 4.88 → 4.28 | 0.732 → 0.746 |
| Far grille | 0.339 → 0.167% | 7.82 → 7.35 | 0.671 → 0.688 |
| Left basket | 0.899 → 0.506% | 6.34 → 5.74 | 0.630 → 0.644 |
| Right basket | 0.827 → 0.488% | 7.52 → 6.78 | 0.698 → 0.714 |

| All marked pixels | Jump rate, before → after | Outbound vs return RMS | RMS eight frames after return |
|---|---:|---:|---:|
| Forward first | 0.885 → 0.416% | 6.09 → 5.54 | 3.54 → 3.12 |
| Backward first | 1.232 → 0.546% | 7.15 → 6.80 | 4.78 → 3.67 |
| Slow approach | 0.079 → 0.016% | 5.23 → 4.41 | 3.47 → 2.64 |
| Seven-frame offset | 1.288 → 0.605% | 6.24 → 5.76 | 3.15 → 2.50 |

The [tracker](../../build/gi-quality/grilles/metric.py) projects [unjittered positions](../../build/gi-quality/grilles/unjittered) from frame 48 and samples bilinear display luma. A jump exceeds five 8-bit levels relative to the mean of both neighbors. The turn is excluded. All initial pixels in the four rectangles count, including mixed coverage and changing visibility. These rates measure image stability and include real changes. The [combined results](../../build/gi-quality/grilles/compare.json) weight each rectangle by pixel count.

The second metric compares native pixels at 23 matching outbound and return poses, using the same windows on each side. Camera matrices match across builds. Across directions the maximum slow-path rounding difference in the region is under 0.0001 pixel. Edge response projects native gradients onto the gradients of an [independent stationary turn](../../build/gi-quality/grilles/turn), with one for an exact match. Return error compares with the [held starting pose](../../build/gi-quality/grilles/rest).

Residual motion is visible. In the backward-first test the far grille's paired RMS rose from 8.47 to 8.56 despite fewer jumps. The near grille's forward-turn RMS rose from 4.71 to 5.50. By 32 frames after stopping, the forward-first result was 1.73 levels from the held view versus 1.53 previously.

### Repeatability

A second forward-first launch gave 0.860 → 0.397% jumps and 5.97 → 5.57 levels paired RMS across the marked regions. The repeats used the [original](../../build/gi-quality/grilles/beforeagain) and [revised](../../build/gi-quality/grilles/fixedagain) production modules. The original diagnostic module was unnecessary for playback and the revised diagnostic module stayed installed during the repeats.

On the [earlier six Bistro routes](../../build/gi-quality/bistro2/grilles) at 1920 × 1080, jumps changed from 0.200 → 0.154% on the arch, 0.217 → 0.177% on the storefront, 0.452 → 0.451% on the canopy, 0.134 → 0.133% on the slow pan and 1.310 → 1.267% on the original window. The café initially rose from 0.578 to 0.606%. After two more runs per build the ranges overlapped at 0.578–0.622% before and 0.591–0.606% after. The glass reflection issue remains.

## Reproduction and cost

[Before](../../build/gi-quality/grilles/before/run.json) and [after](../../build/gi-quality/grilles/fixed/run.json) use Release ZenApp `af981bd65b8c` on an RTX 5080 with hardware tracing, full-resolution screen probes, TAA, threaded RHI and async compute off. Both use the same setup, camera, input and asset hashes. The production and diagnostic TAA modules were the only shader changes. Local artifacts include the exact arguments, frame metadata and validation logs. Replay from the repository root.

```powershell
$case = 'build/gi-quality/grilles/fixed'
& build/x64-windows-msvc-release/bin/ZenApp.exe "--setup=$case/view.zenrender" "--camera-path=$case/walk.json" --windowed --width=2240 --height=1260 --backend=hardware --rhi=threaded --async-compute=0 --gpu-culling=1 --no-ui --fixed-step --warmup-frames=32 --validation=required --taa=1 --frames=130
```

The separate [before](../../build/gi-quality/perfD.json) and [after](../../build/gi-quality/perfE.json) timing sets use the earlier 1920 × 1080 Bistro walk with validation off, 20 warmup frames, 36 still frames and 96 moving frames per run. Across three runs per version, TAA GPU medians were 0.1562–0.1568 and 0.1644–0.1653 ms. Peak allocation stayed at 8993.71 MiB with 41 timed nodes. Node sums were 8.30–8.33 and 8.36–8.56 ms. CPU frame wall medians were 42.93–43.02 and 42.72–43.46 ms. RHI wait medians were 0.178–0.179 and 0.175–0.182 ms. Node sums do not measure frame latency.
