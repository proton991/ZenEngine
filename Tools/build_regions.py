#!/usr/bin/env python3
"""Regional world cook CLI that partitions large layouts into verified immutable chunk snapshots."""

from __future__ import annotations

import argparse
from dataclasses import dataclass
import hashlib
import os
from pathlib import Path
import stat
import sys
import tempfile
from typing import Any, Sequence

import build_world
import world_cells
from world_schema import (
    WorldBuildError,
    round_transform_f32,
    validate_grid,
    validate_key,
)

SCHEMA_VERSION = 1
INDEX_KIND = "world_regions_index"
INDEX_STATUS = "development_only"
READ_ONLY_MODE = stat.S_IREAD | stat.S_IRGRP | stat.S_IROTH

BucketKey = tuple[str] | tuple[str, int, int]


@dataclass(frozen=True)
class ChunkPlan:
    chunk_id: str
    bucket: str
    region: tuple[int, int] | None
    chunk_index: int
    layout: build_world.WorldLayout


def _validate_positive_int(value: Any, label: str) -> int:
    if isinstance(value, bool) or not isinstance(value, int) or value < 1:
        raise WorldBuildError(f"{label} must be a positive integer; got {value!r}")
    return value


def _encode_coord(value: int) -> str:
    return f"m{-value}" if value < 0 else str(value)


def _bucket_sort_key(bucket_key: BucketKey) -> tuple[int, int, int]:
    if bucket_key[0] == "persistent":
        return (0, 0, 0)
    if bucket_key[0] == "shared":
        return (1, 0, 0)
    assert len(bucket_key) == 3
    return (2, bucket_key[1], bucket_key[2])


def _chunk_name(name: str, bucket_key: BucketKey, chunk_index: int) -> str:
    if bucket_key[0] == "persistent":
        candidate = f"{name}_persistent_c{chunk_index:03d}"
    elif bucket_key[0] == "shared":
        candidate = f"{name}_shared_c{chunk_index:03d}"
    else:
        assert len(bucket_key) == 3
        rx = _encode_coord(bucket_key[1])
        rz = _encode_coord(bucket_key[2])
        candidate = f"{name}_r_{rx}_{rz}_c{chunk_index:03d}"
    return validate_key(candidate, "chunk name")


def plan_regions(
    layout: build_world.WorldLayout,
    *,
    name: str,
    cell_size: float,
    grid_origin: Sequence[float] = (0.0, 0.0),
    persistent_keys: Sequence[str] = (),
    region_cells: int = 2,
    max_models: int = 10,
) -> list[ChunkPlan]:
    """Assign each model once to a persistent, shared, or NxN region bucket and split into chunks."""
    validate_key(name, "--name")
    size, origin = validate_grid(cell_size, grid_origin)
    region_span = _validate_positive_int(region_cells, "--region-cells")
    chunk_cap = _validate_positive_int(max_models, "--max-models")

    models_by_key = {model.key: model for model in layout.models}
    instances_by_key = {inst.key: inst for inst in layout.instances}

    persistent_set: set[str] = set()
    for raw_key in persistent_keys:
        key = validate_key(raw_key, "--persistent")
        if key not in instances_by_key:
            raise WorldBuildError(f"Unknown --persistent placement key: {key!r}")
        persistent_set.add(key)

    instances_by_model: dict[str, list[build_world.InstanceEntry]] = {key: [] for key in models_by_key}
    model_buckets: dict[str, set[BucketKey]] = {key: set() for key in models_by_key}

    for inst in layout.instances:
        instances_by_model[inst.model].append(inst)
        if inst.key in persistent_set:
            model_buckets[inst.model].add(("persistent",))
        else:
            # Round to binary32 as stored in cooked assemblies before computing ownership.
            t32 = round_transform_f32(inst.transform)
            cx, cz = world_cells.cell_coord_for_translation(
                t32[12],
                t32[14],
                cell_size=size,
                grid_origin=origin,
            )
            rx = cx // region_span
            rz = cz // region_span
            model_buckets[inst.model].add(("region", rx, rz))

    unused_models = sorted(key for key, insts in instances_by_model.items() if not insts)
    if unused_models:
        raise WorldBuildError(f"Unused models in layout are not allowed: {', '.join(unused_models)}")

    bucket_models: dict[BucketKey, list[str]] = {}
    for model_key in sorted(models_by_key.keys()):
        owners = model_buckets[model_key]
        if len(owners) == 1:
            assigned = next(iter(owners))
        else:
            assigned = ("shared",)
        bucket_models.setdefault(assigned, []).append(model_key)

    plans: list[ChunkPlan] = []
    seen_chunk_ids: set[str] = set()
    for bucket_key in sorted(bucket_models.keys(), key=_bucket_sort_key):
        sorted_model_keys = bucket_models[bucket_key]
        region_coord = (bucket_key[1], bucket_key[2]) if bucket_key[0] == "region" else None
        for chunk_index, start in enumerate(range(0, len(sorted_model_keys), chunk_cap)):
            chunk_model_keys = sorted_model_keys[start : start + chunk_cap]
            chunk_id = _chunk_name(name, bucket_key, chunk_index)
            if chunk_id in seen_chunk_ids:
                raise WorldBuildError(f"Duplicate generated chunk name: {chunk_id!r}")
            seen_chunk_ids.add(chunk_id)

            chunk_models = tuple(models_by_key[key] for key in chunk_model_keys)
            chunk_instances_list: list[build_world.InstanceEntry] = []
            for key in chunk_model_keys:
                chunk_instances_list.extend(instances_by_model[key])
            chunk_instances_list.sort(key=lambda inst: inst.key)

            plans.append(
                ChunkPlan(
                    chunk_id=chunk_id,
                    bucket=bucket_key[0],
                    region=region_coord,
                    chunk_index=chunk_index,
                    layout=build_world.WorldLayout(
                        models=chunk_models,
                        instances=tuple(chunk_instances_list),
                    ),
                )
            )
    return plans


def publish_immutable_snapshot(
    source_assembly: Path,
    *,
    chunk_id: str,
    output_dir: Path,
) -> tuple[str, str, bool]:
    """Publish a read-only content-addressed copy of a chunk assembly in output_dir."""
    try:
        payload = source_assembly.read_bytes()
    except OSError as exc:
        raise WorldBuildError(f"Failed to read chunk assembly {source_assembly}: {exc}") from exc

    sha256_hex = hashlib.sha256(payload).hexdigest()
    snapshot_name = f"{chunk_id}.{sha256_hex}.zenscene"
    snapshot_path = output_dir / snapshot_name
    if snapshot_path.resolve() == source_assembly.resolve():
        raise WorldBuildError(f"Snapshot path collides with mutable assembly: {snapshot_path}")

    created = False
    if not snapshot_path.exists():
        fd, temporary = tempfile.mkstemp(dir=output_dir, prefix=f".{chunk_id}.")
        try:
            with os.fdopen(fd, "wb") as handle:
                handle.write(payload)
                handle.flush()
                os.fsync(handle.fileno())
            # Never replace an existing revision, even if another cook won the race.
            try:
                if os.name == "nt":
                    os.rename(temporary, snapshot_path)
                else:
                    os.link(temporary, snapshot_path)
                created = True
            except FileExistsError:
                pass
        finally:
            Path(temporary).unlink(missing_ok=True)
    if snapshot_path.is_symlink() or not snapshot_path.is_file() or snapshot_path.read_bytes() != payload:
        raise WorldBuildError(f"Immutable snapshot failed integrity verification: {snapshot_path}")
    if created:
        os.chmod(snapshot_path, READ_ONLY_MODE)
    return snapshot_name, sha256_hex, created


def validate_published_snapshot(compiler: Path, snapshot_path: Path, expected: build_world.AssemblyBuildResult) -> None:
    # Compare the immutable copy with the already verified models AND placements.
    receipt = build_world.run_zenassetc(compiler, ["inspect", str(snapshot_path), "--build-info", "on"])
    if (receipt.get("kind") != "assembly" or receipt.get("identity") != expected.assembly_identity
            or receipt.get("assembly") != expected.assembly_info):
        raise WorldBuildError(f"Snapshot differs from verified assembly: {snapshot_path}")


def _verify_index_consistency(
    *,
    layout: build_world.WorldLayout,
    chunks: list[dict[str, Any]],
    models_map: dict[str, dict[str, Any]],
    spatial: dict[str, Any],
    output_dir: Path,
) -> None:
    expected_model_keys = {model.key for model in layout.models}
    expected_placement_keys = {inst.key for inst in layout.instances}

    if set(models_map.keys()) != expected_model_keys:
        raise WorldBuildError("Regional index model map does not match layout models")

    chunk_by_id: dict[str, dict[str, Any]] = {}
    seen_snapshots: set[str] = set()
    chunk_model_keys: set[str] = set()
    chunk_placement_keys: set[str] = set()
    for chunk in chunks:
        cid = chunk["id"]
        if cid in chunk_by_id:
            raise WorldBuildError(f"Duplicate chunk ID in regional index: {cid!r}")
        chunk_by_id[cid] = chunk
        snap_path = chunk["assembly"]["path"]
        if snap_path in seen_snapshots or not (output_dir / snap_path).is_file():
            raise WorldBuildError(f"Invalid or missing snapshot referenced by chunk {cid!r}: {snap_path!r}")
        seen_snapshots.add(snap_path)
        for model_key in chunk["models"]:
            if model_key in chunk_model_keys:
                raise WorldBuildError(f"Model {model_key!r} assigned to multiple chunks")
            chunk_model_keys.add(model_key)
        for placement_key in chunk["placements"]:
            if placement_key in chunk_placement_keys:
                raise WorldBuildError(f"Placement {placement_key!r} assigned to multiple chunks")
            chunk_placement_keys.add(placement_key)

    if chunk_model_keys != expected_model_keys:
        raise WorldBuildError("Chunk model coverage does not match layout models")
    if chunk_placement_keys != expected_placement_keys:
        raise WorldBuildError("Chunk placement coverage does not match layout placements")

    for model_key, entry in models_map.items():
        cid = entry["chunk"]
        if cid not in chunk_by_id or model_key not in chunk_by_id[cid]["models"]:
            raise WorldBuildError(f"Model {model_key!r} chunk reference {cid!r} is inconsistent")
        resolved_pkg = build_world.resolve_safe_relative_path(
            output_dir,
            entry["package"],
            f"models[{model_key}].package",
        )
        if not resolved_pkg.is_file():
            raise WorldBuildError(f"Model {model_key!r} references missing package {resolved_pkg}")

    indexed_placements = set(spatial["persistent"]["placements"])
    for model_key in spatial["persistent"]["models"]:
        if model_key not in models_map:
            raise WorldBuildError(f"Persistent coverage references unknown model {model_key!r}")
    cell_ids: set[str] = set()
    for cell in spatial["cells"]:
        cell_ids.add(cell["id"])
        for model_key in cell["models"]:
            if model_key not in models_map:
                raise WorldBuildError(f"Cell {cell['id']!r} references unknown model {model_key!r}")
        for placement_key in cell["placements"]:
            if placement_key in indexed_placements:
                raise WorldBuildError(f"Placement {placement_key!r} appears in multiple spatial collections")
            indexed_placements.add(placement_key)
    if indexed_placements != expected_placement_keys:
        raise WorldBuildError("Spatial coverage placements do not match layout placements")

    group_children: set[str] = set()
    for group in spatial["groups"]:
        for cid in group["children"]:
            if cid not in cell_ids or cid in group_children:
                raise WorldBuildError(f"Group {group['id']!r} references invalid or duplicate cell {cid!r}")
            group_children.add(cid)
    if group_children != cell_ids:
        raise WorldBuildError("Parent group coverage does not match leaf cells")


def build_regions(
    *,
    layout_path: Path,
    name: str,
    output_dir: Path,
    work_dir: Path,
    compiler: Path,
    cell_size: float,
    grid_origin: Sequence[float] = (0.0, 0.0),
    persistent_keys: Sequence[str] = (),
    region_cells: int = 2,
    max_models: int = 10,
    planning_budget: int | None = None,
    import_workers: int | None = None,
) -> dict[str, Any]:
    """Partition a world layout into regional chunks, cook/verify each, and atomically publish NAME.regions.json."""
    validate_key(name, "--name")
    size, origin = validate_grid(cell_size, grid_origin)
    region_span = _validate_positive_int(region_cells, "--region-cells")
    chunk_cap = _validate_positive_int(max_models, "--max-models")
    if planning_budget is not None and not 0 < planning_budget < 2**64:
        raise WorldBuildError(f"--planning-budget must be a positive integer; got {planning_budget}")
    if import_workers is not None and not (1 <= import_workers <= 64):
        raise WorldBuildError(f"--import-workers must be 1..64; got {import_workers}")

    layout_path = layout_path.resolve()
    output_dir = output_dir.resolve()
    work_dir = work_dir.resolve()
    compiler = compiler.resolve()

    if output_dir.exists() and not output_dir.is_dir():
        raise WorldBuildError(f"--output-dir is not a directory: {output_dir}")
    if work_dir.exists() and not work_dir.is_dir():
        raise WorldBuildError(f"--work-dir is not a directory: {work_dir}")
    if output_dir == work_dir or work_dir.is_relative_to(output_dir) or output_dir.is_relative_to(work_dir):
        raise WorldBuildError("--output-dir and --work-dir must be distinct non-nested directories")

    layout = build_world.load_layout(layout_path, require_sources=True)
    plans = plan_regions(
        layout,
        name=name,
        cell_size=size,
        grid_origin=origin,
        persistent_keys=persistent_keys,
        region_cells=region_span,
        max_models=chunk_cap,
    )

    index_path = output_dir / f"{name}.regions.json"
    inputs = {layout_path, compiler, *(model.resolved_source for model in layout.models)}
    # Check every destination against every source before running the first job.
    destinations = {index_path.resolve()}
    for plan in plans:
        manifest = work_dir / f"{plan.chunk_id}.build.json"
        destinations.update((manifest.resolve(), build_world.report_path_for_manifest(manifest).resolve(),
                             (output_dir / f"{plan.chunk_id}.zenscene").resolve()))
    if inputs & destinations or len(destinations) != 1 + 3 * len(plans):
        raise WorldBuildError("A regional build destination aliases another input or output")

    output_dir.mkdir(parents=True, exist_ok=True)
    work_dir.mkdir(parents=True, exist_ok=True)

    chunks_entries: list[dict[str, Any]] = []
    models_map: dict[str, dict[str, Any]] = {}
    merged_models: list[dict[str, Any]] = []
    merged_instances: list[dict[str, Any]] = []

    chunks_published = 0
    chunks_reused = 0
    snapshots_created = 0
    snapshots_reused = 0
    models_built = 0
    models_reused = 0

    for plan in plans:
        manifest_path = work_dir / f"{plan.chunk_id}.build.json"
        chunk_result = build_world.build_world_layout(
            layout=plan.layout,
            manifest_path=manifest_path,
            name=plan.chunk_id,
            output_dir=output_dir,
            compiler=compiler,
            planning_budget=planning_budget,
            import_workers=import_workers,
            extra_input_paths=(layout_path, index_path),
        )
        assert chunk_result.assembly_path is not None
        assert chunk_result.assembly_identity is not None
        assert chunk_result.assembly_info is not None

        if chunk_result.published:
            chunks_published += 1
        else:
            chunks_reused += 1

        for job in chunk_result.jobs:
            if job["disposition"] == "built":
                models_built += 1
            elif job["disposition"] == "reused":
                models_reused += 1
            else:
                raise WorldBuildError(f"Unexpected job disposition for {job['key']!r}: {job['disposition']!r}")

        snapshot_name, sha256_hex, created = publish_immutable_snapshot(
            chunk_result.assembly_path,
            chunk_id=plan.chunk_id,
            output_dir=output_dir,
        )
        if created:
            snapshots_created += 1
        else:
            snapshots_reused += 1

        snapshot_path = output_dir / snapshot_name
        validate_published_snapshot(compiler, snapshot_path, chunk_result)

        ownership = {
            "bucket": plan.bucket,
            "region": list(plan.region) if plan.region is not None else None,
        }
        for job in chunk_result.jobs:
            model_key = job["key"]
            if model_key in models_map:
                raise WorldBuildError(f"Duplicate cooked model across chunks: {model_key!r}")
            models_map[model_key] = {
                "package": job["package"],
                "revision": job["revision"],
                "chunk": plan.chunk_id,
                "ownership": ownership,
            }

        merged_models.extend(chunk_result.assembly_info["models"])
        merged_instances.extend(chunk_result.assembly_info["instances"])

        chunks_entries.append(
            {
                "id": plan.chunk_id,
                "bucket": plan.bucket,
                "region": list(plan.region) if plan.region is not None else None,
                "chunk_index": plan.chunk_index,
                "assembly": {
                    "path": snapshot_name,
                    "sha256": sha256_hex,
                    "identity": chunk_result.assembly_identity,
                },
                "models": [model.key for model in plan.layout.models],
                "placements": [inst.key for inst in plan.layout.instances],
            }
        )

    ordered_models_map = {key: models_map[key] for key in sorted(models_map.keys())}
    spatial = world_cells.index_spatial_coverage(
        assembly_info={
            "models": merged_models,
            "instances": merged_instances,
        },
        cell_size=size,
        grid_origin=origin,
        persistent_keys=persistent_keys,
    )

    _verify_index_consistency(
        layout=layout,
        chunks=chunks_entries,
        models_map=ordered_models_map,
        spatial=spatial,
        output_dir=output_dir,
    )

    index_payload: dict[str, Any] = {
        "schema": SCHEMA_VERSION,
        "kind": INDEX_KIND,
        "status": INDEX_STATUS,
        "published_world": False,
        "name": name,
        "grid": {
            "cell_size": spatial["grid"]["cell_size"],
            "origin": spatial["grid"]["origin"],
            "group_span": spatial["grid"]["group_span"],
            "region_cells": region_span,
            "max_models": chunk_cap,
        },
        "overall_bounds": spatial["overall_bounds"],
        "chunks": chunks_entries,
        "models": ordered_models_map,
        "persistent": spatial["persistent"],
        "cells": spatial["cells"],
        "groups": spatial["groups"],
    }
    # Final publication barrier. A later chunk can fail or referenced files can
    # change while other chunks are cooking. Leave the last usable index in place.
    for chunk in chunks_entries:
        snapshot = output_dir / chunk["assembly"]["path"]
        if hashlib.sha256(snapshot.read_bytes()).hexdigest() != chunk["assembly"]["sha256"]:
            raise WorldBuildError(f"Snapshot changed before publication: {snapshot}")
        verified = build_world.run_zenassetc(compiler, ["validate", str(snapshot)])
        if (verified.get("valid") is not True or verified.get("models") != len(chunk["models"])
                or verified.get("instances") != len(chunk["placements"])):
            raise WorldBuildError(f"Failed to validate {snapshot} before publication")
    build_world.write_json_atomic(index_path, index_payload, compact=True)

    return {
        "name": name,
        "index": str(index_path),
        "chunks": len(chunks_entries),
        "chunks_published": chunks_published,
        "chunks_reused": chunks_reused,
        "snapshots_created": snapshots_created,
        "snapshots_reused": snapshots_reused,
        "models": len(ordered_models_map),
        "models_built": models_built,
        "models_reused": models_reused,
        "instances": len(layout.instances),
        "cells": len(spatial["cells"]),
        "groups": len(spatial["groups"]),
        "persistent": len(spatial["persistent"]["placements"]),
    }


def parse_args(argv: Sequence[str] | None = None) -> argparse.Namespace:
    parser = argparse.ArgumentParser(
        description="Partition a world layout into regional chunks, cook verified immutable snapshots, and publish NAME.regions.json."
    )
    parser.add_argument("--layout", required=True, type=Path, help="Authoritative world layout JSON path.")
    parser.add_argument("--name", required=True, help="World name (produces NAME.regions.json).")
    parser.add_argument("--output-dir", required=True, type=Path, help="Dedicated cooked output directory.")
    parser.add_argument("--work-dir", required=True, type=Path, help="Workspace directory for mutable manifests and reports.")
    parser.add_argument("--compiler", required=True, type=Path, help="Path to zenassetc executable.")
    parser.add_argument(
        "--cell-size",
        required=True,
        type=float,
        metavar="METERS",
        help="Positive finite grid cell size in meters.",
    )
    parser.add_argument(
        "--grid-origin",
        type=float,
        nargs=2,
        default=(0.0, 0.0),
        metavar=("X", "Z"),
        help="Optional world XZ grid origin in meters (defaults to 0 0).",
    )
    parser.add_argument(
        "--persistent",
        action="append",
        default=[],
        metavar="KEY",
        help="Repeatable placement key to keep in the persistent collection.",
    )
    parser.add_argument(
        "--region-cells",
        type=int,
        default=2,
        help="Number of cells per region edge (NxN regions, defaults to 2).",
    )
    parser.add_argument(
        "--max-models",
        type=int,
        default=10,
        help="Maximum number of models per cooked chunk (defaults to 10).",
    )
    parser.add_argument(
        "--planning-budget",
        type=int,
        default=None,
        help="Optional zenassetc planning budget in bytes (omit for compiler default).",
    )
    parser.add_argument(
        "--import-workers",
        type=int,
        default=None,
        help="Optional zenassetc import worker count (1..64).",
    )
    return parser.parse_args(argv)


def main(argv: Sequence[str] | None = None) -> int:
    args = parse_args(argv)
    try:
        summary = build_regions(
            layout_path=args.layout,
            name=args.name,
            output_dir=args.output_dir,
            work_dir=args.work_dir,
            compiler=args.compiler,
            cell_size=args.cell_size,
            grid_origin=args.grid_origin,
            persistent_keys=args.persistent,
            region_cells=args.region_cells,
            max_models=args.max_models,
            planning_budget=args.planning_budget,
            import_workers=args.import_workers,
        )
    except (WorldBuildError, OSError, ValueError, KeyError) as exc:
        print(f"Regional world build failed. {exc}", file=sys.stderr)
        return 1

    print(
        f"Built regional world {summary['name']}: "
        f"chunks={summary['chunks']} (published={summary['chunks_published']}, reused={summary['chunks_reused']}), "
        f"snapshots(created={summary['snapshots_created']}, reused={summary['snapshots_reused']}), "
        f"models={summary['models']} (built={summary['models_built']}, reused={summary['models_reused']}), "
        f"instances={summary['instances']}, cells={summary['cells']}, groups={summary['groups']}, "
        f"persistent={summary['persistent']}, index={summary['index']}"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
