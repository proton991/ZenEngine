# Cropped GI motion capture

Use the release ZenApp with the same setup, camera path, fixed step and rendering switches as the replay. Add `--capture-gi=x,y,width,height` alongside `--capture=...` and `--capture-frames=...`. For example, select `--capture-frames=123-125,127-128,131-132` with `--capture-gi=416,96,768,672` for consecutive pairs around the stop. Include enough margin for motion across each pair. The rectangle uses zero-based render pixels from the upper left. It must fit inside the view and contain at most 1,048,576 pixels. The device's storage buffer range may impose a smaller limit.

Capture supports screen probes and `per-pixel-diffuse`. Both require four-sample receiver coverage and fragment storage writes. The option rejects profiling and ray counting. Each selected frame writes a `.gi.f32` next to the PPM and includes `giCaptureRegion` and `giCaptureComponents` in its JSON. The diagnostic passes write 448 bytes per cropped pixel to each of two reusable buffers. Leave capture disabled for timings.

```python
import json
from pathlib import Path
import numpy as np

path = Path("view.ppm.frame-124.ppm")
m = json.loads(Path(str(path) + ".json").read_text())
x, y, width, height = m["giCaptureRegion"]
pixels = np.memmap(str(path) + ".gi.f32", dtype="<f4", mode="r")
pixels = pixels.reshape(height, width, m["giCaptureComponents"], 4)
receiver_id = pixels[..., 13, 3].view("<u4")
```

## Static raw convergence

Use a fixed camera and static scene with `--gi-method=per-pixel-diffuse --gi-denoiser=off --gi-higher-bounces=off --gi-freeze-diffuse-sampling=false --taa=0`. Capture consecutive frames with `--capture-linear-rgb` for full HDR, or use `--capture-gi` for a smaller area with separate lighting components. The [Phase 5B runs](PerPixelConvergencePhase5B.md) used `--capture-frames=5,1021-2044` after four warm-up frames. Frame 5 checks the camera. The sequence starting at frame 1021 covers GI indices 1024–2047.

Keep `--gi-per-pixel-samples=1` for this workflow. [accumulate_gi.py](../../Tools/accumulate_gi.py) needs one observation per saved frame to split the sequence at sample boundaries. Supply the original `--capture` path and a new output directory.

```powershell
build/venv/Scripts/python.exe Tools/accumulate_gi.py build/static/view.ppm --first 1021 --checkpoints 64 256 1024 --output build/static/estimates
```

Add `--components` for GI crops. The tool checks metadata, constant projection, consecutive indices, payload sizes and finite radiance. Verify scene, asset, executable and shader identities separately. Per-frame metadata cannot detect every animated object or lighting change.

Each `mean-N.npy` stores the mean of the first N scene-linear RGB samples, including zero trials. Each `split-N.npy` stores half the difference between the second and first N/2 sample means. Add or subtract it from the mean to recover each half within float rounding. Its RMS measures disagreement in this sequence. It is not a statistical confidence interval. The arrays are float32 with shape `[height, width, 3]`. Crops add a leading axis for composed HDR, diffuse and specular, in that order. The tool writes `manifest.json` last, with settings and SHA-256 hashes of the raw inputs. Treat missing manifests as incomplete runs.

## Layout

Each pixel has 28 consecutive float4 records in row-major order. Cleared fields are zero when their stage did not run or a sample is absent. The first ten records come from [deferred lighting](../../ZenRender/Shaders/SceneRenderer/deferred_lighting.glsl). Their fourth channel marks validity. They cover opaque deferred receivers only. Slots 0–6 are scene-linear for lit materials.

| Slot | RGB or XYZ | W |
| --- | --- | --- |
| 0 | Opaque direct + diffuse + specular + emission | Valid |
| 1 | Direct lighting after material response | Valid |
| 2 | Total indirect diffuse | Valid |
| 3 | Indirect specular including environment response | Valid |
| 4 | Emission, or display-linear albedo on unlit receivers | Valid |
| 5, 6 | Sky diffuse and bounced diffuse with material, view factor and AO | Valid |
| 7 | Direct irradiance divided by π, unavailable when shadows and BRDF were evaluated together | Valid |
| 8, 9 | Sky and bounce before the diffuse material response | Valid |
| 10 | Composed HDR before tone mapping and display-space blending, same source as `--capture-linear-rgb` | Gathered probe age, −1 for an unsupported receiver |
| 11 | Shading normal | G-buffer roughness |
| 12 | Geometric normal | Device depth, 1 for sky |
| 13 | Receiver position in scene coordinates | Node and facing ID stored as **uint32 bits** |
| 14 | Previous minus current NDC XY including jitter, previous clip W | G-buffer metallic |
| 15 | Four numeric coverage keys in XYZW, one per raster sample | Fourth key |
| 16, 17 | Validated sky and bounce priors after repair and change handling | Fraction of the prior retained in the blend |
| 18 | Sky and bounce masses after update, current observation mass | Local receiver frames |
| 19, 20 | Gathered sky and bounce entering the receiver filter | Original support and probe age respectively |
| 21 | Previous glossy pixel XY, raw hit distance | Glossy age before spatial clamping, zero for no sample |
| 22 | Reflected instance and geometry IDs on hardware mirrors, hardware mirror flag | Accepted bilinear footprint mass before age rejection |
| 23 | Current glossy observation | Escape term |
| 24 | Glossy prior entering temporal accumulation | Fraction of the prior retained before spatial clamping |
| 25 | sRGB-encoded display RGB at the TAA input | Fraction of the processed prior retained |
| 26 | Previous TAA pixel XY, current horizontal raster jitter | Current vertical jitter |
| 27 | Display-linear history after TAA clipping and before the final blend | View age |

### Per-pixel diffuse

`perPixelSamples` records the number of samples per enabled lobe per frame (one in older captures).
`giSamplingFrame` is the first diffuse sample index. It advances by that count per submitted
frame unless diffuse sampling is frozen. At 2–1,024 samples the raw RGB slots report frame means,
including valid zeros, and slot 20 W averages first-hit distances with zero for misses.
The current compact contribution enters once. Temporal counts remain in frames.

When `giMethod = per-pixel-diffuse`, slot 3 includes the final material-applied per-pixel reflection when specular GI is enabled. Slot 10 W is −1. Select diffuse trials with **slot 18 Z**. Include valid zeros for both terms. Sky and bounce use irradiance divided by π before the primary response. All three sky stages include the same current compact sources, which bypass the filter.

| Slots | RGB | W |
|---|---|---|
| 8, 9 | Final sky, bounce | See the shared lighting layout |
| 16, 17 | Temporal sky, bounce | Prior blend weight for each term |
| 18 | Effective sky count, bounce count, current trial validity | Accepted footprint after coverage weighting |
| 19, 20 | Raw sky, bounce | Trial validity, first hit distance |
| 21 | Previous receiver pixel XY, zero | Effective specular count |
| 22 | Current compact specular contribution | Accepted specular support |
| 23 | Raw specular including current sources | Valid trial |
| 24 | Temporal specular including current sources | Prior blend weight |
| 25 | Extra raw bounce from world records, already included in slot 20 | 1 for any match, −1 for misses only, 0 for no lookup |

**REBLUR exception.** When frame metadata has `reblur=true`, slots 8 and 9 hold compact sky
and the reconstructed sum of residual sky and bounce. Add them for total diffuse lighting.
Slots 16 and 17 repeat these outputs with W = −1 because Zen history weights are unavailable.
Slot 18 Z still marks a valid trial. Slots 19 and 20 preserve raw residual sky and bounce.
For this mode only, a sky miss contributes 65,504 to the mean distance in 20 W. The Zen
history counters and slots 21–24 are inactive. Slot 3 still includes the final reflection.

With `roughReflectionSpatial=true`, slot 24 still reports the temporal estimate before spatial filtering. Slot 3 shows the final indirect specular lighting after filtering and material response. Only the residual reflection draws from neighbors. The compact contribution in slot 22 stays at the center receiver.

Slots 21–24 above apply only with `perPixelSpecularHistory=true` and a valid trial in 23 W. They are cleared otherwise. RGB in 22–24 precedes the primary material response. XY in 21 is the previous receiver projection. Reflected hits have no coordinates in these slots. There is no glossy lattice. Use 24 W for actual reuse. With diffuse filtering off, 16–17 repeat the raw trial with zero prior weight. The frame JSON also records `samplingPhase`, `giSamplingFrame`, `freezeDiffuseSampling` and `giHigherBounces`. Older Phase 1 and 2 captures predate the raw and temporal slot additions. Use slots 8, 9 and 18 Z for those runs.

### Screen-probe and TAA diagnostics

Slot 25 measures the immediate prior's blend weight. With a settled view available, the other side of this blend may also include a sample from that older view. Slots 25–27 do not encode its color or weight. They cannot reconstruct the final display from the raw current sample and the immediate prior alone.

On unlit receivers the deferred crop records the entire output as emission and marks irradiances unavailable. The HDR intermediate encodes unlit colors through the inverse tone curve. Exclude these pixels from physical comparisons. Disable indirect diffuse only as a control, since the deferred shader restores unoccluded environment lighting. Slots 16 and 19 exclude compact sky sources when the gather adds them after history. Bounce already includes the configured indirect gain.

The current [TAA shader](../../ZenRender/Shaders/SceneRenderer/temporal_aa.frag) decodes slot 25's input before spatial reconstruction and blending. Apply the sRGB transfer function in reverse to compare that input with slot 27. Neither color represents scene-linear HDR. Use slot 10 for HDR comparisons. Check the shader manifest for older captures, as versions with encoded history also wrote encoded values to slot 27.

## Tracking

Use the actual render extent from the frame JSON. For receiver correspondence add slot 14 XY times half that extent to the global raster pixel index, then subtract the previous crop origin. Validate each bilinear tap against the previous crop bounds, ID, geometry and projected depth. Mark newly visible pixels separately. Slot 15 keys follow [receiver coverage](../../ZenRender/Shaders/SceneRenderer/receiver_coverage.glsl). Zero denotes sky, one denotes unavailable, and keys starting at 0xff0000 describe another plane on the center node. Coverage stores identities only. Shading runs at pixel frequency.

On the screen-probe method, the glossy lattice samples every second pixel on both axes, with sparse observations on rough surfaces. Use slot 21 only where age is positive and slot 24 W to measure temporal reuse. Slot 21 XY and slot 26 XY are global pixel indices with integer centers. The glossy lookup may select the reflected position or fall back to the receiver. Use slot 22 for hardware mirror visibility checks and compare both correspondences. A sampled miss can have zero distance and a positive age. Check the frame's history reset and filter flags before interpreting any coefficient. TAA samples display colors and compensates for jitter internally. Comparing the lighting channels requires consecutive captures from the same run.

## Offline comparison

Run [reproject_gi.py](../../Tools/reproject_gi.py) on two consecutive PPM paths with their adjacent JSON and binary files. Omit `--region` for the entire current crop. Omit `--arrays` to report statistics alone.

```powershell
build/venv/Scripts/python.exe Tools/reproject_gi.py view.ppm.frame-123.ppm view.ppm.frame-124.ppm --region 639 630 23 74 --arrays bollard.npz
```

The tool expects perspective views with matching settings and rejects resets or skipped frames. Check the run manifests for matching scene and executable hashes. The output arrays contain current and receiver-reprojected RGB in the order direct, sky, bounce, specular, HDR. Invalid history samples are NaNs. The report measures adjacent-frame linear luma RMS. Lighting changes and view dependence contribute to this residual.

* `accepted_fraction` divides fully matched receiver footprints by valid lit deferred pixels. Every contributing tap needs the same ID, a geometric normal cosine of at least 0.9 and previous clip W within 1.2% of the expected distance. The comparison uses the replay analysis tolerance. It is separate from the shader's history weight.
* `reveal` requires all contributing taps to contain nearer geometry. Other rejections such as crop borders or mixed silhouettes remain unclassified.
* `paired` compares the receiver and the shader-selected glossy coordinate on the same accepted samples with positive history weight. The final specular signal is sampled at shading resolution. Hardware mirrors additionally require a matching reflected instance and geometry on the previous glossy lattice. `hit_change` flags mismatched hits or hit/miss transitions with no matching hit among available same-plane taps.
* The glossy comparison includes receiver fallbacks, which can yield zero average shift. A lower residual on surviving samples alone cannot establish better handling of rejected samples.

For a **static planar receiver**, add `--planar-roughness 0.1` to compare an independent reflected coordinate for roughness below 0.1. Choose a crop on a single plane. This estimate assumes a stationary scene and uses the current perspective ray through the receiver. For a finite hit, it extends that ray by the observed glossy distance and projects the virtual point into the previous raster. For a miss, it projects the direction at infinity. Both use previous raster jitter. The report groups hits and misses separately, including samples where the shader rejected history.

The estimate requires agreement between the shading and geometric normals at the current point and between the two shading normals across frames (cosine above 0.999). Previous taps must have the same receiver ID, satisfy the roughness limit and lie within 0.3% of expected clip W along the current normal. These are analysis thresholds. The stochastic hit distance can differ from the central ray distance, and rough reflections lack a reflected-object ID check. Compare the reported count to `eligible` before interpreting a residual.
