# Per-pixel GI configuration

ZenEditor and ZenApp default to **Optimal** with per-pixel GI, temporal ReSTIR GI
and NRD REBLUR. GI requires hardware ray queries and a ray tracing pipeline.
When the device lacks either capability the renderer uses PBR. NRD availability
is checked independently.

Use **Rendering → GI settings** in ZenEditor. **Save as startup defaults** updates
the GI keys in `Data/engine.cfg`. ZenApp loads its `.zenrender` setup and accepts
`--gi-config=Data/engine.cfg` and individual overrides. `ZenApp --help` lists the
supported options. Convert `voxel_gi_<name>` to `--gi-<name>` with hyphens for
underscores. Select `--gi-preset=optimal` for the defaults or `--gi-preset=custom`
for explicit configuration. Lighting content is independent of the preset.

- `--gi-enabled=false` selects PBR.
- `--gi-tracing=auto|rt-pipeline` selects the hardware provider.
- `--gi-shadows=maps|ray-traced|ray-traced-reuse` controls direct visibility.
- `--gi-denoiser=off|reblur` selects raw output or NRD. TAA is independent.
- For independent full-rate trials use `--gi-per-pixel-samples=1 --gi-diffuse-cache=false --gi-restir=false --gi-denoiser=off --gi-freeze-diffuse-sampling=false --taa=0`.

Older setup files can contain retired GI fields. The reader skips obsolete fields.
Use the current option names and values in startup arguments and engine configuration.

## Sampling and reuse
Use **Rendering → GI settings → Per-pixel diffuse** or `--gi-method=per-pixel-diffuse` on
the hardware RT pipeline. **Ray sampling → Samples per pixel** controls the primary ray
budget for each enabled lobe. A sampled pixel gets one diffuse draw and
one independent reflection draw when eligible. Visibility and secondary rays are extra.

**Ray sampling → Diffuse cache** is on by default. It reuses indirect light at
opaque ray hits, including diffuse responses seen in reflections. Disable it with
`--gi-diffuse-cache=false` or `voxel_gi_diffuse_cache=false` in engine.cfg to
isolate first-hit lighting. Setups and frame metadata use `diffuseCache`.

The renderer traces one diffuse ray per sampled receiver. A separate pass picks
at most one update ray per 4×4 block of sampled receivers and increases the block
size to stay within 32,768 updates per frame. At full rate this gives 8×8 blocks at
1920×1080 and 16×16 at 3840×2160. Update hits may need a light visibility query.
Cache rays and receivers share the same limit of four interface continuations
for partially covered surfaces, glass and participating media. Only an opaque
endpoint can seed a later update.
The two buffers use 9.5 MiB before allocation alignment.

Each update starts from a receiver hit or follows the preceding frame's update
to reach hidden surfaces. At half and quarter rate, each block spends one
additional frame per sweep on a receiver. This shifts the next sweep by one
raster phase so every pixel can seed the cache within the same per-frame budget.
Pure metal receivers have no diffuse ray, so the
cache uses their recorded reflection hits within the same update budget.
Mirror hits filter the cache in the hit surface's tangent plane with one
stratified lookup per trial. The block, frame and cell determine the update ray's
sample direction before the GPU combines contributions to a cell. This keeps
the ray independent of the order in which threads reach the cell.
A world-space grid groups hits by position and surface
orientation. It averages incoming light from finite hits before applying the
receiving material. Emission, direct lighting and sky are evaluated at the actual
hit. A miss on an update ray adds zero because sky is already sampled separately.
Diffuse hits approximate rough specular energy under broad illumination with
directional albedo from the BRDF lookup table. For punctual lights they evaluate
the GGX response along the light direction so the reflection stays directional.
Mirrors use the separate glossy path. The original hit
still supplies the ReSTIR connection and NRD distance.

New cells need several frames to accumulate indirect light. A cache miss leaves
first-hit lighting intact. The cache and REBLUR restart when the active set
of lights changes or the view loses GI history. Moving a lamp preserves
the estimate and reduces its weight to at most one previous batch on the
next cell update. ReSTIR still rejects older samples on any light revision.
Cells expire after 32 frames without updates. Small occluders and
sharp lighting changes within one cell can lose detail.

The primary diffuse sampler projects a cosine-weighted hemisphere onto a disk. It maps
each chord to the portion above the geometric surface, so steep normal maps waste fewer
draws below the surface. The visible fraction is `(1 + dot(N, Ng)) / 2` for shading
normal `N` and geometric normal `Ng`. The mixture PDF divides only the cosine density
by this fraction, including when evaluating a light or sky proposal. The Lambert
response stays unchanged.

| Rate | Traced pixels per frame |
|---|---|
| 1 (Full) | Every pixel |
| 0.5 (Half) | Alternating checkerboard |
| 0.25 (Quarter) | One pixel per 2×2 block, rotating through all four positions |

Partial edge blocks still receive a sample. At reduced rates a reconstruction pass fills
missing pixels from nearby compatible surfaces before denoising at render resolution.
When all contributing mirror rays see sky, reconstruction samples the environment
along the missing pixel's own reflection direction. Mixed sky and surface samples
remain in the denoised signal.
Thin features with no matching neighbors can lose detail. A rate change resets history.
Older `.zenrender` setups with integer counts from 2 through 1024 load at Full.
The editor, command line and engine.cfg accept only the three rates above.

**ReSTIR GI → Enable sample reuse** resamples indirect diffuse surface hits before denoising. Sky lighting and
reflections stay separate. **Temporal reuse** reprojects the previous reservoir, checks
the receiver identity, normals and plane, and tests visibility of a reconnected hit.
**History samples** limits the weight of earlier trials. **Spatial reuse** optionally
considers up to four neighbors and starts off in Optimal. Spatial winners stay out of
temporal feedback. **Pairwise visibility** also tests the reverse connection.
Only diffuse reflection and emission enter a diffuse reservoir. Directional
highlights keep the original ray's weight and stay at the receiver through
both passes. Both contributions use the same light selection and visibility test.
The reservoir and NRD have independent histories. Check `perPixelReSTIR`, `perPixelSamples`
and `reblur` in the ZenApp frame metadata.

**Sampling phase** selects the start of the sequence. **Freeze diffuse
sampling** repeats the same diffuse directions while reflections continue advancing.
Rough and anisotropic surfaces sample GGX visible normals. Smooth isotropic mirrors reuse
one deterministic intersection. For mirror rays that reach the sky directly,
the resolve uses the current environment sample. Finite reflected hits still
use REBLUR because their illumination is sampled stochastically. History
confidence accounts for the change in surface normal and the length of
the reflected segment relative to the total path.
With `--gi-reflections=true`, the first opaque reflection hit samples its diffuse or specular
response by material reflectance. The specular choice can trace one additional scene segment
within the existing transmission path limit. The final hit can still receive direct light and
visible sky.

Temporal reuse runs inside the diffuse shading dispatch and consumes the freshly
evaluated hit. Optional spatial reuse reads completed reservoirs in a separate
dispatch. Reuse can improve the estimate for a given primary ray budget and
costs additional visibility tests and memory traffic.

| ZenApp option | Meaning |
|---|---|
| `--gi-restir` | Enable diffuse hit resampling |
| `--gi-restir-history` | Reuse previous frame samples |
| `--gi-diffuse-temporal-m` | History sample limit from 1 to 120 |
| `--gi-restir-spatial` | Enable spatial resampling |
| `--gi-restir-spatial-samples` | Candidate neighbors from 1 to 4 |
| `--gi-restir-spatial-visibility` | Test visibility in both directions |
| `--gi-reservoir-weight-limit` | Reservoir weight limit from 0 to 65504 |

## NRD REBLUR

| Editor | ZenApp option | Default | Range |
|---|---|---:|---|
| History frames | `--gi-reblur-history-frames` | 30 | 1–63 frames |
| Stabilization | `--gi-reblur-stabilization-frames` | 63 | 0–63 frames, 0 skips final stabilization |
| Blur radius | `--gi-reblur-blur-radius` | 30 | 0–128 pixels |
| Diffuse pre-pass | `--gi-reblur-diffuse-prepass-radius` | 30 | 0–128 pixels |
| Specular pre-pass | `--gi-reblur-specular-prepass-radius` | 50 | 0–128 pixels |
| Anti-firefly | `--gi-reblur-anti-firefly` | true | true or false |

Use the corresponding `voxel_gi_reblur_` keys with underscores in engine.cfg. For example,
`voxel_gi_reblur_blur_radius=15` sets the main radius. Radii are in render pixels. The pre-passes
operate before accumulation. Setting the main radius to zero leaves the pre-passes and history
repair available. Anti-firefly suppresses isolated bright samples. REBLUR also limits outliers
during accumulation and history repair, so disabling this checkbox can still leave bright reflections dimmer.

The denoiser combines residual sky and diffuse bounce before the primary material response.
Mirror reflections use REBLUR with the reflected hit distance. Their rays include the full sky,
so the resolve skips the separate compact sky contribution. Other lobes add compact sky sources
after reconstruction. With **Specular GI** on, scenes containing a clear-coat material use
separate diffuse and specular dispatches. The diffuse guide uses the geometric normal and base roughness.
The specular guide and hit-distance normalization follow the lobe that was traced, including
the coat when selected by the G-buffer. Other scenes keep the combined dispatches.
The combined guide favors the geometric normal for diffuse lighting and broad, isotropic
reflections. Sharp and anisotropic reflections retain the shading normal.

REBLUR tracks opposite face orientations separately. The denoiser factors out the
visible fraction of the diffuse hemisphere and the resolve restores it per pixel.
At creases and silhouettes, the resolve combines scene-linear radiance from nearby
histories on the same receiver. Histories with more frames and fewer incompatible
neighbors get more weight. When only the wider repair neighborhood crosses a crease,
the resolve drops the outer ring to preserve contact shadows. The reconstruction can
still soften fine detail. Mirror, anisotropic and
clear-coat reflections skip this gather. The main blur radius limits the gather
to four rings (41 taps including the center). Setting the radius to zero disables it.

See the [capture layout](GICapture.md) for the channel split.
Check `reblur` in frame metadata for the effective selection. An unavailable SDK or missing
Vulkan storage image features produce a warning and fall back to Off.

The optional `ZenRayDenoiser` module uses a source checkout of
[NRD v4.18.0](https://github.com/NVIDIA-RTX/NRD/tree/v4.18.0) and the Vulkan SDK's DXC.
From a Developer PowerShell with an existing Release build directory, run the following
commands once, skipping the clone if that checkout already exists.

```powershell
git clone --depth 1 --branch v4.18.0 https://github.com/NVIDIA-RTX/NRD.git build/NRD-4.18.0
cmake -S . -B build/x64-windows-msvc-release -DZEN_UPDATE_SUBPROJECTS=OFF "-DZEN_NRD_SOURCE_DIR=$PWD/build/NRD-4.18.0"
cmake --build build/x64-windows-msvc-release --target ZenApp zen_editor
```

NRD generates a shader configuration header in its checkout and fetches build dependencies.
New source builds detect `build/NRD-4.18.0` when present. An existing CMake cache keeps
its configured path. Configure with `-DZEN_NRD_SOURCE_DIR=` to disable the module.
