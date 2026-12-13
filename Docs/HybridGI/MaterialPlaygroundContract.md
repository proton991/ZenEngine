# Material & Lighting Playground Physical Contract

This document defines the exact surface, interface, and unit contract shared by ZenEngine's hardware ray-traced material paths, analytical closed-form checks, and the CUDA Mitsuba 3 reference ([material_playground_reference.py](../../tools/material_playground_reference.py), [ground_truth_mitsuba.py](../../tools/ground_truth_mitsuba.py)) for Sections 3â€“5 of [HWRTMaterialAndGICleanupPlan.md](HWRTMaterialAndGICleanupPlan.md).

## 1. Coordinate System and Normalized World Units

- ZenEngine normalizes imported glTF geometry to a unit cube centered at `normalizationCenter` with scalar `m_sceneUnitScale = 1 / maxExtent`.
- Ray-traced path lengths (`t_exit - t_enter`) are measured in normalized world space. `MaterialBuffer` stores `volumeIridescence.y = attenuationDistance * m_sceneUnitScale` (with `0.0` encoding infinite attenuation distance). Therefore `distance / (attenuationDistance * m_sceneUnitScale)` is scale-invariant and equals physical meters divided by physical `attenuationDistance`.
- Thin-slab approximations (e.g., raster refraction fallback or diffuse transmission through a single sheet) use `thickness * modelScale`, where `modelScale` is the node's normalized world scale (`rawScale * m_sceneUnitScale`).
- Physical light intensities in `.zenrender` and `SceneLight` follow inverse-square point/spot falloff in normalized world space (`radiance = color * intensity / d^2`) and unit-direction directional radiance (`radiance = color * intensity`).

## 2. Alpha Coverage, Sidedness, and Resting Decals

For a ray hitting a triangle with evaluated base/diffuse color `albedo = (rgb, alpha)`:

1. **`AlphaMode::Opaque` (`surfaceProperties.y == 0`)**: coverage $c = 1$.
2. **`AlphaMode::Mask` (`surfaceProperties.y == 1`)**: coverage $c = 1$ if $\alpha \ge \text{alphaCutoff}$, else $c = 0$ (ray ignores hit).
3. **`AlphaMode::Blend` (`surfaceProperties.y == 2`)**: coverage $c = \operatorname{clamp}(\alpha, 0, 1)$.
   - **Freestanding blend layers** (including low-alpha layers with $\alpha < 0.5$) remain in the BLAS as non-opaque geometry and attenuate straight rays by $(1 - c) + c \cdot T_{\text{optical}}$.
   - **Resting coplanar decals** â€” non-transmissive `AlphaMode::Blend` primitives (`transmission == 0`, `diffuseTransmission == 0`) whose triangles rest coplanarly against an opaque surface within `min(0.05 * m_sceneUnitScale, 0.005)` with `|dot(n_decal, n_opaque)| >= 0.85` (such as New Sponza's `dirt_decal` at `alpha = 0.35`) â€” are excluded from shadow/GI BLAS occlusion so they neither falsely darken the opaque wall beneath them nor incur any-hit cost on opaque surfaces.
4. **Sidedness (`doubleSided`)**:
   - Both faces of single-sided geometry intersect shadow and GI rays (`eDisableTriangleCulling`), preventing light leaks into closed single-sided shells and enabling front-entry / back-exit tracking on closed volumes.
   - For closed volumes (`thickness > 0`), geometric normal orientation relative to the ray determines entry (`dot(rayDir, geomNormal) < 0`) vs exit (`dot(rayDir, geomNormal) > 0`).

## 3. Dielectric Fresnel and Interface Transmittance Contract

For an interface crossing with incident ray direction $\omega$, geometric normal $N_g$, and $\cos\theta = |\omega \cdot N_g|$:

- `infiniteIor = (ior == 0.0)`; $F_{0,\text{diel}} = 1$ if `infiniteIor` else $\left(\frac{\max(\text{ior}, 1) - 1}{\max(\text{ior}, 1) + 1}\right)^2$.
- $F_0 = \min(F_{0,\text{diel}} \cdot \text{specularColor}, 1) \cdot \text{specularWeight}$.
- $F_{90} = \min(\text{specularColor}, 1) \cdot \text{specularWeight}$ if `infiniteIor` else $\text{specularWeight}$.
- Straight shadow transmission uses Schlick Fresnel, $F(\cos\theta) = F_0 + (F_{90} - F_0)(1 - \cos\theta)^5$. Raster surface lighting blends the thin-film response when iridescence is enabled. Secondary-hit reflectance approximates that response at normal incidence. The straight shadow beam omits thin-film interference.
- Clearcoat top layer: $F_{\text{coat}}(\cos\theta) = 0.04 + 0.96(1 - \cos\theta)^5$, top-coat transmission $T_{\text{coat}} = 1 - \text{clearcoat} \cdot F_{\text{coat}}$.

### 3.1 Thin-Walled Surfaces (`thickness == 0`)

A thin-walled transmissive surface crosses **1 interface** along a ray:

$$T_{\text{thin}}(\cos\theta) = (1 - c) + c \cdot \text{transmission} \cdot (1 - m) \cdot \text{albedo.rgb} \cdot (1 - F(\cos\theta)) \cdot T_{\text{coat}}(\cos\theta)$$

Examples at normal incidence ($\cos\theta = 1$, `ior = 1.5`, $F_0 = 0.04$, `metallic = 0`, `clearcoat = 0`, `alpha = 1`):
- Clear thin glass (`baseColor = (1, 1, 1)`, `transmission = 1`): $T = 0.96$.
- Tinted thin glass (`baseColor = (0.25, 0.85, 0.95)`, `transmission = 1`): $T = (0.24, 0.816, 0.912)$.
- Stacked thin panes A and B (straight transmission): $T_{AB} = T_A \cdot T_B = T_{BA}$ (order-invariant).
- Grazing clear thin glass at $70^\circ$ ($\cos 70^\circ = 0.34202$): $F = 0.04 + 0.96(1 - 0.34202)^5 = 0.15867$, $T = 0.84133$.

### 3.2 Closed Volumes (`thickness > 0`)

A closed transmissive volume crosses **2 interfaces** (entry + exit) along a straight ray and absorbs according to Beerâ€“Lambert over the exact world-space interior distance $d$:

$$A(d) = \begin{cases} \text{attenuationColor}^{\,d / (\text{attenuationDistance} \cdot m_{\text{sceneUnitScale}})}, & \text{attenuationDistance} > 0 \\ (1, 1, 1), & \text{attenuationDistance} = 0 \end{cases}$$

Each crossing applies the square root of the surface tint and transmission factor. With coverage $c$, the interface multiplier is $(1-c) + c\sqrt{\text{transmission}(1-m)\,\text{albedo.rgb}}(1-F)T_{\text{coat}}$. Two fully covered faces apply the full tint. A ray starting or ending inside crosses one face and takes its square root once. Partial coverage is evaluated independently at each face.

Beer–Lambert attenuation uses the distance traveled inside the medium, including a segment from an interior ray origin to its exit or from its entry to an interior light.

- **Local lights tracing light â†’ receiver** (`hardware_visibility.glsl`): reversing the ray direction swaps entry and exit geometrically while traversing the exact same interior segment $[t_1, t_2]$ and encountering the exact same interface angles $|\omega \cdot N_g|$, yielding identical RGB transmittance in both directions.

Examples at normal incidence (`ior = 1.5`, `baseColor = (1, 1, 1)`, `transmission = 1`):
- Thick clear slab (`attenuationDistance = inf`): $T = (1 - 0.04)^2 = 0.9216$.
- Beerâ€“Lambert slab (`d = 0.30 m`, `attenuationDistance = 0.30 m`, `attenuationColor = (0.2, 0.85, 0.4)`): $T = 0.9216 \times (0.2, 0.85, 0.4) = (0.18432, 0.78336, 0.36864)$.

### 3.3 Diffuse Transmission (`KHR_materials_diffuse_transmission`)

- On straight direct shadow rays, pure diffuse transmission (`transmission == 0`, `diffuseTransmission > 0`) blocks the delta direct beam ($T_{\text{direct}} = 0$), matching an unbiased physical path tracer where a Lambertian transmitter scatters into the opposite hemisphere rather than transmitting a collimated beam.
- On secondary/GI rays (`ScreenProbeTrace`, `WorldCacheTrace`, `GlossyReflections`) and primary forward shading (`forward_material.glsl`), a hit on a diffuse-transmitting surface evaluates lighting from the opposite hemisphere (`-N`) weighted by $(1 - F)(1 - m)(1 - \text{transmission}) \cdot \text{diffuseTransmissionColor} \cdot \text{diffuseTransmission} / \pi \cdot A(d_{\text{slab}})$.

### 3.4 Approximations and Known Scope Boundaries

- **Straight-line shadow rays vs refractive caustics**: Direct shadow rays evaluate exact straight-line Fresnel + Beerâ€“Lambert transmittance without refractive ray bending or caustic focusing. Refractive bending and dispersion appear in primary forward refraction and specular/glossy ray continuations; curved-glass caustic focusing is tracked as an explicit gap against the Mitsuba path-traced reference.
- **Bounded continuation depth**: Secondary GI/reflection rays continue through up to 4 transmissive/blended layers (carrying RGB throughput) before terminating, and transmissive hits do not write into or pollute opaque world-cache cells.
- **Compute/voxel fallback (`light_visibility_cache.glsl`)**: Preserved without regression; chromatic RGB transmittance targets the hardware ray-traced paths (inline ray query, RT pipeline any-hit/closest-hit, and SER hit-object traversal).

## 4. Isolated-Light Measurement Protocol

For every isolated-light receiver check:
1. Capture linear receiver irradiance (`LightingCapture` component `7` = `D_direct`, and component `0` = `L_total`, or `--capture-linear-rgb` `.rgb.f32` for moving replays) with the test light **off** (`E_off`), **unobstructed** (`E_open`), **behind glass/filter** (`E_test`), and **behind metal/opaque** (`E_opaque`).
2. Compute measured RGB transmittance ratio after subtracting the light-off floor:
   $$T_{\text{meas}} = \frac{E_{\text{test}} - E_{\text{off}}}{E_{\text{open}} - E_{\text{off}}}$$
3. Compare $T_{\text{meas}}$ against analytic closed-form transmittance $T_{\text{analytic}}$ (tolerance locked per test) and converged CUDA Mitsuba 3 reference renders.

## 5. Lean Renderer Baseline Failures (Pre-Section 4)

Measured on the lean checkpoint (`2fd6c371` + Section 3 harness) with release `ZenApp.exe` (`--ground-truth`, HW RT pipeline, `normalMaps=false`, isolated test light per view) against analytic closed-form values and the CUDA Mitsuba contract tracer (`analytic_vs_mitsuba == 0.0000` on all 25 bays; artifacts in `build/checks/material-playground/lean-baseline-pipeline/`):

| Playground Bay / Lantern Sample | Lean Measured RGB | Analytic & Mitsuba Contract RGB | Max Abs Error | Failure Mode |
| --- | --- | --- | ---: | --- |
| `bay_unobstructed` / `bay_opaque_control` | `[1.0, 1.0, 1.0]` / `[0.0, 0.0, 0.0]` | `[1.0, 1.0, 1.0]` / `[0.0, 0.0, 0.0]` | `0.0000` | Control passes |
| `bay_thin_clear` | `[0.0, 0.0, 0.0]` | `[0.96, 0.96, 0.96]` | `0.9600` | Thin clear glass blocks 100% of direct light |
| `bay_thin_tinted` | `[0.0, 0.0, 0.0]` | `[0.24, 0.816, 0.912]` | `0.9120` | Chromatic thin glass blocks 100% of direct light |
| `bay_thin_rough` | `[0.0, 0.0, 0.0]` | `[0.912, 0.9408, 0.96]` | `0.9600` | Rough thin glass blocks 100% of direct light |
| `bay_stacked_ab` & `bay_stacked_ba` | `[0.0, 0.0, 0.0]` | `[0.27648, 0.58061, 0.18432]` | `0.5806` | Stacked thin panes block 100% of direct light |
| `bay_slab_clear` | `[0.0, 0.0, 0.0]` | `[0.9216, 0.9216, 0.9216]` | `0.9216` | Closed 2-interface slab blocks 100% |
| `bay_slab_beer` | `[0.0, 0.0, 0.0]` | `[0.18432, 0.78336, 0.36864]` | `0.7834` | Closed Beerâ€“Lambert slab blocks 100% |
| `bay_tilted_grazing` (70Â°) | `[0.0, 0.0, 0.0]` | `[0.8416, 0.8416, 0.8416]` | `0.8416` | Grazing Fresnel glass blocks 100% |
| `bay_blend_50_open` | `[0.0, 0.0, 0.0]` | `[0.5, 0.5, 0.5]` | `0.5000` | `AlphaMode::Blend` at 0.5 treated as hard binary opaque |
| `bay_blend_35_free` | `[1.0, 1.0, 1.0]` | `[0.65, 0.65, 0.65]` | `0.3500` | Low-alpha freestanding blend dropped by 0.5 cutoff |
| `bay_resting_decal` | `[1.0, 1.0, 1.0]` | `[1.0, 1.0, 1.0]` | `0.0000` | Must remain `1.0` after fixing freestanding blend |
| `bay_opaque_alpha_trans_right` | `[0.0, 0.0, 0.0]` | `[0.96, 0.96, 0.96]` | `0.9600` | Opaque alpha + `transmissionTexture=1` blocked |
| `bay_scaled_slab` | `[0.0, 0.0, 0.0]` | `[0.27648, 0.4608, 0.87552]` | `0.8755` | Scaled closed volume blocked |
| `bay_moving_pane` | `[0.0, 0.0, 0.0]` | `[0.24, 0.816, 0.912]` | `0.9120` | Tinted pane blocked |
| `lantern/through_glass` | `[0.0, 0.0, 0.0]` | `[~0.96, ~0.96, ~0.96]` | `0.9600` | Authored glass pane blocks point light inside lantern |
| `lantern/behind_metal_bar` & `behind_nearby_emissive` | `[0.0, 0.0, 0.0]` | `[0.0, 0.0, 0.0]` | `0.0000` | Opaque metal bar and nearby emissive control stay occluded |

## 6. Post-Section 4 Verified Results

Measured after Section 4 hardware RT material fixes using release `ZenApp.exe` (`--ground-truth`, isolated test light per view) across all three hardware RT execution paths â€” RT pipeline (`fixed-pipeline`), inline ray query (`fixed-inline`), and RT pipeline with `--hybrid-hit-stream` (`fixed-hit-stream`, artifacts under `build/checks/material-playground/`):

| Playground Bay / Lantern Sample | Fixed Pipeline RGB | Fixed Inline RGB | Fixed Hit-Stream RGB | Analytic & Mitsuba Contract RGB | Max Abs Error |
| --- | --- | --- | --- | --- | ---: |
| `bay_unobstructed` / `bay_opaque_control` | `[1.0, 1.0, 1.0]` / `[0.0, 0.0, 0.0]` | `[1.0, 1.0, 1.0]` / `[0.0, 0.0, 0.0]` | `[1.0, 1.0, 1.0]` / `[0.0, 0.0, 0.0]` | `[1.0, 1.0, 1.0]` / `[0.0, 0.0, 0.0]` | `0.0000` |
| `bay_thin_clear` | `[0.96, 0.96, 0.96]` | `[0.96, 0.96, 0.96]` | `[0.96, 0.96, 0.96]` | `[0.96, 0.96, 0.96]` | `0.0000` |
| `bay_thin_tinted` | `[0.24, 0.816, 0.912]` | `[0.24, 0.816, 0.912]` | `[0.24, 0.816, 0.912]` | `[0.24, 0.816, 0.912]` | `0.0000` |
| `bay_thin_rough` | `[0.912, 0.9408, 0.96]` | `[0.912, 0.9408, 0.96]` | `[0.912, 0.9408, 0.96]` | `[0.912, 0.9408, 0.96]` | `0.0000` |
| `bay_stacked_ab` & `bay_stacked_ba` | `[0.27648, 0.58061, 0.18432]` | `[0.27648, 0.58061, 0.18432]` | `[0.27648, 0.58061, 0.18432]` | `[0.27648, 0.58061, 0.18432]` | `0.0000` |
| `bay_slab_clear` | `[0.9216, 0.9216, 0.9216]` | `[0.9216, 0.9216, 0.9216]` | `[0.9216, 0.9216, 0.9216]` | `[0.9216, 0.9216, 0.9216]` | `0.0000` |
| `bay_slab_beer` | `[0.18432, 0.78336, 0.36864]` | `[0.18432, 0.78336, 0.36864]` | `[0.18432, 0.78336, 0.36864]` | `[0.18432, 0.78336, 0.36864]` | `0.0000` |
| `bay_tilted_grazing` (70Â°) | `[0.8416, 0.8416, 0.8416]` | `[0.8416, 0.8416, 0.8416]` | `[0.8416, 0.8416, 0.8416]` | `[0.8416, 0.8416, 0.8416]` | `0.0000` |
| `bay_blend_50_open` | `[0.5, 0.5, 0.5]` | `[0.5, 0.5, 0.5]` | `[0.5, 0.5, 0.5]` | `[0.5, 0.5, 0.5]` | `0.0000` |
| `bay_blend_35_free` | `[0.65, 0.65, 0.65]` | `[0.65, 0.65, 0.65]` | `[0.65, 0.65, 0.65]` | `[0.65, 0.65, 0.65]` | `0.0000` |
| `bay_resting_decal` | `[1.0, 1.0, 1.0]` | `[1.0, 1.0, 1.0]` | `[1.0, 1.0, 1.0]` | `[1.0, 1.0, 1.0]` | `0.0000` |
| `bay_opaque_alpha_trans_right` | `[0.96, 0.96, 0.96]` | `[0.96, 0.96, 0.96]` | `[0.96, 0.96, 0.96]` | `[0.96, 0.96, 0.96]` | `0.0000` |
| `bay_scaled_slab` | `[0.27648, 0.4608, 0.87552]` | `[0.27648, 0.4608, 0.87552]` | `[0.27648, 0.4608, 0.87552]` | `[0.27648, 0.4608, 0.87552]` | `0.0000` |
| `bay_moving_pane` | `[0.24, 0.816, 0.912]` | `[0.24, 0.816, 0.912]` | `[0.24, 0.816, 0.912]` | `[0.24, 0.816, 0.912]` | `0.0000` |
| All 25 quantitative bays | Max err `0.0000` | Max err `0.0000` | Max err `0.0000` | `analytic_vs_mitsuba == 0.0000` | `0.0000` |
| `lantern/through_glass` | `[0.95998, 0.95998, 0.95998]` | `[0.95998, 0.95998, 0.95998]` | `[0.95998, 0.95998, 0.95998]` | `[0.96, 0.96, 0.96]` | `0.00002` |
| `lantern/behind_metal_bar` & `behind_nearby_emissive` | `[0.0, 0.0, 0.0]` | `[0.0, 0.0, 0.0]` | `[0.0, 0.0, 0.0]` | `[0.0, 0.0, 0.0]` | `0.0000` |

### Dynamic Replay Linear-RGB Verification (`--capture-linear-rgb`)

- **`material_opaque_to_glass.json` (`bay_mutable_pane`)**: flips from opaque (`[0.1510, 0.1529, 0.1510]` at frame 10) to cyan tinted glass (`[0.3477, 0.7410, 0.8043]` on frame 20 â€” exact `0.301 : 0.900 : 1.000` tint delta with zero stale frames) and back to opaque (`[0.1457, 0.1482, 0.1463]` on frame 40).
- **`pane_move.json` (`bay_moving_pane`)**: moves from unobstructed (`[0.7157, 0.7178, 0.7158]` at frame 1) through cyan tinted glass (`[0.2021, 0.5964, 0.6600]` at frame 25) and back to unobstructed (`[0.7155, 0.7184, 0.7167]` at frame 50).
- **`light_lantern_toggle_move.json` (`lantern_receiver`)**: transitions cleanly between warm lantern illumination (`[0.6301, 0.5787, 0.4603]` at frame 10), light-off ambient (`[0.1337, 0.1321, 0.1029]` at frame 25), and moved cyan lantern (`[0.3688, 0.7698, 0.8677]` at frame 45) while keeping `behind_metal_bar` and `behind_nearby_emissive` occluded.
- All six replays (`material_opaque_to_glass`, `pane_move`, `light_lantern_toggle_move`, `light_spot_sweep`, `light_dir_rotate`, `camera_orbit`) complete with exit code 0 and zero VMA or host memory leaks.

## Reproduce the material checks

Run these from the ZenEngine root after building release ZenApp, its shaders and zenassetc. The generator cooks the playground and writes launch descriptors with the absolute paths required by ZenApp. Open `Data/Scenes/MaterialPlayground/playground_overview.zenrender` for the interactive scene.

```powershell
build/venv/Scripts/python.exe tools/material_playground.py generate
build/venv/Scripts/python.exe tools/material_playground.py evaluate --output build/checks/material-direct
build/venv/Scripts/python.exe tools/material_playground.py transport --output build/checks/material-indirect
build/venv/Scripts/python.exe tools/material_playground.py motion --output build/checks/material-motion
```

Add `--inline` to select hardware ray queries. The default uses the RT pipeline. Both `evaluate` and `transport` also accept `--hit-stream` to exercise the compact hit buffers. The direct test compares linear RGB transmittance for 25 receivers and three lantern paths. Its tolerance is one half-float ULP at unity. The motion test records each frame of a material edit, moving pane and moving lantern, including the held standard deviation and frames to settle after the last input.

The indirect test encloses diffuse receivers in uniformly emissive chambers with every direct light disabled. It compares each channel with its expected radiance using a 5% relative and 0.005 absolute allowance for finite sampling, geometry and encoding. Separate mirror apertures test oblique refraction and red, green and blue ray directions through a dispersive slab.

Check the recorded `gather` and GI extent when comparing the default views. In this playground the RT pipeline runs full-resolution screen probes, while inline queries run a half-resolution pixel gather. Their denoised mirror intensities can differ. The aperture test scores the wavelength landing positions on each backend. The direct-light ratios use full-resolution receivers on both.

Glossy paths follow Snell refraction and total internal reflection through solid interfaces. Absorption uses distance traveled in the current medium. Probe and world-cache diffuse transport use the central wavelength for direction. Thin sheets transmit straight ahead. Direct shadows use straight segments and omit caustic focusing and rough transmission blur. Secondary transport can continue through four interfaces and shade the terminal surface. In the five-sheet stress chamber, every path exceeds this budget and loses the remaining emitter contribution. The measured and reference RGB are reported explicitly. [Measurements and captures](MaterialAcceptance/index.html)
