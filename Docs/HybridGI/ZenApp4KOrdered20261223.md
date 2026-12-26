# Native 4K GI handoff, 23 December 2026

Paused at the user's request. Both 30 and 60 FPS gates remain open. Keep the [approved static BLAS layout](ZenApp4KStatic20261223.md) and earlier validated changes. The ordered opaque draw experiment is archived and excluded from the restored renderer. It batched commands in forward order while keeping both material evaluations.

## Fixed camera screen

ZenApp Release, RTX 5080, native 3840×2160, unchanged grouping policy, 200 scored normal-clock present intervals per run. One screen per scene gives no estimate of repeatability. Times are mean / p95 in milliseconds.

| Scene | Retained | Ordered | Draws → batches + direct |
|---|---:|---:|---:|
| Harbor Ward New | 37.75 / 51.05 | 35.42 / 37.50 | 3,897 → 311 + 464 |
| Cyberpunk | 39.42 / 43.36 | 42.58 / 55.73 | 5,318 → 248 + 483 |

Cyberpunk regressed. No moving or broad quality sign-off was attempted for ordered draws. The [archive](../../build/gi-4k-5ec349ec/ordered-evidence.zip) includes exact before and after bytes for eight files under `screen-source/ordered`, hashes, run commands, timing data, comparisons and rebuild metadata. Raw captures remain in the run directories.

## Two separate correctness issues

* [Earlier ownership probes](ZenApp4KPrimary20261223.md) found 763 differing materials in New and 4,265 in Cyberpunk. At those coordinates the ordered screen differed from retained output by at most 1 and 2 RGB8 levels respectively. New's emitter at (2798, 1314) stayed (218, 203, 184). These are color checks using previous masks. The ordered screen did not independently verify winning primitive IDs or emission.
* All 12 bright same-material Cyberpunk highlights in the selected group matched exactly in linear RGB, including the 46,656 peak. The earlier deferred reconstruction lost highlight energy even with matching materials. Preserve derivative-based GGX integration separately from the ownership fix.

If resumed, establish which covered primitive wins overlapping draws before reusing any G-buffer material. Equal depth and node alone are insufficient. Removing duplicate opaque shading remains unresolved. See the [pixel groups](../../build/gi-4k-5ec349ec/ordered-parity.csv) and [individual samples](../../build/gi-4k-5ec349ec/ordered-examples.csv).
