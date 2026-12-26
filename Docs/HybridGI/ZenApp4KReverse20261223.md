# Bistro temporal reverse visibility at native 4K

The [visibility counters](ZenApp4KVisibility20261223.md) showed 5.47 million fixed-view reverse queries per frame, of which 51,579 were blocked. The [outgoing cache coverage study](ZenApp4KOutgoing20261223.md) could avoid only 0.132 million first-hit queries even with protected entries and matched producers. The next screen targeted the cost of computing the temporal pair weight. It did not change the cache, lobe rates, direct visibility, random dimensions of the original draws, or ray limits.

## What the estimator changes

In [GIPairTested](../../ZenRender/Shaders/GI/restir_pair.glsl) the reverse segment affects only the balance weight of the fresh hit. Let $m$ be the center mass, $n$ the source count and $d$ the unoccluded source density in the center measure. Define $s(d) = m / \max(m + nd, 10^{-30})$. A binary reverse visibility result $v$ gives the original share $s(vd)$. The trial used

\[
    s(d) + 2 B \left[s(vd)-s(d)\right], \qquad P(B=1)=1/2.
\]

An independent hash of the frame and 8 × 8 workgroup selected the correction. With the coin off the reverse query is unnecessary. With it on, a clear segment leaves the share unchanged. A blocked segment can increase the corrected share to nearly two. This keeps the conditional mean and adds variance when visibility differs. Neighbors share the coin so spatially correlated errors are possible. Only full-rate temporal binary pairs with no reservoir weight limit use the experiment. The spatial path, layered transport and bounded-weight case keep the original test. A reconnected winner still pays the original forward visibility check.

The [float32 sweep](../../build/gi-4k-5ec349ec/rev-numeric.csv) covered both visibility states, 14 center masses, 14 densities and 120 counts. The two coin outcomes averaged to the original share within 5.97 × 10⁻⁸ over 47,040 cases. This verifies the weight calculation conditional on the inputs. It cannot establish equivalence of quantized temporal feedback, spatial correlation or a nonlinear denoiser.

## Measurements and decision

**Reject.** Both orders showed slower mean and p95 application intervals on both views. The experiment produced a measurable GPU improvement in a base-clock capture. It did not repeat at the application level. No city runs or full acceptance suites were started for this candidate.

The [application ledger](../../build/gi-4k-5ec349ec/rev-presents.csv) covers the same native 3840 × 2160 Street setup and walk, RTX 5080, Release Vulkan hardware RT, fullscreen, threaded RHI, GPU culling, TAA, ReSTIR, REBLUR and full-rate lobes as the [cache study](ZenApp4KOutgoing20261223.md). Async compute, validation, VSync, UI, scaling and frame generation were off for timing. There were 128 hidden frames followed by 200 scored fixed intervals or 335 walk intervals. QPC measures successful present calls. Display pacing and drops remain unknown.

| Run order | View | Retained mean / p95 ms | Trial mean / p95 ms | Retained → trial intervals over 50 ms |
|---|---|---:|---:|---:|
| Control then trial | Fixed | 44.91 / 51.16 | 46.80 / 55.67 | 27 → 40 |
| Trial then control | Fixed | 44.69 / 46.54 | 45.32 / 53.84 | 5 → 14 |
| Control then trial | Walk | 39.24 / 50.62 | 40.02 / 54.15 | 24 → 41 |
| Trial then control | Walk | 38.66 / 47.02 | 39.28 / 49.00 | 2 → 17 |

The first pair reuses the earlier control. The reverse order was consecutive, including a shader rebuild. [Adapter samples](../../build/gi-4k-5ec349ec/rev-clocks.csv) with GPU utilization at least 95% and memory use above 13,000 MiB gave median graphics clocks of 2970–3000 MHz across the eight runs. They include warmup and are too sparse to explain individual slow frames.

[Eight-frame counters](../../build/gi-4k-5ec349ec/revmeasure-events.csv) after warmup recorded 2.738 million tests out of 5.470 million eligible fixed reverse segments, and 2.820 of 5.633 million moving. The tested samples included 25,805 and 22,487 zero fractions respectively. The floating-point ratio also produced positive corrections on nonzero fractions, so the correction counter cannot be used as a blocked-ray count. About 26,142 and 22,811 center shares exceeded one. None were negative or nonfinite. The final reconnection still tested 5.569 and 5.742 million segments and rejected 32,909 and 28,841 occluded winners.

The separate [Nsight Graphics trace](../../build/gi-4k-5ec349ec/rev-nsight.csv) used the project profiler and 12 frames after a 150-present trigger at base clocks. Median / p95 fell from 56.02 / 62.76 to 54.44 / 54.91 ms. Diffuse shade fell from 14.28 to 12.96 ms, with traffic dropping from 4.01 to 3.92 GB. Active lanes went from 68.01% to 68.77%, active warps from 28.59% to 28.82% of peak, L1 stalls from 30.02% to 32.47% and RT stalls from 49.52% to 45.38%. Compiler registers rose from 118 to 119, with zero median local sectors in each diffuse range. The trace cannot isolate spills. The [ordinary-clock profiled launch](../../build/gi-4k-5ec349ec/rev-timestamps.csv) also reduced median diffuse time, from 12.59 to 11.83 ms. Mean engine interval rose from 42.43 to 42.78 ms and completion wait from 18.18 to 21.56 ms. Peak VMA device-local allocation remained 13.53 GiB. Overlapping ranges, waits and different clocks preclude inferring end-to-end savings by subtraction.

[Fixed full-frame RGB](../../build/gi-4k-5ec349ec/revcorr-linear.csv) changed by +0.000264% in mean and +0.00193% in temporal variance. The [diffuse crop](../../build/gi-4k-5ec349ec/rev-crop-variance.csv) changed by −0.000186% and +0.00444% respectively. The maximum full-frame walk RMS was 0.000159. On the same [disocclusion proxy and light toggles](../../build/gi-4k-5ec349ec/revcorr-crop.csv) the maximum rejected-reprojection diffuse RMS was 0.000125 and maximum toggle full-image RMS was 0.000138. These are short comparisons against the retained output. The previous visual-suite failures remain unresolved.

The [restoration log](../../build/gi-4k-5ec349ec/revfinish-safe.log) and [evidence archive](../../build/gi-4k-5ec349ec/reverse-evidence.zip) record build identity, experimental source snapshots, measurements and trace hashes. No sampled correction is enabled in the restored configuration. Neither native 4K milestone passes.
