# 引擎成熟度 P1 交付 · 鲁棒性与工程健康（2026-11-12）

> 状态指针：**P1 已交付（本文为施工与验收事实源），提交 `3d63770`**。
> 施工依据：`docs/engine_maturity_audit_2026-11-12.md` §4 P1（九项）
> + `docs/engine_p0_delivery_2026-11-12.md` §8 顺延项处置。
> 验收入口：`python tools/verify_engine_p1.py`（四组 37 条判据，不启动全量回归）。

---

## 1 · 目标与范围

P1 回答的问题是「这个引擎**坏了的时候会怎样**」，而不是「还能加什么功能」。
九项全部落地，外加 P0 §8 顺延项中三项的处置：

| # | 审计 §4 P1 项 | 交付物 | 可判定锚点 |
| --- | --- | --- | --- |
| 1 | 崩溃 minidump / 顶层异常 / assert | `core/CrashHandler.*`（SEH + terminate + 动态 dbghelp） | `CRASH-TOTAL pass=17 fail=0` |
| 2 | `VK_ERROR_DEVICE_LOST` | `rhi/DeviceLoss.*` 状态机 + 三入口接线 | `DLOSS-TOTAL pass=23 fail=0`；真进程注入 B/③ |
| 3 | 资源异步加载 | `assets/AsyncLoader.*` + `LevelStreamer` 预读 | `ASYNC-TOTAL pass=14 fail=0` |
| 4 | VMA 子分配 | `rhi/MemoryAllocator.*`（默认关，`MYVK_VMA=1`） | `VMA-TOTAL pass=8 fail=0` |
| 5 | PipelineCache 持久化 | `rhi/PipelineCache.*` + 图/计算管线接线 | `PCACHE-TOTAL pass=14 fail=0` |
| 6 | 资产预算 / 引用计数 / GC | `assets/AssetBudget.*` + `asset.stats/gc` 命令 | `BUDGET-TOTAL pass=17 fail=0` |
| 7 | CI / CTest / sanitizer | `include(CTest)` 四测 + `.github/workflows/ci.yml` | verify A/④⑤⑥ |
| 8 | 日志轮转 / 级别 / 崩溃 flush | `core/Logger.h` 重写（格式逐位不变） | 真进程 B/①② |
| 9 | 版本号单点 | CMake `project VERSION 0.2.0` → 编译期宏 | `--version` ↔ CMake 对照 A/③ |

三个入口（Editor / runtime / launcher）都安装崩溃兜底并在退出时 flush。

## 2 · P0 §8 顺延项处置

| 顺延项 | 处置 | 证据 |
| --- | --- | --- |
| 交互式首启向导 | **已交付**：任务式清单（4 步 / 进度 / 下一步聚焦 / 状态落盘 `config/getting_started.json`），默认不弹、不碰文件，GUI 基线逐位不变 | verify C/①② |
| Lua 后端接线 | **不硬接**（接线要给 ScriptRuntime 抽后端分派层，断点/热重载/实例状态/统计四条链双做，改动外溢到全部 .vks 用例 → 顺延 P2）；P1 把「静默不执行」升级为**运行时告警** | `SCR-LANG ... status=not_executed`，verify C/③④ |
| 特性闸门欠账 | **已清零**：28 条 D 组裸 env 分类处置——12 条进 FEATURES 四条新特性（`engine_contract` / `engine_health` / `gpu_resource_health` / `script_contract`，UI 入口 = 统一命令表，token 在 `editor/` 可 grep），15 条纯测试/构建期钩子进白名单逐条写明理由 | `check_feature_surface.py` → PASS（50 特性） |

## 3 · 关键设计与不变量

- **默认逐位不变**：VMA / PipelineCache / 增量 Undo / 异步预读全部 opt-in
  或纯加速；不设 env 时老场景行为与日志逐位不变。211 个 GUI 用例的
  截图基线因此不受影响。
- **崩溃上下文不碰堆**：面包屑是固定大小 POD 环形缓冲；崩溃报告是
  手写 UTF-8 JSON（`schema=venn.crash/1`），minidump 通过动态加载
  dbghelp（缺库降级、不硬链）。
- **DEVICE_LOST 不假装能热重建**：同 VkDevice 上对象全部不可用，进程内
  重建会让 AssetManager / 面板引用悬空。落地的是
  `detect → isolate → diagnose → restart marker → ordered shutdown`，
  重启编排的事实源是 `restart.request` 标记文件。
- **增量 Undo 的正确性判据是逐位**：`SceneDelta` 按 guid 对齐、只存变化
  实体与两份 key 顺序；`apply` 后 digest 必须与当时快照一致，不可表达
  （顶层字段变化 / 缺 guid / 重复 guid）一律回退整场景快照。
  `MYVK_UNDO_SNAPSHOT=1` 是 A/B 旁路。
- **日志格式逐位不变**：stdout 仍是 `[TAG] msg`；新增的是
  `recursive_mutex`（多 sink 安全）、`setLogMinLevel`、文件轮转、
  `flushLogSinks()`。级别先于文件 sink 设置（`LOG-FILE` 锚点那行
  INFO 在 ERROR 级别下也不落盘）。
- **异步只做磁盘 IO**：worker 线程读文件入队，主线程 `poll(N)` 分帧
  交付；Vulkan 资源仍只在主线程创建（与动画 P3「并行只做纯采样」同纪律）。
- **闸门的诚实登记**：P1 的能力没有专用 ImGui 面板，它们的用户入口是
  P0 的统一命令表（命令面板是 GUI 里真实可点的输入框）。ui token 用
  命令 id 字符串，命令被删时特性判红——「面板点不到」的语义在命令面
  这里完全成立。

## 4 · 验收事实（2026-11-12 本机实测）

```text
MYVK_P1_SELFTEST=1 Editor.exe     → P1-TOTAL fail=0 modules=7
  CRASH=17  PCACHE=14  DLOSS=23  BUDGET=17  VMA=8  ASYNC=14  DELTA=15
Editor.exe --version              → Venn Engine Editor 0.2.0（与 CMake 一致）
python tools/verify_engine_p1.py  → PASS=37 FAIL=0（A18 + B14 + C9* + D3）
python tools/check_feature_surface.py → PASS（50 特性，无裸 env）
python tools/check_regression_map.py  → PASS（新增 4 fixture）
python tools/verify_engine_p0.py     → PASS=54 FAIL=0（P0 无回归）
python tools/verify_i18n_coverage.py → PASS
MYVK_DEVICE_LOST_SIMULATE=2 MYVK_FRAMES=8 Editor.exe
  → DEVICE-LOST stage=simulate / ordered shutdown / rc=0
  → crash report schema=venn.crash/1 + restart.request
```

*C 组 9 条里含闸门 PASS、回归登记、交付文档状态指针。
**按用户约定，全程未启动 `run_regression.py --all`。**

## 5 · 已知边界与明确不做

1. **DEVICE_LOST 不做进程内热重建**（理由见 §3；Vulkan 语义上同 device
   对象已不可信）。编排重启（外部 supervisor 读 `restart.request` 拉起）
   留给 P2 的发布生产化。
2. **VMA 默认关闭**：`MYVK_VMA=1` 启用；未做全量 A/B 性能对比（需要
   场景规模支撑，放 P2 性能预算一起做）。
3. **CI 骨架不跑 211 个 GUI 用例**：windows-2022 上只跑
   configure/build/ctest 四个纯 CPU 测试；GUI 回归仍以本地纪律为准。
4. **增量 Undo 覆盖 structuralEdit 路径**：非结构化改动（设置类 /
   Inspector 数值）仍走原有命令对象——那些本来就是增量。
5. **异步加载只覆盖关卡 JSON 文本**：贴图 / mesh 的 GPU 上传仍是
   同步分帧（纹理流 lite 已有）；全资产异步管线放 P2。
6. **Lua 双后端顺延 P2**：前置三件事见 `docs/script_language_contract.md` §7。

## 6 · 回归登记

- `run_regression.py`：`verify_engine_p1` 进 DEFAULT + TRIGGERS（P1 专属
  文件：SceneDelta / Command / EditorContext / 三入口 main / LevelStreamer /
  ScriptRuntime / EngineP1SelfTest / 两个工具脚本；
  **不登记任何 GLOBAL_GLOBS 文件**——engine/core / engine/rhi /
  engine/assets / CMakeLists 本来就按全量处理）。
- `check_regression_map.py`：新增 4 条 fixture（SceneDelta / Command.cpp /
  ScriptRuntime.cpp / LevelStreamer.cpp），EditorContext fixture 的 want
  集合补 `verify_engine_p1`（want 是精确等价，不是并集）。

## 7 · 复现命令

```bash
# 全部验收（约 3 分钟，含真进程注入崩溃路径）
python tools/verify_engine_p1.py

# 只跑七模块纯 CPU 自检
cd build/bin && MYVK_P1_SELFTEST=1 ./Editor.exe

# 手动体验设备丢失链路（注入后有序停机，rc=0）
cd build/bin && MYVK_DEVICE_LOST_SIMULATE=2 MYVK_FRAMES=8 ./Editor.exe

# 手动体验日志级别过滤（文件里只有 WARN 及以上）
cd build/bin && MYVK_LOG_FILE=demo.log MYVK_LOG_LEVEL=ERROR MYVK_FRAMES=3 ./Editor.exe
```

> ⚠ 按项目约定，本文不启动 `run_regression.py --all`；
> 只有用户再次明确要求时才跑全量回归。
