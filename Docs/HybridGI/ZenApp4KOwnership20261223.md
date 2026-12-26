# Opaque material ownership and reuse

The renderer retains the draw order and depth fix for the [previous mismatch](ZenApp4KPrimary20261223.md). Forward shading samples base color independently. The G-buffer keeps its RGBA16F emission and occlusion attachment. The 4K results below describe the December 23 experiment, including the wider attachment that was subsequently removed.

## Ownership

* [Scene culling](../../ZenRender/Source/Features/SceneCullingFeature.cpp) preserves scene order for those receivers. Contiguous draws can still use one indirect call across materials when the pipeline and cull mode agree. The existing 64-byte record carries the material alongside the node. Single-material batches keep the uniform index.
* [G-buffer and coverage](../../ZenRender/Source/Features/GBufferFeature.cpp) use less-or-equal depth in that mode. The last covered triangle wins, including ties inside a draw. Direct drawing uses the same rule as GPU culling. Fully deferred scenes keep their original depth and grouping policy.
* [Base color and alpha](../../ZenRender/Shaders/Common/material_surface.glsl) use the same texture in coverage, receiver generation, scattering and forward shading. The specular-glossiness workflow uses diffuse alpha. The general material evaluator consumes the existing sample.
* [Receiver generation](../../ZenRender/Shaders/SceneRenderer/offscreen_surface.glsl) leaves emission and AO to the forward color pass. Coat receivers retain their packed height data.
* [Forward shading](../../ZenRender/Shaders/SceneRenderer/forward_material.glsl) uses the same scene order and coverage as receiver generation to resolve depth ties. Depth equality alone cannot identify the winning primitive. Transmission and blending keep their independent shading.

## Base color experiment

The build labeled **Final** below stored full-precision base RGB and a one-based material index in an RGBA32F attachment. Unmasked opaque triangles with prefilled receiver depth and no clearcoat could reuse that color. The wider attachment added 63.28 MiB of logical storage at 3840×2160 before allocator rounding or reuse, even when no triangles could reuse the color. Both passes still needed normal and metallic/roughness inputs. The forward pass needs primitive-local derivatives and the authored tangent frame for integrated GGX.

## Matched evidence

The [temporary ownership probe](../../build/gi-4k-5ec349ec/winnerprobe-result.csv) used the ordering fix with independent material evaluation, before adding the color handoff. It compared the final writer's node and facing, material and draw-local primitive ordinal. The ordinal alone is local to each draw. The diagnostic output is excluded from the final shaders.

| Fixed view | Measured pixels | Previous material mismatches | Remaining node, material or ordinal mismatches |
|---|---:|---:|---:|
| Harbor Ward New, frame 101 | 7,712,441 | 763 | 0 |
| Cyberpunk, frame 149 | 8,092,910 | 4,265 | 0 |

The probe also flagged 28,960 and 32,291 emission differences against a stored half-float maximum. These are separate from ownership. The final path evaluates emission once in forward. The [final image comparison](../../build/gi-4k-5ec349ec/surfacelit-handoff.csv) used the corrected ordering with independent evaluation as the control. All 5,028 previously mismatched sites were within one RGB8 level. All 12 selected same-material highlights matched exactly in linear RGB, including [46,656 at (3765, 1184)](../../build/gi-4k-5ec349ec/surfacelit-handoff-examples.csv). In the full images the largest channel differences were 5 and 35 display levels. One Cyberpunk pixel exceeded 32. [Mean linear RGB](../../build/gi-4k-5ec349ec/surfacelit-energy.csv) changed by −0.0057% and −0.0040% respectively. The comparison with the older renderer also includes the intended change to the surface receiving GI.

## Fixed camera costs

ZenApp Release on RTX 5080, fullscreen Vulkan hardware GI, threaded RHI, async compute off, fixed step and TAA. Render, GI and output were each 3840×2160. The [single-run screen](../../build/gi-4k-5ec349ec/surfacelit-presents.csv) measures 200 present intervals after 100 unscored frames. Values are mean / p95 in milliseconds. Validation captures ran separately.

| Scene | Original | Ordering only | Final | Final FPS |
|---|---:|---:|---:|---:|
| New | 38.59 / 55.47 | 35.39 / 39.94 | 38.87 / 51.56 | 25.73 |
| Cyberpunk | 38.88 / 41.36 | 43.13 / 57.57 | 43.53 / 59.28 | 22.97 |

Cyberpunk regressed. All four builds with ordered receivers saw 15 intervals above 50 ms there. The original saw zero. ZenApp's peak device-local VMA allocation rose by 191.25 MiB in both scenes, from 8,857.34 to 9,048.59 MiB in New and from 8,777.62 to 8,968.87 MiB in Cyberpunk. The ownership-only build had the original memory peak. The device-wide samples also include unrelated allocations. This screen cannot establish a repeatable speedup or isolate a GPU pass cost. Both native 4K performance gates remain open.

## Memory check after removing color reuse

On December 25, one 300-frame ZenApp Release run per scene repeated the archived setup and launch arguments on the RTX 5080. Render, GI and framebuffer extents were all 3840×2160. Both runs used fullscreen Vulkan hardware GI, threaded RHI, async compute off and TAA. Peak device-local VMA allocations matched the ordering-only build exactly at 8,857.34 MiB in [New](../../build/checks/zentest/gi-fixes-20261225-0652/vram/New/actual.json) and 8,777.62 MiB in [Cyberpunk](../../build/checks/zentest/gi-fixes-20261225-0652/vram/Cyberpunk/actual.json). Each peak was 191.25 MiB below the wider attachment build. This check did not measure frame pacing.

## December 23 validation

The [coplanar fixture](../../ZenTest/RenderCore/GPU/Modules/SceneCullingRasterTests.inl) checks repeated materials, a discarded final cutout, a material edit and direct and indirect drawing. All four execution configurations passed. The full Release build, policy checks, 20 unit targets and 12 GPU targets passed. The [PR log](../../build/gi-4k-5ec349ec/surfacelit-pr.log) records the visual checks separately.

The visual tier remains red. [Comparison with the retained build](../../build/gi-4k-5ec349ec/surfacelit-pr/visual-differences.csv) found the same 111 passes and 71 failures on all 182 checks at unchanged thresholds. The existing failures are in PG02 (3), PG03 (57), PG04 (7) and PG06 (4). Numerical results changed in 100 checks. The largest absolute changes in mean FLIP, relative energy error and SSIM were 0.000645, 0.000786 and 0.001050 respectively. The city snapshots used required Vulkan validation. No VUID errors were reported. These checks do not establish moving city frame times or bitwise image identity.

The [evidence bundle](../../build/gi-4k-5ec349ec/surface-evidence.zip) includes the source snapshots and patches, build hashes, launch metadata, timing samples, quality comparisons and cleanup manifest. The broader performance goal is paused.
