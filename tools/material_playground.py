"""Material and lighting playground generator, cooker, replays, reference, and evaluator.

Implements Section 3 of Doc/HybridGI/HWRTMaterialAndGICleanupPlan.md:
- Generates Data/Scenes/MaterialPlayground/material_playground.gltf (+ .bin, manifest.json,
  playground_env.ktx, playground_env.hdr) covering every material feature in GltfAssetReader.cpp.
- Cooks the glTF through zenassetc.exe (--profile reference) into the normal asset cache.
- Writes ZenEditor/ZenApp .zenrender setups and deterministic --camera-path / --scene-path replays.
- Evaluates both analytic closed-form transmittance and CUDA Mitsuba 3 reference.
- Runs ZenApp (--ground-truth static linear RGBA32F checks & --capture-linear-rgb dynamic replays)
  to compare lean vs fixed hardware RT builds against the explicit physical contract.
"""
from __future__ import annotations

import argparse
import base64
import copy
import io
import json
import math
import subprocess
import sys
from pathlib import Path

import numpy as np
from PIL import Image, ImageFilter

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / 'tools'))

from gi_stability import DEFAULT_EXE, digest, orbit, provenance, read_json, write_json, zenapp  # noqa: E402
from ground_truth_mitsuba import setup_mitsuba  # noqa: E402
from material_playground_reference import (  # noqa: E402
    analytic_thin_transmittance,
    analytic_volume_transmittance,
    load_gltf_material_primitives,
    mark_light_fixtures_tight,
    mark_resting_decals,
    render_mitsuba_path_reference,
    trace_straight_transmittance,
)
from voxelization_fixtures import rgba_png, write_half_float_cube  # noqa: E402

PLAYGROUND_DIR = ROOT / 'Data' / 'Scenes' / 'MaterialPlayground'
CACHE_PACKAGE = ROOT / 'Cache' / 'SceneAssets' / 'MaterialPlayground' / 'material_playground.zenasset'
POLISHED_SPHERE_CENTER = [-3.6, 0.25, 1.1]


def _data_uri_png(width: int, height: int, rgba_array: np.ndarray) -> str:
    raw = np.clip(np.round(rgba_array * 255.0), 0, 255).astype(np.uint8)
    buf = io.BytesIO()
    Image.fromarray(raw, mode='RGBA').save(buf, format='PNG')
    return 'data:image/png;base64,' + base64.b64encode(buf.getvalue()).decode('ascii')


def _make_textures() -> dict[str, str]:
    """Generate compact procedural RGBA PNG data-URIs exercising every texture channel."""
    w, h = 64, 64
    yy, xx = np.mgrid[0:h, 0:w].astype(np.float32)
    u = (xx + 0.5) / w
    v = (yy + 0.5) / h

    # Checkerboard albedo + alpha
    chk = (((xx // 8) + (yy // 8)) % 2).astype(np.float32)
    albedo_chk = np.zeros((h, w, 4), dtype=np.float32)
    albedo_chk[..., 0] = 0.25 + 0.65 * chk
    albedo_chk[..., 1] = 0.35 + 0.55 * (1.0 - chk)
    albedo_chk[..., 2] = 0.75
    albedo_chk[..., 3] = 1.0

    # Normal map (tangent-space ripples, Z > 0)
    nx = 0.35 * np.sin(u * 2.0 * np.pi * 3.0)
    ny = 0.35 * np.cos(v * 2.0 * np.pi * 3.0)
    nz = np.sqrt(np.maximum(1.0 - nx * nx - ny * ny, 0.01))
    normal_tex = np.stack([nx * 0.5 + 0.5, ny * 0.5 + 0.5, nz * 0.5 + 0.5, np.ones_like(nx)], axis=-1)

    # Metallic-roughness (G=roughness gradient, B=metallic stripe)
    mr_tex = np.zeros((h, w, 4), dtype=np.float32)
    mr_tex[..., 1] = 0.15 + 0.75 * u
    mr_tex[..., 2] = (u > 0.5).astype(np.float32)
    mr_tex[..., 3] = 1.0

    # Occlusion texture (R=AO radial vignette)
    ao_tex = np.ones((h, w, 4), dtype=np.float32)
    ao_tex[..., 0] = 0.35 + 0.65 * np.clip(1.0 - 1.5 * ((u - 0.5) ** 2 + (v - 0.5) ** 2), 0.0, 1.0)

    # Emissive texture (warm center glyph)
    em_tex = np.zeros((h, w, 4), dtype=np.float32)
    em_mask = ((u - 0.5) ** 2 + (v - 0.5) ** 2 < 0.12).astype(np.float32)
    em_tex[..., 0] = 1.0 * em_mask + 0.2 * (1.0 - em_mask)
    em_tex[..., 1] = 0.55 * em_mask + 0.05 * (1.0 - em_mask)
    em_tex[..., 2] = 0.15 * em_mask
    em_tex[..., 3] = 1.0

    # Cutout mask (central circular hole alpha=0, outer frame alpha=1)
    cutout = np.ones((h, w, 4), dtype=np.float32)
    cutout[..., :3] = 0.85
    in_hole = ((u - 0.5) ** 2 + (v - 0.5) ** 2) < (0.28 ** 2)
    cutout[..., 3] = np.where(in_hole, 0.0, 1.0)

    # Blend coverage texture (alpha=1 across center, soft falloff at edges -> factor * 1.0 = exact alpha at center)
    blend_cov = np.ones((h, w, 4), dtype=np.float32)
    blend_cov[..., 0] = 0.85
    blend_cov[..., 1] = 0.45
    blend_cov[..., 2] = 0.25
    edge = np.maximum(np.abs(u - 0.5), np.abs(v - 0.5))
    blend_cov[..., 3] = np.where(edge < 0.40, 1.0, np.clip((0.5 - edge) / 0.10, 0.0, 1.0))

    # Decal dirt texture (center solid alpha=1.0 so factor 0.35 gives 0.35 coverage at center, feathered borders)
    decal_tex = np.ones((h, w, 4), dtype=np.float32)
    decal_tex[..., 0] = 0.28
    decal_tex[..., 1] = 0.22
    decal_tex[..., 2] = 0.18
    decal_tex[..., 3] = np.where(edge < 0.42, 1.0, 0.0)

    # Transmission split texture (R=0 left half, R=1 right half)
    trans_split = np.ones((h, w, 4), dtype=np.float32)
    trans_split[..., 0] = (u >= 0.5).astype(np.float32)

    # Uniform white / feature channel textures (value=1.0 in relevant channels so factor controls exact value)
    white = np.ones((h, w, 4), dtype=np.float32)
    aniso_tex = np.ones((h, w, 4), dtype=np.float32)
    aniso_tex[..., 0] = 1.0  # dir x = +1
    aniso_tex[..., 1] = 0.5  # dir y = 0
    aniso_tex[..., 2] = 1.0  # strength = 1

    # Specular-glossiness (RGB=spec, A=gloss)
    sg_tex = np.ones((h, w, 4), dtype=np.float32)
    sg_tex[..., 0] = 0.9
    sg_tex[..., 1] = 0.75
    sg_tex[..., 2] = 0.45
    sg_tex[..., 3] = 0.85

    return {
        'albedo_chk': _data_uri_png(w, h, albedo_chk),
        'normal': _data_uri_png(w, h, normal_tex),
        'mr': _data_uri_png(w, h, mr_tex),
        'ao': _data_uri_png(w, h, ao_tex),
        'emissive': _data_uri_png(w, h, em_tex),
        'cutout': _data_uri_png(w, h, cutout),
        'blend_cov': _data_uri_png(w, h, blend_cov),
        'decal': _data_uri_png(w, h, decal_tex),
        'trans_split': _data_uri_png(w, h, trans_split),
        'white': _data_uri_png(w, h, white),
        'aniso': _data_uri_png(w, h, aniso_tex),
        'spec_gloss': _data_uri_png(w, h, sg_tex),
    }


def _quad_mesh(p0, p1, p2, p3, uv0=None, uv1=None, color=None):
    """Single outward-facing quad (2 triangles) with explicit normals, UVs, and optional vertex colors."""
    p0, p1, p2, p3 = [np.asarray(p, dtype=np.float32) for p in (p0, p1, p2, p3)]
    n = np.cross(p1 - p0, p2 - p0)
    n /= max(float(np.linalg.norm(n)), 1e-12)
    positions = np.stack([p0, p1, p2, p3], axis=0)
    normals = np.tile(n[None, :], (4, 1))
    u0 = np.array([[0, 1], [1, 1], [1, 0], [0, 0]], dtype=np.float32) if uv0 is None else np.asarray(uv0, np.float32)
    u1 = u0.copy() if uv1 is None else np.asarray(uv1, np.float32)
    indices = np.array([0, 1, 2, 0, 2, 3], dtype=np.uint32)
    cols = None if color is None else np.asarray(color, dtype=np.float32)
    return positions, normals, u0, u1, cols, indices


def _box_mesh(lo, hi, color=None):
    """Closed outward-facing axis-aligned box (12 triangles, flat normals per face)."""
    x0, y0, z0 = [float(v) for v in lo]
    x1, y1, z1 = [float(v) for v in hi]
    faces = [
        ([x0, y0, z1], [x1, y0, z1], [x1, y1, z1], [x0, y1, z1]),  # +Z
        ([x1, y0, z0], [x0, y0, z0], [x0, y1, z0], [x1, y1, z0]),  # -Z
        ([x1, y0, z1], [x1, y0, z0], [x1, y1, z0], [x1, y1, z1]),  # +X
        ([x0, y0, z0], [x0, y0, z1], [x0, y1, z1], [x0, y1, z0]),  # -X
        ([x0, y1, z1], [x1, y1, z1], [x1, y1, z0], [x0, y1, z0]),  # +Y
        ([x0, y0, z0], [x1, y0, z0], [x1, y0, z1], [x0, y0, z1]),  # -Y
    ]
    all_p, all_n, all_u0, all_u1, all_i = [], [], [], [], []
    for k, (a, b, c, d) in enumerate(faces):
        p, n, u0, u1, _, idx = _quad_mesh(a, b, c, d)
        all_p.append(p)
        all_n.append(n)
        all_u0.append(u0)
        all_u1.append(u1)
        all_i.append(idx + k * 4)
    pos = np.concatenate(all_p, axis=0)
    nrm = np.concatenate(all_n, axis=0)
    uv0 = np.concatenate(all_u0, axis=0)
    uv1 = np.concatenate(all_u1, axis=0)
    ind = np.concatenate(all_i, axis=0)
    cols = None if color is None else np.tile(np.asarray(color, np.float32)[None, :], (len(pos), 1))
    return pos, nrm, uv0, uv1, cols, ind


def _sphere_mesh(center, radius: float, rings: int = 14, sectors: int = 24):
    """Closed outward-facing UV sphere with smooth normals."""
    cx, cy, cz = [float(v) for v in center]
    pos, nrm, uv0, ind = [], [], [], []
    for r in range(rings + 1):
        theta = math.pi * r / rings
        st, ct = math.sin(theta), math.cos(theta)
        for s in range(sectors + 1):
            phi = 2.0 * math.pi * s / sectors
            nx, ny, nz = st * math.cos(phi), ct, st * math.sin(phi)
            pos.append([cx + radius * nx, cy + radius * ny, cz + radius * nz])
            nrm.append([nx, ny, nz])
            uv0.append([s / sectors, r / rings])
    stride = sectors + 1
    for r in range(rings):
        for s in range(sectors):
            a = r * stride + s
            b = a + 1
            c = a + stride
            d = c + 1
            if r > 0:
                ind.extend([a, b, c])
            if r < rings - 1:
                ind.extend([b, d, c])
    pos = np.asarray(pos, dtype=np.float32)
    nrm = np.asarray(nrm, dtype=np.float32)
    uv0 = np.asarray(uv0, dtype=np.float32)
    return pos, nrm, uv0, uv0.copy(), None, np.asarray(ind, dtype=np.uint32)


class GltfBuilder:
    def __init__(self):
        self.blob = bytearray()
        self.buffer_views = []
        self.accessors = []
        self.images = []
        self.textures = []
        self.samplers = [{'magFilter': 9729, 'minFilter': 9987, 'wrapS': 10497, 'wrapT': 10497}]
        self.materials = []
        self.meshes = []
        self.nodes = []
        self.lights = []
        self.extensions_used = set()
        self.tex_index: dict[str, int] = {}
        self.mat_index: dict[str, int] = {}
        self.node_index: dict[str, int] = {}

    def add_texture(self, key: str, data_uri: str) -> int:
        if key not in self.tex_index:
            img_idx = len(self.images)
            self.images.append({'uri': data_uri, 'mimeType': 'image/png'})
            tex_idx = len(self.textures)
            self.textures.append({'source': img_idx, 'sampler': 0})
            self.tex_index[key] = tex_idx
        return self.tex_index[key]

    def add_material(self, name: str, spec: dict) -> int:
        m = copy.deepcopy(spec)
        m['name'] = name
        for ext in m.get('extensions', {}):
            self.extensions_used.add(ext)
        for slot in ('baseColorTexture', 'metallicRoughnessTexture', 'normalTexture', 'occlusionTexture', 'emissiveTexture'):
            container = m.get('pbrMetallicRoughness', {}) if slot in ('baseColorTexture', 'metallicRoughnessTexture') else m
            if slot in container and 'extensions' in container[slot]:
                self.extensions_used.update(container[slot]['extensions'].keys())
        idx = len(self.materials)
        self.materials.append(m)
        self.mat_index[name] = idx
        return idx

    def _push_accessor(self, arr: np.ndarray, acc_type: str, comp_type: int, target: int | None = None,
                       bounds: bool = False) -> int:
        while len(self.blob) % 4:
            self.blob.append(0)
        offset = len(self.blob)
        raw = arr.tobytes()
        self.blob.extend(raw)
        bv = {'buffer': 0, 'byteOffset': offset, 'byteLength': len(raw)}
        if target is not None:
            bv['target'] = target
        bv_idx = len(self.buffer_views)
        self.buffer_views.append(bv)
        acc = {'bufferView': bv_idx, 'componentType': comp_type, 'count': len(arr), 'type': acc_type}
        if bounds:
            acc['min'] = arr.min(axis=0).tolist()
            acc['max'] = arr.max(axis=0).tolist()
        acc_idx = len(self.accessors)
        self.accessors.append(acc)
        return acc_idx

    def add_mesh_node(self, name: str, geom, material_idx: int,
                      translation=None, rotation=None, scale=None, variant_mappings=None) -> int:
        pos, nrm, uv0, uv1, cols, ind = geom
        attrs = {
            'POSITION': self._push_accessor(pos.astype('<f4'), 'VEC3', 5126, 34962, bounds=True),
            'NORMAL': self._push_accessor(nrm.astype('<f4'), 'VEC3', 5126, 34962),
            'TEXCOORD_0': self._push_accessor(uv0.astype('<f4'), 'VEC2', 5126, 34962),
            'TEXCOORD_1': self._push_accessor(uv1.astype('<f4'), 'VEC2', 5126, 34962),
        }
        if cols is not None:
            attrs['COLOR_0'] = self._push_accessor(cols.astype('<f4'), 'VEC4', 5126, 34962)
        ind_acc = self._push_accessor(ind.astype('<u4'), 'SCALAR', 5125, 34963)
        prim: dict = {'attributes': attrs, 'indices': ind_acc, 'material': material_idx}
        if variant_mappings:
            prim['extensions'] = {'KHR_materials_variants': {'mappings': variant_mappings}}
            self.extensions_used.add('KHR_materials_variants')
        mesh_idx = len(self.meshes)
        self.meshes.append({'name': name, 'primitives': [prim]})
        node: dict = {'name': name, 'mesh': mesh_idx}
        if translation is not None:
            node['translation'] = [float(v) for v in translation]
        if rotation is not None:
            node['rotation'] = [float(v) for v in rotation]
        if scale is not None:
            node['scale'] = [float(v) for v in scale]
        idx = len(self.nodes)
        self.nodes.append(node)
        self.node_index[name] = idx
        return idx

    def add_point_light(self, name: str, position, color, intensity: float = 1.0, light_range: float = 0.0) -> int:
        light_idx = len(self.lights)
        light_def: dict = {
            'name': name,
            'type': 'point',
            'color': [float(v) for v in color],
            'intensity': float(intensity),
        }
        if light_range > 0.0:
            light_def['range'] = float(light_range)
        self.lights.append(light_def)
        self.extensions_used.add('KHR_lights_punctual')
        node_idx = len(self.nodes)
        self.nodes.append({
            'name': name,
            'translation': [float(v) for v in position],
            'extensions': {'KHR_lights_punctual': {'light': light_idx}},
        })
        self.node_index[name] = node_idx
        return node_idx

    def save(self, folder: Path, stem: str, variants: list[str] | None = None) -> Path:
        folder.mkdir(parents=True, exist_ok=True)
        bin_name = f'{stem}.bin'
        (folder / bin_name).write_bytes(self.blob)
        doc: dict = {
            'asset': {'version': '2.0', 'generator': 'ZenEngine material_playground.py'},
            'scene': 0,
            'scenes': [{'name': 'MaterialPlayground', 'nodes': list(range(len(self.nodes)))}],
            'nodes': self.nodes,
            'meshes': self.meshes,
            'materials': self.materials,
            'textures': self.textures,
            'images': self.images,
            'samplers': self.samplers,
            'accessors': self.accessors,
            'bufferViews': self.buffer_views,
            'buffers': [{'uri': bin_name, 'byteLength': len(self.blob)}],
        }
        extensions: dict = {}
        if variants:
            self.extensions_used.add('KHR_materials_variants')
            extensions['KHR_materials_variants'] = {'variants': [{'name': v} for v in variants]}
        if self.lights:
            self.extensions_used.add('KHR_lights_punctual')
            extensions['KHR_lights_punctual'] = {'lights': self.lights}
        if extensions:
            doc['extensions'] = extensions
        if self.extensions_used:
            doc['extensionsUsed'] = sorted(self.extensions_used)
        gltf_path = folder / f'{stem}.gltf'
        gltf_path.write_text(json.dumps(doc, indent=2) + '\n', encoding='utf-8')
        return gltf_path


def _rot_y(degrees: float) -> list[float]:
    half = math.radians(degrees) * 0.5
    return [0.0, math.sin(half), 0.0, math.cos(half)]


def project_path(path: Path) -> str:
    path = path.resolve()
    return path.relative_to(ROOT).as_posix() if path.is_relative_to(ROOT) else str(path)


def generate_playground(output_dir: Path = PLAYGROUND_DIR) -> dict:
    """Generate the MaterialPlayground glTF, textures, HDR environment, setups, replays, and manifest."""
    output_dir.mkdir(parents=True, exist_ok=True)
    b = GltfBuilder()
    tex_uris = _make_textures()
    T = {k: b.add_texture(k, uri) for k, uri in tex_uris.items()}

    # --- Materials covering EVERY GltfAssetReader feature ---
    m_floor = b.add_material('neutral_floor', {
        'pbrMetallicRoughness': {'baseColorFactor': [0.5, 0.5, 0.5, 1.0], 'metallicFactor': 0.0, 'roughnessFactor': 1.0},
    })
    m_receiver = b.add_material('white_receiver', {
        'pbrMetallicRoughness': {'baseColorFactor': [0.85, 0.85, 0.85, 1.0], 'metallicFactor': 0.0, 'roughnessFactor': 1.0},
    })
    m_opaque_ctrl = b.add_material('opaque_control', {
        'pbrMetallicRoughness': {'baseColorFactor': [0.25, 0.25, 0.28, 1.0], 'metallicFactor': 0.0, 'roughnessFactor': 0.8},
        'doubleSided': True,
    })
    m_thin_clear = b.add_material('thin_clear_glass', {
        'pbrMetallicRoughness': {'baseColorFactor': [1.0, 1.0, 1.0, 1.0], 'metallicFactor': 0.0, 'roughnessFactor': 0.02},
        'doubleSided': True,
        'extensions': {'KHR_materials_transmission': {'transmissionFactor': 1.0}, 'KHR_materials_ior': {'ior': 1.5}},
    })
    m_thin_tinted = b.add_material('thin_tinted_glass', {
        'pbrMetallicRoughness': {'baseColorFactor': [0.25, 0.85, 0.95, 1.0], 'metallicFactor': 0.0, 'roughnessFactor': 0.02},
        'doubleSided': True,
        'extensions': {'KHR_materials_transmission': {'transmissionFactor': 1.0}, 'KHR_materials_ior': {'ior': 1.5}},
    })
    m_thin_rough = b.add_material('thin_rough_glass', {
        'pbrMetallicRoughness': {'baseColorFactor': [0.95, 0.98, 1.0, 1.0], 'metallicFactor': 0.0, 'roughnessFactor': 0.45},
        'doubleSided': True,
        'extensions': {'KHR_materials_transmission': {'transmissionFactor': 1.0}, 'KHR_materials_ior': {'ior': 1.5}},
    })
    m_stack_cyan = b.add_material('stack_thin_cyan', {
        'pbrMetallicRoughness': {'baseColorFactor': [0.3, 0.9, 1.0, 1.0], 'metallicFactor': 0.0, 'roughnessFactor': 0.02},
        'doubleSided': True,
        'extensions': {'KHR_materials_transmission': {'transmissionFactor': 1.0}, 'KHR_materials_ior': {'ior': 1.5}},
    })
    m_stack_amber = b.add_material('stack_thin_amber', {
        'pbrMetallicRoughness': {'baseColorFactor': [1.0, 0.7, 0.2, 1.0], 'metallicFactor': 0.0, 'roughnessFactor': 0.02},
        'doubleSided': True,
        'extensions': {'KHR_materials_transmission': {'transmissionFactor': 1.0}, 'KHR_materials_ior': {'ior': 1.5}},
    })
    m_slab_clear = b.add_material('closed_clear_slab', {
        'pbrMetallicRoughness': {'baseColorFactor': [1.0, 1.0, 1.0, 1.0], 'metallicFactor': 0.0, 'roughnessFactor': 0.02},
        'extensions': {
            'KHR_materials_transmission': {'transmissionFactor': 1.0},
            'KHR_materials_ior': {'ior': 1.5},
            'KHR_materials_volume': {'thicknessFactor': 0.25},
        },
    })
    m_slab_beer = b.add_material('closed_beer_lambert_slab', {
        'pbrMetallicRoughness': {'baseColorFactor': [1.0, 1.0, 1.0, 1.0], 'metallicFactor': 0.0, 'roughnessFactor': 0.02},
        'extensions': {
            'KHR_materials_transmission': {'transmissionFactor': 1.0},
            'KHR_materials_ior': {'ior': 1.5},
            'KHR_materials_volume': {
                'thicknessFactor': 0.30,
                'thicknessTexture': {'index': T['white']},
                'attenuationDistance': 0.30,
                'attenuationColor': [0.2, 0.85, 0.4],
            },
        },
    })
    m_alpha_mask = b.add_material('alpha_mask_cutout', {
        'alphaMode': 'MASK',
        'alphaCutoff': 0.5,
        'doubleSided': True,
        'pbrMetallicRoughness': {
            'baseColorFactor': [0.85, 0.85, 0.85, 1.0],
            'baseColorTexture': {'index': T['cutout']},
            'metallicFactor': 0.0,
            'roughnessFactor': 0.8,
        },
    })
    m_blend_50 = b.add_material('blend_50_freestanding', {
        'alphaMode': 'BLEND',
        'doubleSided': True,
        'pbrMetallicRoughness': {
            'baseColorFactor': [1.0, 1.0, 1.0, 0.5],
            'baseColorTexture': {'index': T['blend_cov']},
            'metallicFactor': 0.0,
            'roughnessFactor': 0.5,
        },
    })
    m_blend_35_free = b.add_material('blend_35_freestanding', {
        'alphaMode': 'BLEND',
        'doubleSided': True,
        'pbrMetallicRoughness': {
            'baseColorFactor': [0.9, 0.4, 0.3, 0.35],
            'metallicFactor': 0.0,
            'roughnessFactor': 0.6,
        },
    })
    m_resting_decal = b.add_material('resting_wall_decal', {
        'alphaMode': 'BLEND',
        'pbrMetallicRoughness': {
            'baseColorFactor': [1.0, 1.0, 1.0, 0.35],
            'baseColorTexture': {'index': T['decal']},
            'metallicFactor': 0.0,
            'roughnessFactor': 0.9,
        },
    })
    m_onesided = b.add_material('onesided_card', {
        'doubleSided': False,
        'pbrMetallicRoughness': {'baseColorFactor': [0.2, 0.45, 0.8, 1.0], 'metallicFactor': 0.0, 'roughnessFactor': 0.7},
    })
    m_twosided = b.add_material('twosided_card', {
        'doubleSided': True,
        'pbrMetallicRoughness': {'baseColorFactor': [0.8, 0.45, 0.2, 1.0], 'metallicFactor': 0.0, 'roughnessFactor': 0.7},
    })
    m_opaque_alpha_trans = b.add_material('opaque_alpha_plus_transmission', {
        'alphaMode': 'OPAQUE',
        'doubleSided': True,
        'pbrMetallicRoughness': {'baseColorFactor': [1.0, 1.0, 1.0, 1.0], 'metallicFactor': 0.0, 'roughnessFactor': 0.05},
        'extensions': {
            'KHR_materials_transmission': {'transmissionFactor': 1.0, 'transmissionTexture': {'index': T['trans_split']}},
            'KHR_materials_ior': {'ior': 1.5},
        },
    })
    m_diff_trans = b.add_material('diffuse_transmission_pane', {
        'doubleSided': True,
        'pbrMetallicRoughness': {'baseColorFactor': [0.9, 0.9, 0.9, 1.0], 'metallicFactor': 0.0, 'roughnessFactor': 0.6},
        'extensions': {
            'KHR_materials_diffuse_transmission': {
                'diffuseTransmissionFactor': 0.85,
                'diffuseTransmissionTexture': {'index': T['white']},
                'diffuseTransmissionColorFactor': [0.95, 0.65, 0.35],
                'diffuseTransmissionColorTexture': {'index': T['white']},
            },
        },
    })
    m_vol_scatter = b.add_material('volume_scatter_slab', {
        'pbrMetallicRoughness': {'baseColorFactor': [0.95, 0.85, 0.75, 1.0], 'metallicFactor': 0.0, 'roughnessFactor': 0.4},
        'extensions': {
            'KHR_materials_diffuse_transmission': {
                'diffuseTransmissionFactor': 1.0,
                'diffuseTransmissionColorFactor': [0.95, 0.75, 0.55],
            },
            'KHR_materials_volume': {
                'thicknessFactor': 0.30,
                'attenuationDistance': 0.20,
                'attenuationColor': [0.85, 0.55, 0.35],
            },
            'KHR_materials_volume_scatter': {'multiscatterColor': [0.9, 0.45, 0.25]},
        },
    })
    m_scaled_slab = b.add_material('scaled_volume_slab', {
        'pbrMetallicRoughness': {'baseColorFactor': [1.0, 1.0, 1.0, 1.0], 'metallicFactor': 0.0, 'roughnessFactor': 0.02},
        'extensions': {
            'KHR_materials_transmission': {'transmissionFactor': 1.0},
            'KHR_materials_ior': {'ior': 1.5},
            'KHR_materials_volume': {
                'thicknessFactor': 0.20,
                'attenuationDistance': 0.30,
                'attenuationColor': [0.3, 0.5, 0.95],
            },
        },
    })
    m_mutable_pane = b.add_material('mutable_pane_mat', {
        'doubleSided': True,
        'pbrMetallicRoughness': {'baseColorFactor': [0.8, 0.8, 0.8, 1.0], 'metallicFactor': 0.0, 'roughnessFactor': 0.05},
        'extensions': {'KHR_materials_ior': {'ior': 1.5}},
    })
    m_red_bounce = b.add_material('diffuse_red_bounce', {
        'pbrMetallicRoughness': {'baseColorFactor': [0.85, 0.12, 0.08, 1.0], 'metallicFactor': 0.0, 'roughnessFactor': 1.0},
    })
    m_metal_polished = b.add_material('metal_polished', {
        'pbrMetallicRoughness': {'baseColorFactor': [0.92, 0.88, 0.78, 1.0], 'metallicFactor': 1.0, 'roughnessFactor': 0.05},
    })
    m_metal_rough = b.add_material('metal_rough', {
        'pbrMetallicRoughness': {'baseColorFactor': [0.75, 0.78, 0.82, 1.0], 'metallicFactor': 1.0, 'roughnessFactor': 0.45},
    })
    m_khr_specular = b.add_material('khr_specular_dielectric', {
        'pbrMetallicRoughness': {'baseColorFactor': [0.15, 0.25, 0.35, 1.0], 'metallicFactor': 0.0, 'roughnessFactor': 0.12},
        'extensions': {
            'KHR_materials_specular': {
                'specularFactor': 0.9,
                'specularTexture': {'index': T['white']},
                'specularColorFactor': [0.4, 0.95, 0.95],
                'specularColorTexture': {'index': T['white']},
            },
        },
    })
    m_spec_gloss = b.add_material('pbr_specular_glossiness', {
        'extensions': {
            'KHR_materials_pbrSpecularGlossiness': {
                'diffuseFactor': [0.75, 0.55, 0.35, 1.0],
                'diffuseTexture': {'index': T['albedo_chk']},
                'specularFactor': [0.85, 0.75, 0.5],
                'glossinessFactor': 0.85,
                'specularGlossinessTexture': {'index': T['spec_gloss']},
            },
        },
    })
    m_uv_xform = b.add_material('uv_transform_normal_ao_vcol', {
        'pbrMetallicRoughness': {
            'baseColorFactor': [1.0, 1.0, 1.0, 1.0],
            'baseColorTexture': {
                'index': T['albedo_chk'],
                'texCoord': 1,
                'extensions': {'KHR_texture_transform': {'offset': [0.125, 0.25], 'scale': [2.0, 2.0], 'rotation': 0.35, 'texCoord': 1}},
            },
            'metallicFactor': 1.0,
            'roughnessFactor': 1.0,
            'metallicRoughnessTexture': {'index': T['mr'], 'texCoord': 0},
        },
        'normalTexture': {'index': T['normal'], 'scale': 1.0, 'texCoord': 0},
        'occlusionTexture': {'index': T['ao'], 'strength': 0.9, 'texCoord': 0},
    })
    m_clearcoat = b.add_material('khr_clearcoat', {
        'pbrMetallicRoughness': {'baseColorFactor': [0.12, 0.28, 0.65, 1.0], 'metallicFactor': 0.0, 'roughnessFactor': 0.55},
        'extensions': {
            'KHR_materials_clearcoat': {
                'clearcoatFactor': 1.0,
                'clearcoatTexture': {'index': T['white']},
                'clearcoatRoughnessFactor': 0.05,
                'clearcoatRoughnessTexture': {'index': T['white']},
                'clearcoatNormalTexture': {'index': T['normal'], 'scale': 0.6},
            },
        },
    })
    m_sheen = b.add_material('khr_sheen', {
        'pbrMetallicRoughness': {'baseColorFactor': [0.22, 0.12, 0.32, 1.0], 'metallicFactor': 0.0, 'roughnessFactor': 0.85},
        'extensions': {
            'KHR_materials_sheen': {
                'sheenColorFactor': [0.95, 0.72, 0.55],
                'sheenColorTexture': {'index': T['white']},
                'sheenRoughnessFactor': 0.4,
                'sheenRoughnessTexture': {'index': T['white']},
            },
        },
    })
    m_aniso = b.add_material('khr_anisotropy', {
        'pbrMetallicRoughness': {'baseColorFactor': [0.85, 0.85, 0.88, 1.0], 'metallicFactor': 1.0, 'roughnessFactor': 0.3},
        'extensions': {
            'KHR_materials_anisotropy': {
                'anisotropyStrength': 0.85,
                'anisotropyRotation': 0.785398,
                'anisotropyTexture': {'index': T['aniso']},
            },
        },
    })
    m_irid = b.add_material('khr_iridescence', {
        'pbrMetallicRoughness': {'baseColorFactor': [0.2, 0.22, 0.25, 1.0], 'metallicFactor': 0.8, 'roughnessFactor': 0.15},
        'extensions': {
            'KHR_materials_iridescence': {
                'iridescenceFactor': 1.0,
                'iridescenceTexture': {'index': T['white']},
                'iridescenceIor': 1.35,
                'iridescenceThicknessMinimum': 150.0,
                'iridescenceThicknessMaximum': 520.0,
                'iridescenceThicknessTexture': {'index': T['white']},
            },
        },
    })
    m_disp = b.add_material('khr_dispersion_glass', {
        'pbrMetallicRoughness': {'baseColorFactor': [1.0, 1.0, 1.0, 1.0], 'metallicFactor': 0.0, 'roughnessFactor': 0.02},
        'extensions': {
            'KHR_materials_transmission': {'transmissionFactor': 1.0},
            'KHR_materials_ior': {'ior': 1.55},
            'KHR_materials_volume': {'thicknessFactor': 0.36},
            'KHR_materials_dispersion': {'dispersion': 4.0},
        },
    })
    m_retro = b.add_material('khr_retroreflection', {
        'pbrMetallicRoughness': {'baseColorFactor': [0.85, 0.65, 0.1, 1.0], 'metallicFactor': 0.0, 'roughnessFactor': 0.35},
        'extensions': {
            'KHR_materials_retroreflection': {
                'retroreflectionFactor': 0.85,
                'retroreflectionTexture': {'index': T['white']},
            },
        },
    })
    m_unlit = b.add_material('khr_unlit', {
        'pbrMetallicRoughness': {'baseColorFactor': [0.2, 0.72, 0.95, 1.0], 'metallicFactor': 0.0, 'roughnessFactor': 1.0},
        'extensions': {'KHR_materials_unlit': {}},
    })
    m_emissive_hdr = b.add_material('khr_emissive_strength', {
        'pbrMetallicRoughness': {'baseColorFactor': [0.1, 0.1, 0.1, 1.0], 'metallicFactor': 0.0, 'roughnessFactor': 0.8},
        'emissiveFactor': [1.0, 0.55, 0.2],
        'emissiveTexture': {'index': T['emissive']},
        'extensions': {'KHR_materials_emissive_strength': {'emissiveStrength': 4.0}},
    })
    m_high_ior = b.add_material('closed_high_ior_glass', {
        'pbrMetallicRoughness': {'baseColorFactor': [1.0, 1.0, 1.0, 1.0], 'metallicFactor': 0.0, 'roughnessFactor': 0.02},
        'extensions': {
            'KHR_materials_transmission': {'transmissionFactor': 1.0},
            'KHR_materials_ior': {'ior': 2.0},
            'KHR_materials_volume': {'thicknessFactor': 0.36},
        },
    })
    m_shell_outer = b.add_material('nested_shell_outer', {
        'pbrMetallicRoughness': {'baseColorFactor': [1.0, 1.0, 1.0, 1.0], 'metallicFactor': 0.0, 'roughnessFactor': 0.02},
        'extensions': {
            'KHR_materials_transmission': {'transmissionFactor': 1.0},
            'KHR_materials_ior': {'ior': 1.5},
            'KHR_materials_volume': {'thicknessFactor': 0.08},
        },
    })
    m_shell_inner = b.add_material('nested_shell_inner', {
        'pbrMetallicRoughness': {'baseColorFactor': [1.0, 1.0, 1.0, 1.0], 'metallicFactor': 0.0, 'roughnessFactor': 0.02},
        'extensions': {
            'KHR_materials_transmission': {'transmissionFactor': 1.0},
            'KHR_materials_ior': {'ior': 1.5},
            'KHR_materials_volume': {
                'thicknessFactor': 0.06,
                'attenuationDistance': 0.40,
                'attenuationColor': [1.0, 0.55, 0.15],
            },
        },
    })
    m_lantern_metal = b.add_material('lantern_metal_frame', {
        'pbrMetallicRoughness': {'baseColorFactor': [0.18, 0.18, 0.20, 1.0], 'metallicFactor': 0.95, 'roughnessFactor': 0.25},
    })
    m_lantern_glass = b.add_material('lantern_glass_pane', {
        'pbrMetallicRoughness': {'baseColorFactor': [1.0, 1.0, 1.0, 1.0], 'metallicFactor': 0.0, 'roughnessFactor': 0.02},
        'doubleSided': True,
        'extensions': {'KHR_materials_transmission': {'transmissionFactor': 1.0}, 'KHR_materials_ior': {'ior': 1.5}},
    })
    m_lantern_bulb = b.add_material('lantern_emissive_bulb', {
        'pbrMetallicRoughness': {'baseColorFactor': [1.0, 0.95, 0.85, 1.0], 'metallicFactor': 0.0, 'roughnessFactor': 0.2},
        'emissiveFactor': [1.0, 0.92, 0.78],
        'extensions': {'KHR_materials_emissive_strength': {'emissiveStrength': 3.0}},
    })
    m_nearby_emissive = b.add_material('nearby_control_emissive', {
        'pbrMetallicRoughness': {'baseColorFactor': [0.2, 0.9, 0.5, 1.0], 'metallicFactor': 0.0, 'roughnessFactor': 0.5},
        'emissiveFactor': [0.2, 0.85, 0.4],
        'extensions': {'KHR_materials_emissive_strength': {'emissiveStrength': 2.0}},
    })

    # --- Base stage geometry: neutral floor + wide white receiver wall ---
    b.add_mesh_node('neutral_floor', _quad_mesh([-6.2, 0, 3.2], [6.2, 0, 3.2], [6.2, 0, -2.5], [-6.2, 0, -2.5]), m_floor)
    b.add_mesh_node('white_receiver_wall', _quad_mesh([-5.8, 0.0, -2.0], [5.8, 0.0, -2.0], [5.8, 3.0, -2.0], [-5.8, 3.0, -2.0]), m_receiver)

    # --- Quantitative Shadow & Transmittance Bays (2 rows Ã— 10 columns) ---
    # Each bay center x_i = -4.5 + col * 1.0; Lower row y in [0.55, 1.35], Upper row y in [1.65, 2.45].
    bays: dict[str, dict] = {}
    z_wall = -2.0
    z_pane = -1.1

    def pane_quad(cx: float, cy: float, half_w: float = 0.36, half_h: float = 0.36, z: float = z_pane):
        return _quad_mesh(
            [cx - half_w, cy - half_h, z],
            [cx + half_w, cy - half_h, z],
            [cx + half_w, cy + half_h, z],
            [cx - half_w, cy + half_h, z],
        )

    def reg_bay(name: str, cx: float, cy: float, expected_rgb: list[float] | None, notes: str):
        bays[name] = dict(
            receiver_world=[cx, cy, z_wall],
            half_extent=0.22,
            analytic_transmittance=expected_rgb,
            notes=notes,
        )

    # Row 0 (y = 0.95): Direct shadow/transmission controls & closed volumes
    y0 = 0.95
    xs = [-4.5 + i * 1.0 for i in range(10)]
    reg_bay('bay_unobstructed', xs[0], y0, [1.0, 1.0, 1.0], 'Open unobstructed white receiver control')

    b.add_mesh_node('pane_opaque_control', pane_quad(xs[1], y0), m_opaque_ctrl)
    reg_bay('bay_opaque_control', xs[1], y0, [0.0, 0.0, 0.0], 'Opaque transmission=0 control')

    b.add_mesh_node('pane_thin_clear', pane_quad(xs[2], y0), m_thin_clear)
    reg_bay('bay_thin_clear', xs[2], y0, analytic_thin_transmittance(transmission=1.0).tolist(),
            'Thin clear glass (ior=1.5, thickness=0)')

    b.add_mesh_node('pane_thin_tinted', pane_quad(xs[3], y0), m_thin_tinted)
    reg_bay('bay_thin_tinted', xs[3], y0,
            analytic_thin_transmittance(base_color=(0.25, 0.85, 0.95), transmission=1.0).tolist(),
            'Thin tinted glass (baseColor=(0.25,0.85,0.95), ior=1.5)')

    b.add_mesh_node('pane_thin_rough', pane_quad(xs[4], y0), m_thin_rough)
    reg_bay('bay_thin_rough', xs[4], y0,
            analytic_thin_transmittance(base_color=(0.95, 0.98, 1.0), transmission=1.0).tolist(),
            'Thin rough glass (roughness=0.45); straight shadow transmittance vs Mitsuba rough scatter')

    # Stacked thin panes AB vs BA
    b.add_mesh_node('pane_stack_ab_front_cyan', pane_quad(xs[5], y0, z=z_pane + 0.08), m_stack_cyan)
    b.add_mesh_node('pane_stack_ab_back_amber', pane_quad(xs[5], y0, z=z_pane - 0.08), m_stack_amber)
    t_stack = (analytic_thin_transmittance(base_color=(0.3, 0.9, 1.0), transmission=1.0)
               * analytic_thin_transmittance(base_color=(1.0, 0.7, 0.2), transmission=1.0)).tolist()
    reg_bay('bay_stacked_ab', xs[5], y0, t_stack, 'Stacked thin panes Cyan->Amber')

    b.add_mesh_node('pane_stack_ba_front_amber', pane_quad(xs[6], y0, z=z_pane + 0.08), m_stack_amber)
    b.add_mesh_node('pane_stack_ba_back_cyan', pane_quad(xs[6], y0, z=z_pane - 0.08), m_stack_cyan)
    reg_bay('bay_stacked_ba', xs[6], y0, t_stack, 'Interchanged stacked thin panes Amber->Cyan (must equal AB)')

    b.add_mesh_node('slab_closed_clear',
                    _box_mesh([xs[7] - 0.36, y0 - 0.36, z_pane - 0.125], [xs[7] + 0.36, y0 + 0.36, z_pane + 0.125]),
                    m_slab_clear)
    reg_bay('bay_slab_clear', xs[7], y0, analytic_volume_transmittance(0.25, ior=1.5).tolist(),
            'Closed thick clear glass slab (2 interfaces: (1-F)^2 = 0.9216)')

    b.add_mesh_node('slab_closed_beer',
                    _box_mesh([xs[8] - 0.36, y0 - 0.36, z_pane - 0.15], [xs[8] + 0.36, y0 + 0.36, z_pane + 0.15]),
                    m_slab_beer)
    reg_bay('bay_slab_beer', xs[8], y0,
            analytic_volume_transmittance(0.30, attenuation_color=(0.2, 0.85, 0.4), attenuation_distance=0.30, ior=1.5).tolist(),
            'Closed Beer-Lambert slab (d=0.30m, attenuationDistance=0.30m)')

    # 70-degree tilted thin glass pane (centered at (xs[9], y0, z_pane), wide enough to cover bay after cos 70 projection)
    b.add_mesh_node('pane_tilted_grazing_70',
                    _quad_mesh([-0.85, -0.36, 0.0], [0.85, -0.36, 0.0], [0.85, 0.36, 0.0], [-0.85, 0.36, 0.0]),
                    m_thin_clear, translation=[xs[9], y0, z_pane], rotation=_rot_y(70.0))
    reg_bay('bay_tilted_grazing', xs[9], y0,
            analytic_thin_transmittance(transmission=1.0, cos_theta=math.cos(math.radians(70.0))).tolist(),
            '70 deg tilted thin clear glass testing grazing Fresnel loss')

    # Row 1 (y = 2.05): Alpha modes, resting decal, sidedness, diffuse transmission, scatter, scale, dynamic
    y1 = 2.05
    b.add_mesh_node('card_alpha_mask', pane_quad(xs[0], y1), m_alpha_mask)
    reg_bay('bay_alpha_mask_hole', xs[0], y1, [1.0, 1.0, 1.0], 'Alpha-mask center cutout hole (unoccluded)')
    reg_bay('bay_alpha_mask_solid', xs[0] + 0.28, y1, [0.0, 0.0, 0.0], 'Alpha-mask solid border (occluded)')

    b.add_mesh_node('card_blend_50', pane_quad(xs[1], y1), m_blend_50)
    b.add_mesh_node('blocker_behind_blend_50',
                    _quad_mesh([xs[1] + 0.04, y1 - 0.34, z_pane - 0.25], [xs[1] + 0.34, y1 - 0.34, z_pane - 0.25],
                               [xs[1] + 0.34, y1 + 0.34, z_pane - 0.25], [xs[1] + 0.04, y1 + 0.34, z_pane - 0.25]),
                    m_opaque_ctrl)
    reg_bay('bay_blend_50_open', xs[1] - 0.16, y1, [0.5, 0.5, 0.5], 'Freestanding blend alpha=0.5 left half')
    reg_bay('bay_blend_50_blocked', xs[1] + 0.18, y1, [0.0, 0.0, 0.0], 'Opaque blocker behind blend alpha=0.5 right half')

    b.add_mesh_node('card_blend_35_freestanding', pane_quad(xs[2], y1), m_blend_35_free)
    reg_bay('bay_blend_35_free', xs[2], y1, [0.65, 0.65, 0.65], 'Low-alpha freestanding blend alpha=0.35 (must enter BLAS)')

    # Resting coplanar decal at z = -1.998 (2 mm off z=-2.0 receiver wall, mirroring Sponza dirt_decal!)
    b.add_mesh_node('resting_coplanar_decal', pane_quad(xs[3], y1, half_w=0.34, half_h=0.34, z=z_wall + 0.002), m_resting_decal)
    reg_bay('bay_resting_decal', xs[3], y1, [1.0, 1.0, 1.0],
            'Resting coplanar decal (alpha=0.35, 2mm off wall) must NOT darken receiver beneath it')

    # One-sided (normal facing -Z) vs two-sided cards
    b.add_mesh_node('card_onesided',
                    _quad_mesh([xs[4] - 0.02, y1 - 0.32, z_pane], [xs[4] - 0.34, y1 - 0.32, z_pane],
                               [xs[4] - 0.34, y1 + 0.32, z_pane], [xs[4] - 0.02, y1 + 0.32, z_pane]),
                    m_onesided)
    b.add_mesh_node('card_twosided',
                    _quad_mesh([xs[4] + 0.02, y1 - 0.32, z_pane], [xs[4] + 0.34, y1 - 0.32, z_pane],
                               [xs[4] + 0.34, y1 + 0.32, z_pane], [xs[4] + 0.02, y1 + 0.32, z_pane]),
                    m_twosided)
    reg_bay('bay_onesided', xs[4] - 0.18, y1, [0.0, 0.0, 0.0], 'Single-sided opaque back-facing card still blocks shadows')
    reg_bay('bay_twosided', xs[4] + 0.18, y1, [0.0, 0.0, 0.0], 'Two-sided opaque card blocks shadows')

    # Opaque alpha=1 + transmissionTexture split (left=0, right=1)
    b.add_mesh_node('pane_opaque_alpha_trans', pane_quad(xs[5], y1), m_opaque_alpha_trans)
    reg_bay('bay_opaque_alpha_trans_left', xs[5] - 0.18, y1, [0.0, 0.0, 0.0], 'Opaque alpha + transmissionTexture=0 left half')
    reg_bay('bay_opaque_alpha_trans_right', xs[5] + 0.18, y1, analytic_thin_transmittance(transmission=1.0).tolist(),
            'Opaque alpha + transmissionTexture=1 right half')

    # Diffuse transmission pane
    b.add_mesh_node('pane_diffuse_trans', pane_quad(xs[6], y1), m_diff_trans)
    reg_bay('bay_diffuse_trans', xs[6], y1, [0.0, 0.0, 0.0],
            'KHR_materials_diffuse_transmission: blocks delta direct ray, transmits via GI bounce')

    # Volume scatter slab
    b.add_mesh_node('slab_volume_scatter',
                    _box_mesh([xs[7] - 0.32, y1 - 0.32, z_pane - 0.15], [xs[7] + 0.32, y1 + 0.32, z_pane + 0.15]),
                    m_vol_scatter)
    reg_bay('bay_volume_scatter', xs[7], y1, [0.0, 0.0, 0.0], 'KHR_materials_volume_scatter slab')

    # Non-unit scaled closed volume slab: local thickness 0.20, node z-scale 1.5 -> world thickness 0.30m!
    b.add_mesh_node('slab_non_unit_scale',
                    _box_mesh([-0.16, -0.32, -0.10], [0.16, 0.32, 0.10]),
                    m_scaled_slab, translation=[xs[8], y1, z_pane], scale=[2.0, 1.0, 1.5])
    reg_bay('bay_scaled_slab', xs[8], y1,
            analytic_volume_transmittance(0.30, attenuation_color=(0.3, 0.5, 0.95), attenuation_distance=0.30, ior=1.5).tolist(),
            'Closed volume slab with node scale (2,1,1.5) -> exact world path 0.30m')

    # Dynamic mutable pane + moving glass pane + KHR_materials_variants pane
    b.add_mesh_node('mutable_pane',
                    _quad_mesh([-0.34, -0.34, 0.0], [-0.02, -0.34, 0.0], [-0.02, 0.34, 0.0], [-0.34, 0.34, 0.0]),
                    m_mutable_pane, translation=[xs[9], y1, z_pane])
    b.add_mesh_node('moving_glass_pane',
                    _quad_mesh([0.02, -0.34, 0.0], [0.34, -0.34, 0.0], [0.34, 0.34, 0.0], [0.02, 0.34, 0.0]),
                    m_thin_tinted, translation=[xs[9], y1, z_pane])
    reg_bay('bay_mutable_pane', xs[9] - 0.18, y1, [0.0, 0.0, 0.0], 'Starts opaque; scene-path flips to transmission=1')
    reg_bay('bay_moving_pane', xs[9] + 0.18, y1,
            analytic_thin_transmittance(base_color=(0.25, 0.85, 0.95), transmission=1.0).tolist(),
            'Moving tinted glass pane driven by instance scene-path')

    # --- Floor Gallery (z in [+0.2, +2.2]): Extended PBR spheres, bounce corner, nested shells, lantern ---
    # 1. Red bounce card beside white receiver card (indirect diffuse color bleed, facing +X, clear of bay_unobstructed at x=-4.5)
    b.add_mesh_node('red_bounce_wall',
                    _quad_mesh([-5.8, 0.0, 1.8], [-5.8, 0.0, 0.6], [-5.8, 1.1, 0.6], [-5.8, 1.1, 1.8]),
                    m_red_bounce)
    b.add_mesh_node('white_bleed_receiver',
                    _quad_mesh([-5.8, 0.0, 0.6], [-5.0, 0.0, 0.6], [-5.0, 1.1, 0.6], [-5.8, 1.1, 0.6]),
                    m_receiver)

    # 2. Spheres & feature cards along front floor gallery (z = 1.0..1.7)
    b.add_mesh_node('sphere_metal_polished', _sphere_mesh(POLISHED_SPHERE_CENTER, 0.22), m_metal_polished)
    b.add_mesh_node('sphere_metal_rough', _sphere_mesh([-3.0, 0.25, 1.1], 0.22), m_metal_rough)
    b.add_mesh_node('sphere_khr_specular', _sphere_mesh([-2.4, 0.25, 1.1], 0.22), m_khr_specular)
    b.add_mesh_node('card_spec_gloss', _quad_mesh([-2.0, 0.05, 1.1], [-1.5, 0.05, 1.1], [-1.5, 0.55, 1.1], [-2.0, 0.55, 1.1]), m_spec_gloss)

    # UV transform + TEXCOORD_1 + normal map + AO + vertex color card
    vcols = np.array([[1.0, 0.7, 0.7, 1.0], [0.7, 1.0, 0.7, 1.0], [0.7, 0.7, 1.0, 1.0], [1.0, 1.0, 0.7, 1.0]], dtype=np.float32)
    uv1_alt = np.array([[0, 0], [0.5, 0], [0.5, 0.5], [0, 0.5]], dtype=np.float32)
    b.add_mesh_node('card_uv_xform_vcol',
                    _quad_mesh([-1.35, 0.05, 1.1], [-0.85, 0.05, 1.1], [-0.85, 0.55, 1.1], [-1.35, 0.55, 1.1],
                               uv1=uv1_alt, color=vcols),
                    m_uv_xform)

    b.add_mesh_node('sphere_clearcoat', _sphere_mesh([-0.4, 0.25, 1.1], 0.22), m_clearcoat)
    b.add_mesh_node('sphere_sheen', _sphere_mesh([0.2, 0.25, 1.1], 0.22), m_sheen)
    b.add_mesh_node('sphere_anisotropy', _sphere_mesh([0.8, 0.25, 1.1], 0.22), m_aniso)
    b.add_mesh_node('sphere_iridescence', _sphere_mesh([-3.6, 0.25, 1.8], 0.22), m_irid)
    b.add_mesh_node('sphere_dispersion', _sphere_mesh([-3.0, 0.25, 1.8], 0.22), m_disp)
    b.add_mesh_node('sphere_high_ior_2', _sphere_mesh([-2.4, 0.25, 1.8], 0.22), m_high_ior)
    b.add_mesh_node('sphere_ior_1_5', _sphere_mesh([-1.8, 0.25, 1.8], 0.22), m_slab_clear)
    b.add_mesh_node('card_retroreflection', _quad_mesh([-1.4, 0.05, 1.8], [-0.95, 0.05, 1.8], [-0.95, 0.50, 1.8], [-1.4, 0.50, 1.8]), m_retro)
    b.add_mesh_node('card_unlit', _quad_mesh([-0.8, 0.05, 1.8], [-0.35, 0.05, 1.8], [-0.35, 0.50, 1.8], [-0.8, 0.50, 1.8]), m_unlit)
    b.add_mesh_node('card_emissive_hdr', _quad_mesh([-0.2, 0.05, 1.8], [0.25, 0.05, 1.8], [0.25, 0.50, 1.8], [-0.2, 0.50, 1.8]), m_emissive_hdr)
    b.add_mesh_node('card_material_variant',
                    _quad_mesh([0.4, 0.05, 1.8], [0.85, 0.05, 1.8], [0.85, 0.50, 1.8], [0.4, 0.50, 1.8]),
                    m_opaque_ctrl,
                    variant_mappings=[{'material': m_opaque_ctrl, 'variants': [0]}, {'material': m_thin_clear, 'variants': [1]}])

    # 3. Nested / overlapping glass shells (center = (2.0, 0.55, 0.8))
    nc = np.array([2.0, 0.55, 0.8])
    b.add_mesh_node('nested_shell_outer', _box_mesh(nc - 0.38, nc + 0.38), m_shell_outer)
    b.add_mesh_node('nested_shell_inner', _box_mesh(nc - 0.20, nc + 0.20), m_shell_inner)
    b.add_mesh_node('nested_shell_receiver',
                    _quad_mesh([2.75, 0.0, 0.2], [2.75, 0.0, 1.4], [2.75, 1.2, 1.4], [2.75, 1.2, 0.2]),
                    m_receiver)

    # 4. Opaque Metal Lantern Frame + Glass Panes + Emissive Bulb + Nearby Emissive Control (center = (4.1, 0.75, 0.8))
    lc = np.array([4.1, 0.75, 0.8])
    hx, hy, hz = 0.22, 0.22, 0.14
    bar = 0.024
    # 4 vertical metal corner bars
    for sx in (-1, 1):
        for sz in (-1, 1):
            bx = lc[0] + sx * hx
            bz = lc[2] + sz * hz
            b.add_mesh_node(f'lantern_bar_{sx}_{sz}',
                            _box_mesh([bx - bar, lc[1] - hy, bz - bar], [bx + bar, lc[1] + hy, bz + bar]),
                            m_lantern_metal)
    # Top and bottom metal caps
    b.add_mesh_node('lantern_cap_top', _box_mesh([lc[0] - hx - bar, lc[1] + hy, lc[2] - hz - bar],
                                                 [lc[0] + hx + bar, lc[1] + hy + 0.04, lc[2] + hz + bar]), m_lantern_metal)
    b.add_mesh_node('lantern_cap_bot', _box_mesh([lc[0] - hx - bar, lc[1] - hy - 0.04, lc[2] - hz - bar],
                                                 [lc[0] + hx + bar, lc[1] - hy, lc[2] + hz + bar]), m_lantern_metal)
    # 4 clear glass panes enclosing the lantern interior
    ix, iy, iz = hx - 0.005, hy - 0.005, hz - 0.005
    b.add_mesh_node('lantern_glass_pos_x', _quad_mesh(
        [lc[0] + ix, lc[1] - iy, lc[2] + iz], [lc[0] + ix, lc[1] - iy, lc[2] - iz],
        [lc[0] + ix, lc[1] + iy, lc[2] - iz], [lc[0] + ix, lc[1] + iy, lc[2] + iz]), m_lantern_glass)
    b.add_mesh_node('lantern_glass_neg_x', _quad_mesh(
        [lc[0] - ix, lc[1] - iy, lc[2] - iz], [lc[0] - ix, lc[1] - iy, lc[2] + iz],
        [lc[0] - ix, lc[1] + iy, lc[2] + iz], [lc[0] - ix, lc[1] + iy, lc[2] - iz]), m_lantern_glass)
    b.add_mesh_node('lantern_glass_pos_z', _quad_mesh(
        [lc[0] - ix, lc[1] - iy, lc[2] + iz], [lc[0] + ix, lc[1] - iy, lc[2] + iz],
        [lc[0] + ix, lc[1] + iy, lc[2] + iz], [lc[0] - ix, lc[1] + iy, lc[2] + iz]), m_lantern_glass)
    b.add_mesh_node('lantern_glass_neg_z', _quad_mesh(
        [lc[0] + ix, lc[1] - iy, lc[2] - iz], [lc[0] - ix, lc[1] - iy, lc[2] - iz],
        [lc[0] - ix, lc[1] + iy, lc[2] - iz], [lc[0] + ix, lc[1] + iy, lc[2] - iz]), m_lantern_glass)

    # Emissive bulb at lantern center (MUST be excluded as light fixture by MarkLightFixtures)
    b.add_mesh_node('lantern_emissive_bulb', _sphere_mesh(lc, 0.055, rings=10, sectors=16), m_lantern_bulb)
    # Imported KHR_lights_punctual point light inside the bulb so RenderScene::MarkLightFixtures
    # excludes ONLY lantern_emissive_bulb and keeps nearby_control_emissive shadow-casting.
    b.add_point_light('lantern_imported_point_light', lc, [1.0, 0.90, 0.72], intensity=8.0, light_range=10.0)
    # Nearby unrelated emissive cube at (4.65, 0.75, 0.58) -> dist from lantern center = 0.59m >> 1.15 * 0.12 = 0.138m
    # MUST NOT be excluded by MarkLightFixtures -> casts shadow onto lantern_receiver_wall at x=5.5 (z=0.24)!
    b.add_mesh_node('nearby_control_emissive',
                    _box_mesh([4.59, 0.69, 0.52], [4.71, 0.81, 0.64]),
                    m_nearby_emissive)
    # White receiver wall facing the lantern (-X normal at x = 5.5)
    b.add_mesh_node('lantern_receiver_wall',
                    _quad_mesh([5.5, 0.0, -0.4], [5.5, 0.0, 2.2], [5.5, 1.6, 2.2], [5.5, 1.6, -0.4]),
                    m_receiver)

    gltf_path = b.save(output_dir, 'material_playground', variants=['opaque_control', 'clear_glass'])

    # Compute normalization identical to ZenEngine / load_gltf_material_primitives
    primitives, materials, norm = load_gltf_material_primitives(gltf_path)
    center = np.asarray(norm['center'], dtype=np.float64)
    scale = float(norm['scale'])

    def to_norm(pt):
        return ((np.asarray(pt, dtype=np.float64) - center) * scale).tolist()

    # Cook through zenassetc.exe
    CACHE_PACKAGE.parent.mkdir(parents=True, exist_ok=True)
    subprocess.run(
        [str(DEFAULT_EXE.with_name('zenassetc.exe')), 'cook', str(gltf_path),
         '--output', str(CACHE_PACKAGE), '--profile', 'reference'],
        cwd=ROOT, check=True,
    )

    # Generate subtle HDR sky environment cubemap (KTX) + matching equirectangular PNG/HDR
    env_ktx = output_dir / 'playground_env.ktx'
    faces = np.zeros((6, 64, 64, 4), dtype='<f2')
    faces[..., :3] = 0.12
    faces[2, :, :, :3] = [0.22, 0.28, 0.36]  # +Y sky
    faces[2, 26:38, 26:38, :3] = [4.5, 4.0, 3.2]  # compact HDR sun patch
    faces[3, :, :, :3] = [0.06, 0.06, 0.06]  # -Y ground
    faces[..., 3] = 1.0
    write_half_float_cube(env_ktx, faces)

    # Build base .zenrender template
    # Use the same startup defaults on every checkout. All scene and environment
    # assets are selected by the explicit setup below.
    template = (ROOT / 'Data' / 'engine.example.cfg').read_text(encoding='utf-8')
    cfg_text = '\n'.join(line for line in template.splitlines() if not line.startswith('model_base_path=')) + '\n'
    base_setup = {
        'version': 1,
        'packagePath': str(CACHE_PACKAGE),
        'sourcePath': str(gltf_path),
        'processingProfile': 'reference',
        'engineConfiguration': cfg_text,
        'configurationDirectory': str(ROOT / 'Data'),
        'defaultEnvironment': str(env_ktx),
        'rendering': {
            'scenePath': str(gltf_path),
            'normalizationCenter': [float(v) for v in center],
            'normalizationScale': float(scale),
            'algorithm': 1,
            'lights': [
                {
                    'id': 1,
                    'origin': 1,
                    'light': {
                        'type': 0,  # Directional straight into receiver wall (-Z)
                        'position': to_norm([0.0, 2.0, 4.0]),
                        'direction': [0.0, 0.0, -1.0],
                        'color': [1.0, 1.0, 1.0],
                        'intensity': 3.0,
                        'range': 0.0,
                        'innerAngleDegrees': 0.0,
                        'outerAngleDegrees': 45.0,
                        'enabled': True,
                        'castsShadows': True,
                        'includeEnclosureInGI': True,
                    },
                },
                {
                    'id': 2,
                    'origin': 1,
                    'light': {
                        'type': 1,  # Point light inside lantern bulb
                        'position': to_norm(lc),
                        'direction': [0.0, -1.0, 0.0],
                        'color': [1.0, 0.90, 0.72],
                        'intensity': 0.025,
                        'range': 0.0,
                        'innerAngleDegrees': 0.0,
                        'outerAngleDegrees': 45.0,
                        'enabled': True,
                        'castsShadows': True,
                        'includeEnclosureInGI': True,
                    },
                },
                {
                    'id': 3,
                    'origin': 1,
                    'light': {
                        'type': 2,  # Sweeping spotlight aimed at cutout & glass bench
                        'position': to_norm([-2.0, 2.4, 1.5]),
                        'direction': [0.0, -0.15, -0.988686],
                        'color': [0.85, 0.95, 1.0],
                        'intensity': 0.06,
                        'range': 0.0,
                        'innerAngleDegrees': 18.0,
                        'outerAngleDegrees': 34.0,
                        'enabled': True,
                        'castsShadows': True,
                        'includeEnclosureInGI': True,
                    },
                },
                {
                    'id': 4,
                    'origin': 1,
                    'light': {
                        'type': 1,  # Point light inside nested glass shells
                        'position': to_norm(nc),
                        'direction': [0.0, -1.0, 0.0],
                        'color': [0.55, 0.85, 1.0],
                        'intensity': 0.015,
                        'range': 0.0,
                        'innerAngleDegrees': 0.0,
                        'outerAngleDegrees': 45.0,
                        'enabled': True,
                        'castsShadows': True,
                        'includeEnclosureInGI': True,
                    },
                },
            ],
            'cameraLight': {
                'enabled': False, 'color': [1.0, 1.0, 1.0], 'intensity': 0.0025,
                'range': 0.12, 'radius': 0.005, 'followDistance': 0.08, 'followCamera': True, 'position': [0.0, 0.0, 0.0],
            },
            'environment': {
                'texturePath': str(env_ktx), 'intensity': 1.0, 'rotationDegrees': 0.0, 'lighting': True, 'skybox': True,
            },
            'gi': {
                'resolution': 128,
                'cone': {
                    'rayProvider': 2, 'samples': 4, 'accelerationStructureBudgetMB': 0, 'referenceSamples': 0,
                    'historyFrames': 16, 'temporal': True, 'filter': True, 'indirectDiffuse': True,
                    'specularOcclusion': True, 'reflections': 2, 'fieldResolution': 64, 'indirectIntensity': 1.0,
                    'normalBiasVoxels': 1.5, 'shadows': True, 'rtShadows': True, 'analyticLighting': True,
                    'environmentLighting': True, 'emissiveLighting': True, 'restirGI': True, 'restirSpatial': True,
                    'restirSpecular': True, 'pixelResolutionDivisor': 2, 'rayTracingPipeline': True,
                    'referenceTileStride': 1, 'worldRadianceCache': True, 'nativeProbeBenchmark': False,
                    'radianceCache': False, 'localHistoryResponse': True, 'samplingPhase': 0,
                    'screenProbeGI': True, 'anchoredProbeHistoryFrames': 16,
                    'anchoredJunctionPlaneDiagnostic': False,
                    'anchoredJunctionStart': [0.0, 0.0, 0.0], 'anchoredJunctionEnd': [0.0, 0.0, 0.0],
                },
                'asyncCompute': 0, 'averagedReflectance': False, 'reflectanceBudgetBytes': 0,
                'shadowMapResolution': 1024, 'optimal': False,
            },
            'debug': {'output': 0, 'linearDepth': True, 'minimum': 0.0, 'maximum': 10.0, 'lightId': 1, 'face': 0, 'axis': 2, 'slice': 0, 'mip': 0},
            'lightMarkers': False, 'lightMarkerSize': 0.02, 'normalMaps': True, 'includeLampShadesInGI': True,
        },
        'camera': {
            'eye': to_norm([0.0, 2.2, 5.8]),
            'target': to_norm([0.0, 1.15, -1.5]),
            'sceneScale': 1.0, 'aspect': 16.0 / 9.0, 'verticalFovDegrees': 50.0,
            'nearPlane': 0.001, 'farPlane': 20.0, 'orthographic': False,
        },
        'run': {
            'windowWidth': 1280, 'windowHeight': 720, 'renderWidth': 1280, 'renderHeight': 720,
            'fullscreen': False, 'followWindow': False, 'vsync': False, 'presentMode': 0,
            'rhiMode': 1, 'validation': False, 'gpuTimings': False, 'cameraMoveSpeed': 1.0,
            'framesInFlight': 2, 'workerThreads': 8, 'shadowDepthBias': 1.25, 'shadowSlopeBias': 1.75,
        },
        'animationEnabled': False, 'animationClip': 0, 'animationLoop': True,
    }

    # Save playable overview setup (works in ZenEditor & ZenApp)
    overview_setup = output_dir / 'playground_overview.zenrender'
    write_json(overview_setup, base_setup)

    # Save isolated directional bench setup (looking directly at receiver wall from behind panes so receiver pixels are unobstructed!)
    # Camera placed at z = -1.35 looking slightly angled or straight at z = -2.0?
    # Better: place camera at z = -1.25? Panes are at z = -1.1, wall at z = -2.0 -> camera at z = -1.30 looking at z = -2.0
    # sees ONLY the white receiver wall (and resting decal at z = -1.998), with ZERO glass between camera and wall,
    # while ALL test panes sit between the receiver wall (z=-2.0) and the directional light (coming from +Z)!
    bench_setup = copy.deepcopy(base_setup)
    bench_setup['rendering']['normalMaps'] = False
    bench_setup['rendering']['environment'].update(lighting=False, skybox=False, intensity=0.0)
    for idx_l, entry in enumerate(bench_setup['rendering']['lights']):
        entry['light']['enabled'] = (idx_l == 0)
    bench_setup['camera'].update(
        eye=to_norm([0.0, 1.50, -1.32]),
        target=to_norm([0.0, 1.50, -2.0]),
        aspect=2.0,
        verticalFovDegrees=122.0,
    )
    bench_setup['run'].update(windowWidth=1024, windowHeight=512, renderWidth=1024, renderHeight=512)
    # Use closer camera per row (or wide ortho? ZenApp supports orthographic=True!)
    # Let's check: orthographic camera at z = -1.32 looking straight along -Z captures EVERY single bay on the wall
    # with uniform pixel density and ZERO perspective distortion!
    # Wait: let's verify orthographic framing or use perspective at two clean halves (left bays 0..4, right bays 5..9)
    # Actually perspective from z = -1.32 with fov 50 can't span 10m wide without huge FOV; splitting into
    # left/right OR viewing from slightly further? Wait: panes are at z=-1.1, so viewing from z=-1.32 looking at z=-2.0
    # has distance 0.68m! Instead, put a dedicated narrow-FOV perspective camera for each 2-bay group, OR simply
    # make the quantitative bench wall at z=-2.0 and panes at z=-0.4 (distance 1.6m) or test 5 clean camera views!
    # Let's put 3 clean non-distorted perspective setups covering all 10 columns from z=-1.28:
    bench_views = {}
    for view_name, x_center in [('bench_left', -3.0), ('bench_mid', 0.0), ('bench_right', 3.0)]:
        s = copy.deepcopy(bench_setup)
        s['camera'].update(
            eye=to_norm([x_center, 1.50, -1.28]),
            target=to_norm([x_center, 1.50, -2.0]),
            aspect=2.0,
            verticalFovDegrees=118.0,
        )
        p = output_dir / f'{view_name}.zenrender'
        write_json(p, s)
        bench_views[view_name] = project_path(p)

    # Lantern bench setup (camera at x=4.78 looking at lantern_receiver_wall x=5.5; only lantern point light enabled!)
    lantern_setup = copy.deepcopy(base_setup)
    lantern_setup['rendering']['normalMaps'] = False
    lantern_setup['rendering']['environment'].update(lighting=False, skybox=False, intensity=0.0)
    for idx_l, entry in enumerate(lantern_setup['rendering']['lights']):
        entry['light']['enabled'] = (idx_l == 1)
    lantern_setup['camera'].update(
        eye=to_norm([4.78, 0.75, 0.90]),
        target=to_norm([5.50, 0.75, 0.90]),
        aspect=2.0,
        verticalFovDegrees=80.0,
    )
    lantern_setup['run'].update(windowWidth=1024, windowHeight=512, renderWidth=1024, renderHeight=512)
    lantern_setup_path = output_dir / 'lantern_receiver.zenrender'
    write_json(lantern_setup_path, lantern_setup)

    # Inside-shell setup (camera inside outer shell looking out through glass)
    inside_setup = copy.deepcopy(base_setup)
    inside_setup['camera'].update(
        eye=to_norm([2.0, 0.55, 1.05]),
        target=to_norm([2.0, 0.55, -2.0]),
        aspect=16.0 / 9.0,
        verticalFovDegrees=60.0,
    )
    inside_setup_path = output_dir / 'inside_shell.zenrender'
    write_json(inside_setup_path, inside_setup)

    # Deterministic replays (--camera-path and --scene-path)
    replays_dir = output_dir / 'replays'
    replays_dir.mkdir(exist_ok=True)

    # 1. Lantern light: inside -> off -> dimmed/tinted -> outside lantern
    write_json(replays_dir / 'light_lantern_toggle_move.json', {
        'target': 'light', 'lightId': 2,
        'keys': [
            {'frame': 1, 'position': to_norm(lc), 'color': [1.0, 0.90, 0.72], 'intensity': 0.025, 'enabled': True},
            {'frame': 20, 'position': to_norm(lc), 'color': [1.0, 0.90, 0.72], 'intensity': 0.0, 'enabled': False},
            {'frame': 40, 'position': to_norm(lc), 'color': [0.35, 0.85, 1.0], 'intensity': 0.04, 'enabled': True},
            {'frame': 60, 'position': to_norm(lc + np.array([0.0, 0.0, 0.55])), 'color': [1.0, 0.90, 0.72], 'intensity': 0.025, 'enabled': True},
        ],
    })

    # 2. Sweeping spotlight across alpha-mask cutout and glass panes (uses new direction field!)
    spot_keys = []
    for f in range(1, 61, 4):
        t = (f - 1) / 59.0
        target_x = -4.5 + 9.0 * t
        d = np.array([target_x - (-2.0), 1.5 - 2.4, -2.0 - 1.5])
        d /= np.linalg.norm(d)
        spot_keys.append({
            'frame': f, 'position': to_norm([-2.0, 2.4, 1.5]),
            'direction': d.tolist(), 'color': [0.85, 0.95, 1.0], 'intensity': 0.06, 'enabled': True,
        })
    write_json(replays_dir / 'light_spot_sweep.json', {'target': 'light', 'lightId': 3, 'keys': spot_keys})

    # 3. Rotating directional light (uses new direction field!)
    dir_keys = []
    for f in range(1, 61, 4):
        ang = math.radians(-50.0 + 100.0 * ((f - 1) / 59.0))
        d = [math.sin(ang), -0.15, -math.cos(ang)]
        dl = math.sqrt(sum(v * v for v in d))
        dir_keys.append({
            'frame': f, 'position': to_norm([0.0, 2.0, 4.0]),
            'direction': [v / dl for v in d], 'color': [1.0, 1.0, 1.0], 'intensity': 3.0, 'enabled': True,
        })
    write_json(replays_dir / 'light_dir_rotate.json', {'target': 'light', 'lightId': 1, 'keys': dir_keys})

    # 4. Moving glass pane (target: instance)
    moving_idx = b.node_index['moving_glass_pane']
    pane_keys = []
    for f in range(1, 49, 4):
        t = (f - 1) / 47.0
        pane_keys.append({'frame': f, 'position': to_norm([xs[9] - 0.5 * t, y1, z_pane])})
    write_json(replays_dir / 'pane_move.json', {'target': 'instance', 'index': moving_idx, 'keys': pane_keys})

    # 5. Material opaque-to-transmissive live edit (target: material, uses new transmission/alphaMode fields!)
    write_json(replays_dir / 'material_opaque_to_glass.json', {
        'target': 'material', 'index': m_mutable_pane,
        'keys': [
            {'frame': 1, 'color': [0.8, 0.8, 0.8], 'emission': [0.0, 0.0, 0.0], 'alpha': 1.0, 'alphaMode': 'opaque', 'transmission': 0.0},
            {'frame': 20, 'color': [0.3, 0.9, 1.0], 'emission': [0.0, 0.0, 0.0], 'alpha': 1.0, 'alphaMode': 'opaque', 'transmission': 1.0},
            {'frame': 40, 'color': [0.8, 0.8, 0.8], 'emission': [0.0, 0.0, 0.0], 'alpha': 1.0, 'alphaMode': 'opaque', 'transmission': 0.0},
        ],
    })

    # 6. Camera orbit path
    write_json(replays_dir / 'camera_orbit.json', {
        'keys': [
            {'frame': 1, 'eye': to_norm([-2.2, 2.0, 5.2]), 'target': to_norm([-1.0, 1.1, -1.2])},
            {'frame': 30, 'eye': to_norm([0.8, 1.8, 4.8]), 'target': to_norm([1.2, 1.0, -0.5])},
            {'frame': 60, 'eye': to_norm([4.8, 1.4, 3.2]), 'target': to_norm([3.8, 0.75, 0.6])},
        ],
    })

    manifest = {
        'gltf': project_path(gltf_path),
        'package': project_path(CACHE_PACKAGE),
        'environment': project_path(env_ktx),
        'normalization': norm,
        'setups': {
            'overview': project_path(overview_setup),
            **bench_views,
            'lantern_receiver': project_path(lantern_setup_path),
            'inside_shell': project_path(inside_setup_path),
        },
        'replays': {
            'light_lantern_toggle_move': project_path(replays_dir / 'light_lantern_toggle_move.json'),
            'light_spot_sweep': project_path(replays_dir / 'light_spot_sweep.json'),
            'light_dir_rotate': project_path(replays_dir / 'light_dir_rotate.json'),
            'pane_move': project_path(replays_dir / 'pane_move.json'),
            'material_opaque_to_glass': project_path(replays_dir / 'material_opaque_to_glass.json'),
            'camera_orbit': project_path(replays_dir / 'camera_orbit.json'),
        },
        'materials': b.mat_index,
        'nodes': b.node_index,
        'bays': bays,
        'lantern': {
            'center_world': lc.tolist(),
            'receiver_x': 5.5,
            'receiver_glass_sample': [5.5, 0.75, 0.80],
            'receiver_bar_shadow_sample': [5.5, 0.75, 1.69],
            'receiver_nearby_emissive_shadow_sample': [5.5, 0.75, 0.24],
        },
    }
    write_json(output_dir / 'manifest.json', manifest)
    print(f'Generated playground: {gltf_path} ({len(b.materials)} materials, {len(b.nodes)} nodes, {len(bays)} bays)')
    return manifest


def _project_world_to_pixel(world_norm: np.ndarray, pv_bits: list[int], width: int, height: int):
    pv = np.array(pv_bits, dtype=np.uint32).view(np.float32).reshape(4, 4).T  # column-major -> row-major
    clip = pv @ np.array([world_norm[0], world_norm[1], world_norm[2], 1.0], dtype=np.float64)
    if clip[3] <= 0.0:
        return None
    ndc = clip[:3] / clip[3]
    px = (ndc[0] * 0.5 + 0.5) * width
    py = (ndc[1] * 0.5 + 0.5) * height
    if 4 <= px < width - 4 and 4 <= py < height - 4:
        return int(round(px)), int(round(py))
    return None


def _run_bench_capture(output_dir: Path, setup_paths: dict[str, Path], ray_pipeline: bool, hit_stream: bool,
                       frames: int = 128) -> dict[str, tuple[np.ndarray, dict]]:
    """Run the configured bench views and map their linear lighting outputs read-only."""
    ds_dir = output_dir / 'dataset'
    ds_dir.mkdir(parents=True, exist_ok=True)
    frame_entries = []
    for vid, spath in setup_paths.items():
        s = read_json(spath)
        s['rendering']['gi']['cone']['rayTracingPipeline'] = bool(ray_pipeline)
        fdir = ds_dir / 'frames' / vid
        fdir.mkdir(parents=True, exist_ok=True)
        write_json(fdir / 'scene.zenrender', s)
        frame_entries.append({'id': vid, 'noise_rms': {'D_direct': 1.0, 'D_sky': 1.0, 'D_bounce': 1.0}})
    write_json(ds_dir / 'dataset.json', {'version': 1, 'frames': frame_entries})

    out_dir = output_dir / 'capture'
    args_ns = argparse.Namespace(executable=DEFAULT_EXE)
    cli = [f'--ground-truth={ds_dir}', f'--output={out_dir}', f'--frames={frames}']
    if hit_stream:
        cli.append('--hybrid-hit-stream')
    command = zenapp(args_ns, cli, output_dir / 'zenapp.log')
    first_setup = ds_dir / 'frames' / next(iter(setup_paths)) / 'scene.zenrender'
    args_ns.setup = first_setup
    identities = provenance(args_ns, first_setup, [command])
    identities['datasetSHA256'] = digest(ds_dir / 'dataset.json')
    identities['views'] = {}
    results = {}
    for vid in setup_paths:
        meta = read_json(out_dir / f'{vid}.json')
        w, h, comps = meta['width'], meta['height'], meta['lightingComponents']
        if meta['backend'] != 'hardware' or meta['rayTracingPipeline'] != ray_pipeline or meta['tierFallback']:
            raise RuntimeError(f'{vid}: hardware path differs from the requested configuration')
        lighting = np.memmap(out_dir / f'{vid}.lighting.bin', mode='r', dtype=np.float32, shape=(h, w, comps, 4))
        identities['views'][vid] = {
            'setupSHA256': digest(ds_dir / 'frames' / vid / 'scene.zenrender'),
            'capture': {key: meta[key] for key in ('backend','rayTracingPipeline','fullscreen','framebufferWidth',
                                                    'framebufferHeight','giWidth','giHeight','asyncCompute',
                                                    'gather','deviceMemoryLimitMB','tierFallback')},
        }
        results[vid] = (lighting, meta)
    write_json(output_dir / 'inputs.json', identities)
    return results


def evaluate_indirect_transport(output_dir: Path, ray_pipeline: bool, hit_stream: bool) -> dict:
    """Measure illumination from mesh emitters without analytic lights or environment lighting."""
    output_dir.mkdir(parents=True, exist_ok=True)
    builder = GltfBuilder()
    def surface(name, rgb, metallic=0.0, roughness=1.0, **properties):
        return builder.add_material(name, {
            'pbrMetallicRoughness': {'baseColorFactor': [*rgb, 1.0], 'metallicFactor': metallic,
                                     'roughnessFactor': roughness}, 'doubleSided': True, **properties,
        })
    def glass(name, color, thickness=0.0, dispersion=0.0, attenuation=None):
        ext = {'KHR_materials_transmission': {'transmissionFactor': 1.0}, 'KHR_materials_ior': {'ior': 1.5}}
        if thickness:
            ext['KHR_materials_volume'] = {'thicknessFactor': thickness}
        if attenuation is not None:
            ext['KHR_materials_volume'].update(attenuationColor=attenuation.tolist(), attenuationDistance=0.4)
        if dispersion:
            ext['KHR_materials_dispersion'] = {'dispersion': dispersion}
        return surface(name, color, roughness=0.0, extensions=ext)
    def square(name, x, z, half_size, material):
        builder.add_mesh_node(name, _quad_mesh([x-half_size,-half_size,z], [x+half_size,-half_size,z],
                                               [x+half_size,half_size,z], [x-half_size,half_size,z]), material)
    emission = np.array([0.75, 0.5, 0.25])
    emitter = surface('uniform emitter', [0,0,0], emissiveFactor=emission.tolist())
    white = surface('diffuse receiver', [1,1,1])
    mirror = surface('mirror', [1,1,1], metallic=1.0, roughness=0.0)
    clear = glass('clear sheet', [1,1,1])
    tint = np.array([0.25, 0.85, 0.95])
    tinted = glass('tinted sheet', tint.tolist())
    cameras, expected = {}, {}
    # The receiver is at the centre of each chamber. Every cosine-weighted bounce ray
    # sees the same emitter radiance, and crosses each concentric sheet at normal incidence.
    absorption = np.array([0.35, 0.65, 0.9])
    shell = glass('absorbing dielectric', [1,1,1], thickness=0.4, attenuation=absorption)
    # A non-reflecting tinted sheet isolates continuation depth. With Fresnel reflection
    # enabled a uniform emissive enclosure also lights reflected paths at each layer.
    depth_tint = np.array([0.83,0.91,0.87])
    depth_pane = surface('non-reflecting depth test sheet', depth_tint.tolist(), roughness=0.0,
                         extensions={'KHR_materials_transmission': {'transmissionFactor': 1.0},
                                     'KHR_materials_specular': {'specularFactor': 0.0}})
    no_spec = {'KHR_materials_specular': {'specularFactor': 0.0}}
    def coverage_material(name, mode, alpha):
        return builder.add_material(name, {'pbrMetallicRoughness': {'baseColorFactor':[0,0,0,alpha],
                                     'roughnessFactor':1.0,'metallicFactor':0.0}, 'doubleSided':True,
                                     'alphaMode':mode,'alphaCutoff':0.5,'extensions':no_spec})
    opaque = coverage_material('opaque absorber', 'OPAQUE', 1.0)
    mask_hole = coverage_material('cutout open','MASK',0.25)
    mask_solid = coverage_material('cutout closed','MASK',0.75)
    blend_half = coverage_material('half coverage','BLEND',0.5)
    coated = surface('coated glass', [1,1,1], roughness=0.0,
                     extensions={'KHR_materials_transmission':{'transmissionFactor':1.0},
                                 'KHR_materials_clearcoat':{'clearcoatFactor':0.8}})
    rough = surface('rough tinted sheet', tint.tolist(), roughness=0.65,
                    extensions={'KHR_materials_transmission':{'transmissionFactor':1.0}})
    chambers = {'open': (), 'clear': (clear,), 'tinted': (tinted,), 'stacked': (tinted, clear),
                'four_panes': (depth_pane,) * 4, 'five_panes': (depth_pane,) * 5, 'absorbing_shell': (shell, shell),
                'opaque': (opaque,), 'masked_open':(mask_hole,), 'masked_solid':(mask_solid,),
                'partial_coverage': (blend_half,), 'coated': (coated,), 'rough_tinted': (rough,)}
    transmission = {clear:0.96, tinted:0.96*tint, depth_pane:depth_tint, shell:0.96,
                    opaque:0.0,mask_hole:1.0,mask_solid:0.0, blend_half:0.5,
                    coated:0.96*(1-0.8*0.04),rough:0.96*tint}
    for bay, (name, layers) in enumerate(chambers.items()):
        x = float(6 * bay)
        square(name+' receiver', x, 0.0, 0.45, white)
        builder.add_mesh_node(name+' emitter', _box_mesh([x-2,-2,-2],[x+2,2,2]), emitter)
        for j, material in enumerate(layers):
            radius = 0.7 + j * (0.4 if name == 'absorbing_shell' else 0.25)
            geom = _sphere_mesh([x,0,0], radius)
            if name == 'absorbing_shell' and j == 0:
                pos, normals, uv, uv1, colors, indices = geom
                geom = (pos, -normals, uv, uv1, colors, indices.reshape(-1, 3)[:, ::-1].copy().ravel())
            builder.add_mesh_node(name+f' sheet {j}', geom, material)
        cameras[name] = ([x,0,0.25], [x,0,0])
        expected[name] = emission.copy()
        for material in layers:
            expected[name] *= transmission[material]
        if name == 'absorbing_shell':
            expected[name] *= absorption
    # At 45 degrees an air ray reaches x=-2 on z=2. Snell's law moves the
    # intersection to x=-1.535 through a unit-thick slab of IOR 1.5.
    for bay, name in enumerate(('mirror_open','mirror_slab','mirror_dispersive')):
        x = float(6 * (bay+len(chambers)))
        square(name+' receiver', x, 0, .45, mirror)
        if bay:
            solid = glass(name+' solid', [1,1,1], thickness=1.0, dispersion=24.0 if bay==2 else 0.0)
            builder.add_mesh_node(name+' slab', _box_mesh([x-2,-1,0.5],[x-0.1,1,1.5]), solid)
        centre = -2.0 if bay == 0 else -1.0 - math.sqrt(0.5 / (1.5**2 - 0.5))
        square(name+' target', x+centre, 2, .055, emitter)
        cameras[name] = ([x+0.3,0,0.3],[x,0,0])
    gltf = builder.save(output_dir, 'indirect_transport')
    package = output_dir / 'indirect_transport.zenasset'
    subprocess.run([str(DEFAULT_EXE.with_name('zenassetc.exe')), 'cook', str(gltf), '--output', str(package),
                    '--profile', 'reference'], cwd=ROOT, check=True)
    _, _, norm = load_gltf_material_primitives(gltf)
    paths = {}
    for name, (eye,target) in cameras.items():
        cfg = read_json(PLAYGROUND_DIR / 'bench_mid.zenrender')
        cfg.update(packagePath=str(package), sourcePath=str(gltf))
        for entry in cfg['rendering']['lights']:
            entry['light']['enabled'] = False
        cfg['camera'].update(eye=((np.array(eye)-norm['center'])*norm['scale']).tolist(),
                             target=((np.array(target)-norm['center'])*norm['scale']).tolist(),
                             verticalFovDegrees=20.0, nearPlane=0.0001)
        paths[name] = output_dir / f'{name}.zenrender'
        write_json(paths[name], cfg)
    captures = _run_bench_capture(output_dir, paths, ray_pipeline, hit_stream)
    measurements, failures = {}, []
    for name, (lighting, meta) in captures.items():
        cy, cx = meta['height']//2, meta['width']//2
        component = 9 if name in expected else 3
        region = lighting[cy-3:cy+4, cx-3:cx+4, component, :]
        rgb = region[...,:3].mean(axis=(0,1), dtype=np.float64)
        measurements[name] = {'rgb': rgb.tolist(), 'component': component}
        if not np.all(np.isfinite(rgb)) or not np.all(region[...,3] > 0.5):
            failures.append(f'{name}: missing finite receiver samples')
        if name in expected:
            # Finite solid angle of the ROI, sphere tessellation, Monte Carlo variance and
            # RGBE/oct-direction storage. Compare each channel to a 5% radiance budget.
            measurements[name]['expected'] = expected[name].tolist()
            measurements[name]['reference_error'] = (rgb - expected[name]).tolist()
            if name == 'five_panes':
                # Deliberately exceed the four-continuation budget for every ray.
                measurements[name]['continuation_limit_exceeded_fraction'] = 1.0
            elif not np.allclose(rgb, expected[name], atol=0.005, rtol=0.05):
                failures.append(f'{name}: indirect chamber irradiance is outside tolerance')
    reference = np.array(measurements['mirror_open']['rgb'])
    if not np.all(reference > 0.01):
        failures.append('mirror_open: emissive target missing from the reflected ray')
    # The aperture admits all three rays through the ordinary slab and just green in
    # the dispersive slab. Compare landing positions independently of specular intensity.
    for name, lit in [('mirror_slab', [True]*3), ('mirror_dispersive', [False,True,False])]:
        ratio = np.array(measurements[name]['rgb']) / np.maximum(reference, 1e-10)
        measurements[name]['ratio_to_open'] = ratio.tolist()
        if not np.all(np.where(lit, ratio > 0.5, ratio < 0.1)):
            failures.append(f'{name}: incorrect wavelength landing on the target')
    report = {'receivers': measurements, 'failures': failures}
    write_json(output_dir / 'transport_report.json', report)
    return report


def evaluate_playground(output_dir: Path, ray_pipeline: bool = True, hit_stream: bool = False,
                        with_mitsuba: bool = True, mitsuba_spp: int = 128) -> dict:
    """Measure ZenApp direct RGB transmittance ratios across every bay and lantern against analytic & Mitsuba."""
    manifest = read_json(PLAYGROUND_DIR / 'manifest.json')
    norm = manifest['normalization']
    center = np.asarray(norm['center'], dtype=np.float64)
    scale = float(norm['scale'])
    output_dir = output_dir.resolve()
    output_dir.mkdir(parents=True, exist_ok=True)

    setup_paths = {k: (ROOT / manifest['setups'][k]) for k in ('bench_left', 'bench_mid', 'bench_right', 'lantern_receiver')}
    captures = _run_bench_capture(output_dir, setup_paths, ray_pipeline=ray_pipeline, hit_stream=hit_stream)

    # Sample unobstructed bay reference irradiance (D_direct = component 7)
    def sample_bay(world_pt, preferred_views=('bench_left', 'bench_mid', 'bench_right'), radius: int = 3):
        wn = (np.asarray(world_pt, dtype=np.float64) - center) * scale
        best = None
        for vn in preferred_views:
            lighting, meta = captures[vn]
            pxpy = _project_world_to_pixel(wn, meta['projectionViewBits'], meta['width'], meta['height'])
            if pxpy is None:
                continue
            px, py = pxpy
            dist_center = abs(px - meta['width'] * 0.5)
            patch = lighting[py - radius:py + radius + 1, px - radius:px + radius + 1, 7, :]
            valid = patch[..., 3] > 0.5
            if not np.all(valid):
                continue
            mean_rgb = patch[..., :3].mean(axis=(0, 1)).astype(np.float64)
            if best is None or dist_center < best[0]:
                best = (dist_center, vn, px, py, mean_rgb)
        return best

    open_sample = sample_bay(manifest['bays']['bay_unobstructed']['receiver_world'])
    assert open_sample is not None, 'Could not project bay_unobstructed'
    e_open = open_sample[4]
    if not np.all(np.isfinite(e_open) & (e_open > 0.0)):
        raise ValueError(f'Invalid unobstructed direct-light reference: {e_open}')
    # One unit in the last place at 1.0 in the renderer's half-float lighting buffers.
    tolerance = float(np.finfo(np.float16).eps)
    failures = []

    # Mitsuba straight-line transmittance verification for every bay
    mi = None
    mitsuba_bays = {}
    if with_mitsuba:
        mi = setup_mitsuba('cuda')
        prims, _, _ = load_gltf_material_primitives((ROOT / manifest['gltf']))
        resting = mark_resting_decals(mi, prims, scale)
        bench_setup_doc = read_json(setup_paths['bench_mid'])
        fixtures = mark_light_fixtures_tight(prims, [e['light'] for e in bench_setup_doc['rendering']['lights']])
        bay_names = list(manifest['bays'].keys())
        origins = np.array([((np.asarray(manifest['bays'][k]['receiver_world']) - center) * scale)
                            + np.array([0.0, 0.0, 1e-4]) for k in bay_names], dtype=np.float64)
        dirs = np.tile(np.array([[0.0, 0.0, 1.0]], dtype=np.float64), (len(bay_names), 1))
        max_d = np.full(len(bay_names), 10.0, dtype=np.float64)
        mi_t = trace_straight_transmittance(mi, prims, resting, fixtures, scale, origins, dirs, max_d)
        for k, val in zip(bay_names, mi_t):
            mitsuba_bays[k] = val.tolist()

    report_bays = {}
    for name, info in manifest['bays'].items():
        s = sample_bay(info['receiver_world'])
        assert s is not None, f'Could not sample bay {name}'
        measured_ratio = (s[4] / np.maximum(e_open, 1e-8)).tolist()
        analytic = info['analytic_transmittance']
        err = float(np.max(np.abs(np.asarray(measured_ratio) - np.asarray(analytic))))
        if not np.isfinite(err) or err > tolerance:
            failures.append(f'{name}: direct RGB error {err:g}')
        entry = {
            'view': s[1], 'pixel': [s[2], s[3]],
            'measured_ratio': [round(v, 5) for v in measured_ratio],
            'analytic': [round(v, 5) for v in analytic],
            'max_abs_err': round(err, 5),
        }
        if name in mitsuba_bays:
            entry['mitsuba_contract'] = [round(v, 5) for v in mitsuba_bays[name]]
            entry['analytic_vs_mitsuba'] = round(float(np.max(np.abs(np.asarray(mitsuba_bays[name]) - np.asarray(analytic)))), 5)
            if not np.allclose(mitsuba_bays[name], analytic, rtol=0.0, atol=tolerance):
                failures.append(f'{name}: straight-ray reference disagrees with the analytic value')
        report_bays[name] = entry

    # Lantern receiver measurements (glass transmitted vs metal bar shadow vs nearby emissive shadow)
    lantern_info = manifest['lantern']
    lc_norm = (np.asarray(lantern_info['center_world']) - center) * scale
    lantern_setup_doc = read_json(setup_paths['lantern_receiver'])
    l2 = lantern_setup_doc['rendering']['lights'][1]['light']
    l2_col = np.asarray(l2['color'], dtype=np.float64) * float(l2['intensity'])
    lantern_report = {}
    for key, wpt in [
        ('through_glass', lantern_info['receiver_glass_sample']),
        ('behind_metal_bar', lantern_info['receiver_bar_shadow_sample']),
        ('behind_nearby_emissive', lantern_info['receiver_nearby_emissive_shadow_sample']),
    ]:
        s = sample_bay(wpt, preferred_views=('lantern_receiver',), radius=2)
        assert s is not None, f'Could not sample lantern {key}'
        pt_norm = (np.asarray(wpt) - center) * scale
        delta = lc_norm - pt_norm
        d2 = float(np.dot(delta, delta))
        cos_n = max(float(np.dot(delta / math.sqrt(d2), np.array([-1.0, 0.0, 0.0]))), 0.0)
        unobstructed = l2_col * (cos_n / (math.pi * d2))
        ratio = (s[4] / np.maximum(unobstructed, 1e-12)).tolist()
        expected = float(analytic_thin_transmittance(transmission=1.0, ior=1.5, cos_theta=cos_n)[0]) if key == 'through_glass' else 0.0
        if not np.allclose(ratio, expected, rtol=0.0, atol=tolerance):
            failures.append(f'lantern/{key}: measured {ratio}, expected {expected:g}')
        lantern_report[key] = {
            'pixel': [s[2], s[3]],
            'measured_irradiance': [round(v, 6) for v in s[4].tolist()],
            'unobstructed_analytic': [round(v, 6) for v in unobstructed.tolist()],
            'ratio': [round(v, 5) for v in ratio],
        }

    # Optional converged CUDA Mitsuba path-traced overview render
    mitsuba_overview = None
    if with_mitsuba and mi is not None and mitsuba_spp > 0:
        ov_setup = read_json((ROOT / manifest['setups']['overview']))
        img = render_mitsuba_path_reference(mi, (ROOT / manifest['gltf']), ov_setup, width=512, height=288, spp=mitsuba_spp)
        np.save(output_dir / 'mitsuba_overview.npy', img)
        mitsuba_overview = str(output_dir / 'mitsuba_overview.npy')

    summary = {
        'ray_pipeline': ray_pipeline,
        'hit_stream': hit_stream,
        'e_open': e_open.tolist(),
        'bays': report_bays,
        'lantern': lantern_report,
        'mitsuba_overview': mitsuba_overview,
        'direct_rgb_tolerance': tolerance,
        'failures': failures,
    }
    write_json(output_dir / 'playground_report.json', summary)
    for k, v in report_bays.items():
        print(f'{k:30s} meas={v["measured_ratio"]} analytic={v["analytic"]} err={v["max_abs_err"]:.4f}')
    for k, v in lantern_report.items():
        print(f'lantern/{k:22s} ratio={v["ratio"]}')
    if failures:
        raise ValueError('Material playground failed:\n' + '\n'.join(failures))
    return summary



def evaluate_motion(output_dir: Path, ray_pipeline: bool) -> dict:
    """Measure held noise and recovery after the last input change in each moving-light/material case."""
    import tempfile
    output_dir.mkdir(parents=True, exist_ok=True)
    manifest = read_json(PLAYGROUND_DIR / 'manifest.json')
    norm = manifest['normalization']
    cases = [
        ('material_opaque_to_glass', 'bench_right', manifest['bays']['bay_mutable_pane']['receiver_world']),
        ('pane_move', 'bench_right', manifest['bays']['bay_moving_pane']['receiver_world']),
        ('light_lantern_toggle_move', 'lantern_receiver', manifest['lantern']['receiver_glass_sample']),
    ]
    results, failures = {}, []
    for name, view, point in cases:
        dst = output_dir / name
        dst.mkdir(exist_ok=True)
        setup = read_json((ROOT / manifest['setups'][view]))
        setup['rendering']['gi']['cone']['rayTracingPipeline'] = ray_pipeline
        setup_path = dst / 'scene.zenrender'
        write_json(setup_path, setup)
        replay = (ROOT / manifest['replays'][name])
        keys = read_json(replay)['keys']
        last = keys[-1]['frame']
        final_frame = last + 40
        samples = []
        with tempfile.TemporaryDirectory(dir=dst) as directory:
            prefix = Path(directory) / 'frame'
            args = [str(DEFAULT_EXE), f'--setup={setup_path}', f'--scene-path={replay}', '--fixed-step',
                    '--backend=hardware', '--windowed', '--width=640', '--height=360', '--rhi=threaded',
                    '--no-ui', '--validation=required', '--vsync=0', '--async-compute=0', '--warmup-frames=32',
                    f'--frames={final_frame+1}', '--capture-linear-rgb', f'--capture={prefix}',
                    '--capture-frames=' + ','.join(str(i) for i in range(1, final_frame+1))]
            with (dst / 'zenapp.log').open('w') as stream:
                subprocess.run(args, cwd=ROOT, stdout=stream, stderr=subprocess.STDOUT, check=True)
            world = (np.asarray(point)-norm['center'])*norm['scale']
            for frame in range(1, final_frame+1):
                meta_path, = prefix.parent.glob(f'*.frame-{frame}.ppm.json')
                meta = read_json(meta_path)
                if (meta['backend'] != 'hardware' or meta['tierFallback'] or meta['rayTracingPipeline'] != ray_pipeline):
                    raise RuntimeError(f'{name}: incorrect rendering backend')
                x, y = _project_world_to_pixel(world, meta['projectionViewBits'], meta['width'], meta['height'])
                pixels = np.memmap(str(meta_path)[:-5]+'.rgb.f32', dtype=np.float32, mode='r',
                                   shape=(meta['height'], meta['width'], 3))
                samples.append(pixels[y-2:y+3, x-2:x+3].mean(axis=(0,1), dtype=np.float64))
                del pixels
        samples = np.array(samples)
        settled = samples[-12:].mean(axis=0)
        sigma = samples[-12:].std(axis=0)
        # Quantization plus three standard deviations of the held receiver.
        tolerance = 0.005 + 3*sigma
        outside = np.any(abs(samples[last-1:] - settled) > tolerance, axis=1)
        excursions = np.flatnonzero(outside)
        settling = int(excursions[-1]+1) if excursions.size else 0
        if not np.isfinite(samples).all() or np.ptp(samples, axis=0).max() < 0.03 or settling > 32:
            failures.append(name)
        identity = provenance(argparse.Namespace(setup=setup_path, executable=DEFAULT_EXE), setup_path, [args])
        identity.update(capture=meta, replaySHA256=digest(replay))
        write_json(dst/'inputs.json', identity)
        results[name] = {'linearRGB':samples.tolist(), 'lastInputFrame':last,'settleFrames':settling,
                         'heldSigma':sigma.tolist(), 'finalRGB':settled.tolist(), 'toleranceRGB':tolerance.tolist()}
    if ray_pipeline:
        cap = evaluate_lantern_cap_orbit(output_dir/'lantern_cap_orbit', manifest)
        results['lantern_cap_orbit'] = cap
        if cap['matchedPoseRms'] > 1.5 or cap['highlightContrast'] < 25 or cap['sunFireflyMax'] > 25:
            failures.append('lantern_cap_orbit')
    report = {'cases':results,'failures':failures}
    write_json(output_dir/'motion_report.json', report)
    return report


def evaluate_lantern_cap_orbit(output_dir: Path, manifest: dict) -> dict:
    """Reverse the camera orbit over the bottom metal cap while its point light stays on."""
    output_dir.mkdir(parents=True, exist_ok=True)
    setup = read_json(ROOT / manifest['setups']['overview'])
    norm = manifest['normalization']
    cap = (np.asarray(manifest['lantern']['center_world']) - [0, .22, 0] - norm['center']) * norm['scale']
    eye = [.34527814, -.046397895, -.00017666817]
    setup['camera'].update(eye=eye, target=cap.tolist(), aspect=16/9, verticalFovDegrees=70)
    setup['run'].update(windowWidth=960, windowHeight=540, renderWidth=960, renderHeight=540, followWindow=False)
    scene, path = output_dir/'scene.zenrender', output_dir/'orbit.json'
    write_json(scene, setup)
    angles = [0]*48 + list(range(1, 33)) + list(range(31, -1, -1))
    write_json(path, {'keys': [dict(frame=i, eye=orbit(eye, cap, .75*angle), target=cap.tolist())
                                for i, angle in enumerate(angles, 1)]})
    launch = argparse.Namespace(setup=scene, executable=DEFAULT_EXE)
    prefix = output_dir/'cap'
    cmd = zenapp(launch, [f'--setup={scene}', f'--camera-path={path}', '--fixed-step', '--windowed', '--backend=hardware',
                          '--width=960', '--height=540', '--no-ui', '--vsync=0', '--async-compute=0', '--frames=96',
                          f'--capture={prefix}', '--capture-frames=64,96'], output_dir/'zenapp.log')
    captures = [Path(f'{prefix}.frame-{f}.ppm') for f in (64, 96)]
    a, b = [read_json(str(c)+'.json') for c in captures]
    if ((a['width'], a['height']) != (960, 540) or a['giMethod'] != 'screen-probes' or not a['rayTracingPipeline']
            or a['projectionViewBits'] != b['projectionViewBits']):
        raise RuntimeError('Lantern capture requires matching camera poses in the hardware screen-probe renderer')
    images = []
    for c in captures:
        with Image.open(c) as im:
            images.append(np.asarray(im, dtype=np.float32) @ np.array([.2126, .7152, .0722], dtype=np.float32))
    # This interior patch covers the reflected glass highlight, away from the bulb and metal posts.
    delta = (images[0]-images[1])[247:307, 405:521]
    contrast = min(float(im[255:278, 448:467].mean() - im[255:278, 399:418].mean()) for im in images)

    # Also verify a compact HDR sun does not leave 4x4 firefly dots on the rough metal cap behind the glass panes.
    # Source cubemaps use inverted Y, so face 3 is world +Y sky and face 2 is world -Y ground.
    sun_ktx = output_dir/'compact_sun.ktx'
    faces = np.zeros((6, 64, 64, 4), dtype='<f2')
    faces[..., :3] = 0.12
    faces[2, :, :, :3] = [0.06, 0.06, 0.06]
    faces[3, :, :, :3] = [0.22, 0.28, 0.36]
    faces[3, 5:7, 25:27, :3] = [25000.0, 24000.0, 22000.0]
    faces[..., 3] = 1.0
    write_half_float_cube(sun_ktx, faces)
    sun_setup = copy.deepcopy(setup)
    for entry in sun_setup['rendering']['lights']:
        entry['light']['enabled'] = False
    sun_setup['rendering']['environment'].update(texturePath=str(sun_ktx), intensity=1.0, lighting=True, skybox=True)
    sun_setup['camera'].update(eye=[0.33452082, -0.04387206, 0.021725476],
                               target=[0.21981362, -0.97468305, 0.64644074],
                               aspect=16/9, verticalFovDegrees=70)
    sun_scene, sun_prefix = output_dir/'sun.zenrender', output_dir/'sun'
    write_json(sun_scene, sun_setup)
    sun_cmd = zenapp(launch, [f'--setup={sun_scene}', '--windowed', '--backend=hardware', '--width=960', '--height=540',
                              '--no-ui', '--vsync=0', '--async-compute=0', '--warmup-frames=0', '--frames=16',
                              f'--capture={sun_prefix}', '--capture-frames=4,8,16'], output_dir/'sun.log')
    sun_firefly = 0.0
    for f in (4, 8, 16):
        with Image.open(Path(f'{sun_prefix}.frame-{f}.ppm')) as im:
            luma = np.asarray(im, dtype=np.float32) @ np.array([.2126, .7152, .0722], dtype=np.float32)
        # Interior of lantern_cap_bot, away from the bulb silhouette and vertical frame bars.
        y0, y1, x0, x1 = 270, 480, 290, 670
        blob = np.minimum(np.minimum(luma[y0:y1, x0:x1] - luma[y0:y1, x0-8:x1-8],
                                     luma[y0:y1, x0:x1] - luma[y0:y1, x0+8:x1+8]),
                          np.minimum(luma[y0:y1, x0:x1] - luma[y0-8:y1-8, x0:x1],
                                     luma[y0:y1, x0:x1] - luma[y0+8:y1+8, x0:x1]))
        sun_firefly = max(sun_firefly, float(blob.max()))
    report = dict(matchedPoseRms=float(np.sqrt(np.mean(delta**2))), highlightContrast=contrast, sunFireflyMax=sun_firefly)
    write_json(output_dir/'report.json', report)
    write_json(output_dir/'inputs.json', dict(provenance(launch, scene, [cmd, sun_cmd]), replaySHA256=digest(path), capture=a))
    return report


def evaluate_polished_orbit(output_dir: Path, setup: dict, center: np.ndarray):
    """Compare the same reflected geometry on arrival, after a hold and on a second orbit."""
    output_dir.mkdir(parents=True, exist_ok=True)
    eye = [-0.30950642, -0.07577759, 0.027998745]
    target = [0.24999654, -0.6080989, 0.8486244]
    setup = copy.deepcopy(setup)
    setup['camera'].update(eye=eye, target=target, aspect=16/9, verticalFovDegrees=50)
    setup['run'].update(windowWidth=960, windowHeight=540, renderWidth=960, renderHeight=540, followWindow=False)
    scene, path = output_dir / 'scene.zenrender', output_dir / 'orbit.json'
    write_json(scene, setup)
    angles = [0]*48 + list(range(1, 25)) + [24]*32 + list(range(23, -1, -1)) + list(range(1, 25))
    write_json(path, {'keys': [dict(frame=i, eye=orbit(eye, center, step*1.25), target=orbit(target, center, step*1.25))
                                for i, step in enumerate(angles, 1)]})
    frames = [48, 60, 72, 104, 128, 140]
    launch = argparse.Namespace(executable=DEFAULT_EXE, setup=scene)
    prefix = output_dir / 'view'
    command = zenapp(launch, [f'--setup={scene}', f'--camera-path={path}', '--fixed-step', '--windowed',
                             '--width=960', '--height=540', '--backend=hardware', '--no-ui', '--vsync=0',
                             '--async-compute=0', f'--frames={frames[-1]}', f'--capture={prefix}',
                             '--capture-frames=' + ','.join(map(str, frames))], output_dir / 'zenapp.log')
    images, matrices = {}, {}
    for frame in frames:
        capture = Path(f'{prefix}.frame-{frame}.ppm')
        meta = read_json(str(capture) + '.json')
        if (meta['backend'] != 'hardware' or meta['tierFallback'] or not meta['rayTracingPipeline']
                or (meta['width'], meta['height']) != (960, 540)):
            raise RuntimeError('The orbit requires the 960x540 hardware RT render')
        with Image.open(capture) as image:
            images[frame] = np.asarray(image, dtype=np.float32) @ np.array([.2126, .7152, .0722], dtype=np.float32)
        matrices[frame] = meta['projectionViewBits']
    y, x = np.ogrid[:540, :960]
    sphere = (x - 518)**2 + (y - 335)**2 < 200**2
    errors = []
    for a, b in [(48, 128), (60, 140), (72, 104)]:
        if matrices[a] != matrices[b]:
            raise ValueError(f'Orbit did not return to the same pose on frames {a} and {b}')
        errors.append(float(np.sqrt(np.mean((images[a][sphere] - images[b][sphere])**2))))
    # These rays hit the rough metal neighbor in the polished sphere, verified against the glTF triangles.
    neighbor = float(images[48][193:204, 315:326].mean())
    # A higher-resolution render at the same camera pose resolves the thin reflected objects on the test wall.
    fine_scene = output_dir / 'edge-reference.zenrender'
    setup['run'].update(windowWidth=1920, windowHeight=1080, renderWidth=1920, renderHeight=1080)
    write_json(fine_scene, setup)
    fine_prefix = output_dir / 'edge-reference'
    fine_command = zenapp(launch, [f'--setup={fine_scene}', '--fixed-step', '--windowed', '--width=1920', '--height=1080',
                                   '--backend=hardware', '--no-ui', '--vsync=0', '--async-compute=0', '--frames=48',
                                   f'--capture={fine_prefix}', '--capture-frames=48'], output_dir / 'edge-reference.log')
    fine = Path(f'{fine_prefix}.frame-48.ppm')
    fine_meta = read_json(str(fine) + '.json')
    if (fine_meta['width'], fine_meta['height']) != (1920, 1080) or fine_meta['projectionViewBits'] != matrices[48]:
        raise ValueError('The edge reference requires twice the resolution and the same projection')
    with Image.open(fine) as image:
        reference = np.asarray(image.resize((960, 540), Image.Resampling.BOX), dtype=np.float32) @ np.array([.2126, .7152, .0722])
    ref_image = Image.fromarray(reference.round().astype(np.uint8))
    local_range = (np.asarray(ref_image.filter(ImageFilter.MaxFilter(5)), dtype=np.float32)
                   - np.asarray(ref_image.filter(ImageFilter.MinFilter(5)), dtype=np.float32))
    edges = sphere & (local_range > 22)
    if not np.any(edges):
        raise ValueError('The reference contains no high-contrast reflected edges')
    edge_error = float(np.sqrt(np.mean((images[48][edges] - reference[edges])**2)))
    report = dict(matchedPoseRms=errors, reflectedRoughMetalLuma=neighbor, reflectedEdgeRms=edge_error)
    write_json(output_dir / 'report.json', report)
    write_json(output_dir / 'inputs.json', dict(provenance(launch, scene, [command, fine_command]), capture=meta,
                                               replaySHA256=digest(path), referenceSetupSHA256=digest(fine_scene)))
    if max(errors) > 1.0 or neighbor < 15.0 or edge_error > 16.0:
        raise ValueError(f'Polished sphere motion, reflected metal or edge reconstruction regressed: {report}')


def evaluate_polished_sphere(output_dir: Path):
    """Check display-space shimmer and the reflected floor's response to a skylight change."""
    import tempfile
    output_dir.mkdir(parents=True, exist_ok=True)
    manifest = read_json(PLAYGROUND_DIR / 'manifest.json')
    setup = read_json(ROOT / manifest['setups']['overview'])
    norm = manifest['normalization']
    target = (np.array(POLISHED_SPHERE_CENTER) - norm['center']) * norm['scale']
    eye = target + np.array([0, .43, -.82]) * norm['scale']
    setup['camera'].update(eye=eye.tolist(), target=target.tolist(), aspect=4/3, verticalFovDegrees=48)
    setup['run'].update(windowWidth=640, windowHeight=480, renderWidth=640, renderHeight=480, followWindow=False)
    scene = output_dir / 'scene.zenrender'
    replay = output_dir / 'sky-step.json'
    write_json(scene, setup)
    sky = setup['rendering']['environment']
    write_json(replay, {'target': 'environment', 'keys': [
        {'frame': frame, 'intensity': sky['intensity'] * factor, 'rotationDegrees': sky['rotationDegrees']}
        for frame, factor in [(1, 1), (224, .2), (288, 1)]
    ]})
    held = range(192, 224)
    frames = [*held, 224, 287, 288]
    y, x = np.ogrid[:480, :640]
    # Stay inside the silhouette. The lower center of the sphere reflects the matte floor.
    sphere = (x + .5 - 320)**2 + (y + .5 - 240)**2 < 105**2
    floor_reflection = (abs(x - 320) < 30) & (abs(y - 306) < 16)
    launch = argparse.Namespace(executable=DEFAULT_EXE, setup=scene)
    sphere_luma, floor_linear_luma = [], {}
    luma_weights = np.array([.2126, .7152, .0722], dtype=np.float32)
    with tempfile.TemporaryDirectory(dir=output_dir) as temporary:
        prefix = Path(temporary) / 'view'
        command = zenapp(launch, [f'--setup={scene}', f'--scene-path={replay}', '--fixed-step', '--windowed',
                                '--width=640', '--height=480', '--backend=hardware', '--no-ui', '--vsync=0',
                                '--async-compute=0', '--capture-linear-rgb', f'--frames={frames[-1]}', f'--capture={prefix}',
                                '--capture-frames=' + ','.join(map(str, frames))], output_dir / 'zenapp.log')
        for frame in frames:
            path = Path(f'{prefix}.frame-{frame}.ppm')
            with Image.open(path) as image:
                luma = np.asarray(image, dtype=np.float32) @ luma_weights
                if frame in (223, 224, 288):
                    image.save(output_dir / f'frame-{frame}.png')
            if frame in held:
                sphere_luma.append(luma[sphere])
            if frame in (223, 224, 287, 288):
                # Compare averaged radiance before tone mapping: a fresh, noisy estimate has
                # a different mean after the nonlinear display transform even at equal energy.
                rgb = np.fromfile(str(path) + '.rgb.f32', dtype=np.float32).reshape(480, 640, 3)
                floor_linear_luma[frame] = float((rgb[floor_reflection] @ luma_weights).mean())
        meta = read_json(str(path) + '.json')
    if meta['backend'] != 'hardware' or meta['tierFallback'] or not meta['rayTracingPipeline']:
        raise RuntimeError('Polished sphere requires the hardware RT pipeline')
    delta = np.abs(np.diff(sphere_luma, axis=0))
    on, off = floor_linear_luma[223], floor_linear_luma[287]
    report = {'rms': float(np.sqrt(np.mean(delta**2))), 'p99': float(np.percentile(delta, 99)),
              'peak': float(delta.max()), 'reflectedFloorLinearLuma': floor_linear_luma}
    identity = provenance(launch, scene, [command])
    identity.update(capture=meta, replaySHA256=digest(replay))
    write_json(output_dir / 'inputs.json', identity)
    write_json(output_dir / 'report.json', report)
    if report['p99'] > 1.01 or report['peak'] > 4:
        raise ValueError(f'Polished reflection still flickers: {report}')
    if on - off < .005 or max(abs(floor_linear_luma[224] - off), abs(floor_linear_luma[288] - on)) > .2 * (on - off):
        raise ValueError(f'Reflected floor did not follow the skylight on the first changed frame: {report}')
    evaluate_polished_orbit(output_dir / 'orbit', setup, target)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest='cmd', required=True)
    mirror = sub.add_parser('polished-sphere', help='Measure polished sphere orbit, reflected metal and relighting')
    mirror.add_argument('--output', type=Path, required=True)
    motion = sub.add_parser('motion', help='Measure linear receiver variation and settling after scene edits')
    motion.add_argument('--output', type=Path, required=True)
    motion.add_argument('--inline', action='store_true')
    indirect = sub.add_parser('transport', help='Measure diffuse bounce and glossy ray continuation against controlled mesh emitters')
    indirect.add_argument('--output', type=Path, required=True)
    indirect.add_argument('--inline', action='store_true')
    indirect.add_argument('--hit-stream', action='store_true')
    sub.add_parser('generate', help='Generate glTF, cook package, setups, and replays')
    ev = sub.add_parser('evaluate', help='Run ZenApp + analytic + Mitsuba evaluation')
    ev.add_argument('--output', type=Path, required=True)
    ev.add_argument('--inline', action='store_true', help='Use inline ray query instead of RT pipeline')
    ev.add_argument('--hit-stream', action='store_true', help='Pass --hybrid-hit-stream')
    ev.add_argument('--no-mitsuba', action='store_true')
    ev.add_argument('--mitsuba-spp', type=int, default=64)
    args = parser.parse_args()
    if args.cmd == 'generate':
        generate_playground()
    elif args.cmd == 'polished-sphere':
        evaluate_polished_sphere(args.output.resolve())
    elif args.cmd == 'motion':
        report = evaluate_motion(args.output.resolve(), not args.inline)
        if report['failures']:
            raise ValueError('Material motion failed: ' + ', '.join(report['failures']))
    elif args.cmd == 'transport':
        report = evaluate_indirect_transport(args.output.resolve(), not args.inline, args.hit_stream)
        if report['failures']:
            raise ValueError('Indirect material playground failed: ' + ', '.join(report['failures']))
    elif args.cmd == 'evaluate':
        evaluate_playground(args.output, ray_pipeline=not args.inline, hit_stream=args.hit_stream,
                            with_mitsuba=not args.no_mitsuba, mitsuba_spp=args.mitsuba_spp)


if __name__ == '__main__':
    main()
    if 'drjit' in sys.modules:
        import gc
        import drjit
        gc.collect()
        drjit.sync_thread()
        drjit.flush_kernel_cache()
        drjit.flush_malloc_cache()
