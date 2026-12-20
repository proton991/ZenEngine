# Phase 5A · Separate per-pixel reflection sampling

**Stopped for raw signal review.** The experimental `per-pixel-diffuse` method traces a separate reflection direction at native resolution when specular GI is enabled. The default remains `screen-probes`. The [earlier motion review](PerPixelDiffusePhase5.md) covers a different build. Neither motion approval nor removal of the old paths has been authorized.

[Static view](../../build/per-pixel-diffuse/specular-review/final/static.png) · [Lighting components](../../build/per-pixel-diffuse/specular-review/final/components.png) · [16 frames at 8 fps](../../build/per-pixel-diffuse/specular-review/final/separate.mp4) · [Measurements](../../build/per-pixel-diffuse/specular-review/final/report.json)

## Receiver and lighting contract

- [GlossyReflections](../../ZenRender/Source/Features/GI/GlossyReflectionsFeature.cpp) schedules `PerPixelSpecularTrace` and `PerPixelSpecularShade`. The [shared pass declarations](../../ZenRender/Source/Features/GI/ScreenProbeGatherFeature.cpp) use one transient RGBA32UI hit texture per lobe. The graph tracks its producer and consumer. No reflection history or persistent probe storage is needed. The specular hit texture alone is 126.6 MiB at 3840×2160 before any graph memory reuse. This is a size calculation, not measured peak VRAM.
- Each eligible opaque pixel has one cosine-weighted diffuse trial and one independently scrambled [specular trial](../../ZenRender/Shaders/VoxelGI/per_pixel_specular.glsl). Metals still receive reflections when they have no diffuse trial. Isotropic surfaces below the 0.06 mirror limit use the deterministic reflection direction. The remaining surfaces use GGX visible-normal sampling with the material tangent and anisotropy. The coated receiver uses the existing coat guide. Each trial issues at most one primary ray. Directions below either horizon contribute zero without retrying. Direct-light visibility rays, compact-source visibility and transmission continuations are separate work.
- [Reflection shading](../../ZenRender/Shaders/VoxelGI/per_pixel_specular_shade.comp) uses the correlated Smith visibility ratio and Schlick Fresnel. The shader divides out the single-scatter response that scene lighting will apply. It preserves the existing material compensation and AO. The alpha channel carries zero remaining prefiltered environment contribution. Disabling specular GI restores unoccluded environment lighting.
- Both lobes use [shared recorded hit lighting](../../ZenRender/Shaders/VoxelGI/per_pixel_hit_lighting.glsl) for emission, reflected diffuse light and material transmission. Mirror misses use the full sky. Other reflections remove compact environment sources from straight escapes and add them once using receiver visibility. The `ScreenProbeSources` name denotes this visibility work. No probe placement, lighting atlas, interpolation, coarse glossy lattice or uncovered-pixel pass runs on this method.
- Sampling uses the last accepted frame count. The diffuse freeze switch leaves the specular sequence running. The optional world table supplies higher diffuse bounces only. The per-pixel specular signal is raw even with the diffuse denoiser enabled. Secondary specular bounces, dedicated specular reconstruction and stochastic lobe selection are outside this step.

## Bistro at the supplied pose

The [launch manifest](../../build/per-pixel-diffuse/specular-review/final/raw/zen.run.json) records Release ZenApp `EC2578234A99`, [shader manifest](../../build/per-pixel-diffuse/specular-review/final/raw/shaders.json) `51F27AC8701D`, input hashes and all arguments. The hardware RT pipeline ran on an RTX 5080 with threaded RHI, async compute disabled, a 2240×1260 window and native rendering. All eight launches used required Vulkan validation. The [camera](../../build/per-pixel-diffuse/static-bollards/camera.json) is fixed at the supplied eye and target. TAA, GI filtering, histories and higher bounces are off.

Frames 5–20 use samples 8–23. In the 480×384 crop at (832,560), the fixed bright pattern by the bollards was absent on inspection. Fine-grained noise is prominent. Over 79,649 fully covered pavement pixels, the correlations of signed consecutive specular luminance changes at offsets of 4, 8 and 16 pixels were 0.00017, 0.00171 and 0.00160. This measures how changes cluster. It does not establish the correct brightness of a stationary feature. Two 8×8 patches centered at (1040,679) and (1040,729) measured 0.02675 and 0.01569 mean specular luminance over 16 frames. There is no matched RTXGI reference at this pose.

Three-frame controls used the same projections. Switching specular GI off left diffuse lighting and both raw diffuse observations bit-identical. Freezing diffuse fixed its output while specular continued changing. Frozen diffuse, spatial-only diffuse and fresh higher bounces each produced the exact same specular samples as the unfiltered run. The fresh run allocated 524,288 world records. All runs reported zero screen probes.

## Accuracy and motion remain open

The [matched total-color comparison](../../build/per-pixel-diffuse/specular-review/final/pt/metrics.json) uses the two verified 1920×1080 poses, the non-emitting package, uniform environment and 1,024 spp RTXGI path-traced images. The column values are differences in mean scene-linear luminance relative to RTXGI. The candidate is an individual raw frame at each pose. Different path depths, jitter and material responses limit attribution.

| Pose | Frame | Shop | Grilles | Paving | Foliage |
| --- | ---: | ---: | ---: | ---: | ---: |
| 7 | −0.575% | −18.1% | −8.2% | +12.0% | +59.4% |
| 8 | −0.468% | −17.1% | −6.1% | +11.7% | +60.1% |

Regional errors cancel in the overall mean. The foliage region measured about 0.0224 against 0.0140. Neither a small whole-frame difference nor the static crop establishes energy correctness.

The [moving raw check](../../build/per-pixel-diffuse/specular-review/final/walk/motion.json) uses the 2240×448 band starting at (0,410) on frames 10–12. Reprojection rejects mismatched ID, depth, normal, coverage and invalid diffuse trials. Each block requires 75% support. A reversal changes sign and moves at least ten display levels in both directions. The [component breakdown](../../build/per-pixel-diffuse/specular-review/final/walk/channels.json) assigns a lobe only if its absolute linear change dominates both intervals.

| Width | Display change RMS | Reversals / tracked | Diffuse dominant twice | Specular dominant twice |
| --- | ---: | ---: | ---: | ---: |
| 1 | 64.48 | 202,710 / 526,437 | 157,663 | 15,652 |
| 8 | 8.41 | 504 / 5,822 | 469 | 5 |
| 16 | 4.16 | 8 / 1,192 | 8 | 0 |

This is a raw three-frame diagnostic. It cannot replace normal-speed motion review, denoising validation, material-specific comparisons or warmed performance profiling.

## Checks

[665 RenderCore unit cases](../../build/per-pixel-diffuse/specular-review/unit-final.log) and [38 RenderCore GPU cases](../../build/per-pixel-diffuse/specular-review/gpu-suite.log) passed through CTest. The [focused matrix](../../build/per-pixel-diffuse/specular-review/gpu-final.log) passed both GPU checks in all four execution modes. The shader calibration checks a white conductor at unit roughness against the analytic single-scatter integral for view cosines 1 and 0.5. The graph check exercises specular enablement, disabled probe work, cache independence and transitions back to the existing method.

To inspect this pose interactively from the repository root, use the [saved setup](../../build/per-pixel-diffuse/static-bollards/Bistro-Bollards.zenrender).

```powershell
build/x64-windows-msvc-release/bin/ZenApp.exe --setup=E:/Dev/ZenEngine/build/per-pixel-diffuse/static-bollards/Bistro-Bollards.zenrender --windowed --width=2240 --height=1260 --backend=hardware --rhi=threaded --async-compute=0 --gpu-culling=1 --gi-method=per-pixel-diffuse --gi-specular-occlusion=true --gi-denoiser=off --gi-higher-bounces=off --taa=0
```
