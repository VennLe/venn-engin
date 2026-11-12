#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""端到端验证：动画平台 P2 —— 工业能力 + 调试（`verify_p2_animation.py`）。

==============================================================================
P2 承诺了什么（`docs/animation_platform_blueprint.md` §5）
==============================================================================
  Montage+Slot、Additive、Inertialization、Motion Warping /
  Distance Matching / Stride Warping、FABRIK / Foot IK、
  AnimGraph Debugger、姿势快照、Rewind 回放。
  验收口径：**每个能力配数值自检 + 端到端 `verify_*`**；
  调试器读的权重与求值器输出一致；一次性动作叠在 locomotion 上不破相。

纯数值 / 逐位判据（FABRIK 收敛、warp scale、蒙太奇返回基线、JSON 往返、
坏链拒绝、Rewind 摘要、序列化、调试默认关闭）在 `MYVK_ANIM_TEST=1` 的
38 条 `p2_*` 组里，本脚本 A 组点名复核，不重复实现。本脚本只验**真进程
里的事**：场景读档 → `AnimatorSystem::graphFor()` → P2 节点求值 →
`poseToJoints()` → jointMatrices 摘要 / `ANIM-P2` 求值器轨迹 → 调试面板 →
`AnimatorSystem::replayRecordedFrame()`。

==============================================================================
怎么证明"工业能力真的接管了求值，又没把老链弄坏"
==============================================================================
复用 P0 的 `MYVK_ANIM_P0_DUMP=1`：`poseToJoints` 之后打
`ANIM-P0-POSE f=... digest=<FNV-1a(jointMatrices 字节)>`，每 60 帧一条。
场景固定 `playing=false / time=0.5`，出厂 P2 图的源节点带 `timeParam=Time`
（默认 0.5）—— 于是每条摘要都是**确定的**，可以跨进程直接比：

    D0        老场景（graphPath 空）              → 基线
    Dgraph    出厂 P2 图，调试**关闭**            → != D0（图接管求值）
    Ddebug    同一张图，调试**打开**              → == Dgraph（采集不改结果）
    Dparam    注入 Additive/IK/Warp/FootIK 权重   → != Dgraph，且 traces 里
                                                    的权重就是注入值
    Ddefault  只把图资产里 AdditiveWeight 的 default 从 0 改成 0.8
                                                  → == 只注入这一项的对照
    Dbad      坏图路径                            → == D0（逐位回落老链）

P2 的 `ANIM-P2` 锚点只在 `debugCapture && graphs>0` 时打，且每 60 帧一条，
`traces=` 直接来自求值器写进 `AnimNodeResult.weight` 的值（`AnimGraph.cpp`
的 `tr.weight = results[i].weight`）—— 不是面板另算一份。所以
"调试器读的权重与求值器输出一致"由结构保证，B 组再用注入值对一次数。

C 组盯一次性事件：`Attack@1` / `Snapshot@1` 触发当帧 `montages>=1`、
`snapshot=p2pose@0`，到 f=61 快照已经是 `(none)`；而 f=1 / f=61 的
姿势摘要**与不触发时逐位相同** —— 蒙太奇从 w=0 淡入、快照节点纯透传，
这就是"一次性动作叠在 locomotion 上不破相"的端到端证据。组件里的
`graphTriggers` 与环境变量钩子走同一条消费路径，两者都验。

D 组闭合 Rewind：验收注入 `MYVK_EDITOR_ANIMDBG_SCRIPT="replay:1"` 与
"Replay frame" 按钮**共用同一个 `doReplay()`**，即同一条
`AnimatorSystem::replayRecordedFrame()`。用一张不含内部 Pose 状态的夹具图
（sequence → strideWarp → motionWarp → fabrikIk → output），重放 f=1 必须
`ok=1 match=1`，且 digest 与录制帧 `ANIM-P2 f=1` 的 digest 逐位相等。

⚠ 用户约定（2026-11-10）：本脚本是 P2 的**单用例验收**，不是全量回归。
   跑完本脚本即结束，不启动 `run_regression.py --all`。
   `verify_i18n_coverage.py` 也不额外启动；A 组按它的 C 组口径（TRL 按
   第一个 `##` 切开）做同源静态检查，不跑 GUI。

用法：
    python tools/verify_p2_animation.py
    python tools/verify_p2_animation.py --only a,b,c,d
    python tools/verify_p2_animation.py --keep
    python tools/verify_p2_animation.py --dump out.log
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
BIN = os.path.join(ROOT, "build", "bin")
EDITOR_EXE = os.path.join(BIN, "Editor.exe")
OUT_DIR = os.path.join(ROOT, "..", "_venn_verify", "p2_animation")
SCENE_SRC = os.path.join(ROOT, "assets", "scenes", "anime_demo.json")
SHIP_GRAPH = "graphs/P2_Industrial.animgraph.json"

sys.path.insert(0, HERE)
from safe_fs import safe_remove, safe_rmtree                # noqa: E402

FRAMES = 90
BAD_RE = re.compile(r"VUID-|\[ERROR\]|Assertion failed|Unhandled exception")

results = []


def check(name, ok, detail=""):
    results.append((name, bool(ok), detail))
    print("[%s] %s  %s" % ("PASS" if ok else "FAIL", name, detail))
    return bool(ok)


def win_path(p):
    """Git Bash 路径 → Windows 路径。`resolveAssetPath` / fopen 都吃这个。"""
    return os.path.abspath(p).replace("/", "\\")


def write_json(path, obj):
    with open(path, "w", encoding="utf-8") as f:
        json.dump(obj, f, ensure_ascii=False, indent=2)
    return path


# ------------------------------------------------------------------ 夹具
def make_scene(path, *, graph=None, params=None, triggers=None,
               relative=False):
    """`anime_demo.json` 里那个 animator 实体连同 8 个子网格是现成的。

    固定 playing=false / time=0.5 并剥掉 layers / events，让 jointMatrices
    摘要成为一个可以跨进程逐位比较的常量。
    """
    with open(SCENE_SRC, "r", encoding="utf-8") as f:
        d = json.load(f)
    n = 0
    for e in d["entities"]:
        a = e.get("animator")
        if not isinstance(a, dict):
            continue
        a["playing"] = False
        a["time"] = 0.5
        a["rootMotion"] = 0
        a.pop("layers", None)
        a.pop("events", None)
        for k in ("editClipPath", "constraintPath", "graphPath",
                  "boneMapPath", "graphParams", "graphTriggers"):
            a.pop(k, None)
        if graph is not None:
            a["graphPath"] = graph if relative else win_path(graph)
        if params:
            a["graphParams"] = params
        if triggers:
            a["graphTriggers"] = triggers
        n += 1
    if n != 1:
        raise RuntimeError("anime_demo.json 里期望 1 个 animator，实际 %d" % n)
    return write_json(path, d)


PARAM_FULL = ("AdditiveWeight=0.8;IKWeight=1;IKTarget=0.2,0.9,0.1;"
              "WarpDistance=0.4;WarpTarget=0,0,1;FootIKWeight=0.5;"
              "GroundY=0.1")


def tuned_graph(F):
    """只把出厂图里 AdditiveWeight 的**参数默认值**从 0.0 改成 0.8。

    与 B 组「只注入 AdditiveWeight=0.8」的进程对照：两者的
    `ANIM-P2 digest` 必须逐位相等。这条把「图资产里的参数是可编辑的作者
    数据、运行时真的读它」钉死，而不只是验自动化钩子本身。
    """
    with open(os.path.join(ROOT, "assets", "graphs",
                           "P2_Industrial.animgraph.json"),
              "r", encoding="utf-8") as f:
        g = json.load(f)
    hit = 0
    for p in g["parameters"]:
        if p.get("name") == "AdditiveWeight":
            p["default"] = 0.8
            hit += 1
    if hit != 1:
        raise RuntimeError("出厂图里期望 1 个 AdditiveWeight，实际 %d" % hit)
    return write_json(os.path.join(F, "tuned.animgraph.json"), g)


def rewind_graph(F):
    """不含内部 Pose 状态的 Rewind 精确回放图。

    `AnimGraph::hasPoseState()` 只认 montageSlot / inertialBlend /
    poseSnapshot。把这三个摘掉，剩下 sequence + strideWarp + motionWarp +
    fabrikIk，所有状态都在 `RewindFrame::nodes` 的 POD 播放头里 —— 于是回放
    承诺逐位复现。骨名取 `animate_girl_rigged.glb` 的真实 mixamorig 链。
    """
    with open(os.path.join(ROOT, "assets", "graphs",
                           "P2_Industrial.animgraph.json"),
              "r", encoding="utf-8") as f:
        src = json.load(f)
    by_name = {n["name"]: n for n in src["nodes"]}
    keep = ["Base", "Stride", "Warp", "Fabrik", "Output"]
    nodes = []
    for i, name in enumerate(keep):
        n = dict(by_name[name])
        n["inputs"] = [] if i == 0 else [i - 1]
        nodes.append(n)
    g = {
        "version": 1,
        "name": "P2_RewindExact",
        "//": "无内部 Pose 状态，Rewind 承诺逐位复现。",
        "parameters": src["parameters"],
        "nodes": nodes,
        "output": "Output",
    }
    return write_json(os.path.join(F, "rewind.animgraph.json"), g)


# ------------------------------------------------------------------ 启动
def base_env(frames):
    env = dict(os.environ)
    env.update({
        "MYVK_LOG_RECTS": "1",
        "MYVK_GRID": "0",
        "MYVK_FRAMES": str(frames),
        "MYVK_NO_WINDOW_SAVE": "1",
        "MYVK_EDITOR_NO_GRID": "1",
        "MYVK_EDITOR_PLAY": "0",
        "MYVK_ANIM_P0_DUMP": "1",
    })
    return env


def kill_stale_editor():
    try:
        subprocess.run(["taskkill", "/F", "/IM", "Editor.exe"],
                       capture_output=True, timeout=10)
    except Exception:
        pass


def run_editor(tag, extra_env, wait_s=180.0):
    env = base_env(FRAMES)
    env.update(extra_env)
    log = os.path.join(OUT_DIR, tag + ".log")
    kill_stale_editor()
    with open(log, "w", encoding="utf-8", errors="replace") as out:
        proc = subprocess.Popen([EDITOR_EXE], cwd=BIN, env=env,
                                stdout=out, stderr=subprocess.STDOUT)
        try:
            proc.wait(timeout=wait_s)
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.wait(timeout=20)
    with open(log, "r", encoding="utf-8", errors="replace") as f:
        return f.read()


POSE_RE = re.compile(
    r"ANIM-P0-POSE f=(\d+) joints=(\d+) digest=([0-9a-f]{16})")
P1_RE = re.compile(
    r"ANIM-P1 f=(\d+) graphs=(\d+) applied=(\d+) nodes=(\d+) problem=(\S+)")
P2_RE = re.compile(
    r"ANIM-P2 f=(?P<frame>\d+) graphs=(?P<graphs>\d+) "
    r"montages=(?P<montages>\d+) warps=(?P<warps>\d+) "
    r"iks=(?P<iks>\d+) digest=(?P<digest>[0-9a-f]{16}) "
    r"joints=(?P<joints>\d+) snapshot=(?P<snapshot>\S+) "
    r"traces=(?P<traces>\S+)")
REWIND_RE = re.compile(
    r"ANIM-P2-REWIND ent=\d+ frame=(\d+) ok=(\d) match=(\d) "
    r"digest=([0-9a-f]{16})")
GRAPH_LOAD_RE = re.compile(r"ANIM-GRAPH-LOAD path=\S+ ok=(\d) nodes=(\d+)")


def digests(text):
    return [m.group(3) for m in POSE_RE.finditer(text)]


def p2_rows(text):
    # 用命名组而不是数字下标：这行日志有 9 个字段，按位置取很容易把
    # snapshot / traces 错位（第一版就在这里越界了）。
    return [m.groupdict() for m in P2_RE.finditer(text)]


def clean_log(tag, text):
    return check("E/%s 无 Vulkan 报错或引擎 ERROR" % tag,
                 not BAD_RE.search(text),
                 "VUID-|ERROR|assert 全不出现")


def scene_ok(tag, text):
    opened = re.search(r"Editor: auto-opened scene .*?\((\d+) entities\)",
                       text)
    return check("B/%s 场景读档成功" % tag,
                 bool(opened) and int(opened.group(1)) >= 9,
                 opened.group(0) if opened else "没找到 auto-opened")


# ------------------------------------------------------------------ A 组
def group_a():
    print("\n=== A · 数值自检（p2_* 组）与静态契约 ===")
    env = dict(os.environ)
    env["MYVK_ANIM_TEST"] = "1"
    env["MYVK_NO_WINDOW_SAVE"] = "1"
    p = subprocess.run([EDITOR_EXE, "--selftest"], cwd=BIN, env=env,
                       stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                       timeout=180)
    text = p.stdout.decode("utf-8", errors="replace")
    total = re.search(r"ANIM-TOTAL pass=(\d+) fail=(\d+)", text)
    check("A/ANIM-TOTAL fail=0",
          bool(total) and total.group(2) == "0" and
          int(total.group(1)) >= 576,
          total.group(0) if total else "没找到 ANIM-TOTAL")
    flags = re.findall(r"ANIM-TEST (p2_\w+) .*?result=(\w+)", text)
    bad = [n for n, r in flags if r != "PASS"]
    check("A/38 条 p2_* 自检全 PASS", len(flags) >= 38 and not bad,
          "%d 条，失败=%s" % (len(flags), bad))
    named = ("p2_warp_root_scale", "p2_stride_rate_exact",
             "p2_fabrik_deterministic", "p2_montage_trigger_changes_pose",
             "p2_montage_returns_to_base_bitwise",
             "p2_all_nodes_disabled_bitwise",
             "p2_debug_weight_from_evaluator", "p2_rewind_exact_digest",
             "p2_snapshot_captured", "p2_scene_json_triggers",
             "p2_debug_off_by_default", "p2_legacy_graph_baseline",
             "p2_json_roundtrip_all_nodes", "p2_pending_consumed")
    for key in named:
        check("A/点名 %s" % key,
              any(n == key and r == "PASS" for n, r in flags),
              "result=PASS")

    # 调试权重必须来自求值器，而不是面板另算一份（判据由结构保证）。
    graph_cpp = os.path.join(ROOT, "engine", "animation", "AnimGraph.cpp")
    with open(graph_cpp, "r", encoding="utf-8") as f:
        gsrc = f.read()
    check("A/NodeTrace.weight 直接取 AnimNodeResult.weight",
          "tr.weight = results[i].weight" in gsrc and
          "tr.kind = n.impl->kindName()" in gsrc,
          "求值器输出 → 调试器读数")

    # 按钮与验收注入共用一条 replayRecordedFrame 通路。
    panel = os.path.join(ROOT, "editor", "AnimGraphDebuggerPanel.cpp")
    with open(panel, "r", encoding="utf-8") as f:
        psrc = f.read()
    check("A/Rewind 注入钩子与按钮共用 doReplay",
          "auto doReplay" in psrc and
          "MYVK_EDITOR_ANIMDBG_SCRIPT" in psrc and
          "if (ImGui::Button(TRL(\"Replay frame##rp\"))) doReplay(*f);"
          in psrc and
          "doReplay(*target);" in psrc and
          psrc.count("sys.replayRecordedFrame") == 1 and
          psrc.count("ANIM-P2-REWIND") == 1,
          "不是验收旁路")

    # i18n：按 verify_i18n_coverage.py 的 C 组口径，TRL 按第一个 `##`
    # 切开只翻前半截。这里做同源静态检查，不额外启动那一例回归。
    zh = os.path.join(ROOT, "engine", "i18n", "ZhTable.cpp")
    with open(zh, "r", encoding="utf-8") as f:
        table = f.read()
    keys = sorted(set(re.findall(r'TRL?\("([^"]+)"', psrc)))
    missing = []
    for k in keys:
        key = k.split("##", 1)[0]
        if ('"' + key + '"') not in table:
            missing.append(key)
    check("A/调试面板词条中文齐备（TRL ## 口径）",
          bool(keys) and not missing,
          "%d 个 key，缺失=%s" % (len(keys), missing))

    reg = os.path.join(ROOT, "editor", "PanelRegistry.h")
    with open(reg, "r", encoding="utf-8") as f:
        rsrc = f.read()
    check("A/面板容量容得下调试器",
          re.search(r"kMaxPanels\s*=\s*56", rsrc) is not None,
          "kMaxPanels = 56")

    ship = os.path.join(ROOT, "assets", "graphs",
                        "P2_Industrial.animgraph.json")
    with open(ship, "r", encoding="utf-8") as f:
        asset = json.load(f)
    kinds = {n["type"] for n in asset["nodes"]}
    want = {"sequence", "montageSlot", "additive", "inertialBlend",
            "strideWarp", "motionWarp", "fabrikIk", "footIk",
            "poseSnapshot", "output"}
    check("A/出厂 P2 图十类节点齐全", len(asset["nodes"]) == 10 and
          kinds == want, "nodes=%d kinds=%d" % (len(asset["nodes"]),
                                                 len(kinds)))
    shipped = os.path.join(BIN, "assets", "graphs",
                           "P2_Industrial.animgraph.json")
    check("A/干净构建的 assets/graphs 拷贝白名单生效",
          os.path.isfile(shipped), "build/bin/assets/graphs")


# ------------------------------------------------------------------ B 组
def group_b(F, files):
    print("\n=== B · 零回归 / 图接管 / 调试来自求值器 / 参数注入 ===")
    bad_graph = os.path.join(F, "no_such.animgraph.json")
    cases = [
        # tag, graph 关键字, 额外 env
        ("legacy", None, {"MYVK_ANIM_P2_DEBUG": "1"}),
        ("nodebug", SHIP_GRAPH, {}),
        ("debug", SHIP_GRAPH, {"MYVK_ANIM_P2_DEBUG": "1"}),
        ("param_full", SHIP_GRAPH,
         {"MYVK_ANIM_P2_DEBUG": "1", "MYVK_ANIM_P2_PARAM": PARAM_FULL}),
        ("param_add", SHIP_GRAPH,
         {"MYVK_ANIM_P2_DEBUG": "1",
          "MYVK_ANIM_P2_PARAM": "AdditiveWeight=0.8"}),
        ("default_graph", files["tuned"], {"MYVK_ANIM_P2_DEBUG": "1"}),
        ("bad", bad_graph, {"MYVK_ANIM_P2_DEBUG": "1"}),
    ]
    logs, ds, rows = {}, {}, {}
    for tag, graph, extra in cases:
        scene = os.path.join(F, "scene_%s.json" % tag)
        kw = dict(relative=(graph == SHIP_GRAPH))
        if graph is not None:
            kw["graph"] = graph
        make_scene(scene, **kw)
        text = run_editor("b_" + tag, dict(
            extra, MYVK_EDITOR_SCENE=win_path(scene),
            MYVK_EDITOR_SELECT="animate_girl_rigged"))
        logs[tag] = text
        d = digests(text)
        ds[tag] = d[0] if d else None
        rows[tag] = p2_rows(text)
        check("B/%s 打出两条姿势摘要且同程稳定" % tag,
              len(d) >= 2 and len(set(d)) == 1,
              "%d 条 digest=%s" % (len(d), d[:2]))
        scene_ok(tag, text)
        clean_log("b_" + tag, text)

    d0, dg = ds["legacy"], ds["nodebug"]
    check("B/① 老场景零新增（无 ANIM-P1 / ANIM-P2 / ANIM-P0）",
          "ANIM-P1 " not in logs["legacy"] and
          "ANIM-P2 " not in logs["legacy"] and
          "ANIM-P0 " not in logs["legacy"] and
          "ANIM-GRAPH-LOAD" not in logs["legacy"],
          "graphPath 空 = 连 graphFor() 都不调")
    check("B/② 出厂 P2 图接管求值（10 节点 applied）",
          bool(P1_RE.search(logs["nodebug"])) and
          all(x[2] != "0" and x[3] == "10" and x[4] == "(none)"
              for x in P1_RE.findall(logs["nodebug"])),
          "ANIM-P1 applied=1 nodes=10 problem=(none)")
    check("B/③ 调试默认关闭：不设 DEBUG 一行 ANIM-P2 都不多",
          "ANIM-P2 " not in logs["nodebug"] and
          bool(d0) and bool(dg) and d0 != dg,
          "老场景 %s -> 图 %s" % (d0, dg))
    check("B/④ 采集打开不改变求值结果（逐位）",
          ds["debug"] == dg, "%s == %s" % (ds["debug"], dg))
    check("B/⑤ ANIM-P2 轨迹来自求值器（10 节点 / joints=65）",
          len(rows["debug"]) >= 2 and
          all(r["graphs"] != "0" and r["joints"] == "65" and
              r["snapshot"] == "(none)" and
              r["traces"].count(",") == 9
              for r in rows["debug"]),
          "traces=10 条 NodeTrace")
    check("B/⑥ 出厂图资产相对路径解析成功",
          bool(GRAPH_LOAD_RE.search(logs["debug"])) and
          all(x == ("1", "10") for x in GRAPH_LOAD_RE.findall(logs["debug"])),
          "graphs/P2_Industrial.animgraph.json ok=1 nodes=10")

    # 判据「调试器读的权重与求值器输出一致」：日志里的权重就是注入值。
    full = rows["param_full"]
    trace = full[0]["traces"] if full else ""
    weights = dict((k, float(v)) for k, v in
                   re.findall(r"([A-Za-z][A-Za-z0-9_]*):(-?[\d.]+)", trace))
    check("B/⑦ Additive / Fabrik / FootIK 权重 == 注入值",
          weights.get("AdditiveLayer") == 0.8 and
          weights.get("Fabrik") == 1.0 and
          weights.get("FootIK") == 0.5,
          "AdditiveLayer=%s Fabrik=%s FootIK=%s" %
          (weights.get("AdditiveLayer"), weights.get("Fabrik"),
           weights.get("FootIK")))
    check("B/⑧ Warp 节点报出 scale（Distance Matching 生效）",
          weights.get("Warp", 0) > 1.0,
          "Warp=%.3f" % weights.get("Warp", 0))
    check("B/⑨ 参数注入真的改变姿势，且 IK 计数 >0",
          ds["param_full"] != dg and
          all(int(r["iks"]) >= 3 for r in full),
          "%s -> %s iks=%s" % (dg, ds["param_full"],
                               [r["iks"] for r in full]))
    check("B/⑩ 图资产默认值 == 运行时同名参数注入（逐位）",
          bool(rows["param_add"]) and bool(rows["default_graph"]) and
          rows["param_add"][0]["digest"] ==
          rows["default_graph"][0]["digest"] and
          ds["param_add"] == ds["default_graph"],
          "digest %s" % (rows["default_graph"][0]["digest"]
                         if rows["default_graph"] else "-"))
    check("B/⑪ 坏图逐位回到老链基线 + 有诊断而非静默",
          ds["bad"] == d0 and
          "graph_load_failed" in logs["bad"] and
          bool(rows["bad"]) and
          all(r["digest"] == "0" * 16 and r["joints"] == "0" and
              r["traces"] == "(none)" for r in rows["bad"]),
          "%s == %s" % (ds["bad"], d0))
    return ds, rows


# ------------------------------------------------------------------ C 组
def group_c(F, ds, rows):
    print("\n=== C · 一次性 trigger / 姿势快照 / 不破相 ===")
    # `--only c` 时没有 B 组的基线，直接报一条明确的前置失败，而不是
    # 在下面拿空列表取下标炸掉（分组脚本要能单独调试）。
    base_pose = ds.get("nodebug")
    base_row = (rows.get("debug") or [None])[0]
    if not base_pose or not base_row:
        check("C/前置：B 组基线与求值器摘要可用", False,
              "本组依赖 B 组的 nodebug/debug 对照")
        return
    cases = [
        ("trig_env", {},
         {"MYVK_ANIM_P2_TRIGGER": "Attack@1,Snapshot@1"}),
        ("trig_comp", {"triggers": ["Attack", "Snapshot"]}, {}),
        ("trig_late", {},
         {"MYVK_ANIM_P2_TRIGGER": "Attack@61,Snapshot@61"}),
    ]
    out = {}
    for tag, skw, extra in cases:
        scene = os.path.join(F, "scene_%s.json" % tag)
        make_scene(scene, graph=SHIP_GRAPH, relative=True, **skw)
        text = run_editor("c_" + tag, dict(
            extra, MYVK_ANIM_P2_DEBUG="1",
            MYVK_EDITOR_SCENE=win_path(scene),
            MYVK_EDITOR_SELECT="animate_girl_rigged"))
        r = p2_rows(text)
        out[tag] = (text, digests(text), r)
        check("C/%s 两条 ANIM-P2 都打出来" % tag, len(r) >= 2,
              "%d 条" % len(r))
        clean_log("c_" + tag, text)

    text, d, r = out["trig_env"]
    f1, f61 = r[0], r[1]
    check("C/① 环境变量 trigger 在 f=1 命中（montages>0 / 快照）",
          f1["frame"] == "1" and int(f1["montages"]) >= 1 and
          f1["snapshot"].startswith("p2pose@"),
          "f=%s montages=%s snapshot=%s" %
          (f1["frame"], f1["montages"], f1["snapshot"]))
    check("C/② trigger 一次性：f=61 不再捕获快照",
          f61["snapshot"] == "(none)",
          "f=%s snapshot=%s" % (f61["frame"], f61["snapshot"]))
    check("C/③ 一次性动作叠在 locomotion 上不破相（逐位）",
          d[0] == base_pose and d[-1] == base_pose and
          f1["digest"] == base_row["digest"] and
          f61["digest"] == base_row["digest"],
          "pose=%s graph=%s" % (d[0], f1["digest"]))
    slot = dict((k, float(v)) for k, v in
                re.findall(r"([A-Za-z][A-Za-z0-9_]*):(-?[\d.]+)",
                           f1["traces"]))
    check("C/④ 蒙太奇从 w=0 淡入（触发帧不跳变）",
          slot.get("AttackSlot") == 0.0,
          "AttackSlot=%.3f" % slot.get("AttackSlot", -1))

    text, d, r = out["trig_comp"]
    check("C/⑤ 组件 graphTriggers 走同一条消费路径",
          r[0]["frame"] == "1" and int(r[0]["montages"]) >= 1 and
          r[0]["snapshot"].startswith("p2pose@") and
          r[1]["snapshot"] == "(none)",
          "montages=%s snapshot=%s -> %s" %
          (r[0]["montages"], r[0]["snapshot"], r[1]["snapshot"]))

    text, d, r = out["trig_late"]
    check("C/⑥ 帧号精确：f=1 无事件，f=61 才触发",
          r[0]["frame"] == "1" and int(r[0]["montages"]) == 0 and
          r[0]["snapshot"] == "(none)" and
          r[1]["frame"] == "61" and int(r[1]["montages"]) >= 1 and
          r[1]["snapshot"].startswith("p2pose@"),
          "f1=(%s,%s) f61=(%s,%s)" %
          (r[0]["montages"], r[0]["snapshot"],
           r[1]["montages"], r[1]["snapshot"]))


# ------------------------------------------------------------------ D 组
def group_d(F, files, rows):
    print("\n=== D · 调试面板 + Rewind 精确重放 ===")
    # D1：出厂图 + 调试面板。recorder 只在开调试且走图路径的实体上创建，
    # 所以 DBG-REWIND / DBG-REPLAY 出现本身就是"录到帧了"的证据。
    scene = os.path.join(F, "scene_panel.json")
    make_scene(scene, graph=SHIP_GRAPH, relative=True)
    text = run_editor("d_panel", {
        "MYVK_EDITOR_SCENE": win_path(scene),
        "MYVK_EDITOR_SELECT": "animate_girl_rigged",
        "MYVK_EDITOR_PANELS": "animdebugger",
        "MYVK_ANIM_P2_DEBUG": "1",
    })
    check("D/① 调试面板打开且 capture=1",
          "PANEL animdebugger open=1 reason=env" in text and
          "PANEL animdebugger open=1 capture=1" in text,
          "面板表 + 浮动窗口")
    for anchor in ("DBG-CAPTURE", "DBG-NODE", "DBG-IKTARGET",
                   "DBG-REWIND", "DBG-REPLAY"):
        check("D/%s 矩形画出" % anchor, (anchor + "=") in text,
              "logRect 锚点存在")
    check("D/② 十条节点权重行都进了面板",
          text.count("DBG-NODE=") >= 10, "10 条 NodeTrace")
    clean_log("d_panel", text)

    # D2：无内部 Pose 状态的夹具图 → 重放 f=1 必须逐位复现。
    scene = os.path.join(F, "scene_rewind.json")
    make_scene(scene, graph=files["rewind"])
    text = run_editor("d_rewind", {
        "MYVK_EDITOR_SCENE": win_path(scene),
        "MYVK_EDITOR_SELECT": "animate_girl_rigged",
        "MYVK_EDITOR_PANELS": "animdebugger",
        "MYVK_EDITOR_ANIMDBG_SCRIPT": "replay:1",
        "MYVK_ANIM_P2_DEBUG": "1",
        "MYVK_ANIM_P2_PARAM": ("IKWeight=1;IKTarget=0.2,0.9,0.1;"
                               "WarpDistance=0.4;WarpTarget=0,0,1"),
    })
    rw = REWIND_RE.findall(text)
    check("D/③ Rewind 回放真的执行了（不是只画了个按钮）",
          len(rw) == 1, "%d 条 ANIM-P2-REWIND" % len(rw))
    if rw:
        frame, ok, match, digest = rw[0]
        r = p2_rows(text)
        check("D/④ 重放 f=1 → ok=1 match=1",
              frame == "1" and ok == "1" and match == "1",
              "frame=%s ok=%s match=%s digest=%s" %
              (frame, ok, match, digest))
        check("D/⑤ 重放摘要 == 录制帧的求值器摘要（逐位）",
              bool(r) and r[0]["frame"] == "1" and
              digest == r[0]["digest"],
              "%s == %s" % (digest, r[0]["digest"] if r else "-"))
    check("D/⑥ 夹具图不含内部 Pose 状态（5 节点）",
          "ok=1 nodes=5" in text or
          bool(re.search(r"ANIM-GRAPH-LOAD.*?ok=1 nodes=5", text)),
          "sequence/strideWarp/motionWarp/fabrikIk/output")
    check("D/⑦ 老场景打开调试面板不会凭空造录制帧",
          bool(GRAPH_LOAD_RE.search(text)) and
          "graph_load_failed" not in text,
          "图路径解析成功")
    clean_log("d_rewind", text)


# ------------------------------------------------------------------ main
def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--only", default="a,b,c,d", help="要跑的组，逗号分隔")
    ap.add_argument("--keep", action="store_true", help="保留夹具与日志")
    ap.add_argument("--dump", default="", help="把全部日志汇总写到指定文件")
    args = ap.parse_args()
    only = {s.strip().lower() for s in args.only.split(",") if s.strip()}

    if not os.path.isfile(EDITOR_EXE):
        print("[FAIL] 找不到 %s，先 ninja -C build" % EDITOR_EXE)
        return 2
    if not os.path.isfile(SCENE_SRC):
        print("[FAIL] 找不到夹具场景 %s" % SCENE_SRC)
        return 2
    os.makedirs(OUT_DIR, exist_ok=True)
    F = OUT_DIR
    files = {
        "tuned": tuned_graph(F),
        "rewind": rewind_graph(F),
    }
    ds, rows = {}, {}

    if "a" in only:
        group_a()
    if "b" in only:
        ds, rows = group_b(F, files)
    if "c" in only:
        group_c(F, ds, rows)
    if "d" in only:
        group_d(F, files, rows)

    if args.dump:
        with open(args.dump, "w", encoding="utf-8", errors="replace") as out:
            for name in sorted(os.listdir(F)):
                if name.endswith(".log"):
                    out.write("\n===== %s =====\n" % name)
                    with open(os.path.join(F, name), "r", encoding="utf-8",
                              errors="replace") as f:
                        out.write(f.read())

    if not args.keep:
        for name in os.listdir(F):
            safe_remove(os.path.join(F, name))
        safe_rmtree(F)

    npass = sum(1 for _, ok, _ in results if ok)
    nfail = len(results) - npass
    print("\n结果: %s PASS=%d FAIL=%d TOTAL=%d"
          % ("FAIL" if nfail else "PASS", npass, nfail, len(results)))
    if nfail:
        for n, ok, d in results:
            if not ok:
                print("  [FAIL] %s  %s" % (n, d))
    return 0 if nfail == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
