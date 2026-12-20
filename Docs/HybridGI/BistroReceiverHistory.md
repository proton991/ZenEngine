# Bistro window flicker during camera travel

Keep GI history enabled. Clearing it makes the same view more repeatable in one configuration, yet the image changes much more abruptly between neighboring views. This distinction matters when looking at an out-and-back route.

Local lossless replays cover the [brick windows](../../build/gi-quality/brick/windows/Comparison.html) and [grilles and baskets](../../build/gi-quality/brick/grilles/Comparison.html). Select the history test to compare the original renderer with the GI filter disabled and world cache emptied each frame. The replays and [measurement data](../../build/gi-quality/brick/metrics.json) live in the local build directory.

## What produced the dark pixels

The hardware renderer gathers indirect lighting from screen probes. The GI receiver filter runs independently of the display TAA pass. At 16-pixel spacing, a regular probe can miss a narrow receiver. The adaptive probe used to sample a fixed position inside each 2 × 2 block and favor the largest unsupported patch in its tile. A smaller patch could keep losing. On a frame without a new observation, a partially visible receiver could then lose its last usable diffuse estimate.

On the original brick route with TAA off, we compared 23 matching outbound and return positions. The projection, per-pixel world positions, surface IDs and four coverage keys matched exactly in the diagnostic crops. Direct lighting matched too. In the left window of the upper pair, 7.02% of samples had a diffuse estimate on just one visit. The unsupported visit was 41 display levels darker on average. These pairs accounted for 68% of the squared difference in linear diffuse light in that window. The corresponding share on the separate right-hand window was only 7%. Even valid samples there can estimate different lighting.

Replacing diffuse irradiance with a constant reduced the repeat-view RMS difference from 13.26 to 1.39 levels on the brick route and from 10.90 to 5.88 on the grille route. Holding indirect specular constant too brought both to zero. Moving across a pixel still changed coverage, and the constant controls changed contrast. These are isolation tests, not reference images.

## What changed

- [Placement](../../ZenRender/Shaders/VoxelGI/screen_probe_place.comp) leaves the regular grid fixed. With GI filtering, adjacent 2 × 2 blocks visit their candidate texels in staggered order over four frames. Among surfaces without regular coverage, each surface competes for the existing adaptive slot in proportion to its best candidate's gain. No ray or probe slots were added.
- [Diffuse history](../../ZenRender/Shaders/VoxelGI/screen_probe_history.glsl) carries the validated part of a footprint through a missed observation in an unchanged scene. It keeps the mass proportional to the matched area. The immediate eight neighbors can supply the missing share using the diffuse gather's facet test. More distant taps still require a plane match. History remains subject to motion, identity and depth checks.
- [Rough reflections](../../ZenRender/Shaders/VoxelGI/screen_probe_reflection_history.glsl) use the existing angular lobe weight for same-hemisphere taps on curved surfaces. The tighter shading-normal check still gates cubic interpolation and glossy reflections. The change addresses a separate source of jumps on metal bars.

## History controls

Each percentage below counts dark dips with TAA off. Lower means fewer dips. The brick route includes seven regions and the grille route includes four, weighted by tracked pixel count.

| Control | Brick windows | Grilles and baskets |
|---|---:|---:|
| Original production run | 7.63% | 24.68% |
| GI filter off, world cache warm | 23.23% | 34.06% |
| Probe matching, diffuse and rough receiver history bypassed with spatial processing active | 31.05% | 37.36% |
| GI filter off, world cache cleared every frame | 31.43% | 36.74% |

The [production switch](../../ZenRender/Source/Features/GI/WorldRadianceCacheFeature.cpp) enables the combined filter when either temporal or spatial filtering is requested. The custom setup disabled both, set history lengths to one and retained screen probes. Capture metadata confirmed one probe frame and no receiver filter. This also fixes the probe sampling phase. Simply editing a frame count in the optimal setup does not isolate temporal reuse.

The separate shader control preserved changing sampling phases and spatial processing. It bypassed probe matching and the two receiver histories, leaving the independent glossy path and world cache available. For the last row a temporary ZenApp build invoked the existing world cache initialization pass every frame. We restored the original cache source byte for byte before rebuilding for the matched comparisons.

With the revised shaders and display TAA enabled, turning off the combined GI filter while keeping the world cache warm raised dark dips from 0.064% to 5.05% on the brick route and from 0.069% to 2.25% on the grille route. Both replays include this control.

## Matched production comparisons

The original and revised columns use the same rebuilt Release executable. Each row is a separate launch per version. The history controls above were separate experiments.

| Route | TAA | Dark dips, original → revised | Repeat-view RMS, original → revised |
|---|---|---:|---:|
| Brick, forward first | Off | 7.62% → 4.63% | 13.05 → 8.65 |
| Grilles, forward first | Off | 24.57% → 22.59% | 10.58 → 9.36 |
| Brick, backward first | Off | 8.64% → 5.10% | 12.85 → 8.76 |
| Grilles, backward first | Off | 25.57% → 23.12% | 12.40 → 11.41 |
| Brick, forward first | On | 0.242% → 0.064% | 9.00 → 7.00 |
| Grilles, forward first | On | 0.216% → 0.069% | 5.68 → 5.07 |

With TAA off, the rate of larger dips exceeding 20 levels fell from 1.38% to 0.36% on the brick route and from 3.36% to 2.13% on the grille route. The forward-first dip rate fell in every marked rectangle. The repeat-view RMS still increased on the right window (13.37 → 14.38), the small pot (11.38 → 12.62) and the near grille (6.86 → 7.24). The stationary adjacent-frame RMS rose from 0.207 to 0.237 and 0.183 to 0.208 levels respectively across the two routes.

In separate [GI captures](GICapture.md), the share of tracked samples with zero sky and bounce history mass fell from 7.16% to 0.40% on the brick route and from 3.71% to 0.24% on the grille route. The two grille rectangles alone had 7 such samples out of 234,876. The rest on that route were on the baskets. The isolated right window had zero out of 76,176. Its changing light estimates still need work. Even the constant indirect-light control produced dips on moving edges.

Previously unlit patches became brighter. The moving mean rose from 90.78 to 94.59 on the brick route and from 57.88 to 58.68 on the grille route. These captures have no independent converged lighting reference. They cannot establish absolute radiometric accuracy or rule out every instance of history leaking between adjacent facets.

## Cost

The separate moving Bistro profile used Release ZenApp on an RTX 5080, 1920 × 1080 framebuffer and GI, windowed hardware RT, TAA on, threaded RHI, async compute off, validation off and 20 warm-up frames. The table shows the median of three run medians and their range over moving scene frames 37–132. GPU time sums timestamped passes and does not measure end-to-end latency. The peak allocation was 8,994 MiB in all six runs. See the [original](../../build/gi-quality/perfL.json) and [revised](../../build/gi-quality/perfN.json) measurements.

| Metric in ms | Original | Revised |
|---|---:|---:|
| Sum of GPU passes | 8.330 (8.309–8.331) | 8.584 (8.497–8.667) |
| Diffuse GI filter | 0.560 (0.559–0.562) | 0.637 (0.637–0.638) |
| Rough specular gather | 1.269 (1.267–1.273) | 1.351 (1.348–1.353) |
| Render CPU wall time | 43.10 (42.73–43.13) | 42.83 (42.80–43.37) |
| RHI wait time | 0.178 (0.174–0.179) | 0.178 (0.177–0.184) |

## Reproduction

Both Bistro cameras use a 56° vertical field of view inferred from the supplied screenshots. Each moves 2.4 m along the view direction over 24 frames and returns over 24. The reverse run starts backward. Frame 48 is the starting pose, 72 is the turn and 96 is the return.

| Route | Eye | Target |
|---|---|---|
| Brick | `[-0.26110667, -0.038677055, -0.085495934]` | `[-0.16817337, -0.04459156, 0.0130194165]` |
| Grilles | `[-0.09277433, -0.063816786, 0.06501299]` | `[-0.21065336, -0.06647953, -0.001877205]` |

The [tracker](../../build/gi-quality/brick/pairs.py) projects starting world positions through each camera and samples display luma bilinearly. A dark dip is more than five 8-bit levels below the mean of the preceding and following frames. The turn is excluded. All tracked pixels count, including moving edges, occlusions and changing reflections. This is a stability measure. A dip does not by itself establish a shading error. Repeat-view RMS uses native pixels at 23 matched camera poses. With TAA on, the jitter patterns can differ across visits.

Release ZenApp ran windowed at 2240 × 1260 for framebuffer, rendering and GI, with hardware tracing, threaded RHI, async compute disabled, 32 warm-up frames and Vulkan validation. See the [original manifest](../../build/gi-quality/brick/before/run.json) and [revised manifest](../../build/gi-quality/brick/result/run.json) for the exact arguments and hashes. The two use the same executable, inputs, setup and camera path. To replay with the installed shaders, run from the repository root.

```powershell
$case = 'build/gi-quality/brick/result'
$run = Get-Content -Raw "$case/run.json" | ConvertFrom-Json
$env:DISABLE_VK_LAYER_reshade_2 = $run.env.DISABLE_VK_LAYER_reshade_2
$options = $run.args[1..($run.args.Length - 1)] | Where-Object { $_ -notlike '--capture=*' }
& $run.args[0] @options "--capture=$PWD/build/gi-quality/brick/replay.ppm"
```
