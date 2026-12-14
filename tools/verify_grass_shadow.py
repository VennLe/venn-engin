#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""草进阴影通道（P2，2026-12-13）端到端验收。

验什么
======
草以前只在前向 Pass 里画：草叶在地面上的影子**根本不存在**（地面不吃草的
遮挡）。低角度阳光下"草地没有影子"是最容易露馅的一处。这一轮给草加了一条
depth-only 阴影管线，在每级级联的 render pass 内追加录制。

A 契约：草叶的世界坐标变换（几何 + 风场）走**共享头文件**
  venn_grass_blade.glsl，前向与阴影各写一遍的话影子与草叶会按两套公式摆
  （自阴影条纹刷满草地，且**不报错**）。
B 默认关：不开这个特性时阴影通道与老行为逐字节一致（连 GRASS-SHADOW 日志
  都不打），验证层 0 错误。
C 投影证据（核心）：同一场景、同一相机、**冻结两个风场时钟**，只切
  `MYVK_GRASS_SHADOW`：地面上出现草影 → 变暗的像素数远大于变亮的。
D 对照组：把草从场景里拿掉再切同一个开关，两轮必须**逐像素相同** ——
  证明 C 组的变化确实来自草，而不是开关本身动了别的什么。
E 同一时钟：阴影通道与前向通道用的是同一个风相位（差一帧的话，快速摆动
  时能看出影子滞后）。不冻结时钟跑一轮，比两条日志里的 time。

⚠ 纪律：不改任何既有 verify_*.py 判据。GUI 脚本必须串行跑
  （kill_stale_editors 会无差别杀掉其它实例）。

用法：
    python tools/verify_grass_shadow.py
    python tools/verify_grass_shadow.py --only AB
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
PROBE_REL = "scenes/_grassshadow_probe.json"
PROBE = os.path.join(ASSETS, PROBE_REL)
PROBE_NOGRASS_REL = "scenes/_grassshadow_nograss.json"
PROBE_NOGRASS = os.path.join(ASSETS, PROBE_NOGRASS_REL)

results = []


def check(name, ok, detail=""):
    results.append((name, bool(ok), detail))
    print("[%s] %s  %s" % ("PASS" if ok else "FAIL", name, detail))


# 与 verify_grass_gpu / verify_grass_lighting 同一份 16 字段契约，但
# **叶片粗细与高度是刻意放大过的**（rootDiameter 6 mm → 6 cm、length 0.35
# → 0.9 m）。
#
# 为什么：级联阴影图的纹素在 2 cm 量级（2048² 铺在十几米的级联上），而真实
# 草叶只有 6 mm 宽 —— 亚纹素宽度的三角形在阴影图里**基本落不上**（实测：
# 6 mm 的草叶从 18 m 外看，两轮截图逐像素相同，Δ 恒为 0）。
# 这不是 bug，是阴影分辨率的物理下限；本脚本要验的是"草影这条链路通不通"，
# 所以把草放大到能穿过纹素网格。真实场景里草影的收益取决于草的密度与太阳
# 高度角 —— 这条已写进 docs/foliage_p2_2026-12-13.md 的"还没做的"。
# `brownian = 0`：A/B 两轮之间草不能自己动。
GRASS = {
    "enabled": True, "advanced": True,
    "count": 4000, "displayCount": 4000,
    "length": 0.90, "roughness": 0.90,
    "rootDiameter": 0.06, "tipDiameter": 0.02,
    "brownian": 0.0, "damping": 0.62,
    "childType": 1, "childBridge": 0.55,
    "jitterLength": 0.38, "jitterYaw": 0.55, "jitterLean": 0.28,
    "displayNear": 30.0, "displayFar": 120.0,
    "seed": 1180199274,
}

# 冻结两个风场时钟：草通道一个（GrassGpuPass::m_time）、植被一个
# （FrameUBO.foliageWindDir.w）。只冻一个的话另一个还在动，两轮截图之间
# 仍然有噪声源，"逐像素相同"这类判据立不住。
FROZEN = {"MYVK_GRASS_TIME": "2.5", "MYVK_FOLIAGE_WIND_TIME": "2.5"}


def write_probe(with_grass=True):
    """探针场景：一块 15 m 草地 + **低角度**太阳 + **俯视**相机。

    ⚠ 相机是**自己写**的，不是沿用 script_demo 的那份：demo 的
    `pitch: -18.0`（度）会把相机放到栅格面**之下**（实测
    `SCENE-CAMERA eye=(17.12,0.00,-4.56)`，引擎自己也打了一条
    SCENE-CAMERA-LOW 警告）。从地面下面仰视时，地面是背面剔除掉的、
    草叶是从底下看的 —— 地面上的影子根本不在画面里，A/B 恒为 0。
    这里写弧度（pitch=0.5 在合法区间内，不会触发"按度读入"的嗅探）。

    太阳压低（|z| 小）同样是刻意的：影子长度 = 草高 / tan(仰角)，
    正午那种高仰角下影子只有几厘米。
    """
    with open(SRC_SCENE, "r", encoding="utf-8") as f:
        demo = json.load(f)
    ground = None
    for e in demo.get("entities", []):
        if e.get("name") == "Ground":
            ground = json.loads(json.dumps(e))
            break
    if ground is None:
        raise RuntimeError("script_demo.json 里没有 Ground 实体")
    ground["transform"]["scale"] = [0.25, 0.25, 0.25]
    if with_grass:
        ground["hairFur"] = json.loads(json.dumps(GRASS))
    else:
        ground.pop("hairFur", None)

    light = json.loads(json.dumps(demo.get("light", {})))
    # 传播方向（光 → 场景）。|z| 从 0.62 压到 0.22：仰角约 13°，
    # 0.9 m 的草拖出 4 m 左右的影子。
    light["direction"] = [0.55, 0.78, -0.22]
    light["castsShadow"] = True

    scene = {
        "version": demo.get("version", 1),
        "generator": "verify_grass_shadow.py",
        # 俯视 29°、距离 7 m —— 草影在画面里占满一片。
        "camera": {"target": [0.0, 0.0, 0.3], "yaw": 0.5, "pitch": 0.5,
                   "distance": 7.0, "fov": 55.0},
        "light": light,
        "physics": demo.get("physics", {}),
        "entities": [ground],
    }
    path = PROBE if with_grass else PROBE_NOGRASS
    rel = PROBE_REL if with_grass else PROBE_NOGRASS_REL
    for p in (path, os.path.join(BIN, "assets", rel)):
        os.makedirs(os.path.dirname(p), exist_ok=True)
        with open(p, "w", encoding="utf-8", newline="\n") as f:
            json.dump(scene, f, ensure_ascii=False, indent=1)


def shot(env_extra=None, tag="GRASS-GPU", scene=PROBE_REL):
    kill_stale_editors()
    proc, hwnd, tap = F.run_editor(scene=scene, timeout=75.0,
                                   wait_tag=tag, env_extra=env_extra)
    try:
        if not hwnd:
            return None, F.snap(tap)
        time.sleep(1.2)
        img = capture_stable(hwnd, tries=10, delay=0.4)
        return img, F.snap(tap)
    finally:
        F.close(proc)


def viewport_slice(img):
    import numpy as np
    a = np.asarray(img.convert("RGB"), dtype=np.float32)
    h, w = a.shape[:2]
    return a[int(h * 0.14):int(h * 0.88), int(w * 0.20):int(w * 0.78)]


def luma_of(img):
    a = viewport_slice(img)
    return a[..., 0] * 0.2126 + a[..., 1] * 0.7152 + a[..., 2] * 0.0722


def val_errors(lines):
    """验证层**错误**行（不能只匹配 "validation" —— 启动日志里就有它）。"""
    return [l for l in lines
            if re.search(r"Validation Error|VUID-|validation layer.*error",
                         l, re.I)]


SHADOW_RE = re.compile(
    r"GRASS-SHADOW cascade=(\d+) fields=(\d+) skipped=(\d+) drawn=(\d+) "
    r"drawCalls=(\d+) tris=(\d+) time=([\d.]+)")
GPU_RE = re.compile(
    r"GRASS-GPU fields=(\d+) drawn=(\d+) drawCalls=(\d+) time=([\d.]+) "
    r"tris=(\d+)")


# ---------------------------------------------------------------- A
def a_group():
    print("\n-- A · 契约（共享头文件，不是复制）--")
    sh = os.path.join(ROOT, "assets", "shaders")
    blade = open(os.path.join(sh, "venn_grass_blade.glsl"), encoding="utf-8").read()
    vert = open(os.path.join(sh, "grass.vert"), encoding="utf-8").read()
    svert = open(os.path.join(sh, "grass.shadow.vert"), encoding="utf-8").read()

    check("共享头文件存在", "vec3 vennGrassBladeWorld" in blade)
    check("grass.vert 用共享头文件",
          '#include "venn_grass_blade.glsl"' in vert and
          "vennGrassBladeWorld(" in vert)
    check("grass.shadow.vert 用共享头文件",
          '#include "venn_grass_blade.glsl"' in svert and
          "vennGrassBladeWorld(" in svert)
    # 判据：风场数学只出现在**头文件**里。哪一天有人图省事在某个 .vert 里
    # 又抄一遍 sin(...* 2.3 + spatial)，这条立刻红。
    wind_line = "sin(rotPhase.z + t * 2.3 + spatial)"
    check("风场数学只存在于共享头文件里",
          wind_line in blade and wind_line not in vert and
          wind_line not in svert,
          "抄一份 = 影子与草叶按两套公式摆，且不报错")
    check("grass.shadow.vert 走 lightSpace（不是 view/proj）",
          "ubo.lightSpace[cascade]" in svert and "ubo.proj" not in svert)
    check("grass.shadow.vert 不声明被管线多喂的属性",
          not re.search(r"^\s*layout\(location\s*=\s*4\)\s*in\s", svert,
                        re.M),
          "多喂一条没被消费的顶点属性会刷校验层")

    gpass = open(os.path.join(ROOT, "engine", "render", "GrassGpuPass.cpp"),
                 encoding="utf-8").read()
    # 判据：阴影那条管线的描述里**没有** `d.sharedLayout =`（注释里提到
    # sharedLayout 不算 —— 那是在解释为什么不能借）。
    shadow_fn = gpass.split("bool GrassGpuPass::createShadowPipeline()")[1]
    shadow_fn = shadow_fn.split("bool GrassGpuPass::ensureInstanceBuffers")[0]
    check("阴影管线用**自己的** layout（不借前向那份）",
          "d.setLayouts = {m_info.frameSetLayout}" in shadow_fn and
          not re.search(r"d\.sharedLayout\s*=", shadow_fn),
          "借前向 layout → 绑 set 0 与绘制不是同一个 layout")
    check("阴影与前向共用同一个风相位（推进不在 record 里）",
          "void GrassGpuPass::advanceTime" in gpass and
          "m_time += dt;" not in gpass.split("void GrassGpuPass::record(")[1][:400])

    rh = open(os.path.join(ROOT, "engine", "render", "Renderer.h"),
              encoding="utf-8").read()
    check("默认关（老场景零变化）",
          "bool m_grassCastShadow = false;" in rh)

    for spv in ("grass.shadow.vert.spv", "grass.vert.spv"):
        p = os.path.join(BIN, "shaders", spv)
        check("已编译 " + spv,
              os.path.isfile(p) and os.path.getsize(p) > 64,
              "%d bytes" % (os.path.getsize(p) if os.path.isfile(p) else 0))


# ---------------------------------------------------------------- B
def b_group():
    print("\n-- B · 默认关：阴影通道与老行为一致 --")
    write_probe(True)
    img, lines = shot({"MYVK_SHADOW": "1"}, tag="GRASS-GPU")
    check("编辑器起来了", img is not None)
    check("草真的画了", any("GRASS-GPU" in l for l in lines))
    check("默认关时不录任何阴影命令", not any("GRASS-SHADOW" in l for l in lines),
          "一条日志都没有 = 一条命令都没录")
    check("验证层 0 错误", not val_errors(lines),
          "; ".join(val_errors(lines)[:2]))
    return img


# ---------------------------------------------------------------- C
def c_group():
    print("\n-- C · 投影证据：草影开/关 A/B（本脚本的核心）--")
    # ⚠ 每组自己写夹具：`--only C` 时上一组结尾已经把探针删掉了，
    #   不重写的话跑的是**默认场景**（没有草 → 一条 GRASS-SHADOW 都没有，
    #   两轮截图还互相不同，判据全废）。
    write_probe(True)
    env_off = dict(FROZEN)
    env_off.update({"MYVK_SHADOW": "1", "MYVK_GRASS_SHADOW": "0"})
    env_on = dict(FROZEN)
    env_on.update({"MYVK_SHADOW": "1", "MYVK_GRASS_SHADOW": "1"})

    img_off, lines_off = shot(env_off, tag="GRASS-GPU")
    check("拿到关草影的截图", img_off is not None)
    img_on, lines_on = shot(env_on, tag="GRASS-SHADOW")
    check("拿到开草影的截图", img_on is not None)
    if img_off is None or img_on is None:
        return

    check("开草影时验证层 0 错误", not val_errors(lines_on),
          "; ".join(val_errors(lines_on)[:2]))

    sh = [m for l in lines_on for m in [SHADOW_RE.search(l)] if m]
    check("GRASS-SHADOW 遥测存在", bool(sh), "%d 行" % len(sh))
    if sh:
        drawn = sum(int(m.group(4)) for m in sh)
        calls = sum(int(m.group(5)) for m in sh)
        tris = sum(int(m.group(6)) for m in sh)
        check("确实提交了草的阴影绘制", drawn > 0 and calls > 0,
              "drawn=%d calls=%d tris=%d" % (drawn, calls, tris))
        # 级联之间互相独立：近级画到的实例数不该多于远级（草地整体在近级内）。
        check("各级都录到了（cascade 0..n-1）",
              sorted({int(m.group(1)) for m in sh}) ==
              list(range(len({int(m.group(1)) for m in sh}))),
              "cascades=%s" % sorted({int(m.group(1)) for m in sh}))

    import numpy as np
    a_off = luma_of(img_off)
    a_on = luma_of(img_on)
    d = a_on - a_off
    darker = int((d < -6.0).sum())
    brighter = int((d > 6.0).sum())
    total = int(d.size)
    check("开草影后有像素明显变暗", darker > 5000,
          "darker=%d brighter=%d (total=%d)" % (darker, brighter, total))
    # 打开投影只能**拿走**光。变亮的像素只可能来自噪声（自动曝光 / TAA /
    # 风），所以这条同时也是"两轮之间没有全局漂移"的判据。
    check("几乎没有像素变亮（没有全局曝光漂移）",
          brighter <= max(20, darker // 50),
          "brighter=%d darker=%d" % (brighter, darker))
    check("变暗的量足够大（不是噪声）",
          float(-d[d < -6.0].mean()) > 10.0 if darker else False,
          "mean drop=%.2f" % (float(-d[d < -6.0].mean()) if darker else 0.0))


# ---------------------------------------------------------------- D
def d_group():
    print("\n-- D · 对照组：场景里没有草时，同一个开关零像素差 --")
    write_probe(False)
    env_off = dict(FROZEN)
    env_off.update({"MYVK_SHADOW": "1", "MYVK_GRASS_SHADOW": "0"})
    env_on = dict(FROZEN)
    env_on.update({"MYVK_SHADOW": "1", "MYVK_GRASS_SHADOW": "1"})

    a_img, _ = shot(env_off, tag="SCENE-CAMERA", scene=PROBE_NOGRASS_REL)
    b_img, lines = shot(env_on, tag="SCENE-CAMERA", scene=PROBE_NOGRASS_REL)
    check("拿到对照组两张截图", a_img is not None and b_img is not None)
    if a_img is None or b_img is None:
        return
    import numpy as np
    d = luma_of(b_img) - luma_of(a_img)
    changed = int((np.abs(d) > 2.0).sum())
    check("没有草时开关零像素差", changed == 0,
          "changed=%d max|Δ|=%.3f" % (changed, float(np.abs(d).max())))
    check("没有草时不录阴影命令",
          not any("GRASS-SHADOW" in l for l in lines))
    check("对照组验证层 0 错误", not val_errors(lines),
          "; ".join(val_errors(lines)[:2]))


# ---------------------------------------------------------------- E
def e_group():
    print("\n-- E · 同一时钟：阴影与前向用同一个风相位 --")
    write_probe(True)
    write_probe(True)
    # ⚠ 刻意**不冻结**：冻结时两个 time 恒等，这条判据就成了恒真。
    env = {"MYVK_SHADOW": "1", "MYVK_GRASS_SHADOW": "1"}
    img, lines = shot(env, tag="GRASS-SHADOW")
    check("拿到截图", img is not None)
    sh = [m for l in lines for m in [SHADOW_RE.search(l)] if m]
    gp = [m for l in lines for m in [GPU_RE.search(l)] if m]
    check("两条遥测都有", bool(sh) and bool(gp),
          "shadow=%d gpu=%d" % (len(sh), len(gp)))
    if not sh or not gp:
        return
    t_sh = float(sh[-1].group(7))
    t_gp = float(gp[-1].group(4))
    check("时钟在走（没被冻住）", t_sh > 0.5, "t=%.3f" % t_sh)
    # 同帧内阴影录在前向之前，两者必须是同一个 m_time。
    check("阴影与前向同一帧同一相位", abs(t_sh - t_gp) < 1e-3,
          "shadow=%.3f gpu=%.3f" % (t_sh, t_gp))
    check("验证层 0 错误", not val_errors(lines),
          "; ".join(val_errors(lines)[:2]))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--only", default="")
    args = ap.parse_args()
    only = args.only.upper()

    if not only or "A" in only:
        a_group()
    if not only or "B" in only:
        b_group()
    if not only or "C" in only:
        c_group()
    if not only or "D" in only:
        d_group()
    if not only or "E" in only:
        e_group()

    for p in (PROBE, PROBE_NOGRASS,
              os.path.join(BIN, "assets", PROBE_REL),
              os.path.join(BIN, "assets", PROBE_NOGRASS_REL)):
        if os.path.isfile(p):
            os.remove(p)

    bad = [n for n, ok, _ in results if not ok]
    print("\nGRASS-SHADOW-VERIFY 结果 pass=%d fail=%d" %
          (len(results) - len(bad), len(bad)))
    for n in bad:
        print("  FAIL %s" % n)
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
