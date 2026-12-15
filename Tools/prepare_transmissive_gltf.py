"""Author a separate glTF with thin transmission on one explicitly selected material."""

import argparse
import json
from pathlib import Path
from urllib.parse import urljoin


def prepare(source: Path, output: Path, name: str):
    if source.suffix.lower() != ".gltf" or output.suffix.lower() != ".gltf":
        raise ValueError("Both paths must be JSON .gltf files")

    scene = json.loads(source.read_text(encoding="utf-8-sig"))
    matches = [m for m in scene.get("materials", []) if m.get("name") == name]
    if len(matches) != 1:
        raise ValueError(f"Expected one material named {name!r}, found {len(matches)}")

    material = matches[0]
    extensions = material.setdefault("extensions", {})
    transmission = "KHR_materials_transmission"
    if transmission in extensions or "KHR_materials_volume" in extensions:
        raise ValueError(f"{name!r} already has authored transmission or volume")
    if material.get("pbrMetallicRoughness", {}).get("metallicFactor", 1.0) != 0:
        raise ValueError(f"{name!r} must be a nonmetallic pane")

    extensions[transmission] = {"transmissionFactor": 1.0}
    used = scene.setdefault("extensionsUsed", [])
    if transmission not in used:
        used.append(transmission)

    # The derivative can live outside the source directory. Keep data URIs intact.
    base = source.resolve().as_uri()
    for resource in scene.get("buffers", []) + scene.get("images", []):
        if "uri" in resource:
            resource["uri"] = urljoin(base, resource["uri"])

    output.parent.mkdir(parents=True, exist_ok=True)
    with output.open("x", encoding="utf-8", newline="\n") as stream:
        json.dump(scene, stream, indent=2)
        stream.write("\n")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path)
    parser.add_argument("output", type=Path, help="New .gltf file. Existing files are never replaced.")
    parser.add_argument("--material", required=True, help="Exact material name. Affects every use of this material.")
    args = parser.parse_args()
    try:
        prepare(args.source, args.output, args.material)
    except (OSError, ValueError) as error:
        parser.error(str(error))


if __name__ == "__main__":
    main()
