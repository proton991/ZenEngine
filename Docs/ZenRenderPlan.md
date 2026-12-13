# ZenRender architecture and implementation plan

**Architecture plan · 2026-12-12**

Based on ZenEngine `d98bed19`, ZenRHI `707e843` and ZenTest `f2a16e6`. Source links are pinned to those revisions. See the [extraction record](ZenRenderVerification.md) and [scene feature integration](ZenRenderFeatures.md) for what shipped and the current limitations.

## Decision and scope

**ZenRender is one standalone repository and a ZenEngine submodule. The first release exports only `ZenRender::RDG`.** A C++20 developer should be able to import an RHI resource, declare dependent passes, submit them on an existing ZenRHI executor and verify the result without building ZenEngine. ZenEngine should use that same library for uploads, offscreen work and presented frames.

Extract the working compiler in place. Redesign the public boundary and isolate state before moving repositories. A second implementation would have to reproduce the current behavior for uploads, retained inputs, failed submissions, multiple queues and history while making regressions harder to isolate.

- **In scope** — declaration, validation, dependency analysis, liveness, graph resources, queue planning, portable recording, submission through ZenRHI, graph-specific retirement, diagnostics and an internal [pipeline state cache](#pipeline-state-and-persistence).
- **Renderer design** — use `RenderFeature` for a composable unit of rendering. Define the [infrastructure boundary](#renderer-infrastructure-above-rdg) now. Implementation above the graph follows the standalone RDG release. Leave the current scene renderer, GI, materials and engine shader choices in ZenEngine.
- **TODO** — revisit GI separately with the user. No GI algorithm, pass, shader, preset or oracle changes in this extraction.

## Target structure

Create directories as their implementations arrive. Only RDG and its internal Pipeline component ship in the first release.

```text
ZenRender/
  CMakeLists.txt
  CMake/                        Installed package and dependency discovery
  Include/ZenRender/
    RDG/                        Graph, context, resources, pass descriptions, encoder, diagnostics
    Renderer/                   RenderPipeline, Renderer, RenderFeature              (later)
    Scene/                      Optional 3D scene data and views                     (later)
    Features/                   Reusable feature implementations                    (later)
    Language/                   Front end for the rendering language                (later)
  Source/
    RDG/                        Validation, compiler, scheduler, recording, resource lifetime
    Pipeline/                   Private PSO descriptors, object cache and warmup database
    Renderer/  Scene/  Features/  Language/                                         (later)
  Tools/Shader/                 Shader compilation, variants and artifact cache     (later)
  Tests/                        Library-owned CTest suites
  Example/                      Compute readback and windowed presentation
  Docs/                         Programming guide and lifetime contracts
```

### How a workload is built

```text
 C++ authoring API           Future rendering language
          └──────────────┬──────────────┘
                  RenderPipeline             reusable definition
                         │
                     Renderer  ◀──── host inputs, optional Scene
                         │
             RenderFeature instances         native or declarative
                         │
                    RenderGraph              one graph per workload
                         │
                    RDGContext ────▶ PipelineCache
                         │                  │
                         └────────┬─────────┘
                            ZenRHI::Core
                                  │
                          host-selected backend
```

**RenderPipeline** describes how features connect. A **pipeline state object (PSO)** is a graphics, compute or ray-tracing pipeline used to execute a pass. Many features can reuse one PSO, and a single feature can require several PSOs.

### Build dependencies

| Component | Depends on | Boundary |
| --- | --- | --- |
| `ZenRender::RDG` | `ZenRHI::Core`, `ZenFoundation::Foundation` | Includes private Pipeline sources. An application can stop here. |
| `ZenRender::Renderer` | RDG | Owns the feature contract, pipeline definition and runtime. Works with application-defined inputs. |
| `ZenRender::Scene` | Renderer data contracts as needed | Optional common 3D inputs. ZenEngine retains its own scene graph and asset adapters. |
| `ZenRender::Features` | Renderer, plus Scene for features that consume its data | Concrete implementations supplied by the application or the library. Applications choose which to register. |
| `ZenRender::Language` | Renderer | Produces the same definition as C++ and resolves registered feature types. It owns no GPU scheduler. |
| Shader tools | Shader compiler and build inputs | Produce compiled assets consumed through ZenRHI. Runtime RDG clients can supply their own shaders. |

The renderer calls registered features through its own contract. It has no link dependency on Features, Scene or Language. This keeps a custom renderer, a scene-free image pipeline and the future language on a single execution path.

## What the current graph tells us

The [previous ZenRHI verification](ZenRHIRefinementPlan.md#matched-zenapp-captures) left usable ZenApp frame logs. The following are historical observations from the local `build/checks/zenrhi-refine-1212/` directory, using a pre-commit build. Both framebuffers and render extents were 3840×2160 on the RTX 5080 with threaded hardware screen probes. These are whole-frame counts at `frame_rdg` execution 220.

| Live nodes in the worker log | New Sponza, async on | New Sponza, async off | PG03 metals, async on |
| --- | ---: | ---: | ---: |
| ScreenProbe labels | 19 | 19 | 19 |
| Glossy labels | 12 | 12 | 12 |
| WorldCache labels | 11 | 11 | 11 |
| ReceiverVisibility labels | 2 | 2 | 0 |
| Other graphics, compute and ray tracing | 14 | 14 | 17 |
| Transfer-type nodes, including final states | 7 | 7 | 10 |
| **Total live** | **65** | **65** | **69** |
| Culled | 0 | 0 | 0 |
| Scheduled groups | 13 | 1 | 11 |

Source folders in column order are `after-sp-1-1`, `after-sp-0-1` and `after-pg-1-1`. Reproduce the count from the `sample`, `liveness` and `schedule` fields of each `worker.rdg.log`, then group the detailed node rows by prefix. The default log omits transfer details. Some transfers belong to GI. The prefix counts alone cannot give an exact GI total.

The only repeated non-transfer names in this Sponza frame are [WorldCacheTraceHits and WorldCacheShade](https://github.com/proton991/ZenEngine/blob/d98bed19/ZenCore/Source/Graphics/RenderCore/V2/WorldRadianceCache.cpp#L276). Four iterations advance the same paths. The [last shade](https://github.com/proton991/ZenEngine/blob/d98bed19/Data/Shaders/VoxelGI/world_cache_shade.glsl#L454) reads segments recorded by the preceding three. The material frame also has eight [ForwardTranslucent runs](https://github.com/proton991/ZenEngine/blob/d98bed19/ZenCore/Source/Graphics/RenderCore/V2/DeferredLightingRenderer.cpp#L1756). Ordered draws can differ in state. Neither a matching label nor a high node count proves duplicate work.

Three implications for the graph design follow.

1. **Explain liveness.** [Shader callbacks default to retained](https://github.com/proton991/ZenEngine/blob/d98bed19/ZenCore/Include/Graphics/RenderCore/V2/RenderGraph/RDGPassCompiler.h#L109). No production opt-in to `allowCulling = true` was found in the inspected engine trees. [Liveness](https://github.com/proton991/ZenEngine/blob/d98bed19/ZenCore/Source/Graphics/RenderCore/V2/RenderGraph.cpp#L4744) also preserves writes to imports, extractions, and earlier writers whose data may survive a partial update. Explain why a node survives before considering a policy change.
2. **Represent coverage honestly.** The [first specular gather](https://github.com/proton991/ZenEngine/blob/d98bed19/ZenCore/Source/Graphics/RenderCore/V2/ScreenProbeGI.cpp#L558) declares a full write. In tiled mode [classification](https://github.com/proton991/ZenEngine/blob/d98bed19/Data/Shaders/VoxelGI/screen_probe_history.glsl#L395) routes each tile to just one list and [the shader](https://github.com/proton991/ZenEngine/blob/d98bed19/Data/Shaders/VoxelGI/screen_probe_gather_specular.glsl#L253) visits only its list. The first pass can cover zero tiles. [Source visibility](https://github.com/proton991/ZenEngine/blob/d98bed19/ZenCore/Source/Graphics/RenderCore/V2/ScreenProbeGI.cpp#L369) also permits a zero-sized dispatch. These declarations overstate initialization. A connection to a visible artifact is unproven. Preserve conservative scheduling and defer changes to these callers.
3. **Keep counts separate.** Declared passes, live nodes, recorded draws or dispatches, effective indirect work, submission groups and native submissions answer different questions. The same Sponza graph produced 13 groups or one. Grouping names in a viewer cannot establish a speedup.

## Library boundary

Applications choose and initialize their ZenRHI backend. Use the existing ZenFoundation dependency for internal containers, allocation and diagnostics.

```text
ZenEngine RenderCore or standalone application
  ├── ZenRender::RDG
  │     ├── ZenRHI::Core
  │     └── ZenFoundation::Foundation
  └── ZenRHI backend chosen by the host
```

| Owner | Responsibility |
| --- | --- |
| Host, including ZenEngine RenderCore | Create the device and executor, choose frame cadence, pass composition, shaders, persistent histories and async policy. Own the window, viewport lifetime, resize, frame slots, staging payloads, scene resources and asset loading. |
| ZenRender | Compile declared uses into dependencies, queue groups and portable transitions. Manage graph-local resources, the pipeline objects needed by passes, exact cross-graph producer points, recording rollback, extraction and safe pool reuse. |
| ZenRHI Core | Retain portable command data, validate executor admission, order batches and expose tickets, accepted points and completion queries. |
| ZenRHI backend | Translate commands, implement native synchronization, queue submission, presentation and native retirement. |

Keep the graph independent of backend creation and Vulkan-specific code, ZenCore, GLM, scene types, shader file paths, editor code and engine configuration. An application using the Vulkan factory also links the corresponding ZenRHI target. RDG never creates another executor.

Retain the existing `zen::rc` names during migration to separate ownership changes from namespace churn. Use explicit, graph-owned public types and ZenRHI descriptors. Keep storage, compiler nodes, pool entries, submission history and mutable trackers private. Existing ZenEngine include paths can forward during migration. Remove each bridge after its final consumer moves.

## Pipeline state and persistence

The graph context owns one PSO cache for its device. Graph preparation requests pipelines for live passes. Explicit warmup uses the same lookup and creation path before interactive work. Keep the cache implementation under `Source/Pipeline/` and expose warmup, statistics and optional database import/export through RDG. Neither renderer features nor the language maintain another cache.

| Data | Owner | Lifetime and identity |
| --- | --- | --- |
| Compiled shader artifacts | Host build today, optional shader tools later | Bytecode and reflection keyed by source dependencies, compiler version, target, entry points and options. [Current shader build](https://github.com/proton991/ZenEngine/blob/d98bed19/ZenCore/CMakeLists.txt#L285) |
| Live PSOs | ZenRender Pipeline | Device-local, bounded cache. Use shader object identity and complete pipeline state. Retain objects through final use. [Current keys](https://github.com/proton991/ZenEngine/blob/d98bed19/ZenCore/Source/Graphics/RenderCore/V2/RenderDevice.cpp#L2249) |
| Warmup database | ZenRender Pipeline | Versioned descriptions of PSOs to request on future launches. Store stable shader content digests, entry points, specialization, fixed state, attachment formats and applicable ray groups and recursion depth. |
| Native compilation snapshot | ZenRHI backend | Opaque device-compatible bytes. ZenRHI validates seeds and exports bounded snapshots. [ZenRHI contract](https://github.com/proton991/ZenRHI/blob/707e843/include/ZenRHI/README.md#L265) |
| File storage | Host application | Select paths, enforce size limits and replace files atomically after successful export. [ZenApp's existing native cache path](https://github.com/proton991/ZenEngine/blob/d98bed19/ZenApp/RuntimeApplication.cpp#L174) |

**Startup.** The host supplies the optional native seed before device creation. After creating the executor and graph context, it can import a warmup database and resolve shader digests to available RHI shaders. Prewarm only compatible descriptions for the requested configuration. A cold start must work without either file.

**Runtime.** Use descriptor equality to resolve hash collisions. Preserve the [existing cache bounds and retry policy](https://github.com/proton991/ZenEngine/blob/d98bed19/ZenCore/Include/Graphics/RenderCore/V2/RenderDevice.h#L589) during extraction. Record successful descriptions when collection is enabled. Eviction releases cache ownership while recorded and submitted uses remain protected. Never serialize handles, memory addresses or process-local resource IDs.

**Persistence.** Serialize descriptions and native bytes independently. Check schema, lengths, counts, shader identities and capabilities before creating objects. Ignore invalid or stale optional cache data and report the reason. Required pipeline creation failures still propagate. Saving a failed snapshot must preserve the previous good file.

## RDG public contract

Use two cooperating objects. The names below describe the proposed API, with no new renderer or device abstraction.

| Object | Lifetime and operations |
| --- | --- |
| `RDGContext` | Evolve the current `RDGExecutor` into the graph's execution context. Borrow one initialized `RHICommandListExecutor`. Share the context across upload, offscreen and frame graphs using the same resource state. Prepare, submit, poll results and retire graph-owned resources. |
| `RenderGraph` | Reusable declaration storage bound to a context. `Begin` opens one build, `End` closes it, `Reset` expires its handles. A closed build can be replayed while its inputs remain valid. Every execution uses a fresh, single-use internal plan. |

### First standalone example

The host creates a compute shader and a CPU-readable buffer through ZenRHI. The example exercises this graph.

```text
WritePattern (compute) ──writes──▶ transient buffer v1
                                         │
                                       reads
                                         ▼
                               CopyResult (transfer) ──writes──▶ imported readback
```

The host submits the closed graph, checks submission status, waits for the returned queue completions and verifies the bytes. The imported write makes the copy observable. Its read of version 1 keeps the writer live. In a graph test, omit the copy and mark the writer free of other effects. Its dispatch, transient allocation and pipeline creation should all disappear. This proves useful culling without setting a target pass count.

A second example draws into a transient target and samples it into a host-supplied backbuffer. Both examples run without a scene, a built-in shader registry, manual barriers between passes or a device-wide idle wait.

### Declaring work

- Keep graphics, compute, ray tracing and transfer passes and the restricted command encoder. Graphics attachments, reflected shader parameters, indirect arguments, acceleration structures and transfer regions declare resource use. Resolve bindings into the access information used for validation, scheduling and recording. A callback cannot silently introduce undeclared resources.
- Accept an existing `RHIShader` and use its reflection and stable identity. Retain it through recording and replay. The engine resolves its names, specialization and variants outside RDG. Preserve the existing engine's reload check so replacing a named shader invalidates its old graph before execution.
- Use typed texture and buffer handles scoped to graph identity and build generation. Prefer handles between pass producers and consumers. Keep automatic versions for declaration-order users and explicit versions for out-of-order producers. Reject foreign, expired, mixed or multiply produced versions. Pass labels are diagnostic.
- Distinguish a read, partial update, discard, full overwrite and a counted buffer stream. Keep shader access inferred from reflection separate from assertions about initialized contents. Conservatively preserve predecessors where coverage is unknown. A dependency that orders a write after a read cannot by itself keep an unused reader alive.
- Treat imported writes, extraction, required final states and explicit side effects as roots. Keep existing callback retention semantics. Allow removal only when a caller explicitly guarantees that all effects are represented by declared resource writes. Skip dead work before resource allocation and pipeline creation.
- An import retains its RHI resource. For work outside the context the host establishes ordering and supplies the actual initial state. Host writes require host visibility and no overlapping GPU use. A state declaration alone cannot synchronize independent work.

### Compiling and executing

1. **Close the graph.** Finalize resource versions, extraction requests and dependencies. Check descriptors, shader compatibility and device limits. Return the first cause with pass, binding and resource context.
2. **Plan live work.** Resolve output roots, walk producers, order live nodes and validate their input contents. Choose queues using preferences, capabilities and actual native queue aliases. Compute lifetimes before allocating transient resources. Retain whole-allocation synchronization and the current restriction on transient reuse to proven disjoint lifetimes on one logical queue.
3. **Prepare physical resources.** Materialize the live graph and its pipelines. Pool selection can bring prior resource state. Recheck queue placement, barrier requirements and safe reuse against the actual objects. Preserve the distinction between the two [schedule builds](https://github.com/proton991/ZenEngine/blob/d98bed19/ZenCore/Source/Graphics/RenderCore/V2/RenderGraph.cpp#L1397).
4. **Respect intervening work.** A normal caller can submit a closed graph directly. For the existing engine path, allow preparation, then the host flushes pending uploads through the same context. [Refresh](https://github.com/proton991/ZenEngine/blob/d98bed19/ZenCore/Source/Graphics/RenderCore/V2/RenderGraph.cpp#L998) the plan if tracked state changed. Keep preparation free of submission and extraction effects. An accepted upload survives a later frame failure.
5. **Record and submit.** The render owner records into distinct command lists using private state and rollback checkpoints. It hands ZenRHI the groups, exact internal and external predecessors and an optional presentation viewport. The worker only receives retained commands. Graph callbacks and borrowed CPU inputs must remain valid through their final recording, including replay.
6. **Observe and retire.** Keep the graph submission result tied to ZenRHI's tickets, error causes and per-queue serials. Poll on the render owner. Keep every unresolved use, even if a later ticket is available. The host uses the same requirements for frame slots and staging blocks. Readbacks wait for GPU completion.

| Outcome | Required behavior |
| --- | --- |
| Invalid graph, recording failure or synchronous rejection with no accepted work | Discard unsubmitted commands, roll back tentative state, preserve prior accepted work and publish no extraction. Distinguish invalid input from a retryable decline. |
| Threaded handoff | Preserve ordered provisional state for later graphs. Retain resources and extraction requests. Report handoff independently of native acceptance. |
| Native success | Confirm history and publish extracted owners. Keep GPU completion requirements for reuse and host reads. |
| Late rejection, accepted prefix or uncertain submission | Preserve the original error and accepted serials. Block dependent work, withhold failed outputs and protect uncertain resources through teardown. Never replay an accepted prefix. |
| GPU completion or confirmed discard | Recycle only storage with no remaining use. Graph reset can release CPU declarations sooner. |

The host keeps its executor alive until the context shuts down. Graphs and extracted owners must be released before context shutdown. One render owner mutates the context. ZenRHI currently has a [single destruction listener](https://github.com/proton991/ZenRHI/blob/707e843/include/ZenRHI/RHIDeviceRuntime.h#L29). Transfer that role from `RenderDevice` to the graph context for tracked resources. Reject a conflicting registration. Only enqueue stable IDs on release threads. Stop producers and drain callbacks before detaching the listener. Keep window ownership, resize decisions and the existing inline versus threaded frame boundary in the host.

### Diagnostics

Extend [RDGDebugSnapshot](https://github.com/proton991/ZenEngine/blob/d98bed19/ZenCore/Include/Graphics/RenderCore/V2/RenderGraph/RDGDebugSnapshot.h) and [RDGMetrics](https://github.com/proton991/ZenEngine/blob/d98bed19/ZenCore/Include/Graphics/RenderCore/V2/RenderGraph/RDGMetrics.h) instead of adding another graph representation. Preserve the editor's pointer-free capture. A developer selecting a pass should be able to answer these questions.

- **Why did this run?** Show a path to an observable root, or the retention rule. Identify each instance by build and node ID. Let repeated operations carry an optional iteration or batch label.
- **What does it consume?** Show the producer, resource version, content guarantee and dependency reason. Distinguish a true data dependency from a storage or layout constraint.
- **Where did it run?** Show planned queue, eligibility reason, group, dependencies and submission status. Distinguish requested placement from the actual result.
- **What did it cost?** Report CPU preparation, recording and waits separately from GPU timestamps. Count transfers and synthetic final states explicitly. Flag truncated details and unknown indirect counts. Keep detailed capture opt-in with no required GPU readback or per-frame wait.

## First release implementation sequence

Make each step reviewable and keep the engine buildable. Change behavior separately from moving files.

### 0 · Record a baseline and define the independent consumer

- Pin the current checkouts with `ZEN_UPDATE_SUBPROJECTS=OFF`. Save existing unit, GPU, policy, visual and performance results with revision and input metadata. Capture a complete frame snapshot, an upload graph and an offscreen graph. Include transfer nodes and verify detail limits.
- Take the compute → copy → readback example as the first API test. Define success by the returned data, rejection behavior and completion ownership. Identify existing tests covering each invariant before adding cases.
- **Exit** — a reproducible comparison record and a list of graph-only versus host integration tests. Keep existing failures visible.

### 1 · Remove engine inputs from pass declarations

- Split public descriptors, typed handles and encoder operations from [compiler internals](https://github.com/proton991/ZenEngine/blob/d98bed19/ZenCore/Include/Graphics/RenderCore/V2/RenderGraph/RDGPassCompiler.h). Separate graph resource formats from scene and math types in [RenderCoreDefs](https://github.com/proton991/ZenEngine/blob/d98bed19/ZenCore/Include/Graphics/RenderCore/V2/RenderCoreDefs.h). Keep copy validation shared with staging through a narrow operation taking RHI capabilities.
- Use [ZenRHI reflection](https://github.com/proton991/ZenRHI/blob/707e843/include/ZenRHI/RHIResource.h#L690) for binding lookup. Keep [built-in program registration](https://github.com/proton991/ZenEngine/blob/d98bed19/ZenCore/Source/Graphics/RenderCore/V2/ShaderProgram.cpp#L491), file I/O and variant selection in the engine. Resolve legacy named programs through an engine adapter at the boundary. Retain the shader identity used at declaration and reject stale named bindings at prepare or replay.
- Replace implicit device and frame lookups in the compiler, encoder, metrics and snapshot with explicit inputs. Retain existing schema and ordering for engine consumers. Convert legacy output-tag references to typed handles at the boundary.
- **Exit** — an offscreen graph can be declared and validated with an RHI shader, no engine shader registry, no scene, and no global device. Existing shader replacement, variant and copy validation tests still exercise the same failures.

### 2 · Isolate graph execution and lifetime

- Move graph-specific responsibilities out of [RenderDevice](https://github.com/proton991/ZenEngine/blob/d98bed19/ZenCore/Source/Graphics/RenderCore/V2/RenderDevice.cpp#L311) into the existing graph execution path. Include queue eligibility, layout and pipeline caching, command-list acquisition, [submission history](https://github.com/proton991/ZenEngine/blob/d98bed19/ZenCore/Include/Graphics/RenderCore/V2/RenderSubmissionHistory.h), [retirement](https://github.com/proton991/ZenEngine/blob/d98bed19/ZenCore/Include/Graphics/RenderCore/V2/ResourceRetirement.h) and extraction publication. Keep one authoritative tracker and one cache. Preserve engine warmup through the same pipeline creation logic.
- Build the extracted sources once in a local `ZenRender::RDG` target. Link both ZenCore and its fake-backend test fixture to it. Enforce the dependency boundary with the target's include paths. Remove the corresponding source entries from [ZenCore and ZenRenderCoreTestSources](https://github.com/proton991/ZenEngine/blob/d98bed19/ZenCore/CMakeLists.txt) in the same step.
- Make [staging uploads](https://github.com/proton991/ZenEngine/blob/d98bed19/ZenCore/Source/Graphics/RenderCore/V2/StagingUploadQueue.cpp#L499), offscreen graphs and presented graphs clients of that context. Preserve pending upload rollback, plan invalidation, viewport recreation signals and frame-slot waits. Keep host staging allocation and upload batching outside the package.
- **Exit** — link the independent readback example against a local graph target and ZenRHI alone. Verify inline and threaded execution, independent and aliased queues, delayed handoff, partial acceptance, cancelled work, early graph reset and teardown. No second executor, submission path or resource ledger.

### 3 · Verify pipeline reuse and add optional warmup persistence

- **P1** — during step 2, extract the live graphics, compute and ray-tracing cache from RenderDevice. Keep the graph and [renderer warmup](https://github.com/proton991/ZenEngine/blob/d98bed19/ZenCore/Source/Graphics/RenderCore/V2/RendererServer.cpp#L71) on the same path.
- **P2** — use one canonical description for pipeline state. Derive the live key and serialized form from it, using the appropriate shader identity for each lifetime. Extend [existing cache tests](https://github.com/proton991/ZenTest/blob/f2a16e6/RenderCore/Unit/RDGPlanAndPipelineTests.cpp#L806) for collisions, shader replacement, distinct state, failed creation and eviction with outstanding work.
- **P3** — add bounded, versioned description import/export and warmup. Verify a round trip across fresh devices with different object IDs, missing shaders, incompatible settings and truncated data. Preserve ZenApp's independent native snapshot option.
- **Exit** — a warmup request and the corresponding live pass reuse the same resident PSO. Cold and warm runs produce equivalent output. Measure startup and first use separately with each cache disabled and enabled before claiming a speedup.

### 4 · Migrate clients and prove diagnostics

- Move [ZenUI](https://github.com/proton991/ZenEngine/blob/d98bed19/ZenUI/Renderer/Source/UIRenderer.cpp#L76) and [offscreen environment capture](https://github.com/proton991/ZenEngine/blob/d98bed19/ZenApp/GroundTruthBatch.cpp#L14) first, then the full renderer, graph viewer and remaining consumers. Preserve setup files, scene rendering, all GI paths and overlay behavior. Only adapt their graph boundaries.
- Implement the diagnostic questions above. Compare the original and extracted graph on matched frames, including pass instances, live resource versions, dependencies, groups, queue waits, output and memory. Explain any difference. Preserve the existing [GI pass-list coverage](https://github.com/proton991/ZenTest/blob/f2a16e6/RenderCore/GPU/Modules/HybridGIPassListTests.inl) during extraction.
- **Exit** — both examples run independently, the engine uses the same implementation and the editor can explain a retained pass and distinguish repeated instances. No extra steady-state submission, synchronization or allocation is introduced without evidence and review.

### 5 · Package and publish ZenRender

- Use the [ZenRHI integration pattern](../External/ZenRHI.cmake) for `ZEN_RENDER_SOURCE_DIR`, installed-package selection and shared release version checks. Support `find_package(ZenRender CONFIG REQUIRED)` and export only `ZenRender::RDG`. Resolve `ZenRHI::Core` and ZenFoundation through their CMake targets. Keep examples and test dependencies optional.
- Move pure graph tests with the library. Use `ZenRHI::TestSupport` for fake execution. Keep native RHI tests in ZenRHI and cross-layer tests in ZenTest. Validate source and installed builds from a clean consumer with no ZenEngine include paths or data directory.
- Once the local split passes review, publish ZenRender on its development branch, then dependent ZenTest or sample updates, then the engine's `.gitmodules` entry, integration and published commit pointers. Extend the shared version and release workflow to include ZenRender after ZenRHI. Retain one implementation at cutover.
- **Exit** — an independent consumer and a pinned ZenEngine checkout both build, run and have a documented upgrade path. No repository creation, push or tagging is part of this planning step.

## Verification and acceptance

Use [the project workflow](https://github.com/proton991/ZenEngine/blob/d98bed19/AGENTS.md#validation--testing-workflow). Build Debug and Release. Run relevant labeled suites at each step, then the full engine gates before landing.

```powershell
$build = 'build/x64-windows-msvc-release'
$python = 'build/venv/Scripts/python.exe'
$env:ZENTEST_GPU_FULL_MATRIX = '1'
ctest --test-dir $build -L 'unit|gpu|policy' --output-on-failure
& $python ZenTest/Runner/zen_test.py run --tier visual --playground all
& $python ZenTest/Runner/zen_test.py run --tier perf
& $python ZenTest/Runner/zen_test.py run --tier pr --playground all
```

- **Correctness** — preserve existing graph coverage for stale handles, version errors, dead work, contents, cache invalidation, aliasing, external producers and rollback. Compare optimized versus conservative executions using output bytes where deterministic. Exercise graphics, compute, transfers, supported ray tracing, presentation, resize and offscreen extraction with validation enabled.
- **Images** — the [previous PR run](ZenRHIRefinementPlan.md#verification-record) failed 39 of 163 visual checks across PG03–PG05. Re-establish the baseline before implementation. Report failures and variation per check, investigate every new regression and keep all thresholds. A baseline comparison does not turn a failed tier green.
- **Cost** — evaluate warmed CPU graph preparation and recording, submission and waits, GPU frame median and p95, queue overlap, latency and peak VRAM separately. Use PG08 for budgets. For timing comparisons follow [the ZenApp workflow](https://github.com/proton991/ZenEngine/blob/d98bed19/AGENTS.md#profiling-workflow) with the canonical Release executable, `--setup`, `Tools/profile_hybrid_gi.py` and verified 3840×2160 extents. Preserve hashes, exact arguments, hardware, clocks and actual mode. Repeat matched runs and report variation. Avoid inferring gains from pass counts or sums of overlapping timestamps.

## Renderer infrastructure above RDG

**Agreed direction.** A future rendering language should describe renderer setup and the work that produces an RDG. The composable unit is a **RenderFeature**. Language syntax is deferred. The first release still exports only `ZenRender::RDG`.

### Design defaults

| Decision | Recommended starting point | Consequence |
| --- | --- | --- |
| What can define a feature? | Allow both declarative composition and native C++ implementations through one typed contract. | The future language can describe ordinary work directly and call a native feature for host-specific preparation, such as building a draw list. Both paths contribute ordinary RDG passes. |
| Who defines scene data? | Accept typed host inputs. ZenEngine adapts its own view, scene and draw data. | An image-processing pipeline can run without a scene. Features that exchange scene data need to agree on its type. |

### Responsibilities

| Concept | Responsibility | Lifetime |
| --- | --- | --- |
| Render pipeline definition | Connect named feature instances through typed inputs and outputs. Identify required results, parameters and capability requirements. | Reusable across frames and views |
| Renderer | Validate and instantiate a definition, bind host inputs, manage persistent instances and coordinate building and submitting a workload. | Many frames |
| RenderFeature | Declare its inputs, outputs and state needs. Contribute zero or more passes to the caller's graph and return logical outputs. | State belongs to a configured instance |
| RDG pass | Describe one unit of GPU work and its actual resource uses. | One graph build, including valid replays |

**Compose into one graph per workload.** A feature may call other features. Child features add work to that same graph. Feature nesting never creates a barrier, queue boundary or submission. Only the caller closes and submits the graph. Keep feature instance paths as optional diagnostic metadata so the editor can group passes without hiding individual work.

**Separate setup from frame construction.** At setup, resolve feature types, check required connections, reject same-frame cycles and validate known resource constraints. At frame time, bind concrete values, resolve dimensions and enabled branches, then build the RDG. A disabled feature with required outputs needs an explicit alternative producer. RDG remains the sole compiler of GPU dependencies, liveness, transient lifetimes and queue schedules.

**Give inputs a precise meaning.** Separate setup parameters that select a variant from changing frame values and graph resources. For example, the filter implementation can be selected at setup, its blend weight can vary each frame and its input color can be a different texture on each build. A pipeline definition stores the connections. Only a built graph has concrete RDG handles.

**Keep state ownership explicit.** A pipeline can use the same feature twice, and two views can use the same pipeline. Scope screen-space histories by feature instance and stable [view identity](https://github.com/proton991/ZenEngine/blob/d98bed19/ZenCore/Include/Graphics/RenderCore/V2/RenderView.h#L14). Give shared scene data an explicit owner. Import persistent resources into each build. Never store a build-scoped handle as next frame's history.

**Tie history to the work that produced it.** A previous-frame input is distinct from a same-frame dependency. Precache, a culled writer and a declined frame leave the last valid history intact. Preserve ordered provisional state on threaded handoff, confirm acceptance separately and respect GPU completion before recycling. The feature defines what invalidates its history. The renderer coordinates updates with [submission outcomes](https://github.com/proton991/ZenEngine/blob/d98bed19/ZenCore/Source/Graphics/RenderCore/V2/RendererServer.cpp#L366).

### What this requires of RDG now

- Accept passes from independent builders on the caller's open graph. A builder receives explicit handles and returns handles that another builder can consume. No feature base class, scene type or language representation belongs in `ZenRender::RDG`.
- Preserve the distinction between a requested output and a pass name. Model required persistent writes through declared resource uses. Expose submission outcomes independently of optional profiling so stateful callers can handle rejection with diagnostics disabled.
- Retain enough identity to trace a pass to its caller. Two instances of the same feature can contribute identical pass names while operating on different inputs.

### First integration exercise

Compose an offscreen color producer, a temporal filter and [presentation](https://github.com/proton991/ZenEngine/blob/d98bed19/ZenCore/Source/Graphics/RenderCore/V2/ScenePresentation.cpp#L82). Reuse the definition for two views. Resize one view, decline a frame and disable the filter with an explicit bypass. Verify independent histories, correct output selection and a single graph visible to RDG. The existing [view and decline tests](https://github.com/proton991/ZenTest/blob/f2a16e6/RenderCore/Unit/Modules/HybridGIRendererTests.inl#L247) provide an engine-level reference.

## After the graph release

1. Implement the C++ Renderer contract and the two-view exercise. Keep the first reusable feature small enough to compare native and declarative construction with the same inputs and outputs.
2. Introduce opt-in Scene and Features modules as common consumers emerge. Keep engine-specific rendering policy and data conversion in ZenEngine.
3. Add optional shader tooling for compiled artifacts and dependency tracking. Treat asynchronous PSO creation and hot reload as separate follow-ups. ZenRender owns request deduplication and readiness. ZenRHI controls native compilation concurrency, lifetime and cancellation.
4. Build the rendering language front end against the proven C++ pipeline definition. Compiling a recipe sets up the renderer. Instantiating it with current inputs produces graph work.

## Deferred decisions

- [ ] **Rendering language.** Decide syntax and tooling after exercising the feature and pipeline contracts in C++.
- [ ] **GI refinement.** At the start of that work, ask the user which scene, camera, capture or visible artifact to prioritize. Then agree on reproduction and acceptance criteria before planning pass reduction, unused-code removal and artifact fixes. Preserve current providers and oracle thresholds in the meantime.
