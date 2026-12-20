# Bistro GI and TAA during camera motion

19 December 2026 · [Play six paired sequences](../../build/gi-quality/bistro2/Comparison.html) · [Previous results](GIQualityResults.md) · [Capture protocol](GICapture.md)

The [window grille and basket follow-up](BistroGrilles.md) uses the revision measured here as its baseline and updates the fractional resampling filter and settled-view weighting.

The largest improvement is on the arch sidestep. The café turn exposes a remaining problem with moving reflections. Start with those two clips. The player shows lossless 384 × 240 crops at fixed screen positions. The numbers below track features as they move.

## Matched motion

A jump occurs when tracked display luma differs from the mean of its two temporal neighbors by more than five 8-bit levels. Lower rates indicate steadier shading but can also reflect blur. The worst tile is the same 120 × 120 region in both versions, selected by the highest baseline rate among tiles with over 45% valid tracks.

| Camera move | Valid | Jump rate, before → after | Worst tile | Edge strength at turn | RMS eight frames after stop |
|---|---:|---:|---:|---:|---:|
| Arch, 84 cm right | 87.4% | 0.546 → 0.200% | 3.79 → 0.85% | 0.819 → 0.843 | 2.09 → 1.67 |
| Canopy, 9° yaw and 3° up | 89.1% | 0.691 → 0.452% | 4.57 → 3.31% | 0.691 → 0.688 | 2.83 → 2.27 |
| Storefront, 24 cm forward and 25 cm left | 83.4% | 0.343 → 0.217% | 4.02 → 2.65% | 0.772 → 0.770 | 2.55 → 2.20 |
| Café, 62 cm forward, 40 cm right and −4° yaw | 76.8% | 0.850 → 0.578% | 12.48 → 12.45% | 0.759 → 0.742 | 2.46 → 2.09 |
| Façade, 1.2° yaw and −0.36° tilt | 98.0% | 0.181 → 0.134% | 3.91 → 3.15% | 0.692 → 0.696 | 2.42 → 2.09 |

The [five paths](../../build/gi-quality/bistro2/routes.py) start moving after frame 48, turn at 72 and return at 96. The [tracker](../../build/gi-quality/bistro2/measure.py) reprojects every third pixel in each direction from frame 48 and samples bilinear luma. Both builds use the same mask. All three samples must be visible, excluding the reversal. Rotation needs only the camera transform. For translations, all four taps must match projected inverse depth within 1.2% using [separate unjittered captures](../../build/gi-quality/bistro2/depth).

[Detail measurements](../../build/gi-quality/bistro2/detail.py) use independent eight-frame stationary averages at the [turn](../../build/gi-quality/bistro2/turn) and [stop](../../build/gi-quality/bistro2/rest) from the prior build. Edge strength is the projection of the moving image gradients onto the strongest tenth of reference gradients, normalized to one for equal response. RMS uses full-frame display luma. These references measure agreement with a settled view, including any bias in that view.

On the [original walk](../../build/gi-quality/matched/taa), frames 100–124 excluding the turn, distant window jumps fell from 1.716% to 1.310% and sill jumps from 1.268% to 0.944%. Window results repeated at 1.703 → 1.371%, with a 17-frame offset at 2.042 → 1.545%, and with GI phase alone changed at 1.644 → 1.299%. Full-frame RMS against the [held camera](../../build/gi-quality/matchedhold/taa) fell from 3.96 to 3.54 on arrival and 2.25 to 1.86 eight frames later. With TAA off, window jumps measured 13.93 → 13.85% and sill jumps 4.09 → 4.11%.

## Where the café still flickers

[39,463 matched glass samples](../../build/gi-quality/bistro2/glass/mirror.json) across 24 frame pairs show 6.27 pixels of median separation between surface motion and predicted reflected motion. The [diagnostic](../../build/gi-quality/bistro2/mirror.py) extends the view ray beyond the glass by the captured glossy hit distance and checks object identity at both projected positions. Tracking the receiver gives pairwise RMS of 10.76 → 10.81 levels. Tracking the virtual point gives 3.97 → 3.99. Both measures are essentially unchanged. The glass lost some edge strength. Reflection motion explains much of the receiver error, while occlusion, hit changes and interpolation still affect the estimate.

## Reconstruction changes

The local UE5 study used revision `821fa3e7e3e5`. TSR's `TSRDetectThinGeometry.usf`, `TSRShadingAnalysis.ush`, `TSRRejectShading.usf`, `TSRUpdateHistory.usf` and `TemporalSuperResolution.cpp` separate thin-feature evidence, shading rejection and older history selection. `LumenScreenProbeGatherTemporal.usf` handles indirect lighting confidence separately. Zen keeps GI filtering independent and adapts these ideas in its native-resolution TAA pass.

- The [shader](../../ZenRender/Shaders/SceneRenderer/temporal_aa.frag) reuses nine cubic history taps for a nonnegative luma estimate matched to the jittered current footprint. Both estimates have variance ⅓ pixel² per axis. Local contrast and roughness guide history rejection. Static perspective views use projected separation to distinguish disocclusion from changing coverage on thin geometry.
- Matte surfaces share the motion footprint across axes. Glossy surfaces retain more current shading. Fractional resampling still refreshes detail. Weakening that refresh lowered storefront jumps to 0.148% but reduced edge strength to 0.728.
- [TemporalAA](../../ZenRender/Source/Features/TemporalAA.cpp) retains one settled view after 16 stationary intervals by rotating a spare RGBA16F image on accepted submission. Reprojection tests overlap, scale, shading and view dependence. The old view contributes at most one extra observation and fades during 16 stationary frames. History resets and scene or lighting changes invalidate it. Allocation failure leaves ordinary two-image TAA available. Directly mixing the older view after resolve raised canopy jumps to 2.62% in a discarded trial.

## Cost and reproduction

RTX 5080, Release ZenApp, windowed 1920 × 1080 framebuffer and GI, hardware tracing, threaded RHI and async compute off. [Before](../../build/gi-quality/bistro2/before) and [after](../../build/gi-quality/bistro2/final) manifests contain exact arguments and hashes. Executable prefixes were `d7afdb57cdc6` and `af981bd65b8c`. Only the production and capture TAA shader binaries changed. Vulkan validation was enabled for quality runs.

[Before](../../build/gi-quality/perfB.json) and [after](../../build/gi-quality/perfD.json) timing runs used validation off, 20 warmup frames, 36 held frames and 96 moving frames. Across three runs per build, median TAA GPU time rose from 0.1091–0.1094 to 0.1562–0.1568 ms. Peak GPU allocation rose from 8976.84 to 8993.71 MiB. Both used 41 timed nodes and the same ray budget. Node sums were 8.26–8.32 and 8.30–8.33 ms. These sums do not measure end-to-end latency. CPU frame wall medians were 43.05–43.14 and 42.93–43.02 ms, including RHI wait medians of 0.177–0.188 and 0.178–0.179 ms respectively.

Replay from the engine root using the local artifacts. Change `trees` to `arch`, `street`, `cafe` or `facade` for the other new routes.

```powershell
$case = 'build/gi-quality/bistro2/final/trees'
& build/x64-windows-msvc-release/bin/ZenApp.exe "--setup=$case/view.zenrender" "--camera-path=$case/walk.json" --windowed --width=1920 --height=1080 --backend=hardware --rhi=threaded --async-compute=0 --gpu-culling=1 --no-ui --fixed-step --warmup-frames=32 --validation=required --taa=1 --frames=162
```
