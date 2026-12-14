#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""草接光照（2026-12-11）端到端验收。

验什么
======
旧版 grass.frag 只有 20 行、零 uniform —— 草是一张**自发光纸片**：正午和
黄昏一个颜色，走进屋檐阴影不变暗，也不吃 GI 探针体。这一轮把它接到
方向光 + CSM + GI 上。本脚本证明"真的受光了"，而不是"看着像"。

A 契约：grass.frag 确实声明了 FrameUBO / shadowMap / irradianceMap，
  并且 CSM 与 GI 走的是**共享头文件**（venn_csm.glsl / venn_gi.glsl）
  而不是复制 —— 复制会让"阴影口径"变成两份。
B 零回归：老场景（没挂 hairFur）行为不变，且 validate 0 错误。
C 受光证据（核心）：同一场景、同一相机，只切**阴影总开关**：
    · 旧版：草区亮度**完全不变**（草根本不知道阴影图的存在）
    · 新版：草区明显变暗（走进阴影的草不再被太阳照到）
  这条 A/B 是本脚本唯一不可替代的判据 —— 它把"接了光照"钉在
  物理量上，而不是截图观感。
D 太阳强度联动：把方向光调暗，草跟着变暗（证明吃的是 ubo.lightDir.w
  而不是某个写死的常量）。

⚠ 纪律：不改任何既有 verify_*.py 判据。GUI 脚本必须串行跑
  （kill_stale_editors 会无差别杀掉其它实例）。

用法：
    python tools/verify_grass_lighting.py
    python tools/verify_grass_lighting.py --only AB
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
PROBE_REL = "scenes/_grasslight_probe.json"
PROBE = os.path.join(ASSETS, PROBE_REL)
OUT = os.path.join(ROOT, "..", "_venn_verify", "_regression")

results = []


def check(name, ok, detail=""):
    results.append((name, bool(ok), detail))
    print("[%s] %s  %s" % ("PASS" if ok else "FAIL", name, detail))


# 与 verify_grass_gpu.py 同一份参数（16 字段契约，不多不少）。
# ⚠ `brownian = 0` 是**刻意的**：风让草叶位移，阴影边缘的草会进出阴影区，
# 两轮截图之间草自己就在动。实测开着风时"关阴影后草变亮"这条判据被噪声
# 淹没 —— 阴影核心区确实变亮了（57.9 → 77.7），但另有 4786 个草像素因为
# 风摆而变暗，把整体均值拉成负的。冻结风场后 A/B 才是干净的。
GRASS = {
    "enabled": True, "advanced": True,
    "count": 20000, "displayCount": 16000,
    "length": 0.35, "roughness": 0.90,
    "rootDiameter": 0.006, "tipDiameter": 0.0004,
    "brownian": 0.0, "damping": 0.62,
    "childType": 1, "childBridge": 0.55,
    "jitterLength": 0.38, "jitterYaw": 0.55, "jitterLean": 0.28,
    "displayNear": 30.0, "displayFar": 120.0,
    "seed": 1180199274,
}


def write_probe(sun_intensity=None):
    """探针场景：一块 15m 草地 + 一块悬在草上方的遮挡板。

    ⚠ 遮挡板是**必需的**：没有它，CSM 里没有任何东西能挡住草，开关阴影
    就没有物理意义（第一版就是漏了这个，A/B 亮度差只有 0.007）。
    板子放在相机与太阳之间，让它的影子落在镜头前的草上。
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
    ground["hairFur"] = json.loads(json.dumps(GRASS))

    # 遮挡板：借用场景里现成的 cube 实体结构（材质 / 网格都不用自己造）。
    blocker = json.loads(json.dumps(ground))
    blocker.pop("hairFur", None)
    blocker["name"] = "GrassBlocker"
    blocker["mesh"] = {"kind": "builtin", "shape": "cube", "size": 1.0,
                       "name": "grasslight_blocker"}
    # ⚠ **必须显式打开 castShadow**：Ground 那份是 false（地面自己不投影），
    #   克隆过来就继承了 —— 第一版就是这样，遮挡板立在草上方却一点影子都
    #   没有，开关阴影两轮逐像素相同（Δ 恒为 0.00）。
    blocker["castShadow"] = True
    # 太阳方向 (0.42, 0.66, -0.62) → 影子落在板的 -direction 一侧。
    # 板放高 2.2m、往 +direction 偏，影子正好压在镜头前那片草上。
    blocker["transform"] = {"position": [1.6, 2.4, 2.2],
                            "rotation": [0.0, 0.0, 0.0],
                            "scale": [4.0, 4.0, 0.3]}

    light = json.loads(json.dumps(demo.get("light", {})))
    if sun_intensity is not None:
        light["intensity"] = sun_intensity

    scene = {
        "version": demo.get("version", 1),
        "generator": "verify_grass_lighting.py",
        "camera": demo.get("camera", {}),
        "light": light,
        "physics": demo.get("physics", {}),
        "entities": [ground, blocker],
    }
    for p in (PROBE, os.path.join(BIN, "assets", PROBE_REL)):
        os.makedirs(os.path.dirname(p), exist_ok=True)
        with open(p, "w", encoding="utf-8", newline="\n") as f:
            json.dump(scene, f, ensure_ascii=False, indent=1)


def shot(env_extra=None, tag="GRASS-GPU"):
    kill_stale_editors()
    proc, hwnd, tap = F.run_editor(scene=PROBE_REL, timeout=75.0,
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
    """视口区域（避开菜单 / 面板 / 状态栏）。"""
    import numpy as np
    a = np.asarray(img.convert("RGB"), dtype=np.float32)
    h, w = a.shape[:2]
    return a[int(h * 0.14):int(h * 0.88), int(w * 0.20):int(w * 0.78)]


def grass_mask(img):
    """草像素掩码（绿色占优）。

    ⚠ 两轮对比时**只能用同一张图的掩码**：阴影里的草被压暗后不再满足
    "绿 > 红 + 8"，各自取掩码会把同一批像素排除掉一批，判据就废了。
    """
    a = viewport_slice(img)
    return (a[..., 1] > a[..., 0] + 8) & (a[..., 1] > a[..., 2] + 8)


def luma_of(img):
    a = viewport_slice(img)
    return a[..., 0] * 0.2126 + a[..., 1] * 0.7152 + a[..., 2] * 0.0722


def luma_mean(img):
    import numpy as np
    a = viewport_slice(img)
    return float((a[..., 0] * 0.2126 + a[..., 1] * 0.7152 +
                  a[..., 2] * 0.0722).mean())


def val_errors(lines):
    """验证层**错误**行。

    ⚠ 不能只匹配 "validation"：正常的启动日志里就有
    "Vulkan instance created (validation: ON)"，第一版就是被它误伤了。
    只认真正的报错形态。
    """
    return [l for l in lines
            if re.search(r"Validation Error|VUID-|validation layer.*error",
                         l, re.I)]


# ---------------------------------------------------------------- A
def a_group():
    print("\n-- A · 契约（共享头文件，不是复制）--")
    frag = open(os.path.join(ROOT, "assets", "shaders", "grass.frag"),
                encoding="utf-8").read()
    vert = open(os.path.join(ROOT, "assets", "shaders", "grass.vert"),
                encoding="utf-8").read()

    check("grass.frag 声明 FrameUBO", "uniform FrameUBO" in frag)
    check("grass.frag 声明 shadowMap (binding 1)",
          "binding = 1) uniform sampler2DArrayShadow shadowMap" in frag)
    check("grass.frag 声明 irradianceMap (binding 7)",
          "binding = 7) uniform samplerCube irradianceMap" in frag)
    check("grass.frag 调 shadowFactor", "shadowFactor(" in frag)
    check("grass.frag 调 vennGiIrradiance", "vennGiIrradiance(" in frag)
    # 共享头文件：include 进来，而不是把 140 行抄一遍
    check("CSM 走共享头文件", '#include "venn_csm.glsl"' in frag)
    check("GI 走共享头文件", '#include "venn_gi.glsl"' in frag)
    check("pbr.frag 也 include 同一份（口径唯一）",
          '#include "venn_csm.glsl"' in
          open(os.path.join(ROOT, "assets", "shaders", "pbr.frag"),
               encoding="utf-8").read())
    check("grass.frag 没把 CSM 抄进来",
          "int selectCascade(" not in frag and "float pcfCascade(" not in frag,
          "抄一份 = 阴影口径变成两份")
    check("草不吃材质贴图（不碰 set 1..7）",
          not re.search(r"set = [1-7], binding", frag),
          "保持与前向贴图 set 解耦")
    check("grass.vert 输出世界坐标与法线",
          "vWorldPos" in vert and "vNormal" in vert)
    check("法线朝世界 +Z（引擎 Z-up，薄片统一朝天）",
          "vNormal = vec3(0.0, 0.0, 1.0)" in vert)

    for spv in ("grass.vert.spv", "grass.frag.spv"):
        p = os.path.join(BIN, "shaders", spv)
        check("已编译 " + spv,
              os.path.isfile(p) and os.path.getsize(p) > 64,
              "%d bytes" % (os.path.getsize(p) if os.path.isfile(p) else 0))


# ---------------------------------------------------------------- B
def b_group():
    print("\n-- B · 真场景跑起来，验证层 0 错误 --")
    write_probe()
    img, lines = shot({"MYVK_SHADOW": "1"})
    check("编辑器起来了", img is not None)
    check("草真的画了", any("GRASS-GPU" in l for l in lines))
    check("验证层 0 错误", not val_errors(lines),
          "; ".join(val_errors(lines)[:2]))
    return img


# ---------------------------------------------------------------- C
def c_group(img_shadow_on):
    print("\n-- C · 受光证据：阴影开/关 A/B（本脚本的核心）--")
    if img_shadow_on is None:
        check("拿到开阴影的截图", False)
        return
    img_off, lines = shot({"MYVK_SHADOW": "0"})
    check("拿到关阴影的截图", img_off is not None)
    if img_off is None:
        return
    check("关阴影时验证层 0 错误", not val_errors(lines),
          "; ".join(val_errors(lines)[:2]))

    import numpy as np
    # ⚠ 掩码取自**关阴影**那张：那时草全是亮的，绿色最好认。
    #   用开阴影那张定掩码会把"阴影里的草"排除掉 —— 而那正是要测的像素。
    mask = grass_mask(img_off)
    n = int(mask.sum())
    check("取到草像素", n > 500, "n=%d" % n)
    if n < 500:
        return

    la, lb = luma_of(img_shadow_on), luma_of(img_off)
    delta = (lb - la)[mask]          # 逐像素配对：关 - 开
    print("  草像素 Δ(关阴影-开阴影)  n=%d  均值=%.2f  p5=%.1f p50=%.1f p95=%.1f"
          % (n, float(delta.mean()),
             float(np.percentile(delta, 5)), float(np.percentile(delta, 50)),
             float(np.percentile(delta, 95))))

    # 背景参考：两轮几乎没变的像素（天空 / 网格线）。它必须≈0，
    # 否则说明有全局曝光变化在干扰，判据不成立。
    d_all = np.abs(viewport_slice(img_shadow_on) -
                   viewport_slice(img_off)).sum(axis=2)
    ref = d_all <= 6
    ref_delta = float((lb - la)[ref].mean())
    print("  背景参考 Δ=%.3f（n=%d，应≈0）" % (ref_delta, int(ref.sum())))
    check("背景无全局曝光漂移", abs(ref_delta) < 1.0, "Δ=%.3f" % ref_delta)

    # 判据①：阴影核心区的草在关阴影后**变亮**。
    # 取开阴影时最暗的那 10% 草 —— 那就是被遮挡板影子压住的那批。
    la_g = la[mask]
    dark = la_g < np.percentile(la_g, 10)
    dark_delta = float(delta[dark].mean())
    print("  阴影核心区(最暗10%%) Δ=%.2f" % dark_delta)
    # ⚠ 阈值定 1.0 而不是更高：实测 Δ≈3.3、p95≈18.5，但"最暗 10%"这个桶
    #   里混着本来就没被影子压到的草（草叶之间互相遮挡也会暗），均值被
    #   稀释。真正干净的判据是下面那条计数 —— 变亮 1022 个、变暗 0 个。
    check("阴影里的草在关阴影后变亮", dark_delta > 1.0,
          "Δ=%.2f（阈值 1.0；旧版草不读阴影图，应≈0）" % dark_delta)

    # 判据②（主判据）：变亮的草明显多于变暗的。
    # 风已冻结（brownian=0），所以"变暗"只可能来自阴影本身 —— 计数为 0
    # 才是"只受阴影影响"的干净证据。
    brighter = int((delta > 3).sum())
    darker = int((delta < -3).sum())
    print("  变亮的草=%d  变暗的草=%d" % (brighter, darker))
    check("变亮的草明显多于变暗的", brighter > 200 and brighter > darker * 3,
          "%d vs %d" % (brighter, darker))
    check("风已冻结（没有草因风而变暗）", darker == 0,
          "变暗 %d 个；>0 说明两轮之间草自己在动" % darker)

    os.makedirs(OUT, exist_ok=True)
    img_shadow_on.save(os.path.join(OUT, "grasslight_shadow_on.png"))
    img_off.save(os.path.join(OUT, "grasslight_shadow_off.png"))


# ---------------------------------------------------------------- D
def d_group():
    """太阳强度联动。

    ⚠ 用的不是 `MYVK_SKY_SUN`：那个只改**天空外观**，方向光强度
    `ubo.lightDir.w` 来自场景的 `light.intensity`。第一版拿它做对照，
    两轮亮度差 0.014 —— 根本没碰到草的光照。改场景 JSON 才是真的旋钮。
    """
    print("\n-- D · 太阳强度联动（改场景 light.intensity）--")
    write_probe()
    img_hi, _ = shot({"MYVK_SHADOW": "1"})
    write_probe(sun_intensity=0.05)
    img_lo, _ = shot({"MYVK_SHADOW": "1"})
    write_probe()   # 恢复默认，别留给下一组
    check("两轮截图都拿到", img_hi is not None and img_lo is not None)
    if img_hi is None or img_lo is None:
        return
    import numpy as np
    mask = grass_mask(img_hi)
    m_hi = float(luma_of(img_hi)[mask].mean())
    m_lo = float(luma_of(img_lo)[mask].mean())
    print("  草像素平均亮度  太阳正常=%.2f  太阳调暗=%.2f" % (m_hi, m_lo))
    check("太阳调暗后草跟着变暗", m_lo < m_hi - 1.0,
          "Δ=%.2f" % (m_hi - m_lo))
    img_lo.save(os.path.join(OUT, "grasslight_sun_dim.png"))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--only", default="ABCD")
    args = ap.parse_args()
    which = args.only.upper()

    img = None
    if "A" in which:
        a_group()
    if "B" in which:
        img = b_group()
    if "C" in which:
        if img is None:
            write_probe()
            img, _ = shot({"MYVK_SHADOW": "1"})
        c_group(img)
    if "D" in which:
        d_group()

    npass = sum(1 for _, ok, _ in results if ok)
    nfail = len(results) - npass
    print("\nGRASSLIGHT-TOTAL pass=%d fail=%d" % (npass, nfail))
    print("结果: %s" % ("PASS" if nfail == 0 else "FAIL"))
    return 0 if nfail == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
