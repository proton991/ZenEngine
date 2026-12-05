"""Reproducible Section 1 / Section 2 GI cleanup benchmark harness.

Reuses the standalone release ZenApp executable, saved setups, fixed-step camera paths,
and exact ROI/scoring logic from lamp-shade-flicker-20261205 and anchored-patch-turn.
All runs verify 3840x2160 fullscreen, hardware RT pipeline, async-compute disabled,
no tier fallback, and the gather method, GI extent and Anchored probe history window.
"""
import argparse
import collections
import hashlib
import importlib.util
import json
import math
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import time

import numpy as np
from PIL import Image

ROOT = Path(__file__).resolve().parents[1]
CHECK_DIR = ROOT / 'build/checks/gi-cleanup-20261205'
EXE = ROOT / 'build/x64-windows-msvc-release/bin/ZenApp.exe'
PKG = ROOT / 'Cache/SceneAssets/NewSponza_Main_glTF_003/reference-230595704a8b173f.zenasset'

SCROLL_BASE_SETUP = ROOT / 'build/checks/scroll-current-20261204-222833/full/scene.zenrender'
STAIR_REPLAYS = ROOT / 'Doc/HybridGI/MaterialAcceptance'
SCROLL_CAM = STAIR_REPLAYS / 'scroll-camera.json'
TURN_STAIR_CAM = STAIR_REPLAYS / 'turn-camera.json'

WS_BASE_SETUP = ROOT / 'build/checks/anchored-patch-turn/scene.zenrender'
WS_REF_DIR = ROOT / 'build/captures/reported-floor-ws'
SUNLIT_TURN_CAM = ROOT / 'build/checks/anchored-patch-turn/turn.json'

LUMA_W = np.array([0.2126, 0.7152, 0.0722], dtype=np.float32)

# Saved brightness-matched point-light multipliers from lamp-shade-flicker-20261205/results.json
MODES = {
    'anchored1': dict(method='screen-probes', age=1, matched=0.00587),
    'anchored32': dict(method='screen-probes', age=32, matched=0.00587),
    'pixelHalf': dict(method='pixel-gather', age=1, matched=0.0052664499820065745, divisor=2),
}

SCROLL_FRAMES = [175, 178, 184, 198, 224, 248, 249, 255, 256, 262]


def read_json(p):
    return json.loads(Path(p).read_text(encoding='utf-8'))


def load_setup(path):
    cfg = read_json(path)
    # The reference captures predate the removal of the Lumen layout.
    cfg['rendering']['gi']['cone'].pop('probeMode', None)
    return cfg


def write_json(p, obj):
    Path(p).write_text(json.dumps(obj, indent=2) + '\n', encoding='utf-8')


def write_suite_scores(out_dir, suite, seed):
    scores = {}
    suffix = f'-s{seed}'
    for path in sorted((out_dir / suite).glob(f'*{suffix}/score.json')):
        name = path.parent.name
        scores[name.removesuffix(suffix) if suite == 'dynamic' else name] = read_json(path)
    write_json(out_dir / f'{suite}{suffix}.json', scores)


def sha256(p):
    with Path(p).open('rb') as f:
        return hashlib.file_digest(f, 'sha256').hexdigest()


def load_module(name, path):
    spec = importlib.util.spec_from_file_location(name, str(path))
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def rms(arr):
    return float(np.sqrt(np.mean(np.square(arr, dtype=np.float64))))


def parse_profile_log(log_path):
    text = Path(log_path).read_text(errors='replace')
    cpus = {int(n): float(ms) for n, ms in re.findall(r'scene_frame=(\d+)[^\n]*?frame_cpu_ms=([\d.]+)', text)}
    passes = collections.defaultdict(list)
    for name, v in re.findall(r' name="([^"]+)" [^\n]*gpu_status=available gpu_us=([\d.]+)', text):
        passes[name].append(float(v) / 1000.0)
    return cpus, {k: round(float(np.median(v)), 3) for k, v in sorted(passes.items(), key=lambda kv: -np.median(kv[1]))}


def method_args(mode):
    if mode['method'] == 'screen-probes':
        override = f'--gi-anchored-probe-history-frames={mode["age"]}'
    else:
        override = f'--gi-pixel-resolution-divisor={mode["divisor"]}'
    return [f'--gi-method={mode["method"]}', '--gi-tracing=rt-pipeline', override]


def record_inputs(out_dir, args, setup, **inputs):
    shader_dir = ROOT / 'Data/SpvShaders'
    shader_hashes = hashlib.sha256()
    for path in sorted(shader_dir.rglob('*.spv')):
        shader_hashes.update(path.relative_to(shader_dir).as_posix().encode() + b'\0')
        shader_hashes.update(bytes.fromhex(sha256(path)))
    write_json(out_dir / 'inputs.json', dict(
        exeSHA256=sha256(EXE), setupSHA256=sha256(setup), packageSHA256=sha256(PKG),
        spvSHA256=shader_hashes.hexdigest(), args=args, **inputs,
    ))


def load_hot_mask(motion, mode):
    # Freeze the original 4K stair regions and their brightest 2% from the pre-fix replay.
    with np.load(STAIR_REPLAYS / 'stair-regions.npz') as regions:
        return regions[motion], regions[f'{motion}_{mode}']


def make_stair_setup(mode_name, shades_on, scale, seed, cam_path=None):
    cfg = load_setup(SCROLL_BASE_SETUP)
    cfg['packagePath'] = str(PKG)
    cfg['rendering']['includeLampShadesInGI'] = bool(shades_on)
    for entry in cfg['rendering']['lights']:
        assert entry['light']['enabled'], 'Expected all 24 saved lights enabled'
        if entry['light']['type'] == 1:
            entry['light']['intensity'] *= scale
    m = MODES[mode_name]
    cfg['rendering']['gi']['cone']['anchoredProbeHistoryFrames'] = m['age']
    cfg['rendering']['gi']['cone']['samplingPhase'] = int(seed)
    if cam_path is not None:
        first_key = read_json(cam_path)['keys'][0]
        for k in ('eye', 'target'):
            if k in first_key:
                cfg['camera'][k] = first_key[k]
    return cfg


def verify_metadata(meta_list, mode_name, expected_seed):
    m = MODES[mode_name]
    divisor = m.get('divisor', 1)
    expected = {
        'width': 3840, 'height': 2160, 'framebufferWidth': 3840, 'framebufferHeight': 2160,
        'giWidth': 3840 // divisor, 'giHeight': 2160 // divisor,
        'fullscreen': True, 'backend': 'hardware', 'rayTracingPipeline': True,
        'tierFallback': '', 'asyncCompute': 'disabled by configuration',
        'giMethod': m['method'], 'samplingPhase': expected_seed,
        'gather': 'screen_probes' if m['method'] == 'screen-probes' else 'pixel',
    }
    if m['method'] == 'screen-probes':
        expected['anchoredProbeHistoryFrames'] = m['age']
    for frame in meta_list:
        for name, value in expected.items():
            if frame.get(name) != value:
                raise ValueError(f"{mode_name}: expected {name}={value!r}, captured {frame.get(name)!r}")


def run_stair_replay(out_dir, motion, mode_name, cond, seed, with_profile=True):
    """Run stair scroll ('zoom') or fast 135-deg stair turn ('turn')."""
    out_dir.mkdir(parents=True, exist_ok=True)
    m = MODES[mode_name]
    shades_on = cond == 'on'
    scale = m['matched'] if cond == 'matched' else 1.0
    cam = TURN_STAIR_CAM if motion == 'turn' else SCROLL_CAM
    cfg = make_stair_setup(mode_name, shades_on, scale, seed, TURN_STAIR_CAM if motion == 'turn' else None)
    setup = out_dir / 'scene.zenrender'
    write_json(setup, cfg)

    with tempfile.TemporaryDirectory(dir=out_dir) as tmp:
        tmp = Path(tmp)
        args = [
            str(EXE),
            f'--setup={setup}',
            '--fixed-step',
            f'--camera-path={cam}',
            '--backend=hardware',
            '--rhi=threaded',
            '--fullscreen=1',
            '--vsync=0',
            '--async-compute=0',
            '--validation=0',
            '--width=3840',
            '--height=2160',
            '--no-ui',
            *method_args(m),
            '--warmup-frames=128',
            '--frames=263',
            '--capture-frames=' + ','.join(map(str, SCROLL_FRAMES)),
            '--capture=' + str(tmp / 'view'),
        ]
        if with_profile:
            args.append(f'--profile={out_dir / "timings"}')
        record_inputs(out_dir, args, setup, cameraSHA256=sha256(cam), pointLightMultiplier=scale, seed=seed)
        with (out_dir / 'run.log').open('w') as log:
            res = subprocess.run(args, cwd=ROOT, stdout=log, stderr=subprocess.STDOUT, timeout=600)
        if res.returncode != 0:
            raise RuntimeError(f'ZenApp failed ({res.returncode}):\n' + (out_dir / 'run.log').read_text(errors='replace')[-2000:])
        time.sleep(2.0)
        tiles, pix, meta = {}, {}, []
        for f in SCROLL_FRAMES:
            p = tmp / f'view.frame-{f}.ppm'
            meta.append(read_json(str(p) + '.json'))
            with Image.open(p) as im:
                rgb = np.asarray(im, dtype=np.float32)
                tiles[f] = rgb.reshape(135, 16, 240, 16, 3).mean(axis=(1, 3)) @ LUMA_W
                if f in (248, 249, 255, 256):
                    pix[f] = rgb @ LUMA_W
        verify_metadata(meta, mode_name, seed)
        assert all(x['projectionViewBits'] == meta[0]['projectionViewBits'] for x in meta), 'Pose mismatch across captured frames'
        write_json(out_dir / 'metadata.json', meta)
        np.savez_compressed(out_dir / 'tiles.npz', **{str(f): t.astype(np.float32) for f, t in tiles.items()})

    roi, hot = load_hot_mask(motion, mode_name)
    y, x = np.mgrid[:135, :240]
    rect = (slice(16 * int(y[roi].min()), 16 * (int(y[roi].max()) + 1)),
            slice(16 * int(x[roi].min()), 16 * (int(x[roi].max()) + 1)))
    target = np.mean([tiles[f] for f in (248, 255, 262)], axis=0)
    early = ((tiles[175] + tiles[178]) * 0.5 - target)[roi]
    hot_err = {str(f): float((tiles[f] - target)[hot].mean()) for f in (175, 178, 184, 198, 224)}
    result = dict(
        motion=motion, mode=mode_name, condition=cond, seed=seed,
        point_light_multiplier=scale,
        settled_luma=float(target[roi].mean()),
        return_rms=rms(early),
        early_p98=float(np.percentile(early, 98)),
        early_p02=float(np.percentile(early, 2)),
        hot_tiles_mean_signed=hot_err,
        held_pixel_rms_roi=float(np.mean([rms(pix[b][rect] - pix[a][rect]) for a, b in ((248, 249), (255, 256))])),
        held_pixel_rms_full=float(np.mean([rms(pix[b] - pix[a]) for a, b in ((248, 249), (255, 256))])),
        late_tile_rms=rms((tiles[248] - tiles[255])[roi]),
    )
    if with_profile and (out_dir / 'timings.rdg.log').exists():
        cpus, passes = parse_profile_log(out_dir / 'timings.rdg.log')
        steady = [cpus[f] for f in range(200, 263) if f in cpus]
        result['steady_cpu_ms'] = round(float(np.median(steady)), 3) if steady else None
        result['passes_ms'] = {k: v for k, v in list(passes.items())[:25]}
    write_json(out_dir / 'score.json', result)
    return result


def run_ws_replay(out_dir, shades_on, seed, lantern_absent=False):
    """Run W/S wall-floor contact moving + held replays (Anchored 32)."""
    out_dir.mkdir(parents=True, exist_ok=True)
    measure = load_module('ws_measure', WS_REF_DIR / 'measure.py')
    poses = [(f, f + 6) for f in range(37, 138, 20)]
    frames = sorted({f for pair in poses for f in pair} | {17, 159})
    cfg = load_setup(WS_BASE_SETUP)
    cfg['packagePath'] = str(PKG)
    cfg['rendering']['includeLampShadesInGI'] = bool(shades_on)
    cfg['rendering']['gi']['cone']['samplingPhase'] = int(seed)
    cfg['rendering']['gi']['cone']['anchoredProbeHistoryFrames'] = 32
    if lantern_absent:
        # Disable point lights so the wall-floor crease is tested under sun/sky alone.
        for entry in cfg['rendering']['lights']:
            if entry['light']['type'] == 1:
                entry['light']['enabled'] = False
    setup = out_dir / 'scene.zenrender'
    write_json(setup, cfg)

    summary = dict(shades_on=shades_on, lantern_absent=lantern_absent, seed=seed)
    for mode in ('move', 'hold'):
        sub = out_dir / mode
        sub.mkdir(exist_ok=True)
        cam = WS_REF_DIR / ('default' if mode == 'move' else 'held-default') / 'camera-path.json'
        with tempfile.TemporaryDirectory(dir=sub) as tmp:
            tmp = Path(tmp)
            args = [
                str(EXE), f'--setup={setup}', f'--camera-path={cam}', '--fixed-step',
                '--fullscreen=1', '--width=3840', '--height=2160', '--no-ui',
                '--backend=hardware', '--async-compute=0', '--rhi=threaded', '--vsync=0', '--validation=0',
                '--gi-method=screen-probes', '--gi-tracing=rt-pipeline',
                '--gi-anchored-probe-history-frames=32', '--gi-indirect-diffuse=true',
                '--frames=159', '--warmup-frames=160',
                '--capture-frames=' + ','.join(map(str, frames)),
                '--capture=' + str(tmp / 'frame'),
            ]
            record_inputs(sub, args, setup, cameraSHA256=sha256(cam), seed=seed)
            with (sub / 'launch.log').open('w') as log:
                res = subprocess.run(args, cwd=ROOT, stdout=log, stderr=subprocess.STDOUT, timeout=600)
            if res.returncode != 0:
                raise RuntimeError(f'W/S {mode} failed:\n' + (sub / 'launch.log').read_text(errors='replace')[-2000:])
            def chart(f):
                p = tmp / f'frame.frame-{f}.ppm'
                m = read_json(str(p) + '.json')
                verify_metadata([m], 'anchored32', seed)
                mat = np.array(m['projectionViewBits'], dtype=np.uint32).view(np.float32).reshape(4, 4).T.astype(float)
                q = measure.pts[:, 145:465] @ mat.T
                pt = (q[:, :, :2] / q[:, :, 3, None] + 1.0) * [1920.0, 1080.0] - 0.5
                xy = np.floor(pt).astype(int)
                xx, yy = xy[:, :, 0], xy[:, :, 1]
                rgb = np.asarray(Image.open(p), dtype=np.float32)
                dx, dy = (pt - xy)[:, :, 0, None], (pt - xy)[:, :, 1, None]
                grid = (rgb[yy, xx] * (1 - dx) + rgb[yy, xx + 1] * dx) * (1 - dy) + (
                    rgb[yy + 1, xx] * (1 - dx) + rgb[yy + 1, xx + 1] * dx) * dy
                return measure.luma(grid), pt

            values = collections.defaultdict(list)
            signs = collections.defaultdict(list)
            w_rows, s_rows = [], []
            for start, end in poses:
                a, pa = chart(start)
                b, pb = chart(end)
                assert np.max(np.abs(pa - pb)) < 0.002
                w_rows.append(a)
                s_rows.append(b)
                for name, mask, rows in [
                    ('wall', (measure.h > 0.025) & (measure.h < 0.22), 6),
                    ('floor', (measure.h < -0.025) & (measure.h > -0.22), 6),
                    ('contact', np.abs(measure.h) <= 0.025, 2),
                ]:
                    delta = (b - a)[mask]
                    tiles = delta[:(len(delta) // rows) * rows].reshape(-1, rows, 16, 20).mean((1, 3))
                    values[name].append(rms(tiles))
                    signs[name].append(tiles)
            post, _ = chart(159)
            band = (measure.h >= 0.0) & (measure.h <= 0.0201)
            band_w = float(np.mean([r[band].mean() for r in w_rows]))
            band_s = float(np.mean([r[band].mean() for r in s_rows]))
            band_post = float(post[band].mean())
            summary[mode] = {
                k: dict(
                    meanPairRMS=round(float(np.mean(v)), 4),
                    directionalRMS=round(rms(np.asarray(signs[k]).mean(axis=0)), 4),
                )
                for k, v in values.items()
            }
            summary[mode]['band_0_2cm_W_S_post'] = [round(band_w, 3), round(band_s, 3), round(band_post, 3)]
    write_json(out_dir / 'score.json', summary)
    return summary


def run_sunlit_turn(out_dir, shades_on, seed, lantern_absent=False):
    """Run 135-deg sunlit turn (Anchored 32) with signed positive/negative block counts + pass timings."""
    out_dir.mkdir(parents=True, exist_ok=True)
    cfg = load_setup(WS_BASE_SETUP)
    cfg['packagePath'] = str(PKG)
    cfg['rendering']['includeLampShadesInGI'] = bool(shades_on)
    cfg['rendering']['gi']['cone']['samplingPhase'] = int(seed)
    cfg['rendering']['gi']['cone']['anchoredProbeHistoryFrames'] = 32
    if lantern_absent:
        for entry in cfg['rendering']['lights']:
            if entry['light']['type'] == 1:
                entry['light']['enabled'] = False
    setup = out_dir / 'scene.zenrender'
    write_json(setup, cfg)
    frames = [55, 67, 70, 76, 85, 110, 145, 163, 175, 178, 184, 214, 254, 271]
    with tempfile.TemporaryDirectory(dir=out_dir) as tmp:
        tmp = Path(tmp)
        args = [
            str(EXE), f'--setup={setup}', f'--camera-path={SUNLIT_TURN_CAM}', '--fixed-step',
            '--backend=hardware', '--async-compute=0', '--rhi=threaded', '--fullscreen=1',
            '--width=3840', '--height=2160', '--vsync=0', '--validation=0',
            '--gi-method=screen-probes', '--gi-anchored-probe-history-frames=32',
            '--frames=271', '--warmup-frames=128', '--no-ui',
            f'--profile={out_dir / "timings"}',
            f'--capture={tmp / "view"}',
            '--capture-frames=' + ','.join(map(str, frames)),
        ]
        record_inputs(out_dir, args, setup, cameraSHA256=sha256(SUNLIT_TURN_CAM), seed=seed)
        with (out_dir / 'launch.log').open('w') as log:
            res = subprocess.run(args, cwd=ROOT, stdout=log, stderr=subprocess.STDOUT, timeout=600)
        if res.returncode != 0:
            raise RuntimeError(f'Sunlit turn failed:\n' + (out_dir / 'launch.log').read_text(errors='replace')[-2000:])
        meta0 = read_json(str(tmp / 'view.frame-55.ppm') + '.json')
        verify_metadata([meta0], 'anchored32', seed)

        def load_f(i):
            p = tmp / f'view.frame-{i}.ppm'
            return np.asarray(Image.open(p), dtype=np.float32), read_json(str(p) + '.json')['projectionViewBits']

        image_stats = {}
        for nums in ([67, 70, 76, 85, 110, 145, 163], [175, 178, 184, 214, 254, 271]):
            ref, ref_mat = load_f(nums[-1])
            samples = []
            for f in nums[:-1]:
                im, mat = load_f(f)
                assert mat == ref_mat
                lum = (im - ref) @ LUMA_W
                tiles = lum.reshape(135, 16, 240, 16).mean((1, 3))
                pos_peak = np.unravel_index(np.argmax(tiles), tiles.shape)
                neg_peak = np.unravel_index(np.argmin(tiles), tiles.shape)
                samples.append(dict(
                    f=f,
                    positive_blocks=int(np.sum(tiles > 4.0)),
                    negative_blocks=int(np.sum(tiles < -4.0)),
                    peak_pos=round(float(tiles[pos_peak]), 3),
                    peak_neg=round(float(tiles[neg_peak]), 3),
                    mean_signed=round(float(tiles.mean()), 4),
                    door_a=round(float(tiles[224 // 16, 368 // 16]), 3),
                    door_b=round(float(tiles[1424 // 16, 3808 // 16]), 3),
                ))
            image_stats[str(nums[0])] = samples

    cpus, passes = parse_profile_log(out_dir / 'timings.rdg.log')
    steady = [cpus[f] for f in list(range(20, 54)) + list(range(90, 110)) + list(range(120, 145)) + list(range(220, 253)) if f in cpus]
    turn = [cpus[f] for f in list(range(56, 67)) + list(range(164, 175)) if f in cpus]
    summary = dict(
        shades_on=shades_on, lantern_absent=lantern_absent, seed=seed,
        steady_ms=round(float(np.median(steady)), 3) if steady else None,
        turn_ms=round(float(np.median(turn)), 3) if turn else None,
        passes_ms={k: v for k, v in passes.items() if any(t in k for t in ('Probe', 'Trace', 'Glossy', 'World', 'Receiver', 'Light', 'Deferred'))},
        image=image_stats,
    )
    write_json(out_dir / 'score.json', summary)
    return summary


def run_dynamic_light(out_dir, mode_name, seed, shades_on=False):
    """Hold the stair camera and toggle light 3 off at frame 40 and back on at frame 110."""
    out_dir.mkdir(parents=True, exist_ok=True)
    m = MODES[mode_name]
    cfg = make_stair_setup(mode_name, shades_on=shades_on, scale=1.0, seed=seed, cam_path=SCROLL_CAM)
    setup = out_dir / 'scene.zenrender'
    write_json(setup, cfg)
    # Find light 3 position & color
    l3 = next(e['light'] for e in cfg['rendering']['lights'] if e['id'] == 3)
    scene_path = dict(
        target='light',
        lightId=3,
        keys=[
            dict(frame=1, position=l3['position'], color=l3['color'], intensity=l3['intensity'], enabled=True),
            dict(frame=40, position=l3['position'], color=l3['color'], intensity=l3['intensity'], enabled=False),
            dict(frame=110, position=l3['position'], color=l3['color'], intensity=l3['intensity'], enabled=True),
        ],
    )
    sp_file = out_dir / 'light-path.json'
    write_json(sp_file, scene_path)
    frames = [35, 36, 40, 41, 42, 44, 48, 56, 72, 104, 105, 110, 111, 112, 114, 118, 126, 142, 174, 175]
    with tempfile.TemporaryDirectory(dir=out_dir) as tmp:
        tmp = Path(tmp)
        args = [
            str(EXE), f'--setup={setup}', '--fixed-step', f'--scene-path={sp_file}',
            '--backend=hardware', '--rhi=threaded', '--fullscreen=1', '--vsync=0', '--async-compute=0',
            '--validation=0', '--width=3840', '--height=2160', '--no-ui',
            *method_args(m),
            '--warmup-frames=128', '--frames=176',
            '--capture-frames=' + ','.join(map(str, frames)),
            '--capture=' + str(tmp / 'view'),
        ]
        record_inputs(out_dir, args, setup, lightPathSHA256=sha256(sp_file), seed=seed)
        with (out_dir / 'run.log').open('w') as log:
            res = subprocess.run(args, cwd=ROOT, stdout=log, stderr=subprocess.STDOUT, timeout=600)
        if res.returncode != 0:
            raise RuntimeError(f'Dynamic light failed:\n' + (out_dir / 'run.log').read_text(errors='replace')[-2000:])
        roi, _ = load_hot_mask('zoom', mode_name)
        imgs, metas = {}, []
        for f in frames:
            p = tmp / f'view.frame-{f}.ppm'
            metas.append(read_json(str(p) + '.json'))
            with Image.open(p) as im:
                imgs[f] = np.asarray(im, dtype=np.float32) @ LUMA_W
        verify_metadata(metas, mode_name, seed)
        write_json(out_dir / 'metadata.json', metas)
        # Measure stair ROI tile mean and pixel RMS against settled ON (174) and settled OFF (104)
        def tile_roi_mean(img):
            return float(img.reshape(135, 16, 240, 16).mean((1, 3))[roi].mean())

        off_ref = imgs[104]
        on_ref = imgs[174]
        off_lag = {str(f - 40): round(rms(imgs[f] - off_ref), 3) for f in (40, 41, 42, 44, 48, 56, 72)}
        on_lag = {str(f - 110): round(rms(imgs[f] - on_ref), 3) for f in (110, 111, 112, 114, 118, 126, 142)}
        still_on = round(rms(imgs[36] - imgs[35]), 4)
        still_off = round(rms(imgs[105] - imgs[104]), 4)
        still_end = round(rms(imgs[175] - imgs[174]), 4)
        result = dict(
            mode=mode_name, seed=seed,
            settled_on_luma=round(tile_roi_mean(on_ref), 3),
            settled_off_luma=round(tile_roi_mean(off_ref), 3),
            still_rms_on_off_end=[still_on, still_off, still_end],
            off_step_full_rms_by_offset=off_lag,
            on_step_full_rms_by_offset=on_lag,
        )
    write_json(out_dir / 'score.json', result)
    return result


def run_validation(out_dir, shades_on=False):
    out_dir.mkdir(parents=True, exist_ok=True)
    cfg = make_stair_setup('anchored32', shades_on=shades_on, scale=1.0, seed=0, cam_path=SCROLL_CAM)
    setup = out_dir / 'scene.zenrender'
    write_json(setup, cfg)
    args = [
        str(EXE), f'--setup={setup}', '--fixed-step', '--backend=hardware', '--rhi=threaded',
        '--windowed', '--width=1280', '--height=720', '--vsync=0', '--async-compute=0',
        '--validation=required', '--no-ui', '--warmup-frames=4', '--frames=30',
    ]
    record_inputs(out_dir, args, setup)
    with (out_dir / 'validation.log').open('w') as log:
        res = subprocess.run(args, cwd=ROOT, stdout=log, stderr=subprocess.STDOUT, timeout=300)
    text = (out_dir / 'validation.log').read_text(errors='replace')
    errs = [l for l in text.splitlines() if any(t in l for t in ('VUID-', 'SYNC-HAZARD', '[error]', 'VALIDATION'))]
    summary = dict(returncode=res.returncode, error_count=len(errs), errors=errs[:20])
    write_json(out_dir / 'score.json', summary)
    if res.returncode != 0 or errs:
        raise RuntimeError(f'Validation failed: rc={res.returncode}, errs={errs[:5]}')
    return summary


def main():
    global PKG, SCROLL_BASE_SETUP
    p = argparse.ArgumentParser()
    p.add_argument('--tag', required=True)
    p.add_argument('--suite', required=True, choices=('scroll', 'turn', 'ws', 'sunlit', 'dynamic', 'validation'))
    p.add_argument('--modes', default='anchored1,anchored32,pixelHalf')
    p.add_argument('--conds', default='off,matched')
    p.add_argument('--seed', type=int, default=0)
    p.add_argument('--shades-on', action='store_true')
    p.add_argument('--glass-lamps', action='store_true',
                   help='Use the transmitting Sponza package produced by make_sponza_glass_asset.py')
    p.add_argument('--lantern-absent', action='store_true')
    p.add_argument('--no-profile', action='store_true')
    args = p.parse_args()
    if args.glass_lamps:
        PKG = PKG.with_name('glass-lamps.zenasset')
        SCROLL_BASE_SETUP = PKG.parent / 'scroll.zenrender'
        if not PKG.is_file() or not SCROLL_BASE_SETUP.is_file():
            p.error('Generate the transmitting Sponza package and setups with tools/make_sponza_glass_asset.py first')

    unknown_modes = set(args.modes.split(',')) - MODES.keys()
    if unknown_modes:
        p.error(f"unknown mode(s) {', '.join(sorted(unknown_modes))}; available: {', '.join(MODES)}")
    if set(args.conds.split(',')) - {'on', 'off', 'matched'}:
        p.error('conditions must be on, off or matched')
    base_out = CHECK_DIR / args.tag
    if args.suite in ('scroll', 'turn'):
        motion = 'zoom' if args.suite == 'scroll' else 'turn'
        for mode in args.modes.split(','):
            for cond in args.conds.split(','):
                key = f'{mode}-{cond}-s{args.seed}'
                res = run_stair_replay(base_out / args.suite / key, motion, mode, cond, args.seed, not args.no_profile)
                print(args.tag, args.suite, key, 'rms=', round(res['return_rms'], 4),
                      'luma=', round(res['settled_luma'], 2), 'held=', round(res['held_pixel_rms_roi'], 4),
                      'hot175=', round(res['hot_tiles_mean_signed']['175'], 3),
                      'ms=', res.get('steady_cpu_ms'), flush=True)
        write_suite_scores(base_out, args.suite, args.seed)
    elif args.suite == 'ws':
        sub = f'ws-{"on" if args.shades_on else "off"}{"-nolant" if args.lantern_absent else ""}-s{args.seed}'
        res = run_ws_replay(base_out / sub, args.shades_on, args.seed, args.lantern_absent)
        print(args.tag, sub, json.dumps(res), flush=True)
    elif args.suite == 'sunlit':
        sub = f'sunlit-{"on" if args.shades_on else "off"}{"-nolant" if args.lantern_absent else ""}-s{args.seed}'
        res = run_sunlit_turn(base_out / sub, args.shades_on, args.seed, args.lantern_absent)
        print(args.tag, sub, 'steady=', res['steady_ms'], 'turn=', res['turn_ms'],
              'f67=', res['image']['67'][0], 'f175=', res['image']['175'][0], flush=True)
    elif args.suite == 'dynamic':
        for mode in args.modes.split(','):
            res = run_dynamic_light(base_out / 'dynamic' / f'{mode}-s{args.seed}', mode, args.seed, args.shades_on)
            print(args.tag, 'dynamic', mode, 'still=', res['still_rms_on_off_end'],
                  'off_lag=', res['off_step_full_rms_by_offset'], 'on_lag=', res['on_step_full_rms_by_offset'], flush=True)
        write_suite_scores(base_out, 'dynamic', args.seed)
    elif args.suite == 'validation':
        res = run_validation(base_out / 'validation', args.shades_on)
        print(args.tag, 'validation PASS', res, flush=True)


if __name__ == '__main__':
    main()
