# -*- coding: utf-8 -*-
"""规模层压测夹具生成器（2026-12-10）。

**为什么需要它**：`docs/engine_gaps_2026-12-10.md` 的 P0 第 2 条指出，仓库里
最大的场景只有 156 个实体，而 MDI / Bindless / 分簇光照这些**为规模而做的
架构从没在规模上验证过**。要证伪或证实这句话，需要能把"规模"当参数调的
夹具 —— 手写 5 万个实体不现实，生成器几十行就够。

**三个维度必须独立**（这是本脚本的核心设计，不是三个并列参数那么简单）：

    --entities N   网格实体数      → 压 MDI / instancing / BVH 剔除 / CPU 录制
    --lights   L   局部点光数      → 压 分簇光照（ClusteredLighting）
    --materials K  材质数          → 压 材质合批（K 小 = 合批好，K 大 = 批数多）
    --textures T   checker 贴图数  → 压 Bindless 页表（纹理数组 + 每帧页表）

把它们混在一个场景里就分不清"是谁把帧时间吃掉了"。所以默认各自给一个
中等值，需要单独压某一维时把另外两维压到最小。

**三条纪律**：

  1. **确定性**：固定种子 + 只用有序遍历，同参数跑两次逐字节相同。否则
     "同配置前后对比"这件事根本不成立（性能数字差 10% 到底是引擎变了还是
     布局变了，说不清）。
  2. **材质名唯一**：`AssetManager` 对同名材质是**静默返回旧的那份**
     （`docs/world_scale_roadmap.md` §1.2 F1）。所以 K 个材质必须 K 个名字，
     否则"材质数"这一维根本压不上去 —— 全被合并成 1 个了。
  3. **世界范围固定，靠密度承载规模**（2026-12-10 踩过的坑，必须写下来）：

     第一版是"间距固定 2m、范围随实体数长大"。结果 2 万 / 5 万实体的
     `drawnOpaque` **都饱和在 4640**，GPU 时间几乎一样 —— 因为
     `Camera.h` 的远裁剪面是**硬编码 200m**（`m_zFar = 200.0f`），
     而 5 万实体那版相机距离 437m、网格 448m 宽，**绝大部分在远裁剪面
     之外被剔掉了**。也就是说那两份数据量的不是"5 万实体"，
     量的是"5 万实体里恰好落在 200m 内的 4640 个"。

     修正：**世界范围固定（默认 180m，全部落在远裁剪面内），实体密度随
     数量上升**，盒子边长 = 范围 / 网格数 / 2（间距恒为盒子的 2 倍，
     保证不重叠、不互相遮挡）。这样 `drawn ≈ N`，规模压力是真的。

     ⚠ 相机 JSON **只有** target/yaw/pitch/distance/fov 五个字段，
     **没有 far** —— 所以这个坑不能靠改场景文件绕过，只能靠夹具自限范围。

**纹理为什么要 `size=64`**：checker 默认 512²，256 张就是 256 MB 显存。
规模压测要的是"纹理**数量**"而不是"纹理面积"，所以压到 64²（256 张约
4 MB），保证显存不是瓶颈。

用法：

    # 基线对照：仓库现有最大规模（156 实体）
    python tools/gen_scale_fixture.py --entities 156 --out assets/scenes/scale/e156.json

    # 只压实体数（光源/材质压到最小）
    python tools/gen_scale_fixture.py --entities 20000 --lights 0 \\
        --materials 4 --textures 0 --out assets/scenes/scale/e20k.json

    # 只压光源（实体数压到 156，材质 4）
    python tools/gen_scale_fixture.py --entities 156 --lights 512 \\
        --materials 4 --textures 0 --out assets/scenes/scale/l512.json

    # 只压 Bindless
    python tools/gen_scale_fixture.py --entities 1024 --lights 0 \\
        --materials 256 --textures 256 --out assets/scenes/scale/t256.json
"""

import argparse
import colorsys
import json
import math
import os
import random
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SEED = 20261210

# 世界范围（米）。**必须小于相机远裁剪面 200m**（见模块头纪律 3）：
# 180m 的网格 + 相机后退距离，留出的余量刚好让整片网格都落在视锥内。
DEFAULT_EXTENT = 180.0
# 点光高度与照射范围。range 决定了每盏灯能覆盖多少个簇 —— 太小则分簇
# 几乎不做事（每簇 0~1 盏），太大则所有簇都塞满（分簇退化成暴力）。
# 8m 在 180m 的网格上是"一盏灯管一小片"，是有代表性的值。
LIGHT_Z = 2.2
LIGHT_RANGE = 8.0
LIGHT_INTENSITY = 6.0


def hsv(i, n, s=0.55, v=0.85):
    """第 i 个（共 n 个）色相轮转 → RGB。n<=1 时固定取 0.6。"""
    h = 0.6 if n <= 1 else (i % n) / float(n)
    r, g, b = colorsys.hsv_to_rgb(h, s, v)
    return [round(r, 4), round(g, 4), round(b, 4), 1.0]


def make_material(idx, n_mat, n_tex, tex_size):
    """第 idx 个材质。名字必须唯一（见模块头 F1）。

    贴图槽：只有 idx < n_tex 的材质带 checker —— 这样 --textures T 控制的
    是"有多少个材质**真的**用到贴图"，而不是"定义了多少张贴图"。
    """
    m = {
        "kind": "procedural",
        "name": "scale_mat_%04d" % idx,
        "baseColor": hsv(idx, n_mat),
        "metallic": 0.0,
        "roughness": 0.6,
        "normalScale": 0.0,
        "ao": 1.0,
        "emissive": [0.0, 0.0, 0.0],
        "doubleSided": False,
        "alphaBlend": False,
    }
    if idx < n_tex:
        m["albedo"] = {
            "kind": "checker",
            "name": "scale_tex_%04d" % idx,
            "colorA": [255, 255, 255, 255],
            "colorB": [int(c * 255) for c in hsv(idx, n_tex)[:3]] + [255],
            "cell": 8,
            "size": tex_size,
            "srgb": True,
        }
    return m


def make_mesh(name, shape, size):
    m = {"kind": "builtin", "shape": shape, "size": size, "name": name}
    if shape == "sphere":
        m["radius"] = size * 0.5
        m["segments"] = 24
        m["rings"] = 12
    return m


def make_primitive(shape, size):
    """`primitive` 块 = 编辑器可回改的生成参数。

    写端 `primitiveParamsToJson` 总是五个字段全写，所以这里也全写 ——
    省字段会让"生成 → 加载 → dump"的往返比较永远差几条（gen_first_level.py
    的模块头已经踩过这个坑）。
    """
    return {
        "kind": shape,
        "size": size,
        "radius": size * 0.5,
        "segments": 24,
        "rings": 12,
    }


def build(n_ent, n_light, n_mat, n_tex, shape, cast_shadow, tex_size, view,
          extent):
    rnd = random.Random(SEED)
    ents = []

    grid = max(1, int(math.ceil(math.sqrt(max(1, n_ent)))))
    # 网格以原点为中心。奇数/偶数都用 (i - (grid-1)/2) 这一个式子，
    # 免得"居中"在两种奇偶下差半格。
    half = (grid - 1) / 2.0
    # 间距 = 范围 / 网格数；盒子边长 = 间距 / 2 → **间距恒为盒子的 2 倍**，
    # 任何规模下都不重叠、不互相遮挡。这条比"盒子固定 1m"重要：
    # 盒子固定的话，密度上去就重叠，遮挡剔除会把绘制数压回去，
    # 量到的又不是"数量"压力了。
    spacing = extent / float(grid)
    box = spacing * 0.5

    # ---- 地面 ----
    # 必须有：没有地面时阴影无处可落、SSAO 没有大面积参照，
    # 量出来的 forward 时间不代表真实场景。
    ground_size = extent + 40.0
    ents.append({
        "name": "ScaleGround",
        "transform": {
            "position": [0.0, 0.0, 0.0],
            "rotation": [0.0, 0.0, 0.0],
            "scale": [1.0, 1.0, 1.0],
        },
        "parent": -1,
        "visible": True,
        "castShadow": True,
        "locked": True,
        "mesh": {"kind": "builtin", "shape": "plane", "size": ground_size,
                 "name": "scale_ground"},
        "material": {
            "kind": "procedural", "name": "scale_ground_mat",
            "baseColor": [0.35, 0.36, 0.38, 1.0], "metallic": 0.0,
            "roughness": 0.9, "normalScale": 0.0, "ao": 1.0,
            "emissive": [0.0, 0.0, 0.0], "doubleSided": False,
            "alphaBlend": False,
        },
    })

    # ---- 网格实体 ----
    # 材质按下标取模分配：n_mat 小 → 大量实体共用少数材质（合批友好）；
    # n_mat 大 → 批数跟着涨。两种极端都要能生成出来。
    for i in range(n_ent):
        gx = i % grid
        gy = i // grid
        x = (gx - half) * spacing
        y = (gy - half) * spacing
        # 高度上按盒子尺寸加一点确定性抖动：全在同一高度时盒子互相遮挡，
        # 深度预通道的 Early-Z 效果被高估。抖动幅度跟着盒子走，
        # 否则密度高时抖动会盖过盒子本身。
        z = box * 0.5 + rnd.uniform(0.0, box * 0.6)
        ents.append({
            "name": "E%06d" % i,
            "transform": {
                "position": [round(x, 5), round(y, 5), round(z, 5)],
                "rotation": [0.0, 0.0, 0.0],
                "scale": [1.0, 1.0, 1.0],
            },
            "parent": -1,
            "visible": True,
            "castShadow": cast_shadow,
            "mesh": make_mesh("scale_%s" % shape, shape, round(box, 5)),
            "primitive": make_primitive(shape, round(box, 5)),
            "material": make_material(i % n_mat, n_mat, n_tex, tex_size),
        })

    # ---- 局部点光 ----
    # 均匀撒在网格上（不是随机）：随机撒会出现"某次全挤在一角"，
    # 那会让分簇的 avg 灯数在两次运行间不可比。
    # 铺开范围固定为世界范围 —— 灯的**密度**才是这一维的变量。
    if n_light > 0:
        lgrid = max(1, int(math.ceil(math.sqrt(n_light))))
        lhalf = (lgrid - 1) / 2.0
        lstep = extent / float(lgrid)
        for i in range(n_light):
            lx = (i % lgrid - lhalf) * lstep
            ly = (i // lgrid - lhalf) * lstep
            ents.append({
                "name": "L%04d" % i,
                "transform": {
                    "position": [round(lx, 3), round(ly, 3), LIGHT_Z],
                    "rotation": [0.0, 0.0, 0.0],
                    "scale": [1.0, 1.0, 1.0],
                },
                "parent": -1,
                "visible": True,
                "castShadow": False,
                "mesh": None,
                "material": None,
                "pointLight": {
                    "color": hsv(i, n_light, 0.35, 1.0)[:3],
                    "intensity": LIGHT_INTENSITY,
                    "range": LIGHT_RANGE,
                    "enabled": True,
                    "castsShadow": False,
                },
            })

    # ---- 相机 ----
    # 距离跟着**世界范围**走而不是实体数走 —— 范围固定，相机就固定，
    # 于是不同规模之间只有"密度"这一个变量在动。
    #
    # `view=all`  ：整片网格都在视锥里，剔除**不**生效，量的是最坏情况。
    # `view=half` ：只看一半，剔除生效，量的是"视锥剔除能省多少"。
    # 两种都要有：只测 all 会把剔除的贡献算成 0，只测 half 会高估。
    if view == "all":
        distance = extent * 0.95 + 12.0
    else:
        distance = extent * 0.55 + 10.0
    camera = {
        "target": [0.0, 0.0, 0.5],
        "yaw": 0.7853982,          # 45°，让网格对角线朝向镜头
        "pitch": 0.95,             # 俯视
        "distance": round(distance, 3),
    }

    return {
        "version": 1,
        "generator": "tools/gen_scale_fixture.py (scale fixture)",
        # 这段元数据是为了让"这份夹具到底是哪一维的压测"一眼可读 ——
        # 半年后看到 e20k.json 时不用翻脚本才知道它压的是什么。
        "scale": {
            "entities": n_ent, "lights": n_light, "materials": n_mat,
            "textures": n_tex, "shape": shape, "view": view,
            "castShadow": cast_shadow, "texSize": tex_size,
            "extent": extent, "grid": grid,
            "spacing": round(spacing, 5), "box": round(box, 5),
        },
        "camera": camera,
        "physics": {
            "enabled": True,
            "groundPlane": True,
            "fixedTimeStep": 0.0166666675,
            "maxSubSteps": 4,
        },
        "entities": ents,
    }


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--entities", type=int, default=1024)
    ap.add_argument("--lights", type=int, default=16)
    ap.add_argument("--materials", type=int, default=8)
    ap.add_argument("--textures", type=int, default=0,
                    help="带 checker 贴图的材质数（<= materials）")
    ap.add_argument("--shape", default="cube",
                    choices=["cube", "sphere", "cylinder"])
    ap.add_argument("--no-shadow", action="store_true",
                    help="实体不投影（把 shadows 段压到 0，单独看 forward）")
    ap.add_argument("--tex-size", type=int, default=64)
    ap.add_argument("--view", default="all", choices=["all", "half"])
    ap.add_argument("--extent", type=float, default=DEFAULT_EXTENT,
                    help="世界范围（米）。**必须 < 200**（相机远裁剪面是"
                         "硬编码 200m，见模块头纪律 3）；超过它，实体就会被"
                         "远裁剪面剔掉，量到的不是规模而是残影")
    ap.add_argument("--out", required=True)
    args = ap.parse_args()

    if args.materials < 1:
        print("✗ --materials 至少 1（0 个材质 = 实体没材质，量不到东西）")
        return 1
    if args.textures > args.materials:
        print("✗ --textures (%d) 不能超过 --materials (%d)："
              "贴图是挂在材质上的" % (args.textures, args.materials))
        return 1
    if args.entities < 1:
        print("✗ --entities 至少 1")
        return 1
    # 远裁剪面是硬编码 200m（Camera.h:168），相机还要后退 distance 才看得到
    # 整片网格。给一条硬闸门：范围超了就不是"量错了"而是"量不到"。
    if args.extent >= 200.0:
        print("✗ --extent %.0f 超过相机远裁剪面 200m（Camera.h:168 硬编码）"
              % args.extent)
        print("  实体会被远裁剪面剔掉，drawn 饱和在远裁剪面内的数量 —— "
              "量到的不是规模。")
        print("  要压更大世界，得先让相机 far 可配置（当前场景 JSON 没有 far 字段）。")
        return 1

    doc = build(args.entities, args.lights, args.materials, args.textures,
                args.shape, not args.no_shadow, args.tex_size, args.view,
                args.extent)

    out = args.out if os.path.isabs(args.out) else os.path.join(ROOT, args.out)
    os.makedirs(os.path.dirname(out), exist_ok=True)
    # 紧凑序列化：5 万实体 pretty-print 出来有几百 MB，读都读不动。
    with open(out, "w", encoding="utf-8") as f:
        json.dump(doc, f, ensure_ascii=False, separators=(",", ":"))

    size_mb = os.path.getsize(out) / (1024.0 * 1024.0)
    n = len(doc["entities"])
    sc = doc["scale"]
    print("→ %s" % out)
    print("  实体 %d（含地面 1 + 灯 %d）  材质 %d  贴图 %d  网格 %dx%d"
          % (n, args.lights, args.materials, args.textures,
             sc["grid"], sc["grid"]))
    print("  范围 %.0fm  间距 %.3fm  盒子 %.3fm  文件 %.2f MB  "
          "相机 distance=%.1f view=%s"
          % (sc["extent"], sc["spacing"], sc["box"], size_mb,
             doc["camera"]["distance"], args.view))
    return 0


if __name__ == "__main__":
    sys.exit(main())
