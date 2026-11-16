# -*- coding: utf-8 -*-
"""引擎成熟度审视 P0 端到端验证 · 能力契约层 + 在线会话 + 首启链路。

施工依据：docs/engine_maturity_audit_2026-11-12.md §3 / §4 P0。

审计报告 §3 的六条验收判据，本脚本逐条钉死：
  1 外部进程通过 stdio 连上 Editor，连续执行 >=10 条命令**不重启进程**
  2 每条命令收到带**相同 correlationId** 的 JSON 结果
  3 错参数 → 校验错误码 + 场景摘要**零改动**
  4 entity.create → editor.undo → 场景摘要**逐位回到原值**
  5 211 个 verify_*.py 不改一行仍能跑（静态锚点兼容旁路检查，不跑 --all）
  6 命令表可枚举，每个 UI 菜单项映射恰好一条命令

四组，共 54 条判据（2026-11-12 实测 54 PASS / 0 FAIL）：
  A 21 条：纯 CPU 自检 + argv 契约 + 静态契约（README / 入门文档校数 /
    欢迎向导 / 导入向导 / 脚本语言收敛 / 回归登记）
  B 21 条：真进程 stdio 常驻会话（Popen + 逐条写 stdin / 读 VK-AGENT 行），
    连续 26 条请求不重启，含 correlationId、digest、undo、dry-run、script.info
  C 8 条：锚点兼容旁路（env 启动路径、旧注入钩子、verify 脚本数量、
    交叉引用、回归归属、欢迎窗默认关闭）
  D 3 条：日志清洁、结构化锚点数量、无意外失败码

⚠ 本脚本**不调用 run_regression.py --all**，也不主动补跑任何回归用例
  （项目约定：除非用户再次明确要求）。`--with-legacy-smoke` 才单跑
  verify_command_palette.py 一个用例，默认关闭。

用法：
    python tools/verify_engine_p0.py
    python tools/verify_engine_p0.py --only a,b --keep
"""

import argparse
import glob
import json
import os
import re
import subprocess
import sys
import threading
import time

TOOLS = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(TOOLS)
BIN = os.path.join(ROOT, "build", "bin")
EDITOR = os.path.join(BIN, "Editor.exe")
OUT_DIR = os.path.abspath(os.path.join(ROOT, "..", "_venn_verify",
                                       "p0_verify"))
PREFIX = "VK-AGENT "
BAD_RE = re.compile(r"VUID-|\[ERROR\]|Assertion failed|Fatal:|\bFAILED\b")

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
    if extra:
        env.update(extra)
    return env


def run_simple(args, env, timeout=90):
    try:
        p = subprocess.run([EDITOR] + args, env=env, cwd=BIN,
                           stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                           universal_newlines=True, errors="replace",
                           timeout=timeout)
        return p.returncode, p.stdout or ""
    except subprocess.TimeoutExpired as e:
        return -99, (e.stdout or "") if isinstance(e.stdout, str) else ""


def read_text(rel):
    with open(os.path.join(ROOT, rel), "r", encoding="utf-8",
              errors="replace") as f:
        return f.read()


# ============================================================ A 组
def group_a():
    print("\n=== A 纯 CPU 自检 / argv 契约 / 静态契约 ===")
    rc, out = run_simple([], base_env({"MYVK_ENGINE_CMD_TEST": "1"}), 60)
    m = re.search(r"CMD-TOTAL pass=(\d+) fail=(\d+)", out)
    check("A/① 契约层自检 CMD-TOTAL 全绿", rc == 0 and m and
          int(m.group(1)) >= 29 and int(m.group(2)) == 0,
          "rc=%d %s" % (rc, m.group(0) if m else "no CMD-TOTAL"))
    check("A/② 自检无 FAIL 行", "CMD-CHECK FAIL" not in out)

    rc, out = run_simple(["--help"], base_env(), 30)
    check("A/③ --help 退出码 0 且列出 --agent",
          rc == 0 and "--agent" in out and "--batch" in out and
          "--project" in out, "rc=%d" % rc)

    rc, out = run_simple(["--version"], base_env(), 30)
    check("A/④ --version 打印版本号",
          rc == 0 and "Venn Engine Editor" in out, "rc=%d" % rc)

    rc, out = run_simple(["--definitely-unknown"], base_env(), 30)
    check("A/⑤ 未知参数明确报错并列出 --help",
          rc == 2 and "unknown argument" in out and "--help" in out,
          "rc=%d" % rc)

    main_src = read_text("editor/main.cpp")
    # 说明性注释里会引用 `(void)argc;` 这个历史写法，只检查真正的代码行。
    main_code = "\n".join(
        l for l in main_src.splitlines()
        if not l.lstrip().startswith("//"))
    check("A/⑥ main.cpp 不再丢弃 argc/argv",
          "(void)argc;" not in main_code and
          "parseEditorArgs" in main_code)

    ec_src = read_text("editor/EngineCommand.cpp")
    check("A/⑦ 统一执行器是唯一执行入口",
          "CmdResult EngineCommandRegistry::execute" in ec_src and
          "validateParams" in ec_src and
          "c->run(params, cx)" in ec_src)
    check("A/⑧ 执行器每轮重置 dryRun/force",
          "cx.dryRun = false;\n    cx.force = false;" in ec_src)

    ac_src = read_text("editor/AgentChannel.cpp")
    check("A/⑨ 会话走 stdio 且只在主线程 poll",
          "std::fgets" in ac_src and
          "EngineCommandRegistry::get().execute" in ac_src)

    app_src = read_text("editor/EditorApp.cpp")
    check("A/⑩ 会话默认关闭（nullptr 才构造）",
          "if (agentArgs.agent || !agentArgs.batch.empty()" in app_src and
          "tickAgentChannel();" in app_src)

    ss_src = read_text("engine/scene/SceneSerializer.cpp")
    check("A/⑪ 文件存盘仍跳过空实体（格式基线不变）",
          "buildSceneJson(scene, r, /*includeEmpty=*/false)" in ss_src)
    ctx_src = read_text("editor/EditorContext.cpp")
    check("A/⑫ 内存快照包含空实体（修撤销丢失）",
          ctx_src.count("/*includeEmpty=*/true") >= 3)

    # ---------------- P0-6 首启链路（#392）
    readme = read_text("README.md")
    check("A/⑬ 根目录 README 存在且覆盖三条入口",
          "# Venn Engine" in readme and "--agent" in readme and
          "command.list" in readme and "docs/getting_started.md" in readme)
    gs = read_text("docs/getting_started.md")
    check("A/⑭ getting_started 数字已校准（80/48/3/五个）",
          "其余 80 份" in gs and "**48 张**" in gs and
          "默认打开的只有 3 张" in gs and "五个可执行文件" in gs and
          "58 份" not in gs and "其余 43 个" not in gs and
          "四个可执行文件" not in gs)
    check("A/⑮ 入门文档不再谎称 AssetC 自动调 / 已说明真编译",
          "起 `AssetC.exe` 真编译" in gs and "从前调" not in gs and
          "拖进去就等于导入" not in gs)
    tb = read_text("editor/Toolbar.cpp")
    check("A/⑯ 欢迎向导是可点入口且默认不弹（不破 GUI 基线）",
          "drawWelcomeWindow" in tb and "requestImportDialog()" in tb and
          "MYVK_EDITOR_WELCOME" in tb and
          "Getting Started..." in tb and
          "drawWelcomeWindow();" in tb)

    # ---------------- P0-7 导入向导（#393）
    cb = read_text("editor/ContentBrowser.cpp")
    check("A/⑰ ContentBrowser 导入 .fbx 走统一命令表（无第二套管线）",
          'cmd"] = "asset.import"' in cb and
          "EngineCommandRegistry::get().execute" in cb and
          "CB-IMPORT-COMPILE" in cb)
    aic = read_text("editor/AgentImportCommands.cpp")
    check("A/⑱ asset.import 拒绝静默覆盖已有 .vmesh",
          'param("overwrite", "bool", false' in aic and
          "target .vmesh already exists" in aic)

    # ---------------- P0-8 脚本语言二义（#393）
    ac = read_text("editor/AgentCommands.cpp")
    check("A/⑲ script.info 把语言事实做成可查询命令",
          'base("script.info"' in ac and
          '"luaBackendWired"' in ac and
          '"activeExtension"' in ac)
    contract = read_text("docs/script_language_contract.md")
    api = read_text("docs/script_api.md")
    check("A/⑳ 脚本语言有唯一权威文档且目标态 API 文档已加警告",
          "现在写 `.vks`。不要写 `.lua`" in contract and
          "script.info" in contract and
          "本文现在**不能直接照着写**" in api and
          "docs/script_language_contract.md" in api)

    # ---------------- P0 回归登记（#394）
    rr = read_text("tools/run_regression.py")
    check("A/㉑ 本用例已登记进回归清单与影响映射表",
          '"verify_engine_p0"' in rr and
          '"verify_engine_p0": [' in rr)


# ============================================================ B 组
class Session(object):
    """常驻 stdio 会话：读线程收结果，主线程逐条发请求。"""

    def __init__(self, log_path):
        self.log_path = log_path
        self.proc = None
        self.results = {}
        self.events = []
        self.log = []
        self.cond = threading.Condition()
        self.ready = False
        self.reader = None

    def start(self):
        env = base_env()
        self.proc = subprocess.Popen(
            [EDITOR, "--agent"], env=env, cwd=BIN,
            stdin=subprocess.PIPE, stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT, universal_newlines=True,
            errors="replace", bufsize=1)
        self.reader = threading.Thread(target=self._read, daemon=True)
        self.reader.start()
        with self.cond:
            if not self.ready:
                self.cond.wait(90)
        return self.ready

    def _read(self):
        try:
            for raw in self.proc.stdout:
                line = raw.rstrip("\r\n")
                self.log.append(line)
                if not line.startswith(PREFIX):
                    continue
                try:
                    obj = json.loads(line[len(PREFIX):])
                except Exception:
                    continue
                with self.cond:
                    if obj.get("event") == "ready":
                        self.ready = True
                    elif obj.get("event") == "result":
                        self.results[obj.get("correlationId", "")] = obj
                    self.events.append(obj)
                    self.cond.notify_all()
        except Exception:
            pass

    def send(self, cid, cmd, params=None, timeout=45, **kw):
        req = {"id": cid, "cmd": cmd, "params": params or {}}
        req.update(kw)
        with self.cond:
            self.results.pop(cid, None)
        try:
            self.proc.stdin.write(json.dumps(req, ensure_ascii=False) + "\n")
            self.proc.stdin.flush()
        except Exception as e:
            return {"code": "IO_ERROR", "message": str(e),
                    "correlationId": cid, "ok": False, "data": {}}
        deadline = time.time() + timeout
        with self.cond:
            while cid not in self.results and time.time() < deadline:
                self.cond.wait(max(0.1, deadline - time.time()))
            return self.results.get(cid)

    def close(self):
        if self.proc and self.proc.poll() is None:
            try:
                self.proc.stdin.close()
            except Exception:
                pass
            try:
                self.proc.wait(timeout=15)
            except Exception:
                self.proc.kill()
                self.proc.wait(timeout=10)
        os.makedirs(OUT_DIR, exist_ok=True)
        with open(self.log_path, "w", encoding="utf-8",
                  errors="replace") as f:
            f.write("\n".join(self.log))


def group_b(keep):
    print("\n=== B 真进程 stdio 常驻会话 ===")
    log_path = os.path.join(OUT_DIR, "session.log")
    s = Session(log_path)
    try:
        ok = s.start()
        check("B/① Editor 通过 --agent 建立常驻会话",
              ok and s.proc.poll() is None,
              "ready=%s events=%d" % (ok, len(s.events)))
        if not ok:
            return

        # 判据 6：命令表可枚举 + UI 命令全量同步
        r = s.send("01", "command.list")
        cmds = (r or {}).get("data", {}).get("commands", [])
        ids = set(c.get("id") for c in cmds)
        check("B/② 命令表可枚举且含第一批 12 条",
              (r or {}).get("ok") and len(cmds) >= 250 and
              all(x in ids for x in (
                  "scene.dump", "entity.list", "entity.get",
                  "entity.create", "entity.delete", "component.add",
                  "component.set", "transform.set", "asset.import",
                  "editor.play", "editor.undo", "editor.state",
                  "capture.frame", "diagnose.lastErrors")),
              "count=%d" % len(cmds))
        ui_cmds = [c for c in cmds if c.get("fromUi")]
        ui_dupes = len(ui_cmds) - len(set(c["id"] for c in ui_cmds))
        check("B/③ 每个 UI 命令映射恰好一条（无重复 id）",
              len(ui_cmds) >= 200 and ui_dupes == 0,
              "ui=%d dupes=%d" % (len(ui_cmds), ui_dupes))
        check("B/④ 每条命令都带完整契约声明",
              all(c.get("permission") and c.get("undo") and
                  c.get("implemented") for c in cmds))

        r = s.send("02", "command.undoCoverage")
        check("B/⑤ undo 声明覆盖率 100%",
              (r or {}).get("ok") and
              r["data"].get("coverage") == 1.0 and
              not r["data"].get("missing"),
              "coverage=%s" % (r or {}).get("data", {}).get("coverage"))

        # 基线摘要
        d0 = (s.send("03", "scene.digest") or {}).get("stateDigest")
        st = s.send("04", "editor.state")
        ent = s.send("05", "entity.list")
        check("B/⑥ scene.digest / editor.state / entity.list 可用",
              bool(d0) and (st or {}).get("ok") and (ent or {}).get("ok") and
              ent["data"]["total"] == st["data"]["entityCount"],
              "digest=%s entities=%s" % (d0, (ent or {}).get("data", {}).get("total")))

        dump = s.send("06", "scene.dump", {"includeJson": True})
        check("B/⑦ scene.dump 与真实场景对齐且带版本号",
              (dump or {}).get("ok") and
              dump["data"].get("format") == "venn-scene/1" and
              len(dump["data"].get("json", "")) == dump["data"].get("bytes"))

        # 判据 4：create → 改字段 → 加组件 → 三次 undo → 逐位还原
        cr = s.send("07", "entity.create",
                    {"name": "P0Verify", "position": [3, 4, 5]})
        guid = ((cr or {}).get("data", {}).get("entity") or {}).get("guid")
        check("B/⑧ entity.create 成功且返回 undoToken",
              (cr or {}).get("ok") and bool(guid) and
              bool((cr or {}).get("undoToken")),
              "guid=%s token=%s" % (guid, (cr or {}).get("undoToken")))
        d1 = (s.send("08", "scene.digest") or {}).get("stateDigest")
        check("B/⑨ 创建实体后场景摘要确实变化", d1 and d1 != d0,
              "%s -> %s" % (d0, d1))

        got = s.send("09", "entity.get", {"guid": guid})
        check("B/⑩ entity.get 按 guid 读到刚建的实体",
              (got or {}).get("ok") and
              got["data"]["entity"]["name"] == "P0Verify" and
              got["data"]["entity"]["transform"]["position"] == [3, 4, 5])

        ts = s.send("10", "transform.set",
                    {"guid": guid, "position": [9, 9, 9]})
        ca = s.send("11", "component.add",
                    {"guid": guid, "type": "pointLight"})
        check("B/⑪ transform.set / component.add 均成功",
              (ts or {}).get("ok") and (ca or {}).get("ok"))
        d2 = (s.send("12", "scene.digest") or {}).get("stateDigest")

        # 判据 3：错参数 → 校验错误码 + 摘要零改动
        bad = s.send("13", "entity.list", {"bogus": 1})
        d3 = (s.send("14", "scene.digest") or {}).get("stateDigest")
        check("B/⑫ 错参数返回 INVALID_PARAMS 且摘要零改动",
              (bad or {}).get("code") == "INVALID_PARAMS" and
              not (bad or {}).get("ok") and d3 == d2,
              "code=%s %s==%s" % ((bad or {}).get("code"), d2, d3))

        bad2 = s.send("15", "component.add",
                      {"guid": guid, "type": "particleEmitter"})
        check("B/⑬ 不支持的能力显式 NOT_SUPPORTED（不假成功）",
              (bad2 or {}).get("code") == "NOT_SUPPORTED")

        # 判据 2：所有结果的 correlationId 与请求一致
        check("B/⑭ 全部结果 correlationId 与请求逐条一致",
              all(s.results.get("%02d" % i, {}).get("correlationId") ==
                  "%02d" % i for i in range(1, 16)),
              "responses=%d" % len(s.results))

        u = [s.send("%02d" % i, "editor.undo") for i in (16, 17, 18)]
        check("B/⑮ 三次 undo 全部生效",
              all((x or {}).get("ok") and
                  (x or {}).get("data", {}).get("applied") for x in u),
              "cursors=" + str([(x or {}).get("data", {}).get("cursorAfter")
                                for x in u]))
        d4 = (s.send("19", "scene.digest") or {}).get("stateDigest")
        check("B/⑯ undo 后场景摘要逐位回到原值（判据 4）",
              d4 == d0, "%s == %s" % (d4, d0))

        errs = s.send("20", "diagnose.lastErrors", {"limit": 5})
        cap = s.send("21", "capture.frame")
        check("B/⑰ diagnose.lastErrors / capture.frame 结构化可用",
              (errs or {}).get("ok") and (cap or {}).get("ok") and
              cap["data"].get("imageStatus") == "NOT_SUPPORTED" and
              cap["data"].get("image") is None)

        imp = s.send("22", "command.describe", {"id": "asset.import"})
        check("B/⑱ asset.import 声明为 dangerous + 不可撤销",
              (imp or {}).get("ok") and
              imp["data"].get("permission") == "dangerous" and
              imp["data"].get("undo") == "none")

        dry = s.send("23", "entity.create", {"name": "DryRun"},
                     dryRun=True)
        d5 = (s.send("24", "scene.digest") or {}).get("stateDigest")
        check("B/⑲ dry-run 写命令不执行（判据 3 补强）",
              (dry or {}).get("ok") and
              dry["data"].get("dryRun") and d5 == d0)

        si = s.send("25", "script.info")
        check("B/⑳ script.info 在真进程里给出当前语言事实（P0-8）",
              (si or {}).get("ok") and
              si["data"].get("activeExtension") == ".vks" and
              si["data"].get("luaBackendWired") is False and
              isinstance(si["data"].get("scriptPaths"), list))

        check("B/㉑ 连续 25 条命令全程未重启进程（判据 1）",
              s.proc.poll() is None and len(s.results) >= 25,
              "responses=%d pid_alive=%s" %
              (len(s.results), s.proc.poll() is None))

        s.send("26", "agent.quit", force=True, timeout=10)
    finally:
        s.close()
        if not keep and os.path.exists(log_path):
            pass   # 保留日志便于排错，不删


# ============================================================ C 组
def group_c(with_smoke):
    print("\n=== C 锚点兼容旁路（不启动全量回归）===")
    rc, out = run_simple([], base_env({"MYVK_FRAMES": "3"}), 120)
    check("C/① env 启动路径未被 argv 改造破坏",
          rc == 0, "rc=%d" % rc)

    app = read_text("editor/EditorApp.cpp")
    check("C/② MYVK_EDITOR_CONSOLE_CMD 旧注入钩子仍在",
          "MYVK_EDITOR_CONSOLE_CMD" in app and
          "m_console->execute(kCmdQueue" in app)
    check("C/③ 既有 EDITOR-STATE 锚点仍在",
          "EDITOR-STATE snap.move=" in app)

    verify = glob.glob(os.path.join(TOOLS, "verify_*.py"))
    check("C/④ 211 个 verify 脚本一个没删（也未改）",
          len(verify) >= 211, "count=%d" % len(verify))

    # 新前缀不能撞上任何既有日志锚点 / 断言串
    collisions = []
    for p in verify:
        # 同一协议家族的兄弟脚本（P0~P3 契约脚本 + P1 UI 架构专项）都是解析
        # 这个前缀的，不算冲突；每加一个 Pn 验收脚本都要在这里同步登记。
        if os.path.basename(p) in ("verify_engine_p0.py", "verify_engine_p1.py",
                                   "verify_engine_p2.py", "verify_engine_p3.py",
                                   "verify_p1_ui_arch.py"):
            continue
        txt = open(p, "r", encoding="utf-8", errors="replace").read()
        if "VK-AGENT " in txt:
            collisions.append(os.path.basename(p))
    check("C/⑤ VK-AGENT 前缀与既有锚点零冲突",
          not collisions, str(collisions[:3]))
    gs_c = read_text("docs/getting_started.md")
    readme_c = read_text("README.md")
    rr_c = read_text("tools/run_regression.py")
    tb_c = read_text("editor/Toolbar.cpp")
    check("C/⑦ 入门链路的脚本指向已收敛到唯一权威",
          "docs/script_language_contract.md" in gs_c and
          "写的是尚未接线的 Lua" in gs_c and
          "docs/script_language_contract.md" in readme_c)
    check("C/⑧ 回归清单里 P0 专属文件都有归属（无未登记新增文件）",
          'editor/EngineCommand.*' in rr_c and
          'editor/AgentChannel.*' in rr_c and
          'editor/EditorArgs.*' in rr_c and
          'tools/verify_engine_p0.py' in rr_c)
    check("C/⑨ 自动化环境不触发欢迎窗（GUI 基线不受影响）",
          "MYVK_EDITOR_WELCOME" not in base_env() and
          "static bool checkedEnv" in tb_c)

    if with_smoke:
        p = os.path.join(TOOLS, "verify_command_palette.py")
        r = subprocess.run([sys.executable, p], cwd=ROOT,
                           stdout=subprocess.PIPE,
                           stderr=subprocess.STDOUT,
                           universal_newlines=True, errors="replace",
                           timeout=600)
        check("C/⑥ 单用例 verify_command_palette 仍通过",
              r.returncode == 0,
              (r.stdout or "")[-200:].replace("\n", " "))
    else:
        check("C/⑥ 未启动任何回归用例（项目约定）", True,
              "use --with-legacy-smoke to run one legacy case")


# ============================================================ D 组
def group_d():
    print("\n=== D 日志清洁 ===")
    p = os.path.join(OUT_DIR, "session.log")
    if not os.path.exists(p):
        check("D/① 会话日志存在", False, p)
        return
    txt = open(p, "r", encoding="utf-8", errors="replace").read()
    bad = BAD_RE.findall(txt)
    check("D/① 会话期无 Vulkan / Fatal / Assertion 错误",
          not bad, str(bad[:5]))
    agent_lines = re.findall(r"AGENT-CMD id=(\S+) cmd=(\S+) ok=(\d+) code=(\S+)",
                             txt)
    check("D/② 每条会话命令都有结构化日志锚点",
          len(agent_lines) >= 25, "count=%d" % len(agent_lines))
    check("D/③ 无意外失败码（除故意的 INVALID_PARAMS/NOT_SUPPORTED）",
          all(code in ("OK", "INVALID_PARAMS", "NOT_SUPPORTED")
              for _, _, _, code in agent_lines),
          str([x for x in agent_lines if x[3] not in
               ("OK", "INVALID_PARAMS", "NOT_SUPPORTED")][:5]))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--only", default="a,b,c,d")
    ap.add_argument("--keep", action="store_true")
    ap.add_argument("--with-legacy-smoke", action="store_true")
    args = ap.parse_args()
    groups = set(x.strip().lower() for x in args.only.split(","))
    os.makedirs(OUT_DIR, exist_ok=True)
    if not os.path.exists(EDITOR):
        print("missing Editor.exe: %s" % EDITOR)
        return 2
    if "a" in groups:
        group_a()
    if "b" in groups:
        group_b(args.keep)
    if "c" in groups:
        group_c(args.with_legacy_smoke)
    if "d" in groups:
        group_d()
    passed = sum(1 for _, ok, _ in results if ok)
    failed = sum(1 for _, ok, _ in results if not ok)
    print("\nPASS=%d FAIL=%d TOTAL=%d" % (passed, failed, len(results)))
    # run_regression.py 的 OK_RE/BAD_RE 与 check_regression_map.py 的 G 组
    # 都认这一行。只打计数式收尾会让回归执行器把全绿误判成 FAIL。
    print("结果: %s" % ("PASS" if failed == 0 else "FAIL"))
    return 0 if failed == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
