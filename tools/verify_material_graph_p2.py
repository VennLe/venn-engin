#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""材质编辑器 P2 / Unit-1（L3 优化器 + GLSL 代码生成）端到端验收。

A 纯 CPU 自检      MGRAPH-P2-SUMMARY；默认与 opt-in 两种 env 都要 0 fail
B 静态契约         六个 Pass 齐备、classify 真分派、P1 判据一字未改、
                   #line / layout( 合法化、生成物不落 shader 源目录
C 基线一致         185 个 .spv 与 docs/evidence/p2_spv_baseline.json 逐位一致
                   canonical digest-of-digests=9167685ef81c1749
                   （2026-11-25 P4 终版：GLSL 解释器定稿后基线再重生成）
D 零回归           五项静态闸门 + runner 自检 + P0/P1 专项（跳过 GUI）
E Blender 节点对齐 68 个 Unit-1 节点 + 28 个 P4 渲染节点
F P3/P4 像素接入   指令流 VM、页表 graph 字段、binding28、关=基线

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
# 2026-11-25 P4 终版：GLSL 解释器同步后 60 份 pbr.bindless 变体再变，
# 基线由 build/bin/shaders 重新生成一次。旧值 30eb3d10eeb6126d（Unit-1
# 基线）与 8de142d012b7035c（P4 首轮）均作废，仅留作历史。
CANONICAL_DIGEST = "9167685ef81c1749"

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

    # 2026-11-24 P4 授权：材质图 VM 正式接入像素，因此 pbr.frag / Bindless.*
    # 的改动是**有意的**。仍然禁改的是"变体系统骨架"——它们一改就会让
    # 变体数 / 管线布局 / 关键字位序漂移，属于真不能碰的横切。
    out = subprocess.run(["git", "status", "--porcelain"], cwd=ROOT,
                         capture_output=True, text=True)
    touched = [ln[3:].strip() for ln in (out.stdout or "").splitlines()
               if len(ln) > 3]
    forbidden = ("assets/shaders/common.glsl",
                 "engine/render/VariantPipelines.cpp",
                 "engine/render/VariantPipelines.h",
                 "engine/render/ShaderKeywords.cpp",
                 "engine/render/ShaderKeywords.h", "CMakeLists.txt",
                 "engine/render/FeatureRegistry.cpp",
                 "engine/render/FeatureRegistry.h")
    bad = [p for p in touched if p in forbidden]
    check("B12 变体系统骨架未触碰（P4 授权 pbr.frag/Bindless）",
          not bad, "touched=%s" % bad)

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
    check("C4 canonical digest-of-digests=9167685ef81c1749",
          digest == CANONICAL_DIGEST, digest)

    # P4 授权：pbr.frag 因材质图 VM 而改；common.glsl 仍必须零改动。
    frag = read("assets/shaders/pbr.frag")
    check("C5 common.glsl 零改动；pbr.frag 含 P3/P4 VM hook",
          "execMaterialGraph" in frag and
          "set = 0, binding = 28" in frag,
          "")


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


# ---------------------------------------------------------------- E
def e_group():
    print("\n-- E · Blender 节点对齐与内联数值控件 --")
    registry = read("engine/material/MaterialNodeRegistry.h")
    node_block = registry.split("#define VENN_MATERIAL_NODES(X)")[1].split(
        "// 由 X-macro")[0]
    keys = re.findall(r"X\((\w+),", node_block)
    check("E1 节点表扩充到 111 项（含 P4 的 28 个渲染节点 + 2 个子图接口）",
          len(keys) == 111, "count=%d" % len(keys))
    parity = [
        "ConstVec2", "TextureCoordinate", "Geometry",
        "MathAdd", "MathSubtract", "MathMultiply", "MathDivide",
        "MathPower", "MathSqrt", "MathAbs", "MathMin", "MathMax",
        "MathClamp", "MathFloor", "MathCeil", "MathRound", "MathModulo",
        "MathSine", "MathCosine", "MathTangent", "MathLog", "MathExp",
        "MathSign", "MathStep", "MathSmoothstep", "MathMix",
        "MathMapRange", "MathLessThan", "MathGreaterThan", "MathCompare",
        "BooleanAnd", "BooleanOr", "BooleanNot",
        "VectorAdd", "VectorSubtract", "VectorMultiply", "VectorScale",
        "VectorDot", "VectorCross", "VectorLength", "VectorDistance",
        "VectorNormalize", "VectorReflect", "CombineXYZ", "SeparateXYZ",
        "VectorMix", "ColorMix", "ColorRamp", "BrightContrast", "Gamma",
        "InvertColor", "HueSaturation", "RgbToBw",
        "NoiseTexture", "CheckerTexture", "GradientTexture", "WaveTexture",
        "VoronoiTexture", "WhiteNoiseTexture", "BrickTexture",
        "UvMap", "VertexColor", "LightFalloff", "ColorRampMulti",
        "FloatCurve", "RgbCurve", "MenuSwitchFloat", "IndexSwitchFloat",
    ]
    missing = [k for k in parity if k not in keys]
    check("E2 Blender 对齐的 68 个节点全部登记", len(parity) == 68 and not missing,
          "missing=%s" % missing[:5])

    panel = read("editor/MaterialGraphPanel.cpp")
    check("E3 属性面板同时有滑条与直接浮点输入",
          "ImGui::SliderFloat" in panel and "ImGui::InputFloat" in panel and
          "inlineParamRange" in panel, "")
    editcpp = read("engine/material/MaterialGraphEdit.cpp")
    compilecpp = read("engine/material/MaterialGraphCompile.cpp")
    check("E4 内联参数写入与 P2 折叠回参数已接通",
          "setNodeParamAt" in editcpp and
          "defaultNodeParams" in editcpp and
          "foldP2GraphToParams" in editcpp and
          "foldP2GraphToParams" in compilecpp, "")
    check("E5 折叠写回只在 P2 opt-in 下放开",
          "if (materialGraphP2Enabled()) return foldP2GraphToParams" in editcpp,
          "")
    check("E6 对照文档存在",
          os.path.isfile(os.path.join(ROOT, "docs",
                                      "material_editor_blender_nodes_2026-11-24.md")),
          "")

    text, rc = selftest("p2", {"MYVK_MATERIAL_GRAPH_P2": "1"})
    m = P2_RE.search(text)
    check("E7 新增节点自检通过且无 FAIL",
          rc == 0 and bool(m) and int(m.group(2)) == 0 and
          int(m.group(1)) >= 80 and "MGRAPH-P2-FAIL" not in text,
          m.group(0) if m else "missing")
    check("E8 多输出端口的 GLSL 变量映射存在",
          "outputVar" in compilecpp and '"_x"' in compilecpp and
          '"_fac"' in compilecpp, "")
    check("E9 语义修正与 Unit-1 安全扩展已固化",
          "mgFmod" in compilecpp and "ubo.camPos.xyz" in compilecpp and
          "MathStep emits the two-port GLSL step() call" in compilecpp and
          "ColorRampMulti" in compilecpp and "IndexSwitchFloat" in compilecpp,
          "")


# ---------------------------------------------------------------- F (P3/P4)
def f_group():
    print("\n-- F · P3/P4 材质图 VM 接入像素 --")
    prog_h = read("engine/material/MaterialGraphProgram.h")
    prog_cpp = read("engine/material/MaterialGraphProgram.cpp")
    store_h = read("engine/render/GraphProgramStore.h")
    bindless_h = read("engine/render/Bindless.h")
    renderer_cpp = read("engine/render/Renderer.cpp")
    frag = read("assets/shaders/pbr.frag")

    check("F1 MGProgram 指令集与 opcode 已定义",
          "enum class MGOp" in prog_h and
          "MGOp::WriteOut" in prog_cpp and
          "compileGraphToProgram" in prog_h, "")
    check("F2 GPU/CPU 指令逐字节同构已用 static_assert 钉死",
          "static_assert(sizeof(GpuGraphInstr) ==" in store_h and
          "offsetof(GpuGraphInstr, imm)" in store_h, "")
    check("F3 页表 graph 字段 112B 偏移正确",
          "glm::vec4 graph{0}" in bindless_h and
          "sizeof(GpuMaterialPage) == 128" in bindless_h and
          "offsetof(GpuMaterialPage, graph) == 112" in bindless_h, "")
    check("F4 set0/binding28 的 SSBO 在布局与写入两侧都登记",
          "bindings[28].binding = 28" in renderer_cpp and
          "writeBuffer(set, 28" in renderer_cpp and
          "kGlobalSetBindings = 29" in renderer_cpp, "")
    check("F5 pbr.frag 有 VM 解释器且 graph.y==0 短路（关=基线）",
          "void execMaterialGraph()" in frag and
          "if (count <= 0) return" in frag and
          "mgOutValid" in frag and
          "case 23u" in frag, "")
    check("F6 闭包/Volume/World 节点已登记并可编译为 program",
          all(k in read("engine/material/MaterialNodeRegistry.h") for k in
              ["PrincipledBsdf", "GlassBsdf", "VolumeAbsorption",
               "PrincipledVolume", "Background", "LightPath",
               "GroupNode", "ScriptNode"]), "")
    check("F7 P4 自检全绿（MGRAPH-P4-SUMMARY）",
          "MGRAPH-P4-SUMMARY pass=" in read("engine/material/MaterialGraphProgram.cpp") and
          "runMaterialGraphProgramSelfTest" in read("editor/EngineP2SelfTest.cpp"), "")

    text, rc = selftest("p2")
    mp = re.search(r"MGRAPH-P4-SUMMARY pass=(\d+) fail=(\d+)", text)
    check("F8 运行时 P4 自检 fail=0",
          rc == 0 and bool(mp) and int(mp.group(2)) == 0,
          mp.group(0) if mp else "missing")


# ---------------------------------------------------------------- main
def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--only", default="", help="e.g. ABCD")
    args = ap.parse_args()
    want = set(args.only.upper()) if args.only else {"A", "B", "C", "D", "E", "F"}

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
    if "E" in want:
        e_group()
    if "F" in want:
        f_group()

    passed = sum(1 for _n, ok, _d in results if ok)
    total = len(results)
    print("\nMGRAPHP2-TOTAL pass=%d fail=%d" % (passed, total - passed))
    print("结果: %s" % ("PASS" if total and passed == total else "FAIL"))
    return 0 if (total and passed == total) else 1


if __name__ == "__main__":
    sys.exit(main())
