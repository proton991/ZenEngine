# Pipeline preparation and persistence

ZenEditor starts preparing hardware GI pipelines as the workspace opens, even
without a scene. It admits the first jobs before a command-line scene request.
The viewport shows how many view pipelines are ready and how long the oldest
required job has been pending. The view, Play and scripted captures can proceed
while unrelated background pipelines finish.

## Controls

| Editor option | Behavior |
| --- | --- |
| `--pipeline-full` | Force GI and require all distinct stock keys selected for the device and current settings before a successful exit. An empty or unsupported list fails. |
| `--pipeline-serial` | Use the blocking stock warmup control and the ordered RHI path. |
| `--pipeline-workers=N` | Request 1–16 workers, default 8, capped at half the reported hardware threads with a minimum of one. Inline execution, unsupported backends and pipeline statistics use the ordered path. |
| `--pipeline-original-order` | Preserve insertion order within the required and background groups for comparisons. |
| `--pipeline-learn` | Collect portable descriptions and resolve compatible records on subsequent threaded launches. This experiment is opt-in. |
| `--interaction-test` | In a visible window, run the Preprocess action after the first UI submission and repeat during preparation. Require panel draw commands and wait for the submitted frame. Use an isolated settings directory. |

The Output panel displays the cache path, size, load or checkpoint result and
accepted payload size. Its rebuild button schedules an empty start without
deleting the previous snapshot. First-use tracing runs in the full, serial and
interaction fixtures. Graphics fields use the canonical word order in
`ZenRender/Source/Pipeline/PipelineFields.h`. Join the admission, scheduling and
terminal events by live key within a process. Use content keys across launches.
A successful driver seed load alone says nothing about individual pipeline hits.

## Scheduling and ownership

* RenderCore starts the radiance cache updates first. The stock list includes
  both individual and grouped geometry programs when grouping is enabled,
  the acceleration structure budget is unrestricted and the alternate exists.
  Once a view is available its live pass declarations determine required work.
  Scene, applied settings, target, shader and surface revisions refresh the list.
  Matching pending jobs keep their tickets and elapsed times. A background job
  needed by the view moves up the queue. Obsolete jobs are cancelled.
* ZenRender owns the canonical keys, 32 pending tickets and 256 resident entries.
  Only the render owner polls and publishes. A demand lookup promotes and joins a
  pending ticket. Unpredicted draws retain their synchronous creation path.
  Startup can use the worker pool before a scene opens. With a view, ordinary
  background admissions use at most four slots. A full portable
  database leaves room for UI, upload and capture pipelines.
* ZenRHI retains immutable inputs and bounds running plus queued work to 32.
  Ordered ray tracing, binding tables and shader overrides stay on the RHI
  thread. The editor spaces ordered admissions across presentation opportunities.
  Queue cancellation normally removes the job. A native call already running
  finishes and its unclaimed result is released through the normal resource lifetime.
  Ticket completion does not require an owner callback.
* Vulkan uses a shared internally synchronized cache. Native graphics and compute
  factories use the existing thread-safe resource allocator and retained shader
  state. Fault reporting that walks live queues runs on the RHI owner. The render
  owner fences parallel creation and orders snapshots after other RHI work.
  Shutdown joins workers before destroying the device.

## Disk policy

The editor uses `pipeline-cache.bin` under its settings directory. ZenApp
only persists with `--pipeline-cache=<file>`. Launch inputs are protected,
including aliases through the recovery and lock paths. No code clears the
driver cache.

ZenCore checks size before allocating and caps each file at 128 MiB including
the trailer. Vulkan validates header version, device, vendor, UUID, length and
checksum. Initial bytes are released after initialization. A failed read,
incomplete snapshot, device loss, stale generation or failed atomic replacement
leaves the existing file intact. One nonblocking OS lock serializes publishers.
The file identity, size and modification time of both seed and marker must
still match. The reserved temporary name includes the lock file identity.

An over-budget snapshot records the required size in `.recovery`. The next
controlled run starts empty, prioritizes the active view or stock GI list
and publishes only a complete snapshot that fits. A second overflow stops
automatic empty starts for that configuration. A manual rebuild can retry.
Never truncate a native payload. A clean exit saves before device destruction.
Dirty idle checkpoints require no presenting window, a ready view and no pending
batch tickets. Snapshots run on the owner, file I/O owns the resulting buffer,
and teardown joins the writer. The minimum interval is five minutes.

Portable `pipeline-records.bin` is a separate, bounded description database
with 256 entries, 16 KiB per record and 4 MiB total. Collection follows actual
use. It checks the GPU and rendering configuration and shader content, skips
unresolved or unsupported recipes and shares live keys with the stock and
view lists. It contains no GPU handles or per-scene native snapshots.

## Reproduction

From the root with a Release build, run the GPU-labelled editor fixture on
Windows. The scene command uses the cooked fixture prepared by the cache test.

```powershell
ctest --test-dir build/x64-windows-msvc-release -L gpu -R '^EditorPipelineCache$' --output-on-failure
$python = 'build/venv/Scripts/python.exe'
& $python Tools/measure_pipeline_startup.py --workers=8
& $python Tools/measure_pipeline_startup.py --workers=8 --original-order
& $python Tools/measure_pipeline_startup.py --interaction
& $python Tools/measure_pipeline_startup.py --interaction --scene=build/x64-windows-msvc-release/ZenTest/AppEditor/editor-pipeline-cache/scene.zenasset
```

The fixture uses fresh settings and uniquely named editor hard links on the
build volume. It checks NVIDIA GLCache pair creation, lock ownership during
the run and release afterward. It never removes driver entries. Do not relink
the editor during a run. The fixture archives the executable and input hashes,
arguments, adapter and driver, raw logs, timings, coverage, memory and snapshot
identities under a new directory in `build/checks`. Python and MSVC use the same
QPC epoch. Launch precedes process creation. The interaction clock ends after a
normal UI frame containing the panel has completed on the GPU. Physical display
scanout and OS input-device latency are outside that measurement.

## Reference measurements, 16–17 December 2026

Ryzen 9 9950X3D, RTX 5080, NVIDIA 621.47, Vulkan, MSVC Release, threaded RHI,
1440 × 900 editor, prebuilt SPIR-V. Local evidence is under
`build/checks/pipeline`. The serial control was based on ZenEngine `e5fdc4a5`,
ZenRHI `fd2df867` and ZenRender `e7d7c12d`. The uninstrumented cold control took
100.844 s from initialization to 27 ready. With tracing and a scene request,
serial preparation took 98.373 s and the first complete scene submission was
104.411 s after launch. Both are single observations.
A matched visible serial trial on the final editor took 95.768 s to prepare
the stock list, 101.741 s from launch to interaction and 101.749 s to the
completed scene. The scene request came at 97.480 s. Its 4.270 s request
interval excludes stock preparation. In normal operation the request begins
immediately, so its interval also includes the view's own cold compilation.

### Forced hidden GI list

Every cold trial in the worker sweep used the same 27 content keys and
prebuilt shader hashes. The first three rows used editor build `48a6bc64`.
The repeated 16-worker trial and the release measurements below used
`483debf6` (SHA-256 prefixes). Times are medians with the observed range.

| Order | Workers | Trials | Admission to ready, s | Launch to ready, s |
| --- | ---: | ---: | ---: | ---: |
| Original | 8 | 3 | 25.053 (25.035–25.060) | 26.763 (26.758–26.822) |
| Longest families first | 8 | 3 | 21.438 (21.338–21.581) | 23.164 (23.034–23.383) |
| Longest families first | 12 | 3 | 14.023 (13.908–14.681) | 15.761 (15.615–16.377) |
| Longest families first | 16 | 3 | 15.498 (15.092–15.750) | 17.174 (16.801–17.469) |

Eight was the smallest tested count meeting the initial 22 s median.
The best repeated median leaves **4.023 s to
the 10 s stretch target**. The default leaves about 11.5 s. Reordering moved
the last finishing job from the volume uncovered query to volume world-cache
shading at eight workers. First-view readiness on the small scene was 8.850 s
versus 8.987 s in original order in one paired trial.

Peak device-local allocation was 47.25 MiB in all four configurations.
The table shows cold medians except for the maximum gap between submissions.
Worker CPU time sums all compilation threads.

| Trial | Peak working set, MiB | Worker CPU, s | Worst gap, ms | Snapshot, bytes | Shutdown, ms |
| --- | ---: | ---: | ---: | ---: | ---: |
| `m8orig` | 2,690 | 158.34 | 17.50 | 9,318,062 | 198 |
| `m8` | 3,070 | 158.84 | 23.66 | 9,318,060 | 158 |
| `m12` | 3,534 | 142.84 | 19.61 | 9,318,057 | 202 |
| `m16` | 3,626 | 159.64 | 32.09 | 9,318,052 | 229 |

### Default eight-worker cache comparison

| Driver and engine state | Trials | Eight-worker preparation, s | Median launch to 27, s |
| --- | ---: | ---: | ---: |
| Both cold | 3 | 21.498 (21.336–22.160) | 23.243 (23.034–23.853) |
| Warm driver only | 1 | 0.191 | 1.444 |
| Saved seed only | 1 | 0.199 | 1.868 |
| Both warm | 5 | 0.0088 (0.0077–0.0090) | 1.261 (1.251–1.325) |

The repeated fixture in `forced` verified the same 27 content keys throughout.
Cold initialization to ready took 21.498 s median. Worker CPU time summed to
159.36 s median. The largest working set was 3,184 MiB and tracked device-local
allocation peaked at 47.25 MiB. Median snapshot size was 9,318,057 bytes.
Median shutdown took 177 ms cold and 102 ms warm. Worst cold submit gap was 21.3 ms.

### View and interaction

The visible no-scene trial handled the action at 1.811 s. In the three cold
scene trials in `interact`, interaction completed at 1.749 s median
(1.743–1.810), the required list at 8.758 s (8.740–8.772) and the first
GPU-completed scene at 8.828 s (8.806–8.839), 7.109 s after the request.
There were 48–49 scheduled actions per trial. Per-run p95 response times
were 31.8, 32.7 and 33.6 ms. The worst response was **638 ms**. The p95
submit interval was at most 14 ms, with a worst gap of 736 ms during ordered
ray tracing. Five warm scene launches reached interaction in 1.296 s median
(1.281–1.306) and completed the scene in 1.421 s (1.405–1.432).
Native calls cannot be preempted.
Closing with 31 pending requests
cancelled them and took 6.85 s to drain and exit. No leaked allocations were
reported. The longest synchronous first-use wait was 628 ms in the visible
serial trial and 16 ms in the first scheduled scene run. The latter recorded
41 first-use live hits and zero pending joins.

Matched warm scene runs took 1.476 s median (1.448–1.493) versus 1.639 s
(1.595–1.681) with serial preparation. Portable replay resolved 41 records,
skipped three unsupported ones and increased first-use live hits from 41 to 42.
The paired warm opens took 1.573 s with replay and 1.519 s without. This did
not justify enabling extra background work by default.

An instrumented editor switched to the PG07 volume scene while compiling,
changed to PBR, restored GI, moved the camera, started and stopped play,
invalidated one shader and opened the scene again. Movement admitted no new
pipeline. Invalidation admitted one and reused 44. Reopening reused 54.
The validation runs covered opaque, thin-only and mixed thin/volume content,
GI and PBR, inline and threaded. The PBR captures matched exactly across RHI
modes. GI mean absolute differences were 0.014–0.031 per 8-bit channel.

### Persistence and runtime cost

A copied real cache of 65,153,719 bytes grew to 73,265,372 bytes and the next
process accepted 73,265,356 payload bytes. Reading the file on that restart
took 36 ms before native validation. In a separate editor trial, denying
atomic replacement preserved all 67,949,418 bytes of the previous file.
Peak process working set in the growth trial was 1,442 MiB and 696 MiB on restart.
Reloading with the two changed glossy modules resolved 38 portable records,
skipped two stale shader digests and accepted the existing native seed.
Two simultaneous ZenApp processes loaded the same missing generation.
Only one published. Killing the next
process after seed acceptance left the file unchanged and a fourth accepted
it. Injected boundary tests cover the 128 MiB ceiling, incomplete priority
sets, stopped rebuilds, stale replacement, failed saves and checkpoint ownership.

Minimizing the editor with a completed view published a 4,662,359-byte
checkpoint. After restoring the window and forcibly terminating the process,
the next launch accepted 4,662,343 native payload bytes from that checkpoint.
The observed growth supports a trial ceiling. Long production-session growth
and machine-specific memory pressure remain open measurements.

The Release ZenApp comparison used the original and updated sources, each
linked in place at `build/x64-windows-msvc-release/bin/ZenApp.exe`. Both used
`Cache/SceneAssets/NewSponza_Transmissive/Desktop4K/Entrance.zenrender`, a
fixed camera and step, hardware GI, threaded RHI, async compute off, windowed
native 3840 × 2160 for framebuffer, render and GI. Runs `old1`–`old5` and
`new1`–`new5` used the same cache sequence. Startup trial zero is excluded.
Frame 90 was captured and excluded from the warmed interval.

| Metric over five launches | Original | Updated |
| --- | ---: | ---: |
| First profiled CPU frame, ms | 29.15–29.41 | 28.81–29.34 |
| Median CPU frame, frames 31–89, ms | 29.19–29.24 | 29.14–29.25 |
| Median sum of GPU pass timestamps, ms | 43.85–43.90 | 43.83–43.89 |
| Peak tracked device-local allocation, MiB | 9,473.8 | 9,473.8 |

GPU pass timestamps overlap and their sum is not GPU frame duration. The RHI
startup pipeline timer with a saved seed was 37.9–39.4 ms before and
38.5–38.9 ms after. Across builds the mean absolute image difference was
0.047–0.049 per 8-bit channel, comparable to repeated original runs
(0.046–0.049). The 99.9th percentile was one level in each comparison.

### Shader investigation

The two 64-bit glossy query modules share the material evaluation path in
`glossy_reflection_query.glsl`. Binary specializes constants 8 and 9 off,
thin specializes 9 off and volume uses the defaults. Combining them would
change transmission semantics. An isolated `spirv-opt --simplify-instructions`
trial validated all eight query module permutations. The plain bounce and
uncovered modules grew from 354,956 and 382,744 bytes to 356,584 and 384,256.
Six shader content keys changed and all 27 cases remained covered. Median
cold preparation was 21.497 s (21.451–21.750). Native volume uncovered
creation took 15.79 s median versus 15.74 s unchanged. There was no reliable
win. Production SPIR-V, render defaults and quality thresholds remain unchanged.

### Validation

All 19 unit and 12 GPU tests passed in the standard configuration. The
final run with `ZENTEST_GPU_FULL_MATRIX=1` passed all 12 GPU tests in 395 s.
RenderCoreGPU initially reached CTest's 180 s limit in the expanded GPU
matrix. It passed in 155.58 s in a separate fixture with a 680 s timeout
and in 153.75 s on a repeat with the original limit. The repository
timeout and quality limits are unchanged. All three PG08 microbenchmarks
passed at 1920 × 1080. The 4K Sponza comparison above ran separately.

The PR tier passed policy and standard CTest checks but **failed visual
validation**. PG01 through PG07 passed 129 of 168 cases. The original Release
ZenApp reproduced all 39 failures in the affected playgrounds. The comparison
matched setup, shader, scene, package and environment hashes across 16 views.
No cases entered or left the failing set. Individual image metrics varied
between runs.

| Playground | Passed | Original failures | Updated failures |
| --- | ---: | ---: | ---: |
| PG01 | 22/22 | Unchecked | 0 |
| PG02 | 14/14 | Unchecked | 0 |
| PG03 | 41/71 | 30 | 30 |
| PG04 | 8/16 | 8 | 8 |
| PG05 | 12/13 | 1 | 1 |
| PG06 | 21/21 | Unchecked | 0 |
| PG07 | 11/11 | Unchecked | 0 |

The local evidence index is `build/checks/pipeline/evidence.json`. The
reports under that directory are `pr7/visual/report.html`,
`beforeVisual/report.html` and `perf/report.html`.
