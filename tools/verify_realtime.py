#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""实时时间单位 + 判定框（P0-3，2026-12-14）端到端验收。

验什么
======
方案文档 §4 的 P0-3：动作玩法缺的不是"回合制的替代品"，而是**时间单位与判定框**。
这一轮加的是：

  · `gameplay/Realtime` —— 冷却 / 判定框几何 / 判定窗口与去重（纯函数）；
  · `Stats` 的**秒级时钟**（`duration` / `tickInterval` / `tickTime(dt)`），
    与回合制**并存**而不是取代它；
  · `scene/RealtimeRuntime` —— 每帧推进 + 判定框重叠结算（伤害走
    `GameplayRuntime::damage()`）；
  · `ecs::RealtimeComponent` / `ecs::HurtboxComponent` + 序列化往返；
  · 脚本动词六件（`cooldownStart` / `cooldownReady` / `cooldownLeft` /
    `cooldownTotal` / `hitStart` / `hitStop`）。

五组
====
A 纯函数：`--selftest gameplay` 的 R/S/T 组 33 条（冷却 / 判定框 / 秒级状态）。
B 端到端命中 + 冷却：脚本调 `hitStart`，`GP-DAMAGE` 出现且**只有一条**
  （Once 去重 —— 第二刀砍不到人这条 bug 只有在"持续开着窗"时才会露）。
C 无敌帧：目标带 `invulnerable`（秒级）。前 1 秒不该掉血、之后该掉 ——
  **无敌时不记去重**这条设计只有这一组能钉住（记了的话 `winHits` 恒为 0）。
D 缺玩法组件的受击体：命中了却无处结算 → `RT-HIT-NOGAMEPLAY` 必须出现
  （静默的症状是"砍中了没反应"，而真正原因是受击体缺玩法组件）。
E 存档往返：冷却 `left`/`total`、秒级状态的定义与进度、判定框规格 ——
  其中 `cooldownTotal` 是唯一能验"读档后读条不变 1/1"的入口。

⚠ 纪律：不改任何既有 verify_*.py 的判据。GUI 脚本必须串行跑。
⚠ `--only X` 时**每个组自己 write_probe()** —— 上一组结尾会把探针删掉。
⚠ Debug 的 `Editor.exe` 当前链不出来（GNU ld 在 1,167,304 个输入节规模下
  静默崩溃，见 `docs/behavior_tree_2026-12-14.md` §8.1），所以编辑器组默认
  走 `build-rel/bin/Editor.exe`（与 `verify_behavior_tree.py` 同一条回退）。

用法：
    python tools/verify_realtime.py
    python tools/verify_realtime.py --only AB
"""

import argparse
import json
import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)

import verify_flags as F  # noqa: E402

BIN = F.BIN
ASSETS = F.ASSETS
SRC_SCENE = F.SRC_SCENE

# 与 `verify_behavior_tree.py` 同一条回退：Debug 的 Editor.exe 链不出来时
# 自动退到 build-rel。⚠ 只重定向编辑器 / 夹具目录；`--selftest gameplay`
# （A 组）**仍然走 Debug 的 Game.exe** —— 那是纯 CPU 自检，不需要编辑器。
_ED_BIN = os.environ.get("VENN_EDITOR_BIN")
if not _ED_BIN:
    _dbg = F.EDITOR
    try:
        with open(_dbg, "rb") as f:
            _ok = f.read(2) == b"MZ"
    except OSError:
        _ok = False
    if not _ok:
        # ⚠ `F.BIN` 是 `<repo>/build/bin` → 上一级是 `<repo>/build` → 再上一级
        #   才是 `<repo>`。用 `HERE` 推会多退一层（`tools/` 的父是 `<repo>`，
        #   再父就跑到仓库外面去了）。
        _alt = os.path.join(os.path.dirname(os.path.dirname(F.BIN)),
                            "build-rel", "bin")
        if os.path.isfile(os.path.join(_alt, "Editor.exe")):
            _ED_BIN = _alt
            print("[info] Debug Editor.exe 不可用 → 回退到 %s" % _alt)
        else:
            print("[警告] Debug 与 build-rel 的 Editor.exe 都不可用，B~E 组会失败")

if _ED_BIN:
    BIN = F.BIN = _ED_BIN
    F.EDITOR = os.path.join(_ED_BIN, "Editor.exe")
    ASSETS = F.ASSETS = os.path.join(_ED_BIN, "assets")
    SRC_SCENE = F.SRC_SCENE = os.path.join(
        ASSETS, "scenes", "levels", "script_demo.json")

SCENE_REL = "scenes/_rt_probe.json"
VKS_REL = "scripts/_rt_probe.vks"

results = []


def check(name, ok, detail=""):
    results.append((name, bool(ok), detail))
    print("[%s] %s  %s" % ("PASS" if ok else "FAIL", name, detail))


def lines_of(tap):
    return F.snap(tap) if tap else []


# ---------------------------------------------------------------- 夹具

# B 组：开冷却 → 激活判定框 → 等 1.5 秒（跨过遥测的 1 秒节流）→ 读回剩余。
#
# ⚠ 判定框 `end = 0`（不自动结束），所以 `wait` 期间**每一帧都在判定**。
#   Once 去重必须让它只打一下 —— 如果去重没生效，`GP-DAMAGE` 会刷十几条，
#   而"只打一下"正是这条判据在钉的东西。
PROBE_B = """\
# _rt_probe.vks —— P0-3 实时验收夹具（**不是资产**，跑完由本脚本删掉）
on start {
    print(cooldownReady("dash"))
    print(cooldownStart("dash", 2.0))
    print(cooldownReady("dash"))
    print(hitStart("slash"))
    wait(1.5)
    print(cooldownLeft("dash"))
    print(cooldownTotal("dash"))
}
"""

# E 组：只读回，不改任何东西（验"读档后值原样"）。
PROBE_E = """\
on start {
    print(cooldownLeft("dash"))
    print(cooldownTotal("dash"))
    print(cooldownReady("dash"))
}
"""


def unit(name, pos, team, hp=100.0, gameplay=True, hurtbox=True,
         realtime=None, statuses=None, script=None):
    e = {
        "name": name,
        "transform": {"position": list(pos), "rotation": [0.0, 0.0, 0.0],
                      "scale": [1.0, 1.0, 1.0]},
    }
    if gameplay:
        g = {
            "speed": 100.0,
            "gauge": 0.0,
            "team": team,
            "attrs": [{"n": "hp", "b": hp, "min": 0.0, "max": 100.0}],
        }
        if statuses:
            g["statuses"] = statuses
        e["gameplay"] = g
    if hurtbox:
        e["hurtbox"] = {"shape": "sphere", "radius": 0.5}
    if realtime is not None:
        e["realtime"] = realtime
    if script:
        e["script"] = {"path": script}
    return e


def slash_hitbox(dmg=12.0):
    return {
        "id": "slash",
        "shape": "sphere",
        "radius": 1.5,
        "dmg": dmg,
        "start": 0.0,
        "end": 0.0,          # 0 = 不自动结束（一直判定到 hitStop）
        "repeat": "once",
        "hostile": True,
    }


def write_probe(src, entities):
    os.makedirs(os.path.dirname(os.path.join(ASSETS, VKS_REL)), exist_ok=True)
    with open(os.path.join(ASSETS, VKS_REL), "w", encoding="utf-8",
              newline="\n") as f:
        f.write(src)

    with open(SRC_SCENE, "r", encoding="utf-8") as f:
        demo = json.load(f)
    scene = {
        "version": demo.get("version", 1),
        "generator": "verify_realtime.py",
        "camera": demo.get("camera", {}),
        "light": demo.get("light", {}),
        "physics": demo.get("physics", {}),
        "entities": entities,
    }
    out = os.path.join(ASSETS, SCENE_REL)
    os.makedirs(os.path.dirname(out), exist_ok=True)
    with open(out, "w", encoding="utf-8") as f:
        json.dump(scene, f, ensure_ascii=False, indent=1)


def remove_probe():
    for rel in (SCENE_REL, VKS_REL):
        p = os.path.join(ASSETS, rel)
        try:
            if os.path.isfile(p):
                os.remove(p)
        except Exception:                                      # noqa: BLE001
            pass


def run_probe(play=True, wait_secs=80.0, wait_tag="SCENE-RT"):
    proc, hwnd, tap = F.run_editor(
        panel="gameplay", scene=SCENE_REL, console_cmd="",
        play=play, wait_tag=wait_tag, wait_secs=wait_secs,
        env_extra={"MYVK_LOG_SCRIPT_PRINT": "1"})
    ok = bool(hwnd)
    lines = lines_of(tap) if hwnd else []
    F.close(proc)
    remove_probe()
    return (lines if ok else None)


def prints(lines):
    vals = []
    for l in lines:
        if "VKS-PRINT " not in l:
            continue
        t = l.rsplit(": ", 1)[-1].strip()
        if re.fullmatch(r"-?\d+(\.\d+)?", t) or t in ("true", "false"):
            vals.append(t)
    return vals


def num(v):
    try:
        return float(v)
    except (TypeError, ValueError):
        return None


def truthy(v):
    return v == "true" or (num(v) is not None and num(v) >= 1.0)


def falsy(v):
    return v == "false" or (num(v) is not None and num(v) == 0.0)


def rt_telemetry(lines):
    """取最后一条 `EDITOR-RT` / `GAME-RT` 遥测。"""
    last = None
    for l in lines:
        if "EDITOR-RT tick" in l or "GAME-RT tick" in l:
            last = l
    return last


def stat_of(line, key):
    if not line:
        return None
    m = re.search(r"\b%s=(\d+)" % re.escape(key), line)
    return int(m.group(1)) if m else None


# ---------------------------------------------------------------- A

def group_a():
    print("\n-- A · 纯函数自检（R/S/T 组）--")
    out = F.run_game_selftest("gameplay")
    m = [l for l in out.splitlines() if "GAMEPLAY-TOTAL " in l]
    check("[A] GAMEPLAY-TOTAL 出现", len(m) == 1, m[:1])
    if not m:
        return
    check("[A] 自检全绿", "fail=0" in m[0], m[0])

    # 逐条点名：整组红的时候能立刻知道是哪一类。
    for key, why in (
        ("R1.start-blocks", "开冷却后不可用"),
        ("R2.tick-expires", "推进到期"),
        ("R3.unknown-is-ready", "没登记的 id 也 ready（与 has 可区分）"),
        ("R4.zero-clears", "seconds<=0 = 重置冷却"),
        ("R5.override-not-accumulate", "覆盖不是累加"),
        ("R6.restore-keeps-duration", "读档不覆盖总时长（读条不变 1/1）"),
        ("R7.framerate-independent", "冷却帧率无关"),
        ("R8.nonpositive-dt-noop", "dt<=0 不推进"),
        ("R9.deterministic-order", "顺序确定"),
        ("S1.sphere-sphere", "球-球"),
        ("S2.capsule-parallel", "平行胶囊"),
        ("S3.capsule-cross", "交叉胶囊"),
        ("S4.degenerate-no-nan", "退化胶囊不产生 NaN"),
        ("S5.parallel-no-nan", "平行线段不产生 NaN"),
        ("S6a.nan-never-hits", "NaN 形状永不命中"),
        ("S6b.zero-radius-is-a-point", "半径 0 = 一个点"),
        ("S7a.scale-applies", "缩放放大判定框"),
        ("S7b.rotation-turns-axis", "旋转转向"),
        ("S7c.axis-uses-column", "轴长取第 2 列（不是第 2 行）"),
        ("S8.window", "判定窗口（前摇 / 到期 / 不自动结束）"),
        ("S9.dedupe-once", "Once 去重 + reset 后重新可打"),
        ("S10.dedupe-interval", "Interval 去重"),
        ("S11.inactive-closed", "未激活不开窗"),
        ("T1.realtime-status-shape", "实时状态形状"),
        ("T2.seconds-expire", "秒级到期移除"),
        ("T3.clocks-independent", "两个时钟互不干扰"),
        ("T4.dot-framerate-independent", "跳伤帧率无关（while 不是 if）"),
        ("T5.expiring-tick-still-dots", "到期那一跳照常结算"),
        ("T6.refresh-extends-seconds", "Refresh 刷新秒数"),
        ("T7.restore-keeps-progress", "读档原样恢复秒数与累加器"),
        ("T8.turn-dot-not-eaten-by-time", "回合制 dot 不被实时吃掉"),
        ("T9.nonpositive-dt-noop", "dt<=0 不推进"),
        ("T10.dot-clamp-no-debt", "跳伤上限且不欠账"),
    ):
        hit = [l for l in out.splitlines() if ("GAMEPLAY-TEST " + key) in l]
        check("[A] " + key + "（" + why + "）",
              bool(hit) and "result=PASS" in hit[0], hit[:1])


# ---------------------------------------------------------------- B

def group_b():
    print("\n-- B · 端到端命中 + 冷却 --")
    att = unit("RtAttacker", (0.0, 0.0, 0.0), 0, hurtbox=True,
               realtime={"enabled": True, "hitboxes": [slash_hitbox()]},
               script=VKS_REL)
    tgt = unit("RtTarget", (1.0, 0.0, 0.0), 1)
    write_probe(PROBE_B, [att, tgt])

    lines = run_probe()
    check("[B] 编辑器窗口起来了", lines is not None)
    if lines is None:
        return
    joined = "\n".join(lines)
    vals = prints(lines)

    check("[B] 脚本打出 6 个数", len(vals) == 6, vals[:8])
    if len(vals) == 6:
        check("[B] 没登记的冷却也是 ready", truthy(vals[0]), vals[0])
        check("[B] cooldownStart 返回 true", truthy(vals[1]), vals[1])
        check("[B] 开了冷却之后不 ready", falsy(vals[2]), vals[2])
        check("[B] hitStart 返回 true", truthy(vals[3]), vals[3])
        left = num(vals[4])
        # 2.0 秒冷却、等 1.5 秒 → 剩约 0.5。容差给 0.25：Play 的固定步长与
        # 脚本 `wait` 的粒度会让它偏几帧，钉死 0.5 只会变成一条噪声判据。
        check("[B] 冷却按秒推进（剩约 0.5）",
              left is not None and abs(left - 0.5) <= 0.25, vals[4])
        check("[B] 总时长没被覆盖", num(vals[5]) == 2.0, vals[5])

    # ★ 伤害：判定框一直开着，但 Once 去重必须让它**只打一下**。
    dmgs = [l for l in lines if "GP-DAMAGE " in l]
    check("[B] 伤害结算了", len(dmgs) >= 1, dmgs[:2])
    check("[B] Once 去重：持续开着窗也只打一下", len(dmgs) == 1,
          "GP-DAMAGE 条数=%d" % len(dmgs))

    tel = rt_telemetry(lines)
    check("[B] 实时遥测出现", tel is not None, joined[-600:])
    if tel:
        check("[B] 窗口累计 winHits>=1", (stat_of(tel, "winHits") or 0) >= 1, tel)
        check("[B] 窗口累计 winOverlaps>=1",
              (stat_of(tel, "winOverlaps") or 0) >= 1, tel)


# ---------------------------------------------------------------- C

def group_c():
    print("\n-- C · 无敌帧（秒级状态）不记去重 --")
    att = unit("RtAttacker", (0.0, 0.0, 0.0), 0,
               realtime={"enabled": True, "hitboxes": [slash_hitbox()]},
               script=VKS_REL)
    # 目标带 1 秒无敌（秒级状态：`dur` / `secLeft`）。
    tgt = unit("RtTarget", (1.0, 0.0, 0.0), 1, statuses=[{
        "id": "invulnerable", "turns": 1, "stacks": 1, "max": 1,
        "rule": "refresh", "dur": 1.0, "secLeft": 1.0,
    }])
    # ⚠ `wait(4.0)` 而不是刚好 2.0：实测编辑器的 simDt 很细（约 0.0026），
    #   1 秒无敌要到第 391 帧才到期 —— 余量太小的话命中会落在"最后一帧"，
    #   换成 `wait(2.0)` 时判据随时会因为时序抖一下而假红。
    src = """\
on start {
    print(hitStart("slash"))
    wait(4.0)
    print(cooldownReady("dash"))
}
"""
    write_probe(src, [att, tgt])
    lines = run_probe()
    check("[C] 编辑器窗口起来了", lines is not None)
    if lines is None:
        return
    joined = "\n".join(lines)

    tel = rt_telemetry(lines)
    check("[C] 实时遥测出现", tel is not None, joined[-600:])
    if tel:
        inv = stat_of(tel, "winInvuln") or 0
        hits = stat_of(tel, "winHits") or 0
        # ★ 两条同时成立才是这条设计：无敌期间被跳过（且**不记去重**），
        #   无敌到期后同一刀才真的打中。实现若把无敌记进去重表，`winHits`
        #   会恒为 0 —— 症状是"砍中了不掉血"，而日志一行错都没有。
        check("[C] 无敌期间被跳过", inv >= 1, "winInvuln=%d" % inv)
        check("[C] 无敌到期后同一刀打中（没被去重吃掉）", hits >= 1,
              "winHits=%d winInvuln=%d" % (hits, inv))

    dmgs = [l for l in lines if "GP-DAMAGE " in l]
    check("[C] 伤害结算了（且只有一下）", len(dmgs) == 1,
          "GP-DAMAGE 条数=%d" % len(dmgs))


# ---------------------------------------------------------------- D

def group_d():
    print("\n-- D · 缺玩法组件的受击体不静默 --")
    att = unit("RtAttacker", (0.0, 0.0, 0.0), 0,
               realtime={"enabled": True, "hitboxes": [slash_hitbox()]},
               script=VKS_REL)
    # 只有受击体、没有玩法组件 → 命中了也无处结算。
    dummy = unit("RtDummy", (1.0, 0.0, 0.0), 1, gameplay=False)
    src = """\
on start {
    print(hitStart("slash"))
    wait(1.5)
    print(cooldownReady("dash"))
}
"""
    write_probe(src, [att, dummy])
    lines = run_probe()
    check("[D] 编辑器窗口起来了", lines is not None)
    if lines is None:
        return
    joined = "\n".join(lines)

    nogp = [l for l in lines if "RT-HIT-NOGAMEPLAY" in l]
    check("[D] 命中无处结算时喊出来了", len(nogp) >= 1, nogp[:1])
    tel = rt_telemetry(lines)
    if tel:
        check("[D] 窗口累计 winNoGp>=1",
              (stat_of(tel, "winNoGp") or 0) >= 1, tel)
    # 目标没有玩法组件 → 一条伤害都不该有（否则就是凭空造了个玩法单位）。
    dmgs = [l for l in lines if "GP-DAMAGE " in l]
    check("[D] 没有凭空结算伤害", len(dmgs) == 0,
          "GP-DAMAGE 条数=%d" % len(dmgs))


# ---------------------------------------------------------------- E

def group_e():
    print("\n-- E · 存档往返（冷却 / 判定框 / 秒级状态）--")
    att = unit("RtAttacker", (0.0, 0.0, 0.0), 0,
               realtime={
                   "enabled": True,
                   # ⚠ `left` 与 `total` 都写 —— 只存 `left` 的话读档后读条
                   #   会变成 `left/left`，而 UI 上看不出任何错。
                   "cooldowns": [{"id": "dash", "left": 1.2, "total": 2.0}],
                   "hitboxes": [slash_hitbox(dmg=7.0)],
               },
               script=VKS_REL)
    # 目标带一个"定义 + 进度"都要存的秒级状态。
    tgt = unit("RtTarget", (1.0, 0.0, 0.0), 1, statuses=[{
        "id": "burn", "turns": 1, "stacks": 1, "max": 1, "rule": "refresh",
        "dot": 3.0, "dotAttr": "hp",
        "dur": 5.0, "tickInt": 1.0, "secLeft": 1.25, "tickAcc": 0.6,
    }])
    write_probe(PROBE_E, [att, tgt])
    lines = run_probe(wait_tag="SCENE-RT")
    check("[E] 编辑器窗口起来了", lines is not None)
    if lines is None:
        return
    joined = "\n".join(lines)

    m = re.search(r"SCENE-RT entity=\d+ cooldowns=(\d+) hitboxes=(\d+) "
                  r"enabled=(\d+) ok=1", joined)
    check("[E] 读端报出 realtime 块", bool(m), joined[-800:])
    if m:
        check("[E] 读端冷却 1 条", int(m.group(1)) == 1, m.group(1))
        check("[E] 读端判定框 1 条", int(m.group(2)) == 1, m.group(2))

    hb = [l for l in lines if "SCENE-HURTBOX " in l and "ok=1" in l]
    check("[E] 读端报出 hurtbox 块", len(hb) >= 2, hb[:2])

    vals = prints(lines)
    check("[E] 脚本打出 3 个数", len(vals) == 3, vals[:5])
    if len(vals) == 3:
        # ⚠ 脚本在 `tickRealtime` **之前**跑（同一帧内），所以读到的是
        #   读档后的原值 —— 推进过哪怕一帧就不是 1.2 了。
        check("[E] 读档后冷却剩余原样（1.2）",
              num(vals[0]) is not None and abs(num(vals[0]) - 1.2) < 1e-3,
              vals[0])
        check("[E] 读档后总时长没被覆盖（2.0，不是 1.2）",
              num(vals[1]) is not None and abs(num(vals[1]) - 2.0) < 1e-3,
              vals[1])
        check("[E] 读档后不 ready", falsy(vals[2]), vals[2])

    # 秒级状态：读端必须**真的读到状态**（只看 `SCENE-GAMEPLAY` 出现过太弱
    #   —— 那一行无论如何都会打；真正要防的是"状态被当成坏档丢掉"，而丢掉时
    #   `statuses=0`）。
    # ⚠ 场景里有两个带玩法组件的实体（攻击者 statuses=0、目标 statuses=1），
    #   所以必须**扫全部**而不是取第一条 —— 取第一条会永远红在攻击者身上。
    found = re.findall(r"SCENE-GAMEPLAY entity=\d+ attrs=\d+ statuses=(\d+)", joined)
    check("[E] 秒级状态读进来了（没被当成坏档丢掉）",
          any(int(x) >= 1 for x in found),
          "statuses=%s" % (found or joined[-300:]))


# ---------------------------------------------------------------- main

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--only", default="ABCDE")
    args = ap.parse_args()

    groups = {"A": group_a, "B": group_b, "C": group_c,
              "D": group_d, "E": group_e}
    for k in args.only:
        if k in groups:
            groups[k]()

    ok = sum(1 for _, o, _ in results if o)
    bad = len(results) - ok
    print("\nRT-VERIFY 结果 pass=%d fail=%d" % (ok, bad))
    return 0 if bad == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
