# Receiver history review

**Decision** — proceed to Phase 4 with eight history frames and two à-trous passes for evaluation. Keep defaults unchanged. The receiver filter reduces variance and rejects the tested reveals. Isolated bright pixels around thin geometry during motion still need review at playback speed.

## Reprojection

[Receiver history](../../ZenRender/Shaders/VoxelGI/per_pixel_diffuse_moments.glsl) follows the last accepted GI frame. Sky and bounce keep separate effective counts. The compact sky stays current. The next frame reads the temporal estimate before the spatial filter. Each moving tap must match identity, facing, coverage, depth and normals. Partial support contributes proportionally.

Two regressions surfaced in Bistro. A tap on a parallel surface at (743, 749) on frame 34 had matched the same ID despite being 3.85% nearer. The [projected depth test](../../ZenRender/Shaders/VoxelGI/per_pixel_diffuse_reprojection.glsl) now accounts for slope. Rejecting every mixed-coverage edge also discarded history on nearly stationary geometry. Stationary taps now require an exact guide match. Moving taps match both four-sample masks and lose confidence as projected overlap decreases.

In the [turn and stop crop](../../build/per-pixel-diffuse/phase3-main/detail/stability.json), none of 2,199 trials with a nearer prior footprint inherited lighting. The [walk band](../../build/per-pixel-diffuse/phase3-main/walk/stability.json) rejected all 3,132 such trials. Neither check found an accepted prior when every contributing ID differed. On the [0.02-pixel turn](../../build/per-pixel-diffuse/phase3-main/pt/turn.json), 780 of 107,423 mixed pixels with unchanged identity and coverage changed by at least 30 display levels. The [earlier build](../../build/per-pixel-diffuse/phase3-check8/pt/turn.json) had 23,116 such changes.

## Filter choice

These [measurements](../../build/per-pixel-diffuse/stability.py) use the HDR walk with advancing samples on frames 10–12, TAA off and the [Phase 2](PerPixelDiffusePhase2.md) tracking rules. The first three RMS columns measure signed changes in scene-linear sky plus bounce, in irradiance divided by π before primary response. The display columns include the rest of the scene.

| Footprint | Pairs | Raw RMS | Temporal RMS | Final RMS | Display RMS | Ten-level reversals |
|---|---:|---:|---:|---:|---:|---:|
| Pixel | 1,235,058 | 0.27094 | 0.03479 | 0.01788 | 5.18 | 2,467 / 526,437 |
| 8 × 8 | 13,479 | 0.03759 | 0.00584 | 0.00527 | 1.87 | 3 / 5,822 |
| 16 × 16 | 2,933 | 0.01849 | 0.00330 | 0.00316 | 1.32 | 0 / 1,192 |

[Four frames](../../build/per-pixel-diffuse/phase3-short/walk/stability.json) raised pixel RMS to 7.19 and 8 × 8 RMS to 2.49 display levels. [Three spatial passes](../../build/per-pixel-diffuse/phase3-wide/walk/stability.json) reduced these to 4.67 and 1.77 at eight frames, but reproduced less of the [RTXGI-aligned two-pixel gradient](../../build/per-pixel-diffuse/phase3-main/pt/edges.json) at pose 7. Shop and grille gains fell from 0.881 and 0.833 to [0.852 and 0.799](../../build/per-pixel-diffuse/phase3-wide/pt/edges.json). Paving and foliage still differ substantially from the reference.

Across 113,306 fully covered receivers during frames 35–38 after stopping, RMS temporal standard deviation fell from 0.16616 raw to 0.02197 temporal and 0.00844 final. Final deviation was 0.00566 by frames 39–42. [Mixed edges](../../build/per-pixel-diffuse/phase3-main/detail/edge-stability.json) remained noisier than interiors over the eight stopped frames, 4.90 versus 3.44 display levels. Inspect the [raw](../../build/per-pixel-diffuse/phase3-main/detail/raw-34.png), [resolved](../../build/per-pixel-diffuse/phase3-main/detail/final-34.png) and [display](../../build/per-pixel-diffuse/phase3-main/detail/display-34.png) crops separately.

## Independent checks

The [matched RTXGI pair](../../build/per-pixel-diffuse/phase3-main/pt/metrics.json) uses the non-emitting package from Phase 2. Total mean scene-linear luminance was 0.489% and 0.461% above RTXGI. The road shadow steps were 0.09293 and 0.09286 versus 0.08653 and 0.08636. Total color cannot establish diffuse bias. Disabling specular and reducing world capacity from 262,144 to zero left all [checked diffuse words](../../build/per-pixel-diffuse/phase3-main/zero/cache-independence.json) identical across both crops.

[Eight GPU cases](../../build/per-pixel-diffuse/phase3-impl/coverage-matrix-summary.log) passed across the four execution modes, including declined submissions. The [Release walk](../../build/per-pixel-diffuse/phase3-main/walk/zen.run.json) and [reference run](../../build/per-pixel-diffuse/phase3-main/pt/zen.run.json) record application, input and shader hashes. A [capture-free sample](../../build/per-pixel-diffuse/phase3-main/cost/cost.json) on the RTX 5080 at 2240 × 1260 measured a median 4.80 ms across diffuse pass timestamps. This excludes specular and shared work. The [72-frame sequence](../../build/per-pixel-diffuse/phase3-main/playback/index.html) is an intermediate review build. Both replacement decisions remain pending.
