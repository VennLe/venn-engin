#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""生成《星蚀浮岛》主角低模 GLB（blockout，按 docs/skyset_concept/CHARACTER.md）。

用法:
    python gen_skyset_character.py    # -> assets/models/characters/skyset_boy.glb

要点（对着引擎代码核过）:
  * glTF 标准 Y-up、正面 +Z；引擎 loader 根部预乘绕 X +90°：(x,y,z)->(x,-z,y)，
    正面落到引擎 -Y，与装配兜底 yawOffset=90 正好对齐（MeshLoader.cpp:747、
    EditorScene.cpp:259）。脚底 y=0（装配按包围盒再抬一次，双保险）。
  * 引擎 glTF loader 只读 POSITION/NORMAL/TEXCOORD/TANGENT/JOINTS —— **不读
    COLOR_0**（MeshLoader.cpp:809-890 无 COLOR 分支）-> 固有色走每部件独立
    material（baseColorFactor），与 alicia 同一条链。
  * 无骨架 -> bindDefaultCharacter 走静态分支：包围盒算身高 -> character::fitBody
    反推胶囊/眼高/弹簧臂（EditorScene.cpp:412-467），动画链自动不参与。
  * **翼两态 = 一个 GLB 里三个命名 mesh**（CHARACTER.md §3/§5 阶段③）：
      skyset_boy   身体（不含翼，30 prim）
      wing_locked  收拢·灰褐膜（未解锁滑翔，开局可见，8 prim）
      wing_glide   展开·琥珀膜（滑翔/飞行中，8 prim）
    glTF 的 primitive 没有名字，而引擎装配后每个 primitive 一个实体、实体名
    继承 mesh 名（MeshLoader.cpp:949-960: subName = 模型键/<mesh>_<prim>），
    所以"命名 mesh"是引擎侧按名分组切换可见性的唯一稳挂点
    （character/WingVariants.cpp 按 "/wing_locked" / "/wing_glide" 匹配）。
    展开翼的 glTF y 最高 1.40 < 身高 1.60 —— 装配包围盒/胶囊不变。
"""

import json
import math
import struct
import os

# ---------------------------------------------------------------- 色板（CHARACTER.md §2，sRGB -> 线性）
def srgb(hexstr):
    h = hexstr.lstrip('#')
    return [pow(int(h[i:i + 2], 16) / 255.0, 2.2) for i in (0, 2, 4)]

MAT = {
    # name: (baseColorFactor linear, roughness, doubleSided)
    'hair':    (srgb('44332D') + [1.0], 0.95, False),
    'skin':    (srgb('EDC9A6') + [1.0], 0.80, False),
    'tunic':   (srgb('D9CFBF') + [1.0], 0.90, False),
    'leather': (srgb('77614C') + [1.0], 0.85, False),
    'pouch':   (srgb('654840') + [1.0], 0.85, False),
    'pants':   (srgb('ADA99D') + [1.0], 0.90, False),
    'boots':   (srgb('5A4438') + [1.0], 0.85, False),
    'wingmem': (srgb('8A7B6A') + [1.0], 0.70, True),        # 收拢态灰褐膜（未解锁）
    'wingmem_awake': (srgb('C3AB89') + [1.0], 0.55, True),  # 琥珀膜（解锁/滑翔）
    'wingvein':(srgb('AD8864') + [1.0], 0.75, True),        # 琥珀翼脉
}

# ---------------------------------------------------------------- 几何基元
def box(cx, cy, cz, sx, sy, sz):
    """中心 + 全尺寸的 box。返回 (positions, normals, indices)。"""
    hx, hy, hz = sx / 2, sy / 2, sz / 2
    p, n, idx = [], [], []
    faces = [
        ((0, 0, 1), [(1, 1, 1), (-1, 1, 1), (-1, -1, 1), (1, -1, 1)]),
        ((0, 0, -1), [(-1, 1, -1), (1, 1, -1), (1, -1, -1), (-1, -1, -1)]),
        ((1, 0, 0), [(1, 1, 1), (1, -1, 1), (1, -1, -1), (1, 1, -1)]),
        ((-1, 0, 0), [(-1, -1, 1), (-1, 1, 1), (-1, 1, -1), (-1, -1, -1)]),
        ((0, 1, 0), [(-1, 1, 1), (1, 1, 1), (1, 1, -1), (-1, -1, -1)]),
        ((0, -1, 0), [(-1, -1, -1), (1, -1, -1), (1, -1, 1), (-1, -1, 1)]),
    ]
    for nrm, quad in faces:
        base = len(p)
        for dx, dy, dz in quad:
            p.append((cx + dx * hx, cy + dy * hy, cz + dz * hz))
            n.append(nrm)
        idx += [base, base + 1, base + 2, base, base + 2, base + 3]
    return p, n, idx

def frustum(p0, p1, r0, r1, seg=8):
    """圆锥台（圆柱退化情形 r0==r1）沿 p0->p1，两端封圆盘。"""
    ax, ay, az = p0
    bx, by, bz = p1
    d = (bx - ax, by - ay, bz - az)
    ln = math.sqrt(d[0] ** 2 + d[1] ** 2 + d[2] ** 2) or 1.0
    d = tuple(c / ln for c in d)
    # 参考轴取与轴向夹角最小的坐标轴，保证 side 基向量稳定
    ref = (1.0, 0.0, 0.0)
    if abs(d[0]) > 0.9:
        ref = (0.0, 1.0, 0.0)
    s1 = (d[1] * ref[2] - d[2] * ref[1], d[2] * ref[0] - d[0] * ref[2],
          d[0] * ref[1] - d[1] * ref[0])
    ln1 = math.sqrt(sum(c * c for c in s1)) or 1.0
    s1 = tuple(c / ln1 for c in s1)
    s2 = (d[1] * s1[2] - d[2] * s1[1], d[2] * s1[0] - d[0] * s1[2],
          d[0] * s1[1] - d[1] * s1[0])
    p, n, idx = [], [], []
    for i in range(seg):
        a = 2 * math.pi * i / seg
        ca, sa = math.cos(a), math.sin(a)
        side = (s1[0] * ca + s2[0] * sa, s1[1] * ca + s2[1] * sa,
                s1[2] * ca + s2[2] * sa)
        for (pt, r) in ((p0, r0), (p1, r1)):
            p.append((pt[0] + side[0] * r, pt[1] + side[1] * r, pt[2] + side[2] * r))
            n.append(side)
        j = 2 * i
        k = 2 * ((i + 1) % seg)
        idx += [j, j + 2, j + 3, j, j + 3, j + 1]
    # 两端盖（三角扇）
    for (pt, r, outward) in ((p0, r0, False), (p1, r1, True)):
        cbase = len(p)
        nrm = d if outward else tuple(-c for c in d)
        p.append(pt)
        n.append(nrm)
        for i in range(seg):
            a = 2 * math.pi * i / seg
            ca, sa = math.cos(a), math.sin(a)
            side = (s1[0] * ca + s2[0] * sa, s1[1] * ca + s2[1] * sa,
                    s1[2] * ca + s2[2] * sa)
            p.append((pt[0] + side[0] * r, pt[1] + side[1] * r, pt[2] + side[2] * r))
            n.append(nrm)
        for i in range(seg):
            a0 = cbase + 1 + i
            a1 = cbase + 1 + (i + 1) % seg
            idx += [cbase, a1, a0] if outward else [cbase, a0, a1]
    return p, n, idx

def uv_sphere(c, r, su=8, sv=6, theta_max=math.pi):
    """UV 球；theta_max < pi 时是帽（发罩）。"""
    cx, cy, cz = c
    p, n, idx = [], [], []
    ring = []
    for j in range(sv + 1):
        th = theta_max * j / sv          # 0=北极
        row = []
        for i in range(su):
            ph = 2 * math.pi * i / su
            d = (math.sin(th) * math.cos(ph), math.cos(th), math.sin(th) * math.sin(ph))
            row.append(len(p))
            p.append((cx + d[0] * r, cy + d[1] * r, cz + d[2] * r))
            n.append(d)
        ring.append(row)
    for j in range(sv):
        for i in range(su):
            a = ring[j][i]
            b = ring[j][(i + 1) % su]
            c2 = ring[j + 1][i]
            d2 = ring[j + 1][(i + 1) % su]
            if j == 0:
                idx += [a, d2, c2]
            elif j == sv - 1 and theta_max >= math.pi:
                idx += [a, b, d2]
            else:
                idx += [a, b, d2, a, d2, c2]
    return p, n, idx

def pyramid(tip, base_c, half_w, half_d):
    """四棱锥（翘发束），底面省略。"""
    bx, by, bz = base_c
    corners = [(bx - half_w, by, bz - half_d), (bx + half_w, by, bz - half_d),
               (bx + half_w, by, bz + half_d), (bx - half_w, by, bz + half_d)]
    p, n, idx = [], [], []
    for i in range(4):
        a = corners[i]
        b = corners[(i + 1) % 4]
        e1 = (a[0] - tip[0], a[1] - tip[1], a[2] - tip[2])
        e2 = (b[0] - tip[0], b[1] - tip[1], b[2] - tip[2])
        nrm = (e1[1] * e2[2] - e1[2] * e2[1], e1[2] * e2[0] - e1[0] * e2[1],
               e1[0] * e2[1] - e1[1] * e2[0])
        ln = math.sqrt(sum(c * c for c in nrm)) or 1.0
        nrm = tuple(-c / ln for c in nrm)
        base = len(p)
        p += [tip, a, b]
        n += [nrm, nrm, nrm]
        idx += [base, base + 1, base + 2]
    return p, n, idx

def panel_strip(points, widths, up_hint=(0.0, 0.0, 1.0)):
    """沿折线扫出薄板带（翼膜），端部收尖。doubleSided 渲染。"""
    p, n, idx = [], [], []
    k = len(points)
    verts_per_ring = []
    for i in range(k):
        if i == 0:
            d = tuple(points[1][c] - points[0][c] for c in range(3))
        elif i == k - 1:
            d = tuple(points[i][c] - points[i - 1][c] for c in range(3))
        else:
            d = tuple(points[i + 1][c] - points[i - 1][c] for c in range(3))
        ln = math.sqrt(sum(c * c for c in d)) or 1.0
        d = tuple(c / ln for c in d)
        s1 = (d[1] * up_hint[2] - d[2] * up_hint[1], d[2] * up_hint[0] - d[0] * up_hint[2],
              d[0] * up_hint[1] - d[1] * up_hint[0])
        ln1 = math.sqrt(sum(c * c for c in s1)) or 1.0
        s1 = tuple(c / ln1 for c in s1)
        w = widths[i]
        pts = points[i]
        verts_per_ring.append((len(p), len(p) + 1))
        p.append((pts[0] - s1[0] * w, pts[1] - s1[1] * w, pts[2] - s1[2] * w))
        p.append((pts[0] + s1[0] * w, pts[1] + s1[1] * w, pts[2] + s1[2] * w))
        n.append((-s1[0], -s1[1], -s1[2]))
        n.append((-s1[0], -s1[1], -s1[2]))
    for i in range(k - 1):
        a0, a1 = verts_per_ring[i]
        b0, b1 = verts_per_ring[i + 1]
        idx += [a0, b0, b1, a0, b1, a1]
    return p, n, idx

def mirror_geo(geo):
    """X 镜像（顶点 x 取负 + 绕序翻转）。"""
    p, n, idx = geo
    p2 = [(-x, y, z) for (x, y, z) in p]
    n2 = [(-x, y, z) for (x, y, z) in n]
    idx2 = []
    for i in range(0, len(idx), 3):
        idx2 += [idx[i], idx[i + 2], idx[i + 1]]
    return p2, n2, idx2

# ---------------------------------------------------------------- 部位装配（Y-up, 正面 +Z, 脚底 y=0, 站高 1.60）
def build():
    """返回三个 prim 组：身体（无翼）/ 收拢灰褐翼 / 展开琥珀翼。

    翼不进身体 mesh —— 见文件头"翼两态"说明：命名 mesh 是引擎侧
    按名切换可见性的挂点。
    """
    body = []     # (positions, normals, indices, material_name)
    locked = []
    glide = []

    def add(bucket, geo, mat):
        bucket.append((geo[0], geo[1], geo[2], mat))

    # --- 头 / 发（头颅中心 (0,1.42,0.01)，含发站高 1.60）---
    add(body, uv_sphere((0.0, 1.42, 0.015), 0.125, 8, 6), 'skin')
    add(body, uv_sphere((0.0, 1.425, -0.005), 0.148, 8, 5, theta_max=math.pi * 0.58), 'hair')
    add(body, box(0.0, 1.40, -0.105, 0.17, 0.17, 0.10), 'hair')
    add(body, pyramid((0.03, 1.62, 0.02), (0.02, 1.545, 0.0), 0.035, 0.03), 'hair')
    add(body, pyramid((-0.09, 1.58, -0.06), (-0.07, 1.52, -0.05), 0.03, 0.026), 'hair')
    add(body, pyramid((0.10, 1.565, -0.08), (0.08, 1.51, -0.07), 0.03, 0.026), 'hair')
    add(body, frustum((0.0, 1.27, 0.0), (0.0, 1.335, 0.0), 0.045, 0.045, 8), 'skin')

    # --- 躯干（宽松束腰衫，肩 0.38 -> 腰 0.30，y 0.92-1.26）---
    add(body, frustum((0.0, 0.92, 0.0), (0.0, 1.26, 0.0), 0.155, 0.195, 10), 'tunic')
    add(body, frustum((0.0, 0.86, 0.0), (0.0, 0.93, 0.0), 0.175, 0.160, 10), 'tunic')

    # --- 手臂（自然下垂微外张，袖到腕）---
    for sx in (-1, 1):
        ax = 0.205 * sx
        add(body, frustum((ax, 1.235, 0.0), (ax + 0.035 * sx, 0.965, 0.01), 0.056, 0.050, 8), 'tunic')
        add(body, frustum((ax + 0.035 * sx, 0.965, 0.01), (ax + 0.05 * sx, 0.735, 0.02), 0.048, 0.042, 8), 'tunic')
        add(body, uv_sphere((ax + 0.052 * sx, 0.685, 0.02), 0.052, 8, 5), 'skin')

    # --- 挽具（胸前双带 + 背部翼接板）---
    add(body, box(-0.085, 1.13, 0.185, 0.045, 0.32, 0.02), 'leather')
    add(body, box(0.085, 1.13, 0.185, 0.045, 0.32, 0.02), 'leather')
    add(body, box(0.0, 1.14, -0.155, 0.17, 0.19, 0.035), 'leather')

    # --- 腰带 + 左小右大挎包 ---
    add(body, box(0.0, 0.895, 0.0, 0.335, 0.06, 0.225), 'leather')
    add(body, box(-0.20, 0.80, 0.01, 0.085, 0.105, 0.065), 'pouch')
    add(body, box(0.21, 0.775, 0.01, 0.115, 0.135, 0.075), 'pouch')

    # --- 裤（臀 + 锥台大腿/小腿）---
    add(body, box(0.0, 0.865, 0.0, 0.31, 0.11, 0.20), 'pants')
    for sx in (-1, 1):
        hx = 0.092 * sx
        add(body, frustum((hx, 0.84, 0.0), (hx + 0.008 * sx, 0.55, 0.0), 0.080, 0.066, 8), 'pants')
        add(body, frustum((hx + 0.008 * sx, 0.55, 0.0), (hx + 0.008 * sx, 0.30, 0.0), 0.060, 0.050, 8), 'pants')

    # --- 靴（筒 + 脚）---
    for sx in (-1, 1):
        fx = 0.10 * sx
        add(body, box(fx, 0.215, 0.0, 0.118, 0.21, 0.128), 'boots')
        add(body, box(fx, 0.052, 0.055, 0.118, 0.104, 0.265), 'boots')

    # --- 翼·收拢态（wing_locked：四片贴背垂于身侧，灰褐，CHARACTER.md §3）---
    fore_l = [(0.055, 1.235, -0.130), (0.170, 1.100, -0.320),
              (0.145, 0.760, -0.440), (0.105, 0.450, -0.395)]
    hind_l = [(0.045, 1.180, -0.130), (0.115, 0.990, -0.300), (0.115, 0.700, -0.330)]
    fore_w = [0.055, 0.042, 0.030, 0.010]
    hind_w = [0.042, 0.030, 0.008]
    for pts, w in ((fore_l, fore_w), (hind_l, hind_w)):
        add(locked, panel_strip(pts, w), 'wingmem')
        # 中央翼脉（细条叠膜面）
        vein = [(x * 1.001, y, z * 1.001) for (x, y, z) in pts]
        vw = [min(wi * 0.22, 0.012) for wi in w]
        add(locked, panel_strip(vein, vw), 'wingvein')
        add(locked, mirror_geo(panel_strip([(-x, y, z) for (x, y, z) in pts], w)), 'wingmem')
        add(locked, mirror_geo(panel_strip([(-x, y, z) for (x, y, z) in vein], vw)), 'wingvein')

    # --- 翼·展开态（wing_glide：四翼横展微上翘，琥珀，character_glide.png）---
    # 展开翼尖 glTF y 最高 1.40 < 身高 1.60 —— 不改变装配包围盒/胶囊。
    fore_l_g = [(0.055, 1.20, -0.130), (0.34, 1.30, -0.30),
                (0.62, 1.36, -0.34), (0.88, 1.40, -0.30)]
    hind_l_g = [(0.045, 1.16, -0.130), (0.26, 1.06, -0.28),
                (0.46, 0.98, -0.30)]
    fore_w_g = [0.055, 0.075, 0.055, 0.012]
    hind_w_g = [0.042, 0.032, 0.008]
    for pts, w in ((fore_l_g, fore_w_g), (hind_l_g, hind_w_g)):
        add(glide, panel_strip(pts, w), 'wingmem_awake')
        vein = [(x * 1.001, y, z * 1.001) for (x, y, z) in pts]
        vw = [min(wi * 0.22, 0.012) for wi in w]
        add(glide, panel_strip(vein, vw), 'wingvein')
        add(glide, mirror_geo(panel_strip([(-x, y, z) for (x, y, z) in pts], w)), 'wingmem_awake')
        add(glide, mirror_geo(panel_strip([(-x, y, z) for (x, y, z) in vein], vw)), 'wingvein')

    return body, locked, glide

# ---------------------------------------------------------------- GLB 打包（三命名 mesh + 三节点）
# mesh 名 = 引擎侧分组挂点（见文件头），节点均 identity（几何已按模型空间摆好，
# loader 烘焙节点世界变换后逐位不变）。
GROUP_MESH_NAMES = ('skyset_boy', 'wing_locked', 'wing_glide')

def write_glb(groups, path):
    materials = []
    mat_index = {}
    for name, (color, rough, ds) in MAT.items():
        mat_index[name] = len(materials)
        m = {
            'name': 'SKYSET_BOY_' + name.upper(),
            'pbrMetallicRoughness': {
                'baseColorFactor': color,
                'metallicFactor': 0.0,
                'roughnessFactor': rough,
            },
        }
        if ds:
            m['doubleSided'] = True
        materials.append(m)

    bin_data = bytearray()
    buffer_views = []
    accessors = []
    meshes = []

    def push_view(data, target):
        off = len(bin_data)
        bin_data.extend(data)
        while len(bin_data) % 4:
            bin_data.append(0)
        buffer_views.append({'buffer': 0, 'byteOffset': off,
                             'byteLength': len(data), 'target': target})
        return len(buffer_views) - 1

    total_prim = 0
    total_v = 0
    total_i = 0
    for prims in groups:
        meshes_prims = []
        for (pos, nrm, idx, mat) in prims:
            fmin = [min(v[c] for v in pos) for c in range(3)]
            fmax = [max(v[c] for v in pos) for c in range(3)]
            pos_bytes = b''.join(struct.pack('<3f', *v) for v in pos)
            nrm_bytes = b''.join(struct.pack('<3f', *v) for v in nrm)
            idx_bytes = b''.join(struct.pack('<I', i) for i in idx)
            v_pos = push_view(pos_bytes, 34962)
            v_nrm = push_view(nrm_bytes, 34962)
            v_idx = push_view(idx_bytes, 34963)
            a_pos = len(accessors)
            accessors.append({'bufferView': v_pos, 'componentType': 5126,
                              'count': len(pos), 'type': 'VEC3',
                              'min': fmin, 'max': fmax})
            a_nrm = len(accessors)
            accessors.append({'bufferView': v_nrm, 'componentType': 5126,
                              'count': len(nrm), 'type': 'VEC3'})
            a_idx = len(accessors)
            accessors.append({'bufferView': v_idx, 'componentType': 5125,
                              'count': len(idx), 'type': 'SCALAR'})
            meshes_prims.append({
                'attributes': {'POSITION': a_pos, 'NORMAL': a_nrm},
                'indices': a_idx,
                'material': mat_index[mat],
            })
            total_prim += 1
            total_v += len(pos)
            total_i += len(idx)
        meshes.append({'name': GROUP_MESH_NAMES[len(meshes)],
                       'primitives': meshes_prims})

    gltf = {
        'asset': {'version': '2.0',
                  'generator': 'gen_skyset_character.py (Starfall Isle hero blockout)'},
        'scene': 0,
        'scenes': [{'nodes': [0, 1, 2]}],
        'nodes': [
            {'mesh': 0, 'name': GROUP_MESH_NAMES[0]},
            {'mesh': 1, 'name': GROUP_MESH_NAMES[1]},
            {'mesh': 2, 'name': GROUP_MESH_NAMES[2]},
        ],
        'meshes': meshes,
        'materials': materials,
        'accessors': accessors,
        'bufferViews': buffer_views,
        'buffers': [{'byteLength': len(bin_data)}],
    }

    js = json.dumps(gltf, separators=(',', ':')).encode('utf-8')
    while len(js) % 4:
        js += b' '
    while len(bin_data) % 4:
        bin_data.append(0)

    total = 12 + 8 + len(js) + 8 + len(bin_data)
    with open(path, 'wb') as f:
        f.write(struct.pack('<III', 0x46546C67, 2, total))
        f.write(struct.pack('<II', len(js), 0x4E4F534A))
        f.write(js)
        f.write(struct.pack('<II', len(bin_data), 0x004E4942))
        f.write(bin_data)

    per = ' '.join('%s=%d' % (m['name'], len(m['primitives'])) for m in meshes)
    print('OK %s meshes[%s] totalPrims=%d verts=%d indices=%d size=%.1fKB'
          % (path, per, total_prim, total_v, total_i,
             os.path.getsize(path) / 1024.0))

def main():
    here = os.path.dirname(os.path.abspath(__file__))
    out = os.path.join(os.path.dirname(here), 'assets', 'models', 'characters',
                       'skyset_boy.glb')
    write_glb(build(), out)

if __name__ == '__main__':
    main()
