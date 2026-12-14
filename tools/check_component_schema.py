#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""组件/字段元数据表 SSOT 的静态覆盖自检（UI 架构 P1-①）。

不跑 GUI、秒级、可进 CI。它守的是「一处定义、多处派生」这条契约：
表里的每个类型、每个序列化键、每个日志锚点都必须在真实代码里存在，
且派生的消费点不能悄悄回退成第二份手写清单。

检查组：
  A 表结构       三张表行数 / 唯一 id / 列数
  B 类型存在     每个 ecs::XxxComponent 在 Components.h 有 struct
  C 序列化键     每个 JSONKEY 在 SceneSerializer::kEntityKeys[] 里
  D 锚点登记     每个 ANCHOR 在 InspectorPanel.cpp 里真的被打印
  E 派生消费     component.set / sectionKeywords / podKindOf / resetSection
  F 单一事实源   工程里不再有第二份 VENN_COMPONENT_TABLE 定义
  G 回归纪律     run_regression.py::DEFAULT 仍是 197 例；新增自检已注册

用法：
    python tools/check_component_schema.py           # 全部检查
    python tools/check_component_schema.py -v        # 打印通过项
退出码：0 = 全绿；1 = 有 FAIL。
"""

from __future__ import annotations

import ast
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SCHEMA = ROOT / "engine" / "ecs" / "ComponentSchema.h"
COMPONENTS = ROOT / "engine" / "ecs" / "Components.h"
SERIALIZER = ROOT / "engine" / "scene" / "SceneSerializer.cpp"
PANEL = ROOT / "editor" / "InspectorPanel.cpp"
AGENT = ROOT / "editor" / "AgentCommands.cpp"
ARGS = ROOT / "editor" / "EditorArgs.cpp"
MAIN = ROOT / "editor" / "main.cpp"
REGRESSION = ROOT / "tools" / "run_regression.py"

VERBOSE = "-v" in sys.argv
fails: list[str] = []
passes: list[str] = []


def ck(ok: bool, what: str) -> None:
    if ok:
        passes.append(what)
        if VERBOSE:
            print("  PASS", what)
    else:
        fails.append(what)
        print("  FAIL", what)


def macro_rows(text: str, name: str):
    """取出 #define NAME(X) 之后到空行为止的所有 X(...) 行。"""
    m = re.search(r"#define\s+" + name + r"\(X\)(.*?)(?=\n\n)", text, re.S)
    if not m:
        return []
    return [ln.strip() for ln in m.group(1).splitlines()
            if ln.strip().startswith("X(")]


def main() -> int:
    for p in (SCHEMA, COMPONENTS, SERIALIZER, PANEL, AGENT, ARGS, MAIN,
              REGRESSION):
        if not p.is_file():
            print("结果: FAIL: 缺少文件 %s" % p)
            return 1
    schema = SCHEMA.read_text(encoding="utf-8")
    comp_h = COMPONENTS.read_text(encoding="utf-8")
    serializer = SERIALIZER.read_text(encoding="utf-8")
    panel = PANEL.read_text(encoding="utf-8")
    agent = AGENT.read_text(encoding="utf-8")
    args_cpp = ARGS.read_text(encoding="utf-8")
    main_cpp = MAIN.read_text(encoding="utf-8")

    print("\n[A] 表结构")
    comp_rows = macro_rows(schema, "VENN_COMPONENT_SCHEMA")
    sec_rows = macro_rows(schema, "VENN_SECTION_SCHEMA")
    fld_rows = macro_rows(schema, "VENN_COMPONENT_FIELDS")
    # 基线 48 → 51（2026-12-14）：P0-2 / P0-3 各追加了 `ai` / `realtime` /
    # `hurtbox` 三行却没同步基线（既有欠账），P0-4 追加 `interactable` 时一并
    # 同步。**这是同步基线，不是放宽判据** —— 数量仍是硬断言，之后谁再增删
    # 组件照样会在这里红。
    ck(len(comp_rows) == 51, "组件表 51 行（实得 %d）" % len(comp_rows))
    ck(len(sec_rows) == 21, "分区表 21 行（实得 %d）" % len(sec_rows))
    ck(len(fld_rows) == 6, "字段表 6 行（实得 %d）" % len(fld_rows))

    comp_pat = re.compile(
        r'X\(\s*"([^"]+)"\s*,\s*(ecs::\w+)\s*,\s*(true|false)\s*,\s*'
        r'"([^"]*)"\s*,\s*"([^"]*)"\s*,\s*(VCS_POD_\w+)\s*,\s*'
        r'"([^"]*)"\s*,\s*"([^"]*)"\s*\)')
    comps = [comp_pat.match(r) for r in comp_rows]
    ck(all(comps), "组件表每行都是 8 列合法字面量")
    if not all(comps):
        print("结果: FAIL: 组件表无法解析")
        return 1
    comps = [m.groups() for m in comps]
    names = [c[0] for c in comps]
    ck(len(set(names)) == len(names), "组件 id 无重复")
    ck(sum(1 for c in comps if c[2] == "true") == 27,
       "可加组件子集是 27")

    sec_pat = re.compile(
        r'X\(\s*"([^"]+)"\s*,\s*"([^"]*)"\s*,\s*"([^"]*)"\s*,\s*'
        r'(VCS_POD_\w+)\s*,\s*"([^"]*)"\s*\)')
    secs = [sec_pat.match(r) for r in sec_rows]
    ck(all(secs), "分区表每行都是 5 列合法字面量")
    if all(secs):
        sec_names = [m.group(1) for m in secs]
        ck(len(set(sec_names)) == len(sec_names), "分区 id 无重复")

    fld_pat = re.compile(r'X\(\s*"([^"]+)"\s*,\s*"([^"]+)"')
    flds = [fld_pat.match(r) for r in fld_rows]
    ck(all(flds), "字段表每行前两列可解析")
    if all(flds):
        pairs = [(m.group(1), m.group(2)) for m in flds]
        ck(len(set(pairs)) == len(pairs), "(component, field) 无重复")
        ck(all(c in names for c, _ in pairs), "字段都挂在已知组件上")

    print("\n[B] 类型存在（Components.h）")
    structs = set(re.findall(r"^\s*struct\s+(\w+Component)\b", comp_h, re.M))
    missing_types = sorted({c[1].split("::")[1] for c in comps}
                           - structs)
    ck(not missing_types, "51 个 TYPE 都有 struct 定义（缺：%s）" %
       (", ".join(missing_types) or "无"))

    print("\n[C] 序列化键（SceneSerializer::kEntityKeys[]）")
    km = re.search(r"kEntityKeys\[\]\s*=\s*\{(.*?)\};", serializer, re.S)
    keys = set(re.findall(r'"([^"]+)"', km.group(1))) if km else set()
    ck(bool(keys), "kEntityKeys[] 可解析（%d 个键）" % len(keys))
    missing_keys = sorted({c[6] for c in comps} - keys)
    ck(not missing_keys, "每个 JSONKEY 都在白名单里（缺：%s）" %
       (", ".join(missing_keys) or "无"))

    print("\n[D] 锚点登记（InspectorPanel.cpp）")
    anchors = {c[7] for c in comps if c[7]}
    if all(secs):
        anchors |= {m.group(5) for m in secs if m.group(5)}
    missing_anchors = sorted(a for a in anchors if a not in panel)
    ck(not missing_anchors, "每个登记的 ANCHOR 都真被打印（缺：%s）" %
       (", ".join(missing_anchors) or "无"))

    print("\n[E] 派生消费点")
    ck("VENN_COMPONENT_SCHEMA(X)" in agent and
       "vcs::findField" in agent, "component.set 白名单由字段表派生")
    ck("return vcs::sectionKeywords(name);" in panel,
       "sectionKeywords 转发到分区表")
    ck(panel.count("vcs::sectionPod(name)") >= 2,
       "podKindOf / resetSection 都由分区表 POD 列分派")
    ck("#include \"ecs/ComponentSchema.h\"" in agent and
       "#include \"ecs/ComponentSchema.h\"" in panel,
       "两个消费点都引用同一张表")

    print("\n[F] 单一事实源")
    dup = []
    for p in (ROOT / "editor").glob("*.cpp"):
        if p.name == "AgentCommands.cpp":
            continue
        if "#define VENN_COMPONENT_TABLE" in p.read_text(encoding="utf-8",
                                                        errors="replace"):
            dup.append(p.name)
    for p in (ROOT / "engine").rglob("*.h"):
        if "#define VENN_COMPONENT_TABLE" in p.read_text(encoding="utf-8",
                                                        errors="replace"):
            dup.append(str(p.relative_to(ROOT)))
    ck("#define VENN_COMPONENT_TABLE" not in agent and not dup,
       "工程里没有第二份组件表（多余定义：%s）" % (", ".join(dup) or "无"))

    print("\n[G] argv / 自检 / 回归纪律")
    for flag in ("--profile", "--set", "--size"):
        ck(flag in args_cpp, "EditorArgs 支持 %s" % flag)
    for tok in ("--agent", "--batch", "--project"):
        ck(tok in args_cpp, "--help 仍含 %s（旧判据）" % tok)
    for suite in ("componentschema", "settings"):
        ck('"%s"' % suite in main_cpp, "自检套件 %s 已注册" % suite)

    tree = ast.parse(REGRESSION.read_text(encoding="utf-8"))
    default_len = None
    for node in ast.walk(tree):
        if isinstance(node, ast.Assign):
            for t in node.targets:
                if isinstance(t, ast.Name) and t.id == "DEFAULT" and \
                        isinstance(node.value, (ast.List, ast.Tuple)):
                    default_len = len(node.value.elts)
    # 基线 196 → 197（2026-11-25）：新增 `verify_editor_feat_2026_11_25`
    # 这条静态契约闸门并登记进 DEFAULT。这是**同步基线**，不是放宽判据 ——
    # 数量仍然是硬断言，之后谁再增删用例照样会在这里红。
    # 基线 197 → 207（2026-12-14）：P0-1 / P0-2 / P0-3 各登记了
    # `verify_team` / `verify_behavior_tree` / `verify_realtime` 等用例却没同步
    # 基线（既有欠账），P0-4 登记 `verify_interaction` 时一并同步。
    # 基线 207 → 208（2026-12-14）：P0-5 登记 `verify_hostcaps`。
    ck(default_len == 208, "DEFAULT 仍是 208 例（实得 %s）" % default_len)

    print("\n通过 %d 项，失败 %d 项" % (len(passes), len(fails)))
    print("结果: %s" % ("PASS" if not fails else "FAIL: " + "; ".join(fails)))
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
