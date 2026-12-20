# GI configuration and the Optimal preset

The editor's **Rendering → GI settings** panel, `Data/engine.cfg` and ZenApp's `--gi-*` arguments now
share one option table (`GetGIConfigOptions` in `VoxelGISettings.cpp`). The default configuration,
**optimal**, gathers screen probes at native render resolution with the world radiance cache.
GI filtering and all GI history switches start off. The cache is rebuilt each frame.
Device capabilities determine how the probes are traced. [Native 4K measurements](../NativeGIWorldCachePlan.md#native-4k-startup)

## One option list

| engine.cfg key | ZenApp argument | Panel control | Values |
|---|---|---|---|
| `voxel_gi_enabled` | `--gi-enabled` | Enable GI | `true`, `false` |
| `voxel_gi_preset` | `--gi-preset` | Optimal / Custom | `optimal`, `custom` |
| `voxel_gi_method` | `--gi-method` | Method, All combinations | `screen-probes`, `pixel-gather`, `per-pixel-diffuse` ([fallback methods](#fallback-methods-and-the-ray-query-tier) also load) |
| `voxel_gi_tracing` | `--gi-tracing` | Tracing, All combinations | `auto`, `compute`, `rt-pipeline` (`ray-queries` also loads) |
| `voxel_gi_pixel_resolution_divisor` | `--gi-pixel-resolution-divisor` | GI resolution | `auto`, `1`, `2`, `4` |
| `voxel_gi_world_cache_budget_mib` | `--gi-world-cache-budget-mib` | World cache budget (MiB) | `768` by default, `0` for automatic sizing |
| `voxel_gi_sample_local_lights` | `--gi-sample-local-lights` | Sample local lights | `true`, `false` (default `false`) |
| `voxel_gi_fast_probe_gather` | `--gi-fast-probe-gather` | Fast probe gather | `true`, `false` (default `false`) |
| `voxel_gi_restir_spatial`, `voxel_gi_restir_spatial_samples` | `--gi-restir-spatial(-samples)` | Spatial reuse, Reuse neighbors | `true`/`false`, `1`–`4` |
| `voxel_gi_field_resolution`, `voxel_resolution` | `--gi-field-resolution`, `--gi-voxel-resolution` | Compute: distance field cells, material voxels | `32`/`64`, `64`/`128`/`256` |
| `voxel_gi_per_pixel_samples` | `--gi-per-pixel-samples` | Samples per pixel | `1`–`1024` per enabled lobe per frame (default `1`) |
| `voxel_gi_denoiser` | `--gi-denoiser` | Per-pixel denoiser | `off`, `temporal`, `reblur` (optional), `spatiotemporal`, `spatial` |
| `voxel_gi_history_frames` | `--gi-history-frames` | Zen history frames | `1`–`256` |
| `voxel_gi_reblur_*` | `--gi-reblur-*` | [NRD REBLUR controls](#optional-nrd-reblur-evaluation) | Independent of Zen history |
| `voxel_gi_atrous_passes` | `--gi-atrous-passes` | Spatial passes | `1`–`3` when enabled, `0` also accepted in files and on the CLI |
| `voxel_gi_atrous_edge_strength` | `--gi-atrous-edge-strength` | Edge strength | `0.125`–`8` |
| `voxel_gi_higher_bounces` | `--gi-higher-bounces` | Higher bounces (Per-pixel diffuse) | `off` (default), `fresh`, `persistent` |
| `voxel_gi_diffuse_probe_history` | `--gi-diffuse-probe-history` | Diffuse probe history | `true`, `false` |
| `voxel_gi_specular_probe_history` | `--gi-specular-probe-history` | Specular probe history | `true`, `false` |
| `voxel_gi_rough_reflection_spatial` | `--gi-rough-reflection-spatial` | Rough reflection spatial filter | `false` (default), `true` |
| `voxel_gi_rough_reflection_history` | `--gi-rough-reflection-history` | Rough reflection history | `true`, `false` |
| `voxel_gi_glossy_reflection_history` | `--gi-glossy-reflection-history` | Glossy reflection history | `true`, `false` |
| `voxel_gi_sampling_phase` | `--gi-sampling-phase` | Sampling phase | `0`–`63` |
| `voxel_gi_freeze_diffuse_sampling` | `--gi-freeze-diffuse-sampling` | Freeze diffuse sampling | `true`, `false` (default `false`) |
| `voxel_gi_world_cache_reuse` | `--gi-world-cache-reuse` | World cache history | `true`, `false` |
| `voxel_gi_sky_guide_history` | `--gi-sky-guide-history` | Sky guide history | `true`, `false` |
| `voxel_gi_restir_history` | `--gi-restir-history` | ReSTIR reservoir history | `true`, `false` |
| `voxel_gi_output_history` | `--gi-output-history` | GI output history | `true`, `false` |
| `voxel_gi_bicubic_history`, `voxel_gi_data_driven_anti_lag`, `voxel_gi_anti_firefly`, `voxel_gi_young_receiver_samples`, `voxel_gi_footprint_receivers` | same names | Denoiser details | `true`, `false` |
| `voxel_gi_shadows`, `shadow_map_resolution` | `--gi-shadows`, `--gi-shadow-map-resolution` | Shadow method, Shadow map size | `maps`, `ray-traced`, `ray-traced-reuse`; `128`–`2048` |
| `voxel_gi_indirect_diffuse`, `voxel_gi_indirect_intensity`, `voxel_gi_analytic_lighting`, `voxel_gi_environment_lighting`, `voxel_gi_emissive_lighting`, `voxel_gi_specular_occlusion`, `voxel_gi_reflections`, `voxel_gi_shadow_enabled` | same names | Indirect lighting, Cast shadows | content |

- The ZenApp name is the key without `voxel_gi_`, with `-` for `_`. `ZenApp --help` prints the table.
- The per-pixel editor offers Off, Per-pixel history and optional NRD REBLUR. Saved setups and
  command-line arguments can still select the earlier spatial filters.
- **Copy engine.cfg lines** and **Copy ZenApp arguments** export the panel's values.
  **Save as startup defaults** replaces the GI lines of `Data/engine.cfg` (older GI keys included)
  and keeps every other line and comment.
- A test round-trips method × tracing × denoiser × shadow combinations through engine.cfg
  text and through ZenApp arguments (`EveryCombinationRoundTripsThroughEngineConfigAndZenAppArguments`).
- The lower-level keys that the table's options set together (`voxel_gi_ray_provider`, `voxel_gi_restir`,
  `voxel_gi_temporal`, `voxel_gi_filter`, `voxel_gi_rt_shadows` and six more, `kLowerLevelConfigurationKeys`) still
  load in engine.cfg, because the pixel-gather fallback controls are read through them. ZenApp accepts only the
  table's names.
- **Removed on 2026-12-03:** the presets `low`, `medium`, `high`, `ultra`, `native` and `balanced` (a config or
  setup naming one loads as custom and logs a warning), and the alias keys `voxel_gi_mode`, `voxel_gi_backend`,
  `voxel_gi_history_response`, `voxel_gi_compute_traversal`, `voxel_gi_brick_resolution` and
  `voxel_gi_relax_denoiser` (ignored in engine.cfg; `--gi-history-response` is rejected). `.zenrender` setups that
  carry the removed GI fields (the hit cache, the probe benchmark and the probe experiments) still load; the fields
  are ignored (`kRemovedGIFields` in `RuntimeLaunchSettings.cpp`).

## Per-pixel diffuse

Select **Rendering → GI settings → Custom → Per-pixel diffuse** or use `--gi-method=per-pixel-diffuse`
on the hardware RT pipeline. The default method remains screen probes.

Under **Ray sampling**, **Samples per pixel** defaults to one cosine-weighted diffuse sample
and one independent reflection sample with Specular GI enabled. Ctrl+click to enter any integer
up to 1,024. High counts are intended for quality checks and can make the editor unresponsive.
The renderer processes strips of pixels, reuses hit storage and averages all samples before
denoising the frame. Both histories reset when this count changes.
**Sampling phase** selects the start of the sequence. **Freeze diffuse
sampling** repeats the same diffuse directions while reflections continue advancing.
Rough and anisotropic surfaces sample GGX visible normals. Smooth isotropic mirrors reuse
one deterministic intersection. Both paths share hit lighting and compact sky visibility.
With `--gi-reflections=true`, the first opaque reflection hit samples its diffuse or specular
response by material reflectance. The specular choice can trace one additional scene segment
within the existing transmission path limit. The final hit can still receive direct light and
visible sky. This work is independent of the diffuse **Higher bounces** setting and the denoiser.
No screen probe grid or glossy lattice is built. Compute, ray queries, reference sampling and
`--hybrid-ray-counts` are incompatible with this explicit request.

Use `--gi-denoiser=off --gi-higher-bounces=off --taa=0` to inspect raw lighting without higher diffuse bounces.
Use **Per-pixel history** or `--gi-denoiser=temporal --gi-history-frames=32` for the
[Phase 5C review](PerPixelTemporalPhase5C.md). Diffuse and enabled specular lighting accumulate
separately on matching surfaces. Each frame contributes its mean, so **History frames** caps the
effective weight in frames at any sample count. Older observations then decay exponentially.
TAA stays off for per-pixel diffuse.
`--gi-specular-occlusion=false` skips reflection tracing and restores the unoccluded environment.
Check `perPixelSpecularHistory` for effective reflection accumulation. The probe and glossy
lattice history flags stay off on this path.

**Higher bounces** controls the optional indirect contribution at diffuse hits. It overrides
`--gi-world-cache-reuse` for this method. `off` disables that contribution, `fresh` rebuilds
records each frame and `persistent` keeps compatible records. A missing record contributes zero.
The raw specular pass does not read the table. With higher bounces off, zero capacity is expected.
Check the effective `giHigherBounces`, `worldCacheReuse` and `worldCacheCapacity` in frame metadata.

To reproduce the earlier [Phase 5D review](PerPixelSpatialPhase5D.md) with both spatial filters,
use `--gi-denoiser=spatiotemporal --gi-history-frames=32 --gi-atrous-passes=2 --gi-rough-reflection-spatial=true`.
For reflections alone, keep the rough switch on and select `--gi-denoiser=temporal`. The rough
switch requires **Specular GI** and Zen receiver history.
Frame metadata reports the effective `roughReflectionSpatial` separately from `giSpatialFilter`.
The method still uses zero screen probes.

The diffuse and reflection sequences advance on accepted submissions. To freeze only diffuse,
use `--gi-sampling-phase=0 --gi-freeze-diffuse-sampling=true`. See the [capture layout](GICapture.md)
and [evaluation plan](PerPixelDiffuseGIPlan.md).

### Optional NRD REBLUR evaluation

Select **NRD REBLUR** under **Per-pixel denoiser**. For a first look, leave **Samples per pixel**
at 1 and **Higher bounces** off. Toggle **Specular GI** to compare combined diffuse and specular
reconstruction with diffuse alone. Equivalent ZenApp overrides for a setup with GI enabled are

```text
--gi-preset=custom --gi-method=per-pixel-diffuse --gi-tracing=rt-pipeline --gi-denoiser=reblur --gi-per-pixel-samples=1 --gi-higher-bounces=off --gi-specular-occlusion=true --taa=0
```

REBLUR replaces Zen's temporal and spatial filters for this method. Selecting **NRD REBLUR**
shows its own controls. Changing them restarts accumulation. **Reset REBLUR settings** restores
the values below and preserves Zen's separate **Per-pixel history** settings.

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
separate diffuse and specular dispatches. The diffuse guide retains the base normal and roughness.
The specular guide and hit-distance normalization follow the lobe that was traced, including
the coat when selected by the G-buffer. Other scenes keep the combined dispatches.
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
Configure with `-DZEN_NRD_SOURCE_DIR=` to disable the module. New build directories default to disabled.

## Optional native-resolution settings

Both options start disabled. They can be enabled separately under **Rendering → GI settings**
and retain their values under Optimal. See the [4K image and timing comparison](../ZenRenderGIRefinementPlan.md#native-4k-performance-and-image-review-2026-12-16).

- **Fast probe gather** simplifies diffuse interpolation and mirror edge reconstruction.
  Fine reflected details can shimmer during motion. The output and GI extents stay unchanged.
- **Sample local lights** requires screen probes, the hardware RT pipeline and ray-traced
  shadows. With more than two scene lights, each opaque receiver keeps its strongest
  eligible local light and samples one of the remaining shadowed local lights by estimated
  contribution. This can introduce grain in moving shadows. Directional, camera and
  unshadowed lights stay outside this sampling budget. Ray-count and lighting-component
  diagnostics bypass sampling. ZenApp records the requested setting as `sampleLocalLightsRequested`.

## World cache memory

**Rendering → GI settings → Indirect lighting → World cache budget (MiB)** limits the persistent hash table,
directional accumulators, resolved lighting and cache metadata. Enter a value and press Enter to apply it.
The setting persists under Optimal and is saved in `rendering.gi.cone.worldCacheBudgetMiB` in a `.zenrender` setup.
Zero leaves sizing to the existing device, scene and path limits.

The cache rounds down to a power of two in cells. With 13 records per cell, a 768 MiB budget permits
2,097,152 cells (about 696 MiB). A 384 MiB budget permits 1,048,576 cells (about 348 MiB).
A smaller table increases the risk of collisions and lost lighting history during camera motion.
A capacity change resets the table. Scene textures, frame histories and temporary ray buffers have separate allocations.
ZenApp reports the selected capacity and table bytes in the `World radiance cache` log entry.

## Optimal configuration

- **Configuration keys** (method, tracing, resolution, reuse, denoiser and its details, shadow method,
  field and grid resolutions, shadow map size) are chosen by optimal. Any of them in a config, an
  argument or a panel edit switches to custom, starting from the resolved choice.
- **Content keys** (diffuse and specular GI, intensity, light sources, reflections, cast shadows) stay
  as set in both modes.
- **Screen probe controls** keep their saved values under Optimal.
- `.zenrender` setups record `rendering.gi.optimal`. Setups written before it load as custom, so
  archived captures keep their configuration. `--gi-preset=optimal` opts an existing setup in. A
  forced `--backend` stays forced, and the rest follows its tier.
- A setup loaded with `optimal: true` takes the current optimal configuration, not its stored fields,
  so later improvements reach saved setups.
- **Code follows the same rule.** `IsOptimalVoxelGIConfiguration` holds only while every configuration
  field keeps its optimal value; a forced provider may differ. Code that edits a field, such as a test
  or the editor draft, gets that configuration.
- **Accessors.** `RendererServer::GetVoxelGISettings` returns the applied configuration as explicit
  settings. `GetRequestedVoxelGISettings` keeps the optimal request for the editor draft.
  `GetEffectiveVoxelGISettings` is resolved, for display.

| Device capability | Optimal choice |
|---|---|
| Usable RT pipeline | Screen probes and world cache, RT pipeline, native-resolution gather, ray-traced shadows with reuse |
| Ray queries only or no hardware RT | Screen probes and world cache, compute distance field, native-resolution gather, shadow maps |

Forcing `--backend=hardware` on a ray-query-only device selects the per-pixel ReSTIR fallback with automatic
resolution. The world cache supports RT pipelines and compute field traversal. Per-pixel automatic
resolution keeps at least 540 GI lines when the view is that large (`ResolvePixelResolutionDivisor`).

Capability decides, never device or driver identity. `ZenApp` and the editor log the result, for example
`GI preset optimal: ray_query_available; method=screen-probes tracing=rt-pipeline
resolution_divisor=1 denoiser=off shadows=ray-traced-reuse`.

## Methods and tracing tiers

The panel and `ZenApp --help` offer two methods on two tiers (`IsGIMethodOffered`, `IsGITracingOffered`):

| Method | Compute | RT pipeline |
|---|---|---|
| Screen probes + world cache | **optimal without RT pipeline** | **optimal** |
| Pixel gather | per-pixel cache fallback | per-pixel ReSTIR, world-cache hit shading and gather denoiser |

An unavailable combination still renders: ReSTIR is skipped and cache methods trace exact hits. The
panel names the requirement, and its **All combinations** matrix marks what the GPU runs and the
optimal cell. Selecting a cell sets both the method and the tier.

### Fallback methods and the ray-query tier

The other per-pixel methods and the ray-query tier are not offered, but they remain because the two fallbacks
run them, and configs and setups that name them still load (the panel shows such a method as the current one):

| Method | Compute | Ray queries | RT pipeline |
|---|---|---|---|
| Per-pixel (`per-pixel`) | yes | yes | yes |
| Per-pixel ReSTIR (`per-pixel-restir`) | no: reuse needs HW RT | yes | yes |
| Per-pixel + world cache (`per-pixel-cache`) | yes | no: the cache needs the RT pipeline or Compute | yes |
| Per-pixel ReSTIR + world cache (`per-pixel-restir-cache`) | no | no | yes |

- **Zero-capacity world cache** (including when Vulkan memory-budget reporting is unavailable): screen probes fall
  back to per-pixel GI on the selected tracing tier with automatic pixel resolution. The requested method stays
  selected so probes can resume when the cache is available.
- **Ray-query-only device with forced hardware:** per-pixel ReSTIR on ray queries. Pixel gather there falls back to
  per-pixel ReSTIR.

**Shadow reuse for per-pixel methods.** The coarse 4x4 visibility grid with exact refinement was
reachable only from screen probes. The new `shadowReuse` setting applies it to per-pixel methods.
`nativeShadowReuse` keeps its meaning for screen probes. `voxel_gi_shadows` sets both.

### Pixel gather

Select **Pixel gather** in the Method list or launch with `--gi-method=pixel-gather`. On a usable
RT pipeline it selects per-pixel diffuse and reflection ReSTIR, world-cache hit shading, spatial
visibility and shadow reuse. Pixel gather defaults to half resolution per axis. At 3840×2160 it
traces GI at 1920×1080. **GI resolution** in the editor and `--gi-pixel-resolution-divisor` in
ZenApp can override this default.

| ZenApp setting | Pixel gather | Effect |
|---|---:|---|
| `--gi-ray-intensity-scale` / `--gi-ray-intensity-fallback` | 8 / 32 | Limit each weighted ray sample relative to the shaded cache estimate, or in absolute luminance when that estimate is unavailable. |
| `--gi-reservoir-weight-limit` | 16 | Bound the selected sample's contribution during reuse. |
| `--gi-young-receiver-sample-count` / `--gi-young-receiver-age` | 12 / 4 | Use extra diffuse samples until the receiver has four accepted frames. |
| `--gi-diffuse-temporal-m` / `--gi-reflection-temporal-m` | 4 / 8 | Limit the sample count carried forward by each reservoir. |
| `--gi-world-cache-seed-young-frames` | 4 | Seed young bounce histories from the world cache. Cell maturity and normal agreement set the weight. Nearby observations on the same surface bound the seed's brightness. |
| `--gi-world-cache-secondary-specular` | true | Include the secondary surface's specular reflectance in cache hit shading, including metallic surfaces. |
| `--gi-history-frames` / `--gi-resolution-scaled-history` | 60 / false | Use the same temporal window at every GI resolution. |
| `--gi-data-driven-anti-lag` / `--gi-history-fix-frames` | false / 4 | Keep the temporal window constant and repair young histories. |
| `--gi-history-fixed-firefly` | true | Bound young outliers using neighbouring values after history repair. |
| `--gi-atrous-passes` / `--gi-atrous-edge-strength` | 2 / 2 | Control spatial filtering after history repair and outlier removal. |
| `--gi-continuous-reflection-reprojection` | true | Blend surface and virtual-hit histories over one GI texel of projected separation as the camera starts or stops. |
| `--gi-traced-specular-sky` | true | Denoise the environment light that reflection rays reach along with their hit radiance. The output keeps the signed difference from the material's unoccluded environment term, as screen probes do, so occluded glossy surfaces stop reflecting the sun. Needs ReSTIR reflections and sky light. |

The [eye-check instructions](ProbeFreeGatherPlan.md#e-the-users-eye-check) include scripted motion for New Sponza.

### Isolating history

For the [per-pixel denoiser](#per-pixel-diffuse), use **Per-pixel history** in the editor.
For other methods, use **GI filtering and history** in the ZenApp overlay. Turning off
**World cache history** clears the world radiance cache at the start of each frame.
The current frame still builds and uses the cache.

New configurations and the **Optimal** preset start with every GI history switch off,
including the Pixel Gather histories. Both **Spatial GI filter** and **Temporal GI filter**
start off. Enable **Spatial GI filter** to filter only within the current frame.
**Temporal anti-aliasing (TAA)** controls final image accumulation separately on supported methods.
With history disabled, more sampling noise can be visible during motion.

Saved custom setups preserve each switch. For older setups and `--gi-denoiser`, the temporal
stage supplies defaults for probe, reflection and ReSTIR history. GI output history
defaults to on when both spatial and temporal filtering are on. World cache and sky
guide history stay off unless enabled separately. Individual history options override these defaults.

Pixel Gather still runs its reconstruction passes with both filters off. Its capture metadata
can show `giDenoiser=true` because it uses that pipeline. Check `giTemporalFilter`,
`giSpatialFilter` and the individual history flags to verify which options are active.

### Single-frame screen probes

In **Screen probes**, disable **Diffuse probe history**, **Specular probe history**,
**Diffuse receiver history**, both reflection histories and **World cache history**.
For a test without any spatial denoising or final image accumulation, turn off
**Spatial GI filter** and **Temporal anti-aliasing (TAA)** too. The equivalent ZenApp
overrides on a setup without explicit history overrides are
`--gi-method=screen-probes --gi-denoiser=off --gi-world-cache-reuse=false --taa=0`.

In this mode the ray sequence stays fixed for a given sampling phase. World paths
choose directions by path ID. GPU scheduling can change both the hash slot and arrival
order of samples that share a cell, so neither is a stable sampling coordinate.
The table only needs space for one frame of paths. Current-frame transport still
includes multiple bounces.

In a fresh world cache a single path can supply many secondary hits. One cell
may span a thin wall or two sides of a recess. When exactly one observation
contributes, the cache records its position within the cell and its geometric
normal. Hardware screen probes with sky lighting check that plane at the hit
before using the indirect component. A rejected observation leaves the direct
component and the explicit sky visibility query in place. Mixed cells do not
use the first writer's plane, since the order of concurrent paths can vary.

In a single frame, base and adaptive probes in a cell share a rotated hemisphere
pattern. Opposing azimuths sample adjacent elevation strata. Environment samples
and secondary path seeds stay with the draw as its visible probes change. The
number of directions and the mixture used to weight them stay the same.

With the hardware RT pipeline and sky lighting, **ScreenProbeShadeCurrent** consumes
the active probe list directly. This skips the cache-hit classification and compact
miss list. It replaces the dominant sky tile's contribution in the sampled cell
with the tile's integrated energy and a visibility query at the hit. A cache miss
also samples the remaining sky with one cosine-weighted ray. These queries cost GPU
time. The compute field backend keeps its existing hit lighting.

With a two-pixel stride, single-frame placement staggers the receiver samples
within each tile and fixes the offset per tile. A narrow moving edge then
crosses the sample positions in different tiles at different times.

Single-frame placement ranks candidate patches by the weight their own face
already receives from the base grid. Fully covered patches keep their original
coverage. A draw with no compatible base gets priority equivalent to one row of
candidate samples. If no adjacent draw has a geometrically compatible base, it
gets a second row of priority. A fixed sampling pattern varies that choice
across neighboring tiles. Faces of a draw with the same dominant geometric
normal axis keep their relative ranking.
A patch with at least twice the score of its competitors wins this initial ranking.

With one adaptive probe per tile, the two placement passes split those probes
across a checkerboard. The second pass can reassign a redundant winner if two
adjacent tiles already cover its face. All three anchors must be within one grid
spacing of each other. Each connection checks the draw and plane at both ends
and at three intermediate points. The replacement targets an unsupported side
face at a nearby inward-facing junction of the same draw as a base probe.
On a curved strip, the two neighboring probes may cover different facets.
The original winner must be inside both gather footprints in orientation and
plane, and one neighbor must also cover the connecting segment. In this case
the replacement targets a connected exposed side on a convex edge. An
adaptive probe on a different draw cannot guarantee coverage along that side.

For a pair of parallel strips at different depths a single neighboring
adaptive probe can keep covering the first strip. The endpoints and three
intermediate points must share its draw and plane. Only an unsupported side
on a different draw can use the freed slot, and it must form a convex edge
with a base on its own draw. The gather still tests each plane independently.

If the grid and the adaptive choice both land on nearly parallel foreground
strips, placement checks for a visible background plane on opposite sides
of the center. It can move the adaptive probe to a visible point on that
plane in the same tile. The base stays on the foreground. Both retained
probes and replacements trace current lighting.

Near an edge, the trace origin moves toward the center of a short, connected
span of the same draw and plane. Each axis checks up to two pixels on each side.
The projected center must still land on that face in the original tile. Placement
does not increase the probe or ray limits. The gather independently checks the
geometry of every contribution.

The full single-frame gather normalizes diffuse weights in FP32. Small weights
can contribute to the mean even when they round to zero in the FP16 support
image. Only representable taps bound the slope correction. With no such taps,
the gather uses the weighted mean without extrapolation.

The gather reconstructs irradiance from the current probe footprint. Irradiance
can cross draw boundaries where the surfaces agree in orientation and position.
The receiver's projected pixel area controls how rapidly contributions decay
with plane separation. Within one draw, the single-frame gather extends diffuse
support from two to three probe spacings on the same plane. Rough reflections
use up to one and a half spacings in their inner search. Both extensions fade
out as the receiver and anchor planes diverge. The optional spatial filter
still runs separately.

This mode removes frame-to-frame randomization for a held view. Moving the camera
can still change the sampled surfaces, coverage, and which world cells receive paths.
Use the history-enabled mode for comparison when judging motion.

### Screen-probe filtering

Probes are placed and traced from the current G-buffer. Each active probe uses 32 directions
with reflections, or 80 for diffuse only. The GI filter combines spatial reconstruction with
reprojection at visible surfaces. During motion, the previous probe grid supplies lighting
for the part of each pixel footprint that moved. The match checks motion, surface identity,
plane and geometric normal. Diffuse estimates have an effective length of up to six frames.
Rough reflections reuse up to three frames of incident radiance and sky visibility in
matching world directions. Sharper reflections keep their own directional history.

Spatial filtering follows probe reuse. The pixel filter shortens its moving window to
account for the time already spent in the probe estimate. Once the footprint stops moving,
the pixel filter integrates fresh observations directly. With receiver history off, the
corresponding probe can reuse the full matching footprint even at rest.
Direct lighting, compact environment
sources and the final image stay outside these histories.

The GI filter and temporal anti-aliasing (TAA) are independent. TAA jitters the
raster samples and accumulates final scene color. The probe filter uses the
jittered projections to find matching history samples. It removes the jitter
difference when estimating camera motion, so a held view can keep integrating
indirect light. The same-pixel shortcut still requires identical raster positions.
Switching the GI filter resets TAA's color history.

The legacy `anchoredProbeHistoryFrames` setup value round-trips for compatibility.
ZenApp records the effective diffuse probe cap of 6 with diffuse probe history active
and 1 with it disabled.
Historical replays comparing probe windows of 1 and 32 require the previous renderer.

## Historical measurements of junction drift with accumulated probes

The following observations describe the retired anchored layout. They predate the surface GI filter.

**The artifact.** Soft dark shading drifts along concave junctions (wall–floor lines, the foot of a bench) while the
camera turns from a fixed eye. It disappears with Diffuse GI off and starts in the screen probes' gathered diffuse
light, before the pixel history. It is not solved for screen probes; the [pixel gather](#pixel-gather) traces from
the receiver instead ([ProbeFreeGatherPlan.md](ProbeFreeGatherPlan.md)).

**What it is.** Every turn frame, the gather redraws the junction band:
- The change that repeats across sampling phases is 3.5–4.9% RMS per frame at the wall–floor junction and 3.0–5.5%
  at the bench foot. A still camera gives 0.13–0.18%. Consecutive one-frame changes correlate about −0.5, so each
  frame draws a new pattern, and the 10-frame pixel history smooths that into the wandering shading.
- It sits in pixels that gather only from old probe chains: 92% of the band's pixels used only probe histories at
  least 400 frames old, and those carried 78% of the change. On a noise-free known field the gather changes by only
  0.4–0.7% per frame there.
- It follows the gather's total tap weight, which changes by 0.28 RMS per frame on every surface during a turn.
  Duplicated anchors, mostly an adaptive probe keeping an anchor a base probe holds, come and go. That is harmless on
  smooth surfaces and redraws the junction band's steep, noisy values.

**Ruled out** (scored against a same-age held view at frame 330): gather interpolation, the probe filter's age
rules, the history discount when probes are re-placed, the sampling sequence and proposal, world-cache bounce
feedback and contents, anchor re-placement, adaptive probes, near-field light, the 64-frame sampling-block restart,
and the filter's tile-index geometry and shared anchors.

**New Sponza comparison, December 3.** On the last frame of a 10° pan at 1920×1080, switching from Anchored
probes to Pixel Gather reduced repeatable variation in final HDR
luminance from 0.955% to 0.408%. That comparison also changes the denoiser and world-cache capacity.

Disabling the Anchored spatial filter reduced repeatable raw bounce variation on the wall but increased standing-camera
variation. Over 64 stationary frames, retaining wide support only for newly sampled probes also increased final HDR
variation, from 2.03% to 2.65% on the wall and from 1.88% to 2.97% on the floor. Both experiments retained the
32-frame probe history. A motion-only comparison misses this regression.

On the same turn, an offline equal blend of the completed Anchored and Lumen frames reduced final HDR movement on
the wall (2.28% to 1.83%) and at the bench (7.93% to 5.92%), but increased it on the floor (1.76% to 2.75%).
Mixing raw diffuse bounce increased variation on all three regions. Enabling the shared far-field probe cache on
Anchored also increased floor movement to 4.07%. These comparisons used two sampling phases. The percentages here
measure spatial RMS variation over the entire turn, normalized by the held region's mean luminance.

To isolate the diffuse contribution, a separate experiment held the low-frequency bounce fixed in world space on
just the two measured faces. It learned the field from 512 ray samples per visible receiver under fixed lighting.
Wall movement fell to 0.91% and floor movement to 0.79%. This experiment establishes a target for live GI under
camera motion. It requires a new field when the lighting changes.

**Kept in the default path:**
- **Eight-frame re-centring.** On a still camera, each displaced coplanar anchor returns to its tile centre on one of
  eight sampling frames chosen by a hash of its slot (`screen_probe_place.comp`), not all on the first stopped frame.
  The first stopped-frame step of the final image fell from 1.75% / 2.39% to 0.45% / 0.82% (wall–floor / bench
  foot; still-camera control 0.16% / 0.21%). Four frames left a larger step; 32 settled too slowly. Mid-turn drift is
  unchanged, and 64 frames into the hold the difference from a held view is slightly larger (3.08% / 3.69% against
  2.70% / 3.35%).
- **Youth-scaled junction angle test.** Both probe filters apply Lumen's hit-angle test only while a probe is young
  (`ProbeHitAngleStrength` in `screen_probe.glsl`). A settled probe's own history outweighs its neighbours; limiting
  them too removed the light they average at a junction, and the probe's noise wandered there as slow shadows on a
  still camera.

**Tried and removed on 2026-12-03** (the code is in the local checkpoint commit `e4898fe7`):
- **Jittered stateless probes** (Lumen-style, re-placed every frame with no probe history; a second, reprojected mode
  kept probe-space history). They remove the placement dependence: two launches differ by 0.97%, where anchored grid
  offsets 0 and 4 differ by 1.60% (A/A 0.75%). The still junction band improved (7.8% of pixels drift over 5% in 64
  frames, against 11–12% anchored), and with a translation cap on the pixel history the walk band matched anchored
  probes. The wall pan failed (blotch 0.89% against 0.49%), and so did the turn landing: about 20× more bright
  specks and about +4.7 ms at 4K. A stateless probe's one-frame estimate is about 50% noise in the dark band; wherever
  the pixel history resets (1.5–4% of pixels during a pan, in both designs) anchored probes show converged history
  and stateless probes show that estimate. Lumen's full-strength angle test starved one-frame probes (band drift 32%
  against 11% without it). The reprojected mode lost most of the rough reflections' history and drifted more (54%).
- **Near-field split** (per-pixel short rays near the receiver, probes carrying only the far field). The drift lies
  within about 10 cm of the junctions but is carried by far light, so far-only probes still drift; the per-pixel pass
  was never built.
- **Stable tap sets** (one holder per anchor, deduplicated taps, ramped new anchors, a filter over projected anchors).
  The repeatable one-frame change fell from 4.56% to 1.09% (wall–floor) and from 3.18% to 0.30% (bench foot), but the
  30-frame drift after the pixel history moved only from 3.10% to 2.96%, and the user saw no improvement.
- The diagnostics used for this work: churn counters, gather diagnostics and the filter switches.

**Measuring it:**
- Score the per-frame redraw (one-frame change repeated across sampling phases), not frame 330 against a settled
  view. That score mostly saw probe sampling noise and the age gap between 458- and 700-frame-old probe chains;
  against a same-age hold it found only about +1.2% in the wall–floor band.
- Launches with the same `samplingPhase` share sample sequences, so their floors are too low. Use different phases.
- A warped 20-frame span also measures warp, interpolation error and young history; compare the exact-yaw frame
  with a settled render instead. A ±45° swing brings junctions in from the screen edge with young history; use ±10°.
- Debug views are Reinhard-mapped, so bright flicker shows only in the linear final image, and the `.age.f32`
  capture is the gather's probe age, not the pixel-history age.

## Historical per-pixel measurements (2026-11-18)

The measurements below used the earlier per-pixel ReSTIR preset. “Optimal” in these results labels
that captured configuration.

New Sponza, `build/checks/rt-accepted-baseline-20261114/capture-1/setup.zenrender` (setup SHA-256
`f3db78c3…c97ecf`), ZenApp 3840x2160 fullscreen, HW tier, async compute off, RTX 5080. Quality comes
from `tools/gi_quick_gates.py --own-references`, which compares each candidate with its own converged
references. Without that option, different methods and resolutions were scored against the first
candidate's settled image. Cost is Nsight GPU Trace at base clocks, frame median.
ZenApp SHA-256 `a79d85ce…6d9427`, shaders `377f8e9f…7b205b21`. Results are under
`build/checks/gi-config/hw-a` (17.4 min) and `hw-b` (14.1 min).

Every candidate uses 4 diffuse samples per GI texel, the RT pipeline unless noted, and quarter
resolution (960x540) unless noted.

| Candidate | Frame ms (p95) | Static flicker | Static RMS | Pan slow | Pan fast | Dolly | Moving sparks | Light /16 |
|---|---:|---:|---:|---:|---:|---:|---:|---:|
| Previous `balanced`: ReSTIR, 2 neighbors, exact shadows | 16.61 (16.74) | 0.0174 | 0.648 | 0.180 | 0.174 | 0.108 | 8.9 | 0.106 |
| + shadow reuse | 15.19 (15.81) | 0.0174 | 0.648 | 0.180 | 0.174 | 0.108 | 8.9 | 0.106 |
| **+ shadow reuse, 4 neighbors (optimal)** | **15.33 (15.42)** | **0.0167** | **0.631** | **0.145** | 0.203 | **0.101** | 9.0 | **0.083** |
| Previous `balanced` on ray queries | 17.44 (17.63) | 0.0175 | 0.648 | 0.179 | 0.175 | 0.108 | 8.9 | 0.105 |
| Optimal at half resolution (cost only) | 28.84 (28.95) | – | – | – | – | – | – | – |
| ReSTIR + world cache, 4 neighbors | 18.61 (18.84) | 0.0224 | 1.368* | 0.229 | 0.449 | 0.147 | 11.6 | 0.342 |
| Screen probes + world cache | 20.99 (21.20) | 0.0364 | 2.179* | 0.580 | 0.605 | 0.493 | 0.9 | 2.494 |
| Optimal with temporal-only denoiser | 13.84 (13.98) | 0.0371 | 0.658 | 0.302 | 0.459 | 0.210 | 53.8 | 0.245 |

Motion columns are the mean percentage of pixels above 4/255 over eight poses. Light /16 is the
percentage above 4/255 sixteen frames after a light move. The optimal candidate measured 15.33 ms again
in the second run.

\* The static reference is the one-bounce matched CUDA image; world-cache methods add bounces by design,
so their static RMS includes that energy difference. Their flicker and motion columns compare with their
own references and are not affected.

**Decision.**
- **Shadow reuse** saves 1.42 ms (direct visibility 4.70 → 2.86 ms) with every quality metric unchanged.
- **The RT pipeline** beats ray queries by 2.1 ms in total: its trace is slower, but ray-query shadows
  cost 5.1 ms inside `SceneLighting`, and reuse needs the pipeline.
- **Half resolution** (28.8 ms), **the world cache** (18.6 ms) and **screen probes** (21.0 ms) exceed the
  16.7 ms budget at base clocks. The cache and probe methods are also noisier in motion here.
- **Temporal-only denoising** saves 1.5 ms but doubles flicker and motion error and sextuples moving
  sparks.
- **Four reuse neighbors instead of two** add 0.14 ms. Against this harness's recorded A/A spread
  (`build/checks/gi-refinement-phase1-quick`: static flicker ±2%, static RMS ±0.1%, dolly ±1.3%,
  light ±2%, pans ±17–25%), four neighbors reduce static flicker (−4%), static error (−3%), dolly
  (−6%) and light recovery (−21%) outside the spread. Both pan changes (slow −19%, fast +17%) are
  inside it.

The earlier per-pixel preset measured 15.33 ms (65 fps) at base clocks on this view, with 1.4 ms of margin.

**Parity.** Three 64-frame fixed-step launches of the final ZenApp (SHA-256 `c9d1a7a4…5f19892`) write a
bit-identical frame 64 (`d9fe06a5…710a01b7`) with 960x540 GI and no error or validation markers:
- the explicit optimal candidate;
- a setup with `optimal: true` and a deliberately different stored configuration;
- an older explicit setup launched with `--gi-preset=optimal`.

The launches are in `build/checks/gi-config/parity-final`. They were repeated on the build with the
seed experiment and the stricter optimal check (ZenApp `e2eb6185…`, `parity-seed-build`) and wrote the
same frame.

### Per-pixel energy with and without the world cache

The quality table above scores noise. It does not show that the per-pixel methods without the world
cache transport one bounce. `tools/native_gi_energy_gate.py` now takes `--world-cache 0|1` and
`--pixel-divisor` in pixel mode. These runs use the matched uniform fixture
(`build/checks/native-gi/implementation/phase1-uniform.zenrender`, 24 lights, no environment lighting)
and its CUDA reference (`phase1-reference-final/reference.npz`), with 3,830 matched receivers.
Each run is 4,096 frames at 3840x2160 with 960x540 GI, ReSTIR with 4 neighbors, the final ZenApp
(`c9d1a7a4…`) and two launches per candidate (`build/checks/gi-config/energy`, `energy.py`). The
energy tolerance is ±1.49%, three sigma of the reference halves.

| Candidate | Mean irradiance | vs 1 bounce (0.004400) | vs 16 vertices (0.010060) | RMS vs 16 vertices |
|---|---:|---:|---:|---:|
| Optimal (no world cache), launch a / b | 0.004315 / 0.004316 | −1.93% / −1.93% | **−57.10% / −57.10%** | 0.00750 / 0.00750 |
| ReSTIR + world cache, launch a / b | 0.009910 / 0.009896 | +125.2% / +124.9% | **−1.49% / −1.63%** | 0.00376 / 0.00376 |

- Without the cache, the optimal configuration matches the one-bounce reference and lacks 57% of the
  16-vertex indirect light. The real-material Sponza reference shows the same 57% deficit (62% on the
  floor; [Denoiser.md](Denoiser.md#footprint-receivers-2026-11-15)).
- With the cache, energy is within 1.5–1.6% of the 16-vertex reference: launch a is inside the
  tolerance and launch b is 0.14 points outside it. Per-receiver error against the 16-vertex reference
  halves, from 0.00750 to 0.00376. Both values are at or below the reference's own half-to-half
  noise (0.00751).
- Adding cached hit shading to per-pixel ReSTIR cost 3.3 ms (18.61 ms frame) and increased
  noise during motion and after a light change. Those measurements led to the earlier per-pixel
  preset with exact one-bounce hit shading.

### Where the world cache's extra noise comes from

`build/checks/gi-config/hw-c` repeats the quality launch with the cache's multi-bounce feedback off
(`worldCacheFeedback=false`). Hits are then shaded from the cache with one bounce, the same light the
optimal configuration carries. That run used `--no-timing`, so it has no cost figure.

| Same harness, own references | Flicker | Pan slow | Pan fast | Dolly | Moving sparks | Light /16 |
|---|---:|---:|---:|---:|---:|---:|
| Optimal: exact one-bounce hit shading | 0.0167 | 0.145 | 0.203 | 0.101 | 9.0 | 0.083 |
| Cache, one bounce (feedback off) | 0.0162 | 0.138 | 0.200 | 0.100 | 9.3 | 0.195 |
| Cache, multi-bounce (feedback on) | 0.0224 | 0.229 | 0.449 | 0.147 | 11.6 | 0.342 |

- **The cache lookup adds no static or motion noise.** With one bounce it matches exact hit shading
  within the noise band. Its static error against the one-bounce reference is 5% higher (0.663 versus
  0.631), which is the cost of cell quantization.
- **The extra noise comes with the extra light.** Feedback adds 125% more indirect light, so the
  converged frames at the reference poses are 12% brighter (mean 8-bit level 12.6 → 14.1). Flicker
  rose 35%, less than the indirect light it carries. The quality metrics count absolute 8-bit
  differences, so a brighter indirect term scores higher.
- **Motion error with feedback** (fast pan 2.2x) has a likely cause that was not isolated. Cells
  entering view, or changing level with camera distance, restart short histories, and the feedback
  bounce is their noisiest part.
- **Light recovery is slower with any cache.** Exact hit shading uses the new light on the next frame.
  Cached lighting restarts its history on the light signature, which makes recovery 2.3x slower with
  one bounce. Feedback then propagates one more bounce per cache update, which makes it 4.1x slower.
- **The RTXGI-style noise reductions are not implemented.** SHaRC reduces noise relative to
  path-tracing the extra bounces. The uses that would reduce this renderer's noise were planned as
  [GI refinement Phase 3](../GIRefinementPlan.md#phase-3-cache-driven-fixes-for-motion-and-lighting):
  seeding disoccluded receivers from the cache, and cache lighting gradients as history confidence.
  Work stopped after Phase 2. The cache currently only shades hits.

### Native world cache

The cache starts one path from a sampled G-buffer pixel per tile. Hardware records triangle hits in the RT pipeline and shades them in compute. Compute traversal uses the distance field. Both tiers share the directional irradiance records, parent fallback and temporal resolve. The renderer applies each hit's own reflectance and emission.

| Setup field | ZenApp argument | Default | Supported range |
|---|---|---:|---:|
| `worldCacheTileSize` | `--gi-world-cache-tile-size` | 8 pixels | 6–16 |
| `worldCacheHistory` | `--gi-world-cache-history` | 8 updates | 1–128 |
| `worldCacheUnusedFrames` | `--gi-world-cache-unused-frames` | 240 frames | 1–4096 |

A smaller tile launches more fill paths. The history cap counts frames that supplied samples to a cell. Lowering the eviction age frees hash slots for reuse within the allocated table.

### Experiment: seeding disocclusions from the world cache (Phase 3 item 1)

`voxel_gi_world_cache_seed` (`worldCacheSeed`; panel: Denoiser details, cache methods only) is
experimental and off by default.
- **Cache record.** The cache gets a seventh record per cell: returning surface radiance projected along the
  sampled vertices' shading normals, without the cell's direct light or sky escapes. The record count is
  `uWorldCacheData.lightCount.y`, so without the seed the layout, capacity and images are unchanged.
- **Denoiser.** `GIDenoiseTemporalAntiLagBicubicSeed{32,64}` starts a receiver with no diffuse history
  from that record when the matching cell and geometric face have at least 32 samples. The seed is
  weighted as four frames and includes the indirect intensity.

`build/checks/gi-config/seed-a`: per-pixel ReSTIR + world cache, quarter resolution, 4 neighbors,
shadow reuse, own references.

| | Frame ms | Flicker | Pan slow | Pan fast | Dolly | Moving sparks | Light /16 |
|---|---:|---:|---:|---:|---:|---:|---:|
| Cache | 18.85 | 0.0218 | 0.235 | 0.456 | 0.154 | 13.1 | 0.348 |
| Cache + seed | 18.85 | 0.0224 | 0.291 | 0.478 | 0.149 | 11.8 | 0.332 |

**Result: no improvement.**
- Slow pan is 24% worse; at pose 8 the error is 1.9x.
- Fast pan is inside its A/A spread: pose 8 is 36% better, pose 64 is 39% worse.
- Dolly (−3%) and sparks (−10%) improve slightly; static flicker and light recovery are unchanged.
- Likely causes, not isolated:
  - **Bias.** The seed is a cell average along the cell's mean normal, so it differs from the
    receiver's own converged value. At four frames' weight that bias stays visible in slow pans.
  - **Wrong pixels.** The fast-pan error sits in revealed receivers whose reprojection was accepted and
    whose histories are 1–8 frames old ([starting point](../GIRefinementPlan.md#starting-point)).
    The seed only replaces a missing history.
  - **Immature cells.** Cells for newly revealed surfaces may not have 32 updates yet.
- Next candidates: weight the seed by cell maturity and normal agreement; blend it into young
  histories (age < 4) instead of only missing ones; evaluate it per receiver normal, which needs
  indirect-only directional records.

### Limits of the November 18 measurements

- The Compute choice and the automatic resolution below 2160 lines are rules, not measurements.
- One view of one scene was measured.
- A/A was not rerun; the spread comes from the earlier quick-gates run of the same harness at 1080p GI.
- No full test suites were run. The runs were `RenderCoreTest` (`VoxelGIRuntimeSettings.*`, 29 tests),
  `UIDrawPacketTest` (19) and `RuntimeLaunchTest` (22), all passing, plus the ZenApp launches above and
  an editor capture of the panel with Sponza loaded (`build/checks/gi-config/editor/editor-scene.ppm`).
