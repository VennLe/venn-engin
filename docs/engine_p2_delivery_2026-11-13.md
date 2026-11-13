# 引擎成熟度 P2 交付 · 功能大块骨架与契约化（2026-11-13）

> 状态指针：**P2 已交付（本文为施工与验收事实源），提交 `e524763`**。
> 施工依据：`docs/engine_maturity_audit_2026-11-12.md` §4 P2（十大缺口）。
> 验收入口：`python tools/verify_engine_p2.py`（四组 46 条判据，不启动全量回归）。
> 前置：`docs/engine_p0_delivery_2026-11-12.md`（能力契约层）、
> `docs/engine_p1_delivery_2026-11-12.md`（鲁棒性与工程健康）。

---

## 1 · 目标与范围

P0 解决「能力能不能被人和 AI 调用」，P1 解决「坏了会怎样」，
P2 解决的是审计 §4 剩下那些「**一个成熟引擎应该有大块功能现在整块没有**」。

审计列的十个缺口，本阶段处置如下：

| # | 审计 §4 P2 缺口 | 本阶段处置 |
| --- | --- | --- |
| 1 | 通用 Job System（零命中） | ✅ 落地 `core/JobSystem`，依赖 / fence / 内联对拍 |
| 2 | 运行时 UI 控件只有 button / progress | ✅ 落地 Slider / Toggle / List 三类值控件 |
| 3 | 群体避让（RVO） | ✅ 落地 `nav/RVO`，纯数学可自检 |
| 4 | i18n 复数 / 数字格式化 | ✅ 落地 `i18n/Plural`，CLDR 子集 |
| 5 | 音频 DSP（Doppler / 遮挡 / 混响） | ✅ 落地 `audio/Dsp` 纯数学层 |
| 6 | 网络（零命中） | ✅ 落地 UDP 包帧 + 复制契约**骨架** |
| 7 | 多手柄热插拔 | ✅ 落地 `PadMonitor` 状态机 + 主手柄自动迁移 |
| 8 | 水体完整版 | ⚠ **诚实收口**：只交付纯数学波面 `water/WaterWaves` |
| 9 | 发布生产化（无 MSI/NSIS/ZIP） | ✅ 落地 CPack ZIP / 可选 NSIS |
| 10 | Linux / 多平台 | ⚠ **诚实收口**：只交付平台条件编译与 CMake 分支 |

**本阶段纪律（与 P0/P1 一脉相承）**：
不重写既有系统、不碰 GPU 蒙皮链、不启动 `run_regression.py --all`、
全部新增能力默认 opt-in 或有独立纯 CPU 自检、每条能力都能被 AI 从命令表查到。

---

## 2 · 八块落地明细

| 模块 | 交付物 | 设计口径 | 可判定锚点 |
| --- | --- | --- | --- |
| Job System | `engine/core/JobSystem.{h,cpp}` | `submit(fn, deps, notify)` + `JobCounter` fence + `parallelFor`；worker 池常驻，`threads=1` 走内联对拍 | `JOB-TOTAL pass=6 fail=0` |
| 运行时 UI 值控件 | `UiValue.{h,cpp}` + `UiDocument` / `UiDocInput` 接线 | 三个控件**零新增字段**，复用既有 `bind` / `action` 字符串模型；Slider 拖动结束发 `flag:key=0..100`，Toggle 发 `toggle:key`，List 发 `flag:key=index` | `UIVAL-TOTAL pass=24 fail=0` |
| RVO | `engine/nav/RVO.{h,cpp}` | 纯数学求解器，输入 agent 列表 + 参数，输出速度；不接 ECS | `RVO-TOTAL pass=6 fail=0` |
| i18n 复数 | `engine/i18n/Plural.{h,cpp}` | CLDR 复数规则子集 + 数字/千分位格式化；不动既有 `TR()` 词典链路 | `PLURAL-TOTAL pass=18 fail=0` |
| 音频 DSP | `engine/audio/Dsp.{h,cpp}` | Doppler 比率、一阶低通遮挡、Schroeder 混响，全部纯数学；不接 WASAPI 设备 | `DSP-TOTAL pass=11 fail=0` |
| 网络骨架 | `engine/net/Net.{h,cpp}` / `Replication.{h,cpp}` | Winsock2 非阻塞 UDP + 16B 包帧（magic/ver/channel/seq/len/crc）+ 快照/增量/digest 字段契约；**默认不初始化 winsock、不开 socket** | `NET-TOTAL pass=8 fail=0` / `REPL-TOTAL pass=11 fail=0` |
| 多手柄 | `core::PadMonitor`（`InputMap.h/.cpp`） | 与 GLFW 解耦的 `updateMask()` 状态机；`primarySlot()` = 最小已连接槽位，1 号拔线 2 号自动顶上；`RawInput` 形状不动 | `INPUT-TOTAL pass=54 fail=0`（含热插拔边沿） |
| 发布打包 | `CMakeLists.txt` 尾部 CPack 段 | ZIP 零依赖 + 检测到 `makensis` 才追加 NSIS；打包**整个 `build/bin`**（exe + assets + shaders + 配置），不是裸 exe；不 strip 符号以保住崩溃报告 | `include(CPack)` / `CPACK_GENERATOR "ZIP"` |

### 2.1 命令表观测面（AI 驱动开发的落点）

`editor/AgentCommands.cpp` 新增两条只读命令，真进程 `command.describe` 可查 schema：

- `job.stats` → `threads` / `jobsSubmitted` / `jobsExecuted` / `jobsInline` /
  `queueDepth` / `dependentsTriggered`；`threads=0` 明确表示「未启动（默认）」。
- `net.info` → `packetMagic` / `packetVersion` / `udp` / `replication` / `scope`；
  `scope` 明确写出 `session/reliability are deferred`，不谎称有会话层。

P2 完成后命令表共 **264 条**，`command.list` 能枚举到两条新命令。

---

## 3 · 关键设计与不变量

1. **JobCounter 是 fence，不是计数器**：`add(n)` 必须把 `m_zero` 显式复位为
   `false`，`wait()` 才有意义。count / zero / cv 全部收进同一把锁，
   不留 atomic + mutex 两套时序（§8 有这次踩坑的完整经过）。
2. **新能力不抢既有链**：`AnimParallel` / 音频线程 / 分帧纹理流三条专用并发
   保持原样；JobSystem 是「给下一份新代码用的」，换底座会重验全部逐位回归，
   收益只是代码好看。
3. **UI 值控件不引回调**：`ui2` 既有设计是字符串动作模型（`UiAction.h` 有
   理由说明），三个新控件继续用它，状态回流走 `bind`，不新增第二套事件体系。
4. **默认状态逐位不变**：JobSystem 单例默认 `threads=0`、网络默认不开
   winsock、UI 新控件只在 JSON 里显式声明时才出现、CPack 只在显式执行时
   才打包。GUI 基线不受影响。
5. **平台分支与库依赖对齐**：`Net.cpp` 的 Winsock2 段整体被 `#ifdef _WIN32`
   包住，POSIX 分支只依赖 libc，因此 `ws2_32` 也只在 CMake 的 `if(WIN32)` 里链。

---

## 4 · 验收事实（2026-11-13 本机实测）

| 项目 | 结果 |
| --- | --- |
| `MYVK_P2_SELFTEST=1` 真进程 | `P2-TOTAL fail=0 modules=9`，**连跑 3 次结果逐位一致** |
| 九模块判据合计 | **144 条全绿**（JOB 6 / INPUT 54 / RVO 6 / PLURAL 18 / DSP 11 / UIVAL 24 / WATER 6 / NET 8 / REPL 11） |
| `ctest -C Debug` | **5/5 通过**（含新增 `engine.p2_selftest`） |
| `python tools/verify_engine_p2.py` | **46 PASS / 0 FAIL**（A 25 静态契约 / B 9 自检 / C 8 stdio 会话 / D 4 日志清洁） |
| `python tools/check_feature_surface.py` | `结果: PASS`（50 特性，P2 未留裸 env 欠账） |
| `python tools/check_regression_map.py` | `结果: PASS`（新增 5 条 fixture） |
| 真进程 stdio 会话 | 264 条命令，`job.stats` / `net.info` / `command.describe` 均返回结构化结果 |
| `--version` | `Venn Engine Editor 0.2.0`，与 CMake `project(Venn VERSION 0.2.0)` 一致 |
| P0 / P1 复跑 | `verify_engine_p0` 54 PASS / `verify_engine_p1` 46 PASS（无回归） |
| 全量回归 | **按约定未启动 `run_regression.py --all`** |

> CPack 只做了 CMake 配置与 `CPackConfig.cmake` 生成验证，**未实跑出 ZIP**：
> 本机 `build/bin` 为 1.6 GB，全量打包产物过大且不属于纯 CPU 验收面。
> 复现命令见 §7，发布机上执行即可。

---

## 5 · 已知边界与明确不做（诚实收口）

1. **Linux / 多平台**：只交付 `#ifdef _WIN32` 分支、CMake 的平台条件库、
   `Threads::Threads` 可移植写法。**没有 Linux CI、没有实机验收**，
   不宣称「支持 Linux」。CI 仍只有 `windows-2022`。
2. **水体完整版**：只交付 `waveHeightAt` / `waveNormalAt` 的深水色散近似与
   自检。**未接 GPU 顶点位移、反射 / 折射、泡沫渲染**；
   `engine/water/WaterBody.h` 的预设数据层保持原状。
3. **网络会话层**：传输层包帧 + 字段复制契约可用，但**没有**连接握手、
   可靠性重传、拥塞控制、匹配 / 房间、加密。`net.info.scope` 会如实说明。
4. **Lua 双后端**：P1 顺延项本阶段仍未接线（要给 `ScriptRuntime` 抽后端
   分派层，会外溢全部 `.vks` 用例）；运行时已有 `SCR-LANG` 告警。
5. **未接既有系统**：RVO 没接 ECS 导航、DSP 没接 WASAPI 混音链、
   JobSystem 没有现网调用方。本阶段交付的是「可判定、可被 AI 查询的底座」，
   接线属于下一阶段，不假装已经跑在游戏里。
6. **CPack**：本机未产出 ZIP；`install(DIRECTORY ...)` 会把整个
   `build/bin` 收进去，发布前需按 Shipping 配置裁剪。

---

## 6 · 回归登记

- `tools/run_regression.py`：`DEFAULT` 新增 `verify_engine_p2`；
  `TRIGGERS` 新增 `verify_engine_p2` 块，**只登记 P2 新建文件**。
  `engine/core/**` 与 `CMakeLists.txt` 属 `GLOBAL_GLOBS`（横切），按 P1
  纪律不进 TRIGGERS；`UiDocument` / `UiDocInput` / `AgentCommands` /
  `main.cpp` / `InputMap` 已归既有用例，不重复登记（重复会让映射表全红）。
- `tools/check_regression_map.py`：新增 5 条 fixture。`want` 是**精确等价**，
  既有 owner 必须如实并列——例如 `engine/water/WaterWaves.cpp` 的 want 是
  `{verify_engine_p2, verify_water, verify_water_motion}`，
  `editor/EngineP2SelfTest.cpp` 还会被 `verify_i18n_coverage` 扫到。
- `tools/check_feature_surface.py`：`MYVK_P2_SELFTEST` 按「纯测试钩子」
  进白名单（`net.info` 的提示串与 `EngineP2SelfTest.h` 注释也会被扫到）。

---

## 7 · 复现命令

```bash
cd /e/code/cpp/venn-engin

# 构建（CPack / CTest / 新库都在 configure 期生效）
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build --target VennEditor -j 8

# 纯 CPU 九模块自检
MYVK_P2_SELFTEST=1 ./build/bin/Editor.exe

# CTest（5 个纯 CPU 测试）
cd build && ctest -C Debug --output-on-failure

# P2 端到端验证（不启动全量回归）
python tools/verify_engine_p2.py
python tools/verify_engine_p0.py        # 确认 P0 无回归
python tools/verify_engine_p1.py        # 确认 P1 无回归
python tools/check_feature_surface.py
python tools/check_regression_map.py

# 发布机：产出 ZIP（本机 1.6G，未实跑）
cpack --config build/CPackConfig.cmake -G ZIP -B ./dist
```

---

## 8 · 本轮修掉的真 bug（不是判据写错）

排查过程中定位并修复了 8 个实现问题，全部有 gdb / 实测数值支撑：

1. **链接失败**：`Net.cpp` 的 Winsock2 需要 `ws2_32`（`__imp_bind` 等），
   `JobSystem.cpp` 的 `std::thread` / `std::mutex` 在 MinGW `-static` 下需要
   `pthread`。CMake 两者都没链，MinGW 的 `collect2` 只吐
   `ld returned 1 exit status`、不逐条打 undefined，`nm -u` 才定位到。
2. **`JobCounter` fence 形同虚设**（最严重）：`m_zero` 初值 `true`，
   而 `add(n)` 只 `fetch_add` 不复位它。于是 `wait()` / `isZero()` 恒真，
   主线程在 worker 未跑完时就继续走 `shutdown()` 并销毁栈上 JobSystem，
   worker 回头访问失效 `m_mutex`（gdb 里 `this=0x2`），表现为 4 条
   `JOB-TEST` fail + 随机 `std::system_error: Invalid argument` / SIGSEGV。
   → 全部状态收进同一把锁，`add()` 显式置 `m_zero=false`；
   `parallelFor` 在 `submit` 被拒时补跑并 `decrement`，防死等。
3. **测试②检查过早**：只等 `phase1` 归零就查 `saw`，此时 phase2 刚放行。
   → 增加第二道 `phase2` fence。
4. **Doppler 公式符号写反**：代码 `c + sourceVelAlong` 与头注释
   「靠近使分母变小」相反，34.3 m/s 靠近实测 0.909（降调）。
   → 改成标准 `(c + v_l) / (c - v_s)`。
5. **无遮挡不直通**：occ=0 时一阶低通 alpha 仅 0.72，440Hz 已有衰减相移，
   「没墙也闷」。→ occ=0 直接旁路并同步状态，避免切换阶跃。
6. **全遮挡不够闷**：400Hz 截止时 440Hz 稳态仍有 0.72 幅度。→ 200Hz。
7. **截断帧报成空包**：`decodePacket` 把 `bytes < 16` 归为 `Empty`，
   AI 排障时「对端没发」和「发了一半」无法区分。→ 只有真正 0 字节是
   `Empty`，不足头长是 `Truncated`。
8. **列表绑定缺失静默选中第 0 行**：`b.number(key, 0.0f)` 分不清
   「没绑定」和「绑定值=0」。→ 用 `numbers.find()` 显式返回 -1。

另有 3 条是**判据写错**而非实现错，一并纠正并在代码里留了注释：
`std::lround(12.5)=13`（原写 12）、细波叠加后整张波面没有单一 λ 周期
（改测隔离细波后的主涌浪）、RVO 8 秒避让减速走不到对方出生点
（"crossed" 改为顺序反转 + 都越过中线，实测 x0=+2.14 / x1=-2.14）。

---

## 9 · 顺延 P3

审计 §4 的 P3 仍按原文分级，本阶段不动。P2 新产生的顺延项：

- 网络会话层（握手 / 重传 / 匹配）与 Linux CI + 实机验收；
- 水体 GPU 渲染链（顶点位移 / 反射折射 / 泡沫）；
- RVO / DSP / JobSystem 接进现网调用方（当前只有纯 CPU 自检与命令观测面）；
- Lua 双后端接线与 `.vks` 资产迁移（P1 顺延，仍未做）；
- Shipping 资源裁剪与 CPack 产物实包验收。
