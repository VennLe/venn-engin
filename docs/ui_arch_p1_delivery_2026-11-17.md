# UI 架构 P1 交付：组件元数据 SSOT / 设置五层 / 密度与导航

> 日期：2026-11-17
> 前序：`docs/engine_optimization_plan_2026-11-17.md` §7（UI 架构 P0 三项已交付）
> 范围来源：本轮对话的「UI 设计与面板布局改进余地」分析里的 **P0/P1/P2 分级**
> （对话 117822），**不是** `engine_optimization_plan_2026-11-17.md` §4 那个
> 「回归改进 P0/P1/P2」，也不是成熟度审视 §4 的 P3，更不是动画平台 P0~P3。
> 同名分期较多，先钉死范围再动工，避免凭印象施工。

---

## 1 · P1 原始清单与裁定

上一轮 UI 分析给出的 P1 原文是「信息架构与工程化：让『加一个组件』从 9 处改成 1 处」，
三行：

| 改进项 | 原文验收口径 | 本轮裁定 |
| --- | --- | --- |
| Inspector 组件驱动 | 把 `VENN_COMPONENT_TABLE` 扩成**字段元数据表**（类型/范围/分组/tooltip/关键词/序列化/撤销），一处定义派生 Inspector 绘制、Copy·Paste·Reset、Add Component、搜索与 Agent 命令 | ✅ 落地（§2.1），并如实写明「行为实现」四处仍需手写 |
| 状态四合一 + 5 层覆盖 | 统一 Settings Registry（默认/项目/用户/工作区/命令行）+ 单一 profile 目录 + 显式 `--size/--dpi` 进 argv | ✅ 落地（§2.2）；`--dpi-*` P0 已有，本轮并入同一条命令行层 |
| 密度与导航 | 分组收纳 + 折叠状态持久化 + 常用/最近置顶 + 全局命令面板（复用 270 条 Agent 命令）+ `ImGuiListClipper` 虚拟化长列表 | ✅ 落地三项（折叠持久化 / 命令投影 / clipper），「常用置顶」沿用已有 MRU 并补可选落盘；Hierarchy 树虚拟化明确顺延（§4） |

**范围纪律**：P2（设计系统 token 化、字体与本地化闭环、多显示器）一律不顺手带做；
不改任何 `verify_*.py` 判据；不改 `run_regression.py::DEFAULT` 的 196 例清单。

---

## 2 · 三项交付

### 2.1 P1-① 组件/字段元数据表（SSOT）

新增 **`engine/ecs/ComponentSchema.h`**（header-only），三张静态表 + 派生 API + 纯 CPU 自检：

| 表 | 行数 | 列 |
| --- | --- | --- |
| `VENN_COMPONENT_SCHEMA` | 47 | NAME / TYPE / ADD / SECTION / TAB / POD / JSONKEY / ANCHOR |
| `VENN_SECTION_SCHEMA` | 20 | SECTION / TAB / KEYWORDS / POD / ANCHOR |
| `VENN_COMPONENT_FIELDS` | 6 | COMP / FIELD / KIND / LO / HI / KEYWORDS / TOOLTIP / UNDO |

`VENN_COMPONENT_SCHEMA` 是旧 `AgentCommands.cpp:60-107` 那张 typed X-macro 的**平移 + 扩列**：
顺序逐字不变（它决定 `entity brief.components[]`），组件与 `Components.h` 的 47 个 struct 严格 1:1。
`JSONKEY` 全部对齐 `SceneSerializer.cpp::kEntityKeys[]` 的**真实键**（不是凭印象起的名字），
`ANCHOR` 只登记 `InspectorPanel.cpp` 里真的打印过的 tag（不存在的两个已置空）。
分区关键词是 `InspectorPanel::sectionKeywords()` 那 20 行**逐字迁移**，搜索命中行为不变。

派生消费点（旧手写清单归零）：

| 消费点 | 改造后 |
| --- | --- |
| `AgentCommands.cpp` 的 `componentKinds/hasComponent/addComponent/componentNamesOf` | 同一宏 8 列展开，输出与旧表逐字一致 |
| `component.set` 可写字段白名单 | `vcs::findField()` + `undo` 列；错误码/文案保持原样 |
| `InspectorPanel::sectionKeywords()` | 一行转发 `vcs::sectionKeywords()` |
| `podKindOf()` / `resetSection()` | 按 `vcs::sectionPod()` 分派（类型化赋值仍是行为实现） |
| 新增 3 条只读命令 | `component.schema` / `settings.list` / `settings.get` |
| 新增静态闸门 | `tools/check_component_schema.py` 29 项，秒级、不跑 GUI |

**「9 处 → 1 处」的实际边界（不夸大）**：新增组件仍需写 `Components.h` 的 struct、
Inspector 的 `drawXxxSection` 函数体、场景序列化读写函数、i18n 译文 —— 这四处是**行为实现**，
不是清单。消灭的是清单/映射性质的 9 处（组件表、tab 派发登记、All 顺序登记、关键词表、
Add Component 覆盖、`podKindOf`、`resetSection`、`kEntityKeys`、影响面登记）。
若新组件引入新分区，分区表再加 1 行。

### 2.2 P1-② Settings Registry 五层 + 单一 profile

新增 **`editor/SettingsRegistry.h`**（header-only）：

- 五层 `Default → Project → User → Workspace → CommandLine`，`resolve(key)` 从最具体回退，
  返回 `(value, fromLayer)`；任一层缺席直接透传，**没有 profile 时逐位不变**。
- 一个目录 = 一次可复现会话：`layout.json` / `prefs.json` / `window.ini` / `imgui.ini`
  + `settings.json`（`{"version":1,"layers":{...}}`）。`version<1` 整份作废回落默认。
- argv 新增 `--profile <dir>` / `--set k=v`（可重复）/ `--size WxH`；
  等价 env `MYVK_EDITOR_PROFILE` 保留。旧 `--agent/--batch/--project` 与 `MYVK_*` 全部保留。
- 路径注入纪律：**旧 env 显式给值时优先**；`MYVK_EDITOR_LAYOUT` /
  `MYVK_EDITOR_PREFS_PATH` 只在未给值时被重定向，`imgui.ini` 走 `MYVK_IMGUI_INI`
  （`engine/ui` 不反向 include `editor/`，分层方向保持干净）；窗口几何由
  `EditorApp::windowStateFile()` 直接取 profile 路径。
- `--size` 走命令行层，绕开「自动化不读存档几何」的守卫，也能给脚本做确定性落位。
- 自动化守卫**没有放开**：`MYVK_FRAMES` / `MYVK_NO_WINDOW_SAVE` 下布局/偏好/几何/
  imgui.ini 仍一律不写，profile 只改路径不改守卫。

### 2.3 P1-③ 密度与导航

| 小项 | 落地 | 默认行为 |
| --- | --- | --- |
| 折叠状态持久化 | `LayoutState::sectionOpen` + `mruCommands`，`InspectorPanel::import/exportSectionState()`；导出按 key 排序保证两次落盘逐字节一致。`NAV-FOLD save/load` 日志 | `MYVK_EDITOR_INSP_PERSIST=1` 才读写；文件形状与 v3 逐字节相同 |
| 常用/最近置顶 | 命令面板已有 `CommandRegistry` MRU（`kMaxRecent=12`），补 `importRecent()` 与 MRU 可选落盘；不改 `search()` 排序 | 默认不落盘，`verify_command_palette` 的 SSR 榜首断言不受影响 |
| 全局命令面板复用契约层 | `MYVK_EDITOR_CMDPAL_ALL=1` 时把 `EngineCommandRegistry` 的非 `fromUi` 命令只读投影成 `agent.*` 条目；执行走统一执行器（权限 / dry-run / 日志复用）。实测 `total=283 projected=49`，`CMD-PALETTE-HIT rank=0 id=agent.agent.ping` | 默认零投影；`CMD-REGISTRY count` / `CMD-PALETTE-*` 默认输出不变 |
| 长列表虚拟化 | 命令面板命中列表 + ContentBrowser 列表视图接 `ImGuiListClipper`（1.93 新 API：`Begin(n)` + `Step()`）；`NAV-CLIPPER` 日志 | `MYVK_EDITOR_VIRTUALIZE=1` 才启用，默认仍是 12 行 / 全量绘 |

**Hierarchy 树未上 clipper**，理由写在这里而不是悄悄略过：它是递归 `TreeNodeEx`，
`HIER-ROW <i>` 逐行矩形又是一批脚本的判据，等高行裁剪会改变行号语义。
先在两个等高列表上验证机制，树形虚拟化单列顺延。

---

## 3 · 五条兼容纪律（与 P0 同源）

1. **锚点前缀逐字不动**：所有 `INS-*` / `PANEL-*` / `WIDGET-*` / `LAYOUT-*` /
   `CMD-*` / `AGENT-READY` 字符串与打印点不改；新增 `NAV-*` / `SETTINGS-*` 只在 opt-in 时打。
2. **All 页签纵向顺序不动**：表只派生视图，不重排 `drawTabAll` / `drawMeshAndMaterial`。
3. **196 例 `DEFAULT` 清单不动**：专项验收脚本独立运行（与 P0 的 `verify_p0_landed.py` 同口径）。
4. **旧 env / argv 优先**：`MYVK_EDITOR_LAYOUT` / `MYVK_EDITOR_PREFS_PATH` 显式给值时赢 profile。
5. **不动 CMakeLists 以免全量重编**：三个新文件里两个是 header-only；只有 CTest 的
   `engine.selftest_list` 断言从 `suites=15` 改成 `17` 必须改 `CMakeLists.txt` ——
   这一处**确实触发了 416 步全量重编**（P0 笔记里的坑被完整复现一次，见 §5），
   重编后 `BUILD_RC=0`、CTest 8/8。

---

## 4 · 验收（全部实测）

| 验证 | 结果 |
| --- | --- |
| `tools/verify_p1_ui_arch.py` 专项 | **`P1-UI-TOTAL pass=34 fail=0`**，7 组 A~G |
| `tools/check_component_schema.py` | **29 项全绿**（表结构 / 类型 / 序列化键 / 锚点 / 派生消费 / 单一事实源 / 196 清单） |
| 纯 CPU 自检 | `SCHEMA-TOTAL pass=21 fail=0`、`SETTINGS-TOTAL pass=11 fail=0`、`--selftest=all` **17/17**，两次连跑逐位一致 |
| CTest | `100% tests passed out of 8`（`engine.selftest_list` 断言已同步到 suites=17） |
| 工具三件套 | `run_regression.py --self-test` 38/38；`check_regression_map.py` PASS；`check_feature_surface.py` PASS（50 特性、0 裸 env） |
| 编译 | `BUILD_RC=0`，`error: 0`（含 CMake 重配后的 416 步全量重编） |
| Profile E2E | 四套状态文件全部落进单一目录；`theme` 由 user 层胜出、`--set fontScale=2.0` 由命令行层胜出；`--size` 生效 |
| 折叠双程 | 第一程 `NAV-FOLD save=1` + `layout.json.sectionOpen=[{key:Transform,open:false}]`，第二程 `NAV-FOLD load=1 keys=1` |
| 默认不变 | 不开 opt-in 时零 `NAV-*` / `SETTINGS-*` 日志、命令面板无 `agent.*` 条目、默认布局文件无新增段 |
| 影响面定点复筛（重编完成后） | **11/17 PASS**；6 条红中 5 条与 196 例基线逐字一致、1 条自引入且已修（见下）。第一轮与全量重编并发得 9/17，多出的 3 条红在重跑后全部转绿 |
| `verify_engine_p0` 单跑复验 | 修 P-26 后 **PASS rc=0 7.8s**（`PASS=54 FAIL=0 TOTAL=54`） |

**过程中自己抓到的三个真问题**（两处实现 bug + 一处登记表漏登，全由验收脚本/自检/复筛发现，不是靠肉眼）：

- `SettingsRegistry::activate()` 里 `file()` 依赖 `m_active`，而 `m_active` 当时在函数末尾才置
  true → `settings.json` 永远读不到（首轮 `SETTINGS-INIT version=0`、
  `settings.get theme found=false`）。改为创建目录后立即置位，重编后 `version=1`、
  `theme` 正确解析到 user 层。
- `SETTINGS-TOTAL` 首轮红 1 条「resolved view has 3 keys」—— 是自检自己的期望写错
  （此时只有 `theme` / `fontScale` 两个 key，`window.*` 还没注入）。改成 2 并补上语义说明。

另外修了一处元数据**不实**：初版 `JSONKEY` 凭组件名直译（`rigidBody` / `reflectionProbe` /
`skinnedMesh`…），与 `kEntityKeys[]` 的真实键（`rigidbody` / `probe` / `skinned`…）不符；
初版 `ANCHOR` 还登记了 `INS-TRANSFORM-HEADER` / `INS-VISIBILITY-HEADER` 两个
`InspectorPanel.cpp` 里根本不存在的 tag。全部对齐真实代码，并由静态闸门 C/D 组钉死。

第三处是**影响面复筛抓到的自引入回归（P-26）**：`verify_p1_ui_arch.py` 收进仓库 `tools/`
后，`verify_engine_p0` 的 `C/⑤ VK-AGENT 前缀与既有锚点零冲突` 报
`collisions=['verify_p1_ui_arch.py']`（`PASS=53 FAIL=1`）。该判据扫 `tools/verify_*.py`
里含 `"VK-AGENT "` 字面量的脚本，白名单原本只登记 `verify_engine_p0~p3.py`；
P0 的专项脚本放在工程外所以从未触发。修法是**只在白名单 tuple 加一行**并订正注释，
判据表达式 `not collisions` 未动；单跑 `verify_engine_p0` 转 `PASS rc=0 7.8s`。
这是脚本内注释原文要求的「每加一个 Pn 验收脚本都要在这里同步登记」，不是放宽判据；
详细卡片见 `docs/full_regression_report_2026-11-13.md` §13.4。

---

## 5 · 明确没做的（口径）

- **没有改任何 `verify_*.py` 判据、没有改 196 例 `DEFAULT`、没有启动全量 `--all`**；
  唯一一处对 `verify_*.py` 的改动是 `verify_engine_p0.py` C/⑤ **登记表 +1 行**
  （判据表达式本身未动，见 §4 / 报告 §13.4）。只做了 17 例影响面定点复筛，
  两轮日志 `p1_spotcheck.log`（与重编并发，9/17）/ `p1_spotcheck2.log`（重编后，11/17）：
  **5 条既有基线红 + 1 条自引入已修**，修复后等价 12/17 PASS，
  没有「基线 PASS → 本轮 FAIL」的用例。**不代表全量结论**，
  `149/196` 仍是改动前那轮的唯一权威结论，旧 `_progress.json` 指纹不能合并。
- **P2 未动**：设计系统度量 token 化、本地化字符集 CI 闸门 / 多页图集、多显示器
  viewports、Tab 序与焦点环、对比度 ≥4.5。
- **A2/A3/A4（回归改进路线的 P1）未动**：20 个脚本的可见性前置断言、临时 profile
  沙箱接入判据、Golden Image 工程化、`BuildInfo.cpp` 把 git 描述移出全局编译定义
  仍只是 `engine_optimization_plan_2026-11-17.md` §3 的方案。本轮只交付**UI 架构 P1**。
- **组件字段元数据表目前只有 6 行**，覆盖 `component.set` 的全部可写字段；
  其余 41 个组件的字段尚未逐字段录入，Inspector 绘制仍走 `drawXxxSection` 手写实现。
  把字段表扩到全组件、并让控件真正由表生成，是后续阶段的事。
- **Hierarchy 树虚拟化顺延**（理由见 §2.3）；命令投影的执行入口复用统一执行器，
  但带必填参数的契约命令在面板里空参执行会返回 `InvalidParams` —— 面板只保证
  「可发现 + 可调用」，不承诺「每条都能零参跑通」。
- **单一 profile 统一的是路径 + 标量覆盖链**，不是把四套文件的 schema 合并成一份；
  四份文件仍各自可读、可被旧脚本手写夹具覆盖，这是刻意的兼容。
- `--selftest=all` 从 15 个套件变成 **17 个**（新增 `componentschema` / `settings`），
  P0 文档 §7.5 里「15/15」是当时的历史结论，不回改。
- 改 `CMakeLists.txt` 的 CTest 断言触发了 416 步全量重编（`VENN_GIT_DESCRIBE` 注入
  全局编译定义），这是 §3.11 记录的问题被完整复现；本次没有顺手修它。

---

## 6 · 证据索引

| 用途 | 路径 |
| --- | --- |
| P1 专项验收脚本 | `tools/verify_p1_ui_arch.py` |
| P1 专项验收输出 | `E:/code/cpp/_venn_verify/_regression/verify_p1_ui_arch.log` |
| 静态覆盖闸门 | `tools/check_component_schema.py` |
| 元数据表 / 设置层 | `engine/ecs/ComponentSchema.h` / `editor/SettingsRegistry.h` |
| 编译日志 | `_regression/build_p1_20261117*.log`（末次 `...g.log`，`BUILD_RC=0`） |
| 影响面定点复筛（两轮） | `_regression/p1_spotcheck.log`（与重编并发，9/17）、`_regression/p1_spotcheck2.log`（重编后，11/17）、`_regression/runs/20261117-*/` |
| `verify_engine_p0` 修复后单跑 | `_regression/runs/20261117-032636-37508/verify_engine_p0.log` |
| 回归口径与 P-26 卡片 | `docs/full_regression_report_2026-11-13.md` §13 |
| P0 前序交付 | `docs/engine_optimization_plan_2026-11-17.md` §7 |
