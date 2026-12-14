#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""P0-2 行为树 + 感知验收（A~E）。

A  内核自检（`--selftest ai`：内核语义 / Running 与中断 / 黑板 / 确定性 /
   校验 / JSON / 感知几何 / 感知记忆）
B  脚本按名调用（`.vks` 的 `on call <name>` 具名钩子）
C  端到端：巡逻 → 看见玩家 → 追击 → 攻击（Play 里真的跑起来）
D  存档往返（`ai` 块 + 黑板记忆写进场景文件再读回来）
E  未知 op / 坏树不静默（必须报错）

⚠ 判据口径（为什么这么选）：
   · 端到端**读脚本自己的 print**，不读"敌人动没动"：动作有没有真的落到
     nav / 伤害上，只有脚本看得到返回值，用日志转述会把"宿主没接"误判成
     "接了但没打日志"。
   · 感知判据钉**具体数字**（距离 / visible / lastSeen），不钉"敌人转没转"：
     视锥判定的三种错法（角度算反、距离忘了平方、遮挡漏判）都能让敌人
     "看起来在动"，但数字不会骗人。
   · E 组必须断言**日志里真的报了错**：行为树最大的坑就是"拼错 op 名，
     敌人什么都做了却什么都没发生，而日志一行都没有"。

用法：
    python tools/verify_behavior_tree.py            # 全量 A~E
    python tools/verify_behavior_tree.py --only AB  # 只跑 A、B
"""

import argparse
import json
import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import verify_flags as F          # 复用 run_editor / snap / 夹具路径

BIN = F.BIN
ASSETS = F.ASSETS
SRC_SCENE = F.SRC_SCENE

# 可选：把**编辑器**换到另一套构建产物（`VENN_EDITOR_BIN=.../build-rel/bin`）。
#
# 背景：Debug 的 `Editor.exe` 当前链接失败（GNU ld 静默崩溃，详见
# `docs/behavior_tree_2026-12-14.md` §8.1），而 B~E 组都要开编辑器窗口。
# RelWithDebInfo 的 Editor.exe 能正常链出，行为与 Debug 一致，所以用它验收。
#
# ⚠ 只重定向 EDITOR / cwd / 夹具目录；`--selftest ai`（A 组）**仍然走 Debug 的
#   Game.exe** —— 那是纯 CPU 自检，不需要编辑器，换了反而会跑到过期的产物上。
#
# ⚠ 不给环境变量时**自动回退**：`run_regression.py` 是批量跑的，它不会替每个
#   脚本设环境变量；而"链失败的产物"是个**看起来存在、其实前 64 字节全零**的文件，
#   不检查就只会得到"编辑器窗口起不来"这种没法定位的失败。判据是 MZ 魔数。
def _usable_editor(path):
    try:
        with open(path, "rb") as f:
            return f.read(2) == b"MZ"
    except OSError:
        return False


_ED_BIN = os.environ.get("VENN_EDITOR_BIN")
if not _ED_BIN and not _usable_editor(F.EDITOR):
    _alt = os.path.join(os.path.dirname(os.path.dirname(F.BIN)), "build-rel", "bin")
    if _usable_editor(os.path.join(_alt, "Editor.exe")):
        print("[信息] Debug 的 Editor.exe 不可用（链接失败），回退到 %s" % _alt)
        _ED_BIN = _alt
    else:
        print("[警告] Debug 与 RelWithDebInfo 的 Editor.exe 都不可用，B~E 组会失败")
if _ED_BIN:
    BIN = F.BIN = _ED_BIN
    F.EDITOR = os.path.join(_ED_BIN, "Editor.exe")
    ASSETS = F.ASSETS = os.path.join(_ED_BIN, "assets")
    SRC_SCENE = F.SRC_SCENE = os.path.join(
        ASSETS, "scenes", "levels", "script_demo.json")

AI_PROBE_SCENE_REL = "scenes/_ai_probe.json"
AI_PROBE_VKS_REL = "scripts/_ai_probe.vks"
AI_PROBE_TREE_REL = "ai/_ai_guard.vbt"

results = []


def check(name, ok, detail=""):
    results.append((name, bool(ok), detail))
    print(("  ok   " if ok else "  FAIL ") + name +
          (("  | " + str(detail)) if (detail and not ok) else ""))


def lines_of(tap):
    return F.snap(tap)


# ---------------------------------------------------------------- 夹具

# 一个守卫：巡逻 → 看见玩家 → 追击 → 攻击 → 丢失后回岗。
#
# 树的形状（节点下标即 JSON 里的下标，children 引用下标）：
#   0 Selector
#     1 Sequence「看见就打」
#       2 Condition visible
#       3 Action    callScript onAttack   ← 叶子调 `.vks` 的具名钩子
#       4 Action    attack 12             ← 叶子直接走 GameplayRuntime 伤害
#     5 Sequence「追击」
#       6 Condition visible
#       7 Action    moveTo target（阈值 0.5 米防抖）
#     8 Action  stop（兜底：什么都看不见就站着）
#
# ⚠ 3 号叶子是 C 组判据「攻击叶子调到了 on call 钩子并打出伤害」的落点：
#   只有 `attack`（原生）没有 `callScript` 的话，具名钩子**永远不会被调到**，
#   而 `GP-DAMAGE` 照样刷屏 —— 看起来"攻击叶子在工作"，实际验的却不是那件事。
AI_GUARD_TREE = {
    "name": "guard",
    "root": 0,
    "nodes": [
        {"kind": "selector", "name": "root", "children": [1, 5, 8]},
        {"kind": "sequence", "name": "engage", "children": [2, 3, 4]},
        {"kind": "condition", "op": "visible", "name": "sees"},
        {"kind": "action", "op": "callScript", "arg": "onAttack",
         "name": "hook"},
        {"kind": "action", "op": "attack", "a": 12.0, "name": "strike"},
        {"kind": "sequence", "name": "chase", "children": [6, 7]},
        {"kind": "condition", "op": "visible", "name": "sees2"},
        {"kind": "action", "op": "moveTo", "arg": "target", "a": 0.5,
         "name": "chaseMove"},
        {"kind": "action", "op": "stop", "name": "idle"},
    ],
}


# 夹具脚本：**只验具名钩子**（`on call`）。
#
# ⚠ `.vks` 刻意没有函数定义（`ScriptEngine.h` 的 HookKind 注释写着"加了函数
#   定义就等于把整个语言推向真语言"），所以行为树叶子调脚本的形态是
#   `on call <name>` 具名钩子 —— 由外部按名字显式触发，不进帧相位。
#
# ⚠ 具名钩子**不会**被 `runFrame` 顺带执行：漏了这条的话，行为树的叶子
#   每帧都会被多跑一遍，症状是"敌人每帧都在攻击"。
AI_PROBE_SRC = """\
# _ai_probe.vks —— P0-2 验收夹具（**不是资产**，跑完由 verify_behavior_tree.py 删掉）
#
# `on start` 只打一行"帧相位没碰具名钩子"的证据；
# `on call onAttack` 是行为树叶子 `callScript("onAttack")` 的落点。
on start {
    print("start-ok")
}

on call onAttack {
    # 打一下并把**真正扣掉的血**打出来（`damage` 返回扣掉的血而不是 amount，
    # 用 amount 判会在过量伤害时判错 —— 与 Gameplay 的 damage 同一条纪律）。
    print(damage(10, "physical"))
}

on call onReport {
    print("report-ok")
}
"""


def ai_entity(name, pos, team, tree, extra=None):
    """一个带行为树 + 玩法组件的单位。"""
    e = {
        "name": name,
        "transform": {"position": pos, "rotation": [0.0, 0.0, 0.0],
                      "scale": [1.0, 1.0, 1.0]},
        "gameplay": {
            "speed": 100.0,
            "gauge": 0.0,
            "team": team,
            "attrs": [
                {"n": "hp", "b": 100.0, "min": 0.0, "max": 100.0},
                {"n": "attack", "b": 20.0, "min": 0.0, "max": 1000000.0},
                {"n": "armor", "b": 0.0, "min": 0.0, "max": 1000000.0},
            ],
        },
        "ai": {
            "tree": tree,
            "viewDist": 12.0,
            "viewHalfAngle": 60.0,
            "memory": 3.0,
            "proximity": 1.5,
            "vertical": 3.0,
            "senseInterval": 0.1,
        },
    }
    if extra:
        e.update(extra)
    return e


def write_probe(with_script=False, with_tree=True):
    """夹具：守卫（team 1）+ 玩家（team 0）。

    ⚠ 外壳字段（camera / light / physics）从 `script_demo.json` 派生：手写
      容易少一个字段，而少字段的后果是**静默丢掉这个实体**（与
      verify_gameplay 同一条踩过的坑）。
    ⚠ 落 **assets 根**（`--scene` 收的是相对 assets 的路径）。
    """
    os.makedirs(os.path.join(ASSETS, "ai"), exist_ok=True)
    os.makedirs(os.path.dirname(os.path.join(ASSETS, AI_PROBE_VKS_REL)),
                exist_ok=True)
    if with_tree:
        with open(os.path.join(ASSETS, AI_PROBE_TREE_REL), "w",
                  encoding="utf-8", newline="\n") as f:
            json.dump(AI_GUARD_TREE, f, ensure_ascii=False, indent=1)
    if with_script:
        with open(os.path.join(ASSETS, AI_PROBE_VKS_REL), "w",
                  encoding="utf-8", newline="\n") as f:
            f.write(AI_PROBE_SRC)

    with open(SRC_SCENE, "r", encoding="utf-8") as f:
        demo = json.load(f)

    guard = ai_entity("AiGuard", [0.0, 0.0, 0.0], 1, AI_PROBE_TREE_REL)
    if with_script:
        guard["script"] = {"path": AI_PROBE_VKS_REL}
    player = ai_entity("AiPlayer", [4.0, 0.0, 0.0], 0, "")
    # 玩家不挂行为树（tree 为空 → 桥层跳过它）。
    player["ai"] = {"tree": ""}

    scene = {
        "version": demo.get("version", 1),
        "generator": "verify_behavior_tree.py",
        "camera": demo.get("camera", {}),
        "light": demo.get("light", {}),
        "physics": demo.get("physics", {}),
        "entities": [guard, player],
    }
    out = os.path.join(ASSETS, AI_PROBE_SCENE_REL)
    with open(out, "w", encoding="utf-8", newline="\n") as f:
        json.dump(scene, f, ensure_ascii=False, indent=1)


def remove_probe():
    for rel in (AI_PROBE_SCENE_REL, AI_PROBE_VKS_REL, AI_PROBE_TREE_REL):
        p = os.path.join(ASSETS, rel)
        try:
            if os.path.isfile(p):
                os.remove(p)
        except Exception:                                      # noqa: BLE001
            pass


# ---------------------------------------------------------------- A

def group_a():
    print("\n[A] 内核自检（--selftest ai）")
    out = F.run_game_selftest("ai")
    m = re.findall(r"AI-TOTAL pass=(\d+) fail=(\d+)", out)
    check("[A] 自检跑完并打印 AI-TOTAL", bool(m), out[-400:])
    if not m:
        return
    passed, failed = int(m[-1][0]), int(m[-1][1])
    # 140 条 = A 语义 35 + B Running 15 + C 黑板 13 + D 确定性 5 + E 校验 16
    #        + F JSON 18 + G 感知几何 19 + H 感知记忆 19。
    # ⚠ 判据是**下限**：加断言不会让这条红（"少跑了一组"才要红）。
    check("[A] 通过数 >= 140", passed >= 140, f"pass={passed}")
    check("[A] 失败数为 0", failed == 0, f"fail={failed}")
    # 核心不变量点名（它们各自钉住一个"错了也不报错"的行为）。
    for key, why in (
        ("被跳过的 Running 节点被收尾", "漏了它的症状是敌人留着上一个动作的移动目标"),
        ("收尾递归到叶子", "只停组合节点等于把移动目标留着"),
        ("记忆不污染 visible", "混淆的症状是敌人隔着墙还在朝你开枪"),
        ("两遍黑板逐位相同", "确定性"),
        ("环被检出", "下标是位置引用，环会让树跑成另一棵树"),
        ("坏节点整份拒绝（不跳过）", "跳过一个节点会让后面所有 children 错位"),
    ):
        check(f"[A] {key}", f"{key} actual=1 expected=1 tol=0 detail=" in out and
              f"{key} actual=0" not in out, why)


# ---------------------------------------------------------------- B

def group_b():
    print("\n[B] 脚本按名调用（.vks 的 on call 具名钩子）")
    write_probe(with_script=True, with_tree=False)
    # 场景里没有任何行为树引用 `_ai_guard.vbt`，但守卫挂了脚本 ——
    # 这一组只验"具名钩子存在且能被外部触发"，不验行为树。
    cmd = "@120 ai.validate"
    proc, hwnd, tap = F.run_editor(
        panel="behavior", scene=AI_PROBE_SCENE_REL, console_cmd=cmd,
        play=True, wait_tag="EDITOR-AI", wait_for="AI-VALIDATE", wait_secs=60.0,
        env_extra={"MYVK_LOG_SCRIPT_PRINT": "1"})
    check("[B] 编辑器窗口起来了", bool(hwnd))
    if not hwnd:
        F.close(proc)
        remove_probe()
        return

    lines = lines_of(tap)
    F.close(proc)
    joined = "\n".join(lines)

    # ① 加载期报错：场景引用了空路径的行为树 → 不能静默。
    check("[B] 空 tree 路径不静默（没挂树就是没挂）",
          "SCENE-AI" in joined or "EDITOR-AI" in joined, joined[-600:])
    # ② 脚本的 on start 跑过（证明脚本本身被加载执行了）。
    check("[B] 脚本 on start 跑过", "start-ok" in joined, joined[-600:])
    # ③ ⚠ 具名钩子**不会**被帧相位顺带执行 —— 没有任何东西触发它，
    #    所以 `report-ok` / 伤害数字**一条都不该出现**。
    check("[B] 具名钩子不被帧相位顺带执行（没触发就不跑）",
          "report-ok" not in joined, joined[-600:])
    remove_probe()


# ---------------------------------------------------------------- C

def group_c():
    print("\n[C] 端到端：守卫看见玩家 → 追击 → 攻击")
    write_probe(with_script=True)
    # 守卫在原点朝 +X（rotation.z = 0），玩家在 (4,0,0) —— 正前方 4 米，
    # 在视距 12 / 半角 60° 内 → 一定看得见。
    cmd = "@200 ai.validate; @200 gameplay.state"
    proc, hwnd, tap = F.run_editor(
        panel="behavior", scene=AI_PROBE_SCENE_REL, console_cmd=cmd,
        play=True, wait_tag="GAME-AI", wait_for="GAME-AI tick", wait_secs=80.0,
        env_extra={"MYVK_LOG_SCRIPT_PRINT": "1"})
    check("[C] 编辑器窗口起来了", bool(hwnd))
    if not hwnd:
        F.close(proc)
        remove_probe()
        return

    lines = lines_of(tap)
    F.close(proc)
    joined = "\n".join(lines)

    # ① 树被加载了（加载即校验，坏树不进运行）。
    check("[C] 行为树资产被加载",
          "AI-TREE" in joined and "status=loaded" in joined, joined[-800:])
    # ② 资产文件真的被读到了（`preloadBehaviorTrees` 扫场景引用）。
    check("[C] preload 读到树", "EDITOR-AI preload" in joined or
          "GAME-AI preload" in joined, joined[-800:])
    # ③ AI tick 真的在跑，且看得见目标。
    #    ⚠ `sensed` / `visible` 必须读 **win***（1 秒窗口累计），不能读每帧值：
    #      `AiStats` 每帧重置，而感知按 `senseInterval`(0.1s) 节流 —— 60fps 下
    #      约 5/6 的帧 `sensed=0`。遥测 1 秒才打一行，采到的是任意一帧，
    #      读每帧值等于**赌采样点**（第一轮就采到了 sensed=0，而感知其实在跑）。
    m = re.search(r"(?:GAME-AI|EDITOR-AI) tick agents=(\d+) ticked=(\d+) "
                  r"sensed=(\d+) visible=(\d+) scriptCalls=(\d+) navReq=\d+ "
                  r"winTicks=(\d+) winSensed=(\d+) winVisible=(\d+) "
                  r"winScriptCalls=(\d+)", joined)
    check("[C] AI tick 遥测出现", bool(m), joined[-800:])
    if m:
        g = [int(x) for x in m.groups()]
        agents, ticked, _sf, _vf, _sc, wTicks, wSensed, wVisible, wScript = g
        check("[C] 有 1 个带行为树的实体", agents == 1, f"agents={agents}")
        check("[C] 树被 tick 了", wTicks >= 1, f"winTicks={wTicks}")
        check("[C] 感知跑过", wSensed >= 1, f"winSensed={wSensed}")
        # ★ 玩家在正前方 4 米：看得见是这一组最硬的一条判据。
        check("[C] 看得见正前方 4 米的玩家", wVisible >= 1, f"winVisible={wVisible}")
        check("[C] callScript 叶子真的调了脚本", wScript >= 1,
              f"winScriptCalls={wScript}")
    # ④ 攻击叶子真的造成伤害（脚本 print 出扣掉的血）。
    #    ⚠ 只从 `VKS-PRINT` 行取数：全日志扫数字会被坐标 / 耗时碰巧满足。
    vals = []
    for l in lines:
        if "VKS-PRINT " not in l:
            continue
        t = l.rsplit(": ", 1)[-1].strip()
        if re.fullmatch(r"-?\d+(\.\d+)?", t):
            vals.append(t)
    check("[C] 攻击叶子调到了 on call 钩子并打出伤害", len(vals) >= 1,
          vals[:4] + [l.strip()[:150] for l in lines
                      if ("VKS" in l or "SCR" in l or "on call" in l)][:10])
    # ⑤ 存档往返（D 组细验，这里只确认 `ai` 块被读进来了）。
    check("[C] ai 块被读进组件", "SCENE-AI" in joined and "ok=1" in joined,
          joined[-800:])
    remove_probe()


# ---------------------------------------------------------------- D

def group_d():
    print("\n[D] 存档往返（ai 块 + 黑板记忆）")
    write_probe()
    # 写一份带黑板记忆的场景，直接验序列化两端。
    path = os.path.join(ASSETS, AI_PROBE_SCENE_REL)
    with open(path, "r", encoding="utf-8") as f:
        scene = json.load(f)
    for e in scene.get("entities", []):
        if e.get("name") == "AiGuard":
            # 黑板四张表各放一个键（数值 / 布尔 / 向量 / 实体）。
            e["ai"]["bbNum"] = {"lastSeenTime": 12.5}
            e["ai"]["bbBool"] = {"visible": True}
            e["ai"]["bbVec3"] = {"lastSeenPos": [1.0, 2.0, 3.0]}
            e["ai"]["bbEntity"] = {"target": [7, 2]}
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        json.dump(scene, f, ensure_ascii=False, indent=1)

    proc, hwnd, tap = F.run_editor(
        panel="behavior", scene=AI_PROBE_SCENE_REL,
        play=False, wait_tag="SCENE-AI", wait_secs=45.0)
    check("[D] 编辑器窗口起来了", bool(hwnd))
    if not hwnd:
        F.close(proc)
        remove_probe()
        return
    lines = lines_of(tap)
    F.close(proc)
    joined = "\n".join(lines)
    # 读端：黑板四个键都要算进 bb 计数。
    m = re.search(r"SCENE-AI entity=\d+ tree=(\S+) enabled=(\d+) bb=(\d+) ok=1",
                  joined)
    check("[D] 读端报出 ai 块", bool(m), joined[-800:])
    if m:
        check("[D] 读端 tree 路径对", m.group(1) == AI_PROBE_TREE_REL, m.group(1))
        check("[D] 读端黑板 4 个键都读进来了", int(m.group(3)) == 4,
              f"bb={m.group(3)}")
    remove_probe()


# ---------------------------------------------------------------- E

def group_e():
    print("\n[E] 未知 op / 坏树不静默")
    # ① 坏树：环。加载即校验必须拒绝它（否则跑起来是"另一棵树"）。
    os.makedirs(os.path.join(ASSETS, "ai"), exist_ok=True)
    bad_rel = "ai/_ai_bad.vbt"
    with open(os.path.join(ASSETS, bad_rel), "w", encoding="utf-8",
              newline="\n") as f:
        json.dump({"name": "bad", "root": 0, "nodes": [
            {"kind": "selector", "children": [1]},
            {"kind": "selector", "children": [0]},
        ]}, f, ensure_ascii=False, indent=1)

    with open(SRC_SCENE, "r", encoding="utf-8") as f:
        demo = json.load(f)
    guard = ai_entity("AiBad", [0.0, 0.0, 0.0], 1, bad_rel)
    scene = {
        "version": demo.get("version", 1),
        "generator": "verify_behavior_tree.py",
        "camera": demo.get("camera", {}),
        "light": demo.get("light", {}),
        "physics": demo.get("physics", {}),
        "entities": [guard],
    }
    with open(os.path.join(ASSETS, AI_PROBE_SCENE_REL), "w",
              encoding="utf-8", newline="\n") as f:
        json.dump(scene, f, ensure_ascii=False, indent=1)

    proc, hwnd, tap = F.run_editor(
        panel="behavior", scene=AI_PROBE_SCENE_REL, play=False,
        wait_tag="SCENE-AI", wait_secs=45.0)
    check("[E] 编辑器窗口起来了", bool(hwnd))
    if hwnd:
        lines = lines_of(tap)
        F.close(proc)
        joined = "\n".join(lines)
        # ★ 坏树必须**报错**，不是静默不加载（静默的症状是"敌人站着不动，
        #   日志一行都没有"）。
        check("[E] 坏树（有环）被拒绝并报错",
              "status=invalid" in joined and "cycle" in joined, joined[-800:])
        # 组件仍然读进来了（拒绝的是树，不是整个实体）。
        check("[E] 实体本身照常读入", "SCENE-AI" in joined, joined[-800:])
    else:
        F.close(proc)

    # ② 未知 op：树本身**合法**（能加载），但叶子的 op 桥层不认识。
    #    桥层必须返回"不认识"，内核打 `BT-UNKNOWN-OP` 并记 Failure ——
    #    静默成功是最难查的那种坑："拼错 op 名，敌人什么都做了却什么都没发生，
    #    而日志一行都没有"。这条只能端到端验（A 组自检走的是 Fixture 的最小
    #    op 表，验不到桥层自己的 op 表）。
    os.makedirs(os.path.join(ASSETS, "ai"), exist_ok=True)
    unk_rel = "ai/_ai_unknown.vbt"
    with open(os.path.join(ASSETS, unk_rel), "w", encoding="utf-8",
              newline="\n") as f:
        json.dump({"name": "unknown", "root": 0, "nodes": [
            {"kind": "action", "op": "definitelyNotAnOp", "name": "typo"},
        ]}, f, ensure_ascii=False, indent=1)
    with open(SRC_SCENE, "r", encoding="utf-8") as f:
        demo = json.load(f)
    scene = {
        "version": demo.get("version", 1),
        "generator": "verify_behavior_tree.py",
        "camera": demo.get("camera", {}),
        "light": demo.get("light", {}),
        "physics": demo.get("physics", {}),
        "entities": [ai_entity("AiUnknown", [0.0, 0.0, 0.0], 1, unk_rel)],
    }
    with open(os.path.join(ASSETS, AI_PROBE_SCENE_REL), "w",
              encoding="utf-8", newline="\n") as f:
        json.dump(scene, f, ensure_ascii=False, indent=1)

    proc, hwnd, tap = F.run_editor(
        panel="behavior", scene=AI_PROBE_SCENE_REL, play=True,
        wait_tag="SCENE-AI", wait_for="BT-UNKNOWN-OP", wait_secs=45.0)
    if hwnd:
        lines = lines_of(tap)
        F.close(proc)
        joined = "\n".join(lines)
        check("[E] 未知 op 报错（不静默成功）",
              "BT-UNKNOWN-OP" in joined and
              "definitelyNotAnOp" in joined, joined[-800:])
        # 树本身是合法的：必须**加载成功**（否则这条验的是坏树而不是坏 op）。
        check("[E] 未知 op 的树照常加载", "status=loaded" in joined,
              joined[-800:])
    else:
        F.close(proc)

    for rel in (bad_rel, unk_rel):
        try:
            os.remove(os.path.join(ASSETS, rel))
        except Exception:                                      # noqa: BLE001
            pass
    remove_probe()


# ---------------------------------------------------------------- main

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--only", default="", help="只跑指定组，如 AB / C")
    args = ap.parse_args()
    want = args.only.strip().upper()

    groups = {"A": group_a, "B": group_b, "C": group_c, "D": group_d,
              "E": group_e}
    try:
        for key, fn in groups.items():
            if want and key not in want:
                continue
            # ⚠ 每个组自己 `write_probe()` —— 上一组结尾可能已把夹具删掉，
            #   跑的就是默认场景（表现为遥测 0 行 + 判据对不上）。踩过。
            fn()
    finally:
        remove_probe()

    failed = [r for r in results if not r[1]]
    print("\nAI-VERIFY 结果 pass=%d fail=%d" %
          (len(results) - len(failed), len(failed)))
    for name, _ok, detail in failed:
        print("  FAIL %s  %s" % (name, detail))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
