#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""材质编辑器 P0（只读可视化 + IR 骨架）端到端验收。

A 纯 CPU 自检      MGRAPH-SUMMARY / p2 的 10 行 -TOTAL / 20 套件不被破坏
B 真资产逐位还原   14 个现有 .vmat 全部 file -> params -> graph -> params
C 指纹与静态契约   digest 稳定性、连跑两次逐位一致、闸门登记齐全
D 只读 GUI 锚点    MG-CANVAS / MG-NODE / MG-PORT，不写死坐标

⚠ 纪律（与 verify_water_flood.py / verify_grass_gpu.py 一致）：
   · 不动任何既有 verify_*.py 判据、不动 196 例 DEFAULT、不跑全量 --all。
   · 本脚本是新增专项，只在 run_regression.py 的 TRIGGERS 登记影响面。
   · D 组会起 Editor.exe 并抢前台，必须**串行**单跑，不要与其它 GUI 脚本并发。

用法： python tools/verify_material_graph_p0.py [--only ABCD] [--skip-gui]
"""
import argparse
import os
import re
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
sys.path.insert(0, HERE)

import verify_flags as F                       # noqa: E402  (BIN/EDITOR/base_env)

BIN = F.BIN
EDITOR = F.EDITOR
VMAT_DIR = os.path.join(ROOT, "assets", "materials")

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
    text = (out.stdout or b"") if isinstance(out.stdout, bytes) else (out.stdout or "")
    if isinstance(text, bytes):
        text = text.decode("utf-8", "replace")
    err = (out.stderr or b"") if isinstance(out.stderr, bytes) else (out.stderr or "")
    if isinstance(err, bytes):
        err = err.decode("utf-8", "replace")
    return text + err, out.returncode


# ⚠ 结尾用 \s*$：Windows 下 printf 经管道输出是 CRLF，写死 $ 会把
#   全部 14 行证据漏掉（A 组 MGRAPH-SUMMARY 也是这么处理的）。
VMAT_RE = re.compile(
    r"^MGRAPH-VMAT rel=(\S+) ok=(\d+) digest=([0-9a-f]{16})\s*$", re.M)


# ---------------------------------------------------------------- A
def a_group():
    print("\n-- A · 纯 CPU 自检 --")
    text, rc = selftest("p2")
    check("A1 --selftest=p2 退出码为 0", rc == 0, "rc=%d" % rc)

    m = re.search(r"^MGRAPH-SUMMARY pass=(\d+) fail=(\d+)\s*$", text, re.M)
    check("A2 MGRAPH-SUMMARY 存在且 fail=0", bool(m) and int(m.group(2)) == 0,
          m.group(0) if m else "missing")
    check("A3 MGRAPH-SUMMARY 有 >=40 条真断言",
          bool(m) and int(m.group(1)) >= 40,
          m.group(0) if m else "missing")
    check("A4 没有任何 MGRAPH-FAIL", "MGRAPH-FAIL" not in text, "")

    lines = re.findall(r"^[A-Z0-9]+-TOTAL.*$", text, re.M)
    check("A5 p2 仍恰好 10 行 -TOTAL", len(lines) == 10,
          "lines=%d" % len(lines))
    check("A6 P2 仍 9 模块",
          bool(re.search(r"^P2-TOTAL fail=0 modules=9\s*$", text, re.M)), "")
    check("A7 刻意没有 MGRAPH-TOTAL 行", "MGRAPH-TOTAL" not in text, "")

    alltext, allrc = selftest("all")
    check("A8 --selftest=all 仍 20/20",
          allrc == 0 and bool(re.search(
              r"EDITOR-SELFTEST-TOTAL suites=20 pass=20 fail=0", alltext)), "")
    return text


# ---------------------------------------------------------------- B
def b_group(p2text):
    print("\n-- B · 14 个 .vmat 逐位还原 --")
    disk = set()
    for base, _dirs, files in os.walk(VMAT_DIR):
        for fn in files:
            if fn.endswith(".vmat"):
                rel = os.path.relpath(os.path.join(base, fn), VMAT_DIR)
                disk.add(rel.replace("\\", "/"))

    rows = VMAT_RE.findall(p2text)
    logged = {r[0] for r in rows}
    check("B1 .vmat 资产目录存在且非空", len(disk) > 0,
          "disk=%d" % len(disk))
    check("B2 每个 .vmat 都有一条 MGRAPH-VMAT 证据", logged == disk,
          "disk=%d logged=%d missing=%s extra=%s" %
          (len(disk), len(logged), sorted(disk - logged)[:4],
           sorted(logged - disk)[:4]))
    check("B3 全部 ok=1（file -> params -> graph -> params 逐位一致）",
          bool(rows) and all(r[1] == "1" for r in rows),
          "bad=%s" % [r[0] for r in rows if r[1] != "1"][:4])
    check("B4 现有资产数量是 14（设计方案写 13，实测纠正）",
          len(disk) == 14, "disk=%d" % len(disk))
    cnt = re.search(r"^MGRAPH-VMAT-COUNT n=(\d+)\s*$", p2text, re.M)
    check("B5 自检报告的数量与磁盘一致",
          bool(cnt) and int(cnt.group(1)) == len(disk),
          cnt.group(0) if cnt else "missing")
    digests = [r[2] for r in rows]
    check("B6 每张图的 digest 都是 16 位 hex 且互不相同",
          bool(digests) and len(set(digests)) == len(digests),
          "unique=%d/%d" % (len(set(digests)), len(digests)))


# ---------------------------------------------------------------- C
def c_group(p2text):
    print("\n-- C · digest 稳定性与静态契约 --")
    text2, rc2 = selftest("p2")
    r1 = sorted(VMAT_RE.findall(p2text))
    r2 = sorted(VMAT_RE.findall(text2))
    s1 = re.findall(r"^MGRAPH-SUMMARY.*$", p2text, re.M)
    s2 = re.findall(r"^MGRAPH-SUMMARY.*$", text2, re.M)
    check("C1 连跑两次逐位一致（无并发/无随机）",
          rc2 == 0 and r1 == r2 and s1 == s2, "")

    graph = read("engine/material/MaterialGraph.cpp")
    head = read("engine/material/MaterialGraph.h")
    selft = read("engine/material/MaterialGraphSelfTest.cpp")
    p2src = read("editor/EngineP2SelfTest.cpp")

    check("C2 canonicalJson 走 graphJsonImpl(g, false) 剥离视觉字段",
          "return graphJsonImpl(g, false);" in graph and
          "nodeJson(*nodes[i], visual)" in graph, "")
    check("C3 digest 是 FNV-1a 64",
          "14695981039346656037" in graph and "1099511628211" in graph, "")
    check("C4 自检显式断言视觉字段不改 digest",
          "do not change digest" in selft and "constant change changes digest" in selft, "")
    check("C5 迁移表覆盖 v0->v1 / v1 恒等 / 未来版本拒绝",
          "v0 -> v1 migration succeeds" in selft and
          "v1 migration is an identity" in selft and
          "unknown future version is refused" in selft, "")
    check("C6 自检并入 P2 但**不** ++modules",
          "failures += materialgraph::runMaterialGraphSelfTest();" in p2src and
          not re.search(r"runMaterialGraphSelfTest\(\);\s*\+\+modules", p2src), "")
    check("C7 IR 声明为纯 CPU / 不改 shader（P0 边界写进头文件）",
          "不编译" in head and "不产生 .spv" in head, "")

    runner = read("tools/run_regression.py")
    check("C8 TRIGGERS 登记了 verify_material_graph_p0",
          '"verify_material_graph_p0"' in runner, "")
    check("C9 专项没有混进 196 例 DEFAULT",
          "verify_material_graph_p0" in runner and
          not re.search(r'^\s*"verify_material_graph_p0",\s*$',
                        runner, re.M), "")


# ---------------------------------------------------------------- D
# 复用 verify_flags 导出的 wait_rect（内部走 tap.last_rect）：它已经处理了
# 「tag 字符类含数字」「坐标逐个捕获」「CRLF」「取最后一条」四个旧坑，
# 不要在这里另写一份正则。
def wait_rect(tap, tag, timeout=25.0):
    return F.wait_rect(tap, tag, timeout)


def d_group():
    print("\n-- D · 只读 GUI 锚点 --")
    try:
        from verify_add_menu import kill_stale_editors
        kill_stale_editors()
    except Exception as exc:                                    # noqa: BLE001
        check("D0 清理陈旧编辑器进程", False, repr(exc))
        return

    proc, hwnd, tap = F.run_editor(
        wait_tag="MATGRAPH-OPEN", timeout=75.0,
        env_extra={"MYVK_MATGRAPH_OPEN": "materials/crate.vmat"})
    try:
        check("D1 编辑器窗口成功启动", hwnd is not None, "")
        if hwnd is None:
            return
        logs = "\n".join(F.snap(tap))
        check("D2 材质图窗口由 Content 入口打开（MATGRAPH-OPEN）",
              "MATGRAPH-OPEN" in logs, "")
        check("D3 窗口明确标为只读 P0",
              bool(re.search(r"MATGRAPH-OPEN .*readonly=1", logs)), "")
        for tag in ("MG-CANVAS", "MG-NODE", "MG-PORT"):
            r = wait_rect(tap, tag, 25.0)
            check("D4 %s 锚点可见" % tag,
                  r is not None and r[2] > r[0] and r[3] > r[1],
                  "rect=%s" % (r,))
        check("D5 无 Vulkan validation error",
              "[validation]" not in logs, "")
    finally:
        F.close(proc)


# ---------------------------------------------------------------- main
def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--only", default="", help="e.g. ABC / D")
    ap.add_argument("--skip-gui", action="store_true",
                    help="跳过 D 组（不启动 Editor.exe）")
    args = ap.parse_args()
    want = set(args.only.upper()) if args.only else {"A", "B", "C", "D"}
    if args.skip_gui:
        want.discard("D")

    print("=" * 78)
    print("材质编辑器 P0 验收 · 只读可视化 + IR 骨架")
    print("=" * 78)
    p2text = ""
    if "A" in want:
        p2text = a_group()
    if "B" in want or "C" in want:
        if not p2text:
            p2text, _ = selftest("p2")
    if "B" in want:
        b_group(p2text)
    if "C" in want:
        c_group(p2text)
    if "D" in want:
        d_group()

    passed = sum(1 for _n, ok, _d in results if ok)
    total = len(results)
    print("\nMGRAPHP0-TOTAL pass=%d fail=%d" % (passed, total - passed))
    print("结果: %s" % ("PASS" if total and passed == total else "FAIL"))
    return 0 if (total and passed == total) else 1


if __name__ == "__main__":
    sys.exit(main())
