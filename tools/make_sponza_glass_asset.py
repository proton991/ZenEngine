"""Generate a reproducible New Sponza glass-lamp glTF derivative and cook it via zenassetc.

Uses the supplied original as the opaque lamp_glass_01 control and writes a derived glTF with explicit glTF
KHR_materials_transmission + KHR_materials_ior authored on lamp_glass_01, referencing the
original buffers and textures by relative/file URI, then cooks it into Cache/SceneAssets.
"""
from __future__ import annotations

import argparse
import json
import subprocess
from pathlib import Path
from urllib.parse import unquote

ROOT = Path(__file__).resolve().parent.parent
DEFAULT_SPONZA = ROOT.parent / 'main_sponza' / 'NewSponza_Main_glTF_003.gltf'
DEFAULT_DERIVED = ROOT / 'Cache' / 'SceneAssets' / 'NewSponza_Main_glTF_003' / 'NewSponza_GlassLamps.gltf'
DEFAULT_PACKAGE = ROOT / 'Cache' / 'SceneAssets' / 'NewSponza_Main_glTF_003' / 'glass-lamps.zenasset'
DEFAULT_ZENASSETC = ROOT / 'build' / 'x64-windows-msvc-release' / 'bin' / 'zenassetc.exe'


def _rewrite_uri(source_dir: Path, uri: str) -> str:
    if uri.startswith('data:') or uri.startswith('file:'):
        return uri
    return (source_dir / unquote(uri)).resolve().as_uri()


def build_sponza_glass_asset(
    source_gltf: Path = DEFAULT_SPONZA,
    derived_gltf: Path = DEFAULT_DERIVED,
    output_package: Path = DEFAULT_PACKAGE,
    zenassetc: Path = DEFAULT_ZENASSETC,
    cook: bool = True,
) -> tuple[Path, Path]:
    source_gltf = source_gltf.resolve()
    doc = json.loads(source_gltf.read_text(encoding='utf-8'))

    # Point buffers and external images at the unmodified source Sponza files.
    for buf in doc.get('buffers', []):
        if 'uri' in buf:
            buf['uri'] = _rewrite_uri(source_gltf.parent, buf['uri'])
    for img in doc.get('images', []):
        if 'uri' in img:
            img['uri'] = _rewrite_uri(source_gltf.parent, img['uri'])

    # Replace lamp_glass_01 with explicitly authored thin clear glass (ior=1.5, transmission=1.0).
    updated = 0
    for mat in doc.get('materials', []):
        if mat.get('name') == 'lamp_glass_01':
            mat['doubleSided'] = True
            mat['alphaMode'] = 'OPAQUE'
            pbr = mat.setdefault('pbrMetallicRoughness', {})
            pbr['baseColorFactor'] = [1.0, 1.0, 1.0, 1.0]
            pbr['metallicFactor'] = 0.0
            pbr['roughnessFactor'] = 0.08
            ext = mat.setdefault('extensions', {})
            ext['KHR_materials_transmission'] = {'transmissionFactor': 1.0}
            ext['KHR_materials_ior'] = {'ior': 1.5}
            updated += 1
    if updated == 0:
        raise ValueError(f'Material lamp_glass_01 not found in {source_gltf}')

    used = set(doc.get('extensionsUsed', []))
    used.update(('KHR_materials_transmission', 'KHR_materials_ior'))
    doc['extensionsUsed'] = sorted(used)

    derived_gltf.parent.mkdir(parents=True, exist_ok=True)
    derived_gltf.write_text(json.dumps(doc, indent=2) + '\n', encoding='utf-8')
    if cook:
        output_package.parent.mkdir(parents=True, exist_ok=True)
        subprocess.run(
            [str(zenassetc), 'cook', str(derived_gltf), '--output', str(output_package), '--profile', 'reference'],
            cwd=ROOT, check=True,
        )
    return derived_gltf, output_package


def write_stair_setups(gltf: Path, package: Path) -> None:
    templates = ROOT / 'Doc/HybridGI/MaterialAcceptance'
    for motion in ('turn', 'scroll'):
        setup = json.loads((templates / f'{motion}.template.json').read_text(encoding='utf-8'))
        setup['packagePath'] = str(package.resolve())
        setup['sourcePath'] = str(gltf.resolve())
        setup['configurationDirectory'] = str(ROOT / 'Data')
        setup['defaultEnvironment'] = str(ROOT / setup['defaultEnvironment'])
        setup['rendering']['environment']['texturePath'] = setup['defaultEnvironment']
        setup['rendering']['scenePath'] = setup['sourcePath']
        (package.parent / f'{motion}.zenrender').write_text(json.dumps(setup, indent=2) + '\n', encoding='utf-8')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--source', type=Path, default=DEFAULT_SPONZA)
    parser.add_argument('--derived-gltf', type=Path, default=DEFAULT_DERIVED)
    parser.add_argument('--output', type=Path, default=DEFAULT_PACKAGE)
    parser.add_argument('--no-cook', action='store_true')
    args = parser.parse_args()
    gltf, pkg = build_sponza_glass_asset(args.source, args.derived_gltf, args.output, cook=not args.no_cook)
    if not args.no_cook:
        write_stair_setups(gltf, pkg)
    print(f'Derived Sponza glass asset: {gltf} -> {pkg}')


if __name__ == '__main__':
    main()
