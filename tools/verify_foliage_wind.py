#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""植被风场（2026-12-11）端到端验收。

验什么
======
树 / 灌木 / 花 / 草这四种**内置植被网格**以前是完全静止的：风只作用在
GPU 草通道上（GrassGpuPass），而 `assets.tree()` / `bush()` / `flower()`
生成的网格一动不动。这一轮把风场接到 pbr.vert / shadow.vert 上，权重走
**顶点色 alpha**（锚定度）。

A 契约：风场数学是**共享头文件**（venn_foliage_wind.glsl）而不是抄进
  两个着色器；shadow.vert 读顶点色且属性表真的喂了 location 5；
  FrameUBO 尾部追加（896 字节）；四种植被写 alpha 梯度、岩石不写。
B 零回归：真场景跑起来、验证层 0 错误；灌木能存盘读回（顺带修的 bug）。
C 受风证据（本脚本的核心）：同一场景、同一相机、**风场时钟冻结**，
  只切风开关：
    · 树 / 灌木的像素明显变化；
    · 石头**逐像素不变**（没有 alpha 梯度的网格位移恒 0）；
    · 地面上的树影跟着变（影子必须和树一起摆）。
D 时间推进：把时钟钉在两个不同秒数，树必须不同 —— 证明这是"活的风"
  而不是一个固定偏移量。
E 关闭 = 基线：`enabled=0` 与 `strength=0` 两条路径回到同一张图。

⚠ 纪律：不改任何既有 verify_*.py 判据。GUI 脚本必须串行跑
  （kill_stale_editors 会无差别杀掉其它实例）。

为什么要冻结时钟
----------------
风是时间的函数：两轮截图之间树本来就在动，"风开/风关"的差异里会混进
时间噪声，"石头不动"这种逐像素断言根本立不住。所以加了
`MYVK_FOLIAGE_WIND_TIME`（把 m_foliageWindTime 钉死）。冻结之后两轮
之间**没有任何噪声源** —— 这条纪律是本脚本所有逐像素判据的前提。

用法：
    python tools/verify_foliage_wind.py
    python tools/verify_foliage_wind.py --only ABC
"""

import argparse
import json
import os
import re
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
sys.path.insert(0, HERE)

import verify_flags as F  # noqa: E402
from capture_window import capture_stable  # noqa: E402
from verify_add_menu import kill_stale_editors  # noqa: E402

BIN = F.BIN
ASSETS = F.ASSETS
SRC_SCENE = F.SRC_SCENE
PROBE_REL = "scenes/_foliagewind_probe.json"
PROBE = os.path.join(ASSETS, PROBE_REL)
OUT = os.path.join(ROOT, "..", "_venn_verify", "_regression")

MAT_DIR = os.path.join(ASSETS, "materials")
MAT_REL = "materials/_windprobe_%s.vmat"

# 冻结的两个时刻。取 3.25 / 3.80：与 GrassField.h 自检用的 3.25 同一个
# 习惯值，两个时刻之间 slow 项（2.3 rad/s）走了约 1.26 rad —— 差别足够
# 大，又不至于正好落在 sin 的对称点上把差异抵消掉。
T_A = "3.25"
T_B = "3.80"

# 风强度比默认（0.14 m）大：树梢位移 0.60 × 0.60 = 0.36 m。默认强度下
# 位移只有 8 cm，在 17 m 外的相机里只有一两个像素，判据会被抗锯齿噪声
# 吃掉。这不是"把风调假"，而是把被测量的量放到量程内。
WIND_STRENGTH = "0.60"

results = []


def check(name, ok, detail=""):
    results.append((name, bool(ok), detail))
    print("[%s] %s  %s" % ("PASS" if ok else "FAIL", name, detail))


# ---------------------------------------------------------------- 夹具

def vmat(rel_id, base, emissive, double_sided):
    """一个最小 .vmat。字段与 ground.vmat 逐项对齐（多一个字段不会被拒，
    少一个可能静默退化成默认材质）。"""
    return {
        "type": "material", "version": 1, "id": rel_id,
        "emissive": emissive,
        "doubleSided": double_sided,
        "normalScale": 1.0, "ao": 1.0,
        "alphaCutoff": 0.5, "alphaMode": "opaque",
        "shadingModel": "default",
        "baseColor": base,
        "metallic": 0.0, "roughness": 0.9,
    }


# 颜色 = 判据的坐标系。四种植被各占一个色相，石头独占红色：
#   绿 = 树 / 花   蓝 = 灌木   红 = 石头   灰 = 地面（无自发光）
# 自发光是为了让掩码不受光照 / 阴影影响 —— 掩码一旦被阴影污染，
# "石头没动"这条判据就会因为影子扫过石头而误报。
MATS = {
    "tree":  vmat("materials/_windprobe_tree",  [0.05, 0.55, 0.05, 1.0],
                  [0.0, 0.55, 0.0], True),
    "bush":  vmat("materials/_windprobe_bush",  [0.05, 0.05, 0.55, 1.0],
                  [0.0, 0.0, 0.55], True),
    "rock":  vmat("materials/_windprobe_rock",  [0.55, 0.05, 0.05, 1.0],
                  [0.55, 0.0, 0.0], False),
    "ground": vmat("materials/_windprobe_ground", [0.45, 0.45, 0.45, 1.0],
                   [0.0, 0.0, 0.0], False),
}


def write_probe():
    """探针场景：地面 + 树 + 灌木 + 花 + 石头。

    布局按相机约定摆（engine/scene/Camera.h 的 angleDir）：yaw=0 时相机在
    +X 一侧、看向 -X、**右方是 +Y**。所以沿 Y 摊开 = 沿屏幕左右摊开。
    石头放 -Y、灌木放 +Y：太阳方向 (0.42, 0.66, -0.62) 的影子朝 +Y 那侧
    铺开，石头离影子足够远 —— 影子扫过石头会让"石头逐像素不变"误报。
    """
    for key, doc in MATS.items():
        os.makedirs(MAT_DIR, exist_ok=True)
        with open(os.path.join(MAT_DIR, "_windprobe_%s.vmat" % key), "w",
                  encoding="utf-8", newline="\n") as f:
            json.dump(doc, f, ensure_ascii=False, indent=2)

    with open(SRC_SCENE, "r", encoding="utf-8") as f:
        demo = json.load(f)
    ground = None
    for e in demo.get("entities", []):
        if e.get("name") == "Ground":
            ground = json.loads(json.dumps(e))
            break
    if ground is None:
        raise RuntimeError("script_demo.json 里没有 Ground 实体")

    def entity(name, shape, size, mesh_name, pos, mat_key, cast_shadow):
        e = json.loads(json.dumps(ground))
        e["name"] = name
        e["locked"] = False
        e["castShadow"] = cast_shadow
        e["mesh"] = {"kind": "builtin", "shape": shape, "size": size,
                     "name": mesh_name}
        e["material"] = {"kind": "vmat",
                         "path": MAT_REL % mat_key,
                         "name": "materials/_windprobe_%s" % mat_key,
                         "id": "materials/_windprobe_%s" % mat_key}
        e["transform"] = {"position": pos, "rotation": [0.0, 0.0, 0.0],
                          "scale": [1.0, 1.0, 1.0]}
        return e

    ground["material"] = {"kind": "vmat", "path": MAT_REL % "ground",
                          "name": "materials/_windprobe_ground",
                          "id": "materials/_windprobe_ground"}

    entities = [
        ground,
        entity("WindTree", "tree", 4.0, "windprobe_tree",
               [0.0, 0.0, 0.0], "tree", True),
        entity("WindBush", "bush", 1.4, "windprobe_bush",
               [0.0, 5.5, 0.0], "bush", True),
        entity("WindFlower", "flower", 0.7, "windprobe_flower",
               [0.0, 2.6, 0.0], "tree", True),
        entity("WindRock", "rock", 1.6, "windprobe_rock",
               [0.0, -5.5, 0.0], "rock", True),
    ]

    light = json.loads(json.dumps(demo.get("light", {})))
    light["castsShadow"] = True

    scene = {
        "version": demo.get("version", 1),
        "generator": "verify_foliage_wind.py",
        # 角度单位是**弧度**（|pitch| < 1.5533 不会触发"按度读入"的启发式）。
        # 相机在 +X 侧上方，看向 -X；target 抬高到 1.6 让整棵树进画面。
        "camera": {"target": [0.0, 0.0, 1.6], "yaw": 0.0, "pitch": 0.16,
                   "distance": 17.0, "fov": 50.0},
        "light": light,
        "physics": demo.get("physics", {}),
        "entities": entities,
    }
    os.makedirs(os.path.dirname(PROBE), exist_ok=True)
    with open(PROBE, "w", encoding="utf-8", newline="\n") as f:
        json.dump(scene, f, ensure_ascii=False, indent=1)


def cleanup_probe():
    for p in [PROBE] + [os.path.join(MAT_DIR, "_windprobe_%s.vmat" % k)
                        for k in MATS]:
        try:
            os.remove(p)
        except OSError:
            pass


# ---------------------------------------------------------------- 截图

def shot(env_extra, tag="SCENE-CAMERA"):
    kill_stale_editors()
    # 关掉自动曝光与 TAA：两者都会把"两轮之间的全局差异"变成噪声源，
    # 而本脚本的判据是逐像素的。
    env = {"MYVK_AUTOEXP": "0", "MYVK_TAA": "0", "MYVK_SHADOW": "1"}
    env.update(env_extra)
    proc, hwnd, tap = F.run_editor(scene=PROBE_REL, timeout=75.0,
                                   wait_tag=tag, env_extra=env)
    try:
        if not hwnd:
            return None, F.snap(tap)
        time.sleep(1.5)
        img = capture_stable(hwnd, tries=10, delay=0.4)
        return img, F.snap(tap)
    finally:
        F.close(proc)


def viewport_slice(img):
    """视口区域（避开菜单 / 面板 / 状态栏）。"""
    import numpy as np
    a = np.asarray(img.convert("RGB"), dtype=np.float32)
    h, w = a.shape[:2]
    return a[int(h * 0.14):int(h * 0.88), int(w * 0.20):int(w * 0.78)]


def masks(img):
    """按色相分三类：绿 = 树/花，蓝 = 灌木，红 = 石头。"""
    a = viewport_slice(img)
    r, g, b = a[..., 0], a[..., 1], a[..., 2]
    green = (g > r + 40) & (g > b + 40)
    blue = (b > r + 40) & (b > g + 40)
    red = (r > g + 40) & (r > b + 40)
    return green, blue, red


def diff_map(img_a, img_b):
    import numpy as np
    return np.abs(viewport_slice(img_a) - viewport_slice(img_b)).sum(axis=2)


def val_errors(lines):
    """验证层**错误**行。

    ⚠ 不能只匹配 "validation"：正常的启动日志里就有
    "Vulkan instance created (validation: ON)"。
    """
    return [l for l in lines
            if re.search(r"Validation Error|VUID-|validation layer.*error",
                         l, re.I)]


# ---------------------------------------------------------------- A
def a_group():
    print("\n-- A · 契约（共享头文件 / 属性表 / 锚定度）--")
    sh = os.path.join(ROOT, "assets", "shaders")
    wind = open(os.path.join(sh, "venn_foliage_wind.glsl"),
                encoding="utf-8").read()
    pbr_v = open(os.path.join(sh, "pbr.vert"), encoding="utf-8").read()
    sh_v = open(os.path.join(sh, "shadow.vert"), encoding="utf-8").read()
    mesh_h = open(os.path.join(ROOT, "engine", "assets", "Mesh.h"),
                  encoding="utf-8").read()
    foliage = open(os.path.join(ROOT, "engine", "assets", "FoliageMesh.cpp"),
                   encoding="utf-8").read()
    rt = open(os.path.join(ROOT, "engine", "render", "RenderTypes.h"),
              encoding="utf-8").read()

    check("pbr.vert include 风场头文件",
          '#include "venn_foliage_wind.glsl"' in pbr_v)
    check("shadow.vert include 同一份", '#include "venn_foliage_wind.glsl"' in sh_v)
    check("pbr.vert 调 vennFoliageWind", "vennFoliageWind(" in pbr_v)
    check("shadow.vert 调 vennFoliageWind", "vennFoliageWind(" in sh_v)
    check("两边都没把风场数学抄进去",
          "vec3 vennFoliageWind(" not in pbr_v and
          "vec3 vennFoliageWind(" not in sh_v,
          "抄一份 = 树摆而影子不摆，且不报错")
    check("位移在 model 变换之后（世界空间）",
          "world.xyz += vennFoliageWind(" in pbr_v and
          "world.xyz += vennFoliageWind(" in sh_v)
    check("相位用实例原点（同一棵树内部一致）",
          "modelMat[3].xyz)" in pbr_v and "push.model[3].xyz)" in sh_v)
    check("零长度风向不产生 NaN",
          "if (dirLen < 1.0e-5) return vec3(0.0);" in wind)
    check("总开关关着时恒 0",
          "if (ubo.foliageWindParams.w < 0.5) return vec3(0.0);" in wind)

    check("shadow.vert 声明 inColor（location 5）",
          "layout(location = 5) in vec4 inColor;" in sh_v)
    check("阴影属性表喂了 location 5",
          "attributesFor({0, 1, 2, 3, 4, 5, 7, 8})" in mesh_h,
          "少喂一条 → 读到全 0 → 影子永远不动")

    check("FrameUBO 尾部追加到 896",
          'static_assert(sizeof(FrameUBO) == 896' in rt)
    check("FrameUBO 声明了 foliageWindDir / Params",
          "foliageWindDir" in rt and "foliageWindParams" in rt)

    # 锚定度：四个植被调 writeWindAnchor，岩石不调。
    for fn, ok in (("buildGrassMesh", True), ("buildFlowerMesh", True),
                   ("buildBushMesh", True), ("buildTreeMesh", True),
                   ("buildRockMesh", False)):
        body = _fn_body(foliage, fn)
        called = "writeWindAnchor(" in body
        check("%s %s writeWindAnchor" % (fn, "调用" if ok else "不调用"),
              called == ok,
              "" if called == ok else "锚定度写错对象了")

    # 锚定度定义成 "1 = 钉死"：`Vertex::color` 默认全 1，所以没处理过的
    # 网格位移恒 0、老场景逐像素不变。反过来定义会让仓库里每个网格都摆。
    #
    # ⚠ 2026-12-11（P1）改判据的写法、不改它的含义：为了给 LOD 自检提供
    #   跨级比对的闭式，那行赋值被抽进了 `windAnchorAt()`。原来盯的是
    #   `verts[i].color.a = 1.0f - amp` 这个字面量，现在盯两处：闭式里
    #   确实是 `1.0f - amp * ...`，且 `writeWindAnchor` 把它写回 color.a。
    #   两条合起来与原判据等价（少任何一条都会红）。
    check("锚定度定义成 1=钉死（老网格逐像素不变）",
          "return 1.0f - amp * std::pow(t, ex);" in foliage and
          "verts[i].color.a =" in foliage and
          "windAnchorAt(verts[i].pos.z" in foliage,
          "闭式返回 1-amp*t^ex 且写回 color.a")

    for spv in ("pbr.vert.spv", "pbr.inst.vert.spv", "pbr.mdi.vert.spv",
                "shadow.vert.spv"):
        p = os.path.join(BIN, "shaders", spv)
        check("已编译 " + spv,
              os.path.isfile(p) and os.path.getsize(p) > 64,
              "%d bytes" % (os.path.getsize(p) if os.path.isfile(p) else 0))


def _fn_body(src, fn):
    """取 `void fn(` 之后到下一个顶层 `}` 为止的函数体。"""
    i = src.find("void %s(" % fn)
    if i < 0:
        return ""
    j = src.find("\n}\n", i)
    return src[i:j if j > 0 else len(src)]


# ---------------------------------------------------------------- B
def b_group():
    print("\n-- B · 真场景跑起来，验证层 0 错误 --")
    write_probe()
    img, lines = shot({"MYVK_FOLIAGE_WIND": "1",
                       "MYVK_FOLIAGE_WIND_TIME": T_A,
                       "MYVK_FOLIAGE_WIND_STRENGTH": WIND_STRENGTH})
    check("编辑器起来了", img is not None)
    check("场景相机读到了（探针场景真的加载了）",
          any("SCENE-CAMERA" in l for l in lines))
    check("验证层 0 错误", not val_errors(lines),
          "; ".join(val_errors(lines)[:2]))
    check("没有 'unknown builtin shape'（灌木能读回来）",
          not any("unknown builtin shape" in l for l in lines),
          "灌木在 SceneSerializer 里缺反序列化分支 → 存盘即消失")
    if img is not None:
        g, b, r = masks(img)
        check("树画出来了（绿色）", int(g.sum()) > 800, "n=%d" % int(g.sum()))
        check("灌木画出来了（蓝色）", int(b.sum()) > 200, "n=%d" % int(b.sum()))
        check("石头画出来了（红色）", int(r.sum()) > 200, "n=%d" % int(r.sum()))
    return img


# ---------------------------------------------------------------- C
def c_group(img_on):
    print("\n-- C · 受风证据：风开/关 A/B（本脚本的核心）--")
    if img_on is None:
        check("拿到开风的截图", False)
        return
    img_off, lines = shot({"MYVK_FOLIAGE_WIND": "0",
                           "MYVK_FOLIAGE_WIND_TIME": T_A})
    check("拿到关风的截图", img_off is not None)
    if img_off is None:
        return
    check("关风时验证层 0 错误", not val_errors(lines),
          "; ".join(val_errors(lines)[:2]))

    import numpy as np
    d = diff_map(img_on, img_off)
    changed = d > 12
    # 掩码取两轮的**并集**：树在两轮里位置不同，只取一轮会把"另一轮里
    # 树的位置"整片漏掉（与草光照那轮同一个坑）。
    g_on, b_on, r_on = masks(img_on)
    g_off, b_off, r_off = masks(img_off)
    veg = g_on | g_off | b_on | b_off
    rock = r_on | r_off
    other = ~(veg | rock)

    n_veg = int((changed & veg).sum())
    n_rock = int((changed & rock).sum())
    n_other = int((changed & other).sum())
    print("  变化像素  植被=%d  石头=%d  地面/天空=%d" % (n_veg, n_rock, n_other))

    check("树 / 灌木明显在动", n_veg > 400,
          "n=%d（风强度 %s m，树梢位移 0.60×%s）" %
          (n_veg, WIND_STRENGTH, WIND_STRENGTH))
    # 主判据：石头**一个像素都不许变**。
    # 石头没有 alpha 梯度 → 位移恒 0；时钟冻结 + 相机静止 + 关了自动曝光
    # 与 TAA → 两轮之间没有任何其它噪声源。这条成立 = "没处理过的网格
    # 逐像素不变"这条承诺是真的。
    check("石头逐像素不变（无 alpha 梯度 → 位移恒 0）", n_rock == 0,
          "变化 %d 个像素" % n_rock)
    # 影子：地面上的变化只可能来自树影跟着摆（地面自己 alpha 恒 1）。
    check("树影跟着摆（地面有变化）", n_other > 60,
          "n=%d" % n_other)

    os.makedirs(OUT, exist_ok=True)
    img_on.save(os.path.join(OUT, "foliagewind_on.png"))
    img_off.save(os.path.join(OUT, "foliagewind_off.png"))


# ---------------------------------------------------------------- D
def d_group():
    print("\n-- D · 时间推进：钉在两个时刻，树必须不同 --")
    img_a, _ = shot({"MYVK_FOLIAGE_WIND": "1",
                     "MYVK_FOLIAGE_WIND_TIME": T_A,
                     "MYVK_FOLIAGE_WIND_STRENGTH": WIND_STRENGTH})
    img_b, _ = shot({"MYVK_FOLIAGE_WIND": "1",
                     "MYVK_FOLIAGE_WIND_TIME": T_B,
                     "MYVK_FOLIAGE_WIND_STRENGTH": WIND_STRENGTH})
    check("两轮截图都拿到", img_a is not None and img_b is not None)
    if img_a is None or img_b is None:
        return
    import numpy as np
    d = diff_map(img_a, img_b)
    g_a, b_a, r_a = masks(img_a)
    g_b, b_b, r_b = masks(img_b)
    veg = g_a | g_b | b_a | b_b
    rock = r_a | r_b
    n_veg = int(((d > 12) & veg).sum())
    n_rock = int(((d > 12) & rock).sum())
    print("  T=%s vs T=%s  植被变化=%d  石头变化=%d" % (T_A, T_B, n_veg, n_rock))
    check("风随时间变化（不是固定偏移）", n_veg > 200, "n=%d" % n_veg)
    check("石头在两个时刻都不动", n_rock == 0, "变化 %d 个像素" % n_rock)


# ---------------------------------------------------------------- E
def e_group():
    print("\n-- E · 关闭 = 基线（两条路径回到同一张图）--")
    img_off, _ = shot({"MYVK_FOLIAGE_WIND": "0",
                       "MYVK_FOLIAGE_WIND_TIME": T_A})
    img_zero, _ = shot({"MYVK_FOLIAGE_WIND": "1",
                        "MYVK_FOLIAGE_WIND_STRENGTH": "0",
                        "MYVK_FOLIAGE_WIND_TIME": T_A})
    check("两轮截图都拿到", img_off is not None and img_zero is not None)
    if img_off is None or img_zero is None:
        return
    import numpy as np
    d = diff_map(img_off, img_zero)
    n = int((d > 12).sum())
    print("  enabled=0 vs strength=0  变化像素=%d" % n)
    check("关风的两条路径逐像素相同", n == 0, "变化 %d 个像素" % n)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--only", default="ABCDE")
    ap.add_argument("--keep", action="store_true",
                    help="跑完保留探针夹具（调试用）")
    args = ap.parse_args()
    which = args.only.upper()

    try:
        img = None
        if "A" in which:
            a_group()
        if "B" in which:
            img = b_group()
        if "C" in which:
            if img is None:
                write_probe()
                img, _ = shot({"MYVK_FOLIAGE_WIND": "1",
                               "MYVK_FOLIAGE_WIND_TIME": T_A,
                               "MYVK_FOLIAGE_WIND_STRENGTH": WIND_STRENGTH})
            c_group(img)
        if "D" in which:
            write_probe()
            d_group()
        if "E" in which:
            write_probe()
            e_group()
    finally:
        if not args.keep:
            cleanup_probe()

    npass = sum(1 for _, ok, _ in results if ok)
    nfail = len(results) - npass
    print("\nFOLIAGEWIND-TOTAL pass=%d fail=%d" % (npass, nfail))
    print("结果: %s" % ("PASS" if nfail == 0 else "FAIL"))
    return 0 if nfail == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
