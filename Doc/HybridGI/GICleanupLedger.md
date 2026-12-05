# GI Cleanup Ledger (Section 1 of HWRTMaterialAndGICleanupPlan)

This ledger tracks every starting-state snapshot, GPU pass inventory item, reversible candidate evaluation, deletion, and final verification for Section 1 ("Remove unnecessary GI work") of [HWRTMaterialAndGICleanupPlan.md](HWRTMaterialAndGICleanupPlan.md).

## 1. Starting-State Snapshot (2026-12-05)

All starting artifacts are frozen under `build/checks/gi-cleanup-20261205/snapshot/`:

| Item | Starting value |
| --- | --- |
| `ZenEngine` `HEAD` | `180cb1c0afc91423a7d028f211879e4d8ea329bb` |
| `ZenAssetProcessor` `HEAD` | `89617e895a81c7a05dd7a8b3d5edb70103a9d872` (8 modified files: lamp-shade enclosure identification, `Node` v2) |
| `ZenEngine` dirty files | 41 modified files: 25 shade-switch files (`native_field.glsl` + C++/Editor/Tests) + 16 uncommitted GI-experiment files (`13` VoxelGI shaders + `ZenCore/CMakeLists.txt` + `ScreenProbeGI.cpp` + `ShaderProgram.cpp`) |
| `ZenApp.exe` SHA-256 | `b3bb0054f0a0310829dcba099ee7bd17597833adc68557d4e511275e310caae8` |
| New Sponza package | `Cache/SceneAssets/NewSponza_Main_glTF_003/reference-230595704a8b173f.zenasset` |
| Compiled `.spv` count | 785 (including 112 orphaned `.spv` files left over from previously removed shaders; SHA-256 inventory in `snapshot/spv-hashes.json`) |
| Preserved patches | `snapshot/starting-zenengine.patch`, `snapshot/starting-zenassetprocessor.patch`, `snapshot/uncommitted-gi-experiments.patch` |

### Starting Automated Test & Validation Baseline

| Suite | Result | Notes |
| --- | --- | --- |
| `RenderCoreTest.exe` | 661 / 661 PASS (8 disabled) | 0 VMA leaks |
| `RuntimeLaunchTest.exe` | 26 / 26 PASS | — |
| `VulkanRHITest.exe` | 15 / 15 PASS | — |
| `EditorModelTest.exe` | 58 / 58 PASS | — |
| `ZenTest/Python` | 39 / 39 PASS | `PYTHONPATH=tools` |
| `RayQueryIntegrationTest.exe` | 136 / 144 PASS, 4 FAIL, 4 SKIP | Only failure is known pre-existing `TransparentLayersKeepTheirShadowsAndOpaqueReceiverGuides/{0..3}` (`RayForwardBlendTests.inl:165`); 4 opt-in real-lantern tests skipped |
| `ConeVoxelGIIntegrationTest.exe` | 160 / 176 PASS, 16 FAIL | Pre-existing `Prepare shader descriptors` failure in 4 `HybridDenoiseIntegrationTest` cases (`RelaxPyramidRepair`, `SkyRepairShadow`, `RelaxPreblurAge`, `AntiFirefly`) across 4 submission modes |
| `ZenApp --validation=required` (30 frames) | PASS (0 errors) | 0 VUID / SYNC-HAZARD / `[error]` lines |

---

## 2. GPU Work Inventory

### 2.1 Shared Direct-Shadow & World Cache Passes (HW RT Pipeline)

| Pass Tag | Caller | Activation Condition | Default Enabled | Primary Inputs / Outputs | Role & Notes |
| --- | --- | --- | --- | --- | --- |
| `LightOccluders` | [VoxelGIRenderer.cpp](../../ZenCore/Source/Graphics/RenderCore/V2/VoxelGIRenderer.cpp#L1152) | HW ray shadows (`UsesRayShadows()`) | Yes | G-buffer + TLAS → `LightOccluders` SSBO | Builds per-light occluder mask / tight bounds for RT direct shadows. |
| `WorldCacheInitialize` | [WorldRadianceCache.cpp](../../ZenCore/Source/Graphics/RenderCore/V2/WorldRadianceCache.cpp#L265) | First frame or cache reset | On reset only | Writes 5 world-cache buffers (`GICacheKeys`, `GICacheAccumulation`, `GICacheResolved`, `WorldCacheCells`, `WorldCacheLighting`) | Clears spatial hash table and cell state. |
| `WorldCacheLighting` | [WorldRadianceCache.cpp](../../ZenCore/Source/Graphics/RenderCore/V2/WorldRadianceCache.cpp#L278) | Every frame with world cache active | Yes | `uSceneData`, `uWorldCacheData` → `WorldCacheLighting` | Tracks scene/light state for world cache. |
| `WorldCacheStart` | [WorldRadianceCache.cpp](../../ZenCore/Source/Graphics/RenderCore/V2/WorldRadianceCache.cpp#L297) | Every frame with world cache active | Yes | G-buffer, env CDF → `world_cache_paths` | Seeds 1 path per `worldCacheTileSize` screen tile. |
| `WorldCacheTraceHits` (×4 bounces) | [WorldRadianceCache.cpp](../../ZenCore/Source/Graphics/RenderCore/V2/WorldRadianceCache.cpp#L312) | HW RT pipeline, bounces 0..3 | Yes | TLAS + `world_cache_paths` → `world_cache_paths` | Traces 4 bounces of world-cache update rays. |
| `WorldCacheShade` (×4 bounces) | [WorldRadianceCache.cpp](../../ZenCore/Source/Graphics/RenderCore/V2/WorldRadianceCache.cpp#L331) | World cache active, bounces 0..3 | Yes | `world_cache_paths`, materials, lights → `GICacheAccumulation` + next path dir | Shades hit vertices, writes 6-face direct & indirect cell records (`12` records + optional seed records). |
| `WorldCacheResolve` | [WorldRadianceCache.cpp](../../ZenCore/Source/Graphics/RenderCore/V2/WorldRadianceCache.cpp#L354) | Every frame with world cache active | Yes | `GICacheAccumulation` → `GICacheResolved`, `WorldCacheCells` | Temporal blend (4 direct / 8 indirect resolves) & cell eviction. |
| `ReceiverVisibilityCoarse` | [DeferredLightingRenderer.cpp](../../ZenCore/Source/Graphics/RenderCore/V2/DeferredLightingRenderer.cpp#L1068) | HW RT pipeline + `shadowReuse` | Yes | G-buffer + TLAS + `LightOccluders` → `deferred_coarse_visibility` (4×4 grid) | Coarse direct-shadow RT pass. |
| `ReceiverVisibility` | [DeferredLightingRenderer.cpp](../../ZenCore/Source/Graphics/RenderCore/V2/DeferredLightingRenderer.cpp#L1068) | HW RT pipeline direct shadows | Yes | G-buffer + `deferred_coarse_visibility` + TLAS → `deferred_light_visibility` | Refines direct shadows where coarse neighbours disagree (or full-res when reuse off). |

### 2.2 Anchored Screen Probes (`ScreenProbeGI::RecordAnchored`)

| Pass Tag | Shader(s) | Activation Condition | Default Enabled | Primary Inputs / Outputs | Role & Cleanup Status |
| --- | --- | --- | --- | --- | --- |
| `ScreenProbeInitialize` | `ScreenProbeClear[Diffuse]SP` | First frame / resize | On reset | Clears `ScreenProbes`, `ScreenProbeLighting`, `ScreenProbeCDF`, `ScreenProbeSpecular` rings | Required initialization. |
| `ScreenProbePlacement` | `ScreenProbePlaceSP` (`kAdaptive=false`) | Every frame | Yes | G-buffer + previous probes → `ScreenProbes` (base grid) | World-anchored base probe reprojection/placement. |
| `ScreenProbeAdaptive` | `ScreenProbeAdaptiveSP` (`kAdaptive=true`) | Every frame | Yes | G-buffer + base `ScreenProbes` → adaptive `ScreenProbes` | Fills uncovered patches. **Candidate:** committed `creaseDeficit` & `drift = 0.015625` heuristic. |
| `ProbeCache*` (8 schedule + 3×chunks update + optional `Prefetch`) | `ProbeCache*SP` | `probeRadianceCache != Off` (and `probeCachePrefetch`) | **No** (Off in Anchored) | `ProbeCacheGrid/Slots/Work/Atlas/Hits/Dispatch` | Opt-in in Anchored (rejected in `RadianceCachePlan.md` R0–R5). **Important:** shared schedule/trace/shade/integrate infrastructure IS required by Lumen (`FarField`). Anchored-only `probeCachePrefetch`, `probeCacheRefine`, `probeCacheMatureMix` are pruning candidates. |
| `ScreenProbeProposal` | `ScreenProbeProposalSP` / `Atlas` / `World{32,64}` | Every frame | Yes (`World64` active in dirty tree!) | `ScreenProbes`, previous CDF/specular, world cache → `ScreenProbeCDF` | Builds directional importance CDF & ray budget. **Candidates:** uncommitted `PROBE_WORLD_GUIDE` (`world32/64`), `coldRebuild <= 5.0`. |
| `ScreenProbeSampleHits` | `ScreenProbeSampleHits{32,64}SP` | HW RT pipeline | Yes | `ScreenProbeCDF` → `screen_probe_hits` | Draws stratified ray directions. **Candidates:** uncommitted residual-env lane reallocation & `coldKey` scramble. |
| `ScreenProbeTraceHits` | `ScreenProbeTrace{Hits,Far}{32,64}SP` | HW RT pipeline | Yes | `screen_probe_hits`, TLAS → `screen_probe_hits` | RT pipeline closest-hit / miss recording (`Far` only if Anchored `FarField` cache enabled). |
| `ScreenProbeShadeHits` | `ScreenProbeShadeHits{32,64}SP` | HW RT pipeline | Yes | `screen_probe_hits`, materials, world cache → `screen_probe_hits` | Evaluates direct light + world-cache multi-bounce at hit points. |
| `ScreenProbeTrace` | `ScreenProbeTraceField{32,64}SP` | Compute tier (non-RT-pipeline) | Compute only | Distance field → `screen_probe_rays` | Compute fallback path (do not break). |
| `ScreenProbeTemporal` | `ScreenProbeIntegrate[Hits]SP` | Every frame | Yes | `screen_probe_hits` + previous lighting → `ScreenProbeLighting` | Integrates SH/directional probe lighting. **Candidate:** uncommitted Frame-1 `observation = 1.0`. |
| `ScreenProbePrior` | `ScreenProbePrior{32,64}SP` | `recordedHits && worldCacheSeed` | **No** (Off in Anchored) | World cache seed records → `ScreenProbeLighting` | **Candidate:** superseded in `TurnRecoveryPlan.md` T2 (`CopySeedCounts` / `ReadProbeSeedCounts`); note `worldCacheSeed` is still enabled by Pixel Gather. |
| `ScreenProbeSpatialHorizontal` | `ScreenProbeFilterSP` | Every frame | Yes | `ScreenProbeLighting` → `screen_probe_horizontal` | Horizontal bilateral probe filter. **Candidate:** committed crease-directed `filterAxis`. |
| `ScreenProbeSpatial` | `ScreenProbeFilterVerticalSP` | Every frame | Yes | `screen_probe_horizontal` → `screen_probe_filtered`, `screen_probe_clipped` | Vertical bilateral probe filter + young-probe outlier clipping. **Candidates:** crease `filterAxis`; young-probe outlier clipping. |
| `ScreenProbeSpread` | `ScreenProbeSpreadSP` | Every frame | Yes | `screen_probe_clipped` → adds back to `screen_probe_filtered` | **Candidate:** energy-redistribution pass paired with young-probe clipping (pinned in `HybridGIPassListTests.inl:131`). |
| `ScreenProbeSourceSetup` / `SourcesCoarse` / `Sources` | `ScreenProbeSource*SP` | HW RT + `skyLight` | Yes (when sky enabled) | G-buffer, env sources, TLAS → `screen_probe_source_visibility` | Exact per-pixel visibility for compact HDR sky sources (shared with Lumen). |
| `ScreenProbePrefilter` | `ScreenProbeSpecular[Hits]SP` | `specularOcclusion` | Yes | `screen_probe_hits` + previous atlas → `ScreenProbeSpecular` | Updates 8×8 probe radiance atlas. **Candidates:** uncommitted RGB9E5/weight/frameCap/history-floor rewrite. |
| `ScreenProbeSpecularSpatial` | `ScreenProbeSpecularFilterSP` | `specularOcclusion` | Yes | `ScreenProbeSpecular` → `screen_probe_specular_filtered` | Filters 8×8 atlas across neighbours & integrates GGX lobes. **Candidates:** shared-memory neighbor precomputation (perf opt) vs. behavioral changes (cell-weight blend, outlier removal, deferred fallback, `wideObserved` clamp). |
| `GlossyTrace` / `GlossyTemporal` / `GlossyClamp` / `GlossyHistoryFix` / `GlossySpatial` | `Glossy*SP` | `specularOcclusion` | Yes | Half-res glossy history & filter (roughness `< limit`) | Shared sharp-glossy reflection path (used by both Anchored and Lumen). |
| `ScreenProbeGather` | `ScreenProbeGather[Diffuse][Sources]SP` | Every frame | Yes | `screen_probe_filtered`, `screen_probe_specular_filtered`, glossy → `probeSky`, `probeBounce`, `probeSpecular` | Full-res per-pixel probe gather. **Candidate:** uncommitted `ProbeCreaseWeight` (`gatherNear`). |
| `ScreenProbeHistory` | `ScreenProbeHistory[Sources]SP` | `temporal` | Yes | `probeSky/Bounce` + prev pixel history → output sky/bounce | Full-res temporal pixel filter. **Candidate:** uncommitted stationary limit `32.0` override when `ProbeHistoryLimit() < 10`. |
| `ScreenProbeSkySources` | `ScreenProbeSkySourcesSP` | `temporal && residualEnvironment` | Yes (when sky enabled) | Adds exact per-pixel sky sources onto temporally filtered residual sky | Recombines direct HDR sky sources cleanly outside pixel history. |
| `GlossyUncovered` | `GlossyUncovered{32,64}SP` | `specularOcclusion` | Yes | Traces specular for pixels uncovered by glossy & probe gather → `probeSpecular` | Shared with Lumen. |

### 2.3 Lumen Screen Probes (`ScreenProbeGI::RecordLumen`)

| Pass Tag | Shader(s) | Activation Condition | Default Enabled | Primary Inputs / Outputs | Role & Cleanup Status |
| --- | --- | --- | --- | --- | --- |
| `LumenProbePlacement` | `LumenProbePlaceSP` | Lumen mode | Yes | G-buffer → `LumenProbes` (16 px uniform grid) | Uniform probe placement. |
| `LumenProbeAdaptiveMark` / `Spawn` | `LumenProbeAdaptive{Mark,Spawn}SP` | Lumen mode | Yes | G-buffer + uniform probes → `lumen_probe_adaptive`, adaptive `LumenProbes` | Adaptive probe placement (up to +50% probes). **Candidate:** uncommitted `LumenReceiverPlane` geometric normal change in `lumen_probe.glsl`. |
| `ProbeCache*` (8 schedule + 3×chunks) | `LumenProbeCache{Mark,Budget,Schedule,Trace,Shade}SP` + shared `ProbeCache*SP` | Lumen mode (always `FarField`) | Yes | Probe radiance cache clipmap | Actively used by Lumen for far-field handoff and lighting PDF. **Preserve.** |
| `LumenProbeGenerateRays` | `LumenProbeGenerateRays[Cache]{32,64}SP` | Lumen mode | Yes | BRDF + previous luminance + radiance cache → `lumen_probe_rays`, `lumen_probe_hits`, `lumen_probe_disocclusion` | Importance-sampled 64-ray generation per probe. |
| `LumenProbeTraceHits` / `ShadeHits` | `LumenProbeTrace{Far,Hits}{32,64}SP`, `LumenProbeShadeHits{32,64}SP` | Lumen mode | Yes | Shared hit passes (64 rays/probe) → `lumen_probe_hits` | Traces & shades rays with radiance-cache handoff. |
| `LumenProbeComposite` | `LumenProbeCompositeSP` | Lumen mode | Yes | `lumen_probe_hits`, `lumen_probe_rays` → `lumen_probe_radiance`, `lumen_probe_hit_distance` | Composites 8×8 probe octahedron. **Candidate:** uncommitted `LumenAddRay` clamp-before-`share²` fix. |
| `LumenProbeFilter{0,1,2}` | `LumenProbeFilter[Last]SP` | Lumen mode | Yes | `lumen_probe_radiance`, `lumen_probe_hit_distance`, `lumen_probe_disocclusion` → filtered radiance + next-frame luminance | 3-pass spatial probe filter. **Candidate:** uncommitted plane/normal weight & short-range hit-angle guard. |
| `LumenProbeIrradiance` | `LumenProbeIrradianceSP` | Lumen mode | Yes | Filtered radiance → `lumen_probe_irradiance` (SH3) | Converts filtered octahedron to SH3. |
| `ScreenProbeSource*` + `Glossy*` + `LumenProbeGather` + `GlossyUncovered` | Shared + `LumenProbeGather*SP` | Lumen mode | Yes | Full-res gather + glossy reflections | Shared sky-source & glossy pipeline. |
| `LumenProbeAO` | `LumenProbeAOSP` | Lumen mode + `temporal` | Yes | Half-res RT bent-normal AO → `lumen_probe_short_range_ao` | Short-range RT AO. |
| `LumenProbeHistory` | `LumenProbeHistory*SP` | Lumen mode + `temporal` | Yes | Raw gather + AO + prev pixel history → final sky/bounce/specular | Temporal pixel filter + AO application. **Candidate:** uncommitted `surfaceAlpha` for AO & `!lightingValid && accumulated >= 1.0`. |

### 2.4 Pixel Gather (`HybridGIRenderer`, half-res reference method)

Active when `--gi-method=pixel-gather` (`SetGIMethod(PixelGather)` in [VoxelGISettings.cpp](../../ZenCore/Source/Graphics/RenderCore/V2/VoxelGISettings.cpp#L537)):
- `WorldCache*` (with `worldCacheSeed=true`, `worldCacheSeedYoungFrames=4`, `worldCacheSecondarySpecular=true`)
- `HybridDownsample` (half-res guide downsample)
- `HybridGuidePrepare` → `HybridTrace` (`WorldCacheTraceReSTIRYoung64SP`) → `HybridGuideFinish`
- `ReSTIRTemporal` → `ReSTIRSpatialDiffuse0`, `ReSTIRSpatialReflection0`, `ReSTIRSpatialDiffuse1`, `ReSTIRSpatialReflection1`
- `GIDenoisePreblur` (`SpecularSky`) → `GIDenoiseTemporal` (`BicubicYoungSeed64`) → `GIDenoiseHistoryFix` → `GIDenoiseAntiFirefly` → `GIDenoiseAtrous0` → `GIDenoiseAtrous1`
- `HybridReconstruct` → `GIDenoiseStabilize` → `HybridSpecularDifference`

### 2.5 Confirmed Dead / Unreferenced Shaders & Orphaned `.spv` Binaries

Static audit (`build/checks/gi-cleanup-20261205/audit_shaders.py`) confirmed **3 completely unreferenced shader sources** in `Data/Shaders/VoxelGI/`:
1. `Data/Shaders/VoxelGI/hardware_receiver_lighting.glsl` — zero `#include` references anywhere in `Data/Shaders/`.
2. `Data/Shaders/VoxelGI/world_cache_hit32.rchit` — zero C++ or GLSL references (`WorldCacheTraceHits{32,64}SP` uses `hybrid_hit.rchit`).
3. `Data/Shaders/VoxelGI/world_cache_hit64.rchit` — zero C++ or GLSL references.

Additionally, `Data/SpvShaders/` contains **112 orphaned `.spv` binaries** left behind by previously deleted shaders (tracked separately so starting-state `.spv` hashes stay untouched during baseline capture). Note that `world_cache_check32.comp` and `world_cache_check64.comp` ARE live (used by `tests/integration/CommonTest/GICacheTests.inl:78`).

---

## 3. Starting-State Baseline & Clean `HEAD` (`180cb1c0`) + Shade-Switch A/B

Measured on `ZenApp.exe` at 3840×2160 fullscreen, hardware RT pipeline, `--async-compute=0`, `samplingPhase=0`, all 24 saved New Sponza lights enabled, lamp shades excluded (`includeLampShadesInGI=false`). Starting dirty build (`base-dirty-r1`, partial repeat `base-dirty-r2` showed ±0.002–0.029 RMS run-to-run spread on scroll) vs. clean `HEAD` (`180cb1c0`) + shade switch only (`head-plus-shades`, with the 3 confirmed dead shader files removed). Baseline Nsight GPU Trace and further performance captures were skipped per user request to complete the code cleanup first.

### Stair Scroll & Fast 135° Stair Turn (`seed=0`)

| Suite & Mode | Condition | `base-dirty-r1` RMS | `head-plus-shades` RMS | `base-dirty` Held ROI | `head+shades` Held ROI | Settled Luma |
| --- | --- | ---: | ---: | ---: | ---: | ---: |
| Scroll Anchored 1 | off | 0.3319 (r2: 0.3441) | 0.9419 | 0.0784 | 0.4976 | 184.1 → 184.2 |
| Scroll Anchored 1 | matched (0.00587) | 0.1742 (r2: 0.1718) | 0.2709 | 0.0847 | 0.4646 | 20.9 → 20.9 |
| Scroll Anchored 32 | off | 0.9513 (r2: 0.9804) | 1.0802 | 0.0494 | 0.0514 | 184.1 → 184.1 |
| Scroll Anchored 32 | matched (0.00587) | 0.1927 (r2: 0.1813) | 0.2520 | 0.0432 | 0.0498 | 20.8 → 20.8 |
| Scroll Lumen | off | 0.5735 | 0.6275 | 0.1554 | 0.1510 | 183.3 → 183.4 |
| Scroll Lumen | matched (0.005319) | 0.3106 | 0.3672 | 0.0776 | 0.0775 | 19.3 → 19.4 |
| Scroll Pixel Gather (½) | off / matched | 1.6061 / 0.2746 | — | 0.0477 / 0.0304 | — | 182.7 / 19.0 |
| Turn Anchored 1 | off / matched | 0.3367 / 0.1259 | 0.9255 / 0.2341 | 0.0722 / 0.0585 | 0.7195 / 0.4186 | 180.9 / 20.7 |
| Turn Anchored 32 | off / matched | 1.0717 / 0.1753 | 1.1077 / 0.2020 | 0.0587 / 0.0417 | 0.0604 / 0.0504 | 180.9 / 20.7 |

### W/S Wall–Floor Contact, Sunlit 135° Turn, & Dynamic Light-3 Toggle (`seed=0`)

| Control | `base-dirty-r1` | `head-plus-shades` | Key Observation |
| --- | --- | --- | --- |
| W/S move (all lights, shades off) | wall `0.1131`, floor `0.1284`, **contact `0.6574`** | wall `0.1046`, floor `0.1505`, **contact `0.5895`** | Uncommitted `ProbeCreaseWeight` in `screen_probe_gather.glsl` **worsened** W/S contact by +11.5% and added **+0.70 ms** to `ScreenProbeGather`. |
| W/S move (lanterns off, sun/sky only) | wall `0.0193`, floor `0.0268`, contact `0.0622` | wall `0.0207`, floor `0.0274`, contact `0.0723` | Both low (0–2 cm band ~0.83 luma). |
| Sunlit 135° turn (`steady` / `turn` ms) | `26.48 / 29.01 ms`; f67 `+94/-0` (peak `+15.53`); f175 `+154/-8` | **`25.27 / 28.14 ms`**; f67 `+102/-1` (peak `+12.86`); f175 `+166/-17` | Clean `HEAD` was **1.22 ms faster** overall (`ScreenProbeSampleHits -0.84 ms`, `ScreenProbeHistory -0.73 ms`, `ScreenProbeGather -0.70 ms`), while `ScreenProbeSpecularSpatial` slowed **`+1.35 ms`** (`2.31 → 3.66 ms`) from losing the shared-memory neighbor precomputation. |
| Dynamic light-3 toggle (`anchored1`) | `off64 = 32.16`, `on +16/+32 = 9.57 / 4.46`, `still = 0.105` | **`off64 = 20.42`**, **`on +16/+32 = 6.37 / 2.12`**, `still = 1.013` | Confirms uncommitted history-slider overrides were secretly clamping `anchored1` to a 32-frame stationary history and delaying dynamic light drain/recovery. |
| Dynamic light-3 toggle (`anchored32`) | `off64 = 77.80`, `still = 0.076` | `off64 = 78.06`, `still = 0.077` | Identical at 32 frames. |

---

## 4. Deletion & Cleanup Ledger

### 4.1 Dead / Unreferenced Shader Sources Deleted

| Removed Artifact | Evidence & Reason |
| --- | --- |
| `Data/Shaders/VoxelGI/hardware_receiver_lighting.glsl` | Zero `#include` references anywhere in `Data/Shaders/`. |
| `Data/Shaders/VoxelGI/world_cache_hit32.rchit`, `world_cache_hit64.rchit` (+ `.spv`/`.spv.d`) | Zero C++ or GLSL references (`WorldCacheTraceHits{32,64}SP` uses `hybrid_hit.rchit`). |

### 4.2 Uncommitted Dec 5 GI Shader Experiments Audited Against `HEAD`

This table records the intermediate A/B. Section 4.3 records the subsequent Lumen removal, and section 7 records the fixes and measurements for the reviewed cleanup.

| Candidate | Decision | Code / Variants / Buffers Changed | Rationale |
| --- | --- | --- | --- |
| History-slider overrides (`ProbeSpecularHistoryWindow` floor, `ProbeSampleAge`/`wideObserved` clamps, `screen_probe_history.glsl` stationary 32 override) | **Reverted / Dropped** | `screen_probe.glsl`, `screen_probe_history.glsl`, `screen_probe_prefilter.glsl`, `screen_probe_specular_filter.comp` | Restores honest probe-history slider behavior at 1 vs. 32 frames (verified on dynamic light-3 toggle: `off64 32.16 → 20.42`, `on +32 4.46 → 2.12`). |
| Gather crease weighting (`ProbeCreaseWeight`, `gatherNear[98]`, `gatherNearMask[4]`) | **Reverted / Dropped** | `screen_probe_gather.glsl` | Hurt W/S contact (`0.6574 → 0.5895` better without it) and cost +0.70 ms GPU on `ScreenProbeGather`. |
| Active-by-default `PROBE_WORLD_GUIDE` (`world32`/`world64` variants) & cold-start proposal/trace/integrate hacks (`coldRebuild <= 5`, residual-env lane reallocation, `coldKey`, Frame-1 `observation = 1`) | **Reverted / Dropped** | Removed `ScreenProbeProposalWorld{32,64}SP` (`ShaderProgram.cpp`, `ScreenProbeGI.cpp`, `ZenCore/CMakeLists.txt`, `.spv`/`.spv.d`), `screen_probe_proposal.comp`, `screen_probe_trace.glsl`, `screen_probe_integrate.glsl` | Drops 2 compiled shader variants and ~200 lines of shader/C++ complexity; faster `ScreenProbeSampleHits` (-0.84 ms) and `ScreenProbeTemporal` (-0.42 ms). |
| Specular atlas behavioral rewrite (RGB9E5 + explicit cell weight + cold `frameCap` + outlier-clamp removal + deferred fallback) | **Reverted / Dropped** | `screen_probe.glsl`, `screen_probe_atlas_history.glsl`, `screen_probe_prefilter.glsl`, `screen_probe_specular_filter.comp` | Unnecessary complexity; kept separate from the shared-memory precomputation below. |
| Specular spatial filter **shared-memory neighbor precomputation** | **Kept (pure optimization)** | [screen_probe_specular_filter.comp](../../Data/Shaders/VoxelGI/screen_probe_specular_filter.comp) | Re-implemented cleanly on top of `HEAD` with identical `HEAD` math (`unpackHalf2x16`, `SpecularHistoryWeight`, `angleStrength`, `outlier`, `nearestPeak`), precomputing up to 49 neighbors once per workgroup instead of 64× per octahedral cell (~1.35 ms GPU win). |
| `LumenAddRay` clamp-before-`share²` fix | **Kept (bug fix)** | [lumen_probe_composite.comp](../../Data/Shaders/VoxelGI/lumen_probe_composite.comp) | Clamps ray radiance to `lumenMaxRayIntensity` before multiplying by mip area `share * share` (previously over-clamped coarse mip rays by 4×–16×). |
| `LumenProbeHistory` short-range AO alpha & `!lightingValid` guard | **Kept (bug fix)** | [lumen_probe_history.glsl](../../Data/Shaders/VoxelGI/lumen_probe_history.glsl) | Accumulates short-range screen-space AO at `surfaceAlpha` instead of probe-footprint-scaled `alpha`, and retains history when `!lightingValid && accumulated >= 1.0`. |
| `LumenReceiverPlane` geometric normal & `LumenGatherNeighbour` extra plane/hit-angle tweaks | **Reverted / Dropped** | `lumen_probe.glsl`, `lumen_probe_filter.glsl` | Kept `HEAD` Lumen placement/filter behavior unmodified pending material fixes. |

### 4.3 Committed GI Heuristics & Superseded Optional Passes Audited

| Candidate | Decision | Code / Variants / Buffers Removed | Rationale & Affected Tests |
| --- | --- | --- | --- |
| `ScreenProbePrior` (`worldCacheSeed` on Anchored) & probe seed-count readback | **Deleted** | Deleted `screen_probe_prior.glsl`, `screen_probe_prior32.comp`, `screen_probe_prior64.comp` (+ `.spv`/`.spv.d`), `ScreenProbePrior{32,64}SP` (`ShaderProgram.cpp`), pass dispatch (`ScreenProbeGI.cpp`), `m_seedReadback`/`CopySeedCounts`/`ReadSeedCounts`/`RequestSeedCounts` (`WorldRadianceCache`), `seedCounts` field (`world_cache_lighting.glsl`/`.comp`, shrank `WorldCacheLightingBytes` by 16 B and removed `eTransferSrcBuffer`), `RequestProbeSeedCounts`/`ReadProbeSeedCounts` (`HybridGIRenderer`, `RuntimeApplication.cpp`). | Superseded in `TurnRecoveryPlan.md` T2 (off by default in Anchored; 0.6 ms for 3% young-probe RMS change). **Preserved** `worldCacheSeed` & `worldCacheSeedYoungFrames` for Pixel Gather (`!cacheSettings.screenProbeGI`). Updated `HybridGIPassListTests.inl` tier 10. |
| Rejected Anchored-only `ProbeRadianceCache` flags (`probeCacheRefine`, `probeCachePrefetch`, `probeCacheMatureMix`) | **Deleted** | Deleted `probe_cache_prefetch.glsl`, `probe_cache_prefetch32.comp`, `probe_cache_prefetch64.comp` (+ `.spv`/`.spv.d`), `ProbeCachePrefetch{32,64}SP` (`ShaderProgram.cpp`), `BindRecordedPaths`/`m_paths` (`WorldRadianceCache`), `prefetch` arg & `ZEN_PROBE_CACHE_PREFETCH_COUNT_WORD` (`ProbeRadianceCache`), `ZEN_SCREEN_PROBE_REFINEMENT_WORDS`/`subcellCodes`/`ProbeSubcellWeights`/`ProbeCacheGuideSubcells` (`ScreenProbeGI.h/.cpp`, `probe_cache_lookup.glsl`, `screen_probe_proposal.comp`, `screen_probe_trace.glsl`), fields in `VoxelGIRenderer.h`/`VoxelGISettings.cpp`/`HybridGIRenderer.cpp`/`RuntimeApplication.cpp`. | Rejected in `RadianceCachePlan.md` R2/R5 (refinement +4.4% error; prefetch exceeded +1 ms budget). Converted all 3 JSON keys to `archive.LegacyField(...)` in `RuntimeLaunchSettings.cpp` so saved `.zenrender` setups keep loading cleanly. **Preserved** `ProbeRadianceCache` (`Guide`/`FarField`) and all `LumenProbeCache*` paths used by Lumen. Updated `RuntimeLaunchTests.cpp` to verify legacy-field decode. |
| `Lumen` probe layout (`ScreenProbeMode::Lumen`) & `ProbeRadianceCache` subsystem | **Deleted** | Deleted 37 `lumen_probe_*` shaders, 22 `probe_cache_*` shaders, `Calibration/probe_cache_scroll_check.comp`, `screen_probe_trace_far.rgen`, `screen_probe_atlas_history.glsl`, `probe_hit_records.glsl` (inlined into `screen_probe_hits.glsl`), `Graphics/Shared/LumenProbeGI.h`, `Graphics/Shared/ProbeRadianceCache.h`, `ProbeRadianceCache.h/.cpp`, `ScreenProbeProposalAtlasSP` (and `atlas` variant in `ZenCore/CMakeLists.txt`), `LumenProbe*SP`, `ProbeCache*SP`, `ScreenProbeTraceFar*SP`, `ScreenProbeGI` Lumen/AO/specular pixel-history & `m_radiance` paths, `WorldRadianceCache` `probeCacheBytes` parameter, `VoxelGISettings::probeMode`/`lumenMaxRayIntensity`/`probeRadianceCache` (converted to `archive.LegacyField(...)` in `RuntimeLaunchSettings.cpp` and `kRemovedConfigurationKeys` in `VoxelGIRenderer.cpp`), `RuntimeApplication` probe-cache count/summary fields, and `"Probe layout"` combo in `LightingBackendControls.cpp`. Also pruned 467 orphaned `.spv`/`.spv.d` files under `Data/SpvShaders/`. | Per user decision to keep a single screen-probe layout (`Anchored`) and remove unused/rejected GI code. `WorldRadianceCache` (multi-bounce hit-shading hash grid) and `Anchored` screen probes remain intact. Updated `GICacheTests.inl`, `HybridGIPassListTests.inl` (12 tiers), `RuntimeLaunchTests.cpp`, `VoxelGISettingsTests.cpp`, and `ZenTest/ZenUI/LightingBackendControlsTests.cpp`. |
| Committed Dec 4 crease placement (`creaseDeficit`, `drift = 0.015625`) & crease-directed `filterAxis` | **Kept** | Unchanged in `screen_probe_place.comp`, `screen_probe_filter.glsl` | Verified in Dec 4 report (`a0e61b99`) to cut W/S contact RMS 3× (`1.727 → 0.566`) while reducing GPU time (`23.48 → 23.03 ms`). |
| Young-probe outlier clipping & `ScreenProbeSpread` | **Kept** | Unchanged in `screen_probe_filter.glsl`, `screen_probe_spread.comp` | Costs only `0.046 ms` at 4K (`RadianceCachePlan.md` R5) and prevents turn-landing dark bias (`TurnRecoveryPlan.md`). |
| Public lamp-shade switch (`includeLampShadesInGI` / `IdentifyLightEnclosures` / `native_field.glsl`) | **Preserved** | Intact across `ZenAssetProcessor` and `ZenEngine` | Retained through Section 5 for A/B comparison as required. |

---

## 5. `RenderScene::MarkLightFixtures` Fix

Addressed both structural flaws in [RenderSceneGeometry.cpp](../../ZenCore/Source/Graphics/RenderCore/V2/RenderSceneGeometry.cpp#L107-L144):

1. **Removed shared `sg::SubMesh::castsShadows` mutation:** Replaced the global `subMesh->castsShadows = false` write with per-instance `(instance, subMeshIndex)` tracking in `RenderScene::m_lightFixtures`, queried through `RenderScene::IsLightFixture` and `RenderScene::SubMeshCastsShadows`. Generalized `SceneRayQuery`'s per-instance BLAS variant (`GetRayMeshVariant`) and updated `SnapshotSceneDraws` (`RendererUtils.h`) so both hardware RT acceleration structures and raster shadow maps isolate fixture status per instance without touching shared `sg::SubMesh` state.
2. **Tightened AABB bulb-proximity bound:** Replaced the `1.0 × bounds.GetScale()` axis-aligned box pad (which expanded every axis by a full 3D diagonal and reached `3.0 × side` at cube corners) with Euclidean distance from the light to the closest point on the primitive's world AABB bounded by `min(1.15 * GetMaxExtent(), 0.75 * GetScale())`. Verified against New Sponza's glTF geometry (all 22 `light_bulb` surfaces remain marked as fixtures, with `lamps_1stfloor_12` at `dist = 0.0940 m <= 0.0989 m`, while unrelated nearby emissive meshes keep casting shadows).
3. **Added focused automated test:** Extended `HitLightingUsesActualMaterialsAndRTVisibilityOutsideTheVoxelCache` and added `LightFixturesStayPerInstanceAndRespectTightBounds` in [RayHitLightingTests.inl](../../tests/integration/CommonTest/RayHitLightingTests.inl#L245-L429), verifying shared-mesh per-instance shadow-ray isolation on the GPU, `sg::SubMesh::castsShadows` immutability, `SnapshotSceneDraws`, and tightened proximity bounds. Also added missing `RenderScene` stubs (`IsGIEnclosureDisabled`, `IsLightFixture`, `SubMeshCastsShadows`, `GetRayMeshVariant`) in [RenderCoreTests.cpp](../../tests/integration/RenderCoreTest/RenderCoreTests.cpp#L239-L257) so `RenderCoreTest.exe` links cleanly with the shade switch.

---

## 6. Lean Build Verification Status (Code & Validation)

- **Rebuilt in place:** Full release workspace (`283/283` targets): `SpvShaders` (**581** live `.spv` files, 0 orphans), `ZenApp.exe` (SHA-256 `012ba2cf73ad7ae3305b1b6a1d2a1303f53109c28f7c695005e275c24b7c838b`), `zen_editor.exe`, `zenassetc.exe`, and all C++ test targets.
- **Formatting & C++ rules:** All modified C++ files formatted with `.clang-format` and checked against `AGENTS.md` (single return at end, explicit types, `HeapVector`, no exceptions — `NoEngineExceptions` passed across 652 C++ files).

| Suite / Check | Result | Notes |
| --- | --- | --- |
| `RenderCoreTest.exe` | **PASS** (661 / 661, 8 disabled) | 0 VMA leaks; verifies removed config keys are ignored |
| `RuntimeLaunchTest.exe` | **PASS** (26 / 26) | Verifies legacy-field decode for removed `probeRadianceCache`/`probeMode`/`lumenMaxRayIntensity`/`probeCacheRefine`/`Prefetch`/`MatureMix` |
| `UIDrawPacketTest.exe` | **PASS** | Updated `LightingBackendControlsTests.cpp` (`ZenTest` submodule) |
| `EditorModelTest.exe` | **PASS** (58 / 58) | — |
| `ConfigLoaderTest.exe` | **PASS** (20 / 20) | — |
| `VulkanRHITest.exe` | **PASS** (15 / 15) | — |
| `NoEngineExceptions` + `ZenTest/Python` | **PASS** (652 files + 39 / 39) | — |
| `RayQueryIntegrationTest.exe` | **PASS** (136 / 136, 4 skipped) | Filtered out only the known pre-existing `TransparentLayersKeepTheirShadowsAndOpaqueReceiverGuides` (pixel 4084); includes 4/4 passes for `HybridGIFramePassListsArePinned` (12 tiers) and `LightFixturesStayPerInstanceAndRespectTightBounds`; 0 VMA leaks |
| `ZenApp --validation=required` (30 frames) | **PASS** (0 errors) | New Sponza: `Light fixtures: 22`, `gather=screen_probes`, 0 VMA leaks |

The tests above used the first cleanup build. Section 7 covers the subsequent release build and 4K replays.

## 7. Review fixes after Lumen removal

Anchored probes at one history frame now retrace an anchor-stable set of directions using the current light and sky distributions. With specular GI enabled they use the 48-ray cold-probe budget. Multi-frame probes introduce learned proposals after their initial observations and use 32 rays once mature. The hemisphere proposal retains coverage at grazing angles, and the spatial filters use the number of observations retained by the estimator. The pass graph and the receiver-pixel temporal window are unchanged by these review fixes.

The maintained replay accepts `anchored1`, `anchored32` and `pixelHalf`. It verifies the actual gather, GI and framebuffer sizes and the requested Anchored history window. The archive's original `harness.py` delegates to it. [Replay tool](../../tools/gi_cleanup_replay.py) · [Current GI settings](GIConfiguration.md#screen-probe-layout)

Fixture instances with the same mesh and primitive selection share a BLAS. Excluding an enclosure on only one instance splits its selection. Re-enabling it restores sharing. The hardware test observes four BLAS for five instances across two meshes and checks shadow-ray and surface-ray behavior. The release build passed 16 focused ray-query integration cases, 661 RenderCore tests and 26 launch tests. [Fixture test](../../tests/integration/CommonTest/RayHitLightingTests.inl) · [Integration results](../../build/checks/gi-cleanup-20261205/review-fixture-final.log)

### 4K stair scroll

Standalone release ZenApp, hardware RT, 3840×2160 fullscreen, async compute off. All 24 lights are enabled and lamp shades are excluded. The brightness-matched point-light multiplier is 0.00587. Return RMS compares the 16×16 tile luminance at frames 175/178 with the same settled view. Held RMS measures adjacent-frame pixel changes in the stair region. Both use a 0–255 luminance scale.

| Probe history | Build | Return RMS | Held pixel RMS | Settled luminance |
|---:|---|---:|---:|---:|
| 1 | Before cleanup | 0.1742 | 0.0847 | 20.86 |
| 1 | Reviewed cleanup | 0.2601 | 0.4462 | 20.85 |
| 1 | Fixed | 0.0955 | 0.0895 | 20.86 |
| 32 | Before cleanup | 0.1927 | 0.0432 | 20.85 |
| 32 | Reviewed cleanup | 0.2434 | 0.0517 | 20.84 |
| 32 | Fixed | 0.1812 | 0.0427 | 20.85 |

The one-frame result has some fixed spatial variation. On the settled stairs its 16×16 tile values differ from the 32-frame render by 0.249 RMS, with a mean difference of +0.012. The corresponding pre-cleanup difference was 0.099 RMS. This comparison measures disagreement between settings. [Pre-cleanup runs](../../build/checks/gi-cleanup-20261205/base-dirty-r1/scroll) · [Reviewed build](../../build/checks/gi-cleanup-20261205/review-101015) · [Final runs, inputs and metadata](../../build/checks/gi-cleanup-20261205/qualified-review/scroll)

| Additional control | History 1 | History 32 |
|---|---:|---:|
| Original light intensities, scroll, return / held RMS | 0.1113 / 0.0628 | 0.9412 / 0.0430 |
| Pre-cleanup original intensities, scroll, return / held RMS | 0.3319 / 0.0784 | 0.9513 / 0.0494 |
| Brightness-matched scroll, second sampling phase, return / held RMS | 0.0863 / 0.0886 | 0.1866 / 0.0434 |
| Brightness-matched 135° stair turn, return / held RMS | 0.1566 / 0.0853 | 0.1685 / 0.0429 |
| Pre-cleanup 135° stair turn, return / held RMS | 0.1259 / 0.0585 | 0.1753 / 0.0417 |

At one frame, light 3 reached stair luminance 20.73 after 64 frames off. After switching it back on, the full-frame error against the settled image was 1.86 RMS at 32 frames. The pre-cleanup values were 32.16 and 4.46. The held scroll still has 0.0049 more pixel RMS than the pre-cleanup reference. The separate 135° turn also retains a larger one-frame residual. [Dynamic light replay](../../build/checks/gi-cleanup-20261205/qualified-review/dynamic/anchored1-s0/score.json) · [Turn replays](../../build/checks/gi-cleanup-20261205/qualified-review/turn)

The Pixel Gather control reported a 3840×2160 framebuffer and 1920×1080 GI. The 30-frame validation launch reported zero errors. The release executable SHA-256 is `640c54e4a7686c1ff24f99ccad7d6d91988f67a71d7d12bb50a10fcad79b3e10`. Each replay manifest includes its setup, input and compiled shader-set fingerprints. [Pixel Gather metadata](../../build/checks/gi-cleanup-20261205/qualified-review/scroll/pixelHalf-matched-s0/metadata.json) · [Validation results](../../build/checks/gi-cleanup-20261205/qualified-review/validation/score.json)

### Wall–floor control and GPU timing

In the W/S contact replay at original light intensities, moving wall/floor/contact mean-pair RMS measured 0.1582 / 0.1605 / 0.6619. Held contact RMS was 0.0307. The pre-cleanup moving contact measured 0.6574, and the earlier clean-HEAD-plus-shades comparison measured 0.5895. The moving contact strip remains measurable. [W/S scores](../../build/checks/gi-cleanup-20261205/qualified-review/ws-off-s0/score.json)

On the sunlit 135° turn, frame 67 had 85 positive and zero negative 16×16 blocks. Frame 175 had 155 positive and 13 negative blocks. The pre-cleanup counts were 94/0 and 154/8, respectively. [Sunlit turn scores](../../build/checks/gi-cleanup-20261205/qualified-review/sunlit-off-s0/score.json)

At the held, brightness-matched stair pose, Nsight GPU Trace measured **30.05 ms median and 31.17 ms p95** across 30 frames at base clocks with Anchored 32. Framebuffer, renderer and GI all reported 3840×2160. Median pass times included 4.980 ms gather, 1.934 ms specular spatial, 0.450 ms prefilter and 0.422 ms spatial. This stair workload has no paired pre-cleanup GPU trace for a timing delta. [Trace summary and frame samples](../../build/checks/gi-cleanup-20261205/qualified-review/nsight-stairs32/summary.json)

## Shade-on material and probe follow-up

| Decision | Evidence |
| --- | --- |
| Remove the observation-age transition and radiance-dependent neighbor weighting for bounced diffuse light. Keep the existing two filter passes and geometry rejection. | With the same transmitting shades, 24 lights and 32-frame history, the stair turn and scroll return error fell from 1.027 and 0.935 to 0.220 and 0.293 display levels. The two saved stair cameras use different views and motions. |
| Keep the enclosure switch as an explicit user override for legacy assets. | The original Sponza lamp glass has zero authored transmission. The companion asset adds thin-glass transmission to that one material. The renderer uses the imported optical properties for both assets. Shade exclusion removes geometry and changes the reference lighting. |
| Keep the binary visibility and compact light-source texture for scenes with binary blockers. | Opaque scenes can answer each light with one bit. A transmitting scene needs fractional RGB. The material classification selects the existing passes' variants at runtime, including after an edit to a pane. |
| Keep the special handling for an emitting light's own bulb and for opaque-backed coplanar decals. | The lantern test checks light through glass, the shadow behind a metal bar and the shadow behind an unrelated emissive surface. The direct playground includes both freestanding partial coverage and a decal resting on a wall. |

The checkout includes the playable material scene, both stair replays and short clips with native-resolution stair crops. [Shade-on comparison](MaterialAcceptance/index.html) · [Playground contract](MaterialPlaygroundContract.md)

### Whole-screen turn acceptance

The archived three-turn replay passed the first-frame noise threshold on every leg. The return leg took 2.064 seconds to settle against the 1.000-second limit. The first visit and revisit settled in 0.131 and 0.132 seconds. This leaves the whole-screen settling gate open. The stair-region measurements cover a different motion and region, and the turn measurements do not identify which lighting component prolongs the return. [Turn measurements and frame-by-frame scores](MaterialAcceptance/measurements.json)

### Hardware material review

ReSTIR keeps the outgoing radiance and weight at the stored sample. A receiver that reconnects through glass applies its RGB transmittance once to the displayed result. Mixed lit and ineligible shadow taps at opaque silhouettes now take the normal visibility refinement path. Screen probes and the world cache accumulate escaped sky separately from surface bounce, including when glass refracts the ray onto a different part of the sky.

Moving, hiding or deforming the geometry supporting a decal now updates its ray classification at geometry commit. The direct-light reference and the GPU regression use the same symmetric tint per closed-glass interface, including for lights inside the shell. [Material contract](MaterialPlaygroundContract.md)

The opaque-only 4K timing gate remains open. The matched lean and reviewed captures measured 15.650 and 18.152 ms median. The glass playground measured 17.319 and 43.445 ms with identical scene inputs. Glass Sponza measured 27.500 and 66.961 ms. Probe hit shading alone took 15.399 ms in the reviewed playground. The report includes per-pass counters and device-local memory for Anchored probes and half-resolution Pixel Gather. [Matched traces and test results](MaterialAcceptance/index.html)
