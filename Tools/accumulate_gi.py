"""Accumulate a fixed, unfiltered ZenApp per-pixel capture in scene-linear RGB."""
import argparse
import hashlib
import json
from pathlib import Path

import numpy as np


def capture_layout(meta, components):
    if meta.get("perPixelSamples", 1) != 1:
        raise ValueError("Static convergence requires one sample per frame (--gi-per-pixel-samples=1)")
    if meta.get("perPixelReSTIR", False):
        raise ValueError("Static convergence requires independent rays (--gi-restir=false)")
    if meta.get("diffuseCache", False):
        raise ValueError("Static convergence requires fresh hit lighting (--gi-diffuse-cache=false)")
    if meta["giMethod"] != "per-pixel-diffuse" or meta.get("giHigherBounces", "off") != "off" or any(
        meta[key] for key in ("freezeDiffuseSampling", "temporalAAResolved", "giDenoiser", "restirHistory")
    ) or any(
        # Old captures expose additional stages. Reject any that modified the observation.
        meta.get(key, False) for key in (
            "reblur", "giTemporalFilter", "giSpatialFilter",
            "glossyDenoiser", "diffuseProbeHistory", "specularProbeHistory",
            "roughReflectionHistory", "glossyReflectionHistory", "roughReflectionSpatial",
            "outputHistory", "worldCacheReuse", "skyGuideHistory", "screenProbeCount",
        )
    ):
        raise ValueError("Expected fresh per-pixel samples with filters, histories and higher bounces off")
    width, height = meta["width"], meta["height"]
    matrix = np.asarray(meta["projectionViewBits"], dtype="<u4").view("<f4")
    if min(width, height) < 1 or matrix.shape != (16,) or not np.isfinite(matrix).all():
        raise ValueError("Invalid extent or projection")
    if components:
        x, y, w, h = meta["giCaptureRegion"]
        if (meta["giCaptureComponents"] != 28 or min(w, h) <= 0 or min(x, y) < 0
                or x + w > width or y + h > height or w * h > 1048576):
            raise ValueError("Invalid GI crop")
        return (h, w, 28, 4)
    return (height, width, 3)


def accumulate(prefix, output, first, checkpoints, components=False):
    if first < 1 or not checkpoints or list(checkpoints) != sorted(set(checkpoints)) or any(
        n < 2 or n % 2 for n in checkpoints
    ):
        raise ValueError("Use a positive first frame and increasing, even sample counts")
    output.mkdir(parents=True, exist_ok=False)
    suffix = ".gi.f32" if components else ".rgb.f32"
    manifest = dict(prefix=str(prefix), first=first, checkpoints=checkpoints, suffix=suffix,
                    signals=["hdr", "diffuse", "specular"] if components else ["hdr"], sha256={})
    half_sums = {}
    for n in range(1, checkpoints[-1] + 1):
        frame = first + n - 1
        ppm = f"{prefix}.frame-{frame}.ppm"
        meta = json.loads(Path(ppm + ".json").read_text(encoding="utf-8"))
        scene_frame = meta.pop("sceneFrames")
        index = meta.pop("giSamplingFrame")
        meta.pop("sceneSeconds", None)
        if n == 1:
            shape = capture_layout(meta, components)
            manifest.update(settings=meta, firstSample=index)
        if meta != manifest["settings"] or scene_frame != frame or index != manifest["firstSample"] + n - 1:
            raise ValueError(f"Camera, settings or frame sequence changed at {ppm}")
        path = Path(ppm + suffix)
        if path.stat().st_size != 4 * np.prod(shape):
            raise ValueError(f"Invalid payload size in {path}")
        payload = np.fromfile(path, dtype="<f4").reshape(shape)
        manifest["sha256"][path.name] = hashlib.sha256(payload).hexdigest()
        # Only the selected radiance channels are floats. Other fields contain packed bits.
        rgb = payload.transpose(2, 0, 1, 3)[[10, 2, 3], ..., :3] if components else payload
        if not np.isfinite(rgb).all():
            raise ValueError(f"Non-finite radiance in {path}")
        if n == 1:
            total = np.zeros(rgb.shape, dtype=np.float64)
        total += rgb
        if 2 * n in checkpoints:
            half_sums[2 * n] = total.copy()
        if n in checkpoints:
            # (second half mean - first half mean) / 2. Include zero-valued trials.
            split = (total - 2 * half_sums.pop(n)) / n
            np.save(output / f"mean-{n}.npy", (total / n).astype("<f4"))
            np.save(output / f"split-{n}.npy", split.astype("<f4"))
    # A directory without this manifest is incomplete.
    (output / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("prefix", type=Path, help="The path passed to --capture, including .ppm")
    parser.add_argument("--output", required=True, type=Path, help="New directory for arrays and manifest")
    parser.add_argument("--first", required=True, type=int, help="First captured scene frame to include")
    parser.add_argument("--checkpoints", type=int, nargs="+", default=[64, 256, 1024])
    parser.add_argument("--components", action="store_true", help="Read --capture-gi instead of --capture-linear-rgb")
    args = parser.parse_args()
    accumulate(args.prefix, args.output, args.first, args.checkpoints, args.components)
