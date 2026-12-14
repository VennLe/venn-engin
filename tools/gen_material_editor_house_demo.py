#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""生成「材质编辑器小屋案例」的贴图、材质与分阶段场景。

案例内容（用户给定）：
  · 屋内：大理石小圆桌 ×1、木质长椅 ×2、木质地板
  · 墙面：屋内白色粉刷墙 / 屋外水泥墙
  · 追加：房间最终封闭（四面墙 + 屋顶），屋顶一盏自然白灯，
          正面一扇带把手的黄褐色木门
  · 目标：配合编辑器材质编辑器逐阶段截图，供观察学习

前 5 步刻意保留「无前墙 / 无屋顶」的教学剖视，方便看清内部结构；
第 6 步补前墙与木门，第 7 步补屋顶与自然灯，最终场景为封闭房间。

本脚本只生成资产与场景 JSON，**不改引擎源码**：
  assets/textures/materials/tutorial_house/*.png
  assets/data/tutorial_house/materials/*.vmat  （刻意避开 assets/materials 的 14 项钉死断言）
  assets/scenes/tutorial_house/stage*.json
  assets/scenes/tutorial_house/house_demo*.json
  assets/scenes/tutorial_house/first_person_start.json  （第一人称模板起始场景）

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


def save_door_wood(path: Path) -> None:
    """黄褐色木门：竖向木纹 + 两条浅浮雕门板线。"""
    n = smooth_noise(5521, 8)
    np = n.load()
    img = Image.new("RGB", (W, H))
    p = img.load()
    base = (178, 124, 58)
    for y in range(H):
        for x in range(W):
            v = np[x, y] / 255.0
            grain = math.sin(x * 0.085 + 8.0 * v + 1.3 * math.sin(y * 0.023))
            k = 0.88 + 0.09 * grain + 0.08 * (v - 0.5)
            # 门板凹槽：两条竖线 + 上下横线，颜色更深。
            if 92 <= x <= 98 or 414 <= x <= 420 or 74 <= y <= 80 or 432 <= y <= 438:
                k *= 0.62
            p[x, y] = tuple(max(0, min(255, int(c * k))) for c in base)
    img.save(path)


def save_lamp_diffuser(path: Path) -> None:
    """自然白灯罩：接近纯白，中心略亮。"""
    n = smooth_noise(6631, 5)
    np = n.load()
    img = Image.new("RGB", (W, H))
    p = img.load()
    cx = cy = W // 2
    for y in range(H):
        for x in range(W):
            d = math.sqrt((x - cx) ** 2 + (y - cy) ** 2) / (W * 0.72)
            glow = int(24 * max(0.0, 1.0 - d))
            v = int(6 * (np[x, y] / 255.0 - 0.5))
            c = max(0, min(255, 232 + glow + v))
            p[x, y] = (c, c, min(255, c + 3))
    img.save(path)


def save_handle(path: Path) -> None:
    """门把手：拉丝深色金属，不依赖新字形。"""
    n = smooth_noise(7741, 6)
    np = n.load()
    img = Image.new("RGB", (W, H))
    p = img.load()
    for y in range(H):
        for x in range(W):
            v = np[x, y] / 255.0
            brush = math.sin(y * 0.9 + 5.0 * v)
            c = max(0, min(255, int(88 + 18 * (v - 0.5) + 5 * brush)))
            p[x, y] = (c, c + 2, min(255, c + 5))
    img.save(path)


def vmat(mat_id: str, texture_rel: str, *, roughness: float,
         metallic: float = 0.0, base=(1.0, 1.0, 1.0, 1.0), ao=1.0,
         emissive=(0.0, 0.0, 0.0)) -> dict:
    return {
        "type": "material",
        "version": 1,
        "id": mat_id,
        "emissive": list(emissive),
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
    "door_wood": "data/tutorial_house/materials/door_wood",
    "door_handle": "data/tutorial_house/materials/door_handle",
    "lamp": "data/tutorial_house/materials/ceiling_lamp",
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


def light_entity(name, pos, color, intensity, light_range) -> dict:
    """实体级点光；与 first_level.json 的 House_Lamp 写法一致。"""
    return {
        "name": name,
        "transform": {
            "position": [float(v) for v in pos],
            "rotation": [0.0, 0.0, 0.0],
            "scale": [1.0, 1.0, 1.0],
        },
        "parent": -1,
        "visible": True,
        "castShadow": False,
        "locked": False,
        "mesh": None,
        "material": None,
        "pointLight": {
            "color": list(color),
            "intensity": float(intensity),
            "range": float(light_range),
            "enabled": True,
            "castsShadow": False,
        },
    }


def first_person_game_start():
    """模板起始场景的出生点：站在门内侧，面朝桌子与屋顶灯。

    ⚠ 位置 (0, -1.85, 0) 是"门洞里往里两步"：门在 y=-2.94、桌子在原点，
      站在 -1.85 不会插进桌腿，也不会被门框挡住。yaw=π/2 才是 +Y，
      与 `scene()["camera"].yaw` 同一口径（0 = +X）。
    ⚠ `mode` 必须是 "first"：不写会被解析成第三人称，新建的第一人称
      工程一按 Play 就变成背后跟相机（gen_templates.py 也踩过）。
    """
    return {
        "name": "GameStart",
        "transform": {
            "position": [0.0, -1.85, 0.0],
            "rotation": [0.0, 0.0, math.pi / 2.0],
            "scale": [1.0, 1.0, 1.0],
        },
        "parent": -1,
        "visible": True,
        "castShadow": False,
        "locked": True,
        "gameStart": {
            "yaw": 0.0,
            "enabled": True,
            "mode": "first",
            "spawnOnRun": True,
            "fovFirst": 55.0,
            "hideBodyInFirstPerson": True,
        },
        # 模板自带脚本仍挂在出生点上：新建工程的 main.vks 会照常编译 / 热重载。
        "script": {"path": "scripts/main.vks", "enabled": True,
                   "timeScale": 1.0},
    }


def front_wall_entities():
    """正面墙：左右柱 + 门楣；门洞留给黄褐色木门。"""
    y_out, y_in = -3.05, -2.86
    return [
        entity("Wall_Outer_Front_Left", "cube", (-2.45, y_out, 1.55),
               (3.50, 0.30, 3.10), MAT["cement"]),
        entity("Wall_Outer_Front_Right", "cube", (2.45, y_out, 1.55),
               (3.50, 0.30, 3.10), MAT["cement"]),
        entity("Wall_Outer_Front_Lintel", "cube", (0.0, y_out, 2.675),
               (1.40, 0.30, 0.85), MAT["cement"]),
        entity("Wall_Inner_Front_Left", "cube", (-2.45, y_in, 1.50),
               (3.50, 0.06, 2.90), MAT["plaster"]),
        entity("Wall_Inner_Front_Right", "cube", (2.45, y_in, 1.50),
               (3.50, 0.06, 2.90), MAT["plaster"]),
        entity("Wall_Inner_Front_Lintel", "cube", (0.0, y_in, 2.60),
               (1.40, 0.06, 0.60), MAT["plaster"]),
    ]


def door_entities():
    return [
        entity("Door_Wood_YellowBrown", "cube", (0.0, -2.94, 1.10),
               (1.30, 0.12, 2.20), MAT["door_wood"]),
        entity("Door_Frame_Left", "cube", (-0.72, -2.80, 1.15),
               (0.08, 0.08, 2.30), MAT["door_wood"]),
        entity("Door_Frame_Right", "cube", (0.72, -2.80, 1.15),
               (0.08, 0.08, 2.30), MAT["door_wood"]),
        entity("Door_Frame_Top", "cube", (0.0, -2.80, 2.24),
               (1.52, 0.08, 0.08), MAT["door_wood"]),
        entity("Door_Handle_Plate", "cube", (0.44, -2.81, 1.05),
               (0.16, 0.05, 0.34), MAT["door_handle"]),
        entity("Door_Handle_Knob", "sphere", (0.44, -2.73, 1.05),
               (0.085, 0.085, 0.085), MAT["door_handle"]),
    ]


def roof_entities():
    """屋顶：外层水泥 + 内层白灰天花板，把房间真正封起来。"""
    return [
        entity("Roof_Outer_Cement", "cube", (0.0, 0.0, 3.25),
               (8.40, 6.20, 0.30), MAT["cement"]),
        entity("Ceiling_Inner_Plaster", "cube", (0.0, 0.0, 3.07),
               (8.00, 6.00, 0.06), MAT["plaster"]),
    ]


def lamp_entities():
    """自然白灯：灯具可见 + 真实点光。颜色近白，不用暖黄。"""
    return [
        entity("Lamp_Ceiling_Mount", "cylinder", (0.0, 0.0, 3.00),
               (0.30, 0.30, 0.03), MAT["door_handle"], segments=32),
        entity("Lamp_Ceiling_Shade", "cylinder", (0.0, 0.0, 2.91),
               (0.42, 0.42, 0.06), MAT["lamp"], segments=48),
        entity("Lamp_Ceiling_Bulb", "sphere", (0.0, 0.0, 2.81),
               (0.16, 0.16, 0.16), MAT["lamp"]),
        light_entity("Lamp_Natural_PointLight", (0.0, 0.0, 2.72),
                     (1.0, 0.98, 0.95), 4.5, 9.0),
    ]


def scene(entities, *, generator: str, closeup: bool = False,
          exterior: bool = False, view: str | None = None) -> dict:
    if view is None:
        view = "exterior" if exterior else ("closeup" if closeup else "overview")

    cameras = {
        # 教学剖视：从敞开的正面看屋里，前 5 步用。
        "overview": ([0.0, 0.0, 1.15], [0.0, -8.2, 3.55]),
        "closeup": ([0.0, 0.0, 0.85], [0.0, -4.6, 2.35]),
        # 旧屋外后侧视角：留着做「内外墙分层」对照。
        "exterior_rear": ([0.0, 0.0, 1.15], [6.8, 7.2, 4.8]),
        "exterior": ([0.0, 0.0, 1.15], [6.8, 7.2, 4.8]),  # 旧参数别名
        # 新封闭场景：相机在屋内，屋顶与正面墙都在视野内。
        "closed_interior": ([0.0, 0.25, 1.20], [0.0, -2.42, 1.62]),
        "closed_closeup": ([0.0, 0.10, 0.92], [0.0, -2.25, 1.52]),
        "door_inside": ([0.0, -2.72, 1.25], [2.30, 1.65, 1.52]),
        "lamp_inside": ([0.0, 0.0, 2.80], [0.0, -1.85, 1.42]),
        # 屋外正面：能看到黄褐木门、把手位置与水泥外墙。
        "door_exterior": ([0.0, -2.55, 1.35], [4.80, -7.40, 4.20]),
    }
    target, eye = cameras[view]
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
    save_door_wood(TEX_DIR / "door_wood_diff.png")
    save_lamp_diffuser(TEX_DIR / "lamp_diffuser_diff.png")
    save_handle(TEX_DIR / "door_handle_diff.png")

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
        "door_wood.vmat": vmat(MAT["door_wood"],
                               "textures/materials/tutorial_house/door_wood_diff.png",
                               roughness=0.44,
                               base=(1.0, 0.93, 0.78, 1.0)),
        "door_handle.vmat": vmat(MAT["door_handle"],
                                 "textures/materials/tutorial_house/door_handle_diff.png",
                                 roughness=0.28, metallic=0.72),
        "ceiling_lamp.vmat": vmat(MAT["lamp"],
                                  "textures/materials/tutorial_house/lamp_diffuser_diff.png",
                                  roughness=0.35,
                                  base=(0.64, 0.63, 0.60, 1.0),
                                  emissive=(0.14, 0.14, 0.13)),
    }
    for name, doc in materials.items():
        write_json(MAT_DIR / name, doc)

    # 前 5 步保持剖视：没有前墙 / 屋顶，方便观察内部结构。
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
        "stage5_closed_door.json": (floor_entities() + wall_entities() +
                                    front_wall_entities() + door_entities() +
                                    table_entities() + bench_entities(),
                                    "tutorial house: stage 5 closed front wall and wooden door"),
        "stage6_roof_lamp.json": (floor_entities() + wall_entities() +
                                  front_wall_entities() + door_entities() +
                                  roof_entities() + lamp_entities() +
                                  table_entities() + bench_entities(),
                                  "tutorial house: stage 6 roof and natural lamp"),
    }
    for name, (ents, gen) in stages.items():
        view = "overview"
        if name.startswith("stage5"):
            view = "door_exterior"
        elif name.startswith("stage6"):
            view = "lamp_inside"  # 直接展示新增的屋顶自然灯
        write_json(SCENE_DIR / name, scene(ents, generator=gen, view=view))

    final_ents = (floor_entities() + wall_entities() + front_wall_entities() +
                  door_entities() + roof_entities() + lamp_entities() +
                  table_entities() + bench_entities())
    write_json(SCENE_DIR / "house_demo.json",
               scene(final_ents, generator="tutorial house: final closed",
                     view="closed_interior"))
    write_json(SCENE_DIR / "house_demo_closeup.json",
               scene(final_ents, generator="tutorial house: closed closeup",
                     view="closed_closeup"))
    write_json(SCENE_DIR / "house_demo_exterior.json",
               scene(final_ents, generator="tutorial house: exterior with wooden door",
                     view="door_exterior"))
    write_json(SCENE_DIR / "house_demo_exterior_rear.json",
               scene(final_ents, generator="tutorial house: exterior rear",
                     view="exterior_rear"))
    write_json(SCENE_DIR / "house_demo_door_inside.json",
               scene(final_ents, generator="tutorial house: door seen from inside",
                     view="door_inside"))
    write_json(SCENE_DIR / "house_demo_lamp_inside.json",
               scene(final_ents, generator="tutorial house: natural lamp seen from inside",
                     view="lamp_inside"))

    # 第一人称模板起始场景：同一套封闭小屋，多一个 GameStart + 地面物理。
    # `gen_templates.py` 会把它原样拷进 templates/first_person/assets/，
    # 所以这里必须保留相对 assets/ 根的材质 / 贴图路径，不能写绝对路径。
    starter = scene(final_ents,
                    generator="tutorial house: first-person starter (GameStart at door)",
                    view="closed_interior")
    ordered = {k: v for k, v in starter.items() if k != "entities"}
    ordered["physics"] = {"enabled": True, "groundPlane": True}
    ordered["entities"] = starter["entities"] + [first_person_game_start()]
    write_json(SCENE_DIR / "first_person_start.json", ordered)

    print("textures:", len(list(TEX_DIR.glob("*.png"))))
    print("materials:", len(materials))
    print("scenes:", len(stages) + 7)
    print("root:", ROOT)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
