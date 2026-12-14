#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""特性↔UI 覆盖自检（docs/editor_architecture.md 第 9 节的强制机制）。

## 为什么需要它

本项目的 158 个 `MYVK_*` 环境变量里，一度有约 60% 在编辑器里**点不到**
（SSAO / SSGI / SSR / God rays / SSS / 阴影级联硬化…）。后果是：
功能在引擎里"有"，但美术/TA 用不上 —— 按 `docs/editor_architecture.md`
的定义，这**不算交付**。

这个脚本把"每个特性必须有 UI 面"从**人的记性**变成**机器的检查**：
不跑 GUI、秒级、可进 CI。

## 检查项

| 组 | 检查 | 失败意味着 |
|---|---|---|
| A | 登记项字段完整（id/name/roadmap/panel 非空） | 登记不规范 |
| B | 每个特性写了文档（tooltip/说明） | 用户看不懂 |
| C | `ui` 里的 token 能在 `editor/` 里 grep 到 | **该特性在编辑器里没有入口** ★ |
| D | 每个 `MYVK_*` 都被登记，或属于"测试/诊断专用"白名单 | **裸 env 漏网**（只有环境变量能开） |
| E | `test` 指向的用例在 `run_regression.py::DEFAULT` 里 | 没有回归保护 |
| F | `gpu` 段名在 `GpuTimer` 的段名表里 | 成本不可见（原则 P7） |

用法：
    python tools/check_feature_surface.py            # 全部检查
    python tools/check_feature_surface.py -v         # 打印通过的项
    python tools/check_feature_surface.py --coverage # 只打覆盖率表

退出码：0 = 全绿；1 = 有 FAIL（C 组与 D 组是"必须清零"的欠账）。
"""

from __future__ import annotations

import argparse
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
EDITOR_DIR = os.path.join(ROOT, "editor")
REG_SRC = os.path.join(ROOT, "tools", "run_regression.py")
TIMER_SRC = os.path.join(ROOT, "engine", "render", "GpuTimer.cpp")
# E01 落地后的**运行时**单一事实源；H 组拿它和本文件的离线表对账
FEATURE_REGISTRY_SRC = os.path.join(ROOT, "engine", "render",
                                    "FeatureRegistry.cpp")

# ============================================================
# 特性登记表
#
# ⚠ 这就是 docs/editor_architecture.md 里 `FeatureDesc` 的"离线投影"：
#   在真正的 FeatureRegistry.h 落地之前，这份表就是那份注册表。
#   落地后，本脚本改为解析 FeatureRegistry.h（结构一一对应）。
#
# 字段：
#   id      稳定标识（与 FeatureDesc::id 对齐）
#   name    显示名
#   roadmap 对应路线图项（"R4-4" / "—"）
#   scope   Editor / Engine / Scene / Object / Camera（设置层级）
#   panel   面板/分区（"Engine ▸ Scene/Ambient"）
#   ui      **UI 存在性证据**：能在 editor/ 里 grep 到的唯一字符串。
#           它是"这个特性的界面真的存在"的机器可验证凭据 ——
#           改 UI 代码时如果把这些 token 删了，C 组会立刻报红。
#   env     该特性拥有的环境变量（完整名，不含 MYVK_ 前缀也写全）
#   test    回归用例名（run_regression.py::DEFAULT 里的键）
#   gpu     GpuTimer 段名（有独立计时才有值，否则 None）
# ============================================================
FEATURES = [
    # ---------------- R0 工具先行 ----------------
    dict(id="gpu_timing", name="GPU 时戳剖析", roadmap="R0-1", scope="Editor",
         panel="Stats ▸ GPU timing", ui=["ms/frame", "GPU:"],
         env=["MYVK_GPU_TIMER", "MYVK_GPU_TIMING"],
         test="verify_gpu_timing", gpu=None),
    # 2026-11-02（C9）：CPU 侧的对称物。12 段 + 两条堆叠条 + 一次可展开的
    # 分段表。⚠ `ui` 里的 token 必须是**在 editor/ 里能 grep 到的字符串** ——
    # `STATS-CPU-BAR` 是 logRect 的锚点名，删掉它这条特性就"点不到了"。
    # 2026-11-02（C1/C2）：配表与本地化编辑。`ui` 的 token 都是**能在
    # editor/ 里 grep 到**的字符串（面板锚点 / 界面文字），删 UI 时这里会红。
    dict(id="datatable", name="配表（CSV 数据表）", roadmap="C1",
         scope="Editor", panel="Authoring ▸ Data tables",
         ui=["Data tables", "DT-GRID", "TABLE-LIST"],
         env=[], test="verify_data_tables", gpu=None),
    dict(id="localization_edit", name="本地化编辑（外部覆盖层）", roadmap="C2",
         scope="Editor", panel="Authoring ▸ Localization",
         ui=["Localization", "LOC-LIST", "I18N-UI"],
         env=[], test="verify_data_tables", gpu=None),
    dict(id="cpu_profiler", name="CPU 分段剖析", roadmap="C9", scope="Editor",
         panel="Stats ▸ CPU", ui=["CPU breakdown", "STATS-CPU-BAR"],
         env=["MYVK_CPU_STATS"], test="verify_stats_cpu", gpu=None),
    # 2026-11-02（A4/C8）：剧情调试的两半。`ui` 的 token 都在
    # `editor/FlagTablePanel.cpp` / `editor/ScriptDebugPanel.cpp` 里能 grep 到；
    # 删掉面板就等于把这两条特性打回"没交付"（这条检查的用途）。
    # ⚠ A4 的**核心**不是面板，是把 `svc.act.setFlag` 接进编辑器 Play
    #   （之前 Play 里调它只会说 "not available in this host"）；
    #   C8 的核心是"停住 + 带行号"，判据在 `verify_script_debug.py` 的 C 组。
    dict(id="flag_table", name="剧情旗标表", roadmap="A4", scope="Editor",
         panel="Debug ▸ Flags", ui=["Flags", "FLAG-LIST", "FLAG-COUNT"],
         env=["MYVK_LOG_FLAGS"], test="verify_flags", gpu=None),
    dict(id="script_breakpoints", name="脚本断点调试", roadmap="C8",
         scope="Editor", panel="Debug ▸ Script debug",
         ui=["Script debug", "SCRDBG-SRC", "SCRDBG-CONT"],
         env=[], test="verify_script_debug", gpu=None),
    # 2026-11-02（G19）：关卡流送。这是"大世界"的第一个前置 —— 之前只有
    # "一次加载整个世界"。判据在 `verify_levels.py`（叠加加载不毁已有实体 /
    # 进盒加载出盒卸载 / 常驻不卸 / 滞回）。
    dict(id="level_streaming", name="关卡流送", roadmap="G19", scope="Editor",
         panel="Authoring ▸ Levels",
         ui=["Levels", "LVL-ROW-", "LVL-SRC"],
         env=[], test="verify_levels", gpu=None),
    dict(id="view_modes", name="调试视图模式", roadmap="R0-2", scope="Editor",
         panel="Engine ▸ Viewport", ui=["View mode", "VIEW-MODE"],
         env=["MYVK_VIEW_MODE"], test="verify_viewmodes", gpu=None),

    # ---------------- R1 时域地基 ----------------
    dict(id="taa", name="TAA 时域抗锯齿", roadmap="R1-1", scope="Engine",
         panel="Engine ▸ Rendering", ui=["taa."],
         env=["MYVK_TAA", "MYVK_TAA_BLEND", "MYVK_TAA_CLAMP", "MYVK_TAA_PHASE"],
         test="verify_taa", gpu="post"),
    dict(id="auto_exposure", name="自动曝光（直方图 eye adaptation）",
         roadmap="R1-2", scope="Engine", panel="Engine ▸ Post Processing",
         ui=["ae."],
         env=["MYVK_AUTOEXP", "MYVK_EXPOSURE", "MYVK_AE_KEY", "MYVK_AE_SPEED",
              "MYVK_AE_BIAS", "MYVK_AE_MIN", "MYVK_AE_MAX", "MYVK_AE_SIM_LUM"],
         test="verify_auto_exposure", gpu="post"),
    dict(id="color_lut", name="色彩分级 LUT（32³）", roadmap="R1-3",
         scope="Engine", panel="Engine ▸ Post Processing",
         ui=["cg."],
         env=["MYVK_CG", "MYVK_CG_BLEND", "MYVK_CG_LIFT", "MYVK_CG_GAMMA",
              "MYVK_CG_GAIN", "MYVK_CG_CONTRAST", "MYVK_CG_SATURATION",
              "MYVK_LUT_RES"],
         test="verify_color_lut", gpu="post"),
    dict(id="drs", name="动态分辨率 / TSR 式升采样", roadmap="R1-4",
         scope="Engine", panel="Engine ▸ Post Processing",
         ui=["drs."],
         env=["MYVK_DRS", "MYVK_DRS_AUTO", "MYVK_DRS_TARGET_MS",
              "MYVK_DRS_MIN", "MYVK_DRS_MAX", "MYVK_DRS_SHARP",
              "MYVK_RENDER_SCALE"],
         test="verify_drs", gpu="post"),

    # ---------------- R2 可见性 / GPU-driven ----------------
    dict(id="hiz", name="Hi-Z 遮挡剔除（两帧延迟）", roadmap="R2-1",
         scope="Engine", panel="Engine ▸ Clustered Forward",
         ui=["hiz."],
         env=["MYVK_HIZ", "MYVK_HIZ_BIAS"], test="verify_hiz", gpu="depth"),
    dict(id="mdi", name="Multi-draw indirect + GPU 剔除", roadmap="R2-2",
         scope="Engine", panel="Engine ▸ Clustered Forward",
         ui=["rp.mdi"],
         env=["MYVK_MDI", "MYVK_DRAW_BATCH"], test="verify_mdi", gpu="forward"),
    dict(id="bindless", name="Bindless / descriptor indexing", roadmap="R2-3",
         scope="Engine", panel="Engine ▸ Clustered Forward",
         ui=["rp.bindless"], env=["MYVK_BINDLESS"],
         test="verify_bindless", gpu=None),

    # ---------------- R3 光影质量 ----------------
    dict(id="shadow_cascade", name="阴影级联 + 硬化三件套", roadmap="R3-1",
         scope="Scene", panel="Engine ▸ Shadows",
         ui=["shadow."],
         env=["MYVK_SHADOW", "MYVK_SHADOW_CASCADES", "MYVK_SHADOW_DIST",
              "MYVK_SHADOW_RES", "MYVK_SHADOW_SNAP", "MYVK_SHADOW_LAMBDA",
              "MYVK_SHADOW_HARDEN", "MYVK_SHADOW_BLEND"],
         test="verify_csm", gpu="shadows"),
    dict(id="local_shadow", name="局部阴影（点/聚光灯）", roadmap="R3-1",
         scope="Scene", panel="Inspector ▸ Light",
         ui=["Casts Shadow", "lshadow."],
         env=["MYVK_LOCAL_SHADOW", "MYVK_LOCAL_SHADOW_BIAS",
              "MYVK_LOCAL_SHADOW_RES", "MYVK_LOCAL_SHADOW_LIGHTS"],
         test="verify_local_shadow", gpu="local_sh"),
    dict(id="volumetric_fog", name="Froxel 体积雾", roadmap="R3-2",
         scope="Scene", panel="Engine ▸ Atmosphere",
         ui=["vfog."],
         env=["MYVK_VFOG", "MYVK_VFOG_DENSITY", "MYVK_VFOG_ALBEDO",
              "MYVK_VFOG_FALLOFF", "MYVK_VFOG_BLOB", "MYVK_VFOG_PHASE_G"],
         test="verify_volumetric_fog", gpu="framegraph"),
    dict(id="light_modifiers", name="区域光 / IES / light function",
         roadmap="R3-3", scope="Object", panel="Inspector ▸ Light",
         ui=["IES", "AREA", "lm."],
         env=["MYVK_AREA_LIGHT", "MYVK_IES", "MYVK_IES_FILE", "MYVK_COOKIE"],
         test="verify_light_modifiers", gpu=None),

    # ---------------- 植被（2026-12-11）----------------
    # UI 由 FeatureUIGen 从 FeatureRegistry 的 kFeatures[] 自动生成，所以
    # `ui` 的 token 用参数 id 前缀（FeatureRegistry.cpp 也在 grep 范围内）。
    dict(id="foliage_wind", name="植被风场（树 / 灌木 / 花 / 草网格）",
         roadmap="Foliage-P0", scope="Scene", panel="Engine ▸ Scene",
         ui=["foliage.wind."],
         env=["MYVK_FOLIAGE_WIND", "MYVK_FOLIAGE_WIND_STRENGTH",
              "MYVK_FOLIAGE_WIND_BROWN", "MYVK_FOLIAGE_WIND_DAMP",
              "MYVK_FOLIAGE_WIND_DIR"],
         test="verify_foliage_wind", gpu=None),

    # ---------------- 草进阴影通道（P2，2026-12-13）----------------
    # 默认关 —— 草是顶点密集的，每级级联都要再画一遍。UI 由 FeatureUIGen
    # 从 kFeatures[] 自动生成（参数 id 前缀 `foliage.grass.`）。
    dict(id="grass_shadow", name="草进阴影通道（草叶投影）",
         roadmap="Foliage-P2", scope="Scene", panel="Engine ▸ Scene",
         ui=["foliage.grass."],
         env=["MYVK_GRASS_SHADOW"],
         test="verify_grass_shadow", gpu=None),

    # ---------------- 叶卡 alpha mask（P2，2026-12-13）----------------
    # 入口是**材质**上的 Leaf Card Mask 复选框（InspectorPanel），不是
    # FeatureRegistry 的参数 —— 所以 `ui` 用面板上的标签。
    dict(id="leaf_mask", name="叶卡 alpha mask（uv2 卡内坐标裁叶形）",
         roadmap="Foliage-P2", scope="Object", panel="Inspector ▸ Material",
         ui=["Leaf Card Mask"],
         env=[], test="verify_leaf_mask", gpu=None),

    # ---------------- 阵营 / 目标选择（P0-1，2026-12-14）----------------
    # 入口是 **Inspector ▸ Gameplay ▸ team**（组件字段，不是 FeatureRegistry
    # 参数），外加脚本动词 `game.team` / `setTeam` / `isEnemy` / `enemyCount`
    # / `enemies`。没有 env 钩子 —— 阵营是数据，不是开关。
    dict(id="team", name="阵营 / 目标选择（team 语义 + 卡牌目标解析）",
         roadmap="Gameplay-P0", scope="Object", panel="Inspector ▸ Gameplay",
         ui=["team##gp_team"],
         env=[], test="verify_team", gpu=None),

    # ---------------- 行为树 / 感知（P0-2，2026-12-14）----------------
    # 决策层：`NavSystem` 头注释写着"它不做决策，决策由脚本 / 行为树决定"，
    # 这里就是那个决策层。面板在 Authoring ▸ Behavior Tree。
    dict(id="behavior_tree", name="行为树 + 感知（决策层 / on call 具名钩子）",
         roadmap="Gameplay-P0", scope="Object", panel="Authoring ▸ Behavior Tree",
         ui=["Behavior Tree"],
         env=[], test="verify_behavior_tree", gpu=None),
    # ---------------- 实时时间单位 + 判定框（P0-3）----------------
    # ⚠ `panel` 写的是**实际存在**的入口：这两个组件登记在 ComponentSchema
    #   （`component.add realtime` / `hurtbox`），Inspector 尚无独立 drawXxxSection
    #   —— 如实登记，不假装有面板。
    dict(id="realtime_hitbox", name="实时时间单位 + 判定框（冷却 / 秒级状态 / hitbox）",
         roadmap="Gameplay-P0", scope="Object", panel="component.add realtime / hurtbox",
         ui=["realtime", "hurtbox"],
         env=[], test="verify_realtime", gpu=None),
    # ---------------- 交互骨架（P0-4，2026-12-14）----------------
    # ⚠ `panel` / `ui` 写的是**实际存在**的入口：Inspector ▸ Gameplay /
    #   All 里的 `Interactable` 段（`INS-IA-HEADER` 是它的矩形锚点）。
    #   规则表目前只能改场景 JSON，可视化规则编辑器是 P1-2 —— 如实登记。
    dict(id="interaction", name="交互骨架（占用差分 / 规则 / tween / 事件总线）",
         roadmap="Gameplay-P0", scope="Object", panel="Inspector ▸ Gameplay / All ▸ Interactable",
         ui=["Interactable", "INS-IA-HEADER"],
         env=[], test="verify_interaction", gpu=None),

    # ---------------- R4 材质表现力 ----------------
    dict(id="alpha_mask", name="AlphaMode::Mask + 抖动裁切", roadmap="R4-1",
         scope="Object", panel="Inspector ▸ Material",
         ui=["Alpha Mode", "Alpha Cutoff"],
         # 注：MYVK_CUTOFF_DBG 是诊断 dump，不属于本特性的用户旋钮，
         #     所以不登记在这里，只会在 D 组以"建议进 Debug 档"出现。
         env=[], test="verify_alpha_mask", gpu=None),
    dict(id="sss", name="预积分 SSS（皮肤）", roadmap="R4-2", scope="Object",
         panel="Inspector ▸ Material",
         ui=["sss."],
         env=["MYVK_SSS"], test="verify_sss", gpu=None),
    dict(id="pom", name="POM 视差遮挡贴图", roadmap="R4-3", scope="Object",
         panel="Inspector ▸ Material ▸ Height",
         ui=["Height Scale", "POM", "pom."],
         env=["MYVK_POM", "MYVK_POM_LAYERS", "MYVK_POM_FADE"],
         test="verify_pom", gpu=None),
    dict(id="decals", name="延迟贴花（DBuffer）", roadmap="R4-4", scope="Engine",
         panel="Inspector ▸ Decal",
         ui=["Decal", "decals."],
         env=["MYVK_DECALS"], test="verify_decals", gpu="decals"),
    dict(id="probe", name="反射探针（立方体捕获）", roadmap="R5-1", scope="Scene",
         panel="Inspector ▸ Reflection Probe",
         ui=["Reflection Probe", "probe."],
         # MAX / PREFILTER_* / SAMPLES 是"装机参数"（决定显存与烘焙时长），
         # 按 FeatureRegistry 的取舍**故意不接 UI**：它们和盒子分辨率一样
         # 属于"换一次要重建整套资源"的量级，放进面板只会让人误点。
         # 但仍然必须在这里登记 —— 否则 D 组会把它们报成"裸 env 漏网"。
         env=["MYVK_PROBES", "MYVK_PROBE_INTENSITY", "MYVK_PROBE_SIZE",
              "MYVK_PROBE_AF", "MYVK_PROBE_MAX", "MYVK_PROBE_PREFILTER_RES",
              "MYVK_PROBE_PREFILTER_MIPS", "MYVK_PROBE_SAMPLES"],
         test="verify_reflection_probe", gpu=None),

    # ---------------- R6 大件效果 ----------------
    # GPU 粒子系统。UI 面是 Inspector 里那个**模块化面板**：12 个折叠模块
    # （Playback / Emission / Shape / Velocity / Limit Velocity / Force /
    # Colour / Size / Rotation / Noise / Renderer / Soft Particles），每个
    # 模块带启用勾选框与"恢复默认"。两条 ui token 都在 InspectorPanel.*
    # 里：段名 + 一键展开按钮的矩形日志（后者是自动化点击的落点）。
    dict(id="fx", name="GPU 粒子系统", roadmap="R6-1", scope="Object",
         panel="Inspector ▸ Particle Emitter",
         ui=["Particle Emitter", "INS-FX-EXPAND-ALL"],
         env=["MYVK_FX", "MYVK_FX_CAPACITY", "MYVK_FX_EMITTERS", "MYVK_FX_HZ",
              "MYVK_FX_SIZE", "MYVK_FX_SOFTNESS", "MYVK_FX_INTENSITY",
              "MYVK_FX_FREEZE", "MYVK_FX_DBG"],
         test="verify_particles", gpu="particles"),

    # ---------------- P1 特效调度 ----------------
    # ⚠ 与上面那条 `fx`（R6-1 GPU 粒子）**不是同一个特性**：
    #   `fx`        = "一个发射器怎么画"（Inspector 的 12 个模块）
    #   `fx_system` = "一次命中要出什么"（`.veffect` 打包 + 宿主池 + 动画事件
    #                 路由 + 6 个脚本动词 + 打击感三件：顿帧/闪白/震屏）
    #   两条判据也分开：`verify_particles` 看画面对不对，`verify_fx` 看
    #   "占了几个槽、丢了几次、顿了几帧"——后者全是计数，不截一张图。
    dict(id="fx_system", name="特效调度与打击感", roadmap="P1", scope="Scene",
         panel="Debug ▸ Effects",
         ui=["FX-RECT", "FX-STATE", "FX-PLAY-hit_spark", "FX-STOPALL",
             "FX-BUDGET"],
         # `MYVK_LOG_FX` 是**日志探针**：`EffectService::play` 默认不打日志
         # （每次命中一行会淹掉日志），而 `FX-PLAY ... id=N` 正是"真的占到
         # 了槽"的唯一证据。正式入口是面板/事件表，这条只给自动化用。
         env=["MYVK_LOG_FX"], test="verify_fx", gpu=None),

    # ---------------- P2 玩法状态 ----------------
    # 属性(AttributeSet) / 状态(StatusEffect) / 伤害(DamageResult) /
    # 确定性随机(三条流) / 回合调度(行动条)。三处 UI 面缺一不可：
    #   · Inspector ▸ Gameplay：一个实体的白值 / 状态 / 伤害预览
    #   · Debug ▸ Gameplay     ：整个遭遇的行动顺序 / 推进 / 回合结算 / 种子
    #   · 11 条 `gameplay.*` 命令（按钮与命令同一条路）
    #
    # ⚠ 它**没有** env：这一层的入口就是面板与脚本，没有"特性开关"。
    #   （随机种子走 `gameplay.seed` 而不是环境变量 —— 种子要能在一局中间改。）
    dict(id="gameplay_status", name="玩法数值与回合调度", roadmap="P2",
         scope="Scene", panel="Debug ▸ Gameplay",
         ui=["GP-RECT", "GP-STATE", "GP-ORDER", "GP-ADVANCE", "GP-TICK",
             "GP-SEEDAPPLY", "GP-ROUNDTRIP", "INS-GP-HEADER"],
         env=[], test="verify_gameplay", gpu=None),

    # 牌堆（P3-3）。⚠ `ui` 名单里**同时**要有 Cards 面板的锚点与 Inspector
    # 那一段的锚点：两个入口各有一部分能力（面板能抽/洗，页签只能看与弃手），
    # 少登记一边就等于允许"那一侧悄悄消失"。
    dict(id="card_zones", name="牌堆（牌库/手牌/弃牌/消耗/结算）", roadmap="P3",
         scope="Scene", panel="Debug ▸ Cards",
         ui=["CP-RECT", "CP-STATE", "CP-ENSURE", "CP-TESTDECK", "CP-DRAW",
             "CP-HAND0", "CP-RESOLVE", "CP-SWEEP", "CP-ROUNDTRIP",
             "INS-CARD-STATS", "INS-CARD-HAND"],
         env=[], test="verify_cards", gpu=None),

    # ---------------- 屏幕空间效果（ScreenSpaceSettings）----------------
    # ⚠ 这四组一度**完全没有 UI** —— 是 E1 阶段要清零的头号欠账。
    dict(id="ssao", name="SSAO 环境光遮蔽", roadmap="—", scope="Scene",
         panel="Engine ▸ Scene/Ambient",
         ui=["ssao."],
         env=["MYVK_SSAO", "MYVK_SSAO_RADIUS", "MYVK_SSAO_STRENGTH"],
         test="verify_screenspace", gpu="ssao"),
    dict(id="ssgi", name="SSGI-lite 屏幕空间全局光", roadmap="—",
         scope="Scene", panel="Engine ▸ Scene/Global Illumination",
         ui=["ssgi."],
         env=["MYVK_SSGI", "MYVK_SSGI_RADIUS", "MYVK_SSGI_STRENGTH"],
         test="verify_screenspace", gpu="framegraph"),
    dict(id="ssr", name="SSR 屏幕空间反射", roadmap="—", scope="Scene",
         panel="Engine ▸ Scene/Reflections",
         ui=["ssr."],
         env=["MYVK_SSR", "MYVK_SSR_STRENGTH", "MYVK_SSR_ROUGHNESS"],
         test="verify_screenspace", gpu="framegraph"),
    dict(id="godrays", name="God rays 径向体积光", roadmap="—", scope="Scene",
         panel="Engine ▸ Scene/Atmosphere",
         ui=["godrays."],
         env=["MYVK_GODRAYS", "MYVK_GODRAYS_STRENGTH"],
         test="verify_screenspace", gpu="post"),

    # ---------------- 环境 / 光照基础设施 ----------------
    dict(id="sky", name="天空盒 + 动态天空", roadmap="—", scope="Scene",
         panel="Engine ▸ Sky", ui=["sky."],
         env=["MYVK_SKY", "MYVK_SKY_ZENITH", "MYVK_SKY_GROUND",
              "MYVK_SKY_RES"],
         test="verify_ibl", gpu=None),
    dict(id="ibl", name="IBL（辐照度 / 预过滤 / BRDF LUT）", roadmap="—",
         scope="Scene", panel="Engine ▸ Sky", ui=["sky.ibl"],
         env=["MYVK_IBL", "MYVK_IBL_SAMPLES", "MYVK_PREFILTER_RES",
              "MYVK_PREFILTER_MIPS", "MYVK_IRRADIANCE_RES", "MYVK_BRDF_SAMPLES"],
         test="verify_ibl", gpu=None),
    dict(id="height_fog", name="解析式高度雾", roadmap="—", scope="Scene",
         panel="Engine ▸ Atmosphere", ui=["hfog."],
         env=["MYVK_FOG", "MYVK_FOG_DENSITY", "MYVK_FOG_FALLOFF"],
         test="verify_screenspace", gpu=None),

    # ---------------- 后处理 / 相机效果 ----------------
    dict(id="post_tonemap", name="色调映射 / Bloom / FXAA / 曝光", roadmap="—",
         scope="Engine", panel="Engine ▸ Post Processing",
         ui=["post."],
         env=["MYVK_FXAA", "MYVK_MSAA", "MYVK_MIPMAP", "MYVK_ANISO"],
         test="verify_fxaa", gpu="post"),
    dict(id="camera_effects",
         name="相机特效（DoF / 运动模糊 / 色差 / 暗角）", roadmap="—",
         scope="Camera", panel="Engine ▸ Camera Effects",
         ui=["dof."],
         env=["MYVK_DOF", "MYVK_DOF_FOCUS", "MYVK_DOF_APERTURE",
              "MYVK_DOF_RADIUS", "MYVK_MOTIONBLUR", "MYVK_MB_STRENGTH",
              "MYVK_MB_SAMPLES", "MYVK_MB_POSITION", "MYVK_MB_SIM_YAW",
              "MYVK_CHROMA",
              "MYVK_CHROMA_STRENGTH", "MYVK_VIGNETTE_STRENGTH",
              "MYVK_VIGNETTE_POWER", "MYVK_VIGNETTE_OFF"],
         test="verify_camfx", gpu="post"),

    # ---------------- 剔除 / 场景 ----------------
    dict(id="culling", name="视锥 / 簇 / 深度预通道剔除", roadmap="—",
         scope="Engine", panel="Engine ▸ Clustered Forward",
         ui=["cull.", "rp.clusterCull"],
         env=["MYVK_FRUSTUM_CULL", "MYVK_CLUSTER_CULL", "MYVK_DEPTH_PREPASS",
              "MYVK_MAX_LIGHTS_PER_CLUSTER", "MYVK_TILE_SIZE",
              "MYVK_CLUSTER_SLICES"],
         test="verify_frustum_cull", gpu="cluster"),
    dict(id="lod", name="LOD 选择", roadmap="—", scope="Engine",
         panel="Engine ▸ Rendering", ui=["lod."],
         env=["MYVK_LOD", "MYVK_LOD_BIAS", "MYVK_LOD_FORCE"],
         test="verify_lod", gpu=None),
    dict(id="instancing", name="GPU Instancing", roadmap="—", scope="Engine",
         panel="Engine ▸ Clustered Forward", ui=["rp.instancing"],
         env=["MYVK_INSTANCING", "MYVK_TEXSTREAM"],
         test="verify_instancing", gpu="forward"),
    dict(id="grid", name="视口栅格", roadmap="—", scope="Editor",
         panel="Engine ▸ Viewport grid", ui=["grid.minorStep"],
         env=["MYVK_GRID", "MYVK_LIGHT_GIZMOS"], test="verify_screenspace",
         gpu=None),
    dict(id="multi_camera", name="多相机 / RenderTarget", roadmap="—",
         scope="Camera", panel="Engine ▸ Cameras", ui=["View camera"],
         env=["MYVK_VIEW_CAM"], test="verify_camfx", gpu="offscreen"),
    dict(id="shader_runtime", name="着色器热重载 / 变体", roadmap="—",
         scope="Editor", panel="Preferences ▸ Shaders",
         ui=["Shader"],
         env=["MYVK_SHADER_HOTRELOAD", "MYVK_SHADER_VARIANTS",
              "MYVK_SHADER_FORCE_MASK"],
         test="verify_shader_hotreload", gpu=None),

    # ---------------- 游戏 UI / HUD（U0，docs/ui_hud_roadmap.md）----------------
    # C 组的 ui token 用的是**参数 id**：FeatureRegistry.cpp 也在
    # _collect_editor_sources() 的输入里（registry 是"面板长什么样"的
    # 元数据源），所以参数 id 本身就是"界面上点得到"的机器证据。
    dict(id="ui2", name="游戏 UI / HUD", roadmap="U0", scope="Engine",
         panel="Engine/Inspector ▸ UI",
         ui=["ui.hudInEditor", "ui.debugBounds"],
         env=["MYVK_UI", "MYVK_UI_HUD_IN_EDITOR", "MYVK_UI_SCALE",
              "MYVK_UI_DEBUG_BOUNDS", "MYVK_UI_FONT_SIZE"],
         test="verify_ui2", gpu=None),

    # ---------------- 二次元着色（A1/A5/A6，2026-10-26）----------------
    # ⚠ 这里只登记 A5 的**全局**灯光通道参数组。A1 的面部 SDF 与 A6 的色带
    #   是**材质级**字段（sdfShadowMap / sdfFaceShift / rampPath / rampEdge /
    #   rampSoftness / useCharacterLight），它们不走 env —— 落点是场景 JSON
    #   + Inspector 的 Toon/NPR 段，所以既没有 env 可登记，也不该进白名单
    #   （进白名单等于断言"用户不需要在界面上摸到"，而它们恰恰只能在界面上
    #   编辑）。C 组的 ui token 用参数 id 前缀，与上面对齐。
    dict(id="charlight", name="角色光通道（NPR 独立打光）", roadmap="A5",
         scope="Engine", panel="Engine ▸ Rendering",
         ui=["charlight."],
         env=["MYVK_CHARLIGHT", "MYVK_CHARLIGHT_INTENSITY",
              "MYVK_CHARLIGHT_AMBIENT", "MYVK_CHARLIGHT_COLOR",
              "MYVK_CHARLIGHT_FOLLOW"],
         test="verify_toon_shading", gpu="forward"),
    # ---------------- NPR 描边（A7 的前置件，2026-10-25）----------------
    # 描边参数是**渲染级**的（"项目画风"），不是逐物体属性 —— 所以它有
    # env，也有 UI（Engine ▸ Rendering 的 Outline 组由 FeatureUIGen 从
    # kParamsOutline 生成）。ui token 取参数 id 前缀 `outline.`：它出现在
    # FeatureRegistry.cpp 里，而 _collect_editor_sources() 把那份注册表也
    # 拼进去了（Engine 面板的控件就是它生成的，参数 id = "点得到"的证据）。
    dict(id="outline", name="NPR 描边（深度 + 法线边缘检测）", roadmap="A7",
         scope="Engine", panel="Engine ▸ Rendering ▸ Outline",
         ui=["outline."],
         env=["MYVK_OUTLINE", "MYVK_OUTLINE_WIDTH", "MYVK_OUTLINE_DEPTH",
              "MYVK_OUTLINE_NORMAL", "MYVK_OUTLINE_STRENGTH",
              "MYVK_OUTLINE_COLOR"],
         test="verify_outline", gpu="forward"),

    # ---------------- P0/P1 引擎成熟度（2026-11-12） ----------------
    # 这批特性与上面所有条目都不同：它们是**基础设施**（契约层 / 崩溃
    # 兜底 / 管线缓存 / 子分配 / 资产预算 / 脚本语言契约），没有也不会有
    # 专用 ImGui 面板。它们的用户入口是 P0 落地的**统一命令表**（命令面板
    # Ctrl+Shift+P 是 GUI 里真实可点的输入框，--agent 会话同源）。
    # 因此 `ui` 的 token 用命令 id 字符串 —— 它们必须在 editor/ 里能 grep
    # 到（AgentCommands.cpp 的注册块），命令被删掉时这条特性会红，
    # "面板点不到"的语义在命令面这里完全成立。E 组的 test 用
    # verify_engine_p0 / verify_engine_p1 真进程钉死这些命令的行为。
    #   engine_contract      契约层自检入口
    #   engine_health        崩溃兜底 / 设备丢失 / 日志健壮性 / 增量 Undo
    #   gpu_resource_health  PipelineCache / VMA / 资产预算与 GC
    #   script_contract      脚本语言契约（.vks / Lua 二义收敛）
    dict(id="engine_contract", name="能力契约层 / 在线会话", roadmap="P0",
         scope="Editor", panel="Diagnostics ▸ command palette (Ctrl+Shift+P)",
         ui=["command.list", "command.describe"],
         env=["MYVK_ENGINE_CMD_TEST"],
         test="verify_engine_p0", gpu=None),
    dict(id="engine_health", name="引擎健康（崩溃兜底 / 设备丢失 / 日志 / Undo）",
         roadmap="P1", scope="Editor",
         panel="Diagnostics ▸ editor.state / diagnose.deviceLoss",
         ui=["editor.state", "diagnose.deviceLoss", "diagnose.lastErrors"],
         env=["MYVK_P1_SELFTEST", "MYVK_CRASH_TEST", "MYVK_CRASH_DIR",
              "MYVK_LOG_FILE", "MYVK_LOG_LEVEL",
              "MYVK_DEVICE_LOST_SIMULATE", "MYVK_UNDO_SNAPSHOT"],
         test="verify_engine_p1", gpu=None),
    dict(id="gpu_resource_health", name="GPU 资源健康（管线缓存 / VMA / 资产预算）",
         roadmap="P1", scope="Editor",
         panel="Diagnostics ▸ asset.stats / asset.gc",
         ui=["asset.stats", "asset.gc"],
         env=["MYVK_PIPELINE_CACHE", "MYVK_PIPELINE_CACHE_PATH", "MYVK_VMA"],
         test="verify_engine_p1", gpu=None),
    dict(id="script_contract", name="脚本语言契约（.vks 权威 / Lua 目标态）",
         roadmap="P0-8", scope="Editor",
         panel="Diagnostics ▸ script.info",
         ui=["script.info"],
         env=["MYVK_LUA_BUDGET", "MYVK_GAME_DLL"],
         test="verify_engine_p0", gpu=None),
]

# ============================================================
# 环境变量白名单：**合法地**没有 UI 的那些
#
# 三类，都必须有理由：
#   ① 测试/自动化注入 —— 由脚本在启动时设，运行时不需要 UI
#   ② 路径/构建期 —— 启动参数语义
#   ③ 诊断 dump（`*_DBG`）—— 排查用，理想上应进 Debug 档，但不算欠账
#
# ⚠ 加进白名单 = 显式断言"这个开关用户不需要在界面上摸到"。
#   加之前先想清楚：它真的不需要吗？（`MYVK_MSAA` 就不该在白名单里）
# ============================================================
ALLOW_PREFIXES = (
    "MYVK_EDITOR_",     # ① 编辑器自动化注入（CAM/SCENE/SELECT/PLAY/SPACE…）
    # ① 运行时（G 系列）的开关。设计上与 `MYVK_EDITOR_` 完全对称：
    #    它们只在 **Game.exe** 里存在，而 Game.exe **没有界面**（M1 阶段
    #    连窗口 UI 都还没有，G15 才有游戏内 UI），所以"界面上摸不到"是
    #    它的本质而不是欠账。带前缀放行 = 新增一个运行时开关不必每次来
    #    白名单补一行，同时"裸 env 漏网"仍然会被抓住（例如有人写了个
    #    `MYVK_SCENE` 就没前缀了）。
    "MYVK_RUNTIME_",
    # 启动器的**测试初值**钩子（`MYVK_LAUNCHER_TEST_ROOT/NAME/RES/QUALITY/
    # CODE_EXTERNAL`）：四步向导仍然要一步不少地真点，它们只填初值。
    # 与 `MYVK_EDITOR_` 同一条理由 —— 被测对象是启动器窗口，不是这些变量。
    "MYVK_LAUNCHER_TEST_",
    # 脚本引擎的诊断/配额（`MYVK_VKS_TRACE` 追踪、`MYVK_VKS_QUOTA` 指令数
    # 上限）。用户面对的是 Scripts 面板（S5）与控制台 `script.*` 命令，
    # 这两条是"排查脚本死循环"时的 CI 钩子。
    "MYVK_VKS_",
)
ALLOW_EXACT = {
    # ① 测试 / CI 基础
    "MYVK_FRAMES", "MYVK_HIDE_UI", "MYVK_NO_WINDOW_SAVE", "MYVK_LOG_RECTS",
    "MYVK_VALIDATION", "MYVK_ENGINE_PANEL", "MYVK_EXTRA_VIEW",
    # ① `MYVK_RUNTIME=1`：运行时的 verbose 开关（每 60 帧一行 GAME-LOOP）。
    #    刻意**不**带下划线后缀（ship_roadmap 的验收条款就是按这个名字写的），
    #    所以它不能被上面的前缀规则吃掉，必须在这里显式登记。
    "MYVK_RUNTIME",
    # ① `MYVK_FIXED_DT=<秒>`：把每帧 dt 钉成常量，用于**确定性对照**
    #    （编辑器 Play 与 Game.exe 跑同一段固定步长序列，位置才能逐位比较，
    #    见 tools/verify_runtime_determinism.py）。纯测试钩子，同 `MYVK_FRAMES`。
    "MYVK_FIXED_DT",
    # `MYVK_UI_ASSET_DIR`：ui2 资产目录覆盖（开发期用）。正式包走 exeDir，
    # 这条只是"从别处跑二进制也能找到图集"的兜底 —— 纯测试/开发钩子。
    "MYVK_UI_ASSET_DIR",
    # `MYVK_LANG=zh|en`：运行时界面语言的**测试覆盖**（U7 验收条款点名的名字）。
    # 正规入口是 `--language` / game.json 的 `language`（RuntimeConfig 已解析），
    # 这条只是"不改配置文件也能 A/B 截图"的注入点 —— 与 `MYVK_FRAMES` 同类，
    # 所以刻意**不**改成 `MYVK_RUNTIME_*`（改了路线图的验收命令就跑不通）。
    "MYVK_LANG",
    # `MYVK_STARTUP_DELAY=1` 强制保留启动缓冲（正常启动本来就有 2s 缓冲，
    #  界面无开关；它只用来抵消 `MYVK_NO_WINDOW_SAVE` 顺带跳过缓冲的副作用，
    #  让 `verify_startup_show` 可测且不写 imgui.ini）→ 纯测试钩子，同 `MYVK_FRAMES`。
    "MYVK_STARTUP_DELAY",
    # `MYVK_DLG_AUTO=<秒>`：每 N 秒自动按一次空格推进对话（0 / 不设 = 关）。
    # 只在 `tools/verify_dialogue.py` 的"自动推进"用例里用 —— 没有它就得往
    # 窗口里注入按键才能跑完一段台词，而那个用例本身**不是**在测按键
    # （按键单独有一个用例）。属于"测试注入"，同 `MYVK_FIXED_DT`。
    # ⚠ 刻意**不**改成 `MYVK_RUNTIME_*`：它消费的是"玩家按键"这条真实链路，
    #   带上前缀会让人以为它是运行时的正式开关（正式开关该有 UI），
    #   而玩家侧真正的自动播放（跳过整段 / 快进）还没做 —— 见
    #   `docs/dialogue.md` 第 9 节"现在还不能做的"。
    "MYVK_DLG_AUTO",
    # ① 测试钩子：为了构造确定性对照而存在的"注入点"，
    #    源码里明确写着"正常使用不设即无影响" → 不需要 UI。
    "MYVK_FG_SUN_UV",
    # ③ `MYVK_HOSTCAPS=1`：启动时把**宿主能力矩阵**打进日志
    #    （`HOSTCAP host=<runtime|editor> name=… installed=…`）。它是
    #    `tools/verify_hostcaps.py` 的唯一数据源 —— 两个宿主各起一次进程、
    #    逐行 diff，差异必须落在登记白名单里。用户面对的是脚本本身
    #    （能力差集会让剧本在编辑器里报 "not available in this host"），
    #    这个变量只把"装了哪些回调"变成可查询的事实，不改变任何行为。
    #    同 `MYVK_FRAMES` / `MYVK_LOG_RECTS`。
    "MYVK_HOSTCAPS",
    # ① `MYVK_FOLIAGE_WIND_TIME=<秒>`：把风场时钟**钉死**（2026-12-11）。
    #    风是时间的函数，"风开 / 风关"两轮截图之间树本来就在动，逐像素判据
    #    （"石头一个像素都不许变"）会被时间噪声淹没。冻结时钟之后两轮之间
    #    没有任何噪声源 —— 纯验证钩子，界面上不存在也不该存在（用户想停风
    #    用的是 `foliage.wind.enabled`，那个有 UI）。同 `MYVK_FIXED_DT`。
    "MYVK_FOLIAGE_WIND_TIME",
    # ① `MYVK_GRASS_TIME=<秒>`：把**草通道**的风相位钉死（2026-12-13）。
    #    与 MYVK_FOLIAGE_WIND_TIME 是两个时钟（一个走 FrameUBO、一个走
    #    GrassGpuPass 的 push），做 A/B 时两个都得冻。纯验证钩子，界面上
    #    不存在也不该存在（用户想停风用 `foliage.wind.enabled`）。
    "MYVK_GRASS_TIME",
    # ① 物理（PHYS-1，2026-10-16）：
    #    · `MYVK_PHYS`      只是覆盖**场景里的开关**做 A/B（源码原话：
    #      "场景里的开关是权威；MYVK_PHYS=0/1 只是给自动化做 A/B 的强制覆盖"）
    #      —— 用户要碰的那个开关在 Inspector ▸ Physics ▸ `Simulate Physics`，
    #      有 UI，所以这里放行的是"覆盖手段"，不是"唯一入口"。
    #    · `MYVK_PHYS_TEST` 是**无窗口无 Vulkan** 的自检入口（editor/main.cpp
    #      在 app.run() 前就 return）—— 纯 CI/测试用，界面上不存在也不该存在。
    #      与 `MYVK_FRAMES` 同类。
    "MYVK_PHYS", "MYVK_PHYS_TEST",
    # ② E03 设置层级（2026-10-17）：
    #    · `MYVK_RENDER_SETTINGS` / `MYVK_RENDER_PREFS` 是**路径覆盖**，
    #      不是功能开关 —— 用户改设置靠的是 Engine 面板的
    #      `Export current` / `Reload from disk`（editor/EditorApp.cpp
    #      的 drawEngineSettingsIO），文件默认落在 `config/render.json`。
    #      这两个变量只给"自动化把文件指到临时目录"用（同 `MYVK_EDITOR_LAYOUT`）。
    #    · `MYVK_RENDER_SETTINGS_TEST` 是无窗口无 Vulkan 的自检入口
    #      （editor/main.cpp 在 app.run() 前就 return），与 `MYVK_PHYS_TEST`
    #      同类：CI 专用，界面上不存在也不该存在。
    "MYVK_RENDER_SETTINGS", "MYVK_RENDER_PREFS", "MYVK_RENDER_SETTINGS_TEST",
    # ① 骨骼动画自检（角色链 A0-3/A0-5，2026-10-18）：
    #    `MYVK_ANIM_TEST` 是**无窗口无 Vulkan** 的自检入口（editor/main.cpp
    #    在 app.run() 前就 return），与 `MYVK_PHYS_TEST` 同类：CI 专用，
    #    界面上不存在也不该存在。用户面对的动画开关在
    #    Inspector ▸ Animation（clip / 时间轴 / Loop / Playing），有 UI。
    "MYVK_ANIM_TEST",
    # ① 游戏 UI 自检（U0，2026-10-18）：`MYVK_UI2_TEST` 是无窗口无 Vulkan
    #    的自检入口（editor/main.cpp 在 app.run() 前就 return），与
    #    `MYVK_ANIM_TEST` / `MYVK_PHYS_TEST` 同类：CI 专用，界面上不存在
    #    也不该存在。用户面对的 UI 开关是 Engine/Inspector ▸ UI 的
    #    `ui.enabled` / `ui.hudInEditor`（有 UI 面）。
    "MYVK_UI2_TEST",
    # ① 自检套件的枚举标签（2026-11-22 补齐）：下面三条出现在
    #    editor/main.cpp 的 kSelftestSuites 表里，字段注释写得很清楚 ——
    #    "保留的等价 env 钩子，仅供枚举展示"。它们是 `--selftest=<suite>`
    #    的说明性别名，main.cpp 并不会 getenv 它们（真正入口是 argv），
    #    与 MYVK_PHYS_TEST / MYVK_ANIM_TEST 同类：CI 专用，界面上不存在
    #    也不该存在。用户面对的入口分别是过场向导、毛发面板、视口手势。
    "MYVK_CUT_RECIPE_TEST", "MYVK_HAIR_FUR_TEST", "MYVK_GESTURE_TEST",
    # ① 水体频谱链路 A/B 开关（2026-11-20）：`MYVK_WATER_SPECTRUM=0`
    #    整条关掉新链路，只给 verify_water_optics.py 做开关前后像素差对照。
    #    默认开启，正式入口是 Inspector ▸ Water ▸ Wind Speed（风速 9m/s，
    #    有 UI 面）。放行的是"给自动化做 A/B 的覆盖手段"，与 MYVK_PHYS 同类。
    "MYVK_WATER_SPECTRUM",
    # ② 路径 / 构建期
    "MYVK_ASSET_DIR", "MYVK_CONTENT_DIR", "MYVK_SHADER_DIR",
    "MYVK_CHARACTER_MODEL",
    # ③ 启动器（2026-10-19）：
    #    · `MYVK_LAUNCHER_PAGE` —— 自动化从哪一页开始（向导第几步 / 主界面）。
    #      纯测试钩子：正常使用总是从 Idle 页开始。
    #    · `MYVK_LAUNCHER_RECENT` —— 最近列表文件的**路径覆盖**（同
    #      `MYVK_RENDER_SETTINGS`）：用户改不了"最近工程存哪"，那是
    #      `%LOCALAPPDATA%/Venn/launcher/recent.json`，不需要界面开关。
    #    · `MYVK_TEMPLATE_DIR` —— 模板目录覆盖（开发期从别处跑二进制）。
    "MYVK_LAUNCHER_PAGE", "MYVK_LAUNCHER_RECENT", "MYVK_TEMPLATE_DIR",
    # ③ 无窗口自检入口（与 `MYVK_PHYS_TEST` / `MYVK_ANIM_TEST` 同类）：
    #    `MYVK_PROJECT_TEST` = 工程层 112 条；`MYVK_QUALITY_TEST` = E26 的
    #    15 条档位表断言。都在 app.run() 之前 return，界面上不存在。
    "MYVK_PROJECT_TEST", "MYVK_QUALITY_TEST",
    # ① 2026-10-27 补：一批"只在自动化 / 自检 / 日志探针里"的变量。
    #    它们此前一直没登记，`check_feature_surface` 的 D 组因此长期红着
    #    21 条 —— 而闸门红着就等于"新特性有没有 UI 面"这件事没人查。
    #    · 无窗口自检入口（app.run() 前 return，界面不存在也不该存在）：
    "MYVK_ASSET_TEST", "MYVK_ASSET_TEST_MODEL",   # 离线资产链（AssetSelfTest）
    "MYVK_LAYOUT_TEST",                            # 布局树 97 条（E29-1~3）
    "MYVK_MULTISELECT_TEST",                       # 多选批量编辑（#316）
    #    · 脚本侧的输入（只在 tools/*.py 里出现，引擎根本不读 —— 扫到它们
    #      是因为扫描范围包含 tools/）：`MYVK_SCENE` 给 verify_template_scene
    #      指场景，`MYVK_ASSET_ROOT` 给 verify_morph 指资产根。
    "MYVK_SCENE", "MYVK_ASSET_ROOT",
    #    · 自动化构造现场的注入点（正常使用不设即无影响）：
    "MYVK_EDITMODE",              # 启动即进该编辑模式（正式入口 = 模式栏/快捷键）
    "MYVK_LANDSCAPE_AUTOCREATE",  # 第 30 帧在空场景里建一片默认地形
    "MYVK_MATERIAL_NO_MIRROR",    # 临时工程跑时关掉"回写源目录"
    "MYVK_LOD_OFF",               # 强制全走第 0 级 LOD（A/B 对照）
    #    · 路径 / 来源覆盖（同 `MYVK_RENDER_SETTINGS`）：
    "MYVK_MATERIAL_SOURCE",       # 材质导入时"源目录在哪"
    #    · 日志探针（只打日志、不改行为）：
    "MYVK_LOG_DT",                # 逐帧时基（_probe_frame_dt.py 读它）
    "MYVK_LOG_SCRIPT_PRINT",      # 把脚本 print 同时抄进引擎日志
    #    · `MYVK_VSYNC`：RunMode 的重点是"显式指定"这一分支（量 GPU 峰值 /
    #      延迟时强制不锁）。正式入口是渲染设置文件的 vsync 字段，编辑器里
    #      没有复选框 —— 所以它**不是**欠账，而是"命令行式的显式覆盖"。
    "MYVK_VSYNC",
    # ① 2026-10-28 补：G29-b / 植被第二轮 / J5 留下的**登记欠账**。
    #    这几条一直是"D 组红着 7 条"的状态，红着的闸门等于没有闸门 ——
    #    这次补上不是因为它们"变正式了"，而是为了让 D 组重新成为有效判据。
    #    · `MYVK_ASSET_CACHE` —— pak 落盘缓存的**根目录覆盖**（同
    #      `MYVK_RENDER_SETTINGS`）。正式行为是 `%LOCALAPPDATA%\Venn\assetcache`，
    #      玩家不该也不能选；它只给用例"从空缓存开始跑"。
    "MYVK_ASSET_CACHE",
    #    · `MYVK_FOLIAGE_{KIND,MESH,OFFSET,ROT,SCALE}` —— 植被面板的
    #      **自动化注入点**。正式的入口全在 Foliage 面板上（类型下拉 /
    #      网格槽 / 三个区间滑条，见 `docs/foliage_mesh_2026-10-28.md`），
    #      这几条只是让 `verify_foliage_mesh` 不用鼠标也能把参数设到位。
    "MYVK_FOLIAGE_KIND", "MYVK_FOLIAGE_MESH", "MYVK_FOLIAGE_OFFSET",
    "MYVK_FOLIAGE_ROT", "MYVK_FOLIAGE_SCALE",
    #    · `MYVK_JOINT_GIZMOS=1` —— 关节面板的**可视化**开关（连杆/枢轴球）。
    #      正式入口是 Inspector ▸ Joint 页签上的复选框；这条给
    #      `verify_joints` 做"开了才有 / 关了就没了"的对照。
    "MYVK_JOINT_GIZMOS",
    #    · `MYVK_CHARACTER_WINDOW=1` —— 启动即打开角色详情窗口（Persona）。
    #      正式入口是"右键视口 → Add → Player"，而 Pose Mode 的验收跟
    #      "有没有先加过一个玩家"无关，脚本不该为开个窗口去点菜单。
    #      （2026-10-29 补登记：这是 R8 / Pose Mode 留下的欠账，D 组一直红着。）
    "MYVK_CHARACTER_WINDOW",
    # ① 2026-10-31 补：又是三条"只存在于自检 / 日志 / 注入"的变量。
    #    和上一批同一个理由 —— D 组红着的时候，"新特性有没有 UI 面"这件事
    #    就没人查了。
    #    · `MYVK_ANIMCLIP_LOG=1` —— `TransformClip` 的逐帧日志探针，只打
    #      日志不改行为（`docs/script_api.md` 里那组 `CLIP-SAMPLE` 断言靠它）。
    #    · `MYVK_CAMERA_TEST=1` —— 运镜自检的**无窗口无 Vulkan** 入口
    #      （`--selftest cameramove` 的 env 形态），与 `MYVK_ANIM_TEST` 同类。
    #      用户面对的运镜开关是 Cinematography 面板与时间轴第三轨。
    #    · `MYVK_DLG_VOICE_FAKE=<秒>` —— 对话语音时长的**伪造注入**。正式
    #      入口是对话资产的 `voice` 字段；没有它就没法在没有音频设备的 CI
    #      上测"语音播完 → 自动推进"那条分支（同 `MYVK_DLG_AUTO`）。
    "MYVK_ANIMCLIP_LOG", "MYVK_CAMERA_TEST", "MYVK_DLG_VOICE_FAKE",
    # ② 2026-11-01（B6 表情）：`MYVK_EXPR_LOG=1` —— 自动眨眼的逐次日志探针
    #    （`EXPR-BLINK name=... count=...`）。它**只打日志、不改行为**，默认
    #    关（一个静态 bool，零开销）。没有它就测不了"自动眨眼真的在发生"：
    #    `EXPR-STATE` 只在手动敲命令时打一条，而眨眼是每 4 秒一次的背景行为。
    #    用户面对的开关是 Inspector 的 Blink 复选框与间隔（`INS-EXPR-BLINK`）。
    "MYVK_EXPR_LOG",
    # ③ 2026-11-02：11-01 的天空面板漏登记的 7 条 `MYVK_SKY_*`。
    #    它们全都是**同一块能力的自动化入口**：把 `SkyParams` 从外部灌进去，
    #    好在无窗口 / 无美术的情况下复现"某一天的天空"。用户面对的正式入口
    #    是 Sky & Atmosphere 面板（`SKY-PRESET-*` 四套预设 + 折叠段滑条）。
    #    ⚠ 这类"面板做了、env 却忘了登记"的漏网只有这道闸门能查出来 ——
    #      而它红着的时候，所有人都不查"新特性有没有 UI 面"了（见 ① 的注释）。
    "MYVK_SKY_CLOUD", "MYVK_SKY_CLOUD_COLOR", "MYVK_SKY_CLOUD_SCALE",
    "MYVK_SKY_HORIZON", "MYVK_SKY_PRESET", "MYVK_SKY_STAR", "MYVK_SKY_SUN",

    # ---------------- P1 清欠（2026-11-12，28 条 D 组清零的另一半） -------
    # P0/P1 落地的**基础设施** env 分两类登记：有运行时状态可查 / 可在
    # 命令面操作的 12 条进了 FEATURES（engine_contract / engine_health /
    # gpu_resource_health / script_contract）；下面 15 条是纯测试注入、
    # 构建期工具或离线自检，用户界面上不存在也不该存在，逐条写明理由：
    "MYVK_ANIM_P2_DEBUG",    # 动画 P2 调试注入（自动化会话里灌参数/触发器）
    "MYVK_ANIM_P2_PARAM",    # 同上（verify_p2_animation.py 的注入手段）
    "MYVK_ANIM_P2_TRIGGER",  # 同上
    "MYVK_ANIM_P3_CACHE",    # 动画 P3 pose 缓存 A/B（bench 用；交互入口是 setter）
    "MYVK_ANIM_P3_LOD",      # 动画 P3 LOD A/B（同上）
    "MYVK_ANIM_P3_MEASURE",  # P3 100 角色性能采集（bench_anim_scale.py）
    "MYVK_ANIM_P3_PARALLEL", # P3 并行采样 A/B
    "MYVK_ANIM_P3_THREADS",  # P3 worker 数（bench）
    "MYVK_GAMECODE_KEEP",    # 工程代码生成的调试钩子（保留生成物不编译）
    "MYVK_GAMECODE_RAWENV",  # 工程代码生成：把环境变量原样抄进 Game.cpp
    "MYVK_MANNEQUIN",        # UE 骨表导出目标（构建期工具，无界面语义）
    "MYVK_MANNEQUIN_EMIT",   # 同上：生成 MannequinMap 表的开关
    "MYVK_MANNEQUIN_TEST",   # 无窗口纯 CPU 自检入口（同 MYVK_PHYS_TEST）
    "MYVK_SHOT_SELECT",      # 截图脚本 tools/_shot_fullwin.py 的选择器
    "MYVK_VIEWRIG_TEST",     # 无窗口纯 CPU 自检入口（同上）

    # ---------------- P2 清欠（2026-11-13）-------------------------------
    # 成熟度审视 P2 的九模块纯 CPU 自检入口：CTest `engine.p2_selftest`
    # 与 tools/verify_engine_p2.py 用；不开窗、不建 Vulkan、不改运行时
    # 行为，UI 上不存在也不该存在。net.info 的 loopbackSelfTest 提示串
    # 与 EngineP2SelfTest.h 的注释也会让它被扫到，所以按名称整条豁免。
    "MYVK_P2_SELFTEST",

    # ---------------- P3 清欠（2026-11-13）-------------------------------
    # 成熟度审视 P3 的七模块纯 CPU 自检入口：CTest `engine.p3_selftest`
    # 与 tools/verify_engine_p3.py 用；不开窗、不建 Vulkan、不改运行时
    # 行为。p3.scope / *.info 命令的说明串与 EngineP3SelfTest.h 的注释
    # 也会让这个 env 名被扫到，所以按名称整条豁免（与 P2 同一口径）。
    "MYVK_P3_SELFTEST",

    # ---------------- P-17 修复配套（2026-11-14）-------------------------
    # `MYVK_PROGRESS_PATH` 是 tools/run_regression.py 的**纯测试路径覆盖**：
    # 让 `--self-test` 的真子进程把断点进度文件指向临时目录，从造出「没有
    # progress 时 --resume-from 只跑断点之后」这个场景，同时不碰真实进度。
    # 引擎根本不读它；正常使用的路径固定为 `_venn_verify/_regression/
    # _progress.json`。与 `MYVK_RENDER_SETTINGS`（路径覆盖）同一口径。
    # ⚠ 2026-11-16 全量回归实测：漏登记这一条会让 `verify_engine_p1/p2/p3`
    #    的 C/⑤、B/⑨「特性闸门 PASS」各红 1 条 —— 是这次修 P-17 自己带出来的
    #    回归，不是引擎功能问题。登记后三例单跑复筛通过。
    "MYVK_PROGRESS_PATH",
    # UI 架构 P1（2026-11-17）：两个纯 CPU 自检套件的 env 别名，只出现在
    # `--list-selftests` 的展示表里；正规入口是 `--selftest=<suite>`。
    "MYVK_COMPONENT_SCHEMA_TEST",
    "MYVK_SETTINGS_TEST",
    # 材质编辑器 P0 的 GUI 验收注入口：与 ContentBrowser 双击 .vmat
    # 走同一个 requestMaterialGraph()，不是用户可配置项，不进 Preferences。
    "MYVK_MATGRAPH_OPEN",
    # 材质编辑器 P1 的 opt-in 编辑开关与 GUI 验收注入口。两者都不是
    # 用户可配置项，正式入口是面板里的「Enable editing」复选框与
    # ContentBrowser 双击，故走白名单而非 FEATURES 离线表（E 组要求
    # test= 指向 DEFAULT，而专项按纪律不进 196 例）。
    "MYVK_MATERIAL_GRAPH",
    "MYVK_MATGRAPH_P1_AUTO",
    # 材质编辑器 P2 / Unit-1 的 opt-in 运算节点开关：不是用户可配置项，
    # 正式入口是面板开关；专项脚本以新进程设 env=1 覆盖分派路径。
    "MYVK_MATERIAL_GRAPH_P2",
    # P1-② 单一 profile 的内部路径重定向。engine/ui 不能反向 include
    # editor/，所以由 SettingsRegistry 注入 env；用户的入口是 `--profile`，
    # 这个变量本身不是可配置项，不该出现在 Preferences 里。
    "MYVK_IMGUI_INI",
}
# ③ 诊断 dump（`*_DBG`）。`*_DUMP` 同义：只打日志、不改行为，
#    与 `MYVK_PHYS_DUMP=<N>`（每 N 帧一行 `PHYS-BODY`）是同一类。
ALLOW_SUFFIX = ("_DBG", "_DUMP")

# C 组：这几种 scope 的"没有 UI"算 **FAIL**（用户直接面对的）
# 其余（Editor 内部工具类）算 **WARN**，不阻塞。
FAIL_SCOPES = {"Engine", "Scene", "Object", "Camera"}

# ============================================================
# 检查实现
# ============================================================


def _read(path):
    try:
        with open(path, "r", encoding="utf-8", errors="replace") as f:
            return f.read()
    except OSError:
        return ""


def _collect_editor_sources():
    """editor/ 下所有 .cpp/.h 的内容拼一起，供 token grep。

    E09 之后还拼上 FeatureRegistry.cpp：Engine 面板的控件由 FeatureUIGen
    从注册表生成，所以"注册表里登记了参数 id"本身就是 UI 存在的凭据
    （ui token 可以写 "ssr." 这种参数 id 前缀）。
    """
    parts = []
    for root, _dirs, files in os.walk(EDITOR_DIR):
        for fn in files:
            if fn.endswith((".cpp", ".h")):
                parts.append(_read(os.path.join(root, fn)))
    parts.append(_read(FEATURE_REGISTRY_SRC))
    return "\n".join(parts)


def _collect_registered_envs():
    """登记表里声明过的全部 env（去 MYVK_ 前缀统一成带前缀形式）。"""
    out = set()
    for f in FEATURES:
        for e in f.get("env") or ():
            out.add(e if e.startswith("MYVK_") else "MYVK_" + e)
    return out


def _scan_repo_envs():
    """扫全仓真实用到的 MYVK_*（源码 + 着色器 + 工具）。

    ⚠ 过滤掉以下划线下标结尾的名字：那是注释/文档里的**通配符写法**
      （如 `MYVK_VFOG_*`），不是真实变量，否则会被误判成"裸 env 漏网"。
    """
    pat = re.compile(r"MYVK_[A-Z_0-9]+")
    found = {}
    # ⚠ 必须排除**本文件自己**：它的登记表里写了一堆 env 名字，
    #   扫进去会让"每个 env 都出现在仓库里"，G 组（陈旧登记）永远无法报红。
    me = os.path.relpath(os.path.abspath(__file__), ROOT).replace("\\", "/")
    for sub in ("engine", "editor", "assets", "tools"):
        base = os.path.join(ROOT, sub)
        for root, _dirs, files in os.walk(base):
            for fn in files:
                if not fn.endswith((".cpp", ".h", ".frag", ".vert", ".comp",
                                    ".glsl", ".py", ".json")):
                    continue
                p = os.path.join(root, fn)
                rel = os.path.relpath(p, ROOT).replace("\\", "/")
                if rel == me:
                    continue
                for m in pat.findall(_read(p)):
                    if m.endswith("_"):
                        continue        # 通配符写法（`MYVK_XXX_*`），跳过
                    found.setdefault(m, set()).add(rel)
    return found


def _registry_envs():
    """FeatureRegistry.cpp 里登记过的全部 env（运行时 SSOT）。

    E01 之前这里返回空集 —— 那时还没有注册表，H 组会自动跳过。
    """
    src = _read(FEATURE_REGISTRY_SRC)
    if not src:
        return set()
    return set(re.findall(r'"(MYVK_[A-Z0-9_]+)"', src))


def _regression_cases():
    src = _read(REG_SRC)
    m = re.search(r"^DEFAULT\s*=\s*\[(.*?)^\]", src, re.S | re.M)
    if not m:
        return set()
    return set(re.findall(r'"([^"]+)"', m.group(1)))


def _gpu_sections():
    src = _read(TIMER_SRC)
    m = re.search(r"kNames\[kSectionCount\]\s*=\s*\{(.*?)\}", src, re.S)
    if not m:
        return set()
    return set(re.findall(r'"([^"]+)"', m.group(1)))


def main():
    ap = argparse.ArgumentParser(description="特性↔UI 覆盖自检")
    ap.add_argument("-v", "--verbose", action="store_true",
                    help="打印通过的项")
    ap.add_argument("--coverage", action="store_true",
                    help="只打覆盖率表")
    args = ap.parse_args()

    ed_src = _collect_editor_sources()
    reg_cases = _regression_cases()
    gpu_secs = _gpu_sections()
    registered = _collect_registered_envs()
    repo_envs = _scan_repo_envs()

    fails, warns, oks = [], [], []

    # ---------------- A/B/C：逐特性 ----------------
    missing_ui, bad_field, no_doc = [], [], []
    for f in FEATURES:
        fid = f["id"]
        # A：字段完整
        for key in ("id", "name", "roadmap", "panel"):
            if not f.get(key):
                bad_field.append("%s.%s 为空" % (fid, key))
        # B：文档（panel 里必须给出可读的分区描述 ≥ 6 字符）
        if len(f.get("panel") or "") < 6:
            no_doc.append(fid)
        # C：UI 存在性 ★
        toks = f.get("ui") or []
        if not toks:
            missing_ui.append(f)
        else:
            hit = [t for t in toks if t in ed_src]
            if not hit:
                missing_ui.append(f)
            else:
                oks.append("C %-16s UI 证据: %s" % (fid, ", ".join(hit)))

    for m in missing_ui:
        msg = "%-16s %-28s 面板=%s" % (m["id"], m["name"], m["panel"])
        if m.get("scope") in FAIL_SCOPES:
            fails.append("C 无 UI 面: " + msg)
        else:
            warns.append("C 无 UI 面(编辑器内部工具): " + msg)

    for b in bad_field:
        fails.append("A 登记字段不完整: " + b)
    for d in no_doc:
        warns.append("B 面板/分区描述过短: " + d)

    # ---------------- D：裸 env 漏网 ----------------
    # ⚠ 计数必须用**集合差**，不能用 len(reg) + len(allow) 做减法 ——
    #   两类会重叠（同一个变量既可能被登记、又可能命中白名单前缀），
    #   相减会算出负数。下面三个集合两两不相交。
    reg_set = {e for e in repo_envs if e in registered}
    allow_set = {e for e in repo_envs
                 if e.startswith(ALLOW_PREFIXES) or e in ALLOW_EXACT
                 or e.endswith(ALLOW_SUFFIX)}
    diag_set = {e for e in allow_set if e.endswith(ALLOW_SUFFIX)}

    orphans = []
    for env, where in sorted(repo_envs.items()):
        if env in reg_set or env in allow_set:
            continue
        orphans.append((env, sorted(where)))
    for env, where in orphans:
        fails.append("D 裸 env 未登记: %-28s %s" % (env, ", ".join(where[:2])))
    for env in sorted(diag_set):
        warns.append("D 诊断项未登记(建议进 Debug 档): " + env)

    # ---------------- G：登记了但仓库里不存在的 env（陈旧登记）----------------
    for f in FEATURES:
        for e in f.get("env") or ():
            full = e if e.startswith("MYVK_") else "MYVK_" + e
            if full not in repo_envs:
                warns.append("G 登记了但仓库中不存在（陈旧登记）: %s → %s"
                             % (f["id"], full))

    # ---------------- H：注册表接管度（E01 迁移进度）----------------
    # ⚠ 这是**进度表**而不是失败项：E01 明确只搬"构造函数 + 后处理"两处，
    #   剩下的（MSAA / 环境烘焙分辨率 / 分簇参数…）都存在函数内的局部
    #   变量里，要先提升成成员才能绑进注册表 —— 那是 E10 / E17 的工作。
    #   所以这里只报数、不判 FAIL，但报出来的每一条就是 E10 的输入。
    reg_envs = _registry_envs()
    not_migrated = []
    have_registry = bool(reg_envs)
    if have_registry:
        for f in FEATURES:
            for e in f.get("env") or ():
                full = e if e.startswith("MYVK_") else "MYVK_" + e
                if full not in reg_envs:
                    not_migrated.append((f["id"], full))

    # ---------------- E：回归保护 ----------------
    for f in FEATURES:
        t = f.get("test")
        if not t:
            warns.append("E 未指定回归用例: " + f["id"])
        elif t not in reg_cases:
            fails.append("E 回归用例不在 DEFAULT 里: %-16s → %s" % (f["id"], t))
        else:
            oks.append("E %-16s 回归用例 %s ✓" % (f["id"], t))

    # ---------------- F：GPU 成本可见 ----------------
    for f in FEATURES:
        g = f.get("gpu")
        if g and g not in gpu_secs:
            fails.append("F GPU 段名不存在: %-16s → %s（GpuTimer 段名表里没有）"
                         % (f["id"], g))
        elif g:
            oks.append("F %-16s GPU 段 %s ✓" % (f["id"], g))

    # ---------------- 覆盖率表 ----------------
    total = len(FEATURES)
    with_ui = total - len(missing_ui)
    env_total = len(repo_envs)
    env_orphan = len(orphans)

    print("=" * 72)
    print("特性 ↔ UI 覆盖  ·  docs/editor_architecture.md 第 9 节")
    print("=" * 72)
    print("特性总数            : %d" % total)
    print("有 UI 面            : %d  (%.0f%%)" % (with_ui, 100.0 * with_ui / total))
    print("无 UI 面            : %d  ← E1 阶段要清零" % len(missing_ui))
    print("-" * 72)
    print("环境变量总数        : %d" % env_total)
    print("已登记（有 UI/归属）: %d" % len(reg_set))
    print("白名单（测试/路径/诊断）: %d" % len(allow_set))
    print("裸 env 漏网         : %d  ← 必须清零" % env_orphan)
    print("=" * 72)
    if have_registry:
        declared = {e if e.startswith("MYVK_") else "MYVK_" + e
                    for f in FEATURES for e in (f.get("env") or ())}
        taken = len(declared) - len(not_migrated)
        print("注册表已接管的 env  : %d / %d  (%.0f%%)  ← FeatureRegistry.cpp"
              % (taken, len(declared),
                 100.0 * taken / len(declared) if declared else 0.0))
        print("尚未接管（只剩 env）: %d  → E10 / E17 的输入" % len(not_migrated))
    else:
        print("注册表              : 未落地（H 组跳过）")
    print("=" * 72)
    print("⚠ 粒度说明：本检查是**特性级**（这个特性在编辑器里有没有入口）。")
    print("  '有 UI 面' 不等于'每个参数都有 UI' —— 例如天空盒有开关、")
    print("  但天顶色/分辨率可能仍只有 env。参数级覆盖要等 FeatureRegistry")
    print("  落地后按 ParamDesc 逐项校验（架构文档 9.2 节）。")

    if not_migrated and (args.verbose or args.coverage):
        print("\n【尚未接管的 env（H 组）】—— 只有环境变量能设，注册表还没有它的位置：")
        by_feature = {}
        for fid, env in not_migrated:
            by_feature.setdefault(fid, []).append(env)
        for fid in sorted(by_feature):
            print("  %-16s %s" % (fid, ", ".join(sorted(by_feature[fid]))))

    if missing_ui and not args.coverage:
        print("\n【无 UI 面的特性】—— 用户/美术在编辑器里点不到：")
        for m in missing_ui:
            tag = "FAIL" if m.get("scope") in FAIL_SCOPES else "warn"
            print("  [%s] %-16s %-30s 应落在: %s"
                  % (tag, m["id"], m["name"], m["panel"]))
        print("\n  ⚠ 处置：要么补 UI（推荐，见架构文档第 11 节的补全清单），")
        print("          要么把该特性的 role 降级并在登记表里写明理由。")

    if args.verbose:
        print("\n【通过项】")
        for o in oks:
            print("  " + o)

    if warns and not args.coverage:
        print("\n【警告 %d 条】" % len(warns))
        for w in warns:
            print("  " + w)

    if fails:
        print("\n【失败 %d 条】" % len(fails))
        for x in fails:
            print("  " + x)
        print("\n结果: FAIL")
        return 1

    print("\n结果: PASS（%d 个特性全部有 UI 面；无裸 env 漏网）" % total)
    return 0


if __name__ == "__main__":
    sys.exit(main())
