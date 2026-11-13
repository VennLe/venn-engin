# -*- coding: utf-8 -*-
"""引擎成熟度审视 P3 端到端验证 · 高级能力的契约化落地。

施工依据：docs/engine_maturity_audit_2026-11-12.md §4 P3（九项）
+ §6「明确不做」+ docs/launcher_roadmap.md §9
+ docs/engine_p3_delivery_2026-11-13.md（施工与验收事实源）。

P3 落地的七块（每一块都要求「可判定」，不靠"代码里写了"自证）：
  1 ColorVolume      色彩体积 / HDR10 元数据 / 能力协商       → A + B
  2 Stereo           立体几何 / viewport / XR 轴契约          → A + B
  3 SkinningLod      coarseBoneCap 渲染侧上传裁剪（真接线）  → A + B
  4 MotionMatching   特征检索 + 惯性化                       → A + B
  5 LiveLink         帧缓冲 / 骨名映射 / 包帧编解码           → A + B
  6 AnimGraphCanvas  连线校验 / 自动排布 / JSON 往返          → A + B
  7 Reimport         增量重导入规划 / 稳定资产 ID             → A + B

两块**按既有范围纪律明确不做**，不假装完成、也不写空壳：
  · 插件与模板市场 —— 审计 §6 明确不做
  · 自动更新       —— launcher_roadmap §9 明确不做
另有若干「契约层已交付、runtime 顺延」的边界，逐条写在交付文档 §5。

四组：
  A 静态契约：七模块文件对、CTest/main 钩子、Renderer 接线、
    命令表观测面、特性闸门、回归登记、交付文档与状态指针
  B 真进程纯 CPU 自检：七模块 TOTAL 全绿 + 连跑两次逐位一致 +
    CTest + 特性闸门 + 回归映射表 + i18n 覆盖面
  C 真进程 stdio 常驻会话：p3.scope / 六条 *.info / command.describe
    / command.list 的可查询性（AI 驱动开发的核心验收面）
  D 日志清洁与纪律（不启动全量回归）

⚠ 本脚本不调用「回归执行器的全量参数」，也不主动补跑任何回归用例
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
    # P3 的钩子不能从外环境漏进来，否则判据会被测试者本机配置改掉。
    for k in ("MYVK_P3_SELFTEST", "MYVK_P2_SELFTEST", "MYVK_P1_SELFTEST",
              "MYVK_CRASH_TEST", "MYVK_DEVICE_LOST_SIMULATE", "MYVK_VMA",
              "MYVK_UNDO_SNAPSHOT"):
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
MODULES = [
    ("engine/render/ColorVolume",        "色彩体积 / HDR10 契约"),
    ("engine/render/Stereo",             "立体几何契约"),
    ("engine/render/SkinningLod",        "蒙皮 LOD 渲染侧裁剪"),
    ("engine/animation/MotionMatching",  "Motion Matching"),
    ("engine/animation/LiveLink",        "Live Link 帧契约"),
    ("engine/animation/AnimGraphCanvas", "动画节点画布"),
    ("assetio/Reimport",                 "FBX 增量重导入规划"),
]


def group_a():
    # ① 七模块必须 .h + .cpp 成对落地，且各自都有纯 CPU selfTest。
    for stem, label in MODULES:
        check("A/① %s 头文件与实现成对" % label,
              exists(stem + ".h") and exists(stem + ".cpp"))
    impls = "".join(read_text(stem + ".cpp") for stem, _ in MODULES)
    check("A/① 七模块各自有可调用的 run*SelfTest 与 TOTAL 锚点",
          all(("run%sSelfTest" % n) in impls for n in
              ("ColorVolume", "Stereo", "SkinningLod", "MotionMatching",
               "LiveLink", "AnimGraphCanvas", "Reimport")) and
          impls.count("-TOTAL pass=") >= 7)

    # ② CMake / main / 聚合自检入口。
    cmake = read_text("CMakeLists.txt")
    check("A/② CTest 登记 engine.p3_selftest 且带 P3-TOTAL 锚点",
          "engine.p3_selftest|MYVK_P3_SELFTEST=1|P3-TOTAL" in cmake)
    main_src = read_text("editor/main.cpp")
    check("A/② main.cpp 有纯 CPU P3 自检入口",
          "MYVK_P3_SELFTEST" in main_src and
          "runEngineP3SelfTest()" in main_src and
          '#include "EngineP3SelfTest.h"' in main_src)
    agg = read_text("editor/EngineP3SelfTest.cpp")
    check("A/② P3 聚合自检覆盖七个模块（modules=7）",
          all(w in agg for w in
              ("runColorVolumeSelfTest", "runStereoSelfTest",
               "runSkinningLodSelfTest", "runMotionMatchingSelfTest",
               "runLiveLinkSelfTest", "runAnimGraphCanvasSelfTest",
               "runReimportSelfTest")) and "P3-TOTAL" in agg)

    # ③ coarseBoneCap 是**真接线**，不是只加了一个纯函数模块。
    rh = read_text("engine/render/Renderer.h")
    rc = read_text("engine/render/Renderer.cpp")
    check("A/③ Renderer 暴露 opt-in 开关且默认关闭",
          "setSkinningBoneCap" in rh and "m_skinBoneCap = 0" in rh and
          "skinningLodStats" in rh)
    check("A/③ updateSkinning 里 cap=0 仍走原全量 memcpy",
          "if (m_skinBoneCap > 0 && m_skinBoneCap < n)" in rc and
          "render::activeJointRange" in rc and
          "sk.jointMatrices.data(), n * sizeof(glm::mat4)" in rc)
    check("A/③ 裁剪只改上传区间，不重写顶点 jointIndex / shader",
          "offset + first" in rc and
          "NOT rewritten" in read_text("editor/AgentCommands.cpp"))

    # ④ 命令表观测面：六条只读命令 + 明确顺延边界。
    cmds = read_text("editor/AgentCommands.cpp")
    ids = ["p3.scope", "render.color.info", "render.stereo.info",
           "render.skinninglod.info", "anim.motion.info",
           "asset.reimport.info"]
    check("A/④ 六条 P3 只读观测命令注册进统一命令表",
          all(('base("%s"' % i) in cmds for i in ids) and
          "registerAgentCoreCommands()" in cmds)
    check("A/④ p3.scope 如实列出明确不做的两块",
          "pluginTemplateMarket" in cmds and "autoUpdate" in cmds and
          "deferred" in cmds)

    # ⑤ 特性闸门 / P0 前缀豁免 / 回归登记。
    gate = read_text("tools/check_feature_surface.py")
    check("A/⑤ P3 自检 env 在特性闸门按「纯测试钩子」分类登记",
          '"MYVK_P3_SELFTEST"' in gate and "P3 清欠" in gate)
    check("A/⑤ P0 前缀冲突检查豁免 P3 验证脚本",
          '"verify_engine_p3.py"' in read_text("tools/verify_engine_p0.py"))
    reg = read_text("tools/run_regression.py")
    rmap = read_text("tools/check_regression_map.py")
    check("A/⑤ verify_engine_p3 登记进回归清单与影响映射表",
          '"verify_engine_p3"' in reg and "verify_engine_p3" in rmap)

    # ⑥ 交付文档与审计状态指针。
    doc = "docs/engine_p3_delivery_2026-11-13.md"
    check("A/⑥ P3 交付文档存在且写明七块落地 / 两块明确不做",
          exists(doc) and "明确不做" in read_text(doc) and
          "插件与模板市场" in read_text(doc) and
          "自动更新" in read_text(doc))
    audit = read_text("docs/engine_maturity_audit_2026-11-12.md")
    check("A/⑥ 审计报告状态指针回写 P3 已交付",
          "P3 已交付" in audit and "engine_p3_delivery" in audit)
    check("A/⑥ 交付文档如实记录未启动全量回归",
          "run_regression" in read_text(doc) and
          "顺延" in read_text(doc))


# ============================================================ B 组
MODULE_TOTALS = ["COLOR", "STEREO", "SKINLOD", "MOTION", "LIVELINK",
                 "CANVAS", "REIMPORT"]


def selftest_run():
    return run_simple([], base_env({"MYVK_P3_SELFTEST": "1"}), 120)


def group_b():
    rc, out = selftest_run()
    check("B/① 真进程 P3 自检正常退出（无崩溃 / 未terminate）",
          rc == 0, "rc=%d" % rc)
    check("B/② P3-TOTAL fail=0 且聚合七个模块",
          re.search(r"^P3-TOTAL fail=0 modules=7\s*$", out, re.M) is not None)
    missing = []
    for name in MODULE_TOTALS:
        m = re.search(r"^%s-TOTAL pass=(\d+) fail=(\d+)" % name, out, re.M)
        if not m or m.group(2) != "0" or int(m.group(1)) == 0:
            missing.append(name)
    check("B/③ 七个模块 TOTAL 全部 fail=0 且确实跑了判据",
          not missing, "missing=%s" % missing)
    total_pass = sum(int(x) for x in re.findall(
        r"^[A-Z]+-TOTAL pass=(\d+) fail=0", out, re.M))
    check("B/④ 判据总量 >= 120（七模块不是空壳）",
          total_pass >= 120, "pass=%d" % total_pass)

    rc2, out2 = selftest_run()
    t1 = sorted(re.findall(r"^[A-Z0-9-]+-TOTAL.*$", out, re.M))
    t2 = sorted(re.findall(r"^[A-Z0-9-]+-TOTAL.*$", out2, re.M))
    check("B/⑤ 连跑两次结果逐位一致",
          rc2 == 0 and t1 == t2 and len(t1) == 8,
          "rc2=%d lines=%d" % (rc2, len(t1)))
    check("B/⑥ 两次输出均无 terminate / system_error / 断言失败",
          not BAD_RE.search(out) and not BAD_RE.search(out2))

    rc3, ver = run_simple(["--version"], base_env(), 30)
    check("B/⑦ --version 与 CMake 单点版本一致",
          rc3 == 0 and "0.2.0" in ver, "rc=%d" % rc3)

    if os.path.exists(os.path.join(BUILD, "CTestTestfile.cmake")):
        try:
            p = subprocess.run(["ctest", "-C", "Debug", "-R",
                                "engine.p3_selftest", "--output-on-failure"],
                               cwd=BUILD, stdout=subprocess.PIPE,
                               stderr=subprocess.STDOUT,
                               universal_newlines=True, errors="replace",
                               timeout=120)
            ctest_rc, ctest_out = p.returncode, p.stdout or ""
        except (OSError, subprocess.TimeoutExpired):
            ctest_rc, ctest_out = -99, ""
    else:
        ctest_rc, ctest_out = -99, ""
    check("B/⑧ CTest engine.p3_selftest 单用例通过",
          ctest_rc == 0 and "100% tests passed" in ctest_out,
          "rc=%d" % ctest_rc)

    grc, gout = run_tool(["tools/check_feature_surface.py"], 180)
    check("B/⑨ 特性闸门 PASS（P3 没有留下裸 env 欠账）",
          grc == 0 and "结果: PASS" in gout,
          "rc=%d tail=%s" % (grc, gout.strip().splitlines()[-1:] or [""]))
    mrc, mout = run_tool(["tools/check_regression_map.py"], 180)
    check("B/⑩ 回归映射表 PASS（P3 新文件都有 owner）",
          mrc == 0 and "结果: PASS" in mout,
          "rc=%d tail=%s" % (mrc, mout.strip().splitlines()[-1:] or [""]))


# ============================================================ C 组
def group_c():
    reqs = [
        {"id": "p3-1", "cmd": "p3.scope", "params": {}},
        {"id": "p3-2", "cmd": "render.color.info", "params": {}},
        {"id": "p3-3", "cmd": "render.stereo.info", "params": {}},
        {"id": "p3-4", "cmd": "render.skinninglod.info", "params": {}},
        {"id": "p3-5", "cmd": "anim.motion.info", "params": {}},
        {"id": "p3-6", "cmd": "asset.reimport.info", "params": {}},
        {"id": "p3-7", "cmd": "command.describe",
         "params": {"id": "p3.scope"}},
        {"id": "p3-8", "cmd": "command.list", "params": {}},
        {"id": "p3-9", "cmd": "agent.quit", "params": {}, "force": True},
    ]
    rc, lines, raw = run_agent(reqs, base_env())
    ready = [x for x in lines if x.get("event") == "ready"]
    by_id = {x.get("correlationId"): x for x in lines
             if x.get("event") == "result"}
    check("C/① 常驻会话 ready 且协议版本稳定",
          len(ready) == 1 and ready[0].get("protocol") == "venn-agent/1" and
          ready[0].get("session") == "persistent")
    check("C/② 命令表数量 >= 270（P2 的 264 + P3 六条观测命令）",
          int(ready[0].get("commands", 0)) >= 270 if ready else False,
          "commands=%s" % (ready[0].get("commands") if ready else "?"))

    scope = by_id.get("p3-1", {})
    sd = scope.get("data", {})
    check("C/③ p3.scope 给出七模块与明确不做的两块",
          scope.get("ok") and sd.get("modules") == 7 and
          "pluginTemplateMarket" in sd.get("deferred", "") and
          "autoUpdate" in sd.get("deferred", "") and
          sd.get("optIn") is True)

    expect = [
        ("p3-2", "render.color.info", "hdr10Swapchain", "deferred"),
        ("p3-3", "render.stereo.info", "openXRRuntime", "deferred"),
        ("p3-4", "render.skinninglod.info", "defaultCap", 0),
        ("p3-5", "anim.motion.info", "liveLinkPacketVersion", 1),
        ("p3-6", "asset.reimport.info", "dryRunDefault", True),
    ]
    for cid, label, key, value in expect:
        item = by_id.get(cid, {})
        check("C/④ %s 返回结构化边界（不谎称功能全通）" % label,
              item.get("ok") and item.get("code") == "OK" and
              item.get("data", {}).get(key) == value and
              "deferred" in item.get("data", {}).get("scope", ""),
              "code=%s" % item.get("code"))

    desc = by_id.get("p3-7", {})
    d = desc.get("data", {})
    check("C/⑤ command.describe 给出只读 schema（AI 可预判副作用）",
          desc.get("ok") and d.get("implemented") is True and
          d.get("permission") == "read" and d.get("undo") == "none" and
          d.get("fromUi") is False,
          "perm=%s" % d.get("permission"))
    listing = by_id.get("p3-8", {})
    listing_txt = json.dumps(listing, ensure_ascii=False)
    check("C/⑥ command.list 能枚举到 P3 新命令",
          listing.get("ok") and
          all(i in listing_txt for i in
              ("p3.scope", "render.color.info", "asset.reimport.info")))
    check("C/⑦ correlationId 逐条对齐（同一会话不重启）",
          all(i in by_id for i in ("p3-1", "p3-2", "p3-3", "p3-4",
                                   "p3-5", "p3-6", "p3-7", "p3-8")) and
          len(lines) >= 10, "rc=%d lines=%d" % (rc, len(lines)))
    codes = [x.get("code") for x in lines if x.get("event") == "result"]
    check("C/⑧ 无意外失败码（只有 OK / 明确的权限拒绝）",
          all(c in ("OK", "FORBIDDEN", "PRECONDITION", "INVALID_STATE")
              for c in codes),
          "bad=%s" % [c for c in codes if c not in
                      ("OK", "FORBIDDEN", "PRECONDITION", "INVALID_STATE")])


# ============================================================ D 组
def group_d():
    self_src = read_text("tools/verify_engine_p3.py")
    launcher_lines = "".join(
        l for l in self_src.splitlines()
        if ("subprocess." in l or "os.system" in l) and "D/①" not in l)
    check("D/① 脚本自身不启动全量回归（项目约定）",
          "不主动补跑任何回归用例" in self_src and
          "run_regression" not in launcher_lines and
          "--all" not in launcher_lines)
    irc, iout = run_tool(["tools/verify_i18n_coverage.py"], 180)
    check("D/② i18n 覆盖面无回归",
          irc == 0 and "FAIL" not in iout[-400:],
          "rc=%d" % irc)
    doc = read_text("docs/engine_p3_delivery_2026-11-13.md")
    check("D/③ 交付文档写明顺延项与两块明确不做",
          "顺延" in doc and "明确不做" in doc and
          "插件与模板市场" in doc and "自动更新" in doc)
    check("D/④ 交付文档写明未启动全量回归与 P2 基线保持",
          "run_regression" in doc and "P2" in doc and "P0" in doc)
    check("D/⑤ 现有渲染路径默认零分支（cap=0 常量写死在 Renderer.h）",
          "int m_skinBoneCap = 0;" in
          read_text("engine/render/Renderer.h"))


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
    print("结果: %s" % ("PASS" if failed == 0 else "FAIL"))
    return 0 if failed == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
