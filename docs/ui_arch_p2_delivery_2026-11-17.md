# UI 架构 P2 交付：设计系统 token / 字体闭环 / 多视口探测 / 焦点序 / 对比度量化

> 日期：2026-11-17
> 前序：`docs/ui_arch_p1_delivery_2026-11-17.md`（UI 架构 P0/P1 已交付）
> 范围来源：上一轮「UI 设计与面板布局改进余地」分析的 **UI 架构 P2** 原始清单，
> **不是** `docs/engine_optimization_plan_2026-11-17.md` §4 的「回归改进 P2」
> （真候选复筛 / 结果分档 / DPI 平台 SKIP），也不是动画平台 P0~P3。

---

## 1 · P2 原始清单与裁定

| 原始项 | 本轮裁定 |
| --- | --- |
| 设计系统度量 token 化 | ✅ 落地（§2.1）：度量表驱动 + 默认档 13 个基线锚点钉死，零视觉变化 |
| 字体与本地化闭环 | ✅ 落地（§2.2）：补齐图集真红 + 秒级 CI 闸门；多页图集未做（单页利用率 74.1%，未触上限） |
| 多显示器 viewports | ⚠ **配置层 + 能力探测**（§2.3）：当前 ImGui 分支没有多视口 API，按 P0 纪律不换分支，如实报告不支持并回落关闭 |
| Tab 序与焦点环 | ⚠ **数据层 + 自检**（§2.4）：默认保持 ImGui 声明序；逐面板 Tab 拦截会改 `NAV-*` 序列，顺延 |
| 对比度 ≥4.5 | ✅ 量化闸门（§2.5）：WCAG 2.1 公式 + 全主题测量；**不改任何现有颜色**，19 处低对比如实暴露 |

**共同纪律**：默认行为逐位不变；所有新能力 opt-in；不改任何 `verify_*.py` 判据；
不改 196 例 `DEFAULT`；不启动全量 `--all`。

---

## 2 · 五项交付

### 2.1 度量 token 化（默认零视觉变化）

新增 **`engine/ui/UiMetrics.h`**（header-only）：

- `MetricTokens` 收拢 `applyBaseMetrics()` 原先写死的
  windowPad / framePad / ItemSpacing / ItemInnerSpacing / CellPadding /
  IndentSpacing / ScrollbarSize / GrabMinSize / SeparatorTextPadding 等。
- 三档：`Default`（= 改造前逐字原值）/ `Compact` / `Comfortable`。
- `ImGuiTheme.cpp::applyBaseMetrics()` 改为 `metricTokens(currentDensity())` 表驱动。
- `runMetricsSelfTest()` 的 A 组把 **13 个默认档数字钉死**，任何「顺手调间距」
  立刻红；B 组验档位单调性；C 组验名字解析与未知值回落。
- opt-in：`MYVK_EDITOR_UI_DENSITY=compact|comfortable`，默认 `default`。

**为什么默认档要逐字钉死**：P1 文档与 `ImGuiTheme.cpp` 原注释都写明 padding 是
「版式」，动一下就是一批像素断言重算。本轮只做**抽象层**，不做视觉改版。

### 2.2 字体与本地化闭环（修掉一条基线真红）

- 根因：`engine/i18n/ZhTable.cpp` 译文持续增长（引入 13 个新汉字 + U+3000），
  但提交的 SDF 图集没重生成——这是 2026-10 同类事故（786 → 1059 字形）的复发。
- 修复：重跑 `tools/gen_sdf_atlas.py`，图集 **1328 → 1341 字形**，2048×4096
  （高度占用 3034，74.1%）。同步 `build/bin/assets/ui/fonts/` 构建副本。
- 新增 **`tools/check_font_coverage.py`**：秒级、不跑 GUI 的静态闸门，
  断言「词典非 ASCII ⊆ 图集字形表」+ JSON 结构/adv/UV 自洽 + 生成器与
  `verify_ui2` 的字符集口径一致；容量超 90% 时预警多页需求。**15/15 PASS**。
- `verify_ui2` 实测从 **FAIL（缺 13 字 + TAA 抖动）→ PASS**。
- **多页图集未做**：当前单页利用率 74.1%，生成器 8192 上限未触及；
  闸门已留容量预警，等真正逼近上限再分页（数据结构 + 运行时 + 判据一起动）。

### 2.3 多显示器 viewports（能力探测，不硬接）

新增 **`engine/ui/UiViewportConfig.h`**：配置结构（enabled / noAutoMerge /
noTaskBarIcon）、`viewportConfigFromEnv()`、`viewportsApiAvailable()`、
`applyViewportFlags()` 与自检。

**关键发现**：编译实测当前 ImGui 分支**没有**
`ImGuiConfigFlags_ViewportsEnable` / `ImGui::UpdatePlatformWindows` /
`ImGui::RenderPlatformWindowsDefault`。P0 纪律明确「不换 ImGui docking 分支」，
所以本轮**不硬接不存在的 API**：

- `viewportsApiAvailable()` 返回 `false`；
- `MYVK_EDITOR_VIEWPORTS=1` 请求开启时打
  `VPORT-UNSUPPORTED requested=1 reason=imgui_branch_has_no_viewports_api`
  并回落关闭，`io.ConfigFlags` 一个位都不动；
- `ImGuiManager::render()` 保持原样，零视觉变化。

自检 `VPORT-TOTAL pass=6 fail=0`、`VPORT-API available=0`。
**真正的多视口渲染需要换/升级 ImGui 分支，是独立工程，本轮明确不做。**

### 2.4 Tab 序与焦点环（数据层，默认禁用）

新增 **`engine/ui/UiFocusOrder.h`**：`FocusOrderRegistry`（登记 → 稳定排序 →
环形 next/prev → 同序号按 id 字典序）、`initFocusOrderFromEnv()` 与自检。

- 默认 `focusOrderEnabled()==false`，编辑器侧保持 ImGui 声明序；
- UI2 侧既有 `UiFocusStack` / `UI2-FOCUS` / `verify_hud.py` 判据一行未动；
- opt-in `MYVK_EDITOR_FOCUS_ORDER=1`。

**边界**：把顺序表接进逐面板 `SetKeyboardFocusHere` / Tab 拦截，会改变
`NAV-*` 序列与一批 UI 脚本的点击顺序，属独立工程，顺延。
自检 `UIFOCUS-TOTAL pass=9 fail=0`。

### 2.5 对比度 ≥4.5 量化（不改现有颜色）

新增 **`engine/ui/UiContrast.h`**：WCAG 2.1 `srgbToLinear` / `relativeLuminance`
（Rec.709 系数）/ `contrastRatio` / 阈值表（正文 4.5、大字与 UI 组件 3.0）
/ `checkPair()` / `runSelfTest()`。

- 挂进现有 `Game.exe --selftest theme`，独立输出 `CONTRAST-*`，
  **不并入 `THEME-TOTAL` 的历史计数**（仍 22 条，历史像素基线安全）。
- 对 10 套主题 × 5 组语义色对共 50 对实测，**19 处低对比如实报告**：
  - `textDim_on_panel`：10 套全部低于 4.5（ratio 2.829 ~ 4.407）；
  - `textFaint_on_panel`：主题 2~9 低于 3.0（ratio 1.765 ~ 2.729）；
  - `accent_on_panel`：主题 9 为 2.782 < 3.0。
- 低对比**只报告不判红**：`CONTRAST-TOTAL pass=12 fail=0 themes=10 pairs=50 low=19`。
  原因：把 19 处改到达标必须调主题色，会让 196 例全部像素基线失效，
  应作为独立的「对比度整改」工程连带重算基线。
- A 组用黑白 21:1、同色 1:1、对称性等锚点钉死公式正确性，防止「量化了但算错」。

---

## 3 · 六条纪律

1. **默认逐位不变**：度量默认档 13 锚点、多视口默认关、焦点序默认禁用、
   主题色一个不动（THEME-TOTAL 仍 22）。
2. **不换 ImGui 分支**：多视口只做能力探测与如实报告（§2.3）。
3. **不改任何 `verify_*.py` 判据**；静态闸门是**前置**，不是替代——
   `verify_ui2.py` 的全覆盖判据与 `verify_hud.py` 的焦点序列原样保留。
4. **不改 196 例 `DEFAULT`、不启动全量 `--all`**。
5. **新 env 沿用 `MYVK_EDITOR_` 前缀**，不造裸 env；`check_feature_surface.py` PASS。
6. **不改 CMakeLists**：四组自检挂进已有 `theme` 套件，CTest 断言与
   `--selftest` 套件数（17）都不变，避免 `VENN_GIT_DESCRIBE` 触发 416 步全量重编。

---

## 4 · 验收（全部实测）

| 验证 | 结果 |
| --- | --- |
| `tools/verify_p2_ui_arch.py` 专项 | **`P2-UI-TOTAL pass=42 fail=0`**（A~F 六组） |
| `tools/check_font_coverage.py` | **`FONTCOV-TOTAL pass=15 fail=0`** |
| `Game.exe --selftest theme` | `THEME 22/0`、`METRICS 22/0`、`CONTRAST 12/0 low=19`、`VPORT 6/0`、`UIFOCUS 9/0` |
| Editor `--selftest=all` | **`EDITOR-SELFTEST-TOTAL suites=17 pass=17 fail=0`** |
| CTest | **`100% tests passed out of 8`** |
| 编译 | `BUILD_RC=0`（12 步增量 + 32 步全目标重链，未改 CMake） |
| `verify_ui2` 单跑 | **PASS**（从基线的「缺 13 字 + TAA 抖动」转绿） |
| `verify_theme_anime` | PASS |
| 工具闸门 | 组件表 29 项、回归映射、特性面（50 特性 0 裸 env）、runner 38/38 全 PASS |
| 影响面定点复筛 | 见 `docs/full_regression_report_2026-11-13.md` §14 |

**过程中抓到的两个真问题**：

- **编译期**：初版 `UiViewportConfig.h` 引用了当前 ImGui 分支不存在的多视口 API，
  `BUILD_RC=1`。改为能力探测后重编转绿，并把「不得引用这些符号」写进专项 A 组。
- **验收脚本自身（两次）**：① 三个 opt-in env 实际分散在各自 header 里读，
  脚本却只在 `ImGuiManager.cpp` 里找；② 静态扫描把**注释里**提到的 API 名
  误判为代码引用。两处都是验收建模错误，修正后 42/42；代码未因此改动。

---

## 5 · 明确没做的

- **多视口渲染**：需要换/升级 ImGui 分支 + 平台后端接线，与 P0「不换分支」纪律冲突。
- **逐面板 Tab 拦截 / 焦点环**：会改变 `NAV-*` 序列与 UI 脚本点击顺序。
- **多页 SDF 图集**：当前单页 74.1%，未触 8192 上限；闸门已留容量预警。
- **对比度整改**：19 处低对比只报告不改色；改色需连带重算像素基线。
- **回归改进路线 A2/A3/A4**（可见性前置断言 / 临时 profile 沙箱 / Golden Image）
  与构建增量性（git 描述移出全局编译定义）仍未动。
- **没有跑全量 `--all`、没有续跑**：`149 PASS / 47 FAIL` 仍是改动前唯一权威结论；
  本轮 `src_digest` 已变，旧 `_progress.json` 不能合并。定点复筛只覆盖影响面。

---

## 6 · 证据索引

| 用途 | 路径 |
| --- | --- |
| P2 专项验收 | `tools/verify_p2_ui_arch.py` |
| P2 专项输出 | `E:/code/cpp/_venn_verify/_regression/p2_verify.log` |
| 字形覆盖闸门 | `tools/check_font_coverage.py` |
| 主题自检输出 | `_regression/p2_theme_selftest.log` |
| `verify_ui2` 修复前后 | `_regression/p2_ui2_after_font.log` / `p2_ui2_after_sync.log` |
| 编译日志 | `_regression/build_p2_20261117b.log`、`build_p2_all_targets.log` |
| Editor 自检 / CTest | `_regression/p2_selftest_all.log` / `p2_ctest.log` |
| 影响面定点复筛 | `_regression/p2_spotcheck.log` |
| 回归口径 | `docs/full_regression_report_2026-11-13.md` §14 |
