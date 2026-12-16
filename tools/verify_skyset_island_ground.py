#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""verify_skyset_island_ground —— 岛面圆盘地面（浮岛站得住、岛缘会掉落）。

背景：星蚀浮岛纵切片曾用 physics.groundPlane=true 撑住玩家 —— "走出岛缘
仍站在隐形地面"，浮岛的世界观被无限平面打穿。本轮把地面换成
MeshPrimitive::Island 实体导出的**顶面圆盘**（engine/physics/IslandGround），
场景关掉 groundPlane。

四组验收：
  A 静态契约  —— 两份 skyset 场景 groundPlane=false、有岛图元、出生点在岛上。
  B 引擎自检  —— --selftest island（纯查询）、--selftest character（G 组
                贴地竞争）、--selftest componentschema（硬编码欠账清账）。
  C 站立探针  —— 出生在岛上、静止 6 秒：winEnters>=1 且 winExits==0
                （顶部体积一直"在里面"，人没掉下去）。
  D 掉落探针  —— 出生在岛外（旧实现会站隐形地面）：掉进岛下 60 m 的
                FellZone（winFired>=1）—— 无限地面确实没了。

探针判定用的是交互遥测（EDITOR-IA 的窗口累计 win*），不新增遥测：
交互体在两宿主本来就是"位置传感器"（见云海航道的决定性探针）。
"""
import json
import os
import re
import subprocess
import sys
import time

TOOLS = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, TOOLS)
import verify_flags as F  # noqa: E402

BIN = F.BIN
GAME = os.path.join(BIN, "Game.exe")
EDITOR = os.path.join(BIN, "Editor.exe")

_pass = 0
_fail = 0


def check(name, ok, detail=""):
    global _pass, _fail
    if ok:
        _pass += 1
        print("ISLANDGROUND pass %s%s%s" % (name, " — " if detail else "", detail))
    else:
        _fail += 1
        print("ISLANDGROUND FAIL %s%s%s" % (name, " — " if detail else "", detail))


def run_selftest(exe, suite, total_tag):
    try:
        p = subprocess.run([exe, "--selftest", suite], cwd=BIN,
                           capture_output=True, text=True, encoding="utf-8",
                           errors="replace", timeout=300)
    except Exception as exc:  # noqa: BLE001
        return False, -1, "spawn: %s" % exc
    text = (p.stdout or "") + (p.stderr or "")
    m = re.search(r"%s pass=(\d+) fail=(\d+)" % total_tag, text)
    if not m:
        return False, -1, "no total line"
    fail = int(m.group(2))
    return fail == 0 and p.returncode == 0, fail, "fail=%d" % fail


def last_ia(lines):
    return next((l for l in reversed(lines) if "EDITOR-IA " in l), "")


def ia_counter(line, key):
    m = re.search(r"%s=(\d+)" % key, line)
    return int(m.group(1)) if m else -1


def build_probe(name, spawn, zone_pos, zone_radius, flag):
    """从起始浮岛场景裁一个最小探针：岛 + 出生点 + 一个交互体传感器。"""
    src = os.path.join(F.ASSETS, "scenes", "skyset_start_island.json")
    d = json.load(open(src, encoding="utf-8"))
    island = next(e for e in d["entities"]
                  if (e.get("primitive") or {}).get("kind") == "island")
    out = {
        "physics": d.get("physics", {}),
        "light": d.get("light", {}),
        "environment": d.get("environment", {}),
        "camera": d.get("camera", {}),
        "entities": [island],
    }
    gs = None
    src_full = json.load(open(src, encoding="utf-8"))
    for e in src_full["entities"]:
        if e.get("name") == "GameStart":
            gs = json.loads(json.dumps(e))
    if gs is None:
        gs = {"name": "GameStart", "transform": {"position": [0.0, 0.0, 0.0]}}
    gs["transform"]["position"] = list(spawn)
    g = gs.setdefault("gameStart", {})
    g["flightEnabled"] = False           # 探针走地面路径，不进飞行分支
    out["entities"].append(gs)

    zone = {
        "name": name,
        "transform": {"position": list(zone_pos), "rotation": [0, 0, 0],
                      "scale": [1.0, 1.0, 1.0]},
        "interactable": {
            "shape": "sphere", "radius": float(zone_radius), "auto": True,
            "state": "idle", "cooldown": 0.2,
            "rules": [
                {"on": "interact", "from": "idle", "to": "hit",
                 "actions": [{"kind": "setFlag", "key": flag, "value": 1.0}]},
                {"on": "interact", "from": "hit", "to": "hit", "actions": []},
            ],
        },
    }
    out["entities"].append(zone)
    path = os.path.join(F.ASSETS, "scenes", "_probe_%s.json" % name)
    with open(path, "w", encoding="utf-8") as f:
        json.dump(out, f, ensure_ascii=False, indent=1)
    return path, "scenes/_probe_%s.json" % name


def main():
    # ---------------- A. 静态契约 ----------------
    scenes = {}
    for name in ("skyset_start_island", "skyset_cloudlane"):
        p = os.path.join(F.ASSETS, "scenes", name + ".json")
        scenes[name] = json.load(open(p, encoding="utf-8"))
    for name, d in scenes.items():
        ph = d.get("physics", {})
        check("A1.%s.groundplane-off" % name, ph.get("groundPlane") is False,
              "groundPlane=%s" % ph.get("groundPlane"))
        islands = [e for e in d["entities"]
                   if (e.get("primitive") or {}).get("kind") == "island"]
        check("A2.%s.islands" % name, len(islands) >= 1,
              "n=%d" % len(islands))
    gs = next(e for e in scenes["skyset_start_island"]["entities"]
              if e.get("name") == "GameStart")
    gz = float(gs["transform"]["position"][2])
    check("A3.gamestart-on-island-top", abs(gz - 0.0) < 0.51, "z=%.2f" % gz)
    # build/bin 的拷贝与源一致（资产忘拷 = 验证全对但游戏里是旧场景）
    for name in scenes:
        src = os.path.join(F.ASSETS, "scenes", name + ".json")
        binp = os.path.join(BIN, "assets", "scenes", name + ".json")
        same = os.path.exists(binp) and json.load(open(src, encoding="utf-8")) == \
            json.load(open(binp, encoding="utf-8"))
        check("A4.bin-copy:%s" % name, same)

    # ---------------- B. 引擎自检 ----------------
    ok, fail, detail = run_selftest(GAME, "island", "ISLANDG-TOTAL")
    check("B1.selftest-island", ok, detail)
    ok, fail, detail = run_selftest(GAME, "character", "CHAR-TOTAL")
    check("B2.selftest-character", ok, detail)
    ok, fail, detail = run_selftest(EDITOR, "componentschema", "SCHEMA-TOTAL")
    check("B3.selftest-componentschema", ok, detail)

    # ---------------- C. 站立探针 ----------------
    # 出生在岛上（0,-14,0），头顶 0.6 m 处一个 r=1.2 的 auto 体积。
    # 静止 6 秒后：winEnters>=1 且 winFired>=1 且 **winExits==0**
    # —— "一直在里面"只有站得住才成立；圆盘失效人会掉出体积（winExits>=1）。
    probe_path, probe_ref = build_probe(
        "island_stand", (0.0, -14.0, 0.0), (0.0, -14.0, 0.6), 1.2, "sky.stand")
    proc, hwnd, tap = F.run_editor(
        panel="gameplay", scene=probe_ref, play=True,
        wait_tag="EDITOR-IA", wait_secs=30,
        env_extra={"MYVK_LOG_FLAGS": "1"})
    lines = F.snap(tap) if hwnd else []
    time.sleep(6.0)
    lines = F.snap(tap)
    try:
        ia = last_ia(lines)
        phys = next((l for l in lines if "physics: world built" in l), "")
        discs = next((l for l in lines if "PHYS-ISLAND" in l), "")
        check("C1.editor-built-discs", "islands=1" in phys and "discs=1" in discs,
              "phys=%s | %s" % (phys[-90:], discs[:60]))
        enters = ia_counter(ia, "winEnters")
        exits = ia_counter(ia, "winExits")
        fired = ia_counter(ia, "winFired")
        actors = ia_counter(ia, "actors")
        check("C2.stand-collected", actors >= 1, "actors=%d" % actors)
        check("C3.stand-entered", enters >= 1 and fired >= 1,
              "winEnters=%d winFired=%d" % (enters, fired))
        check("C4.steady-standing", exits == 0, "winExits=%d" % exits)
    finally:
        F.close(proc)
        try:
            os.remove(probe_path)
        except OSError:
            pass

    # ---------------- D. 掉落探针 ----------------
    # 出生在岛外 (110,0,2)：旧实现这里站在无限地面上；新实现没有地面，
    # 直线掉进岛下 z=-60 的 FellZone（r=30）→ winFired>=1。
    probe_path, probe_ref = build_probe(
        "island_fall", (110.0, 0.0, 2.0), (110.0, 0.0, -60.0), 30.0, "sky.fell")
    proc, hwnd, tap = F.run_editor(
        panel="gameplay", scene=probe_ref, play=True,
        wait_tag="EDITOR-IA", wait_secs=30,
        env_extra={"MYVK_LOG_FLAGS": "1"})
    lines = F.snap(tap) if hwnd else []
    time.sleep(9.0)
    lines = F.snap(tap)
    try:
        ia = last_ia(lines)
        fired = ia_counter(ia, "winFired")
        actors = ia_counter(ia, "actors")
        check("D1.fall-collected", actors >= 1, "actors=%d" % actors)
        check("D2.fell-through-no-floor", fired >= 1, "winFired=%d" % fired)
        # 旧地面若还在，人会停在 z=0 附近，永远到不了 -30 以下 —— 这条
        # 断言与 D2 互为冗余，但 D2 也可能被"出生点脚下恰好有支撑"糊过。
    finally:
        F.close(proc)
        try:
            os.remove(probe_path)
        except OSError:
            pass

    print("\nISLANDGROUND-TOTAL pass=%d fail=%d" % (_pass, _fail))
    # 回归执行器的 OK_RE/BAD_RE 只认计数式中文收尾
    print("结果: %d 通过 / %d 失败" % (_pass, _fail))
    return 0 if _fail == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
