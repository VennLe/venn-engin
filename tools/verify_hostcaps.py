#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""宿主一致性（P0-5，2026-12-14）验收。

验什么
======
交互层方案 `docs/interaction_layer_2026-12-14.md` §4 的四条：

  1. 编辑器 Play 补齐脚本能力（`playSequence` / `playAnim` / `spawn` /
     `showDialogue`）；不补的必须**明确报错**并登记在案。
  2. 变换 → 物理体：脚本 / 交互 tween 改了实体变换，刚体**同一帧**跟上；
     静态体被脚本移动时打 `PHYS-STATIC-MOVED`。
  3. 能力矩阵 `--selftest hostcaps` + 两个宿主各打一份 `HOSTCAP`，逐行 diff，
     差异必须是有意为之且登记在案。
  4. 编辑器 Play 与 Game.exe 跑**同一场景、同一脚本**，日志逐行相同。

四组
====
A 表完整性：解析 `ScriptEngine.h` 的 `std::function` 字段 vs `HostCaps.cpp`
  的登记（漏登记 = 这个能力在两个宿主里都"查不到"，而 diff 会报"一致"），
  再跑 `--selftest hostcaps`。
B 两宿主矩阵：各起一次进程打 `HOSTCAP`，名字集合必须相同，差异只能是
  **登记白名单**里的那两条（`loadScene` / `openUI`）。
C 同一场景同一脚本：两边打出来的 `E2E-*` 行**逐行相同**。
D 变换 → 刚体：动态体 / 运动学体 / 静态体三条路径各有一个锚点。

⚠ 纪律：不改任何既有 verify_*.py 的判据。GUI 脚本必须串行跑。
⚠ `--only X` 时**每个组自己 write_probe()** —— 上一组结尾会把探针删掉。
⚠ 二进制挑选与 `verify_interaction.py` 同一条回退（Debug 坏了退 build-rel）。

用法：
    python tools/verify_hostcaps.py
    python tools/verify_hostcaps.py --only A
"""

import argparse
import json
import os
import re
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)

import verify_flags as F  # noqa: E402

ROOT = os.path.dirname(HERE)
ASSETS = F.ASSETS
SRC_SCENE = F.SRC_SCENE

# ---- 二进制：与 verify_interaction 同一条回退 ----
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
            print("[警告] Debug 与 build-rel 的 Editor.exe 都不可用，B/C/D 组会失败")

if _ED_BIN:
    BIN = F.BIN = _ED_BIN
    F.EDITOR = os.path.join(_ED_BIN, "Editor.exe")
    ASSETS = F.ASSETS = os.path.join(_ED_BIN, "assets")
    SRC_SCENE = F.SRC_SCENE = os.path.join(
        ASSETS, "scenes", "levels", "script_demo.json")

GAME = os.path.join(F.BIN, "Game.exe")

SCENE_REL = "scenes/_hostcaps_probe.json"
SCRIPT_REL = "scripts/_hostcaps_probe.vks"

# ---- 有意的能力差集（每条必须有理由）----
# ⚠ 加进这里 = 显式断言"这条能力差是有意的"。真正的一致性目标是**空表**。
ALLOWED_GAPS = {
    "act.loadScene": "编辑器 Play 换场景要同时处理编辑场景 / undo 栈 / 面板状态，"
                     "这一轮不做；保持明确报错（装了半套比不装更糟）",
    "act.openUI": "编辑器视口没有 Game UI 画布 / 绑定 / 输入那套（字幕同理）",
}

# ---- 本轮要求**两个宿主都装**的能力 ----
MUST_BE_INSTALLED = [
    "act.playSequence", "act.playAnim", "act.spawn", "act.showDialogue",
    "act.syncBodyFromScene",
    # P1-1：脚本内建 tween。落点是同一个交互运行时（规则补间与脚本补间的
    # "一个通道一个 tween" 不变量只能在一处守住），所以两个宿主必须都接。
    "act.tweenEntity", "act.stopTweens",
]

results = []


def check(name, ok, detail=""):
    results.append((name, bool(ok), detail))
    print("[%s] %s  %s" % ("PASS" if ok else "FAIL", name, detail))


# ---------------------------------------------------------------- 夹具

PROBE_VKS = """\
# _hostcaps_probe.vks —— P0-5 宿主一致性夹具（**不是资产**，跑完由脚本删掉）
#
# 两条纪律：
#   · 只打**与宿主无关**的确定性行（布尔 / 旗标 / 状态名）—— 实体 id、位置、
#     物理步进时序在两个宿主里本来就不同，拿它们比对是自找假红。
#   · 挪刚体的动作放在 `on update` 的第 5 帧，不放 `on start`：编辑器是
#     **先跑脚本、后建物理世界**（`if (!m_physics) buildPhysicsWorld()` 排在
#     `runRuntimeScripts` 之后），第一帧同步会找不到刚体。
#
# ⚠ **`let` 只允许出现在顶层**（`ScriptEngine.cpp` 的 `parseLet`：`m_depth > 0`
#   直接报 "let is only allowed at the top level"）。声明区（开头连续的 let）
#   在 phase 0 跑，早于 `on start`；块内要用就**顶层声明 + 块内普通赋值**。
#   写错了不会崩、不会红 —— 整个脚本"not runnable"，E2E 行一条都不打，
#   表现成"两个宿主都没跑起来"，很容易误判成宿主问题。
#
# ⚠ **交互动词四件全部作用于 self**（`kBuiltins` 里 `interactState` 的 arity
#   是 0）：`interactState()` / `setInteractState(name)` /
#   `setInteractable(on)` 都不收实体参数，`emitEvent(name)` 更是全局的。
#   所以这份脚本**必须挂在门实体上**（`write_probe()` 里 script 挂在 HC_Door），
#   从别的实体 `interactState(door)` 会在**编译期**报
#   "expects 0 argument(s), got 1" → 整份脚本 not runnable。

let ticks = 0
let door = 0
let dyn = 0
let kin = 0
let sta = 0

on start {
    print("E2E-01 start")
    setFlag("hc_probe", 1)
    print("E2E-02 flag", getFlag("hc_probe"))
    print("E2E-03 table", tableHas("__hc_nope__"))
    door = find("HC_Door")
    print("E2E-04 found", exists(door))
    print("E2E-05 state", interactState())
    setInteractState("open")
    print("E2E-06 state", interactState())
    print("E2E-07 toggle", setInteractable(false))
    print("E2E-08 toggle", setInteractable(true))
    emitEvent("hc.event")
    print("E2E-09 emit", 1)
}

on update {
    ticks = ticks + 1
    if (ticks == 5) {
        dyn = find("HC_Dyn")
        kin = find("HC_Kin")
        sta = find("HC_Static")
        setPos(dyn, vec3(1.0, 0.0, 2.0))
        setRot(dyn, vec3(0.0, 0.0, -90.0))
        setPos(kin, vec3(2.0, 0.0, 2.0))
        setPos(sta, vec3(3.0, 0.0, 2.0))
        print("E2E-10 moved", 1)
    }
}
"""


def _entity(name, pos, extra):
    e = {
        "name": name,
        "transform": {"position": list(pos), "rotation": [0.0, 0.0, 0.0],
                      "scale": [1.0, 1.0, 1.0]},
        "parent": -1,
        "visible": True,
        "castShadow": False,
        "mesh": {"kind": "builtin", "shape": "cube", "size": 1.0,
                 "name": "hc_" + name.lower()},
        "primitive": {"kind": "cube", "size": 1.0, "radius": 0.5,
                      "segments": 48, "rings": 24},
    }
    e.update(extra)
    return e


def write_probe():
    """每个组自己写一遍（`--only X` 时上一组可能已经把它删了）。"""
    script_path = os.path.join(ASSETS, SCRIPT_REL.replace("/", os.sep))
    os.makedirs(os.path.dirname(script_path), exist_ok=True)
    with open(script_path, "w", encoding="utf-8") as f:
        f.write(PROBE_VKS)

    with open(SRC_SCENE, "r", encoding="utf-8") as f:
        demo = json.load(f)

    player = {
        "name": "Player",
        "transform": {"position": [0.0, 0.0, 0.0], "rotation": [0.0, 0.0, 0.0],
                      "scale": [1.0, 1.0, 1.0]},
        "parent": -1,
        "visible": True,
        "castShadow": False,
        "mesh": {"kind": "builtin", "shape": "cylinder", "size": 1.0,
                 "name": "hc_player"},
        "character": {"radius": 0.35, "halfHeight": 0.55},
    }
    # ⚠ 脚本挂在**门**上：交互动词四件都作用于 self（见 PROBE_VKS 顶部注释）。
    door = _entity("HC_Door", (6.0, 0.0, 0.0), {
        "interactable": {
            "shape": "capsule", "radius": 1.2, "halfHeight": 0.9,
            "state": "closed", "input": "Interact", "auto": False,
            "rules": [],
        },
        "script": {"path": SCRIPT_REL, "enabled": True, "timeScale": 1.0},
    })
    dyn = _entity("HC_Dyn", (10.0, 0.0, 1.0), {
        "rigidbody": {"bodyType": 2, "shape": 2, "halfExtents": [0.5, 0.5, 0.5],
                      "density": 500.0, "useGravity": False, "allowSleep": False},
    })
    kin = _entity("HC_Kin", (12.0, 0.0, 1.0), {
        "rigidbody": {"bodyType": 1, "shape": 2, "halfExtents": [0.5, 0.5, 0.5],
                      "density": 500.0, "useGravity": False, "allowSleep": False},
    })
    # 只有 CollisionComponent（无 RigidBody / Trigger）→ ScenePhysics 把它
    # 提升成 **Static** 体（`staticColliders`）。脚本挪它就是"看不见的墙"。
    sta = _entity("HC_Static", (14.0, 0.0, 1.0), {
        "collision": {"shape": "capsule", "position": [0.0, 0.0, 0.0],
                      "rotation": [0.0, 0.0, 0.0], "scale": [1.0, 1.0, 1.0],
                      "capsuleRadius": 0.5, "capsuleHalfHeight": 0.5,
                      "solid": True, "showWireframe": False},
    })

    scene = {
        "version": demo.get("version", 1),
        "generator": "verify_hostcaps.py",
        "camera": demo.get("camera", {}),
        "light": demo.get("light", {}),
        "physics": demo.get("physics", {}),
        "entities": [player, door, dyn, kin, sta],
    }
    out = os.path.join(ASSETS, SCENE_REL.replace("/", os.sep))
    os.makedirs(os.path.dirname(out), exist_ok=True)
    with open(out, "w", encoding="utf-8") as f:
        json.dump(scene, f, ensure_ascii=False, indent=1)


def remove_probe():
    for rel in (SCENE_REL, SCRIPT_REL):
        p = os.path.join(ASSETS, rel.replace("/", os.sep))
        try:
            if os.path.isfile(p):
                os.remove(p)
        except Exception:                                      # noqa: BLE001
            pass


def run_game(frames=150, timeout=240):
    """起 Game.exe。⚠ 不用 `verify_audio.run`：它的 `cwd` 钉在它自己的
    BIN_DIR（Debug），而这里的二进制可能是 build-rel 的 —— 资产相对路径会错。"""
    env = dict(os.environ)
    env.pop("MYVK_ASSET_DIR", None)
    env["MYVK_HOSTCAPS"] = "1"
    env["MYVK_LOG_SCRIPT_PRINT"] = "1"
    try:
        p = subprocess.run([GAME, "--scene", SCENE_REL, "--frames", str(frames)],
                           cwd=os.path.dirname(GAME), env=env,
                           stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                           text=True, encoding="utf-8", errors="replace",
                           timeout=timeout)
    except (OSError, subprocess.TimeoutExpired) as e:          # noqa: BLE001
        print("  ⚠ Game.exe 没跑起来：%s" % e)
        return []
    return p.stdout.splitlines()


def run_editor(wait_tag="E2E-10", timeout=90.0):
    # ⚠ `run_editor` 的 `wait_tag` 是"日志里出现这个串就继续"，不是超时。
    # 编辑器要把 `MYVK_LOG_SCRIPT_PRINT=1` 打开才会打 `VKS-PRINT`（脚本的
    # print 默认只进面板 —— 用户脚本每帧打印会淹掉日志）。
    proc, hwnd, tap = F.run_editor(
        panel="gameplay", scene=SCENE_REL, console_cmd="", play=True,
        wait_tag=wait_tag, wait_secs=60.0, timeout=timeout,
        env_extra={"MYVK_HOSTCAPS": "1", "MYVK_LOG_SCRIPT_PRINT": "1"})
    ok = bool(hwnd)
    lines = F.snap(tap) if hwnd else []
    F.close(proc)
    return lines if ok else None


def hostcaps_of(lines, host):
    """`HOSTCAP host=<host> name=<n> installed=<0|1>` → {name: bool}。"""
    out = {}
    for l in lines:
        m = re.search(r"HOSTCAP host=%s name=(\S+) installed=(\d)" % host, l)
        if m:
            out[m.group(1)] = (m.group(2) == "1")
    return out


def summary_of(lines, host):
    for l in lines:
        m = re.search(r"HOSTCAP-SUMMARY host=%s total=(\d+) installed=(\d+)" % host,
                      l)
        if m:
            return int(m.group(1)), int(m.group(2))
    return None


def e2e_lines(lines):
    """两边前缀不同（`GAME-SCRIPT print <path>:` / `VKS-PRINT <path>:`），
    只取冒号后面的正文 —— 那才是"同一份脚本说的话"。"""
    out = []
    for l in lines:
        m = re.search(r"(?:GAME-SCRIPT print|VKS-PRINT) (\S+): (E2E-.*)$", l)
        if m:
            out.append(m.group(2).strip())
    return out


# ---------------------------------------------------------------- A

def _struct_body(src, name):
    m = re.search(r"struct\s+%s\s*\{" % name, src)
    if not m:
        return ""
    depth = 1
    i = m.end()
    while i < len(src) and depth > 0:
        if src[i] == "{":
            depth += 1
        elif src[i] == "}":
            depth -= 1
        i += 1
    return src[m.end():i - 1]


def _fields(body):
    """`std::function<...> a, b;` → ['a', 'b']（先剥掉行注释）。"""
    lines = []
    for ln in body.splitlines():
        lines.append(ln.split("//")[0])
    text = "\n".join(lines)
    out = []
    for m in re.finditer(r"std::function<[^;]*?>\s*([A-Za-z_][A-Za-z0-9_]*(?:\s*,"
                         r"\s*[A-Za-z_][A-Za-z0-9_]*)*)\s*;", text):
        for nm in m.group(1).split(","):
            out.append(nm.strip())
    return out


def group_a():
    print("\n-- A · 表完整性（静态解析 + 自检）--")
    with open(os.path.join(ROOT, "engine", "script", "ScriptEngine.h"),
              encoding="utf-8") as f:
        hdr = f.read()
    with open(os.path.join(ROOT, "engine", "script", "HostCaps.cpp"),
              encoding="utf-8") as f:
        cpp = f.read()

    declared = set()
    for f in _fields(_struct_body(hdr, "ScriptJointActions")):
        declared.add("act.joints." + f)
    for f in _fields(_struct_body(hdr, "ScriptWorldActions")):
        declared.add("act." + f)
    for f in _fields(_struct_body(hdr, "ScriptHost")):
        declared.add("host." + f)

    registered = set(re.findall(r'VENN_CAP\("([^"]+)"', cpp))

    missing = sorted(declared - registered)
    extra = sorted(registered - declared)
    check("[A] 表覆盖了 ScriptEngine.h 的每个回调", not missing,
          "漏登记=%s" % missing[:6])
    check("[A] 表里没有不存在的字段", not extra, "多余=%s" % extra[:6])
    check("[A] 条数对得上", len(declared) == len(registered),
          "declared=%d registered=%d" % (len(declared), len(registered)))

    out = F.run_game_selftest("hostcaps")
    tot = [l for l in out.splitlines() if "HOSTCAPS-TOTAL " in l]
    check("[A] HOSTCAPS-TOTAL 出现", len(tot) == 1, tot[:1])
    if tot:
        check("[A] 表自检全绿", "fail=0" in tot[0], tot[0])
    for key in ("H2.no-duplicate-names", "H3.sorted-by-name",
                "H5.default-host-installs-nothing",
                "H6.one-install-lights-one", "H7.report-line-count"):
        hit = [l for l in out.splitlines() if (" %s " % key) in l]
        check("[A] %s" % key, bool(hit) and "result=PASS" in hit[0], hit[:1])


# ---------------------------------------------------------------- B

def group_b():
    print("\n-- B · 两宿主能力矩阵 --")
    write_probe()
    try:
        glines = run_game(frames=30)
        elines = run_editor()
    finally:
        remove_probe()

    check("[B] Game.exe 打出了矩阵", bool(hostcaps_of(glines, "runtime")),
          "n=%d" % len(hostcaps_of(glines, "runtime")))
    if elines is None:
        check("[B] 编辑器起不来", False, "run_editor 失败")
        return
    g = hostcaps_of(glines, "runtime")
    e = hostcaps_of(elines, "editor")
    check("[B] 编辑器打出了矩阵", bool(e), "n=%d" % len(e))
    if not g or not e:
        return

    check("[B] 两边名字集合相同", set(g) == set(e),
          "只在运行时=%s 只在编辑器=%s" % (sorted(set(g) - set(e))[:4],
                                          sorted(set(e) - set(g))[:4]))
    diff = sorted(k for k in g if k in e and g[k] != e[k])
    check("[B] 差异只在登记白名单里", set(diff) <= set(ALLOWED_GAPS),
          "diff=%s" % diff)
    check("[B] 白名单里的每一条都真的差着",
          all(k in diff for k in ALLOWED_GAPS),
          "白名单=%s" % sorted(ALLOWED_GAPS))
    for k, why in sorted(ALLOWED_GAPS.items()):
        check("[B] %s 只在运行时可用（%s）" % (k, why),
              g.get(k) is True and e.get(k) is False,
              "runtime=%s editor=%s" % (g.get(k), e.get(k)))
    for k in MUST_BE_INSTALLED:
        check("[B] %s 两个宿主都装了" % k, g.get(k) is True and e.get(k) is True,
              "runtime=%s editor=%s" % (g.get(k), e.get(k)))

    gs, es = summary_of(glines, "runtime"), summary_of(elines, "editor")
    check("[B] summary 行对得上", gs is not None and es is not None
          and gs[0] == es[0], "runtime=%s editor=%s" % (gs, es))


# ---------------------------------------------------------------- C / D

def group_cd():
    print("\n-- C/D · 同一场景同一脚本 + 变换→刚体 --")
    write_probe()
    try:
        glines = run_game(frames=150)
        elines = run_editor()
    finally:
        remove_probe()

    if elines is None:
        check("[C] 编辑器起不来", False, "run_editor 失败")
        return

    ge, ee = e2e_lines(glines), e2e_lines(elines)
    check("[C] 两边都打出了 E2E 行", len(ge) >= 8 and len(ee) >= 8,
          "runtime=%d editor=%d" % (len(ge), len(ee)))
    check("[C] 逐行相同", ge == ee,
          "runtime=%s\n        editor=%s" % (ge[:12], ee[:12]))
    for want in ("E2E-01 start", "E2E-02 flag 1", "E2E-05 state closed",
                 "E2E-06 state open", "E2E-10 moved 1"):
        check("[C] 关键行 %r 两边都有" % want,
              any(l.startswith(want) for l in ge) and
              any(l.startswith(want) for l in ee), "")

    # ---- D：变换 → 刚体 ----
    for tag, lines in (("runtime", glines), ("editor", elines)):
        joined = "\n".join(lines)
        check("[D] %s 动态体被同步" % tag,
              re.search(r"PHYS-BODY-SYNC entity=\d+ body=\d+ type=dynamic", joined)
              is not None, "")
        check("[D] %s 运动学体交给 syncKinematic" % tag,
              "type=kinematic mode=deferred-to-syncKinematic" in joined, "")
        check("[D] %s 静态体被同步" % tag,
              re.search(r"PHYS-BODY-SYNC entity=\d+ body=\d+ type=static", joined)
              is not None, "")
        check("[D] %s 静态体移动有告警" % tag,
              "PHYS-STATIC-MOVED" in joined, "")


# ---------------------------------------------------------------- main

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--only", default="")
    args = ap.parse_args()
    only = args.only.upper()

    if not only or "A" in only:
        group_a()
    if not only or "B" in only:
        group_b()
    if not only or "C" in only or "D" in only:
        group_cd()

    bad = [r for r in results if not r[1]]
    print("\n==== %d/%d ====" % (len(results) - len(bad), len(results)))
    for name, _, detail in bad:
        print("  FAIL %s  %s" % (name, detail))
    # ⚠ 收尾行是回归闸门的**报告契约**（`check_regression_map.py` 的 G 组）。
    print("结果: %s (%d/%d)" % ("PASS" if not bad else "FAIL",
                              len(results) - len(bad), len(results)))
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
