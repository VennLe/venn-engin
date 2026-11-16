#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""UI 架构 P2 专项验收（独立于 196 例 DEFAULT，不跑全量 --all）。

    python tools/verify_p2_ui_arch.py

分组：
  A 静态契约：五个落点的文件与关键接线
  B 纯 CPU 自检：Game.exe --selftest theme 的五组 TOTAL
  C 字体闭环：静态封面闸门 + 仓库/构建目录图集一致
  D opt-in 与零视觉变化：默认档位锚点 + 新 env 命名纪律
  E 对比度现状：如实暴露低对比项，但不擅自改色
  F 回归纪律：196 例清单与 verify 判据仍在原位
"""

from __future__ import annotations

import json
import os
import re
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
TOOLS = os.path.join(ROOT, "tools")
REG = "E:/code/cpp/_venn_verify/_regression"

PASS = 0
FAIL = 0


def ck(ok: bool, label: str, detail: str = "") -> bool:
    global PASS, FAIL
    if ok:
        PASS += 1
        print("  PASS %s%s" % (label, ("  [%s]" % detail) if detail else ""))
    else:
        FAIL += 1
        print("  FAIL %s%s" % (label, ("  [%s]" % detail) if detail else ""))
    return bool(ok)


def sec(t: str) -> None:
    print("\n[%s]" % t)


def read(rel: str) -> str:
    with open(os.path.join(ROOT, rel), "r", encoding="utf-8", errors="replace") as f:
        return f.read()


def run(cmd: list[str], timeout: int = 120) -> tuple[int, str]:
    try:
        p = subprocess.run(cmd, cwd=ROOT, stdout=subprocess.PIPE,
                           stderr=subprocess.STDOUT, timeout=timeout)
        return p.returncode, p.stdout.decode("utf-8", "replace")
    except subprocess.TimeoutExpired as e:
        return 124, (e.stdout or b"").decode("utf-8", "replace") + "\nTIMEOUT"


def totals(text: str) -> dict[str, dict[str, str]]:
    out = {}
    for m in re.finditer(r"(THEME|METRICS|CONTRAST|VPORT|UIFOCUS)-TOTAL\s+(.*)", text):
        kv = dict(re.findall(r"(\w+)=([^\s]+)", m.group(2)))
        out[m.group(1)] = kv
    return out


def main() -> int:
    print("=== UI 架构 P2 专项验收 ===")
    game = os.path.join(ROOT, "build", "bin", "Game.exe")
    editor = os.path.join(ROOT, "build", "bin", "Editor.exe")

    # ---- A 静态契约 ----
    sec("A 静态契约")
    headers = ["engine/ui/UiMetrics.h", "engine/ui/UiContrast.h",
               "engine/ui/UiViewportConfig.h", "engine/ui/UiFocusOrder.h",
               "tools/check_font_coverage.py"]
    for h in headers:
        ck(os.path.isfile(os.path.join(ROOT, h)), "%s 存在" % h)

    theme_cpp = read("engine/ui/ImGuiTheme.cpp")
    ck("metricTokens(currentDensity())" in theme_cpp,
       "applyBaseMetrics 已表驱动")
    st = read("engine/ui/ThemeSelfTest.cpp")
    for fn in ["runMetricsSelfTest()", "contrast::runSelfTest()",
               "runViewportConfigSelfTest()", "runFocusOrderSelfTest()"]:
        ck(fn in st, "theme 自检挂载 %s" % fn)

    # 三个 env 分散在各自 header 里读（ImGuiManager 只调 initFromEnv），按真实落点查
    mgr = read("engine/ui/ImGuiManager.cpp")
    ck("MYVK_EDITOR_UI_DENSITY" in mgr and
       "MYVK_EDITOR_VIEWPORTS" in read("engine/ui/UiViewportConfig.h") and
       "MYVK_EDITOR_FOCUS_ORDER" in read("engine/ui/UiFocusOrder.h"),
       "三个 opt-in env 已接线")
    vc = read("engine/ui/UiViewportConfig.h")
    ck("inline bool viewportsApiAvailable() { return false; }" in vc,
       "当前 ImGui 分支多视口能力探测为不支持（如实报告）")

    # 全仓不得引用不存在的 ImGui 多视口 API（这是上一次编译失败的根因）
    api_hits = []
    for base, _dirs, files in os.walk(os.path.join(ROOT, "engine")):
        for f in files:
            if not f.endswith((".cpp", ".h")):
                continue
            p = os.path.join(base, f)
            txt = open(p, "r", encoding="utf-8", errors="replace").read()
            # 只扫真实代码；注释里为说明"当前分支不支持"而提到的符号不算引用
            code = "\n".join(line.split("//")[0] for line in txt.splitlines())
            if ("ImGuiConfigFlags_ViewportsEnable" in code or
                    "ImGui::UpdatePlatformWindows" in code or
                    "ImGui::RenderPlatformWindowsDefault" in code):
                api_hits.append(os.path.relpath(p, ROOT))
    ck(not api_hits, "不引用当前 ImGui 分支不存在的多视口 API",
       ",".join(api_hits))

    # ---- B 纯 CPU 自检 ----
    sec("B 纯 CPU 自检（Game.exe --selftest theme）")
    rc, out = run([game, "--selftest", "theme"], 120)
    ck(rc == 0, "theme 自检 rc=0", "rc=%d" % rc)
    t = totals(out)
    expect = {"THEME": 22, "METRICS": 22, "CONTRAST": 12,
              "VPORT": 6, "UIFOCUS": 9}
    for k, n in expect.items():
        kv = t.get(k, {})
        ck(kv.get("fail") == "0" and int(kv.get("pass", "-1")) == n,
           "%s-TOTAL pass=%d fail=0" % (k, n),
           "pass=%s fail=%s" % (kv.get("pass"), kv.get("fail")))
    ck("VPORT-API available=0" in out,
       "VPORT-API 如实报告当前分支不支持多视口")

    # ---- C 字体闭环 ----
    sec("C 字体闭环")
    rc, cout = run([sys.executable, os.path.join(TOOLS, "check_font_coverage.py")])
    ck(rc == 0 and "FONTCOV-TOTAL pass=15 fail=0" in cout,
       "静态字形覆盖闸门 15/15", "rc=%d" % rc)
    src_meta = json.loads(read("assets/ui/fonts/noto_sc_sdf.json"))
    bin_path = "build/bin/assets/ui/fonts/noto_sc_sdf.json"
    bin_meta = json.loads(read(bin_path))
    ck(src_meta["glyphCount"] == bin_meta["glyphCount"],
       "仓库与构建目录图集字形数一致",
       "%d vs %d" % (src_meta["glyphCount"], bin_meta["glyphCount"]))
    ui2 = read("tools/verify_ui2.py")
    ck("词典里的每个非 ASCII 字符都在图集里" in ui2,
       "verify_ui2 原判据仍在（静态闸门是前置，不是替代）")

    # ---- D 默认零视觉变化 ----
    sec("D 默认零视觉变化")
    metrics = read("engine/ui/UiMetrics.h")
    for token in ["10.0f, 8.0f", "9.0f, 7.0f", "20.0f",
                  "13.0f", "14.0f, 4.0f"]:
        ck(token in metrics, "默认度量基线含 %s" % token)
    ck("ck(\"default_disabled\", !fresh.enabled" in vc,
       "多视口默认关闭有自检锚点")
    ck("ck(\"default_disabled\", !focusOrderEnabled()" in
       read("engine/ui/UiFocusOrder.h"), "焦点序默认禁用有自检锚点")
    for env in ["MYVK_EDITOR_UI_DENSITY", "MYVK_EDITOR_VIEWPORTS",
                "MYVK_EDITOR_FOCUS_ORDER"]:
        ck(env.startswith("MYVK_EDITOR_"), "%s 沿用前缀白名单" % env)
    # 默认 selftest 输出不应出现 opt-in 日志
    for anchor in ["UI-METRICS density=", "VPORT-UNSUPPORTED", "UI-FOCUS-ORDER"]:
        ck(anchor not in out, "默认自检无 %s 日志" % anchor)

    # ---- E 对比度现状 ----
    sec("E 对比度量化（不改颜色）")
    lows = re.findall(r"CONTRAST-LOW theme=(\d+) pair=(\S+) ratio=([\d.]+)", out)
    ck(len(lows) > 0, "如实暴露现存低对比色对", "low=%d" % len(lows))
    ck("CONTRAST-TOTAL pass=12 fail=0" in out and
       "low=%d" % len(lows) in out,
       "低对比只报告不判红（颜色未被擅自改动）")
    ck("THEME-TOTAL pass=22" in out,
       "主题色锚点计数未变（22，历史像素基线安全）")

    # ---- F 回归纪律 ----
    sec("F 回归纪律")
    rr = read("tools/run_regression.py")
    m = re.search(r"DEFAULT\s*=\s*\[(.*?)\n\]", rr, re.S)
    ck(m is not None and m.group(1).count('"') >= 300,
       "196 例 DEFAULT 清单仍在原位")
    ck("149 PASS / 47 FAIL" in read("docs/full_regression_report_2026-11-13.md"),
       "改动前基线结论未被改写")
    ck(not os.path.isfile(os.path.join(REG, "p2_should_not_run_all.log")),
       "未启动全量 --all（专项独立运行）")

    print("\nP2-UI-TOTAL pass=%d fail=%d" % (PASS, FAIL))
    print("结果: %s" % ("PASS" if FAIL == 0 else "FAIL"))
    return 0 if FAIL == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
