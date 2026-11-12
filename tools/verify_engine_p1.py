# -*- coding: utf-8 -*-
"""引擎成熟度审视 P1 端到端验证 · 鲁棒性与工程健康。

施工依据：docs/engine_maturity_audit_2026-11-12.md §4 P1（九项）
+ docs/engine_p0_delivery_2026-11-12.md §8 顺延项处置。

覆盖的九项（每项都有可判定证据，不靠"代码里写了"自证）：
  1 崩溃 minidump / 顶层异常兜底 / 运行时 assert   → A 组 + B 组
  2 VK_ERROR_DEVICE_LOST 状态机                    → A 组 + B 组（真进程注入）
  3 资源异步加载（磁盘 IO 不占主线程）             → A 组
  4 VMA 显存子分配（默认关，MYVK_VMA=1 启用）      → A 组
  5 VkPipelineCache 磁盘持久化                     → A 组
  6 资产引用计数 / 显存预算 / GC                   → A 组 + B 组（asset.stats/gc）
  7 CI + CTest + sanitizer                         → A 组
  8 日志轮转 / 级别过滤 / 崩溃 flush               → A 组 + B 组（真进程）
  9 版本号单点                                     → A 组（--version + CMake 对照）

顺延三项的处置也钉进来：
  · 交互式首启向导（任务式清单 + 落盘）            → C 组
  · Lua 后端不接线但**运行时可判定告警**           → C 组
  · 特性闸门 check_feature_surface.py 清零         → C 组

四组（2026-11-12 实测口径见文末"结果"行）：
  A 纯 CPU 自检 / 版本单点 / 构建契约（CTest / CI / sanitizer / 日志）
  B 真进程钩子：日志文件 + 级别过滤 + DEVICE_LOST 注入 + crash report
    + stdio 会话（health 命令 / 增量 Undo delta 与 snapshot 双模式）
  C 静态契约：九项的文件级证据 + 顺延三项 + 闸门 + 回归登记
  D 日志清洁

⚠ 本脚本不调用 run_regression.py --all，也不主动补跑任何回归用例
  （项目约定：除非用户再次明确要求）。
"""

import argparse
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
                                       "p1_verify"))
PREFIX = "VK-AGENT "
BAD_RE = re.compile(r"VUID-|Assertion failed|Fatal:")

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
    # P1 新增钩子不能从外环境漏进来（避免测试者本机配置改变判据）。
    for k in ("MYVK_DEVICE_LOST_SIMULATE", "MYVK_UNDO_SNAPSHOT",
              "MYVK_VMA", "MYVK_PIPELINE_CACHE", "MYVK_LOG_FILE",
              "MYVK_LOG_LEVEL", "MYVK_CRASH_DIR"):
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


def read_text(rel):
    with open(os.path.join(ROOT, rel), "r", encoding="utf-8",
              errors="replace") as f:
        return f.read()


# ============================================================ A 组
def group_a():
    print("\n=== A 纯 CPU 自检 / 版本单点 / 构建契约 ===")
    # ---- ① P1 七模块自检（九项中的 1/2/3/4/5/6 的纯 CPU 半）----
    rc, out = run_simple([], base_env({"MYVK_P1_SELFTEST": "1"}), 120)
    m = re.search(r"P1-TOTAL fail=(\d+) modules=(\d+)", out)
    check("A/① P1 自检全绿（7 模块）", rc == 0 and m and
          m.group(1) == "0" and m.group(2) == "7",
          "rc=%d %s" % (rc, m.group(0) if m else "no P1-TOTAL"))
    totals = dict(re.findall(r"(CRASH|PCACHE|DLOSS|BUDGET|VMA|ASYNC|DELTA)"
                             r"-TOTAL pass=(\d+) fail=0", out))
    check("A/② 七个模块各有独立 TOTAL 锚点且零失败",
          set(totals) == {"CRASH", "PCACHE", "DLOSS", "BUDGET", "VMA",
                          "ASYNC", "DELTA"},
          " ".join("%s=%s" % kv for kv in sorted(totals.items())))

    # ---- ② 版本号单点（九项之 9）----
    rc, out = run_simple(["--version"], base_env(), 30)
    vm = re.search(r"Venn Engine Editor (\d+)\.(\d+)\.(\d+)", out)
    cmake = read_text("CMakeLists.txt")
    proj = re.search(r"project\s*\(\s*Venn\s+VERSION\s+(\d+)\.(\d+)\.(\d+)",
                     cmake)
    ver_h = read_text("engine/core/Version.h")
    check("A/③ --version 与 CMake project VERSION 一致（单点无漂移）",
          rc == 0 and vm and proj and
          vm.groups() == proj.groups() and
          "VENN_VERSION_STRING" in ver_h and
          '"0.0.0' not in out,
          "bin=%s cmake=%s" % (vm.groups() if vm else "?",
                               proj.groups() if proj else "?"))

    # ---- ③ CI / CTest / sanitizer（九项之 7）----
    check("A/④ CMake 注册 CTest 且覆盖四个纯 CPU 测试",
          "include(CTest)" in cmake and
          all(t in cmake for t in ("engine.version", "engine.command_contract",
                                   "engine.crash_handler",
                                   "engine.p1_selftest")))
    check("A/⑤ sanitizer 构建开关存在（默认关）",
          "VENN_ENABLE_SANITIZERS" in cmake and
          'option(VENN_ENABLE_SANITIZERS "Build with address/UB sanitizers '
          '(CI only)" OFF)' in cmake)
    ci = read_text(".github/workflows/ci.yml")
    check("A/⑥ CI 骨架存在且跑 configure/build/ctest",
          "windows-2022" in ci and "ctest" in ci and
          "VennEditor" in ci and "cmake" in ci)

    # ---- ④ 日志健壮性（九项之 8，静态半）----
    logger = read_text("engine/core/Logger.h")
    check("A/⑦ 日志四件套：锁 / 级别 / 轮转 / flush",
          "recursive_mutex" in logger and
          "setLogMinLevel" in logger and
          "configureLogFile" in logger and
          "flushLogSinks" in logger and
          "maxFiles" in logger)
    check("A/⑧ VENN_ASSERT 失败可观测且不 abort",
          "#define VENN_ASSERT" in logger and
          "reportAssertionFailure" in logger)

    # ---- ⑤ 崩溃兜底（九项之 1，静态半）----
    crash = read_text("engine/core/CrashHandler.cpp")
    check("A/⑨ 崩溃兜底：SEH + terminate + minidump（动态加载）",
          "SetUnhandledExceptionFilter" in crash and
          "std::set_terminate" in crash and
          "MiniDumpWriteDump" in crash and
          "dbghelp" in crash)
    for rel, tag in (("runtime/main.cpp", "runtime"), ("launcher/main.cpp", "launcher"),
                     ("editor/main.cpp", "editor")):
        src = read_text(rel)
        ok = "installCrashHandler" in src and "flushLogSinks" in src
        check("A/⑩ %s 入口安装崩溃兜底并退出时 flush" % tag, ok)

    # ---- ⑥ DEVICE_LOST / PipelineCache / VMA / 预算 / 异步（静态半）----
    dl = read_text("engine/rhi/DeviceLoss.cpp")
    check("A/⑪ DEVICE_LOST 状态机：检测 / 隔离 / 有序停机 / restart 标记",
          "shouldSkipFrame" in dl and "tryRecover" in dl and
          "restart.request" in dl and "ordered-shutdown" in dl)
    pc = read_text("engine/rhi/PipelineCache.cpp")
    check("A/⑫ PipelineCache 持久化：magic / UUID 身份 / checksum / 原子写",
          "kPipelineCacheMagic" in pc and "pipelineCacheUUID" in pc and
          "rename" in pc and "shutdown" in pc)
    check("A/⑬ 图管线与计算管线都从缓存建",
          "pipelineCacheFor(m_device)" in read_text("engine/rhi/Pipeline.cpp")
          and "pipelineCacheFor(m_device)" in
          read_text("engine/rhi/ComputePipeline.cpp"))
    vma = read_text("engine/rhi/MemoryAllocator.cpp")
    check("A/⑭ VMA 唯一实现 TU 且默认关闭（MYVK_VMA=1 启用）",
          "VMA_IMPLEMENTATION" in vma and
          'getenv("MYVK_VMA")' in vma)
    am = read_text("engine/assets/AssetManager.h")
    check("A/⑮ 资产预算：refs / pinned / collectGarbage(dryRun)",
          "releaseAsset" in am and "pinned" in am and
          "collectGarbage(bool dryRun" in am and
          "m_budget" in am)
    async_src = read_text("engine/assets/AsyncLoader.cpp")
    check("A/⑯ 异步加载：worker 只做磁盘 IO（零 Vulkan 调用）",
          "poll" in async_src and "take" in async_src and
          not re.search(r"\bvk[A-Z]", async_src))
    level = read_text("engine/scene/LevelStreamer.cpp")
    check("A/⑰ 关卡流送走预读命中路径（IO 不卡主线程）",
          "asyncTextLoader" in level and "loadSceneAdditiveText" in level and
          "LEVELS-PREFETCH-USE" in level)

    # ---- ⑦ 增量 Undo（静态半）----
    sd = read_text("engine/scene/SceneDelta.cpp")
    ctx = read_text("editor/EditorContext.h")
    check("A/⑱ SceneDelta 逐位校验 + digest，EditorContext 默认走 delta",
          "sceneTextDigest" in sd and "computeSceneDelta" in sd and
          "computeSceneDelta(before, after" in ctx and
          "MYVK_UNDO_SNAPSHOT" in ctx and
          "SceneDeltaCommand" in read_text("editor/Command.h"))


# ============================================================ B 组
class Session(object):
    """复用 P0 的常驻 stdio 会话模式（读线程收 VK-AGENT 行）。"""

    def __init__(self, log_path, extra_env=None):
        self.log_path = log_path
        self.extra_env = extra_env
        self.proc = None
        self.results = {}
        self.events = []
        self.log = []
        self.cond = threading.Condition()
        self.ready = False
        self.reader = None

    def start(self):
        env = base_env(self.extra_env)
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


def group_b():
    print("\n=== B 真进程钩子（日志 / 设备丢失 / 会话 / 增量 Undo）===")
    os.makedirs(OUT_DIR, exist_ok=True)

    # ---- ① 日志文件 + 级别过滤（九项之 8，真进程半）----
    log_file = os.path.join(OUT_DIR, "frame.log")
    if os.path.exists(log_file):
        os.remove(log_file)
    rc, out = run_simple([], base_env({
        "MYVK_FRAMES": "3",
        "MYVK_LOG_FILE": log_file, "MYVK_LOG_LEVEL": "Info"}), 120)
    check("B/① MYVK_LOG_FILE 落盘且 LOG-FILE 锚点可判定",
          rc == 0 and "LOG-FILE path=" in out and
          os.path.exists(log_file) and os.path.getsize(log_file) > 0,
          "rc=%d size=%d" % (rc,
                             os.path.getsize(log_file)
                             if os.path.exists(log_file) else -1))
    # ⚠ configureLogFile 是**追加**模式（崩溃重启续写同一份日志），
    #   判据必须先清掉上一轮留下的旧内容，否则看到的是历史。
    if os.path.exists(log_file + ".err"):
        os.remove(log_file + ".err")
    rc, out = run_simple([], base_env({
        "MYVK_FRAMES": "3",
        "MYVK_LOG_FILE": log_file + ".err", "MYVK_LOG_LEVEL": "ERROR"}), 120)
    err_txt = ""
    if os.path.exists(log_file + ".err"):
        with open(log_file + ".err", "r", encoding="utf-8",
                  errors="replace") as f:
            err_txt = f.read()
    check("B/② MYVK_LOG_LEVEL=Error 时文件里没有 INFO 行（级别过滤）",
          rc == 0 and "[INFO ]" not in err_txt and "[WARN ]" not in err_txt,
          "info_lines=%d" % err_txt.count("[INFO ]"))

    # ---- ② DEVICE_LOST 真进程注入（九项之 2）----
    crash_dir = os.path.join(OUT_DIR, "crash")
    if os.path.isdir(crash_dir):
        for f in os.listdir(crash_dir):
            os.remove(os.path.join(crash_dir, f))
    rc, out = run_simple([], base_env({
        "MYVK_FRAMES": "8", "MYVK_DEVICE_LOST_SIMULATE": "2",
        "MYVK_CRASH_DIR": crash_dir}), 120)
    check("B/③ 注入设备丢失：检测 → 诊断 → 有序停机（rc=0）",
          rc == 0 and "DEVICE-LOST stage=simulate frame=2" in out and
          "ordered shutdown" in out and "restart_marker=1" in out,
          "rc=%d" % rc)
    reports = sorted(os.listdir(crash_dir)) if os.path.isdir(crash_dir) else []
    report_ok = False
    if reports:
        with open(os.path.join(crash_dir, reports[0]), "r",
                  encoding="utf-8", errors="replace") as f:
            rpt = json.load(f)
        report_ok = (rpt.get("schema") == "venn.crash/1" and
                     rpt.get("reason") == "device_lost" and
                     rpt.get("version") and
                     isinstance(rpt.get("breadcrumbs"), list))
    check("B/④ crash report 是结构化 JSON（schema/version/面包屑）",
          report_ok, "files=%s" % reports[:3])
    check("B/⑤ restart.request 标记存在（编排重启的事实源）",
          "restart.request" in reports, str(reports))

    # ---- ③ stdio 会话：health 命令 + 增量 Undo ----
    log_path = os.path.join(OUT_DIR, "session.log")
    s = Session(log_path)
    try:
        ok = s.start()
        check("B/⑥ --agent 会话可建立（与 P0 同源通道）",
              ok and s.proc.poll() is None)
        if not ok:
            return

        st = s.send("01", "editor.state")
        health = (st or {}).get("data", {}).get("health") or {}
        need = ("version", "deviceLost", "deviceLossPhase", "crashHandler",
                "pipelineCacheEnabled", "pipelineCachePipelines",
                "pipelineCacheSavedBytes", "vmaEnabled", "vmaInitialized",
                "vmaAllocations", "vmaUsedBytes")
        check("B/⑦ editor.state.health 字段齐全（引擎健康一屏可查）",
              (st or {}).get("ok") and all(k in health for k in need) and
              health.get("deviceLost") is False,
              "version=%s phase=%s" % (health.get("version"),
                                       health.get("deviceLossPhase")))

        dl = s.send("02", "diagnose.deviceLoss")
        check("B/⑧ diagnose.deviceLoss 给出 phase 与策略口径",
              (dl or {}).get("ok") and
              dl["data"].get("phase") in ("none", "monitoring") and
              "policy" in dl["data"] and "lastEvent" in dl["data"],
              "phase=%s" % (dl or {}).get("data", {}).get("phase"))

        stats = s.send("03", "asset.stats")
        check("B/⑨ asset.stats 暴露预算 / GC 计数",
              (stats or {}).get("ok") and
              "tracked" in stats["data"] and "collectable" in stats["data"]
              and "gcRuns" in stats["data"] and "note" in stats["data"])

        gc_no = s.send("04", "asset.gc")
        check("B/⑩ dangerous 命令不带 force 被拒",
              not (gc_no or {}).get("ok"),
              "code=%s" % (gc_no or {}).get("code"))
        gc_yes = s.send("05", "asset.gc", force=True)
        check("B/⑪ asset.gc force=true 成功且默认态零回收（GC 是 no-op）",
              (gc_yes or {}).get("ok") and
              gc_yes["data"].get("freed") == 0,
              "freed=%s" % (gc_yes or {}).get("data", {}).get("freed"))

        # 增量 Undo：P0 验证过 digest 逐位还原，这里钉"走的是 delta"
        d0 = (s.send("06", "scene.digest") or {}).get("stateDigest")
        s.send("07", "entity.create", {"name": "P1Verify"})
        d1 = (s.send("08", "scene.digest") or {}).get("stateDigest")
        u = s.send("09", "editor.undo")
        d2 = (s.send("10", "scene.digest") or {}).get("stateDigest")
        check("B/⑫ create → undo 后 digest 逐位还原（P1 仍成立）",
              (u or {}).get("ok") and d1 != d0 and d2 == d0,
              "%s == %s" % (d2, d0))
        s.send("11", "agent.quit", force=True, timeout=10)
    finally:
        s.close()
    txt = open(log_path, "r", encoding="utf-8",
               errors="replace").read()
    check("B/⑬ 会话日志含 DELTA-UNDO mode=delta（增量撤销默认启用）",
          "DELTA-UNDO mode=delta" in txt)

    # ---- ④ 快照旁路（A/B 对照的明确出路）----
    log2 = os.path.join(OUT_DIR, "session_snapshot.log")
    s2 = Session(log2, extra_env={"MYVK_UNDO_SNAPSHOT": "1"})
    try:
        if s2.start():
            s2.send("01", "entity.create", {"name": "SnapVerify"})
            s2.send("02", "editor.undo")
            s2.send("03", "agent.quit", force=True, timeout=10)
    finally:
        s2.close()
    txt2 = open(log2, "r", encoding="utf-8",
                errors="replace").read() if os.path.exists(log2) else ""
    # 日志行是 `DELTA-UNDO mode=snapshot name=<操作> reason=forced_by_env`，
    # name 与 reason 之间隔着动态字段，所以两个子串分开断言。
    check("B/⑭ MYVK_UNDO_SNAPSHOT=1 时回退整场景快照（旁路可判定）",
          "DELTA-UNDO mode=snapshot" in txt2 and
          "forced_by_env" in txt2)


# ============================================================ C 组
def group_c():
    print("\n=== C 静态契约 / 顺延项 / 闸门 / 登记归属 ===")
    # ---- ① 任务式首启向导（P0 §8-2 的 P1 交付）----
    tb = read_text("editor/Toolbar.cpp")
    check("C/① 欢迎窗是任务式清单：步骤 / 进度 / 落盘 / 下一步聚焦",
          "First-run checklist" in tb and "kWelcomeIds" in tb and
          "saveWelcomeState" in tb and "Go to next step" in tb and
          "WELCOME-STEP" in tb and "WELCOME-SAVE" in tb)
    zh = read_text("engine/i18n/ZhTable.cpp")
    check("C/② 向导新增文案全部有中文词条",
          "First-run checklist" in zh and "Go to next step" in zh and
          "Create or open a scene" in zh)

    # ---- ② Lua 诚实收口（P0 §8-3 的 P1 处置）----
    sr = read_text("engine/script/ScriptRuntime.cpp")
    check("C/③ 非 .vks 路径在实例同步点打 SCR-LANG 告警",
          "warnUnsupportedScript" in sr and "SCR-LANG" in sr and
          "instance_created" in sr and "path_changed" in sr)
    contract = read_text("docs/script_language_contract.md")
    check("C/④ 契约文档标注 P1 告警与 P2 顺延理由",
          "SCR-LANG" in contract and "P2" in contract and
          "现在写 `.vks`。不要写 `.lua`" in contract)

    # ---- ③ 特性闸门清零（P0 §8-4）----
    r = subprocess.run([sys.executable,
                        os.path.join(TOOLS, "check_feature_surface.py")],
                       cwd=ROOT, stdout=subprocess.PIPE,
                       stderr=subprocess.STDOUT, universal_newlines=True,
                       errors="replace", timeout=300)
    check("C/⑤ 特性闸门 check_feature_surface 结果 PASS（欠账清零）",
          r.returncode == 0 and "结果: PASS" in r.stdout,
          (r.stdout or "")[-120:].replace("\n", " "))

    # ---- ④ P0 交付文档 §8 状态回写 ----
    p0doc = read_text("docs/engine_p0_delivery_2026-11-12.md")
    check("C/⑥ P0 §8 顺延项已标注 P1 处置状态",
          "P1 已交付" in p0doc and "顺延 P2" in p0doc)

    # ---- ⑤ 回归登记（与 check_regression_map 的归属契约一致）----
    rr = read_text("tools/run_regression.py")
    check("C/⑦ 本用例已登记进回归清单（DEFAULT/TRIGGERS/fixture）",
          '"verify_engine_p1"' in rr and
          '"verify_engine_p1": [' in rr)
    cm = read_text("tools/check_regression_map.py")
    # ⚠ AsyncLoader / CrashHandler / DeviceLoss / PipelineCache **故意不在**
    #   映射表里：它们命中 GLOBAL_GLOBS（engine/core / engine/rhi /
    #   engine/assets 全横切，一改全量），登记反而在 --narrow 下假跳过。
    #   这里断言的是"属于 P1、又不横切"的四个 fixture 真的登记了。
    check("C/⑧ 影响映射表同步登记 P1 专属 fixture",
          "verify_engine_p1" in cm and
          "engine/scene/SceneDelta.cpp" in cm and
          "editor/Command.cpp" in cm and
          "engine/script/ScriptRuntime.cpp" in cm and
          "engine/scene/LevelStreamer.cpp" in cm)

    # ---- ⑥ 交付文档存在且状态指针明确 ----
    delivery = read_text("docs/engine_p1_delivery_2026-11-12.md")
    audit = read_text("docs/engine_maturity_audit_2026-11-12.md")
    check("C/⑨ P1 交付文档与审计报告状态指针就位",
          "P1 已交付" in delivery and "P1 已全部交付" in audit and
          "P2/P3 仍按本文分级" in audit)


# ============================================================ D 组
def group_d():
    print("\n=== D 日志清洁 ===")
    p = os.path.join(OUT_DIR, "session.log")
    if not os.path.exists(p):
        check("D/① 会话日志存在", False, p)
        return
    txt = open(p, "r", encoding="utf-8", errors="replace").read()
    bad = BAD_RE.findall(txt)
    check("D/① 会话期无 Vulkan 校验层 / Fatal 错误", not bad, str(bad[:5]))
    agent_lines = re.findall(r"AGENT-CMD id=(\S+) cmd=(\S+) ok=(\d+) code=(\S+)",
                             txt)
    check("D/② 会话命令都有结构化日志锚点",
          len(agent_lines) >= 10, "count=%d" % len(agent_lines))
    check("D/③ 无意外失败码（除故意的 dangerous 拒绝）",
          all(code in ("OK", "PRECONDITION", "FORBIDDEN", "INVALID_STATE")
              for _, _, _, code in agent_lines),
          str([x for x in agent_lines if x[3] not in
               ("OK", "PRECONDITION", "FORBIDDEN", "INVALID_STATE")][:5]))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--only", default="a,b,c,d")
    args = ap.parse_args()
    groups = set(x.strip().lower() for x in args.only.split(","))
    os.makedirs(OUT_DIR, exist_ok=True)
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
