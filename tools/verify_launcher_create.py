#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""tools/verify_launcher_create.py —— 启动器 M2 验收：新建向导 + 创建引擎

路线图 §7-M2 的验收条款：
  「新建后目录结构对账（用 `template.json` 的 `files[]`）、`game.json` 的
    分辨率/标题、重复创建被拒、失败无残留。」

这个脚本**全程点按钮**，不绕过 UI：
  ① 进新建向导（`MYVK_LAUNCHER_PAGE=new`），点类型卡片 → 断言日志里
     出现 `LAUNCHER-WIZARD type=<id>`（证明这一下真的点到了）；
  ② 类型 / 位置 / 画面三块**在同一屏上**（2026-11-04 起不再是三步换页）；
  ③ 点"创建" → 停在"完成"页；
  ④ 关掉启动器，对着磁盘一条条对账。

**每种游戏类型各跑一整轮** —— `kGameTypes[]` 里有几种就跑几轮，数量由
`read_game_type_ids()` 从源码读出来（不在测试里再写一份）。之后补两轮：
故意重名（必须被拒、且不留残留）、不给 TEST_ROOT（应当默认用上次那个目录）。

⚠ `MYVK_LAUNCHER_TEST_ROOT` / `TEST_NAME` 只填向导的**初值** ——
  输入框、勾选框、按钮一个不落地真点。不这么做的话，测试得去模拟
  "往系统文件夹对话框里敲一串带中文的临时路径"，那件事在 CI 上做不可靠。

覆盖（每轮 1~11 与 16；前缀按类型分：C=third_person / F=first_person /
I=isometric / B=card_battler —— 编号不撞。12~17 只在第一轮和尾部出现）：
  ?1  类型卡片**全部画在客户区里**、点哪张就报哪个 type、表里没有的不许画
  C2  类型/位置/画面三块**并存在同一屏**，且锚点全部落在客户区里
      （2026-11-04 改：原先验的是"下一步确实换页"，那套三步向导已经删了 ——
        用户要求三步合一屏，见 CHANGELOG / LauncherApp 的 Page 枚举）
  C4  创建成功 → 出现 `LAUNCH-DONE`
  ?5  `venn.project.json` 存在且 name/gameType/template 都对
  ?6  `template.json.files[]` 里每个文件都在（**用清单对账**，不手写文件名）
  ?7  `assets/game.json` 的 title == 工程名
  ?8  `assets/game.json` 的 width/height == 1920x1080（向导默认档）
  ?9  `config/render.json` 的 enable 键**全量**（= 引擎的 enable 参数个数）
  ?10 High 档真的打开 ssao/taa、关掉 dof
  ?11 新工程**没有任何初始场景**：project/game 两处场景字段为空，目录里
      没有场景 JSON（2026-12-16 契约；原先查的是 Player/GameStart）
  ?16 不再继承模板相机（startScene 为空，没有可比相机）；保留编号只为
      回归台账分组不漂，详见 check_project 里 C16 上方那段。
  C12 新工程进了 recent.json
  C13 重名创建被拒（日志 `PROJ-CREATE FAILED at Validate`）
  C14 被拒后**没有** `<name>.tmp` 残留
  C15 被拒后原工程的文件没被改动（mtime 不变）
  C17 第二次新建默认用上次那个目录（不是回落 C 盘 Documents）
  ?18 建出来的工程里有 `code/<Module>.sln` / `.vcxproj` / `CMakeLists.txt`
      —— 2026-11-04 起"生成 C++ 代码工程"默认开（原先默认关、藏在 Step2，
        用户反馈"创建出来没有代码工程、也没自动打开 VS"）。
        ⚠ 这里只验**产物**；"打开 VS"那一脚由 `MYVK_LAUNCHER_TEST_NO_IDE`
        关掉，否则一轮 4~5 个工程会弹一堆 devenv。

用法：
    python tools/verify_launcher_create.py
"""

import json
import os
import re
import shutil
import subprocess
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import launcher_kit as kit  # noqa: E402

# 截图落点（`run_wizard` 里用；主流程会把它指到本次的 work 目录）
WORK_FOR_SHOTS = os.path.join(kit.WORK_ROOT, "launcher_create")

# `engine/project/ProjectFile.cpp` 里的 `kGameTypes[]` —— 类型 id 的**唯一**来源。
PROJECTFILE_CPP = os.path.join(kit.REPO, "engine", "project", "ProjectFile.cpp")

# 兜底表（顺序必须与 `kGameTypes[]` 一致）。正常情况下不走到这里 ——
# 见 `read_game_type_ids()`。
GAME_TYPE_IDS_FALLBACK = ["first_person", "third_person",
                          "isometric", "card_battler"]

_GAME_TYPE_RE = re.compile(r'\{\s*GameType::\w+\s*,\s*"([a-z_]+)"')


_ENABLE_RE = re.compile(r"QUALITY-TEST begin presets=(\d+) values=(\d+) "
                        r"platforms=(\d+) enable=(\d+)")
_ENABLE_CACHE = [None]       # 单元素盒：None=没试过；数字或 "?"=已缓存


def read_enable_count():
    """从引擎自检现场读 `enableParamCount()` —— **不写死**。

    与 `verify_quality_presets.py::run_selftest` 同一条日志锚点
    （`QUALITY-TEST begin ... enable=N`）。读不到（Game.exe 还没 build /
    自检没跑出来）时返回 None，**不猜一个数** —— 调用方据此报红，而不是
    拿旧账当下限把真漂移放过去。

    用 `kit.GAME`（Debug build/bin/Game.exe）：纯 CPU 自检、不开窗，与本
    脚本的 GUI 用例不争焦点。缓存起来，一个工程类型轮次只跑一次。
    """
    if _ENABLE_CACHE[0] is not None:
        return None if _ENABLE_CACHE[0] == "?" else _ENABLE_CACHE[0]
    if not os.path.isfile(kit.GAME):
        kit.log("WARN read_enable_count: Game.exe 不存在（先 make build）")
        _ENABLE_CACHE[0] = "?"
        return None
    try:
        out = subprocess.run(
            [kit.GAME, "--selftest", "quality"], cwd=kit.BIN,
            stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
            text=True, encoding="utf-8", errors="replace", timeout=120)
    except (OSError, subprocess.SubprocessError) as e:
        kit.log("WARN read_enable_count: 自检没跑起来（%s）" % e)
        _ENABLE_CACHE[0] = "?"
        return None
    m = _ENABLE_RE.search(out.stdout or "")
    if not m:
        kit.log("WARN read_enable_count: 自检输出里没有 QUALITY-TEST begin")
        _ENABLE_CACHE[0] = "?"
        return None
    n = int(m.group(4))
    _ENABLE_CACHE[0] = n
    kit.log("PROBE engine enable=%s values=%s（render.json want=%d）"
            % (m.group(4), m.group(2), n + 3))
    return n


def read_game_type_ids():
    """按 `kGameTypes[]` 的**顺序**返回类型 id 列表（= 向导卡片的下标顺序）。

    ⚠⚠ 为什么不在这里再写一份硬编码表：`LAUNCH-TYPE-<i>` 锚点的下标就是
      这张表的顺序。写两份必然出现"加了第 5 种游戏类型、测试还在点前 4 张"，
      而那种情况下**第 5 张卡没有任何用例点过** —— 界面上点不到就等于没交
      付，可测试是全绿的。

    读不到（文件挪位置 / 改写法）时退回 `GAME_TYPE_IDS_FALLBACK` 并**打出
    一行 WARN** —— 静默退回等于把"这条检查已经失效"藏起来。
    """
    try:
        with open(PROJECTFILE_CPP, encoding="utf-8") as f:
            src = f.read()
    except OSError as e:
        kit.log("WARN 读不到 %s（%s），类型 id 用兜底表" % (PROJECTFILE_CPP, e))
        return list(GAME_TYPE_IDS_FALLBACK)
    parts = src.split("kGameTypes[]")
    if len(parts) < 2:
        kit.log("WARN %s 里找不到 kGameTypes[]，类型 id 用兜底表"
                % PROJECTFILE_CPP)
        return list(GAME_TYPE_IDS_FALLBACK)
    body = parts[1].split("};")[0]
    ids = _GAME_TYPE_RE.findall(body)
    if not ids:
        kit.log("WARN kGameTypes[] 里没解析出 id，类型 id 用兜底表")
        return list(GAME_TYPE_IDS_FALLBACK)
    if ids != GAME_TYPE_IDS_FALLBACK:
        kit.log("WARN kGameTypes[] = %s，与兜底表 %s 不同 —— 兜底表该跟着更新了"
                % (ids, GAME_TYPE_IDS_FALLBACK))
    return ids


def check_templates_fresh(type_ids):
    """`build/bin/templates/` 必须不旧于仓库里的 `templates/`。

    ⚠⚠ 为什么单开一条前置检查（2026-11-04 实测踩到）：**启动器读的是
      `<exe>/templates`**（`project::templatesRoot()` 的候选链），不是仓库
      里的 `templates/`。改完模板不重新 `make build`，`VennTemplatesCopy`
      就没跑 —— 新建出来的工程是**上一版**的场景。

      症状极具误导性：C16 报"场景相机与模板不一致: distance=6.0(期望 9.0)"
      ，看着像引擎把相机改坏了（我第一反应就是去翻 `ProjectCreate` 有没有
      重写相机 —— 没有）。真因是那次拷的是 6 分钟前的模板。
      本项目的自检（K33）读的是仓库 `templates/`，所以它**照样全绿**。

    返回失败信息列表（空 = 新鲜）。
    """
    fails = []
    for tid in type_ids:
        repo = os.path.join(kit.TEMPLATES, tid, "template.json")
        built = os.path.join(kit.BIN, "templates", tid, "template.json")
        if not os.path.isfile(built):
            fails.append("Z2 build/bin/templates/%s 不存在（先 make build，"
                         "模板由 VennTemplatesCopy 拷过去）" % tid)
            continue
        # 2026-12-16：模板不再有 assets/scenes/main.json，那条比较对象
        # 已删；仍比 template.json 本身（场景字段写回去了这里就会红）。
        for sub in ("template.json",):
            rp = os.path.join(kit.TEMPLATES, tid, sub)
            bp = os.path.join(kit.BIN, "templates", tid, sub)
            if not os.path.isfile(rp):
                continue
            if not os.path.isfile(bp) or \
                    os.path.getmtime(rp) > os.path.getmtime(bp) + 1e-6:
                fails.append("Z2 build/bin/templates/%s/%s 比仓库旧 —— 启动器"
                             "会用旧模板建工程。先 make build。" % (tid, sub))
    return fails


def run_wizard(work, name, type_index, recent_path, expect_ok=True):
    """跑一遍新建向导（单页）。返回 (ok, fails, log_text, screenshot_ok)。"""
    fails = []
    proc, tap, hwnd = kit.launch(
        recent_path=recent_path,
        env_extra={
            "MYVK_LAUNCHER_PAGE": "new",
            "MYVK_LAUNCHER_TEST_ROOT": work,
            "MYVK_LAUNCHER_TEST_NAME": name,
            # 分辨率**钉死**成 1920x1080 那一档（2026-10-24）。
            # 2026-10-23 起向导默认推荐"本机桌面分辨率"，于是 C8/F8 在
            # 4K 机器上期望 1920x1080 就永远红 —— 那台机器上向导写
            # 3840x2160 完全正确。本用例验的是"创建流程写出的工程"，不是
            # "分辨率推荐值"，后者由 verify_launcher_display.py 覆盖。
            "MYVK_LAUNCHER_TEST_RES": "1",
            # 2026-11-04：`m_wizCpp` 默认开 → 每次创建都会生成 code/ 并
            # **拉起 Visual Studio**。本用例一轮要建 4~5 个工程，不关那一脚
            # 会在桌面上堆一排 devenv，还会把每轮拖慢好几秒。
            # ⚠ 关的只是"打开 IDE"，`code/*.sln` 照旧生成 —— `?18` 正是在
            #   磁盘上验它，所以这条特性的产物仍然被真实验证。
            "MYVK_LAUNCHER_TEST_NO_IDE": "1",
        })
    if not hwnd:
        proc.kill()
        return False, ["启动器窗口没出现（向导跑不了）"], tap.text(), False

    shot_ok = False
    type_ids = read_game_type_ids()
    try:
        # ---- ① 类型卡（单页向导的第一区）----
        if not tap.wait_rect("LAUNCH-TYPE-0", timeout=25.0):
            fails.append("C1 向导没画出类型卡片（缺 LAUNCH-TYPE-0）")
            return False, fails, tap.text(), False

        # ①-a **每一张**类型卡片都必须画出来，而且**落在客户区里**。
        #
        # ⚠⚠ 为什么"有矩形"不够：`logRect` 不判可见性（只按坐标去重）。卡片
        #   被挤出窗口时矩形照样打得出来，照着那个坐标点 = 点在窗口外面，
        #   日志里一条错都没有。症状是"点了第 3 张卡没反应"，而这里如果只
        #   `wait_rect` 就会一路绿到底。2026-10-31 在面板滚出视野的按钮上
        #   踩过同一类坑（"有矩形却点不到"）。
        #
        # 4 张卡从 2×2 改成**横排一行**（2026-11-04 单页向导）、窗口同时放大到
        # 1560×960 时实测过：卡片约 300×130，全部在类型行里，底栏的
        # `LAUNCH-BTN-create` 也在客户区内。这条断言就是钉住这件事的。
        cw, ch = kit.client_size(hwnd)
        for i in range(len(type_ids)):
            tag = "LAUNCH-TYPE-%d" % i
            r = tap.last_rect(tag)
            if not r:
                fails.append("C1 缺类型卡片 %s（向导只画了 %d 张，"
                             "kGameTypes[] 有 %d 种）" % (tag, i, len(type_ids)))
                continue
            if r[0] < 0 or r[1] < 0 or r[2] > cw or r[3] > ch:
                fails.append("C1 %s 出界 %s（客户区 %dx%d）—— 卡片排到窗口外面，"
                             "点它等于点空气" % (tag, r, cw, ch))
        # 表里没有的类型不许画出来（画了说明卡片表比枚举长，多出来的那张
        # 没有 kGameTypes[] 兜底，`gameTypeAt()` 会越界退化成 third_person）。
        if tap.last_rect("LAUNCH-TYPE-%d" % len(type_ids)) is not None:
            fails.append("C1 向导画出了第 %d 张类型卡片，但 kGameTypes[] 只有 %d 种"
                         " —— 多出来那张会被 gameTypeAt() 静默退化成 third_person"
                         % (len(type_ids) + 1, len(type_ids)))
        if fails:
            return False, fails, tap.text(), False
        kit.log("CHECK C1 all %d type cards on screen (client %dx%d) OK"
                % (len(type_ids), cw, ch))

        tag = "LAUNCH-TYPE-%d" % type_index
        if not kit.click_anchor(hwnd, tap, tag):
            fails.append("C1 点不到 %s" % tag)
            return False, fails, tap.text(), False
        kit.capture(hwnd, os.path.join(WORK_FOR_SHOTS, "step1_%s.png" % name))
        want_type = type_ids[type_index]
        # ⚠ 断言"这一下真的被吃到了"：只断言"页面还在 Step1" 是不够的 ——
        #   吞掉全部点击也能通过（本项目的输入类断言踩过这个坑）。
        if not tap.wait_line("LAUNCHER-WIZARD type=" + want_type, timeout=8.0):
            fails.append("C1 卡片点击没有生效（日志里没有 type=%s）" % want_type)
        else:
            kit.log("CHECK C1 click %s -> type=%s OK" % (tag, want_type))

        # ---- ② 同一屏里的位置 / 画面两块 ----
        #
        # 2026-11-04：三步向导改成单页（用户原话：「1.类型，2.位置，3.画面，
        # 这三步完全可以放在一个画面里啊，不需要三个子画面去分开逐步点击」）。
        # 所以这里**不再点"下一步"**（那颗按钮连同 `LAUNCH-BTN-next` 锚点一起
        # 删了），改成断言位置块、画面块、创建按钮在**点开向导的第一屏**上
        # 就已经全在 —— 这正是那条需求的可执行形式。
        #
        # ⚠ 两层断言缺一不可：`wait_rect` 只证明"画了"（logRect 不判可见性），
        #   出界的锚点照样打得出来，用户却看不见也点不到。C1 上面那段长注释
        #   记的就是这个坑（"有矩形却点不到"）。
        cw, ch = kit.client_size(hwnd)
        same_page = ("LAUNCH-INPUT-root", "LAUNCH-INPUT-name",
                     "LAUNCH-COMBO-res", "LAUNCH-COMBO-quality",
                     "LAUNCH-WRITES", "LAUNCH-BTN-create")
        ok2 = True
        for tag in same_page:
            if not tap.wait_rect(tag, timeout=8.0):
                fails.append("C2 单页向导里没有 %s —— 类型/位置/画面没并到"
                             "同一屏" % tag)
                ok2 = False
                continue
            r = tap.last_rect(tag)
            if r[0] < 0 or r[1] < 0 or r[2] > cw or r[3] > ch:
                fails.append("C2 %s 出界 %s（客户区 %dx%d）—— 一屏装不下，"
                             "等于还得滚动才看得见" % (tag, r, cw, ch))
                ok2 = False
        if not ok2:
            return False, fails, tap.text(), False
        # 旧三步向导的"下一步"必须彻底消失：还在的话说明页面没真的合并。
        if tap.last_rect("LAUNCH-BTN-next") is not None:
            fails.append("C2 仍然画出了 LAUNCH-BTN-next —— 三步换页没拆干净")
            return False, fails, tap.text(), False
        kit.log("CHECK C2 type/location/display on one page (client %dx%d) OK"
                % (cw, ch))
        kit.capture(hwnd, os.path.join(WORK_FOR_SHOTS, "single_%s.png" % name))

        # ---- ③ 创建 ----
        if not kit.click_anchor(hwnd, tap, "LAUNCH-BTN-create"):
            fails.append("C4 找不到 / 点不到 LAUNCH-BTN-create")
            return False, fails, tap.text(), False

        if expect_ok:
            if tap.wait_rect("LAUNCH-DONE", timeout=40.0):
                kit.log("CHECK C4 created -> LAUNCH-DONE OK")
                shot_ok = kit.capture(
                    hwnd, os.path.join(WORK_FOR_SHOTS, "done_%s.png" % name))
            else:
                fails.append("C4 点了创建但没有出现 LAUNCH-DONE（创建失败？"
                             "见上面的 PROJ-CREATE 日志）")
                return False, fails, tap.text(), False
        else:
            # 预期失败：不许出现 Done，且必须有一条可读的失败原因。
            if tap.wait_rect("LAUNCH-DONE", timeout=6.0):
                fails.append("C13 重名创建居然成功了（应该被拒）")
                return False, fails, tap.text(), False
            if not tap.wait_line("PROJ-CREATE FAILED at Validate", timeout=10.0):
                fails.append("C13 重名创建没有打出 'PROJ-CREATE FAILED at Validate'")
            else:
                kit.log("CHECK C13 duplicate rejected at Validate OK")
    finally:
        # 需求 A（2026-10-22）：创建成功即**自动**拉起编辑器。本用例只关心
        # "工程文件建出来了没有"，那个编辑器是纯副作用 —— 不关掉的话三轮
        # 向导会攒下三个编辑器窗口，后面用例的 `find_window("Venn Editor")`
        # 就会认错人。⚠ 重名那一轮预期创建失败、压根没有 spawn，所以按
        # `expect_ok` 区分，别白等。
        if expect_ok:
            kit.dismiss_spawned(tap)
        kit.shutdown(proc, hwnd)

    return True, fails, tap.text(), shot_ok


def check_project(root, name, kind, fails, prefix):
    """对着磁盘对账。`kind` 是 `kGameTypes[]` 里的类型 id（4 种都适用）。"""
    # ---- C5 身份文件 ----
    pj = os.path.join(root, "venn.project.json")
    if not os.path.isfile(pj):
        fails.append("%s5 缺 venn.project.json" % prefix)
        return
    n_before = len(fails)
    with open(pj, encoding="utf-8") as f:
        p = json.load(f)
    if p.get("name") != name:
        fails.append("%s5 name=%r，期望 %r" % (prefix, p.get("name"), name))
    if p.get("gameType") != kind:
        fails.append("%s5 gameType=%r，期望 %r" % (prefix, p.get("gameType"), kind))
    if p.get("template") != kind:
        fails.append("%s5 template=%r，期望 %r"
                     % (prefix, p.get("template"), kind))
    if len(fails) == n_before:
        kit.log("CHECK %s5 identity name=%s gameType=%s OK" % (prefix, name, kind))

    # ---- C6 目录结构：用 template.json 的 files[] 对账 ----
    # ⚠ 对账用**模板自己声明的清单**，不手写文件名 —— 手写的话模板加一个
    #   文件，测试不会红，那个文件被漏拷也永远发现不了。
    with open(os.path.join(kit.TEMPLATES, kind, "template.json"),
              encoding="utf-8") as f:
        manifest = json.load(f)
    missing = [rel for rel in manifest.get("files", [])
               if not os.path.isfile(os.path.join(root, rel))]
    if missing:
        fails.append("%s6 模板清单里的文件缺失: %s" % (prefix, missing))
    else:
        kit.log("CHECK %s6 template files[] all present (%d) OK"
                % (prefix, len(manifest.get("files", []))))

    # ---- ?18 C++ 代码工程（2026-11-04 起默认生成）----
    # 用户反馈原文："创建游戏项目的时候，似乎对应的代码工程没有创建出来并用
    # VS 自动打开"。根因不是没有这个功能（`GameCodeGen` 一直在），而是
    # 勾选框**默认关**、并且藏在 Step2（位置）的 Code 分节底部，而"创建"
    # 按钮在 Step3 —— 等于看不见。现在默认开，所以"建出来的工程里必须有
    # code/<Module>.sln"这条要从磁盘上验，不能只看默认值改没改。
    #
    # ⚠ 模块名不在这里重新算：`venn.project.json` 的 `code.module`
    #   （`code/bin/<Module>.dll`）就是创建器自己记下的那份，拆出来用。
    #   在这边重算一遍 `moduleIdFromName()` 等于写第二份真值。
    code_obj = p.get("code") or {}
    code_mod = code_obj.get("module", "")
    if code_obj.get("mode") != "cpp" or not code_mod.startswith("code/bin/") \
            or not code_mod.endswith(".dll"):
        fails.append("%s18 code.mode/module 不对（默认应生成 C++ 工程）: mode=%r "
                     "module=%r" % (prefix, code_obj.get("mode"), code_mod))
    else:
        mod = code_mod[len("code/bin/"):-len(".dll")]
        sln = os.path.join(root, "code", mod + ".sln")
        vcx = os.path.join(root, "code", mod + ".vcxproj")
        cmk = os.path.join(root, "code", "CMakeLists.txt")
        if not (os.path.isfile(sln) and os.path.isfile(vcx)):
            fails.append("%s18 缺 code/%s.sln 或 .vcxproj（默认生成代码工程）"
                         % (prefix, mod))
        elif not os.path.isfile(cmk):
            # CMakeLists 是"不开 VS 也能编"的退路，GameCodeGen 的 D 组盯着
            fails.append("%s18 缺 code/CMakeLists.txt" % prefix)
        else:
            kit.log("CHECK %s18 code project %s.sln + .vcxproj + CMakeLists OK"
                    % (prefix, mod))

    # ---- C7/C8 game.json ----
    gj = os.path.join(root, "assets", "game.json")
    with open(gj, encoding="utf-8") as f:
        g = json.load(f)
    if g.get("title") != name:
        fails.append("%s7 game.json title=%r，期望 %r"
                     % (prefix, g.get("title"), name))
    else:
        kit.log("CHECK %s7 game.json title=%s OK" % (prefix, name))
    if (g.get("width"), g.get("height")) != (1920, 1080):
        fails.append("%s8 game.json %sx%s，期望 1920x1080（用例显式指定）"
                     % (prefix, g.get("width"), g.get("height")))
    else:
        kit.log("CHECK %s8 game.json 1920x1080 OK" % prefix)
    # 路线图 P4：`quality` 这个空挂键必须**不被写进去**
    if "quality" in g:
        fails.append("%s8 game.json 里又出现了废弃的 quality 键（P4 回归）" % prefix)

    # ---- C9/C10 render.json ----
    rj = os.path.join(root, "config", "render.json")
    with open(rj, encoding="utf-8") as f:
        r = json.load(f)
    keys = [k for k in r if not k.startswith("_") and k != "version"]
    # want = 引擎的 enable 参数数 + 3 个数值档位项
    #   （E26：shadow.cascades / shadow.distance / lshadow.maxLights，
    #    见 `render::qualityValueCount()`）。
    # ⚠⚠ 这里**不再写死数字** —— 与 `verify_quality_presets.py` 的
    #   N_ENABLE 同一个不变量、同一套 read_enable_count()，两条路径互相印证。
    #   历史：2026-10-29 写死 22→24（22→24 是角色光/自动曝光那批 A 类特性）；
    #   2026-12-14 的 c596ff8 加了 GI 的 gi.enabled → 24→25，写死的 27 就红了，
    #   而引擎 `verify_project` J11（按 enableParamCount()+qualityValueCount()
    #   动态算）一直是 PASS —— 是**这里记账过时**，不是引擎多写了键。
    #   改成从 `Game.exe --selftest quality` 的 `enable=N` 现场读，加特性自动跟随，
    #   只有"启动器写的 ≠ 引擎报的"才红，这正是这条判据真正要守的东西。
    enable = read_enable_count()
    if enable is None:
        # 不猜数、也不早退：C10/C11/C16 与 enable 计数无关，照跑不误。
        fails.append("%s9 读不到引擎 enable 参数数（--selftest quality 没跑出 "
                     "QUALITY-TEST begin enable=N）" % prefix)
    else:
        want = enable + 3
        if len(keys) != want:
            fails.append("%s9 render.json 写了 %d 个键，期望 %d（引擎 enable "
                         "参数数 %d + 3 数值项）"
                         % (prefix, len(keys), want, enable))
        else:
            kit.log("CHECK %s9 render.json keys=%d (enable=%d + 3 values) OK"
                    % (prefix, len(keys), enable))
    want_on = {"ssao.enabled": True, "taa.enabled": True, "dof.enabled": False}
    bad = [k for k, v in want_on.items() if r.get(k) is not v]
    if bad:
        fails.append("%s10 High 档开关不对: %s（实际 %s）"
                     % (prefix, bad, {k: r.get(k) for k in bad}))
    else:
        kit.log("CHECK %s10 High preset (ssao/taa on, dof off) OK" % prefix)

    # ---- C11 新工程**没有任何初始场景** ----
    #
    # 这条断言被改写过多次，来龙去脉留在这里免得又写回旧契约：
    #   ① 原来查 `entities[Player].player.mode`；2026-10-21 改成"场景里
    #      Player 由运行时生成"；2026-11-01 小镇成为初始场景；
    #   ② 2026-12-16 用户要求"所有游戏类型创建时都不再生成初始化场景"，
    #      于是模板不再带 `assets/scenes/*`，`startScene` / `game.json.scene`
    #      都为空。C11 的新不变量是**两处场景字段都空 + 工程里没有场景文件**。
    #      只删场景文件不清 startScene，编辑器会打 auto-open failed，
    #      用户看到空场景却不知道为什么 —— 所以两处都钉。
    n_before_c11 = len(fails)
    with open(pj, encoding="utf-8") as f:
        project_doc = json.load(f)
    if project_doc.get("startScene") != "":
        fails.append("%s11 venn.project.json.startScene=%r，期望空串（无初始场景）"
                     % (prefix, project_doc.get("startScene")))
    if g.get("scene") != "":
        fails.append("%s11 game.json.scene=%r，期望空串（无初始场景）"
                     % (prefix, g.get("scene")))
    scenes_dir = os.path.join(root, "assets", "scenes")
    copied_scenes = []
    if os.path.isdir(scenes_dir):
        for dpath, _, fnames in os.walk(scenes_dir):
            copied_scenes.extend(os.path.relpath(os.path.join(dpath, fn), root)
                                 for fn in fnames if fn.endswith(".json"))
    if copied_scenes:
        fails.append("%s11 模板把场景文件拷进了新工程: %s"
                     % (prefix, copied_scenes))
    if len(fails) == n_before_c11:
        kit.log("CHECK %s11 no startup scene (project/game fields empty, "
                "no scene files) OK" % prefix)

    # ---- C16 场景相机取景 ----
    # 旧断言比对"创建出来的场景相机 == 模板相机"。模板现在没有场景，
    # 相机由作者在**自己新建的第一张场景**里决定，创建流程不应再写相机。
    # 新不变量：`template.json` 里没有 startScene（已在 C11 用清单对账），
    # 因此不再有"模板相机"可比；这里只钉"别从旧场景继承一个相机配置"。
    # 保留编号是为了不打断回归台账的分组，含义已按新契约改写。
    if manifest.get("startScene"):
        fails.append("%s16 template.json 仍声明 startScene=%r（应为空）"
                     % (prefix, manifest.get("startScene")))
    else:
        kit.log("CHECK %s16 no template camera to inherit (startScene empty) OK"
                % prefix)


def main():
    if not os.path.isfile(kit.LAUNCHER):
        kit.log("结果: FAIL: Launcher.exe 不存在（先 make build）")
        return 1

    work = os.path.join(kit.WORK_ROOT, "launcher_create")
    work = kit.fresh_dir(work)
    os.makedirs(work, exist_ok=True)
    recent_path = os.path.join(work, "recent.json")
    kit.log("PROBE work=%s" % work)

    fails = []
    type_ids = read_game_type_ids()
    kit.log("PROBE game-types=%d %s" % (len(type_ids), type_ids))

    # ⚠ 先验"启动器会读到哪一版模板"，再验"建出来的对不对" —— 顺序反了的话
    #   模板是旧的会产生一堆**看起来像引擎坏了**的红（见 check_templates_fresh）。
    stale = check_templates_fresh(type_ids)
    if stale:
        for s in stale:
            kit.log("CHECK FAIL " + s)
        return kit.finish(stale)

    # ================= 每种游戏类型各跑一整轮 =================
    #
    # 用户要求（2026-11-04）："游戏类型的设置应该是在启动器创建游戏的时候
    # 去设置的"。所以验收也不能只验两种类型 —— **每一种**都要真的点卡片、
    # 走完四步、落到磁盘，并且对出来的 `venn.project.json` 里
    # `gameType` / `template` 都等于那个 id。
    #
    # ⚠ 文件名用类型 id 拼，不按下标 —— "第 3 轮"在表变长之后指的就不是
    #   同一个东西了，而 `create_3.log` 这种名字会让人翻错日志。
    # 前缀按类型固定分配（不是按下标），这样增删类型时老判据的编号不漂。
    ROUNDS = [
        ("third_person", "TpGame",   "C", "create_third_person.log"),
        ("first_person", "FpGame",   "F", "create_first_person.log"),
        ("isometric",    "IsoGame",  "I", "create_isometric.log"),
        ("card_battler", "CardGame", "B", "create_card_battler.log"),
    ]
    # 只在 `kGameTypes[]` 里真的存在时才跑那一轮 —— 少一种类型时是"表变了"，
    # 不该变成"这四条断言全红"，但**也必须留一条红**说明有人改了枚举：
    known = {tid for tid, _, _, _ in ROUNDS}
    for tid in type_ids:
        if tid not in known:
            fails.append("Z1 kGameTypes[] 里有类型 %r 但没有对应的向导用例"
                         "（ROUNDS 表要与 ProjectFile.cpp 同步）" % tid)

    rounds = [(tid, nm, px, lf) for tid, nm, px, lf in ROUNDS
              if tid in type_ids]
    roots = {}
    for tid, nm, px, lf in rounds:
        idx = type_ids.index(tid)
        ok, f, log_text, _ = run_wizard(work, nm, idx, recent_path,
                                        expect_ok=True)
        fails += f
        root = os.path.join(work, nm)
        roots[tid] = root
        with open(os.path.join(work, lf), "w", encoding="utf-8") as fh:
            fh.write(log_text)
        if not ok or f:
            continue            # 向导本身就没走完，往下对账只会产生噪音
        check_project(root, nm, tid, fails, px)

    # ---- C12 进了最近列表（用第一个成功建出来的工程查一次就够）----
    root1 = roots.get("third_person") or next(
        (r for r in roots.values() if os.path.isdir(r)), None)
    if root1 and os.path.isdir(root1):
        paths = [it.get("path") for it in kit.read_recent(recent_path)]
        if kit.project_key(root1) not in [kit.project_key(p or "") for p in paths]:
            fails.append("C12 新工程没进 recent.json（现有 %s）" % paths)
        else:
            kit.log("CHECK C12 recent.json has %s OK" % os.path.basename(root1))

    # ================= 重名必须被拒 =================
    name1 = "TpGame"
    if os.path.isdir(os.path.join(work, name1)):
        root1 = os.path.join(work, name1)
        # 记下 mtime，事后证明"被拒"没有碰过原工程
        before = {n: os.path.getmtime(os.path.join(root1, n))
                  for n in ("venn.project.json", "assets/game.json")}
        ok, f, log3, _ = run_wizard(work, name1, type_ids.index("third_person"),
                                    recent_path, expect_ok=False)
        fails += f
        with open(os.path.join(work, "create_dup.log"), "w", encoding="utf-8") as fh:
            fh.write(log3)

        # ---- C14 没有 .tmp 残留 ----
        tmp = root1 + ".tmp"
        if os.path.exists(tmp):
            fails.append("C14 创建失败后留下了残留目录 %s" % tmp)
        else:
            kit.log("CHECK C14 no .tmp residue OK")

        # ---- C15 原工程没被改动 ----
        after = {n: os.path.getmtime(os.path.join(root1, n)) for n in before}
        changed = [n for n in before if abs(before[n] - after[n]) > 1e-6]
        if changed:
            fails.append("C15 被拒的重名创建改动了原工程: %s" % changed)
        else:
            kit.log("CHECK C15 original project untouched OK")
    else:
        fails.append("C15 第一轮没建出工程，重名用例没法跑")

    # ================= 最后：下次新建默认用"上次那个目录" =================
    #
    # 需求（2026-10-24 用户原话）："创建新游戏会设置游戏目录时不要每次都是
    # C 盘的目录，如果之前有创建过的游戏目录，默认会以之前的目录为准。"
    #
    # 复现方式必须**不**给 TEST_ROOT —— 给了就等于绕过了这条需求本身。
    # 前面已经成功建过好几个工程，`newproject.json` 里应该记着 work。
    saved = os.path.join(work, "newproject.json")
    if not os.path.isfile(saved):
        fails.append("C17 创建成功后没有写出 newproject.json（%s）" % saved)
    else:
        proc, tap, hwnd = kit.launch(
            recent_path=recent_path,
            env_extra={"MYVK_LAUNCHER_PAGE": "new"})   # ⚠ 没有 TEST_ROOT
        try:
            if not hwnd:
                fails.append("C17 第四轮启动器没起来")
            else:
                tap.wait_line("LAUNCHER-WIZARD dir-default=", timeout=25.0)
                line = next((l for l in tap.text().splitlines()
                             if "LAUNCHER-WIZARD dir-default=" in l), None)
                want_key = kit.project_key(work)
                got = kit.project_key(line or "")
                if line and "source=saved" in line and want_key in got:
                    kit.log("CHECK C17 新建向导默认目录=上次目录(%s) OK" % work)
                else:
                    fails.append("C17 新建向导默认目录不是上次那个：%r（期望 %s）"
                                 % (line, work))
                # 正面断言之外再补一条反向：**不能**又是 Documents。
                if line and "source=documents" in line:
                    fails.append("C17 又回落到 Documents（C 盘）了")
        finally:
            kit.shutdown(proc, hwnd)

    return kit.finish(fails)


if __name__ == "__main__":
    sys.exit(main())
