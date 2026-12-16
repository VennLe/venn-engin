#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""《星蚀浮岛》云海航道验收：出发岛 → 漂浮石板 → 飞抵目标岛着陆信标。

四组：
  A 静态资产契约（航道场景 / 着陆脚本 / 风格三要素 / 光照不过曝）
  B 引擎自检（浮岛几何 + 飞行数值，复用既有 suite）
  C 编辑器加载真场景（读端：着陆交互体 / 脚本编译 / 材质名无撞 / 地板隐藏）
  D 端到端玩法（探针场景：出生即在空中飞行态，着陆区包住玩家，
     验证飞行中触发 Enter → call 钩子 → 到达旗标 writer=script）

⚠ 关键事实（2026-12-16 实测）：飞行玩家在两宿主都保留
  CharacterControllerComponent 且每帧写回 Transform，交互在其后 tick，
  所以"飞抵触发"走现有交互体即可 —— 不需要新增飞行到达判定引擎层。
  本脚本的 D 组就是这条不变量的守护：任何让飞行玩家脱离交互采集的改动
  都会在这里变红。

⚠ GUI 组严格串行，一次一个编辑器；`base_env()` 会清掉所有 MYVK_*。
"""
import argparse
import json
import os
import re
import subprocess
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import verify_flags as F  # noqa: E402

SCENE_REL = "scenes/skyset_cloudlane.json"
SCRIPT_REL = "scripts/skyset_cloudlane.vks"
PROBE_REL = "scenes/_skyset_cloudlane_probe.json"
REACH_FLAG = "sky.cloudlane.reached"
LAND_FLAG = "sky.cloudlane.landed"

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
    check("A3.two-islands", len(islands) >= 2, "islands=%d" % len(islands))
    launch = by_name.get("LaunchIsland", {}).get("transform", {}).get("position", [0, 0, 0])
    temple = by_name.get("TempleIsland", {}).get("transform", {}).get("position", [0, 0, 0])
    check("A4.goal-island-higher", float(temple[2]) > float(launch[2]) + 20.0,
          "launch_z=%s temple_z=%s" % (launch[2], temple[2]))
    check("A5.goal-island-far", float(temple[0]) - float(launch[0]) >= 300.0,
          "dx=%.1f" % (float(temple[0]) - float(launch[0])))

    slabs = [e for e in ents if e.get("name", "").startswith("Slab_")]
    check("A6.four-slabs", len(slabs) >= 4, "n=%d" % len(slabs))
    slab_z = [float(e["transform"]["position"][2]) for e in slabs]
    check("A7.slabs-ascending",
          all(slab_z[i] < slab_z[i + 1] for i in range(len(slab_z) - 1)),
          "z=%s" % slab_z)

    guides = [e for e in ents if e.get("name", "").startswith("GuideCrystal_")]
    check("A8.guide-crystals", len(guides) >= 3, "n=%d" % len(guides))
    g_em = [[float(v) for v in e.get("material", {}).get("emissive", [0, 0, 0])]
            for e in guides]
    check("A9.guide-glow-blue-dominant",
          bool(g_em) and all(len(em) >= 3 and em[2] > 0.10 and
                             em[2] > em[0] * 2.0 and em[2] > em[1] * 2.0
                             for em in g_em),
          "blue-dominant")

    landing = by_name.get("CloudLaneLanding", {})
    ia = landing.get("interactable", {})
    rules = ia.get("rules", [])
    check("A10.landing-auto", ia.get("auto") is True and ia.get("shape") == "sphere",
          "auto=%s shape=%s" % (ia.get("auto"), ia.get("shape")))
    check("A11.landing-radius", float(ia.get("radius", 0)) >= 12.0,
          "r=%s" % ia.get("radius"))
    check("A12.landing-call-hook",
          any(r.get("call") == "cloudLaneArrived" for r in rules),
          "cloudLaneArrived")
    key_flags = set()
    for r in rules:
        for a in r.get("actions", []):
            if a.get("kind") == "setFlag":
                key_flags.add(a.get("key"))
    check("A13.landing-flag-action", LAND_FLAG in key_flags,
          "flags=%s" % sorted(key_flags))

    gs = by_name.get("GameStart", {}).get("gameStart", {})
    fl = gs.get("flight", {})
    check("A14.flight-enabled", gs.get("flightEnabled") is True, "on")
    check("A15.flight-always-unlocked", fl.get("unlockFlag") == "",
          "unlockFlag=%r" % fl.get("unlockFlag"))

    check("A16.script-has-hook", "on call cloudLaneArrived" in script, "hook")
    check("A17.script-sets-reach",
          'setFlag("%s", 1)' % REACH_FLAG in script, "setFlag")

    mats = [e.get("material", {}).get("name") for e in ents if "material" in e]
    check("A18.no-material-name-collision", len(mats) == len(set(mats)),
          "n=%d" % len(mats))
    toons = [e for e in ents
             if e.get("material", {}).get("shadingModel") == "toon"]
    check("A19.toon-style-anchor", len(toons) >= 10, "toon=%d" % len(toons))

    li = float(scene.get("light", {}).get("intensity", 99.0))
    check("A20.no-washout-light", 0.7 <= li <= 1.5, "intensity=%.2f" % li)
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
def group_c(scene):
    print("\n-- C · 编辑器加载真场景 --")
    if scene is None:
        scene = read_json(os.path.join(F.ASSETS, SCENE_REL))
    proc, hwnd, tap = F.run_editor(
        panel="gameplay", scene=SCENE_REL, console_cmd="",
        play=False, wait_tag="SCENE-INTERACT", wait_secs=50)
    lines = F.snap(tap) if hwnd else []
    check("C0.editor-started", bool(hwnd), "")
    if not hwnd:
        F.close(proc)
        return
    rd = [l for l in lines if "SCENE-INTERACT " in l]
    check("C1.landing-read-ok", len(rd) >= 1 and all("ok=1" in l for l in rd),
          "n=%d" % len(rd))
    lost = [l for l in lines if "SCENE-LOST" in l and "interactable" in l]
    check("C2.no-reader-ignores", not lost, lost[:1])
    bad = [l for l in lines if "unknown builtin shape" in l]
    check("C3.island-shape-known", not bad, bad[:1])
    collide = [l for l in lines if "ASSET-MAT-COLLIDE" in l]
    check("C4.no-material-renames", not collide, collide[:1])
    states = [l for l in lines if "SCR-STATE " in l and "CloudLaneLanding" in l]
    check("C5.script-compiled", len(states) >= 1, "n=%d" % len(states))
    hides = [l for l in lines if "EDITOR-ISLAND " in l]
    check("C6.editor-ground-hidden",
          bool(hides) and "ground-hidden=1" in hides[-1] and "grid=0" in hides[-1],
          hides[-1][:120] if hides else "missing")
    F.close(proc)


# ---------------------------------------------------------------- D
def group_d(scene):
    print("\n-- D · 端到端：飞行中飞抵着陆信标 → 到达旗标 --")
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
    # 探针：把出生点抬到空中（恒可飞），着陆区球心也移到同一点、半径放大，
    # 于是玩家第一帧即在飞行态且落在交互体积里 —— 验证"飞行中触发"不变量。
    air = [float(spawn[0]), float(spawn[1]), float(spawn[2]) + 20.0]
    for e in probe["entities"]:
        if e.get("name") == "GameStart":
            e["transform"]["position"] = air
        if e.get("name") == "CloudLaneLanding":
            e["transform"]["position"] = list(air)
            e["interactable"]["radius"] = 24.0
    out = os.path.join(F.ASSETS, PROBE_REL)
    os.makedirs(os.path.dirname(out), exist_ok=True)
    with open(out, "w", encoding="utf-8") as f:
        json.dump(probe, f, ensure_ascii=False, indent=1)

    proc, hwnd, tap = F.run_editor(
        panel="gameplay", scene=PROBE_REL, console_cmd="",
        play=True, wait_tag="EDITOR-IA", wait_secs=60,
        env_extra={"MYVK_LOG_FLAGS": "1"})
    lines = F.snap(tap) if hwnd else []
    check("D1.editor-started", bool(hwnd), "")
    try:
        if not hwnd:
            return
        begin = [l for l in lines if "EDIT-FLIGHT begin" in l]
        check("D2.flight-active-at-trigger", bool(begin), begin[:1])
        if begin:
            m = re.search(r"pitch=([-+0-9.]+)", begin[-1])
            pitch = float(m.group(1)) if m else 99.0
            check("D3.shallow-glide-entry", abs(pitch) <= 0.09,
                  "pitch=%.2f" % pitch)
        tel = next((l for l in lines if "EDITOR-IA " in l), "")
        m = re.search(r"actors=(\d+)", tel)
        actors = int(m.group(1)) if m else -1
        check("D4.flying-player-in-interaction", actors >= 1,
              "actors=%d" % actors)
        m = re.search(r"winFired=(\d+)", tel)
        fired = int(m.group(1)) if m else -1
        check("D5.landing-rule-fired", fired >= 1, "winFired=%d" % fired)
        writes = [l for l in lines if "EDITOR-FLAG set name=" in l]
        reach = [l for l in writes
                 if ("name=%s " % REACH_FLAG) in l and "value=1.0000" in l]
        check("D6.reach-flag-set", bool(reach), reach[:1])
        check("D7.reach-written-by-script",
              any("writer=script:" in l for l in reach), reach[:1])
        hook_fail = [l for l in lines
                     if "HOOK-FAIL" in l or "SCR-CALL" in l and "status=error" in l]
        check("D8.hooks-no-error", not hook_fail, hook_fail[:1])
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
        group_c(scene)
    if args.only in (None, "D"):
        group_d(scene)
    print("\nCLOUDLANE-TOTAL pass=%d fail=%d" % (_pass, _fail))
    print("结果: %d 通过 / %d 失败" % (_pass, _fail))
    return 1 if _fail else 0


if __name__ == "__main__":
    sys.exit(main())
