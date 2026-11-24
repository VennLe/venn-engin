#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""材质编辑器 P1（可编辑 + 快回路）端到端验收。

A 纯 CPU 自检      MGRAPH-P1-SUMMARY / MGEDIT-SUMMARY；P0 与 p2 硬断言不破
B 静态契约         classify 恒 FoldToParams、写回只覆盖 13 槽、节点库收窄
C 真资产零污染     14 个 .vmat 数量/内容不变、闸门登记齐全
D GUI 编辑与保存   沙箱 .vmat 上走同一条 edit→undo 命令→save 链，锚点可见
E 既有回归零回归   五项静态闸门 + runner 自检 + P0 A/B/C 全绿

⚠ 纪律（与 verify_material_graph_p0.py 一致）：
   · 不动任何既有 verify_*.py 判据、不动 196 例 DEFAULT、不跑全量 --all。
   · 本脚本是新增专项，只在 run_regression.py 的 TRIGGERS 登记影响面。
   · D 组会起 Editor.exe 并抢前台，必须**串行**单跑，不要与其它 GUI 脚本并发。
   · D 组写盘只发生在 build/bin/p1_sandbox/，绝不碰 assets/materials。

用法： python tools/verify_material_graph_p1.py [--only ABCDE] [--skip-gui]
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
sys.path.insert(0, HERE)

import verify_flags as F                       # noqa: E402

BIN = F.BIN
EDITOR = F.EDITOR
VMAT_DIR = os.path.join(ROOT, "assets", "materials")
SANDBOX = os.path.join(BIN, "p1_sandbox")
SANDBOX_VMAT = os.path.join(SANDBOX, "crate.vmat")
SANDBOX_REL = "p1_sandbox/crate.vmat"

results = []


def check(name, ok, detail=""):
    results.append((name, bool(ok), str(detail)))
    print("[%s] %s%s" % ("PASS" if ok else "FAIL", name,
                         ("  (%s)" % detail) if detail else ""))
    return bool(ok)


def read(rel):
    path = os.path.join(ROOT, rel)
    if not os.path.isfile(path):
        return ""
    with open(path, "r", encoding="utf-8", errors="replace") as f:
        return f.read()


def selftest(suite, timeout=180.0):
    out = subprocess.run([EDITOR, "--selftest=" + suite], cwd=BIN,
                         capture_output=True, timeout=timeout)
    text = out.stdout or b""
    if isinstance(text, bytes):
        text = text.decode("utf-8", "replace")
    err = out.stderr or b""
    if isinstance(err, bytes):
        err = err.decode("utf-8", "replace")
    return text + err, out.returncode


def py(script, *args, timeout=300.0):
    out = subprocess.run([sys.executable, os.path.join(HERE, script)] + list(args),
                         cwd=ROOT, capture_output=True, timeout=timeout)
    text = out.stdout or b""
    if isinstance(text, bytes):
        text = text.decode("utf-8", "replace")
    err = out.stderr or b""
    if isinstance(err, bytes):
        err = err.decode("utf-8", "replace")
    return text + err, out.returncode


# 结尾统一用 \s*$：Windows printf 经管道是 CRLF，写死 $ 会全漏（P0 踩过）。
VMAT_RE = re.compile(
    r"^MGRAPH-VMAT rel=(\S+) ok=(\d+) digest=([0-9a-f]{16})\s*$", re.M)
P1_RE = re.compile(r"^MGRAPH-P1-SUMMARY pass=(\d+) fail=(\d+)\s*$", re.M)
EDIT_RE = re.compile(r"^MGEDIT-SUMMARY pass=(\d+) fail=(\d+)\s*$", re.M)
P0_RE = re.compile(r"^MGRAPH-SUMMARY pass=(\d+) fail=(\d+)\s*$", re.M)
EVID_RE = re.compile(r"^MGEDIT-EVIDENCE case=(\S+) ok=(\d+)(.*)$", re.M)


# ---------------------------------------------------------------- A
def a_group():
    print("\n-- A · 纯 CPU 自检与 P0/p2 硬断言 --")
    text, rc = selftest("p2")
    check("A1 --selftest=p2 退出码为 0", rc == 0, "rc=%d" % rc)

    m = P1_RE.search(text)
    check("A2 MGRAPH-P1-SUMMARY 存在且 fail=0",
          bool(m) and int(m.group(2)) == 0, m.group(0) if m else "missing")
    check("A3 P1 自检有 >=40 条真断言",
          bool(m) and int(m.group(1)) >= 40, m.group(0) if m else "missing")
    e = EDIT_RE.search(text)
    check("A4 MGEDIT-SUMMARY 存在且 fail=0",
          bool(e) and int(e.group(2)) == 0, e.group(0) if e else "missing")
    check("A5 P1 撤销自检有 >=10 条真断言",
          bool(e) and int(e.group(1)) >= 10, e.group(0) if e else "missing")
    check("A6 没有任何 MGRAPH-P1-FAIL / MGEDIT-FAIL",
          "MGRAPH-P1-FAIL" not in text and "MGEDIT-FAIL" not in text, "")

    lines = re.findall(r"^[A-Z0-9]+-TOTAL.*$", text, re.M)
    check("A7 p2 仍恰好 10 行 -TOTAL", len(lines) == 10,
          "lines=%d" % len(lines))
    check("A8 P2 仍 9 模块",
          bool(re.search(r"^P2-TOTAL fail=0 modules=9\s*$", text, re.M)), "")
    p0 = P0_RE.search(text)
    check("A9 P0 的 IR 自检仍全绿",
          bool(p0) and int(p0.group(2)) == 0 and int(p0.group(1)) >= 40,
          p0.group(0) if p0 else "missing")

    ev = {k: (v, rest) for k, v, rest in EVID_RE.findall(text)}
    check("A10 三条撤销证据齐全且 ok=1",
          set(ev) == {"roundtrip", "merge", "recompute"} and
          all(v == "1" for v, _ in ev.values()),
          "cases=%s" % sorted(ev))
    check("A11 连续编辑合并不增长栈深",
          "merge" in ev and "depthDelta=0" in ev["merge"][1],
          ev.get("merge", ("", ""))[1].strip())
    check("A12 digest 不变时不重算、变化时重算",
          "recompute" in ev and "visual=2 structural=2" in ev["recompute"][1],
          ev.get("recompute", ("", ""))[1].strip())

    alltext, allrc = selftest("all")
    check("A13 --selftest=all 仍 20/20",
          allrc == 0 and bool(re.search(
              r"EDITOR-SELFTEST-TOTAL suites=20 pass=20 fail=0", alltext)), "")
    return text


# ---------------------------------------------------------------- B
def b_group():
    print("\n-- B · 快回路与写回静态契约 --")
    edit = read("engine/material/MaterialGraphEdit.cpp")
    head = read("engine/material/MaterialGraphEdit.h")
    io = read("engine/material/MaterialGraphVmatIo.cpp")
    panel = read("editor/MaterialGraphPanel.cpp")

    check("B1 classify 恒返回 FoldToParams（P1 零 spv 的兑现点）",
          "return MGCompilePath::FoldToParams;" in edit and
          "classifyGraph" in edit, "")
    check("B2 isFoldableGraph 作为不可折叠图的安全网",
          "bool isFoldableGraph" in edit and "isFoldableNodeType" in edit, "")
    # 节点库收窄：调用折叠判定、对未来阶段标注 P2/P4、非折叠节点
    # 直接 continue（灰显且不可 Selectable）。渲染文本是 "Label (P2)"，
    # 但源码里阶段标注是 "P4"/"P2" 字面 + "%s (%s)"，别死抠 "(P2)"。
    check("B3 P1 节点库只开放可折叠常量节点",
          "isFoldableNodeType" in panel and
          '"P2"' in panel and '"P4"' in panel and
          "continue;" in panel, "")
    check("B4 写回以原文档为基准，type 是硬门槛",
          "ordered_json::parse(originalText" in io and
          'doc["type"] != "material"' in io, "")
    check("B5 metallic / roughness 无条件写出（解析硬门槛）",
          'doc["metallic"]' in io and 'doc["roughness"]' in io, "")
    check("B6 贴图槽保留 kind/name/srgb，只改 path",
          'slot["kind"]' in io and 'doc[key]["path"] = path' in io and
          '"srgb"' in io, "")
    # 只禁止真正的函数调用；d6() 注释里提了一句「与
    # paramsToCanonicalJson 的量化口径一致」，不应被当成落盘违规。
    check("B7 绝不把 paramsToCanonicalJson 当 .vmat 落盘",
          not re.search(r"paramsToCanonicalJson\s*\(", io), "")
    check("B8 P0 硬边界仍写在 IR 头文件里",
          "不编译" in read("engine/material/MaterialGraph.h") and
          "不产生 .spv" in read("engine/material/MaterialGraph.h"), "")
    check("B9 P1 头文件声明不生成 GLSL / 不编译",
          "不生成 GLSL" in head or "不编译" in head, "")
    check("B10 面板编辑统一走 edit() → 撤销命令",
          "pushCommand(" in panel and "MaterialGraphEditCommand" in panel, "")


# ---------------------------------------------------------------- C
def c_group(p2text):
    print("\n-- C · 真资产零污染与闸门登记 --")
    disk = set()
    for base, _dirs, files in os.walk(VMAT_DIR):
        for fn in files:
            if fn.endswith(".vmat"):
                disk.add(os.path.relpath(os.path.join(base, fn),
                                         VMAT_DIR).replace("\\", "/"))
    rows = VMAT_RE.findall(p2text)
    logged = {r[0] for r in rows}
    check("C1 14 个 .vmat 数量不变", len(disk) == 14, "disk=%d" % len(disk))
    check("C2 P0 的逐文件证据仍全部 ok=1",
          logged == disk and all(r[1] == "1" for r in rows),
          "logged=%d" % len(logged))

    st = subprocess.run(["git", "status", "--porcelain", "--",
                         "assets/materials"],
                        cwd=ROOT, capture_output=True, text=True)
    check("C3 assets/materials 工作树无改动（写回只进沙箱）",
          (st.stdout or "").strip() == "", repr((st.stdout or "").strip()))

    runner = read("tools/run_regression.py")
    surf = read("tools/check_feature_surface.py")
    check("C4 TRIGGERS 登记了 verify_material_graph_p1",
          '"verify_material_graph_p1"' in runner, "")
    check("C5 专项没有混进 196 例 DEFAULT",
          not re.search(r'^\s*"verify_material_graph_p1",\s*$',
                        runner, re.M), "")
    check("C6 两个新 env 已登记白名单",
          "MYVK_MATERIAL_GRAPH" in surf and
          "MYVK_MATGRAPH_P1_AUTO" in surf, "")
    check("C7 专项不进 DEFAULT（196 基线不动）",
          not re.search(r'^\s*"verify_material_graph_p0",\s*$',
                        runner, re.M), "")


# ---------------------------------------------------------------- D
def wait_rect(tap, tag, timeout=25.0):
    return F.wait_rect(tap, tag, timeout)


def prepare_sandbox():
    os.makedirs(SANDBOX, exist_ok=True)
    with open(os.path.join(VMAT_DIR, "crate.vmat"), "r",
              encoding="utf-8") as f:
        doc = json.load(f)
    doc["p1Probe"] = "keep-me"       # 验证未知 key 不被写回抹掉
    with open(SANDBOX_VMAT, "w", encoding="utf-8") as f:
        json.dump(doc, f, indent=2, ensure_ascii=False)
        f.write("\n")


def d_group():
    print("\n-- D · GUI 编辑 / 撤销 / 保存（临时沙箱）--")
    prepare_sandbox()
    try:
        from verify_add_menu import kill_stale_editors
        kill_stale_editors()
    except Exception as exc:                                    # noqa: BLE001
        check("D0 清理陈旧编辑器进程", False, repr(exc))
        return

    proc, hwnd, tap = F.run_editor(
        wait_tag="MATGRAPH-SAVE", timeout=75.0,
        env_extra={"MYVK_MATGRAPH_OPEN": SANDBOX_REL,
                   "MYVK_MATGRAPH_P1_AUTO": "1"})
    try:
        check("D1 编辑器窗口成功启动", hwnd is not None, "")
        if hwnd is None:
            return
        logs = "\n".join(F.snap(tap))
        check("D2 打开时仍保持 P0 的 readonly=1 语义",
              bool(re.search(r"MATGRAPH-OPEN .*readonly=1", logs)), "")
        check("D3 自动编辑落在同一条 edit() 链",
              "MATGRAPH-P1-AUTO" in logs and "MATGRAPH-EDIT" in logs, "")
        check("D4 撤销命令真的入栈",
              "MG-UNDO-PUSH kind=push" in logs, "")
        check("D5 快回路保存成功且 metallic=0.42",
              bool(re.search(r"MATGRAPH-SAVE .*metallic=0\.4200", logs)), "")
        for tag in ("MG-CANVAS", "MG-NODE", "MG-PORT", "MG-EDIT", "MG-SAVE",
                    "MG-PREVIEW", "MG-AB", "MG-PROP", "MG-TAB"):
            r = wait_rect(tap, tag, 25.0)
            check("D6 %s 锚点可见" % tag,
                  r is not None and r[2] > r[0] and r[3] > r[1],
                  "rect=%s" % (r,))
        check("D7 无 Vulkan validation error",
              "[validation]" not in logs, "")

        # 落盘内容：13 槽改写 + 未知 key 保留 + version/type 不变
        try:
            with open(SANDBOX_VMAT, "r", encoding="utf-8") as f:
                doc = json.load(f)
            check("D8 沙箱 .vmat 的 metallic 已写回 0.42",
                  abs(float(doc.get("metallic", -1)) - 0.42) < 1e-5,
                  "metallic=%s" % doc.get("metallic"))
            check("D9 type / version / id 未被改动",
                  doc.get("type") == "material" and doc.get("version") == 1
                  and bool(doc.get("id")), "")
            check("D10 未知 key p1Probe 原样保留",
                  doc.get("p1Probe") == "keep-me", "")
            check("D11 roughness / baseColor 等 13 槽仍在",
                  "roughness" in doc and "baseColor" in doc and
                  "alphaMode" in doc, "")
            check("D12 无 .tmp / .p1bak 残留",
                  not os.path.exists(SANDBOX_VMAT + ".tmp") and
                  not os.path.exists(SANDBOX_VMAT + ".p1bak"), "")
        except Exception as exc:                                # noqa: BLE001
            check("D8 沙箱 .vmat 可读", False, repr(exc))
    finally:
        F.close(proc)
        # 沙箱留一份证据，但不放进 git 跟踪范围（build/bin 已被忽略）。


# ---------------------------------------------------------------- E
def e_group():
    print("\n-- E · 静态闸门与 P0 零回归 --")
    gates = ["check_feature_surface.py", "check_regression_map.py",
             "check_component_schema.py", "check_font_coverage.py",
             "verify_i18n_coverage.py"]
    for g in gates:
        text, rc = py(g)
        check("E1 %s PASS" % g,
              rc == 0 and "结果: PASS" in text,
              (text.strip().splitlines() or [""])[-1][:90])

    text, rc = py("run_regression.py", "--self-test")
    check("E2 runner 自检 38/0",
          rc == 0 and "P13-RUNNER-TOTAL pass=38 fail=0" in text, "")

    text, rc = py("verify_material_graph_p0.py", "--skip-gui")
    check("E3 P0 的 A/B/C 组仍 23/0",
          rc == 0 and "MGRAPHP0-TOTAL pass=23 fail=0" in text, "")


# ---------------------------------------------------------------- main
def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--only", default="", help="e.g. ABCDE / D")
    ap.add_argument("--skip-gui", action="store_true",
                    help="跳过 D 组（不启动 Editor.exe）")
    args = ap.parse_args()
    want = set(args.only.upper()) if args.only else {"A", "B", "C", "D", "E"}
    if args.skip_gui:
        want.discard("D")

    print("=" * 78)
    print("材质编辑器 P1 验收 · 可编辑 + 快回路")
    print("=" * 78)
    p2text = ""
    if "A" in want or "C" in want:
        p2text, _ = selftest("p2")
    if "A" in want:
        a_group()
    if "B" in want:
        b_group()
    if "C" in want:
        c_group(p2text)
    if "D" in want:
        d_group()
    if "E" in want:
        e_group()

    passed = sum(1 for _n, ok, _d in results if ok)
    total = len(results)
    print("\nMGRAPHP1-TOTAL pass=%d fail=%d" % (passed, total - passed))
    print("结果: %s" % ("PASS" if total and passed == total else "FAIL"))
    return 0 if (total and passed == total) else 1


if __name__ == "__main__":
    sys.exit(main())
