# Cropped GI motion capture

Use the release ZenApp with the same setup, camera path, fixed step and rendering switches as the replay. Add `--capture-gi=x,y,width,height` alongside `--capture=...` and `--capture-frames=...`. For example, select `--capture-frames=123-125,127-128,131-132` with `--capture-gi=416,96,768,672` for consecutive pairs around the stop. Include enough margin for motion across each pair. The rectangle uses zero-based render pixels from the upper left. It must fit inside the view and contain at most 1,048,576 pixels. The device's storage buffer range may impose a smaller limit.

Per-pixel GI capture requires four-sample receiver coverage and fragment storage writes. The option rejects profiling. Each selected frame writes a `.gi.f32` next to the PPM and includes `giCaptureRegion` and `giCaptureComponents` in its JSON. The diagnostic passes write 448 bytes per cropped pixel to each of two reusable buffers. Leave capture disabled for timings.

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

## Compare specular energy by viewing angle

Run [compare_specular_gi.py](../../Tools/compare_specular_gi.py) on two directories with matching ZenApp GI frame names. Use the same scene, camera and light paths, quality settings and sampled frames in both runs. Check build and input hashes separately. The tool checks the per-frame camera, crop, sampling metadata, receiver guides and specular validity. It needs perspective projection and valid deferred specular data in slot 3.

```powershell
build/venv/Scripts/python.exe Tools/compare_specular_gi.py build/reference build/candidate
```

The JSON groups valid samples by zero or nonzero metallic channel, roughness and the dot product of the shading normal with the view direction. Roughness boundaries 0.5, 0.65 and 0.8 start new bins. Angle boundaries 0, 0.2 and 0.5 end bins. The last bin includes values up to normal incidence. The means include zero-radiance trials. `energy_change` is the fractional change in summed linear RGB, or null for a zero reference sum. `rms` is the root mean square channel difference. Inspect sample counts and absolute errors alongside ratios. A crop can expose offsetting changes that disappear in the total, but cannot establish full-frame equivalence.

## Compare diffuse lighting before and after REBLUR

Run [compare_diffuse_gi.py](../../Tools/compare_diffuse_gi.py) on matching, consecutive frames from a fixed perspective camera with static lighting, one sample per lobe and REBLUR enabled. Keep the crop, jitter sequence, geometry and rendering settings fixed across runs. Verify setup and asset hashes in the launch records.

```powershell
build/venv/Scripts/python.exe Tools/compare_diffuse_gi.py build/reference build/candidate
```

The `raw` signal is residual sky plus finite bounce entering REBLUR (19 + 20). The `filtered` signal is the resolved combination before material response (9). The `material` signal includes compact sky and the deferred receiver response (2). Angle bins end at 0, 0.2 and 0.5 for `back`, `grazing` and `oblique`. Larger cosines are `front`.

Energy and RMS include every valid trial, including black samples. Temporal variance uses only raster pixels with a valid observation, the same receiver ID and angle bin, and a shading normal cosine of at least 0.999 against the first frame throughout the sequence. It averages the per-channel population variance over those pixels. Jitter and subpixel movement can contribute. Changes are fractions of the reference. A missing stable population or zero denominator gives a null comparison. Use the reprojection tool below for camera motion.

## Static raw convergence

Use a fixed camera and static scene with `--gi-method=per-pixel-diffuse --gi-diffuse-cache=false --gi-restir=false --gi-denoiser=off --gi-freeze-diffuse-sampling=false --taa=0`. Capture consecutive frames with `--capture-linear-rgb` for full HDR, or use `--capture-gi` for a smaller area with separate lighting components. The [Phase 5B runs](PerPixelConvergencePhase5B.md) used `--capture-frames=5,1021-2044` after four warm-up frames. Frame 5 checks the camera. The sequence starting at frame 1021 covers GI indices 1024–2047.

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
| 10 | Composed HDR before tone mapping and display-space blending, same source as `--capture-linear-rgb` | Reserved (−1) |
| 11 | Shading normal | G-buffer roughness |
| 12 | Geometric normal | Device depth, 1 for sky |
| 13 | Receiver position in scene coordinates | Node and facing ID stored as **uint32 bits** |
| 14 | Previous minus current NDC XY including jitter, previous clip W | G-buffer metallic |
| 15 | Four numeric coverage keys in XYZW, one per raster sample | Fourth key |
| 16, 17 | Raw sky and bounce with NRD off, copies of slots 8 and 9 with REBLUR | 0 when off, −1 with REBLUR |
| 18 | Z indicates observation validity | Reserved |
| 19 | Raw residual sky | Observation validity |
| 20 | Raw diffuse bounce | Hit distance |
| 21 | Raw specular RGB before adding analytic light sources | Original reflection hit tag |
| 22 | Specular YCoCg submitted to REBLUR after the mirror prefilter | Specular reprojection confidence |
| 23 | Diffuse YCoCg returned by REBLUR before edge reconstruction | Diffuse history length |
| 24 | Specular YCoCg returned by REBLUR before edge and mirror reconstruction | Specular history length |
| 25 | sRGB-encoded display RGB at the TAA input | Fraction of the processed prior retained |
| 26 | Previous TAA pixel XY, current horizontal raster jitter | Current vertical jitter |
| 27 | Display-linear history after TAA clipping and before the final blend | View age |

### Per-pixel diffuse

`perPixelSamples` gives the primary ray rate per enabled lobe, either 1, 0.5 or 0.25.
`giSamplingFrame` advances once per submitted frame unless diffuse sampling is frozen.
Each receiver uses the integer part of `giSamplingFrame × perPixelSamples` as its sequence index.
At reduced rates raw slots include reconstructed pixels. With `perPixelReSTIR=true`, the raw
bounce already includes reservoir resampling. For independent trials, use Full with ReSTIR
and denoising disabled.

**REBLUR exception.** When frame metadata has `reblur=true`, slots 8 and 9 hold compact sky
and the reconstructed sum of residual sky and bounce. Add them for total diffuse lighting.
Slots 16 and 17 repeat these outputs with W = −1 because history weights are unavailable.
Slot 18 Z still marks a valid trial. Slots 19 and 20 preserve raw residual sky and bounce.
For this mode only, a traced sky miss writes 65,504 to 20 W. Slots 21–24 are populated when both REBLUR and specular GI are active. Otherwise they remain cleared. Slot 3 still includes the final material response. Use slot 21 W for ray distance and validity. The SDK history lengths in 23 and 24 cannot recover that tag.

The capture variant of `REBLURResolve` reads the prepared reflection and confidence in the same graph as their producers. It records the original trial before updating raw specular storage. The capture uses the existing 28-vector stride. Normal rendering has no extra pass or capture bindings.

TAA writes slots 25–27 when enabled.

Slot 25 measures the immediate prior's blend weight. With a settled view available, the other side of this blend may also include a sample from that older view. Slots 25–27 do not encode its color or weight. They cannot reconstruct the final display from the raw current sample and the immediate prior alone.

On unlit receivers the deferred crop records the entire output as emission and marks irradiances unavailable. The HDR intermediate encodes unlit colors through the inverse tone curve. Exclude these pixels from physical comparisons. Disable indirect diffuse only as a control, since the deferred shader restores unoccluded environment lighting. Slots 16 and 19 exclude compact sky sources when the lighting pass adds them after reconstruction. Bounce already includes the configured indirect gain.

The current [TAA shader](../../ZenRender/Shaders/SceneRenderer/temporal_aa.frag) decodes slot 25's input before spatial reconstruction and blending. Apply the sRGB transfer function in reverse to compare that input with slot 27. Neither color represents scene-linear HDR. Use slot 10 for HDR comparisons. Check the shader manifest for older captures, as versions with encoded history also wrote encoded values to slot 27.

## Tracking

Use the actual render extent from the frame JSON. For receiver correspondence add slot 14 XY times half that extent to the global raster pixel index, then subtract the previous crop origin. Validate each bilinear tap against the previous crop bounds, ID, geometry and projected depth. Mark newly visible pixels separately. Slot 15 keys follow [receiver coverage](../../ZenRender/Shaders/SceneRenderer/receiver_coverage.glsl). Zero denotes sky, one denotes unavailable, and keys starting at 0xff0000 describe another plane on the center node. Coverage stores identities only. Shading runs at pixel frequency.

## Offline comparison

Run [reproject_gi.py](../../Tools/reproject_gi.py) on two consecutive PPM paths with their adjacent JSON and binary files. Omit `--region` for the entire current crop. Omit `--arrays` to report statistics alone.

```powershell
build/venv/Scripts/python.exe Tools/reproject_gi.py view.ppm.frame-123.ppm view.ppm.frame-124.ppm --region 639 630 23 74 --arrays bollard.npz
```

The tool expects perspective views with matching settings and rejects resets or skipped frames. Check the run manifests for matching scene and executable hashes. The output arrays contain current and receiver-reprojected RGB in the order direct, sky, bounce, specular, HDR. Invalid history samples are NaNs. The report measures adjacent-frame linear luma RMS. Lighting changes and view dependence contribute to this residual.

* `accepted_fraction` divides fully matched receiver footprints by valid lit deferred pixels. Every contributing tap needs the same ID, a geometric normal cosine of at least 0.9 and previous clip W within 1.2% of the expected distance. The comparison uses the replay analysis tolerance. It is separate from the shader's history weight.
* `reveal` requires all contributing taps to contain nearer geometry. Other rejections such as crop borders or mixed silhouettes remain unclassified.
