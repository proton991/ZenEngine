# GI motion and reconstruction review

19 December 2026 · [Plan](GIQualityImprovementPlan.md) · [Capture protocol](GICapture.md)

The [Bistro reconstruction follow-up](BistroTemporalReconstruction.md) uses this revision as its baseline. The other scenes and the verification results below apply to this earlier revision.

## Review outcome

The revised renderer reduces GI-only shimmer in the five Bistro crops, shortens recovery after the walk and improves the slow HarborWard glass pass. It keeps the existing ray budget, uses the original lighting and allows GI filtering and TAA to run independently. The fast glass result stays within the repeated control range.

Three limits remain important for sign-off. The original Junction turn loses detail at the stop. TAA increases sill events at the original phase and leaves more error on the planter after the walk. The matched bakery patches show a display improvement, but scene-linear transport error remains within repeat variation and the full-frame display error increases. The evidence supports local reconstruction gains. It does not establish a general gain in physical accuracy.

## How to interpret the runs

The links into [build/gi-quality](../../build/gi-quality) point to local artifacts. Each run keeps the ZenApp arguments, executable and shader hashes, setup, camera path, validation log and per-frame metadata. The renderer and test checkouts already had local changes. Use the hashes in the manifests to identify the tested versions. All display results below use 8-bit levels. The captures use windowed 1920 × 1080 hardware tracing on RTX 5080, threaded submission and async compute off unless specified.

The [baseline](../../build/gi-quality/base) includes six Bistro walks, a [second launch](../../build/gi-quality/repeat) and a [17-frame offset](../../build/gi-quality/base17). The original projection and geometry are unchanged. The tracker uses the saved depth, frames 100–124, both adjacent frames and no reversal. Valid fractions are 100% on each bollard, 91.44% on the planter, 95.62% on the sill and 82.66% on the window. These differ from the stricter matching rules in the [linear component study](../../build/gi-quality/diagnostics/findings.md).

The offset also shifts TAA jitter. With the filter disabled, probe placement uses the configured phase directly. A separate [phase control](../../build/gi-quality/phase1) changes only the sampling sequence at the original camera and raster frames. Raw residual correlation between phases is −0.099 and 0.048 on the bollards, versus 0.947 on the filtered window. The component captures identify specular variation on the posts, diffuse sky history on the sill, and compact-source visibility and response on the window. Disabling diffuse exposes unoccluded environment shading. The mean display luma moves from 93.18 to 174.86. These images cannot yield a GI difference by subtraction.

### Bistro motion

The [paired viewer](../../build/gi-quality/Comparison.html) embeds the original display samples. The table gives the percentage of tracked luma residuals above five levels in absolute value. These are fixed-step measurements. Playback skips unsaved frames.

| Configuration | Left post | Right post | Planter | Sill | Window |
| --- | ---: | ---: | ---: | ---: | ---: |
| Baseline, both filters off | 51.010 | 46.739 | 30.330 | 57.229 | 33.121 |
| Baseline, traced diffuse off | 0.943 | 0.891 | 9.261 | 29.091 | 27.273 |
| Baseline, traced specular off | 12.370 | 12.400 | 8.592 | 9.020 | 15.503 |
| Baseline, both components off | 12.370 | 12.400 | 11.162 | 28.083 | 26.738 |
| Revised, both components off | 11.567 | 11.512 | 10.706 | 26.870 | 26.498 |
| Baseline, GI filter | 0.940 | 0.878 | 0.881 | 4.282 | 14.369 |
| Revised, GI filter | 0.823 | 0.775 | 0.869 | 4.091 | 13.929 |
| Baseline, GI filter + TAA | <0.001 | <0.001 | 0.046 | 1.112 | 2.226 |
| Revised, GI filter + TAA | 0.013 | 0.013 | 0.045 | 1.268 | 1.716 |

All five crops improve with the GI filter alone at the original phase. The sill and distant window still improve with traced diffuse and specular off. With TAA the sill gets noisier and the window gets quieter. The average held gradient with TAA rises from 3.81 to 4.05 on the sill and from 9.22 to 9.66 on the window. With GI filtering alone the two gradients change from 5.74 to 5.71 and 11.74 to 11.70. See the [revised walks](../../build/gi-quality/matched) for the images and separate crop data.

The [new launch](../../build/gi-quality/matchedrepeat) gives 4.088% / 14.007% for sill / window with GI filtering, versus 4.194% / 14.231% on the baseline repeat. With the [17-frame offset](../../build/gi-quality/matched17), the same pair is 3.605% / 13.746% versus 3.709% / 14.222%. With both filters the repeated window result is 1.703% versus 2.308%, and the offset result is 2.042% versus 2.444%. The sill goes from 1.082% to 1.249% on repeat but from 0.870% to 0.817% at the offset. A single-phase absolute threshold cannot describe this variation.

### What the stop measures

The independent target averages frames 140, 156 and 185–188 from a separate stationary launch with the same renderer and switches. Frame 124 is arrival. Comparing to the tail of the moving launch instead would hide low-frequency differences, especially with TAA on. The last column measures the adjacent stationary RMS over frames 96–100. A lower value there can also reflect less detail.

| Filter | Arrival | +1 | +4 | +8 | +16 | +32 | +64 | Stationary |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Baseline GI | 3.147 | 2.881 | 1.956 | 1.518 | 1.127 | 0.906 | 0.820 | 0.123 |
| Revised GI | 3.140 | 2.614 | 1.711 | 1.412 | 1.066 | 0.866 | 0.791 | 0.124 |
| Baseline GI + TAA | 3.752 | 3.505 | 3.019 | 2.572 | 2.048 | 1.530 | 1.053 | 0.102 |
| Revised GI + TAA | 3.956 | 3.324 | 2.626 | 2.249 | 1.827 | 1.453 | 1.038 | 0.109 |

Both configurations settle faster at +4 and +8. The TAA arrival is worse by 0.20 levels and stationary TAA variation increases by 0.007. The [independent holds](../../build/gi-quality/matchedhold) use separate launches. Neither target estimates physical GI error.

On the repeat and offset respectively, GI-only +4 / +8 RMS is 1.711 / 1.415 and 1.857 / 1.412. With TAA the figures are 2.642 / 2.265 and 2.643 / 2.238. The [regional results](../../build/gi-quality/diagnostics/matched-bistro.json) show smaller errors on the sill and window at both times in all three runs. At +8 with TAA, the original-phase planter goes from 2.88 to 3.04, and left / right post errors go from 1.73 / 2.01 to 1.94 / 2.21. The planter also regresses on repeat and offset. Post results depend on the phase.

## Changes and rollback points

* **Reflection coordinates.** The old flat glossy path tracked the receiver within 0.01 pixels. On matched slow glass hits, an independent virtual projection reduced adjacent-frame specular RMS from 0.00657 to 0.00398. Project the virtual hit or sky only for stable, nearly planar isotropic lobes with overlapping views. Validate receiver, normals, hit state and lateral distance within the projected footprint. Retain the existing curved, anisotropic and deterministic mirror paths. Applying the flat projection unconditionally raised fast glass error to 5.17. The off switch for this experiment is the non-mirror planar branch in `glossy_reflection_temporal.glsl`. Stochastic rough samples have no reflected-instance ID.
* **Receiver history.** A single node can cover multiple parallel layers. The old world-unit floor admitted an occluder about 8% nearer than the expected depth. Using 0.001 times camera distance everywhere raised sill events to 4.35%. Instead limit the search to the projected radius of a half probe cell, retain the precision floor, and exclude rejected taps from cubic reflection history. A carried value without an observation earns no new local frame. The harmonic mean in `ReceiverPrior` bounds imported precision by twice the local sample mass. In isolation this reduced independent +4/+8 RMS from 1.96/1.52 to 1.73/1.43. The probe placer already discounts overlapping observations, and the world cache can survive a camera cut. Neither needs a longer history.
* **TAA.** Keep motion on the receiver. Test individual depth taps, reject complete reveals, discount changed shading and account for the supported area of moving silhouettes. Derive the current footprint from unjittered camera displacement, reconstruct the center at rest, and bound motion blur at a tent footprint. Refresh fractional reprojections and replace displaced reflections faster when the shift spans the reconstruction window. The full-speed response applied at every one-pixel shift raised window events to 5.36%. Remove the previous sharpening correction from history sampling. Store encoded color, reconstruct coverage and blend in display-linear RGB. Fully encoded blending failed the thin bars. At a stop the arrival and first held view count as two samples. Only submitted per-view state advances this transition.
* **Light changes.** The [initial reworked HarborWard replay](../../build/gi-quality/newward/Findings.md) found a fixed-camera balcony RMS of 1.923 with an animated light, up from 0.269. A lighting revision was triggering silhouette rejection everywhere. The additional geometry flag in the 120-byte TAA push constants separates the two. A changing light needs one pixel of current coverage. Treating it as moving geometry cost detail, while point reconstruction increased shimmer during a slow slide. Below one pixel of motion the renewal fraction now scales with the pixel area swept by parallax. The [isolated trials](../../build/gi-quality/trial.log) and [one-pixel coverage trial](../../build/gi-quality/guard.log) use the same camera and light.
* **Thin receivers.** The coverage pass already records four keys. At a multi-plane pixel the old resolve changed which face received a neighborhood estimate as the center crossed the edge. `ReceiverFootprint` now weights the center by the covered sample count and uses same-plane taps on resolved edges. It keeps the existing repair for unresolved slivers. The [geometry study](../../build/gi-quality/thin/Findings.md) checks window spacing, edge slope, brass, trim and leaves. Two cycles give 16 distinct jitter positions. They bound repeatability but cannot establish perfect coverage. The mip and shadow audit found no basis for a global cutoff change.
* **Probe filtering.** A chord tangent to the nearest junction can cross a second one. Account for both endpoints for diffuse irradiance in `ProbeHitAngleWeight`. Keep the nearest-junction rule for directional specular. Extending the change to specular worsened the adjacent tile. See the [isolated trials](../../build/gi-quality/reference/Paired.md). The local UE5 comparison used `LumenReflectionDenoiserTemporal.usf`, `LumenScreenProbeGatherTemporal.usf` and `LumenScreenProbeFiltering.usf` at revision `821fa3e7e3e5`. Zen stores integrated lobes and junction estimates, so the per-direction hit test in Lumen cannot be applied directly.

The [PG06 motion fixture](../../ZenTest/Playgrounds/PG06_DynamicTemporal/reflection_motion.py) uses an independently moving emitter, a fixed mirror, a reveal, two-pixel bars and a masked silhouette. It checks the linear input and displayed output separately, including the pan, reversal and cut. The old resolve failed with 0.506 px bar width error and 30.7% contrast loss. The light replay now retains samples up to +64 after the change. Existing oracle limits are unchanged.

### Findings from PG06

* **Normal maps and bounced light.** The [brick wall replay](../../build/gi-quality/diagnostics/sponza-findings.md) repeated a failure with the original shaders. At the same projected point in frames 19 and 53, fresh red irradiance was 0.171 and 0.169, while the priors were 0.066 and 0.267. Roughly 95% of each prior survived. Even when a rejected normal forced a one-sided estimate, the accepted taps could retain nearly the whole prior. In `LoadPixelHistory`, use the least shading agreement on the tested coplanar taps to bound the mass of reprojected bounce. The bound sums the surviving fractions of successive observations. Apply the correction according to current probe support. Sky and stationary accumulation keep their existing rules. Limiting every incomplete footprint to one sample left p99 at 2.86 and pushed Bistro sill events to 5.34%.
* **Thin rough metal.** The [lantern audit](../../build/gi-quality/reference/Lantern.md) locates the walk flash at pixel (928, 564). A separate [instrumented replay](../../build/gi-quality/sp/rough1/walk) recorded rough incident red and its weight before blending, followed by the prior and its weight, in place of capture slot 3. On the two visits the current values were 0.122 and 0.149 at weight 0.000101, while the priors were 3.945 and 0.209 at weights 0.106 and 0.000360. Those diagnostic images cannot be scored as normal display output. For an incomplete footprint in `ResolveProbeReflection`, bound the unsupported share of history by the mass that could survive repeated transfers of the current observation. The share reaches zero at one directional ray over the window. Applying this limit to all incomplete rough footprints raised Bistro left post events from 0.94% to 2.96%. Limiting it to a ray deficit restored 0.83% in the [isolated replay](../../build/gi-quality/sparse.log).
* **Subpixel edges.** Reducing TAA history replacement below one pixel for every pan left a 1.25 px trail at frame 53 and 25.8% bar contrast loss. Restrict that reduction to changing shading, when the current observation covers a full pixel. In the separate remote light replay, the shader that treated all light motion as geometry motion failed with 7.07 levels of step RMS. The fixed camera sees a pair of consecutive 16-frame jitter periods. Only the light outside the receiver's range moves in the second period.

## Visibility and reflected motion

The original [fast](../../build/gi-quality/matched/fast/run.json) and [slow](../../build/gi-quality/matched/slow/run.json) window paths both reach the same view at frame 48. Compare glass to 32 stationary jittered inputs and measure brick detail by average absolute gradient relative to that reference. The temporal column uses the three-frame residual of the difference between TAA and the corresponding unfiltered display output after a 5 × 5 box average over the window and brick crop. It measures reconstruction changes.

| Pass | Frame 48 glass RMS | Relative brick gradient | Glass mean / p99.5 | Temporal RMS |
| --- | ---: | ---: | ---: | ---: |
| Fast baseline | 3.115 | 95.2% | 67.54 / 132.00 | 1.645 |
| Fast control repeat | 3.206 | 95.9% | 67.45 / 131.50 | 1.622 |
| Fast revised | 3.166 | 99.4% | 67.62 / 131.00 | 1.650 |
| Slow baseline | 2.671 | 97.9% | 67.94 / 133.00 | 0.644 |
| Slow control repeat | 2.683 | 97.9% | 67.94 / 132.50 | 0.644 |
| Slow revised | 1.831 | 100.8% | 67.72 / 136.25 | 0.549 |

The fast glass result is inside the two control observations, with slightly higher temporal error. The slow change is larger than the control difference. The control repeats use restored input shaders on an intermediate executable. The initial baseline and revised runs use their respective release executables.

The original [Junction pan](../../build/gi-quality/panMatched.log) gives similar yaw residuals on brick (0.82 to 0.81) and foliage (0.84 to 0.85). Agreement with the held view worsens. Frame 160 full-view error against the common frame 224 control goes from 2.38 to 3.02, with brick gradient dropping from 101% to 97%. Against each launch's own frame 224, full-view error goes from 3.10 to 3.88. This pan remains a regression even though adjacent-frame stability is similar.

The [paired component study](../../build/gi-quality/diagnostics/comparison-matched.md) compares GI and TAA decisions at the same pixels. On slow glass the selected coordinate moved closer to the virtual projection for 92,059 finite hits and 47,289 misses. At those selected coordinates, specular RMS across the common accepted samples falls from 0.00660 to 0.00303 for hits and from 0.00331 to 0.00237 for misses. Fast glass keeps the same correspondence and finite-hit RMS rises from 0.1090 to 0.1123. Mean specular luminance rises by 0.97% slow and 0.67% fast. The brightest 0.5% on slow glass rise from 0.340 to 0.367. These changes include actual shifts of highlights.

At frame 48, the slow pass exposes [319 samples](../../build/gi-quality/diagnostics/matched-slow-mask.csv) behind a parallel layer on the same receiver. The old TAA history contribution averaged 70.81%. Requiring overlap with the previous footprint brings it to 1.34%. Nine samples still have a compatible depth tap at the unjittered coordinate. RMS against the independent hold falls from 3.938 to 2.242 levels with diagnostics enabled and from 4.015 to 2.195 in ordinary captures. On the fast pass 12 of 22,285 such samples keep history. Diagnostic RMS falls from 2.128 to 1.841, while ordinary RMS rises from 2.064 to 2.139. The fast pass shows less stale history without a repeatable reduction in total error.

## Reworked HarborWard

The [new scene comparison](../../build/gi-quality/newward/matched/Findings.md) uses the authored Junction setup with the first 87 frames of Travel and Light, plus a separate 60 cm translation ending at the supplied Mirror camera. GI filtering is on. The control uses the original shading code with an intermediate executable that already had the revised stop age. It is a shader control. The full 2,070-frame tour was not run.

* During the fixed-camera light motion, TAA balcony / side wall RMS changes from 0.269 / 0.355 to 0.302 / 0.340. With both camera and light moving the same measurements are 1.849 / 1.109 to 1.809 / 1.153. Balcony and side wall gradients in motion change from 8.78 / 10.22 to 8.67 / 10.12.
* The mirror uses the deterministic path. With TAA off, moving facade RMS is effectively unchanged at 8.46. With TAA on, median horizontal displacement relative to the held appearance falls from 0.592 to 0.449 px and arrival RMS falls from 13.66 to 11.31. Moving gradient rises from 6.43 to 6.94, moving RMS rises from 6.71 to 6.91 and +8 RMS rises from 2.42 to 2.47. The awnings show a similar trade-off. These reflected-plane tracks approximate a facade with relief. The settling target is each run's own held image.

## Reference limitations

The [RTXGI reference protocol](../../build/gi-quality/reference/Protocol.md) matches the bakery camera and 409 source inputs with authored lights, sky and emissives. The two validated seeds each accumulate through 256, 1024 and 4096 spp with caches and auto-exposure off. The [reference files](../../build/gi-quality/reference/bridge3) stay separate from trials. Compare components before applying the same filmic transform. The gain controls multiple transport paths. It stayed at 1.

The [grazing-angle study](../../build/gi-quality/reference/Grazing.md) traces much of the lit paving bias to normal-map filtering. A source-texel quadrature predicts direct luminance 0.08943, compared with 0.08941 in the path tracer and 0.10588 in the renderer. Renormalized normal mips discard subpixel variance. A binary facing test on the remaining normal raised stationary jitter RMS on the bollard tile from 1.27 to 9.20. Screen derivatives also underestimated variance. Both changes were rejected. Recess radiance still varies between seeds, and differences in visibility, BRDF and material filtering limit conclusions about transport.

The [final paired comparison](../../build/gi-quality/reference/Matched.md) shows better local contact. The bollard foot to nearby total luminance ratio changes from 0.991 to 0.987, still well above 0.853 in the path tracer. On a control pair within one paving surface, the bounce ratio falls from 0.920 to 0.916 toward 0.850. Both moves exceed the paired repeat differences. Across eight matched patches, the change in mean scene-linear total error (0.008526 to 0.008498) is smaller than the measured repeat difference of 0.000036. A general transport improvement remains unproven.

The equal-patch display error falls from 6.52 to 6.33 levels. Across 47,243 matched pixels, display-linear MAE falls 2.43% with equal patch weights. Three of eight patches clear the repeat criterion individually. Strong edge gradient error falls 2.13%, while full-frame display-linear MAE increases 0.82% and the bollard edge broadens by 0.073 px. The [original](../../build/gi-quality/streetDiag/street/run.json), [revised](../../build/gi-quality/streetMatched/street/run.json) and [repeat](../../build/gi-quality/streetMatchedRepeat/street/run.json) records retain the stationary inputs.

## Verification

The [PR run](../../build/gi-quality/pr2/pr_summary.json) includes policy checks, [20 unit and application checks](../../build/gi-quality/pr2/ctest-unit.log), [12 GPU and integration groups](../../build/gi-quality/pr2/ctest-gpu.log) and [24 PG06 checks](../../build/gi-quality/pr2/visual/report.html). All passed. The visual selection was PG06 only. The full visual suite remains stopped. The [PG08 budgets](../../build/gi-quality/pg08b/report.html) passed in all three cases.

| Check | Final observation |
| --- | --- |
| Moving reflection, TAA off / on | Maximum drift 0.25 / 0.52 px, trail 0.25 / 0.75 px, bar width error 0.01 / 0.18 px, masked area error 0.6% in both |
| Static bars, held / moving remote light | Adjacent step RMS 0.88 / 0.54 levels |
| Light off / on | First frame achieves 51.7% / 64.8% of held step. On reaches 68.4%, 79.0%, 85.7%, 91.5%, 96.4% and 100.1% at +1, +4, +8, +16, +32 and +64 |
| Moving Sponza brick | Worst matched-pair p99 1.928 levels, no samples changing by eight levels or more |
| Lantern turn / walk | Peak silhouette and grille changes 36.69 / 25.12 levels, limit 64 |

The [final submission matrix](../../build/gi-quality/matrixprod.log) passed all 16 checks. It exercised four RenderCore cases with inline and threaded submission, each with async compute enabled and disabled. The final [ZenApp smoke tests](../../build/gi-quality/confirmed.log) captured active compute probes on the small reflection fixture with both filters in inline mode with async compute enabled and in threaded mode with it disabled. Hardware runs also checked the TAA-only and both-off cases. The large Bistro compute field was still preparing at the requested capture frame, so those runs correctly refused to export missing data. The smaller scene establishes fallback operation only. All 35 changed SPIR-V modules passed Vulkan 1.3 validation.

In [ZenEditor](../../build/gi-quality/editor), the five isolated sessions used a 1920 × 1080 render target, threaded hardware tracing and Vulkan validation. The Bistro walk, arch, brass and original HarborWard window checks used the viewport dolly and reversal. I toggled TAA on the walk and window. The posts, base plates, arch trim and window divisions remained distinct at the inspected stops. For Junction I stepped through the saved approach, an intermediate direction, the frame 160 direction and the return. No persistent duplicate edges stood out in the scaled viewport. These qualitative checks approximate the moves. The continuous ZenApp replays measure transient errors, including the Junction regression. All five editor sessions exited cleanly without a reported validation error.

Reproduction from the engine root with the local test assets installed uses these commands.

```powershell
$env:DISABLE_VK_LAYER_reshade_2 = '1'
$python = 'build/venv/Scripts/python.exe'
& $python ZenTest/Runner/zen_test.py run --tier pr --playground PG06
& $python ZenTest/Runner/zen_test.py run --tier perf
```

## Cost on RTX 5080

The [baseline](../../build/gi-quality/costA1/run.json) and [revised](../../build/gi-quality/costB1/run.json) launches use the release ZenApp in place (SHA-256 prefixes `3bb29579e81b` and `d7afdb57cdc6`). The 1080p windowed runs have vsync, validation and diagnostic exports off. Both use the same setup, environment, fixed step, camera, threaded hardware rendering, culling, GI filtering and TAA. Async compute is off. Exclude 20 warmup frames and 36 initial stationary frames. Each entry below is the median in milliseconds over 96 moving frames per launch. The [baseline samples](../../build/gi-quality/perfA.json) and [revised samples](../../build/gi-quality/perfB.json) include the 10th and 90th percentiles.

| Metric | Three baseline medians | Three revised medians |
| --- | --- | --- |
| Render-loop CPU wall time | 43.41, 43.54, 43.54 | 43.05, 43.07, 43.14 |
| RHI translation | 1.187, 1.188, 1.199 | 0.986, 0.991, 0.976 |
| RHI submission | 0.045, 0.045, 0.044 | 0.051, 0.052, 0.052 |
| RHI wait | 0.120, 0.117, 0.115 | 0.177, 0.188, 0.182 |
| Sum of GPU node timestamps | 10.37, 8.82, 10.44 | 8.26, 8.32, 8.30 |
| Glossy temporal | 0.272, 0.227, 0.273 | 0.229, 0.230, 0.229 |
| Diffuse GI filter | 0.772, 0.565, 0.780 | 0.560, 0.561, 0.559 |
| Forward tone map | 0.130, 0.128, 0.130 | 0.133, 0.134, 0.134 |
| TAA resolve | 0.174, 0.094, 0.176 | 0.109, 0.109, 0.109 |

All six runs report 41 timed graph nodes, 8,977 MiB peak device-local allocation and zero median caller-blocked time. CPU wall time includes waits. Worker and GPU times overlap. Their sum cannot measure frame latency. The ray-count launches are separate. Hardware totals at frames 113 / 114 were [18,130,944 / 18,845,160](../../build/gi-quality/rayA/taa/run.log) and [18,130,944 / 18,845,169](../../build/gi-quality/rayFinal/taa/run.log). The requested ray budget did not change.

The [baseline](../../build/gi-quality/traceA/summary.json) and [revised](../../build/gi-quality/traceB/summary.json) Nsight GPU Trace captures each cover 24 frames after frame 100. Both verify fullscreen 3840 × 2160 framebuffer, render and GI extents, hardware screen probes and an active TAA pass. The setup and camera hashes match. Clocks were unaltered. The capture backend stalled the RHI worker for about 27 seconds on both exports and recovered. Do not use that CPU interval for profiling.

| Trace measurement | Baseline | Revised |
| --- | ---: | ---: |
| Frame interval p10 / median / p90, ms | 41.99 / 47.09 / 71.31 | 44.45 / 45.59 / 52.89 |
| Frame interval p95, ms | 71.33 | 52.92 |
| DRAM bandwidth p10 / median / p90, % of sustained peak | 10.85 / 17.05 / 18.18 | 14.02 / 16.29 / 16.63 |

Bandwidth uses the finite values of `dram__sectors.avg.pct_of_peak_sustained_elapsed` (23 baseline, 24 revised). The two single traces and the variation across later frames of the 1080p runs do not establish a speedup. End-to-end input-to-display latency was not instrumented.

```powershell
& $python Tools/profile_hybrid_gi.py --setup build/gi-eval-bistro/filtered/view.zenrender `
    --backend hardware --camera-path build/gi-eval-bistro/filtered/walk.json `
    --output build/gi-quality/fresh-trace --start-after-frames 100 --frames 24 `
    --taa=1 --async-compute 0 --clocks unaltered
```
