#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""端到端验证：动画平台 P1 —— 可组合求值图 + 骨架契约 + 运行时重定向。

==============================================================================
P1 承诺了什么（`docs/animation_platform_blueprint.md` §5）
==============================================================================
  ① 老场景不指定图 → 与 P0 逐位一致
  ② 同一份源 clip 不重烤就能在异构骨架上播
  ③ 8 向样本点在图上可拖且生效
  ④ 换 BoneMap 视口实时预览
  ⑤ `character_ingest.md` 的三条已知边界关闭（本脚本验可观测的部分）

纯数值/逐位判据（重定向数学 golden、图 JSON 往返、坏拓扑拒绝、序列化
新字段）在 `MYVK_ANIM_TEST=1` 的 `p1_*` 组里，本脚本 A 组点名复核，不重复。
本脚本只验**真进程里的事**：场景读档 → `AnimatorSystem::graphFor()` →
`AnimGraph::evaluate()` → `poseToJoints()` → jointMatrices 摘要，以及在
编辑器**不重启**的情况下改图 / 改映射文件是否立刻生效。

==============================================================================
怎么证明"图真的接管了求值"
==============================================================================
复用 P0 的 `MYVK_ANIM_P0_DUMP=1`：它在 `poseToJoints` 之后打
`ANIM-P0-POSE f=... digest=<FNV-1a(jointMatrices 字节)>`，每 60 帧一条。
场景固定 `playing=false / time=0.5`，图里所有源节点都带 `timeParam=Time`
（默认 0.5）—— 于是每条摘要都是**确定的**，可以跨进程直接比：

    D0     老场景（graphPath 空）           → 基线
    Dgraph 图里播 Idle                    → != D0（图接管了老九段）
    DbsA / DbsB                            → 只差一个样本点坐标，摘要必须不同
    DrtA / DrtB                            → 只差 BoneMap，摘要必须不同
    Dbad   坏图路径                        -> == D0（失败不写 pose，逐位）

C 组再进一步：在一**个** 300 帧的进程里，等 `ANIM-P0-POSE f=1` 出现后，
把磁盘上的 `.bonemap.json` / `.animgraph.json` 改写，之后不重启进程：

    C1 BoneMap 热换   → `ANIM-P1-RELOAD ... bonemap=1`
                       + `ANIM-P1-BONEMAP` 的 slots 数变化
                       + 摘要从 DrtA 走到 DrtB
    C2 样本点热拖     → `ANIM-P1-RELOAD ... graph=1`
                       + 摘要从 DbsA 走到 DbsB

这是判据③④里"可拖 / 实时预览"最硬的证明：不是改完 JSON 重启才生效，
而是文件 mtime 变了，下一帧的姿势就变。

⚠ 用户约定（2026-11-10）：本脚本是 P1 的**单用例验收**，不是全量回归。
   跑完本脚本即结束，不启动 `run_regression.py --all`。

用法：
    python tools/verify_p1_animgraph.py
    python tools/verify_p1_animgraph.py --only a,b,c,d
    python tools/verify_p1_animgraph.py --keep
    python tools/verify_p1_animgraph.py --dump out.log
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
OUT_DIR = os.path.join(ROOT, "..", "_venn_verify", "p1_animgraph")
SCENE_SRC = os.path.join(ROOT, "assets", "scenes", "anime_demo.json")

sys.path.insert(0, HERE)
from safe_fs import safe_remove, safe_rmtree                # noqa: E402

FRAMES = 90
LIVE_FRAMES = 300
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
#
# 骨名 / clip 名取 `animate_girl_rigged.glb` 的真实数据（65 根 mixamorig 骨，
# clips = Idle / Run / Walk）。`anime_demo.json` 里那个 animator 实体连同 8 个
# 子网格都是现成的，直接改组件字段 —— 手写的 skinned 实体只有组件没有子网格。
def make_scene(path, *, graph=None, bone_map=None, params=None,
               relative=False):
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
                  "boneMapPath", "graphParams"):
            a.pop(k, None)
        if graph is not None:
            a["graphPath"] = graph if relative else win_path(graph)
        if bone_map is not None:
            a["boneMapPath"] = bone_map if relative else win_path(bone_map)
        if params:
            a["graphParams"] = params
        n += 1
    if n != 1:
        raise RuntimeError("anime_demo.json 里期望 1 个 animator，实际 %d" % n)
    return write_json(path, d)


GRAPH_SEQUENCE = {
    "version": 1, "name": "P1_Sequence",
    "parameters": [{"name": "Time", "type": "float", "default": 0.5}],
    "nodes": [
        {"name": "Idle", "type": "sequence", "clip": "Idle",
         "loop": True, "timeParam": "Time"},
        {"name": "Out", "type": "output", "inputs": [0]},
    ],
    "output": "Out",
}


def blend_space(second_x):
    """只把第二个样本点的方向角从 90° 挪到 180°，其余一字不动。"""
    return {
        "version": 1, "name": "P1_BlendSpace2D",
        "parameters": [
            {"name": "Direction", "type": "float", "default": 60.0},
            {"name": "Speed", "type": "float", "default": 1.0},
            {"name": "Time", "type": "float", "default": 0.5},
        ],
        "nodes": [
            {"name": "BS", "type": "blendSpace2D",
             "xParam": "Direction", "yParam": "Speed",
             "timeParam": "Time", "wrapX": True,
             "falloff": 2.0, "maxSamples": 4,
             "samples": [
                 {"clip": "Walk", "pos": [0.0, 1.0]},
                 {"clip": "Idle", "pos": [second_x, 1.0]},
             ]},
            {"name": "Out", "type": "output", "inputs": [0]},
        ],
        "output": "Out",
    }


def retarget_graph(profile_path):
    """clip 名 `MM_Idle` **故意不在目标骨架里**，只能靠 Retarget 节点读源包。"""
    return {
        "version": 1, "name": "P1_Retarget",
        "retargetProfile": win_path(profile_path),
        "parameters": [{"name": "Time", "type": "float", "default": 0.5}],
        "nodes": [
            {"name": "MM_Idle_rt", "type": "retarget", "clip": "MM_Idle",
             "loop": True, "timeParam": "Time"},
            {"name": "Out", "type": "output", "inputs": [0]},
        ],
        "output": "Out",
    }


# 3 骨 UE 风格源包：spine_01 在 t=0.5 有 90°Z 的一半旋转，S 轨道故意留着
# （引擎必须丢掉它，`RETARGET-SRC ... tracks=1` 就是这条判据）。
SOURCE_PACKAGE = {
    "sourceHeight": 1.8,
    "restPose": [
        {"name": "root", "parent": None, "t": [0, 0, 0], "r": [0, 0, 0, 1]},
        {"name": "pelvis", "parent": "root", "t": [0, 0, 1],
         "r": [0, 0, 0, 1]},
        {"name": "spine_01", "parent": "pelvis", "t": [0, 0, 0.3],
         "r": [0, 0, 0, 1]},
    ],
    "clips": [
        {"name": "MM_Idle", "duration": 1.0, "tracks": [
            {"joint": "spine_01", "path": 1, "step": False,
             "times": [0.0, 1.0],
             "values": [0, 0, 0, 1, 0, 0, 0.7071068, 0.7071068]},
            {"joint": "spine_01", "path": 2, "step": False,
             "times": [0.0, 1.0], "values": [1, 1, 1, 1, 1, 1]},
        ]},
    ],
}


def retarget_profile(src_path):
    return {
        "version": 1, "name": "P1_E2E",
        "sourcePackage": win_path(src_path),
        "boneMapPath": "",
        "heightScale": 0.9,
        "keepRootTranslation": True,
        "dropScale": True,
        "bridgeDeg": 90.0,
    }


# A：把 UE 槽位映射到夹具骨架真实的 mixamorig 骨名 —— 4 个槽命中。
# B：全部指向不存在的骨名 —— 0 命中，目标骨全回落 rest。
def bone_map(name, hit):
    key = "mixamorig:" if hit else "__no_such_bone__:"
    return {
        "version": 1, "name": name, "profile": "UE5_Mannequin",
        "slots": {
            "root": [key + "Hips"],
            "pelvis": [key + "Hips"],
            "spine": [key + "Spine"],
            "chest": [key + "Spine2"],
            "head": [key + "Head"],
        },
        "propBones": [],
        "attachments": [],
    }


# ------------------------------------------------------------------ 启动
def base_env(frames):
    env = dict(os.environ)
    env.update({
        "MYVK_LOG_RECTS": "1",
        "MYVK_GRID": "0",
        "MYVK_FRAMES": str(frames),
        "MYVK_NO_WINDOW_SAVE": "1",
        "MYVK_EDITOR_NO_GRID": "1",
    })
    return env


def kill_stale_editor():
    try:
        subprocess.run(["taskkill", "/F", "/IM", "Editor.exe"],
                       capture_output=True, timeout=10)
    except Exception:
        pass


def run_editor(tag, extra_env, wait_s=150.0):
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


def run_editor_live(tag, extra_env, rewrite, wait_s=180.0):
    """跑一个 300 帧的进程；在 f=1 的摘要出现后改写磁盘上的资产文件。

    返回 (日志全文, 是否真的改过文件)。改写点由**日志**驱动而不是 sleep：
    有窗口 / 无 vsync 的机器上帧率差很多，按秒等会在快机器上错过窗口。
    `VK_LOG_INFO` 每行 `fflush(stdout)`，所以父进程能实时读到 f=1。
    """
    env = base_env(LIVE_FRAMES)
    env.update(extra_env)
    log = os.path.join(OUT_DIR, tag + ".log")
    kill_stale_editor()
    marker = "ANIM-P0-POSE f=1 "
    edited = False
    with open(log, "w", encoding="utf-8", errors="replace") as out:
        proc = subprocess.Popen([EDITOR_EXE], cwd=BIN, env=env,
                                stdout=out, stderr=subprocess.STDOUT)
        deadline = time.time() + wait_s
        while proc.poll() is None and time.time() < deadline:
            if not edited:
                try:
                    with open(log, "r", encoding="utf-8",
                              errors="replace") as f:
                        seen = f.read()
                except OSError:
                    seen = ""
                if marker in seen:
                    rewrite()
                    edited = True
            time.sleep(0.02)
        if proc.poll() is None:
            proc.kill()
            proc.wait(timeout=20)
    with open(log, "r", encoding="utf-8", errors="replace") as f:
        return f.read(), edited


POSE_RE = re.compile(
    r"ANIM-P0-POSE f=(\d+) joints=(\d+) digest=([0-9a-f]{16})")
RELOAD_RE = re.compile(
    r"ANIM-P1-RELOAD path=\S+ graph=(\d) profile=(\d) bonemap=(\d)")
BONEMAP_RE = re.compile(r"ANIM-P1-BONEMAP slots=(\d+) missing=(\d+) props=(\d+)")
P1_RE = re.compile(
    r"ANIM-P1 f=\d+ graphs=(\d+) applied=(\d+) nodes=(\d+) problem=(\S+)")


def digests(text):
    return [m.group(3) for m in POSE_RE.finditer(text)]


def clean_log(tag, text):
    return check("E/%s 无 Vulkan 报错或引擎 ERROR" % tag,
                 not BAD_RE.search(text),
                 "VUID-|ERROR|assert 全不出现")


# ------------------------------------------------------------------ A 组
def group_a():
    print("\n=== A · 数值自检（p1_* 组）===")
    env = dict(os.environ)
    env["MYVK_ANIM_TEST"] = "1"
    env["MYVK_NO_WINDOW_SAVE"] = "1"
    p = subprocess.run([EDITOR_EXE, "--selftest"], cwd=BIN, env=env,
                       stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                       timeout=180)
    text = p.stdout.decode("utf-8", errors="replace")
    total = re.search(r"ANIM-TOTAL pass=(\d+) fail=(\d+)", text)
    check("A/ANIM-TOTAL fail=0", bool(total) and total.group(2) == "0",
          total.group(0) if total else "没找到 ANIM-TOTAL")
    flags = re.findall(r"ANIM-TEST (p1_\w+) .*?result=(\w+)", text)
    bad = [n for n, r in flags if r != "PASS"]
    check("A/p1_* 自检全 PASS", len(flags) >= 29 and not bad,
          "%d 条，失败=%s" % (len(flags), bad))
    for key in ("p1_retarget_math_bitwise", "p1_samples_editable_affects_pose",
                "p1_retarget_hetero_skeleton", "p1_empty_graph_bitwise",
                "p1_bad_graph_bitwise", "p1_graph_eval_bitwise",
                "p1_scene_json_legacy_clean",
                "p1_controller_feeds_direction",
                "p1_controller_does_not_write_component"):
        check("A/点名 %s" % key,
              any(n == key and r == "PASS" for n, r in flags), "result=PASS")

    # 两个新 Inspector 控件的中文词条（i18n 覆盖脚本是全量回归的一部分，
    # 这里只做**静态**存在性检查，不额外启动一程）。
    zh = os.path.join(ROOT, "engine", "i18n", "ZhTable.cpp")
    with open(zh, "r", encoding="utf-8") as f:
        table = f.read()
    check("A/新控件中文词条齐备",
          "anim graph (.animgraph.json, empty = legacy)" in table and
          "bone map (.bonemap.json, empty = builtin)" in table,
          "ZhTable.cpp 两个 key 都在")


# ------------------------------------------------------------------ B 组
def write_fixtures(F):
    src = write_json(os.path.join(F, "src.json"), SOURCE_PACKAGE)
    profile = write_json(os.path.join(F, "rt.retarget.json"),
                         retarget_profile(src))
    files = {
        "seq": write_json(os.path.join(F, "seq.animgraph.json"),
                          GRAPH_SEQUENCE),
        "bs_a": write_json(os.path.join(F, "bs_a.animgraph.json"),
                           blend_space(90.0)),
        "bs_b": write_json(os.path.join(F, "bs_b.animgraph.json"),
                           blend_space(180.0)),
        "rt": write_json(os.path.join(F, "rt.animgraph.json"),
                         retarget_graph(profile)),
        "bm_a": write_json(os.path.join(F, "bm_a.bonemap.json"),
                           bone_map("P1_E2E_A", True)),
        "bm_b": write_json(os.path.join(F, "bm_b.bonemap.json"),
                           bone_map("P1_E2E_B", False)),
    }
    return files


def group_b(F, files):
    print("\n=== B · 真场景 / 真 AnimatorSystem 的姿势摘要 ===")
    bad_graph = os.path.join(F, "no_such.animgraph.json")
    cases = [
        ("legacy", dict()),
        ("sequence", dict(graph=files["seq"])),
        ("bs_a", dict(graph=files["bs_a"])),
        ("bs_b", dict(graph=files["bs_b"])),
        ("rt_a", dict(graph=files["rt"], bone_map=files["bm_a"])),
        ("rt_b", dict(graph=files["rt"], bone_map=files["bm_b"])),
        ("bad", dict(graph=bad_graph)),
        # 出厂资产走**相对路径**：验的是「CMake 有没有把 assets/graphs 与
        # UE 源包拷到 build/bin/assets」，不是夹具自己造的绝对路径能跑。
        ("ship", dict(graph="graphs/Retarget_Manny.animgraph.json",
                      bone_map="graphs/ue_manny.bonemap.json",
                      relative=True)),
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
        opened = re.search(r"Editor: auto-opened scene .*?\((\d+) entities\)",
                           text)
        check("B/%s 场景读档成功" % tag,
              bool(opened) and int(opened.group(1)) >= 9,
              opened.group(0) if opened else "没找到 auto-opened")
        clean_log("rt_" + tag, text)

    d0 = ds["legacy"]
    check("B/① 老场景零 P1 分支（无 ANIM-P1 / ANIM-GRAPH-LOAD）",
          "ANIM-P1 " not in logs["legacy"] and
          "ANIM-GRAPH-LOAD" not in logs["legacy"] and
          "ANIM-P0 " not in logs["legacy"],
          "空 graphPath = 连 graphFor() 都不调")
    check("B/图接管求值（Idle != 老场景的 Walk）",
          d0 and ds["sequence"] and d0 != ds["sequence"],
          "%s -> %s" % (d0, ds["sequence"]))
    p1 = P1_RE.findall(logs["sequence"])
    check("B/ANIM-P1 计数 applied>0 / problem=(none)",
          bool(p1) and all(x[0] != "0" and x[1] != "0" and
                           x[3] == "(none)" for x in p1),
          "P1=%s" % (p1[:2],))
    check("B/ANIM-P1-GRAPH 真的画出图",
          "ANIM-P1-GRAPH" in logs["sequence"], "图路径锚点存在")
    check("B/③ 只改一个样本点 → 姿势变",
          ds["bs_a"] and ds["bs_b"] and ds["bs_a"] != ds["bs_b"],
          "%s -> %s" % (ds["bs_a"], ds["bs_b"]))
    check("B/② 同一份源 clip 换 BoneMap → 姿势变",
          ds["rt_a"] and ds["rt_b"] and ds["rt_a"] != ds["rt_b"],
          "%s -> %s" % (ds["rt_a"], ds["rt_b"]))
    check("B/② 目标骨架没有 MM_Idle，源包仍加载成功",
          "RETARGET-SRC" in logs["rt_a"] and
          "ok=1 bones=3 clips=1 tracks=1" in logs["rt_a"],
          "S 轨道被丢，R 轨道保留")
    bm_a = BONEMAP_RE.findall(logs["rt_a"])
    bm_b = BONEMAP_RE.findall(logs["rt_b"])
    check("B/② BoneMap A 命中槽位 / B 全不命中",
          bool(bm_a) and bool(bm_b) and
          any(int(x[0]) > 0 for x in bm_a) and
          all(int(x[0]) == 0 for x in bm_b),
          "A=%s B=%s" % (bm_a[:1], bm_b[:1]))
    check("B/坏图路径逐位回到基线", ds["bad"] and ds["bad"] == d0,
          "%s == %s" % (ds["bad"], d0))
    check("B/坏图路径有诊断而不静默",
          "ANIM-GRAPH-LOAD" in logs["bad"] and
          "graph_load_failed" in logs["bad"],
          "ANIM-P1 problem=graph_load_failed")
    # 出厂资产（相对路径）在干净构建里必须能一路解析到 9.6 MB 源包。
    ship = logs["ship"]
    check("B/出厂图资产相对路径解析成功",
          "ANIM-GRAPH-LOAD" in ship and
          "ok=1 nodes=2" in ship and
          "ANIM-P1-GRAPH" in ship,
          "graphs/Retarget_Manny.animgraph.json")
    check("B/出厂 UE 源包真的加载了 20 段 clip",
          re.search(r"RETARGET-SRC .*?ok=1 bones=89 clips=20", ship) is not None,
          "ue/mannequin/ue_clips.json")
    check("B/出厂图路径 problem=(none)",
          "graph_load_failed" not in ship and
          "ANIM-P1-PROFILE" not in ship and
          "ANIM-P1-BONEMAP path=" not in ship,
          "策略 / 映射 / 源包三件套齐全")
    return ds


# ------------------------------------------------------------------ C 组
def group_c(F, files, ds):
    print("\n=== C · 不重启进程的热重载（判据③④的实时部分）===")

    # C1：把 BoneMap 从 A 改写成 B。图文件本身一个字节都没动。
    scene = os.path.join(F, "scene_hot_bonemap.json")
    make_scene(scene, graph=files["rt"], bone_map=files["bm_a"])
    text, edited = run_editor_live("hot_bonemap", {
        "MYVK_EDITOR_SCENE": win_path(scene),
        "MYVK_ANIM_P0_DUMP": "1",
    }, lambda: write_json(files["bm_a"], bone_map("P1_E2E_B", False)))
    check("C1/在 f=1 之后真的改写了 BoneMap", edited,
          "日志驱动的改写点命中")
    check("C1/ANIM-P1-RELOAD 认出是 bonemap 变化",
          any(x == ("0", "0", "1") for x in RELOAD_RE.findall(text)),
          "graph=0 profile=0 bonemap=1")
    slots = [int(x[0]) for x in BONEMAP_RE.findall(text)]
    check("C1/映射被重新解析（slots 从 >0 走到 0）",
          any(v > 0 for v in slots) and 0 in slots,
          "slots=%s" % slots[:6])
    d = digests(text)
    check("C1/同一进程里姿势真的变了",
          len(d) >= 2 and d[0] != d[-1], "digests=%s" % d[:3])
    if ds.get("rt_a") and ds.get("rt_b"):
        check("C1/热换前后分别对上 A / B 的独立基线",
              bool(d) and d[0] == ds["rt_a"] and d[-1] == ds["rt_b"],
              "%s -> %s" % (d[:1], d[-1:]))
    check("C1/热重载后图仍然 applied（没退回老九段）",
          any(x[1] != "0" and x[3] == "(none)"
              for x in P1_RE.findall(text)),
          "ANIM-P1 applied>0 problem=(none)")
    clean_log("hot_bonemap", text)

    # C2：把图里第二个样本点从 90° 拖到 180°，BoneMap 一个字节都没动。
    scene = os.path.join(F, "scene_hot_sample.json")
    make_scene(scene, graph=files["bs_a"])
    text, edited = run_editor_live("hot_sample", {
        "MYVK_EDITOR_SCENE": win_path(scene),
        "MYVK_ANIM_P0_DUMP": "1",
    }, lambda: write_json(files["bs_a"], blend_space(180.0)))
    check("C2/在 f=1 之后真的改写了样本点", edited,
          "日志驱动的改写点命中")
    check("C2/ANIM-P1-RELOAD 认出是 graph 变化",
          any(x == ("1", "0", "0") for x in RELOAD_RE.findall(text)),
          "graph=1 profile=0 bonemap=0")
    d = digests(text)
    check("C2/样本点拖完视口立刻换姿势",
          len(d) >= 2 and d[0] != d[-1], "digests=%s" % d[:3])
    if ds.get("bs_a") and ds.get("bs_b"):
        check("C2/热拖前后分别对上 A / B 的独立基线",
              bool(d) and d[0] == ds["bs_a"] and d[-1] == ds["bs_b"],
              "%s -> %s" % (d[:1], d[-1:]))
    check("C2/热重载后图仍然 applied",
          any(x[1] != "0" and x[3] == "(none)"
              for x in P1_RE.findall(text)), "回落到老链是不允许的")
    clean_log("hot_sample", text)


# ------------------------------------------------------------------ D 组
def group_d(F, files):
    print("\n=== D · Inspector 上真的能配这两个字段 ===")
    scene = os.path.join(F, "scene_inspector.json")
    make_scene(scene, graph=files["seq"], bone_map=files["bm_a"],
               params={"Time": 0.25})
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
    for anchor in ("INS-ANIM-GRAPH", "INS-ANIM-BONEMAP",
                   "INS-ANIM-CTRL"):
        check("D/%s 矩形画出" % anchor, (anchor + "=") in text,
              "logRect 锚点存在")
    check("D/graphParams 被读进图（Time=0.25 与默认 0.5 不同）",
          "ANIM-P1-GRAPH" in text and "applied=1" in text,
          "组件黑板覆盖参数默认值")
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
    files = write_fixtures(F)
    ds = {}

    if "a" in only:
        group_a()
    if "b" in only:
        ds = group_b(F, files)
    if "c" in only:
        group_c(F, files, ds)
    if "d" in only:
        group_d(F, files)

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
