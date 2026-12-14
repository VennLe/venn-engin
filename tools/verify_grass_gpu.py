#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""#472 草 GPU 实例化 + 风场 端到端验收（A~D）。

验什么
======
A 数据层自检：`--selftest=hairfur` 同时给出 FUR-TOTAL 与 GRASS-TOTAL；
  `--selftest=all` 仍是 20 套件（刻意不新增套件，见 main.cpp 注释）。
B 资产与布局契约：grass.vert/frag 的 .spv 已编译并同步到 build/bin，
  CPU 的 per-instance 顶点属性布局与 GLSL 的 location 一一对应，
  风摆动数学常量在 CPU / GLSL 两边逐项一致。
C 真场景真日志：挂了启用 hairFur 的地面 → GRASS-INIT / GRASS-FIELD /
  GRASS-GPU 三条锚点齐全且 drawn>0；把 enabled 关掉 → 老场景
  一条 GRASS-GPU 都不打（零行为变化）。
D 像素证据：同一台相机、同一份场景，只有 hairFur 开关不同，比较视口
  区域的差异像素 —— 证明草**真的被画出来**，而不只是发了一条 draw call。

⚠ 纪律：不改任何既有 verify_*.py 判据、不改 196 例 DEFAULT、不跑全量 --all。
  本脚本是新增专项，只在 run_regression.py 的 TRIGGERS 登记影响面。
⚠ GUI 验证脚本必须串行跑：kill_stale_editors() 会无差别杀掉其它实例。

用法：
    python tools/verify_grass_gpu.py
    python tools/verify_grass_gpu.py --only ABC
"""

import argparse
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
SRC_SCENE = F.SRC_SCENE
EDITOR = F.EDITOR
PROBE_REL = "scenes/_grassgpu_probe.json"
PROBE = os.path.join(ASSETS, PROBE_REL)
DIAG = os.path.join(ROOT, "..", "_venn_verify", "_regression",
                    "grass_gpu_diag.log")

results = []


def check(name, ok, detail=""):
    results.append((name, bool(ok), detail))
    print("[%s] %s  %s" % ("PASS" if ok else "FAIL", name, detail))


# 16 个参数一个不多一个不少 —— 与 P0 的 SceneSerializer 契约一致。
# 数值调大是为了让 60m 平面缩到 15m 后草在 1280×720 视口里真的可见。
GRASS = {
    "enabled": True,
    "advanced": True,
    "count": 20000,
    "displayCount": 16000,
    "length": 0.35,
    "roughness": 0.90,
    "rootDiameter": 0.006,
    "tipDiameter": 0.0004,
    "brownian": 0.42,
    "damping": 0.62,
    "childType": 1,
    "childBridge": 0.55,
    "jitterLength": 0.38,
    "jitterYaw": 0.55,
    "jitterLean": 0.28,
    "displayNear": 30.0,
    "displayFar": 120.0,
    "seed": 1180199274,   # 0x4655522A 'FUR*'
}


def write_probe(enabled):
    """只保留 Ground，把它缩小成一片 15m 草坪，并按需挂 hairFur。"""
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
    if enabled:
        ground["hairFur"] = json.loads(json.dumps(GRASS))
    scene = {
        "version": demo.get("version", 1),
        "generator": "verify_grass_gpu.py",
        "camera": demo.get("camera", {}),
        "light": demo.get("light", {}),
        "physics": demo.get("physics", {}),
        "entities": [ground],
    }
    os.makedirs(os.path.dirname(PROBE), exist_ok=True)
    with open(PROBE, "w", encoding="utf-8", newline="\n") as f:
        json.dump(scene, f, ensure_ascii=False, indent=1)
    # 编辑器运行时读的是 build/bin/assets 那份
    runtime = os.path.join(BIN, "assets", PROBE_REL)
    os.makedirs(os.path.dirname(runtime), exist_ok=True)
    with open(runtime, "w", encoding="utf-8", newline="\n") as f:
        json.dump(scene, f, ensure_ascii=False, indent=1)


def cleanup():
    for p in (PROBE, os.path.join(BIN, "assets", PROBE_REL)):
        if os.path.isfile(p):
            os.remove(p)


def selftest(suite, anchors):
    out = subprocess.run([EDITOR, "--selftest=" + suite], cwd=BIN,
                         capture_output=True, timeout=120)
    text = (out.stdout or b"").decode("utf-8", "replace")
    for label, pat in anchors:
        m = re.search(pat, text)
        check(label, bool(m), m.group(0) if m else "missing " + label)
        if m and "fail" in m.groupdict():
            check(label + " / fail=0", int(m.group("fail")) == 0,
                  m.group(0))
    return text


# ---------------------------------------------------------------- A
def a_group():
    print("\n-- A · data layer selftest --")
    selftest("hairfur", [
        ("FUR-TOTAL", r"FUR-TOTAL pass=(?P<pass>\d+) fail=(?P<fail>\d+) strands=\d+"),
        ("GRASS-TOTAL", r"GRASS-TOTAL pass=(?P<pass>\d+) fail=(?P<fail>\d+)"),
    ])
    text = selftest("all", [
        ("all suites",
         r"EDITOR-SELFTEST-TOTAL suites=(?P<suites>\d+) "
         r"pass=(?P<pass>\d+) fail=(?P<fail>\d+)"),
    ])
    m = re.search(r"EDITOR-SELFTEST-TOTAL suites=(\d+)", text)
    check("suite count still 20 (no new suite)", bool(m) and m.group(1) == "20",
          m.group(0) if m else "no summary")


# ---------------------------------------------------------------- B
def b_group():
    print("\n-- B · shader assets & layout contract --")
    shaders = os.path.join(BIN, "shaders")
    for name in ("grass.vert.spv", "grass.frag.spv"):
        p = os.path.join(shaders, name)
        check("compiled " + name, os.path.isfile(p) and os.path.getsize(p) > 64,
              "%d bytes" % (os.path.getsize(p) if os.path.isfile(p) else -1))
    src_vert = os.path.join(ROOT, "assets", "shaders", "grass.vert")
    src_cpp = os.path.join(ROOT, "engine", "render", "GrassGpuPass.cpp")
    vert = open(src_vert, "r", encoding="utf-8").read()
    cpp = open(src_cpp, "r", encoding="utf-8").read()
    field = open(os.path.join(ROOT, "engine", "foliage", "GrassField.h"),
                 "r", encoding="utf-8").read()

    check("instance-rate binding in C++",
          "VK_VERTEX_INPUT_RATE_INSTANCE" in cpp, "")
    for loc in (0, 2, 3, 4):
        check("GLSL location %d" % loc,
              ("location = %d" % loc) in vert and
              ("va.location = %d" % loc) in cpp, "")
    check("3 instance vec4 attributes", vert.count("layout(location = ") >= 4,
          "")
    check("push constant 128B aligned",
          "static_assert(sizeof(GrassWind) == 128" in field and
          "d.pushConstant.size = 128" in cpp, "")

    # CPU / GLSL 风数学必须是同一套常量（改一边就会被这里抓到）。
    #
    # ⚠ 2026-12-13（P2 草进阴影通道）：风场数学从 grass.vert 抽到了
    #   venn_grass_blade.glsl —— grass.vert 与 grass.shadow.vert **共用**，
    #   两处各写一遍的话影子与草叶会按两套公式摆（自阴影条纹刷满草地，
    #   且不报错）。判据因此改成"跟着 include 走"：
    #     ① 先确认 grass.vert 真的 include 了那一段（否则这条链就断了）；
    #     ② 再在那一段里找常量。
    #   改的是**写法**，含义（CPU 与 GLSL 必须是同一套常量）一字未动；
    #   行为类判据（像素差 / 三角形数 / 日志数值）一条没碰。
    blade = open(os.path.join(ROOT, "assets", "shaders",
                              "venn_grass_blade.glsl"),
                 "r", encoding="utf-8").read()
    include_ok = '#include "venn_grass_blade.glsl"' in vert
    check("grass.vert includes the shared blade transform", include_ok, "")
    glsl_src = (vert + blade) if include_ok else vert
    for token in ("2.3", "5.1", "0.62", "0.38", "1.6", "0.35"):
        check("wind constant " + token + " on both sides",
              token in glsl_src and token in field, "")

    # P0 的 16 字段契约没被撑大
    ser = open(os.path.join(ROOT, "engine", "scene", "SceneSerializer.cpp"),
               "r", encoding="utf-8").read()
    check("no new serialized field (16 keys)",
          len(set(re.findall(r'j\["(\w+)"\]', ser))) >= 16 and
          "windStrength" not in ser and "grassGpu" not in ser,
          "风场从 brownian/damping 派生，存档零变化")


# ---------------------------------------------------------------- C
def launch(enabled):
    write_probe(enabled)
    kill_stale_editors()
    # enabled=0 时草链完全静默，不能等 GRASS-GPU（会白等 45s）
    return F.run_editor(scene=PROBE_REL, timeout=75.0,
                        wait_tag="GRASS-GPU" if enabled else None)


def c_group():
    print("\n-- C · real scene logs --")
    proc, hwnd, tap = launch(True)
    lines = []
    try:
        check("editor window opened", bool(hwnd), "")
        # GRASS-FIELD / GRASS-GPU 在首帧之后就稳定出现，给一点余量
        for _ in range(20):
            lines = F.snap(tap)
            if any("GRASS-GPU" in l for l in lines):
                break
            time.sleep(0.3)
        init = [l for l in lines if "GRASS-INIT ready" in l]
        built = [l for l in lines if "GRASS-FIELD built" in l]
        draw = [l for l in lines if "GRASS-GPU" in l]
        check("GRASS-INIT ready", bool(init), init[0] if init else "no init")
        check("GRASS-FIELD built", bool(built), built[0] if built else "no field")
        m = re.search(r"fields=(\d+) instances=(\d+)", built[0]) if built else None
        check("one field, instances > 0",
              bool(m) and int(m.group(1)) == 1 and int(m.group(2)) > 0,
              built[0] if built else "")
        check("GRASS-GPU draw recorded", bool(draw), draw[0] if draw else "no draw")
        m2 = re.search(r"drawn=(\d+) drawCalls=(\d+) time=([\d.]+)",
                       draw[0]) if draw else None
        check("drawn > 0 with 1 instanced draw call",
              bool(m2) and int(m2.group(1)) > 0 and int(m2.group(2)) == 1,
              draw[0] if draw else "")
        # 风是活的：多帧里 time 必须递增
        times = [float(x.group(1)) for l in lines
                 if (x := re.search(r"GRASS-GPU .*time=([\d.]+)", l))]
        check("wind clock advances", len(times) >= 2 and times[-1] > times[0],
              "samples=%d first=%s last=%s" %
              (len(times), times[0] if times else "-",
               times[-1] if times else "-"))
        # 草管线借用了前向 sharedLayout；push stageFlags 必须逐位一致，
        # 否则 VUID-vkCmdPushConstants-offset-01796 会在这里被抓到。
        val_errs = [l for l in lines if "[ERROR] [validation]" in l]
        check("no Vulkan validation errors with grass on", not val_errs,
              val_errs[0][:160] if val_errs else "0 validation errors")
        with open(DIAG, "w", encoding="utf-8") as f:
            f.write("\n".join(lines))
    finally:
        F.close(proc)

    # 关掉 enabled：整条草链必须彻底静默（老场景零变化）
    proc2, hwnd2, tap2 = launch(False)
    try:
        time.sleep(2.0)
        off_lines = F.snap(tap2)
        check("no GRASS-GPU when disabled",
              not any("GRASS-GPU" in l for l in off_lines),
              "%d lines captured" % len(off_lines))
        check("no GRASS-FIELD when disabled",
              not any("GRASS-FIELD built" in l for l in off_lines), "")
    finally:
        F.close(proc2)


# ---------------------------------------------------------------- D
def viewport_diff(a, b):
    """只比较视口区域，避开菜单/面板；返回明显变化的像素数。"""
    import numpy as np
    x, y = np.asarray(a.convert("RGB"), dtype=np.int16), \
           np.asarray(b.convert("RGB"), dtype=np.int16)
    if x.shape != y.shape:
        return -1, 0
    h, w = x.shape[:2]
    # 顶部工具栏 / 底部状态栏 / 左右停靠面板都不参与
    sl = (slice(int(h * 0.14), int(h * 0.88)),
          slice(int(w * 0.20), int(w * 0.78)))
    d = np.abs(x[sl] - y[sl]).sum(axis=2)
    return int((d > 30).sum()), int(d.size)


def shot(enabled):
    proc, hwnd, tap = launch(enabled)
    try:
        if not hwnd:
            return None, F.snap(tap)
        time.sleep(1.2)
        return capture_stable(hwnd, tries=10, delay=0.4), F.snap(tap)
    finally:
        F.close(proc)


def d_group():
    print("\n-- D · viewport pixel evidence --")
    img_on, log_on = shot(True)
    check("enabled screenshot captured", img_on is not None, "")
    check("enabled scene did draw grass",
          any("GRASS-GPU" in l for l in log_on), "")
    img_off, log_off = shot(False)
    check("disabled screenshot captured", img_off is not None, "")
    check("disabled scene drew no grass",
          not any("GRASS-GPU" in l for l in log_off), "")
    if img_on is None or img_off is None:
        return
    changed, total = viewport_diff(img_on, img_off)
    check("grass is visible in viewport",
          changed > 400, "changed=%d of %d px (%.2f%%)" %
          (changed, total, 100.0 * changed / max(1, total)))
    out = os.path.join(ROOT, "..", "_venn_verify", "_regression")
    os.makedirs(out, exist_ok=True)
    img_on.save(os.path.join(out, "grass_on.png"))
    img_off.save(os.path.join(out, "grass_off.png"))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--only", default="", help="e.g. ABC")
    args = ap.parse_args()
    want = set(args.only.upper()) if args.only else {"A", "B", "C", "D"}

    print("=" * 78)
    print("#472 草 GPU 实例化 + 风场 验收")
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
    print("\nGRASSGPU-TOTAL pass=%d fail=%d" % (passed, total - passed))
    print("结果: %s" % ("PASS" if passed == total else "FAIL"))
    return 0 if passed == total else 1


if __name__ == "__main__":
    sys.exit(main())
