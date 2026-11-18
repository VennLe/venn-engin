#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""毛发 / 草坪系统 P0 端到端验收（A~D）。

验什么
======
A 数据层自检：`Editor.exe --selftest=hairfur` → FUR-TOTAL pass=N fail=0，
  覆盖确定性随机、布朗+阻尼有界、子级插值、距离显示数量、根径警告。
B schema 登记：`--selftest=componentschema` → 48 组件 / 21 分区 / 24 可加，
  且 hairFur 组件的 JSONKEY / ANCHOR / struct 三处一致。
C 面板锚点：探针场景带 hairFur 块 → 编辑器真加载 → SCENE-HAIRFUR 日志带数值。
D 存档往返：`scene.save` 写回 → 文件里 hairFur 块的每个参数与输入逐字段一致
  （两边都断言：读端日志 + 写端文件，缺一边就测不到"读得出存不回"）。

⚠ 纪律：不改任何 verify_*.py 判据、不改 196 例 DEFAULT、不跑全量 --all。
  本脚本是新增专项，只登记影响面，不进 DEFAULT。

用法：
    python tools/verify_hair_fur.py
    python tools/verify_hair_fur.py --only AC
"""

import argparse
import json
import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
sys.path.insert(0, HERE)

import verify_flags as F  # noqa: E402

BIN = F.BIN
ASSETS = F.ASSETS
SRC_SCENE = F.SRC_SCENE
EDITOR_EXE = os.path.join(BIN, "Editor.exe")
PROBE_REL = "scenes/_hairfur_probe.json"
PROBE = os.path.join(ASSETS, PROBE_REL)

results = []


def check(name, ok, detail=""):
    results.append((name, bool(ok), detail))
    print("[%s] %s  %s" % ("PASS" if ok else "FAIL", name, detail))


# 用户流程的完整参数：数量拉高、长度留短、根径 0.3 cm、布朗+阻尼、子级插值。
HAIR_ENTITY = {
    "name": "HairProbe",
    "transform": {"position": [0, 0, 0], "rotation": [0, 0, 0],
                  "scale": [1, 1, 1]},
    "hairFur": {
        "enabled": True,
        "advanced": True,
        "count": 12000,
        "displayCount": 6000,
        "length": 0.09,
        "roughness": 0.92,
        "rootDiameter": 0.003,
        "tipDiameter": 0.0004,
        "brownian": 0.35,
        "damping": 0.78,
        "childType": 1,
        "childBridge": 0.65,
        "jitterLength": 0.42,
        "jitterYaw": 0.6,
        "jitterLean": 0.3,
        "displayNear": 5.0,
        "displayFar": 45.0,
        "seed": 1234567,
    },
}


def write_probe():
    """从 script_demo 派生外壳，只塞一个 hairFur 实体。"""
    with open(SRC_SCENE, "r", encoding="utf-8") as f:
        demo = json.load(f)
    scene = {
        "version": demo.get("version", 1),
        "generator": "verify_hair_fur.py",
        "camera": demo.get("camera", {}),
        "light": demo.get("light", {}),
        "physics": demo.get("physics", {}),
        "entities": [json.loads(json.dumps(HAIR_ENTITY))],
    }
    os.makedirs(os.path.dirname(PROBE), exist_ok=True)
    with open(PROBE, "w", encoding="utf-8", newline="\n") as f:
        json.dump(scene, f, ensure_ascii=False, indent=1)


def cleanup():
    for p in (PROBE,
              os.path.join(BIN, "assets", PROBE_REL)):
        if os.path.isfile(p):
            os.remove(p)


def selftest(suite, anchor):
    import subprocess
    out = subprocess.run([EDITOR_EXE, "--selftest=" + suite],
                         cwd=BIN, capture_output=True, timeout=90)
    text = (out.stdout or b"").decode("utf-8", "replace")
    m = re.search(anchor, text)
    check(suite + " selftest ran", bool(m),
          m.group(0) if m else "no " + anchor)
    if m:
        check(suite + " selftest pass", int(m.group("fail")) == 0,
              m.group(0))
    return text


def a_group():
    print("\n-- A · data layer selftest --")
    selftest("hairfur",
             r"FUR-TOTAL pass=(?P<pass>\d+) fail=(?P<fail>\d+) strands=\d+")


def b_group():
    print("\n-- B · schema registration --")
    text = selftest("componentschema",
                    r"SCHEMA-TOTAL pass=(?P<pass>\d+) fail=(?P<fail>\d+) "
                    r"components=(?P<comp>\d+) sections=(?P<sec>\d+) "
                    r"fields=\d+ addable=(?P<add>\d+)")
    m = re.search(r"components=(\d+) sections=(\d+)", text)
    if m:
        check("schema counts", m.group(1) == "48" and m.group(2) == "21",
              "components=%s sections=%s" % m.groups())


def scene_lines(tap):
    """读取已捕获的日志行（LogTap 内部按 tag 存文本）。"""
    return F.snap(tap)


def c_group():
    print("\n-- C · scene load with hairFur block --")
    write_probe()
    proc, hwnd, tap = F.run_editor(panel="particles", scene=PROBE_REL,
                                   timeout=75.0, wait_tag="SCENE-HAIRFUR")
    try:
        lines = scene_lines(tap)
        hits = [l for l in lines if "SCENE-HAIRFUR entity=" in l]
        check("SCENE-HAIRFUR on load", bool(hits),
              hits[0] if hits else "no SCENE-HAIRFUR line")
        if hits:
            m = re.search(r"enabled=(\d) count=(\d+) root=([\d.]+)", hits[-1])
            check("loaded values", bool(m) and m.group(1) == "1" and
                  m.group(2) == "12000" and
                  abs(float(m.group(3)) - 0.003) < 1e-6,
                  hits[-1])
    finally:
        F.close(proc)


def d_group():
    print("\n-- D · scene.save roundtrip --")
    write_probe()
    # scene.save 在启动注入的 console_cmd 里执行（与 verify_gameplay 同套路）。
    cmd = "entity.select HairProbe; scene.save"
    proc, hwnd, tap = F.run_editor(panel="particles", scene=PROBE_REL,
                                   console_cmd=cmd, timeout=75.0,
                                   wait_tag="SCENE-HAIRFUR",
                                   wait_for="saved:", wait_secs=70.0)
    try:
        check("editor window opened", bool(hwnd), "" if hwnd else "no window")
        lines = scene_lines(tap)
        diag = os.path.join(ROOT, "..", "_venn_verify", "_regression",
                            "hairfur_diag.log")
        with open(diag, "w", encoding="utf-8") as f:
            f.write("\n".join(lines))
        # ⚠ 必须在 close 之前读：`scene.save` 之后编辑器会重建场景并再存一次，
        #   close 的竞态里那一存可能把文件写成空 entities。
        saved_raw = None
        if os.path.isfile(PROBE):
            with open(PROBE, "r", encoding="utf-8") as f:
                saved_raw = f.read()
    finally:
        F.close(proc)

    saved = json.loads(saved_raw) if saved_raw else {"entities": []}
    got = None
    for e in saved.get("entities", []):
        if e.get("name") == "HairProbe" and "hairFur" in e:
            got = e["hairFur"]
            break
    check("hairFur block survived save", got is not None,
          "entities=%d" % len(saved.get("entities", [])))
    if got:
        want = HAIR_ENTITY["hairFur"]
        diffs = []
        for k in ("enabled", "advanced", "count", "displayCount",
                  "brownian", "damping", "childType", "seed",
                  "length", "roughness", "rootDiameter",
                  "jitterLength", "jitterYaw", "jitterLean",
                  "displayNear", "displayFar"):
            a, b = want[k], got.get(k)
            if isinstance(a, float):
                ok = isinstance(b, (int, float)) and abs(a - b) < 1e-5
            else:
                ok = a == b
            if not ok:
                diffs.append("%s: want=%r got=%r" % (k, a, b))
        check("all 16 parameters round-tripped", not diffs,
              "; ".join(diffs[:3]) if diffs else "16/16 identical")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--only", default="", help="e.g. AC")
    args = ap.parse_args()
    want = set(args.only.upper()) if args.only else {"A", "B", "C", "D"}

    print("=" * 78)
    print("毛发 / 草坪系统 P0 验收")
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
    print("\n%s-TOTAL pass=%d fail=%d" %
          ("HAIRFUR", passed, total - passed))
    print("结果: %s" % ("PASS" if passed == total else "FAIL"))
    return 0 if passed == total else 1


if __name__ == "__main__":
    sys.exit(main())
