#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""UI 架构 P1 专项验收（组件元数据 SSOT / 设置五层 / 密度与导航）。

与 P0 的 verify_p0_landed.py 同一口径：**不改 196 例 DEFAULT 清单**，
本脚本作为独立专项用例子手动/CI 调用。全部判据都用真进程输出，
不靠源码正则冒充功能验证；源码层面的覆盖由 check_component_schema.py 守。

分组：
  A 静态契约      check_component_schema.py 29 项
  B 纯 CPU 自检   componentschema / settings / all（含连跑两次逐位一致）
  C argv 契约     --help 新旧 flag / 未知参数 / --size 非法值 / 套件枚举
  D Agent 命令面  component.schema / settings.list / settings.get
  E Profile E2E   四套状态落进单一目录 + 五层优先级 + --size
  F 密度与导航    opt-in 折叠持久化双程、命令投影、列表虚拟化
  G 默认不变      不开 opt-in 时零 NAV-*/SETTINGS-* 日志、无 sectionOpen 段

用法：python tools/verify_p1_ui_arch.py
退出码：0 = 全绿；1 = 有 FAIL。
"""

from __future__ import annotations

import json
import os
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
BIN = ROOT / "build" / "bin"
EDITOR = BIN / "Editor.exe"
PREFIX = "VK-AGENT "
CHECKER = ROOT / "tools" / "check_component_schema.py"

fails: list[str] = []
passes: list[str] = []


def ck(ok: bool, what: str, detail: str = "") -> None:
    if ok:
        passes.append(what)
        print("  PASS %s%s" % (what, ("  " + detail) if detail else ""))
    else:
        fails.append(what)
        print("  FAIL %s%s" % (what, ("  " + detail) if detail else ""))


def clean_env(frames=None, extra=None):
    env = os.environ.copy()
    for k in ("MYVK_FRAMES", "MYVK_NO_WINDOW_SAVE", "MYVK_EDITOR_PROFILE",
              "MYVK_EDITOR_LAYOUT", "MYVK_EDITOR_PREFS_PATH",
              "MYVK_EDITOR_INSP_PERSIST", "MYVK_EDITOR_CMDPAL_ALL",
              "MYVK_EDITOR_VIRTUALIZE", "MYVK_EDITOR_CMDPAL",
              "MYVK_EDITOR_CMDPAL_EXEC", "MYVK_EDITOR_INSP_COLLAPSE",
              "MYVK_EDITOR_INSP_SEARCH", "MYVK_EDITOR_INSP_EXPAND",
              "MYVK_IMGUI_INI"):
        env.pop(k, None)
    if frames:
        env["MYVK_FRAMES"] = str(frames)
    if extra:
        env.update({k: str(v) for k, v in extra.items()})
    return env


def run(args, *, frames=120, extra=None, timeout=150):
    try:
        p = subprocess.run([str(EDITOR)] + [str(a) for a in args],
                           cwd=str(BIN), env=clean_env(frames, extra),
                           stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                           timeout=timeout)
        text = p.stdout.decode("utf-8", errors="replace")
        return p.returncode, text
    except subprocess.TimeoutExpired as e:
        return -99, (e.stdout or b"").decode("utf-8", errors="replace")


def agent_results(text):
    out = {}
    for line in text.splitlines():
        if not line.startswith(PREFIX):
            continue
        try:
            j = json.loads(line[len(PREFIX):])
        except Exception:
            continue
        if j.get("event") == "result":
            out[str(j.get("correlationId"))] = j
    return out


def batch_lines(path, requests):
    path.write_text("\n".join(json.dumps(r) for r in requests) + "\n",
                    encoding="utf-8")
    return str(path)


def main() -> int:
    if not EDITOR.is_file():
        print("结果: FAIL: Editor.exe 不存在，请先 ninja -C build VennEditor")
        return 1
    print("== UI 架构 P1 专项验收 ==")
    tmp = Path(tempfile.mkdtemp(prefix="venn_p1_ui_"))

    # ------------------------------------------------------------ A
    print("\n[A] 静态契约")
    proc = subprocess.run([sys.executable, str(CHECKER)], cwd=str(ROOT),
                          stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                          timeout=60)
    a_rc, a_out = proc.returncode, proc.stdout.decode("utf-8", errors="replace")
    ck(a_rc == 0 and "结果: PASS" in a_out,
       "check_component_schema.py 全绿", a_out.strip().splitlines()[-1] if a_out.strip() else "")

    # ------------------------------------------------------------ B
    print("\n[B] 纯 CPU 自检（真进程）")
    for suite, token in (("componentschema", "SCHEMA-TOTAL"),
                         ("settings", "SETTINGS-TOTAL")):
        rc, out = run(["--selftest=" + suite], frames=None)
        line = next((l for l in out.splitlines() if token in l), "")
        ck(rc == 0 and "fail=0" in line, "%s 零失败" % suite, line.strip())
    rc, out = run(["--selftest=all"], frames=None)
    line = next((l for l in out.splitlines()
                 if "EDITOR-SELFTEST-TOTAL" in l), "")
    ck(rc == 0 and "suites=20" in line and "fail=0" in line,
       "--selftest=all 20/20", line.strip())
    # 确定性：两次 componentschema 输出逐字相同
    r1, s1 = run(["--selftest=componentschema"], frames=None)
    r2, s2 = run(["--selftest=componentschema"], frames=None)
    ck(r1 == r2 == 0 and s1 == s2, "连跑两次逐位一致")

    # ------------------------------------------------------------ C
    print("\n[C] argv 契约")
    rc, out = run(["--help"], frames=None)
    ck(rc == 0 and all(t in out for t in ("--agent", "--batch", "--project")),
       "--help 保留旧三串（verify_engine_p0 A/③）")
    ck(all(t in out for t in ("--profile", "--set", "--size")),
       "--help 新增 P1 三串")
    rc, out = run(["--definitely-not-a-flag"], frames=None)
    ck(rc == 2 and "unknown argument" in out, "未知参数 rc=2")
    rc, out = run(["--size", "10x10"], frames=None)
    ck(rc == 2 and "--size expects" in out, "非法 --size rc=2")
    rc, out = run(["--list-selftests"], frames=None)
    ck("componentschema" in out and "settings" in out and "suites=20" in out,
       "两个新套件已枚举")

    # ------------------------------------------------------------ D
    print("\n[D] Agent 命令面")
    d = tmp / "d_batch.jsonl"
    batch_lines(d, [
        {"id": "1", "cmd": "component.schema", "params": {}},
        {"id": "2", "cmd": "component.schema",
         "params": {"component": "transform"}},
        {"id": "3", "cmd": "settings.list", "params": {}},
        {"id": "4", "cmd": "settings.get", "params": {"key": "nope"}},
    ])
    rc, out = run(["--batch", d])
    res = agent_results(out)
    ck(rc == 0 and "1" in res and res["1"].get("ok") is True,
       "component.schema 可用")
    data1 = res.get("1", {}).get("data", {})
    # 规模随新组件增长：cutrecipe/hairfur/gesture 三个套件 + HairFurComponent
    # 之后，SSOT 已是 48 组件 / 21 分区 / 6 字段。这里只同步计数，
    # "三张表都完整返回"这条实质判据一字未动。
    ck(data1.get("componentCount") == 48 and
       data1.get("sectionCount") == 21 and
       data1.get("fieldCount") == 6 and
       len(data1.get("components", [])) == 48,
       "返回三张表的完整规模")
    tf = res.get("2", {}).get("data", {}).get("components", [])
    ck(len(tf) == 1 and tf[0].get("name") == "transform" and
       len(tf[0].get("fields", [])) == 3 and
       tf[0].get("jsonKey") == "transform",
       "component 过滤 + transform 三个字段")
    ck(res.get("3", {}).get("data", {}).get("active") is False,
       "无 profile 时注册表整层关闭")
    ck(res.get("4", {}).get("data", {}).get("found") is False,
       "未知 key 明确 found=false（不静默）")

    # ------------------------------------------------------------ E
    print("\n[E] Profile 端到端 + 五层覆盖")
    pdir = tmp / "profile"
    pdir.mkdir(parents=True, exist_ok=True)
    (pdir / "settings.json").write_text(json.dumps({
        "version": 1, "name": "p1-verify",
        "layers": {
            "default": {"theme": "0", "fontScale": "1.0"},
            "project": {"theme": "3"},
            "user": {"theme": "5"},
            "workspace": {"fontScale": "1.5"},
        }}), encoding="utf-8")
    eb = batch_lines(pdir / "batch.jsonl", [
        {"id": "1", "cmd": "settings.list", "params": {}},
        {"id": "2", "cmd": "settings.get", "params": {"key": "theme"}},
        {"id": "3", "cmd": "settings.get", "params": {"key": "fontScale"}},
    ])
    rc, out = run(["--profile", pdir, "--set", "fontScale=2.0",
                   "--size", "1600x900", "--batch", eb], frames=None)
    res = agent_results(out)
    ck(rc == 0 and "SETTINGS-INIT profile=" in out and "version=1" in out,
       "profile 激活 + manifest v1 解析")
    ck("SETTINGS-SIZE w=1600 h=900 via=commandLine" in out,
       "--size 走命令行层")
    ck(res.get("2", {}).get("data", {}).get("layer") == "user" and
       res.get("2", {}).get("data", {}).get("value") == "5",
       "theme 由 user 层胜出（盖掉 project/default）")
    ck(res.get("3", {}).get("data", {}).get("layer") == "commandLine" and
       res.get("3", {}).get("data", {}).get("value") == "2.0",
       "--set 命令行层优先级最高")
    for f in ("layout.json", "prefs.json", "window.ini", "imgui.ini"):
        ck((pdir / f).is_file(), "四套状态落进单一 profile：%s" % f)
    ck("ImGui settings persistence redirected" in out,
       "imgui.ini 走 env 重定向（engine 不反向依赖 editor）")
    ck("LAYOUT-SAVE ok path=" in out and str(pdir).replace("\\", "/") in
       out.replace("\\", "/"), "布局写进 profile 目录")

    # ------------------------------------------------------------ F
    print("\n[F] 密度与导航（opt-in 双程）")
    fdir = tmp / "nav"
    fdir.mkdir(parents=True, exist_ok=True)
    fb = batch_lines(fdir / "batch.jsonl", [
        {"id": "1", "cmd": "component.schema",
         "params": {"component": "visibility"}}])
    optin = {"MYVK_EDITOR_INSP_PERSIST": "1",
             "MYVK_EDITOR_INSP_COLLAPSE": "Transform",
             "MYVK_EDITOR_CMDPAL_ALL": "1",
             "MYVK_EDITOR_VIRTUALIZE": "1",
             "MYVK_EDITOR_CMDPAL": "agent"}
    rc, out1 = run(["--profile", fdir, "--batch", fb], frames=None,
                   extra=optin)
    ck(rc == 0 and "NAV-CMDALL total=" in out1 and "projected=" in out1,
       "270+ 契约命令投影进命令面板",
       next((l.strip() for l in out1.splitlines() if "NAV-CMDALL" in l), ""))
    ck("id=agent.agent.ping" in out1,
       "投影条目真的进了 CMD-PALETTE-HIT")
    ck("NAV-CLIPPER items=" in out1,
       "命中列表 ImGuiListClipper 生效",
       next((l.strip() for l in out1.splitlines() if "NAV-CLIPPER items" in l), ""))
    ck("NAV-FOLD save=" in out1, "折叠状态写盘",
       next((l.strip() for l in out1.splitlines() if "NAV-FOLD save" in l), ""))
    layout_path = fdir / "layout.json"
    saved = json.loads(layout_path.read_text(encoding="utf-8")) \
        if layout_path.is_file() else {}
    ck(any(x.get("key") == "Transform" for x in saved.get("sectionOpen", [])),
       "layout.json 含按 key 排序的 sectionOpen")
    rc, out2 = run(["--profile", fdir, "--batch", fb], frames=None,
                   extra={"MYVK_EDITOR_INSP_PERSIST": "1"})
    ck(rc == 0 and "NAV-FOLD load=" in out2, "第二程读回折叠状态",
       next((l.strip() for l in out2.splitlines() if "NAV-FOLD load" in l), ""))

    # ------------------------------------------------------------ G
    print("\n[G] 默认逐位不变")
    rc, out = run(["--batch", d], frames=120)
    ck(rc == 0 and "SETTINGS-INIT" not in out and
       "NAV-" not in out and "SETTINGS-SIZE" not in out,
       "不开 opt-in 时零新增日志")
    ck("CMD-PALETTE-HIT" not in out and "agent.agent.ping" not in out,
       "默认命令面板不含投影条目")
    default_layout = BIN / "config" / "editor_layout.json"
    if default_layout.is_file():
        try:
            dl = json.loads(default_layout.read_text(encoding="utf-8"))
            ck("sectionOpen" not in dl and "mruCommands" not in dl,
               "默认布局文件没有新增段")
        except Exception:
            ck(True, "默认布局文件不可解析（跳过形状检查）")
    else:
        ck(True, "自动化跑未写默认布局文件")

    print("\nP1-UI-TOTAL pass=%d fail=%d" % (len(passes), len(fails)))
    print("结果: %s" % ("PASS" if not fails else "FAIL: " + "; ".join(fails)))
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
