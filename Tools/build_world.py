#!/usr/bin/env python3
"""Prepare authoritative v2 assembly manifests and run stock zenassetc builds."""

from __future__ import annotations

import argparse
from dataclasses import dataclass
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
from typing import Any, Sequence

import world_cells
from world_schema import (
    WorldBuildError,
    round_transform_f32,
    validate_grid,
    validate_identity,
    validate_key,
    validate_transform,
)

IMAGE_RESOURCE_TYPE = 13
VALID_DISPOSITIONS = frozenset({"built", "reused"})


@dataclass(frozen=True)
class ModelEntry:
    key: str
    resolved_source: Path


@dataclass(frozen=True)
class InstanceEntry:
    key: str
    model: str
    transform: tuple[float, ...]
    submit_lights: bool


@dataclass(frozen=True)
class WorldLayout:
    models: tuple[ModelEntry, ...]
    instances: tuple[InstanceEntry, ...]


@dataclass(frozen=True)
class AssemblyBuildResult:
    summary: dict[str, Any]
    manifest_path: Path
    report_path: Path | None
    assembly_path: Path | None
    assembly_identity: dict[str, Any] | None
    assembly_info: dict[str, Any] | None
    jobs: tuple[dict[str, Any], ...]
    published: bool


def _reject_duplicate_keys(pairs: list[tuple[str, Any]]) -> dict[str, Any]:
    result: dict[str, Any] = {}
    for key, value in pairs:
        if key in result:
            raise WorldBuildError(f"Duplicate JSON field: {key!r}")
        result[key] = value
    return result


def parse_json_strict(text: str, label: str) -> Any:
    try:
        return json.loads(text, object_pairs_hook=_reject_duplicate_keys)
    except WorldBuildError as exc:
        raise WorldBuildError(f"{label}: {exc}") from exc
    except json.JSONDecodeError as exc:
        raise WorldBuildError(f"{label}: invalid JSON at line {exc.lineno}, column {exc.colno}: {exc.msg}") from exc


def _is_unsafe_relative_string(raw_path: str) -> bool:
    if not raw_path or "\x00" in raw_path:
        return True
    if raw_path.startswith(("/", "\\")):
        return True
    if ":" in raw_path:
        return True
    return False


def resolve_safe_relative_path(base_dir: Path, raw_path: Any, label: str) -> Path:
    if not isinstance(raw_path, str) or _is_unsafe_relative_string(raw_path):
        raise WorldBuildError(f"{label} must be a safe relative path; got {raw_path!r}")
    normalized = raw_path.replace("\\", "/")
    parts = [part for part in normalized.split("/") if part not in ("", ".")]
    if not parts or any(part == ".." for part in parts):
        raise WorldBuildError(f"{label} must not escape its base directory; got {raw_path!r}")
    resolved_base = base_dir.resolve()
    candidate = (resolved_base / Path(*parts)).resolve()
    try:
        candidate.relative_to(resolved_base)
    except ValueError as exc:
        raise WorldBuildError(f"{label} escapes base directory {resolved_base}: {raw_path!r}") from exc
    if candidate == resolved_base:
        raise WorldBuildError(f"{label} must point to a file inside {resolved_base}: {raw_path!r}")
    return candidate


def _check_exact_fields(
    obj: Any,
    required: set[str],
    optional: set[str],
    label: str,
) -> dict[str, Any]:
    if not isinstance(obj, dict):
        raise WorldBuildError(f"{label} must be a JSON object")
    keys = set(obj.keys())
    unknown = sorted(keys - required - optional)
    if unknown:
        raise WorldBuildError(f"{label} contains unknown fields: {', '.join(unknown)}")
    missing = sorted(required - keys)
    if missing:
        raise WorldBuildError(f"{label} is missing required fields: {', '.join(missing)}")
    return obj


def load_layout(layout_path: Path, *, require_sources: bool = True) -> WorldLayout:
    if not layout_path.is_file():
        raise WorldBuildError(f"Layout file does not exist: {layout_path}")
    try:
        raw_text = layout_path.read_text(encoding="utf-8")
    except OSError as exc:
        raise WorldBuildError(f"Failed to read layout file {layout_path}: {exc}") from exc

    data = parse_json_strict(raw_text, f"Layout {layout_path}")
    root = _check_exact_fields(data, {"models", "instances"}, set(), "Layout")

    raw_models = root["models"]
    raw_instances = root["instances"]
    if not isinstance(raw_models, list) or not raw_models:
        raise WorldBuildError("Layout 'models' must be a non-empty list")
    if not isinstance(raw_instances, list) or not raw_instances:
        raise WorldBuildError("Layout instances must be a non-empty list")

    layout_dir = layout_path.parent
    models: list[ModelEntry] = []
    model_keys: set[str] = set()
    for idx, item in enumerate(raw_models):
        label = f"models[{idx}]"
        entry = _check_exact_fields(item, {"key", "source"}, set(), label)
        key = validate_key(entry["key"], f"{label}.key")
        if key in model_keys:
            raise WorldBuildError(f"Duplicate model key: {key!r}")
        resolved_source = resolve_safe_relative_path(layout_dir, entry["source"], f"{label}.source")
        if require_sources and not resolved_source.is_file():
            raise WorldBuildError(f"{label}.source does not exist: {resolved_source}")
        model_keys.add(key)
        models.append(ModelEntry(key=key, resolved_source=resolved_source))

    instances: list[InstanceEntry] = []
    instance_keys: set[str] = set()
    for idx, item in enumerate(raw_instances):
        label = f"instances[{idx}]"
        entry = _check_exact_fields(item, {"key", "model", "transform"}, {"submitLights"}, label)
        key = validate_key(entry["key"], f"{label}.key")
        if key in instance_keys:
            raise WorldBuildError(f"Duplicate instance key: {key!r}")
        model_ref = validate_key(entry["model"], f"{label}.model")
        if model_ref not in model_keys:
            raise WorldBuildError(f"{label}.model references unknown model key: {model_ref!r}")
        transform = validate_transform(entry["transform"], f"{label}.transform")
        submit_lights = entry.get("submitLights", True)
        if not isinstance(submit_lights, bool):
            raise WorldBuildError(f"{label}.submitLights must be a boolean; got {submit_lights!r}")
        instance_keys.add(key)
        instances.append(
            InstanceEntry(
                key=key,
                model=model_ref,
                transform=transform,
                submit_lights=submit_lights,
            )
        )

    return WorldLayout(models=tuple(models), instances=tuple(instances))


def _relative_posix(target: Path, start: Path) -> str:
    return Path(os.path.relpath(target, start)).as_posix()


def build_manifest_dict(
    layout: WorldLayout,
    *,
    name: str,
    manifest_path: Path,
    output_dir: Path,
) -> dict[str, Any]:
    validate_key(name, "--name")
    manifest_dir = manifest_path.parent
    jobs = [
        {
            "key": model.key,
            "source": _relative_posix(model.resolved_source, manifest_dir),
            "profile": "desktop",
            "processing": {
                "geometry": {
                    "optimizeVertexFetch": True,
                    "positionQuantizationBits": 0,
                },
                "textures": {
                    "generateMipmaps": True,
                    "compressBC7": False,
                },
            },
            "compression": {
                "transport": "zstd",
                "zstandardLevel": 3,
                "meshoptimizer": True,
            },
        }
        for model in layout.models
    ]
    instances = [
        {
            "key": inst.key,
            "model": inst.model,
            "transform": list(inst.transform),
            "submitLights": inst.submit_lights,
        }
        for inst in layout.instances
    ]
    return {
        "version": 2,
        "name": name,
        "outputDirectory": _relative_posix(output_dir, manifest_dir),
        "assembly": f"{name}.zenscene",
        "jobs": jobs,
        "instances": instances,
    }


def report_path_for_manifest(manifest_path: Path) -> Path:
    if manifest_path.name.endswith(".json"):
        return manifest_path.with_name(f"{manifest_path.name[:-5]}.report.json")
    return manifest_path.with_name(f"{manifest_path.name}.report.json")


def write_json_atomic(path: Path, payload: dict[str, Any], *, compact: bool = False) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    fd, temporary = tempfile.mkstemp(dir=path.parent, prefix=f".{path.name}.")
    try:
        with os.fdopen(fd, "w", encoding="utf-8", newline="\n") as handle:
            if compact:
                json.dump(payload, handle, separators=(",", ":"), allow_nan=False)
            else:
                json.dump(payload, handle, indent=2, allow_nan=False)
            handle.write("\n")
            handle.flush()
            os.fsync(handle.fileno())
        os.replace(temporary, path)
    finally:
        Path(temporary).unlink(missing_ok=True)


def run_zenassetc(compiler: Path, args: Sequence[str]) -> dict[str, Any]:
    cmd = [str(compiler), *args]
    try:
        completed = subprocess.run(cmd, capture_output=True, encoding="utf-8", check=False)
    except OSError as exc:
        raise WorldBuildError(f"Failed to execute zenassetc ({cmd[0]}): {exc}") from exc

    if completed.returncode != 0:
        detail = (completed.stderr or completed.stdout or "").strip()
        raise WorldBuildError(
            f"zenassetc {' '.join(args)} failed with exit code {completed.returncode}"
            + (f": {detail}" if detail else "")
        )
    parsed = parse_json_strict(completed.stdout, f"zenassetc {' '.join(args)} stdout")
    if not isinstance(parsed, dict):
        raise WorldBuildError(f"zenassetc {' '.join(args)} did not return a JSON object")
    return parsed


def verify_build_output(
    build_json: dict[str, Any],
    *,
    expected_job_count: int,
    assembly_only: bool,
) -> dict[str, Any]:
    if build_json.get("status") != 0:
        raise WorldBuildError(f"zenassetc build reported nonzero status: {build_json.get('status')!r}")
    assembly = build_json.get("assembly")
    if not isinstance(assembly, str) or not assembly:
        raise WorldBuildError("zenassetc build output missing 'assembly' path")
    published = build_json.get("published")
    if not isinstance(published, bool):
        raise WorldBuildError("zenassetc build output missing boolean 'published'")
    freshness = build_json.get("source_freshness_checked")
    if not isinstance(freshness, bool):
        raise WorldBuildError("zenassetc build output missing boolean 'source_freshness_checked'")
    if assembly_only and freshness:
        raise WorldBuildError("zenassetc build --assembly-only unexpectedly reported source_freshness_checked=true")
    if not assembly_only and not freshness:
        raise WorldBuildError("zenassetc build reported source_freshness_checked=false without --assembly-only")

    jobs = build_json.get("jobs")
    if not isinstance(jobs, list) or len(jobs) != expected_job_count:
        raise WorldBuildError(
            f"zenassetc build returned {len(jobs) if isinstance(jobs, list) else 'invalid'} jobs; "
            f"expected {expected_job_count}"
        )
    for idx, job in enumerate(jobs):
        if not isinstance(job, dict):
            raise WorldBuildError(f"zenassetc build jobs[{idx}] is not an object")
        if job.get("status") != 0:
            raise WorldBuildError(f"zenassetc build jobs[{idx}] failed: {job.get('message', job.get('status'))}")
        if job.get("disposition") not in VALID_DISPOSITIONS:
            raise WorldBuildError(f"zenassetc build jobs[{idx}] has invalid disposition: {job.get('disposition')!r}")
        if not isinstance(job.get("published"), bool):
            raise WorldBuildError(f"zenassetc build jobs[{idx}] missing boolean 'published'")
        if not isinstance(job.get("cache_key"), str):
            raise WorldBuildError(f"zenassetc build jobs[{idx}] missing string 'cache_key'")
        if not isinstance(job.get("output"), str) or not job["output"]:
            raise WorldBuildError(f"zenassetc build jobs[{idx}] missing string 'output'")
    return build_json


def collect_duplicate_image_candidates(
    model_inspections: Sequence[tuple[str, str, dict[str, Any]]],
) -> list[dict[str, Any]]:
    buckets: dict[tuple, list[dict[str, Any]]] = {}
    fields = ("checksum", "codec", "encoding", "stored_bytes", "decoded_bytes")
    for key, path, inspection in model_inspections:
        for resource in inspection["resources"]:
            if resource["type"] == IMAGE_RESOURCE_TYPE:
                signature = tuple(resource[field] for field in fields)
                buckets.setdefault(signature, []).append(
                    {"model": key, "package": path, "resource_id": resource["id"]}
                )

    candidates: list[dict[str, Any]] = []
    for sig in sorted(buckets.keys()):
        occurrences = buckets[sig]
        distinct_models = {occ["model"] for occ in occurrences}
        if len(distinct_models) > 1:
            checksum, codec, encoding, stored_bytes, decoded_bytes = sig
            candidates.append(
                {
                    "type": IMAGE_RESOURCE_TYPE,
                    "checksum": checksum,
                    "codec": codec,
                    "encoding": encoding,
                    "stored_bytes": stored_bytes,
                    "decoded_bytes": decoded_bytes,
                    "occurrences": sorted(occurrences, key=lambda item: (item["model"], item["resource_id"])),
                }
            )
    return candidates


def verify_placements(layout: WorldLayout, assembly: dict[str, Any]) -> None:
    instances = assembly.get("instances", [])
    if len(instances) != len(layout.instances):
        raise WorldBuildError("Cooked placement count differs from layout")
    for authored, cooked in zip(layout.instances, instances):
        # The native assembly stores the numeric transform as binary32.
        expected = round_transform_f32(authored.transform)
        if (cooked.get("key") != authored.key or cooked.get("model") != authored.model
                or cooked.get("submit_lights") is not authored.submit_lights
                or cooked.get("transform") != list(expected)):
            raise WorldBuildError(f"Cooked placement differs from layout for {authored.key}")


def build_world_layout(
    *,
    layout: WorldLayout,
    manifest_path: Path,
    name: str,
    output_dir: Path,
    compiler: Path | None,
    planning_budget: int | None = None,
    import_workers: int | None = None,
    assembly_only: bool = False,
    manifest_only: bool = False,
    cell_size: float | None = None,
    grid_origin: Sequence[float] = (0.0, 0.0),
    persistent_keys: Sequence[str] = (),
    extra_input_paths: Sequence[Path] = (),
) -> AssemblyBuildResult:
    validate_key(name, "--name")
    if not layout.models:
        raise WorldBuildError("Layout 'models' must be a non-empty list")
    if not layout.instances:
        raise WorldBuildError("Layout instances must be a non-empty list")
    if planning_budget is not None and not 0 < planning_budget < 2**64:
        raise WorldBuildError(f"--planning-budget must be a positive integer; got {planning_budget}")
    if import_workers is not None and not (1 <= import_workers <= 64):
        raise WorldBuildError(f"--import-workers must be 1..64; got {import_workers}")
    if cell_size is not None:
        cell_size, grid_origin = validate_grid(cell_size, grid_origin)
    elif persistent_keys or tuple(grid_origin) != (0.0, 0.0):
        raise WorldBuildError("--persistent and --grid-origin require --cell-size")
    if not manifest_only and compiler is None:
        raise WorldBuildError("--compiler is required unless --manifest-only is set")

    if assembly_only and manifest_only:
        raise WorldBuildError("Choose either --assembly-only or --manifest-only")
    manifest_path, output_dir = manifest_path.resolve(), output_dir.resolve()
    known_instances = {inst.key for inst in layout.instances}
    for key in persistent_keys:
        validate_key(key, "--persistent")
        if key not in known_instances:
            raise WorldBuildError(f"Unknown --persistent placement key: {key!r}")
    report_path = report_path_for_manifest(manifest_path)
    assembly_path = output_dir / f"{name}.zenscene"
    cells_path = output_dir / f"{name}.cells.json"
    inputs = {*(p.resolve() for p in extra_input_paths), *(m.resolved_source for m in layout.models)}
    if compiler is not None:
        inputs.add(compiler.resolve())
    outputs = {manifest_path, report_path.resolve(), assembly_path.resolve()}
    expected_outputs = 3
    if cell_size is not None:
        outputs.add(cells_path.resolve())
        expected_outputs = 4
    if inputs & outputs or len(outputs) != expected_outputs:
        raise WorldBuildError("Layout, source, compiler, assembly, manifest, report and cells paths must be distinct")
    if manifest_path.suffix.lower() != ".json":
        raise WorldBuildError("Use a .json path for --manifest")

    manifest = build_manifest_dict(
        layout,
        name=name,
        manifest_path=manifest_path,
        output_dir=output_dir,
    )
    write_json_atomic(manifest_path, manifest)

    if manifest_only:
        summary = {
            "mode": "manifest_only",
            "name": name,
            "manifest": str(manifest_path),
            "models": len(layout.models),
            "instances": len(layout.instances),
            "assembly_only": assembly_only,
        }
        return AssemblyBuildResult(
            summary=summary,
            manifest_path=manifest_path,
            report_path=None,
            assembly_path=None,
            assembly_identity=None,
            assembly_info=None,
            jobs=(),
            published=False,
        )

    assert compiler is not None
    build_args = ["build", str(manifest_path), "--output-dir", str(output_dir)]
    if planning_budget is not None:
        build_args.extend(["--planning-budget", str(planning_budget)])
    if import_workers is not None:
        build_args.extend(["--import-workers", str(import_workers)])
    if assembly_only:
        build_args.extend(["--assembly-only", "on"])

    build_json = verify_build_output(
        run_zenassetc(compiler, build_args),
        expected_job_count=len(layout.models),
        assembly_only=assembly_only,
    )

    if Path(build_json["assembly"]).resolve() != assembly_path.resolve():
        raise WorldBuildError("Compiler returned an unexpected assembly path")
    validate_json = run_zenassetc(compiler, ["validate", str(assembly_path)])
    if (validate_json.get("valid") is not True or validate_json.get("models") != len(layout.models)
            or validate_json.get("instances") != len(layout.instances)):
        raise WorldBuildError(f"zenassetc validate did not confirm valid assembly: {validate_json!r}")

    assembly_inspect = run_zenassetc(
        compiler,
        ["inspect", str(assembly_path), "--build-info", "on"],
    )
    if assembly_inspect.get("kind") != "assembly":
        raise WorldBuildError(f"Expected assembly package at {assembly_path}, got kind={assembly_inspect.get('kind')!r}")
    assembly_identity = validate_identity(assembly_inspect.get("identity"), "assembly.identity")
    assembly_info = assembly_inspect.get("assembly")
    if not isinstance(assembly_info, dict) or not isinstance(assembly_info.get("models"), list):
        raise WorldBuildError("Assembly inspect output missing 'assembly.models'")

    verify_placements(layout, assembly_info)
    assembly_models_by_key: dict[str, dict[str, Any]] = {}
    for entry in assembly_info["models"]:
        if not isinstance(entry, dict) or not isinstance(entry.get("key"), str):
            raise WorldBuildError("Assembly inspect model entry is malformed")
        if entry["key"] in assembly_models_by_key:
            raise WorldBuildError(f"Duplicate cooked model {entry['key']}")
        assembly_models_by_key[entry["key"]] = entry

    expected_keys = [model.key for model in layout.models]
    if set(assembly_models_by_key.keys()) != set(expected_keys):
        raise WorldBuildError(
            f"Assembly model keys {sorted(assembly_models_by_key.keys())} do not match layout keys {sorted(expected_keys)}"
        )

    jobs_report: list[dict[str, Any]] = []
    model_inspections: list[tuple[str, str, dict[str, Any]]] = []
    for idx, model in enumerate(layout.models):
        job_result = build_json["jobs"][idx]
        asm_model = assembly_models_by_key[model.key]
        rel_pkg_path = asm_model.get("path")
        resolved_pkg = resolve_safe_relative_path(assembly_path.parent, rel_pkg_path, f"assembly.models[{model.key}].path")
        if resolved_pkg != Path(job_result["output"]).resolve():
            raise WorldBuildError(f"Job output does not match the assembly for {model.key}")
        expected_identity = validate_identity(asm_model.get("identity"), f"assembly.models[{model.key}].identity")

        model_inspect = run_zenassetc(compiler, ["inspect", str(resolved_pkg), "--build-info", "on"])
        if model_inspect.get("kind") != "scene":
            raise WorldBuildError(
                f"Expected scene package for model {model.key!r} at {resolved_pkg}, got kind={model_inspect.get('kind')!r}"
            )
        actual_identity = validate_identity(model_inspect.get("identity"), f"model[{model.key}].identity")
        if actual_identity != expected_identity:
            raise WorldBuildError(
                f"Identity mismatch for model {model.key!r}: assembly references {expected_identity}, "
                f"package has {actual_identity}"
            )

        build_meta = model_inspect.get("build")
        if not isinstance(build_meta, dict):
            raise WorldBuildError(f"Model inspect output for {model.key!r} missing 'build' metadata")
        cache_key = build_meta.get("cache_key")
        if not cache_key or cache_key != job_result["cache_key"]:
            raise WorldBuildError(f"Job revision does not match package for {model.key}")
        # The importer dependency list lacks the root source and may contain zero
        # hashes. The compiler hashes all inputs before computing the cache key.
        dependencies = build_meta.get("inputs")
        if not isinstance(dependencies, list) or not dependencies:
            raise WorldBuildError(f"Missing build inputs for {model.key}")
        if not assembly_only and Path(dependencies[0]["path"]).resolve() != model.resolved_source:
            raise WorldBuildError(f"Wrong source recorded for {model.key}")

        rel_pkg_posix = str(rel_pkg_path).replace("\\", "/")
        model_inspections.append((model.key, rel_pkg_posix, model_inspect))
        jobs_report.append(
            {
                "key": model.key,
                "status": job_result["status"],
                "disposition": job_result["disposition"],
                "published": job_result["published"],
                "package": rel_pkg_posix,
                "revision": {
                    "cache_key": cache_key,
                    "identity": actual_identity,
                },
                "dependencies": dependencies,
            }
        )

    cells_index: dict[str, Any] | None = None
    if cell_size is not None:
        cells_index = world_cells.build_world_cells(
            assembly_info=assembly_info,
            assembly_path=f"{name}.zenscene",
            assembly_identity=assembly_identity,
            cell_size=cell_size,
            grid_origin=grid_origin,
            persistent_keys=persistent_keys,
        )
        write_json_atomic(cells_path, cells_index, compact=True)

    duplicate_images = collect_duplicate_image_candidates(model_inspections)
    report: dict[str, Any] = {
        "schema": 1,
        "name": name,
        "assembly_only": assembly_only,
        "source_freshness_checked": build_json["source_freshness_checked"],
        "assembly": {
            "path": f"{name}.zenscene",
            "published": build_json["published"],
            "identity": assembly_identity,
            "validation": validate_json,
        },
        "jobs": jobs_report,
        "duplicate_image_candidates": duplicate_images,
    }
    if cells_index is not None:
        report["cells_index"] = {
            "path": f"{name}.cells.json",
            "cells": len(cells_index["cells"]),
            "groups": len(cells_index["groups"]),
            "persistent": len(cells_index["persistent"]["placements"]),
        }
    write_json_atomic(report_path, report)
    summary: dict[str, Any] = {
        "mode": "build",
        "name": name,
        "manifest": str(manifest_path),
        "report": str(report_path),
        "assembly": str(assembly_path),
        "published": build_json["published"],
        "assembly_only": assembly_only,
        "source_freshness_checked": build_json["source_freshness_checked"],
        "models": len(layout.models),
        "instances": len(layout.instances),
        "duplicate_image_candidates": len(duplicate_images),
    }
    if cells_index is not None:
        summary["cells_index"] = str(cells_path)
        summary["cells"] = len(cells_index["cells"])
        summary["groups"] = len(cells_index["groups"])
        summary["persistent"] = len(cells_index["persistent"]["placements"])
    return AssemblyBuildResult(
        summary=summary,
        manifest_path=manifest_path,
        report_path=report_path,
        assembly_path=assembly_path,
        assembly_identity=assembly_identity,
        assembly_info=assembly_info,
        jobs=tuple(jobs_report),
        published=build_json["published"],
    )


def build_world(
    *,
    layout_path: Path,
    manifest_path: Path,
    name: str,
    output_dir: Path,
    compiler: Path | None,
    planning_budget: int | None = None,
    import_workers: int | None = None,
    assembly_only: bool = False,
    manifest_only: bool = False,
    cell_size: float | None = None,
    grid_origin: Sequence[float] = (0.0, 0.0),
    persistent_keys: Sequence[str] = (),
) -> dict[str, Any]:
    layout_path = layout_path.resolve()
    layout = load_layout(layout_path, require_sources=not assembly_only)
    result = build_world_layout(
        layout=layout,
        manifest_path=manifest_path,
        name=name,
        output_dir=output_dir,
        compiler=compiler,
        planning_budget=planning_budget,
        import_workers=import_workers,
        assembly_only=assembly_only,
        manifest_only=manifest_only,
        cell_size=cell_size,
        grid_origin=grid_origin,
        persistent_keys=persistent_keys,
        extra_input_paths=(layout_path,),
    )
    return result.summary


def parse_args(argv: Sequence[str] | None = None) -> argparse.Namespace:
    parser = argparse.ArgumentParser(
        description="Generate a deterministic v2 zenassetc manifest and run/verify an assembly build."
    )
    parser.add_argument("--layout", required=True, type=Path, help="Authoritative world layout JSON path.")
    parser.add_argument("--manifest", required=True, type=Path, help="Output v2 .build.json manifest path.")
    parser.add_argument("--name", required=True, help="Assembly name (produces NAME.zenscene).")
    parser.add_argument("--output-dir", required=True, type=Path, help="Cooked output directory.")
    parser.add_argument("--compiler", type=Path, default=None, help="Path to zenassetc executable.")
    parser.add_argument("--planning-budget", type=int, default=None, help="Optional zenassetc planning budget in bytes.")
    parser.add_argument("--import-workers", type=int, default=None, help="Optional zenassetc import worker count (1..64).")
    parser.add_argument(
        "--assembly-only",
        action="store_true",
        help="Explicitly run zenassetc build --assembly-only on (skips source freshness checks).",
    )
    parser.add_argument(
        "--manifest-only",
        action="store_true",
        help="Generate and atomically write the v2 manifest without invoking zenassetc.",
    )
    parser.add_argument(
        "--cell-size",
        type=float,
        default=None,
        metavar="METERS",
        help="Optional positive finite grid cell size in meters to generate NAME.cells.json.",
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
    return parser.parse_args(argv)


def main(argv: Sequence[str] | None = None) -> int:
    args = parse_args(argv)
    try:
        summary = build_world(
            layout_path=args.layout,
            manifest_path=args.manifest,
            name=args.name,
            output_dir=args.output_dir,
            compiler=args.compiler,
            planning_budget=args.planning_budget,
            import_workers=args.import_workers,
            assembly_only=args.assembly_only,
            manifest_only=args.manifest_only,
            cell_size=args.cell_size,
            grid_origin=args.grid_origin,
            persistent_keys=args.persistent,
        )
    except (WorldBuildError, OSError, ValueError, KeyError) as exc:
        print(f"World build failed. {exc}", file=sys.stderr)
        return 1

    if summary["mode"] == "manifest_only":
        print(
            f"Wrote manifest {summary['manifest']} "
            f"(name={summary['name']}, models={summary['models']}, instances={summary['instances']})"
        )
    else:
        freshness_note = (
            "source_freshness_checked=false (--assembly-only)"
            if summary["assembly_only"]
            else "source_freshness_checked=true"
        )
        cells_note = (
            f", cells_index={summary['cells_index']} "
            f"(cells={summary['cells']}, groups={summary['groups']}, persistent={summary['persistent']})"
            if "cells_index" in summary
            else ""
        )
        print(
            f"Built {summary['name']}: published={str(summary['published']).lower()}, "
            f"models={summary['models']}, instances={summary['instances']}, "
            f"duplicate_image_candidates={summary['duplicate_image_candidates']}, "
            f"{freshness_note}, report={summary['report']}{cells_note}"
        )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
