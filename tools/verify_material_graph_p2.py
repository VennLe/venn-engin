#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""材质编辑器 P2 / Unit-1（L3 优化器 + GLSL 代码生成）端到端验收。

A 纯 CPU 自检      MGRAPH-P2-SUMMARY；默认与 opt-in 两种 env 都要 0 fail
B 静态契约         六个 Pass 齐备、classify 真分派、P1 判据一字未改、
                   #line / layout( 合法化、生成物不落 shader 源目录
C 零渲染变化       185 个 .spv 与 docs/evidence/p2_spv_baseline.json 逐位一致
                   canonical digest-of-digests=30eb3d10eeb6126d
D 零回归           五项静态闸门 + runner 自检 + P0/P1 专项（跳过 GUI）

⚠ 纪律：
   · 不改任何既有 verify_*.py 判据、不动 196 例 DEFAULT、不跑全量 --all。
   · 本脚本只在 run_regression.py 的 TRIGGERS 登记影响面。
   · Unit-1 明确不碰 pbr.frag / common.glsl / GpuMaterialPage / Bindless.*
     / VariantPipelines.* / ShaderKeywords.* / CMakeLists.txt。

用法： python tools/verify_material_graph_p2.py [--only ABCD]
"""
import argparse
import hashlib
import json
import os
import re
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
sys.path.insert(0, HERE)

import verify_flags as F                       # noqa: E402

BIN = F.BIN
EDITOR = F.EDITOR
SHADER_DIR = os.path.join(BIN, "shaders")
BASELINE = os.path.join(ROOT, "docs", "evidence", "p2_spv_baseline.json")
CANONICAL_DIGEST = "30eb3d10eeb6126d"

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


def selftest(suite, env_extra=None, timeout=180.0):
    env = os.environ.copy()
    env.update(env_extra or {})
    out = subprocess.run([EDITOR, "--selftest=" + suite], cwd=BIN,
                         capture_output=True, timeout=timeout, env=env)
    text = (out.stdout or b"").decode("utf-8", "replace")
    text += (out.stderr or b"").decode("utf-8", "replace")
    return text, out.returncode


def py(script, *args, timeout=300.0):
    out = subprocess.run([sys.executable, os.path.join(HERE, script)] + list(args),
                         cwd=ROOT, capture_output=True, timeout=timeout)
    text = (out.stdout or b"").decode("utf-8", "replace")
    text += (out.stderr or b"").decode("utf-8", "replace")
    return text, out.returncode


P2_RE = re.compile(r"^MGRAPH-P2-SUMMARY pass=(\d+) fail=(\d+)\s*$", re.M)
P1_RE = re.compile(r"^MGRAPH-P1-SUMMARY pass=(\d+) fail=(\d+)\s*$", re.M)
P0_RE = re.compile(r"^MGRAPH-SUMMARY pass=(\d+) fail=(\d+)\s*$", re.M)
EVID_RE = re.compile(r"^MGRAPH-P2-EVIDENCE p2env=(\d) classify=(\S+)\s*$", re.M)


# ---------------------------------------------------------------- A
def a_group():
    print("\n-- A · 纯 CPU 自检（默认 + P2 opt-in）--")
    text, rc = selftest("p2")
    check("A1 默认路径 --selftest=p2 退出码 0", rc == 0, "rc=%d" % rc)
    m = P2_RE.search(text)
    check("A2 MGRAPH-P2-SUMMARY 存在且 fail=0",
          bool(m) and int(m.group(2)) == 0, m.group(0) if m else "missing")
    check("A3 P2 自检有 >=40 条真断言",
          bool(m) and int(m.group(1)) >= 40, m.group(0) if m else "missing")
    check("A4 没有 MGRAPH-P2-FAIL", "MGRAPH-P2-FAIL" not in text, "")

    lines = re.findall(r"^[A-Z0-9]+-TOTAL.*$", text, re.M)
    check("A5 p2 仍恰好 10 行 -TOTAL", len(lines) == 10,
          "lines=%d" % len(lines))
    check("A6 P2-TOTAL 仍 fail=0 modules=9",
          bool(re.search(r"^P2-TOTAL fail=0 modules=9\s*$", text, re.M)), "")
    p1 = P1_RE.search(text)
    check("A7 P1 自检 fail=0（P1 判据未改）",
          bool(p1) and int(p1.group(2)) == 0, p1.group(0) if p1 else "missing")
    p0 = P0_RE.search(text)
    check("A8 P0 自检 fail=0", bool(p0) and int(p0.group(2)) == 0, "")

    opt, orc = selftest("p2", {"MYVK_MATERIAL_GRAPH_P2": "1"})
    check("A9 opt-in env=1 下 selftest 仍退出码 0", orc == 0, "rc=%d" % orc)
    om = P2_RE.search(opt)
    check("A10 opt-in 下 P2 自检 fail=0",
          bool(om) and int(om.group(2)) == 0,
          om.group(0) if om else "missing")
    check("A11 opt-in 下 p2 仍恰好 10 行 -TOTAL",
          len(re.findall(r"^[A-Z0-9]+-TOTAL.*$", opt, re.M)) == 10, "")
    ev = EVID_RE.search(opt)
    check("A12 opt-in 证据：p2env=1 且非折叠图分派到 EmitGLSL",
          bool(ev) and ev.group(1) == "1" and ev.group(2) == "EmitGLSL",
          ev.group(0) if ev else "missing")
    return text


# ---------------------------------------------------------------- B
def b_group():
    print("\n-- B · 静态契约与 P1 零改动 --")
    impl = read("engine/material/MaterialGraphCompile.cpp")
    head = read("engine/material/MaterialGraphCompile.h")
    edit = read("engine/material/MaterialGraphEdit.cpp")
    p1head = read("engine/material/MaterialGraphEdit.h")
    p1selftest = read("tools/verify_material_graph_p1.py")
    surface = read("tools/check_feature_surface.py")
    runner = read("tools/run_regression.py")

    for i, name in enumerate(("passBindOutputs", "passDce", "passConstantFold",
                              "passCse", "passTextureBind", "passPackParams")):
        check("B1.%d %s 已实现" % (i + 1, name),
              ("void " + name + "(") in impl, "")
    check("B2 classifyGraph 在 opt-in 下调用真分派",
          "materialGraphP2Enabled()" in edit and
          "return classifyGraphP2(g);" in edit, "")
    check("B3 P1 默认恒返回那一行仍在",
          "return MGCompilePath::FoldToParams;" in edit, "")
    check("B4 EmitGLSL 枚举真被使用（不是只声明）",
          "MGCompilePath::EmitGLSL" in impl, "")
    check("B5 P1 两条自检断言一字未改",
          "classify is always FoldToParams in P1" in edit and
          "classify still FoldToParams even for non-foldable input" in edit
          and "P2 op nodes are refused in P1" in edit, "")
    check("B6 verify_p1 的 B3 判据一字未改",
          "P1 节点库只开放可折叠常量节点" in p1selftest and
          '"isFoldableNodeType" in panel' in p1selftest, "")
    check("B7 P1 节点门禁函数仍在原文件",
          "bool isFoldableNodeType" in edit and
          "if (!isFoldableNodeType(type)) return 0;" in edit, "")
    check("B8 B3 生成代码带 #line 映射且静态禁 layout(",
          '"#line " << line' in impl and '"layout("' in impl, "")
    check("B9 生成片段不写 shader 源目录（契约写在头文件）",
          "assets/shaders" in head and "临时目录" in head, "")
    check("B10 MYVK_MATERIAL_GRAPH_P2 已登记白名单",
          '"MYVK_MATERIAL_GRAPH_P2"' in surface, "")
    check("B11 专项只在 TRIGGERS、未进 196 例 DEFAULT",
          '"verify_material_graph_p2": [' in runner and
          not re.search(r'^\s*"verify_material_graph_p2",\s*$', runner, re.M),
          "")

    # Unit-1 明确不碰的横切文件：用 git diff 名断言（含未跟踪的新文件）。
    out = subprocess.run(["git", "status", "--porcelain"], cwd=ROOT,
                         capture_output=True, text=True)
    touched = [ln[3:].strip() for ln in (out.stdout or "").splitlines()
               if len(ln) > 3]
    forbidden = ("assets/shaders/pbr.frag", "assets/shaders/common.glsl",
                 "engine/render/Bindless.cpp", "engine/render/Bindless.h",
                 "engine/render/VariantPipelines.cpp",
                 "engine/render/VariantPipelines.h",
                 "engine/render/ShaderKeywords.cpp",
                 "engine/render/ShaderKeywords.h", "CMakeLists.txt",
                 "engine/render/FeatureRegistry.cpp",
                 "engine/render/FeatureRegistry.h")
    bad = [p for p in touched if p in forbidden]
    check("B12 Unit-1 未触碰 Unit-2 / 横切文件", not bad, "touched=%s" % bad)

    # 细节补充（#534）：面板 / 命令层 / i18n / 闸门的最小接线。
    panel = read("editor/MaterialGraphPanel.cpp")
    agent = read("editor/AgentCommands.cpp")
    zh = read("engine/i18n/ZhTable.cpp")
    check("B13 面板 opt-in 用 addNodeP2/connectP2，默认仍走 P1 门禁",
          "materialGraphP2Enabled()" in panel and
          "materialgraph::addNodeP2(" in panel and
          "materialgraph::connectP2(" in panel and
          "materialgraph::addNode(g, key, p, nullptr)" in panel and
          "materialgraph::connect(g, e)" in panel, "")
    check("B14 面板 P2 节点库排除 Output 与 P4 哨兵",
          'std::string(d.key) == "Output"' in panel and
          'std::string(d.key) == "VertexOffset"' in panel and
          "p4Sentinel" in panel, "")
    check("B15 material.graph.compile 不再硬编码 needsCompile=false",
          'r.data["needsCompile"] = false' not in agent and
          "materialgraph::emitGlslFragment(" in agent and
          'r.data["needsCompile"] =' in agent and
          'r.data["spv"] = false' in agent, "")
    check("B16 P2 新增文案已入词典（无新字形）",
          '{"Compile path", "编译路径"}' in zh and
          '{"GLSL preview / Unit-1 writes no .spv", "GLSL 预览 / Unit-1 不生成 .spv"}' in zh, "")


# ---------------------------------------------------------------- C
def c_group():
    print("\n-- C · 185 个 .spv 与基线逐位一致 --")
    with open(BASELINE, "r", encoding="utf-8") as f:
        baseline = json.load(f)
    disk = {}
    if os.path.isdir(SHADER_DIR):
        for fn in os.listdir(SHADER_DIR):
            if not fn.endswith(".spv"):
                continue
            with open(os.path.join(SHADER_DIR, fn), "rb") as f:
                disk[fn] = hashlib.sha256(f.read()).hexdigest()[:16]
    check("C1 基线是 185 条", len(baseline) == 185,
          "baseline=%d" % len(baseline))
    check("C2 磁盘上是 185 个 .spv", len(disk) == 185,
          "disk=%d" % len(disk))
    changed = sorted(k for k in baseline if disk.get(k) != baseline[k])
    check("C3 185 条逐位一致（0 变化）", not changed,
          "changed=%s" % changed[:5])
    seeded = "\n".join("%s=%s" % (k, baseline[k]) for k in sorted(baseline)) + "\n"
    digest = hashlib.sha256(seeded.encode("utf-8")).hexdigest()[:16]
    check("C4 canonical digest-of-digests=30eb3d10eeb6126d",
          digest == CANONICAL_DIGEST, digest)

    out = subprocess.run(["git", "status", "--porcelain", "--",
                          "assets/shaders"], cwd=ROOT,
                         capture_output=True, text=True)
    check("C5 assets/shaders 工作树无改动",
          (out.stdout or "").strip() == "",
          repr((out.stdout or "").strip()))


# ---------------------------------------------------------------- D
def d_group():
    print("\n-- D · 静态闸门与 P0/P1 零回归 --")
    gates = ["check_feature_surface.py", "check_regression_map.py",
             "check_component_schema.py", "check_font_coverage.py",
             "verify_i18n_coverage.py"]
    for g in gates:
        text, rc = py(g)
        check("D1 %s PASS" % g, rc == 0 and "结果: PASS" in text,
              (text.strip().splitlines() or [""])[-1][:90])

    text, rc = py("run_regression.py", "--self-test")
    check("D2 runner 自检 38/0",
          rc == 0 and "P13-RUNNER-TOTAL pass=38 fail=0" in text, "")

    text, rc = py("verify_material_graph_p0.py", "--skip-gui")
    check("D3 P0 专项 23/0",
          rc == 0 and "MGRAPHP0-TOTAL pass=23 fail=0" in text, "")

    text, rc = py("verify_material_graph_p1.py", "--only", "ABCE")
    check("D4 P1 专项 A/B/C/E 全绿",
          rc == 0 and "MGRAPHP1-TOTAL pass=" in text and
          "fail=0" in text,
          (text.strip().splitlines() or [""])[-1][:120])


# ---------------------------------------------------------------- main
def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--only", default="", help="e.g. ABCD")
    args = ap.parse_args()
    want = set(args.only.upper()) if args.only else {"A", "B", "C", "D"}

    print("=" * 78)
    print("材质编辑器 P2 / Unit-1 验收 · 优化器 + GLSL 生成")
    print("=" * 78)
    if "A" in want:
        a_group()
    if "B" in want:
        b_group()
    if "C" in want:
        c_group()
    if "D" in want:
        d_group()

    passed = sum(1 for _n, ok, _d in results if ok)
    total = len(results)
    print("\nMGRAPHP2-TOTAL pass=%d fail=%d" % (passed, total - passed))
    print("结果: %s" % ("PASS" if total and passed == total else "FAIL"))
    return 0 if (total and passed == total) else 1


if __name__ == "__main__":
    sys.exit(main())
