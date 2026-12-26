"""Measure diffuse energy and temporal variance in two fixed-camera REBLUR captures."""
import argparse
import json
from pathlib import Path

import numpy as np

from reproject_gi import check_receivers, dot, paired_frames


SIGNALS = ("raw", "filtered", "material")
ANGLES = ("back", "grazing", "oblique", "front")


def observations(frame):
    data = frame.data
    # REBLUR combines residual sky and finite bounce. Compact sources enter after filtering.
    return np.stack((data[..., 19, :3] + data[..., 20, :3], data[..., 9, :3], data[..., 2, :3]))


def compare(reference, candidate):
    """Keep all valid trials for energy, and the same stable receivers for both temporal variances."""
    frames = []
    totals = np.zeros((len(SIGNALS), len(ANGLES), 4), dtype=np.float64)
    for a, b in paired_frames(reference, candidate):
        check_receivers(a, b)
        if not a.meta.get("reblur") or a.meta.get("perPixelSamples") != 1:
            raise ValueError("Expected full-rate per-pixel REBLUR captures")
        if not frames:
            first = a
        elif (a.meta["projectionViewBits"] != first.meta["projectionViewBits"]
              or a.meta["sceneFrames"] != frames[-1] + 1
              or a.meta["giSamplingFrame"] != first.meta["giSamplingFrame"] + len(frames)
              or a.meta["historyResetReason"] != "none"):
            raise ValueError("Expected consecutive fixed-camera frames without a history reset")
        frames.append(a.meta["sceneFrames"])
        for slot in (19, 9, 2):
            if not np.array_equal(a.data[..., slot, 3], b.data[..., slot, 3]):
                raise ValueError(f"Diffuse validity changed in slot {slot}")
        valid = ((a.ids != 0) & (a.data[..., 19, 3] > 0) & (a.data[..., 9, 3] > 0)
                 & (a.data[..., 2, 3] > 0))
        bins = np.full(valid.shape, -1, dtype=np.int8)
        bins[valid] = np.searchsorted((0.0, 0.2, 0.5), a.view_cosines(valid))
        x = np.stack((observations(a), observations(b))).astype(np.float64)
        if not np.isfinite(x[:, :, valid]).all():
            raise ValueError("Non-finite diffuse radiance")
        for i in range(len(SIGNALS)):
            left, right = x[:, i][:, valid]
            for j, weight in enumerate((None, left.sum(1), right.sum(1), np.square(right - left).sum(1))):
                totals[i, :, j] += np.bincount(bins[valid], weight, minlength=len(ANGLES))

        # Online population variance in linear RGB at each fixed raster coordinate.
        if len(frames) == 1:
            stable = bins.copy()
            mean = x
            m2 = np.zeros_like(x)
        else:
            same = ((a.ids == first.ids) & (bins == stable)
                    & (dot(a.data[..., 11, :3], first.data[..., 11, :3]) >= 0.999))
            stable[~same] = -1
            delta = x - mean
            mean += delta / len(frames)
            m2 += delta * (x - mean)
    if len(frames) < 2 or not totals[..., 0].any():
        raise ValueError("Expected at least two frames with diffuse observations")
    rows = []
    for i, signal in enumerate(SIGNALS):
        for j, angle in enumerate((*ANGLES, "all")):
            group = stable >= 0 if angle == "all" else stable == j
            n, left, right, error = totals[i].sum(0) if angle == "all" else totals[i, j]
            if not n:
                continue
            ref_var = test_var = None
            if group.any():
                ref_var, test_var = m2[:, i][:, group].mean(axis=(1, 2)) / len(frames)
            rows.append(dict(signal=signal, angle=angle, samples=int(n), stable_pixels=int(group.sum()),
                             reference_mean=left / (3 * n), candidate_mean=right / (3 * n),
                             energy_change=right / left - 1 if left else None, rms=np.sqrt(error / (3 * n)),
                             reference_variance=ref_var, candidate_variance=test_var,
                             variance_change=test_var / ref_var - 1 if ref_var else None))
    return dict(frames=frames, extent=first.extent, region=first.region, bins=rows)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("reference", type=Path)
    parser.add_argument("candidate", type=Path)
    args = parser.parse_args()
    print(json.dumps(compare(args.reference, args.candidate), indent=2, allow_nan=False))
