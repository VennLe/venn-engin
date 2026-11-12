# Venn Engine

一台 **C++ / Vulkan** 的 3D 游戏引擎，自带编辑器、资产编译器和独立运行时。
目标很直白：**普通人能上手，AI 也能驱动**。

- 图形：PBR + IBL + CSM 阴影 + 延迟/前向混合后处理链（TAA / SSAO / SSR / 体积光 / 自动曝光 / 色彩分级）
- 内容：ECS 场景、JSON 序列化、Prefab、骨骼蒙皮与动画图、地形 / 水体 / 粒子 / 导航 / 对话 / UI 编辑器
- 工具：48 张编辑器面板、资产烘焙器 `AssetC`、命令契约层与常驻 stdio 会话
- 平台：目前 **仅 Windows**（GLFW + Win32 + WASAPI + Vulkan），Linux/macOS 未支持

> 第一次来？**只看 `docs/getting_started.md` 这一份**，其余 80 份 `docs/` 是查询手册，不是入门路径。

---

## 1 · 五分钟跑起来

```text
双击 build/bin/Launcher.exe
  → New Project（类型选 Third person）
  → Open in Editor
  → 视口下方点 Run Game
  → W/A/S/D 走路，Shift 跑，Space 跳
```

全程只用鼠标 + WASD，不需要环境变量、不需要控制台、不需要改 JSON。
完整的 15 分钟版本（含换成自己的角色、出包）在 `docs/getting_started.md`。

如果这一步没做到，按本文 §6 排查，不要先去读渲染源码。

---

## 2 · `build/bin/` 里都有什么

| 文件 | 是什么 | 谁会用到 |
| --- | --- | --- |
| `Launcher.exe` | 工程管理：新建 / 打开 / 打包 | **从这里开始** |
| `Editor.exe` | 编辑器：摆场景、调参数、Play | 由启动器拉起，也可命令行启动 |
| `Game.exe` | 纯运行时（玩家拿到的东西） | 由「打包」产出，或 Play 时内部使用 |
| `AssetC.exe` | 资产烘焙：FBX → `.vmesh` / `.vskel`、贴图相对化、一键绑骨 | 导入 `.fbx` 时由编辑器调用；也可命令行单独跑 |
| `Editor_test.exe` | 纯 CPU 自检程序（不开窗、不建 Vulkan） | 开发者；`MYVK_ENGINE_CMD_TEST=1 Editor.exe` 也走同一套 |

旁边还必须有 `assets/`（shaders / fonts / ui / 场景 / 模型 / 贴图）——
**只拷一个 exe 是跑不起来的**，出包请用 `File ▸ Package...` 生成的整个 `dist/<名字>/`。

`build/bin/assets/` 是构建时从仓库 `assets/` 拷过去的运行副本。改了仓库里的资产，
要重新构建（或用 `make copy-assets` 一类的目标）才会生效，**别只改一边**。

---

## 3 · 三种使用方式

### 3.1 图形界面（默认）

`Launcher → Open in Editor`。所有能力都在菜单、48 张面板和 `Ctrl+Shift+P`
命令面板里；`Help ▸ Getting Started...` 是任务式入口（P0 起可点）。

### 3.2 命令行 / 批处理

`Editor.exe` 从 P0 起**真的读 argv 了**（历史上它会直接丢掉 `argc/argv`，
给错参数也毫无提示）。未知参数现在返回退出码 2 并打印帮助。

```bat
Editor.exe --help
Editor.exe --version
Editor.exe --project D:\games\my_first_game --scene assets\scenes\main.json
Editor.exe --frames 120                          :: 冒烟测试：120 帧后退出
Editor.exe --cmd "{\"id\":\"1\",\"cmd\":\"entity.list\",\"params\":{}}"
Editor.exe --batch requests.jsonl                 :: 每行一条 JSON，跑完退出
Editor.exe --agent --readonly                    :: 常驻会话，且拒绝一切写操作
```

优先级：**argv 覆盖环境变量**；`MYVK_*` 全部保留兼容。
`--frames` 也可写 `MYVK_FRAMES=N`，`--agent` 也可写 `MYVK_EDITOR_AGENT=1`。

### 3.3 AI / 外部程序驱动（`--agent`）

常驻双向会话，**JSON Lines over stdin/stdout**，输出行固定前缀 `VK-AGENT `。
一个进程里可以连续执行任意多条命令，不必重启编辑器。

```text
→ {"id":"1","cmd":"agent.ping","params":{}}
← VK-AGENT {"event":"result","id":"1","ok":true,"code":"OK", ...}

→ {"id":"2","cmd":"entity.create","params":{"name":"Crate"}}
← VK-AGENT {"event":"result","id":"2","ok":true,"code":"OK",
            "undoToken":"stack:1","stateDigest":"9e3779b97f4a7c15", ...}

→ {"id":"3","cmd":"editor.undo","params":{}}
← VK-AGENT {"event":"result","id":"3","ok":true,"code":"OK",
            "stateDigest":"<与创建前逐位相同>", ...}
```

四条硬约定：

| 约定 | 含义 |
| --- | --- |
| **同一 `correlationId`** | 请求里的 `id` 原样回传；缺失时自动分配 `auto-N` |
| **失败必带 `code`** | `UNKNOWN_COMMAND` / `INVALID_PARAMS` / `FORBIDDEN` / `NOT_SUPPORTED` / `UNAVAILABLE` / `NOT_UNDOABLE` / `FAILED` / `INTERNAL`。靠 code 分支，别解析 message |
| **可预演 / 可回滚** | 任意请求可加 `"dryRun":true` 先看会不会动状态；写命令返回 `undoToken`，`editor.undo` 后 `stateDigest` 逐位回到原值 |
| **权限与显式危险操作** | `Read` / `Write` / `Dangerous` 三级；`--readonly` 挡住一切写；Dangerous 与「不可撤销」命令必须带 `"force":true` |

能力是**可枚举**的，不需要猜：

```text
{"id":"1","cmd":"command.list","params":{}}          → 全部命令 + 参数 schema + 权限 + undo 声明
{"id":"2","cmd":"command.describe","params":{"id":"asset.import"}}
{"id":"3","cmd":"command.undoCoverage","params":{}}  → 100% 声明覆盖率自检
{"id":"4","cmd":"scene.dump","params":{}}            → 场景全量 JSON
{"id":"5","cmd":"diagnose.lastErrors","params":{}}   → 结构化日志，不用抓 stdout
```

第一批常用命令：`scene.dump` / `scene.digest`、`entity.list|get|create|delete`、
`component.list|add|set`、`transform.set`、`asset.import`、`editor.state|play|stop|undo|redo`、
`capture.frame`、`diagnose.lastErrors`、`console.execute`、`command.*`、`agent.quit`。
完整协议与施工记录见 `docs/engine_p0_delivery_2026-11-12.md`。

> 端到端验证：`python tools/verify_engine_p0.py`（四组、54 条判据，
> 纯 CPU 自检 + 真进程常驻会话，2026-11-12 实测 54 PASS / 0 FAIL）。

---

## 4 · 导入自己的模型

- `.fbx`：**P0 起，Content Browser 的 Import 会真的调用 `AssetC.exe`**，校验产物
  `.vmesh` 非空、写一份 `.vmeta` 记录导入参数，失败会给明确错误码与编译器输出。
  再也不是「`fs::copy_file` 完就报 Imported 1 file(s)」的假成功。
- `.png/.jpg/.wav/.json/...`：这些不需要编译，仍是直接拷贝到当前目录。
- 想一键把人形 FBX 绑到 UE Mannequin 骨架并套用同一套动画，见
  `docs/character_ingest.md`（命令行 `AssetC --strip-skin --ingest-character`，
  或在导入参数里带 `"ingestCharacter": true`）。

---

## 5 · 从源码构建

Windows + VS2022 + Vulkan SDK + CMake。第三方库在 `third_party/`（已 vendored）。

```bat
msvc-build.cmd            :: 或 make.cmd / Makefile 的等价目标
```

`CMakeLists.txt` 对 `engine/` `editor/` `assetio/` 用 `GLOB_RECURSE CONFIGURE_DEPENDS`，
**新增 .cpp 不需要手改 CMake**（重新配置一次即可）。

纯 CPU 自检（不开窗、不建 Vulkan，秒级）：

```bat
set MYVK_ENGINE_CMD_TEST=1 && build\bin\Editor.exe
python tools\check_regression_map.py
```

---

## 6 · 卡住时看哪里

| 症状 | 去哪看 |
| --- | --- |
| 界面上某个操作没反应 / 报错一闪而过 | `Help ▸ Show Notification History`；或 `--agent` 下发 `diagnose.lastErrors` |
| 命令行参数没生效 | `Editor.exe --help`；未知参数一定报 exit code 2，不会静默忽略 |
| 场景一片黑 / 启动崩 | Console 面板（`Alt+8`），搜 `PIPELINE` / `VULKAN` |
| Play 之后东西少了 | Console 搜 `SCENE-LOST`（组件漏序列化会显式报警） |
| 导入 FBX 没生成模型 | Content Browser 的 toast + `.import.log` + `.vmeta`；或 `asset.import` 结果的 `compilerOutput` |
| 脚本该跑没跑 | `docs/script_language_contract.md`（**当前运行时只认 `.vks`**，别照 Lua 文档写） |
| 不知道某个能力叫什么 | `Ctrl+Shift+P` 命令面板，或 `command.list` |

引擎的既有 `TAG k=v` 日志锚点全部保留，211 个 `tools/verify_*.py` 无需改动仍可运行。

---

## 7 · 文档导航

| 想干什么 | 看哪份 |
| --- | --- |
| **第一次上手** | `docs/getting_started.md` |
| 审视「离成熟引擎还差什么」 | `docs/engine_maturity_audit_2026-11-12.md` |
| 命令契约 / Agent 协议 / P0 验收 | `docs/engine_p0_delivery_2026-11-12.md` |
| 一键角色接入与绑骨 | `docs/character_ingest.md` |
| 动画系统四阶段设计 | `docs/animation_platform_blueprint.md` |
| 脚本语言当前状态（**先读这个再写脚本**） | `docs/script_language_contract.md` |
| 编辑器架构 | `docs/editor_architecture.md` |
| 全量文档索引 | `docs/README.md`（若不存在，直接 `ls docs/`） |

---

## 8 · 边界（别踩）

- 纯 Windows；无网络 / 多人同步模块；无 Linux/macOS 后端。
- `capture.frame` 在 P0 **只返回帧元数据与视口尺寸，不做 swapchain 像素回读**，
  结果里 `imageStatus=NOT_SUPPORTED`、`image=null`，不会拿空字符串冒充图片。
- 脚本运行时当前只支持 `.vks`；Lua 5.4 后端已实现并有自检，但**尚未接进
  `ScriptRuntime`**，见 `docs/script_language_contract.md`。
- `asset.import` 当前只编译 `.fbx`；其他格式仍需对应的运行时加载器。
- Undo 是整场景 JSON 前后快照，大场景的内存与耗时会随实体数线性增长。

License：`LICENSE`。
