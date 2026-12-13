# ZenRHI refinement plan and results

**2026-12-12 · Implementation complete.** Keep the existing Core/Vulkan split. The review found problems with shared storage, submission order, error reporting and repeated work. Each had a clear owner in the existing design. The changes leave GI algorithms, shaders, quality settings and GPU resource barriers intact.

The most repeatable performance results are fewer allocations during unchanged draws and small submissions, and removal of a synchronous viewport query. The frame measurements below do not establish an overall speedup. **The [PR run](#verification-record) still fails visual checks in PG03–PG05.**

## Design rules and scope

Apply the [project rules](../AGENTS.md#graphics-design-and-ownership), [calling-thread contract](../ZenRHI/ProgrammingGuide.md#calling-threads) and [resource and submission contracts](../ZenRHI/Include/ZenRHI/README.md). The global C++ standard covers ownership, readable abstractions, validation, resource costs and desktop GPU execution. In this pass the boundaries are as follows.

| Owner | Responsibility |
| --- | --- |
| RenderCore | Rendering policy, graph dependencies and frame scheduling needs. Use the narrowest query that answers the question. |
| ZenRHI Core | Portable recording inputs, retained command data, ordered execution and results. |
| Vulkan backend | Native limits, translation, queue order, submission and safe resource retirement. |
| Window owner and viewport | The host coordinates resize and surface replacement. The viewport publishes recreation state and protects native access. |

Start in the existing types. Extract a shared rule or an invariant when it removes duplication or makes ownership explicit. Keep separate state for different facts, such as what a shader needs and what a command buffer has bound. Keep CPU recording lifetime, submission acceptance and GPU completion distinct.

This pass supersedes the November refinement work in ZenRHI `82dfd97` and `13c993d`. The earlier plan is available with `git show b46f985d:Docs/ZenRHIRefinementPlan.md` in ZenEngine. The [production enhancement plan](ZenRHIEnhancementPlan.md) remains separate.

## 1. Make existing contracts reliable

### 1.1 Protect final release

Inline mode allows [final release](../ZenRHI/Include/ZenRHI/RHIResource.h) on the releasing thread. Two threads could return different resources to the same unprotected free list. [VulkanRHI](../ZenRHI/Source/Vulkan/VulkanContext.cpp) now enables the [paged allocator's existing synchronization](../ZenFoundation/Include/ZenFoundation/Memory/PagedAllocator.h). Destructors and driver calls stay outside that lock. The audit also checked VMA synchronization, memory accounting and RenderDevice destruction tracking. Producers still have to stop before device teardown.

The [sampler regression](../ZenRHI/Tests/VulkanUploadIntegrationTests.cpp) runs four rounds with four releasing threads and 32 samplers per thread. It checks uniqueness of live slots and the allocation balance after flushing deferred cleanup in both modes. The Windows/MSVC run had no race detector. The synchronization contract and the stress test address different parts of the risk.

### 1.2 Preserve direct submission order

[Vulkan submission](../ZenRHI/Source/Vulkan/VulkanCommandList.cpp) used to drain by queue enum. On an aliased native queue this could put a compute consumer ahead of its transfer producer. The backend now translates the complete span before submission, rolls back a failed translation and submits consecutive logical queue runs in caller order. A [list range](../ZenRHI/Source/Vulkan/VulkanTranslatedBatch.h) owns its transaction identifier. It records the accepted serial before a later visit can recycle workloads.

Rejection before acceptance is retryable. After an accepted prefix, a failure stops submission and retains its receipts. The backend discards work that never reached a queue and preserves uncertain ownership until teardown. Empty flushes, pending work, signal-only boundaries, inactive queue progress and distinct logical timelines remain supported. The context factory rejects invalid queue types before they can reach the queue table.

[Aliased queue tests](../ZenRHI/Tests/VulkanAliasedQueueIntegrationTests.cpp) exercise direct and grouped transfer → compute and compute → transfer → compute sequences, native order, serials and readback. A malformed later list causes zero submits. A rejected second run leaves only the first receipt.

### 1.3 Validate before consuming inputs

[Core recording](../ZenRHI/Source/Core/RHICommandList.cpp) checks attachment capacity before retaining resources. It preserves the malformed count for rejection. [Vulkan parameter validation](../ZenRHI/Source/Vulkan/VulkanDescriptorSetState.cpp) checks the supplied byte range, reflected single uniform-buffer binding and block size before writing values or reserving bindless slots. Valid partial writes still work.

The [attachment](../ZenRHI/Tests/VulkanAttachmentIntegrationTests.cpp) and [binding](../ZenRHI/Tests/VulkanBindingIntegrationTests.cpp) regressions cover recorded and raw paths, malformed counts, truncated and oversized values, and mixed invalid-value/valid-bindless batches. They verify no native begin, stale dispatch or leaked reservation and a successful retry after discard.

### 1.4 Preserve executor diagnostics

[The executor](../ZenRHI/Source/Core/RHICommandListExecutor.cpp) returns submission status and cause together internally. The submitting owner retains the last direct result. A successful retry clears it. Group and frame tickets retain their own causes, and the first terminal error remains independent. The counter getter and thread metrics now read the same backend counters. [Injected failures](../ZenRHI/Tests/RHIExecutorTests.cpp) check the exact native cause and recovery. The counter comparison runs with a quiescent worker.

## 2. Simplify frequent operations

| Change | Invariant and verification |
| --- | --- |
| 2.1 [Resolve descriptor lists once](../ZenRHI/Source/Vulkan/VulkanDescriptorState.h) | Descriptor state owns the sets and offsets. Binding borrows them after a successful flush. Command-buffer binding history, generation checks, cache revisions and pool retention remain independent. The [1,000-draw regression](../ZenRHI/Tests/VulkanRecordingIntegrationTests.cpp) checks allocation stability and one native bind. Resource changes, offsets, new workloads, eviction and readback retain integration coverage. |
| 2.2 [Read shader stage flags directly](../ZenCore/Source/Graphics/RenderCore/V2/RenderGraph.cpp) | Pass validation, variants and graphics pass creation use [`GetStageFlags()`](../ZenRHI/Include/ZenRHI/RHIResource.h). Specialization still uses an owning description. Incompatible stages and variants remain rejected. |
| 2.3 [Publish viewport state](../ZenRHI/Source/Vulkan/VulkanViewport.cpp) | Acquire, present, suspension and resize publish ready, recreate or suspended state. Steady-state queries read it atomically. A deferred extent probe protects the native pointer against inline replacement. Actual resize still drains work. A worker gate checks that a query completes before the worker resumes. Tests also exercise inline readers, zero extent, same-size restoration, surface loss and independent windows. |
| 2.4 [Bound submission scratch](../ZenRHI/Source/Vulkan/VulkanQueue.h) | Small submissions use four inline elements per temporary list. Larger batches reserve storage before linking native pointers. Successful runs no longer discard empty queues. The backend still advances inactive queues and handles rejection and aliases. |

## 3. Put test state and checks with their owners

- [FakeRHI](../ZenRHI/TestSupport/Include/ZenRHI/TestSupport/FakeRHI.h) keeps reflection data on the fake device. The fixture owns a synchronized destruction log that outlives deferred cleanup. Only tests that use the [Win32 message window](../ZenRHI/TestSupport/Include/ZenRHI/TestSupport/RHIMessageWindow.h) include it.
- ZenRHI now exercises [native viewport behavior](../ZenRHI/Tests/VulkanViewportExecutorTests.cpp), [reported device limits](../ZenRHI/Tests/VulkanCapabilityIntegrationTests.cpp) and the [validation hazard probe](../ZenRHI/Tests/VulkanValidationProbe.cpp). Surface errors use the provider interface. The private viewport test friend was removed.
- [PresentationAndBindlessGPUTest](../ZenTest/RenderCore/CMakeLists.txt) no longer includes private Vulkan sources. It keeps window ownership, graph and scene behavior, color readback, and the non-aligned voxel readback. Direct native tests remain where they can expose distinct failures.

There was no contract that justified another `DynamicRHI` split, a forwarding layer or a merger of lifetime systems. Micromap alignment, resource factory validation and shader creation error fidelity remain separate review topics. [RenderCore already checks the micromap address](../ZenRender/Source/Scene/SceneOpacityMicromap.cpp).

## Verification record

The reviewed bases are ZenEngine `d9ee47a1`, ZenRHI `d647e2b`, ZenTest `6992f59` and ZenFoundation `48910036`. The engine pins ZenRHI `707e843` and ZenTest `f2a16e6`. The following identifiers are SHA-256 prefixes of cumulative local patches before the commit review. Local logs, patches, file hashes from that run in `final-revisions.json` and captures are under `build/checks/zenrhi-refine-1212/`.

| Step | ZenRHI patch | Debug and Release evidence |
| --- | --- | --- |
| 1.1 | `9965ee2554d0` | `*-11` concurrent release in two modes and separate serial cost probes |
| 1.2 | `fc42fc30c300` | `*-12` 16 ordering, receipt and rejection cases |
| 1.3 | `a603118421d2` | `*-13` 49 recording and binding cases |
| 1.4 | `4bcecc4e8d37` | `*-14` 8 executor and 2 native cases |
| 2.1 | `61e334b7540d` | `*-21` 53 passed and one device-dependent skip |
| 2.2–2.4 | `80f1a8e20a16` | `*-22`, `*-23`, `*-24` respectively cover 10 shader, 67 viewport and 32 submission cases. Host patch `6fefa5ed3767`, ZenTest `6c79d093a246`. |
| 3 and final checks | `2aad0a639269` | `*-31b` 152 Core and 664 RenderCore cases. `*-32` 37 affected GPU tests. Final ZenTest patch `def141f2418f`, host code unchanged since 2.4. |

**Review baseline.** Six swapchain cases initially failed with RTSS active. Disabling implicit layers alone did not isolate them. With RTSS closed, all eight selected Release CTest targets passed. The baseline had 151 Core, 82 Vulkan unit, 354 Vulkan integration, 664 RenderCore, 1 ownership and 71 presentation/bindless passes. See `build/checks/zenrhi-review-d647e2b-1212/` for the initial failures and reruns. The overlay remained closed for the following checks.

**Final checks.** Both configurations built with MSVC. All five ZenRHI targets passed in each, including both public API checks. Each had 152 Core and 82 Vulkan unit passes. Integration passed 378 cases in Release and 377 in Debug. The non-strict shutdown test is Release-only. Both skipped the same sampler-limit case because this GPU supports the fixture's 65 samplers. Synchronization validation detected the deliberate write-after-write hazard once in each run and the corrected case passed. The expanded Release host checks passed 664 RenderCore, 1 ownership and 56 presentation/bindless cases after moving backend coverage.

**Commit review.** Repeating the validation probe in one process exposed a cumulative hazard count. The test now checks the increase for each pair of clears. Direct and grouped submissions use distinct readback patterns. An inline reader checks the deferred native extent before the next resize. The draw test checks allocations in warm-up only. All 39 selected cases passed three shuffled iterations per build (seeds 719–721), then all five ZenRHI targets passed again in both builds. See `precommit-review/` and `precommit-fixes/`. The later formatting pass changed only whitespace.

The expanded PR run passed policy checks, all 17 unit targets and all 11 GPU targets. The final test-only edits to window ownership, surface loss and binding assertions were rebuilt and rechecked in both configurations. Each passed all 53 selected cases. PG08 passed all three 1920×1080 budgets. Median GPU pass sums were 6.05, 8.35 and 4.70 ms for ManyLights, NormalMappedRoughGlossy and ThinGeometryOverlap respectively, each with a 3,562 MiB allocation peak. GPU pass sums can include overlapping work.

**The PR tier remains red.** Visual checks passed 124 of 163. Preserve the existing thresholds. The material, reflection and shadow oracle failures remain visible in `pr/visual/report.html`.

| Playground | Refined passes | Original-code control passes |
| --- | ---: | ---: |
| PG01 furnace energy | 22/22 | — |
| PG02 Cornell multi-bounce | 14/14 | — |
| PG03 materials | 41/71 | 42/71 |
| PG04 specular reflections | 6/14 | 7/14 |
| PG05 HDR sun and shadows | 12/13 | 12/13 |
| PG06 temporal stability | 18/18 | — |
| PG07 transmission and media | 11/11 | — |

To isolate the three failing playgrounds, the canonical ZenApp was rebuilt with a clean ZenRHI `d647e2b` checkout via `ZEN_RHI_SOURCE_DIR` and the original `RenderGraph.cpp` from ZenEngine `d9ee47a1`. The control used the same test runner, shaders, packages, environments, setup, arguments and camera matrices for all 91 captured frames. The regular checkout and build configuration were restored afterward. See `control/control-inputs.json`, `control/sources.log`, `control/visual/report.json` and `visual-comparison.json`. The regular PR and control executable SHA-256 prefixes were `83057f032036` and `bc0688c3ad1d`. The runner's Git metadata describes the workspace, so use the recorded source paths to identify the control.

The control reproduced 37 of 39 failed checks. Pixel values varied on repeated runs. The two differing checks were PG03 `transmission_bays/kloofendal_sun/slab_closed_beer` and PG04 `roughness_ladder/studio/sphere_r40`. Four additional runs per version of each view reproduced both failures on the original code. The following results include the initial comparison and those four repeats on each side. See `repeat-metrics.json`. The repeat binaries were `2b28c909a0b6` (original) and `d4b027654b87` (refined).

| Check and threshold | Original median (range), passes | Refined median (range), passes |
| --- | --- | --- |
| Slab FLIP p99 ≤ 0.3000 | 0.31253 (0.26729–0.49840), 2/5 | 0.31547 (0.29059–0.32291), 1/5 |
| Sphere FLIP mean ≤ 0.0950 | 0.09809 (0.09499–0.09896), 1/5 | 0.10032 (0.09845–0.10105), 0/5 |

Every failed check occurred on the original implementation in at least one run. That does not establish equivalent image quality. The sphere median rose by 0.00223 and its ranges overlap only slightly. With five samples per side a small regression remains possible. Keep this visible in future image comparisons. No GI changes or threshold adjustments were made to clear the suite.

After the last control run, the Release build was restored to the regular ZenRHI checkout and the updated RenderGraph. The restored executable hash starts with `7dc7c11d9007`. Both public API checks, 17 executor cases, 29 focused Vulkan cases and all 664 RenderCore unit cases passed on the restored build.

## Measured costs

Release CTest probes measured the operation being changed. The timing probes were removed after measurement. The allocation regression stays in the draw test. Tracked allocations refer to the Zen allocator. Other allocators and driver memory are outside that count.

| Operation | Before → after | Interpretation |
| --- | --- | --- |
| 999 identical draws after the first draw | 1,998 descriptor-list allocations → 0 | Eight samples. Two baseline samples also counted an allocation from the timing vector. The permanent check scans counters only during warm-up. Each of the seven timed samples records 1,000 draws. Both versions bind descriptors once per sample. |
| 10,000 stage-only reads | 2,077.8 → 5.7 µs | Seven samples, ranges 2,045.5–2,191.9 and 5.6–5.7 µs. The optimizer may hoist the plain read. This measures avoiding an owning description. |
| 1,000 unchanged viewport queries | Threaded 17,492.5 → 1.1 µs, inline 1.5 → 1.1 µs | Seven samples. Threaded ranges 14,650.6–21,889.1 and 1.1–1.4 µs. Inline ranges 1.4–1.8 and 1.1–1.5 µs. The worker gate verifies the absence of a round trip independently. |
| Preparing 48 small native submissions | 432 allocations → 0. Median 1.3 → 0.5 µs per call. | Ranges 0.8–2.3 and 0.2–1.3 µs. Same 48 calls spanning one or two submit infos, with and without waits. Timing ends before `vkQueueSubmit`. On a successful single run, three progress collections remain and three empty-discard collections are gone. |

For allocator synchronization, ten warmed batches of 128 samplers gave these medians and ranges in µs, including release flush. Variation overlaps. The lock protects correctness and adds no device wait.

| Mode | Create before | Create after | Release before | Release after |
| --- | ---: | ---: | ---: | ---: |
| Inline | 300.1 (297–311) | 308.8 (299–367) | 76.4 (76–81) | 76.5 (76–83) |
| Threaded | 1,423.6 (1,335–1,834) | 1,457.1 (1,374–1,726) | 114.2 (112–121) | 116.9 (112–226) |

## Matched ZenApp captures

The [profiling workflow](../AGENTS.md#profiling-workflow) used the canonical Release `ZenApp.exe` on Windows 11, Ryzen 9 9950X3D, RTX 5080, driver 621.47 and Nsight Graphics 2026.3.1. [profile_hybrid_gi.py](../Tools/profile_hybrid_gi.py) recorded two runs per configuration on each side. Each run warmed 192 frames and measured 48. All 16 captures verified fullscreen 3840×2160 framebuffer, render and GI extents, threaded RHI, hardware ray tracing, active GI and the requested async state. GPU culling and fixed step were enabled. VSync, validation and UI were disabled. Nsight requested base clocks.

- Material uses PG03 `metals_specular__kloofendal_sun.zenrender` (setup hash `9af6ca876f89`). The initial overview setup lacked its environment asset and did not produce a measurement.
- Sponza uses PG06 `sponza_wall_flicker/wall.zenrender` (setup hash `e6359ec0d94c`).
- The executable hash prefixes were `cf9fbc32192f` at baseline and `c98208716bd1` after 2.4. The test moves, private test friend removal and invalid-context guard came afterward. All matched pairs used the same setup, camera, environment, package, compiled shaders and profiler. Each capture folder contains `application-command.json`, `command.json`, `inputs.json`, `summary.json`, the worker log and GPU Trace. See `comparison.json` and `queue-health.json` for per-run data.

**GPU frame time in ms.** Each cell gives run 1 / run 2. Two repeats expose variation but cannot establish small effects.

| Workload | Median before | Median after | p95 before | p95 after |
| --- | ---: | ---: | ---: | ---: |
| Material, async on | 81.102 / 83.519 | 80.588 / 82.155 | 88.203 / 90.264 | 90.731 / 87.782 |
| Material, async off | 81.794 / 81.949 | 81.849 / 81.686 | 88.481 / 88.459 | 85.401 / 89.386 |
| Sponza, async on | 23.017 / 22.908 | 22.921 / 23.049 | 23.954 / 24.726 | 23.764 / 23.792 |
| Sponza, async off | 24.542 / 24.295 | 24.075 / 23.932 | 26.524 / 25.026 | 24.754 / 25.454 |

**CPU time in ms.** Ranges are the two run medians before → after for frames 193–240. Graph execution is the host-side measure. Worker translation, native submission and waits are separate timers. They can overlap with host work. Median caller-blocked time was zero throughout. CPU load was not isolated during export and tests, so small CPU differences remain uncertain.

| Workload | Graph execution | Worker translation | Native submission | Worker waits |
| --- | ---: | ---: | ---: | ---: |
| Material, async on | 2.60–2.64 → 2.56–2.63 | 1.20–1.30 → 1.15–1.74 | 0.16–0.19 → 0.16–0.25 | 69.03–69.35 → 67.57–70.85 |
| Material, async off | 2.68–2.69 → 2.63–2.67 | 0.93–0.98 → 0.96–1.31 | 0.071–0.072 → 0.070–0.106 | 70.95–71.12 → 70.02–71.01 |
| Sponza, async on | 4.20–4.40 → 4.09–4.12 | 1.21–1.36 → 0.97–1.14 | 0.17–0.21 → 0.14–0.17 | 9.83–9.94 → 10.33–12.74 |
| Sponza, async off | 4.71–4.84 → 4.73–4.78 | 0.96–1.49 → 0.85–0.86 | 0.083–0.126 → 0.060–0.062 | 6.99–12.62 → 13.84–14.19 |

Worker idle time also varied. On Sponza with async off it fell from 10.30–16.29 to 9.06–9.12 ms as wait time rose. The GPU frame medians stayed below the baseline in that pair. There is no consistent frame-time gain across all four configurations.

**GPU work and overlap.** Schedule group counts stayed at 11 for Material and 13 for Sponza with async on, and one with async off. Material's dominant `ForwardTranslucent` median stayed within 36.3–37.0 ms. Sponza's `ScreenProbeGather` remained at 2.36 ms with async on and 2.40 ms off. In one after run, the longest Sponza marker shifted from `GlossyShadeHits` to `GlossyTraceHits` while whole-frame timing remained similar.

For Sponza with async on, median sync/async compute activity was 55–56% / 81–83% on both sides. DRAM throughput stayed at 31–32% of sustained peak. Median semaphore-acquire stalls spanned 80–104k / 25–58k cycles before and 78–96k / 35–50k after. These counters are consistent with retained overlap. The export has no exact per-queue gap intervals. Async-off Sponza retained 46–47 counter samples per run. Nsight dropped periodic samples in Material, leaving 12–13 per run. Its frame and pass timing exports are complete. Exclude its partial counters from conclusions about queue utilization.

**Memory.** VMA device-local block usage and peak stayed at 6,363.2 MiB for Material. Seven of eight Sponza runs were at 12,484.9 MiB. One after run with async off reached 12,588.9 MiB by frame one (+104 MiB) and ran at 11,716.9 MiB (−768 MiB) throughout the measured window. No matched run reported VRAM demotion. These are allocator counters and a driver snapshot, with different scopes.

Two additional matched Sponza captures with async off used the restored build (`d4b027654b87`) and the same inputs. Both held 12,484.9 MiB from frame one through the measured window. Medians were 24.040 / 24.168 ms and p95 was 24.874 / 26.127 ms. The higher startup peak did not repeat. Its cause remains unverified. These two checks are separate from the 16-run comparison.

## Repeat the checks

Use the local MSVC build directories with subproject updates disabled. Build the affected consumers in both configurations, keep the overlay state consistent and run the labeled suites from the engine root. Preserve the validation probe and all existing image and budget thresholds.

```powershell
$build = 'build/x64-windows-msvc-release'
$python = 'build/venv/Scripts/python.exe'
$env:ZENTEST_GPU_FULL_MATRIX = '1'
ctest --test-dir $build -L 'unit|gpu|policy' -R '^ZenRHI' --output-on-failure
ctest --test-dir $build -L 'unit|gpu' -R '^(RenderCoreUnitTest|ResourceOwnershipTest|PresentationAndBindlessGPUTest)$' --output-on-failure
& $python ZenTest/Runner/zen_test.py run --tier pr --playground all
& $python ZenTest/Runner/zen_test.py run --tier perf
```

For a matched trace, pass the chosen setup and a fresh output directory to the profiling script. Repeat with `--async-compute 0` and keep both runs per configuration.

```powershell
& $python Tools/profile_hybrid_gi.py --setup $setup --backend hardware --output $output --frames 48 --start-after-frames 192 --async-compute 1 --worker-timing --width 3840 --height 2160
```

Follow the [submodule workflow](../AGENTS.md#submodule-workflow) when publishing. No release or GI redesign is part of this pass.
