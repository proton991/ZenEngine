# Upscaler Plan: DLSS and FSR

Goal: ship ZenEngine at 4K output with a temporal upscaler: DLSS Super Resolution on NVIDIA RTX GPUs, FSR on
every other Vulkan GPU, and the current native image when neither is available. Quality comes first. An
upscaled frame must not be noisier, blurrier or laggier than today's native frame in the fast-turn test
(`tools/gi_turn_noise.py`), the only GI noise test since 2026-11-27. Frame time is this phase's second target.

Revised 2026-11-28 against engine `a7e1efb0` with ZenRHI `82dfd97`, after the ZenRHI refactor and the
turn-recovery work ([HybridGI/TurnRecoveryPlan.md](HybridGI/TurnRecoveryPlan.md)).

## Where the engine stands (2026-11-28)

- **Native 4K quality and cost.** The fast-turn test on New Sponza (HW RT screen-probe GI, RTX 5080, ball off,
  `build/turn-noise-tool/rhi-refactor`) gives:

  | Leg | Frames 1 / 2 / 3, % noisy | Settles | Flicker, frames 1–3 |
  |---|---|---|---|
  | First visit | 7.46 / 4.85 / 3.60 | frame 128 (~2.6 s) | 0.20% |
  | Return | 3.19 / 2.17 / 1.73 | frame 64 (~1.3 s) | 0.13% |
  | Revisit | 7.39 / 4.67 / 3.42 | frame 128 (~2.6 s) | 0.18% |

  - Pixels more than 24 levels off stay at or below 0.009%.
  - The still-camera floor is 0.000% noisy, with RMS 0.029–0.033.
  - Frame time is 19.7–20.5 ms holding still and 27–33 ms while turning. The light ball adds about 5 ms and
    makes frames 1–3 13–16% noisier.
  - Most of that time should scale with rendered pixels: G-buffer, receiver visibility, 162,000 screen probes,
    gather and lighting. That is an expectation; U2 measures it.
- **Convergence counts frames, not seconds.** The young-probe windows, probe history, the 32-frame pixel
  history and the world cache's 128-update window all advance per frame. A faster frame settles sooner in
  seconds with no change in per-frame quality. To settle 128 frames within the 1.0 s target, a frame must
  take at most 7.8 ms.
- **No temporal anti-aliasing, no camera jitter, no render scale.** Every pass renders at the view's extent.
  [RenderCoreImprovementPlan.md](RenderCoreImprovementPlan.md) (Phase 2, step 4) holds render scale back until
  a pass upscales the lit result.
- **Motion vectors already exist on the hybrid path.**
  - The G-buffer writes `offscreen_motion` (RG32F, previous minus current NDC) from per-node previous model
    matrices (`BuildPreviousModels`, `DeferredLightingRenderer.cpp:348`), see `offscreen_surface.glsl:76`.
  - In pixels it is `motion * 0.5 * extent`, the same direction DLSS and FSR expect (current to previous).
  - Gaps:
    - Sky and other pixels without G-buffer geometry keep the clear value 0, which is wrong under camera
      rotation.
    - Points behind the previous camera also get 0. `offscreen_position.w` carries the previous clip w, and
      GI's receiver reprojection reads a value of 0 or less as "behind". The upscalers see only the vector.
    - Forward translucent surfaces write no motion.
    - Scenes without the hybrid G-buffer have no motion target at all.
- **Composition.** `DeferredLightingRenderer` has two endings.
  - **Without forward materials,** `deferred_lighting.glsl` tone-maps (Reinhard, then sRGB) and writes the
    view's colour target directly.
  - **With forward materials (or a luminance capture,** `DeferredLightingRenderer.cpp:1025`), the lighting
    writes clamped HDR to `forward_hdr`. This is the `gbuffer.worldOrigin.w` switch: unlit colours take the
    inverse tone curve. Translucent layers blend there, and `ForwardToneMap` applies Reinhard and sRGB.
  - **Display-space blending.** Only when a material asks for it (`materialProperties.y` with blend mode) does
    the frame add `forward_display_linear`. Opaque light is Reinhard-compressed into it first, and those
    layers blend in display space.
  - **After tone mapping,** `BuildLightMarkers` draws the light ball (`CameraLightBall`) and the light markers
    into the view's colour and depth targets.
- **Depth and exposure.** Depth is standard `[0, 1]` (`GLM_FORCE_DEPTH_ZERO_TO_ONE` in `Math.h`, `eLess`), not
  reversed. There is no exposure: the Reinhard curve takes scene radiance directly.
- **ZenRHI interop after the refactor.**
  - **Device creation.** The engine builds the device from an `RHIDeviceDesc` (`RenderConfig::rhiDevice`,
    created through `CreateRHIChecked`).
    - The desc already carries one host callback: `surfaceExtensions`, a function returning the window
      system's instance extensions.
    - Device extensions are a fixed table indexed by `VulkanDeviceExtensionName` (`kDeviceExtensionNames` in
      `VulkanExtension.cpp`), enabled through a bitset. There is no host hook for either list.
  - **Native handles.** `VulkanInterop.h` exposes only `GetVulkanDeviceHandles()`: instance, physical device
    and device.
    - ZenRHI loads Vulkan through volk, and the struct carries no `vkGetInstanceProcAddr` or
      `vkGetDeviceProcAddr`.
    - The README's native-recording contract names `GetVkHandle()` and
      `VulkanCommandBuffer::InvalidateCachedState()`. Both live in ZenRHI's `Source/`, which only tests include,
      so engine code has no route to a native image, view or command buffer.
  - **Window precedent.** `RHIWindowHandle` passes a `VulkanSurfaceProvider` (from `VulkanSurface.h`) as an
    opaque pointer. That is the pattern for Vulkan-specific host hooks in a backend-neutral desc.
  - **RDG pass kinds.** RDG has graphics, compute, ray-tracing, dispatch and transfer passes. None records
    native commands.
- **GI assumes a fixed pixel grid when the camera stops.**
  - `HybridGIRenderer.cpp:1143` (`unchangedReceivers`) compares projection-view matrices for exact equality
    and passes the result in `resolution.w`.
  - The pixel history, receiver visibility (4×4 reuse), probe sources (8×8 reuse), placement and the glossy
    temporal pass reuse history 1:1 when it holds.
  - With jitter it never holds, so the still-camera floor (0.000% noisy) is at risk.

## What shipped engines do

- **NVIDIA's own Vulkan integration**, read from the local RTXGI 2.9.0 checkout (`E:\Dev\RTXGI`, Donut
  `src/render/DLSS-VK.cpp`):
  - It calls NGX directly, without Streamline.
  - Required extensions are queried before instance and device creation (`DLSS::GetRequiredVulkanExtensions`,
    which drops `VK_EXT_buffer_device_address` because the core feature is used) and passed as *optional*
    extensions.
  - `NVSDK_NGX_VULKAN_Init` takes the three device handles; capability comes from
    `NVSDK_NGX_Parameter_SuperSampling_Available`.
  - One feature is created per input and output extent with `IsHDR | MVLowRes` (plus `DepthInverted` for
    reverse-Z).
  - Each frame it moves inputs to shader-read and the output to storage, then fills `NVSDK_NGX_Resource_VK`
    from the image, view, format and extent.
  - It passes the pixel jitter offset and a reset flag, calls `NVSDK_NGX_VULKAN_EvaluateFeature_C` on the
    native command buffer, and clears the RHI's cached state.
  - Ray Reconstruction is the same feature with `NVSDK_NGX_Feature_RayReconstruction`, plus diffuse albedo,
    specular albedo and packed normal-roughness guides.
  - Its SDK copy is DLSS 310.9 (`nvngx_dlss.dll`, `nvngx_dlssd.dll`). The headers mark
    `NVSDK_NGX_VULKAN_RequiredExtensions` deprecated in favour of
    `NVSDK_NGX_VULKAN_GetFeatureInstanceExtensionRequirements` and `...DeviceExtensionRequirements`. The
    device query takes the instance and the physical device.
- **Donut's jitter.** `PlanarView` applies the pixel offset as an NDC translation after projection and keeps
  "no offset" matrices for motion vectors. The pathtracer's motion vectors use `matWorldToClipNoOffset` for
  both frames. Points behind the previous camera get an off-screen vector, not zero.
- **DLSS mode scales** (RTXGI sample `UI.h`):

  | Mode | Scale |
  |---|---|
  | DLAA | 1 |
  | Quality | 1/1.5 |
  | Balanced | 1/1.68 |
  | Performance | 1/2 |
  | Ultra Performance | 1/3 |
- **AMD FSR** ([upscaler manual](https://gpuopen.com/manuals/fsr_sdk/techniques/super-resolution-upscaler/),
  [FSR SDK](https://gpuopen.com/amd-fsr-sdk/)):
  - The same FSR API covers FSR 3.1.x and the ML upscaler (FSR 4.1). FSR SDK 2.4.0 (October 2026) added
    Vulkan at parity with DX12
    ([release notes](https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/releases)).
  - The ML path runs on Radeon RX 6000 and newer and on listed Ryzen AI APUs. Other GPUs, NVIDIA included,
    get FSR 3.1.6.
  - Vulkan setup takes `VkDevice`, `VkPhysicalDevice` and `vkGetDeviceProcAddr`. Resources go through
    `ffxApiGetResourceVK`, inputs in `SHADER_READ_ONLY_OPTIMAL`, and the manual lists no extra extensions.
  - Ship `amd_fidelityfx_loader_vk.dll` and `amd_fidelityfx_upscaler_vk.dll`.
  - Recommendations:
    - Jitter: Halton(2,3) with `ceil(8 · ratio²)` phases.
    - Mip bias: `log2(render / display) − 1`.
    - Motion vectors: unjittered, in pixels via `motionVectorScale`.
    - Masks: a reactive mask (R8) for alpha-blended surfaces without motion, or the
      `GenerateReactiveMask` helper from opaque-only and final colour.
- **Lumen** relies on TSR to remove its per-frame probe-placement jitter. It places screen probes on the
  jittered G-buffer and accepts sub-pixel motion in its temporal filters rather than requiring exact reuse.

## Decisions

1. **Integrate DLSS through NGX directly, following Donut's `DLSS-VK.cpp`; don't adopt Streamline.**
   Streamline adds instance and device interposition that ZenRHI does not need. Frame generation and Reflex
   are out of scope.
2. **Use FSR through the FSR API**, letting it pick FSR 4 or 3.1 by capability. Don't write an in-house
   TAA: FSR 3.1 runs on every Vulkan 1.2 GPU this engine targets. "Off" (native, no AA) stays available and
   remains the default until the gates below pass.
3. **Select by capability, never by vendor or device ID:**
   1. DLSS when NGX reports Super Resolution available.
   2. Otherwise FSR when the FSR context creates.
   3. Otherwise Off.
4. **Use one composition when an upscaler is on, and upscale the Reinhard-compressed linear image, not HDR.**
   - **Force the forward composition** whenever an upscaler is on, as the luminance capture already does. The
     lighting then writes `forward_hdr` for every scene, and the swapchain-direct deferred ending is no
     longer used.
   - **Split `ForwardToneMap`:** Reinhard at render resolution, sRGB encode at output resolution.
   - **Upscaler input:** the Reinhard-compressed result with translucent layers composited. Layers that blend
     in display space keep their look.
   - DLSS gets no `IsHDR`, FSR no `HIGH_DYNAMIC_RANGE`; exposure is 1.
   - **After the upscaler,** at output resolution: sRGB encode, light markers and UI.
   - **The light ball** (`CameraLightBall`) moves before the upscaler, at render resolution, with its own
     motion vectors.
5. **Motion vectors stay previous minus current, computed from unjittered matrices.** The scale to pixels is
   `0.5 · render extent`, and both SDKs take low-resolution motion vectors.
6. **Screen probes stay 8 render pixels apart.** At Quality a probe covers 12 output pixels. Denser probes are
   tried only if the gates miss.
7. **Measure quality with the fast-turn test at output resolution.**
   - Each run is scored against its own settled image, so the test works unchanged for upscaled frames.
   - A cross-run comparison of the settled images adds the "not blurrier" check: upscaled against native.

## Stages

Each stage ends with a validation-layer launch and the short checks named in it.
- **Quality:** the fast-turn test (one launch, about 3 minutes) runs at stage gates. Captures and
  `settled-references.npz` stay only for runs a later comparison needs.
- **Performance:** FPS, `--profile` and Nsight runs happen at the U4 and U5 gates, with your go-ahead.
- Close RTSS before every native run.

### U0. SDK intake

- Add `ZEN_WITH_DLSS` and `ZEN_WITH_FSR` CMake options, both off by default until U4 and U5 pass.
  - Pin the DLSS SDK at the commit RTXGI uses (`a8ed84e2`, SDK 310.9) and FSR SDK 2.4.0 as
    `zen_declare_dependency` archives with SHA-256. Check for newer releases at intake; the pin is a
    starting point.
  - Copy each runtime DLL next to `ZenApp.exe`.
  - This needs your approval: it downloads the archives. The DLSS files already exist under
    `E:\Dev\RTXGI\External\Donut\thirdparty\DLSS`; a `ZEN_DLSS_SDK_DIR` override can point there instead of
    downloading.
- Licences:
  - DLSS: the SDK's `LICENSE.txt` and the RTX UI guidelines in its `doc/` folder.
  - FSR: AMD's binary licence for the DLLs; the source files carry MIT-style terms.
  - Record what redistribution requires.
- **Exit:** the engine builds with each option on and off, and `ZenApp.exe` starts with the DLLs present
  and with them missing.

### U1. ZenRHI interop (ZenRHI submodule first)

- **Vulkan extension provider.**
  - `VulkanInterop.h` declares a provider with two callbacks:
    - instance extensions, called before `vkCreateInstance`;
    - device extensions given the `VkInstance` and the selected `VkPhysicalDevice`, called after
      physical-device selection, because NGX's device query needs both.
  - `RHIDeviceDesc` stores it as an opaque pointer, the way `RHIWindowHandle` stores a
    `VulkanSurfaceProvider`.
  - **ZenRHI side:**
    - Instance names join the list `GetEnabledInstanceExtensions` builds beside `surfaceExtensions`.
    - Device names are appended after the fixed `kDeviceExtensionNames` table, outside the enum bitset.
    - Unsupported names are skipped and logged.
  - NGX's feature-requirement queries feed both callbacks.
- **Native handles.**
  - `VulkanDeviceHandles` gains `vkGetInstanceProcAddr` and `vkGetDeviceProcAddr`, the volk-loaded entry
    points that NGX initialization and FSR's Vulkan backend take.
  - `VulkanInterop.h` gains `GetVulkanImage`, `GetVulkanImageView` (with format and subresource range) and
    `GetVulkanCommandBuffer`, all borrowed, under the existing lifetime contract.
  - The README's native-recording section points at these public accessors, replacing the internal
    `GetVkHandle()`.
- **RDG native pass.**
  - It is a sixth pass kind beside graphics, compute, ray-tracing, dispatch and transfer.
  - It declares sampled and storage textures, and RDG transitions them to `SHADER_READ_ONLY_OPTIMAL` and
    `GENERAL`.
  - Its callback receives the native command buffer and handles. RDG calls `InvalidateCachedState()`
    afterwards, inside ZenRHI, so the engine never touches it.
  - It runs on the graphics queue and is never culled once it has outputs.
  - RDG metrics list it like other passes, and GPU timing covers it.
- **Exit:**
  - `ZenRHI::TestSupport` (`FakeRHI`) tests cover the provider callbacks and the pass's barriers.
  - A trivial native pass (`vkCmdClearColorImage` on an RDG texture) passes validation in ZenApp.
  - Push order follows AGENTS.md: ZenRHI, then the engine pointer.

### U2. Render extent separate from output extent

- **RenderView** gains a render extent alongside the output extent. Everything scene-side renders at the
  render extent: G-buffer, GI, shadows, lighting, forward and translucent passes. That includes
  `ScreenProbeGI`'s grid, the spread pass's tile neighbourhood and the world-cache tile paths.
- **Composition restructure** (Decision 4).
  - With an upscaler (or the bilinear stage) on, the forward composition is forced, and `ForwardToneMap` is
    split.
  - Both endings meet in one upscale stage. Its first implementation is a bilinear copy, so render scale
    works before any SDK.
  - Then an output-resolution display pass (sRGB), light markers and UI.
  - With the upscaler off, today's two endings stay as they are.
- **Light ball** moves before the upscale stage (render-resolution colour, depth and motion).
- **Mip bias.** Material samplers take `log2(render / output) − 1`, recreated when the ratio changes.
  G-buffer, lighting and post samplers stay at 0. Confirm the DLSS guide's value in U4.
- **ZenApp:**
  - Add `--upscaler=off|bilinear|dlss|fsr|auto` and
    `--upscale-mode=native|quality|balanced|performance|ultra`.
  - Log render and output extents at startup and in capture and profile metadata, as AGENTS.md requires.
  - Captures read the output image.
  - `gi_turn_noise.py` passes the flags through `--zenapp-arg` and records both extents in its report.
- **Exit:**
  - At scale 1.0 with the upscaler off:
    - GI-off captures are byte-identical to `a7e1efb0`.
    - GI-on, native launches are not bit-identical (atomic cache accumulation), so the turn test must stay
      within launch variance of `build/turn-noise-tool/rhi-refactor`.
    - The settled images must differ by no more than two native launches differ from each other.
  - At 1/1.5 with the bilinear stage, the turn test and a ball-on launch run without validation errors.
  - GI reports the reduced probe count and world-cache tile count.
  - VRAM and the world-cache size are logged at both scales.

### U3. Jitter and complete motion vectors

- **Jitter.** The camera keeps an unjittered projection and adds a pixel offset as an NDC translation, as in
  Donut. Vulkan's NDC y points down, unlike Donut's convention, so check the y sign with a still scene: the
  upscaled image must converge sharp.
  - Sequence: Halton(2,3) with `ceil(8 · (output / render)²)` phases (FSR's formula). DLAA and native AA use
    8. Confirm DLSS's recommendation from its programming guide in U4.
  - Off when the upscaler is off.
- **Motion vectors.**
  - Computed from unjittered current and previous clip positions.
  - Sky and empty pixels get camera-only motion from depth at the far plane.
  - Points behind the previous camera get an off-screen vector, as in Donut, instead of today's 0.
    `offscreen_position.w` keeps the previous clip w, so GI's "behind" test is unaffected.
  - Forward translucent pixels keep the opaque motion behind them and write coverage to an R8 reactive
    target, used as FSR's reactive mask and DLSS's bias-current-colour mask.
  - Scenes without the hybrid G-buffer write motion from their depth pass.
- **GI under jitter.** GI reconstructs positions with the jittered matrices, the ones that match depth. It
  decides "camera unchanged" from the unjittered matrices.
  - When only the jitter changed, history passes reproject by the jitter difference instead of falling to
    the moving-camera path.
  - Probe placement keeps its world-space anchors (relocation already tolerates sub-pixel moves).
  - Inventory every user of `projViewMatrix` and `previousProjectionView`:
    - `ReceiverVisibility`
    - `ScreenProbeSources`
    - `ScreenProbePlace`
    - `ScreenProbeGather`
    - pixel history
    - `GlossyTemporal`
    - ReSTIR reuse
    - forward passes
  - `ScreenProbeSpread` and the filters work in tile space and need no change.
- **Motion-vector check tool.**
  - Warp the previous output by the motion vectors and compare it with the current frame. Run it on a
    static scene with a panning camera, and on the animated-node fixture.
  - The residual outside disocclusions must stay at noise level.
- **Exit:**
  - The motion-vector check passes, including sky under rotation and an animated node.
  - With the upscaler off, images are unchanged.
  - With jitter on, the GI bounce output keeps its still floor: at most 0.01% noisy.
  - Its turn numbers stay within launch variance of jitter off.

### U4. DLSS Super Resolution

- Follow `DLSS-VK.cpp`:
  - `NVSDK_NGX_VULKAN_Init_with_ProjectID` at device creation, with the U1 handles and proc addresses.
  - Capability from `SuperSampling_Available`.
  - One feature per view and per (render extent, output extent, mode). The editor re-creates it only once a
    viewport size has been stable for a few frames.
  - Evaluate in the U1 native pass with:
    - colour (Reinhard-compressed linear), depth, motion with `InMVScale = 0.5 · render extent`, the
      bias-current-colour mask and jitter in pixels
    - reset on camera cuts, scene load, extent or mode change, and GI `InvalidateHistory`
    - render preset left at default
- **Memory ordering.** Create the feature before the world cache sizes itself from free VRAM, or reserve its
  measured size, so DLSS can never push GI into a smaller cache or out of memory.
- The startup warm-up's hidden frames also run DLSS, so frame 1 already has upscaler history.
- **Gates.** New Sponza, 4K output. Run the fast-turn test ball off, plus one ball-on launch. The native
  numbers are from `build/turn-noise-tool/rhi-refactor`.

  | Measure | Native today | DLAA | Quality |
  |---|---|---|---|
  | Frames 1 / 2 / 3, % noisy, each leg | 7.46 / 4.85 / 3.60 (first visit) | ≤ native | ≤ native |
  | Settle, seconds | 2.6 / 1.3 / 2.6 | ≤ native | ≤ native; target 1.0 |
  | Flicker, frames 1–3 | ≤ 0.20% | ≤ native | ≤ native |
  | Pixels > 24 levels off | ≤ 0.009% | ≤ native | ≤ native |
  | Still floor, % noisy | 0.000% | ≤ 0.01% | ≤ 0.01% |
  | Settled image against native settled | — | RMS within native A/A | report RMS and edge energy |
  | Frame time, still / turn | 20.4 / 27–33 ms | report | report; proposed ≤ 12 ms still |

  - **Tolerance.** Misses within 1% of a limit count as passes; larger ones stay open. One launch can vary
    up to 20%, so repeat a deciding launch.
  - **Edge energy** (mean gradient magnitude of the settled image against native) measures blur. Quality's
    value is reported for your decision, not gated.
  - **Your eye check:** the light ball's reflections, the lantern glass, and a fast turn in the editor (no
    ghost trails).
  - **Nsight GPU Trace** at 3840×2160 output, with the render extent read from capture metadata, per
    AGENTS.md.

### U5. FSR

- FSR API context on the Vulkan backend.
  - Flags: standard depth, no HDR, exposure 1.
  - Inputs: the U3 reactive mask and jitter from the API's own phase and offset queries.
  - Version: FSR picks 4 or 3.1. Log which one.
- On this machine FSR runs as 3.1.6 on the RTX 5080. The ML path (RX 6000+, listed Ryzen AI APUs) cannot be
  verified here. It needs an AMD GPU run before FSR 4 can be called supported.
- **Gates:**
  - Same table as U4, with FSR 3.1 compared against Off.
  - Any miss is reported with numbers for you to accept or reject; FSR 3.1 is expected to shimmer more than
    DLSS.
  - Validation clean with both SDKs built in.

### U6. Selection, settings and documentation

- `--upscaler=auto` applies the capability order above.
- An `engine.cfg` content option sets the default mode, and the editor gets a mode selector.
- Captures record upscaler, mode, SDK and model version, render extent and reset count.
- [EngineProfiling.md](EngineProfiling.md) gains the upscaled profiling arguments.
- CPU tests:
  - Jitter sequence and phase count.
  - Mode-to-extent table, including odd output sizes.
  - Mip-bias formula.
  - Selection with mocked capabilities.
  - Resets on each trigger.
- **Exit:** the default turns to `auto` only after you accept the U4 and U5 results.

### U7. Optional: DLSS Ray Reconstruction

- **Why.** After a fast turn, frames 1–3 start from new probes whatever the upscaler does: DLSS and FSR also
  drop history on newly revealed pixels. RR is NVIDIA's mature answer to that first-frame noise and to
  reflection glints.
- RTXGI's sample pairs RR with a radiance cache (SHaRC).
- Evaluate it on NVIDIA only, with these inputs:
  - colour: lighting with GI
  - diffuse albedo: `offscreen_albedo`
  - specular albedo: split-sum environment BRDF from F0 and roughness
  - packed normal-roughness, depth and motion
- Compare two inputs: today's filtered GI, and GI with the screen-probe spatial and pixel filters reduced.
- **Keep it only if:**
  - frames 1–3 % noisy drop at least 30% on every turn leg against U4 Quality
  - flicker and the ball-on bright-pixel count do not rise
  - the still floor holds
  - settle in seconds is no slower
  - frame time is at most U4's
- RR does not replace the GI denoiser on other GPUs.

## Risks

- **Jitter versus GI's exact reuse.** This is the largest risk. If the still floor loses its 0.000% result
  under jitter, the fallback is Lumen's approach: accept sub-pixel reprojection in GI and let the upscaler's
  history absorb the remaining shimmer. Measure before choosing.
- **Frames 1–3 after a turn.** The upscaler shortens how long they stay on screen, not how noisy they are.
  - Turn frames are also the slowest (27–33 ms against 20 ms holding still), so the first frames gain least.
  - The 1% target for frames 1–3 is not expected from U4 or U5; U7 is the candidate.
- **World-cache convergence at lower render resolution.** Cache updates come from screen tiles, so at
  Quality about 44% as many tiles feed the cache each frame. The ball-on launch shows whether its response
  slows. The fix is a per-frame update budget independent of resolution.
- **Coarser leftover error.** At Quality a probe covers 12 output pixels instead of 8, so the remaining
  error after a turn is larger-grained. The settled-image comparison and your eye check judge it.
- **Display-space input.** Reinhard-compressed input loses some highlight detail in the upscaler's history.
  If highlights ghost or clip, feed HDR to the opaque path and keep translucent layers on the reactive mask.
- **Editor viewports** resize often. Re-creating a feature stalls (Donut waits for the GPU), hence the
  stable-size rule.
- **FSR 4 untested here.** Ship it as "FSR (version chosen by driver)", and say in the docs which versions
  were measured.

## Not in this phase

Frame generation, Reflex, dynamic resolution, HDR display output, and an in-house TAA.

## Sources

- Local: `E:\Dev\RTXGI` (v2.9.0):
  - `External/Donut/src/render/DLSS-VK.cpp`, `DLSS.h`, `src/engine/View.cpp`
  - `Samples/Pathtracer/Pathtracer.cpp`, `UI.h`, `Shaders/Pathtracer.hlsl`
  - `External/Donut/thirdparty/DLSS/include/nvsdk_ngx_vk.h`, `nvsdk_ngx_helpers_vk.h`, `nvsdk_ngx_defs.h`
- Engine and ZenRHI code read for this revision:
  - `ZenRHI/Include/ZenRHI/RHIDeviceDesc.h`, `Vulkan/VulkanInterop.h`, `Vulkan/VulkanSurface.h`, `README.md`
  - `ZenRHI/Source/Vulkan/VulkanExtension.cpp`
  - `ZenCore/Source/Graphics/RenderCore/V2/DeferredLightingRenderer.cpp`, `HybridGIRenderer.cpp`
  - `ZenCore/Include/Graphics/RenderCore/V2/RenderGraph/RenderGraph.h`
  - `Data/Shaders/SceneRenderer/offscreen_surface.glsl`, `deferred_lighting.glsl`
- [AMD FSR upscaler manual](https://gpuopen.com/manuals/fsr_sdk/techniques/super-resolution-upscaler/)
- [AMD FSR SDK](https://gpuopen.com/amd-fsr-sdk/)
- [FSR API](https://gpuopen.com/manuals/fsr_sdk/getting-started/ffx-api/)
- [FidelityFX SDK releases](https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/releases)
- [Khronos: FSR SDK 2.4 brings FSR 4 to Vulkan](https://www.khronos.org/news/permalink/amd-fsr-sdk-2.4-brings-fsr-4-upscaling-and-frame-generation-to-vulkan)
- [NVIDIA DLSS SDK](https://github.com/NVIDIA/DLSS)
- [NVIDIA vk_denoise_dlssrr sample](https://github.com/nvpro-samples/vk_denoise_dlssrr)
