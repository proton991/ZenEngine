# Per-pixel ray-traced diffuse GI

**Phase 5D · [spatial reconstruction](PerPixelSpatialPhase5D.md)** · [Temporal reconstruction](PerPixelTemporalPhase5C.md) · [Raw convergence and correctness](PerPixelConvergencePhase5B.md) · [Separate per-pixel specular sampling](PerPixelSpecularPhase5A.md) · [Bistro review](PerPixelDiffusePhase5.md) · [Higher bounces](PerPixelDiffusePhase4.md) · [Receiver history](PerPixelDiffusePhase3.md) · [Single-bounce review](PerPixelDiffusePhase2.md) · [Raw Bistro signal](../../build/per-pixel-diffuse/views/raw-diffuse-11.png). The [initial report](PerPixelDiffusePhase1.md) records a historical experiment. Its screen-probe comparison is excluded from validation.

**End state** — ship one real-time GI implementation. Only after Codex validates the candidate technically and the user explicitly approves the same candidate in motion, make it the sole implementation and delete the superseded paths in step 6. [Phase 5](PerPixelDiffusePhase5.md) remains open after the whole-screen motion check failed. User approval is withheld. Until then the current default stays in place.

Build separate diffuse and specular estimators for the hardware RT pipeline. Trace one fresh direction from each visible diffuse receiver at native resolution. Reconstruct the resulting illumination using short, validated receiver history and a variance-guided spatial filter. Add persistent world-space lighting only if it improves higher bounces during motion. Keep the raw estimator inspectable with every form of reuse disabled.

The acceptance test is the moving Bistro café. The shiny patches must disappear at playback speed without losing contact shadows, flattening lighting, smearing thin geometry or leaving trails when the camera stops. GI must stand on its own with TAA off.

## Reference and evidence

Use the independently accumulated **RTXGI path tracer** as the sole image reference. Do not compare the candidate to legacy Zen GI or use its coverage, probe support, brightness, noise levels or reversal counts to select samples or define success. Use analytic invariants to check the estimator. Measure temporal stability directly on the new path.

The [available RTXGI pair](../../build/bistro-flicker/reference/pt7-1024.txt) uses 1920 × 1080, a 0.02-pixel turn, a uniform environment and disabled emissives. Zen’s secondary emissive switch leaves visible lamps, so use the [verified non-emitting material package](PerPixelDiffusePhase2.md#rtxgi-check) for matched total-color measurements. Use the [corresponding setup](../../build/bistro-flicker/reference/scene.zenrender) and [poses](../../build/bistro-flicker/reference/path.json) with the new method explicitly selected. The [raw café walk](../../build/per-pixel-diffuse/raw/zen.run.json) uses 2240 × 1260, a different camera, San Giuseppe HDR lighting and enabled emissives. The two datasets cannot be scored against each other.

Phase 1's archived raw frames 10–12 use frozen phase 0. With the new path's own validity and coverage masks, 276 of 5,822 tracked 8 × 8 blocks and 15 of 1,192 tracked 16 × 16 blocks reversed brightness. These describe the frozen sequence only. Normal playback must also exercise advancing samples.

The [Phase 1 reference run](../../build/per-pixel-diffuse/rtxgi-review/zen.run.json) used the RTXGI pair's setup with advancing samples 10 and 11 and Vulkan validation enabled. At the two poses, [mean scene-linear luminance](../../build/per-pixel-diffuse/rtxgi-review/metrics.json) was 6.35% and 6.44% higher in Zen than in the 1,024 spp RTXGI images. This measures full-frame total color. Different path depths, material response, antialiasing and sampling can contribute. Check energy partitioning in step 2 before drawing conclusions about diffuse bias.

## Scope and integration

- During evaluation, keep screen probes as the default and preserve saved setups, Compute, ray queries and the existing [pixel gather](ProbeFreeGatherPlan.md). That implementation couples receiver tracing to ReSTIR, cache seeding and its own denoiser. Its prior bright-block issue makes direct cache seeding of newly visible receivers a particular risk.
- Add one opt-in hardware method, provisionally `per-pixel-diffuse`. Use the [shared settings table](../../ZenCore/Source/Graphics/RenderCore/VoxelGISettings.cpp) and existing denoiser and world-cache reuse controls. Record the effective method, extent and enabled histories. Reject an unsupported explicit request with a diagnostic. Keep automatic selection unchanged.
- Replace the diffuse producer at the [gather boundary](../../ZenRender/Source/Features/GI/ScreenProbeGatherFeature.cpp). Today [PixelGatherFeature](../../ZenRender/Source/Features/GI/PixelGatherFeature.cpp) bypasses its trace when probes exist, while [GlossyReflections](../../ZenRender/Source/Features/GI/GlossyReflectionsFeature.cpp) relies on probe resources. Separate diffuse selection from specular preparation. Phases 1–5 retained probe lighting for reflections. Phase 5A supersedes that choice for the candidate. Retain the shared `GlossyReflections` and `ScreenProbeSources` stages for native reflection tracing and source visibility, including anisotropy. Never run two diffuse gathers or add a forward-shader ray loop.
- Reuse the GBuffer, receiver motion and coverage, acceleration structures, hit decoding, materials, light lists and source visibility. Keep render policy and pass declarations in RenderCore, graph dependencies, scheduling and lifetimes in ZenRender, and existing RHI submission and retirement contracts. No new backend abstraction is planned.

## 1. Establish a raw signal

**First deliverable** — a viewable raw diffuse image with independently measurable sky, bounce and receiver validity. No reservoirs, probe interpolation for diffuse, learned guide, receiver history, spatial filter, persistent cache, output history or TAA.

1. Start at the actual receiver, using geometric normals for the ray offset and sidedness, and the material's shading frame for sampling. Preserve alpha tests, transmission, emissive flags and the existing normal convention. Trace one cosine-weighted hemisphere direction per eligible pixel. Use scrambled low-discrepancy samples with a blue-noise screen distribution. Keep a reproducible phase for comparisons and advance the sequence on submitted frames in normal use.
2. Write scene-linear **sky** and **bounce** in irradiance divided by π. For direction density `p(ω)`, the diffuse weight is `max(dot(N, ω), 0) / (π p(ω))`. It is one for cosine sampling about the same normal. Apply visibility and path throughput once. Count each valid trial for both terms, including zero sky on an opaque hit and zero bounce on a clear miss. Keep invalid receivers distinct. [Composition](../../ZenRender/Shaders/SceneRenderer/deferred_lighting.glsl) applies the primary albedo, diffuse response and AO once.
3. Temporarily reuse the [shared hit evaluator](../../ZenRender/Shaders/VoxelGI/screen_probe_hit_lighting.glsl) at the per-pixel hit with current-frame world lighting. Retain per-receiver compact sky visibility and exclude precisely the corresponding sky contribution from escaped rays.
4. Extend the [cropped capture](GICapture.md) to expose the new producer without requiring a diffuse probe. Preserve the existing sky, bounce, depth, motion, identity and coverage meanings. Mark probe-only fields unavailable. Include a compact cache hit/validity indicator if needed. Never change the active estimator for capture or ray counting.

**Decision** — inspect raw sky and bounce separately. Measure spatial correlation and absolute changes. Fine grain alone cannot establish correct energy. Trace persistent patches through hit identity, source visibility and cache validity in step 2 before enabling reconstruction. Check primary coverage and specular separately if the diffuse signal is clean.

**Review fixes** — [Probe preparation](../../ZenRender/Source/Features/GI/ScreenProbeGI.cpp) now requires allocated probe storage for reuse. [Compact-source setup](../../ZenRender/Source/Features/GI/ScreenProbeFeature.cpp) includes the GI environment switch in its cache key and publishes it only on submission. The [GPU pass-list test](../../ZenTest/RenderCore/GPU/Modules/HybridGIPassListTests.inl) checks the same-size return to diffuse-only probes and the on/off/on transition at a fixed scene revision, including a declined recording and retry. [All four execution modes passed](../../build/per-pixel-diffuse/review-gpu.log). These are integration checks only.

## 2. Give every light path one owner

Build the standalone estimator from the receiver outward. Disabling the higher-bounce cache gives a single-bounce diagnostic through the same estimator.

| Event | Contribution | Guard against double counting |
| --- | --- | --- |
| Ray escapes | Residual environment plus separately evaluated compact sources at the receiver | Use the same source partition for integration and exclusion, including transmitted paths |
| Ray hits a surface | Hit emission plus the hit material's reflection of direct illumination | Sample an eligible light or sky direction with its selection probability, conditional PDF and visibility. Handle delta lights as discrete choices |
| Additional diffuse bounces | Indirect incident lighting at the hit, introduced in step 4 | Exclude radiance already supplied by hit emission and direct lighting |

Use one bounded direct-light visibility sample at a diffuse hit. Give every contributing source nonzero sampling probability. Weight overlapping light and BSDF strategies by MIS if both can generate the same path. Count compact-source visibility, transparency traversal, cache updates and reflection rays separately from the one diffuse ray. No extra rays for rejected history, missing probes or cache misses. Keep the diffuse estimator usable with zero cache capacity. If another consumer requires the cache, honor its existing fallback and report the effective configuration.

Check normalization with the existing math and shader tests. A constant unoccluded hemisphere must reproduce its radiance before material response. Source plus residual must recover the unsplit integral. Verify finite PDFs, zero visibility, emissive-only hits and albedo applied once. Compare component means and shadow detail on matched Bistro regions. A darker image can score better on flicker while losing light. Single-bounce output intentionally omits higher-order energy.

**Decision** — resolve coherent changes already present in the cache-independent signal before proceeding. If only the shared hit evaluator produces patches, keep it out of the new path and isolate the implicated record or lookup. Remove the temporary comparison branch after diagnosis.

## 3. Reuse validated receiver lighting

Start with receiver history because every visible pixel now has a fresh observation. Keep this independent of world reuse, reservoir resampling and display TAA.

1. Reproject the previous submitted GI frame with the existing motion convention, including jitter exactly once. Validate each bilinear tap against bounds, identity and facing, depth or plane distance, normals and coverage. Carry only accepted weight. A newly revealed surface starts with the current observation. Match the primary surface. Different stochastic hits on successive frames are expected.
2. Accumulate demodulated sky and bounce separately with luminance moments and bounded effective sample counts. Retain partial confidence for partial footprints. Reduce history when lighting changes beyond estimated sampling variance. Reset incompatible history on camera cuts, resize, origin or method changes, and invalid scene or lighting revisions. Avoid resetting the entire view for ordinary camera motion.
3. Estimate variance from current compatible neighbors where history is young. Start with a short edge-aware à-trous filter guided by geometry, normals, variance and hit distance. Keep the temporal estimate before the wide spatial filter as next frame's history. Never feed tone-mapped color or TAA output back into GI.
4. Reuse compatible reprojection and filtering math. Allocate only the histories consumed by this method. Advance history indices and sample phase on [accepted submission](../../ZenRender/Source/Features/GI/HybridGIRenderer.cpp), preserve the last valid state on decline, and invalidate failed work. Protect GPU reads through completion before recycling allocations.

**Decision** — compare raw, temporal and final values from the same replay. Keep temporal reuse only if it reduces motion residuals and stationary variance without dragging stale light over disocclusions, grilles or the first frames after a stop. Keep the shortest effective history. Enable spatial filtering only where its added stability preserves detail.

## 4. Add higher bounces independently

Use a bounded set of sparse world updates. Define the stored quantity before reusing the current hash table. [WorldProjectSegment](../../ZenRender/Shaders/VoxelGI/world_cache_shade.glsl) mixes incoming paths and direct sky, so adding a full existing lookup to step 2 would risk duplicating lighting. Provide an indirect-only contribution or explicitly partition the records. Keep cache updates independent of filtered screen lighting.

Validate world position, surface orientation, scale, revision and age. A missing, conflicting or stale entry contributes no additional bounce. Preserve the first bounce and track missing energy and discontinuities. Invalidate incompatible records on scene changes, origin shifts or reallocation. Resolve writes before reads and never read an in-progress update. Bound storage by the configured budget and device limits.

Compare fresh versus persistent records with identical receiver reconstruction. Check warming, lag, leaks and cell boundaries. Retain world history only if it recovers useful energy and passes motion and cost checks. Exclude ReSTIR GI from this implementation.

## 5. Require both approvals before replacement

- **Keep captures small.** Reuse the archived raw frames and verified RTXGI images. Inspect the reconstructed turn and stop live. Prefer frames 10–12 of the 2240 × 448 band at `(0, 410)` for motion diagnostics. Obtain a matched RTXGI crop only if a specific question about that walk requires it. Retain manifests, metrics and useful images. Remove superseded temporary dumps after verifying replacements.
- **Measure the reported defect.** Reproject the candidate's own fully covered, valid receivers using ID, depth and geometric normals at every contributing tap. Use slot 18 Z for raw trial validity. Require at least 75% valid pixels per block. Report sample counts, signed change RMS at 1, 8 and 16 pixels and the rate of opposite changes of at least ten display levels each way. Track rejected and newly visible pixels separately. Inspect normal-speed playback with advancing samples and TAA off. Reject visible flashes, blurred detail or ghosting even if the aggregate metrics look good.
- **Check accuracy against RTXGI.** Match geometry, camera matrices, resolution, lighting, materials, emissives, path contributions and radiometric units. Check reference convergence and report mismatches. Compare linear energy and edge contrast on matched regions, then use a common tone curve for viewing. A total-color reference supports total-color checks only. For diffuse bias, obtain equivalent diffuse terms or leave that claim open. Preserve existing oracle thresholds and keep the raw and resolved views accessible.
- **Account for cost.** Use the in-place Release ZenApp on the RTX 5080 with explicit setup and camera arguments. Preserve executable, shader and input hashes, actual extents, backend, window and queue settings. Measure warmed GPU timestamps, CPU waits, frame latency and peak VRAM separately with captures off. At 4K, one RGBA16F surface costs 63.3 MiB before padding. Budget both history sides and remaining specular probes. One ray per visible pixel can cost substantially more than the current shared gather. No speedup is assumed.
- **Check integration.** Keep this investigation Bistro-only. Check shader validation, pass selection, history reset and submission behavior through focused existing tests. Identify every supported tracing tier and cache failure path that currently selects a legacy method. Plan how each will use the same estimator before removing its old path.

Record the candidate's executable and shader hashes, setup, camera path and effective settings with both decisions. A change to transport, reconstruction or visible output requires renewed validation of the affected candidate.

| Decision | Required evidence | Status |
| --- | --- | --- |
| Codex technical validation | Review the raw and reconstructed Bistro playback, matched metrics, RTXGI comparison, correctness checks, frame cost and remaining limitations. Record a pass or fail with links to the evidence. | [Failed whole-frame review](PerPixelDiffusePhase5.md). Recheck the corrected candidate. |
| User visual approval | The user views the same candidate at normal speed with TAA off, including the turn, newly revealed surfaces and stop, and explicitly confirms the result is acceptable. Record that confirmation. | Withheld on build `2B15EAB2`. The user confirmed that snowflakes and shimmering blocks remain visible. |

If either decision is pending or fails, keep the existing default and postpone legacy removal. Continue correcting the candidate or remove its experimental code if abandoned. Metrics alone, silence and approval of this plan cannot authorize replacement.

## 5A. Separate per-pixel specular sampling

Trace an independent GGX reflection from the visible receiver. Do not interpolate probe lighting or reuse the two-pixel glossy lattice. Keep the diffuse trial unchanged, including its independent freeze control. Count first-hit lighting and compact-source visibility separately. Verify the raw signal with zero probe storage and no world cache, both with and without specular GI. Check the static Bistro bollards and the existing matched RTXGI pair. Stop for review before implementing reflection history, tuning reconstruction or considering stochastic lobe selection. See [measurements and limitations](PerPixelSpecularPhase5A.md).

## 5B. Check raw convergence and lighting correctness

The user confirmed that the shiny block disappeared in 5A. Keep the two independent trials and disable reconstruction. Use the [static accumulation tool](GICapture.md#static-raw-convergence) at 64, 256 and 1,024 samples. Check the analytical diffuse and GGX responses, sample stability, component energy and regional differences from the matched RTXGI path tracer. Use the accumulated Zen signal to measure sampling and later reconstruction drift. Neither renderer establishes ground truth.

[Results](PerPixelConvergencePhase5B.md) show decreasing sampling noise and persistent regional differences. In the foliage, check directional visibility and the two-sided material response separately from GI. The static study leaves motion approval open. Stop for review here.

## 5C. Reconstruct diffuse and specular over time

Start with temporal reconstruction alone. Keep raw outputs available and isolate each lobe. Check static convergence, responsive resets, disocclusion, reflected motion, contact detail and trails during the Bistro turn and stop. Keep spatial filtering and TAA off for this decision.

[Phase 5C results](PerPixelTemporalPhase5C.md) support retaining the opt-in temporal path. Both lobes stabilized on tracked receivers. Newly visible surfaces still show strong noise and a brightness change during the first frames at rest. Raising the history limit from 32 to 64 did not address this. Stop here for review. Neither whole-frame approval has been granted.

## 5D. Revisit spatial reconstruction

Only filter residual variance that warrants the cost. Check bright outliers, correlated block flicker and edge contrast against temporal-only operation on the same sample sequence. Keep diffuse and specular controls independent.

[Phase 5D results](PerPixelSpatialPhase5D.md) favor two diffuse passes and the independent rough reflection filter for review. Both reduce noise on the first stopped frame. A moving 8×8 patch still crosses the reversal threshold and thin detail softens. Both approvals remain open. Stop for review before 5E.

## 5E. Validate motion and cost

Apply the whole-frame playback, integration, matched lighting and performance checks in step 5 to the same candidate. Record both approval decisions before proceeding.

## 6. Remove superseded GI implementations and verify the result

After both approvals, switch the default and remove the old implementations in the same change. Preserve the validation record for the approved candidate. Leave no dormant GI implementation behind a flag, preset, shader variant or fallback.

1. **Consolidate execution.** Remove the old diffuse `screen-probes` and `pixel-gather` paths and all [legacy fallback estimators](GIConfiguration.md#fallback-methods-and-the-ray-query-tier) — `per-pixel`, `per-pixel-restir`, `per-pixel-cache` and `per-pixel-restir-cache`. Delete their dispatch, pass registration, ReSTIR reservoirs, unused guides, histories, filters, resource allocations, shader permutations and build entries. Remove rejected experiments and comparison code, including any optional reuse stage that failed validation.
2. **Preserve live dependencies.** Trace consumers before deleting shared code. Keep shared source visibility, per-pixel glossy and anisotropic sampling, shared tracing utilities and ground-truth tools. Remove probe storage only after verifying that all surviving consumers are independent of it. Keep Compute and ray queries as traversal providers for the same estimator where supported. Verify zero cache capacity uses its single-bounce path. Resolve any capability gap before rollout. Preserve existing device support without reviving an old estimator.
3. **Remove obsolete controls.** Delete the temporary method picker, old defaults and fallback settings from RenderCore, ZenApp, ZenEditor, configuration, setup serialization and profiling tools. Migrate saved setups to the sole implementation while preserving authored lighting. Report ignored obsolete settings on import and never write them back. Update help, active documentation and tests. Preserve independent diagnostics for raw and resolved output.
4. **Prove the cleanup.** Check source references, shader build lists and the compiled pass graph for residual legacy work. Rebuild, verify old setup loading and confirm only one diffuse producer runs across supported providers and cache states. Recheck the approved Bistro motion and cost against the signed-off candidate. Run the repository's required pre-landing checks without weakening oracle thresholds. If cleanup changes the visible result, return to step 5 before landing.

## Design references

[4A Games' Metro Exodus breakdown](https://www.4a-games.com.mt/4a-dna/in-depth-technical-dive-into-metro-exodus-pc-enhanced-edition) motivates the per-pixel first bounce and world-space higher bounces. [NVIDIA RTXPT step 5](https://github.com/NVIDIA-RTX/RTXPT/blob/main/Docs/intro/step-5.md) illustrates the cost and lag of sharing cached hit radiance. [Heitz et al.](https://perso.liris.cnrs.fr/david.coeurjolly/publication/heitz-19/heitz-19.pdf) inform sample distribution. [Schied et al., SVGF](https://research.nvidia.com/publication/2017-07_spatiotemporal-variance-guided-filtering-real-time-reconstruction-path-traced) inform temporal moments and spatial filtering. The pass split and acceptance criteria above are proposals for ZenEngine.
