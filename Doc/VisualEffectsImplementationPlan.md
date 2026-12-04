# ZenEngine visual effects design and implementation plan

## 1. Deliverables and integration boundaries

A director places a reusable effect on an animated tool, triggers a burst at frame 48, adjusts the spark lifetime, scrubs backward, and exports the take. The sparks have the same identities and positions at frame 60 in all three paths. A campfire layers flame cards, smoke and embers in one asset. A ribbon follows the tool tip and breaks cleanly when the tool teleports. Each effect can play in ordinary ZenApp, appear in a finished movie, or be delivered as a scene-linear OpenEXR sequence for compositing.

This is a proposed implementation. The [movie export plan](MovieExportImplementationPlan.md) defines the shot, camera and light tracks, standalone movie worker, immutable job inputs and SDR encoder. The VFX runtime and editor preview can ship before that work. Director integration consumes its rational clock, shot document and job lifecycle once available.

| Deliverable | Artist-visible result | First acceptance scene |
| --- | --- | --- |
| Spark bursts and embers | Bursts or continuous emission, spread, gravity, drag, fading color, optional velocity stretch | An animated grinder emits orange sparks that die individually. A foreground surface hides them. |
| Flame and smoke | Camera-facing textured cards, animated atlas cells, size/color/opacity over age, upward drift, depth-softened intersections | A campfire combines a bright flame, drifting grey smoke and occasional embers. Two placed fires can have different seeds. |
| Ribbons and trails | A textured strip follows successive positions of a node or particle, with tapered width, lifetime and breaks | A moving tool tip leaves a trail. A teleport starts a new strip. |
| Reusable authoring and direction | Save a preset, place it repeatedly, bind it to a node, replay a seed, trigger/stop it and key exposed parameters | Save, reopen and film a take containing two copies of the same effect. |
| Film delivery | Full beauty or isolated effects over transparent black, associated alpha, HDR emission, depth and motion channels | Composite the isolated fire over a supplied plate. Values above display white and emission at zero alpha survive. |

Smoke and flames in this design are textured particle effects. Their deliverables include atlas playback, lighting controls, sorting and occlusion. A physically simulated 3D fluid, engine-wide collision physics and a general visual shader graph would each be separate systems. The initial simulator runs on the CPU, with instanced rendering on the GPU. This establishes a reference for timing, identity and replay before any high-count GPU optimization.

### Current engine connections

| Existing system | Reuse or change |
| --- | --- |
| [Scene rendering transactions](../ZenCore/Source/Graphics/RenderCore/V2/SceneRendering.cpp) and [assembly expansion](../ZenCore/Source/AssetLib/SceneAssembly.cpp) | Prepare effect resources and resolve node attachments with the candidate scene. Preserve the previous scene if publication fails. |
| [Scene animation sampling](../ZenCore/Source/SceneGraph/SceneAnimation.cpp) and [render-scene animation](../ZenCore/Source/Graphics/RenderCore/V2/RenderScene.cpp) | Sample parent transforms at simulation times. Apply full geometry, light and material updates once per displayed sample using the existing scene path. |
| [Runtime window](../ZenApp/RuntimeWindow.cpp) and [editor frame dispatch](../ZenEditor/App/EditorApplication.cpp) | Advance effect time in the scene owner. Rendering and repeated presentation consume an immutable view of that time. |
| [FrameBufferRing](../ZenCore/Include/Graphics/RenderCore/V2/FrameBufferRing.h), [instanced shader example](../Data/Shaders/SceneRenderer/light_marker.vert), [forward draw cache](../ZenCore/Include/Graphics/RenderCore/V2/Renderer/ForwardDrawCache.h) | Upload bounded instance data, expand quads in the vertex shader and integrate effects into the existing translucent ordering. |
| [Deferred and forward composition](../ZenCore/Source/Graphics/RenderCore/V2/DeferredLightingRenderer.cpp), [forward shading](../Data/Shaders/SceneRenderer/forward_material.glsl) | Explicitly choose the working color domain. The existing opaque shortcut, display-referred transparency branch and opaque refraction snapshot all affect where effects can be drawn. |
| [Editor asset kinds](../ZenEditor/Model/Include/Editor/Model/EditorIds.h), [panel registry](../ZenEditor/ImGui/Source/EditorPanel.cpp), [launch settings](../ZenCore/Include/Runtime/RuntimeLaunchSettings.h) | Add reusable effect documents, scene placements, selection and an explicit reference in a standalone launch setup. |
| [Existing scene capture](../ZenCore/Source/Graphics/RenderCore/V2/SceneCapture.cpp) | Keep the diagnostic PPM as a pixel reference. The movie design supplies bounded SDR readback. EXR needs typed, pre-display-transform attachments and a separate writer. |

## 2. Authored data and persistence

Use three documents with different lifetimes. A **preset** (`.zenfx`) defines the appearance and simulation of an effect. A **placement layer** (`.zenfxscene`) associates preset instances with a prepared scene. A **shot** (`.zenshot`) adds time-addressed cues to those placements. The placement layer also supports automatic playback when ZenApp loads a scene without a movie shot. Allow one layer per setup initially. None of these files requires rewriting an imported model.

### Preset schema

Use versioned UTF-8 JSON and owning-file-relative references. The following is a proposed usable spark preset with one emitter. Omitted blocks use the documented defaults. Save colors as linear RGB. Distances and rates use preset-local units and seconds.

```json
{
  "version": 1,
  "emitters": [{
    "id": "sparks",
    "space": "world",
    "capacity": 128,
    "spawn": { "burst": 48, "rate": 0, "shape": "cone", "halfAngleDegrees": 22 },
    "motion": { "speed": [1.5, 3.5], "lifetime": [0.25, 0.7], "acceleration": [0, -4, 0], "drag": 0.6 },
    "appearance": {
      "color": [[0, [1, 0.55, 0.12]], [1, [1, 0.08, 0.01]]],
      "opacity": [[0, 1], [1, 0]],
      "size": [[0, 0.012], [1, 0.004]],
      "emission": 4
    },
    "renderer": { "kind": "stretchedSprite", "blend": "additive", "maxStretch": 0.08 }
  }],
  "parameters": [{
    "id": "sparkSpeed", "emitter": "sparks", "property": "speedScale", "default": 1
  }]
}
```

| Proposed types | Data and rules |
| --- | --- |
| `fx::EffectAsset`, `EmitterDefinition`, `EffectParameter` | Ordered emitters with persistent IDs. Display names can change independently. Exposed parameter IDs address a typed emitter property with units, range, default and sampling phase. Reserve the format version for schema changes and store the simulation revision in replay/export metadata. |
| `SpawnSettings`, `MotionSettings`, `ScalarCurve`, `ColorCurve` | Support a point, box or cone shape, local +Y emission axis, initial burst, rate per second, speed/lifetime intervals, acceleration and linear drag. Uniformly sample the cone's solid angle. Color, opacity and width/size curves have ordered normalized-age keys with endpoint holds and linear interpolation. Defaults are a point source, zero acceleration/drag, white tint and full opacity. Require finite positive lifetimes and nonnegative sizes and rates. |
| `SpriteSettings`, `FlipbookSettings`, `RibbonSettings` | Camera-facing or velocity-stretched sprites, additive or premultiplied-over blending, unlit emission or approximately lit smoke. Atlas carries texture reference, rows, columns, first cell/count, playback rate or normalized-lifetime mode, loop/clamp, optional frame blending and gutter. An untextured spark uses a built-in analytic falloff. Ribbon adds source, width-over-age, maximum points, sample interval, lifetime, UV repeat distance, and teleport break distance. |
| `EffectPlacement`, `EffectPlacementLayer`, `EffectAttachment` | Stable placement ID, preset reference, seed, local TRS, optional node reference, initial parameter overrides and autoplay policy. `space` belongs to each emitter. A placement may override it by emitter ID before playback starts. An effect layer records expected scene identity and normalization. |
| `EffectCue`, `EffectParameterTrack`, `EffectPlaybackId` | A trigger has a persistent cue ID and creates a playback identified by placement and cue. Stop targets one playback or all active playbacks of one placement. Parameter tracks target a placement and exposed parameter ID. Validate each key against the parameter's type and range. Store integers for shot frames and the shot's existing rate. |

Accept repeated use of a preset with different placement seeds. Reject duplicate IDs in their owning scope, invalid curve ordering, missing texture or target, atlas ranges outside the texture, negative duration, singular attachment transforms and budget arithmetic overflow. An unknown major version returns a diagnostic identifying the file and field. Read the new launch-settings and shot fields as optional. Their absence gives older files an empty layer, cue list and parameter-track list.

### Placement and cue example

The following fragments show a scene placement and its corresponding shot controls. The model identity token stands for the actual recorded package generation. The director selects the instance and node in the editor.

```json
{
  "version": 1,
  "scene": "../Scenes/Workshop.zenscene",
  "placements": [{
    "id": "left-grinder",
    "preset": "../Effects/Grinder.zenfx",
    "seed": 31,
    "attach": { "instance": "grinder-left", "modelIdentity": "generation-from-reader", "node": 12 },
    "translation": [0, 0.015, 0],
    "autoplay": false
  }]
}
```

```json
{
  "effectCues": [
    { "id": "contact-1", "frame": 48, "placement": "left-grinder", "action": "trigger" },
    { "id": "release-1", "frame": 72, "placement": "left-grinder", "action": "stop", "playback": "contact-1" }
  ],
  "effectParameterTracks": [{
    "placement": "left-grinder", "parameter": "sparkSpeed",
    "keys": [{ "frame": 48, "value": 1 }, { "frame": 60, "value": 1.5 }]
  }]
}
```

The example burst consumes the speed at frame 48. Later births from a continuous emitter or another trigger consume the later speed. Stop closes emission and allows live particles and trail points to expire. A separate **Clear** authoring action explicitly removes a playback immediately. Show these differences in the inspector. Represent each autoplay placement as one synthetic trigger at frame zero, with a reserved ID derived from the placement. At any timestamp apply parameter keys first, stop or clear existing playbacks second, and process triggers, including autoplay, in stable ID order. Independent triggers on the same placement create independent playbacks.

### Binding an effect to an animated object

For a direct package, persist its identity and the model-local node index. For an assembly, also persist the assembly instance key. Build an instance/local-node to runtime-node map in the assembly expansion step, where the local index and the rebased index coexist. Bind once per published generation. Retain the node name only as a display hint. If a recook changes identity or removes the node, show the orphaned attachment and offer explicit rebinding. Editor selection IDs are session-local. [Assembly instance keys](../ZenAssetProcessor/include/ZenAsset/Format/Assembly.h) · [Node index and skinned geometry](../ZenCore/Include/SceneGraph/Node.h)

Compose placement TRS with the animated node world transform and scene normalization once. Read the transform hierarchy, including non-renderable joints. Skinned render geometry can have an identity render matrix even when its joint is moving. Use normalized renderer-world units for authored lengths at placement scale 1. For a scaled parent, transform position offsets with its affine basis and launch directions with its orthonormal orientation. Define particle size and speed scaling explicitly through a single scalar placement size multiplier. This avoids giving nonuniformly scaled parents accidental directional changes in gravity. Author local-space acceleration in emitter axes and world-space acceleration in normalized world axes.

### Public contracts and source ownership

All names in the tables below are proposed. Public interfaces return status or a result enum and a useful error. Use project containers, explicit C++ types and the repository formatting rules.

| Proposed interface | Owner and responsibility |
| --- | --- |
| `ReadEffectAsset(path, EffectAsset&, error)`, `WriteEffectAsset(path, const EffectAsset&, error)`, `ReadEffectLayer(...)`, `WriteEffectLayer(...)`, `ValidateEffectAsset(...)`, `ValidateEffectLayer(...)` | New `ZenCore/Include/Effects` and `Source/Effects`. Parsing and validation operate on candidates. Use the runtime atomic file writer for authoring. Complete a new preset save before issuing a layer reference to it. |
| `CollectEffectDependencies(layer, EffectDependencies&, error)`, `ResolveEffectAttachments(scene, layer, EffectBindings&, error)` | Resolve paths against each owning document, deduplicate textures and presets, validate node identity, collect exact generations or content hashes. Keep decoded runtime bindings distinct from serialized IDs. |
| `EffectWorld::Prepare(layer, assets, bindings, limits, error)`, `Reset(timeline)`, `SampleAt(time, poseSampler, EffectSample&, error)`, `InvalidateFrom(time)`, `Destroy()` | One CPU simulation per live scene. Own playbacks, event cursors, pools and bounded checkpoints. Produce immutable display samples usable by zero or more views. |
| `EffectPoseSampler::SampleWorld(binding, time, Mat4&, error)` | Share the scene animation sampler and apply clip/loop and parent transforms to an immutable pose description. Cache shared ancestors per time. Keep this interface independent of the renderer. |
| `EffectRenderer::PrepareView(view, sample, previousOutput, drawList, error)`, `BuildDrawRun(graph, targets, run, error)`, `OnSubmitted(result)`, `Destroy(device)` | In RenderCore. Own staging rings, texture bindings, pipeline variants, visible draw items and retirement. Recording does not mutate the simulation. |

## 3. Simulation, playback and frame accuracy

**Time ownership.** Use a 60 Hz fixed simulation tick. For an output rate `P/Q` and a cue starting at frame `s`, the local tick position at frame `f >= s` is `(f − s) × Q × 60 / P`. Compute quotient and remainder with checked integer arithmetic and fraction reduction. Trigger tick zero at the cue's exact rational start. At 24 fps a trigger on frame 1 is born on frame 1 even though that time is halfway between two global 60 Hz ticks. At 24000/1001 fps, two frames after a burst give 5 whole ticks and 0.005 of the next tick. Render timestamps, simulation ticks and drawn frame counts have distinct owners.

**Simulation state.** `EffectWorld` owns `EffectPlayback` objects keyed by placement and trigger. Per emitter, retain an emission accumulator, monotonic birth ordinal, tick cursor, bounded particle pool and optional trail storage. A particle carries identity, birth time, lifetime, position/velocity, size and rotation variation, atlas phase, and any trail-chain ID. Specify a versioned counter-based integer hash over seed, stable IDs, playback/cycle, birth ordinal and property channel. Map a specified set of high bits to a uniform float in [0,1). Changing sorting, worker count or visibility must not change random draws. Consume ordinals even for rejected births. Advance a rejected range in bulk so an oversized burst cannot exhaust CPU time. `EffectLimits` bounds concurrent playbacks, particles, trail points and checkpoint bytes per scene in addition to each emitter's capacity. When requests compete, process them in chronological order with stable placement, cue and emitter ID ties. Drop new requests at their limit and expose both counts and targets in preview and export diagnostics.

**Tick evaluation.**

1. Initialize tick zero once. Evaluate parameter curves at the exact start, sample the parent and publish the initial burst. At later boundaries retire particles whose lifetime has ended, advance survivors through the elapsed interval, and emit births eligible at the boundary. Give authored burst events stable identity. Duplicate visits to the same time return the same result.
2. Convert the sampled rate in births per second to Q32.32 births per tick by dividing by 60, scaling by 2³² and rounding to nearest with ties to even. Add the increment at the next birth boundary, take the integer part as the attempted birth count and retain the low 32 bits as the remainder. Sample the rate control at the left edge of an interval. Carry fractional debt across ticks, use checked/saturating arithmetic for pathological input, and cap admitted work. Stop time is exclusive for births. A finite emitter closes after its final scheduled birth or authored duration. A continuous emitter closes on stop or expiry of that duration. On closure a node-driven ribbon stops appending points. Retire a playback when all emitters have closed and all particles and trail points have expired.
3. Integrate acceleration and linear drag with a defined step on the CPU. Use the closed-form constant-acceleration/drag update per tick, with the zero-drag ballistic limit and a numerically stable small-drag branch. For smoke, an optional bounded, seeded lateral acceleration field is sampled at the tick boundary and held through that tick. No dependence on wall time or camera position. A sub-tick render evaluates survivors at the fractional time in scratch storage, applies lifetime/appearance, and never commits future births. Use the same integration convention in the reference tests.
4. World-space emitters sample the parent at birth and leave their particles behind. Local-space emitters retain local particle coordinates and transform at display time. Sample moving parents at each required tick. Evaluate full scene animation only for the actual displayed time to avoid repeatedly deforming meshes and publishing lights during multi-tick catch-up. Follow the same animation sampler, clip loop, animated ancestors and scene normalization in both paths.

**Seeking and retries.** Start with reset-and-replay for correctness. For long shots, cache bounded checkpoints carrying tick, event cursors, accumulators, ordinals, particles, ribbon history and relevant parameters. A checkpoint key includes scene/asset/animation generation, seed, simulation revision and timeline revision. A scrub reuses the nearest valid checkpoint at or before the target. An edit invalidates checkpoints from the earliest time whose value or event changed. For a linear key edit this can be the preceding key. For a move or deletion inspect the intervals around both the old and new positions. Retain valid earlier checkpoints under the new revision and replay forward. A cold seek must match uninterrupted playback. Keep the previous **output-sample** geometry separate for motion vectors. Several simulation ticks can fall between movie frames.

The scene owner publishes sample time in `RuntimeWindow::Render`, the editor scene dispatch and the proposed movie session. Pause freezes logical time. Preview can limit catch-up work per UI iteration while retaining outstanding time. Offline rendering evaluates every required tick. GI warm-up, encoder backpressure, a second viewport and retrying the same sample consume the same effect state. An uncertain GPU submission follows the renderer's failure path. A cue or burst cannot be driven by a draw callback. [Runtime step and submission](../ZenApp/RuntimeWindow.cpp) · [Existing scene clock](../ZenCore/Include/Runtime/SceneClock.h)

**Publication and teardown.** `SceneRendering::PrepareScene` prepares a candidate effect world, attachments and GPU resources alongside the pending render scene. `CommitScene` publishes them together after `PrepareForSceneReplacement` succeeds. Keep the pending and active owners separate until that point. `DiscardScene` releases pending effect resources along with the candidate, and a failed switch leaves the active scene usable. Retire submitted GPU resources before destroying their device. Shared editor Play borrows the same live scene instance. A preset-only preview owns a separate CPU instance. Standalone export runs in its own ZenApp process. An empty placement layer allocates no particle buffers and records no effect passes.

### Simulation interfaces

| Type and proposed functions | Inputs and observable result |
| --- | --- |
| `EffectTimeline::Compile(layer, shot, assets, timeline, error)`, `EvaluateParameter(placementId, parameterId, time, value)` | Resolve typed parameter tracks and build a single event stream. Use the shot's rational time representation for cue ordering, key interpolation and range starts. |
| `EffectWorld::ApplyCue(cue, time, poseSampler, error)`, `AdvanceTo(time, poseSampler, error)` | Apply start, stop and clear at exact cue times. Merge the next event and next active emitter tick in time order. Process existing-playback stops before births at that timestamp. Newly triggered emitters produce their initial bursts once. |
| `EmitterState::Step(tick, sampledControls, attachment, limits, counters)`, `ParticleState`, `EffectParticleId` | Retire, integrate and spawn within a bounded pool. Use the playback, emitter and birth ordinal as identity through slot reuse. Report admitted and skipped work separately. |
| `TrailChain::AppendSample(sourceId, tick, position)`, `Break()`, `Expire(time)` | Retain timestamped points and cumulative distance. A new generation isolates a restarted source from a still-visible tail. |
| `EffectWorld::BuildSample(time, poseSampler, sample, error)`, `EffectCheckpoint` | Produce fractional particle poses, appearance and live ribbon geometry without modifying committed state. Save and restore the committed pool, event stream position and tick state as one checkpoint. |

## 4. Rendering the effects

### Geometry, materials and lighting

| Effect | Geometry and shading | Details required for acceptance |
| --- | --- | --- |
| Sparks and embers | Expand six vertices per visible instance using vertex/instance IDs. Form a camera-facing quad or align its long axis with view-projected velocity. Use additive linear emission with a soft radial or authored texture mask. | Bound stretch length. Fall back to a camera-facing basis for zero or camera-parallel velocity. A cold ember can darken and shrink with age. Scene depth hides sparks even though they write no depth. |
| Flame | Camera-facing sprite using an RGBA flipbook, high emission and per-birth phase. Offer luminous additive flame and premultiplied absorbing flame. | Sample in the rolled camera basis. Apply coverage to emission exactly once. Flame and embers can share a placement. A separately authored scene light and the movie light-intensity track can illuminate nearby surfaces. Emissive cards do not implicitly spawn lights or enter the GI voxelizer. |
| Smoke and dust | Draw growing, rotating cards with premultiplied alpha, optional flipbook, drag and upward drift. Choose unlit color or a simple lit-smoke material. | Define cheap lit smoke as ambient/sky irradiance plus a bounded sum of enabled scene lights using existing attenuation and a broad scattering response evaluated at the particle position. Use the actual scene lighting for both preview and plates. This approximation has no volumetric self-shadowing. Soft depth fades prevent a hard line where cards touch opaque geometry. |
| Ribbons | Keep chronological `TrailPoint` records with position, time, chain ID and cumulative length. Expand each adjacent pair into a segment, sharing adjacent tangents at joints. Support a bound node and per-particle trail sources. | Sample on a fixed tick interval, expire old points, skip zero-length segments, and cap points/chain. Use a camera-facing side vector from tangent × view direction, with a deterministic fallback for end-on segments. Clamp miters, bevel sharp reversals, and split on teleport, missing source, loop restart or reused particle slot. Distance UVs keep a texture from swimming as the tail expires. |

Atlas color is sampled through an sRGB view and decoded once. Alpha, density and vector/noise maps are linear. The standalone 2D loader currently chooses sRGB for ordinary images. Add a color/data role to its request and cache key. Use top-left row-major atlas indices, clamp within a cell's padded sampling region, and define how mip chains avoid bleeding between adjacent cells. Blend neighboring frames in linear premultiplied space, including at a wrap or clamp boundary. State the input texture alpha convention in the asset and normalize it exactly once. [Texture loader and supported formats](../ZenCore/Source/Graphics/RenderCore/V2/TextureManager.cpp)

### Frame graph and color domains

```mermaid
flowchart LR
  Time[Scene time and attachments] --> Sim[Fixed tick effect simulation]
  Sim --> Sample[Immutable current and previous samples]
  Sample --> Draw[View culling and mixed transparency order]
  Opaque[Opaque scene color and depth] --> Draw
  Draw --> Beauty[Scene composition]
  Beauty --> Display[Tone map and display transform]
  Display --> Preview[Viewport or MP4]
  Beauty --> Plates[Linear beauty and auxiliary passes]
  Sample --> Isolated[Isolated FX and holdouts]
  Isolated --> Plates
  Plates --> EXR[Typed readback and EXR sequence]
```

**Entry point.** Add an optional `EffectViewInput` to the per-view composition inputs shared by PBR and GI. It carries borrowed draw data, output-time history, working-domain policy and optional plate requests. In `RendererServer`, pass it through `DeferredLightingRenderer::BuildRenderGraph` for PBR and into `BuildCompositionGraph` directly for voxel GI. Forward it from composition to `BuildForwardGraph` in both cases. Keep renderer services independent of editor state. Existing calls with empty inputs retain their existing result. Activate the HDR-capable forward composition path for an effects shot or film output even when scene meshes are opaque. Select the working domain for the **whole shot**. A burst dying out must never switch the shot's tone mapping.

| Composition policy | Contract |
| --- | --- |
| **Existing engine look** | Preserve the engine's current presentation. Use `forward_hdr` for ordinary scenes. When unlit BLEND materials trigger `ForwardOpaqueDisplay`, mixed translucent runs use `forward_display_linear`. Convert effect radiance to that branch's display-linear domain before premultiplication/blending and apply the existing final transfer once. Expose this choice for existing content where material matching matters. |
| **Film linear** | Use one scene-linear Rec.709-primary, D65 working buffer for opaque, sky, forward meshes and effects. Add an explicit shader mode to deferred, unlit and forward paths. Interpret decoded unlit base color as scene-linear radiance and preserve HDR emission. Bypass the existing inverse-tone encoding of unlit colors and the display-referred transparency branch. Tone-map only for the viewport or MP4 derived from the shot. Write EXR from the linear buffer before this transform. Select this policy for film plates and show its preview when the director selects that output. |

Both policies use the existing opaque refraction snapshot for transmissive materials. This permits glass to refract the opaque scene. Smoke behind refractive glass can be depth-ordered but will not appear refracted in that snapshot. Display this limitation for such a plate or deliver the engine's full beauty reference for the approved look. A general refractive recomposition over arbitrary footage needs additional transport data. A flat RGBA plate cannot supply that information. [Forward composition stages](../ZenCore/Source/Graphics/RenderCore/V2/DeferredLightingRenderer.cpp) · [Deferred output domains](../Data/Shaders/SceneRenderer/deferred_lighting.glsl) · [Final transform](../Data/Shaders/SceneRenderer/forward_tonemap.frag)

### Depth, transparency and draw ordering

1. **Finish opaque visibility.** Preserve the receiver pass's masked opaque core for eligible split BLEND materials and the opaque forward pass that populates `view.depth`. After opaque and MASK coverage is established, capture a sampleable R32F opaque-depth snapshot before ordered transparency. A compute or fullscreen pass avoids a transfer-source requirement on `view.depth`. For split BLEND include only the residual transparent fringe in the mixed list, retaining its shader discard and LESS depth test. Ordinary BLEND uses its existing LESS_OR_EQUAL path. Effects never sample a texture while binding that same image as a writable depth attachment. [Scene target allocation](../ZenCore/Source/Graphics/RenderCore/V2/ScenePresentation.cpp) · [Depth reconstruction example](../Data/Shaders/SceneRenderer/debug_view.glsl)
2. **Build a current-view translucent list.** Introduce `TranslucentItem` with depth, stable tie ID, kind and draw index. For mixed views, combine mesh triangle/submesh entries from `ForwardDrawCache::Prepare`, sprite centers, and ribbon segment midpoints. Recompute comparable depths under the actual view transform. The mesh-only cache can retain an old order across translation or tiny rotations, and its cached keys are unsuitable for merging with freshly evaluated effect depths. Sort stably back to front, preserving existing mesh ties and deterministic effect ID/birth/segment order. Depth-centroid sorting approximates intersections of long strips and interpenetrating geometry. Bound ribbon segment length and show this limitation in reference scenes.
3. **Emit compatible adjacent runs.** Keep existing mesh material, depth-write, texture and shading state. Issue instanced effect draws with the corresponding atlas and blend PSO for adjacent compatible items. A closer smoke layer must attenuate a farther additive spark. The existing single GPU mesh indirect run cannot interleave them. First implement the mixed CPU path. Retain the mesh-only fast path when no effects intersect the translucent list. If sorting/upload fails in an export, report the affected frame instead of dropping items. [Mesh ordering and batching](../ZenCore/Source/Graphics/RenderCore/V2/ForwardDrawCache.cpp) · [Existing indirect path](../ZenCore/Include/Graphics/RenderCore/V2/Renderer/ForwardGPUDraws.h)
4. **Blend with explicit coverage.** Particle depth test on, depth writes off. For premultiplied-over use source color factor ONE, destination ONE_MINUS_SRC_ALPHA with the corresponding alpha equation. For pure additive use ONE/ONE for RGB and preserve destination alpha. Keep the existing straight-alpha mesh pipeline and shader output paired. The new premultiplied and additive pipelines are dedicated effect variants. For a soft particle compute positive axial distances in the same view coordinates, then multiply coverage and associated emission by `clamp((opaqueZ - fxZ) / fadeDistance, 0, 1)`. Clear-depth sky has full visibility. Handle orthographic, perspective and infinite-far views. A hard depth test still rejects geometry behind an opaque surface.
5. **Bound GPU work.** Build immutable per-view `SpriteDrawData` and `RibbonSegmentData` SSBOs. Use `FrameBufferRing::Update` before consuming passes, declare all graph reads and retain snapshots until recording has consumed them. Derive each playback's broad-phase bounds from its live particles and retained trail points, including detached world-space geometry after the parent leaves the view. Inflate for stretch, scale and trail joins, then cull individual sprites or segments. Culling only reduces rendering work. Moving off-screen and back must yield the same effect. Defer GPU sorting, reduced-resolution smoke and indirect submission until mixed-order correctness and measured overdraw justify them. [Render graph draw API](../ZenCore/Include/Graphics/RenderCore/V2/RenderGraph/RDGPassCompiler.h) · [Previous translucency findings](TransparencyOptimizationProgress20261108.md)

### Rendering implementation surface

| Proposed interface or file | Responsibilities |
| --- | --- |
| `EffectDrawList`, `EffectRenderTargets`, `TranslucentItem`, `TranslucentRun` | View-local products. Include transform/projection, extent, working domain, opaque depth, current target, requested AOVs and stable sort ties. Keep consumer lifetimes in the current frame. |
| `BuildSpriteDraws(...)`, `BuildRibbonSegments(...)`, `BuildMixedTranslucentRuns(...)` | CPU geometry preparation and sorting. Share existing forward depth key encoding and batching utilities where they preserve mesh behavior. Expose a read-only view of prepared mesh items. |
| `AddOpaqueDepthSnapshot(...)`, `EffectRenderer::BuildDrawRun(...)`, `AddEffectPlatePasses(...)` | Render graph declarations. Pass explicit view resources so editor pick/overlay passes and the swapchain cannot become the export source. Use separate data passes when hardware cannot blend multiple attachments independently. |
| `Data/Shaders/Effects` and `ShaderProgram.cpp` | Register instanced sprite/ribbon vertex variants, a shared linear atlas/material include, and beauty/data fragment variants. Assert CPU/GPU layout sizes and validate shader resource bindings with the repository's reflection suite. |

## 5. ZenEditor, interactive ZenApp and Director mode

**Editor workflow.** Add an **Effects** panel with a preset list, emitter list, property inspector, preview and **Place in Scene**. Presets open in a model-owned document with dirty state, Save As and undoable edits. The preview can loop, pause, restart with the same seed or explicitly choose a new one. Show age curves, atlas frame, active particle/segment count and dropped births. Include an initial spark burst, smoke puff, flame/ember campfire and tool trail as editable example assets. Simple property controls and curve keys are sufficient to author each of them.

**Placement.** Place at the selected node or in world space. Let the director move the origin, override an emitter's local/world behavior before restart, change the instance seed and preview overrides. Draw placement axes, cone extent and trail guides only in the editor overlay. Use the hierarchy to rebind an orphan. A saved layer restores both placements of a duplicated model independently, including their stable IDs and relative asset references.

**Timeline.** Extend the proposed shot timeline with placement lanes. **Trigger** adds a burst/start cue at the playhead, **Stop** closes emission, and an exposed scalar or color can acquire keys through the same playhead/record-take interaction as light intensity. Give each property a sampling rule. Speed and lifetime affect new births, spawn rate affects subsequent emission ticks, and an instance-level opacity or emission multiplier can affect all live particles on the current display sample. Use the preset default then its placement override before the first shot key. Apply the first key at its frame and hold the last afterward. Support stepped and linear segments, interpolating scalars numerically and RGB in linear light. Recorded discrete changes use stepped keys. Show the sampling and interpolation rules in the inspector. Scrubbing restores cached state, while editing invalidates the affected intervals as specified in section 3. Preserve the editor's previous interactive effect state on leaving shot preview or discarding a take. Keep the camera, light and effect tracks on the same sample time.

**Normal playback.** Add optional `effectLayer` to `RuntimeLaunchSettings`. Check paths, identities, limits and emission data before expensive scene preparation. In ordinary ZenApp, autoplay placements use the scene clock, paused Play holds all effects, and resuming continues the same playbacks. Live editor Play already shares its scene/device. The isolated director movie worker loads its own frozen layer and shot. Standalone rendering uses the same simulator and renderer as the editor, including RHI inline/threaded modes.

**Job inputs.** Extend `StageMovieInputs` from the movie plan to collect the placement document, every preset, atlas and auxiliary texture as well as the scene/animation generations. Copy mutable inputs into the job's staging area, resolve portable references there, and verify the content identities. A preset or source scene edited while a job is running affects the next job. The final job manifest records simulation revision, seeds, working domain, output sample rate, extent and enabled channels. A missing attachment or atlas names the placement and dependency in the error.

| Editor-facing APIs | Owner |
| --- | --- |
| `EffectDocument::New/Open/SaveAs`, `SetEmitter`, `SetCurve`, `SetRenderer`, `ExposeParameter` | ZenEditorModel owns validated values, transactions, dirty state and persisted IDs. |
| `EditorController::PlaceEffect`, `RebindEffect`, `SetEffectOverride`, `RestartEffectPreview`, `SetEffectPreviewTime` | ZenEditorServices resolves scene/asset dependencies and updates scene and preview between frames. Fast parameter edits retain unrelated playbacks. Structural changes reprepare affected resources transactionally. |
| `ShotDocument::AddEffectCue`, `MoveEffectCue`, `RemoveEffectCue`, `SetEffectParameterKey`, `RecordEffectValue` | Store persistent target IDs and typed values. Reject missing parameters and overlapping edits with ambiguous ownership. Moving or deleting a trigger updates or diagnoses stops tied to its cue ID. |
| `CreateEffectsPanel()`, `DrawEffectTrack(...)`, `DrawEffectPlacementGuides(...)` | ImGui and editor-render layers. Reuse panel registration, hit testing, undo/edit transactions and native file selection as available. Add the effect document/layer file filters to the same save-dialog work described in the movie plan. [Editor target boundaries](../ZenEditor/CMakeLists.txt) |

## 6. Compositing and OpenEXR

The editor's **Export** dialog offers **Review movie** and **EXR sequence**. For EXR, choose full beauty or selected effect placements, required channels, destination version directory and frame range. A range export preserves absolute shot timing and cue history from before the range. Show the film-linear preview with optional checkerboard, matte, depth and motion inspection. The PPM path, SDR encoder input and existing GI diagnostics have different pixel contracts. A film plate gets its own frame graph outputs.

### Image and channel contracts

| Channel or mode | Format and meaning |
| --- | --- |
| Beauty `R G B A` | HALF channels, scene-linear RGB with Rec.709 primaries and D65 white. Store associated RGB and an opacity alpha in [0,1]. Sky visible in a full beauty fills the background with alpha 1. Keep radiance over 1.0. Use the same film-linear composition for export and its preview display transform. |
| Isolated FX `R G B A` | Selected instances over transparent black. Use all scene geometry as the default holdout set and reuse scene lighting for lit smoke. Other unselected FX are omitted from the isolated render. The same declared holdout set drives `holdout.A`. Sorted non-selected transparent scene geometry may attenuate the isolated FX by its scalar coverage. A nearer opaque holdout removes the covered effect entirely. Sky can light the effect while remaining absent from the plate color. |
| `emission.R/G/B` (optional) | HALF, the visible additive contribution after occlusion and attenuation by nearer layers. It is **included** in RGBA beauty and identified as a diagnostic/separation layer. Preserves a usable emission channel for tools that discard RGB at zero alpha. |
| `Z` | FLOAT, positive camera-space axial depth of the nearest qualifying visible contributor. Record units as normalized renderer-world units and write the scene-to-source scale. Empty pixels use positive infinity. For both depth and motion, require footprint coverage of at least 1/255 after the depth fade. Purely additive emitters use footprint coverage before their output alpha is set to zero. |
| `motion.X/Y`, `motion.valid` | FLOAT XY displacement **from current pixel center to its previous output-time position**, in output pixels, +X right and +Y down. Validity is 0 or 1. Select the nearest visible qualifying contributor, using pre-blend footprint coverage for purely additive geometry. This is a single representative vector at mixed-transparency pixels. |
| `holdout.A` (optional) | HALF, visible coverage of the selected scene holdout set against transparent black, independent of FX beauty alpha. Label the set in sequence metadata. This lets a compositor distinguish foreground geometry coverage from smoke opacity. |

For an over layer use `C = Cs + (1 − As) × Cd` and `A = As + (1 − As) × Ad`. A purely additive spark has associated emitted RGB and output alpha zero. Nearer smoke attenuates that emission. Rendering into an isolated plate can use an additional accumulation target that writes FX color/coverage on selected items and multiplies accumulated FX color/coverage by transmittance on foreground holdouts. Render a dedicated ordered pass where independent blending or attachment count makes a combined pass unsuitable. Binary opaque/MASK holdouts use the same geometry, alpha cutoff and depth conventions as beauty. For translucent glass with colored transmission or refraction, separate FX RGBA cannot reproduce the interaction over a different background. Deliver the full beauty for that interaction and identify the approximation in isolated-mode metadata. [OpenEXR alpha convention](https://openexr.com/en/latest/TechnicalIntroduction.html#premultiplied-vs-un-premultiplied-color-channels)

**Motion pass.** Capture previous output-time camera matrices, parent transforms, deformed vertex positions and particle/ribbon samples independently of GI history. For a sprite, project corresponding corners with their respective camera bases, size and orientation. For a ribbon, match chain and point generations. For full-scene beauty, support static, rigid, skinned/morphed and forward-transparent geometry on both PBR and GI. Evaluate previous deformation or retain a bounded previous-output snapshot. For the first frame, a cut, a birth, a broken ribbon or an invalid projection, write zero vector and invalid coverage. On a range export sample the preceding shot frame when available. A failed capture cannot advance output history. Do not reuse the hybrid receiver buffer as a finished motion pass. It contains previous-minus-current NDC for a subset of scene geometry. [Existing receiver motion](../Data/Shaders/SceneRenderer/offscreen_surface.glsl)

For nearest-contributor data use a separate depth-tested attribute pass when needed. Apply the same coverage/soft-depth test, per-pixel ordering and holdouts. A fully hidden candidate cannot claim the pixel. Clear Z/motion/valid explicitly. In isolated mode choose from visible selected FX, using scene holdouts as occluders. In beauty mode choose from contributors to the full beauty. Document absent sky correspondence as invalid for the first version. Keep data channels linear and unfiltered through tone mapping or video conversion.

### Typed readback, file format and atomic publication

| Proposed API | Owner and behavior |
| --- | --- |
| `PlateRequest`, `PlateChannelLayout`, `PlateFrame` | The request describes output mode, selected placement IDs and channels. The layout describes pixel types, dimensions, row strides, offsets and semantic units. A CPU-owned frame binds all planes to one shot frame index. |
| `BuildFilmOutputs(graph, view, fxDraws, request, FilmOutputs&, error)` | In RenderCore. Allocate transient RGBA16F and requested auxiliary attachments on demand. Capture inside the graph while linear resources exist. Bind them to pack/copy passes or explicitly extract them with lifetime ownership. A later graph cannot sample a dangling transient texture. |
| `QueuePlateReadback(graph, outputs, slot, error)`, `PollPlateReadback(slot, frame, error)` | Generalize the movie plan's ring/retirement checks to typed planes. Reuse copy and packing logic. A single frame receipt covers all plane writes, or aggregate every producer receipt. Check native submission success and GPU serial completion before mapping. Treat pending, failed and ready distinctly. |
| `ExrSequenceWriter::Open(request, metadata, error)`, `WriteFrame(PlateFrame&&, error)`, `Finish(error)`, `Cancel()` | ZenApp-only media code. Write scanline ZIP OpenEXR using named HALF/FLOAT channels and the core C API's status results. Keep CPU buffers bounded and return them to the producer. Verify each file closes successfully and propagate I/O errors. |
| `SequencePublication::Begin(destination, error)`, `Publish(error)`, `Discard()` | Reserve an unused destination version and a private sibling staging directory on the same volume. Write numbered frames and a manifest there. Verify names, count, headers, channel layouts and completed output before one directory rename. Existing sequences survive failures. |

Headers use full-frame display/data windows with a top-left origin, square pixels, `chromaticities`, rational `framesPerSecond`, and frame index. Record color domain, alpha convention, depth units, motion direction/threshold, selected placements and identity hashes in the manifest. Preserve HDR values up to the chosen HALF range and report out-of-range/nonfinite color before conversion. Positive infinity is deliberate for uncovered Z. The writer works independently of FFmpeg and converts neither RGB primaries nor range for video. Use the official core API to define channels, commit the header, encode scanline chunks, check results and finalize the file. [OpenEXR C API](https://openexr.com/en/latest/OpenEXRCoreAPI.html) · [Standard attributes](https://openexr.com/en/latest/StandardAttributes.html)

Offer CLI equivalents in ZenApp. With a shot supplied, choose exactly one output product per job for initial delivery. A review movie uses the existing proposed `--movie-output`. A sequence uses `--plate-output=<new-directory>`, `--plate-kind=beauty|effects`, optional repeatable `--plate-placement=<id>`, `--plate-channels=rgba,z,motion,emission,holdout` and optional `--plate-range=<first>..<last>`. Range endpoints are inclusive zero-based shot frames. Reject reversed or out-of-shot endpoints. Use absolute shot frame numbers in filenames. Default to RGBA, and define an empty effects selection as all placements. An FX-only range still advances/replays prior cues and initializes scene history before its first written frame.

```text
build/x64-windows-msvc-release/bin/ZenApp.exe --setup=C:/shoot/scene.zenrender --movie-shot=C:/shoot/grinder.zenshot --plate-output=C:/shoot/plates/take-03 --plate-kind=effects --plate-placement=left-grinder --plate-channels=rgba,z,motion
```

At 3840×2160 a single RGBA16F frame is 63.28 MiB before auxiliary channels, GPU staging, writer scratch or compression. Calculate the layout using checked 64-bit arithmetic. Limit by bytes as well as frame count. If a device cannot fit a single storage-buffer binding, pack in row tiles with explicit offsets or report the maximum supported request. Keep frame order when tiles finish asynchronously. Cancellation wakes the writer, stops new GPU work, retires submitted slots and removes only job-owned incomplete files. A crash leaves an identifiable staging version. The successful-publication boundary is the directory rename. [Resource retirement](../ZenCore/Include/Graphics/RenderCore/V2/ResourceRetirement.h)

## 7. Source changes and dependency order

| Target | Work |
| --- | --- |
| ZenCore CPU | Add `Effects/EffectAsset`, `EffectLayer`, `EffectTimeline`, `EffectWorld` and `EffectPoseSampler` headers/sources, plus versioned I/O. Extend launch settings and the runtime scene assembly/node provenance map. Share scene identity, atomic writers, time conversion and animation sampling with existing owners. |
| ZenCore RenderCore and shaders | Add `EffectRenderer`, mixed translucent queue construction, film outputs and typed readback. Integrate in `SceneRendering`, `RendererServer`, `DeferredLightingRenderer`, `TextureManager` and shader registration. Register sources and shader compiles under the existing build rules. Add only the needed sources to `ZenRenderCoreTestSources`. [Core build](../ZenCore/CMakeLists.txt) |
| ZenApp and ZenAppRuntime | Connect interactive scene clock and movie worker. Add plate output options and the EXR writer. Discover or pin OpenEXR using the repository dependency conventions, link OpenEXRCore privately to the exporting target, and expose available output capabilities to the editor. An editor-only build can author presets without media libraries. [Application build](../ZenApp/CMakeLists.txt) · [External dependencies](../External/CMakeLists.txt) |
| ZenEditor | Model owns documents, live edits and undo. Rendering owns the preview and guides. Services own scene/preset transactions, bindings and worker staging. ImGui owns the Effects panel and Director lanes. Keep the worker build optional as in the movie plan. |
| Content and tests | Add four small authored example presets, a licensed or project-owned padded RGBA atlas for the examples, and compact reference fixtures checked into the existing test/content locations. Use the existing [integration target layout](../tests/integration/CMakeLists.txt). A binary package-schema bump and RHI API expansion are unnecessary for the sidecar design. |

## 8. Implementation milestones

| Order | Implement | Acceptance gate |
| --- | --- | --- |
| **1. CPU effect runtime** | Schemas and loader, placement identity, fixed-tick timeline, stable RNG, pool/capacity, curves, bursts, rates and reset/replay. | A CPU fixture matches IDs, births, positions and ages at a common absolute time across sequential play, cold seek, checkpoint seek and repeated draws. Exercise frame 0, a fractional start, exact stop and exhausted capacity. |
| **2. Attached spark burst in standalone ZenApp** | Package/assembly node bindings, read-only animated pose sampling, scene transaction integration, CPU upload, instanced additive draw and opaque visibility. | Use an animated grinder with two identically named joints in two assembly instances. Burst from the chosen joint on frame 48. The moving tool leaves world-space sparks behind. Test both RHI modes, a missing binding and a failed scene replacement. |
| **3. Smoke, flame and mixed transparency** | Flipbook import/metadata, color/data roles, alpha blending, soft depth, approximate smoke lighting, mixed mesh/effect sort and working-domain selection. Create the campfire asset with flame, smoke and embers. | Verify atlas orientation, edges and frame order, held camera roll, smoke/wall intersections, bright emission, and smoke attenuating a farther spark. Put cards both in front of and behind a BLEND mesh. Verify the documented refraction limitation and existing no-FX reference scenes. |
| **4. Ribbons and reusable editor authoring** | Trail chains, joints/UVs, expiry and breaks. Add Effects panel, presets, preview, stable placements, parameter overrides, save/reopen and undo. The editor document work can start after milestone 1. | Two placed campfires replay independently. A rotating tool makes a continuous trail with no bridge across a teleport. Restart, change seed, undo, save/reopen and explicitly rebind a changed model. |
| **5. Director and MP4 integration** | Wire trigger, stop and parameter tracks to the movie plan and stage every dependency. Share sample time with imported animation, light keys and camera moves. | Match particle IDs, positions, atlas frames and trail points at frame 60 in editor playback, backwards scrub and standalone export. Repeat with an encoder stall, renderer warm-up and a late-start range. Confirm a change made during export appears in the next job. |
| **6. Film-linear beauty and isolated EXR** | Finish the film composition shader variants, transparent-background accumulation, opaque/translucent holdout policies, bounded typed readback and versioned sequence publication. Film-domain shader work can start alongside milestone 3. | Compare a black/white/checkerboard recomposition against renderer references on the supported over/additive cases. Retain emission above 1 and emission at alpha 0. Test effects behind opaque/masked and partially transparent foregrounds. Reopen the entire sequence and inspect channel types, frame counts, timing and primaries. |
| **7. Depth, motion and delivery hardening** | Add the nearest-contributor data pass, prior output-sample retention for all required geometry, optional emission/holdout layers, resource counters and failure tests. | A moving sprite, ribbon, skinned mesh and stationary object under a pan give expected pixel displacements. A cut and new spawn give invalid vectors. Known planar depths recover the expected axial distances. Cancel or fill the destination volume mid-export and verify prior deliverables survive. |

### Verification and performance

- **CPU invariants.** Test rate accumulation and stable overflow with a fixed seed. Compare 24, 60 and fractional movie rates at the same rational time. Include a short-lived particle that expires between ticks, repeated seeks to time zero, two simultaneous burst cues and a stop between ticks. Verify per-sample rendering is idempotent. Cross-machine GPU pixel identity is outside this reproducibility contract.
- **Rendering regressions.** Extend the [forward blend pixel fixture](../tests/integration/CommonTest/ForwardBlendFixture.inl) with one asymmetric scene for mixed order, linear vs display composition and opaque occlusion. Place a spark behind the opaque core, translucent fringe and a hole of the same cutout so all three coverage cases can be read in one image. Exercise MSVC inline/threaded submission, an empty placement layer, debug views and readback failure. Reflect shader buffer layouts in [shader reflection tests](../tests/integration/CommonTest/ShaderReflectionTests.cpp). Exercise late GPU completion and rejected submissions in [existing RHI threading coverage](../tests/integration/RenderCoreTest/RHIThreadingTests.inl).
- **Editor and staging.** Extend [editor rendering](../tests/integration/ZenEditor/EditorRenderingTests.cpp) and [assembly tests](../tests/integration/CommonTest/SceneAssemblyTests.cpp). Replace an atlas or recook an assembly while a pinned export runs. The new preview can see the new generation and the running job must keep the old one. Save/reopen from a different working directory. Verify selection outlines and placement guides never enter either output product.
- **Artist acceptance.** A camera pass through a campfire, a grinder contact burst coordinated with a keyed light, a smoke puff crossing a wall edge, and a fast trail with a teleport each exercise a different failure. Review the footage as well as particle/motion values. Inspect FX-only EXR on black, white and a textured plate. A flat isolated layer on the original opaque background must reproduce the full beauty for the defined nonrefractive test setup.
- **Capacity and profiling.** Track live/peak particles, ribbon points, visible items, uploaded bytes, mixed draw runs, CPU simulation/sort time, GPU effect/composition time and readback/writer backlog. Start with configurable bounded pools and measure a sparse burst, several overlapping fires and a smoke-heavy full-screen case. Particle count alone cannot predict alpha overdraw. Compare an effects-off baseline and the identical effects-on camera path. Profile the in-place release ZenApp at 3840×2160 with explicit `--setup` and [the existing Nsight helper](../tools/profile_hybrid_gi.py). Retain binary/input hashes, arguments, actual render/framebuffer extents, fullscreen, backend, RHI and async mode. Record offscreen EXR throughput separately with its actual render extent and absent framebuffer. Choose production budgets and any later GPU simulation or low-resolution translucency work from these measurements.

The first end-to-end review is milestone 2. Seeing the same sparks leave the same moving tool on the same frame validates the asset, attachment, clock, simulation and rendering contracts before the team builds the richer editor and compositing tools.
