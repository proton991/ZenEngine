"""Reproject two consecutive ZenApp --capture-gi crops. See Docs/HybridGI/GICapture.md."""
import argparse
import json
from pathlib import Path

import numpy as np


SIGNALS = ("direct", "sky", "bounce", "specular", "hdr")
SLOTS = (1, 5, 6, 3, 10)
SPECULAR = SIGNALS.index("specular")


class Frame:
    def __init__(self, ppm):
        self.meta = m = json.loads(Path(f"{ppm}.json").read_text(encoding="utf-8"))
        self.region = x, y, w, h = m["giCaptureRegion"]
        self.extent = m["width"], m["height"]
        if (m["giCaptureComponents"] != 28 or min(w, h) <= 0 or min(x, y) < 0
                or x + w > m["width"] or y + h > m["height"] or w * h > 1048576):
            raise ValueError(f"Invalid capture layout in {ppm}")
        self.data = np.memmap(f"{ppm}.gi.f32", dtype="<f4", mode="r").reshape(h, w, 28, 4)
        # Column-major, unjittered. Projection offsets leave the clip W row unchanged.
        vp = np.asarray(m["projectionViewBits"], dtype="<u4").view("<f4").reshape(4, 4).T
        if not np.isfinite(vp).all() or np.linalg.norm(vp[3, :3]) == 0:
            raise ValueError("Depth validation requires a finite perspective camera")
        self.projection = vp[[0, 1, 3]].astype(np.float64)
        self.clip_w = self.data[..., 13, :3] @ vp[3, :3] + vp[3, 3]
        self.ids = self.data[..., 13, 3].view("<u4")

    def view_cosines(self, valid):
        camera = np.linalg.solve(self.projection[:, :3], -self.projection[:, 3])
        view = camera - self.data[..., 13, :3][valid]
        distance = np.linalg.norm(view, axis=1)
        if np.any(distance <= 0):
            raise ValueError("Receiver at camera position")
        nv = dot(self.data[..., 11, :3][valid], view) / distance
        if not np.isfinite(nv).all():
            raise ValueError("Non-finite receiver position or normal")
        return nv


def check_receivers(reference, candidate):
    """Validate one frame across two runs, including the exact jittered receiver geometry."""
    for key in ("width", "height", "framebufferWidth", "framebufferHeight", "giCaptureRegion",
                "projectionViewBits", "sceneFrames", "giSamplingFrame", "backend", "giWidth", "giHeight",
                "giMethod", "perPixelSamples", "samplingPhase", "temporalAAResolved", "reblur",
                "restirHistory", "historyResetReason", "scenePathKeyFrame", "materialMipSkip"):
        if reference.meta.get(key) != candidate.meta.get(key):
            raise ValueError(f"Capture mismatch in {key}")
    # Slot 13 contains a uint identity whose bits can represent a floating-point NaN.
    if not np.array_equal(reference.data[..., 11:15, :].view("<u4"),
                          candidate.data[..., 11:15, :].view("<u4")):
        raise ValueError("Receiver geometry, motion or material guides changed")


def paired_frames(reference, candidate):
    """Read matching filenames in scene order, including unpadded frame numbers."""
    files = {}
    paths = sorted(reference.glob("*.ppm.gi.f32"))
    if not paths or [p.name for p in paths] != sorted(p.name for p in candidate.glob("*.ppm.gi.f32")):
        raise ValueError("Expected the same nonempty set of GI frame names")
    for path in paths:
        name = path.name.removesuffix(".gi.f32")
        frame = json.loads((reference / (name + ".json")).read_text(encoding="utf-8"))["sceneFrames"]
        if frame in files:
            raise ValueError(f"Duplicate scene frame {frame}")
        files[frame] = name
    layout = None
    for frame, name in sorted(files.items()):
        a, b = Frame(reference / name), Frame(candidate / name)
        if layout is None:
            layout = a.extent, a.region
        elif layout != (a.extent, a.region):
            raise ValueError("Capture extent or region changed during the sequence")
        yield a, b


def taps(previous, xy):
    """Bilinear footprint in the previous raster, independent of the current crop's origin."""
    local = xy - np.array(previous.region[:2], dtype=np.float32)
    h, w = previous.ids.shape
    inside = (local >= 0).all(-1) & (local <= (w - 1, h - 1)).all(-1)
    local[~inside] = 0
    base = np.floor(local).astype(np.int32)
    u, v = np.moveaxis(local - base, -1, 0)
    for dy in (0, 1):
        for dx in (0, 1):
            x = np.minimum(base[..., 0] + dx, w - 1)
            y = np.minimum(base[..., 1] + dy, h - 1)
            weight = (u if dx else 1 - u) * (v if dy else 1 - v)
            yield y, x, weight.astype(np.float32), inside


def dot(a, b):
    return np.einsum("...i,...i->...", a, b)


def mirror_visibility(previous, xy, now):
    """Validate the previous hardware hit on the 2x2 glossy receiver lattice.

    Its origin is pixel (1,1) in the *full* render. Odd extents shorten just the last interval.
    """
    size = np.array(previous.extent)
    last = (size - 1) // 2
    penultimate = 2 * last - 1
    grid = np.where(xy > penultimate, last - 1 + (xy - penultimate) / (size - 1 - penultimate), (xy - 1) / 2)
    cell = np.floor(grid).astype(np.int32)
    visible = np.zeros(now.shape[0], dtype=bool)
    mismatch = np.zeros_like(visible)
    origin = np.array(previous.region[:2])
    for offset in ((0, 0), (1, 0), (0, 1), (1, 1)):
        q = cell + offset
        pixel = np.minimum(2 * q + 1, size - 1) - origin
        valid = ((q >= 0) & (q <= last) & (np.abs(q - grid) < 1)
                 & (pixel >= 0) & (pixel < previous.region[2:])).all(-1)
        x, y = pixel[valid].T
        old = previous.data[y, x]
        other = now[valid]
        same_plane = ((old[:, 22, 2] > 0) & (old[:, 13, 3].view("<u4") == other[:, 13, 3].view("<u4"))
                      & (dot(old[:, 12, :3], other[:, 12, :3]) >= 0.9999))
        old_hit, new_hit = old[:, 21, 2] > 0, other[:, 21, 2] > 0
        same_hit = old_hit & new_hit & (old[:, 22, :2] == other[:, 22, :2]).all(-1)
        visible[valid] |= same_plane & same_hit
        mismatch[valid] |= same_plane & (old_hit | new_hit) & ~same_hit
    return visible, mismatch & ~visible


def previous_specular(previous, xy, samples, planar_roughness=None):
    """Gather full-resolution specular only across a compatible receiving surface."""
    matched = np.ones(len(samples), dtype=bool)
    color = np.zeros((len(samples), 3), dtype=np.float32)
    for y, x, weight, inside in taps(previous, xy):
        old = previous.data[y, x]
        same = (previous.ids[y, x] == samples[:, 13, 3].view("<u4")) & (old[:, 3, 3] > 0) & (old[:, 8, 3] > 0)
        if planar_roughness is None:
            same &= dot(old[:, 12, :3], samples[:, 12, :3]) >= 0.9
        else:
            normal = samples[:, 11, :3]
            separation = np.abs(dot(old[:, 13, :3] - samples[:, 13, :3], normal))
            same &= ((old[:, 11, 3] < planar_roughness) & (dot(old[:, 11, :3], normal) > 0.999)
                     & (separation < 0.003 * samples[:, 14, 2]))
        matched &= inside & ((weight == 0) | same)
        color += old[:, 3, :3] * weight[:, None]
    return matched, color


def planar_comparison(previous, current, now, result, roughness):
    """Independent static-plane estimate, also when the glossy pass used receiver motion."""
    if not 0 < roughness <= 1:
        raise ValueError("Expected a positive roughness limit at most 1")
    eligible = (result["accepted"] & result["glossy"] & (now[..., 11, 3] < roughness)
                & (dot(now[..., 11, :3], now[..., 12, :3]) > 0.999))
    samples = now[eligible]
    position = samples[:, 13, :3].astype(np.float64)
    camera = np.linalg.solve(current.projection[:, :3], -current.projection[:, 3])
    ray = position - camera
    ray /= np.linalg.norm(ray, axis=-1, keepdims=True)
    distance = samples[:, 21, 2].astype(np.float64)
    # Project position + distance * ray. A miss projects the direction at infinity.
    hit = distance > 0
    point = np.where(hit[:, None], position + distance[:, None] * ray, ray)
    clip = point @ previous.projection[:, :3].T + hit[:, None] * previous.projection[:, 3]
    xy = (clip[:, :2] / np.maximum(clip[:, 2:], 1e-20) + 1) * (np.array(previous.extent) * 0.5)
    xy += previous.data[0, 0, 26, 2:] - 0.5
    matched, color = previous_specular(previous, xy, samples, roughness)
    matched &= clip[:, 2] > 0
    mask = np.zeros_like(eligible)
    mask[eligible] = matched
    coordinates = np.full_like(result["receiver_xy"], np.nan)
    coordinates[mask] = xy[matched]
    specular = np.full_like(result["reflected"], np.nan)
    specular[mask] = color[matched]
    return dict(planar=mask, planar_xy=coordinates, planar_specular=specular, planar_eligible=eligible,
                planar_miss=eligible & (now[..., 21, 2] <= 0))


def track(previous, current, region=None, depth_tolerance=0.012, planar_roughness=None):
    """Return paired linear samples and classification masks in the selected current rectangle."""
    a, b = previous.meta, current.meta
    if (b["sceneFrames"] != a["sceneFrames"] + 1 or b["giSamplingFrame"] != a["giSamplingFrame"] + 1
            or b["historyResetReason"] != "none" or previous.extent != current.extent
            or a.get("giMethod") != b.get("giMethod")
            or a.get("perPixelSpecularHistory", False) != b.get("perPixelSpecularHistory", False)
            or any(a[k] != b[k] for k in ("backend", "temporalAAResolved", "receiverGIFilter", "samplingPhase"))):
        raise ValueError("Expected consecutive frames from one uninterrupted replay with matching rendering settings")
    x0, y0, w, h = region or current.region
    ox, oy, width, height = current.region
    if min(w, h) <= 0 or x0 < ox or y0 < oy or x0 + w > ox + width or y0 + h > oy + height:
        raise ValueError("Analysis region lies outside the current capture")
    ys = slice(y0 - oy, y0 - oy + h)
    xs = slice(x0 - ox, x0 - ox + w)
    now = current.data[ys, xs]
    ids = current.ids[ys, xs]
    # Slot 8 is invalid on an unlit material, whose HDR encodes the inverse tone curve.
    valid = (ids != 0) & (now[..., 0, 3] > 0) & (now[..., 8, 3] > 0) & (now[..., 12, 3] < 1)
    linear = now[:, :, SLOTS, :3]
    receiver = np.zeros_like(linear)
    expected = now[..., 14, 2]
    raster = np.indices((h, w), dtype=np.float32)[::-1].transpose(1, 2, 0) + np.array((x0, y0), dtype=np.float32)
    xy = raster + now[..., 14, :2] * (0.5 * np.array(current.extent, dtype=np.float32))
    # Match the replay's 1.2% tracking tolerance in view distance. Only call a reveal
    # when every contributing tap had an occluder nearer than the projected receiver.
    accepted = valid & (expected > 0)
    reveal = accepted.copy()
    for y, x, weight, inside in taps(previous, xy):
        delta = previous.clip_w[y, x] - expected
        old = previous.data
        same = ((ids == previous.ids[y, x]) & (old[y, x, 0, 3] > 0) & (old[y, x, 8, 3] > 0)
                & (np.abs(delta) <= depth_tolerance * expected)
                & (dot(old[y, x, 12, :3], now[..., 12, :3]) >= 0.9))
        accepted &= inside & ((weight == 0) | same)
        closer = (previous.ids[y, x] != 0) & (delta < -depth_tolerance * expected)
        reveal &= inside & ((weight == 0) | closer)
        for i, slot in enumerate(SLOTS):
            receiver[..., i, :] += old[y, x, slot, :3] * weight[..., None]

    # Sample the final specular channel on the full shading grid. Only pixels
    # traced on the glossy lattice have a measured reflected correspondence.
    # Per-pixel history uses slot 21 for receiver motion and slot 22 for source light.
    # Neither supplies a reflected hit or a mirror flag.
    glossy = valid & (now[..., 21, 3] > 0) & (b.get("giMethod") != "per-pixel-diffuse")
    mirror = glossy & (now[..., 22, 2] > 0)
    prev_xy = now[..., 21, :2]
    reflected = np.zeros((h, w, 3), dtype=np.float32)
    paired = accepted & glossy & (now[..., 24, 3] > 0)
    hit_change = np.zeros_like(valid)
    visible, hit_change[mirror] = mirror_visibility(previous, prev_xy[mirror], now[mirror])
    paired[mirror] &= visible
    matched, color = previous_specular(previous, prev_xy[paired], now[paired])
    reflected[paired] = color
    paired[paired] = matched
    receiver[~accepted] = np.nan
    reflected[~paired] = np.nan
    result = dict(current=linear, receiver=receiver, reflected=reflected, valid=valid, accepted=accepted, reveal=reveal,
                  glossy=glossy, mirror=mirror, hit_change=hit_change, paired=paired, reflected_xy=prev_xy, receiver_xy=xy,
                  region=np.array((x0, y0, w, h)), signals=np.array(SIGNALS))
    if planar_roughness is not None:
        result.update(planar_comparison(previous, current, now, result, planar_roughness))
    return result


def luma_rms(a, b):
    if not len(a):
        return None
    difference = (a - b) @ np.array([0.2126, 0.7152, 0.0722])
    return float(np.sqrt(np.mean(difference ** 2)))


def summarize(result):
    counts = {k: int(v.sum()) for k, v in result.items() if v.dtype == bool}
    mask = result["accepted"]
    current, old = result["current"], result["receiver"]
    linear = {name: luma_rms(current[..., i, :][mask], old[..., i, :][mask]) for i, name in enumerate(SIGNALS)}

    def compare(mask, xy, reflected):
        specular = current[..., SPECULAR, :][mask]
        distance = np.linalg.norm(result["receiver_xy"][mask] - xy[mask], axis=-1)
        return dict(count=int(mask.sum()), average_shift_px=float(distance.mean()) if len(distance) else None,
                    receiver_rms=luma_rms(specular, old[..., SPECULAR, :][mask]),
                    reflected_rms=luma_rms(specular, reflected[mask]))

    groups = {}
    for name, group in (("mirror", result["mirror"]), ("other_glossy", ~result["mirror"])):
        groups[name] = compare(group & result["paired"], result["reflected_xy"], result["reflected"])
    fraction = counts["accepted"] / counts["valid"] if counts["valid"] else None
    report = dict(counts=counts, accepted_fraction=fraction, receiver_luma_rms=linear, paired_specular=groups)
    if "planar" in result:
        report["planar_estimate"] = {}
        for name, group in (("hit", ~result["planar_miss"]), ("miss", result["planar_miss"])):
            stats = compare(group & result["planar"], result["planar_xy"], result["planar_specular"])
            stats["eligible"] = int((group & result["planar_eligible"]).sum())
            report["planar_estimate"][name] = stats
    return report


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("previous", type=Path)
    parser.add_argument("current", type=Path)
    parser.add_argument("--region", type=int, nargs=4, metavar=("X", "Y", "WIDTH", "HEIGHT"))
    parser.add_argument("--planar-roughness", type=float, help="also estimate reflected motion on static planes below this roughness")
    parser.add_argument("--arrays", type=Path, help="save linear samples, source coordinates and masks as .npz")
    args = parser.parse_args()
    result = track(Frame(args.previous), Frame(args.current), args.region, planar_roughness=args.planar_roughness)
    print(json.dumps(summarize(result), indent=2, allow_nan=False))
    if args.arrays:
        with args.arrays.open("xb") as output:
            np.savez(output, **result)


if __name__ == "__main__":
    main()
