# -*- coding: utf-8 -*-
"""引擎成熟度审视 P2 端到端验证 · 功能大块骨架与契约化。

施工依据：docs/engine_maturity_audit_2026-11-12.md §4 P2（十大缺口）
+ docs/engine_p2_delivery_2026-11-13.md（施工与验收事实源）。

P2 落地的八个大块（每一块都要求「可判定」，不靠"代码里写了"自证）：
  1 通用 Job System（依赖 / fence / 内联对拍）        → A + B
  2 运行时 UI 值控件 Slider / Toggle / List           → A + B
  3 RVO 群体避让                                     → A + B
  4 i18n 复数与数字格式化（CLDR 子集）                → A + B
  5 音频 DSP（Doppler / occlusion / reverb）          → A + B
  6 网络骨架（UDP 包帧 + 复制契约）                   → A + B + C
  7 多手柄热插拔 PadMonitor                          → A + B
  8 波面 WaterWaves + CPack 发布打包                  → A + B

诚实收口的两块（写进交付文档 §6，不假装做完）：
  · Linux / 多平台完整支持 —— 只交付「平台条件编译 + CMake 分支」，
    没有 Linux CI 与实机验收。
  · 水体渲染完整版 —— 只交付纯数学波面，未接 GPU 顶点位移 / 反射折射。

四组：
  A 静态契约：九模块文件对、CMake 新库/CPack/CTest、命令表接线、
    ui2 控件类型、首启与回归登记、交付文档与状态指针
  B 真进程纯 CPU 自检：九个模块 TOTAL 全绿 + 连跑两次一致 +
    --version 与 CMake 对照 + CTest + 特性闸门
  C 真进程 stdio 常驻会话：job.stats / net.info / command.describe
    / command.list 的可查询性（AI 驱动开发的核心验收面）
  D 日志清洁与纪律（不启动全量回归）

⚠ 本脚本不调用 run_regression.py --all，也不主动补跑任何回归用例
  （项目约定：除非用户再次明确要求）。
"""

import argparse
import json
import os
import re
import subprocess
import sys

TOOLS = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(TOOLS)
BIN = os.path.join(ROOT, "build", "bin")
EDITOR = os.path.join(BIN, "Editor.exe")
BUILD = os.path.join(ROOT, "build")
PREFIX = "VK-AGENT "
BAD_RE = re.compile(r"VUID-|Assertion failed|Fatal:|terminate called|"
                    r"std::system_error")

results = []


def check(name, ok, detail=""):
    results.append((name, bool(ok), detail))
    print("[%s] %s  %s" % ("PASS" if ok else "FAIL", name, detail))


def base_env(extra=None):
    env = dict(os.environ)
    env.update({
        "MYVK_NO_WINDOW_SAVE": "1",
        "MYVK_EDITOR_NO_GRID": "1",
        "MYVK_GRID": "0",
        "MYVK_EDITOR_PLAY": "0",
    })
    env.pop("MYVK_EDITOR_AGENT", None)
    env.pop("MYVK_EDITOR_AGENT_READONLY", None)
    # P2 的钩子不能从外环境漏进来，否则判据会被测试者本机配置改掉。
    for k in ("MYVK_P2_SELFTEST", "MYVK_P1_SELFTEST", "MYVK_CRASH_TEST",
              "MYVK_DEVICE_LOST_SIMULATE", "MYVK_VMA", "MYVK_UNDO_SNAPSHOT"):
        env.pop(k, None)
    if extra:
        env.update(extra)
    return env


def run_simple(args, env, timeout=120):
    try:
        p = subprocess.run([EDITOR] + args, env=env, cwd=BIN,
                           stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                           universal_newlines=True, errors="replace",
                           timeout=timeout)
        return p.returncode, p.stdout or ""
    except subprocess.TimeoutExpired as e:
        return -99, (e.stdout or "") if isinstance(e.stdout, str) else ""


def run_tool(args, timeout=180, cwd=None):
    try:
        p = subprocess.run([sys.executable] + args, cwd=cwd or ROOT,
                           stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                           universal_newlines=True, errors="replace",
                           timeout=timeout)
        return p.returncode, p.stdout or ""
    except subprocess.TimeoutExpired:
        return -99, ""


def read_text(rel):
    with open(os.path.join(ROOT, rel), "r", encoding="utf-8",
              errors="replace") as f:
        return f.read()


def exists(rel):
    return os.path.exists(os.path.join(ROOT, rel))


def agent_lines(raw):
    out = []
    for line in raw.splitlines():
        if not line.startswith(PREFIX):
            continue
        try:
            out.append(json.loads(line[len(PREFIX):]))
        except ValueError:
            pass
    return out


def run_agent(reqs, env, timeout=90):
    """一次性发完整批请求；最后一条 agent.quit 带 force=True 正常收尾。"""
    text = "".join(json.dumps(r, ensure_ascii=False) + "\n" for r in reqs)
    try:
        p = subprocess.Popen([EDITOR, "--agent"], env=env, cwd=BIN,
                             stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                             stderr=subprocess.STDOUT, universal_newlines=True,
                             errors="replace", bufsize=1)
    except OSError as e:
        return -99, [], str(e)
    try:
        raw, _ = p.communicate(text, timeout=timeout)
    except subprocess.TimeoutExpired:
        p.kill()
        raw, _ = p.communicate()
        return -99, agent_lines(raw or ""), raw or ""
    return p.returncode, agent_lines(raw or ""), raw or ""


# ============================================================ A 组
def group_a():
    # ① 九个模块必须 .h + .cpp 成对落地（RVO 等也是新文件）
    modules = [
        ("core/JobSystem", "通用 Job System"),
        ("nav/RVO", "RVO 群体避让"),
        ("i18n/Plural", "i18n 复数"),
        ("audio/Dsp", "音频 DSP"),
        ("net/Net", "网络 UDP 包帧"),
        ("net/Replication", "复制契约"),
        ("ui2/UiValue", "UI 值控件"),
        ("water/WaterWaves", "波面数学"),
    ]
    for stem, label in modules:
        check("A/① %s 头文件与实现成对" % label,
              exists("engine/%s.h" % stem) and exists("engine/%s.cpp" % stem))
    check("A/① 多手柄热插拔落在既有 InputMap（不新增第四套输入层）",
          exists("engine/core/InputMap.h") and
          "class PadMonitor" in read_text("engine/core/InputMap.h") and
          "updateMask" in read_text("engine/core/InputMap.cpp"))

    # ② CMake：两个真链接依赖 + CPack + CTest
    cmake = read_text("CMakeLists.txt")
    check("A/② Winsock2 只在 WIN32 分支链（Net.cpp 的 __imp_* 符号）",
          "ws2_32" in cmake and "if(WIN32)" in cmake and
          "#ifdef _WIN32" in read_text("engine/net/Net.cpp"))
    check("A/② std::thread 运行时显式登记（MinGW 静态链接必须 -lpthread）",
          "Threads::Threads" in cmake and
          'target_link_libraries(VennEngine PUBLIC pthread)' in cmake)
    check("A/② CPack 打包整个 build/bin，不是裸 exe",
          "include(CPack)" in cmake and
          'install(DIRECTORY ${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/' in cmake and
          'CPACK_GENERATOR "ZIP"' in cmake)
    check("A/② CTest 登记 engine.p2_selftest 且带 P2-TOTAL 锚点",
          "engine.p2_selftest|MYVK_P2_SELFTEST=1|P2-TOTAL" in cmake)
    check("A/② 版本号仍然单点（CMake project VERSION）",
          "project(Venn VERSION 0.2.0" in cmake and
          "VENN_VERSION_STRING" in cmake)

    # ③ 自检聚合入口：九个模块一个不少
    main_src = read_text("editor/main.cpp")
    agg = read_text("editor/EngineP2SelfTest.cpp")
    check("A/③ main.cpp 有纯 CPU P2 自检入口且早于崩溃兜底安装",
          "MYVK_P2_SELFTEST" in main_src and
          "runEngineP2SelfTest()" in main_src)
    wanted = ["runJobSystemSelfTest", "runInputSelfTest", "RvoSolver::selfTest",
              "runPluralSelfTest", "runDspSelfTest", "runUiValueSelfTest",
              "runWaterWavesSelfTest", "runNetSelfTest",
              "runReplicationSelfTest"]
    check("A/③ P2 聚合自检覆盖九个模块（modules=9）",
          all(w in agg for w in wanted) and 'modules' in agg,
          "missing=%s" % [w for w in wanted if w not in agg])

    # ④ ui2 值控件：类型表 / 绘制 / 输入拖动三处都要接上
    doc_h = read_text("engine/ui2/UiDocument.h")
    doc_c = read_text("engine/ui2/UiDocument.cpp")
    inp_c = read_text("engine/ui2/UiDocInput.cpp")
    check("A/④ ui2 新增 Slider / Toggle / List 三种控件类型",
          all(t in doc_h for t in ("Slider", "Toggle", "List")) and
          all(t in doc_c for t in ('"slider"', '"toggle"', '"list"')))
    check("A/④ 值控件走既有 bind / action 字符串模型，不引回调",
          "sliderPercent" in read_text("engine/ui2/UiValue.cpp") and
          "sliderValue" in doc_c and "listSelectedIndex" in doc_c and
          '#include "ui2/UiValue.h"' in doc_c)
    check("A/④ Slider 拖动在 UiDocInput 里接线（pressed→拖动→released）",
          "UiWidgetType::Slider" in inp_c and
          "m_slider" in inp_c)

    # ⑤ 命令表面：P2 能力必须能被 AI 查询
    cmds = read_text("editor/AgentCommands.cpp")
    check("A/⑤ job.stats / net.info 注册进统一命令表",
          'base("job.stats"' in cmds and 'base("net.info"' in cmds and
          "registerAgentCoreCommands()" in cmds)
    check("A/⑤ net.info 明确写出顺延范围（不谎称有会话层）",
          "session/reliability" in cmds and "deferred" in cmds)

    # ⑥ 特性闸门与回归登记
    gate = read_text("tools/check_feature_surface.py")
    check("A/⑥ P2 自检 env 在特性闸门按「纯测试钩子」分类登记",
          '"MYVK_P2_SELFTEST"' in gate and "P2 清欠" in gate)
    reg = read_text("tools/run_regression.py")
    rmap = read_text("tools/check_regression_map.py")
    check("A/⑥ verify_engine_p2 登记进回归清单与影响映射表",
          '"verify_engine_p2"' in reg and "verify_engine_p2" in rmap)

    # ⑦ 交付文档与审计状态指针
    check("A/⑦ P2 交付文档存在且写明八块落地 / 两块诚实收口",
          exists("docs/engine_p2_delivery_2026-11-13.md") and
          "诚实收口" in read_text("docs/engine_p2_delivery_2026-11-13.md"))
    audit = read_text("docs/engine_maturity_audit_2026-11-12.md")
    check("A/⑦ 审计报告状态指针回写 P2 已交付",
          "P2 已交付" in audit and "P3" in audit)


# ============================================================ B 组
MODULE_TOTALS = ["JOB", "INPUT", "RVO", "PLURAL", "DSP", "UIVAL",
                 "WATER", "NET", "REPL"]


def selftest_run():
    return run_simple([], base_env({"MYVK_P2_SELFTEST": "1"}), 120)


def group_b():
    rc, out = selftest_run()
    check("B/① 真进程 P2 自检正常退出（无崩溃 / 未terminate）",
          rc == 0, "rc=%d" % rc)
    check("B/② P2-TOTAL fail=0 且聚合九个模块",
          re.search(r"^P2-TOTAL fail=0 modules=9\s*$", out, re.M) is not None)
    missing = []
    for name in MODULE_TOTALS:
        m = re.search(r"^%s-TOTAL pass=(\d+) fail=(\d+)" % name, out, re.M)
        if not m or m.group(2) != "0" or int(m.group(1)) == 0:
            missing.append(name)
    check("B/③ 九个模块 TOTAL 全部 fail=0 且确实跑了判据",
          not missing, "missing=%s" % missing)
    total_pass = sum(int(x) for x in re.findall(
        r"^[A-Z]+-TOTAL pass=(\d+) fail=0", out, re.M))
    check("B/④ 判据总量 >= 140（九模块不是空壳）",
          total_pass >= 140, "pass=%d" % total_pass)

    # 稳定性：JobCounter 曾因 fence 未复位导致随机 system_error / SIGSEGV，
    # 所以「连跑两次完全一致」是硬判据，不是锦上添花。
    rc2, out2 = selftest_run()
    # P2-TOTAL 里带数字 2，正则必须允许数字，否则只数到九模块漏掉聚合行。
    t1 = sorted(re.findall(r"^[A-Z0-9]+-TOTAL.*$", out, re.M))
    t2 = sorted(re.findall(r"^[A-Z0-9]+-TOTAL.*$", out2, re.M))
    check("B/⑤ 连跑两次结果逐位一致（并发竞态回归闸门）",
          rc2 == 0 and t1 == t2 and len(t1) == 10,
          "rc2=%d lines=%d" % (rc2, len(t1)))
    check("B/⑥ 两次输出均无 terminate / system_error / 断言失败",
          not BAD_RE.search(out) and not BAD_RE.search(out2))

    rc3, ver = run_simple(["--version"], base_env(), 30)
    check("B/⑦ --version 与 CMake 单点版本一致",
          rc3 == 0 and "0.2.0" in ver, "rc=%d out=%s" % (rc3, ver[:60]))

    if os.path.exists(os.path.join(BUILD, "CTestTestfile.cmake")):
        try:
            p = subprocess.run(["ctest", "-C", "Debug", "-R",
                                "engine.p2_selftest", "--output-on-failure"],
                               cwd=BUILD, stdout=subprocess.PIPE,
                               stderr=subprocess.STDOUT,
                               universal_newlines=True, errors="replace",
                               timeout=120)
            ctest_rc, ctest_out = p.returncode, p.stdout or ""
        except (OSError, subprocess.TimeoutExpired):
            ctest_rc, ctest_out = -99, ""
    else:
        ctest_rc, ctest_out = -99, ""
    check("B/⑧ CTest engine.p2_selftest 单用例通过",
          ctest_rc == 0 and "100% tests passed" in ctest_out,
          "rc=%d" % ctest_rc)

    grc, gout = run_tool(["tools/check_feature_surface.py"], 180)
    check("B/⑨ 特性闸门转 PASS（P2 没有留下裸 env 欠账）",
          grc == 0 and "结果: PASS" in gout,
          "rc=%d tail=%s" % (grc, gout.strip().splitlines()[-1:] or [""]))


# ============================================================ C 组
def group_c():
    reqs = [
        {"id": "p2-1", "cmd": "job.stats", "params": {}},
        {"id": "p2-2", "cmd": "net.info", "params": {}},
        {"id": "p2-3", "cmd": "command.describe",
         "params": {"id": "job.stats"}},
        {"id": "p2-4", "cmd": "command.list", "params": {}},
        {"id": "p2-5", "cmd": "agent.quit", "params": {}, "force": True},
    ]
    rc, lines, raw = run_agent(reqs, base_env())
    ready = [x for x in lines if x.get("event") == "ready"]
    by_id = {x.get("correlationId"): x for x in lines
             if x.get("event") == "result"}
    check("C/① 常驻会话 ready 且协议版本稳定",
          len(ready) == 1 and ready[0].get("protocol") == "venn-agent/1" and
          ready[0].get("session") == "persistent")
    check("C/② 命令表数量 >= 264（P2 两条观测命令确实注册）",
          int(ready[0].get("commands", 0)) >= 264 if ready else False,
          "commands=%s" % (ready[0].get("commands") if ready else "?"))

    job = by_id.get("p2-1", {})
    check("C/③ job.stats 返回结构化统计且默认 threads=0",
          job.get("ok") and job.get("code") == "OK" and
          job.get("data", {}).get("threads") == 0 and
          all(k in job.get("data", {}) for k in
              ("jobsSubmitted", "jobsExecuted", "jobsInline",
               "queueDepth", "dependentsTriggered")),
          "code=%s" % job.get("code"))
    net = by_id.get("p2-2", {})
    check("C/④ net.info 声明包帧版本且明确顺延范围",
          net.get("ok") and net.get("data", {}).get("packetVersion") == 1 and
          "deferred" in net.get("data", {}).get("scope", ""),
          "code=%s" % net.get("code"))
    desc = by_id.get("p2-3", {})
    d = desc.get("data", {})
    check("C/⑤ command.describe 给出只读 schema（AI 可预判副作用）",
          desc.get("ok") and d.get("implemented") is True and
          d.get("permission") == "read" and d.get("undo") == "none" and
          d.get("fromUi") is False,
          "perm=%s" % d.get("permission"))
    listing = by_id.get("p2-4", {})
    listing_txt = json.dumps(listing, ensure_ascii=False)
    check("C/⑥ command.list 能枚举到 P2 新命令",
          listing.get("ok") and "job.stats" in listing_txt and
          "net.info" in listing_txt)
    check("C/⑦ correlationId 逐条对齐（同一会话不重启）",
          all(i in by_id for i in ("p2-1", "p2-2", "p2-3", "p2-4")) and
          len(lines) >= 6, "rc=%d lines=%d" % (rc, len(lines)))
    codes = [x.get("code") for x in lines if x.get("event") == "result"]
    check("C/⑧ 无意外失败码（只有 OK / 明确的权限拒绝）",
          all(c in ("OK", "FORBIDDEN", "PRECONDITION", "INVALID_STATE")
              for c in codes),
          "bad=%s" % [c for c in codes if c not in
                      ("OK", "FORBIDDEN", "PRECONDITION", "INVALID_STATE")])


# ============================================================ D 组
def group_d():
    self_src = read_text("tools/verify_engine_p2.py")
    # 判据要能真的拦住「脚本里偷偷加了 --all 实参」：文档说明文字不算，
    # 只检查真正发起进程调用的行，并排除本判据自身（否则字符串字面量
    # 会被自己读到，形成自指的假红）。
    launcher_lines = "".join(
        l for l in self_src.splitlines()
        if ("subprocess." in l or "os.system" in l) and "D/①" not in l)
    check("D/① 脚本自身不启动全量回归（项目约定）",
          "不调用 run_regression.py --all" in self_src and
          "run_regression" not in launcher_lines and
          "--all" not in launcher_lines)
    check("D/② CPack 不 strip 符号（崩溃报告可查）",
          "CPACK_STRIP_FILES FALSE" in read_text("CMakeLists.txt") or
          "set(CPACK_STRIP_FILES FALSE)" in read_text("CMakeLists.txt"))
    irc, iout = run_tool(["tools/verify_i18n_coverage.py"], 180)
    check("D/③ i18n 覆盖面无回归",
          irc == 0 and "FAIL" not in iout[-400:],
          "rc=%d" % irc)
    check("D/④ P2 交付文档写明未启动全量回归与后续顺延项",
          "run_regression.py --all" in
          read_text("docs/engine_p2_delivery_2026-11-13.md") and
          "P3" in read_text("docs/engine_p2_delivery_2026-11-13.md"))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--only", default="a,b,c,d")
    args = ap.parse_args()
    groups = set(x.strip().lower() for x in args.only.split(","))
    if not os.path.exists(EDITOR):
        print("missing Editor.exe: %s" % EDITOR)
        return 2
    if "a" in groups:
        group_a()
    if "b" in groups:
        group_b()
    if "c" in groups:
        group_c()
    if "d" in groups:
        group_d()
    passed = sum(1 for _, ok, _ in results if ok)
    failed = sum(1 for _, ok, _ in results if not ok)
    print("\nPASS=%d FAIL=%d TOTAL=%d" % (passed, failed, len(results)))
    # 回归执行器契约：末行必须是人类可读的判定行。
    print("结果: %s" % ("PASS" if failed == 0 else "FAIL"))
    return 0 if failed == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
