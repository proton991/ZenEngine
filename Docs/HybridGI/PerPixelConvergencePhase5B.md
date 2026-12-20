# Phase 5B · Raw lighting convergence and correctness

**Stopped for review on the Phase 5A build.** Sampling noise fell at all three static cameras. The bright patches reported beside the bollards were absent on inspection. The matched shop stayed darker and foliage stayed brighter than the RTXGI path tracer. Some of the foliage discrepancy involves direct lighting, which GI reconstruction cannot correct. Scene lighting accuracy and motion approval remain open. No engine settings, shaders, defaults or oracle thresholds changed.

[Bollards and components](../../build/per-pixel-diffuse/phase5b/bollards.png) · [Matched pose 7](../../build/per-pixel-diffuse/phase5b/pt7/comparison.png) · [Matched pose 8](../../build/per-pixel-diffuse/phase5b/pt8/comparison.png) · [Measurements](../../build/per-pixel-diffuse/phase5b/report.json)

## What the averages measure

Each eligible diffuse receiver gets one cosine-weighted trial per frame. Specular uses [its own sample](PerPixelSpecularPhase5A.md). The [offline tool](../../Tools/accumulate_gi.py) sums scene-linear RGB in float64, including zero contributions. It writes float32 means before tone mapping. No real-time ray budget was increased. Each checkpoint uses a prefix of the same advancing sequence. A 1,024-frame mean estimates what this configuration produces at a fixed raster position. It retains systematic error, omitted light paths and finite-sample noise.

For each even sample count, split the sequence into two consecutive halves. Report the RMS of half the difference of their means in linear Rec. 709 luminance. The two halves use a deterministic sequence. This statistic describes the observed disagreement without an independence assumption. For blocks, average signed differences inside each complete block before computing RMS.

| View and signal | 64 samples | 256 samples | 1,024 samples | 1,024 samples, 8×8 blocks |
| --- | ---: | ---: | ---: | ---: |
| Pose 7, full HDR | 0.005959 | 0.002514 | 0.001161 | 0.000144 |
| Pose 8, full HDR | 0.005962 | 0.002514 | 0.001160 | 0.000143 |
| Bollard pavement, diffuse | 0.003845 | 0.001711 | 0.000655 | 0.000083 |
| Bollard pavement, specular | 0.007775 | 0.002839 | 0.001224 | 0.000161 |

The 480×384 crop at (832,560) uses the [supplied camera](../../build/per-pixel-diffuse/phase5b/bollards/camera.json) and the original lit Bistro setup at 2240×1260. The pavement selection retains the same 79,649 fully covered receivers as [5A](PerPixelSpecularPhase5A.md). Blocks require 75% support. At 1,024 samples the 8×8 patches centered at (1040,679) and (1040,729) averaged 0.02370 and 0.01857 specular luminance. The manhole cover and individual stones remain visible. There is no matched RTXGI view here. This test cannot establish physical accuracy or motion stability.

## Matched total color

Only the [matched RTXGI path-traced images](PerPixelDiffusePhase2.md#rtxgi-check) supply external reference pixels. Both runs use the non-emitting material package or equivalent emission controls, a uniform environment, the same directional light and 1920×1080 resolution. The two cameras differ by a 0.02-pixel turn. They test repeatability within one scene. Camera centers matched within 0.000004 model units after undoing normalization. RTXGI jitters subpixels and allows eight path vertices. Zen keeps fixed raster coverage with higher bounces off. The comparison includes material, visibility, antialiasing and path depth differences. RTXGI provides total color only.

| Zen minus RTXGI at 1,024 samples, relative to the RTXGI regional mean | Whole frame | Shop | Grilles | Paving | Foliage |
| --- | ---: | ---: | ---: | ---: | ---: |
| Pose 7 | −0.532% | −17.04% | −5.74% | +11.68% | +59.56% |
| Pose 8 | −0.533% | −17.04% | −5.74% | +11.68% | +60.21% |

The four rectangles were fixed using RTXGI before evaluating the candidate. Between 256 and 1,024 samples, Zen's regional differences changed by at most 0.034 percentage points. RTXGI's own regional means moved by less than 0.09% of their final values. The signed regional differences persist while the full-frame average hides their cancellation. The paving shadow contrast measured 0.576 at both Zen poses and 0.567 and 0.565 in RTXGI.

Pixel RMS can be sensitive to a few samples. At pose 8, RTXGI luminance at (993,648) changed from 0.444 at 256 samples to 21.393 at 1,024. That pixel accounts for 89.7% of the squared change across RTXGI's two nested estimates. All pixels were retained. Full-frame pixel RMS between the two renderers was 0.01644 and 0.02217 at poses 7 and 8. At 8×8 it was 0.00788 and 0.00810, well above the observed Zen split RMS. These differences alone cannot establish which renderer is correct.

## Where to investigate

A separate 16-frame replay captured the first 16 sample indices of each matched run. Direct light stayed constant within each replay. Across both crops, 21 of 77,856,768 HDR channel values differed from the corresponding original samples by one binary16 step. The 1,024-frame results above use the original full-resolution captures. The replay supplies diagnostic components only.

- **Shop.** Direct lighting was zero in the pose 7 rectangle. Mean indirect diffuse was 0.02096 and specular was 0.00124. The deficit extends to fully covered surfaces. Check missing bounce energy and material response before changing reconstruction gain.
- **Foliage.** On the dominant front-facing receiver in that rectangle, Zen direct light alone averaged 0.01668 and 0.01679 at the two poses. RTXGI total color at those coordinates averaged 0.00884 and 0.00882. Even restricting to four matching Zen coverage samples, direct light averaged 0.01527 and 0.01521 versus RTXGI totals of 0.00809 and 0.00809. The opposite facing of the same node was darker than RTXGI. These groups use the new path's [receiver keys](../../ZenRender/Shaders/SceneRenderer/receiver_material.glsl) 2503 and 2502. They are a diagnostic subdivision of the original rectangle. Key agreement does not guarantee identical leaf intersections in the two renderers. Compare two-sided shading, alpha coverage and directional shadow visibility before attributing the mismatch to GI.
- **Reconstruction.** Use the raw means and splits to check energy drift introduced by future denoising. Keep diffuse and specular separate. Avoid changing exposure, clamping or GI strength to force agreement with the reference.

## Checks and reproducibility

- [ZenApp pose 7](../../build/per-pixel-diffuse/phase5b/pt7/zen.run.json), [pose 8](../../build/per-pixel-diffuse/phase5b/pt8/zen.run.json) and [bollards](../../build/per-pixel-diffuse/phase5b/bollards/zen.run.json) record Release executable `EC2578234A99`, inputs, settings, camera files and launch arguments. The [shader inventory](../../build/per-pixel-diffuse/specular-review/final/raw/shaders.json) matches 5A. Hardware RT ran on an RTX 5080 with threaded RHI, async compute disabled, windowed native rendering and required Vulkan validation. No validation errors were reported. Filters, histories, TAA, probes, world cache and higher bounces were off. Capture times are unsuitable for performance claims.
- [Capture procedure](GICapture.md#static-raw-convergence) · [launch script](../../build/per-pixel-diffuse/converge_run.py) · [component replay](../../build/per-pixel-diffuse/converge_components.py) · [analysis](../../build/per-pixel-diffuse/converge_analysis.py). The [second reduction](../../build/per-pixel-diffuse/converge_verify.py) re-read every raw payload, summed chunks in reverse order, and reproduced every float32 mean and split exactly. The retained estimates contain input hashes. Recreate the complete sequence in a new directory for another raw reduction. The saved means, first samples and lossless component regions suffice to rerun the analysis.
- [GPU checks](../../build/per-pixel-diffuse/phase5b/gpu.log) passed in all four recording and queue configurations, eight cases total. The [16,384-sample calibration](../../ZenTest/RenderCore/GPU/Modules/HybridGIPassListTests.inl) checks the diffuse PDF, visibility, emission and compact plus residual unit sky. For roughness one, a white conductor's single-scatter response matched `1 − v ln((1 + v) / v)` within 0.001 at view cosines 1 and 0.5. These checks cover the specified shader cases. They cannot validate all Bistro materials. [Runner self-tests](../../build/per-pixel-diffuse/phase5b/unit.log) passed all 28 cases, including [the accumulation tests](../../ZenTest/SelfTests/test_accumulate_gi.py).
