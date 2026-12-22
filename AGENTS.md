# C++ preferences

1. Use one return statement per function, at the end. Void functions may omit it.
2. Use explicit types; `auto` is allowed only for iterator types.
3. Use lambdas only when necessary and keep them short. Use named functions for long logic.
4. Prefer project containers, including `HeapVector`, over standard-library equivalents where suitable.
5. Format C++ with the project's `.clang-format`.
6. Reuse existing code or extract shared logic to reduce duplication.
7. Do not throw exceptions for error handling. Use status results, logs and assertions as appropriate, and stop invalid execution paths explicitly.
8. Keep tests focused on observable behavior, important invariants, and concrete regressions. Extend an existing test when it covers the same behavior. Add a case or test at another layer only when it can catch a distinct failure. Skip trivial checks and assertions that merely restate the implementation.

# Graphics design and ownership

- Keep rendering policy and pass declarations in RenderCore. ZenRender owns graph dependency analysis, queue planning and graph resource lifetimes. ZenRHI Core owns portable recording and the executor's scheduling contract. The Vulkan backend owns native translation, synchronization, submission and retirement. Fix a rule where its owner can enforce it for every caller.
- Prefer a small change to an existing component. Introduce a helper, type, file or template when it clarifies a responsibility, protects an invariant or removes shared logic. Keep the public API focused on caller needs and backend details private.
- Distinguish a recording's lifetime, native acceptance and GPU completion. Define who may mutate or release each resource in both inline and threaded modes. Check rejection, cancellation and teardown before changing ownership or synchronization.
- Target desktop GPUs. Use the RTX 5080 as a reference and respect the device's advertised limits. Review changes for work distribution, bandwidth, resource formats, queue overlap and synchronization. Compare CPU costs, GPU time, frame latency, VRAM and output quality separately when evaluating performance.

# Rendering & GI engineering principles

- For rendering and GI work, consult the relevant implementations in the local RTXGI and Unreal Engine checkouts at `E:\Dev\RTXGI` and `E:\Dev\UE5`. Verify any approach against ZenEngine's own data and rendering paths.
- Do not use brute-force fixes (such as high-spp inline ray loops in forward/fragment shaders or uncovered-pixel fallbacks) to hide GI or reflection variance/aliasing. Keep real-time tracing bounded-ray (e.g. 1–2 spp/frame) and converge through proper importance sampling, analytic/residual separation, and spatiotemporal denoising.
- Route opaque material specular lobes (including `KHR_materials_anisotropy`) through the shared GBuffer + `GlossyReflections` + `ScreenProbeSources` denoised pipeline instead of duplicating inline ray-tracing loops in forward shaders.
- Fix variance and energy bias at the mathematical source (unbiased VNDF/MIS sampling, analytic compact-source separation, physical energy conservation) rather than masking 1-spp noise behind arbitrary heuristic clamp constants or scene-specific workarounds.
- Never weaken ground-truth oracle thresholds or add scene-specific special cases to pass tests.

# Profiling workflow

- Run all application performance profiling through the standalone **ZenApp** executable with explicit startup arguments.
- Reuse `build/x64-windows-msvc-release/bin/ZenApp.exe` for application tests and profiling, rebuilding it in place as needed. Do not create per-run executable copies; retain hashes and capture metadata for provenance.
- Do not substitute `scene_renderer_demo`, an editor preview, or a renamed executable for ZenApp.
- Supply the scene/camera/render configuration using `--setup=<file.zenrender>` and use ZenApp startup arguments for run overrides. Do not temporarily edit `Data/engine.cfg` for profiling.
- Retain the executable identity, exact argument list, setup and input hashes with the capture. Record actual framebuffer and render extents, fullscreen state, backend and async-compute state.
- Capture Nsight performance traces at 3840×2160. Verify the actual framebuffer and render extents in the capture metadata.
- Use `Tools/profile_hybrid_gi.py` for Nsight Graphics GPU Trace captures. Historical demo captures are demo measurements and must not be presented as ZenApp results.

# Validation & testing workflow

- Run tests through CTest labels (`unit`, `gpu`, `visual`, `perf`, `policy`) or the unified orchestrator `build/venv/Scripts/python.exe ZenTest/Runner/zen_test.py`.
- Use `zen_test.py run --tier visual --playground all` (`PG01`–`PG07`) for rendering/GI correctness checks and `zen_test.py run --tier perf` (`PG08`) for micro-bench GPU/VRAM budgets.
- Run `zen_test.py run --tier pr` before landing rendering or RenderCore changes. Set `ZENTEST_GPU_FULL_MATRIX=1` to expand GPU tests across inline/threaded and async-compute matrix variants.
- Keep pure RHI/Vulkan tests in `ZenRHI/Tests/`, standalone graph tests in `ZenRender/Tests/`, engine/RenderCore/App/Editor tests in `ZenTest/RenderCore/` and `ZenTest/AppEditor/`, and visual/perf playgrounds in `ZenTest/Playgrounds/`.

# Submodule workflow

- Develop each submodule in its checkout under the ZenEngine root. Switch to its development branch before committing and push the branch to the submodule's own remote.
- Track the intended upstream branch in `.gitmodules`. Update ZenEngine's submodule pointers to the latest published commits on those branches.
- All sessions build from these checkouts. Keep unfinished experiments in a worktree or a separate checkout selected with `ZEN_FOUNDATION_SOURCE_DIR`, `ZEN_RHI_SOURCE_DIR` or `ZEN_RENDER_SOURCE_DIR`.
- Push ZenFoundation first, followed by ZenRHI and ZenAssetProcessor, then ZenRender, then dependent ZenTest and ZenSample updates. Push the ZenEngine commit that moves their submodule pointers last.

# Releases

- Every Zen repository shares one version, set by `project(VERSION …)` in each repository. Bump all of them in one sitting, then tag every repository with the same `vX.Y.Z`, in the push order above.
- Build a release from its ZenEngine tag with `-DZEN_UPDATE_SUBPROJECTS=OFF` so the pinned submodules are used.
