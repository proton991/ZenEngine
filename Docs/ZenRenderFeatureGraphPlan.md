# ZenRender standalone framework and visual Feature Graph plan

**Implementation record · 2026-12-13**

ZenEngine uses the [18-feature definition](../ZenRender/Source/Renderer/ScenePipeline.cpp) that ships with the optional `ZenRender::RenderCore` target. Start with the [two-view example](../ZenRender/Example/TwoViews.cpp), [scene integration guide](ZenRenderFeatures.md) or [editor walkthrough](../ZenEditor/README.md#feature-graph-and-rdg-viewer). The [GI capture](#gi-pass-count-in-zeneditor) accounts for all 65 displayed passes.

| Decision | Implementation |
| --- | --- |
| Authoring | A feature graph is an editable `RenderPipeline`. `AddFeature<T>()` registers its type. `Renderer::Configure` validates and installs a private plan. C++ and the editor use the same compiler. |
| Standalone use | [Runtime](../ZenRender/Docs/Runtime.md) supplies `RenderDevice` and a per-device shader program manager. The RDG-only build still works. The [lightweight example](../ZenRender/Example/SceneRendering.cpp) covers a triangle, a textured mesh and forward and deferred shading. |
| Full scene | [RenderCore](../ZenRender/Docs/RenderCore.md) supplies the standard features, shaders and GI services together. The [standalone example](../ZenRender/Example/StockScene.cpp) uses `RendererServer`, `BuildShaderPrograms` and a small `SceneResources` implementation. ZenCore supplies the engine’s settings and assets. |
| Lifetime | The application owns the device and `RendererServer`. The server borrows the device and delegates frame submission to it. Embedded builds leave graph finalization, submission and history reporting to the graph owner. |
| Assets | Version 2 of the binary `.zenpipeline` format supports nested graphs with typed pins. The loader also reads version 1. Editor layout and display names are separate. |
| Editor | Open the Render Graph window and switch to **Feature graph**. Preview, save, watch and reload the draft. Jump between a feature instance and its captured passes. The last valid preview survives a failed edit. |

The delivery sequence below records the original goals. Steps 1–6 and file watching are implemented. Text syntax and GI changes remain separate discussions. The reusable runtime uses the existing concrete renderer. The same server now coordinates both standalone and engine scene rendering.

## Design constraint — keep the public model small

**Start with what already exists.** A developer needs to understand a feature, the graph that connects features and the renderer that runs it. Keep the compiled plan private. Each new public type must solve a concrete problem the current API cannot express. Prefer one implementation shared by C++, the editor and the future language.

## Initial scope

The goal is to let a developer compose, inspect and run a complete renderer using ZenFoundation, ZenRHI and ZenRender, with their own application and scene data. In ZenEditor, a developer should be able to create a renderer asset, connect existing features visually, configure them and preview the result without writing C++.

Start with the contract between authoring and execution. Use the existing [two-view exercise](../ZenRender/Tests/RendererExercise.cpp) as the first small example and the [18-feature scene pipeline](../ZenRender/Source/Renderer/ScenePipeline.cpp) as the complexity check.

- [x] Keep the current public names for the first exercise. Decide whether renaming the editable definition improves the example enough to justify a migration.
- [x] Sketch one typed C++ graph with a host input, two instances of a feature, an optional step with a bypass and an output. Check how the same graph would be saved and reopened by the editor.
- [x] Draw the ownership boundary between the application, device, server and renderer. Establish who owns the open graph, submission and temporal updates in each execution mode.
- [x] Check those decisions against both GI paths and a presentation-only frame. Agree on the first implementation slice before moving engine classes.

**First deliverable** — A [small executable example](../ZenRender/Example/TwoViews.cpp) that authors a typed graph, compiles it once, runs it for two independent views and reports an invalid connection at the offending pin. Reuse the current compiler and tests. Leave the language grammar and GI algorithm work for later discussions.

## Starting point before this work

The [original plan](ZenRenderPlan.md), [extraction record](ZenRenderVerification.md) and [feature migration](ZenRenderFeatures.md) cover earlier work. This plan starts from ZenEngine `895b4139`, ZenRender `1431140` and ZenTest `93a6f2f`.

- ZenRender already supplies RDG, a typed renderer, optional scene inputs and reusable copy and draw features. The [renderer guide](../ZenRender/Docs/Renderer.md) documents the current API.
- ZenCore owns the device, scene services and frame orchestration. Its 18 native features include eight GI stages. They record into the caller's graph through explicit handles and graph references.
- ZenEditor already has a [read-only RDG viewer](../ZenEditor/ImGui/Source/RenderGraphView.cpp) with feature instance labels. It can serve as the execution inspector for a new authoring editor.

## One model for C++, the editor and a future language

```mermaid
flowchart TD
    CPP[C++ builder] --> FG[RenderPipeline]
    UI[ZenEditor visual graph] --> FG
    DSL[Future textual language] -.-> FG
    Asset[Versioned graph asset] <--> FG
    FG -->|Compile and validate| RP[Internal compiled plan]
    RP -->|Instantiate per view| R[Renderer]
    R -->|Invoke feature builds| RDG[RenderGraph / RDG]
    RDG -->|Record and submit| RHI[ZenRHI]
```

The diagram shows responsibilities. Several already live together in the same class.

| Responsibility | Owns | Lifetime |
| --- | --- | --- |
| `RenderFeature` | Typed inputs, outputs, parameters, capability requirements, state needs and native pass construction | One instance per named step per live view |
| Feature graph, currently `RenderPipeline` | Host inputs, named instances, connections, settings, branches, subgraphs, side effects and requested outputs | Editable and serializable |
| Compiled pipeline, currently `detail::RenderPlan` | Validated connections, binding slots, feature construction order and resolved configuration | Reusable across frames and compatible views |
| `Renderer` | Live feature instances, per-view state, frame bindings and coordination of history outcomes | Runtime |
| `RenderGraph` / RDG | Actual pass accesses, resource versions, lifetimes, barriers and queue scheduling | One workload |
| `RHIPipeline` / `VkPipeline` | Shader and GPU pipeline state for draws, dispatches or ray tracing | Device and cache lifetime |

Compiling a feature graph does not compile shaders or create Vulkan pipeline objects. A feature may emit zero, one or many RDG passes. One RDG pass may bind multiple GPU pipelines.

### Evolve the existing API

[`RenderPipeline`](../ZenRender/Include/ZenRender/Renderer/RenderPipeline.h) holds the editable definition. [`detail::RenderPlan`](../ZenRender/Source/Renderer/RenderPlan.h) already contains the compiled slots and order. Feature graph describes the editable model throughout this plan. Keep `Renderer::Configure()` as the compile and install boundary. The earlier idea of naming the editable type `FeatureGraph` and the compiled type `RenderPipeline` can wait until a client actually needs to manage compiled plans. Avoid two public representations of the same graph.

The registry maps a feature type to its contract and factory. Let `AddFeature<T>()` obtain that information automatically. Keep explicit type discovery available to graph loaders, the editor and plugins. Native callers should be able to build a graph without maintaining a parallel registration list.

### Authoring in C++

This is the pattern used by the [two-view example](../ZenRender/Example/TwoViews.cpp). The application provides image handles and a boolean each frame. A connection names the consuming pin and its source. Repeated feature types have distinct instance names.

```cpp
RenderPipeline graph;
const RenderSource image = graph.AddInput<Image>("image");
const RenderSource target = graph.AddInput<Image>("target");
const RenderSource extra = graph.AddInput<Image>("extra");
const RenderSource enabled = graph.AddInput<bool>("enabled");
const RenderSource first{"First", "color"};
graph.results = {{"Second", "color"}};
const bool configured =
    graph.AddFeature<features::TextureInput>("Read", {{"image", image}})
    && graph.AddFeature<features::CopyTexture>("First", {{"source", {"Read", "color"}}, {"target", target}})
    && graph.AddFeature<features::CopyTexture>("Second", {{"source", first}, {"target", extra}},
                                                {}, enabled.port, {{"color", first}})
    && renderer.Configure(graph);
```

When disabled, Second forwards First's written color. Check `configured` and inspect `renderer.GetDiagnostic()` on failure. The [renderer guide](../ZenRender/Docs/Renderer.md) shows the save and load calls. A native feature reads its declared inputs, adds passes through `build.Graph()` and publishes typed outputs. [SkyboxFeature](../ZenRender/Source/Features/SkyboxFeature.cpp) is a scene example.

### Graph semantics

- **Connections.** Support named host inputs, texture and buffer pins, typed values and composite outputs such as `GBufferTextures`. Allow fan-out and multiple instances of the same type. Use explicit dependencies for required ordering. Declaration order alone conveys no dependency.
- **Validation.** Check required inputs, conflicting producers, parameter ranges, capabilities, formats, cycles, bypasses and requested results. Include node and pin identities in diagnostics. A failed edit leaves the last working pipeline usable.
- **Conditional execution.** Support gates, an explicit replacement for each bypassed output and selection between compatible producers. Resolve device capabilities at setup, algorithm choices at configuration and readiness or history validity per frame. Adaptive GPU work stays in native passes and indirect dispatches.
- **Culling.** Trace dependencies from requested outputs and declared side effects. Preserve required history writes, visibility preparation, captures and presentation. RDG still derives GPU dependencies from actual resource accesses.
- **Subgraphs.** Expose typed boundary pins, parameters and nested instance identities. Expand subgraphs into the same plan and frame graph. Reject recursive definitions. Avoid extra command submissions at group boundaries.
- **History.** Model previous-frame reads and current-frame writes separately from same-frame edges. Scope persistent resources by view and instance. Import them afresh each build. Features define invalidation for resize, camera cuts and settings changes. Keep provisional updates ordered, discard unsubmitted work, handle rejection and wait for GPU completion before recycling resources.

## Standalone framework and engine boundary

A standalone client should be able to use RDG alone, add frame and upload services, configure a renderer or run a supplied pipeline. Keep the existing graph-only build viable. The table assigns responsibilities. Several rows can share an existing target or class.

| Area | ZenRender | ZenCore or application |
| --- | --- | --- |
| [RenderDevice](../ZenRender/Include/ZenRender/Runtime/RenderDevice.h) | Frame slots, viewport operations, staging uploads, buffer rings, resource retirement and RDG context integration | Device selection, application settings, asset loading and scene conversion |
| [RendererServer](../ZenRender/Include/ZenRender/Renderer/RendererServer.h) | Scene services, feature bindings, preview validation, GI fallback and history updates | Scene selection and replacement, user settings, diagnostic and overlay choices |
| Textures and shaders | GPU resource operations, per-device shader loading, stock variants and pipeline caching | Asset decoding, paths and application-specific shader registration |
| Scene data | Extend the existing [scene inputs](../ZenRender/Include/ZenRender/Scene/SceneView.h) as geometry, material, light and camera consumers require | Adapt SceneGraph and AssetLib, synchronize changes and own editable scene data |
| Features | Reusable rendering work, associated shaders, persistent resources and algorithm settings | Engine extensions, editor selection, gizmos, picking and application overlays |
| Pipeline composition | Reusable forward, deferred and hybrid GI configurations | Choose, configure and extend the supplied compositions |

Let the application own the device and server. The server borrows the device, and renderers finish their work before the device is destroyed. Remove automatic construction of an engine server from the reusable device. Pass the frame slot explicitly where global frame state currently couples clients.

Keep the concrete `Renderer` as the common runtime. Add an `IRenderer` only if a second implementation requires a genuinely different execution contract. Support both standalone rendering and building into an application-owned graph. In the latter mode, the caller owns finalization, submission and outcome reporting. Assign those duties once in either mode.

### Migration scope

- Move the reusable parts of all 18 existing features. Geometry and lighting include Skybox, SceneCulling, GBuffer, Shadows, Lighting, Forward and ToneMapping. Separate reusable target preparation, diagnostics and presentation from application choices in Workspace, Debug and Presentation.
- Move the eight GI stages with their shaders and state once their data contracts are independent. Keep advanced GI optional. Preserve the engine's output and fallback behavior during extraction.
- Build on `ZenRender::RDG`, `ZenRender::Renderer`, `ZenRender::Scene` and `ZenRender::Features`. Consider the proposed Runtime, GI and Pipelines targets only where a dependency or build cost warrants separation. Keep ZenEngine out of ZenRender's public headers, build and tests.
- Ship runnable examples. Start with the existing compute and presentation examples, then cover a triangle, textured mesh, forward and deferred rendering, and two views. Share the actual feature implementations with ZenEngine.

## GI as the design check

[Current composition](../ZenRender/Source/Renderer/ScenePipeline.cpp) and [GI contracts](../ZenRender/Include/ZenRender/Features/GI/GIFeatures.h) are the reference. Preserve the following dependencies when grouping nodes.

```mermaid
flowchart LR
    V[Visibility] --> C[SceneCulling] --> G[GBuffer]
    V --> VX[Voxelization]
    G --> VX --> S[Shadows]
    VX --> R[VoxelRadiance]
    S --> R
    G --> W[WorldRadianceCache]
    R --> W
    W --> P[ScreenProbe]
    W --> F[GlossyReflections]
    P --> F
    W --> A[ScreenProbeGather]
    P --> A
    F --> A
    W --> B[PixelGather]
    A --> B
    B --> L[Lighting]
    G --> L
```

- Visibility affects the GBuffer layout. Keep it upstream even when the editor groups indirect lighting into a single expandable node.
- Today PixelGather forwards a completed probe result or records the pixel path. Preserve that implementation first. Introduce a general producer selector only if several features need it.
- Keep bounce iterations, tracing, filtering and indirect dispatches inside native features. Repeated pass names alone do not establish duplicate work.
- Replace cross-feature pointers to concrete renderer services gradually. Start with a real lighting consumer. Specify the meaning, format, coordinate space, units and validity of each signal before making alternative GI producers interchangeable.
- Test both hardware and distance-field visibility, optional reflections and cache, PBR fallback during preparation, two-view history isolation and diagnostic frames.

### GI pass count in ZenEditor

The 2026-12-13 editor capture showed **65 live, displayed passes for view 0**. This is the baseline for [GI refinement](ZenRenderGIRefinementPlan.md). The graph had 18 native features. The diagram describes their dependencies, so its node count does not predict the number of RDG passes.

The scene was `NewSponza_Main_glTF_003.gltf` at 1920 × 1080 using the opening camera. Eye was (5.7509418e-08, 0, 1.3156621), camera angles were (−1.5707964, 0) and vertical field of view was 1.2217305 radians. The optimal preset selected hardware ray tracing, screen probes at divisor 1, spatiotemporal filtering, ray-traced shadow reuse, reflections and the world cache. Requested and effective algorithms were GI. The debug view was Final, search was empty, **Show culled** was off and **Hide host passes** was off.

To reproduce the inspection with a fresh settings directory, run the following from the engine root with the local Sponza path. The editor writes camera, effective settings, pass ownership and dependencies beside the image in `final.ppm.passes.txt`. Capture IDs below identify declarations in this frame. The manifest also records the compiled execution order.

```powershell
build/x64-windows-msvc-release/bin/zen_editor.exe --scene=E:/Dev/main_sponza/NewSponza_Main_glTF_003.gltf --mode=gi --debug=final --frames=150 --windowed --settings-dir=build/fg/final-settings --capture-graph=build/fg/final.ppm
```

| Owner in this view | Pass IDs | Count |
| --- | --- | ---: |
| Visibility, Voxelization | None | 0 |
| VoxelRadiance | 4, LightOccluders | 1 |
| WorldRadianceCache | 5–15 | 11 |
| ScreenProbe | 16–31 | 16 |
| GlossyReflections | 32–38 | 7 |
| ScreenProbeGather | 39–49 | 11 |
| PixelGather | Forwards the completed probe result | 0 |
| **GI subtotal** | **4–49** | **46** |
| Workspace, Skybox, SceneCulling, GBuffer | 0, 1, 2, 3 | 4 |
| Shadows, Debug | None | 0 |
| Lighting | 50–53 | 4 |
| Forward | 54–61 | 8 |
| ToneMapping, Presentation | 62, 63 (UI) | 2 |
| **Other features** | **0–3 and 50–63** | **18** |
| RDG.PresentState | 64, generated by RDG without a feature | 1 |
| **Total** | **0–64** | **65** |

Only two pass names repeat. [WorldRadianceCache](../ZenRender/Source/Features/GI/WorldRadianceCache.cpp) records four `WorldCacheTraceHits` and `WorldCacheShade` pairs (7/8, 9/10, 11/12, 13/14). Each shade dispatch receives a different bounce index, 0 through 3. Passes 8, 10 and 12 feed the next trace through versions 2, 3 and 4 of `GICacheKeys` (resource 238), alongside the accumulation, resolved cache and cells. The final shade writes version 5. Resolve (15) writes version 6, read by the probe passes 20–22, glossy passes 33–35 and gather passes 43, 46, 47 and 49. These iterations have distinct dependencies. The capture alone cannot establish the value of each bounce.

**For the GI review**, examine IDs 43–49 inside ScreenProbeGather. They include `GlossyUncovered`, edge argument reset, coverage, shading, bounce, combine and `GlossyUncoveredEdges`. Check their coverage and downstream use before judging redundancy. This audit changed no GI algorithm or pass count target.

The [GI refinement plan](ZenRenderGIRefinementPlan.md) tracks subsequent changes, visual checks and timing comparisons for this view. The counts and IDs above refer to the original capture.

## Visual authoring in ZenEditor

Use a Blueprint-style node canvas for rendering dataflow. A developer can create a graph asset, drag features from a searchable library, connect compatible pins, edit settings in an inspector, bypass a step, open a nested graph, compile and preview. Generate pins, properties, defaults and constraints from the same feature metadata consumed by C++.

| Feature Graph editor | Existing RDG viewer |
| --- | --- |
| Editable, persistent composition | Read-only capture of one built workload |
| Nodes are features or nested groups | Nodes are actual GPU passes |
| Edges express logical dataflow | Edges show dependencies derived from accesses |
| Select a feature to highlight its passes | Select a pass to navigate to its originating feature |

Persist stable type, instance and port identifiers, parameters, connections, outputs and a schema version. Keep editor positions, comments, groups and zoom separate from execution data. Renaming a display label must preserve wiring. Map nested instances to captured passes even when two features emit identically named passes. Show a skipped feature as inactive when it emitted no passes.

Use the same compiler diagnostics for the visual editor, C++ builder and future text frontend. Highlight the failing node or pin and retain the last valid preview. Support save, load and migration of older assets. Defer textual grammar until authoring real graphs exposes the required operations. Hot reload should install valid changes at a safe frame boundary and preserve compatible histories.

## Delivery sequence and exit checks

| Step | Deliverable | Evidence to proceed |
| --- | --- | --- |
| 1 | Simplify typed C++ authoring over the current graph compiler | Two views, repeated feature types, bypass and a failed edit all work without manual registry setup |
| 2 | Extract device and frame services, then generic server responsibilities | Standalone client runs headless and presented frames, handles resize, rejection and teardown |
| 3 | Establish independent scene inputs and migrate standard features | Forward and deferred examples run from installed packages without a ZenEngine checkout |
| 4 | Migrate the GI stages and consolidate engine adapters | Existing GI paths, histories and pass contracts survive. Engine-specific policy stays in ZenCore |
| 5 | Save versioned graphs and reusable subgraphs | A C++ graph round-trips with stable identities and equivalent resolved connections |
| 6 | Build the visual editor and link it to the RDG viewer | Author and preview a pipeline, diagnose a bad connection and trace a feature to its passes and back |
| 7 | Revisit the textual language, then hot reload | Text and visual editing produce equivalent graphs. Failed reload leaves the live renderer usable |

Use standalone ZenRender tests for contracts and compiler behavior, ZenTest for engine and editor integration, and the existing visual playgrounds for rendering correctness. Run the repository PR tier before landing rendering changes. Keep a record of any remaining visual failures separately from the migration result.

## Initial migration verification on December 13

| Scope | Result |
| --- | --- |
| Graph-only build | Built and installed ZenRender with optional modules disabled. The RDG unit suite passed. |
| Standalone consumers | Both Debug ZenRender tests and both Release SDK unit entries passed. The installed scene pipeline round-trip passed. All 12 installed Vulkan examples passed across inline and threaded submission. |
| Engine integration | All 15 engine RenderCore translation units compiled against the installed headers. All 684 shader variants built from the installed package matched the engine outputs. The 697 compiled SPIR-V files in the engine matched the hashes saved before this extraction. |
| Editor | Tests cover pin dragging and disconnection, nested assets, reload conflicts, preview rejection, instance navigation and scene capture. The Sponza run verified the actual view and pass counts above. Manual review of the new editing workflow remains open. |
| Release checks | Policy and all 19 unit entries passed. Ten of the eleven expanded GPU entries passed in the final PR run. RenderCore reached its 180-second limit after 102 cases. Running both suites separately with the same matrix passed all 48 ray query cases and 60 raster and compute cases. The separate runs took 126 and 58 seconds. |
| Presentation | After RTSS closed, both normal editor executables and the presentation tests passed. The earlier Vulkan present-after-write hazard did not recur. Its cause remains unconfirmed. The separate screenshot helper still logs unknown initialization coverage for the copy and pack operations. |

The PR tier remains red. After the timeout, the visual tier ran separately on the same Release build. **124 of 163 checks passed**. The 39 failing checks matched the previous feature migration report exactly when compared by playground, view, environment, oracle and check name. Materials passed 42/71, specular reflections 5/14 and HDR sun and shadows 12/13. The other four playgrounds passed all checks.

The comparison used `build/fg/pr3/visual/report.json` and `build/checks/feature-pass-ownership-1212/after/pr/visual/report.json`. A different run under `feature-integration-1212/after` passed one additional reflection check. In the final run `roughness_ladder/studio/tile_r15` measured mean FLIP 0.09839 with a limit of 0.095. [Earlier repeats](ZenRenderFeatures.md#original-migration-checks) crossed the same limit in both directions. These results leave the image-quality issues open. No threshold changed.

The opacity micromap cache now computes a stable bake key inside RenderCore so a standalone client can use it without ZenAssetProcessor. Existing cached entries may be regenerated. The engine still supplies the shader digest and cache directory.

## Standalone scene rendering

ZenRender uses the same [six directories](../ZenRender/README.md#source-layout) in `Include/ZenRender` and `Source`. The scene composition lives in `Renderer/`, the data contracts in `Scene/` and the pass implementations in `Features/`. Runtime manages frames and uploads, RDG schedules the graph and Pipeline caches GPU pipeline state. Enable `ZENRENDER_BUILD_RENDERCORE=ON` and link `ZenRender::RenderCore` for the full scene and GI implementation.

[RenderDevice](../ZenRender/Include/ZenRender/Runtime/RenderDevice.h) owns a [ShaderProgramManager](../ZenRender/Include/ZenRender/Runtime/ShaderProgram.h) and resolves shader names for its graphs. [BuildShaderPrograms](../ZenRender/Source/Renderer/ShaderPrograms.cpp) registers the standard scene and GI variants. Editor and UI programs remain with their consumers. The installed [shader build helper](../ZenRender/CMake/ZenRenderShaders.cmake) compiles the stock shaders independently.

[RendererServer](../ZenRender/Source/Renderer/RendererServer.cpp) owns the rendering services, binds the ten pipeline inputs, coordinates fallback and reports each frame’s outcome. ZenCore reads engine configuration, loads textures and adapts the scene. Standalone callers can follow the [SDK guide](../ZenRender/Docs/RenderCore.md) and [triangle scene adapter](../ZenRender/Example/TriangleScene.h).

The installed example ran the same 18-feature pipeline without ZenCore. On the RTX 5080 it rendered four settled hardware-traced screen-probe frames at 128 × 128 in inline and threaded modes. Both runs read back probe age 3 and matching RGB values at the triangle and sky samples. The example checks live passes, submission and selected pixels. It does not establish full-scene image quality. All 639 compiled stock modules matched the engine binaries. Six editor and two UI modules account for the other eight active engine variants.

### Extraction verification

The x64 Release build, policy checks, all 19 engine unit entries and all 11 GPU entries passed. The graph-only build installed and passed its unit target. Both SDK unit targets, the installed graph round-trip and all ten headless example runs passed. The standalone example exercised the hardware path on this GPU. It did not force the distance-field path.

The engine visual suite passed **125 of 163 checks**. Materials passed 42/71, reflections 6/14, and HDR sun and shadows 12/13. All other playgrounds passed. Of the 38 failing checks, 37 matched the immediately preceding cleanup run. The studio `slab_closed_beer` check failed again at mean FLIP 0.1003 against 0.095. The moving material-wall check passed this time. All 38 failures also occurred in the initial migration run. This comparison uses the playground, view, environment, oracle and check name. The PR tier remains red and the GI quality work remains open.

After final startup error handling and formatting, the Release rebuild passed the three affected unit targets and PG01 passed 22/22. The new Sponza editor capture matched the cleanup manifest except for the frame counter. It retained 65 passes, 902 dependencies, 339 resources, 6,521 reads and 180 writes. The separate screenshot helper still reports unknown initialization coverage.

Local records are under `build/fg/extract` in `standalone-evidence.json`, `pr/visual/report.json`, `final-smoke/report.json` and `editor.ppm.passes.txt`.

## ZenCore cleanup on December 13

Include `<ZenRender/Renderer/RendererServer.h>` for [the shared server](../ZenRender/Include/ZenRender/Renderer/RendererServer.h) and `<ZenRender/Runtime/RenderDevice.h>` for its device. Engine adapters remain under `Graphics/RenderCore` in [ZenCore/Include](../ZenCore/Include/Graphics/RenderCore/) and [ZenCore/Source](../ZenCore/Source/Graphics/RenderCore/). The cleanup removed the former `V2` and nested engine renderer directories and 44 forwarding headers. The engine uses [CreateRenderDevice](../ZenCore/Source/Graphics/RenderCore/RenderConfig.cpp) to select a backend and transfer an executor into the shared device.

Shader programs now use the RHI shader's reflection data directly. The cleanup removed stale pass declarations, an unused texture upload, redundant static and dynamic bounds and unused direct access to GI outputs. The renderer still uses the same lighting signals, history rules and pass selection. The settings reader keeps compatibility with existing files.

The build no longer compiles 16 calibration shaders for retired tests, four old ray-generation variants or the superseded distance-field job preparation shader. The 21 retired sources produced 37 compiled variants. A fresh installation compiled all 15 engine RenderCore translation units and the remaining 647 shader variants. All 647 matched the engine outputs byte for byte. Both standalone unit entries and the installed consumer test passed.

The Release PR run after cleanup passed policy, all 19 unit entries and all 11 standard GPU entries. The new Sponza manifest matched the earlier capture exactly across 65 passes, 902 dependencies, 339 resources, 6,521 reads and 180 writes. This comparison covers graph structure for the captured view.

The visual tier passed **125 of 163 checks**. Of the 38 failures, 37 were present immediately before cleanup. The material and reflection checks for `slab_closed_beer` in the studio and `tile_r15` passed this time. The moving-camera check for `slab_non_unit_scale` in PG06 measured a peak patch difference of 3.175 against a limit of 3.0. The same check failed in earlier control runs. Three focused repeats on this build passed at 2.577, 1.316 and 2.438. The full report remains red and the cause of the variation remains open. No thresholds changed.

Local evidence is under `build/fg/headers` in `pr/visual/report.json`, `pg06-repeat-1` through `pg06-repeat-3`, `editor.ppm.passes.txt` and `sdk-check.log`.
