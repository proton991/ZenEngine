# Native 4K opaque surface ownership in Harbor Ward

## Why the previous mixed renderer lost light

The [mixed lighting trial](ZenApp4KPerformance20261223.md) replaced the second opaque raster pass on basic triangles with a full-screen lighting pass. The change reduced work but could erase a bright surface. Two independent problems would have to be solved before relying on that substitution.

1. **The two raster passes can select different materials.** [GBufferFeature](../../ZenRender/Source/Features/GBufferFeature.cpp) tests strictly less depth. Its indirect draw groups follow material batches. [ForwardFeature](../../ZenRender/Source/Features/ForwardFeature.cpp) draws opaque triangles against that depth with less-or-equal comparison, preserving the original order. Equal-depth fragments can change the last color writer. The [receiver identity](../../ZenRender/Shaders/SceneRenderer/offscreen_surface.glsl) tracks node and facing. It cannot identify a material within the node.
2. **The two lighting paths evaluate different inputs.** The [forward shader](../../ZenRender/Shaders/SceneRenderer/forward_material.glsl) uses the authored tangent frame, mapped normal and screen-space differentials for [pixel-integrated GGX](../../ZenRender/Shaders/Common/pixel_ggx.glsl). [Deferred direct light](../../ZenRender/Shaders/SceneRenderer/deferred_direct.glsl) uses a point evaluation with packed surface attributes. A matching material index alone cannot reproduce the integral. Different triangles can also share a material.

The read-only UE5 5.9.0 reference separates RenderPrePass, RenderBasePass and RenderLights in Engine/Source/Runtime/Renderer/Private/DeferredShadingRenderer.cpp. In RTXGI v2.9.0 Samples/IndirectDiffuse/Shaders/Pathtracer.hlsl, the caller of DecodeGBuffer reads separate diffuse and specular data, reconstructs position from depth and then reads the geometric normal and plane distance to correct that position. Those layouts offer design examples. Neither establishes a lossless substitution for ZenEngine's forward data.

## Matched diagnostics

For [New frame 101](../../build/gi-4k-5ec349ec/primaryowner-capture-New/control.json) and [Cyberpunk frame 149](../../build/gi-4k-5ec349ec/primaryowner-capture-Cyberpunk/control.json), ZenApp ran required validation at 3840×2160 framebuffer, render and GI extents. The [first probe](../../build/gi-4k-5ec349ec/primaryclass.py) exported the final opaque fragment's flags, maximum direct channel and maximum emission channel. The [second probe](../../build/gi-4k-5ec349ec/primaryowner.py) added a temporary R32_UINT material attachment and compared the node and material from both passes. The extra attachment alone would take 31.64 MiB before allocation rounding. Neither build supplies performance timings.

The [comparison](../../build/gi-4k-5ec349ec/primarymatch.py) matches these observations to the archived P0 and mixed images by frame, projection bits, GI sample phase, settings and a bitwise check on the four receiver guides in the 512×512 crop. Linear RGB comes from the full-resolution HDR capture. The displayed RGB8 comparison includes temporal processing, so an association at the same coordinate cannot attribute neighboring or prior-frame errors to an individual fragment. The probes ran on the restored pre-grouping renderer. They diagnose the earlier images across builds. No screen captures from the diagnostic shaders were used for quality sign-off.

| Observation | New | Cyberpunk |
|---|---:|---:|
| Pixels with both measurements | 7,712,441 | 8,092,910 |
| Different nodes | 0 | 5 |
| Different materials | 763 | 4,265 |
| Different maximum emission | 245 | 4,025 |
| Squared display error at different materials | 40.39% | 58.53% |
| Squared linear error at different materials | 85.05% | 0.017% |
| Pixels using the GGX integral | 525,562 | 894,900 |
| Squared linear error where the integral ran | 6.27% | 99.98% |
| Pixels with a displayed channel error above 32 levels | 1,410 | 2,746 |
| Of those, pixels with a material mismatch | 219 | 1,332 |

The [per-group counts](../../build/gi-4k-5ec349ec/primary-owner-groups.csv) overlap. The [peak comparisons](../../build/gi-4k-5ec349ec/primary-owner-peaks.csv) use one-based material codes. At (2798, 1314) in New, material 546 had zero emission in the GBuffer. Forward material 550 emitted 0.549 in its brightest channel. The displayed pixel went from (218, 203, 184) to (1, 1, 1). Cyberpunk's corresponding extreme at (2491, 1292) changed from (48, 225, 226) to (3, 4, 2), with materials 688 and 693. Both pairs shared a node. In contrast, the 6,112-unit linear peak at (3765, 1184) in Cyberpunk had material 291 in both passes, zero emission, and a 46,656-unit direct highlight. See the [original RGB values](../../build/gi-4k-5ec349ec/mixed-primary-peak.csv).

## Implications for the next experiment

The [eligibility screen](../../build/gi-4k-5ec349ec/primary-categories.csv) found ordinary reconstructed default-dielectric fragments at 78.06% and 95.60% of all pixels. Excluding mapped surfaces, active integrals, visibility retries, mismatched ownership and emission leaves only 152,232 and 1,144,341 pixels. Those are observed fragment categories. They cannot be known as a static eligibility rule for an entire draw.

The [earlier matched traces](../../build/gi-4k-5ec349ec/solid-nsight.csv) place ForwardOpaque at 3.47 / 3.57 ms fixed / moving in New and 5.01 / 5.01 ms in Cyberpunk. These spans are optimistic limits for eliminating the entire pass. The visibility pass still has separate consumers. Preserve the real last writer, fragment derivatives, material sampling and layer order when testing a smaller command stream. The original mixed path and both diagnostic shaders remain excluded from the renderer.
