"""Checks shared by layout preparation and cooked assembly indexing."""
from __future__ import annotations

import math
import re
import struct
from typing import Any, Mapping, Sequence

KEY_PATTERN = re.compile(r"^[A-Za-z0-9_-]{1,128}$")
HEX64_PATTERN = re.compile(r"^[0-9a-f]{16}$")
FLOAT32_MAX = 3.4028234663852886e38


class WorldBuildError(ValueError):
    """Actionable error raised when preparing a world layout or inspecting cooked content."""


def finite_number(value: Any, label: str) -> float:
    if isinstance(value, bool) or not isinstance(value, (int, float)):
        raise WorldBuildError(f"{label} must be a finite number; got {value!r}")
    try:
        numeric = float(value)
    except OverflowError as exc:
        raise WorldBuildError(f"{label} exceeds the numeric range") from exc
    if not math.isfinite(numeric):
        raise WorldBuildError(f"{label} must be finite; got {value!r}")
    return numeric


def validate_key(value: Any, label: str) -> str:
    if not isinstance(value, str) or not KEY_PATTERN.fullmatch(value):
        raise WorldBuildError(
            f"{label} must be 1..128 ASCII letters, digits, underscores, or dashes; got {value!r}"
        )
    return value


def validate_identity(value: Any, label: str) -> dict[str, Any]:
    if not isinstance(value, Mapping):
        raise WorldBuildError(f"{label} must be an object")
    file_bytes = value.get("file_bytes")
    header_hash = value.get("header_hash")
    if isinstance(file_bytes, bool) or not isinstance(file_bytes, int) or file_bytes < 0:
        raise WorldBuildError(f"{label}.file_bytes must be a non-negative integer")
    if not isinstance(header_hash, str) or not HEX64_PATTERN.fullmatch(header_hash):
        raise WorldBuildError(f"{label}.header_hash must be a 16-char lowercase hex string")
    return {"file_bytes": file_bytes, "header_hash": header_hash}


def validate_transform(value: Any, label: str) -> tuple[float, ...]:
    if not isinstance(value, (list, tuple)) or len(value) != 16:
        raise WorldBuildError(f"{label} must be a 16-element column-major transform")
    floats: list[float] = []
    for idx, item in enumerate(value):
        num = finite_number(item, f"{label}[{idx}]")
        if not -FLOAT32_MAX <= num <= FLOAT32_MAX:
            raise WorldBuildError(f"{label}[{idx}] must fit a 32-bit float; got {item!r}")
        floats.append(num)
    if floats[3] != 0.0 or floats[7] != 0.0 or floats[11] != 0.0 or floats[15] != 1.0:
        raise WorldBuildError(f"{label} must be an affine transform")
    return tuple(floats)


def round_transform_f32(transform: Sequence[float]) -> tuple[float, ...]:
    """Round a validated 16-element transform to binary32 as stored in cooked assemblies."""
    return struct.unpack("<16f", struct.pack("<16f", *transform))


def validate_grid(cell_size: float, grid_origin: Sequence[float]) -> tuple[float, tuple[float, float]]:
    size = finite_number(cell_size, "cell_size")
    if size <= 0.0:
        raise WorldBuildError(f"cell_size must be positive; got {cell_size!r}")

    if not isinstance(grid_origin, (list, tuple)) or len(grid_origin) != 2:
        raise WorldBuildError("grid_origin must be a 2-element sequence (origin_x, origin_z)")
    origin = (
        finite_number(grid_origin[0], "grid_origin[0]"),
        finite_number(grid_origin[1], "grid_origin[1]"),
    )

    return size, origin
