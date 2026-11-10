#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""端到端验证：动画平台 P0 —— 闭合"编辑器打的帧 → Play 里的角色"作者链。

==============================================================================
P0 到底承诺了什么
==============================================================================
`docs/animation_platform_blueprint.md` 给 P0 定了四条验收判据：

  ① 编辑器打的关键帧在 Play 里生效     （EditClip 接进 AnimatorSystem）
  ② 贝塞尔手柄改完 Play 姿势跟着变     （缓动接进运行时采样）
  ③ 约束预览 == 运行姿势               （ConstraintStack 接进求值链）
  ④ 现有 anim 自检 + 全量回归逐位不变   （空路径不进任何新分支）

另有一条操作性判据：六张动画面板不该各存一份 clip —— 作者态要有唯一副本
（`AnimationWorkspace`），改一处、处处可见，且只有唯一 Save 出口。

本脚本只验**真进程里的事**：场景读档 → AnimatorSystem::tick → jointMatrices，
以及真编辑器窗口里三张面板是否共用同一份 `EditClip`。纯数值/逐位判据在
`MYVK_ANIM_TEST=1` 的 `p0_*` 组（本脚本 A 组点名复核），两者不重复。

==============================================================================
怎么证明"运行时姿势真的变了"
==============================================================================
`MYVK_ANIM_P0_DUMP=1` 让 `AnimatorSystem` 在 `poseToJoints` 之后打一条
`ANIM-P0-POSE ... digest=<FNV-1a(jointMatrices 字节)>`。不设这个环境变量时
引擎连这行日志都不打（默认关，零回归影响）。

场景故意 `playing=false` / `time=0.5`，编辑器非 Play 态传 `dt=0` —— 于是每条
摘要都是**确定的**，可以直接跨进程比：

    D0 老场景（无作者字段）
    D1 D0 + 无缓动 EditClip        → D1 != D0（关键帧真的盖到了运行时）
    D2 D1 + 第 0 帧 EaseIn/Quad    → D2 != D1（缓动真的进了运行时采样）
    D3 D0 + 约束栈                → D3 != D0（约束真的改了最终姿势）
    D5 坏路径                      → D5 == D0（失败不写 pose，逐位）
    D0' 老场景再跑一程             → D0' == D0（摘要本身是确定量）

同一程里 f=1 与 f=61 两条摘要还必须相等 —— 时间没在偷偷推进。

==============================================================================
工作区那三条为什么这样判
==============================================================================
· 共享：摄影表 `move:0.25` 改完，`WORKSPACE-BAR` 必须从 `rev=0 dirty=0`
  走到 `rev=1 dirty=1`；`WORKSPACE-SAVE` 之后写回磁盘的时间轴整体 +0.25。
  —— 证明摄影表改的不是自己那份副本。
· 骨骼曲线：故意让它启动时打开一份 **6 帧、时长 2.0** 的诱饵文件，而
  CharacterWindow 载入的是 **3 帧、时长 1.0** 的共享片段。绑定后
  `BONEC-CHECK` 必须报 `keys=3 dur=1.000`，而不是诱饵的 6/2.000。
  —— 这是"共享 vs 各存一份"最干净的分界线。
· 独立态：Pose Mode 不开 → 没有 `WORKSPACE-BAR` / `ANIMDOCK-WORKSPACE`
  矩形，骨骼曲线仍报诱饵的 6 帧。P0 之前的行为逐位保留。

D 组验 Inspector 的两个新输入框真的画出来了（`INS-ANIM-EDITCLIP` /
`INS-ANIM-CONSTRAINTS` 矩形锚点）—— 作者链不能只靠手改场景 JSON。

⚠ 六张坞面板里只有摄影表 / 骨骼曲线 / 角色窗口持有或绑定骨架 clip；
  曲线编辑器（相机通道）、NLA（strip）、时间轴（实体 TRS）、运镜（相机）
  各自的数据结构不同，本来就没有第二份 clip 可"统一"。所以本脚本验的是
  「所有持有 clip 的面板共用一份」，不是给四张无关的面板硬塞一个指针。

用法：
    python tools/verify_p0_authoring.py
    python tools/verify_p0_authoring.py --only a,b,c,d
    python tools/verify_p0_authoring.py --keep
    python tools/verify_p0_authoring.py --dump out.log
"""

import argparse
import json
import os
import re
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
BIN = os.path.join(ROOT, "build", "bin")
EDITOR_EXE = os.path.join(BIN, "Editor.exe")
OUT_DIR = os.path.join(ROOT, "..", "_venn_verify", "p0_authoring")

sys.path.insert(0, HERE)
from safe_fs import safe_remove, safe_rmtree                # noqa: E402

FRAMES = 90
BAD_RE = re.compile(r"VUID-|\[ERROR\]|Assertion failed|Unhandled exception")

results = []


def check(name, ok, detail=""):
    results.append((name, bool(ok), detail))
    print("[%s] %s  %s" % ("PASS" if ok else "FAIL", name, detail))
    return bool(ok)


# ------------------------------------------------------------------ 夹具
#
# 骨名取 `animate_girl_rigged.glb` 的真实关节（mixamorig 全族）。`anime_demo.json`
# 里那个 animator 实体连同 15 个子网格都是现成的，直接改它的组件字段 ——
# 比手写 skinned 实体可靠（手写的只有组件没有子网格，屏幕上什么都没有）。
SCENE_SRC = os.path.join(ROOT, "assets", "scenes", "anime_demo.json")
CHARACTER_MODEL = "assets/models/characters/animate_girl.fbx"

PLAIN = {
    "format": "venn.animclip", "version": 1,
    "name": "p0_e2e", "baseClip": "",
    "duration": 1.0, "loop": True,
    "tracks": [{
        "joint": "mixamorig:Spine2", "path": "translation",
        "times": [0.0, 1.0],
        "values": [[0.5, 0.0, 0.0, 0.0], [0.5, 2.0, 0.0, 0.0]],
    }],
}

# 只给第 0 帧挂 EaseIn/Quad。稀疏 keyEase 的格式与 ClipEdit.cpp::saveEditClip
# 一致；`interp=linear` 时 shape/ease 才是真正改变采样的那一对。
EASED = json.loads(json.dumps(PLAIN))
EASED["name"] = "p0_e2e_eased"
EASED["tracks"][0]["keyEase"] = [{
    "i": 0, "interp": "linear", "easeMode": "in", "shape": "quad",
    "handle": "auto_clamped",
    "out": [0.3333333, 0.0], "in": [-0.3333333, 0.0],
}]

CONSTRAINTS = {
    "format": "venn.constraints", "version": 1, "joints": 65,
    "items": [{
        "type": "CopyRotation", "enabled": True, "influence": 1.0,
        "bone": "mixamorig:Spine2", "boneIndex": 3,
        "target": "mixamorig:Hips", "targetIndex": 0,
        "axisMask": 7, "limitMask": 7,
    }],
}

WS_SHARED = {
    "format": "venn.animclip", "version": 1,
    "name": "shared_from_char", "baseClip": "",
    "duration": 1.0, "loop": True,
    "tracks": [{
        "joint": "mixamorig:Spine2", "path": "translation",
        "times": [0.0, 0.5, 1.0],
        "values": [[0.1, 0.0, 0.0, 0.0],
                   [0.2, 1.0, 0.0, 0.0],
                   [0.3, 2.0, 0.0, 0.0]],
    }],
}

# 诱饵：骨骼曲线面板启动时自己打开的文件，帧数/时长都和共享副本不同。
WS_DECOY = {
    "format": "venn.animclip", "version": 1,
    "name": "standalone_decoy", "baseClip": "",
    "duration": 2.0, "loop": True,
    "tracks": [{
        "joint": "mixamorig:Spine2", "path": "translation",
        "times": [0.0, 0.4, 0.8, 1.2, 1.6, 2.0],
        "values": [[0.0, 0.0, 0.0, 0.0], [0.2, 0.4, 0, 0],
                   [0.4, 0.8, 0, 0], [0.6, 1.2, 0, 0],
                   [0.8, 1.6, 0, 0], [1.0, 2.0, 0, 0]],
    }],
}


def write_json(path, obj):
    with open(path, "w", encoding="utf-8") as f:
        json.dump(obj, f, ensure_ascii=False, indent=2)
    return path


def make_scene(path, *, edit=None, constraint=None):
    with open(SCENE_SRC, "r", encoding="utf-8") as f:
        d = json.load(f)
    n = 0
    for e in d["entities"]:
        a = e.get("animator")
        if not isinstance(a, dict):
            continue
        # 固定动画时间，摘要才可跨进程比较；撤掉附加层/事件，隔离作者链。
        a["playing"] = False
        a["time"] = 0.5
        a["rootMotion"] = 0
        a.pop("layers", None)
        a.pop("events", None)
        a.pop("editClipPath", None)
        a.pop("constraintPath", None)
        if edit is not None:
            a["editClipPath"] = edit
        if constraint is not None:
            a["constraintPath"] = constraint
        n += 1
    if n != 1:
        raise RuntimeError("anime_demo.json 里期望 1 个 animator，实际 %d" % n)
    return write_json(path, d)


# ------------------------------------------------------------------ 启动
def win_path(p):
    """Git Bash 路径 → Windows 路径。`resolveAssetPath` / fopen 都吃这个。"""
    return os.path.abspath(p).replace("/", "\\")


def run_editor(tag, extra_env, wait_s=150.0):
    env = dict(os.environ)
    env.update({
        "MYVK_LOG_RECTS": "1",
        "MYVK_GRID": "0",
        "MYVK_FRAMES": str(FRAMES),
        "MYVK_NO_WINDOW_SAVE": "1",
        "MYVK_EDITOR_NO_GRID": "1",
    })
    env.update(extra_env)
    log = os.path.join(OUT_DIR, tag + ".log")
    try:
        subprocess.run(["taskkill", "/F", "/IM", "Editor.exe"],
                       capture_output=True, timeout=10)
    except Exception:
        pass
    with open(log, "w", encoding="utf-8", errors="replace") as out:
        proc = subprocess.Popen([EDITOR_EXE], cwd=BIN, env=env,
                                  stdout=out, stderr=subprocess.STDOUT)
        try:
            proc.wait(timeout=wait_s)
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.wait(timeout=20)
    with open(log, "r", encoding="utf-8", errors="replace") as f:
        text = f.read()
    if BAD_RE.search(text):
        print("[WARN] %s 日志里有错误关键字" % tag)
    return text


RUN_RE = {
    "pose": re.compile(r"ANIM-P0-POSE f=(\d+) joints=(\d+) digest=([0-9a-f]{16})"),
    "p0": re.compile(r"ANIM-P0 f=(\d+) edit=(\d+) channels=(\d+) constraints=(\d+)"),
    "edit": re.compile(r"ANIM-EDIT-LOAD path=\S+ ok=(\d+) tracks=(\d+) keys=(\d+) "
                       r"eased=(\d+) dur=[\d.]+ err=\[(.*?)\]"),
    "con": re.compile(r"CONSTRAINT-RT-LOAD path=\S+ ok=(\d+) n=(\d+) "
                       r"unresolved=(\d+)"),
    "resolve": re.compile(r"POSE-RESOLVE clips=(\d+) channels=(\d+) joints=(\d+) "
                          r"missing=(\d+) droppedKeys=(\d+) eased=(\d+)"),
    "bar": re.compile(r"WORKSPACE-BAR bound=1 .*?tracks=(\d+) keys=(\d+) .*?"
                      r"rev=(\d+) dirty=(\d+)"),
    "save": re.compile(r"WORKSPACE-SAVE path=\S+ tracks=(\d+) keys=(\d+) rev=(\d+)"),
    "bonec": re.compile(r"BONEC-CHECK ok=(\d+) tracks=(\d+) keys=(\d+) dur=([\d.]+)"),
    "bonecopen": re.compile(r"BONEC-OPEN path=\S+ ok=(\d+) tracks=(\d+) keys=(\d+) "
                            r"dur=([\d.]+)"),
}


def digests(text):
    return [m.group(3) for m in RUN_RE["pose"].finditer(text)]


def clean_log(tag, text):
    return check("D/%s 无 Vulkan 报错或引擎 ERROR" % tag,
                 not BAD_RE.search(text),
                 "VUID-|ERROR|assert 全不出现")


# ------------------------------------------------------------------ A 组
def group_a():
    print("\n=== A · 数值自检（p0_* 组）===")
    env = dict(os.environ)
    # ⚠ 少了 MYVK_ANIM_TEST=1，Editor 会当成普通窗口跑满帧循环而不退出
    #    （第一版就挂在这里，180s 超时）。RunMode 认这个变量才走无窗口自检。
    env["MYVK_ANIM_TEST"] = "1"
    env["MYVK_NO_WINDOW_SAVE"] = "1"
    p = subprocess.run([EDITOR_EXE, "--selftest"], cwd=BIN, env=env,
                       stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                       timeout=180)
    text = p.stdout.decode("utf-8", errors="replace")
    total = re.search(r"ANIM-TOTAL pass=(\d+) fail=(\d+)", text)
    check("A/ANIM-TOTAL fail=0", bool(total) and total.group(2) == "0",
          total.group(0) if total else "没找到 ANIM-TOTAL")
    flags = re.findall(r"ANIM-TEST (p0_\w+) .*?result=(\w+)", text)
    bad = [n for n, r in flags if r != "PASS"]
    check("A/p0_* 自检全 PASS", len(flags) >= 20 and not bad,
          "%d 条，失败=%s" % (len(flags), bad))
    for key in ("p0_empty_path_bitwise", "p0_edit_matches_preview",
                "p0_ease_runtime_differs", "p0_constraint_matches_preview",
                "p0_scene_json_legacy_clean", "p0_bad_path_bitwise"):
        check("A/点名 %s" % key,
              any(n == key and r == "PASS" for n, r in flags), "result=PASS")


# ------------------------------------------------------------------ B 组
def group_b(F):
    print("\n=== B · 真场景 / 真 AnimatorSystem 的作者链 ===")
    clip_plain = os.path.join(F, "clip.anim.json")
    clip_eased = os.path.join(F, "clip_eased.anim.json")
    con = os.path.join(F, "stack.constraints")
    write_json(clip_plain, PLAIN)
    write_json(clip_eased, EASED)
    write_json(con, CONSTRAINTS)
    bad = os.path.join(F, "does_not_exist.anim.json")

    cases = [
        ("legacy", dict(edit=None, constraint=None)),
        ("plain", dict(edit=clip_plain, constraint=None)),
        ("eased", dict(edit=clip_eased, constraint=None)),
        ("constraint", dict(edit=None, constraint=con)),
        ("both", dict(edit=clip_plain, constraint=con)),
        ("badpath", dict(edit=bad, constraint=None)),
        ("legacy_repeat", dict(edit=None, constraint=None)),
    ]
    logs, ds = {}, {}
    for tag, kw in cases:
        scene = os.path.join(F, "scene_%s.json" % tag)
        make_scene(scene, **kw)
        text = run_editor("rt_" + tag, {
            "MYVK_EDITOR_SCENE": win_path(scene),
            "MYVK_ANIM_P0_DUMP": "1",
        })
        logs[tag] = text
        d = digests(text)
        ds[tag] = d[0] if d else None
        check("B/%s 打出姿势摘要" % tag, len(d) >= 2,
              "%d 条 digest=%s" % (len(d), d[:2]))
        check("B/%s 同程摘要稳定" % tag, len(d) >= 2 and len(set(d)) == 1,
              "f=1 与 f=61 相同")
        opened = re.search(r"Editor: auto-opened scene .*?\((\d+) entities\)", text)
        check("B/%s 场景读档成功" % tag, bool(opened) and int(opened.group(1)) >= 9,
              opened.group(0) if opened else "没找到 auto-opened")
        clean_log("rt_" + tag, text)

    d0, d1, d2, d3, d5, d0b = (ds["legacy"], ds["plain"], ds["eased"],
                              ds["constraint"], ds["badpath"],
                              ds["legacy_repeat"])
    check("B/关键帧改变运行时姿势", d0 and d1 and d0 != d1, "%s -> %s" % (d0, d1))
    check("B/贝塞尔缓动改变运行时姿势", d1 and d2 and d1 != d2,
          "%s -> %s" % (d1, d2))
    check("B/约束改变运行时姿势", d0 and d3 and d0 != d3, "%s -> %s" % (d0, d3))
    check("B/坏路径逐位回到基线", d5 and d5 == d0, "%s == %s" % (d5, d0))
    check("B/老场景重复跑摘要一致", d0b and d0b == d0, "%s == %s" % (d0b, d0))
    check("B/两者叠加仍与单份不同",
          ds["both"] and ds["both"] not in (d0, d1, d3),
          "both=%s" % ds["both"])

    p0 = RUN_RE["p0"].findall(logs["plain"])
    check("B/ANIM-P0 计数（仅 EditClip）",
          bool(p0) and all(x[1] == "1" and x[2] == "1" and x[3] == "0"
                           for x in p0), "edit=1 channels=1 constraints=0")
    p0c = RUN_RE["p0"].findall(logs["constraint"])
    check("B/ANIM-P0 计数（仅约束）",
          bool(p0c) and all(x[1] == "0" and x[3] == "1" for x in p0c),
          "edit=0 constraints=1")
    check("B/老场景零 ANIM-P0 日志", "ANIM-P0 " not in logs["legacy"] and
          "ANIM-EDIT-LOAD" not in logs["legacy"] and
          "CONSTRAINT-RT-LOAD" not in logs["legacy"],
          "空 = 完全不进新分支")
    check("B/坏路径零 ANIM-P0 日志", "ANIM-P0 " not in logs["badpath"],
          "加载失败不叠加")

    e1 = RUN_RE["edit"].findall(logs["plain"])
    e2 = RUN_RE["edit"].findall(logs["eased"])
    check("B/ANIM-EDIT-LOAD 无缓动",
          bool(e1) and all(x[0] == "1" and x[3] == "0" for x in e1),
          "ok=1 eased=0")
    check("B/ANIM-EDIT-LOAD 有缓动",
          bool(e2) and all(x[0] == "1" and x[3] == "1" for x in e2),
          "ok=1 eased=1")
    eb = RUN_RE["edit"].findall(logs["badpath"])
    check("B/坏路径 ok=0 且带错误信息",
          bool(eb) and all(x[0] == "0" and x[4] for x in eb),
          "err=[%s]" % (eb[0][4] if eb else ""))
    rv = RUN_RE["resolve"].findall(logs["plain"])
    check("B/POSE-RESOLVE 全解析",
          bool(rv) and all(x[:5] == ("1", "1", "1", "0", "0") for x in rv),
          "clips=1 channels=1 missing=0")
    cr = RUN_RE["con"].findall(logs["constraint"])
    check("B/CONSTRAINT-RT-LOAD",
          bool(cr) and all(x[0] == "1" and x[1] == "1" and x[2] == "0"
                           for x in cr), "ok=1 n=1 unresolved=0")


# ------------------------------------------------------------------ C 组
def group_c(F):
    print("\n=== C · Animation Workspace 共享作者态 ===")
    shared = os.path.join(F, "ws_shared.anim.json")
    decoy = os.path.join(F, "ws_decoy.anim.json")
    write_json(shared, WS_SHARED)
    write_json(decoy, WS_DECOY)
    p_shared, p_decoy = win_path(shared), win_path(decoy)

    base = {
        "MYVK_CHARACTER_WINDOW": "1",
        "MYVK_CHARACTER_MODEL": CHARACTER_MODEL,
    }

    # C1：摄影表改共享副本 → 状态条 rev/dirty → 唯一 Save 写回磁盘。
    text = run_editor("ws_share", dict(base, **{
        "MYVK_EDITOR_POSE_SCRIPT": "load:%s;mode:on" % p_shared,
        "MYVK_EDITOR_DOPE": p_shared,
        "MYVK_EDITOR_DOPE_SCRIPT": "selall;move:0.25",
        "MYVK_EDITOR_WORKSPACE_SCRIPT": "save",
    }))
    bars = RUN_RE["bar"].findall(text)
    check("C/WORKSPACE-BIND", "WORKSPACE-BIND clip=shared_from_char" in text,
          "Pose Mode 打开时绑定 m_edit")
    check("C/状态条 rev 0→1 dirty 0→1",
          any(x[2] == "0" and x[3] == "0" for x in bars) and
          any(x[2] == "1" and x[3] == "1" for x in bars),
          "bars=%s" % bars)
    check("C/状态条显示共享 clip 的 tracks/keys",
          bool(bars) and all(x[0] == "1" and x[1] == "3" for x in bars),
          "tracks=1 keys=3")
    sv = RUN_RE["save"].findall(text)
    check("C/唯一 Save 出口写盘",
          bool(sv) and all(x[1] == "3" and x[2] == "1" for x in sv),
          "WORKSPACE-SAVE rev=1")
    check("C/ANIMDOCK-WORKSPACE 矩形真的画了",
          "ANIMDOCK-WORKSPACE=" in text, "绑定态才有这一条状态条")
    check("C/DOPE-MOVE 改的是共享副本",
          "DOPE-MOVE n=3 delta=0.250000" in text, "3 个键整体挪 0.25")
    with open(shared, "r", encoding="utf-8") as f:
        saved = json.load(f)
    check("C/落盘时间轴真的是改过的那份",
          saved["tracks"][0]["times"] == [0.25, 0.75, 1.25],
          str(saved["tracks"][0]["times"]))
    clean_log("ws_share", text)

    # C2：骨骼曲线面板启动时打开 6 帧诱饵，绑定后必须改用共享的 3 帧。
    write_json(shared, WS_SHARED)          # C1 的 Save 会改它，还原
    text = run_editor("ws_bonec", dict(base, **{
        "MYVK_EDITOR_POSE_SCRIPT": "load:%s;mode:on" % p_shared,
        "MYVK_EDITOR_BONEC": p_decoy,
        "MYVK_EDITOR_BONEC_SCRIPT": "reload;check;digest",
    }))
    opens = RUN_RE["bonecopen"].findall(text)
    checks = RUN_RE["bonec"].findall(text)
    check("C/独立态读到诱饵（6 帧 / 2.0s）",
          any(x[2] == "6" and x[3] == "2.000" for x in opens),
          "BONEC-OPEN=%s" % opens[:2])
    check("C/绑定后骨骼曲线改用共享副本（3 帧 / 1.0s）",
          any(x[2] == "3" and x[3] == "1.000" for x in checks),
          "BONEC-CHECK=%s" % checks[:4])
    check("C/状态条与骨骼曲线读数一致",
          any(x[0] == "1" and x[1] == "3" for x in RUN_RE["bar"].findall(text)),
          "WORKSPACE-BAR tracks=1 keys=3")
    clean_log("ws_bonec", text)

    # C3：Pose Mode 关闭 → 自动解绑，独立模式与 P0 之前逐位相同。
    text = run_editor("ws_independent", dict(base, **{
        "MYVK_EDITOR_BONEC": p_decoy,
        "MYVK_EDITOR_BONEC_SCRIPT": "reload;check;digest",
    }))
    checks = RUN_RE["bonec"].findall(text)
    check("C/独立模式没有 WORKSPACE-BAR",
          "WORKSPACE-BAR" not in text and "WORKSPACE-BIND" not in text,
          "未绑定 = 不画状态条")
    check("C/独立模式没有 ANIMDOCK-WORKSPACE 矩形",
          "ANIMDOCK-WORKSPACE=" not in text, "wsH == 0")
    check("C/独立模式骨骼曲线仍用自己那份 6 帧",
          bool(checks) and all(x[2] == "6" and x[3] == "2.000"
                               for x in checks),
          "BONEC-CHECK=%s" % checks[:3])
    clean_log("ws_independent", text)


# ------------------------------------------------------------------ D 组
def group_d(F):
    print("\n=== D · Inspector 上真的能配这两个字段 ===")
    clip = os.path.join(F, "clip.anim.json")
    con = os.path.join(F, "stack.constraints")
    write_json(clip, PLAIN)
    write_json(con, CONSTRAINTS)
    scene = os.path.join(F, "scene_inspector.json")
    make_scene(scene, edit=clip, constraint=con)
    text = run_editor("inspector", {
        "MYVK_EDITOR_SCENE": win_path(scene),
        "MYVK_EDITOR_SELECT": "animate_girl_rigged",
        "MYVK_EDITOR_PANELS": "inspector",
        "MYVK_EDITOR_INSP_TAB": "animation",
        "MYVK_EDITOR_PLAY": "0",
    })
    check("D/Inspector 绑到预选角色",
          "Editor: auto-selected 'animate_girl_rigged'" in text,
          "MYVK_EDITOR_SELECT 生效")
    for anchor in ("INS-ANIM-CTRL", "INS-ANIM-EDITCLIP",
                   "INS-ANIM-CONSTRAINTS"):
        check("D/%s 矩形画出" % anchor, (anchor + "=") in text,
              "logRect 锚点存在")
    clean_log("inspector", text)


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

    if "a" in only:
        group_a()
    if "b" in only:
        group_b(F)
    if "c" in only:
        group_c(F)
    if "d" in only:
        group_d(F)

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
    # 收尾行必须让 `run_regression.py` 的 OK_RE / BAD_RE 一眼判对：失败时
    # 给 `结果: FAIL` 前缀 + 非零退出码，别让"红"只藏在计数里。
    print("\n结果: %s PASS=%d FAIL=%d TOTAL=%d"
          % ("FAIL" if nfail else "PASS", npass, nfail, len(results)))
    if nfail:
        for n, ok, d in results:
            if not ok:
                print("  [FAIL] %s  %s" % (n, d))
    return 0 if nfail == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
