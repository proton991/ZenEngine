"""Measure the Windows Release editor via CTest with isolated settings and driver identities.

Run from the ZenEngine checkout. No driver files are written, moved or deleted by
the fixture. A cold trial requires a newly created, locked NVIDIA GLCache pair.
"""
import argparse
import ctypes
from ctypes import wintypes
import hashlib
import json
import math
import os
from pathlib import Path
import re
import shutil
import statistics
import subprocess
import sys
import time
import uuid


ROOT = Path(__file__).resolve().parents[1]
EDITOR = ROOT / 'build/x64-windows-msvc-release/bin/zen_editor.exe'


def sha(path):
    if path.is_file():
        with path.open('rb') as stream:
            return hashlib.file_digest(stream, 'sha256').hexdigest()
    return None


def write(path, data):
    path.write_text(json.dumps(data, indent=2), encoding='utf8')


def driver_entries():
    folder = Path(os.environ['LOCALAPPDATA']) / 'NVIDIA/GLCache'
    return {p for p in folder.rglob('*') if p.suffix in ('.bin', '.toc') and p.is_file()}


def locked(path):
    kernel = ctypes.WinDLL('kernel32', use_last_error=True)
    open_file = kernel.CreateFileW
    open_file.restype = wintypes.HANDLE
    open_file.argtypes = [wintypes.LPCWSTR, wintypes.DWORD, wintypes.DWORD, wintypes.LPVOID,
                          wintypes.DWORD, wintypes.DWORD, wintypes.HANDLE]
    handle = open_file(str(path), 0x80000000, 0, None, 3, 128, None)
    if handle == ctypes.c_void_p(-1).value:
        return ctypes.get_last_error() == 32
    kernel.CloseHandle(wintypes.HANDLE(handle))
    return False


class Memory(ctypes.Structure):
    _fields_ = [('size', wintypes.DWORD), ('faults', wintypes.DWORD),
                ('peak', ctypes.c_size_t), ('other', ctypes.c_size_t * 7)]


def measure(folder):
    meta = json.loads((folder / 'input.json').read_text(encoding='utf8'))
    command = meta['command']
    before = driver_entries()
    expected = {Path(name) for name in meta['driver']}
    observed = set()
    memory = Memory()
    memory.size = ctypes.sizeof(memory)
    env = dict(os.environ, PATH=str(EDITOR.parent) + os.pathsep + os.environ['PATH'])
    with (folder / 'log.txt').open('wb') as stream:
        # Python perf_counter and MSVC steady_clock share the QPC epoch.
        launch = time.perf_counter_ns() // 1000
        process = subprocess.Popen(command, cwd=ROOT, stdout=stream, stderr=subprocess.STDOUT, env=env)
        while process.poll() is None:
            if len(observed) < 2:
                candidates = expected if expected else driver_entries() - before
                observed.update(p for p in candidates if p.exists() and locked(p))
            ctypes.windll.psapi.GetProcessMemoryInfo(wintypes.HANDLE(process._handle),
                                                     ctypes.byref(memory), memory.size)
            time.sleep(.10)
    data = (folder / 'log.txt').read_text(encoding='utf8', errors='replace')
    times = {k: (int(v) - launch) / 1e6 for k, v in re.findall(r'Editor timeline (\w+) us=(\d+)', data)}
    admissions = re.findall(r'Pipeline admission key=(\d+) .* outcome=0 ', data)
    seed = folder.parent / meta['settings'] / 'pipeline-cache.bin'
    result = dict(times=times, launch_us=launch, exit=process.returncode, peak_working_set=memory.peak,
                  driver_files={str(p): p.stat().st_size for p in observed if p.exists()},
                  verified_pair=len(observed) == 2 and len({p.stem for p in observed}) == 1
                  and {p.suffix for p in observed} == {'.bin', '.toc'} and not any(locked(p) for p in observed),
                  keys=sorted(set(admissions)), snapshot=sha(seed),
                  snapshot_bytes=seed.stat().st_size if seed.exists() else 0)
    for name, pattern in [('worker_cpu_us', r'Pipeline workers count=\d+ cpu_us=(\d+)'),
                          ('peak_device_local_bytes', r'peak_device_local_bytes=(\d+)'),
                          ('worst_submit_us', r'worst_us=(\d+)'),
                          ('p95_submit_upper_ms', r'p95_ms_upper=(\d+)')]:
        match = re.search(pattern, data)
        if match:
            result[name] = int(match[1])
    responses = sorted(int(value) for value in re.findall(r'Editor interaction response_us=(\d+)', data))
    if responses:
        result.update(samples=len(responses), worst_response_us=responses[-1],
                      p95_response_us=responses[math.ceil(.95 * len(responses)) - 1])
    if 'scene_complete' in times:
        result['scene_from_request_s'] = times['scene_complete'] - times['scene_request']
    if 'full_ready' in times:
        result.update(preparation_s=times['full_ready'] - times['admission'],
                      initialized_s=times['full_ready'] - times['initialized'])
    if 'shutdown_end' in times:
        result['shutdown_s'] = times['shutdown_end'] - times['shutdown_begin']
    write(folder / 'result.json', result)
    if process.returncode:
        sys.exit(f"Editor failed with exit code {process.returncode}")
    if meta['interaction']:
        if not responses or 'interaction' not in times or (meta['scene'] and 'scene_complete' not in times):
            sys.exit('Expected a completed interaction and any requested scene')
        startup = data.partition('Editor timeline scene_request')[0]
        if not re.search(r'Pipeline admission .* outcome=0 ', startup):
            sys.exit('Expected pipeline admission before the first scene request')
    else:
        ready = re.search(r'Editor startup pipelines ready: (\d+)/(\d+)', data)
        if ('full_ready' not in times or not ready or not result['keys']
                or int(ready[1]) != int(ready[2]) or int(ready[2]) != len(result['keys'])):
            sys.exit('Expected a distinct ready pipeline for every selected startup key')
    if not result['verified_pair'] or (expected and observed != expected):
        sys.exit('Could not verify driver cache state')
    if meta['seed'] and not re.search(r'Pipeline seed payload=[1-9]\d* result=0', data):
        sys.exit('Seed was not accepted')
    if not result['snapshot'] or 'result=published' not in data:
        sys.exit('Snapshot publication failed')


def trial(root, name, settings, executable, args, driver=None):
    folder = root / name
    folder.mkdir()
    settings.mkdir(exist_ok=True)
    cold = driver is None
    if cold:
        executable.hardlink_to(EDITOR)
    command = [str(executable), '--settings-dir=' + str(settings), '--windowed',
               '--frames=3', '--mode=gi', '--rhi=threaded', f'--pipeline-workers={args.workers}']
    if args.interaction:
        command.append('--interaction-test')
        if args.scene:
            command.append('--scene=' + str(args.scene.resolve()))
        if args.learn:
            command.append('--pipeline-learn')
    else:
        command.extend(['--hidden', '--pipeline-full'])
    if args.original_order:
        command.append('--pipeline-original-order')
    if args.serial:
        command.append('--pipeline-serial')
    write(folder / 'input.json', dict(command=command, cold=cold, driver=list(driver or ()), settings=settings.name,
                                      interaction=args.interaction, scene=sha(args.scene) if args.scene else None,
                                      records=sha(settings / 'pipeline-records.bin'), editor=sha(executable),
                                      seed=sha(settings / 'pipeline-cache.bin')))
    (folder / 'CTestTestfile.cmake').write_text(
        f'add_test(Startup "{Path(sys.executable).as_posix()}" "{Path(__file__).resolve().as_posix()}" '
        f'--child "{folder.as_posix()}")\nset_tests_properties(Startup PROPERTIES LABELS "gpu" TIMEOUT 300)\n',
        encoding='utf8')
    subprocess.run(['ctest', '--test-dir', folder, '-L', 'gpu', '--output-on-failure'], check=True)
    return json.loads((folder / 'result.json').read_text(encoding='utf8'))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--workers', type=int, choices=range(1, 17), default=8)
    parser.add_argument('--interaction', action='store_true', help='Run the visible editor action fixture')
    parser.add_argument('--scene', type=Path, help='Initial scene for the visible fixture')
    parser.add_argument('--learn', action='store_true', help='Exercise opt-in portable records in the visible fixture')
    parser.add_argument('--original-order', action='store_true')
    parser.add_argument('--serial', action='store_true')
    parser.add_argument('--output', type=Path)
    parser.add_argument('--child', type=Path, help=argparse.SUPPRESS)
    args = parser.parse_args()
    if args.child:
        measure(args.child)
        return
    if args.scene and not args.scene.is_file():
        parser.error('The specified scene does not exist')
    if (args.scene or args.learn) and not args.interaction:
        parser.error('--scene and --learn require --interaction')
    identity = uuid.uuid4().hex[:12]
    root = (args.output or ROOT / 'build/checks' / ('startup-' + identity)).resolve()
    root.mkdir(parents=True)
    shaders = ROOT / 'Data/SpvShaders'
    write(root / 'shaders.json', {p.relative_to(shaders).as_posix(): sha(p) for p in sorted(shaders.rglob('*.spv'))})
    write(root / 'machine.json', dict(cpu=os.environ['PROCESSOR_IDENTIFIER'], editor=sha(EDITOR),
          config=sha(ROOT / 'Data/engine.cfg'),
          gpu=subprocess.check_output(['nvidia-smi', '--query-gpu=name,driver_version,memory.total',
                                       '--format=csv'], text=True)))
    results = {}
    for i in range(3):
        executable = root / f'ZenEditorFixture-{identity}-{i}.exe'
        settings = root / f'settings-{i}'
        results[f'cold{i}'] = trial(root, f'cold{i}', settings, executable, args)
    driver = results['cold2']['driver_files']
    results['driver'] = trial(root, 'driver', root / 'empty', executable, args, driver)
    seeded = root / 'seeded'
    seeded.mkdir()
    shutil.copyfile(settings / 'pipeline-cache.bin', seeded / 'pipeline-cache.bin')
    results['seed'] = trial(root, 'seed', seeded, root / f'ZenEditorFixture-{identity}-seed.exe', args)
    for i in range(5):
        results[f'warm{i}'] = trial(root, f'warm{i}', settings, executable, args, driver)
    if not args.interaction and any(row['keys'] != results['cold0']['keys'] for row in results.values()):
        sys.exit('Pipeline coverage changed')
    summary = {}
    for state in ('cold', 'warm', 'seed', 'driver'):
        rows = [r for key, r in results.items() if key.startswith(state)]
        if args.interaction:
            values = [r['times']['interaction'] for r in rows]
            summary[state] = dict(interaction_median_s=statistics.median(values), low=min(values), high=max(values),
                                  worst_response_us=max(r['worst_response_us'] for r in rows))
            if args.scene:
                summary[state]['scene_median_s'] = statistics.median(r['times']['scene_complete'] for r in rows)
        else:
            values = [r['preparation_s'] for r in rows]
            summary[state] = dict(median=statistics.median(values), low=min(values), high=max(values),
                                  launch_median=statistics.median(r['times']['full_ready'] for r in rows))
    write(root / 'summary.json', summary)
    print(root, summary)


if __name__ == '__main__':
    main()
