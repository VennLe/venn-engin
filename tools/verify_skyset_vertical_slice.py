#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""《星蚀浮岛》纵切片验收：起始浮岛 → 收集三颗星晶 → 解锁滑翔 → 飞行。

四组：
  A 静态资产契约（真场景 / 脚本 / 风格契约）
  B 引擎自检（浮岛几何 + 飞行数值）
  C 编辑器加载真场景（读端：交互体 / 脚本 / 浮岛网格 / 材质名无撞）
  D 端到端玩法（探针场景：三颗星晶挪到出生点，验证钩子计数 → 旗标 → 飞行门）

⚠ GUI 组严格串行，一次一个编辑器；`base_env()` 会清掉所有 MYVK_*，
  开关只能走 `run_editor` 的参数。
"""
import argparse
import json
import os
import re
import subprocess
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import verify_flags as F  # noqa: E402

SCENE_REL = "scenes/skyset_start_island.json"
SCRIPT_REL = "scripts/skyset_crystal.vks"
PROBE_REL = "scenes/_skyset_probe.json"
UNLOCK_FLAG = "sky.glider.unlocked"

_pass = 0
_fail = 0


def check(name, ok, detail=""):
    global _pass, _fail
    if ok:
        _pass += 1
        print("PASS %s %s" % (name, detail))
    else:
        _fail += 1
        print("FAIL %s %s" % (name, detail))


def read_json(path):
    with open(path, "r", encoding="utf-8") as f:
        return json.load(f)


def src_path(rel):
    return os.path.join(F.ASSETS, rel)


# ---------------------------------------------------------------- A
def group_a():
    print("\n-- A · 静态资产契约 --")
    sp = src_path(SCENE_REL)
    sc = src_path(SCRIPT_REL)
    check("A1.scene-exists", os.path.isfile(sp), SCENE_REL)
    check("A2.script-exists", os.path.isfile(sc), SCRIPT_REL)
    if not (os.path.isfile(sp) and os.path.isfile(sc)):
        return None, None

    scene = read_json(sp)
    script = open(sc, "r", encoding="utf-8").read()
    ents = scene.get("entities", [])
    by_name = {e.get("name"): e for e in ents}

    islands = [e for e in ents
               if e.get("mesh", {}).get("shape") == "island"]
    check("A3.island-primitive",
          any(e.get("name") == "StartIsland" for e in islands),
          "islands=%d" % len(islands))
    start = islands[0].get("mesh", {}) if islands else {}
    check("A4.island-radius-200m", start.get("size", 0) >= 90.0,
          "radius=%s" % start.get("size"))

    crystals = [e for e in ents if e.get("name", "").startswith("StarCrystal_")]
    check("A5.three-crystals", len(crystals) == 3, "n=%d" % len(crystals))
    check("A6.all-auto-trigger",
          all(e.get("interactable", {}).get("auto") is True for e in crystals),
          "auto")
    check("A7.all-call-hook",
          all(any(r.get("call") == "crystalTaken"
                  for r in e.get("interactable", {}).get("rules", []))
              for e in crystals), "crystalTaken")
    keys = set()
    for e in crystals:
        for r in e.get("interactable", {}).get("rules", []):
            for a in r.get("actions", []):
                if a.get("kind") == "setFlag":
                    keys.add(a.get("key"))
    check("A8.distinct-progress-flags",
          keys == {"sky.crystal.1", "sky.crystal.2", "sky.crystal.3"},
          "keys=%d" % len(keys))

    gs = by_name.get("GameStart", {}).get("gameStart", {})
    fl = gs.get("flight", {})
    check("A9.flight-enabled", gs.get("flightEnabled") is True, "on")
    check("A10.unlock-flag", fl.get("unlockFlag") == UNLOCK_FLAG,
          str(fl.get("unlockFlag")))

    check("A11.script-has-hook", "on call crystalTaken" in script, "hook")
    check("A12.script-sets-unlock",
          'setFlag("%s", 1)' % UNLOCK_FLAG in script, "setFlag")
    check("A13.script-counts-three",
          all('getFlag("sky.crystal.%d")' % i in script for i in (1, 2, 3)),
          "3 flags")

    mats = [e.get("material", {}).get("name") for e in ents if "material" in e]
    check("A14.no-material-name-collision", len(mats) == len(set(mats)),
          "n=%d" % len(mats))
    toons = [e for e in ents
             if e.get("material", {}).get("shadingModel") == "toon"]
    check("A15.toon-style-anchor", len(toons) >= 8, "toon=%d" % len(toons))
    # 发光点靠"蓝通道主导且不过曝"，不是靠 emissive>1。旧写法
    # （任一通道 >1）会把 (1.55,1.20,2.40) 这种粉白过曝也算成风格锚点，
    # 实际截图里晶体是白点，紫色卖点消失。
    crystal_em = [[float(v) for v in e.get("material", {}).get("emissive", [0, 0, 0])]
                  for e in crystals]
    check("A16.crystal-glow-anchor",
          len(crystal_em) == 3 and
          all(len(em) >= 3 and em[2] > 0.10 and
              em[2] > em[0] * 2.0 and em[2] > em[1] * 2.0
              for em in crystal_em),
          "blue-dominant")

    li = float(scene.get("light", {}).get("intensity", 99.0))
    check("A17.no-washout-light", 0.7 <= li <= 1.5, "intensity=%.2f" % li)

    whale = by_name.get("CloudWhale", {}).get("transform", {})
    wp = [float(v) for v in whale.get("position", [0, 0, 0])]
    check("A18.whale-out-of-hero-shot",
          abs(wp[0]) >= 250.0 or abs(wp[1]) >= 250.0,
          "whale=%s" % wp)

    cam = scene.get("camera", {})
    cy, cp = float(cam.get("yaw", 0)), float(cam.get("pitch", 0))
    check("A19.hero-camera", 0.6 <= cy <= 1.1 and 0.12 <= cp <= 0.40,
          "yaw=%.3f,pitch=%.3f" % (cy, cp))

    # Toon ramp 会把接近白的 albedo 冲成灰紫；顶面必须靠材质本身锁成苔绿，
    # 否则"Style Bible 的苔绿"在实际截图里完全不存在（顶点色分区在 toon
    # 分支里可视化强度不足，不能直接当风格保证）。
    ibc = [float(v) for v in by_name.get("StartIsland", {})
           .get("material", {}).get("baseColor", [1, 1, 1])[:3]]
    check("A20.island-moss-green",
          len(ibc) == 3 and ibc[1] > ibc[0] * 1.3 and ibc[2] > ibc[0] * 1.1,
          "rgb=%s" % ibc)
    return scene, script


# ---------------------------------------------------------------- B
def group_b():
    print("\n-- B · 引擎自检 --")
    for exe, suite, tag, label in (
            ("Editor.exe", "asset", "ASSET-TOTAL", "island+asset"),
            ("Game.exe", "player", "PLAYER-TOTAL", "flight+player")):
        try:
            out = subprocess.run(
                [os.path.join(F.BIN, exe), "--selftest", suite],
                cwd=F.BIN, capture_output=True, text=True,
                encoding="utf-8", errors="replace", timeout=60).stdout
        except Exception as exc:                            # noqa: BLE001
            check("B.%s.runs" % label, False, str(exc))
            continue
        tail = [l for l in out.splitlines() if tag in l]
        check("B.%s.runs" % label, bool(tail), tag)
        if tail:
            check("B.%s.zero-fail" % label, "fail=0" in tail[-1],
                  tail[-1][:120])
        if suite == "player":
            fl = [l for l in out.splitlines() if "FLIGHT-TOTAL" in l]
            check("B.flight.zero-fail",
                  bool(fl) and "fail=0" in fl[-1],
                  fl[-1][:120] if fl else "missing")


# ---------------------------------------------------------------- C
def group_c():
    print("\n-- C · 编辑器加载真场景 --")
    proc, hwnd, tap = F.run_editor(
        panel="gameplay", scene=SCENE_REL, console_cmd="",
        play=False, wait_tag="SCENE-INTERACT", wait_secs=50)
    lines = F.snap(tap) if hwnd else []
    check("C0.editor-started", bool(hwnd), "")
    if not hwnd:
        F.close(proc)
        return
    rd = [l for l in lines if "SCENE-INTERACT " in l]
    check("C1.three-interactables", len(rd) >= 3, "n=%d" % len(rd))
    check("C2.all-read-ok", all("ok=1" in l for l in rd), "")
    lost = [l for l in lines if "SCENE-LOST" in l and "interactable" in l]
    check("C3.no-reader-ignores", not lost, lost[:1])
    bad = [l for l in lines if "unknown builtin shape" in l]
    check("C4.island-shape-known", not bad, bad[:1])
    collide = [l for l in lines if "ASSET-MAT-COLLIDE" in l]
    check("C5.no-material-renames", not collide, collide[:1])
    states = [l for l in lines if "SCR-STATE " in l and "StarCrystal" in l]
    check("C6.scripts-compiled", len(states) >= 3, "n=%d" % len(states))
    hides = [l for l in lines if "EDITOR-ISLAND " in l]
    check("C7.editor-ground-hidden",
          bool(hides) and "ground-hidden=1" in hides[-1] and "grid=0" in hides[-1],
          hides[-1][:120] if hides else "missing")
    F.close(proc)


# ---------------------------------------------------------------- D
def group_d(scene):
    print("\n-- D · 端到端：收集 → 解锁 → 飞行 --")
    if scene is None:
        scene = read_json(os.path.join(F.ASSETS, SCENE_REL))
    probe = json.loads(json.dumps(scene))
    spawn = None
    for e in probe["entities"]:
        if e.get("name") == "GameStart":
            spawn = e["transform"]["position"]
    check("D0.spawn-found", spawn is not None, str(spawn))
    if spawn is None:
        return
    spots = [(0.0, 0.0, 1.6), (1.0, 0.0, 1.6), (-1.0, 0.0, 1.6)]
    n = 0
    for e in probe["entities"]:
        if e.get("name", "").startswith("StarCrystal_"):
            dx, dy, dz = spots[n % 3]
            e["transform"]["position"] = [spawn[0] + dx, spawn[1] + dy,
                                          spawn[2] + dz]
            n += 1
    out = os.path.join(F.ASSETS, PROBE_REL)
    os.makedirs(os.path.dirname(out), exist_ok=True)
    with open(out, "w", encoding="utf-8") as f:
        json.dump(probe, f, ensure_ascii=False, indent=1)

    # ⚠ 脚本 print() 只进编辑器的 m_printLog（UI 内存），不进 stdout；
    #   旗标写入有 MYVK_LOG_FLAGS=1 的 EDITOR-FLAG 锚点，用它验进度。
    proc, hwnd, tap = F.run_editor(
        panel="gameplay", scene=PROBE_REL, console_cmd="",
        play=True, wait_tag="name=sky.glider.unlocked", wait_secs=60,
        env_extra={"MYVK_LOG_FLAGS": "1"})
    lines = F.snap(tap) if hwnd else []
    check("D1.editor-started", bool(hwnd), "")
    try:
        if not hwnd:
            return
        writes = [l for l in lines if "EDITOR-FLAG set name=" in l]
        unlock = [l for l in writes
                  if ("name=%s " % UNLOCK_FLAG) in l and "value=1.0000" in l]
        check("D2.unlock-flag-set", bool(unlock), unlock[:1])
        check("D2b.unlock-written-by-script",
              any("writer=script:" in l for l in unlock), unlock[:1])
        # 三颗星晶的进度旗标由**交互桥**写（不是脚本 svc.act.setFlag），
        # 不走 EDITOR-FLAG 锚点；用交互遥测的 winFired 证明三条规则都命中。
        tel = next((l for l in lines if "EDITOR-IA " in l), "")
        m = re.search(r"winFired=(\d+)", tel)
        fired = int(m.group(1)) if m else -1
        check("D3.three-rules-fired", fired >= 3, "winFired=%d" % fired)
        hook_fail = [l for l in lines
                     if "HOOK-FAIL" in l or "SCR-CALL" in l and "status=error" in l]
        check("D4.hooks-no-error", not hook_fail, hook_fail[:1])
        begin = [l for l in lines if "EDIT-FLIGHT begin" in l]
        check("D5.flight-gate-opened", bool(begin), begin[:1])
        if begin:
            m = re.search(r"pitch=([-+0-9.]+)", begin[-1])
            pitch = float(m.group(1)) if m else 99.0
            check("D6.shallow-glide-entry", abs(pitch) <= 0.09,
                  "pitch=%.2f" % pitch)
        ticks = [l for l in lines if "EDIT-FLIGHT tick" in l]
        check("D7.flight-integrating", len(ticks) >= 2, "ticks=%d" % len(ticks))
        if ticks:
            vz = re.search(r"vel=\([-+0-9.]+,[-+0-9.]+,([-+0-9.]+)\)",
                           ticks[-1])
            vv = float(vz.group(1)) if vz else -99.0
            check("D8.no-runaway-dive", vv > -4.0, "vz=%.2f" % vv)
    finally:
        F.close(proc)
        try:
            os.remove(out)
        except OSError:
            pass


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--only", choices=["A", "B", "C", "D"])
    args = ap.parse_args()
    scene = script = None
    if args.only in (None, "A"):
        scene, script = group_a()
    if args.only in (None, "B"):
        group_b()
    if args.only in (None, "C"):
        group_c()
    if args.only in (None, "D"):
        group_d(scene)
    print("\nSKYSET-TOTAL pass=%d fail=%d" % (_pass, _fail))
    # 回归执行器的 OK_RE/BAD_RE 只认计数式中文收尾，必须同时满足两侧，
    # 否则"全绿也被判 FAIL"（见 run_regression.py 的 OK_RE 注释）。
    print("结果: %d 通过 / %d 失败" % (_pass, _fail))
    return 1 if _fail else 0


if __name__ == "__main__":
    sys.exit(main())
