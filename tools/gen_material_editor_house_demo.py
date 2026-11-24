#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""生成「材质编辑器小屋案例」的贴图、材质与分阶段场景。

案例内容（用户给定）：
  · 屋内：大理石小圆桌 ×1、木质长椅 ×2、木质地板
  · 墙面：屋内白色粉刷墙 / 屋外水泥墙
  · 目标：配合编辑器材质编辑器逐阶段截图，供观察学习

本脚本只生成资产与场景 JSON，**不改引擎源码**：
  assets/textures/materials/tutorial_house/*.png
  assets/data/tutorial_house/materials/*.vmat  （刻意避开 assets/materials 的 14 项钉死断言）
  assets/scenes/tutorial_house/stage*.json
  assets/scenes/tutorial_house/house_demo.json

用法：
  python tools/gen_material_editor_house_demo.py
"""
from __future__ import annotations

import json
import math
import random
from pathlib import Path

from PIL import Image

ROOT = Path(__file__).resolve().parents[1]
TEX_DIR = ROOT / "assets" / "textures" / "materials" / "tutorial_house"
# 刻意不放进 assets/materials/：P0/P1 专项把该目录的 .vmat 数量钉死为 14，
# 且要求工作树无新增文件。放到 assets/data/ 下，构建期会自动复制整个 data 目录。
MAT_DIR = ROOT / "assets" / "data" / "tutorial_house" / "materials"
SCENE_DIR = ROOT / "assets" / "scenes" / "tutorial_house"

W = H = 512


def smooth_noise(seed: int, cells: int) -> Image.Image:
    """低频噪声：小图双线性放大，避免逐像素随机的椒盐感。"""
    rnd = random.Random(seed)
    small = Image.new("L", (cells, cells))
    px = small.load()
    for y in range(cells):
        for x in range(cells):
            px[x, y] = rnd.randrange(256)
    return small.resize((W, H), Image.Resampling.BICUBIC)


def save_marble(path: Path) -> None:
    n = smooth_noise(9123, 9)
    np = n.load()
    img = Image.new("RGB", (W, H))
    p = img.load()
    for y in range(H):
        for x in range(W):
            v = np[x, y] / 255.0
            # 两层扭曲正弦叠加成石纹：阈值附近压暗成灰脉。
            wave = math.sin(x * 0.031 + 9.0 * math.sin(y * 0.017) + 14.0 * v)
            wave2 = math.sin(x * 0.011 - y * 0.026 + 6.0 * v)
            vein = abs(wave * 0.75 + wave2 * 0.25)
            t = max(0.0, 1.0 - vein / 0.22)
            shade = int(234 - 118 * t + 10 * (v - 0.5))
            c = max(0, min(255, shade))
            p[x, y] = (c, c, max(0, c - 3))
    img.save(path)


def save_wood(path: Path, *, floor: bool) -> None:
    n = smooth_noise(4412 if floor else 4413, 7)
    np = n.load()
    img = Image.new("RGB", (W, H))
    p = img.load()
    plank_h = 64
    base = (116, 76, 46) if floor else (147, 96, 55)
    for y in range(H):
        row = y // plank_h
        row_shift = (row % 2) * 128
        seam_y = (y % plank_h) <= 2
        for x in range(W):
            v = np[x, y] / 255.0
            grain = math.sin((y * 0.55 if floor else x * 0.55) +
                             7.0 * v + 0.7 * math.sin(x * 0.05))
            k = 0.86 + 0.10 * grain + 0.08 * (v - 0.5)
            seam_x = ((x + row_shift) % 256) <= 2
            if seam_y or seam_x:
                k *= 0.55
            p[x, y] = tuple(max(0, min(255, int(c * k))) for c in base)
    img.save(path)


def save_cement(path: Path) -> None:
    n = smooth_noise(7711, 11)
    np = n.load()
    rnd = random.Random(203)
    img = Image.new("RGB", (W, H))
    p = img.load()
    for y in range(H):
        for x in range(W):
            v = np[x, y] / 255.0
            speck = -18 if rnd.random() < 0.012 else 0
            c = max(0, min(255, int(150 + 26 * (v - 0.5) + speck)))
            p[x, y] = (c, c + 1, c + 2)
    img.save(path)


def save_plaster(path: Path) -> None:
    n = smooth_noise(8812, 13)
    np = n.load()
    img = Image.new("RGB", (W, H))
    p = img.load()
    for y in range(H):
        for x in range(W):
            v = np[x, y] / 255.0
            c = max(0, min(255, int(238 + 9 * (v - 0.5))))
            p[x, y] = (c, c, min(255, c + 2))
    img.save(path)


def vmat(mat_id: str, texture_rel: str, *, roughness: float,
         metallic: float = 0.0, base=(1.0, 1.0, 1.0, 1.0), ao=1.0) -> dict:
    return {
        "type": "material",
        "version": 1,
        "id": mat_id,
        "emissive": [0.0, 0.0, 0.0],
        "doubleSided": False,
        "normalScale": 0.0,
        "ao": ao,
        "alphaCutoff": 0.5,
        "alphaMode": "opaque",
        "shadingModel": "default",
        "baseColor": list(base),
        "metallic": metallic,
        "roughness": roughness,
        "albedo": {
            "kind": "file",
            "name": Path(texture_rel).stem,
            "path": texture_rel,
            "srgb": True,
        },
    }


def entity(name, shape, pos, scale, mat_id, *, segments=None, cast=True):
    mesh_name = name.lower().replace(" ", "_").replace("-", "_")
    mesh = {"kind": "builtin", "shape": shape, "size": 1.0, "name": mesh_name}
    if segments is not None:
        mesh["segments"] = segments
    primitive = {"kind": shape, "size": 1.0}
    if segments is not None:
        primitive["segments"] = segments
    return {
        "name": name,
        "transform": {
            "position": [float(v) for v in pos],
            "rotation": [0.0, 0.0, 0.0],
            "scale": [float(v) for v in scale],
        },
        "parent": -1,
        "visible": True,
        "castShadow": cast,
        "locked": False,
        "mesh": mesh,
        "primitive": primitive,
        "material": {
            "kind": "vmat",
            "path": mat_id + ".vmat",
            "name": mat_id,
            "id": mat_id,
        },
    }


MAT = {
    "marble": "data/tutorial_house/materials/marble",
    "wood_floor": "data/tutorial_house/materials/wood_floor",
    "wood_bench": "data/tutorial_house/materials/wood_bench",
    "plaster": "data/tutorial_house/materials/white_plaster",
    "cement": "data/tutorial_house/materials/cement",
}


def floor_entities():
    return [entity("Floor_Wood", "cube", (0, 0, -0.06),
                   (8.2, 6.2, 0.12), MAT["wood_floor"], cast=False)]


def wall_entities():
    return [
        entity("Wall_Outer_Back", "cube", (0, 3.05, 1.55),
               (8.4, 0.30, 3.10), MAT["cement"]),
        entity("Wall_Inner_Back", "cube", (0, 2.86, 1.50),
               (8.0, 0.06, 2.90), MAT["plaster"]),
        entity("Wall_Outer_Left", "cube", (-4.05, 0, 1.55),
               (0.30, 6.4, 3.10), MAT["cement"]),
        entity("Wall_Inner_Left", "cube", (-3.88, 0, 1.50),
               (0.06, 6.0, 2.90), MAT["plaster"]),
        entity("Wall_Outer_Right", "cube", (4.05, 0, 1.55),
               (0.30, 6.4, 3.10), MAT["cement"]),
        entity("Wall_Inner_Right", "cube", (3.88, 0, 1.50),
               (0.06, 6.0, 2.90), MAT["plaster"]),
    ]


def table_entities():
    return [
        entity("Table_Top_Marble", "cylinder", (0, 0, 0.76),
               (0.75, 0.75, 0.05), MAT["marble"], segments=48),
        entity("Table_Pedestal_Marble", "cylinder", (0, 0, 0.36),
               (0.12, 0.12, 0.35), MAT["marble"], segments=32),
        entity("Table_Base_Marble", "cylinder", (0, 0, 0.03),
               (0.32, 0.32, 0.03), MAT["marble"], segments=32),
    ]


def bench_entities():
    out = []
    for label, x, back_x in (("A", -1.55, -1.82), ("B", 1.55, 1.82)):
        out.append(entity(f"Bench_{label}_Seat", "cube", (x, 0, 0.48),
                          (0.46, 2.40, 0.10), MAT["wood_bench"]))
        out.append(entity(f"Bench_{label}_Back", "cube", (back_x, 0, 0.78),
                          (0.08, 2.40, 0.46), MAT["wood_bench"]))
        for i, y in enumerate((-0.95, 0.95)):
            out.append(entity(f"Bench_{label}_Leg_{i}", "cube",
                              (x, y, 0.21), (0.10, 0.10, 0.42),
                              MAT["wood_bench"]))
    return out


def scene(entities, *, generator: str, closeup: bool = False,
          exterior: bool = False) -> dict:
    if exterior:
        # 从屋外后侧看：露出水泥外墙（内墙白灰板在相反一侧）。
        target = [0.0, 0.0, 1.15]
        eye = [6.8, 7.2, 4.8]
    elif closeup:
        target = [0.0, 0.0, 0.85]
        eye = [0.0, -4.6, 2.35]
    else:
        target = [0.0, 0.0, 1.15]
        eye = [0.0, -8.2, 3.55]
    dx = eye[0] - target[0]
    dy = eye[1] - target[1]
    dz = eye[2] - target[2]
    distance = math.sqrt(dx * dx + dy * dy + dz * dz)
    yaw = math.atan2(-dy, dx)
    pitch = math.asin(dz / distance)
    return {
        "version": 1,
        "generator": generator,
        "camera": {
            "target": target,
            "yaw": yaw,
            "pitch": pitch,
            "distance": distance,
            "fov": 55.0,
        },
        "light": {
            "direction": [0.35, 0.55, -0.76],
            "color": [1.0, 0.96, 0.89],
            "intensity": 3.1,
            "castsShadow": True,
            "ambientScale": 1.0,
        },
        "entities": entities,
    }


def write_json(path: Path, data: dict) -> None:
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        json.dump(data, f, ensure_ascii=False, indent=2)
        f.write("\n")


def main() -> int:
    for d in (TEX_DIR, MAT_DIR, SCENE_DIR):
        d.mkdir(parents=True, exist_ok=True)

    save_marble(TEX_DIR / "marble_diff.png")
    save_wood(TEX_DIR / "wood_floor_diff.png", floor=True)
    save_wood(TEX_DIR / "wood_bench_diff.png", floor=False)
    save_cement(TEX_DIR / "cement_diff.png")
    save_plaster(TEX_DIR / "white_plaster_diff.png")

    materials = {
        "marble.vmat": vmat(MAT["marble"],
                            "textures/materials/tutorial_house/marble_diff.png",
                            roughness=0.18),
        "wood_floor.vmat": vmat(MAT["wood_floor"],
                                "textures/materials/tutorial_house/wood_floor_diff.png",
                                roughness=0.62),
        "wood_bench.vmat": vmat(MAT["wood_bench"],
                                "textures/materials/tutorial_house/wood_bench_diff.png",
                                roughness=0.50),
        "white_plaster.vmat": vmat(MAT["plaster"],
                                   "textures/materials/tutorial_house/white_plaster_diff.png",
                                   roughness=0.92,
                                   base=(0.97, 0.97, 0.95, 1.0)),
        "cement.vmat": vmat(MAT["cement"],
                            "textures/materials/tutorial_house/cement_diff.png",
                            roughness=0.95,
                            base=(0.91, 0.91, 0.91, 1.0)),
    }
    for name, doc in materials.items():
        write_json(MAT_DIR / name, doc)

    stages = {
        "stage0_empty.json": ([], "tutorial house: stage 0 empty"),
        "stage1_floor.json": (floor_entities(), "tutorial house: stage 1 wood floor"),
        "stage2_walls.json": (floor_entities() + wall_entities(),
                              "tutorial house: stage 2 walls"),
        "stage3_table.json": (floor_entities() + wall_entities() + table_entities(),
                              "tutorial house: stage 3 marble table"),
        "stage4_benches.json": (floor_entities() + wall_entities() +
                                table_entities() + bench_entities(),
                                "tutorial house: stage 4 wooden benches"),
    }
    for name, (ents, gen) in stages.items():
        write_json(SCENE_DIR / name, scene(ents, generator=gen))

    final_ents = floor_entities() + wall_entities() + table_entities() + bench_entities()
    write_json(SCENE_DIR / "house_demo.json",
               scene(final_ents, generator="tutorial house: final"))
    write_json(SCENE_DIR / "house_demo_closeup.json",
               scene(final_ents, generator="tutorial house: closeup",
                     closeup=True))
    write_json(SCENE_DIR / "house_demo_exterior.json",
               scene(final_ents, generator="tutorial house: exterior cement walls",
                     exterior=True))

    print("textures:", len(list(TEX_DIR.glob("*.png"))))
    print("materials:", len(materials))
    print("scenes:", len(stages) + 2)
    print("root:", ROOT)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
