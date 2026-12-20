# Per-pixel diffuse GI · Phase 1

The [raw diffuse image](../../build/per-pixel-diffuse/views/raw-diffuse-11.png) shows fine grain across the café walls, particularly in the shadowed archway. The [matched viewer](../../build/per-pixel-diffuse/comparison.html) compares screen probes with the new path for frames 10–12. Select **Native pixels** to avoid downsampling the noise. The [sky](../../build/per-pixel-diffuse/views/raw-sky-11.png) shows sparse escapes and bright sunlit surfaces. The [bounce](../../build/per-pixel-diffuse/views/raw-bounce-11.png) carries much of the color on the shaded façades.

**Decision.** The raw signal is ready for the next investigation in the [plan](PerPixelDiffuseGIPlan.md). Moving diffuse changes average down faster across neighboring pixels, which supports spatial sharing as one contributor to the old patches. Absolute 8 × 8 changes and reversal counts increased. Different ray budgets and sampling locations prevent isolating interpolation as the cause. This experiment does not establish a flicker fix or justify changing the default.

## Matched measurement

The [archived screen-probe replay](../../build/bistro-flicker/moving-mesh/zen.run.json) and [new ZenApp replay](../../build/per-pixel-diffuse/raw/zen.run.json) use the same Bistro setup, camera path, fixed step and phase 0. The builds differ. Both rendered at 2240 × 1260, windowed, with hardware RT, threaded recording and async compute off. The new run used an RTX 5080 with Vulkan validation enabled. Each used current-frame world lighting with GI histories, filtering, cache reuse and TAA off. The comparison covers rows 410–857 only.

Camera matrices matched. Direct lighting, specular, emission, receiver geometry, motion, coverage and glossy observations matched bit for bit across all three crops (slots 1, 3, 4, 11–15 and 21–23). Raw diffuse recorded 979,552 / 979,840 / 980,132 valid trials. Both irradiance terms were finite and zero outside those trials.

The table gives RMS of signed changes between adjacent frames after motion reprojection. Average the signed change within a block before taking RMS. Sky and bounce are linear luminance of irradiance divided by π. Diffuse includes material response and AO. Display uses final luma on a 0–255 scale. The ratio measures how much pixel-scale variation survives averaging at 8 × 8.

| Signal | Method | Pixel | 8 × 8 | 16 × 16 | 8 × 8 / pixel |
|---|---|---:|---:|---:|---:|
| Sky | Probes | 0.01514 | 0.00624 | 0.00461 | 41.2% |
| Sky | Raw | 0.21674 | 0.02695 | 0.01310 | 12.4% |
| Bounce | Probes | 0.01198 | 0.00991 | 0.00908 | 82.7% |
| Bounce | Raw | 0.16840 | 0.02332 | 0.01194 | 13.8% |
| Diffuse | Probes | 0.00469 | 0.00345 | 0.00288 | 73.4% |
| Diffuse | Raw | 0.06880 | 0.00911 | 0.00461 | 13.2% |
| Display | Probes | 7.65 | 6.06 | 5.35 | 79.3% |
| Display | Raw | 50.35 | 7.62 | 4.96 | 15.1% |

There were 1,235,058 pixel comparisons, 13,479 valid 8 × 8 blocks and 2,933 valid 16 × 16 blocks over two steps. A reversal requires opposite changes of at least ten display levels each way over three frames. At 8 × 8 the baseline reproduced **175 / 5,822 (3.01%)** and raw reached **276 / 5,822 (4.74%)**. At 16 × 16 the counts were **30 / 1,192 (2.52%)** and **15 / 1,192 (1.26%)**.

Across fully covered receivers common to both methods within each frame, mean linear sky changed from 0.06664 to 0.06719 and mean bounce from 0.06091 to 0.06253. Mean diffuse changed from 0.02978 to 0.03034 while mean display luma fell from 92.36 to 75.37. The raw output looks darker. Nonlinear display mapping makes displayed means sensitive to the large single-sample variance. This short run cannot establish unbiased energy.

## Reproduction and limits

- [Measurement code](../../build/per-pixel-diffuse/measure.py) and [results](../../build/per-pixel-diffuse/metrics.json) use the same intersection for both methods. Every contributing tap must match the receiver ID, have normal cosine ≥ 0.9 and agree in clip W within 1.2%. Require full four-sample receiver coverage, positive baseline support and a valid raw trial. Blocks need ≥ 75% support. Median motion on accepted pairs was 7.30 pixels.
- For 10→11 and 11→12 respectively, 616,449 and 618,609 pixels passed. Newly visible counts were 1,636 and 1,527. Other reprojection rejections were 247,864 and 246,220. Mixed coverage excluded 133,667 and 133,297 more, and diffuse ineligibility excluded 3,636 and 3,594.
- [ZenApp arguments and hashes](../../build/per-pixel-diffuse/raw/zen.run.json), [shader hashes](../../build/per-pixel-diffuse/raw/shaders.json), [crop metadata](../../build/per-pixel-diffuse/raw/view.ppm.frame-11.ppm.json) and [lossless archive](../../build/per-pixel-diffuse/raw/archive.json) are local build artifacts. The prior setup, camera path and input manifest hashes were checked, along with asset sizes and timestamps. The signal previews use the same fixed Bistro tone curve. Final display images use ZenApp output directly.
- To remeasure locally, run `baseline.py`, `pack.py --restore` and `measure.py` from `build/per-pixel-diffuse` using the build virtual environment. The [capture layout](GICapture.md) explains the raw trial mask.
- Focused checks passed for settings, startup, UI, shader reflection, and the GPU pass list with inline and threaded execution and async compute on and off. Shader validation covered the new trace, shade, support and shared hit-lighting variants. Full playback, reference-quality comparison and performance evaluation remain open.
