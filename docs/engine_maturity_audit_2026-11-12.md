# 引擎成熟度审视 · 面向普通开发者与 AI 驱动

> 2026-11-12 · 证据基准：HEAD `4726dd7`（动画平台 P0~P3 四阶段收官）
> 目标口径（用户原话）：**做成一个成熟的完整的游戏引擎，面对普通的开发者使用的，
> 也可以通过 AI 对其进行游戏开发操作**。
> 性质：**审视报告**，本轮不改任何运行时代码。证据来自当日三路只读实地盘点
> （运行时能力 / 开发者上手链路 / AI 可操作性）与 `check_feature_surface.py --coverage` 实跑。
>
> **状态指针（同日追加）：§4 的 P0 已全部交付**，提交 `2050c68`
> `feat(engine): P0 能力契约层 / 在线会话 / 首启链路`，实测
> `verify_engine_p0.py` 54 PASS / 0 FAIL。逐条落地、已知边界与顺延项见
> **`docs/engine_p0_delivery_2026-11-12.md`**。
> **状态指针（同日再追加）：§4 的 P1 已全部交付**——九项（崩溃兜底 /
> DEVICE_LOST / 异步加载 / VMA / PipelineCache / 资产预算 / CI+CTest /
> 日志健壮性 / 版本单点）+ P0 §8 顺延项处置（任务式首启向导 / SCR-LANG
> 告警 / 特性闸门清零），实测 `verify_engine_p1.py` 37 PASS / 0 FAIL、
> `check_feature_surface.py` PASS（50 特性，无裸 env）。落地与边界见
> **`docs/engine_p1_delivery_2026-11-12.md`**；P2/P3 仍按本文分级。
> 本文 §5「细节债」中的根目录 README / `getting_started.md` 过时 /
> 「AssetC 导入时自动调」错误 / 脚本语言二义四项已关闭，
> `check_feature_surface.py` 闸门与其余细节债仍在。
>
> **状态指针（2026-11-13 追加）：§4 的 P2 已交付，提交 `e524763`**——十大缺口中八块落地
> （通用 Job System / 运行时 UI 值控件 / RVO / i18n 复数 / 音频 DSP /
> 网络 UDP 包帧与复制契约 / 多手柄热插拔 / CPack 发布打包），两块
> **诚实收口**（Linux 多平台完整支持、水体 GPU 渲染完整版，理由见交付文档 §5）。
> 实测 `MYVK_P2_SELFTEST=1` 九模块 144 条判据全绿且连跑三次逐位一致、
> CTest 5/5、`verify_engine_p2.py` 四组全绿、特性闸门与回归映射表 PASS、
> P0/P1 复跑无回归。落地明细、本轮修掉的 8 个真 bug、已知边界与顺延项见
> **`docs/engine_p2_delivery_2026-11-13.md`**；**P3 仍按本文分级**（这是
> 2026-11-13 P2 收尾当时的状态记录，P3 的后续处置见下一段）。
>
> **状态指针（2026-11-13 再追加）：§4 的 P3 已交付，提交 `a2a3a5a`**——九项里**七块落地**
> （ColorVolume / Stereo / SkinningLod / MotionMatching / LiveLink /
> AnimGraphCanvas / assetio::Reimport），**两块按范围纪律明确不做**
> （插件与模板市场、自动更新：本文 §6 与 `docs/launcher_roadmap.md` §9
> 白纸黑字列为「不做」，本轮不写空壳、不假装有这层能力）。
> `coarseBoneCap` 是**真接线**到 `Renderer::updateSkinning()` 的部分 SSBO
> 上传，默认 cap=0 时走原路径逐位不变。实测 `MYVK_P3_SELFTEST=1` 七模块
> 161 条判据全绿、`CTest 6/6`、`verify_engine_p3.py` 四组全绿、特性闸门
> 与回归映射表 PASS、命令表新增 6 条只读观测命令。落地明细、本轮修掉的
> 3 类真 bug、契约层与 runtime 的边界、以及 §6 范围冲突的裁定过程见
> **`docs/engine_p3_delivery_2026-11-13.md`**。
>
> 与既有文档的分工：
> - `usability_2026-11-03.md` = 可上手性体检（**列出了现象**）
> - `developer_workflow_gaps.md` = 工作流断点（**列出了环节**）
> - `animation_platform_blueprint.md` = 动画架构方向（**已完成四阶段**）
> - **本文 = 全局优先级**：回答「还差什么、为什么按这个顺序补、怎么验收」，
>   并首次把「普通开发者」与「AI 驱动」两个目标放在同一张图里看。

---

## 0 · 一句话结论

**这不是一个功能不够的引擎，是一个「能力没有被契约化」的引擎。**

28 万行 C++、48 个编辑器面板、74 个动画模块、211 个验证脚本、378 个环境变量——
功能密度超过多数商业引擎的早期版本，单机 3D 游戏这条线已经能跑通。
但能力分散在 UI lambda、控制台字符串命令、启动期 env 注入和一堆日志锚点里，
**没有一个统一、可枚举、带参数 schema、能回滚、有结构化结果的接口层**。
结果是：人要靠读 77 份文档和试错来用，AI 只能靠「设 env → 起进程 → 固定帧注入
→ 正则读日志 → 杀进程重启」的离线批处理来用。**两者都无法对话式地驱动它。**

### 三个反直觉的发现

1. **验收代码不是自动化契约。** 验收代码约占引擎代码 41%，但服务对象是
   「证明引擎对」，不是「让引擎可被驱动」。`tools/verify_command_palette.py:67-98`
   的真实工作流是起真进程、读 stdout 正则、`PostMessageW` 发窗口消息、
   每换一组用例 `kill_stale_editors()` 重启一次。它证明了引擎**可测**，
   却没有留下一条**进程内在线通道**。
2. **项目自己定义的「L5 自动化契约层」不是给 Agent 的。**
   `docs/editor_architecture.md:112-113` 的 L5 明确是「控件稳定 ID · 驱动 API ·
   与 `run_regression.py` 的 TRIGGERS 打通」；`editor/CommandRegistry.h:29-31`
   更直接写「**不抢既有热路径**，既有菜单/快捷键照旧直接调函数，
   E18 只把命令面板接到它上面」——注册表**不是唯一事实源**。
3. **两个目标其实是同一个缺口。** 普通开发者要的「入口可发现 / 反馈可预期 /
   改坏了能撤回」，和 AI 要的「能力可枚举 / 结果可解析 / 操作可回滚」，
   是同一套**能力契约层**的两种消费者。分两条路线做，必然做出两套互相打架的系统。
   这是本文最重要的判断，也是 §3 的全部依据。

---

## 1 · 家底盘点（当日实测，不含推测）

| 维度 | 实测 | 证据 |
| --- | --- | --- |
| C++ 源码 | 684 文件 / 281,861 行；`engine/` 475 文件 / 167,138 行 / 24 个子目录 | 全仓 `wc -l` |
| 最厚模块 | `engine/animation` 74 文件 / 30,610 行；`engine/render` 63 / 29,014 行 | — |
| 编辑器 | 145 文件 / 93,153 行；**48 个面板，默认只开 3 个** | `editor/EditorApp.cpp:388-593` |
| 运行时 | `runtime/` 27 文件、4 个可执行目标（Editor / Game / Launcher / AssetC） | `CMakeLists.txt:362,393,420,1233` |
| 验证体系 | **211 个 `verify_*.py`**、27 个 `*SelfTest.cpp`、77 份 `docs/*.md` | 目录实测 |
| 自动化面 | 378 个 `MYVK_*` env、137 条控制台命令、47 个 ECS 组件（Add Component 只能加 16 个） | `check_feature_surface.py --coverage` 实跑 |
| 平台 / 工具链 | **仅 Windows**，MSVC + MinGW-GCC，Vulkan 1.2；显式关闭 GLFW X11/Wayland | `CMakeLists.txt:118-126`（`APPLE/UNIX/LINUX/Clang` 零命中） |
| 出包 | 自研 `game.pak` + `build.json`（FNV-1a 清单）+ PDB 归档；无 `install()` / CPack | `engine/project/ProjectBuild.cpp:745-894` |
| 质量设施 | 无 CI、无 CTest 注册、无 clang-tidy / sanitizer / 单元测试框架 | 全仓零命中 |

**判定**：功能广度已经足够做一款完整单机 3D 游戏；**产品化、工程健康、
以及可被外部驱动这三层明显落后于功能广度**。这不是「再堆几个特性」能解决的。

---

## 2 · 三个结构性断层

### 断层 A · 能力没有契约

| 事实 | 证据 |
| --- | --- |
| `CommandDesc::run` 是 `std::function<void()>`：无参数、无返回值、无 schema | `editor/CommandRegistry.h:42-52` |
| 真正的写操作不走注册表：`structuralEdit` 散在 `InspectorPanel.cpp` 60+ 处 | `editor/EditorContext.h:596-601` |
| 控制台命令是 `vector<string>` 手工 `args.size()` 判断，返回自由文本 | `editor/ConsolePanel.h:37-45`、`EditorApp.cpp:9090` |
| `CommandRegistry::run()` 在 `c->run()` 之后**无条件 `return true`** | `editor/CommandRegistry.cpp:146-151` |
| 脚本层无反射、无通用 `add/remove/get 组件` API；项目自评「其余 35 个组件脚本一行代码都没有」 | `docs/code_env_2026-11-03.md:65-113` |

**后果**：AI 无法枚举「能做什么」、无法校验参数、无法区分「handler 被调用」
和「操作语义成功」；人也只能在 48 个面板里猜入口（`docs/usability_2026-11-03.md:93-111`）。

### 断层 B · 反馈不可预期

**静默失败清单**（都有代码或文档证据）：

- Play = 整场景 JSON 往返，**漏写序列化分支的组件静默消失**，日志一片正常
  （`docs/usability_2026-11-03.md:160-165`；`SCENE-LOST` 只是日志锚点）
- Content Browser 的 Import 只是 `fs::copy_file`，**坏文件也报 `Imported 1 file(s)`**
  （`editor/ContentBrowser.cpp:1392-1425`）
- `AssetC.exe` 喂 `.glb` 直接 `SKIP not_fbx`，不报错（`docs/alicia_import.md:58`）
- `Editor.exe` **丢弃全部 `argc/argv` 且零提示**（`editor/main.cpp:61-63`）
- 脚本里 `setPos(player())` 被物理拉回，「走两步被拽回原地，**无报错**」
  （`templates/third_person/README.md:125-132`）

**错误只有日志**：`VK_CHECK` 打 `Vulkan error %d` + `throw`
（`engine/rhi/VulkanCommon.h:82-90`）；三个 main 只有 `VK_LOG_ERROR("Fatal: ...")`；
全仓 `MessageBox` 零命中；`Game.exe` 错误只进 `%LOCALAPPDATA%\Venn\venn\logs\`。

**Undo 漏**：207 个拖拽控件只有 28 处处理 `IsItemDeactivatedAfterEdit`
（`docs/usability_2026-11-03.md:167-169`）；控制台 `set` / `preset` /
`project.save` / `table.save` / `flags.clear` / `gameplay.reset` 全部不进 CommandStack。

**后果**：开发者建立不起来「操作 → 结果」的因果模型。对 AI 更致命——
**拿不到可靠的失败信号，它会把失败当成功继续往下走**，错误会累积放大。

### 断层 C · 没有在线会话

| 事实 | 证据 |
| --- | --- |
| C++ 源码中 `jsonrpc` / `WebSocket` / `HttpServer` / `listen(` / `SOCK_STREAM` / `std::cin` / MCP **全部零命中** | 三路独立检索一致 |
| 唯一「下发指令」的 `MYVK_EDITOR_CONSOLE_CMD` 是进程启动时构造的 `static const` 队列，**默认第 40 帧执行、消费完即止** | `editor/EditorApp.cpp:2961-3082` |
| 所有 `MYVK_*_SCRIPT` 钩子都是「只跑一次」 | `CharacterWindow.cpp:3048`、`DopeSheetWindow.cpp:1367`、`AnimGraphDebuggerPanel.cpp:154` |
| 没有 `entity.list` / 组件枚举 / 任意属性读取；`sceneToJson` 是编辑器内部序列化，不对外 | `engine/scene/SceneSerializer.h:74-89` |
| 唯一 `EDITOR-STATE` 只含 snap/grid/theme/language，且依赖 `MYVK_LOG_RECTS` | `editor/EditorApp.cpp:2745-2758` |
| 日志锚点是各模块自拼 `TAG k=v`：无 JSON、无协议版本、无错误码、**无 correlation id** | `AnimatorSystem.cpp:2097,2163-2225` |

**一句话**：今天让 AI 操作这台引擎，只能靠「启动前一次性注入 env + 第 40 帧
执行一次的命令串 + 外部读 stdout 正则 + 抓窗口位图 / PostMessage 模拟键鼠」
这条离线批处理通道，做「预置场景、切渲染参数、跑固定验收用例」；
一旦要求「读实时状态 → 下新指令 → 判成败 → 出错回滚」的在线闭环，
**在第一步就失控：进程启动后没有任何再下发指令的入口**。

---

## 3 · 统一解法：能力契约层（本文核心建议）

不要分「给人用」和「给 AI 用」两条路线。做一个 `EngineCommand` 单一事实源，
三种消费者共用；现有 UI 保留，改成调用统一执行器。

```
                        ┌─ 编辑器 UI（菜单 / Inspector / 命令面板）
  EngineCommand 表 ─────┼─ CLI / 批处理（--cmd、--batch）
  id · params schema    ┼─ Agent 通道（JSON-RPC over stdio 或本地 WebSocket）
  · returns · undo      └─ 验收脚本（211 个 verify 逐步迁过来，锚点保持兼容）
  · permissions
  · dryRun · doc
          │
          ▼
  统一执行器：参数校验 → dry-run（可选）→ 执行 → 记 Undo → 返回结构化结果
          │
          ▼
  Result { ok, code, message, correlationId, affected, undoToken, stateDigest }
```

**六条设计约束**（沿用项目已验证有效的纪律）：

1. **不重写**。既有 UI lambda 和 `structuralEdit` 不动，只把它们包进统一执行器；
   对应 `CommandRegistry.h:29-31` 的「不抢热路径」纪律，但把注册表升级为
   **唯一事实源**，消灭「菜单一条路、控制台一条路、env 一条路」的三头状态。
2. **结构化而非字符串**。params 用 JSON schema，result 用 JSON；
   现有 `TAG k=v` 锚点作为**兼容旁路保留**，保证 211 个 `verify_*.py` 一行不改仍能跑。
3. **每条命令必须声明 undo / 是否可 dry-run / 权限级别**。不可撤销的
   （直写盘、Play 态操作）显式标记，Agent 通道默认拒绝；危险操作要求显式 `force`。
4. **状态查询优先于状态变更**。先补齐 `scene.dump` / `entity.list` /
   `component.get` / `editor.state` / `capture.frame` / `diagnose.lastErrors`，
   AI 才可能形成「感知 → 决策 → 执行 → 验证」闭环。
5. **会话化**。通道常驻进程内、支持多轮；env 注入降级为「启动预置」，
   不再当主通道；`*_SCRIPT` 的「只跑一次」改成可重复调用的命令。
6. **错误码表 + correlation id**。每条指令带 id，结果原样带回；
   把「静默失败」变成「有 code 的结构化失败」。

### 第一批只接 12 条命令，就能验证整条闭环

| 命令 | 读/写 | 说明 |
| --- | --- | --- |
| `scene.dump` | 读 | 复用已有 `sceneToJson`，返回带版本号的完整场景 JSON |
| `entity.list` / `entity.get` | 读 | 补上目前完全缺失的通用查询 |
| `entity.create` / `entity.delete` | 写 | 走 `structuralEdit`，自带 undo |
| `component.add` / `component.set` | 写 | 把 47 个组件从「面板可加 16」提到全覆盖的关键 |
| `transform.set` | 写 | 合并现有 `TransformEditCommand` |
| `asset.import` | 写 | **顺手打通 AssetC**：编辑器调同一批 `assetio` 函数 + `.vmeta` 参数向导，终结 6 步命令行 |
| `editor.play` / `editor.stop` | 写 | 统一现在混淆的三条 Play 语义 |
| `editor.undo` / `editor.redo` / `editor.state` | 读/写 | 事务与状态可观测 |
| `capture.frame` | 读 | 返回渲染结果，替代外部抓窗口 + 逐像素比对 |
| `diagnose.lastErrors` | 读 | 结构化错误列表，替代「按日志锚点搜」 |

### 验收判据（可测，不靠感觉）

1. 一个外部进程通过 stdio 连上 Editor，**连续执行 10 条命令不重启进程**。
2. 每条命令都收到带**相同 correlationId** 的 JSON 结果。
3. 故意传错参数 → 返回校验错误码，且场景摘要**零改动**。
4. `entity.create` → `editor.undo` → 场景摘要逐位回到原值。
5. 现有 211 个 `verify_*.py` **不改一行**全部仍能跑（锚点兼容旁路生效）。
6. 命令表可枚举，且每个编辑器菜单项都能映射到恰好一条命令。

---

## 4 · 分级路线

### P0 · 闭合「能被人用、能被 AI 驱动」——不改渲染、不加新功能

| # | 缺口 | 证据 | 判据 |
| --- | --- | --- | --- |
| P0-1 | 在线双向指令通道 | C++ 零命中 RPC / stdin / socket | §3 的 6 条判据全绿 |
| P0-2 | 命令 schema + 唯一事实源 + 结构化结果 | `CommandRegistry.h:42-52` | 命令表可枚举，UI 全覆盖 |
| P0-3 | 通用状态查询（实体 / 组件 / 任意属性） | `EditorApp.cpp` 全文件零命中 | `scene.dump` 与真实场景逐字段对齐 |
| P0-4 | Undo 覆盖所有可触发写操作 | 控制台 set / project.save 不进栈 | 命令表 100% 声明 undo 或显式不可撤销 |
| P0-5 | 统一错误码 + 用户可读报错 + 日志 category | `VulkanCommon.h:82-90`、MessageBox 零命中 | 失败必带 code，UI 有 toast |
| P0-6 | 首启链路：根 README、欢迎向导、任务式面板分组 | 顶层无 README；48 面板默认开 3 | 新人双击到角色走起来 ≤15 分钟且无需读文档 |
| P0-7 | 导入向导打通 `AssetC` + `.vmeta` | `editor/` 全目录无 AssetC 调用 | 拖 FBX → ≤3 次交互 → 可设为玩家 |
| P0-8 | 消除脚本语言二义（`.vks` vs Lua） | 文档教 Lua 106 函数，模板全是 `.vks` 84 函数 | 单一推荐语言 + 一份 API 参考 |
| P0-9 | 修 `Editor.exe` 丢弃 argv 零提示 | `editor/main.cpp:61-63` | 未知参数明确报错并列 `--help` |

### P1 · 鲁棒性与工程健康（决定「成熟」二字）

| 缺口 | 证据 |
| --- | --- |
| 崩溃 minidump / 顶层异常兜底 / 运行时 assert | `SetUnhandledExceptionFilter` 唯一命中在 `LuaSelfTest.cpp:270`；`MiniDumpWriteDump` 零命中 |
| `VK_ERROR_DEVICE_LOST` 恢复 | `recreateSwapchain()` 只处理 OUT_OF_DATE / SUBOPTIMAL；DEVICE_LOST 全是事故注释 |
| 资源异步加载 | `AssetManager.h:633-643` 同步 `fromFile` + 立即 `upload()`；`LevelStreamer.h:12-15` 自承「走到某条线上就卡」 |
| 显存子分配（VMA 已 vendored 却零使用） | `rhi/Buffer.cpp:15-25` 等逐资源裸 `vkAllocateMemory` |
| `VkPipelineCache` 磁盘持久化 | 全库零命中，只有进程内 `unordered_map` |
| 资产 GC / 引用计数 / 显存预算 | `AssetManager.h:194-204` 只增不减 |
| CI + CTest + 单元测试框架 + sanitizer | `enable_testing` / `add_test` / `.github` / `fsanitize` 全零命中 |
| 日志轮转 / 级别过滤 / 崩溃时 flush | `core/Logger.h:3-9` 2048 字节定长、单消费者、不加锁 |
| 版本号单点 | `CMakeLists.txt:3` 与 `core/Version.h:18` 需人工双处同步 |

### P2 · 功能大块（决定「完整」二字）

| 缺口 | 现状 |
| --- | --- |
| **网络 / 多人同步** | 完全缺失：`winsock` / `ENet` / `asio` / `replication` 全零命中，无 network 模块、无依赖 |
| 通用 Job System + 多线程命令录制 | 并发只有音频线程、动画采样 worker 池、主线程分帧纹理流；`JobSystem` / secondary CB 零命中 |
| NavMesh / 行为树 / RVO 群体避让 | `engine/nav` 明确「格子而非三角网」，只有 A* + 视线平滑 |
| 多平台（建议先 Linux） | 纯 Windows，GLFW X11/Wayland 显式关闭，音频只有 WASAPI + Null |
| 音频深度 | 有 3D 衰减 / 总线 / 流式，但 HRTF / reverb / Doppler / occlusion / DSP 链零命中 |
| 运行时 UI 控件 | `list` / `scroll` / `slider` / `toggle` 仍在待办；无事件回调体系 |
| 输入多设备 | `RawInput` 只有单组 `padButtons[15]` / 一个 `padConnected`，无热插拔 |
| i18n | 仅 `English / Chinese` 两值，无复数 / RTL / 数字日期格式化 / 第三语言 |
| 地形 / 水体 | `engine/terrain` 仅 4 文件；`engine/water` 仅 1 个 `.h` 无 `.cpp` |
| 发布生产化 | 无 MSI/NSIS、代码签名、自动更新、差量补丁 |

### P3 · 高级 / 可选

HDR10 输出与广色域、VR / multiview / OpenXR、Motion Matching、FBX 增量重导入、
Live Link、可视化动画节点画布、插件与模板市场、自动更新、`coarseBoneCap` 渲染侧裁剪。

### 取舍说明（不含糊）

**为什么「网络」这个明显的大缺口排在 P2 而不是 P0？**
因为用户目标的两个限定词是「普通开发者」和「AI 可操作」：引擎今天已经能做出
一款完整单机 3D 游戏，但既不好上手、也无法被外部驱动；补网络不改善这两点。
**若目标游戏类型包含联机，网络必须提到 P0 并与契约层并行**，
且它反过来会强化契约层的需求（复制 / 预测 / 回滚都需要结构化状态）。
同理，HDR / VR 属于「有更好」，不属于「成熟完整」的准入门槛。

---

## 5 · 细节债（当天就能修，且必须修）

| 项 | 实测 |
| --- | --- |
| 根目录 README | **不存在**；全仓只有 `config/README.md` |
| `getting_started.md` 过时 | 说 58 份 docs（实 77）、43 面板 / 默认开 4（实 48 / 3）、4 个 exe（实 5）、并称「AssetC 导入时自动调」（**实际编辑器从不调用**） |
| `check_feature_surface.py` 闸门 | **实跑 `结果: FAIL`**：378 env 中 17 条裸 env 未登记、35 条只有 env 没 UI。其中 `MYVK_ANIM_P2_*` / `MYVK_ANIM_P3_*` 是本轮 P2/P3 引入的，**应由动画平台收尾补登记** |
| 示例被夹具污染 | `assets/scenes/` 混 5 个 `_` 夹具；`build/bin/assets/scenes` 62 个里 51 个夹具 + 27 个 `.trash-*` |
| 文档状态自相矛盾 | 77 份里 44+ 是 roadmap / 日期快照 / 实现记录；`.workbuddy/memory/2026-11-12.md` 头部曾写「P3 未开工」而文末是 P3 交付（**本轮已加注记消歧**） |
| 无任务索引 / 无 C++ API 参考 | 唯一 API 参考只覆盖 Lua；Help 菜单是一屏不可点文本（`editor/Toolbar.cpp:725-754`） |
| 明确灰着的入口 | Build 菜单 `Package... (E28)` / `Bake Lighting... (E29)`、`Export scene as glTF` 不可点 |
| 两套 FBX 管线行为不一致 | 运行时 `FbxLoader.cpp` 权重截断 vs 离线 `FbxImport.cpp` 归一化，改一处对另一处无效 |
| Undo 是整场景 JSON 前后快照 | 大场景内存与耗时随实体数线性增长 |

---

## 6 · 明确不做 / 暂缓（防止范围爆炸）

- **不重写动画求值器、不动 GPU 蒙皮链**：P0~P3 刚收官且逐位验证过，
  推倒重来没有收益（`animation_p3_implementation_2026-11-12.md`）。
- **不引入完整 AnimBP 脚本 VM**：P2 已划的边界。
- **不加第三套脚本语言**：先收敛 `.vks` / Lua 二义，而不是再开一条线。
- **不做引擎版本管理 / Git 克隆 / 插件模板市场**：`docs/launcher_roadmap.md:671-679`
  已明确不做，别反复摇摆。
- **不追求一次性跨平台铺开**：先把 Windows 的鲁棒性做实，再谈 Linux。
- **不把 211 个 verify 脚本推倒重写**：契约层必须保留锚点兼容旁路。

---

## 7 · 复现与基线

```bash
cd /e/code/cpp/venn-engin
python tools/check_feature_surface.py --coverage     # 当前 FAIL：17 条裸 env
git log --oneline -1                                 # 4726dd7
```

本文所有「零命中」结论均为当日全库精确检索，并区分了「代码里确实没有」与
「未找到但可能存在」；文档数字与当前代码冲突处一律以**当前代码与实跑**为准。
`docs/usability_2026-11-03.md`、`docs/developer_workflow_gaps.md` 为历史快照，
其中的面板数、文档数、getting started 数量均已过时，引用时按本文 §1 校正。
