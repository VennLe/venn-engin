#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""水体五项优化（#W-OPTICS）端到端验收（A~D）。

验什么
======
A 数据层自检：`--selftest=p2` 同时给出 WSPEC-SUMMARY / WATER-TOTAL，
  P2 模块数仍是 9；`--selftest=all` 仍是 20 套件。
B 静态契约：CPU 侧 `WaterSpectrum.h` 与 GLSL 侧 `water_common.glsl`
  的常量逐项一致；binding 3 在 C++ / vert / frag 三处都声明且带 VERTEX；
  WaterUboGpu 仍 144B；MSAA 双变体都在；windSpeed 可选存档字段双向兼容。
C 真场景真日志：挂了频谱纹理的水体 → WATER-SPECTRUM / WATER-INIT
  spectrum=1 齐全且零 Vulkan validation error；`MYVK_WATER_SPECTRUM=0`
  时整条链路按开关退回旧波形。
D 像素证据：同一相机同一场景，只切频谱开关 → 视口必须明显变化；
  只改存档里的 windSpeed（9 → 0）→ 画面也必须变化，证明风速真的
  经「存档 → UBO → shader」生效，而不是写了个没人读的字段。

⚠ 纪律：不改任何既有 verify_*.py 判据、不改 196 例 DEFAULT、不跑全量 --all。
  本脚本是新增专项，只在 run_regression.py 的 TRIGGERS 登记影响面。
⚠ GUI 验证脚本必须串行跑：kill_stale_editors() 会无差别杀掉其它实例。

用法：
    python tools/verify_water_optics.py
    python tools/verify_water_optics.py --only ABC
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
EDITOR = F.EDITOR
BASE_SCENE = "scenes/water_bowl.json"
PROBE_REL = "scenes/_wateroptics_probe.json"
PROBE = os.path.join(ASSETS, PROBE_REL)
DIAG = os.path.join(ROOT, "..", "_venn_verify", "_regression",
                    "water_optics_diag.log")

results = []


def check(name, ok, detail=""):
    results.append((name, bool(ok), detail))
    print("[%s] %s  %s" % ("PASS" if ok else "FAIL", name, detail))


def write_probe(waves=8.0, wind=9.0, deep=False):
    """从 water_bowl.json 造一份探针：浪开大、相机拉近、按需改风速。

    deep=True 把 bedLevel 下压到「水面下 8 m」，让 footprint 中心的估算
    水深超过 3.2 m —— 这样近岸衰减不再压低大浪，用来目视确认三层频谱
    真的把网格顶起来了（water_bowl 原始最深处只有 2.1 m，整片都在
    3.2 m 近岸带内，大浪按设计会被压平）。
    """
    with open(os.path.join(ASSETS, BASE_SCENE), "r", encoding="utf-8") as f:
        d = json.load(f)
    found = 0
    for e in d.get("entities", []):
        w = e.get("water")
        if not isinstance(w, dict):
            continue
        w["waves"] = waves
        w["windSpeed"] = wind
        if deep:
            w["bedLevel"] = w["level"] - 8.0
        found += 1
    if found != 1:
        raise RuntimeError("water_bowl.json 里应有且仅有 1 块水体，实得 %d"
                           % found)
    # 相机拉近一点，让水面占住视口中央（否则差异像素太少）。
    d["camera"] = {"target": [0.0, 0.0, 2.6], "yaw": 0.52,
                   "pitch": 0.46, "distance": 34.0}
    # 编辑器运行时读的其实是 build/bin/assets 那份；两处都写。
    src = os.path.join(ROOT, "assets", PROBE_REL)
    os.makedirs(os.path.dirname(src), exist_ok=True)
    os.makedirs(os.path.dirname(PROBE), exist_ok=True)
    for p in (src, PROBE):
        with open(p, "w", encoding="utf-8", newline="\n") as f:
            json.dump(d, f, ensure_ascii=False, indent=1)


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
        ("WSPEC-SUMMARY", r"WSPEC-SUMMARY pass=(?P<pass>\d+) fail=(?P<fail>\d+)"),
        ("WATER-TOTAL", r"WATER-TOTAL pass=(?P<pass>\d+) fail=(?P<fail>\d+)"),
        ("P2-TOTAL", r"P2-TOTAL fail=(?P<fail>\d+) modules=(?P<modules>\d+)"),
    ]:
        m = re.search(pat, text)
        check(label, bool(m), m.group(0) if m else "missing " + label)
        if m and m.groupdict().get("fail"):
            check(label + " / fail=0", int(m.group("fail")) == 0, m.group(0))
    check("P2 still 9 modules",
          bool(re.search(r"P2-TOTAL fail=0 modules=9\s*$", text, re.M)),
          "新增自检并入既有套件，不扩模块数")

    out2 = subprocess.run([EDITOR, "--selftest=all"], cwd=BIN,
                          capture_output=True, timeout=180)
    t2 = (out2.stdout or b"").decode("utf-8", "replace")
    m2 = re.search(r"EDITOR-SELFTEST-TOTAL suites=(\d+) "
                   r"pass=(\d+) fail=(\d+)", t2)
    check("all suites", bool(m2) and m2.group(3) == "0",
          m2.group(0) if m2 else "no summary")
    check("suite count still 20", bool(m2) and m2.group(1) == "20",
          m2.group(0) if m2 else "")


# ---------------------------------------------------------------- B
def read(path):
    with open(path, "r", encoding="utf-8") as f:
        return f.read()


def b_group():
    print("\n-- B · CPU/GLSL constants & layout contract --")
    cpu = read(os.path.join(ROOT, "engine", "water", "WaterSpectrum.h"))
    glsl = read(os.path.join(ROOT, "assets", "shaders",
                             "water_common.glsl"))
    vert = read(os.path.join(ROOT, "assets", "shaders", "water.vert"))
    frag = read(os.path.join(ROOT, "assets", "shaders", "water.frag"))
    cpp = read(os.path.join(ROOT, "engine", "render", "WaterPass.cpp"))
    hdr = read(os.path.join(ROOT, "engine", "render", "WaterPass.h"))
    ser = read(os.path.join(ROOT, "engine", "scene", "SceneSerializer.cpp"))
    editor = read(os.path.join(ROOT, "editor", "WaterEditor.cpp"))

    # 三层同分辨率 + 覆盖范围递减（分辨率相同由单张纹理保证）
    check("same resolution for 3 layers",
          "kTexSize = 256" in cpu and "VENN_TEX_SIZE     = 256.0" in glsl,
          "one 256x256 texture, R/G/B = 3 layers")
    spans = re.findall(r"kLayerSpans\[3\] = \{([^}]*)\}", cpu)
    check("spans 128/32/8 on CPU", bool(spans) and
          all(v in spans[0] for v in ("128.0", "32.0", "8.0")),
          spans[0].strip() if spans else "missing")
    gspans = re.findall(r"VENN_SPAN\s*=\s*vec3\(([^)]*)\)", glsl)
    check("spans match GLSL", bool(gspans) and
          all(v in gspans[0] for v in ("128.0", "32.0", "8.0")),
          gspans[0].strip() if gspans else "missing")
    check("smaller span = finer sampling (uv/span)",
          "/ VENN_SPAN.x" in glsl and "/ VENN_SPAN.y" in glsl and
          "/ VENN_SPAN.z" in glsl, "")

    # 常量逐项一致
    for token, label in [
        ("9.0", "default wind 9 m/s"),
        ("3.2", "shore depth 3.2 m"),
        ("0.85", "foam area ratio 0.85"),
        ("0.62", "layer weight / absorb R"),
        ("0.28", "absorb G"),
        ("0.16", "absorb B"),
        ("2.6", "caustic gain"),
        ("1.15", "area gain"),
    ]:
        check("constant " + label + " on both sides",
              token in cpu and token in glsl, "")

    # binding 3：C++ 布局带 VERTEX，vert/frag 都声明
    check("binding 3 in C++ with VERTEX stage",
          "bindings[3].binding = 3" in cpp and
          "VK_SHADER_STAGE_VERTEX_BIT |" in cpp, "")
    check("binding 3 in water.vert",
          "layout(set = 1, binding = 3) uniform sampler2D spectrumTex" in vert, "")
    check("binding 3 in water.frag",
          "layout(set = 1, binding = 3) uniform sampler2D spectrumTex" in frag, "")
    check("vert uses spectrum displacement",
          "vennSpectrumWaves(spectrumTex" in vert and
          "world.z += h" in vert, "")
    check("frag uses same wave for normal",
          "vennSpectrumWaves(spectrumTex, vLocal" in frag, "")

    # 五条链路的落点
    check("near-shore fade on big wave",
          "vennShoreFade(shoreDepth)" in vert and
          "VENN_LAYER_W.x * h0 * fade" in glsl, "")
    check("squeeze foam (<0.85 + accumulate/decay)",
          "vennFoamCompression(lap)" in frag and
          "vennFoamAccum(" in frag and "vennPastLap(" in frag, "")
    check("RGB absorption (red fastest)",
          "vennAbsorbRGB(waterDepth" in frag and
          "refracted *= transmit" in frag, "")
    check("refraction offset follows ripples",
          "refUv = uv + N.xy * distort" in frag, "")
    check("fresnel: front transparent / grazing reflective",
          "const float fres = f0 + (1.0 - f0)" in frag, "")
    check("backlit crest transmits cyan-green",
          "lightTravel" in frag and "vec3(0.05, 0.44, 0.38)" in frag, "")
    check("caustics projected onto bed",
          "vennCaustic(lap)" in frag and "bedVis" in frag, "")

    # UBO 零扩张 + 存档最小扩张
    check("WaterUboGpu still 144B",
          "static_assert(sizeof(WaterUboGpu) == 144" in hdr, "")
    check("windSpeed written to JSON", 'j["windSpeed"]' in ser, "")
    check("legacy scenes default to 9 m/s",
          'j.value("windSpeed", 9.0f)' in ser, "")
    check("windSpeed exposed in panel",
          'TR("Wind speed (m/s)")' in editor and
          'logRect("WATER-WIND"' in editor, "")

    # MSAA 双变体
    shaders = os.path.join(BIN, "shaders")
    for name in ("water.vert.spv", "water.frag.spv", "water.msaa.frag.spv"):
        p = os.path.join(shaders, name)
        check("compiled " + name,
              os.path.isfile(p) and os.path.getsize(p) > 2000,
              "%d bytes" % (os.path.getsize(p) if os.path.isfile(p) else -1))


# ---------------------------------------------------------------- C
def launch(spectrum=True, wind=9.0, deep=False):
    write_probe(waves=8.0, wind=wind, deep=deep)
    kill_stale_editors()
    return F.run_editor(
        scene=PROBE_REL, timeout=75.0, wait_tag="WATER-SPECTRUM",
        env_extra={"MYVK_WATER_SPECTRUM": "1" if spectrum else "0"})


def c_group():
    print("\n-- C · real scene logs --")
    proc, hwnd, tap = launch(True)
    lines = []
    try:
        check("editor window opened", bool(hwnd), "")
        for _ in range(20):
            lines = F.snap(tap)
            if any("WATER-INIT" in l for l in lines):
                break
            time.sleep(0.3)
        spec = [l for l in lines if "WATER-SPECTRUM size=" in l]
        init = [l for l in lines if "WATER-INIT " in l]
        check("WATER-SPECTRUM texture built", bool(spec),
              spec[0] if spec else "no spectrum log")
        if spec:
            m = re.search(r"size=(\d+) layers=(\d+) "
                          r"spans=([\d.]+)/([\d.]+)/([\d.]+) wind=([\d.]+)",
                          spec[0])
            check("3 layers / 256px / spans / wind=9",
                  bool(m) and m.group(1) == "256" and m.group(2) == "3" and
                  float(m.group(6)) == 9.0, spec[0])
        check("WATER-INIT spectrum=1", bool(init) and
              "spectrum=1" in init[-1], init[-1] if init else "no init")

        val_errs = [l for l in lines
                    if "[ERROR] [validation]" in l or "VUID-" in l]
        check("no Vulkan validation errors (spectrum on)", not val_errs,
              val_errs[0][:160] if val_errs else "0 validation errors")
        hard_errs = [l for l in lines if "[ERROR]" in l]
        check("no ERROR lines (spectrum on)", not hard_errs,
              hard_errs[0][:160] if hard_errs else "0 errors")

        with open(DIAG, "w", encoding="utf-8") as f:
            f.write("\n".join(lines))
    finally:
        F.close(proc)

    # 关掉频谱：整条新链路按开关退回旧波形，日志里必须能看到
    proc2, hwnd2, tap2 = launch(False)
    try:
        time.sleep(1.5)
        off = F.snap(tap2)
        init2 = [l for l in off if "WATER-INIT " in l]
        check("WATER-INIT spectrum=0", bool(init2) and
              "spectrum=0" in init2[-1], init2[-1] if init2 else "no init")
        check("no Vulkan validation errors (legacy fallback)",
              not any("[ERROR] [validation]" in l or "VUID-" in l
                      for l in off), "")
    finally:
        F.close(proc2)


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


def shot(spectrum=True, wind=9.0, deep=False):
    proc, hwnd, tap = launch(spectrum, wind, deep)
    try:
        if not hwnd:
            return None, F.snap(tap)
        time.sleep(1.4)
        return capture_stable(hwnd, tries=10, delay=0.4), F.snap(tap)
    finally:
        F.close(proc)


def d_group():
    print("\n-- D · viewport pixel evidence --")
    img_on, log_on = shot(True, 9.0)
    check("spectrum-on screenshot captured", img_on is not None, "")
    check("spectrum-on logged spectrum=1",
          any("spectrum=1" in l for l in log_on), "")
    img_off, log_off = shot(False, 9.0)
    check("legacy screenshot captured", img_off is not None, "")
    check("legacy logged spectrum=0",
          any("spectrum=0" in l for l in log_off), "")

    if img_on is not None and img_off is not None:
        changed, total = viewport_diff(img_on, img_off)
        check("spectrum changes the water visibly", changed > 400,
              "changed=%d of %d px (%.2f%%)" %
              (changed, total, 100.0 * changed / max(1, total)))

    # 风速：只改存档里的 windSpeed（9 → 0），画面必须不同 ——
    # 证明字段真的经 存档 → UBO(p4.z) → shader 生效。
    img_calm, log_calm = shot(True, 0.0)
    check("wind=0 screenshot captured", img_calm is not None, "")
    if img_on is not None and img_calm is not None:
        changed2, total2 = viewport_diff(img_on, img_calm)
        check("windSpeed actually drives the waves", changed2 > 200,
              "changed=%d of %d px (%.2f%%)" %
              (changed2, total2, 100.0 * changed2 / max(1, total2)))

    # 深水探针：估算水深 8 m > 3.2 m，大浪不再被近岸压低。保存截图作为
    # 「三层频谱真的把网格顶起来」的人工证据（不设像素判据，避免脆弱）。
    img_deep, log_deep = shot(True, 9.0, deep=True)
    check("deep-water screenshot captured", img_deep is not None, "")

    out = os.path.join(ROOT, "..", "_venn_verify", "_regression")
    os.makedirs(out, exist_ok=True)
    for name, img in (("water_spectrum_on.png", img_on),
                      ("water_spectrum_off.png", img_off),
                      ("water_wind0.png", img_calm),
                      ("water_deep_swell.png", img_deep)):
        if img is not None:
            img.save(os.path.join(out, name))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--only", default="", help="e.g. ABC")
    args = ap.parse_args()
    want = set(args.only.upper()) if args.only else {"A", "B", "C", "D"}

    print("=" * 78)
    print("#W-OPTICS 水体五项优化 验收")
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
    print("\nWATEROPTICS-TOTAL pass=%d fail=%d" % (passed, total - passed))
    print("结果: %s" % ("PASS" if passed == total else "FAIL"))
    return 0 if passed == total else 1


if __name__ == "__main__":
    sys.exit(main())
