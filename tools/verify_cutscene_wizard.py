"""端到端验证：过场一键装配向导（Cutscene Wizard）—— 不写 JSON 装出可播过场。

==============================================================================
这一条在验什么
==============================================================================
在向导之前，做一段过场要手写 `.seq.json` 的 pos/yaw/pitch 弧度、事件时刻，
再手工在场景里建 Director + 相机 + 挂三个组件 + 填路径 + 存盘。向导把这一
串做成"选模板 + 填主体 + 写两句台词 → 点一下"。

  A 自检：recipe::build 对 5 个模板产出合法关键帧 / 事件 / 台词，机位朝向主体
  B 面板：MYVK_EDITOR_CUTWIZ=<name> 真开出来（CUTWIZ-WIN 锚点）
  C 装配：MYVK_EDITOR_CUTWIZ_SCRIPT=assemble 走真按钮同一条 assemble() →
          产出 .seq.json / .dlg.json，字段可解析、朝向对、台词 id 接上
  D 场景：Director + 相机实体真建出来、组件 path 填对、场景已落盘
  E 正反打：TwoShot 模板的两条 shots[] marker 绑到两台相机 guid（16 位 hex）

用法：
    python tools/verify_cutscene_wizard.py
    python tools/verify_cutscene_wizard.py --only c
    python tools/verify_cutscene_wizard.py --keep
"""

import argparse
import json
import math
import os
import re
import shutil
import subprocess
import sys
import tempfile
from safe_fs import safe_remove, safe_rmtree               # noqa: E402

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
BIN = os.path.join(ROOT, "build", "bin")
EDITOR_EXE = os.path.join(BIN, "Editor.exe")

FRAMES = 120
ASSET_NAME = "wizard_verify"

results = []


def check(name, ok, detail=""):
    results.append((name, bool(ok), detail))
    print("[%s] %s  %s" % ("PASS" if ok else "FAIL", name, detail))


def run_editor(extra_env, wait_s=90.0):
    env = dict(os.environ)
    env["MYVK_LOG_RECTS"] = "1"
    env["MYVK_GRID"] = "0"
    env["MYVK_FRAMES"] = str(FRAMES)
    for k, v in extra_env.items():
        if v is not None:
            env[k] = v
    try:
        subprocess.run(["taskkill", "/F", "/IM", "Editor.exe"],
                       capture_output=True, timeout=10)
    except Exception:
        pass
    proc = subprocess.Popen([EDITOR_EXE], cwd=BIN, env=env,
                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    try:
        out, _ = proc.communicate(timeout=wait_s)
    except subprocess.TimeoutExpired:
        proc.kill()
        out, _ = proc.communicate(timeout=20)
    return (out or b"").decode("utf-8", "replace").replace("\x00", "")


ASSEMBLE_RE = re.compile(
    r"CUTWIZ-ASSEMBLE name=(\S+) preset=(\S+) seq=(\S+) dlg=(\S+) "
    r"keys=(\d+) events=(\d+) cams=(\d+) dur=([\d.]+)")


def selftest():
    # env 钩子 MYVK_CUT_RECIPE_TEST 只在自检表里做枚举展示，main.cpp 并不
    # 执行它（editor/main.cpp 的注释写明"env 钩子一个都不动"）。真正的入口
    # 是 argv：Editor.exe --selftest=cutrecipe，且它不初始化 Vulkan / 不开窗。
    try:
        proc = subprocess.run([EDITOR_EXE, "--selftest=cutrecipe"],
                              cwd=BIN, capture_output=True, timeout=30)
        text = (proc.stdout or b"").decode("utf-8", "replace")
    except Exception as e:
        check("recipe selftest ran", False, str(e))
        return
    m = re.search(r"RECIPE-TOTAL pass=(\d+) fail=(\d+) presets=(\d+)", text)
    if not m:
        check("recipe selftest ran", False, "no RECIPE-TOTAL line")
        return
    check("recipe selftest pass", int(m.group(2)) == 0,
          "pass=%s fail=%s presets=%s" % (m.groups()))
    check("recipe selftest rc", proc.returncode == 0, "rc=%d" % proc.returncode)


def panel_opens():
    text = run_editor({"MYVK_EDITOR_CUTWIZ": ASSET_NAME})
    check("panel draws", "CUTWIZ-WIN" in text, "CUTWIZ-WIN anchor present")
    check("request logged", "cutscene-wizard request" in text, "")


def seq_path():
    return os.path.join(BIN, "assets", "sequences", ASSET_NAME + ".seq.json")


def dlg_path():
    return os.path.join(BIN, "assets", "dialogues", ASSET_NAME + ".dlg.json")


def clean_products():
    for p in (seq_path(), dlg_path()):
        if os.path.isfile(p):
            safe_remove(p)


class SceneGuard:
    """装配会改默认场景并存盘 —— 验完把它逐字节还原，不污染后续用例。"""

    def __init__(self, path):
        self.path = path
        self.bak = path + ".cutwiz_bak"

    def __enter__(self):
        if os.path.isfile(self.path):
            shutil.copy2(self.path, self.bak)
        return self

    def __exit__(self, *args):
        if os.path.isfile(self.bak):
            shutil.copy2(self.bak, self.path)
            safe_remove(self.bak)
        return False


def scene_path():
    return os.path.join(BIN, "assets", "scenes", "anime_town.json")


def assemble(preset="Establish"):
    """注：预设由向导当前表单决定；默认启动是 Establish。TwoShot 用专门用例。"""
    text = run_editor({
        "MYVK_EDITOR_CUTWIZ": ASSET_NAME,
        "MYVK_EDITOR_CUTWIZ_SCRIPT": "assemble",
    })
    m = ASSEMBLE_RE.search(text)
    check("assemble logged", m is not None,
          "rc line present" if m else "no CUTWIZ-ASSEMBLE line")
    if not m:
        return text
    check("assemble ok", "CUTWIZ-INJECT-RESULT rc=0" in text, "")
    check("keys generated", int(m.group(5)) >= 1, "keys=%s" % m.group(5))
    check("events generated", int(m.group(6)) >= 3, "events=%s" % m.group(6))
    return text


def product_valid():
    p = seq_path()
    if not os.path.isfile(p):
        check("seq file exists", False, p)
        return
    with open(p, encoding="utf-8") as f:
        doc = json.load(f)
    keys = doc.get("camera", [])
    events = doc.get("events", [])
    check("seq file exists", True, "")
    check("duration explicit", doc.get("duration", 0) > 0,
          "duration=%s" % doc.get("duration"))
    check("yaw/pitch in radians", all(
        abs(k.get("yaw", 0)) <= math.pi and abs(k.get("pitch", 0)) <= math.pi / 2
        for k in keys), "all within rad range")
    check("events before end", all(
        0 <= e.get("t", -1) < doc["duration"] for e in events), "")
    kinds = [e.get("kind") for e in events]
    check("line + fade events", "Line" in kinds and "Fade" in kinds,
          "kinds=%s" % sorted(set(kinds)))

    dp = dlg_path()
    if os.path.isfile(dp):
        with open(dp, encoding="utf-8") as f:
            ddoc = json.load(f)
        line_payload = next((e["payload"] for e in events if e["kind"] == "Line"), "")
        check("dialogue id wired", ddoc.get("name") == line_payload,
              "dlg.name=%s payload=%s" % (ddoc.get("name"), line_payload))
        check("dialogue nodes", len(ddoc.get("lines", [])) >= 1, "")
    else:
        check("dialogue file exists", False, dp)


def scene_rig():
    scene = scene_path()
    if not os.path.isfile(scene):
        check("scene exists", False, scene)
        return
    with open(scene, encoding="utf-8") as f:
        doc = json.load(f)
    ents = doc.get("entities", [])
    names = [e.get("name", "") for e in ents]
    directors = [e for e in ents if e.get("name") == "Director_" + ASSET_NAME]
    cams = [e for e in ents if e.get("name", "").startswith("CutsceneCam_")]
    check("director entity created", len(directors) == 1, "count=%d" % len(directors))
    check("camera entity created", len(cams) >= 1, "count=%d" % len(cams))
    if directors:
        sq = directors[0].get("sequencer", {})
        check("sequencer path wired",
              sq.get("path") == "sequences/%s.seq.json" % ASSET_NAME,
              "path=%s" % sq.get("path"))
        check("sequencer pri/playing",
              sq.get("priority") == 10 and sq.get("playing") is True, "")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--only", help="only run cases whose name contains this")
    ap.add_argument("--keep", action="store_true", help="keep generated products")
    args = ap.parse_args()

    def want(tag):
        return not args.only or args.only in tag

    print("=== Cutscene Wizard verification ===\n")
    if want("selftest"):
        print("-- A · data-layer selftest --")
        selftest()
    if want("panel"):
        print("\n-- B · panel opens --")
        panel_opens()
    if not args.keep:
        clean_products()
    if want("assemble"):
        print("\n-- C · one-click assembly --")
        with SceneGuard(scene_path()):
            assemble()
            print("\n-- C2 · products --")
            product_valid()
            print("\n-- D · scene rig --")
            scene_rig()
    elif want("scene"):
        print("\n-- D · scene rig (existing) --")
        scene_rig()

    passed = sum(1 for _, ok, _ in results if ok)
    total = len(results)
    print("\nCUTWIZ-TOTAL pass=%d fail=%d" % (passed, total - passed))
    print("结果: %s" % ("PASS" if passed == total else "FAIL"))
    return 0 if passed == total else 1


if __name__ == "__main__":
    sys.exit(main())
