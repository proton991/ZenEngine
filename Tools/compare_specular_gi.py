"""Compare material-weighted specular energy in matched ZenApp GI crops."""
import argparse
import json
from pathlib import Path

import numpy as np

from reproject_gi import check_receivers, paired_frames


def paired_samples(reference, candidate):
    """Keep zero-valued trials and exclude pixels without deferred lighting data."""
    check_receivers(reference, candidate)
    a, b = reference.data, candidate.data
    valid = (reference.ids != 0) & (a[..., 3, 3] > 0)
    if not np.array_equal(valid, (candidate.ids != 0) & (b[..., 3, 3] > 0)):
        raise ValueError("Specular validity changed")
    nv = reference.view_cosines(valid)
    roughness = a[..., 11, 3][valid]
    metal = a[..., 14, 3][valid]
    rgb = a[..., 3, :3][valid].astype(np.float64)
    other = b[..., 3, :3][valid].astype(np.float64)
    if not all(np.isfinite(v).all() for v in (nv, roughness, metal, rgb, other)):
        raise ValueError("Non-finite receiver or radiance")
    return roughness, metal, nv, rgb, other


def compare(reference, candidate):
    """Aggregate sums across frames so that sparse bins get their true pixel weight."""
    rough_edges = (0.5, 0.65, 0.8)
    angle_edges = (0.0, 0.2, 0.5)
    totals = np.zeros((2, 4, 4, 4), dtype=np.float64)
    frames = []
    for a, b in paired_frames(reference, candidate):
        frames.append(a.meta["sceneFrames"])
        rough, metal, nv, rgb, other = paired_samples(a, b)
        index = np.ravel_multi_index((metal != 0, np.searchsorted(rough_edges, rough, side="right"),
                                      np.searchsorted(angle_edges, nv)), totals.shape[:3])
        for i, weights in enumerate((None, rgb.sum(1), other.sum(1), np.square(other - rgb).sum(1))):
            totals[..., i] += np.bincount(index, weights, minlength=32).reshape(totals.shape[:3])
    bins = []
    for m, r, v in np.argwhere(totals[..., 0] > 0):
        count, baseline, trial, error = totals[m, r, v]
        bins.append(dict(metal_nonzero=bool(m), roughness_min=(0.0, *rough_edges)[r],
                         ndotv_max=(*angle_edges, 1.0)[v], samples=int(count),
                         reference_mean=baseline / (3 * count), candidate_mean=trial / (3 * count),
                         energy_change=trial / baseline - 1 if baseline else None,
                         rms=np.sqrt(error / (3 * count))))
    if not bins:
        raise ValueError("No valid deferred specular samples in these captures")
    return dict(frames=frames, extent=a.extent, region=a.region, bins=bins)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("reference", type=Path)
    parser.add_argument("candidate", type=Path)
    args = parser.parse_args()
    print(json.dumps(compare(args.reference, args.candidate), indent=2, allow_nan=False))
