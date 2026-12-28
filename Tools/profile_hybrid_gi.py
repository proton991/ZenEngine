"""Profile ZenApp Compute GI or HWRT with NVIDIA Nsight Graphics GPU Trace.

Supply a prepared .zenrender setup. Overrides are explicit ZenApp startup arguments;
Data/engine.cfg is never edited. Fullscreen uses the display's native mode, and a
fullscreen capture is rejected if its framebuffer is not the requested resolution.
Base clocks are the default. Pass intervals may overlap and must not be summed into
frame time. Source-scene import and editor UI are outside the measured process.
summary.json records the state ZenApp reports. RTSS hooks ZenApp.exe unless it is
excluded there, so a capture taken while RTSS runs may include its overlay work.
"""
import argparse
import csv
import hashlib
import json
import os
from pathlib import Path
import re
import statistics
import subprocess

ROOT = Path(__file__).resolve().parents[1]


def rtss_running():
    """RTSS hooks presents by executable name and draws its overlay into the swapchain image."""
    tasks = subprocess.run(['tasklist', '/FI', 'IMAGENAME eq RTSS.exe', '/NH'], capture_output=True, text=True).stdout \
        if os.name == 'nt' else ''
    return 'RTSS.exe' in tasks

NSIGHT = Path('C:/Program Files/NVIDIA Corporation/Nsight Graphics 2026.3.1/host/windows-desktop-nomad-x64/ngfx.exe')
QUERY_EXTENSIONS = ('VK_KHR_acceleration_structure', 'VK_KHR_ray_query', 'VK_KHR_ray_tracing_pipeline')
RENDER_STATE = re.compile(r'ZenApp render: (\d+)x(\d+), async-compute=(.+?), RHI=(\w+), ray-provider=(\w+), '
                          r'ray-query=(\w+), diagnostics=(\w+)')
PRESENTATION_STATE = re.compile(r'ZenApp presentation: fullscreen=(\w+), framebuffer=(\d+)x(\d+)')
CULLING_STATE = re.compile(r'ZenApp culling: requested=(true|false), path=(\w+), reason=([^\r\n]*)')


def fingerprint(path):
    path = Path(path)
    with path.open('rb') as stream:
        digest = hashlib.file_digest(stream, 'sha256').hexdigest()
    return dict(path=str(path), bytes=path.stat().st_size, sha256=digest)


def running_renderers():
    """A minimized editor still owns GPU memory and can force the capture to page."""
    tasks = subprocess.run(['tasklist', '/FO', 'CSV', '/NH'], capture_output=True, text=True, check=True)
    names = {'zen_editor.exe', 'zenapp.exe', 'scene_renderer_demo.exe'}
    return [dict(name=row[0], pid=int(row[1])) for row in csv.reader(tasks.stdout.splitlines())
            if len(row) >= 2 and row[0].casefold() in names]


def environment_input(log, package):
    """Use the source selected by the renderer, including embedded lighting and fallback."""
    match = re.search(r"Scene environment source: (.+)$", log, re.MULTILINE)
    if not match:
        raise ValueError("ZenApp did not report the selected scene environment")
    source = match[1].rstrip()
    if source.startswith("file="):
        return dict(source="file", **fingerprint(Path(source.removeprefix("file="))))
    if source == "package":
        return dict(source="package", **package)
    if source.startswith("black ("):
        return dict(source="black", detail=source)
    raise ValueError(f"ZenApp could not load the scene environment: {source}")


def actual_state(log):
    """Latest reported state including GI activation."""
    renders = list(RENDER_STATE.finditer(log))
    presentations = list(PRESENTATION_STATE.finditer(log))
    culling = list(CULLING_STATE.finditer(log))
    assert renders and presentations, 'ZenApp did not report its render and presentation state'
    render, presentation = renders[-1], presentations[-1]
    assert culling, 'ZenApp did not report its requested and actual GPU culling path'
    gi_extents = list(re.finditer(r"ZenApp GI extent: (\d+)x(\d+), output=(\d+)x(\d+)", log))
    gathers = re.findall(r"ZenApp GI: gather=(\w+)", log)
    gi_extent = gi_extents[-1] if gi_extents else None
    return dict(gather=gathers[-1] if gathers else None, gi_width=int(gi_extent[1]) if gi_extent else None, gi_height=int(gi_extent[2]) if gi_extent else None,
                render_width=int(render[1]), render_height=int(render[2]), async_compute=render[3], rhi=render[4],
                ray_provider=render[5], ray_query=render[6], diagnostics=render[7] == 'true',
                fullscreen=presentation[1] == 'true', framebuffer_width=int(presentation[2]),
                framebuffer_height=int(presentation[3]), gpu_culling_requested=culling[0][1] == 'true',
                gpu_culling_paths=[dict(path=entry[2], reason=entry[3]) for entry in culling])


def table(path):
    return list(csv.reader(path.open(newline=''), delimiter='\t'))


def summarize(folder, frames):
    # Nsight appends _UNLOCKED when clocks are left unaltered. Discover the
    # exported tables instead of guessing from the requested clock mode.
    exports = sorted(path.parent for path in folder.glob('*/FRAME.xls'))
    if len(exports) != 1:
        raise ValueError(f'Expected exactly one GPU Trace table export in {folder}, found {exports}')
    base = exports[0]
    rows = table(base / 'FRAME.xls')
    assert len(rows) == 1 and rows[0][0] == 'GPU frame time', rows[:1]
    samples = [float(v) for v in rows[0][1:]]
    assert len(samples) == frames and all(v > 0 for v in samples), (len(samples), frames)
    passes = {}
    for row in table(base / 'D3DPERF_EVENTS.xls'):
        if row and row[0] != 'event_text':
            values = [float(v) if v else 0.0 for v in row[1:]]
            assert len(values) == frames, (row[0], len(values), frames)
            # Repeated labels (faces, cascades) are separate ranges; add them per frame.
            entry = passes.setdefault(row[0], dict(occurrences=0, samples_ms=[0.0] * frames))
            entry['occurrences'] += 1
            entry['samples_ms'] = [a + b for a, b in zip(entry['samples_ms'], values)]
    assert passes, 'No GPU pass labels were exported'
    for entry in passes.values():
        # The export writes 0 for a frame whose range was not recorded; exclude those frames.
        recorded = [v for v in entry['samples_ms'] if v > 0]
        entry.update(missing_frames=frames - len(recorded),
                     median_ms=statistics.median(recorded) if recorded else 0.0,
                     mean_ms=statistics.mean(recorded) if recorded else 0.0)
    ordered = sorted(samples)
    repro = {row[0]: row[1] for row in table(base / 'REPRO_INFO.xls') if len(row) >= 2}
    return dict(export_directory=base.name, frames=frames, median_ms=statistics.median(samples), mean_ms=statistics.mean(samples),
                p95_ms=ordered[int(.95 * (frames - 1))], max_ms=ordered[-1], samples_ms=samples,
                passes=dict(sorted(passes.items(), key=lambda item: -item[1]['median_ms'])), capture_info=repro)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--exe', type=Path, default=ROOT / 'build/x64-windows-msvc-release/bin/ZenApp.exe')
    parser.add_argument('--setup', type=Path, required=True, help='Prepared ZenApp .zenrender launch setup')
    parser.add_argument('--backend', choices=('hardware',), default='hardware')
    parser.add_argument('--output', type=Path, required=True)
    parser.add_argument('--nsight', type=Path, default=NSIGHT)
    trigger = parser.add_mutually_exclusive_group()
    trigger.add_argument('--start-after-ms', type=int, help='Elapsed-time trigger (default: 60000 ms)')
    trigger.add_argument('--start-after-frames', type=int, help='Trigger after this many presents on a fixed-step replay')
    parser.add_argument('--frames', type=int, default=30)
    parser.add_argument('--warmup-frames', type=int, help='Hidden ZenApp scene frames before camera playback')
    parser.add_argument('--gi-per-pixel-samples', type=float, choices=(0.25, 0.5, 1.0))
    parser.add_argument('--gi-cache-backend', choices=('none', 'hash-grid'))
    parser.add_argument('--max-duration-ms', type=int, default=9000)
    parser.add_argument('--async-compute', type=int, choices=(0, 1), default=1)
    parser.add_argument('--taa', type=int, choices=(0, 1), help='Override ZenApp temporal AA for the replay')
    parser.add_argument('--gpu-culling', type=int, choices=(0, 1), default=1,
                        help='Use compute culling/indirect draws, or force direct draws with 0')
    parser.add_argument('--fullscreen', action=argparse.BooleanOptionalAction, default=True)
    parser.add_argument('--width', type=int, default=3840)
    parser.add_argument('--height', type=int, default=2160)
    parser.add_argument('--clocks', choices=('base', 'boost', 'unaltered'), default='base')
    parser.add_argument('--hardware-events', action='store_true')
    parser.add_argument('--hardware-events-kb', type=int, default=10000)
    parser.add_argument('--event-buffer-kb', type=int, default=20000)
    parser.add_argument('--timestamps', type=int, default=100000)
    parser.add_argument('--multi-pass-metrics', action='store_true')
    parser.add_argument('--shader-profiler', metavar='ARCHITECTURE')
    parser.add_argument('--metric-set-name', default='Top-Level Triage',
                        help='Metric set used with --shader-profiler (it requires an explicit architecture and set)')
    parser.add_argument('--hybrid-hit-stream', action='store_true')
    parser.add_argument('--scene-path', type=Path, help='Held ZenApp scene poses during capture')
    parser.add_argument('--camera-path', type=Path,
                        help='ZenApp camera keys (fixed-step frames); must cover the capture, as the last key holds')
    parser.add_argument("--worker-timing", action="store_true", help="Record per-frame RHI CPU categories in the ZenApp profile")
    parser.add_argument("--gi-entry-frame", type=int, help="Request GI after profiling the initial PBR frames")
    args = parser.parse_args()
    if args.start_after_frames is not None:
        trigger_option, delay = '--start-after-frames', args.start_after_frames
    else:
        args.start_after_ms = 60000 if args.start_after_ms is None else args.start_after_ms
        trigger_option, delay = '--start-after-ms', args.start_after_ms
    executable = args.exe.resolve(strict=True)
    if executable.stem.casefold() != 'zenapp':
        parser.error('Profiling must launch ZenApp directly; other executables and aliases are not accepted')
    if not 1 <= min(args.width, args.height) <= max(args.width, args.height) <= 8192:
        parser.error('Width and height must be in 1..8192')
    if args.frames <= 0 or delay < 0 or not 0 < args.max_duration_ms < 10000:
        parser.error('Frames must be positive, delay nonnegative, and duration in 1..9999 ms')
    if args.warmup_frames is not None and not 0 <= args.warmup_frames <= 4096:
        parser.error('Warm-up frames must be in 0..4096')
    renderers = running_renderers()
    if renderers:
        parser.error(f'Close other Zen rendering processes before profiling, including minimized editors: {renderers}')
    source = args.setup.resolve(strict=True)
    setup = json.loads(source.read_text(encoding='utf-8'))
    package = Path(setup['packagePath']).resolve(strict=True)
    out = args.output.resolve()
    out.mkdir(parents=True, exist_ok=False)
    launch_setup = out / 'setup.zenrender'
    launch_setup.write_bytes(source.read_bytes())
    target_frames = max(30000, delay * 2 + args.frames)
    application = [str(executable), f'--setup={launch_setup}', f'--backend={args.backend}',
                   f'--fullscreen={int(args.fullscreen)}', f'--width={args.width}', f'--height={args.height}',
                   '--rhi=threaded', f'--async-compute={args.async_compute}', f'--gpu-culling={args.gpu_culling}',
                   '--vsync=0', '--validation=0',
                   '--fixed-step', '--no-ui', '--gpu-markers', f'--frames={target_frames}']
    if args.taa is not None:
        application.append(f'--taa={args.taa}')
    if args.gi_per_pixel_samples is not None:
        application.append(f'--gi-per-pixel-samples={args.gi_per_pixel_samples:g}')
    if args.gi_cache_backend is not None:
        application.append(f'--gi-cache-backend={args.gi_cache_backend}')
    if args.warmup_frames is not None:
        application.append(f'--warmup-frames={args.warmup_frames}')
    if args.gi_entry_frame is not None:
        if not 1 <= args.gi_entry_frame <= target_frames:
            parser.error("--gi-entry-frame must be within the run")
        application.append(f"--gi-entry-frame={args.gi_entry_frame}")
    if args.worker_timing:
        application.append(f'--profile={out / "worker"}')
    if args.hybrid_hit_stream:
        application.append('--hybrid-hit-stream')
    if args.camera_path:
        camera_path = out / 'camera-path.json'
        camera_path.write_bytes(args.camera_path.resolve(strict=True).read_bytes())
        application.append(f'--camera-path={camera_path}')
    if args.scene_path:
        scene_path = out / 'scene-path.json'
        scene_path.write_bytes(args.scene_path.resolve(strict=True).read_bytes())
        application.append(f'--scene-path={scene_path}')
    command = [str(args.nsight), '--activity', 'GPU Trace Profiler', '--exe', str(executable),
               '--dir', str(ROOT), '--args', subprocess.list2cmdline(application[1:]),
               '--env', 'DISABLE_RTSS_LAYER=1; VK_LOADER_LAYERS_DISABLE=VK_LAYER_RTSS; DISABLE_VK_LAYER_reshade_2=1;',
               trigger_option, str(delay), '--limit-to-frames', str(args.frames),
               '--max-duration-ms', str(args.max_duration_ms), '--set-gpu-clocks', args.clocks,
               '--hes-enabled', str(int(args.hardware_events)),
               '--allocated-hes-buffer-memory-kb', str(args.hardware_events_kb),
               '--allocated-event-buffer-memory-kb', str(args.event_buffer_kb),
               '--allocated-timestamps', str(args.timestamps), '--output-dir', str(out), '--auto-export']
    if args.multi_pass_metrics:
        command.append('--multi-pass-metrics')
    if args.shader_profiler:
        command += ['--architecture', args.shader_profiler, '--metric-set-name', args.metric_set_name,
                    '--real-time-shader-profiler']
    (out / 'application-command.json').write_text(json.dumps(application, indent=2) + '\n')
    (out / 'command.json').write_text(json.dumps(command, indent=2) + '\n')
    inputs = dict(executable=fingerprint(executable), nsight=fingerprint(args.nsight),
                  setup=fingerprint(source), package=fingerprint(package),
                  shaders=[fingerprint(p) for p in sorted((ROOT / 'Data/SpvShaders').rglob('*.spv'))])
    inputs['launch_setup'] = fingerprint(launch_setup)
    environment_paths = (setup.get('defaultEnvironment'), setup.get('rendering', {}).get('environment', {}).get('texturePath'))
    inputs['environment'] = [fingerprint(path) for path in sorted({Path(p).resolve() for p in environment_paths if p})
                             if path.is_file()]
    for key, path in [('camera', args.camera_path), ('scene', args.scene_path)]:
        if path:
            inputs[key + '_path'] = fingerprint(out / (key + '-path.json'))
    (out / 'inputs.json').write_text(json.dumps(inputs, indent=2) + '\n')
    overlay = rtss_running()
    if overlay:
        print('RTSS is running; unless ZenApp.exe is excluded there, this capture may include its overlay work', flush=True)
    with (out / 'launch.log').open('w') as log:
        process = subprocess.run(command, cwd=ROOT, stdout=log, stderr=subprocess.STDOUT, timeout=600)
    renderers = running_renderers()
    (out / 'other-renderers-after.json').write_text(json.dumps(renderers, indent=2) + '\n')
    assert not renderers, f'Other Zen renderers were present after the capture: {renderers}'
    locked_inputs = [inputs['executable'], inputs['launch_setup'], inputs['package'], *inputs['environment'], *inputs['shaders']]
    locked_inputs.extend(inputs[k] for k in ('camera_path', 'scene_path') if k in inputs)
    for captured in locked_inputs:
        if fingerprint(captured['path'])['sha256'] != captured['sha256']:
            raise ValueError(f'Measurement input changed during capture: {captured["path"]}')
    log = (out / 'launch.log').read_text(errors='replace')
    errors = [line for line in log.splitlines() if any(token in line for token in (
        '[error]', 'VUID-', 'SYNC-HAZARD', 'TARGET ERROR:', 'Using GI defaults after rejected configuration'))]
    assert process.returncode == 0 and not errors, (process.returncode, errors[:5])
    traces = list(out.glob('*.ngfx-gputrace'))
    assert len(traces) == 1, 'Nsight did not produce exactly one trace; inspect launch.log'
    inputs['environment'] = environment_input(log, inputs['package'])
    (out / 'inputs.json').write_text(json.dumps(inputs, indent=2) + '\n')
    actual = actual_state(log)
    assert actual['gather'] == 'per_pixel_diffuse', ('Per-pixel GI did not activate', actual)
    assert (actual['gi_width'], actual['gi_height']) == (args.width, args.height), 'Active GI extent differs from the requested resolution'
    assert (actual['render_width'], actual['render_height']) == (args.width, args.height), 'Requested render extent was not confirmed'
    assert actual['ray_provider'] == args.backend, ('Backend differs from the request', actual)
    assert actual['gpu_culling_requested'] == bool(args.gpu_culling), ('Culling request differs from the command', actual)
    if args.fullscreen:
        assert actual['fullscreen'] and (actual['framebuffer_width'], actual['framebuffer_height']) == (args.width, args.height), \
            'Fullscreen framebuffer differs from requested resolution; select the correct native display mode'
    queries = [extension for extension in QUERY_EXTENSIONS if f'Enabled Device Extension: {extension}' in log]
    assert queries == list(QUERY_EXTENSIONS), queries
    report = summarize(out, args.frames)
    if args.taa is not None:
        resolved = any('TemporalAA' in name and entry['median_ms'] > 0 for name, entry in report['passes'].items())
        assert resolved == bool(args.taa), 'Captured TemporalAA pass differs from the requested setting'
        actual['temporal_aa'] = resolved
    report['revisions'] = {name: dict(commit=commit, state=state) for name, commit, state in
                           re.findall(r'ZenApp build: (\w+) (\S+) (clean|dirty|unknown)', log)}
    report.update(application='ZenApp', backend=args.backend, clocks=args.clocks, setup=str(source),
                  start_after_ms=args.start_after_ms, start_after_frames=args.start_after_frames,
                  async_compute=args.async_compute, gpu_culling=args.gpu_culling,
                  fullscreen=args.fullscreen,
                  width=args.width, height=args.height, actual=actual, rtss_running=overlay,
                  hardware_events=args.hardware_events,
                  multi_pass_metrics=args.multi_pass_metrics, shader_profiler=args.shader_profiler,
                  trace=traces[0].name, configuration_sha256=hashlib.sha256(launch_setup.read_bytes()).hexdigest(),
                  camera_path_sha256=hashlib.sha256((out / 'camera-path.json').read_bytes()).hexdigest()
                  if args.camera_path else None,
                  scene_path_sha256=hashlib.sha256((out / 'scene-path.json').read_bytes()).hexdigest()
                  if args.scene_path else None)
    (out / 'summary.json').write_text(json.dumps(report, indent=2) + '\n')
    print(f'{out.name}: ZenApp median {report["median_ms"]:.3f} ms, p95 {report["p95_ms"]:.3f} ms over {args.frames} frames',
          flush=True)
    for name, entry in list(report['passes'].items())[:15]:
        missing = f'  ({entry["missing_frames"]} frames unrecorded)' if entry['missing_frames'] else ''
        print(f'  {entry["median_ms"]:8.3f} ms  {name}{missing}', flush=True)


if __name__ == '__main__':
    main()
