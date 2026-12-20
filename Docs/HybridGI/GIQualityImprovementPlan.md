# GI quality and artifact fixes

**19 December 2026 · Proposed work · ZenEngine / ZenRender**

See the [implementation and verification record](GIQualityResults.md) for measured outcomes, rejected changes and remaining limits. The [GI capture guide](GICapture.md) describes the optional diagnostic buffers and reprojection tool.

The goal is stable, detailed indirect lighting through motion, disocclusion and stops. GI must work independently of temporal anti-aliasing. Keep the GI filter and TAA switches independent and support both together. Preserve authored lights, environment, exposure, material settings and the existing ray budget. No scene-specific overrides.

## Starting evidence

- [Bistro playback](../../build/gi-eval-bistro/Comparison.html) and [run manifest](../../build/gi-eval-bistro/filtered/run.json). The six ZenApp runs use the same release executable, camera path and 1920 × 1080 framebuffer on RTX 5080. Hardware tracing, threaded RHI, async compute off, fixed step and Vulkan validation. BistroExterior.gltf was cooked to BistroExterior.zenasset. The view uses a 56° vertical FOV, the San Giuseppe environment, EV 2.25, filmic mapping and indirect intensity 1.
- [HarborWard playback](file:///E:/Dev/HarborWard-ZenApp/Window-Motion/Comparison.html) and [measurement notes](file:///E:/Dev/HarborWard-ZenApp/Window-Motion/Findings.md). Reuse the forward pass and the slower pass through the same window. At frame 48 the latest TAA change cut the glass RMS error from 27.24 to 3.13 display levels against 32 stationary jittered input captures. Brick contrast rose from 49% to 96% of that reference. These numbers measure image reconstruction, not GI accuracy.
- [Earlier Bistro motion analysis](file:///E:/Dev/Bistro-ZenApp/Shimmer-Motion/Findings.md) and [probe history analysis](file:///E:/Dev/Bistro-ZenApp/Probe-and-Pixel/Findings.md) document the camera and the historical trade-offs. Recheck old findings against current binaries before attributing a regression.

The table gives the percentage of tracked samples with an absolute luma deviation above 5 on a 0–255 scale. Use the difference from the mean of the adjacent frames, with depth validation and the reversal excluded. Real reflection changes and texture aliasing also contribute. The reference tracking depth comes from the matched Bistro replay. Refresh it if projection or geometry changes.

| Bistro crop | GI filter off, TAA off | GI filter on, TAA off | Both on |
| --- | ---: | ---: | ---: |
| Left bollard | 50.84% | 0.95% | <0.01% |
| Right bollard | 47.08% | 0.90% | <0.01% |
| Planter | 30.16% | 0.89% | 0.05% |
| Window sill | 57.90% | 4.22% | 1.09% |
| Distant window | 33.15% | 14.45% | 2.27% |

With both traced GI components disabled the distant window still measured 26.74%. Disabling indirect diffuse restores unoccluded environment shading. Disabling specular GI also changes the reflected lighting. These controls do not isolate direct light or preserve mean brightness. Do not subtract display screenshots to estimate GI.

With GI filtering alone the adjacent stationary-frame RMS was 0.123. At the stop and four and eight frames later RMS against the mean of frames 185–188 was 2.97, 1.71 and 1.24. Both filters together measured 3.08, 2.28 and 1.78 against their own hold. Track detail, time to settle and noise together. A quiet but smeared image is a failure.

## Work order and decision points

### 1. Establish the signal responsible for each defect

1. Save a fresh baseline on the same build for filtered GI alone, both filters, both filters off, diffuse disabled, specular disabled and both GI components disabled. Use the same exposure, pose, GI sequence and raster phase where applicable. Repeat with a 17-frame offset and an additional independent run. Record matched projection, extent, light state and history resets.
2. Capture current and reprojected scene-linear diffuse sky, bounce, specular, direct and total HDR before tone mapping where available. Record coverage, surface ID, depth, normals, roughness, reflection hit distance, motion and accepted history weight for selected frames. Confirm the actual output semantics in `deferred_lighting.glsl`. ZenApp linear RGB alone is the total signal. Use a bounded debug export for missing components and keep it off during timing.
3. Separate sample-dependent noise from repeatable visibility or shading changes using the same pose at different sampling phases. Compare the input and output of the GI filter and TAA independently. Track glass reflections in reflected space as well as by receiving surface. Mark disocclusions separately. Report the accepted pixel fraction.
4. Add small reproducible regression fixtures for a moving reflection on a fixed plane, an occlusion reveal, window bars and alpha-tested foliage. Include motion of an object with a stationary camera, light changes and camera cuts. Extend existing tests where possible.

**Exit** when each target crop has a measured failure mode, a matched baseline, a repeatability estimate and a way to distinguish improved detail from additional noise. Work on the responsible pass first.

### 2. Fix reflection motion and shading changes

- Inspect `glossy_reflection_temporal.glsl`, `screen_probe_reflection_history.glsl`, `screen_probe_gather_specular.glsl` and `temporal_aa.frag`. Glossy GI already tries virtual hit projection for mirrors and reflected correspondence for other lobes. The final TAA resolve uses surface motion and a parallax estimate. Identify where valid reflected motion or hit confidence is lost before adding any new signal.
- Validate hit versus miss transitions, reflected-object motion, world-origin shifts, geometric versus shading normals, lobe overlap, hit distance and previous hit visibility. Compare reflected reprojection with receiver reprojection on planar glass, rough metal and curved bollards.
- Where the evidence shows a benefit, reuse existing hit data to select reflection history or reduce its confidence. For mixed diffuse and specular pixels, carry only the minimum necessary shading-change information into TAA. Avoid moving the entire color history with a reflection. Preserve direct detail and keep the TAA-off path independent.
- Reject incompatible history immediately on genuine reveals. Retain compatible samples continuously across small shifts. Do not add another accumulation pass, arbitrary radiance clamps or more rays to hide variance.

**Check** both HarborWard speeds, the Junction pan, Bistro bollards and the moving-object fixture. Compare glass error, temporal residual, edge contrast, highlight energy and trail length. Keep the frame-48 improvement within repeatability and reduce the remaining slow-motion residual without longer trails.

### 3. Shorten recovery while preserving stationary quality

- Audit `screen_probe_history.glsl`, `screen_probe_pixel_guide.glsl`, `screen_probe_reflection_history.glsl`, `WorldRadianceCacheFeature.cpp` and `TemporalAA.cpp`. Trace effective probe age, shared-sample discount, pixel history support and final TAA age over the same frames. Check that one observation does not earn confidence twice.
- Measure how long displaced lighting persists after stopping. Test one change at a time to disocclusion rejection, history confidence and the transition back to stationary accumulation. Use reprojection validity, sample variance and actual receiver coverage. Keep compatible lighting, discard invalid history and prevent a stationary frame from inheriting mature confidence from a blurred moving view.
- Measure the arrival, +1, +4, +8, +16, +32 and +64 frames against an independently held view. Include a tiny pan, reversal, cut and light toggle. Check first-frame response, bias and steady-state temporal RMS.

**Check** lower stop error at +4 and +8 with each filter combination, stable static contrast and no significant regression in motion or lighting recovery. Do not increase global history limits as a substitute for correct weighting.

### 4. Address thin geometry independently of GI

- Start with the distant window, sill, leaf silhouettes and arch trim with TAA off. Compare coverage, object IDs, depth precision, motion, texture LOD, alpha coverage, normal variance and shadow visibility across the same subpixel camera offsets.
- Inspect `receiver_coverage.glsl`, `forward_tonemap.glsl`, the GBuffer material path and the asset mip generator. Compare resolved coverage and actual per-sample shading on a small diagnostic crop. Look for mismatched centers, a missing thin face, unrelated facets blended by object ID, hard alpha cutoff transitions and specular aliasing.
- Correct the earliest demonstrated cause. Test analytic coverage, coverage-preserving mips or roughness filtering only where warranted. Avoid full-frame supersampling and high-sample fallback tracing. Verify foliage density, window spacing and contact edges against a converged still.

**Check** reduce the 14.45% window and 4.22% sill event rates with GI filtering alone. Verify reductions with GI disabled too, at equivalent coverage. Reject changes that simply remove bars, dim highlights or blur the sill.

### 5. Recover fine detail and check physical accuracy

- Measure local gradients, edge spread, small-feature contrast, brightness bias and overshoot at motion and rest. Use the jittered input, GI-only result and final TAA result to identify which stage loses detail. Narrow spatial support only where geometry and signal confidence justify it. Avoid feeding sharpened output back into history.
- Use the exact Bistro bakery camera, glTF, lights, emissives, sky, material interpretation, roughness and normal textures. Match FOV, exposure, linear units, transforms and output size. Keep the normal sky case primary and use sky-off only for diagnosis.
- Run the separate RTXGI Pathtracer with caches and auto-exposure disabled and accumulation enabled. Compare two increasing sample counts and independent seeds before accepting convergence. Record differences in light units, visibility, BRDF, emission and attainable inputs. The deferred cache-off image is a control. Keep the actual reference immutable.
- Compare like-for-like linear components before the same display transform. Measure indirect energy, shadow-to-lit ratios, contact depth, local contrast and color bleed. Compare albedo-free buffers only when definitions match. Check how indirect intensity influences the transport path before interpreting gain sweeps.

**Check** improve reference error beyond measured run variation without a material, exposure or light override. Mark unmatched comparisons inconclusive. Keep separate conclusions for transport, sampling, reconstruction and display.

## Replay, verification and cost

| Case | Eye | Target |
| --- | --- | --- |
| Bistro walk | −0.005820103, −0.071417585, 0.10377001 | −0.10767008, −0.104646355, 0.020708079 |
| Bistro arch | −0.052295834, −0.06906685, 0.08767488 | 0.081258565, −0.059807584, 0.06635948 |
| Bistro brass | −0.0045942813, −0.07212602, 0.092087984 | −0.12923802, −0.10902123, 0.05362324 |
| HarborWard | 0.36166, −0.033583723, 0.33490756 | 1.7769114, −0.12997232, 0.3241312 |

Use the saved `view.zenrender`, `walk.json`, `run.json`, frame metadata and input and shader hashes. Create a new output folder per revision. For the Bistro replay, copy the original argument list from its manifest and change the capture destination. Keep the fixed step, 32 warmup frames, start at 100, reversal at 112, stop at 124 and hold through 188. HarborWard uses 70° vertical FOV and its saved paths. Verify the measured extents and flags at runtime.

- Use `build/x64-windows-msvc-release/bin/ZenApp.exe` in place with explicit `--setup`. Keep validation on for correctness runs. Verify inline and threaded submission, async compute on and off, fallback and hardware tracing where affected. Manually repeat the marked moves in ZenEditor before sign-off.
- Start with focused CTest unit, GPU and editor cases. Include history reset, TAA bypass, GI toggle, view isolation and reprojection. Run the project PR tier before landing. Keep the full visual suite stopped per the current request. Record which checks remain outstanding and preserve existing oracle thresholds.
- For cost comparisons use matched warmed ZenApp runs, at least three repeats. Report CPU work and waits separately from GPU timestamps, frame latency, peak VRAM, pass count, bandwidth and ray count. Use `Tools/profile_hybrid_gi.py` for Nsight GPU Trace at verified 3840 × 2160. Check bindings, history lifetimes and queue visibility if adding any data.
- Keep a short decision record per change with the hypothesis, isolated input, paired crops, metrics and variance, cost, regressions and rollback point. Keep ground truth, manifests, current evidence and reusable fixtures separate from disposable trial outputs. Never change a reference to accommodate the renderer.
