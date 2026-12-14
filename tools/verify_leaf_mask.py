#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""叶卡 alpha mask（P2，2026-12-13）端到端验收。

验什么
======
灌木的叶卡、花瓣以前是**实心薄片**：一块菱形 / 梯形，边缘是直的，逆光时
一眼就是"插在球上的纸片"。这一轮给带卡内坐标（uv2 ≥ 1）的顶点加了叶形
裁切（材质 `leafMask`），并且接上了 `ditherAlpha` 已有的抖动路径。

A 契约：uv2 约定（卡内 UV + 1，0 = 不是卡）、着色器侧的关键字与裁切函数、
  材质参数位 / 序列化 / 关键字推导、变体真的编出来了。
B 裁切证据（核心）：同一场景、同一相机、冻结风场，只把材质的 `leafMask`
  从 false 换成 true → 叶卡轮廓处出现变化。
C 哨兵证据：把场景换成**只有球/管子、没有叶卡**的树（uv2 恒 0），同一个
  开关必须**逐像素相同** —— 证明"不是卡的顶点不裁"这条约定成立。
D 关键字路由：开了 leafMask 的材质走的是 LEAF_MASK 变体（bit8），不是
  ALPHA_MASK；且它**跳过深度预通道**（预通道不采样，镂空处深度会被写死）。
  判据看 BUILT 列表里的**关键字名**而不是写死 k 号 —— 材质是双面的，实际
  掩码是 257（bit8 leaf-mask + bit0 double-sided），写死 256 会静默失效。

⚠ 纪律：不改任何既有 verify_*.py 判据。GUI 脚本必须串行跑。

用法：
    python tools/verify_leaf_mask.py
    python tools/verify_leaf_mask.py --only AB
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

SCENES = {
    "off": "scenes/_leafprobe_off.json",
    "on": "scenes/_leafprobe_on.json",
    "ctl_off": "scenes/_leafctl_off.json",
    "ctl_on": "scenes/_leafctl_on.json",
}
MATS = {
    "off": "materials/_leafprobe_off.vmat",
    "on": "materials/_leafprobe_on.vmat",
}
FROZEN = {"MYVK_FOLIAGE_WIND_TIME": "1.0", "MYVK_GRASS_TIME": "1.0"}

results = []


def check(name, ok, detail=""):
    results.append((name, bool(ok), detail))
    print("[%s] %s  %s" % ("PASS" if ok else "FAIL", name, detail))


def abs_path(rel):
    return os.path.join(ASSETS, rel)


def write_material(rel, leaf):
    """写一份 .vmat（与场景里 procedural 块的字段完全相同，见 resolveMaterial）。"""
    m = {
        "type": "material",
        "version": 1,
        "id": rel.replace(".vmat", ""),
        "baseColor": [0.20, 0.42, 0.16, 1.0],
        "metallic": 0.0,
        "roughness": 0.85,
        "emissive": [0.0, 0.0, 0.0],
        # 叶卡是薄片：两面都要看得见。
        "doubleSided": True,
        "alphaMode": "opaque",
        "alphaCutoff": 0.5,
        "normalScale": 1.0,
        "ao": 1.0,
        "shadingModel": "default",
    }
    if leaf:
        m["leafMask"] = True
    p = abs_path(rel)
    os.makedirs(os.path.dirname(p), exist_ok=True)
    with open(p, "w", encoding="utf-8", newline="\n") as f:
        json.dump(m, f, ensure_ascii=False, indent=1)


def write_scene(rel, mat_rel, shapes):
    """探针场景：地面 + 若干内置植被实体（材质走 .vmat）。

    相机是**自己写的弧度**（pitch=0.35）：script_demo 那份写的是度，
    会被单位嗅探读成 -18° → 相机沉到栅格面之下（引擎自己会打
    SCENE-CAMERA-LOW 警告）。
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

    ents = [ground]
    for i, (shape, size, pos) in enumerate(shapes):
        e = json.loads(json.dumps(ground))
        e["name"] = "Leaf%s%d" % (shape.capitalize(), i)
        e["transform"] = {"position": list(pos), "rotation": [0.0, 0.0, 0.0],
                          "scale": [1.0, 1.0, 1.0]}
        e["mesh"] = {"kind": "builtin", "shape": shape, "size": size,
                     "name": "leafprobe_%s" % shape}
        e["castShadow"] = True
        e["material"] = {"kind": "vmat", "path": mat_rel,
                         "name": mat_rel.replace(".vmat", ""),
                         "id": mat_rel.replace(".vmat", "")}
        ents.append(e)

    scene = {
        "version": demo.get("version", 1),
        "generator": "verify_leaf_mask.py",
        # 相机贴近到 3.6 m：叶卡在 7.5 m 外只占几十个像素，A/B 的信号量
        # 太小（实测 changed=272，卡在判据边缘）。
        "camera": {"target": [0.6, 0.0, 0.7], "yaw": 0.4, "pitch": 0.35,
                   "distance": 3.6, "fov": 55.0},
        "light": demo.get("light", {}),
        "physics": demo.get("physics", {}),
        "entities": ents,
    }
    p = abs_path(rel)
    os.makedirs(os.path.dirname(p), exist_ok=True)
    with open(p, "w", encoding="utf-8", newline="\n") as f:
        json.dump(scene, f, ensure_ascii=False, indent=1)


def write_all():
    write_material(MATS["off"], False)
    write_material(MATS["on"], True)
    # 主场景：灌木（有 8 张叶卡）+ 花（花瓣是卡）。
    shapes = [("bush", 2.0, (0.0, 0.0, 0.0)), ("flower", 1.4, (1.9, 0.4, 0.0))]
    write_scene(SCENES["off"], MATS["off"], shapes)
    write_scene(SCENES["on"], MATS["on"], shapes)
    # 对照场景：树（树干是管子、树冠是球，**一张卡都没有** → uv2 恒 0）。
    ctl = [("tree", 3.5, (0.0, 0.0, 0.0))]
    write_scene(SCENES["ctl_off"], MATS["off"], ctl)
    write_scene(SCENES["ctl_on"], MATS["on"], ctl)


def shot(rel, env_extra=None, tag="SCENE-CAMERA"):
    kill_stale_editors()
    env = dict(FROZEN)
    if env_extra:
        env.update(env_extra)
    proc, hwnd, tap = F.run_editor(scene=rel, timeout=75.0, wait_tag=tag,
                                   env_extra=env)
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


def val_errors(lines):
    return [l for l in lines
            if re.search(r"Validation Error|VUID-|validation layer.*error",
                         l, re.I)]


def built_variants(lines):
    """SHADER-VARIANTS-BUILT fwd 那一行（取最后一条）—— 它列的是关键字名
    （`k257[double-sided|leaf-mask]`），比掩码数字可读、也不会因为材质多一个
    特性而失效。"""
    for l in reversed(lines):
        if "SHADER-VARIANTS-BUILT fwd" in l:
            return l.split("SHADER-VARIANTS-BUILT fwd", 1)[1].strip()
    return None


# ---------------------------------------------------------------- A
def a_group():
    print("\n-- A · 契约 --")
    fm = open(os.path.join(ROOT, "engine", "assets", "FoliageMesh.cpp"),
              encoding="utf-8").read()
    vert = open(os.path.join(ROOT, "assets", "shaders", "pbr.vert"),
                encoding="utf-8").read()
    frag = open(os.path.join(ROOT, "assets", "shaders", "pbr.frag"),
                encoding="utf-8").read()
    mh = open(os.path.join(ROOT, "engine", "assets", "Mesh.h"),
              encoding="utf-8").read()
    mat = open(os.path.join(ROOT, "engine", "assets", "Material.h"),
               encoding="utf-8").read()
    kw = open(os.path.join(ROOT, "engine", "render", "ShaderKeywords.cpp"),
              encoding="utf-8").read()
    kwh = open(os.path.join(ROOT, "engine", "render", "ShaderKeywords.h"),
               encoding="utf-8").read()
    cmake = open(os.path.join(ROOT, "CMakeLists.txt"), encoding="utf-8").read()
    rend = open(os.path.join(ROOT, "engine", "render", "Renderer.cpp"),
                encoding="utf-8").read()

    check("卡内 UV 约定 = uv + 1（0 留给'不是卡'）",
          "constexpr float kCardUvBias = 1.0f;" in fm)
    check("灌木叶卡 / 花瓣写了卡内坐标",
          fm.count("/*card=*/true") >= 3, "card=true 出现 %d 次" %
          fm.count("/*card=*/true"))
    check("叶簇球 / 茎 / 树干不写（默认 false）",
          "addBlob(verts, idx" in fm and
          not re.search(r"addBlob\([^;]*card\s*=\s*true", fm))
    check("pbr.vert 读 uv2 并输出 vUv2",
          "layout(location = 6) in vec2 inUv2;" in vert and
          "layout(location = 5) out vec2 vUv2;" in vert and
          "vUv2 = inUv2;" in vert)
    check("属性表喂到 location 6",
          "attributesFor({0, 1, 2, 3, 4, 5, 6, 7, 8, 9})" in mh,
          "少喂一条读到全 0 = 静默不裁切")
    check("pbr.frag 有叶形函数且乘进 rawAlpha",
          "float vennLeafMask(vec2 uv2)" in frag and
          "rawAlpha *= vennLeafMask(vUv2);" in frag)
    check("哨兵判据：uv2 < 0.5 → 不裁",
          "if (uv2.x < 0.5) return 1.0;" in frag)
    check("材质字段 + 覆盖位",
          "bool leafMask = false;" in mat and "kOvLeafMask" in mat)
    check("关键字位 + 推导（取代 ALPHA_MASK）",
          "kKeywordLeafMask = 1u << 8" in kwh and
          "m |= kKeywordLeafMask;" in kw and
          "m &= ~static_cast<uint32_t>(kKeywordAlphaMask);" in kw)
    check("位宽两边一致（9）",
          "kKeywordCount = 9" in kwh and
          len(re.findall(r"^\s+VENN_[A-Z_]+\s+#", cmake, re.M)) == 9,
          "ShaderKeywords.h ↔ CMakeLists SHADER_KEYWORDS")
    check("进 alpha 互斥组（不翻倍组合数）",
          "set(GROUP_alpha none VENN_ALPHA_BLEND VENN_ALPHA_MASK "
          "VENN_LEAF_MASK)" in cmake)
    check("跳过深度预通道",
          "hasKeyword(d.keywords, kKeywordLeafMask)" in rend and
          "hasKeyword(kw, kKeywordLeafMask)" in rend)

    for spv in ("pbr.k256.frag.spv", "pbr.bindless.k256.frag.spv"):
        p = os.path.join(BIN, "shaders", spv)
        check("已编译 " + spv,
              os.path.isfile(p) and os.path.getsize(p) > 64,
              "%d bytes" % (os.path.getsize(p) if os.path.isfile(p) else 0))


# ---------------------------------------------------------------- B
def b_group():
    print("\n-- B · 裁切证据：材质 leafMask 关/开 A/B（本脚本的核心）--")
    write_all()
    img_off, lines_off = shot(SCENES["off"])
    check("拿到关叶卡的截图", img_off is not None)
    img_on, lines_on = shot(SCENES["on"], {"MYVK_SHADER_VARIANTS": "1"})
    check("拿到开叶卡的截图", img_on is not None)
    if img_off is None or img_on is None:
        return
    check("两轮验证层 0 错误",
          not val_errors(lines_off) and not val_errors(lines_on),
          "; ".join((val_errors(lines_off) + val_errors(lines_on))[:2]))

    import numpy as np
    d = viewport_slice(img_on) - viewport_slice(img_off)
    changed = int((np.abs(d).max(axis=2) > 8.0).sum())
    check("开叶卡后轮廓处真的变了", changed > 400,
          "changed=%d" % changed)

    # 判据看 BUILT 列表里的**关键字名**而不是写死的 k 号：材质是双面的，
    # 所以实际掩码是 257（bit8 leaf-mask + bit0 double-sided），写死 256 会
    # 在"材质多一个特性"时静默失效。
    built_on = built_variants(lines_on)
    check("开了 leafMask 建出了 LEAF_MASK 变体",
          built_on is not None and "leaf-mask" in built_on,
          "built=%s" % built_on)
    built_off = built_variants(
        shot(SCENES["off"], {"MYVK_SHADER_VARIANTS": "1"})[1])
    check("没开时不建 LEAF_MASK 变体",
          built_off is not None and "leaf-mask" not in built_off,
          "built=%s" % built_off)


# ---------------------------------------------------------------- C
def c_group():
    print("\n-- C · 哨兵：没有叶卡的网格，同一个开关逐像素不变 --")
    write_all()
    a_img, la = shot(SCENES["ctl_off"])
    b_img, lb = shot(SCENES["ctl_on"])
    check("拿到对照组两张截图", a_img is not None and b_img is not None)
    if a_img is None or b_img is None:
        return
    import numpy as np
    d = viewport_slice(b_img) - viewport_slice(a_img)
    changed = int((np.abs(d).max(axis=2) > 2.0).sum())
    check("树（全是球/管子，uv2 恒 0）零像素差", changed == 0,
          "changed=%d max|Δ|=%.3f" % (changed, float(np.abs(d).max())))
    check("对照组验证层 0 错误",
          not val_errors(la) and not val_errors(lb),
          "; ".join((val_errors(la) + val_errors(lb))[:2]))


# ---------------------------------------------------------------- D
def d_group():
    print("\n-- D · 抖动：leafMask + ditherAlpha 一起走（不报错）--")
    write_all()
    # 把开了叶卡的材质再叠上抖动（写一份临时 .vmat）。
    rel = "materials/_leafprobe_dither.vmat"
    m = json.load(open(abs_path(MATS["on"]), encoding="utf-8"))
    m["id"] = rel.replace(".vmat", "")
    m["ditherAlpha"] = True
    p = abs_path(rel)
    with open(p, "w", encoding="utf-8", newline="\n") as f:
        json.dump(m, f, ensure_ascii=False, indent=1)
    shapes = [("bush", 2.0, (0.0, 0.0, 0.0)), ("flower", 1.4, (1.9, 0.4, 0.0))]
    rel_scene = "scenes/_leafprobe_dither.json"
    write_scene(rel_scene, rel, shapes)

    img, lines = shot(rel_scene, {"MYVK_SHADER_VARIANTS": "1"})
    check("拿到截图", img is not None)
    check("抖动 + 叶卡 验证层 0 错误", not val_errors(lines),
          "; ".join(val_errors(lines)[:2]))
    built = built_variants(lines)
    check("仍然走 LEAF_MASK 变体（抖动只是 push.skin.w 的符号）",
          built is not None and "leaf-mask" in built, "built=%s" % built)
    for r in (rel, rel_scene):
        if os.path.isfile(abs_path(r)):
            os.remove(abs_path(r))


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

    for rel in list(SCENES.values()) + list(MATS.values()):
        p = abs_path(rel)
        if os.path.isfile(p):
            os.remove(p)

    bad = [n for n, ok, _ in results if not ok]
    print("\nLEAF-MASK-VERIFY 结果 pass=%d fail=%d" %
          (len(results) - len(bad), len(bad)))
    for n in bad:
        print("  FAIL %s" % n)
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
