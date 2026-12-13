# ZenEngine

The engine uses [ZenRHI](https://github.com/proton991/ZenRHI) and
[ZenRender](https://github.com/proton991/ZenRender) as Git submodules.
Samples and integration tests live in [ZenSample](https://github.com/proton991/ZenSample)
and [ZenTest](https://github.com/proton991/ZenTest). Clone with `--recurse-submodules`,
or run `git submodule update --init --recursive` in an existing checkout.
By default, configuration fast-forwards each enabled submodule to the branch recorded in `.gitmodules`.
A failed fetch stops configuration. Local work that a fast-forward would replace stays in place with a warning, and
`-DZEN_UPDATE_SUBPROJECTS=OFF` skips the update when offline or building an older commit.
`ZEN_BUILD_SAMPLES=OFF` disables examples; `BUILD_TESTING=OFF` disables tests.
`ZEN_BUILD_APP` and `ZEN_BUILD_EDITOR` control the standalone ZenApp and editor targets.
Submodule checkouts start on a detached HEAD. Switch to the development branch inside the
submodule, push its commits to its own repository, then commit the updated pointer in ZenEngine.

Asset processor tests and validation tools are maintained in the independent
[ZenAssetProcessor repository](https://github.com/proton991/ZenAssetProcessor). Its optional
[engine consumer suite](https://github.com/proton991/ZenAssetProcessor/tree/main/tests/integration/zenengine)
owns import/package regressions and asset benchmarks. The normal engine test
targets cover engine, renderer and editor behavior.

A personal real-time rendering engine written from scratch in C++20 on Vulkan, built
while learning the API and modern renderer architecture. It is organized around a
**render graph** that schedules work across **graphics, async-compute and transfer
queues**, a dedicated **RHI thread**, **voxel cone-traced global illumination**, and a
**glTF 2.0** importer covering most of the Khronos material extensions.

![Sponza rendered with voxel cone-traced global illumination](Docs/Imgs/Showcase/sponza_voxel_gi.jpg)

<sub>Sponza, Voxel GI view: deferred PBR + IBL, shadowed point lights and one diffuse bounce
from a 256³ voxel grid. Release build on an AMD Radeon RX 7900 XT, 1600×900.</sub>

## Highlights

- **Render graph (RDG)**: declare graphics, compute and transfer passes; the graph derives
  resource versions, barriers and layout transitions, culls unused passes, pools and reuses
  transient allocations, and splits the frame into queue submission groups with exact
  cross-queue waits.
- **Multi-queue, multi-thread execution**: RenderCore records backend-independent RHI
  command lists on the main thread, and a dedicated RHI thread translates and submits them.
  Eligible voxel GI passes run on the async-compute queue and uploads on the transfer queue.
- **Voxel cone-traced GI**: scene voxelization (geometry-shader or compute path, 64/128/256³),
  radiance injection with shadow visibility, mip filtering on async compute, six-cone diffuse
  tracing with environment, emissive and analytic-light contributions, all reconfigurable at
  runtime.
- **glTF 2.0**: transactional import of `.gltf`/`.glb`, Draco and meshopt compression, GPU
  instancing, skins, morph targets, `KHR_animation_pointer`, punctual and image-based lights,
  cameras, variants, and the clearcoat, sheen, transmission, volume, iridescence, anisotropy,
  dispersion and specular material extensions.
- **Vulkan backend**: Vulkan 1.2 with dynamic rendering, a global bindless heap, VMA,
  timeline semaphores, lifetime-tracked deferred destruction, a pipeline cache, and robust
  swapchain recreation.
- **Tooling**: a Dear ImGui runtime debug UI rendered through the graph, portable CPU/GPU
  per-pass profiling, GPU memory statistics, device-loss diagnostics, 1,100+ GoogleTest cases
  and Python image/corpus verification scripts.

## Gallery

### Dynamic lighting with voxel GI

![An orbiting light sweeps through Sponza's side aisles, with indirect light updating each frame](Docs/Imgs/Showcase/sponza_dynamic_gi.gif)

<sub>One warm point light orbits through both side aisles. Its shadow faces, voxel radiance and
cone-traced bounce light update every frame. Captured with `--fixed-step` frame by frame.</sub>

### One scene, three views

| Voxelization | Deferred PBR + IBL | Voxel GI |
| :---: | :---: | :---: |
| ![Voxelized Sponza](Docs/Imgs/Showcase/sponza_voxelization.jpg) | ![Sponza with deferred PBR](Docs/Imgs/Showcase/sponza_deferred_pbr.jpg) | ![Sponza with voxel GI](Docs/Imgs/Showcase/sponza_voxel_gi_small.jpg) |
| 256³ albedo voxels | Direct PBR + environment IBL | + shadow maps and cone-traced indirect light |

### What the indirect bounce adds

| Direct light only | Direct + voxel cone-traced bounce |
| :---: | :---: |
| ![Direct light only: everything outside the sunlit nave floor is black](Docs/Imgs/Showcase/sponza_direct_only.jpg) | ![With the bounce: curtains, arches and vaults are lit by light reflected from the floor](Docs/Imgs/Showcase/sponza_direct_plus_gi.jpg) |

<sub>A single shadow-casting spot light shines down through the open roof onto the nave floor,
with environment lighting off. Same frame, `voxel_gi_indirect_intensity` 0 versus the default 1.
In the right image, everything outside the sunlit floor is lit only by the bounce.</sub>

### glTF material extensions

![Twelve Khronos sample models showing glTF material extensions](Docs/Imgs/Showcase/gltf_material_showcase.jpg)

<sub>[Khronos glTF sample assets](https://github.com/KhronosGroup/glTF-Sample-Assets) in the
Deferred PBR view. Advanced materials use the forward HDR path with an opaque-scene refraction
snapshot.</sub>

### Editor and runtime

[ZenEditor](ZenEditor/README.md) owns scene import, camera and rendering controls.
**Rendering > Run settings > Start fullscreen** controls the next Play launch and
is enabled by default. Standalone **ZenApp** loads a prepared `.zenrender`
setup and provides session diagnostics through its optional overlay.

The editor defaults to hardware ray tracing for GI when the device supports ray
queries, with Compute GI as the fallback. Explicit rendering choices and saved
ZenApp setups retain their selected providers.

Prepared scenes may be individual `.zenasset` packages or native `.zenscene`
assemblies. Assemblies load referenced model packages sequentially, preserve their
placements and light policies, and share geometry between repeated instances.
The editor opens either format; ZenApp accepts either in a `.zenrender` setup's
`packagePath`. See [assembly integration and Sponza verification](Docs/SceneAssemblyIntegration.md).

## Architecture

```mermaid
flowchart TB
    App["<b>Applications</b><br/>ZenEditor · ZenApp · test suites · Python tools"]
    UI["<b>ZenUI</b><br/>Dear ImGui runtime debug UI · UI renderer as an RDG overlay"]
    subgraph RC["ZenCore"]
        direction LR
        CFG["<b>RenderConfig</b><br/>device selection · engine settings"]
        SC["<b>RenderScene</b><br/>geometry · materials · texture loading"]
    end
    subgraph ZR["ZenRender"]
        RS["<b>RendererServer</b><br/>scene services · feature bindings · frame outcomes"]
        RD["<b>RenderDevice</b><br/>frames in flight · shader programs · uploads · presentation"]
        R["<b>Scene features</b><br/>Skybox · GBuffer · shadows · GI · lighting · debug · presentation"]
        Renderer["<b>Renderer</b><br/>typed pipelines · feature instances per view"]
        RDG["<b>RenderGraph</b><br/>versions · barriers · culling · queue planning"]
        CTX["<b>RDGContext</b><br/>transient pooling · pipeline cache · submission history"]
        RDG --> CTX
    end
    subgraph RHI["RHI · backend-agnostic"]
        direction LR
        CL["RHICommandList · RHICommandListExecutor<br/>(inline or RHI thread)"]
        RES["Resources · bindless handles<br/>reflected shader parameters · GPU timing/memory"]
        CL ~~~ RES
    end
    VK["<b>VulkanRHI</b><br/>Vulkan 1.2 + dynamic rendering · VMA · timeline semaphores · 3 queue families · swapchain"]
    subgraph F["Foundation · used by every layer above"]
        direction LR
        SG["SceneGraph + AssetLib<br/>glTF 2.0 import"]
        PL["Platform<br/>GLFW · input · config · files"]
        CO["Core<br/>containers · allocators · smart pointers · threads"]
        SG ~~~ PL ~~~ CO
    end
    App --> UI --> RC
    CFG --> RD
    SC -->|SceneResources| RS
    RS -->|dispatch| RD -->|build| Renderer -->|invoke| R -->|declare passes| RDG
    RD -->|submit frame| CTX --> RHI --> VK
    VK ~~~ F
```

ZenCore adapts engine scene data and selects the rendering settings. Its public
headers live in [Include](ZenCore/Include/) and its implementation lives in
[Source](ZenCore/Source/). Applications can also use [ZenRender](ZenRender/README.md)
with their own ZenRHI device and executor. ZenRender runs the
[standard scene pipeline](ZenRender/Source/Renderer/ScenePipeline.cpp) and the
application overlay on one graph. The [standalone GI example](ZenRender/Example/StockScene.cpp)
uses the same renderer with a small [scene adapter](ZenRender/Example/TriangleScene.h).
Uploads and independent offscreen work can still use `ZenRender::RDG` directly.
See [how scene features share the frame graph](Docs/ZenRenderFeatures.md) for ownership,
pass inspection and the integration checks.

### What each layer provides

| Layer | Location | Capabilities |
| --- | --- | --- |
| **ZenFoundation** | `ZenFoundation/Include/ZenFoundation/` | `SmallVector`, `HeapVector`, `ArenaVector`, `FlatHashMap`, `LRUCache`, `ObjectPool`, `NameID` interning; linear, paged and pool allocators; intrusive `RefCountPtr`/`UniquePtr`/`SharedPtr`; thread pool, locks; `VERIFY_EXPR` invariants checked in Debug and Release. |
| **Platform** | `Platform/` | GLFW window and input (keyboard/mouse with UI capture), transactional `key=value` `ConfigLoader`, file system helpers, timers. |
| **SceneGraph & AssetLib** | `SceneGraph/`, `AssetLib/`, `Systems/` | Node/component scene (transform, mesh, material, light, camera, texture, sampler); fastgltf + simdjson glTF importer with transactional failure; Draco/meshopt decoding; skin, morph and `KHR_animation_pointer` animation; PNG/JPEG/WebP/BasisU textures; model catalog for the UI browser; scene centering and normalization. See [glTF scene import](Docs/GLTFSceneImport.md). |
| **ZenRHI** | `ZenRHI/Include/ZenRHI/` | Backend-agnostic buffers, textures, views, samplers and pipelines; deferred `RHICommandList` recording; an executor that runs inline or on a dedicated RHI thread; per-queue submission serials and explicit dependencies; global bindless handles; reflected, batched shader parameters; GPU pass timing, GPU memory statistics and device-loss diagnostics. See [RHI contracts](ZenRHI/Include/ZenRHI/README.md). |
| **VulkanRHI** | `ZenRHI/Source/Vulkan/` | Vulkan 1.2 with `VK_KHR_dynamic_rendering`, volk loading, VMA allocation, graphics/compute/transfer queue selection with concurrent sharing, timeline semaphores (fence fallback), a lifetime tracker for deferred destruction, descriptor pools plus a set-0 bindless heap, a uniform ring allocator, a native pipeline cache, and swapchain recreation with `swapchain_maintenance1` support. |
| **ZenRender** | [Source layout](ZenRender/README.md#source-layout) | Renderer validates typed connections and creates feature instances for each view. RDG validates resource versions, culls unused passes and plans queue dependencies. Pipeline caches GPU pipeline state. See [RDG metrics](Docs/RDGMetrics.md). |
| **RenderDevice** | [ZenRender Runtime](ZenRender/Include/ZenRender/Runtime/) | Owns frame slots, the frame graph, shader programs, staging uploads, resource retirement and viewports. |
| **Scene resources** | [ZenRender Scene](ZenRender/Include/ZenRender/Scene/SceneResources.h) | Defines the geometry, materials, lighting and other inputs the application supplies to the renderer. |
| **Scene features** | [ZenRender Features](ZenRender/Source/Features/) | The [pipeline definition](ZenRender/Source/Renderer/ScenePipeline.cpp) connects features through typed draw arguments, surface textures and lighting results. |
| **RendererServer** | [ZenRender Renderer](ZenRender/Include/ZenRender/Renderer/RendererServer.h) | Configures the scene pipeline, binds scene services and tracks the outcome of each view. |
| **Engine integration** | [ZenCore RenderCore](ZenCore/Include/Graphics/RenderCore/) | Selects the backend, loads settings and adapts engine assets to the renderer’s scene interface. |
| **ZenUI** | `ZenUI/` | Dear ImGui adapter, neutral RDG UI renderer, and ZenApp session diagnostics. The standalone overlay is optional via `ZEN_BUILD_RUNTIME_UI`. |
| **Samples & tools** | `ZenSample/`, `ZenTest/`, `Tools/` | Sample clients, unit and integration suites, ZenApp Nsight profiling and offline analysis of archived captures. |

### Anatomy of a Voxel GI frame

Each frame builds one render graph. Voxel GI work is **incremental**: voxelization and
opacity mips rebuild only when geometry changes, sky irradiance only when the environment
changes, and radiance injection only when lighting changes, such as a moving light.

```mermaid
flowchart TB
    subgraph GFX["Graphics queue"]
        direction TB
        SKY["Skybox<br/>(IBL precompute once)"]
        GB["G-buffer"]
        VOX["Voxelization<br/>(on geometry change)"]
        SH["Shadow faces<br/>point · spot · directional"]
        LIT["SceneLighting<br/>deferred PBR + IBL + cone-traced GI"]
        FWD["Forward HDR + tone map<br/>(advanced or translucent materials)"]
        OVL["UI overlay"]
        PRES(["Present"])
    end
    subgraph ACE["Async compute queue"]
        direction TB
        OPM["Opacity mips<br/>(on geometry change)"]
        SKI["Sky irradiance<br/>(on environment change)"]
        INJ["Radiance injection + radiance mips<br/>(on lighting change)"]
    end
    VOX --> OPM --> INJ
    SKI --> INJ
    SH --> INJ
    SH --> LIT
    GB --> LIT
    SKY --> LIT
    INJ --> LIT
    LIT --> FWD --> OVL --> PRES
```

`voxelizer=auto` selects the geometry-shader voxelizer when the GPU supports geometry
shaders. With the compute voxelizer (`voxelizer=comp`), voxelization also runs on async compute.

The [voxel radiance feature](ZenRender/Source/Features/GI/VoxelRadianceFeature.cpp)
declares a compute pass for each level of the radiance and opacity mip chains.

```cpp
RDGComputePassDesc pass;
pass.SetShaderProgramName(program);
pass.SetPassTag(NameID(fmt::format("{}_{}", tag, mip)));
pass.SetQueuePreference(RDGQueuePreference::ePreferAsyncCompute);
pass.BindStorageImage("sourceVolume", views[mip - 1]);
pass.BindStorageImage("targetVolume", views[mip], RDGContentGuarantee::eFullWrite);
graph.AddComputePass(std::move(pass))
    .RecordPassCommands([groups](RDGPassCmdEncoder& encoder) {
        encoder.Dispatch(groups.x, groups.y, groups.z);
    });
```

The graph resolves the bindings through shader reflection, orders the read of mip *n − 1*
after the write that produced it, places the pass on the compute queue when the device has
one, and inserts the barriers and semaphore waits for the graphics passes that consume it.

### Threading and queues

```mermaid
flowchart LR
    MT["<b>Main / RenderCore thread</b><br/>input · scene update<br/>RDG build + compile<br/>record RHI command lists"]
    Q[["Bounded FIFO of<br/>owned command batches"]]
    RT["<b>RHI thread</b><br/>translate to Vulkan<br/>submit · present"]
    G["Graphics queue"]
    C["Async compute queue"]
    T["Transfer queue"]
    MT --> Q --> RT
    RT --> G & C & T
    RT -. "submission serials · completion · errors" .-> MT
```

Threaded execution is the default; `--rhi=inline` runs the same executor inline.
`async_compute=auto|off` in `Data/engine.cfg` and `--async-compute=0|1` control async compute
scheduling.
Background: [threading plan](Docs/RenderCoreRHIThreadingPlan.md),
[async compute plan](Docs/AsyncComputeImplementationPlan.md) and
[synchronization simplification](Docs/SynchronizationSimplificationPlan.md).

## Building and running

### Requirements

- Windows 10/11 x64, Visual Studio 2022 (MSVC), CMake ≥ 3.24, Ninja.
- Vulkan SDK (provides `glslangValidator`; shaders compile with the build).
- A Vulkan 1.2 GPU with dynamic rendering, descriptor indexing and a graphics+compute queue.
- glTF models, e.g. a checkout of
  [glTF-Sample-Assets](https://github.com/KhronosGroup/glTF-Sample-Assets).

Production support currently targets Windows desktop Vulkan, and AMD is the validated
hardware. macOS and Linux presets exist but are not supported until their platform
acceptance matrix passes. Details are in the [RHI contracts](ZenRHI/Include/ZenRHI/README.md#vulkan-device-and-presentation-requirements).

### Build

Use an **x64 Developer PowerShell for Visual Studio** with CMake, Ninja and the Vulkan SDK
installed. From the repository root:

```powershell
cmake --preset x64-windows-msvc-release
cmake --build --preset x64-windows-msvc-release --target ZenApp zen_editor --parallel 8
./build/x64-windows-msvc-release/bin/zen_editor.exe
```

[ZenAssetProcessor](https://github.com/proton991/ZenAssetProcessor) is an independent
library checked out as the root-level `ZenAssetProcessor` Git submodule, like
`ZenSample` and `ZenTest`. Run `git submodule update --init --recursive` after cloning.
Configuration follows its upstream branch in `.gitmodules`. Set `ZEN_UPDATE_SUBPROJECTS=OFF` to retain
the checked-out revision for offline or pinned builds.
Processor build files live in `<build-directory>/ZenAssetProcessor`.

Set `ZEN_ASSET_PROCESSOR_SOURCE_DIR` to use a different local checkout. Clear old
cached overrides with `-DZEN_ASSET_PROCESSOR_SOURCE_DIR=` to use the submodule.
To use an installed package, set `ZEN_ASSET_PROCESSOR_USE_INSTALLED=ON` and
`CMAKE_PREFIX_PATH=<installation-prefix>`. The installed-package option defaults
to `OFF`. Commit processor changes in its repository, then commit the updated
submodule pointer in ZenEngine.

Engine-specific source integration lives in `ZenCore/AssetTools`, with its own
public include root and separate `ZenEngineAssetTools` target. Existing
`AssetTools/SceneTools.h` includes remain valid.

Source import/cooking belongs to `ZenEngineAssetTools`, while `ZenCore` uses the
reader for `.zenasset` loading. Build target `zen_editor` to use source import,
processing settings and **Recook from Source** in the [editor](ZenEditor/README.md).

Every preset writes executables to `build/<preset-name>/bin`, including Debug. The Windows
release preset selects `Release` (`/O2`, `NDEBUG`). In a CMake preset-aware IDE, select the
matching configure/build presets and `zen_editor` as the interactive launch target.
Configure once before using a build preset. `-DBUILD_TESTING=OFF` omits engine tests
and GoogleTest. `-DZEN_BUILD_RUNTIME_UI=OFF` disables the standalone ZenApp overlay;
ImGui is omitted when the editor is also disabled.

### Configure and launch a scene

ZenApp needs a `.zenrender` setup. ZenEditor does not save one yet: `MakeRuntimeFixture`
writes a setup for its small test scene, and another scene needs a copy of an existing
setup edited to point at its processed package and camera. ZenApp reads the package and
explicit rendering/run settings; it does not modify `Data/engine.cfg`. See the
[editor workflow](ZenEditor/README.md) for the fixture command and controls.

```powershell
./build/x64-windows-msvc-release/bin/ZenApp.exe --setup=scene.zenrender --fullscreen
```

ZenApp uses right-drag with WASDQE for camera navigation, Alt-left-drag to orbit,
middle-drag to pan, and the wheel to dolly. Shift speeds movement. Space pauses or
resumes, F1 toggles the diagnostics overlay, and Escape exits. Editor Play returns
to the editor when stopped.

### ZenApp startup arguments

| Option | Effect |
| --- | --- |
| `--setup=scene.zenrender` | Required prepared scene, camera and renderer configuration |
| `--fullscreen[=0\|1]`, `--windowed` | Override fullscreen startup; fullscreen is the default |
| `--width=N --height=N` | Fixed render size and initial windowed size; fullscreen uses the native display mode |
| `--backend=compute\|hardware` | GI mode and all feature providers, including direct shadows |
| `--rhi=inline\|threaded`, `--async-compute=0\|1` | Submission and async-compute policy |
| `--vsync=0\|1`, `--validation=0\|1` | Presentation and validation overrides |
| `--frames=N --fixed-step` | Finite run with deterministic animation steps |
| `--no-ui`, `--gpu-markers`, `--disable-rt` | Profiling controls |
| `--capture=frame.ppm` | Final scene image without presentation or UI |
| `--profile=PREFIX` | RDG log, extent summary, and resolved setup |

Use [Engine profiling](Docs/EngineProfiling.md) for the ZenApp Nsight capture workflow.
Legacy demo runners and their special capture switches have been retired; see
[the migration record](Docs/ZenAppMigration.md).

### Dependencies

Initialize the Zen repositories with `git submodule update --init --recursive`.
Configure with `-DZEN_UPDATE_SUBPROJECTS=OFF` to keep the pinned revisions.
CMake FetchContent downloads third-party sources into
`External/<dependency-name>` on the first configure. Every archive has a pinned revision and SHA-256 checksum in
[`External/CMakeLists.txt`](External/CMakeLists.txt). Downloaded source folders are ignored
by Git, and build and download state stays in the selected build tree.

Use `-DZEN_RENDER_SOURCE_DIR=<path>` to select a different ZenRender checkout.
The engine enables RenderCore automatically in a source build. For `-DZEN_RENDER_USE_INSTALLED=ON`,
install ZenRender with `-DZENRENDER_BUILD_RENDERCORE=ON` and set `CMAKE_PREFIX_PATH` to the installation.
Engine tests also require the TestSupport component.
[External/ZenRender.cmake](External/ZenRender.cmake) defines package selection and version checks.

| Dependency | Revision/version | Used by |
| --- | --- | --- |
| ZenRender | Root submodule | Feature composition, render graph and pipeline caching |
| ZenAssetProcessor | Root submodule | Source import/cooking and `.zenasset` package reading |
| GLFW | 3.5.1 | Window/input integration |
| GLM | 1.0.3 | Engine math |
| GLI | `3542f8830178061e0661f5df1e89d36ba7d7b0ab` | Texture loading; current upstream commit |
| spdlog | 1.17.0 | Logging |
| VulkanMemoryAllocator | 3.4.0 | Vulkan allocation |
| volk | 1.4.350 | Vulkan function loading |
| SPIRV-Reflect | Vulkan SDK 1.4.363.0 | Shader reflection |
| stb | `2c980bb59875b0d32144a71867fbdebb2f77cd20` | Image loading |
| fastgltf | 0.9.1 | glTF loading |
| simdjson | 4.6.11 | fastgltf's supported JSON parser version |
| GoogleTest | 1.18.0 | Only with `BUILD_TESTING=ON` |
| Dear ImGui | 1.92.9b-docking | Only with `ZEN_BUILD_RUNTIME_UI=ON` |

The standalone `span` dependency was replaced by C++20 `std::span` behind the existing
`zen::ArrayView` alias. Upstream examples, tests and GoogleMock are disabled.

## Testing and verification

| Owner | Suites and coverage |
| --- | --- |
| ZenFoundation | `ZenFoundationTests` covers containers, allocation, ownership, locking and thread-pool lifecycle. |
| ZenRHI | `ZenRHICoreTests` covers recording, execution and completion. `ZenRHIVulkanTests` covers CPU-side Vulkan contracts. `ZenRHIVulkanIntegrationTests` exercises real GPU resources, pipelines, queue submission and swapchains. |
| ZenRender | `ZenRenderTests` covers graph compilation, lifetime, handoff, diagnostics and pipeline warmup. Optional modules add feature and renderer tests. |
| ZenTest | `RenderCore/` and `AppEditor/` exercise interaction with engine shaders, upload paths, windows and the editor. `Playgrounds/` provides visual and performance checks. |
| ZenAssetProcessor | The processor build registers its own component tests. |

The [local split verification record](Docs/LibrarySplitVerification.md) maps the original suites to their owners and records the runs.

GPU suites expect a Vulkan device. `Tools/check_pr.py` builds and runs registered
Debug/Release CTest suites. `Tools/verify_rhi_production.py --smoke --setup=scene.zenrender`
adds ZenApp startup checks across inline/threaded RHI and async off/on; supply its
`--build-dir` and `--output` arguments. Python tools retain offline capture analysis
and direct ZenApp Nsight profiling. Historical image measurements remain in `Docs`.

## Code review skill

The shared [C++ rendering review skill](.agents/skills/review-rendering-changes/SKILL.md)
contains the review workflow and project C++ coding rules used for ZenEngine changes.
Clone or pull this repository on another device and open it in Codex. The skill is
discovered from `.agents/skills`; no separate installation is needed for this repository.
If it does not appear, restart Codex ([skill discovery documentation](https://learn.chatgpt.com/docs/build-skills#where-codex-loads-local-skills)).

After making code changes, invoke it explicitly:

```text
Use $review-rendering-changes to review my current changes before committing.
```

For review with fixes, ask it to "review and refine my current changes, then run the
relevant checks." Review-only requests do not modify files; committing and pushing
require an explicit request. Other coding agents can read the linked `SKILL.md` directly.

To install the skill for use outside this repository on another device, ask Codex:

```text
Use $skill-installer to install https://github.com/proton991/ZenEngine/tree/main/.agents/skills/review-rendering-changes
```

## Documentation

| Topic | Documents |
| --- | --- |
| RHI | [Binding and lifetime contracts](ZenRHI/Include/ZenRHI/README.md) · [Error handling](Docs/RHIErrorHandlingPlan.md) · [Improvement plan](Docs/RHIImprovementPlan.md) |
| ZenRender | [Architecture](Docs/ZenRenderPlan.md) · [Integration and verification](Docs/ZenRenderVerification.md) · [Using the graph](https://github.com/proton991/ZenRender/blob/main/Docs/RDG.md) |
| RenderCore | [Render graph design](Docs/DevLogs/RenderGraphDesign.md) · [RDG/RenderCore analysis](Docs/RDGRenderCoreAnalysisAndPlan.md) · [RDG metrics](Docs/RDGMetrics.md) |
| Threading and queues | [RenderCore/RHI threading](Docs/RenderCoreRHIThreadingPlan.md) · [Async compute](Docs/AsyncComputeImplementationPlan.md) · [Synchronization simplification](Docs/SynchronizationSimplificationPlan.md) |
| Global illumination | [Voxel GI plan](Docs/VoxelGIImplementationPlan.md) · [Verification](Docs/VoxelGIVerification.md) · [Performance](Docs/VoxelGIPerformance.md) · [Voxelization calibration](Docs/VoxelizationCalibration.md) |
| Assets and tools | [glTF scene import](Docs/GLTFSceneImport.md) · [Engine profiling](Docs/EngineProfiling.md) · [UI integration review](Docs/UIIntegrationReview.md) |

## Current limitations and next steps

- GI is diffuse-only with a single bounce. Specular reflections come from the prefiltered
  environment, not from the voxel scene.
- Environment (sky) visibility uses one binary voxel ray per cone, so a narrow occluder can
  remove a whole cone's sky light and leave dark strips, e.g. on Sponza's floor.
- The Deferred PBR view has no shadow maps; mesh shadows are part of the Voxel GI view.
- Up to 32 punctual lights; fixed bindless heaps of 2048 2D textures, 64 cube textures and
  128 samplers.
- Refraction uses a single opaque-scene snapshot. See the
  [glTF practical limits](Docs/GLTFSceneImport.md#practical-limits).
- Next: hybrid voxel GI ([plan](Docs/HardwareRayQueryEnvironmentLightingPlan.md)). Sampled,
  temporally filtered sky light removes those strips first. Hardware ray queries then add
  triangle-accurate visibility, bounce and reflections, with voxel rays as the fallback.

## Development history

<details>
<summary>Earlier milestones (2023–2025)</summary>

### M4 · 2025-02-06: IBL + PBR

Image-based lighting with a separate `SkyboxRenderer` for environment processing.

![Historical renderer with PBR and IBL](Docs/Imgs/basic_pbr_ibl.png)

### M3 · 2025-02-02: scene-graph renderer

Refined VulkanRHI and RenderCore V2, with a scene-graph based renderer and static PBR lighting.

![Historical renderer with static lighting](Docs/Imgs/scene_renderer_demo.png)

### M2 · 2024-10-21: VulkanRHI and RenderCore V2

The RHI and render framework were rewritten from scratch and validated with ports of
[Sascha Willems' Vulkan samples](https://github.com/SaschaWillems/Vulkan).

| hello_triangle (textured) | gears |
| :---: | :---: |
| ![hello_triangle_textured](Docs/Imgs/hello_triangle_textured.png) | ![gears](Docs/Imgs/gears.png) |

### M1 · 2024-01-03: first PBR

A Vulkan abstraction layer, a simple render graph, a scene graph and PBR with static point lights.

![Sponza with simple PBR](Docs/Imgs/PBR-Simple.png)

### M0 · 2023-10-02: Hello, Triangle

![Hello Triangle](Docs/Imgs/HelloTriangle.png)

The M0–M2 demos were removed in the RHI cleanup; their code remains in Git history.

</details>

Since M4 (2025-02 to 2026-10) the engine gained the multi-queue render graph, the RHI thread,
async compute and transfer, dynamic rendering, the global bindless heap, voxelization and
voxel cone-traced GI, the expanded glTF importer, the runtime debug UI and portable profiling.
