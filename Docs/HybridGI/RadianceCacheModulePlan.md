# World radiance cache module and Phase 6 refinement

**Status** — M0–M6 implemented. Review corrections are in the working tree. Native image qualification remains open. The [review record](#post-m6-review) supersedes the earlier handoff and timings for acceptance purposes.

**Goal** — Give the world cache one owner for storage, update, resolve and history. Preserve Phase 6 lighting and the work it avoids. Then test how both cached signals respond to changes in lighting, visibility and view direction before relying on them in ReSTIR.

| Order | Deliverable | Exit decision |
| --- | --- | --- |
| M0 | Map the live frame, configuration, shader variants and tests | Every read, write, history transition and oracle has an owner |
| M1 | Extract lighting policy and make frame changes transactional | Declining a recording leaves the committed cache usable |
| M2 | Move storage, bindings and RDG passes into RenderCore's cache module | Existing shaders work unchanged in all four execution modes |
| M3 | Isolate GLSL queries and HashGrid shaders | Clean build, reflection, CAS and native atomic execution agree |
| M4 | Integrate configuration, warmup and reporting | A single decision controls all paths, including disabled and failed preparation |
| M5 | Prove extraction parity | Native 1080p and suite gates first, then a bounded check of preserved performance |
| M6 | Investigate freshness, feedback and directional error | Each proposed change has causal evidence and independent validation |
| Phase 7 | Verify ReSTIR and design selective geometry invalidation | Joint estimator and invalidation decisions documented in the GI roadmap |

Use the [Phase 6 follow-up and Phase 7 entry criteria](GIFrameArchitecture.md#104-sharc-outgoing-radiance-cache-upgrade--4k-bistro-performance-proof-2026-12-25-follow-up) and the **last** Phase 6 handoff in [GIVerificationRoadmap.md](GIVerificationRoadmap.md). Earlier descriptions of a 262,144-slot incident-only cache and a rejected outgoing experiment predate the retained implementation. The working tree and the tests are authoritative for code paths. Record any discrepancy before changing behavior.

## 1. Scope and design decisions

- Compile the cache sources into [ZenRender::RenderCore](../../ZenRender/CMake/ZenRenderSceneRenderer.cmake). This target already owns `GIRenderer`, `HybridReceivers::Bind`, `SceneRayQuery` and shader registration. A separate static library would depend back on this target. Keep implementation headers private where possible.
- Use one concrete `RadianceCache` per view with two modes, `None` and `HashGrid`. `None` records no cache passes and allocates no cache buffers. Keep one inline GLSL query contract. Introduce a backend interface only when a second implementation demonstrates the shared operations.
- Keep the Phase 6 dual-signal table, sampling, material and lobe tests, ray limits, update scheduling, reset rules, storage formats and denoiser inputs unchanged through M5. No new GI pass, always-on counter, extra history, quality knob or allocation in the steady state.
- Reuse recorded diffuse hits. Reuse specular hits for receivers without a diffuse ray when specular tracing ran. Preserve the original ray sequence and guide index. The measured 0.731 ms was the entire update pass. The isolated savings from reusing hits remain unmeasured.
- Defer neural inference, probe clipmaps, directional encoding, variable table budgets and selective bounds invalidation. Deferred inference needs a query queue, throughput, output destinations and a scheduling contract before lighting consumers run. Do not add a placeholder hook.
- Preserve `diffuseCache` as the only serialized request. Map `--gi-cache-backend=none|hash-grid` onto it in M4. Keep shader specialization, effective activation and history validity distinct as specified below.

### Local reference checks

Read the relevant functions under the local checkouts and record the revisions used. Use their algorithms to check the corresponding ZenEngine contract.

| Local source | Question to answer |
| --- | --- |
| `E:/Dev/RTXGI/Samples/IndirectDiffuse/Shaders/SharcIndirectDiffuse.hlsli`, `CanQuerySharc` and the query/update loops | Which segment launched the ray, which surfaces pass through, what work stops at an accepted hit, and how is throughput carried on a miss? Check ZenEngine's separate emission convention. |
| `E:/Dev/RTXGI/Libraries/Sharc/include/SharcCommon.h`, `SharcGetCachedRadianceFromHash` and `SharcResolveEntry` | How do confidence, responsive lighting, stale entries, resampling and optional directionality affect validity? Verify both Zen signals separately. |
| `E:/Dev/UE5/Engine/Shaders/Private/Lumen/LumenWorldCacheSampling.ush`, `LumenWorldCacheUpdate.usf` and `LumenHardwareRayTracingCommon.ush` | Check packed cell identity, lighting versus indirect lighting, exposure, π conversion, filtering, collision handling and eviction. |
| `E:/Dev/UE5/Engine/Source/Runtime/Renderer/Private/Lumen/LumenWorldCache.cpp` | Check per-view resources, graph-visible accesses and tracing/update permutations against Zen's own frame order. |
| `E:/Dev/RTXGI/Samples/IndirectDiffuse/Pathtracer.cpp`, `QueryAndTrain` and `Resolve` | Revisit only if a deferred backend is proposed. Its output composition would require a separate frame design. |

## 2. M0 — Verify the frame before moving code

Begin with [HybridGIRenderer.cpp](../../ZenRender/Source/Features/GI/HybridGIRenderer.cpp), [PerPixelGIFeature.cpp](../../ZenRender/Source/Features/GI/PerPixelGIFeature.cpp), [PerPixelGI.cpp](../../ZenRender/Source/Features/GI/PerPixelGI.cpp) and [PerPixelLighting.cpp](../../ZenRender/Source/Features/GI/PerPixelLighting.cpp). Follow one submitted frame, its next frame, a declined precache and a disabled frame. Inspect the existing graph dependencies before diving into the update shader.

### Frame order and resource dependencies

```mermaid
flowchart TD
    V["Prepare view, validate settings and resources"] --> S["Receiver data, lights, guides, environment and sampling phase"]
    S -->|"reset required"| C["Clear both buffers"]
    S -->|"warm"| H
    S --> T["Diffuse trace and optional specular trace"]
    C --> H["Prior resolved cache or cleared table"]
    T --> Q["Diffuse / temporal ReSTIR and inline or queued specular shade"]
    T --> U["Sparse update from recorded hits"]
    H --> Q
    H --> U
    U --> R["Resolve samples, clear staging, publish next table"]
    Q -->|"all cache readers finish"| R
    Q --> O["Spatial reuse if enabled, reconstruction, REBLUR, lighting and TAA"]
    R --> N["Next submitted frame"]
```

The diagram shows data dependencies. Preserve actual pass declaration order during extraction. A valid warm table flows directly to readers without a reset. With cache disabled, remove the cache branch and keep normal tracing and shading. The graph may overlap independent work. Do not add a dependency from resolve to current-frame denoising.

| Resource | Producer and contents | Consumers and required ordering |
| --- | --- | --- |
| Receiver grid, scene, guides, source lights, TLAS, textures | Existing scene and per-pixel preparation | Share the same frame inputs across trace, shade and update. Preserve environment-source setup and light-list reuse. |
| `receiverHits` and optional `specularHits` | Current trace passes, full sampled grid, `rgba32ui` | Shade and update read the same graph handles. Keep hit identity, validity sentinels, first distance and layer semantics. |
| `DiffuseCache` | Prior resolve or full transfer clear | All query variants and update read the same version. Resolve modifies it only after the last reader, including the final queued specular strip. |
| `DiffuseUpdates` | Prior resolve clears consumed slots. Reset clears the entire allocation. Update reserves tags and atomically accumulates counts and sums. | Resolve reads accumulated values and writes cleared staging. Preserve read-after-write and write-after-write visibility, including next-frame reuse. |
| Output signals and reservoirs | Per-pixel shading and temporal selection | Local residual, hit distance, validity and trial count reach their current consumers. Spatial winners stay out of temporal feedback. |

Use the same RDG identity for each buffer throughout the frame. Preserve contents on warm imports. Undefined contents are legal only where a complete initialization dominates every read. Explicitly declare the actual read/write uses of both buffers. Import flags alone do not establish barriers. Verify transfer-to-compute, shader read-before-write, outstanding readers across submissions, queue ownership and graph retention of next-frame writes. Leave dependency analysis, transitions and retirement to RDG, RenderDevice and RHI.

### Ownership after extraction

| Owner | Responsibility |
| --- | --- |
| `HybridGIRenderer` and `PerPixelGIFeature` | View history, scene and revision changes, settings, camera cuts, feature preparation and pass ordering. Supply one coherent view snapshot. |
| `PerPixelGI` and `PerPixelLighting` | Receiver resources, source list, sampling sequence, ray dispatch, material eligibility and lighting composition. Retain the lighting revision used by ReSTIR and the active light-set identity used by REBLUR even with cache off. |
| `RadianceCache` | Per-view committed and pending cache state, accepted light snapshot, reset decision, stride, allocations, bindings, cache passes and statistics. |
| HashGrid shader implementation | Cell mapping, lookup, eligibility by footprint, accumulation, resampling, confidence and eviction. |
| RenderCore registration and warmup | Register programs once per device. Resolve variants by the same rules used during recording. |
| ZenRender RDG, ZenRHI Core and Vulkan | Graph resources and queue planning, portable scheduling, then native synchronization, acceptance and retirement respectively. |

**Exit** — Record the current variant matrix, graph edges, shader ABI and test coverage using sections 3–7 as the checklist. Locate the existing per-case results and runnable 1080p fixtures. Recover missing probes in the owning playground before depending on them. Do not collect a new image baseline or start a performance campaign.

## 3. M1 — Make the cache lifetime transactional

Start in [PerPixelGI.h](../../ZenRender/Include/ZenRender/Features/GI/PerPixelGI.h) and the existing `HasCacheLightingDiscontinuity`, `PrepareDiffuseCache` and `OnRenderGraphExecuted` paths. Extract the lighting rule and cache state while storage still uses the current shaders. Keep a single render-thread owner for mutation.

### Frame state and replacement

1. Keep the last submitted cache state and a pending decision for the current recording. The committed state owns the buffer pair, compatibility key, epoch, responsiveness age, lighting revision, light-set identity and a bounded **copy** of the active lights. Never retain a span into the next frame.
2. Validate the requested mode, extent, sampled grid, device limits and both allocations before exposing bindings. Publish the effective mode only after successful preparation. A cold or cleared HashGrid is active and can collect samples even when no entry can terminate a path.
3. Reuse compatible buffers. The fixed table does not need reallocation on a resize. Separate extent-dependent receiver cleanup from full view destruction in `PerPixelGI::Prepare`. Recompute stride and record a reset for an incompatible frame. Keep the parent view's existing history invalidation rules.
4. For a disable request, record an inactive decision and keep the old pair owned until submission. For a necessary replacement, prepare a candidate and retain the old pair. Release partial allocations on failure. Never make a declined transition destroy the committed pair. Do not duplicate the 56 MiB table every frame.
5. Record any reset in the graph. A declined graph executes no clear. An explicit reset request stays pending until a successful recording consumes it. Track whether this view actually recorded a cache resolve. A successful unrelated graph cannot make this cache valid.
6. A requested HashGrid that fails preparation follows the existing Hybrid GI failure path to the minimum PBR tier with a reason. Do not continue binding partial resources or silently report a successful cache-off GI frame.

Follow [RenderFrameState.h](../../ZenRender/Include/ZenRender/Runtime/RenderFrameState.h), [RendererServer.cpp](../../ZenRender/Source/Renderer/RendererServer.cpp) and [RenderDevice.cpp](../../ZenRender/Source/Runtime/RenderDevice.cpp). Finish the pending transaction exactly once for the participating view.

| Result | Action |
| --- | --- |
| `eSubmitted` with resolve recorded | Promote the candidate or reused pair and all recorded metadata together. Retire replaced buffers through `RenderDevice::DestroyBuffer`. |
| `eSubmitted` with cache deliberately disabled | Commit `None`, invalidate cache history and retire the previous pair. Re-enabling starts cleared. |
| Submitted fallback or skipped cache work | Never publish unrecorded metadata. Preserve the parent's inactive-history behavior and require a cold start on re-entry when continuity was lost. |
| `eDeclined`, including precache | Discard candidate state and graph handles. Keep committed buffers, epoch, age and lights. Retry outstanding resets. Re-evaluate actual view compatibility on retry. |
| `eSuspended` | Publish nothing. Honor the enclosing view's teardown or resume policy. Reprepare and clear if compatibility or ownership was lost. |
| `eFailed` or `eBlocked` | Do not publish. Invalidate the affected history and follow the existing graph rebuild or device teardown path. No retry against a blocked device. |

`eSubmitted` means inline acceptance or threaded handoff. GPU completion is separate. Never recycle resources on a CPU frame index, invoke a global wait for a switch, or keep pointers to graph-local handles beyond recording. On a later submission failure follow the renderer's blocked-device path.

### Lighting and reset policy to preserve

- Full clear of **both** buffers on initial use, incompatible view or receiver grid, scene change, invalid parent history, explicit reset, changed light set or discrete lighting discontinuity. Keep world-origin, geometry/opacity, environment, camera/projection, settings and provider invalidation in their current owner. Compare scene identity before `RecordSources` changes its own source key.
- Compare active lights by ID and type, including the camera light. Preserve the current flux test using maximum absolute channel difference greater than `0.25 × max(previous peak, current peak)` when the peak exceeds `1e-6`. Also preserve the non-directional position threshold `0.5 × unitsPerMeter`, non-point direction dot threshold `0.9659258` and spotlight outer cosine delta `0.1`.
- Reset starts epoch 1 and age 0. A smooth change in lighting revision advances the 24-bit epoch, skips zero on wrap and restarts age without a full clear. Stable submissions increment age up to 32. Keep the 16-frame responsive interval, accumulation limits of 4 and 16 frames, gradual ramp over four updates per effective frame, and idle eviction at 6 stale or 32 current-epoch frames.
- Preserve the current distinction between **outgoing confidence** and **indirect availability**. A stale, unvisited slot can retain indirect values after outgoing confidence reaches zero. This is an M6 investigation.

**Exit** — Extend the existing policy and [GPU epoch tests](../../ZenTest/RenderCore/GPU/Modules/HybridGIPassListTests.inl). Cover threshold boundaries, smooth 0.05 mm motion, discrete intensity 10 → 0.01, light replacement, spot cone, epoch wrap and declined reset. Seed a known cell, decline a switch to `None`, return to the same compatible view and verify **the GPU value and confidence survive**. Repeat with a declined candidate, a submitted off/on switch, failed preparation, two independent views and teardown with work in flight. Distinguish parent invalidation on resize from cache rollback. Reuse existing failure injection where available.

## 4. M2 — Move storage and RDG recording without shader changes

Add the minimum source files under `ZenRender/Source/Features/GI/RadianceCache/` and register them in `ZenRenderSceneRenderer.cmake`. Keep the complete type in the matching `Include/ZenRender/Features/GI/RadianceCache/` path only where required. Use one view-owned instance. Move ownership out of `PerPixelGI` without keeping parallel copies of cache fields.

### Required operations

| Operation | Inputs and guarantees |
| --- | --- |
| `Prepare` | Device, requested mode, view extent and sampled grid. Return explicit status, effective mode and update stride. Validate before locking the raw lighting layout. |
| `RecordPreShade` | Graph plus current view compatibility, history validity, light revision, set identity, typed lights and world units. Compute pending state and declare a reset if needed. |
| `BindQuery` | Graph-local read binding on each consumer or the existing valid inactive placeholder. Never expose the HashGrid storage layout to the caller. |
| `RecordUpdate` and `RecordResolve` | Declare the existing two passes from typed inputs and recorded state. Only the cache owner knows the dispatch dimensions, storage sizes and resolve constants. |
| `OnRenderGraphExecuted` and teardown | Apply section 3, release graph handles, retire resources and expose submitted statistics separately from the pending decision. |

Use existing binding helpers for the common receiver and hit-lighting inputs. Split the cache binding out of `BindHitLighting` so the module can reuse common lighting declarations without calling back into its owner or duplicating them. A typed, pre-bound update pass description can be moved into `RecordUpdate`. Keep the graph handles and shader parameters visible to RDG.

### Inputs and ABI

- Bind `HybridReceivers`, `uSceneData`, `uHybridData`, `uReceiverGrid`, typed `uDirectionGuides` and `uPerPixelData`. Share the existing checked CPU types. Use references during declaration and copied values for deferred recording. Preserve the lifetime of `HybridReceivers` and the storage it borrows. Avoid opaque byte pointers.
- Include the current GBuffer and receiver albedo, TLAS, material and ray inputs, environment sampler, orientation, residual sky flag, lighting and secondary BRDF, `EnvironmentSourceLights` and the same transmission mode. Keep source visibility on the consumers that use it.
- Supply the final receiver phase and diffuse/specular trial indices after the sampling sequence is advanced. Frozen diffuse sampling still advances specular trials. Reproduce the exact guide, PDF, sampling divisor and edge block used to generate the recorded hit. Keep the specular, REBLUR and deferred-sky flags consistent with the calling pass.
- HashGrid requires valid diffuse hit records. Bind `specularHits` when produced. Otherwise bind the same valid diffuse image as today and prove the specular read is unreachable. A missing required resource is a preparation or declaration error.
- Keep `uPerPixelData` at set 1, binding 80, `std140`, 48 bytes. Preserve `residualEnvironment`, `gatherFlags`, `cacheStride` and `unitsPerMeter` at offsets 0, 4, 8, 12, then `environment` and `orientation` at 16 and 32. Copy the cache-computed stride into the existing field. Verify reflected offsets, direction guide packing, push constants and descriptor ranges. No added UBO or reserved descriptor block.
- Keep set 1 bindings 148 and 149 for `DiffuseCache` and `DiffuseUpdates`. Preserve bindings 145–147 and 150–152 for neighboring resources. Keep the existing pass tags and program IDs through M5 so tests and timing tools still identify the same work.

### Storage and update invariants

| Resource | Phase 6 layout and checks |
| --- | --- |
| Resolved table | 1,048,576 slots, 16 ways, power-of-two slot count. Separate `uint` keys, `uvec4` values and `uint` metadata. 24 MiB total. Values pack FP16 indirect RGB, reflected outgoing RGB, sample count and update count. Metadata packs a 24-bit epoch and 8-bit idle age. |
| Staging | 32 MiB for tags, counts and six FP32 sums per slot. Both buffers are persistent GI allocations. Report logical bytes separately from allocated bytes, transient work and any peak during replacement. |
| Update | Minimum stride 4. Choose the smallest stride satisfying `ceil(gridWidth / stride) × ceil(gridHeight / stride) ≤ 131072` with checked 64-bit arithmetic. Dispatch 8×8 groups over the resulting blocks. The cap counts update invocations that visit blocks. A thread can issue multiple bounded visibility or continuation rays. |
| Resolve | 128 lanes per group, 8,192 groups. Preserve three 32-bit push constants in order, `lightingChanged`, `lightingEpoch` and `framesSinceChange`. Validate storage ranges and dispatch counts against device capabilities. |

**Exit** — Build with the original shader sources. Verify reset, steady state, no-cache, inline and queued specular, reduced-rate grids and partial edges. Use the GPU pass-list test to check trace → update, reset → readers, update → resolve, all shade readers → resolve, and the next frame's reuse. Run with asynchronous compute enabled and disabled in inline and threaded modes. No validation errors, leaks, extra passes or steady-state allocation growth.

## 5. M3 — Extract the shader queries and preserve the estimator

Move the HashGrid details from `ZenRender/Shaders/GI/diffuse_cache.glsl`, `diffuse_cache_updates.glsl`, `diffuse_cache_update.comp` and `diffuse_cache_resolve.comp` under `GI/RadianceCache/HashGrid/`. Keep one consumer include `GI/RadianceCache/query.glsl`. Move shared slot, budget and resolve constants out of [Shared/PerPixelGI.h](../../ZenRender/Include/ZenRender/Features/Shared/PerPixelGI.h) with their CPU users. Keep storage offsets private to HashGrid and its layout tests.

### Query contract

Expose a cheap footprint check, an outgoing lookup that reports success separately from RGB, and an indirect lookup for exact shading. Inputs are world position, oriented geometric normal, segment length and launch roughness where relevant. Preserve view direction at the shading site. Keep mirror jitter on the indirect path. Avoid requiring every lookup to return both RGB signals or material data.

| Case | Required result |
| --- | --- |
| Disabled | Both query sites are unreachable. No reads from the placeholder. Normal bounded hit shading remains active. |
| Eligible, matching, confident outgoing | Return `surfaceEmission + cachedReflectedOutgoing`. Reflected outgoing already contains the estimated material response to direct, sky and indirect illumination. Add emission exactly once. Preserve first-hit metadata. Skip covered texture loads, local light selection, shadow visibility and continuation enqueue. |
| Miss, collision without a matching key, insufficient confidence or ineligible path | Continue the existing bounded shading path for the same hit. Keep emission, direct visibility, sky, material and eligible glossy transport. No uncovered-pixel pass. |
| Exact hit with indirect lookup | Use finite bounce-2+ incident irradiance divided by π, modulated once through the existing diffuse response. Preserve the unshadowed and Lambert partitions. A missing entry contributes zero indirect. Do not add cached outgoing here. |
| Valid black or stale entry | A matching confident black value can terminate. A key match with zero outgoing confidence cannot. Preserve the existing indirect-only behavior until M6 establishes any revision. |

Preserve the [material gates and lighting composition](../../ZenRender/Shaders/GI/diffuse_hit_lighting.glsl) and [bounded optical path](../../ZenRender/Shaders/GI/receiver_hit_transport.glsl). Keep the segment longer than the cell diagonal, the glossy footprint wider than the cell, and delta mirrors on exact shading. Preserve the current layered transmission, single-sided backface, emissive texture, clearcoat, metallic/roughness texture and specular eligibility checks. Compare textured and untextured metals at grazing angles. The launch lobe and the material at the hit answer different questions.

Keep the 16-way lookup, six normal faces, level calculation and boundary bias. Preserve the rotating receiver root, replayed first hit, bounce-2 query, 87.5% confident resampling and bounded bounce-3 refresh on misses or refresh draws. Keep the existing sample weights, layer throughput, valid zero contributions, atomic reservation and paired deposit. Update the stale comment that calls the second staging RGB triplet incident irradiance. It stores **reflected outgoing radiance**. Trace the actual values from deposit through resolve and unpacking.

### ReSTIR handoff

Read [per_pixel_hit_lighting.glsl](../../ZenRender/Shaders/GI/per_pixel_hit_lighting.glsl), [per_pixel_diffuse_shade.glsl](../../ZenRender/Shaders/GI/per_pixel_diffuse_shade.glsl) and [per_pixel_restir.glsl](../../ZenRender/Shaders/GI/per_pixel_restir.glsl) together. Preserve the following behavior for parity.

1. Keep the first endpoint position, geometric normal and distance. A hit behind a traversed layer stays local. Respect `directHit`, opacity and material transmission exclusions.
2. The current eligible early return uses `emission + cachedReflectedOutgoing` for the reusable value, reduced to emission for the existing iridescence or diffuse-transmission exclusions. Ineligible reuse leaves the fresh reusable value zero. Exact shading uses `ResolveLambertHit` with the existing material exclusions.
3. Apply `gi.indirectIntensity` once to each of the total and reusable signals in their current owners. Preserve `local = max(bounce - fresh.radiance, 0) × draw.weight`, the proposal PDF, the receiver response and the existing handling of sky. Keep local energy when a different reservoir sample wins.
4. Keep one trial for a valid draw with zero reusable energy, including misses and rejected directions. Only an absent receiver has zero trials. Preserve reconnection, forward and reverse visibility, winner distance and spatial non-feedback.

**Open estimator question** — The update uses view-dependent reflected albedo in `EvaluateCacheHitResponse` and `EvaluateGBufferResponse`. A value stored without a direction index can still contain view-dependent energy. M3 preserves current behavior. M6 measures it and Phase 7 proves which terms are reconnectable before extending reuse.

### Build and variant migration

- Update [ZenRenderShaders.cmake](../../ZenRender/CMake/ZenRenderShaders.cmake) and [ShaderPrograms.cpp](../../ZenRender/Source/Renderer/ShaderPrograms.cpp) in the same change. Preserve binary, thin and volume specializations, queued variants, hit-stream and opacity-micromap permutations where supported. Check include resolution and dependency files in both clean and incremental builds.
- Keep specialization ID 12 and the queued `PerPixelSpecularFirstNoCacheSP` and `PerPixelSpecularLastNoCacheSP` programs. Regular diffuse, temporal ReSTIR and inline specular currently rely on the runtime enable bit for disabling lookups. Do not claim all disabled paths compile away. Keep backend selection out of the shader hot loop.
- Migrate every direct shader load and resolve binding in [HybridGIPassListTests.inl](../../ZenTest/RenderCore/GPU/Modules/HybridGIPassListTests.inl), including CAS and atomic SPIR-V paths. Verify that a clean shader output directory works. Update moved source links in the GI documentation. Use generic internal names for Zen's cache while retaining explicit reference attribution.

**Exit** — Run shader reflection and layout checks, then dispatch the same deterministic workload through CAS and native FP32 atomic add on supported hardware. Exercise same-key contention, multiple keys per bucket, saturation, valid zero, staging reuse, epoch changes and expiry. Compare keys, counts and metadata where deterministic, and compare radiance with tolerances justified by FP32 accumulation order and FP16 storage. For a full bucket allow different legitimate winning keys. Reject corruption, cross-key contributions or lingering staging. Loading SPIR-V alone is insufficient.

## 6. M4 — Resolve one effective mode and report it accurately

Keep `GISettings::diffuseCache`, the `diffuseCache` setup field, `gi_diffuse_cache` and `--gi-diffuse-cache=true|false`. Preserve defaults, preset precedence, editor export and older setups. Add the backend spelling as a validated input alias in the shared GI settings path. Continue writing the existing canonical boolean. Avoid a second mutable backend setting.

| Input or state | Effective behavior |
| --- | --- |
| No explicit override | Inherit the setup or preset. The existing default is enabled. |
| `false` or `none` | Request `None`. Disable both shader query sites, skip reset/update/resolve and select the queued no-cache programs when applicable. |
| `true` or `hash-grid` | Request `HashGrid`. Enable lookups only after storage and required bindings validate. A reset clears the table before reads. |
| Both spellings in one override layer | Accept agreement. Reject conflicting values with the offending option names independent of order. Higher-priority explicit overrides supersede inherited values. Reject unknown names. |
| Preparation fails or GI falls back | Preserve the failure reason, report the actual rendering tier and no active cache. Never count this as a cache-off comparison. |

Set `hybrid.bounce.x` from the prepared mode before binding `uHybridData`. Keep `bounce.y` as the existing history signal. Derive pass creation, placeholder selection, shader variants and submitted telemetry from the same decision. Warmup predicts the requested variant before storage exists. Use the same program selection rules for actual recording. Never index the small environment-source placeholder as a HashGrid.

Update or verify these owners together.

- [GIRenderer.h](../../ZenRender/Include/ZenRender/Features/GI/GIRenderer.h), [RenderCore settings](../../ZenCore/Source/Graphics/RenderCore/GISettings.cpp), [renderer validation](../../ZenRender/Source/Features/GI/GISettings.cpp) and [setup serialization](../../ZenCore/Source/Runtime/RuntimeLaunchSettings.cpp).
- [ZenApp overrides](../../ZenApp/Main.cpp), [pipeline warmup](../../ZenRender/Source/Renderer/ScenePipelineWarmup.cpp) and [summary metadata](../../ZenApp/RuntimeApplication.cpp). Keep `diffuseCache` consistent with the active path and add `radianceCacheBackend`. Distinguish requested mode, actual mode and fallback reason. Report reset reason, epoch, age, stride and logical bytes from CPU state without routine GPU readbacks.
- [Settings tests](../../ZenTest/RenderCore/Unit/GISettingsTests.cpp), app/editor round trips, [GIConfiguration.md](GIConfiguration.md), [GIFrameArchitecture.md](GIFrameArchitecture.md) and the active sections of [GIVerificationRoadmap.md](GIVerificationRoadmap.md). Reconcile old and current cache descriptions while preserving dated evidence.

**Exit** — Verify old setup round trips, legacy arguments, aliases, conflict handling, settings equality, disabled and failed states, toggling and warmup. Exercise diffuse, ReSTIR, binary queued first/last, inline binary, thin and volume paths. Test missing specular records and supported hardware permutations. Confirm no disabled access with shader instrumentation in a test build or a validated access test. A bound descriptor alone cannot prove the shader skipped the read.

## 7. M5 — Verify parity

### 7.1 Native 1080p correctness

Use the in-place Release `build/x64-windows-msvc-release/bin/ZenApp.exe` with an explicit `--setup=<file.zenrender>`, fixed-step replay, hardware ray tracing and full-rate tracing. Verify `framebufferWidth/Height`, `width/height` and `giWidth/Height` are all 1920×1080. Check actual backend, sampling, active cache, REBLUR availability, exposure and reset reasons. Do not edit `Data/engine.cfg`. No new image baseline, full-frame sequence archive or blanket recapture.

For the raw path use `--windowed --width=1920 --height=1080 --fixed-step --backend=hardware --gi-per-pixel-samples=1 --gi-freeze-diffuse-sampling=false --gi-restir=false --gi-denoiser=off --taa=0` and an explicit cache choice. Start cache-on. Run cache-off as a bypass control. It removes finite indirect transport, so it cannot supply the correct cache-on lighting reference. Use existing analytical oracles and matching Mitsuba transport depth, camera, material, light and signal units.

| Sequence | Test and evidence |
| --- | --- |
| 1. [PG03 material playground](../../ZenTest/Playgrounds/PG03_MaterialPlayground/spec.py) | `polished_dolly`, `polished_volume`, `lantern_base_return` and `shells_and_lantern`. Check direct and reflected views of tinted glass, emissive lantern, diffuse wall, mirror, textured and rough metals, anisotropy and clearcoat. Include the one-sided emitter backface check. |
| 2. [PG02 multi-bounce](../../ZenTest/Playgrounds/PG02_CornellMultiBounce/spec.py) | `wide_box` and `tight_crease`. Evaluate every raw region, cold convergence and warm energy against the existing physical reference. Inspect alcoves and the green wall independently. |
| 3. [PG07 transmission](../../ZenTest/Playgrounds/PG07_TransmissionAndMedia/spec.py) | Hidden emitter behind a tinted pane, then the diffuse receiver in polished metal. Require finite positive red and normalized RGB 1, 0.5, 0.25 within the existing 2% relative tolerance. A dark result cannot pass a ratio check. |
| 4. Isolation and transitions | Recover Phase 6 probes 3B and 3C at divider x = 0.37 m and 0.4375 m. Measure near/far dark-side mean and p95. Dolly from 1.0 to 4.5 m across cell levels, reverse, stop, cut, rebase and return. |
| 5. [PG06 motion and lighting](../../ZenTest/Playgrounds/PG06_DynamicTemporal/spec.py) | Run `light_move_toggle` and `reflection_motion_1080p`. Repeat 4A visible discontinuity, 4C off-screen discontinuity and 4D smooth light motion behind a baffle during 15 frames away. Cover dimming and brightening, unvisited cells, moving occluders and a stationary control region. |
| 6. Combined stress | Frame polished metal reflecting a lit glass enclosure beside rough metal and a diffuse wall. Run camera-only, light-only, then combined motion with a stop and reversal. Track the reflected edge separately from the primary surface. |

The stock PG02 views are 960×540, PG06's light replay is 640×360 and PG07's tint test is 320×180. Use additional native 1080p configurations in the existing fixtures, recomputing projected regions, masks and matching references. PG06 runs `reflection_motion_1080p` only with the explicit filter below. Verify that view filters matched cases.

The historical `phase6_verify_fixes.py` is absent from the tracked test suite. If a named replay is unavailable, reconstruct it from [Phase 6 evidence](GIFrameArchitecture.md#102-phase-6-defects-found-and-fixed-at-owning-layers), document the actual setup and distinguish a reconstruction from an exact replay. Keep the new fixture in the owning playground so the next agent can repeat it.

After raw verification, compare fresh only, cache only, temporal ReSTIR only and combined, then spatial reuse, REBLUR and TAA in that order. Hold the scene and random sequence fixed where supported. Include the queued binary reflection path that requires REBLUR. Check half and quarter rates separately at 1080p output, including the previous phase and partial edge blocks. Identify the first stage showing a regression.

For each moving region measure signed luminance error, stale bright and dark tails, edge trail length, first response and settling in frames, temporal variance after valid reprojection, flicker and isolated outliers. Record worst frame, reset reason and disocclusion mask. Apply the [roadmap's temporal metrics](GIVerificationRoadmap.md#10a--verify-the-integrated-renderer). Preserve PG06's first light-step response ≥50% and settling ≤24 frames, and reflection drift and trail limits of 1 px HDR and 2 px display for equivalent projected motion. Set limits for new metrics from geometry or independent reference uncertainty before judging changes.

Require valid distances, no non-finite or unexpected negative radiance, no new ghosting, black smearing, lag, noise or shimmer, and preserved static energy. Preserve diagnostic sentinels. Save compact metrics and only targeted failing regions when needed for diagnosis.

### 7.2 Repository checks

Use [zen_test.py](../../ZenTest/Runner/zen_test.py) or CTest labels. Run the relevant subsets during M1–M4. Run the full PR tier before landing rendering changes. The PR tier includes policy scripts, unit, GPU and visual checks. Reuse results from the same build where coverage is identical.

```powershell
$python = 'build/venv/Scripts/python.exe'
$runner = 'ZenTest/Runner/zen_test.py'
& $python $runner run --tier unit
ctest --test-dir build/x64-windows-msvc-release -L policy --output-on-failure
$env:ZENTEST_GPU_FULL_MATRIX = '1'
& $python $runner run --tier gpu
& $python $runner run --tier visual --playground PG06 --view-filter reflection_motion_1080p
& $python $runner run --tier visual --playground all
& $python $runner run --tier pr
```

Confirm Vulkan and synchronization validation are actually enabled, all four modes executed and VMA reports zero leaked bytes. Extend existing regression coverage where possible. Keep standalone graph tests in `ZenRender/Tests`, RHI tests in `ZenRHI/Tests`, integration in `ZenTest/RenderCore` and visual probes in `ZenTest/Playgrounds`.

Use case identifiers, metrics and unchanged thresholds. The historical 164/164 GPU, PG02 shipping 10/15 and PG04 8/15 counts describe one revision. Judge parity per case. List any existing failures individually with their prior evidence and owner. A different failing region, worse error or missing coverage cannot be offset by another improvement. Mark missing comparison data unverified. Report a failing suite as failing even when extraction parity can be demonstrated separately.

### 7.3 Cost preservation after correctness

The Phase 6 follow-up recorded these RTX 5080 base-clock times over 12 warmed Bistro frames at 3840×2160, windowed, hardware, threaded RHI, async compute off and ReSTIR on for diffuse shading.

| GPU work | Cache off | HashGrid |
| --- | ---: | ---: |
| Diffuse shade | 10.029 ms | 7.511 ms |
| Specular first | 9.277 ms | 6.036 ms |
| Specular last | 1.845 ms | 0.463 ms |
| Update + resolve | 0 ms | 0.731 + 0.032 ms |
| Total shading + cache | 21.151 ms | 14.772 ms |
| Whole GPU frame | 48.210 ms | 41.586 ms |

Check that the extraction preserves the existing savings and disabled-path cost. Compare like mode with like mode against existing matched evidence. The historical on/off difference alone cannot prove extraction parity. Use [Tools/profile_hybrid_gi.py](../../Tools/profile_hybrid_gi.py) for any required Nsight GPU traces, exclusively at verified 3840×2160 with the in-place Release ZenApp and matched setup files. Keep 1080p for visual verification. Use PG08 via `zen_test.py run --tier perf` for microbench budgets separately.

Retain hashes, exact arguments, setup, shader and scene identity, camera path, actual extents, fullscreen, clock state, RHI and queue settings. Separate startup from warmed samples. Report median, spread and high-percentile frame time across matched runs. Inspect registers and spills with shader profiling, especially queued specular with the cache disabled. Report critical path, CPU work and waits, GPU cost, frame latency and peak VRAM separately. Investigate repeatable regressions beyond run variation. If the historical settings or variance cannot be matched, report the limitation and leave cost parity unverified.

**Exit** — Publish separate extraction, visual, suite and cost verdicts. Repair extraction regressions at the owning milestone before changing the estimator. Leave broader performance optimization to Phase 11 after the roadmap's quality and architecture gates.

## 8. M6 — Refine only demonstrated cache defects

Start with the extracted implementation. Use bounded test-only instrumentation on selected cells or paths. Collect numerical summaries without adding a production pass, full-frame readback or high-spp shader loop. Establish the first incorrect term, explain its cause and proposed fix, then change one rule at a time.

| Order | Hypothesis and isolation test | Decision rule |
| --- | --- | --- |
| 6.1 Lighting freshness | Warm one visible and one unvisited cell. Change lighting smoothly, then discontinuously. Inspect the first changed frame **before resolve**, after resolve and through expiry. Track outgoing confidence and indirect RGB independently in ordinary, short-segment and mirrored hits. | Resolve runs after shade. Test whether previous outgoing survives the first changed frame and whether retained indirect causes a visible trail after confidence drops. If proven, define separate per-signal validity at read time and verify continuous motion still converges. |
| 6.2 Population and feedback | Count requested, matching, occupied, conflicted, refreshed and evicted entries by lobe, level and age. Check valid black, misses, off-screen cells, bucket contention, reappearance and partial receiver grids. Compare update throughput and energy against depth-matched references. | Separate inadequate refresh, hash aliasing, mixed materials, incorrect weighting and self-reinforcing estimates. Verify any change on thin dividers, alcoves and held-out moving views. Keep update work bounded. |
| 6.3 Outgoing directionality | For the same hit and light, vary launch cone, outgoing direction and material. Compare sampled fresh shading and the proposed replacement over many bounded trials. Separate eligible hits from rejected ones and examine signed bias and bright tails. | Prove the terms valid for reconnection. If the response changes with view, pass a validated view-independent term plus a local residual, or keep those draws local with correct trial counting. Coordinate reservoir changes with Phase 7. |
| 6.4 Useful work | Count first intersections → eligible → matching → confident → accepted → actual shading, shadow rays and queued continuations skipped. Include additional update rays, refresh, remaining material work and fully bypassed groups. | A successful lookup cannot remove the first intersection or automatically remove ReSTIR visibility. Require preserved energy and temporal response before claiming useful savings. |
| 6.5 Temporal ownership | Isolate cache accumulation with a test-only current-samples resolve that preserves staging cleanup. Compare it with normal resolve, then vary reservoir reuse, REBLUR and TAA independently. Track response delay and variance at each output. | Share event data and reprojection inputs only when units, visibility and lifetime agree. Merge or remove accumulation only after proving equivalent signal, history and behavior. Pass downstream issues to Phases 7–9. |

Keep a verified rule if the hypothesis fails. For a confirmed defect add a focused regression, preserve bounded sampling and material routing, rerun the affected native probes, then repeat the M5 checks for the final change. Avoid per-scene exceptions, arbitrary clamps and a second always-on cache.

**Exit** — Record each hypothesis as confirmed, rejected or inconclusive, with the tested paths and first failing frame or error bounds. Resolve confirmed cache defects before depending on their signals. Carry any uncertain directional contribution explicitly into Phase 7's reuse decision. Leave unresolved quality questions open in the roadmap.

## 9. Phase 7 handoff

- Verify temporal and spatial ReSTIR with the four raw combinations in section 7.1. Prove target measure, Jacobian, visibility in both directions, trial count, packing, local energy, winner distance and reduced-rate sampling phase. Do not reconnect unverified directional energy.
- Keep the existing global geometry/opacity invalidation until a selective design handles old and new bounds, swept motion, material and opacity changes, off-screen effects and changed illumination outside the object's bounds. Zen's current hashed key cannot recover arbitrary world cell coordinates. Compare forward enumeration of affected cells with recoverable spatial metadata and measure memory and coverage before choosing. Include conservative full reset when the affected region cannot be bounded safely.
- Test a moving blocker and a reflected object with a stationary background. Verify both stale light removal and retention of unaffected history across cache, reservoirs and denoiser. Leave the actual invalidation API to this design.

**Agent handoff** — For every milestone append a short record to this plan with state, revisions and dirty files, changed owners, exact checks and extents, worst case IDs and measurements, validation and leak results, unresolved failures, and the next eligible milestone. Keep historical results separate from newly measured results. Every implementation milestone must build independently. Do not mark a check passed without evidence.

## Milestone handoff log

The entries below preserve the original build identities and option names. Their results predate the stricter native-resolution checks.

### M0 — Frame, shader, configuration and reference audit (completed)

- **State & revisions**: Read-only audit completed before moving code. Working tree revisions: ZenEngine `de11693ffc560bd7d4bddc336c9783ad027f71a6`, ZenRender `6d0ab1117e11952635ccf0b0aca5935275547b1c`, ZenTest `b81393113ea2f38d5d1d584b41e33bab0bc7a511`, ZenRHI `eecf64bf69b35776ce8c4fba4991afea5ba12a97` (pre-existing Phase 0–6 dirty worktree). Local references audited: `E:/Dev/RTXGI` @ `04372d7f91bb3a0444f9fd95d3f34381ea4e3b39` (`SharcIndirectDiffuse.hlsli`, `SharcCommon.h` v1.8.3) and `E:/Dev/UE5` @ `821fa3e7e3e5c66ddcd2d66d0603704f52e09fcc` (`LumenWorldCacheSampling.ush`, `LumenWorldCacheUpdate.usf`, `LumenHardwareRayTracingCommon.ush`, `LumenWorldCache.cpp`).
- **Frame & graph mapping**: Verified pass order in `PerPixelGIFeature::RecordLighting`: `UpdateDirectionGuides` → optional `m_denoiser.Prepare` → `RecordSources` → optional `ResetDiffuseCache` → sampling-phase advance → optional `RecordPerPixelSpecular` (4-strip queued binary when REBLUR+Binary, else inline) → `RecordPerPixelDiffuse` (+ optional `PerPixelReSTIRSpatial` + optional `PerPixelReconstruct`) → optional `RecordDiffuseCache` (`DiffuseCacheUpdate` → `DiffuseCacheResolve`) → optional `RecordReblur` (no resolve→denoiser edge) → optional `HybridCapture`. Verified RDG `ImportBuffer` and `ClearBuffer` unify on `RHIBuffer::GetStableId()`; `CreateStorageBuffer` may pad size via `PadStorageBufferSize`, so clears should cover `GetRequiredSize()`.
- **Shader ABI & variant matrix**: `uPerPixelData` (set 1, binding 80, `std140`, 48 B), `DiffuseCache` (set 1, binding 148, 24 MiB SoA: `keys`/`values`/`meta`), `DiffuseUpdates` (set 1, binding 149, 32 MiB SoA: `tags`/`counts`/`sums[6*SLOTS]`), `specularHits` (set 1, binding 150), `ReflectionDispatch`/`ReflectionTasks` (set 1, bindings 151–152), `DiffuseCacheResolveSP` push constants (12 B: `lightingChanged`, `lightingEpoch`, `framesSinceChange`). Variants: `diffuse_cache_update.comp` (`{base,atomic} × {base,stream} × {base,omm}` × `{Volume,Binary,Thin}` × grouped ray layout), `diffuse_cache_resolve.comp` (`base`), consumer specialization constant 12 on queued specular (`PerPixelSpecularFirst[NoCache]SP`, `PerPixelSpecularLast[NoCache]SP`), runtime `hybrid.bounce.x` on diffuse/ReSTIR/inline specular.
- **Discrepancies recorded before code changes**:
  1. `PerPixelGI::Prepare` destroys `m_cache`/`m_updates` immediately on extent change or `enabled == false` (before submission), breaking declined rollback and causing unnecessary 56 MiB reallocations on resize.
  2. `PerPixelGIFeature::RecordLighting` mutates `history.m_cacheValid = false` during recording on scene mismatch (clobbers committed validity on decline).
  3. `PerPixelGIFeature::Record` sets `hybrid.m_uniforms.bounce.x = settings.diffuseCache` from the requested flag rather than the effective prepared mode.
  4. `ScenePipelineWarmup.cpp` warms `DiffuseCacheUpdate{,Binary,Thin}SP` and inline specular, but omits `DiffuseCacheResolveSP` and queued `PerPixelSpecularFirst[NoCache]SP`/`Last[NoCache]SP`.
  5. `ZenRender/Shaders/GI/diffuse_cache_updates.glsl` comment mislabels channels `[3..5]` as "total incident irradiance/pi" instead of reflected outgoing radiance.
  6. `Docs/HybridGI/GIConfiguration.md` still describes the pre-Phase-6 cache (32,768 updates, 9.5 MiB, incident-only).
  7. `HybridGIPassListTests.inl` checks CAS vs atomic `DiffuseCacheUpdate` only by loading SPIR-V (no deterministic execution comparison yet).
  8. `phase6_verify_fixes.py` exists only in conversation scratch (`scratch/phase6/phase6_verify_fixes.py`), not yet tracked under `ZenTest/Playgrounds/`.
  9. Local-reference estimator differences flagged for M6: resolve runs after shade (so first changed frame reads prior-frame confidence unless reset), and unvisited stale-epoch cells zero outgoing `sampleCount` while `CachedDiffuse()` still reads `indirectIrradiance` until eviction at frame 6.
- **Next eligible milestone**: **M1** (extract lighting policy and make cache lifetime transactional).

### M1 — Transactional cache lifetime and lighting policy (completed)

- **State & changed owners**: Added `ZenRender/Include/ZenRender/Features/GI/RadianceCache/RadianceCacheLightingPolicy.h` and `ZenRender/Source/Features/GI/RadianceCache/RadianceCacheLightingPolicy.cpp` (registered in `ZenRender/CMake/ZenRenderSceneRenderer.cmake`). Refactored `PerPixelGI` (`PerPixelGI.h/.cpp`, `PerPixelLighting.cpp`), `PerPixelGIFeature.cpp`, and `HybridGIRenderer.h/.cpp` to maintain transactional committed/pending buffer & lighting state, reuse compatible 56 MiB tables across resize without reallocation, discard unsubmitted candidates on decline/suspend, consume explicit resets only on submission, and save `m_preparedHistoryValid`/`m_preparedResetReason`/`m_preparedExtent` before resize invalidation in `HybridGIRenderer::Prepare`.
- **Tests added**:
  - Unit (`ZenTest/RenderCore/Unit/Modules/RadianceCachePolicyTests.inl`): threshold boundaries (flux 25%, position 0.5×unitsPerMeter, smooth 0.05 mm, discrete 10→0.01, direction dot 0.9659258, spot cone 0.1, light replacement/reordering), 24-bit epoch wrap skipping 0, 64-bit stride cap, failed prep / partial allocation cleanup, declined disable/candidate/resize/suspend/failed/blocked, and `ThreadedRenderCoreTest` deferred teardown under `RHISubmissionGate`.
  - GPU (`ZenTest/RenderCore/GPU/Modules/HybridGIPassListTests.inl` + `ZenTest/RenderCore/GPU/Shaders/radiance_cache_readback.comp`): `RadianceCacheTransactionalLifetimeAndViews` seeding slot 0 and verifying GPU key/value/confidence survival across declined `None`, declined candidate replacement, declined resize vs submitted resize (table reuse), declined explicit reset, two independent views, submitted off/on switch, and teardown with work in flight.
- **Verification**:
  - `RenderCoreUnitTest --gtest_filter=*RadianceCache*`: **5/5 PASSED** (37 ms, `0 B` leaked). Note: pre-existing unrelated `RenderCoreEnvironmentTest` (`SceneTextureImportTests.inl:844`, 2/616 tests) fails due to Phase 4's `m_pEmptyVisibility` upload in `DeferredLightingRenderer::PrepareSamplers()` (`copies.size() == 25` vs `24`).
  - `ZENTEST_GPU_FULL_MATRIX=1 VK_LOADER_LAYERS_DISABLE=~implicit~ RenderCoreGPUTest --gtest_filter=*DiffuseCache*:*RadianceCache*:*HybridGI*`: **24/24 PASSED** across all 4 execution modes (inline/threaded × async off/on), Vulkan + sync validation active, `VMA Total device memory leaked: 0 bytes`.
- **Next eligible milestone**: **M2** (move storage, bindings and RDG passes into RenderCore's `RadianceCache` module without shader changes).

### M2 — RenderCore `RadianceCache` module and RDG pass ownership (completed)

- **State & changed owners**: Added `ZenRender/Include/ZenRender/Features/GI/RadianceCache/RadianceCache.h` and `ZenRender/Source/Features/GI/RadianceCache/RadianceCache.cpp` (registered in `ZenRender/CMake/ZenRenderSceneRenderer.cmake`). Moved all world radiance cache storage (`DiffuseCache`/`DiffuseUpdates`), transactional state, reset/epoch policy, query binding (`BindQuery`), update/resolve pass recording (`RecordUpdate`/`RecordResolve`), and submitted statistics (`GetSubmittedStats` separating `logicalBytes`, `allocatedBytes`, `transientBytes`, and `peakReplacementBytes`) into `RadianceCache`. Refactored `PerPixelGI` (`PerPixelGI.h/.cpp`, `PerPixelLighting.cpp`), `PerPixelGIFeature.cpp`, and `HybridGIRenderer.h` to own a single `RadianceCache m_radianceCache`, split `BindHitLightingCommon` from `BindHitLighting` so `RecordUpdate` receives a pre-bound `RDGComputePassDesc&&` without callbacks, propagate preparation failure reasons, and expose `HybridGIRenderer::GetRadianceCacheStats()`. No shader files were changed.
- **Tests added**:
  - Unit (`ZenTest/RenderCore/Unit/Modules/RadianceCachePolicyTests.inl`): updated `RadianceCacheTestAccess` to `RadianceCache`, added checks for `GetSubmittedStats()` across cold start (56 MiB logical, `0` transient, `0` peak replacement), forced candidate replacement overlap (`>= 2×` logical peak), submitted fallback (`active == false`, `mode == eNone`, `historyValid == false`), disable (`0` logical/allocated), and `RecordUpdate` rejecting missing `diffuseHits`.
  - GPU (`ZenTest/RenderCore/GPU/Modules/HybridGIPassListTests.inl`): added `RadianceCacheModuleGraphContractsAndModes` at odd `95×95` extent verifying cold start (`ResetDiffuseCache` → `PerPixelSpecularShade`/`PerPixelDiffuseShade`/`DiffuseCacheUpdate`, `PerPixelDiffuseTrace`/`PerPixelSpecularTrace` → `DiffuseCacheUpdate`, `DiffuseCacheUpdate` → `DiffuseCacheResolve` WAW+WAR, shade readers → `DiffuseCacheResolve` WAR), warm steady state with zero `eGIHistory` allocation growth and reused buffers, queued binary reflection strips (every `PerPixelSpecularShade` and `PerPixelSpecularLast` strip → `DiffuseCacheResolve` WAR, and zero `DiffuseCacheResolve` → `REBLURPrepare` edges), reduced-rate `0.5`/`0.25` grids on partial edges, and no-cache inline/queued paths.
- **Verification**:
  - Build of `RenderCoreUnitTest`, `RenderCoreGPUTest`, `ZenApp`: `0` errors.
  - `RenderCoreUnitTest --gtest_filter=*RadianceCache*`: **5/5 PASSED** (36 ms, `0 B` leaked).
  - `ZENTEST_GPU_FULL_MATRIX=1 VK_LOADER_LAYERS_DISABLE=~implicit~ RenderCoreGPUTest --gtest_filter=*DiffuseCache*:*RadianceCache*:*HybridGI*`: **28/28 PASSED** across all 4 execution modes (inline/threaded × async off/on), Vulkan + sync validation active, `VMA Total device memory leaked: 0 bytes`.
- **Next eligible milestone**: **M3** (extract GLSL query contract and HashGrid shaders, reflection/layout checks, and deterministic CAS vs native FP32 atomic execution parity test).

### M3 — GLSL query extraction, HashGrid shader migration and CAS/atomic parity (completed)

- **State & changed owners**: Created `ZenRender/Include/ZenRender/Features/Shared/RadianceCache.h` (moved `ZEN_GI_CACHE_SLOTS`, `ZEN_GI_CACHE_UPDATES`, `ZEN_GI_CACHE_RESOLVE_SIZE` out of `Shared/PerPixelGI.h`), `ZenRender/Shaders/GI/RadianceCache/query.glsl` (single consumer include exposing `RadianceCacheCanQueryOutgoing`, `RadianceCacheLookupOutgoing`, and `RadianceCacheLookupIndirect`), and `ZenRender/Shaders/GI/RadianceCache/HashGrid/{hash_grid_common.glsl,hash_grid_updates.glsl,hash_grid_update.comp,hash_grid_resolve.comp}`. Fixed the stale staging channel `[3..5]` comment to document reflected outgoing radiance, replaced internal SHaRC symbol/comment names (`kHashGridMinSamples`, generic cache terminology) while keeping reference attribution, updated `diffuse_hit_lighting.glsl`, `ray_hit_lighting.glsl`, `ZenRenderShaders.cmake`, `ShaderPrograms.cpp`, `radiance_cache_readback.comp`, and removed legacy `ZenRender/Shaders/GI/diffuse_cache*` sources and compiled `.spv` outputs. Preserved Phase 6 math, material/lobe gates, ReSTIR handoff, binding numbers (`80`, `148`, `149`, `150`, `151`, `152`), specialization ID `12`, and program IDs.
- **Tests added**:
  - Reflection (`ZenTest/RenderCore/Unit/EngineShaderReflectionTests.cpp`): added `RadianceCacheShaderABIAndVariantLayouts` checking `uPerPixelData` (set 1 binding 80, 48 B, exact std140 member offsets 0/4/8/12/16/32), `DiffuseCache` (set 1 binding 148, readonly on consumers + update, writable on resolve), `DiffuseUpdates` (set 1 binding 149, writable on update + resolve, absent on consumers), specialization constant ID 12, `specularHits` (150), `ReflectionDispatch`/`ReflectionTasks` (151/152), `uDirectionGuides` size, all 8 update permutations (`{base,atomic} × {base,stream} × {base,omm}`), and 12 B resolve push constants.
  - GPU execution parity (`ZenTest/RenderCore/GPU/Shaders/radiance_cache_deposit_test.comp` [CAS + atomic variants] + `HybridGIPassListTests.inl::RadianceCacheCasAndAtomicExecutionParity`): dispatches the exact production `HashGridReserveSlot`/`HashGridAddChannel`/`HashGridDepositSample` and `DiffuseCacheResolveSP` on deterministic workloads covering 256-thread same-key contention, 8-key bucket, 20-key 16-way full-bucket overflow, FP16 saturation (`>65504`), confident valid zero `(0,0,0)`, zero lingering `tags`/`counts`/`sums` staging, multi-frame staging reuse, epoch transition + immediate confidence drop, stale idle eviction at age 6, and clean slot reuse, comparing CAS vs native FP32 `atomicAdd`.
- **Verification**:
  - Clean shader build from wiped `Data/SpvShaders` (all 376 targets): `0` errors.
  - Incremental depfile check touching `hash_grid_common.glsl`: automatically rebuilt all 31 dependent shader variants.
  - `EngineShaderReflectionTest`: **ALL PASSED** (including `ShippedShaderLayoutsRespectGlobalHeapContract` and `RadianceCacheShaderABIAndVariantLayouts`).
  - `RenderCoreUnitTest --gtest_filter=*RadianceCache*`: **5/5 PASSED** (`0 B` leaked).
  - `ZENTEST_GPU_FULL_MATRIX=1 VK_LOADER_LAYERS_DISABLE=~implicit~ RenderCoreGPUTest --gtest_filter=*DiffuseCache*:*RadianceCache*:*HybridGI*`: **32/32 PASSED** across all 4 execution modes (inline/threaded × async off/on), Vulkan + sync validation active, `VMA Total device memory leaked: 0 bytes`.
- **Next eligible milestone**: **M4** (configuration alias `--gi-cache-backend=none|hash-grid`, warmup parity, summary telemetry, documentation reconciliation, and zero-disabled-access proof).

### M4 — Unified effective mode, configuration alias, warmup, reporting and zero-access proof (completed)

- **State & changed owners**:
  - Settings & CLI (`ZenCore/Include/Graphics/RenderCore/VoxelGISettings.h`, `ZenCore/Source/Graphics/RenderCore/VoxelGISettings.cpp`, `ZenApp/Main.cpp`): added validated input alias `voxel_gi_cache_backend` / `--gi-cache-backend=none|hash-grid` mapped onto `VoxelGISettings::diffuseCache` (while keeping `diffuseCache` / `voxel_gi_diffuse_cache` the sole canonical serialized field). Accepts agreement, rejects same-layer conflicts independent of order naming both offending options, rejects unknown names, and lets higher-priority overrides supersede inherited values.
  - Shared program selection & warmup (`RadianceCache.h/.cpp`, `PerPixelLighting.cpp`, `ScenePipelineWarmup.cpp`): extracted shared `SelectRadianceCacheUpdateProgram`, `SelectRadianceCacheResolveProgram`, `SelectSpecularFirstProgram`, and `SelectSpecularLastProgram` helpers so `GetScenePipelineWarmups` warms `DiffuseCacheResolveSP`, `DiffuseCacheUpdate{,Binary,Thin}SP`, `ReflectionWorkSetupSP`, and `PerPixelSpecularFirst[NoCache]SP`/`PerPixelSpecularLast[NoCache]SP` using the exact same rules as recording.
  - Summary telemetry (`ZenApp/RuntimeApplication.cpp`): updated `WriteFrameSummary` to keep `diffuseCache` consistent with the effective active path and emit `renderingTier`, `radianceCacheBackend`, `radianceCacheRequested`, `radianceCacheFallbackReason`, `radianceCacheResetReason`, `radianceCacheEpoch`, `radianceCacheAge`, `radianceCacheStride`, `radianceCacheLogicalBytes`, `radianceCacheAllocatedBytes`, and `radianceCachePeakReplacementBytes` from CPU state with zero GPU readbacks.
  - Documentation (`Docs/HybridGI/GIConfiguration.md`, `Docs/HybridGI/GIFrameArchitecture.md`, `Docs/HybridGI/GIVerificationRoadmap.md`): reconciled active cache architecture, budget (1M 16-way SoA, 56 MiB logical, 131,072 sparse updates/frame), alias flags, summary JSON keys, and moved shader paths while preserving dated Phase 6 historical evidence.
- **Tests added**:
  - Unit (`VoxelGISettingsTests.cpp`, `RadianceCachePolicyTests.inl`, `RuntimeLaunchTests.cpp`, `CheckStartupOptions.cmake`): default inheritance, `none|hash-grid` alias mapping, agreement acceptance, order-independent conflict rejection, unknown value rejection, higher-priority override precedence, canonical serialization without duplicate keys, archived setup default-on round trip, `ZenApp --help` & CLI startup validation, and `GetScenePipelineWarmups` matrix across `diffuseCache × reblur`.
  - GPU zero-disabled-access proof (`ZenRender/Shaders/GI/RadianceCache/HashGrid/hash_grid_common.glsl` `#ifdef ZEN_RADIANCE_CACHE_TEST_ACCESS_COUNTER` test-only build in `ZenTest/RenderCore/CMakeLists.txt` + `HybridGIPassListTests.inl::RadianceCacheDisabledZeroAccessAndAllVariants`): compiled instrumented `.probe.comp.spv` builds of all 5 consumer shaders (`per_pixel_diffuse_shade`, `per_pixel_restir`, `per_pixel_specular_shade`, `per_pixel_specular_shade.queued`, `per_pixel_specular_last`). Verified positive controls (`> 0` accesses on Binary and Volume with `diffuseCache=true`) and strictly `0` accesses across disabled diffuse, temporal ReSTIR, inline specular (Binary, Thin, Volume), queued binary specular (`FirstNoCache`/`LastNoCache`), and missing specular records (`specularOcclusion=false`).
- **Verification**:
  - `RenderCoreUnitTest --gtest_filter=*RadianceCache*:*VoxelGIRuntimeSettings*`: **15/15 PASSED** (`0 B` leaked).
  - `RuntimeLaunchTest`, `EditorModelTest`, `EngineShaderReflectionTest`, `ctest -R ZenAppStartupOptions`: **ALL PASSED**.
  - `ZENTEST_GPU_FULL_MATRIX=1 VK_LOADER_LAYERS_DISABLE=~implicit~ RenderCoreGPUTest --gtest_filter=*RadianceCacheDisabledZeroAccessAndAllVariants*`: **4/4 PASSED** across all 4 execution modes (0 RDG/Vulkan errors, `VMA Total device memory leaked: 0 bytes`).
  - Live `ZenApp.exe` summary JSON check on `PG02 wide_box`: verified `--gi-cache-backend=hash-grid` (`tier=voxel-gi, diffuseCache=true, backend=hash-grid, requested=hash-grid, fallback='', stride=4, logical=58720256, alloc=58720256`), `--gi-cache-backend=none` (`tier=voxel-gi, diffuseCache=false, backend=none, requested=none, fallback='', logical=0, alloc=0`), and `--disable-rt --gi-cache-backend=hash-grid` (`tier=pbr, diffuseCache=false, backend=none, requested=hash-grid, fallback='Per-pixel GI unavailable (ray_query_unavailable).'`).
- **Next eligible milestone**: **M5** (native 1080p correctness & stage isolation, tracked 1080p probes in owning playgrounds, full repository suites, and bounded 4K Bistro cost preservation check).

### M5 — Extraction parity verification (completed)

- **State & extraction regression repaired**: Added tracked native 1080p probe module [radiance_cache_1080p.py](../../ZenTest/Playgrounds/PG06_DynamicTemporal/radiance_cache_1080p.py) (with opt-in `--view-filter radiance_cache_1080p` in [PG06 spec.py](../../ZenTest/Playgrounds/PG06_DynamicTemporal/spec.py)). During `--pipeline-statistics` verification caught a genuine M2 extraction bug: `PerPixelGI::RecordDiffuseCache` called `BindReceiverRays` (`SceneRayQuery::BindInputs`) before `RadianceCache::RecordUpdate` set the shader program name, leaving `DiffuseCacheUpdateBinarySP` ungrouped instead of `DiffuseCacheUpdateBinarySPGrouped`. Fixed at the owning layer by passing `const SceneRayQuery* rays` in `RadianceCacheUpdateInput` ([RadianceCache.h](../../ZenRender/Include/ZenRender/Features/GI/RadianceCache/RadianceCache.h), [RadianceCache.cpp](../../ZenRender/Source/Features/GI/RadianceCache/RadianceCache.cpp), [PerPixelLighting.cpp](../../ZenRender/Source/Features/GI/PerPixelLighting.cpp)) so `RecordUpdate` selects via `rays->SelectProgram(...)`, matching `RecordReflectionStrips`, and pinned with a pipeline-cache-hit regression assertion in `RadianceCacheModuleGraphContractsAndModes` ([HybridGIPassListTests.inl](../../ZenTest/RenderCore/GPU/Modules/HybridGIPassListTests.inl)). Verified Release `ZenApp.exe` SHA-256 `30f96cb96f38787094760d0e33860701bbefe40467da5fa38b65962efbeb271d`.
- **Verdict 1 — Extraction parity**: **PASS**. All M1–M4 module boundaries, transactional lifetime, RDG edges, CAS/atomic parity, zero disabled access, grouped shader selection, configuration alias, warmup and telemetry verified.
- **Verdict 2 — Native 1080p correctness & stage isolation**: **PASS for extraction parity** (verified `1920×1080` render/framebuffer/GI, `hardware`, `perPixelSamples=1`, `0` non-finite and `0` negative pixels across every run):
  - **Seq 1 (PG03 1080p raw + backface)**: `shells_and_lantern` 3/3 PASS (`lantern_receiver_wall` FLIP `0.0532`, SSIM `0.9196`, bias `+4.0–4.3%`; `lantern_cap_bot` `0.0471`; `nested_shell_outer` `0.0685`), `metals_specular` 4/4 PASS (`sphere_metal_polished` `0.0610`, `sphere_metal_rough` `0.0542`, `sphere_khr_specular` `0.0373`), `anisotropy_clearcoat` (`sphere_clearcoat` `0.0458` PASS; `sphere_anisotropy` FLIP `0.0531`, bias `+0.0–0.7%`, raw 32-frame 1-spp SSIM `0.8783`), `Light 2 pure` PASS (`lantern_receiver_wall +5.83%`, `neutral_floor +3.83%`), exact replay `TwoQuad` single-sided backface PASS (`dir=0.48448`, `1b=0.00000`, `cache=0.00000`). All 10 stock PG03 native 1080p / optimal-GI views (`polished_dolly{,_half,_quarter}`, `polished_volume`, `lantern_base_return`, `floor_and_mirror_return`, `iridescence_look`, `lantern_panel`, `lantern_panel_glints`, `sheen_terminator`) PASS.
  - **Seq 2 (PG02 1080p raw)**: 11/11 PASS across `wide_box` (`tall_box` FLIP `0.0491`, `right_green_wall` `0.0520` bias `+0.8–2.3%`, `back_wall` `0.0444`) and `tight_crease` (`crease_shelf` `0.0566` SSIM `0.9824`, `crease_divider` `0.0720` SSIM `0.9756`, `right_green_wall` `0.0548`) with monotone cold convergence `F1→F64` and cache-off bypass confirming `-32%..-75%` missing multi-bounce.
  - **Seq 3 (PG07 1080p exact replays)**: 2/2 PASS — `cache_transmission` `rgb=[0.021162, 0.010581, 0.005290]` (`[1.0, 0.5, 0.25]`) and `diffuse-in-polished-mirror` `rgb=[0.023558, 0.011779, 0.005889]` (`[1.0, 0.5, 0.25]`).
  - **Seq 4 (Isolation & level transitions)**: exact replays `3B` (`x=0.37 m`, `back_wall` near-dark mean `0.00119`, p95 `0.00381`, far `0.00013`) and `3C` (`x=0.4375 m`, `back_wall` near-dark mean `0.00101`, p95 `0.00294`, far `0.00017`) 4/4 PASS. Extended `1.0→4.5 m` level dolly / stop / reverse / cut / return identical with and without `--world-rebase-m=1` (`jump2m=1.1%`, `jump4m=0.5%`, cold-reset climb after `parent_history_invalid` cut `13.29→92.47` over 15 frames in 0.85-albedo baffled box).
  - **Seq 5 (Lighting discontinuities & motion)**: `PG06 reflection_motion_1080p` 2/2 PASS (`0.36 px` TAA off / `0.72 px` TAA on); `PG06 light_move_toggle` PASS (`settle=14f`, `resp16=103.0%`, `resp28=72.2%`, `motion_peak=0.0023`); exact 1080p replays `4A_dim` (`F41=100.1% [lighting_discontinuity]`), `4C_offscreen_dim` (`F42=100.0%`), `4C_offscreen_brighten` (`F42=59.9%`), `4D_smooth_offscreen` (`stale=+6.3%`, `no_reset=True`), and 1080p `blocker_slide` (`dyn_occ=0.1381`, `ctrl_drift=4.6%`) PASS. Diagnostic finding: `4A_brighten` in the 0.85-albedo baffled box resets cleanly (`lighting_discontinuity`) and ramps geometrically from 1-bounce (`F41=4.5% → F45=45.3% → F64=86.1%`).
  - **Seq 6 (Combined stress 1080p)**: raw `camera_only`, `light_only`, and `combined` 3/3 PASS (`mir_ret=0.02–0.08%`, reflected edge return `1.24–1.70 px`); `camera_only_integrated` achieved `mir_ret=0.29%`, `mc_d2_mad=0.39/255`, `mc_d2_p99=1.36/255` with `6.61 px` top-10% reflected centroid shift under REBLUR+TAA (and `combined_integrated` `14.70%` / `10.34 px` 10 frames after a 4.5× light swing under 30-frame REBLUR history — handed off to Phase 8/9).
  - **Stage isolation ladder & reduced rates**: 11/11 PASS (`1_fresh_only` FLIP `0.4961` → `2_cache_only` `0.0485` → `3_restir_only` `0.4953` → `4_cache_restir` `0.0550` [energy matches `2_cache_only` within `0.03%`] → `5_plus_spatial` `0.0554` → `6_plus_reblur` [queued binary reflections] `0.0684` → `7_plus_taa` `0.0618`; half `0.5`, quarter `0.25`, and odd `1918×1078` partial edge blocks all finite with exact phase progression `[64, 65, 66, 67]`; PG03 volume+REBLUR PASS).
- **Verdict 3 — Repository suites**: **FAIL (zero M1–M4 regressions; all failures pre-existing or carried to M6)**:
  - `ctest -L policy`: **4/4 PASS**.
  - `zen_test.py run --tier unit`: **19/20 PASS**; `RenderCoreUnitTest` fails 2/618 pre-existing Phase 3 `RenderCoreEnvironmentTest` cases (`SceneTextureImportTests.inl:844`, `copies.size()==25 vs 24` from `DeferredLightingRenderer::PrepareSamplers()` `m_pEmptyVisibility` upload) + pre-existing `368 B`/`32 B` leaks in `LightingCaptureRejectsInvalidTargets...`/`RenderersRebuildCurrentBindings...`; all 15/15 `*RadianceCache*:*VoxelGIRuntimeSettings*` unit tests PASS (`0 B` leaked).
  - `ZENTEST_GPU_FULL_MATRIX=1 zen_test.py run --tier gpu`: **12/12 CTest suites PASS (100%)**, Vulkan + sync validation active, `0 B` VMA leaked.
  - `zen_test.py run --tier visual`: `PG01` **22/22 PASS**, `PG02` **10/15** (exact same 5 pre-existing regions as Phase 6 `19:10` run), `PG03` **18/75** (all 10 native 1080p/optimal-GI views PASS; pre-existing `reblur=false` non-optimal views match/improve on `17/74` baseline), `PG04` **8/15** (exact same 7 pre-existing regions), `PG05` **18/18 PASS**, `PG06` **23/27** + `reflection_motion_1080p` **2/2 PASS** (`camera_orbit_cut` improved from 4→2 pre-existing fails; `sponza_wall_flicker_moving` fails both `none` `2.14` and `hash-grid` `2.21` — pre-existing; `sponza_lantern_floor_shadow` `100.0%` on `none` vs `98.64%` on `hash-grid` — carried into M6), `PG07` **12/12 PASS**.
  - `zen_test.py run --tier perf` (`PG08`): **3/3 PASS** (`Perf_ManyLights 9.22 ms`, `Perf_NormalMappedRoughGlossy 6.08 ms`, `Perf_ThinGeometryOverlap 5.66 ms`).
- **Verdict 4 — 4K Bistro cost preservation**: **PASS**. Matched ABBA Nsight GPU Trace captures (`Tools/profile_hybrid_gi.py`, verified `3840×2160` render/framebuffer/GI, windowed, hardware, threaded RHI, async-compute off, ReSTIR on, locked base clocks, Driver `621.47`, 12 warmed frames after 32, package SHA-256 `4bcba672...`, setup SHA-256 `005e00d5...`):
  - `none` (2 runs): GPU frame `43.484 / 43.346 ms` (p95 `43.782 / 43.806 ms`, span `0.502 / 3.623 ms`), shading `20.162 / 19.879 ms` (`DiffuseShade 9.959/9.655`, `SpecFirst 8.183/8.182`, `SpecLast 2.019/2.042`). RDG CPU compile/exec/submit `3.18 / 1.31 / 0.87 ms`; peak device-local VRAM `14,456.9 MB` (`0 B` leaked).
  - `hash-grid` (2 runs): GPU frame `37.863 / 38.546 ms` (p95 `38.064 / 39.350 ms`, span `0.496 / 2.389 ms`), shading+cache `14.139 / 14.372 ms` (`DiffuseShade 6.919/7.157`, `SpecFirst 5.702/5.716`, `SpecLast 0.616/0.598`, `Update 0.871/0.867`, `Resolve 0.031/0.033`). RDG CPU `3.29 / 1.32 / 0.93 ms`; peak device-local VRAM `14,490.4 MB` (`+32.0 MiB`, `0 B` leaked; `radianceCacheLogicalBytes=58720256`, `radianceCachePeakReplacementBytes=0`).
  - Net savings preserved: **`-5.21 ms (-12.0%)` GPU frame** and **`-5.77 ms (-28.8%)` shading+cache**; both `none` and `hash-grid` are faster than historical Phase 6 (`48.210 → 41.586 ms` frame, `21.151 → 14.772 ms` shading+cache). Shader stats verified: `PerPixelSpecularFirstNoCacheSPGrouped` `128 regs / 16 B spill`, `PerPixelSpecularLastNoCacheSPGrouped` `96 regs / 16 B spill`, `PerPixelDiffuseShadeReSTIRBinarySPGrouped` `118 regs / 0 B spill`, `DiffuseCacheResolveSP` `29 regs / 0 B spill`, `DiffuseCacheUpdateBinarySPGrouped` `226 regs / 736 B spill`.
- **Next eligible milestone**: **M6** (causal investigation of 6.1 lighting freshness, 6.2 population/feedback, 6.3 outgoing directionality, 6.4 useful work, 6.5 temporal ownership — fixing only confirmed defects).

### M6 — Causal defect investigation, confirmed fixes and Phase 7 handoff (completed)

- **State & changed owners**: Completed bounded causal investigations **6.1–6.5** (temporary probe instrumentation completely removed and verified absent via grep before final builds). Fixed only the two confirmed cache defects (one rule at a time, each with focused GPU and native 1080p regressions). Final Release `ZenApp.exe` SHA-256 `16113290a0d2978bb4f82006375fe65269f4b8ea419973abf9f4472dcc65b407`. Changed files in M6:
  - `ZenRender/Shaders/GI/RadianceCache/HashGrid/hash_grid_common.glsl` (gate `HashGridLookupIndirect` on `abs(sampleCount) >= kHashGridMinSamples`; document signed `sampleCount` convention).
  - `ZenRender/Shaders/GI/RadianceCache/HashGrid/hash_grid_updates.glsl` (pack 16-bit sample count + 16-bit directional sample count in `counts[slot]` via single lock-free `atomicAdd(..., kHashGridDirectionalStep | 1u)`).
  - `ZenRender/Shaders/GI/RadianceCache/HashGrid/hash_grid_update.comp` (drop stale `ind3` in `GatherBounce3Radiance` miss/unconfident branch; resample bounce-2/3 on `abs(samples) >= kHashGridMinSamples`; classify directional voxels using exact `metal > 0.5 || (roughness < 0.20 && any(f0 > 0))` for both GBuffer roots and ray hits).
  - `ZenRender/Shaders/GI/RadianceCache/HashGrid/hash_grid_resolve.comp` (zero both cached `indirect` and `outgoing` RGB on unvisited stale-epoch slots; unpack 16:16 `n` / `nDir` majority voting `(nDir * 2u) > n` without sticky edge poisoning and store negative `sampleCount` sign bit for directional voxels).
  - `ZenRender/Shaders/GI/ray_hit_lighting.glsl` (expose exact `out float metallic` overload of `RayHitReflectance` with zero extra texture fetches).
  - `ZenRender/Shaders/GI/diffuse_hit_lighting.glsl` (apply untextured `diffuseLike` and `surfaceProperties.w <= 0.5` gate to both diffuse and specular consumers so untextured metals/glossy dielectrics stay exact and never contaminate Lambert-only ReSTIR reservoirs).
  - `ZenTest/RenderCore/GPU/Shaders/radiance_cache_deposit_test.comp` & `ZenTest/RenderCore/GPU/Modules/HybridGIPassListTests.inl` (`.clang-format` formatted; added stale-unvisited zero-radiance assertions in `DiffuseCacheEpochsAndLightingResetPolicy` and `RadianceCacheCasAndAtomicExecutionParity`, plus majority directional `-16.0` and minority non-poisoning `+16.0` CAS vs FP32 atomic parity cases).
  - `ZenTest/Playgrounds/PG06_DynamicTemporal/radiance_cache_1080p.py` (added tracked `m6_regressions` suite covering `m6_1_unvisited_stale_indirect_1080p` and `m6_3_outgoing_directionality_1080p`).

- **Hypothesis verdicts (6.1–6.5)**:
  - **6.1 Lighting freshness — CONFIRMED (Defect 6.1a fixed; Architectural property 6.1b carried to Phase 7)**:
    - *Unvisited stale `indirectIrradiance` (Defect 6.1a, FIXED)*: On `6.1B` (off-screen smooth `0.30 m` occlusion into a sealed trap at F34 without reset), `hash_grid_resolve.comp` zeroed `sampleCount` on `8,354/8,354` unvisited cells while retaining positive prior-epoch `indirectIrradiance` on `8,350/8,354` cells (`99.95%`), leaking `5,875` stale `HashGridLookupIndirect` reads on return at F37 (`bw(long)=3.432`, `niche(short)=3.303`, `mirror=2.833` vs true `0.00000`) and re-bootstrapping stale `ind3` in `GatherBounce3Radiance` past F42 (`bw=1.227`). Fixed by clearing both cached RGB signals on stale unvisited resolve, gating `HashGridLookupIndirect` on `abs(sampleCount) >= kHashGridMinSamples`, and removing stale `ind3` from the unconfident `GatherBounce3Radiance` branch. Post-fix `6.1B` F37..F42: **`0.00000 / 0.00000 / 0.00000`** (`rst=none`), while continuous `0.05 mm/f` motion in `PG06 light_move_toggle` passes with `motion_peak_linear_delta = 0.00062` (limit `< 0.02`).
    - *Pre-resolve first smooth-changed frame (6.1b, historical).* The initial visible trap test still read the previous lighting on the change frame. See the [refresh ordering and fixed-camera retest](#native-checkpoint-on-2026-12-26) below.
  - **6.2 Population and feedback — REJECTED (healthy across all tested scenes and reduced rates)**:
    - Table occupancy: `0.42%–1.38%` at 1080p (`4,389–14,428` slots), `4.13%` (`43,326`) on 4K Sponza, `6.64%` (`69,578/1,048,320`) on 4K Bistro.
    - Bucket contention: **0 full (`16/16`) buckets and 0 overflow drops (`0.000%`)** across all scenes (`maxLoad=3–6/16` PG02/PG03, `10/16` Sponza, `15/16` with only `1` bucket `>= 12/16` on 4K Bistro).
    - Valid-black preservation (`7,316` entries / `10.5%` on 4K Bistro), `99.5%–100.0%` key hit rate on eligible lookups, `86.8%–87.7%` bounce-2 resampling / `12.5%` refresh, and invariant occupancy/hit rate across reduced rates (`PG02 wide_box` full `10,273` / `97.6%`, half `0.5` `10,237` / `97.6%`, quarter `0.25` `10,167` / `97.6%`).
  - **6.3 Outgoing directionality — CONFIRMED AND FIXED**:
    - *Failure*: Diffuse rays hitting untextured rough metal (`-32.5%` mean, `0.13x` p99), untextured glossy dielectric (`-5.8%`, `0.49x` p99), and MR-textured metal (`-47.5%`, `0.15x` p99) took isotropic L0 `cachedOutgoing` early-out (destroying local GGX highlights and injecting metallic/glossy specular into Lambert-only `fresh.radiance` ReSTIR reservoirs), while specular rays hitting MR-textured metals (`metallicFactor=1, roughnessFactor=1` + MR texture) bypassed `diffuseLike` (`0.77x` p99) and dropped secondary continuations. On 4K NewSponza, turning the dark wrought-iron metallic lantern (`metal_door`, `m=0.815`, linear albedo `0.044`) into an isotropic cache reflector flooded the crossbar shadow (`c_med=128/255`, `LIN=0.307`, `98.64%` FAIL).
    - *Fix*: Extended untextured `diffuseLike` + `surfaceProperties.w <= 0.5` gate to diffuse consumers; exposed exact `metallic` from `RayHitReflectance`; classified voxels in `hash_grid_update.comp` (`metal > 0.5 || (roughness < 0.20 && any(f0 > 0))`) via single-atomic 16:16 majority counting in `counts[slot]` and negative `sampleCount` sign bit in `values[slot].w` (zero extra consumer texture fetches, zero extra VRAM, no edge-texel poisoning, `HashGridLookupIndirect` and bounce-2/3 resampling preserved via `abs(sampleCount)`).
    - *Post-fix proof*: Matched-seed 1080p `M6.3` `p99` ratios restored to **`1.00x–1.01x`** across `diff_gloss_diel` (`+2.5%/1.01x`), `spec_gloss_diel` (`+0.5%/1.00x`), `diff_rough_metal` (`+2.0%/1.00x`), `spec_rough_metal` (`-0.3%/1.00x`), `diff_tex_metal` (`+2.2%/1.00x`), and `spec_tex_metal` (`-0.8%/1.00x`); `PG03 shells_and_lantern` `lantern_receiver_wall` FLIP improved `0.0532 → 0.0480` and Light 2 energy bias improved `+5.83% → +3.91%`; **4K `PG06 sponza_lantern_floor_shadow` restored from `98.64%` (FAIL) to `100.0%` (PASS)** across all 3 moving frames (`c_med=102–103/255`, `p90=0.585–0.592`, shadow depth `s-c=4.859` vs `none` `4.860`).
  - **6.4 Useful work — CONFIRMED USEFUL (warp divergence noted for Phase 11)**:
    - On 4K Bistro (`3840×2160`): `9.15 M / 12.14 M` (`75.4%`) opaque intersections (`76.5%` Diffuse, `75.1%` SpecFirst, `52.5%` SpecLast) early-out on the cache with `99.9%` eligible hit rate, cutting consumer shadow rays to `2.23 M` while Update adds only `0.23 M` shadow rays and `88.1k` b2 + `11.6k` b3 geometry rays. Full 32-lane subgroup bypass is `84.6%–94.0%` on PG02 and `25.9%–26.9%` on 4K Bistro (`0.0%` on scattered `SpecLast`), accounting for net `-21%..-29%` shading+cache GPU savings vs `-75%` lane early-out rate. Compaction/divergence reduction belongs to Phase 11.
  - **6.5 Temporal ownership — REJECTED (keep cache temporal accumulation separate from ReSTIR/REBLUR/TAA)**:
    - Test-only current-samples resolve (`effWindow=0`) increased static 1080p PG02 variance by `+5.7%` raw (`0.258 → 0.273`) and `+10.3%` ReSTIR (`0.0346 → 0.0381`) even on dense 10k-cell PG02, while on sparse 4K Bistro (`stride=8`) `40.7%` of entries hold `< 2` samples and `62.5%` are unvisited on any single frame. Under integrated REBLUR on smooth `6.1A`, REBLUR's 32-frame filter (`12.60` vs `12.94` at F40) dominates cache EMA (`5.26` vs `2.48` raw). World-space cache accumulation owns distinct off-screen / bounce-2+ lifetimes; downstream lag belongs to Phases 7–9.

- **Final M6/M5 re-verification (all on final binary `16113290...`, `0 B` VMA leaked, Vulkan + sync validation active)**:
  - `ctest -L policy`: **4/4 PASS**.
  - `EngineShaderReflectionTest`: **9/9 PASS**.
  - `RenderCoreUnitTest --gtest_filter=*RadianceCache*:*VoxelGIRuntimeSettings*`: **15/15 PASS** (`0 B` leaked).
  - `ZENTEST_GPU_FULL_MATRIX=1 RenderCoreGPUTest.exe --gtest_brief=1`: **180/180 PASS** across all 4 modes (plus `20/20 PASS` on `*DiffuseCache*:*RadianceCache*` after the final `RayHitReflectance` metallic overload; other 11/12 GPU CTest suites PASS; note: running full 4-mode `RenderCoreGPUTest` through CTest's 240s per-test timeout timed out on the last test due to expanded coverage — direct 4-mode run completed in `128.8 s` with `180/180 PASS`).
  - `radiance_cache_1080p.py` (all 8 native `1920×1080` suites, `0` non-finite, `0` negative): **`m6_regressions` 2/2 PASS**, `PG02` 11/11 PASS, `PG07` 2/2 PASS (`[1.0, 0.5, 0.25]`), `3B/3C` 4/4 PASS, `4A_dim`/`4C`/`4D` (`stale=+5.9%`)/`blocker_slide` PASS, raw `Seq 6` 3/3 PASS, `stage_isolation` + half/quarter/odd-edge 11/11 PASS; `PG03 shells_and_lantern` `lantern_receiver_wall` FLIP improved `0.0532 → 0.0480` and bias `+4.3% → +2.9%` (raw 32f 1-spp SSIM `0.8242` reflects exact un-denoised metallic lantern cap reflections).
  - Visual suites via `zen_test.py`: **`PG06 sponza_wall_flicker` 9/10 PASS** (**`sponza_lantern_floor_shadow` 100.0% PASS**; `sponza_wall_flicker_moving` `2.14/255` matches `cache=none` `2.14/255`), **`PG06 light_move_toggle` 1/1 PASS** (`settle=13f`, `motion_peak=0.00062`), **`PG06 reflection_motion_1080p` 2/2 PASS**, **`PG07` 12/12 PASS**, `PG02` 10/15 (exact pre-existing parity), `PG03` 18/75 (all 10 native 1080p/optimal views PASS; exact pre-existing `reblur=false` parity).
  - `PG08` (`zen_test.py run --tier perf`): **3/3 PASS** (`37.3 s`).
  - **Final 4K Bistro Nsight GPU Trace ABBA (`3840×2160` render/fb/GI, windowed, hardware, threaded RHI, async-compute off, ReSTIR on, REBLUR+TAA on, base clocks, Driver `621.47`, 12 warmed frames after 32)**:
    - `none`: GPU frame `48.129 / 48.602 ms` (avg `48.366 ms`, p95 `48.279 / 49.050 ms`), shading `21.099 / 21.021 ms` (`Diff 9.99/10.25`, `Spec1 9.12/8.65`, `SpecL 1.98/2.12`).
    - `hash-grid`: GPU frame `42.092 / 43.710 ms` (avg `42.901 ms`, p95 `45.830 / 43.960 ms`), shading+cache `16.432 / 16.745 ms` (`Diff 8.10/7.95`, `Spec1 6.96/7.43`, `SpecL 0.60/0.60`, `Upd 0.73/0.73`, `Rsv 0.030/0.029`).
    - Net 4K Bistro savings preserved: **`-5.47 ms (-11.3%)` whole GPU frame** and **`-4.47 ms (-21.2%)` shading+cache** while eliminating metallic/glossy directional bias and restoring 4K Sponza crossbar shadow to `100.0%`.

## Post-M6 review

### Rendering and ownership

- `GIRenderer` prepares hardware visibility. `GIRadianceSetupFeature` publishes `GIRadianceInputs`. `PerPixelGI` still owns receiver sampling and hit lighting. The cache grid indexes world-space samples. No voxelized geometry is used to trace GI rays.
- `GIRuntimeSettings::lighting` holds `GISettings`. `RenderAlgorithm::eRayTracedGI` and `RenderOption::eRayTracedGI` retain their numeric values. ZenApp reports `ray-traced-gi`. Read both config prefixes, write `gi_*`, preserve `--gi-*` and the archived `.zenrender` object name. Retired normal bias has no runtime effect.
- `PerPixelGI::Prepare` invalidates stored environment-source dispatch arguments when the extent changes. The fixed cache allocation survives. `HybridGIRenderer` binds the current projection for invalid motion and publishes the previous camera only on submission.
- Each slot uses a 31-bit total plus a directional flag. At most three deposits per update block fit with room to spare. The producer and the outgoing hit check use the same 0.5 metallic and 0.4 roughness cutoffs, including the transformed metallic-roughness texel. Mixed cells reject outgoing reuse. On a return to diffuse, the outgoing signal starts fresh. The independent irradiance signal retains its valid history. Bounce-2 and bounce-3 resampling respect outgoing eligibility too.
- The remaining approximation on eligible rough dielectrics needs a quantitative Lambert-only ReSTIR reconnection check. The matched-seed directional probes measure image error and cannot establish estimator unbiasedness.

### Verification contract

Run `build/venv/Scripts/python.exe ZenTest/Runner/zen_test.py run --tier visual --playground PG06 --view-filter radiance_cache_1080p`. Append a colon and a comma-separated list such as `m6_regressions,stage_isolation` to select suites.

- Compare 1920×1080 linear frames to matching native references, including the Light 2 isolation test. Each required specimen must have a usable mask. The PG02 overview uses a 62° vertical field of view so the ceiling is visible in both renderers. For a nested transparent shell, use the inner shell's projected mask through transmissive layers while preserving opaque occlusion.
- Stage isolation checks image and energy limits. The point-lit Cornell scene uses Mitsuba depth 3 for first-hit lighting and depth 12 for multi-bounce cache runs. Keep spatial reuse on when adding REBLUR and TAA. No tolerance changes.
- Exercise both accumulation implementations at 65,535, 65,536 and 65,537 deposits. Verify clean staging, mixed-to-diffuse history, submitted resize in both directions, and a declined resize with a different projection.
- The previous 4K timing record predates these shader changes. Reassess cost only after image qualification.

### Release verification on 2026-12-26

Release ZenApp SHA-256 was `1139c63645cb5cb9181f69029ec8faa53150476ca58858bb50c53b79d2abe7a3`. Use `build/venv/Scripts/python.exe ZenTest/Runner/zen_test.py run --tier pr --playground PG06 --view-filter radiance_cache_1080p` to repeat the PR checks and all eight native suites. The visual scope is the cache qualification suite in PG06. It includes material, Cornell and transmission cases from PG03, PG02 and PG07.

| Check | Outcome |
| --- | --- |
| Release builds | ZenApp, editor and affected tests built successfully. |
| Policy and CTest | Both PR policy scripts passed. All 20 unit and 12 GPU targets passed. The RenderCore unit suite passed 618 cases without leaks after correcting the test upload and teardown lifetimes. |
| Focused RenderCore GPU matrix | 24/24 passed across inline and threaded execution with async compute off and on. Includes resize, declined camera change, dense deposits and CAS versus hardware float atomics. |
| Native M6 regressions | 3/3 passed. The wall, niche and mirror measured zero residual light on frame 37 without a global reset. Against fresh shading, the mixed textured bay's mean diffuse difference was -0.6% raw and -0.2% with temporal ReSTIR. The specular difference was -2.4% in both runs. |
| PG03 materials | 9/14 passed. Both nested glass masks and both isolated Light 2 checks passed. The lantern wall, rough metal, clearcoat and anisotropy missed SSIM. Polished metal missed the local error limit. |
| PG02 Cornell | 3/12 passed. Nine warm regions missed SSIM, including the now-visible ceiling. All required masks were present. |
| PG07 transmission | 2/2 passed. Direct transmission and the polished mirror both preserved the expected RGB ratios of 1, 0.5 and 0.25. |
| Isolation and camera return | 4/6 passed. The thin divider passed. F130 differed from F30 by 11.8% in both the normal and rebased runs, against a 6% limit. |
| Lighting and motion | 5/6 passed. The brightening step reached 4.5% at F41 against a 50% minimum and 86.1% at F64. Dimming, offscreen changes and the sliding blocker passed. |
| Combined stress | 3/5 passed. The three raw paths passed their energy and edge-return checks. With ReSTIR, REBLUR and TAA, reflected edge errors reached 5.96 px for camera motion and 11.04 px for combined motion against a 4 px limit. The latter also missed the mirror energy and jitter limits. |
| Stage isolation | 7/11 passed. Fresh-only and ReSTIR-only energy errors were 18.95% and 18.94% against the depth-3 reference. Cache-only and cache with temporal ReSTIR missed SSIM. Spatial reuse, then REBLUR and TAA passed the static ladder. Sampling-rate tests included an extra 1918 x 1078 partial-block edge case. |

**PR result** — Visual qualification failed with 36/59 checks passing. The run used native 1920 x 1080 comparison images and left no frame dumps. Report location in this checkout is `build/checks/zentest/pr-20261226-070454/visual/report.html`. Prior acceptance claims do not apply to this build.

**Investigation order**

1. Match point-light visibility, path depth, throughput and exposure in the uncached Cornell render and reference. The observed energy deficit precedes temporal reuse. Verify the reference contract before assigning a renderer cause.
2. Recheck raw material and Cornell errors with matched path contributions. Separate structured error from sampling noise without changing thresholds. Reproduce the cut and brightening cases with cache reads, deposits and reset reasons isolated.
3. Compare the same moving reflection through temporal ReSTIR, spatial reuse, REBLUR and TAA one stage at a time. Determine the first stage introducing the edge displacement before changing history policy. The static ladder alone cannot establish that.
4. Keep performance work deferred until the correctness gates pass.

### Remaining work at the post-M6 review

- **Invalidation contract entering Phase 7**:
  - Global `geometry_or_opacity` reset and `RadianceCacheLightingPolicy` discontinuous-light reset remain active; unvisited stale-epoch indirect leakage is fixed (`0.00000` on `6.1B`).
  - Open for Phase 7: (1) selective invalidation for moving blockers/reflectors with stationary background (note: Zen's current 32-bit hashed `keys[slot]` cannot invert back to world cell coordinates, so Phase 7 must compare forward cell enumeration over old/new/swept bounds + affected illumination region against recoverable spatial metadata, keeping conservative full reset when unbounded); (2) pre-resolve first smooth-changed frame (`6.1A` F31) and responsive/static split vs continuous gentle motion.
- **Downstream items carried to Phases 8–9 / 11**:
  - `Seq 6` `camera_only_integrated` (`6.33 px` reflected centroid lag) and `combined_integrated` (`14.65% / 10.35 px`) + `6.5B` REBLUR smooth-occlusion lag (`12.60` vs raw `5.26` at F40) + `PG03` polished-sphere shimmer → Phases 8–9.
  - 4K Bistro subgroup divergence (`25.9–26.9%` full 32-lane warp bypass despite `75.4%` lane early-out, `0.0%` on `SpecLast`) → Phase 11.
- Keep the [Phase 7 handoff](GIVerificationRoadmap.md) open pending triage of the native image failures.

### Native checkpoint on 2026-12-26

The [updated roadmap handoff](GIVerificationRoadmap.md#phase-6-native-checkpoint) and [shared pass inventory](GIFrameArchitecture.md#phase-6-checkpoint) supersede the post-M6 results above for the current worktree. The following distinctions matter when repeating M6.

* A pure camera cut preserves compatible world cells. The two dolly returns measured 4.7% versus the earlier 11.8%. The 6% limit is unchanged.
* A common positive gain on exclusively analytic illumination can rescale both world signals before the first lookup. On 4A, brightening reached 97.1% on F41 and 101.9% on F64. Dimming reached 100% on F41. The corresponding offscreen recovery on 4C reached 98.7% and 100% on F42.
* **6.1b refresh ordering.** On a non-reset change without an exact rescale, [PerPixelGIFeature](../../ZenRender/Source/Features/GI/PerPixelGIFeature.cpp) records the trace outputs first, then the existing update and resolve, then both shade consumers. This changes the dependency through the cache from a write after readers to a read after resolve. Full-rate inline shading and all queued reflection strips share that edge. The frame still contains one bounded update and one resolve. Stable lighting, exact gains and resets keep the previous order.
* **Reuse during motion.** Refresh always evaluates direct visibility again. If light IDs, support, orientation and flux agree and translation over the four-frame responsive window is smaller than the finest cache cell, preserve indirect feedback. Drop outgoing reuse, limit the history window and expire unvisited cells after four moves. Faster motion rolls the epoch. Environment, geometry and opacity invalidations still take precedence. A sub-cell shadow edge can still invalidate an approximation. This is a bounded policy for smooth transport, not a visibility guarantee.
* **Fixed camera.** In the [registered native replay](../../build/checks/gi-roadmap/sample4.log) on `5f4bd10e`, a 0.05 mm pulse and return changed the wall, niche and mirror means by at most 0.84% on F33. The F34 trap step left all three at zero without a reset. Previously the wall retained 6.330 of 7.498. Against a matched held pose the largest error at 5 mm/frame fell below 1.74%. On the reverse transition the wall reached 3.352 on F34 and 6.824 on F40 against about 7.44 after convergence. [Controls, commands and limitations](../../build/checks/gi-roadmap/motion2/cache.md).
* The ceiling emission path in the uncached reference, glTF shadow offset, coat guide, bounded mirror continuation and sparse root schedule changed. That checkpoint used exporter version 16. Current comparisons require matching transport keys and version 17, including the scale-aware offset for BSDF continuation. Keep the short raw windows and the independent thresholds.
* The current measurements do not certify arbitrary motion, camera rebasing, all raw materials or the performance of the altered trace budget. The historical 4K measurements apply to their original implementations.

### Phase 10 consumer review

The [shared inventory](GIFrameArchitecture.md#phase-10-qualification) includes a forward fragment reader. [BindGlassLighting](../../ZenRender/Source/Features/GI/HybridGIRenderer.cpp) binds the existing read-only cache for full hardware-shadow glass. A disabled cache binds a valid placeholder and publishes zero stride. A matching opaque hit uses the screen lighting. A reflected endpoint may reuse eligible outgoing radiance. For an unmatched refracted diffuse hit, adding even plane-filtered irradiance/π from the grid caused a visible time-varying error. Removed this path after the [matched reversal controls](GIVerificationRoadmap.md#glass-reversal-control). The uncovered indirect energy remains unresolved.

On a refresh, update and resolve precede both GI shade readers. Otherwise resolve waits for their prior-state reads. Both orders publish to glass in this frame. Preserve the resolve write to fragment read and the fragment read to next write when changing queue placement. The existing compute access probes do not instrument the fragment lookup. [Source and binding audit](../../build/checks/gi-roadmap/gloss2/pass-decisions.md).

[Version 17 native comparison](../../build/checks/gi-roadmap/sample14-native/report.json) passed all twelve Cornell checks and all eleven stage checks. The first-hit and finite-bounce controls are independent of the material misses. This supports the tested cache policy. It leaves the forward glass approximations and general dynamic qualification open.
