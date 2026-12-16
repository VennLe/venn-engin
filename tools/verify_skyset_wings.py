#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""《星蚀浮岛》翼两态验收（CHARACTER.md §3/§5 阶段③）。

主角背上的蜻蜓膜翼 = 滑翔能力的具象化：
  未解锁 → 收拢·灰褐（wing_locked）
  解锁/飞行 → 展开·琥珀（wing_glide）

四组：
  A 静态资产契约（三命名 mesh GLB / 出厂配置 / 调用点各就各位 / 让位逻辑在）
  B 引擎自检（--selftest wings：分组 / 幂等 / 归属隔离 / owner-no-see 让位）
  C 编辑器端到端（起始岛：出生收拢灰褐 → 三颗星晶解锁 → 展开琥珀）
  D 云海航道（编辑器出生即展开；Game.exe 未点击视口 = 未起飞，锚点恰一条）

⚠ GUI 组严格串行，一次一个编辑器；`base_env()` 会清掉所有 MYVK_*。
"""
import argparse
import glob
import json
import os
import re
import struct
import subprocess
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import verify_flags as F  # noqa: E402

START_ISLAND = "scenes/skyset_start_island.json"
CLOUDLANE = "scenes/skyset_cloudlane.json"
PROBE_REL = "scenes/_skyset_wings_probe.json"
MODEL_REL = "models/characters/skyset_boy.glb"
UNLOCK_FLAG = "sky.glider.unlocked"
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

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


def read_glb(path):
    """纯手解析 GLB：返回 (json, bin chunk)。"""
    with open(path, "rb") as f:
        data = f.read()
    if data[:4] != b"glTF" or struct.unpack_from("<I", data, 4)[0] != 2:
        return None, None
    off = 12
    js = bins = None
    while off < len(data):
        clen, ctype = struct.unpack_from("<II", data, off)
        chunk = data[off + 8:off + 8 + clen]
        if ctype == 0x4E4F534A:
            js = json.loads(chunk)
        elif ctype == 0x004E4942:
            bins = chunk
        off += 8 + clen
    return js, bins


# ---------------------------------------------------------------- A
def group_a():
    print("\n-- A · 静态资产契约 --")
    glb = src_path(MODEL_REL)
    check("A1.glb-exists", os.path.isfile(glb), MODEL_REL)
    if not os.path.isfile(glb):
        return
    js, _ = read_glb(glb)
    check("A2.glb-valid", js is not None, "")
    if js is None:
        return

    names = [m.get("name") for m in js.get("meshes", [])]
    counts = {m.get("name"): len(m.get("primitives", []))
              for m in js.get("meshes", [])}
    check("A3.three-named-meshes",
          names == ["skyset_boy", "wing_locked", "wing_glide"],
          "meshes=%s" % names)
    check("A4.prim-counts-30/8/8",
          counts.get("skyset_boy") == 30 and counts.get("wing_locked") == 8
          and counts.get("wing_glide") == 8, str(counts))

    mats = [m.get("name", "") for m in js.get("materials", [])]
    check("A5.locked-membrane-gray", "SKYSET_BOY_WINGMEM" in mats,
          "mats=%d" % len(mats))
    check("A6.awake-membrane-amber", "SKYSET_BOY_WINGMEM_AWAKE" in mats, "")

    # 展开翼不得抬高装配包围盒（glTF y ≤ 1.40 < 身高 1.60，胶囊不变）
    js_node = js.get("nodes", [])
    check("A7.three-nodes", len(js_node) == 3, "nodes=%d" % len(js_node))

    gj = read_json(src_path("game.json"))
    check("A8.factory-model-skyset-boy",
          gj.get("player", {}).get("model") == MODEL_REL,
          str(gj.get("player", {}).get("model")))

    old = src_path("models/characters/skyset_boy_glide.glb")
    check("A9.standalone-glide-glb-removed", not os.path.isfile(old), "")

    # 调用点各就各位（漂移 = 某个宿主不再摆翼态）
    expect = {
        "editor/EditorApp.cpp": 1,          # runPlayers 逐帧
        "editor/EditorScene.cpp": 1,        # bind 后（rig pass 之后）
        "runtime/PlayerController.cpp": 1,  # attach 视角装配后
        "runtime/RuntimeApp.cpp": 1,        # simulate（update 之后）
    }
    for rel, n in expect.items():
        txt = open(os.path.join(ROOT, rel), "r", encoding="utf-8").read()
        got = txt.count("character::updateWingVariants(")
        check("A10.callsite-%s" % os.path.basename(rel), got == n,
              "found=%d expect=%d" % (got, n))

    wv = open(os.path.join(ROOT, "engine/character/WingVariants.cpp"),
              "r", encoding="utf-8").read()
    check("A11.owner-no-see-defer", "hideBodyFirstPerson" in wv, "")
    check("A12.anchor-has-counts",
          "lockedVis" in wv and "glideVis" in wv, "")
    check("A13.helper-module-exists",
          os.path.isfile(os.path.join(ROOT, "engine/character/WingVariants.h")),
          "")


# ---------------------------------------------------------------- B
def group_b():
    print("\n-- B · 引擎自检（--selftest wings）--")
    out = F.run_game_selftest("wings")
    total = next((l for l in out.splitlines() if "CHARW-TOTAL" in l), "")
    check("B1.selftest-ran", bool(total), total[:80])
    m = re.search(r"pass=(\d+) fail=(\d+)", total)
    check("B2.selftest-18/0", bool(m) and m.group(2) == "0" and
          int(m.group(1)) >= 18, total[:80])


# ---------------------------------------------------------------- C
def group_c():
    print("\n-- C · 编辑器端到端：出生收拢 → 解锁展开 --")
    sp = src_path(START_ISLAND)
    if not os.path.isfile(sp):
        check("C0.scene-exists", False, START_ISLAND)
        return
    probe = json.loads(json.dumps(read_json(sp)))
    spawn = None
    for e in probe["entities"]:
        if e.get("name") == "GameStart":
            spawn = e["transform"]["position"]
    check("C0.spawn-found", spawn is not None, str(spawn))
    if spawn is None:
        return
    # 三颗星晶挪到出生点脚边（auto 交互球出生即命中 → 旗标链 → 解锁）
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

    proc, hwnd, tap = F.run_editor(
        panel="gameplay", scene=PROBE_REL, console_cmd="",
        play=True, wait_tag="name=%s" % UNLOCK_FLAG, wait_secs=60,
        env_extra={"MYVK_LOG_FLAGS": "1"})
    lines = F.snap(tap) if hwnd else []
    try:
        check("C1.editor-started", bool(hwnd), "")
        if not hwnd:
            return
        wings = [l for l in lines if "CHAR-WINGS" in l]
        locked = [l for l in wings if "flying=0" in l]
        glide = [l for l in wings if "flying=1" in l]
        check("C2.spawn-locked-anchor", len(locked) >= 1, "n=%d" % len(locked))
        check("C3.spawn-state-8/0",
              any("locked=8/8 glide=0/8" in l for l in locked),
              locked[0][:110] if locked else "missing")
        check("C4.unlock-glide-anchor", len(glide) >= 1, "n=%d" % len(glide))
        check("C5.glide-state-0/8",
              any("locked=0/8 glide=8/8" in l for l in glide),
              glide[0][:110] if glide else "missing")
        check("C6.no-fight-at-spawn", len(locked) == 1,
              "flying=0 锚点恰 1 条（视角装具不再抢）")
        flag = [l for l in lines if "EDITOR-FLAG set" in l
                and ("name=%s " % UNLOCK_FLAG) in l and "value=1.0000" in l]
        check("C7.unlock-flag-by-script",
              bool(flag) and any("writer=script:" in l for l in flag),
              flag[:1])
        check("C8.flight-gate-opened",
              any("EDIT-FLIGHT begin" in l for l in lines), "")
    finally:
        F.close(proc)


# ---------------------------------------------------------------- D
def newest_runtime_log():
    logdir = os.path.join(os.environ.get("LOCALAPPDATA", ""), "Venn", "venn",
                          "logs")
    logs = sorted(glob.glob(os.path.join(logdir, "runtime-*.log")),
                  key=os.path.getmtime)
    return logs[-1] if logs else None


def group_d():
    print("\n-- D · 云海航道：出生即展开 / Game.exe 未起飞语义 --")

    # D 编辑器：旗标为空 = 恒可飞，第一帧就该展开翼
    proc, hwnd, tap = F.run_editor(
        panel="gameplay", scene=CLOUDLANE, console_cmd="",
        play=True, wait_tag="EDIT-FLIGHT begin", wait_secs=20)
    lines = F.snap(tap) if hwnd else []
    try:
        check("D1.editor-started", bool(hwnd), "")
        if hwnd:
            wings = [l for l in lines if "CHAR-WINGS" in l]
            glide = [l for l in wings if "flying=1" in l and
                     "locked=0/8 glide=8/8" in l]
            check("D2.spawn-glide-wings", len(glide) >= 1,
                  glide[0][:110] if glide else "missing")
    finally:
        F.close(proc)

    # Game.exe：未点击视口 = 玩家未起飞（P5 鼠标门）→ 翼保持收拢，
    # 且启动序列恰一条 CHAR-WINGS（attach 摆态，帧 1 幂等不再打）。
    before = newest_runtime_log()
    env = F.base_env()
    exe = F.resolve_game()
    proc = subprocess.Popen([exe, "--scene", "scenes/skyset_cloudlane.json"],
                            cwd=F.BIN, env=env,
                            stdout=subprocess.DEVNULL,
                            stderr=subprocess.DEVNULL)
    time.sleep(7.0)
    subprocess.run(["taskkill", "/F", "/IM", "Game.exe"],
                   capture_output=True)
    time.sleep(1.0)
    after = newest_runtime_log()
    check("D3.game-log-written", after is not None and after != before,
          os.path.basename(after) if after else "none")
    if after and after != before:
        log = open(after, "r", encoding="utf-8", errors="replace").read()
        wings = [l for l in log.splitlines() if "CHAR-WINGS" in l]
        check("D4.exactly-one-anchor", len(wings) == 1,
              "n=%d" % len(wings))
        check("D5.locked-before-capture",
              len(wings) == 1 and "flying=0" in wings[0] and
              "locked=8/8 glide=0/8" in wings[0],
              wings[0][:110] if wings else "missing")
        check("D6.model-bound-46",
              "MODEL-INSTANCE path=models/characters/skyset_boy.glb" in log
              and "meshes=46" in log, "")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--only", default="")
    a = ap.parse_args()
    groups = {"a": group_a, "b": group_b, "c": group_c, "d": group_d}
    order = a.only.lower() or "abcd"
    for g in order:
        groups[g]()
    print("\n== 翼两态验收 PASS %d / FAIL %d ==" % (_pass, _fail))
    sys.exit(1 if _fail else 0)


if __name__ == "__main__":
    main()
