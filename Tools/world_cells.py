"""Deterministic spatial build-and-test index for cooked world assemblies."""

from __future__ import annotations

import math
from itertools import product
from typing import Any, Iterable, Mapping, Sequence

from world_schema import WorldBuildError, finite_number, validate_key, validate_grid, validate_identity, validate_transform

SCHEMA_VERSION = 1
INDEX_KIND = "world_cells_index"
INDEX_STATUS = "development_only"
Point = tuple[float, float, float]
Bounds = tuple[Point, Point]


def _validate_assembly_filename(value: Any) -> str:
    if not isinstance(value, str) or not value or "\x00" in value:
        raise WorldBuildError(f"assembly_path must be a non-empty relative filename; got {value!r}")
    if "/" in value or "\\" in value or ":" in value or value in (".", ".."):
        raise WorldBuildError(f"assembly_path must be a relative filename without directories; got {value!r}")
    return value


def _validate_vec3(value: Any, label: str) -> tuple[float, float, float]:
    if not isinstance(value, (list, tuple)) or len(value) != 3:
        raise WorldBuildError(f"{label} must be a 3-element array of finite numbers")
    x = finite_number(value[0], f"{label}[0]")
    y = finite_number(value[1], f"{label}[1]")
    z = finite_number(value[2], f"{label}[2]")
    return (x, y, z)


def _validate_bounds(value: Any, label: str) -> Bounds:
    if not isinstance(value, Mapping):
        raise WorldBuildError(f"{label} is missing or not an object")
    if "min" not in value or "max" not in value:
        raise WorldBuildError(f"{label} must contain 'min' and 'max'")
    bmin = _validate_vec3(value["min"], f"{label}.min")
    bmax = _validate_vec3(value["max"], f"{label}.max")
    if bmin[0] > bmax[0] or bmin[1] > bmax[1] or bmin[2] > bmax[2]:
        raise WorldBuildError(f"{label} has min > max: min={list(bmin)}, max={list(bmax)}")
    return (bmin, bmax)


def transform_aabb(bounds: Bounds, matrix: Sequence[float]) -> Bounds:
    """Transform the eight corners of an affine box, including mirrored axes."""
    corners = []
    for x, y, z in product(*zip(*bounds)):
        point = tuple(math.fsum((matrix[i] * x, matrix[i+4] * y, matrix[i+8] * z, matrix[i+12]))
                      for i in range(3))
        if not all(map(math.isfinite, point)):
            raise WorldBuildError("Transformed placement bounds are not finite")
        corners.append(point)
    return tuple(map(min, zip(*corners))), tuple(map(max, zip(*corners)))


def union_aabb(a: Bounds | None, b: Bounds) -> Bounds:
    if a is None:
        return b
    return tuple(map(min, a[0], b[0])), tuple(map(max, a[1], b[1]))


def _bounds_to_dict(bounds: Bounds) -> dict[str, list[float]]:
    return {"min": list(bounds[0]), "max": list(bounds[1])}


def cell_coord_for_translation(
    tx: float,
    tz: float,
    *,
    cell_size: float,
    grid_origin: tuple[float, float],
) -> tuple[int, int]:
    """Assign a world XZ translation to a half-open grid cell via floor division."""
    x = (tx - grid_origin[0]) / cell_size
    z = (tz - grid_origin[1]) / cell_size
    if not math.isfinite(x) or not math.isfinite(z):
        raise WorldBuildError("Cell coordinates exceed grid precision")
    return math.floor(x), math.floor(z)


def _cell_rect(cx: int, cz: int, origin: tuple[float, float], size: float) -> dict[str, list[float]]:
    lower = [origin[0] + cx * size, origin[1] + cz * size]
    upper = [origin[0] + (cx + 1) * size, origin[1] + (cz + 1) * size]
    if not all(math.isfinite(lo) and math.isfinite(hi) and lo < hi for lo, hi in zip(lower, upper)):
        raise WorldBuildError("Grid origin and size cannot represent distinct finite cell edges")
    return {"min": lower, "max": upper}


def cell_id(cx: int, cz: int) -> str:
    return f"cell_{cx}_{cz}"


def group_id(gx: int, gz: int) -> str:
    return f"group_{gx}_{gz}"


def index_spatial_coverage(
    *,
    assembly_info: Mapping[str, Any],
    cell_size: float,
    grid_origin: Sequence[float] = (0.0, 0.0),
    persistent_keys: Iterable[str] = (),
) -> dict[str, Any]:
    """Build deterministic grid, persistent, cell, and 2x2 group coverage from assembly info."""
    size, origin = validate_grid(cell_size, grid_origin)

    if not isinstance(assembly_info, Mapping):
        raise WorldBuildError("assembly_info must be a JSON object")
    raw_models = assembly_info.get("models")
    raw_instances = assembly_info.get("instances")
    if not isinstance(raw_models, list) or not raw_models:
        raise WorldBuildError("assembly_info.models must be a non-empty list")
    if not isinstance(raw_instances, list) or not raw_instances:
        raise WorldBuildError("assembly_info.instances must be a non-empty list")

    model_bounds: dict[str, Bounds] = {}
    for idx, entry in enumerate(raw_models):
        label = f"assembly_info.models[{idx}]"
        if not isinstance(entry, Mapping):
            raise WorldBuildError(f"{label} must be an object")
        key = validate_key(entry.get("key"), f"{label}.key")
        if key in model_bounds:
            raise WorldBuildError(f"Duplicate model key in assembly_info: {key!r}")
        model_bounds[key] = _validate_bounds(entry.get("bounds"), f"{label}.bounds")

    placements: list[tuple[str, str, tuple[float, ...]]] = []
    placement_keys: set[str] = set()
    for idx, entry in enumerate(raw_instances):
        label = f"assembly_info.instances[{idx}]"
        if not isinstance(entry, Mapping):
            raise WorldBuildError(f"{label} must be an object")
        key = validate_key(entry.get("key"), f"{label}.key")
        if key in placement_keys:
            raise WorldBuildError(f"Duplicate placement key in assembly_info: {key!r}")
        model_key = validate_key(entry.get("model"), f"{label}.model")
        if model_key not in model_bounds:
            raise WorldBuildError(f"{label}.model references unknown model key: {model_key!r}")
        transform = validate_transform(entry.get("transform"), f"{label}.transform")
        placement_keys.add(key)
        placements.append((key, model_key, transform))

    persistent_set: set[str] = set()
    for raw_key in persistent_keys:
        key = validate_key(raw_key, "persistent")
        if key not in placement_keys:
            raise WorldBuildError(f"Unknown persistent placement key: {key!r}")
        persistent_set.add(key)

    overall_bounds: Bounds | None = None
    persistent_placements: list[str] = []
    persistent_models: set[str] = set()
    persistent_bounds: Bounds | None = None

    cell_buckets: dict[tuple[int, int], dict[str, Any]] = {}

    for key, model_key, transform in placements:
        world_bounds = transform_aabb(model_bounds[model_key], transform)
        overall_bounds = union_aabb(overall_bounds, world_bounds)

        if key in persistent_set:
            persistent_placements.append(key)
            persistent_models.add(model_key)
            persistent_bounds = union_aabb(persistent_bounds, world_bounds)
            continue

        coord = cell_coord_for_translation(
            transform[12],
            transform[14],
            cell_size=size,
            grid_origin=origin,
        )
        bucket = cell_buckets.get(coord)
        if bucket is None:
            bucket = {
                "placements": [],
                "models": set(),
                "content_bounds": None,
            }
            cell_buckets[coord] = bucket
        bucket["placements"].append(key)
        bucket["models"].add(model_key)
        bucket["content_bounds"] = union_aabb(bucket["content_bounds"], world_bounds)

    cells_list: list[dict[str, Any]] = []
    group_buckets: dict[tuple[int, int], dict[str, Any]] = {}

    for cx, cz in sorted(cell_buckets.keys()):
        bucket = cell_buckets[(cx, cz)]
        cid = cell_id(cx, cz)
        cbounds = bucket["content_bounds"]
        assert cbounds is not None
        cells_list.append(
            {
                "id": cid,
                "coord": [cx, cz],
                "nominal_rect": _cell_rect(cx, cz, origin, size),
                "content_bounds": _bounds_to_dict(cbounds),
                "models": sorted(bucket["models"]),
                "placements": sorted(bucket["placements"]),
            }
        )

        # Single-level 2x2 parent grouping via floor division (no recursive root loop on negative indices).
        gx = cx // 2
        gz = cz // 2
        g_bucket = group_buckets.get((gx, gz))
        if g_bucket is None:
            g_bucket = {
                "children": [],
                "content_bounds": None,
            }
            group_buckets[(gx, gz)] = g_bucket
        g_bucket["children"].append(cid)
        g_bucket["content_bounds"] = union_aabb(g_bucket["content_bounds"], cbounds)

    groups_list: list[dict[str, Any]] = []
    for gx, gz in sorted(group_buckets.keys()):
        g_bucket = group_buckets[(gx, gz)]
        gbounds = g_bucket["content_bounds"]
        assert gbounds is not None
        groups_list.append(
            {
                "id": group_id(gx, gz),
                "coord": [gx, gz],
                "cell_span": {
                    "min": [gx * 2, gz * 2],
                    "max": [gx * 2 + 1, gz * 2 + 1],
                },
                "children": g_bucket["children"],
                "content_bounds": _bounds_to_dict(gbounds),
                "proxy": None,
            }
        )

    assert overall_bounds is not None
    return {
        "grid": {
            "cell_size": size,
            "origin": [origin[0], origin[1]],
            "group_span": 2,
        },
        "overall_bounds": _bounds_to_dict(overall_bounds),
        "persistent": {
            "placements": sorted(persistent_placements),
            "models": sorted(persistent_models),
            "bounds": _bounds_to_dict(persistent_bounds) if persistent_bounds is not None else None,
        },
        "cells": cells_list,
        "groups": groups_list,
    }


def build_world_cells(
    *,
    assembly_info: Mapping[str, Any],
    assembly_path: str,
    assembly_identity: Mapping[str, Any],
    cell_size: float,
    grid_origin: Sequence[float] = (0.0, 0.0),
    persistent_keys: Iterable[str] = (),
) -> dict[str, Any]:
    """Build a deterministic spatial cell and 2x2 group index from inspected assembly info."""
    rel_assembly = _validate_assembly_filename(assembly_path)
    identity = validate_identity(assembly_identity, "assembly.identity")
    spatial = index_spatial_coverage(
        assembly_info=assembly_info,
        cell_size=cell_size,
        grid_origin=grid_origin,
        persistent_keys=persistent_keys,
    )
    return {
        "schema": SCHEMA_VERSION,
        "kind": INDEX_KIND,
        "status": INDEX_STATUS,
        "published_world": False,
        "assembly": {
            "path": rel_assembly,
            "identity": identity,
        },
        "grid": spatial["grid"],
        "overall_bounds": spatial["overall_bounds"],
        "persistent": spatial["persistent"],
        "cells": spatial["cells"],
        "groups": spatial["groups"],
    }
