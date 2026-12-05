"""Independent CUDA Mitsuba 3 material-aware transmittance and path-traced reference.

Implements the physical contract documented in Doc/HybridGI/MaterialPlaygroundContract.md
without sharing shader or traversal code with ZenEngine:
1. Analytic closed-form transmittance formulas matching the contract.
2. Independent Mitsuba 3 CUDA straight-line RGB transmittance tracer across thin-walled
   (1 interface), closed-volume (entry+exit + Beer-Lambert), alpha-mask, freestanding
   alpha-blend, resting coplanar decal exclusion, and per-instance bulb fixture exclusion.
3. Converged CUDA Mitsuba 3 path-traced reference (native Mitsuba `path` integrator with
   Mitsuba BSDFs: diffuse, roughconductor, dielectric, roughdielectric, thindielectric,
   principled, mask, blendbsdf+null) for multi-bounce GI, scattering, rough refraction,
   reflections, nested shells, and lantern illumination.
"""
from __future__ import annotations

import base64
import io
import json
import math
from pathlib import Path
from urllib.parse import unquote
from urllib.request import url2pathname

import numpy as np
from PIL import Image


def schlick_fresnel(cos_theta: float, ior: float, specular_weight: float = 1.0,
                    specular_color=(1.0, 1.0, 1.0)) -> np.ndarray:
    cos_theta = float(np.clip(cos_theta, 0.0, 1.0))
    sc = np.asarray(specular_color, dtype=np.float64)
    if ior == 0.0:
        f0 = np.minimum(sc, 1.0) * specular_weight
        f90 = f0
    else:
        ior = max(float(ior), 1.0)
        diel_f0 = ((ior - 1.0) / (ior + 1.0)) ** 2
        f0 = np.minimum(diel_f0 * sc, 1.0) * specular_weight
        f90 = np.full(3, float(specular_weight), dtype=np.float64)
    return f0 + (f90 - f0) * ((1.0 - cos_theta) ** 5)


def analytic_thin_transmittance(
    base_color=(1.0, 1.0, 1.0),
    alpha: float = 1.0,
    alpha_mode: str = 'OPAQUE',
    alpha_cutoff: float = 0.5,
    transmission: float = 0.0,
    metallic: float = 0.0,
    ior: float = 1.5,
    cos_theta: float = 1.0,
    specular_weight: float = 1.0,
    specular_color=(1.0, 1.0, 1.0),
    clearcoat: float = 0.0,
) -> np.ndarray:
    if alpha_mode == 'MASK':
        c = 1.0 if alpha >= alpha_cutoff else 0.0
    elif alpha_mode == 'BLEND':
        c = float(np.clip(alpha, 0.0, 1.0))
    else:
        c = 1.0
    if c <= 0.0:
        return np.ones(3, dtype=np.float64)
    fresnel = schlick_fresnel(cos_theta, ior, specular_weight, specular_color)
    coat_f = 0.04 + 0.96 * ((1.0 - float(np.clip(cos_theta, 0.0, 1.0))) ** 5)
    t_coat = 1.0 - clearcoat * coat_f
    optical = transmission * (1.0 - metallic) * np.asarray(base_color, dtype=np.float64) * (1.0 - fresnel) * t_coat
    return np.clip((1.0 - c) + c * optical, 0.0, 1.0)


def analytic_volume_transmittance(
    thickness_world: float,
    attenuation_color=(1.0, 1.0, 1.0),
    attenuation_distance: float = float('inf'),
    base_color=(1.0, 1.0, 1.0),
    transmission: float = 1.0,
    metallic: float = 0.0,
    ior: float = 1.5,
    cos_theta: float = 1.0,
    interfaces: int = 2,
    specular_weight: float = 1.0,
    specular_color=(1.0, 1.0, 1.0),
    clearcoat: float = 0.0,
) -> np.ndarray:
    fresnel = schlick_fresnel(cos_theta, ior, specular_weight, specular_color)
    coat_f = 0.04 + 0.96 * ((1.0 - float(np.clip(cos_theta, 0.0, 1.0))) ** 5)
    t_coat = 1.0 - clearcoat * coat_f
    surface = np.sqrt(transmission * (1.0 - metallic) * np.asarray(base_color, dtype=np.float64))
    iface = (surface * (1.0 - fresnel) * t_coat) ** interfaces
    if math.isfinite(attenuation_distance) and attenuation_distance > 0.0:
        att = np.power(np.maximum(np.asarray(attenuation_color, dtype=np.float64), 1e-6),
                       thickness_world / attenuation_distance)
    else:
        att = np.ones(3, dtype=np.float64)
    return np.clip(iface * att, 0.0, 1.0)


def _decode_uri(base_dir: Path, uri: str) -> bytes:
    if uri.startswith('data:'):
        return base64.b64decode(uri.split(',', 1)[1])
    if uri.startswith('file:'):
        return Path(url2pathname(uri.removeprefix('file:'))).read_bytes()
    return (base_dir / unquote(uri)).read_bytes()


def _node_matrix(node: dict) -> np.ndarray:
    if 'matrix' in node:
        return np.array(node['matrix'], dtype=np.float64).reshape(4, 4).T
    x, y, z, w = node.get('rotation', [0.0, 0.0, 0.0, 1.0])
    m = np.eye(4, dtype=np.float64)
    m[:3, :3] = [
        [1 - 2 * (y * y + z * z), 2 * (x * y - z * w), 2 * (x * z + y * w)],
        [2 * (x * y + z * w), 1 - 2 * (x * x + z * z), 2 * (y * z - x * w)],
        [2 * (x * z - y * w), 2 * (y * z + x * w), 1 - 2 * (x * x + y * y)],
    ]
    m[:3, :3] *= np.asarray(node.get('scale', [1.0, 1.0, 1.0]), dtype=np.float64)[None, :]
    m[:3, 3] = np.asarray(node.get('translation', [0.0, 0.0, 0.0]), dtype=np.float64)
    return m


def load_gltf_material_primitives(gltf_path: Path):
    """Parse a glTF scene into normalized world-space primitives with full material metadata."""
    gltf_path = Path(gltf_path)
    doc = json.loads(gltf_path.read_text(encoding='utf-8'))
    buffers = [_decode_uri(gltf_path.parent, b['uri']) for b in doc.get('buffers', [])]

    def accessor(index: int) -> np.ndarray:
        a = doc['accessors'][index]
        view = doc['bufferViews'][a['bufferView']]
        dtype = np.dtype({5120: 'i1', 5121: 'u1', 5122: '<i2', 5123: '<u2', 5125: '<u4', 5126: '<f4'}[a['componentType']])
        width = {'SCALAR': 1, 'VEC2': 2, 'VEC3': 3, 'VEC4': 4}[a['type']]
        out = np.ndarray(
            (a['count'], width), dtype,
            buffer=buffers[view['buffer']],
            offset=view.get('byteOffset', 0) + a.get('byteOffset', 0),
            strides=(view.get('byteStride', width * dtype.itemsize), dtype.itemsize),
        ).astype(np.float64)
        if a.get('normalized'):
            out = np.maximum(-1.0, out / np.iinfo(dtype).max)
        return out

    def load_image(tex_info: dict | None, srgb: bool) -> np.ndarray | None:
        if not tex_info:
            return None
        tex = doc['textures'][tex_info['index']]
        img = doc['images'][tex['source']]
        if 'uri' in img:
            raw = _decode_uri(gltf_path.parent, img['uri'])
        else:
            v = doc['bufferViews'][img['bufferView']]
            raw = buffers[v['buffer']][v.get('byteOffset', 0):v.get('byteOffset', 0) + v['byteLength']]
        rgba = np.asarray(Image.open(io.BytesIO(raw)).convert('RGBA'), dtype=np.float32) / 255.0
        if srgb:
            rgb = rgba[..., :3]
            rgba[..., :3] = np.where(rgb <= 0.04045, rgb / 12.92, ((rgb + 0.055) / 1.055) ** 2.4)
        return rgba

    def extract_uv(tex_info: dict | None, attributes: dict, count: int) -> np.ndarray:
        if not tex_info:
            return np.zeros((count, 2), dtype=np.float64)
        tr = tex_info.get('extensions', {}).get('KHR_texture_transform', {})
        channel = tr.get('texCoord', tex_info.get('texCoord', 0))
        key = f'TEXCOORD_{channel}'
        uv = accessor(attributes[key]) if key in attributes else np.zeros((count, 2), dtype=np.float64)
        c, s = math.cos(tr.get('rotation', 0.0)), math.sin(tr.get('rotation', 0.0))
        scale = np.asarray(tr.get('scale', [1.0, 1.0]), dtype=np.float64)
        offset = np.asarray(tr.get('offset', [0.0, 0.0]), dtype=np.float64)
        return (uv * scale) @ np.array([[c, s], [-s, c]]) + offset

    materials_raw = doc.get('materials', [])
    materials = []
    for idx, m in enumerate(materials_raw):
        pbr = m.get('pbrMetallicRoughness', {})
        ext = m.get('extensions', {})
        sg = ext.get('KHR_materials_pbrSpecularGlossiness')
        base_factor = list(sg.get('diffuseFactor', [1, 1, 1, 1])) if sg else list(pbr.get('baseColorFactor', [1, 1, 1, 1]))
        base_tex = sg.get('diffuseTexture') if sg else pbr.get('baseColorTexture')
        spec_ext = ext.get('KHR_materials_specular', {})
        trans_ext = ext.get('KHR_materials_transmission', {})
        vol_ext = ext.get('KHR_materials_volume', {})
        cc_ext = ext.get('KHR_materials_clearcoat', {})
        dt_ext = ext.get('KHR_materials_diffuse_transmission', {})
        em_str = ext.get('KHR_materials_emissive_strength', {}).get('emissiveStrength', 1.0)
        materials.append(dict(
            index=idx,
            name=m.get('name', f'mat_{idx}'),
            alpha_mode=m.get('alphaMode', 'OPAQUE'),
            alpha_cutoff=float(m.get('alphaCutoff', 0.5)),
            double_sided=bool(m.get('doubleSided', False)),
            unlit='KHR_materials_unlit' in ext,
            base_color=np.asarray(base_factor[:3], dtype=np.float64),
            alpha=float(base_factor[3]),
            metallic=0.0 if sg else float(pbr.get('metallicFactor', 1.0)),
            roughness=(1.0 - float(sg.get('glossinessFactor', 1.0))) if sg else float(pbr.get('roughnessFactor', 1.0)),
            emissive=np.asarray(m.get('emissiveFactor', [0, 0, 0]), dtype=np.float64) * float(em_str),
            ior=float(ext.get('KHR_materials_ior', {}).get('ior', 1.5)),
            specular_weight=float(spec_ext.get('specularFactor', 1.0)),
            specular_color=np.asarray(spec_ext.get('specularColorFactor', [1, 1, 1]), dtype=np.float64),
            transmission=float(trans_ext.get('transmissionFactor', 0.0)),
            thickness=float(vol_ext.get('thicknessFactor', 0.0)),
            attenuation_distance=float(vol_ext.get('attenuationDistance', float('inf'))),
            attenuation_color=np.asarray(vol_ext.get('attenuationColor', [1, 1, 1]), dtype=np.float64),
            clearcoat=float(cc_ext.get('clearcoatFactor', 0.0)),
            clearcoat_roughness=float(cc_ext.get('clearcoatRoughnessFactor', 0.0)),
            diffuse_transmission=float(dt_ext.get('diffuseTransmissionFactor', 0.0)),
            diffuse_transmission_color=np.asarray(dt_ext.get('diffuseTransmissionColorFactor', [1, 1, 1]), dtype=np.float64),
            base_tex_info=base_tex,
            base_image=load_image(base_tex, srgb=True),
            trans_tex_info=trans_ext.get('transmissionTexture'),
            trans_image=load_image(trans_ext.get('transmissionTexture'), srgb=False),
            mr_tex_info=pbr.get('metallicRoughnessTexture'),
            mr_image=load_image(pbr.get('metallicRoughnessTexture'), srgb=False),
        ))

    primitives = []

    def visit(node_index: int, parent: np.ndarray):
        node = doc['nodes'][node_index]
        world = parent @ _node_matrix(node)
        if 'mesh' in node:
            lin = world[:3, :3]
            nmat = np.linalg.inv(lin).T
            flip = np.linalg.det(lin) < 0.0
            for prim_idx, prim in enumerate(doc['meshes'][node['mesh']]['primitives']):
                attrs = prim['attributes']
                pos = accessor(attrs['POSITION']) @ lin.T + world[:3, 3]
                faces = (accessor(prim['indices']).astype(np.uint32).reshape(-1, 3) if 'indices' in prim
                         else np.arange(len(pos), dtype=np.uint32).reshape(-1, 3))
                if flip:
                    faces = faces[:, ::-1].copy()
                normals = None
                if 'NORMAL' in attrs:
                    normals = accessor(attrs['NORMAL']) @ nmat.T
                    normals /= np.maximum(np.linalg.norm(normals, axis=1, keepdims=True), 1e-20)
                mat_idx = prim.get('material', -1)
                mat = materials[mat_idx] if mat_idx >= 0 else None
                uv = extract_uv(mat['base_tex_info'] if mat else None, attrs, len(pos))
                trans_uv = extract_uv(mat['trans_tex_info'] if mat else None, attrs, len(pos))
                vcol = np.ones((len(pos), 4), dtype=np.float64)
                if 'COLOR_0' in attrs:
                    c = accessor(attrs['COLOR_0'])
                    vcol[:, :c.shape[1]] = c
                primitives.append(dict(
                    node_name=node.get('name', f'node_{node_index}'),
                    mesh=node['mesh'],
                    primitive=prim_idx,
                    material_index=mat_idx,
                    material=mat,
                    positions=pos,
                    normals=normals,
                    faces=faces,
                    uv=uv,
                    trans_uv=trans_uv,
                    vertex_color=vcol,
                ))
        for child in node.get('children', []):
            visit(child, world)

    for root in doc['scenes'][doc.get('scene', 0)]['nodes']:
        visit(root, np.eye(4, dtype=np.float64))

    all_pos = np.concatenate([p['positions'][p['faces'].ravel()] for p in primitives])
    lo, hi = all_pos.min(axis=0), all_pos.max(axis=0)
    center = (lo + hi) * 0.5
    extent = float(np.max(hi - lo))
    scale = 1.0 / extent
    for p in primitives:
        p['positions'] = (p['positions'] - center) * scale

    return primitives, materials, dict(center=center.tolist(), scale=scale, extent=extent)


def _sample_bilinear(image: np.ndarray, uv: np.ndarray) -> np.ndarray:
    h, w, _ = image.shape
    u = np.mod(uv[0], 1.0) * w - 0.5
    v = np.mod(uv[1], 1.0) * h - 0.5
    x0 = int(math.floor(u)) % w
    y0 = int(math.floor(v)) % h
    x1 = (x0 + 1) % w
    y1 = (y0 + 1) % h
    fx = u - math.floor(u)
    fy = v - math.floor(v)
    c00 = image[y0, x0]
    c10 = image[y0, x1]
    c01 = image[y1, x0]
    c11 = image[y1, x1]
    return (c00 * (1 - fx) + c10 * fx) * (1 - fy) + (c01 * (1 - fx) + c11 * fx) * fy


def mark_resting_decals(mi, primitives, unit_scale: float) -> list[bool]:
    """Identify resting coplanar non-transmissive BLEND decals matching the engine contract."""
    opaque_dict = {'type': 'scene'}
    opaque_count = 0
    for idx, p in enumerate(primitives):
        m = p['material']
        if m is None or (m['alpha_mode'] == 'OPAQUE' and m['transmission'] == 0.0 and m['diffuse_transmission'] == 0.0):
            mesh = mi.Mesh(f'op_{idx}', vertex_count=len(p['positions']), face_count=len(p['faces']))
            params = mi.traverse(mesh)
            params['vertex_positions'] = p['positions'].astype(np.float32).ravel()
            params['faces'] = p['faces'].astype(np.uint32).ravel()
            params.update()
            opaque_dict[f'op_{idx}'] = mesh
            opaque_count += 1
    if opaque_count == 0:
        return [False] * len(primitives)
    opaque_scene = mi.load_dict(opaque_dict)
    max_dist = min(0.05 * unit_scale, 0.005)
    flags = [False] * len(primitives)
    for idx, p in enumerate(primitives):
        m = p['material']
        if m is None or m['alpha_mode'] != 'BLEND' or m['transmission'] > 0.0 or m['diffuse_transmission'] > 0.0:
            continue
        faces = p['faces']
        pos = p['positions']
        step = max(1, len(faces) // 128)
        sample_faces = faces[::step][:128]
        p0, p1, p2 = pos[sample_faces[:, 0]], pos[sample_faces[:, 1]], pos[sample_faces[:, 2]]
        centers = (p0 + p1 + p2) / 3.0
        n = np.cross(p1 - p0, p2 - p0)
        nl = np.linalg.norm(n, axis=1, keepdims=True)
        ok = nl[:, 0] > 1e-12
        if not np.any(ok):
            continue
        centers = centers[ok].astype(np.float32)
        n = (n[ok] / nl[ok]).astype(np.float32)
        best_t = np.full(len(centers), 1e9, dtype=np.float32)
        best_dot = np.zeros(len(centers), dtype=np.float32)
        for sign in (-1.0, 1.0):
            ray = mi.Ray3f(
                mi.Point3f(centers[:, 0], centers[:, 1], centers[:, 2]),
                mi.Vector3f((sign * n)[:, 0], (sign * n)[:, 1], (sign * n)[:, 2]),
            )
            si = opaque_scene.ray_intersect(ray)
            valid = np.asarray(si.is_valid())
            t = np.asarray(si.t)
            gn = np.stack([np.asarray(si.n.x), np.asarray(si.n.y), np.asarray(si.n.z)], axis=1)
            dot = np.abs(np.sum(gn * n, axis=1))
            better = valid & (t < best_t)
            best_t[better] = t[better]
            best_dot[better] = dot[better]
        resting_frac = float(np.mean((best_t <= max_dist) & (best_dot >= 0.85)))
        flags[idx] = resting_frac >= 0.75
    return flags


def mark_light_fixtures_tight(primitives, lights) -> list[bool]:
    """Per-instance tight AABB bulb-exclusion rule matching RenderScene::MarkLightFixtures."""
    positions = np.array([l['position'] for l in lights if l.get('type', 0) != 0 and l.get('enabled', True)],
                         dtype=np.float64).reshape(-1, 3)
    if len(positions) == 0:
        return [False] * len(primitives)
    flags = [False] * len(primitives)
    for idx, p in enumerate(primitives):
        m = p['material']
        if m is None or not np.any(m['emissive'] > 0.0):
            continue
        pts = p['positions'][p['faces'].ravel()]
        lo, hi = pts.min(axis=0), pts.max(axis=0)
        ext = hi - lo
        radius = min(1.15 * float(np.max(ext)), 0.75 * float(np.linalg.norm(ext)))
        clamped = np.clip(positions, lo[None, :], hi[None, :])
        dists = np.linalg.norm(positions - clamped, axis=1)
        if np.any(dists <= radius):
            flags[idx] = True
    return flags


def trace_straight_transmittance(
    mi,
    primitives,
    resting_decals: list[bool],
    fixtures: list[bool],
    unit_scale: float,
    origins: np.ndarray,
    directions: np.ndarray,
    max_distances: np.ndarray,
) -> np.ndarray:
    """Trace straight-line RGB shadow transmittance per ray using Mitsuba's BVH and the exact physical contract."""
    scene_dict = {'type': 'scene'}
    active_prims = []
    for idx, p in enumerate(primitives):
        if resting_decals[idx] or fixtures[idx]:
            continue
        mesh = mi.Mesh(f's_{len(active_prims)}', vertex_count=len(p['positions']), face_count=len(p['faces']))
        params = mi.traverse(mesh)
        params['vertex_positions'] = p['positions'].astype(np.float32).ravel()
        params['faces'] = p['faces'].astype(np.uint32).ravel()
        params.update()
        scene_dict[f's_{len(active_prims)}'] = mesh
        active_prims.append(p)
    if not active_prims:
        return np.ones((len(origins), 3), dtype=np.float64)

    scene = mi.load_dict(scene_dict)
    shape_map = {f's_{i}': i for i in range(len(active_prims))}
    num_rays = len(origins)
    transmittance = np.ones((num_rays, 3), dtype=np.float64)

    # Collect ordered hits along each ray by advancing t_min past each hit (exact ordering for nested/stacked layers).
    for r in range(num_rays):
        orig = origins[r].astype(np.float64)
        d = directions[r].astype(np.float64)
        t_max = float(max_distances[r])
        t_cur = 1e-5
        throughput = np.ones(3, dtype=np.float64)
        open_volumes: dict[int, list[tuple[float, dict]]] = {}

        for _ in range(32):
            if t_cur >= t_max or np.max(throughput) <= 1e-6:
                break
            ray = mi.Ray3f(
                mi.Point3f(float(orig[0]), float(orig[1]), float(orig[2])),
                mi.Vector3f(float(d[0]), float(d[1]), float(d[2])),
            )
            ray.maxt = float(t_max)
            # Offset origin along ray by t_cur so Mitsuba starts strictly after previous hit.
            ray.o = mi.Point3f(
                float(orig[0] + d[0] * t_cur),
                float(orig[1] + d[1] * t_cur),
                float(orig[2] + d[2] * t_cur),
            )
            ray.maxt = float(max(t_max - t_cur, 0.0))
            si = scene.ray_intersect(ray)
            if not bool(np.asarray(si.is_valid())[0]):
                break
            hit_t = t_cur + float(np.asarray(si.t)[0])
            t_cur = hit_t + 1e-5
            prim_id_str = si.shape[0].id()
            p = active_prims[shape_map[prim_id_str]]
            m = p['material']
            if m is None:
                throughput[:] = 0.0
                break
            face_idx = int(np.asarray(si.prim_index)[0])
            bary_u = float(np.asarray(si.uv.x)[0])
            bary_v = float(np.asarray(si.uv.y)[0])
            w0, w1, w2 = 1.0 - bary_u - bary_v, bary_u, bary_v
            tri = p['faces'][face_idx]
            uv = p['uv'][tri[0]] * w0 + p['uv'][tri[1]] * w1 + p['uv'][tri[2]] * w2
            t_uv = p['trans_uv'][tri[0]] * w0 + p['trans_uv'][tri[1]] * w1 + p['trans_uv'][tri[2]] * w2
            vcol = p['vertex_color'][tri[0]] * w0 + p['vertex_color'][tri[1]] * w1 + p['vertex_color'][tri[2]] * w2
            albedo_rgb = m['base_color'] * vcol[:3]
            alpha = m['alpha'] * vcol[3]
            if m['base_image'] is not None:
                tex = _sample_bilinear(m['base_image'], uv)
                albedo_rgb = albedo_rgb * tex[:3]
                alpha *= float(tex[3])

            if m['alpha_mode'] == 'MASK':
                if alpha < m['alpha_cutoff']:
                    continue
                coverage = 1.0
            elif m['alpha_mode'] == 'BLEND':
                coverage = float(np.clip(alpha, 0.0, 1.0))
                if coverage <= 0.0:
                    continue
            else:
                coverage = 1.0

            transmission = m['transmission']
            if transmission > 0.0 and m['trans_image'] is not None:
                transmission *= float(_sample_bilinear(m['trans_image'], t_uv)[0])
            metallic = m['metallic']
            if m['mr_image'] is not None:
                metallic *= float(_sample_bilinear(m['mr_image'], uv)[2])

            if transmission <= 0.0:
                if m['alpha_mode'] == 'BLEND':
                    throughput *= (1.0 - coverage)
                    continue
                throughput[:] = 0.0
                break

            # Geometric normal for entry/exit & Fresnel cosTheta
            v0, v1, v2 = p['positions'][tri[0]], p['positions'][tri[1]], p['positions'][tri[2]]
            gn = np.cross(v1 - v0, v2 - v0)
            gn /= max(float(np.linalg.norm(gn)), 1e-20)
            nd = float(np.dot(d, gn))
            cos_theta = abs(nd)
            fresnel = schlick_fresnel(cos_theta, m['ior'], m['specular_weight'], m['specular_color'])
            coat_f = 0.04 + 0.96 * ((1.0 - cos_theta) ** 5)
            t_coat = 1.0 - m['clearcoat'] * coat_f

            if m['thickness'] <= 0.0:
                optical = transmission * (1.0 - metallic) * albedo_rgb * (1.0 - fresnel) * t_coat
                throughput *= np.clip((1.0 - coverage) + coverage * optical, 0.0, 1.0)
            else:
                mat_id = m['index']
                interface = np.sqrt(transmission * (1.0 - metallic) * albedo_rgb) * (1.0 - fresnel) * t_coat
                throughput *= np.clip((1.0 - coverage) + coverage * interface, 0.0, 1.0)
                if nd < 0.0:
                    open_volumes.setdefault(mat_id, []).append((hit_t, m))
                else:
                    # A ray starting inside the shell sees only the exit interface.
                    entries = open_volumes.get(mat_id)
                    t_enter = entries.pop()[0] if entries else 0.0
                    att_d = m['attenuation_distance'] * unit_scale
                    if math.isfinite(att_d) and att_d > 0.0:
                        throughput *= np.power(np.maximum(m['attenuation_color'], 1e-6), max(hit_t - t_enter, 0.0) / att_d)

        # Ray terminated while inside an open volume (e.g. receiver inside shell)
        if np.max(throughput) > 1e-6:
            for t_enter, vol_m in (entry for entries in open_volumes.values() for entry in entries):
                dist = max(t_max - t_enter, 0.0)
                att_d = vol_m['attenuation_distance'] * unit_scale
                if math.isfinite(att_d) and att_d > 0.0:
                    att = np.power(np.maximum(vol_m['attenuation_color'], 1e-6), dist / att_d)
                    throughput *= att

        transmittance[r] = throughput
    return transmittance


def _mitsuba_bsdf_for_material(mi, m: dict | None, unit_scale: float) -> dict:
    """Build an independent Mitsuba 3 BSDF dictionary approximating a glTF material."""
    if m is None:
        return {'type': 'diffuse', 'reflectance': {'type': 'rgb', 'value': [0.5, 0.5, 0.5]}}
    rgb = np.clip(m['base_color'], 0.0, 1.0).tolist()
    if m['transmission'] > 0.0:
        if m['thickness'] <= 0.0:
            if m['roughness'] > 0.08:
                base = {
                    'type': 'principledthin',
                    'base_color': {'type': 'rgb', 'value': rgb},
                    'roughness': float(max(m['roughness'], 0.04)),
                    'spec_trans': float(m['transmission']),
                    'eta': float(max(m['ior'], 1.01)),
                }
            else:
                base = {
                    'type': 'thindielectric',
                    'int_ior': float(max(m['ior'], 1.01)),
                    'ext_ior': 1.0,
                    'specular_transmittance': {'type': 'rgb', 'value': rgb},
                }
        else:
            if m['roughness'] > 0.08:
                base = {
                    'type': 'roughdielectric',
                    'int_ior': float(max(m['ior'], 1.01)),
                    'ext_ior': 1.0,
                    'alpha': float(max(m['roughness'] ** 2, 0.002)),
                    'specular_transmittance': {'type': 'rgb', 'value': rgb},
                }
            else:
                base = {
                    'type': 'dielectric',
                    'int_ior': float(max(m['ior'], 1.01)),
                    'ext_ior': 1.0,
                    'specular_transmittance': {'type': 'rgb', 'value': rgb},
                }
    elif m['diffuse_transmission'] > 0.0:
        base = {
            'type': 'principledthin',
            'base_color': {'type': 'rgb', 'value': rgb},
            'roughness': float(max(m['roughness'], 0.1)),
            'diff_trans': float(m['diffuse_transmission'] * 2.0),
        }
    elif m['metallic'] > 0.5:
        base = {
            'type': 'principled',
            'base_color': {'type': 'rgb', 'value': rgb},
            'metallic': float(m['metallic']),
            'roughness': float(max(m['roughness'], 0.04)),
        }
    else:
        base = {
            'type': 'principled',
            'base_color': {'type': 'rgb', 'value': rgb},
            'metallic': float(m['metallic']),
            'roughness': float(max(m['roughness'], 0.04)),
            'clearcoat': float(m['clearcoat']),
            'clearcoat_gloss': float(max(1.0 - m['clearcoat_roughness'], 0.0)),
        }
        if m['double_sided']:
            base = {'type': 'twosided', 'bsdf': base}

    if m['alpha_mode'] == 'BLEND' and m['transmission'] <= 0.0:
        return {
            'type': 'blendbsdf',
            'weight': float(np.clip(m['alpha'], 0.0, 1.0)),
            'bsdf_0': {'type': 'null'},
            'bsdf_1': base,
        }
    return base


def render_mitsuba_path_reference(
    mi,
    gltf_path: Path,
    setup: dict,
    width: int = 512,
    height: int = 288,
    spp: int = 256,
    max_depth: int = 8,
) -> np.ndarray:
    """Render an independent converged CUDA Mitsuba 3 path-traced linear RGB image for a setup."""
    primitives, _, norm = load_gltf_material_primitives(gltf_path)
    unit_scale = norm['scale']
    resting = mark_resting_decals(mi, primitives, unit_scale)

    scene_dict: dict = {
        'type': 'scene',
        'integrator': {'type': 'volpath', 'max_depth': int(max_depth)},
    }

    cam = setup['camera']
    eye = np.asarray(cam['eye'], dtype=np.float64)
    target = np.asarray(cam['target'], dtype=np.float64)
    vfov = float(cam['verticalFovDegrees'])
    aspect = width / float(height)
    # Convert vertical FOV to Mitsuba horizontal FOV
    hfov = math.degrees(2.0 * math.atan(math.tan(math.radians(vfov) * 0.5) * aspect))
    scene_dict['sensor'] = {
        'type': 'perspective',
        'fov': hfov,
        'fov_axis': 'x',
        'near_clip': float(cam.get('nearPlane', 1e-4)),
        'far_clip': float(cam.get('farPlane', 100.0)),
        'to_world': mi.ScalarTransform4f().look_at(
            origin=eye.tolist(),
            target=target.tolist(),
            up=[0.0, 1.0, 0.0],
        ),
        'film': {
            'type': 'hdrfilm',
            'width': int(width),
            'height': int(height),
            'pixel_format': 'rgb',
            'rfilter': {'type': 'box'},
        },
        'sampler': {'type': 'independent', 'sample_count': int(spp)},
    }

    # Lights from setup
    for li, entry in enumerate(setup['rendering'].get('lights', [])):
        light = entry['light']
        if not light.get('enabled', True) or light.get('intensity', 0.0) <= 0.0:
            continue
        col = np.asarray(light['color'], dtype=np.float64) * float(light['intensity'])
        ltype = int(light['type'])
        if ltype == 0:
            d = np.asarray(light['direction'], dtype=np.float64)
            d /= max(float(np.linalg.norm(d)), 1e-12)
            scene_dict[f'light_{li}'] = {
                'type': 'directional',
                'direction': d.tolist(),
                'irradiance': {'type': 'rgb', 'value': col.tolist()},
            }
        elif ltype == 1:
            scene_dict[f'light_{li}'] = {
                'type': 'point',
                'position': [float(v) for v in light['position']],
                'intensity': {'type': 'rgb', 'value': col.tolist()},
            }
        elif ltype == 2:
            pos = np.asarray(light['position'], dtype=np.float64)
            d = np.asarray(light['direction'], dtype=np.float64)
            d /= max(float(np.linalg.norm(d)), 1e-12)
            up = [0.0, 1.0, 0.0] if abs(d[1]) < 0.95 else [0.0, 0.0, 1.0]
            scene_dict[f'light_{li}'] = {
                'type': 'spot',
                'to_world': mi.ScalarTransform4f().look_at(
                    origin=pos.tolist(),
                    target=(pos + d).tolist(),
                    up=up,
                ),
                'intensity': {'type': 'rgb', 'value': col.tolist()},
                'cutoff_angle': float(light.get('outerAngleDegrees', 45.0)),
                'beam_width': float(light.get('innerAngleDegrees', 25.0)),
            }

    env = setup['rendering'].get('environment', {})
    if env.get('lighting', False) and env.get('intensity', 0.0) > 0.0:
        env_path = Path(env['texturePath'])
        if env_path.suffix.lower() in ('.hdr', '.exr', '.png', '.jpg') and env_path.exists():
            scene_dict['env'] = {
                'type': 'envmap',
                'filename': str(env_path),
                'scale': float(env['intensity']),
            }
        else:
            scene_dict['env'] = {
                'type': 'constant',
                'radiance': {'type': 'rgb', 'value': [0.05 * float(env['intensity'])] * 3},
            }

    for idx, p in enumerate(primitives):
        if resting[idx]:
            continue
        m = p['material']
        bsdf = _mitsuba_bsdf_for_material(mi, m, unit_scale)
        props = mi.Properties()
        props['bsdf'] = mi.load_dict(bsdf)
        if m is not None and np.any(m['emissive'] > 0.0):
            props['emitter'] = mi.load_dict({'type': 'area', 'radiance': {'type': 'rgb', 'value': m['emissive'].tolist()}})
        mesh = mi.Mesh(f'm_{idx}', vertex_count=len(p['positions']), face_count=len(p['faces']), props=props)
        params = mi.traverse(mesh)
        params['vertex_positions'] = p['positions'].astype(np.float32).ravel()
        params['faces'] = p['faces'].astype(np.uint32).ravel()
        params.update()
        scene_dict[f'm_{idx}'] = mesh

    scene = mi.load_dict(scene_dict)
    img = mi.render(scene, spp=int(spp))
    return np.asarray(img, dtype=np.float32)
