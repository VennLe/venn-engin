#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""#W-FLOOD 全域水位 + 深度差裁剪 端到端验收（A~D）。

验什么
======
A 数据层自检：`--selftest=p2` 给出 FLOOD-SUMMARY / WATER-TOTAL，P2 仍是
  9 模块、仍是 10 行 `-TOTAL`；`--selftest=all` 仍是 20 套件。
B 静态契约：CPU `WaterFlood.h` 与 GLSL `water_common.glsl` 的常量逐项
  一致；vert 全域模式跳过 footprint 解析估算；frag 有 discard / WaterMask
  且 alpha 真的接出去；UBO 仍 144 B；四个存档字段双向兼容；面板有控件。
C 真场景真日志：`WATER-MESH shape=flood ... flood=1 coverage=... level=...`，
  零 Vulkan validation error；关掉模式回到 shape=circle；两块水体不同
  水位 = 多水位可用。
D 像素证据（本特性的核心）：
  · 切模式 / 抬水位都会明显改变画面；
  · **把水位压到地形以下 → 画面与"根本没放水体"几乎一致**。
    这一条直接证明：水不是画出来的形状，而是"地形低于绝对水位才有水"。

⚠ 纪律：不动任何既有 verify_*.py 判据、不动 196 例 DEFAULT、不跑全量 --all。
  本脚本是新增专项，只在 run_regression.py 的 TRIGGERS 登记影响面。
⚠ GUI 验证脚本必须串行跑：kill_stale_editors() 会无差别杀掉其它实例。

用法：
    python tools/verify_water_flood.py
    python tools/verify_water_flood.py --only ABC
"""

import argparse
import copy
import json
import os
import re
import subprocess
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
EDITOR = F.EDITOR
BASE_SCENE = "scenes/water_bowl.json"
PROBE_REL = "scenes/_waterflood_probe.json"
PROBE = os.path.join(ASSETS, PROBE_REL)
DIAG = os.path.join(ROOT, "..", "_venn_verify", "_regression",
                    "water_flood_diag.log")
OUT = os.path.join(ROOT, "..", "_venn_verify", "_regression")

results = []


def check(name, ok, detail=""):
    results.append((name, bool(ok), detail))
    print("[%s] %s  %s" % ("PASS" if ok else "FAIL", name, detail))


def read(rel):
    with open(os.path.join(ROOT, rel), "r", encoding="utf-8") as f:
        return f.read()


# ------------------------------------------------------------------ 探针
def write_probe(flood=True, level=None, min_depth=None,
                two_levels=False, no_water=False):
    """从 water_bowl.json 造探针。

    water_bowl 是**碗形地形 + 一块圆形水塘**：碗内低、四周是高地。
    全域模式把覆盖范围拉到 96 m（远大于水塘 25 m 半径），于是碗外的
    高地必须被逐像素裁掉 —— 这正是用户剖面图要验证的情形。
    """
    with open(os.path.join(ASSETS, BASE_SCENE), "r", encoding="utf-8") as f:
        d = json.load(f)

    waters = [e for e in d.get("entities", [])
              if isinstance(e.get("water"), dict)]
    if not waters:
        raise RuntimeError("water_bowl.json 里应至少有 1 块水体")

    if no_water:
        d["entities"] = [e for e in d["entities"]
                         if not isinstance(e.get("water"), dict)]
    else:
        w = waters[0]["water"]
        w["waves"] = 8.0
        w["windSpeed"] = 9.0
        w["floodEnabled"] = bool(flood)
        w["shoreFade"] = 0.35
        w["minDepth"] = 0.05 if min_depth is None else min_depth
        w["floodCoverage"] = 96.0
        if level is not None:
            w["level"] = level
        if two_levels:
            # 山上湖 + 山下塘：两张平面，各自一个绝对水位。
            upper = copy.deepcopy(waters[0])
            upper["name"] = "UpperLake"
            upper["water"]["level"] = (w["level"] if level is not None
                                       else 3.55) + 4.0
            d["entities"].append(upper)

    # 相机拉近，让碗占住视口中央，否则差异像素太少。
    d["camera"] = {"target": [0.0, 0.0, 2.6], "yaw": 0.52,
                   "pitch": 0.46, "distance": 34.0}

    # 编辑器运行时读的是 build/bin/assets 那份；两处都写。
    src = os.path.join(ROOT, "assets", PROBE_REL)
    os.makedirs(os.path.dirname(src), exist_ok=True)
    os.makedirs(os.path.dirname(PROBE), exist_ok=True)
    for p in (src, PROBE):
        with open(p, "w", encoding="utf-8", newline="\n") as f:
            json.dump(d, f, ensure_ascii=False, indent=1)
    return d


def cleanup():
    for p in (PROBE, os.path.join(ROOT, "assets", PROBE_REL)):
        if os.path.isfile(p):
            os.remove(p)


# ---------------------------------------------------------------- A
def a_group():
    print("\n-- A · data layer selftest --")
    out = subprocess.run([EDITOR, "--selftest=p2"], cwd=BIN,
                         capture_output=True, timeout=120)
    text = (out.stdout or b"").decode("utf-8", "replace")
    for label, pat in [
        ("FLOOD-SUMMARY",
         r"FLOOD-SUMMARY pass=(?P<pass>\d+) fail=(?P<fail>\d+)"),
        ("WATER-TOTAL", r"WATER-TOTAL pass=(?P<pass>\d+) fail=(?P<fail>\d+)"),
        ("P2-TOTAL", r"P2-TOTAL fail=(?P<fail>\d+) modules=(?P<modules>\d+)"),
    ]:
        m = re.search(pat, text)
        check(label, bool(m), m.group(0) if m else "missing " + label)
        if m and m.groupdict().get("fail"):
            check(label + " / fail=0", int(m.group("fail")) == 0, m.group(0))
    m = re.search(r"FLOOD-SUMMARY pass=(\d+) fail=0", text)
    check("FLOOD-SUMMARY has >=15 real assertions",
          bool(m) and int(m.group(1)) >= 15,
          m.group(0) if m else "missing")
    lines = re.findall(r"^[A-Z0-9]+-TOTAL.*$", text, re.M)
    check("p2 still exactly 10 -TOTAL lines", len(lines) == 10,
          "lines=%d" % len(lines))
    check("P2 still 9 modules",
          bool(re.search(r"P2-TOTAL fail=0 modules=9\s*$", text, re.M)), "")

    out2 = subprocess.run([EDITOR, "--selftest=all"], cwd=BIN,
                          capture_output=True, timeout=180)
    t2 = (out2.stdout or b"").decode("utf-8", "replace")
    check("all suites still 20/20",
          bool(re.search(r"EDITOR-SELFTEST-TOTAL suites=20 pass=20 fail=0",
                         t2)), "")


# ---------------------------------------------------------------- B
def b_group():
    print("\n-- B · CPU/GLSL constants & layout contract --")
    cpu = read("engine/water/WaterFlood.h")
    glsl = read("assets/shaders/water_common.glsl")
    vert = read("assets/shaders/water.vert")
    frag = read("assets/shaders/water.frag")
    hdr = read("engine/render/WaterPass.h")
    cpp = read("engine/render/WaterPass.cpp")
    ser = read("engine/scene/SceneSerializer.cpp")
    editor = read("editor/WaterEditor.cpp")
    body = read("engine/water/WaterBody.h")

    # 常量逐项一致（UE 材质图的 minDepth / ShoreFade 两边同源）
    for label, cpu_pat, glsl_pat in [
        ("minDepth 0.05 on both sides",
         r"kDefaultMinDepth\s*=\s*0\.05f",
         r"VENN_FLOOD_MIN_DEPTH\s*=\s*0\.05"),
        ("shoreFade 0.35 on both sides",
         r"kDefaultShoreFade\s*=\s*0\.35f",
         r"VENN_FLOOD_SHORE_FADE\s*=\s*0\.35"),
        ("coverage 96 m default",
         r"kDefaultCoverage\s*=\s*96\.0f", None),
    ]:
        ok = bool(re.search(cpu_pat, cpu)) and (
            glsl_pat is None or bool(re.search(glsl_pat, glsl)))
        check(label, ok, "")

    check("CPU floodMask and GLSL vennFloodMask both exist",
          "floodMask(" in cpu and "vennFloodMask(" in glsl, "")
    check("GLSL keeps the UE view-depth correction for reference",
          "vennVerticalDepthFromView" in glsl, "")
    check("vert detects flood mode from camera.z sign",
          "floodMode = wub.camera.z < 0.0" in vert, "")
    check("vert skips footprint estimate in flood mode",
          "if (!floodMode)" in vert and "float fade = 1.0" in vert, "")
    check("frag uses real vertical depth level - sceneW.z",
          "max(wub.p0.x - sceneW.z, 0.0)" in frag, "")
    check("frag discards below minDepth (no flat-ground film)",
          "if (waterDepth < wub.camera.w) discard;" in frag, "")
    check("frag computes WaterMask via vennFloodMask",
          "vennFloodMask(waterDepth, abs(wub.camera.z)" in frag, "")
    check("WaterMask is actually wired to Opacity",
          "outColor = vec4(col, waterMask);" in frag, "")
    check("CPU encodes mode as negative camera.z",
          "-waterflood::clampShoreFade(s.shoreFade)" in cpp, "")
    check("flood mesh has no skirt", "MeshData buildFlood(" in cpp and
          "skirtTris 保持 0" in cpp, "")
    check("geometry rebuilds when flood/coverage change",
          "b.flood == src.floodEnabled" in cpp and
          "b.coverage == cov" in cpp, "")

    # 既有契约不动
    check("WaterUboGpu still 144B (no UBO growth)",
          "static_assert(sizeof(WaterUboGpu) == 144" in hdr, "")
    check("blend stays SRC_ALPHA (WaterMask has somewhere to go)",
          "VK_BLEND_FACTOR_SRC_ALPHA" in cpp, "")

    # 存档：四字段双向 + 老场景默认关
    for key in ("floodEnabled", "shoreFade", "minDepth", "floodCoverage"):
        check("%s written to JSON" % key,
              'j["%s"]' % key in ser, "")
        check("%s read with legacy default" % key,
              'j.value("%s"' % key in ser, "")
    check("legacy scenes default to flood OFF",
          'j.value("floodEnabled", false)' in ser and
          "bool floodEnabled = false" in body, "")
    check("panel exposes the mode + 3 sliders",
          'TR("Flood (whole-area water plane)")' in editor and
          'TR("Shore fade (m)")' in editor and
          'TR("Min depth (m)")' in editor and
          'TR("Coverage (m)")' in editor, "")
    check("panel anchors exist for automation",
          'logRect("WATER-FLOOD"' in editor and
          'logRect("WATER-SHORE-FADE"' in editor and
          'logRect("WATER-MIN-DEPTH"' in editor and
          'logRect("WATER-COVERAGE"' in editor, "")
    check("self-test merged into existing WATER suite",
          "waterflood::runWaterFloodSelfTest()" in
          read("engine/water/WaterWaves.cpp"), "")

    spv = os.path.join(BIN, "shaders")
    for name in ("water.vert.spv", "water.frag.spv", "water.msaa.frag.spv"):
        p = os.path.join(spv, name)
        check("compiled " + name,
              os.path.isfile(p) and os.path.getsize(p) > 2000,
              "%d bytes" % (os.path.getsize(p) if os.path.isfile(p) else -1))


# ---------------------------------------------------------------- C
def launch(**kw):
    write_probe(**kw)
    kill_stale_editors()
    return F.run_editor(scene=PROBE_REL, timeout=75.0,
                        wait_tag="WATER-INIT")


def mesh_lines(lines):
    return [l for l in lines if "WATER-MESH " in l]


def c_group():
    print("\n-- C · real scene logs --")
    proc, hwnd, tap = launch(flood=True)
    lines = []
    try:
        check("editor window opened", bool(hwnd), "")
        for _ in range(20):
            lines = F.snap(tap)
            if mesh_lines(lines):
                break
            time.sleep(0.3)
        mesh = mesh_lines(lines)
        check("flood mesh built", bool(mesh),
              mesh[0] if mesh else "no WATER-MESH")
        check("mesh shape=flood / flood=1 / coverage=96 / level=3.55",
              bool(mesh) and "shape=flood" in mesh[-1] and
              "flood=1" in mesh[-1] and "coverage=96.0" in mesh[-1] and
              "level=3.55" in mesh[-1], mesh[-1] if mesh else "")
        check("flood plane has no skirt",
              bool(mesh) and "skirt=0" in mesh[-1],
              mesh[-1] if mesh else "")
        val = [l for l in lines
               if "[ERROR] [validation]" in l or "VUID-" in l]
        check("no Vulkan validation errors", not val,
              val[0][:160] if val else "0 validation errors")
        errs = [l for l in lines if "[ERROR]" in l]
        check("no ERROR lines", not errs,
              errs[0][:160] if errs else "0 errors")
        os.makedirs(OUT, exist_ok=True)
        with open(DIAG, "w", encoding="utf-8") as f:
            f.write("\n".join(lines))
    finally:
        F.close(proc)

    # 关掉模式 → 逐位回到原来的圆形水塘
    proc2, _hwnd2, tap2 = launch(flood=False)
    try:
        time.sleep(1.5)
        off = mesh_lines(F.snap(tap2))
        check("legacy mesh is circle / flood=0",
              bool(off) and "shape=circle" in off[-1] and
              "flood=0" in off[-1], off[-1] if off else "no WATER-MESH")
        check("legacy mesh keeps its skirt",
              bool(off) and "skirt=0" not in off[-1], "")
    finally:
        F.close(proc2)

    # 多水位：两张平面，各自一个绝对水位
    proc3, _hwnd3, tap3 = launch(flood=True, two_levels=True)
    try:
        time.sleep(1.5)
        mm = mesh_lines(F.snap(tap3))
        levels = []
        for l in mm:
            m = re.search(r"level=(-?[\d.]+)", l)
            if m:
                levels.append(float(m.group(1)))
        check("two bodies / two absolute water levels",
              len(levels) >= 2 and
              abs(max(levels) - min(levels) - 4.0) < 0.02,
              "levels=%s" % levels)
    finally:
        F.close(proc3)


# ---------------------------------------------------------------- D
def viewport_diff(a, b):
    import numpy as np
    x = np.asarray(a.convert("RGB"), dtype=np.int16)
    y = np.asarray(b.convert("RGB"), dtype=np.int16)
    if x.shape != y.shape:
        return -1, 0
    h, w = x.shape[:2]
    sl = (slice(int(h * 0.14), int(h * 0.88)),
          slice(int(w * 0.20), int(w * 0.78)))
    d = np.abs(x[sl] - y[sl]).sum(axis=2)
    return int((d > 30).sum()), int(d.size)


def shot(**kw):
    proc, hwnd, tap = launch(**kw)
    try:
        if not hwnd:
            return None
        time.sleep(1.4)
        return capture_stable(hwnd, tries=10, delay=0.4)
    finally:
        F.close(proc)


def d_group():
    print("\n-- D · viewport pixel evidence --")
    img_legacy = shot(flood=False)
    img_flood = shot(flood=True)
    img_dry = shot(flood=True, level=-20.0)
    img_none = shot(no_water=True)
    for label, img in (("legacy", img_legacy), ("flood", img_flood),
                       ("dry", img_dry), ("no-water", img_none)):
        check("%s screenshot captured" % label, img is not None, "")

    def diff(a, b):
        if a is None or b is None:
            return -1, 0
        return viewport_diff(a, b)

    d_mode, total = diff(img_legacy, img_flood)
    check("switching flood mode changes the water", d_mode > 400,
          "changed=%d of %d px (%.2f%%)" %
          (d_mode, total, 100.0 * d_mode / max(1, total)))

    d_level, _ = diff(img_flood, img_dry)
    check("raising/lowering the absolute water level changes where water is",
          d_level > 400, "changed=%d" % d_level)

    d_none, _ = diff(img_none, img_dry)
    check("water level below terrain == no water body at all",
          d_none >= 0 and d_level > 400 and
          d_none < max(400, d_level / 4),
          "dry-vs-none=%d, flood-vs-dry=%d" % (d_none, d_level))

    # minDepth 真的经 存档 → UBO → shader：把阈值拉到 0.5 m 会明显改岸线
    img_thick = shot(flood=True, min_depth=0.5)
    check("minDepth screenshot captured", img_thick is not None, "")
    d_min, _ = diff(img_flood, img_thick)
    check("minDepth really reaches the shader", d_min > 100,
          "changed=%d" % d_min)

    os.makedirs(OUT, exist_ok=True)
    for name, img in (("water_flood_legacy.png", img_legacy),
                      ("water_flood_on.png", img_flood),
                      ("water_flood_dry.png", img_dry),
                      ("water_flood_none.png", img_none),
                      ("water_flood_mindepth.png", img_thick)):
        if img is not None:
            img.save(os.path.join(OUT, name))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--only", default="", help="e.g. ABC")
    args = ap.parse_args()
    want = set(args.only.upper()) if args.only else {"A", "B", "C", "D"}

    print("=" * 78)
    print("#W-FLOOD 全域水位 / 深度差裁剪 验收")
    print("=" * 78)
    try:
        if "A" in want: a_group()
        if "B" in want: b_group()
        if "C" in want: c_group()
        if "D" in want: d_group()
    finally:
        cleanup()

    passed = sum(1 for _, ok, _ in results if ok)
    total = len(results)
    print("\nWATERFLOOD-TOTAL pass=%d fail=%d" % (passed, total - passed))
    print("结果: %s" % ("PASS" if passed == total else "FAIL"))
    return 0 if passed == total else 1


if __name__ == "__main__":
    sys.exit(main())
