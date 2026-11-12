# 引擎成熟度审视 · P0 施工与交付记录

> 状态指针：**P0 全阶段完成（2026-11-12）**。
> 施工依据：`docs/engine_maturity_audit_2026-11-12.md` §3 / §4 / §5。
> 阶段边界：用户指令「好的，先完成阶段P0」——指**成熟度审视的新 P0**，
> 不是动画平台 P0（后者已于 `17418f1` 收官）。
>
> **本阶段不动渲染、不动刚收官的动画 P0~P3。**
> 交付目标是把「在线通道 + 统一命令契约 + 状态查询 + 可回滚 + 可判定」
> 这条链闭合，并补齐首启链路。

---

## 0 · 一句话结论

审计的结论是「不是功能不够，是能力没有被契约化」。P0 没有新增任何渲染/动画能力，
而是把已有能力**变成一张可枚举、可校验、可回滚、可远程驱动的表**：
259 条命令（其中 234 条由 UI 命令表自动同步）、统一 `CmdResult`、
100% undo 声明覆盖、常驻 stdio 会话、以及一条从双击到出错都能自证的首启链路。

**实测验收**：编译 18 步 0 错；`CMD-TOTAL pass=29 fail=0`；
`tools/verify_engine_p0.py` **54 PASS / 0 FAIL**；
`verify_i18n_coverage.py` **PASS**；`check_regression_map.py` **PASS**。

---

## 1 · P0-1 ~ P0-9 逐条落地

| # | 审计缺口 | 落地 | 判据 / 实测 |
| --- | --- | --- | --- |
| P0-1 | 在线双向指令通道 | `editor/AgentChannel.*`：JSON Lines over stdin/stdout，前缀 `VK-AGENT `，读线程只入队、主线程 `poll()` 执行 | 真进程一次会话连发 **26 条**请求不重启；B/㉑ |
| P0-2 | 命令 schema + 唯一事实源 + 结构化结果 | `editor/EngineCommand.*`：`CmdParam` schema 子集、未知参数一律拒绝、`CmdResult` 八字段、`syncFromUi()` 幂等同步 E18 命令表 | `command.list` 返回 **259** 条、`ui.*` **234** 条零重复；B/②③④ |
| P0-3 | 通用状态查询 | `scene.dump` / `scene.digest` / `entity.list\|get` / `component.list` / `editor.state` / `diagnose.lastErrors` / `script.info`；`World::forEachAlive()` 补上「无 Transform 的逻辑实体」 | `scene.dump` 与真实 157 实体场景逐字段对齐；B/⑥⑦ |
| P0-4 | Undo 覆盖所有可触发写操作 | 所有写操作走 `EditorContext::structuralEdit()`；`CmdUndo` 三态；`undoCoverage()` 自检；**修掉空实体不进快照导致撤销栈被丢弃**的 bug | `coverage=1.0`、`entity.create → 三次 undo → stateDigest` 逐位还原 `44aa0d41…`；B/⑤⑮⑯ |
| P0-5 | 统一错误码 + 可读报错 + 日志 category | 9 个 `CmdErrorCode`；`AGENT-CMD` 单一日志锚点；Console toast 带 code；`asset.import` 失败附 `compilerOutput` | 错参数 `INVALID_PARAMS` 且**摘要零改动**；不支持能力显式 `NOT_SUPPORTED`；B/⑫⑬ |
| P0-6 | 首启链路 | 根目录 `README.md`（新建）；`docs/getting_started.md` 校数纠偏；`Help ▸ Getting Started...` 可点欢迎窗（新建场景 / 导入模型 / 命令面板 / 两份文档） | 80 docs / 48 面板 / 默认 3 / 5 exe 全部校准；i18n **PASS**；A/⑬~⑯ |
| P0-7 | 导入向导打通 `AssetC` + `.vmeta` | `asset.import` 起 `AssetC.exe`、校验退出码 + 产物非空 + 超时、写 `.vmeta`、返回 `compilerOutput`；`ContentBrowser::openImportDialog()` 对 `.fbx` **走同一条命令**（不再有第二套导入实现）；新增 `overwrite` 防静默覆盖 | 非 `.fbx` 仍走原 `fs::copy_file` 老路径；`CB-IMPORT done` 锚点格式不变；A/⑰⑱ |
| P0-8 | 消除脚本语言二义 | `docs/script_language_contract.md`（唯一权威）+ `docs/script_api.md` 顶部警告横幅 + `script.info` 命令 + 入门文档 / README 的指向纠偏 | 真会话返回 `activeExtension=".vks"` / `luaBackendWired=false` / `scriptPaths[]`；B/⑳ |
| P0-9 | `Editor.exe` 丢弃 argv 零提示 | `editor/EditorArgs.*`：9 个开关、env 兼容且 argv 优先、未知参数 exit code 2 + 打印 `--help`；`--help` / `--version` | A/③④⑤⑥；`MYVK_ENGINE_CMD_TEST=1` 纯 CPU 自检走 Vulkan 之前 |

---

## 2 · 三条硬纪律（与动画平台 P0~P3 同一套）

1. **默认关闭**：不传 `--agent` / `--batch` / `--cmd` / `MYVK_EDITOR_AGENT` 时，
   `EditorApp::tickAgentChannel()` 连调用都不发生——零 IO、零线程、零每帧开销。
   欢迎窗同理：`MYVK_EDITOR_WELCOME=1` 才自动弹，菜单永远可点。
   **理由**：211 个 GUI 验证脚本的截图基线依赖「启动即干净编辑器」，
   自动弹窗会把它们全打红。
2. **锚点兼容旁路**：只新增 `AGENT-CMD` / `CB-IMPORT-COMPILE` / `ASSET-IMPORT` /
   `WELCOME` 四类日志，绝不改既有 `TAG k=v` 锚点；
   `MYVK_EDITOR_CONSOLE_CMD`、`EDITOR-STATE`、211 个 `verify_*.py` 一行未改。
3. **老路径逐位不变**：`sceneToJson()` 新增 `includeEmpty` 参数但默认 `false`
   ——文件存盘格式基线不变，只有内存快照 / `scene.dump` / digest 传 `true`；
   非 FBX 导入仍走原拷贝分支；`graphPath` 为空的动画场景不进任何新分支。

---

## 3 · 契约层设计要点

```text
请求  { "id": "...", "cmd": "...", "params": {...},
        "dryRun": false, "force": false }
        │
        ▼
EngineCommandRegistry::execute()
   解析 → validateParams（必填 / 类型 / 默认值 / 未知参数拒绝）
        → 权限（Read / Write / Dangerous + maxPermission）
        → dryRun 短路 → c->run(params, cx)
        → stateDigest（FNV-1a over 编辑态场景 JSON）
        → undoToken（"stack:<cursor>"）
        → AGENT-CMD 日志
        ▼
结果  { ok, code, message, correlationId, data, affected,
        undoToken, stateDigest }
```

- **同一 `correlationId`**：请求 `id` 原样回传，缺失自动分配 `auto-N`。
- **`code` 是协议的一部分**：Agent 靠它分支，`message` 可随时改文案。
- **`stateDigest` 用编辑态而非 `activeScene()`**：Play 态下活跃场景是运行副本，
  物理/动画每帧在变，「零改动 / undo 逐位还原」会失效。
- **Dangerous 与 NotUndoable 必须 `force:true`**；`--readonly` 把
  `maxPermission` 压到 `Read`，写命令一律 `FORBIDDEN`。
- **`dryRun` / `force` 每轮先归零再读请求**，防止 `CmdContext` 跨请求状态泄漏。
- **UI 与 Agent 同一张表**：`syncFromUi()` 把 `CommandRegistry` 的命令包成 `ui.*`
  零参数命令，`command.list` 能证明每个菜单项恰好映射一条命令。

第一批常用命令：`agent.ping`、`command.list|describe|undoCoverage`、
`scene.dump|digest`、`entity.list|get|create|delete`、`component.list|add|set`、
`transform.set`、`asset.import`、`capture.frame`、`editor.state|play|stop|undo|redo`、
`diagnose.lastErrors`、`script.info`、`console.execute`、`agent.quit`。

---

## 4 · 文件清单

**新建（本阶段）**

| 文件 | 作用 |
| --- | --- |
| `README.md` | 根目录首启入口：5 分钟路径 / 5 个 exe / 三种使用方式 / 排错 / 文档导航 |
| `docs/script_language_contract.md` | 脚本语言唯一权威（当前 `.vks`，Lua 未接线） |
| `docs/engine_p0_delivery_2026-11-12.md` | 本文件 |
| `editor/EngineCommand.{h,cpp}` | 命令契约、统一执行器、错误码、digest、UI 同步 |
| `editor/AgentChannel.{h,cpp}` | 常驻 stdio 会话（读线程入队 / 主线程执行） |
| `editor/AgentCommands.{h,cpp}` | 第一批内建命令（状态 / 实体 / 组件 / Undo / Play / 诊断 / `script.info`） |
| `editor/AgentImportCommands.cpp` | `asset.import`（AssetC 子进程 + 产物校验 + `.vmeta`）、`capture.frame` |
| `editor/EditorArgs.{h,cpp}` | argv 契约与 `--help` / `--version` |
| `editor/EngineCommandSelfTest.{h,cpp}` | 纯 CPU 协议自检（`CMD-TOTAL`） |
| `tools/verify_engine_p0.py` | 四组 54 条端到端验收 |

**修改**

`editor/main.cpp`（argv 解析 / 自检入口）、`editor/EditorApp.{h,cpp}`（注册命令表 +
每帧 tick + `editorFrameNumber()`）、`editor/EditorContext.cpp`（三处内存快照
`includeEmpty=true`）、`editor/ConsolePanel.{h,cpp}`（`recentLines()`）、
`editor/ContentBrowser.cpp`（FBX 导入分支）、`editor/Toolbar.{h,cpp}`（欢迎窗 +
Help 菜单项）、`engine/ecs/World.h`（`forEachAlive()`）、
`engine/scene/SceneSerializer.{h,cpp}`（`includeEmpty`）、
`engine/i18n/ZhTable.cpp`（17 条新词条）、`docs/getting_started.md`（校数 + 新 §9）、
`docs/script_api.md`（目标态警告横幅）、
`tools/run_regression.py`（DEFAULT + TRIGGERS）、`tools/check_regression_map.py`
（EditorContext 断言集合同步）。

> `CMakeLists.txt` 未改：`EDITOR_SOURCES` / `ENGINE_SOURCES` 都是
> `GLOB_RECURSE CONFIGURE_DEPENDS`，新 `.cpp` 重新配置即自动纳入。

---

## 5 · 验收数据（全部为本轮实测）

| 项 | 命令 | 结果 |
| --- | --- | --- |
| 编译 | `cmake --build build --target VennEditor` | 18 步，`EXIT=0` |
| 协议自检 | `MYVK_ENGINE_CMD_TEST=1 build/bin/Editor.exe` | `CMD-TOTAL pass=29 fail=0` |
| 端到端 | `python tools/verify_engine_p0.py` | **PASS=54 FAIL=0 TOTAL=54**，收尾 `结果: PASS` |
| 中文化 | `python tools/verify_i18n_coverage.py` | `结果: PASS`；B2 缺译文 0、F 占位符漂移 0 |
| 回归映射 | `python tools/check_regression_map.py` | `结果: PASS`；[C] 已登记 184/193、[D] 死映射无、[G] 报告契约全 |
| 影响分析 | `python tools/run_regression.py --explain` | 仅分析、未执行任何用例 |

端到端 B 组关键数：命令表 259 条 / UI 同步 234 条 / 场景 157 实体 /
`entity.create` 后 digest `44aa0d41… → 1fe8d282…`、三次 undo 后回到 `44aa0d41…` /
`AGENT-CMD` 日志 26 行且无意外失败码 / 会话期零 `VUID-`、零 `[ERROR]`、零 `Fatal`。

> ⚠ **按项目约定，本阶段没有启动 `run_regression.py --all`，也没有补跑任何
> 回归用例**。`--explain` 只做变更影响分析，不执行；
> `verify_engine_p0.py` 是本阶段自己的单用例验收，两者都不违反约定。

---

## 6 · 已知边界（不粉饰）

| 边界 | 说明 |
| --- | --- |
| `capture.frame` 不做像素回读 | 返回帧号 / 视口尺寸，`imageStatus=NOT_SUPPORTED`、`image=null`；P0 不碰 swapchain readback，旧窗口截图验证链完整保留 |
| 欢迎窗默认不弹 | 为不破坏 211 个 GUI 基线做成 opt-in；`Help ▸ Getting Started...` 永远可点。**完整的「新人零文档交互式向导」顺延 P1** |
| `asset.import` 只编译 `.fbx` | `.glb` / `.gltf` / `.obj` 仍是拷贝，由各自运行时加载器处理；导入参数里的 `ingestCharacter` / `autorig` 走 `AssetC` 已有链 |
| 脚本语言二义是「收敛」不是「切换」 | Lua 未接线的事实被文档化 + 可查询化；**真正把 `IScriptBackend` 接进 `ScriptRuntime` 顺延后续阶段**，见 `docs/script_language_contract.md` §7 |
| Undo 仍是整场景 JSON 前后快照 | 大场景内存 / 耗时随实体数线性增长，属 P1 鲁棒性议题 |
| `check_feature_surface.py` 仍 FAIL | 审计阶段实测 17 条裸 env + 35 条只有 env 没 UI，其中 `MYVK_ANIM_P2_*` / `MYVK_ANIM_P3_*` 是动画平台欠账；本项目不属 P0 契约层范围，顺延 |
| 网络 / 多人同步完全缺失 | 审计报告已明确划到 P2（若目标游戏含联机则须提前） |

---

## 7 · 复现命令

```bash
cmake --build build --target VennEditor
MYVK_ENGINE_CMD_TEST=1 ./build/bin/Editor.exe          # CMD-TOTAL
python tools/verify_engine_p0.py                       # 54 条端到端
python tools/verify_engine_p0.py --only a,c             # 只跑静态组
python tools/verify_engine_p0.py --with-legacy-smoke    # 额外单跑一个旧用例（可选）
python tools/verify_i18n_coverage.py
python tools/check_regression_map.py
python tools/run_regression.py --explain                # 只分析，不跑

# 手工连一次会话
./build/bin/Editor.exe --agent
{"id":"1","cmd":"command.list","params":{}}
{"id":"2","cmd":"script.info","params":{}}
{"id":"3","cmd":"entity.create","params":{"name":"Crate"}}
{"id":"4","cmd":"editor.undo","params":{}}
```

---

## 8 · 顺延项（P1 处置状态）

1. 崩溃 minidump / 顶层异常兜底、`VK_ERROR_DEVICE_LOST` 恢复 ——
   **P1 已交付**（`core/CrashHandler` / `rhi/DeviceLoss` 状态机）。
2. 交互式首启向导（任务式面板分组 + 逐步引导，且不破坏 GUI 基线）——
   **P1 已交付**（`Toolbar::drawWelcomeWindow` 任务清单 + 进度 + 落盘，
   默认仍不自动弹）。
3. Lua 后端接线 + `.vks` 资产迁移 + 双后端回归 ——
   **P1 只升级可观测性**（`SCR-LANG` 运行时告警）；接线本身顺延 P2，
   理由见 `docs/script_language_contract.md` §7。
4. `check_feature_surface.py` 欠账清零（动画平台 P2/P3 的 env 登记）——
   **P1 已清零**（P1 新增 env 分类登记 + 白名单，闸门转绿）。
5. 资源异步加载 / VMA 显存子分配 / `VkPipelineCache` 持久化 / CI + CTest ——
   **P1 已交付**（`assets/AsyncLoader` / `rhi/MemoryAllocator` /
   `rhi/PipelineCache` / `.github/workflows/ci.yml` + CTest 四测）。
6. Undo 从整场景快照改成增量命令 —— **P1 已交付**（`scene/SceneDelta` +
   `SceneDeltaCommand`，digest 逐位校验，`MYVK_UNDO_SNAPSHOT` 为 A/B 旁路）。
