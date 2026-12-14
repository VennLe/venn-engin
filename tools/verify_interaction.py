#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""交互骨架（P0-4，2026-12-14）+ 状态机 / 内建 tween（P1-1）验收。

验什么
======
方案文档 `docs/interaction_layer_2026-12-14.md` §3 的 P0-4：引擎的零件很齐，
缺的是"谁在什么时候碰到了什么 → 能不能 → 做什么 → 记在哪"这条链的中间层。
这一轮加的是：

  · `interaction/Interaction` —— 体积几何 / 占用差分 / 条件 / 规则 / tween（纯函数）；
  · `scene/InteractionRuntime` —— 桥：遍历实体、差分产出 Enter/Exit、按输入产出
    Interact、命中规则执行动作、推进 tween、事件总线；
  · `ecs::InteractableComponent` + 序列化往返 + `kEntityKeys` 登记；
  · 脚本四件：`interactState` / `setInteractState` / `emitEvent` / `setInteractable`。

P1-1（方案 §5）加的是：

  · `interaction::validateRules` —— 加载期把死规则挑出来（`dead-from` /
    `empty-event-name` / `empty-action-name` / `unknown-cond-op` / `shadowed` /
    `no-effect`），桥层首帧自动跑一次并打 `IA-RULE-ISSUE`；
  · 脚本内建 tween：`tweenPos / tweenRot / tweenScale / tweenStop`
    （走 `act.tweenEntity` / `act.stopTweens`，两个宿主都装）；
  · 存档统一：`state` 往返保留、`stateTime` 归零、**不恢复"开到一半"**。

四组
====
A 纯函数 + 桥层无窗口端到端：`Game.exe --selftest interaction`
  （V 体积 / D 占用差分 / C 条件 / R 规则 / S 状态机校验 / T tween + B 桥层端到端）。
B 读端：编辑器加载探针场景必须打 `SCENE-INTERACT … ok=1`
  —— 写端写了读端没读是**静默丢组件**，这一组钉的就是它。
C 宿主接线：编辑器 Play 里交互真的在跑（`EDITOR-IA` 遥测的窗口累计 > 0），
  且 autoTrigger 门在玩家出生点被进入一次就触发（**只触发一次**，
  站在里面不刷屏）。
D P1-1：编辑器 Play 里**脚本内建 tween 真的跑**（`winScriptTweens`）、
  **死规则在加载期被报出来**（`IA-RULE-ISSUE`）、非法参数没有被静默吞掉。

⚠ 纪律：不改任何既有 verify_*.py 的判据。GUI 脚本必须串行跑。
⚠ `--only X` 时**每个组自己 write_probe()** —— 上一组结尾会把探针删掉。
⚠ 二进制挑选走 `verify_flags.resolve_game()`：Debug 的 `Game.exe` 被失败的
  ld 链接写成坏文件（WinError 1392）时自动退 `build-rel/bin`；编辑器那条
  回退与 `verify_realtime.py` 相同。

用法：
    python tools/verify_interaction.py
    python tools/verify_interaction.py --only A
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

_ED_BIN = os.environ.get("VENN_EDITOR_BIN")
if not _ED_BIN:
    _dbg = F.EDITOR
    try:
        with open(_dbg, "rb") as f:
            _ok = f.read(2) == b"MZ"
    except OSError:
        _ok = False
    if not _ok:
        _alt = os.path.join(os.path.dirname(os.path.dirname(F.BIN)),
                            "build-rel", "bin")
        if os.path.isfile(os.path.join(_alt, "Editor.exe")):
            _ED_BIN = _alt
            print("[info] Debug Editor.exe 不可用 → 回退到 %s" % _alt)
        else:
            print("[警告] Debug 与 build-rel 的 Editor.exe 都不可用，B/C 组会失败")

if _ED_BIN:
    BIN = F.BIN = _ED_BIN
    F.EDITOR = os.path.join(_ED_BIN, "Editor.exe")
    ASSETS = F.ASSETS = os.path.join(_ED_BIN, "assets")
    SRC_SCENE = F.SRC_SCENE = os.path.join(
        ASSETS, "scenes", "levels", "script_demo.json")

SCENE_REL = "scenes/_ia_probe.json"
SCRIPT_REL = "scripts/_ia_tween_probe.vks"

# ⚠ `.vks` 的 `let` 只允许在顶层；块内要用就**顶层声明 + 块内普通赋值**。
#   写错了不崩不红 —— 整份脚本 not runnable、print 一行都不打。
PROBE_VKS = """\
# _ia_tween_probe.vks —— P1-1 脚本内建 tween 夹具（**不是资产**，跑完由脚本删掉）
let ticks = 0

on start {
    tweenRot(self(), vec3(0.0, 0.0, -90.0), 0.4, "outCubic")
    tweenPos(self(), vec3(0.0, 0.0, 1.5), 0.4, "linear")
    print("IA-TWEEN-START")
}

on update {
    ticks = ticks + 1
    if (ticks == 30) {
        tweenStop(self())
        print("IA-TWEEN-STOP")
    }
}
"""

results = []


def check(name, ok, detail=""):
    results.append((name, bool(ok), detail))
    print("[%s] %s  %s" % ("PASS" if ok else "FAIL", name, detail))


# ---------------------------------------------------------------- 夹具

def door_entity(name, pos, auto=True, state="closed"):
    """一扇门：竖直胶囊交互区 + 一条 interact 规则（tween + setFlag + emit）。"""
    return {
        "name": name,
        "transform": {"position": list(pos), "rotation": [0.0, 0.0, 0.0],
                      "scale": [1.0, 1.0, 1.0]},
        "interactable": {
            "shape": "capsule",
            "radius": 1.6,
            "halfHeight": 1.0,
            "prompt": "ui.prompt.door",
            "input": "Interact",
            "auto": auto,
            "state": state,
            "rules": [{
                "on": "interact",
                "from": "closed",
                "to": "open",
                "actions": [
                    {"kind": "tween", "channel": "rot", "to": [0.0, 0.0, -90.0],
                     "sec": 0.4, "ease": "outCubic"},
                    {"kind": "setFlag", "key": "door_opened", "value": 1.0},
                    {"kind": "emit", "name": "door.opened"},
                ],
            }],
        },
    }


def player_entity(pos):
    return {
        "name": "Player",
        "transform": {"position": list(pos), "rotation": [0.0, 0.0, 0.0],
                      "scale": [1.0, 1.0, 1.0]},
        "character": {"radius": 0.35, "halfHeight": 0.55},
    }


def write_probe(entities):
    with open(SRC_SCENE, "r", encoding="utf-8") as f:
        demo = json.load(f)
    scene = {
        "version": demo.get("version", 1),
        "generator": "verify_interaction.py",
        "camera": demo.get("camera", {}),
        "light": demo.get("light", {}),
        "physics": demo.get("physics", {}),
        "entities": entities,
    }
    out = os.path.join(ASSETS, SCENE_REL)
    os.makedirs(os.path.dirname(out), exist_ok=True)
    with open(out, "w", encoding="utf-8") as f:
        json.dump(scene, f, ensure_ascii=False, indent=1)


def write_script():
    out = os.path.join(ASSETS, SCRIPT_REL)
    os.makedirs(os.path.dirname(out), exist_ok=True)
    with open(out, "w", encoding="utf-8") as f:
        f.write(PROBE_VKS)


def remove_probe():
    for rel in (SCENE_REL, SCRIPT_REL):
        p = os.path.join(ASSETS, rel)
        try:
            if os.path.isfile(p):
                os.remove(p)
        except Exception:                                      # noqa: BLE001
            pass


def run_probe(play=True, wait_secs=60.0, wait_tag="SCENE-INTERACT", env_extra=None):
    proc, hwnd, tap = F.run_editor(
        panel="gameplay", scene=SCENE_REL, console_cmd="",
        play=play, wait_tag=wait_tag, wait_secs=wait_secs, env_extra=env_extra)
    ok = bool(hwnd)
    lines = F.snap(tap) if hwnd else []
    F.close(proc)
    remove_probe()
    return (lines if ok else None)


def run_probe_cmd(cmd, wait_tag, wait_secs=60.0):
    """跑一条控制台命令（**编辑态**，不 Play）。

    ⚠ `MYVK_EDITOR_CONSOLE_CMD` 一次只吃一条，所以清单 / 连线各跑一次。
    ⚠ 走**编辑态**而不是 Play：清单面板读的是加载期快照，与 Play 无关；
      而且编辑态下 `InteractionRuntime` 还没 attach，命令必须自己把名字表
      建起来（`linkIssuesOf` / `interactionWires` 里做了）。
    ⚠ **不删探针**：多条命令连着跑时，上一条跑完就删会让下一条加载到空
      场景 —— 症状是"命令打出 `IA-WIRE none` / `units=0`"，而手工单跑是对的。
      清理统一交给调用方。
    """
    proc, hwnd, tap = F.run_editor(
        panel="interaction", scene=SCENE_REL, console_cmd=cmd,
        play=False, wait_tag=wait_tag, wait_secs=wait_secs)
    ok = bool(hwnd)
    lines = F.snap(tap) if hwnd else []
    F.close(proc)
    return (lines if ok else None)


def ia_telemetry(lines):
    last = None
    for l in lines:
        if "EDITOR-IA " in l or "GAME-IA " in l:
            last = l
    return last


def stat_of(line, key):
    if not line:
        return None
    m = re.search(r"\b%s=(\d+)" % re.escape(key), line)
    return int(m.group(1)) if m else None


# ---------------------------------------------------------------- A

def group_a():
    print("\n-- A · 纯函数 + 桥层无窗口自检 --")
    # 二进制挑选统一走 `verify_flags.resolve_game()`（Debug 优先、坏了退 build-rel）。
    # 这里只补一种它不管的情况：Debug 的 exe 是**好的 PE 但版本旧**（不认识
    # `interaction` 这个新自检项）→ 用 VENN_GAME_BIN 显式指到 build-rel 再试一次。
    out = F.run_game_selftest("interaction")
    if "INTERACTION-ALL " not in out:
        alt_dir = os.path.join(os.path.dirname(os.path.dirname(F.BIN)),
                               "build-rel", "bin")
        if F._usable_exe(os.path.join(alt_dir, "Game.exe")):
            print("[info] 没有 INTERACTION-ALL → 改用 %s" % alt_dir)
            os.environ["VENN_GAME_BIN"] = alt_dir
            out = F.run_game_selftest("interaction")
            os.environ.pop("VENN_GAME_BIN", None)
        else:
            print("[警告] build-rel/bin/Game.exe 也不可用")
    m = [l for l in out.splitlines() if "INTERACTION-ALL " in l]
    check("[A] INTERACTION-ALL 出现", len(m) == 1, m[:1])
    if not m:
        return
    check("[A] 自检全绿", "fail=0" in m[0], m[0])

    # 逐条点名：整组红的时候能立刻知道是哪一类。
    for key, why in (
        ("V1a.sphere-inside", "球形交互区命中"),
        ("V2a.capsule-above", "竖直胶囊沿 Z 命中"),
        ("V3.offset-follows-entity", "offset 过完整世界矩阵"),
        ("V4.world-scale", "世界缩放放大交互区"),
        ("V5b.nan-never-overlaps", "NaN 形状永不重叠"),
        ("D3.reorder-is-not-an-event", "顺序变化不算事件（门反复开关的根因）"),
        ("D4.normalize-dedup", "占用表去重"),
        ("C2.unknown-op-is-false", "未知比较符不放行"),
        ("C3a.missing-flag-ctx-is-false", "没接旗标 = 条件不成立"),
        ("R4.first-match-wins-by-order", "多条命中取第一条"),
        ("R5a.condition-blocks", "条件不成立不命中"),
        ("R6b.event-name-differs", "事件名必须相等"),
        ("T3.zero-duration-is-instant", "零时长 tween = 立刻到位"),
        ("B2b.no-rule-is-counted", "没有规则命中必须计数"),
        ("B3a.state-changed", "按键 → 状态变化"),
        ("B4.tween-reaches-target", "tween 真的到 -90°"),
        ("B6a.event-not-dispatched-same-frame", "事件不在当帧派发"),
        ("B6b.event-dispatched-next-frame", "事件在下一帧派发"),
        ("B7.auto-trigger-is-edge-only", "autoTrigger 只在进入时触发"),
        ("B8.cooldown-blocks-repeat", "冷却挡住连按"),
        ("B9a.disabled-clears-occupancy", "关掉交互体清空占用表"),
        ("B10a.json-has-interactable-block", "存盘写出 interactable 块"),
        # ---- P1-1 ----
        ("S2.typo-state-is-dead-from", "状态名拼错 = 死规则（加载期报出）"),
        ("S8.unknown-op-is-reported", "未知比较符 / 状态条件写 >= 都被报出"),
        ("S9.shadowed-only-when-identical", "同触发 + 同条件才算遮蔽"),
        ("B11c.script-tween-reaches-target", "脚本 tween 到终值（不要求是交互体）"),
        ("B12a.one-tween-per-channel", "一个实体一个通道只留一个 tween"),
        ("B14a.stop-freezes-in-place", "tweenStop 停在当前值，不跳终值"),
        ("B15a.bad-args-are-rejected", "非法通道 / 缓动 / 实体被拒，不静默排队"),
        ("B16.zero-duration-is-instant", "零时长脚本 tween = 立刻到位"),
        ("B17a.only-the-broken-rules-are-reported", "只报死规则，健康的表不误报"),
        ("B18b.state-survives-reload", "读档后 state 保留"),
        ("B18c.state-time-resets", "读档后 stateTime 归零"),
        ("B18d.half-open-tween-is-not-restored", "不恢复“开到一半”"),
        # ---- P1-2 ----
        ("L2.missing-target-reported-once", "目标不存在只报一条（不刷两行红）"),
        ("L5.orphan-event-is-reported", "没人 emit 的事件 = 悬空"),
        ("L7.uncompiled-script-is-not-an-issue", "脚本没编译 ≠ 钩子不存在"),
        ("L8.no-context-means-silence", "查不了就闭嘴（与条件缺上下文相反）"),
        ("B19a.only-the-broken-links-are-reported", "只报断链，健康的表不误报"),
        ("B19f.no-emitter-anywhere-means-silence", "一个 emit 都没有 → 悬空检查闭嘴"),
    ):
        hit = [l for l in out.splitlines() if (" %s " % key) in l]
        check("[A] %s（%s）" % (key, why), bool(hit) and "result=PASS" in hit[0],
              hit[:1])


# ---------------------------------------------------------------- B / C

def group_bc():
    print("\n-- B/C · 读端 + 宿主接线（编辑器 Play）--")
    # 门就摆在玩家出生点上：autoTrigger → 进入的那一帧触发一次。
    write_probe([player_entity((0.0, 0.0, 0.0)),
                 door_entity("Door", (0.0, 0.0, 0.0), auto=True)])
    lines = run_probe(play=True, wait_secs=60.0)
    if lines is None:
        check("[B] 编辑器起不来", False, "run_editor 失败")
        return

    # B：读端认得这个键（否则只刷 SCENE-LOST … reason=reader-ignores）。
    rd = [l for l in lines if "SCENE-INTERACT " in l]
    check("[B] 读端建出交互组件", any("ok=1" in l for l in rd), rd[:1])
    lost = [l for l in lines if "SCENE-LOST" in l and "interactable" in l]
    check("[B] 没有 SCENE-LOST interactable", not lost, lost[:1])
    rules = [l for l in rd if "rules=1" in l]
    check("[B] 规则被读进来", bool(rules), rules[:1])

    # C：宿主真的在 tick（窗口累计 > 0），且进入 / 触发各至少一次。
    tel = ia_telemetry(lines)
    check("[C] 有 IA 遥测", tel is not None, tel or "")
    enters = stat_of(tel, "winEnters")
    fired = stat_of(tel, "winFired")
    events = stat_of(tel, "winEvents")
    check("[C] 进入被检出", enters is not None and enters >= 1,
          "winEnters=%s" % enters)
    check("[C] 规则被命中", fired is not None and fired >= 1,
          "winFired=%s" % fired)
    check("[C] 事件被广播", events is not None and events >= 1,
          "winEvents=%s" % events)


# ---------------------------------------------------------------- D（P1-1）

def group_d():
    print("\n-- D · P1-1 脚本内建 tween + 加载期规则校验（编辑器 Play）--")
    write_probe([
        player_entity((0.0, 0.0, 0.0)),
        # 脚本内建 tween 的载体：**不是交互体**（抽屉 / 升降台 / 相机都是这种）。
        {
            "name": "TweenProbe",
            "transform": {"position": [0.0, 8.0, 0.0], "rotation": [0.0, 0.0, 0.0],
                          "scale": [1.0, 1.0, 1.0]},
            "script": {"path": SCRIPT_REL, "enabled": True, "timeScale": 1.0},
        },
        # 一条死规则（from 拼错）+ 一条"命中了什么都不发生"的规则。
        {
            "name": "BadRule",
            "transform": {"position": [-30.0, 0.0, 0.0], "rotation": [0.0, 0.0, 0.0],
                          "scale": [1.0, 1.0, 1.0]},
            "interactable": {
                "shape": "sphere", "radius": 0.5, "state": "closed",
                "rules": [
                    {"on": "interact", "from": "opne", "to": "open",
                     "actions": [{"kind": "emit", "name": "x"}]},
                    {"on": "enter"},
                ],
            },
        },
    ])
    write_script()
    lines = run_probe(play=True, wait_secs=60.0,
                      env_extra={"MYVK_LOG_SCRIPT_PRINT": "1"})
    if lines is None:
        check("[D] 编辑器起不来", False, "run_editor 失败")
        return

    # ---- 加载期规则校验 ----
    issues = [l for l in lines if "IA-RULE-ISSUE " in l]
    check("[D] 死规则被报出（dead-from）",
          any("code=dead-from" in l for l in issues), issues[:2])
    check("[D] 空规则被报出（no-effect）",
          any("code=no-effect" in l for l in issues), issues[:2])
    # 场景里只有 BadRule 有规则 → 恰好两条。多了说明**健康的表被误报**，
    # 而误报比漏报更糟（作者会为了"消红"去改本来正确的规则）。
    check("[D] 健康的表没有被误报", len(issues) == 2, "n=%d" % len(issues))

    # ---- 脚本内建 tween ----
    check("[D] 脚本真的跑到了", any("IA-TWEEN-START" in l for l in lines),
          [l for l in lines if "IA-TWEEN-START" in l][:1])
    tel = ia_telemetry(lines)
    tweens = stat_of(tel, "winScriptTweens")
    check("[D] 脚本 tween 被启动（两条）", tweens is not None and tweens >= 2,
          "winScriptTweens=%s" % tweens)
    # 非法通道 / 缓动名 / 无效实体必须**报错**，不是静默排队。
    bad = [l for l in lines if "IA-TWEEN-BAD" in l]
    check("[D] 没有非法参数告警", not bad, bad[:2])


# ---------------------------------------------------------------- E（P1-2）

def group_e():
    print("\n-- E · P1-2 断链检测 + 交互清单 + 范围 gizmo（编辑器 Play）--")
    # 夹具故意放四种断链 + 一个**健康**的交互体：
    #   · Lever  → 有一条 `emit door.opened`（事件总线的发射端）
    #   · Broken → 监听一个**拼错**的事件名（悬空）
    #            + call 一个**不存在**的实体
    #            + call 一个**存在但没有脚本**的实体（钩子确定不存在）
    #   · Healthy→ 监听 `door.opened`（有人 emit）+ 没有任何 call（零断链）
    #            → 它是"健康表不误报"的判据。
    write_probe([
        player_entity((0.0, 0.0, 0.0)),
        {
            "name": "Lever",
            "transform": {"position": [-20.0, 0.0, 0.0], "rotation": [0.0, 0.0, 0.0],
                          "scale": [1.0, 1.0, 1.0]},
            "interactable": {
                "shape": "sphere", "radius": 0.6, "state": "off",
                "rules": [{
                    "on": "interact", "from": "off", "to": "on",
                    "actions": [{"kind": "emit", "name": "door.opened"}],
                }],
            },
        },
        {
            # 存在但**没有脚本** → call 它的钩子确定失败（不是"查不了"）。
            "name": "PlainTarget",
            "transform": {"position": [20.0, 0.0, 0.0], "rotation": [0.0, 0.0, 0.0],
                          "scale": [1.0, 1.0, 1.0]},
        },
        {
            "name": "Broken",
            "transform": {"position": [-30.0, 0.0, 0.0], "rotation": [0.0, 0.0, 0.0],
                          "scale": [1.0, 1.0, 1.0]},
            "interactable": {
                "shape": "capsule", "radius": 1.0, "halfHeight": 1.0, "state": "closed",
                "rules": [
                    {"on": "event", "event": "door.opend", "to": "open"},
                    {"on": "interact", "from": "closed", "to": "open",
                     "actions": [{"kind": "call", "name": "open",
                                  "target": "NoSuchEntity"}]},
                    {"on": "interact", "from": "open", "to": "closed",
                     "actions": [{"kind": "call", "name": "open",
                                  "target": "PlainTarget"}]},
                ],
            },
        },
        {
            "name": "Healthy",
            "transform": {"position": [30.0, 0.0, 0.0], "rotation": [0.0, 0.0, 0.0],
                          "scale": [1.0, 1.0, 1.0]},
            "interactable": {
                "shape": "capsule", "radius": 1.0, "halfHeight": 1.0, "state": "closed",
                "rules": [{
                    "on": "event", "event": "door.opened", "to": "open",
                }],
            },
        },
    ])
    lines = run_probe(play=True, wait_secs=60.0)
    if lines is None:
        check("[E] 编辑器起不来", False, "run_editor 失败")
        return

    # ---- 加载期断链 ----
    issues = [l for l in lines if "IA-LINK-ISSUE " in l]
    codes = [re.search(r"code=(\S+)", l).group(1) for l in issues
             if re.search(r"code=(\S+)", l)]
    check("[E] 悬空事件被报出（orphan-event）", "orphan-event" in codes, codes[:4])
    check("[E] 目标实体不存在被报出（missing-target）", "missing-target" in codes, codes[:4])
    check("[E] 无脚本目标的钩子被报出（missing-hook）", "missing-hook" in codes, codes[:4])
    # 恰好三条：健康的 `Healthy` / `Lever` **不能**被误报（误报比漏报更糟）。
    check("[E] 健康的交互体没有被误报", len(issues) == 3, "n=%d" % len(issues))

    # ---- 范围 gizmo ----
    # ⚠ 交互体积线框**只在编辑态**画（Play 期间视口里是游戏画面，叠加层
    #   一律不画 —— 与 ColliderView 同一条纪律）。所以这一条必须单独起一次
    #   **编辑态**的编辑器，不能搭 Play 那次的便车。
    write_probe([
        player_entity((0.0, 0.0, 0.0)),
        {
            "name": "GizmoProbe",
            "transform": {"position": [0.0, 6.0, 0.0], "rotation": [0.0, 0.0, 0.0],
                          "scale": [1.0, 1.0, 1.0]},
            "interactable": {
                "shape": "capsule", "radius": 1.6, "halfHeight": 1.0,
                "state": "closed",
                "rules": [{"on": "interact", "from": "closed", "to": "open"}],
            },
        },
    ])
    gz_lines = run_probe(play=False, wait_secs=60.0,
                         env_extra={"MYVK_LOG_RECTS": "1"})
    if gz_lines is None:
        check("[E] gizmo 那一趟起不来", False, "run_editor 失败")
    else:
        sigs = [l for l in gz_lines if "INTERACTABLE-SIG " in l]
        check("[E] 交互体积线框真的画了（编辑态）", bool(sigs), sigs[:2])
        check("[E] 线框签名带规则数",
              any("rules=1" in l for l in sigs), sigs[:2])

    # ---- 交互清单（面板与命令同一条路）----
    # ⚠ 命令要单独跑一次：`MYVK_EDITOR_CONSOLE_CMD` 一次只吃一条，而断链 /
    #    gizmo 那一次不能被命令挤掉。
    write_probe([
        player_entity((0.0, 0.0, 0.0)),
        {
            "name": "Lever",
            "transform": {"position": [-20.0, 0.0, 0.0], "rotation": [0.0, 0.0, 0.0],
                          "scale": [1.0, 1.0, 1.0]},
            "interactable": {
                "shape": "sphere", "radius": 0.6, "state": "off",
                "rules": [{"on": "interact", "from": "off", "to": "on",
                           "actions": [{"kind": "emit", "name": "door.opened"}]}],
            },
        },
        {
            "name": "Broken",
            "transform": {"position": [-30.0, 0.0, 0.0], "rotation": [0.0, 0.0, 0.0],
                          "scale": [1.0, 1.0, 1.0]},
            "interactable": {
                "shape": "capsule", "radius": 1.0, "halfHeight": 1.0, "state": "closed",
                "rules": [
                    {"on": "event", "event": "door.opend", "to": "open"},
                    {"on": "interact", "from": "closed", "to": "open",
                     "actions": [{"kind": "call", "name": "open",
                                  "target": "NoSuchEntity"}]},
                ],
            },
        },
        {
            "name": "Healthy",
            "transform": {"position": [30.0, 0.0, 0.0], "rotation": [0.0, 0.0, 0.0],
                          "scale": [1.0, 1.0, 1.0]},
            "interactable": {
                "shape": "capsule", "radius": 1.0, "halfHeight": 1.0, "state": "closed",
                "rules": [{"on": "event", "event": "door.opened", "to": "open"}],
            },
        },
    ])
    # ⚠ `wait_tag` 必须挑**只有命令输出才含**的片段：命令在第 40 帧执行，
    #   而面板 / 桥层每帧都在打 `IA-*` 行 —— 用 `IA-WIRE ` 这种前缀会匹配到
    #   面板那一行就提前返回，命令真正的输出还在后面（表现为"命令打出 none"
    #   而手工跑是对的）。`orphan=` / `IA-LIST units=` 只有命令会打。
    for cmd, tag in (("interaction.list", "IA-LIST units="),
                     ("interaction.wires", "IA-WIRE event=")):
        cmd_lines = run_probe_cmd(cmd, wait_tag=tag, wait_secs=60.0)
        if cmd_lines is None:
            check("[E] %s 起不来" % cmd, False, "run_editor 失败")
            continue
        got = [l for l in cmd_lines if tag in l]
        check("[E] %s 打出结果" % cmd, bool(got), got[:2])
        if cmd == "interaction.list" and got:
            units = stat_of(got[-1], "units")
            check("[E] 清单数出 3 个交互体", units == 3, "units=%s" % units)
        if cmd == "interaction.wires" and got:
            check("[E] 连线里认出悬空事件",
                  any("event=door.opend " in l and "orphan=1" in l for l in got), got[:3])
            check("[E] 连线里健康事件不悬空",
                  any("event=door.opened " in l and "orphan=0" in l for l in got), got[:3])
    remove_probe()


# ---------------------------------------------------------------- main

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--only", default="")
    args = ap.parse_args()
    only = args.only.upper()

    if not only or "A" in only:
        group_a()
    if not only or "B" in only or "C" in only:
        group_bc()
    if not only or "D" in only:
        group_d()
    if not only or "E" in only:
        group_e()

    bad = [r for r in results if not r[1]]
    print("\n==== %d/%d ====" % (len(results) - len(bad), len(results)))
    for name, _, detail in bad:
        print("  FAIL %s  %s" % (name, detail))
    # ⚠ 收尾行是回归闸门的**报告契约**（`check_regression_map.py` 的 G 组）：
    #   只打 `==== N/M ====` 会让"脚本全绿"被误判成红。
    print("结果: %s (%d/%d)" % ("PASS" if not bad else "FAIL",
                              len(results) - len(bad), len(results)))
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
