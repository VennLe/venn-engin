# P0-1「跨平台」解决方案评估

> 评估日期：**2026-12-10**。对象：`docs/engine_gaps_2026-12-10.md` §1.1。
> **本文修正了原清单里的一句话**：「Vulkan/GLFW 天然跨平台，只是被显式关掉」
> —— 这句话**低估了工作量**，实测证据见 §2。
>
> 口径：全部数字来自本轮对 `E:\code\cpp\venn-engin` 的实测遍历，不引旧文档。

---

## 0 · 结论先放

**原估计「2~4 周」偏乐观，真实成本取决于一个被忽略的大头：验证体系。**

| 维度 | 实测 | 对成本的影响 |
|---|---|---|
| 引擎源码的 Win32 依赖 | **19 个文件** / 788 | ✅ 比预想好，**可控** |
| 平台抽象成熟度 | **37 文件 / 133 条**平台条件编译 | ✅ **已有先例**，不是从零 |
| 音频层抽象 | **已存在**（`AudioBackend.h` 明确写「唯一允许碰 OS 音频 API 的接缝」） | ✅ 最难的一块已经做对了 |
| POSIX 分支 | **仅 2 处**（都在 `ProcStats.cpp`） | ⚠ 引擎侧几乎没做过 Linux |
| **验证脚本的 Windows 依赖** | **191 / 297 个脚本** | ❌ **这是真正的大头** |
| CI | 只跑 8 例纯 CPU 自检（`windows-2022`） | ⚠ Linux 上没有等价闸门 |

**一句话**：引擎本体跨平台是**中等难度、已有良好基础**的工程；
但**验证体系 191 个脚本绑死 Win32**，意味着 Linux 侧会**失去安全网**——
而这台引擎恰恰是靠 230 个 verify 脚本维持质量的。**先补验证体系的平台中立化，
再动引擎代码，顺序反了会很难受。**

---

## 1 · 我原来说错的地方

原话：

> Linux 平台支持 · 2~4 周 · 发行面从 1 个平台到 3 个；Vulkan/GLFW 天然跨平台，只是被显式关掉

**错在两处**：

1. **「只是被显式关掉」暗示成本主要在 CMake 开关**。实测 `GLFW_BUILD_X11 OFF` 只是
   18 处 Win32 依赖的**其中一处**，而且是**最不重要**的一处。
2. **完全没提验证体系**。实测 297 个 `tools/*.py` 里 **191 个**含 Windows 依赖
   （`capture_window` 151 / `windll|user32` 135 / `PostMessageW` 85 / `PIL|numpy` 60）。
   **这台引擎的质量是靠这些脚本撑着的**，Linux 上它们全部跑不了。

---

## 2 · 实测：Win32 依赖的完整分布

### 2.1 头文件命中（19 个文件）

| 头文件 | 命中 | 涉及文件 |
|---|---|---|
| `windows.h` | 18 | 见下 |
| `dbghelp.h` | 2 | `CrashHandler.cpp`、`LuaSelfTest.cpp` |
| `audioclient.h` / `mmdeviceapi.h` | 各 1 | `WasapiBackend.cpp` |
| `psapi.h` | 1 | `ProcStats.cpp` |
| `winsock2.h` / `ws2tcpip.h` | 各 1 | `Net.cpp` |
| `shellapi.h` | 1 | `Toolbar.cpp` |

### 2.2 按「实际用了什么 API」重分类（这才是工作量）

**A 类 · 有现成跨平台替代，改动极小（6 个文件）**

| 文件 | 用的 API | 替代方案 |
|---|---|---|
| `engine/assets/AssetPath.cpp` | `GetModuleFileNameA` | `std::filesystem::canonical("/proc/self/exe")` 或 `dladdr` |
| `engine/assets/AssetSource.cpp` | `GetModuleFileNameA` | 同上 |
| `engine/assets/MaterialImport.cpp` | `GetModuleFileNameA` | 同上 |
| `engine/render/ShaderPath.cpp` | `GetModuleFileNameA` | 同上 |
| `engine/project/ProjectBuild.cpp` | `GetModuleFileNameA` | 同上 |
| `engine/core/ProcStats.cpp` | `GetProcessMemoryInfo` | **已有 `#elif defined(__linux__)` 分支**（实测 2 处） |

> 这 5 个 `GetModuleFileNameA` 是**同一个需求**：「exe 在哪」。抽一个
> `core::exePath()` 即可一次解决 5 处。**成本：半天。**

**B 类 · 需要写新后端（3 个文件，难度最高）**

| 文件 | 行数 | 难点 |
|---|---|---|
| `engine/audio/WasapiBackend.cpp` | 436 | COM + `IAudioClient` / `IMMDeviceEnumerator`，**必须新写一个 ALSA/PulseAudio 后端** |
| `engine/core/CrashHandler.cpp` | 508 | minidump 是 Windows 独有；Linux 要换成 `signal(SIGSEGV)` + `backtrace()`，**报告格式要保持一致** |
| `engine/net/Net.cpp` | 313 | winsock → BSD socket，**API 几乎一一对应**，最简单的一个 |

> ⚠ 但 `AudioBackend.h` 实测**已经是干净的抽象**（头注释原文：
> 「**唯一**允许碰 OS 音频 API 的接缝」、「将来要跨平台 / 想用 miniaudio 的解码器，
> 只多实现一个类，`Mixer` 一行不动」）。**这个设计决策已经在两年前做对了**，
> 现在只需要补一个实现类。

**C 类 · 窗口/输入（1 个文件，但最需要小心）**

| 文件 | 用的 API | 说明 |
|---|---|---|
| `engine/core/Window.cpp` | `CreateSolidBrush`、`GetModuleHandleW`、`LoadImageW`、`SetClassLongPtrW`、`SetCurrentProcessExplicitAppUserModelID` | 都是**窗口装饰**用途（图标 / 任务栏分组 / 背景刷），GLFW 已接管窗口本体 |

> 关键判断：**这些不是窗口创建本身**（那部分已经在 GLFW 里），而是 Windows 特有的
> 增强（任务栏图标分组、exe 图标）。Linux 上直接跳过即可。
> **成本：低，但要确认没有隐式依赖。**

**D 类 · 编辑器/工具链（4 个文件，可延后）**

| 文件 | 用途 | 建议 |
|---|---|---|
| `editor/ContentBrowser.cpp` | `GetOpenFileNameW`（原生文件对话框） | 换 ImGui 内置或 `nfd`；**Linux 版编辑器可先不做** |
| `editor/Toolbar.cpp` | `GetSaveFileNameW`、`ShellExecuteA` | 同上 |
| `editor/EditorArgs.cpp` | `LoadLibraryW` / `GetProcAddress` | 需看具体用途 |
| `editor/AgentImportCommands.cpp` | `CreateProcessA` / `TerminateProcess` | → `fork`/`exec` 或 `posix_spawn` |

> **重要取舍**：如果目标只是「Linux 上能跑游戏」（而不是「Linux 上能编辑」），
> **D 类整体可以不做**，`Editor.exe` / `Launcher.exe` 保持 Windows-only，
> 只让 `Game.exe` 跨平台。**这一刀能砍掉约 40% 的工作量。**

**E 类 · 平台绑定功能，不是缺陷（1 个文件）**

| 文件 | 说明 |
|---|---|
| `engine/project/GameCodeGen.cpp` | 生成 `.sln` / `.vcxproj`（1471 行）。实测**已有** `#if defined(_WIN32)` 守卫 + `"Visual Studio is only supported on Windows"` 报错路径 |

> 这不是「没做跨平台」，是**功能本身就是 Windows 的**。Linux 上正确行为就是
> 报一句明确的错。**已经做对了，不用改。**

---

## 3 · 好消息：三个已有的正确决策

实测发现三处**已经为跨平台铺好路**的证据，这决定了成本量级：

### 3.1 音频层有干净接缝 [实测]

`engine/audio/AudioBackend.h` 头注释：

> 本模块是**唯一**允许碰 OS 音频 API 的接缝……设备层必须是可替换的：
> 将来要跨平台 / 想用 miniaudio 的解码器，只多实现一个类，`Mixer` 一行不动。

**而且契约写得很专业**（三条铁律：回调不许分配内存/加锁/打日志/碰 World、
必须写满缓冲、`close()` 后保证无回调）。**这是最难的一块，而它已经做对了。**

### 3.2 平台条件编译已有 37 文件 / 133 条 [实测]

不是「从来没考虑过平台差异」。分布：

```
13  engine/core/CrashHandler.cpp      7  engine/scene/SaveGame.cpp
12  engine/project/ProjectCreate.cpp  7  launcher/LauncherSpawn.cpp
 8  engine/core/Window.cpp            6  engine/net/Net.cpp
```

`ProcStats.cpp` 甚至**已经有 `#elif defined(__linux__)` 分支**——说明有人想过，
只是从没在 Linux 上编过。

### 3.3 路径处理基本健康 [实测]

- **87 个文件用 `std::filesystem`**，377 处 `fs::path`。
- C++ 标准是 **C++17**（`CMAKE_CXX_STANDARD 17`），`std::filesystem` 原生可用。
- 反斜杠字面量在 C++ 源码里只有 **55 处 / 28 个文件**，且绝大多数是 `"/\\"` 这种
  **「同时接受两种分隔符」**的写法，**不是硬编码 Windows 路径**。
- `GameCodeGen.cpp` 里明确 `if (c == '/') c = '\\';   // MSBuild 只吃反斜杠`
  ——**只在该输出 Windows 格式的地方才转**，是正确做法。

### 3.4 字体不依赖系统 [实测]

`engine/ui/ImGuiManager.cpp:160` 加载 `assets/fonts/DroidSans.ttf`（仓库自带，
来自 `third_party/imgui/misc/fonts/`）。**全仓无系统字体硬编码**（`C:\Windows\Fonts` /
`msyh` / `simhei` 零命中）—— 中文显示在 Linux 上不会缺字。

---

## 4 · 真正的风险：验证体系会失去安全网

### 4.1 实测分布

```
tools/*.py 总数           297
含 Windows 依赖的          191   ← 64%

按依赖类型：
  capture_window            151
  windll / user32           135
  PostMessageW               85
  PIL / numpy                60
  硬编码 C:/ 路径            20
```

**这些脚本的工作方式**（引 `engine_maturity_audit_2026-11-12` §2 断层 C）：
起真进程 → 读 stdout 正则 → `PostMessageW` 发窗口消息 → 抓窗口位图 → 杀进程重启。

**全部依赖 Win32 窗口句柄。Linux 上一个都跑不了。**

### 4.2 为什么这是最大的风险

这台引擎的**质量保障完全建立在 230 个 verify 脚本 + 197 例回归**之上
（当前 149/196 = 76%）。如果 Linux 侧没有等价闸门：

- 平台差异导致的 bug（大小写敏感的文件系统、路径分隔符、`long` 宽度、
  线程栈大小、glibc vs MSVC CRT 行为差异）**只能在用户机器上暴露**；
- 而**当前 CI 只跑 8 例纯 CPU 自检**（`runs-on: windows-2022`），
  Linux 上连这 8 例都没有；
- 结果是：**每次改引擎代码，Linux 侧都是盲改**。

### 4.3 但有一个现成的抓手 [实测]

`editor/AgentCommands.cpp`（1815 行，48 条命令）**已经实现了**
`widget.hitTest` / `widget.ensureVisible`，且 `AgentChannel.cpp` 是
**JSON Lines over stdin/stdout 的常驻会话**——**完全不依赖 Win32 窗口句柄**。

> 这意味着：**验证体系的平台中立化不需要新架构**，
> 把脚本从「`PostMessageW` + 抓图」迁移到「`--agent` 会话 + `widget.hitTest`」
> 即可在 Linux 上跑。而 `engine_optimization_plan_2026-11-17` 已经把
> 「推广 hitTest 到 230 个脚本」列为 A2 放大器的解法。
>
> **两件事是同一个动作**：修 A2 放大器 = 顺带完成验证体系平台中立化。

---

## 5 · 分阶段方案（修订版）

### 阶段 0 · 决策（半天，先做）

**先定「Linux 上要跑什么」**，这一刀决定 40% 的工作量：

| 选项 | 范围 | 工作量 | 适合 |
|---|---|---|---|
| **ⓐ 只跑游戏**（推荐起步） | `Game.exe` 跨平台；`Editor` / `Launcher` / `AssetC` 保持 Windows | **约 60%** | 先拿到发行面，验证可行性 |
| **ⓑ 全套跨平台** | 4 个 exe 都能在 Linux 跑 | 100% | 团队里有 Linux 开发者 |

**建议 ⓐ**：`AssetC` 的产物（`.vmesh` / `.vskel`）是平台中立的，
可以 Windows 烘焙、Linux 运行，**没有必须跨平台的理由**。

### 阶段 1 · 引擎侧平台中立化（1.5~2.5 周）

按 §2 的 A→B→C 顺序，每步都有独立验收：

| 步 | 内容 | 成本 | 验收 |
|---|---|---|---|
| 1.1 | 抽 `core::exePath()`，替换 5 处 `GetModuleFileNameA` | 半天 | 5 个文件不再 include `windows.h` |
| 1.2 | `Net.cpp`：winsock → BSD socket（API 几乎一一对应） | 1 天 | `runNetSelfTest()`（`Net.cpp:205`）loopback 在 Linux 过 |
| 1.3 | `Window.cpp`：Windows 增强项加 `#if defined(_WIN32)` 守卫 | 1 天 | 窗口在 Linux 能创建 + 显示 |
| 1.4 | `ProcStats.cpp`：补完已有的 `__linux__` 分支 | 半天 | 内存读数正确 |
| 1.5 | **音频后端**：新写 ALSA/PulseAudio 实现 `AudioBackend` | **3~5 天** | `AudioSelfTest.cpp` 在 Linux 过 |
| 1.6 | **崩溃回收**：Linux 版（`SIGSEGV` + `backtrace`），保持 JSON 报告格式一致 | **2~3 天** | 故意崩溃能产出同格式报告 |
| 1.7 | `ProjectBuild.cpp`：`exeName += ".exe"` 等平台分支 | 1 天 | Linux 出包产物正确 |
| 1.8 | CMake：`GLFW_BUILD_X11 ON`、加 `if(UNIX)` 分支、链接 pthread/dl | 2 天 | `cmake --build` 在 Ubuntu 通过 |

**阶段 1 小计：约 11~16 个工作日。**

### 阶段 2 · 验证体系平台中立化（1~2 周，可与阶段 1 并行）

**这一步应该先于或并行于阶段 1，而不是之后。**

| 步 | 内容 | 成本 |
|---|---|---|
| 2.1 | 加 `ubuntu-latest` CI job，跑现有 8 例纯 CPU 自检 | 1 天 |
| 2.2 | 挑 10 个纯 CPU 的 `verify_*.py`（不依赖 `capture_window`）在 Linux 跑通 | 2~3 天 |
| 2.3 | 迁移一批 GUI 脚本到 `--agent` + `widget.hitTest`（**与修 A2 放大器是同一件事**） | 持续 |

> **关键**：阶段 2.1 只要 1 天，却能立刻给阶段 1 提供安全网。
> **不要跳过它先改引擎代码。**

### 阶段 3 · 回归与打磨（1 周）

- 在 Linux 上跑一遍全量回归，记录平台差异（大小写敏感、路径、`long` 宽度）。
- 补 `docs/linux_build.md`。
- 记忆与文档收口。

---

## 6 · 成本汇总（修订）

| 方案 | 原估计 | 修订估计 | 差异原因 |
|---|---|---|---|
| 引擎侧（阶段 1） | — | **11~16 工作日** | 音频后端 + 崩溃回收是两个真难点 |
| 验证体系（阶段 2） | **未估** | **1~2 周（可并行）** | **原清单完全漏了这一块** |
| 回归与文档（阶段 3） | — | 1 周 | — |
| **合计（选 ⓐ 只跑游戏）** | 2~4 周 | **约 3~4 周** | 引擎侧可控，但多了验证体系 |
| **合计（选 ⓑ 全套）** | — | **约 5~7 周** | 编辑器原生文件对话框等 |

**如果只做阶段 1 的 A 类（5 个 `GetModuleFileNameA`）**：
半天就能让 `Game.exe` 在 Linux 上**启动到黑屏**——这是最低成本的可行性验证，
建议**先做这一步**，用半天时间证明整条链路没有隐藏阻塞，再决定投入。

---

## 7 · 明确的风险与不做的事

### 7.1 风险

| 风险 | 说明 | 缓解 |
|---|---|---|
| **Linux 上没有 GPU 调试手段** | `MYVK_VALIDATION=1` 依赖 Vulkan Validation Layers，Linux 上版本可能不同 | CI 用 lavapipe（软件光栅）跑自检 |
| **大小写敏感文件系统** | Windows 不区分大小写，`AssetScan.cpp` 的扩展名列表（`.vmeta` / `.vks`）在 Linux 可能对不上 | 阶段 2.2 会暴露；**这是最可能踩的坑** |
| **路径分隔符** | 55 处反斜杠字面量虽多为 `"/\\"`，但 `PakSelfTest.cpp` 有 `"scenes\\main.json"` 这类**只认反斜杠**的用例 | 逐个改成 `generic_string()` |
| **`long` 宽度** | Windows LLP64（`long` = 32 位）vs Linux LP64（`long` = 64 位） | grep `long` 找序列化/哈希相关用法 |
| **glibc vs MSVC CRT** | `snprintf` / `strtod` / 文件锁行为差异 | 阶段 3 回归暴露 |

### 7.2 明确不做

- **macOS**：要写 Metal 后端或 MoltenVK，**成本翻倍**。等 Linux 站稳再说。
- **主机 / 移动端**：需要完全不同的输入、存储、生命周期模型，**不在当前范围**。
- **Wayland**：先做 X11（`GLFW_BUILD_X11 ON`），Wayland 留到后面。

---

## 8 · 一句话建议

**别按原清单的「2~4 周」直接开工。** 先花**半天**做 §5 的 1.1 步
（抽 `core::exePath()` 替掉 5 处 `GetModuleFileNameA`），让 `Game.exe` 在 Ubuntu 上
**能启动到黑屏**——这一步会暴露所有隐藏阻塞（glfw 链接、Vulkan 加载、
着色器路径、字体加载），成本极低而信息量极大。

同时**并行**加一个 `ubuntu-latest` CI job 跑 8 例纯 CPU 自检（1 天），
给后续所有改动一张安全网。

**验证体系（191 个脚本绑 Win32）才是这件事的真正瓶颈**，
而它的解法（`--agent` + `widget.hitTest`）**已经实现好了**，
且与修回归 A2 放大器是同一个动作——**这两件事应该合并做，不是两件。**

---

## 9 · 复核方式

```bash
# Win32 头文件分布（19 文件）
grep -rln '#include.*windows\.h' engine/ editor/ runtime/ launcher/ | wc -l

# 实际 API 用法
grep -n "GetModuleFileName\|CreateProcess\|ShellExecute\|GetOpenFileName" \
  engine/assets/*.cpp engine/project/*.cpp engine/core/*.cpp editor/*.cpp

# 平台条件编译成熟度（37 文件 / 133 条）
grep -rc '_WIN32\|__linux__\|__APPLE__' engine/ editor/ runtime/ launcher/ | grep -v ':0'

# 验证脚本 Windows 依赖（191 / 297）
grep -rln 'capture_window\|windll\|PostMessageW' tools/*.py | wc -l

# 现有 POSIX 分支（仅 2 处）
grep -rn '__linux__' engine/ editor/ runtime/ launcher/

# 字体是否依赖系统（应为 0）
grep -rn 'C:\\\\Windows\\\\Fonts\|msyh\|simhei' engine/ editor/ runtime/
```
