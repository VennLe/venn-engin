# Venn 引擎 · 游戏制作能力缺陷清单

> 核对日期：**2026-12-10**。口径：**对着磁盘实测**，不照抄旧文档。
> 旧审计（`engine_maturity_audit_2026-11-12` / `developer_workflow_gaps` / `panel_gap_review_2026-11-02`）
> 里有大量「未做」其实早已落地（存档 / Prefab / GUID / 崩溃回收 / CTest / CI / 打包 `.pak`），
> 本文逐项重新核过，**已完成的单列在 §5，避免重复排期**。
>
> **2026-12-11 追加**：§1.2「规模层零证据」与 §1.3「没有 GI / 大气散射 / 昼夜循环」
> 两条已做完，证据分别在
> [`scale_evidence_2026-12-11.md`](scale_evidence_2026-12-11.md) 与
> [`gi_and_sky_2026-12-11.md`](gi_and_sky_2026-12-11.md)。
>
> 标注约定：**[实测]** = 本轮 grep / 读码 / 跑命令得到；**[文档]** = 引自仓库既有文档；
> **[待核]** = 关键词检索零命中但可能换了命名，需人工确认。

---

## 0 · 家底（实测基线）

| 维度 | 数值 | 依据 |
|---|---|---|
| C++ 总量 | **312,302 行 / 788 文件** | 全仓遍历统计 |
| 编辑器 | **102,660 行 / 173 文件** | `editor/` |
| 最厚模块 | `animation` 31,959 / `render` 31,469 / `scene` 18,382 | `engine/*` |
| 最大单文件 | `EditorApp.cpp` **13,103 行**、`InspectorPanel.cpp` **10,269 行**、`Renderer.cpp` 7,985 | — |
| 编辑器面板 | **50 个** | `grep -c '&EditorApp::panelDraw'` |
| ECS 组件 | **48 个** | `Components.h` |
| 验证脚本 | **230 个 `verify_*.py`** + **27 个 `*SelfTest.cpp`** | `tools/`、`engine/` |
| 回归清单 | `DEFAULT` **197 例** / `TRIGGERS` **200 条** | import `run_regression` 实测 |
| CTest | **8 例**（纯 CPU） | `ctest -N` |
| CI | **有**，`.github/workflows/ci.yml`，纯 CPU 闸门 + 可选 ASan/UBSan | — |
| 脚本 API | **106 函数 / 12 命名空间**（Lua） | `script_api_reference.md` |
| 材质节点 | **111 个** | `material_editor_blender_nodes` |
| 文档 | **103 份 `docs/*.md`**，其中 28 份是 10 月及更早 | — |
| 平台 | **仅 Windows**（GLFW + Win32 + WASAPI + Vulkan） | `CMakeLists.txt` |

**一句话判断**：这台引擎的**功能广度已经够做一款完整的单机 3D 游戏**，
渲染与编辑器是专业级；**短板集中在「规模层」（大世界 / 大量实体）、
「玩法层」（AI / 物理进阶）、「跨平台」与「工程健康」（回归通过率 76%）」四处。

---

## 1 · P0 · 会直接卡住「做出一款完整游戏」的缺口

### 1.1 跨平台：只有 Windows，且是硬编码级锁定 [实测]

- `CMakeLists.txt:177` 显式 `set(GLFW_BUILD_X11 OFF CACHE BOOL "" FORCE)`；
  全仓 `APPLE` / `UNIX` / `LINUX` / `Wayland` / `Clang` 在 CMake 侧零命中。
- 音频后端只有 `WasapiBackend`（+ `NullBackend`），无 ALSA / CoreAudio。
- 输入、窗口、崩溃回收（`MiniDumpWriteDump`）、进程统计（`ProcStats`）均绑 Win32。

**后果**：Linux / macOS / 主机 / 移动端一个都出不去。对独立游戏这是**发行面**的限制，
不是技术偏好——Steam 上 Linux + macOS 合计约占 5~8% 销量。

**建议**：先做 Linux（Vulkan 天然跨平台，GLFW 已支持，只是被显式关掉）；
音频与崩溃回收各抽一层接口。**这是清单里收益/成本比最高的一条。**

### 1.2 规模层：没有任何大场景证据 [实测] → **2026-12-11 已结清**

> ✅ **本条已由 `docs/scale_evidence_2026-12-11.md` 结清。**
> 下面三行是**当时的实测**，其中两条已经作废：
> 「最大场景 156 实体」不再是上限（现已有 5 万实体夹具），
> 「Intel Iris Xe 集显」是**错的**（实际是 RTX 3060，见 `perf_baseline.md` 文件头）。
>
> 实测结论摘要：GPU 侧四个架构全部成立，**CPU 侧原先全部不成立**；
> 5 万实体时 CPU `record` 39.23 ms 里 **87% 在阴影通道**
> （4 级联 × 逐实体线性遍历，不走 BVH）。MDI 把 draw call 压 -99.8%
> 但 record 只 -7.4%；Hi-Z 剔掉 21% 但 GPU/CPU 都在噪声内；
> Bindless 在 256 贴图下 **+13.7%**；LOD 是唯一真省 GPU 的（三角形 -95~98%）。
> 另修掉一个真 bug：LOD 选层每实体每帧调 `std::getenv`，让开 LOD 慢 3.5 倍。
>
> **2026-12-11 追加**：阴影通道已改造（世界矩阵跨级联复用 + BVH 剪枝，
> 提交集合不变）—— 5 万实体 `recShadow` **34.19 → 6.07 ms（-78.2%）**、
> `record` **39.38 → 10.62 ms（-67.2%）**。**「CPU 侧全部不成立」这句话
> 现在只剩 `sync` 段**（`uploadSceneState`，11~14 ms，已成新的最大项）。

<details>
<summary>原始条目（保留作对照）</summary>

- 仓库里**最大的场景只有 156 个实体**（`anime_town.json`），其余 10 个场景都 ≤ 11 个实体。
- `tools/bench_baseline.py` 与 `docs/perf_baseline.md` 只测了 `anime_demo`（单角色）
  和 `sandbox`（空场景 + 地形）两个负载，**没有 1k / 10k / 100k 实体的压测**。
- 性能基线机器是 **Intel Iris Xe 集显**，1080p 约 39~42 fps。

**后果**：「能做一款游戏」和「能做一款有内容的游戏」之间没有实测桥梁。
分簇光照、HiZ、MDI、Bindless 这些**为规模而做的架构**（`cluster` 段仅 0.06ms）
目前都在小场景上验证，等于没验证过规模假设。

**建议**：造一个 5k / 20k 实体的合成压测场景，把 GPU/CPU 分段表补上。
**不需要新功能，只需要一个夹具 + 一次基线。**

</details>

### 1.3 光照烘焙 / GI：~~完全没有~~ **已补（2026-12-11）** [实测]

> **本条已于 2026-12-11 做完**，完整证据见
> [`docs/gi_and_sky_2026-12-11.md`](gi_and_sky_2026-12-11.md)。
> 下面是当时的原始盘点，保留作对照 —— 结论以新文档为准。

<details>
<summary>原始盘点（2026-12-10，已过期）</summary>

- `lightmap` / `irradianceProbe` / `IrradianceProbe` / `DDGI` 检索，
  `engine/` 下**只有 `engine/assets/Mesh.h` 命中**（大概率是无关注释）。
- `world_scale_roadmap.md` 把 W6（探针当辐照度源）标为"便宜版室内不崩"、
  W9（GI 烘焙）明确后置，**两者都未开工**。
- 动态天空只有 `SkyParams.h` 里的**静态预设**（`directionFromAngles` 若干组），
  无大气散射、无昼夜循环（`timeOfDay` 零命中）。

**后果**：室内场景靠直接光 + 程序化 IBL 撑着，**没有间接光**，
做「小屋」「室内关卡」这类内容会明显发平。室外昼夜循环也做不了。

**建议**：W6 是路线图里明确标注「1 项任务解决 80% 问题」的，先做它。

</details>

#### 现在的状态

| 缺口 | 做法 | 关键数字 |
|---|---|---|
| 没有 GI | CPU 烘焙的**间接光探针体**（SH L1，3 张 RGBA16F 3D 图，binding 29/30/31） | 封闭小屋探针辐照度 = 纯天空的 **32.2%**；带 2 次反弹 **47.0%**；室外 **86.0%**（没被误伤） |
| 没有大气散射 | Rayleigh + Mie 单次散射，Kasten–Young 解析大气质量，**无 ray-march** | 烘焙链天顶面 B/R **1.727 → 2.639** |
| 没有昼夜循环 | 8 关键帧插值 + 太阳方向解析计算 | 方向光：6 点 **0.15**、12 点 **2.75**、18 点 **0.15**、0 点 **0.10** |

**仍未做**（写在新文档 §5「已知边界」里）：lightmap（需要 UV2 + 烘焙管线 + 资产格式）、
DDGI（需要 GPU 光追）、三角形级遮挡（当前是 AABB 级）、贴图反照率回读、
探针体增量更新。

### 1.4 植被几乎是空的 [实测]

- `engine/foliage/` **只有 2 个头文件**（`GrassField.h` 274 行、`HairFurSettings.h` 333 行），
  **一个 `.cpp` 都没有**。
- `docs/grass_gpu_2026-11-20.md` / `hair_fur_p0_2026-11-18.md` 说明做过 P0，
  但模块没有独立实现文件——草与毛发多半挂在渲染器里，**没有独立可维护的模块**。
- 顶点结构**无顶点色、无 UV2**（`world_scale_roadmap` W5-1）→ 植被风权重没地方放。

**后果**：有植被的开放世界做不了；草地/毛发无法作为独立系统继续演进。

### 1.5 多人：只有传输层骨架 [实测]

- `engine/net/` **共 796 行**：`UdpSocket`（非阻塞 UDP）+ `Packet` 帧编解码 +
  `Replication`（字段注册 / 快照 / 增量 / digest）。
- 头注释**自己写明不做**：可靠重传 / 排序 / 分片 / 加密，"等复制层真正跑起来再按需加"。
- **没有 session 协议、没有房间/连接管理、没有预测回滚、没有 NPC 同步。**

**后果**：做不了联机。`Replication` 的契约设计是对的（显式注册字段而非反射组件），
但它**只是一个可复制状态的形状定义**，不是能跑的多人栈。

---

## 2 · P1 · 玩法层的实质缺口

### 2.1 AI：只有寻路，没有决策 [实测]

- `engine/nav/` 有 `NavGrid` / `NavBake` / `NavSystem` / `NavSerialize` / `RVO`，
  寻路与群体避让是完整的。
- **`BehaviorTree` / `behaviorTree` / 决策状态机在 `engine/nav/`、`engine/gameplay/` 零命中。**
  `StateMachine` 只在动画模块命中（动画状态机，不是 AI）。

**后果**：敌人行为要靠脚本硬写 `if/else`。做"巡逻 → 发现 → 追击 → 攻击"这类
最基本的 AI，得从零搭决策层。

**建议**：行为树是成熟模式，实现成本可控，且能直接复用已有的 `nav` 代理与脚本动词。

### 2.2 物理进阶：布娃娃 / 车辆 / 破坏全无 [实测 + 待核]

- `ragdoll` / `Ragdoll` / `Vehicle` / `vehicle` / `Destructible` / `Fracture`
  全仓检索**只有 `engine/i18n/ZhTable.cpp` 命中**（词典词条，不是实现）。
- 物理现有：凸体 + GJK/EPA + PGS + 关节 + 休眠 + 高度场 + 角色控制器 + 接触事件。
  **这套是扎实的**，缺的全是"内容表达"层的物理。

**后果**：角色死亡动画只能播固定 clip；载具玩法要从零做；可破坏场景做不了。

### 2.3 玩法框架偏向卡牌 [实测]

`engine/gameplay/` 的 18 个文件：`CardFx` / `CardTable` / `CardZones` / `DamageNumbers` /
`GameRandom` / `GameplayTypes` / `Stats` / `TurnQueue`。

**这是为 card_battler 量身做的一套**（属性 / 状态 / 伤害五步 / CTB 行动条 / 牌堆五区）。
对 FPS / ARPG / 平台跳跃这类实时动作玩法，**通用性不足**——
`Stats` + `TurnQueue` 是回合制假设，动作游戏需要的是实时状态机 + 判定框（hitbox）。

**后果**：启动器有 4 种游戏类型（`first_person` / `third_person` / `isometric` /
`card_battler`），但**只有卡牌有完整的数值/回合/表现层支撑**。

### 2.4 脚本层够用但浅 [实测]

- Lua **106 函数 / 12 命名空间**，覆盖面其实不错（`world` 18 / `game` 25 / `anim` 10 …）。
- 但**没有反射**：脚本不能通用地 `add/remove/get` 组件，
  48 个组件里脚本能碰的只有 `ApiTable.cpp` 里显式暴露的那几个。

**后果**：每加一个组件要同步改 `ApiTable.cpp`，脚本作者碰到没暴露的组件就卡住。

---

## 3 · P2 · 工程健康（最被低估的一类）

### 3.1 回归通过率 76%，且四个「放大器」未修完 [文档 + 实测]

`full_regression_report_2026-11-13.md` §10 的最终结论：
**149 PASS / 47 FAIL / 196 例 = 76.0%**。

`engine_optimization_plan_2026-11-17.md` 已把 47 例归纳为 4 个放大器，
**A1 已根治**（`--selftest` 一等公民化，实测 `editor/EditorArgs.cpp` 已支持
`--selftest[=suite]` / `--list-selftests`），**A2~A4 未动**：

| 放大器 | 影响 | 当前状态 |
|---|---|---|
| A1 自检入口契约断裂 | 5 例 + 39 条空转 | ✅ **已修**（实测 `EditorArgs.cpp:198-209`） |
| A2 UI 锚点是未裁剪坐标 | ≥12 例 | ❌ **未修**。`AgentCommands.cpp` 已有 `widget.hitTest` / `widget.ensureVisible`，但 **230 个 verify 脚本里只有 `launcher_kit.py` 用了** |
| A3 测试非 hermetic（场景/工作区残留） | ≥3 例 | ❌ 未修 |
| A4 绝对像素阈值 + 过时基线 | ≥10 例 | ❌ 未修，无 golden image 工程化（无设备指纹 / 无容差预算 / 基线未版本化） |

**这是清单里最值得优先处理的一条**：A2 的解法（`hitTest` + `ensureVisible`）
**已经实现好了**，只是 230 个脚本没采用——推广它不需要新架构。

### 3.2 撤销覆盖严重不足 [实测]

`InspectorPanel.cpp`：**223 个拖拽/滑条控件，只有 33 处 `IsItemDeactivatedAfterEdit`**。

**后果**：约 85% 的拖拽修改不进撤销栈。调乱了只能靠记忆或重新加载。
（本轮做的属性重置按钮走 `RawBytesEditCommand`，是补了一部分，但远未覆盖全。）

### 3.3 错误反馈：只有日志 [实测]

- 全仓 `MessageBox` **0 命中**。
- `VK_CHECK` 打 `Vulkan error %d` + `throw`；`Game.exe` 的错误只进
  `%LOCALAPPDATA%\Venn\venn\logs\`。
- 崩溃回收**已经做了**（minidump + 面包屑 + JSON 报告，`CrashHandler.cpp` 实测有
  `MiniDumpWriteDump` 动态加载），但**崩溃前的可恢复错误仍然静默**。

**后果**：玩家/开发者拿不到「操作 → 结果」的因果反馈。

### 3.4 导入无校验 [实测 + 文档]

`editor/ContentBrowser.cpp:1447` / `:1987` 仍是 `fs::copy_file(src, dst, ec)`。
`developer_workflow_gaps.md` 记录「坏文件也报 `Imported 1 file(s)`」——
本轮读到该路径注释为「保持下面的 `fs::copy_file` 老路径，一个字都没动」，
**说明这一条至今未改**。

### 3.5 工作树卫生 [实测]

**95 个文件未提交**，最后一次提交是 **2026-11-24**。
累积了材质编辑器 P4、编辑器三功能、Ctrl+J 材质槽、碰撞系统、属性重置按钮
**五批互相独立的改动**。

**后果**：任何一次构建失败都难以二分定位；建议按批次拆成 5 笔提交。

---

## 4 · P3 · 可用性与维护性

### 4.1 单文件巨石 [实测]

`EditorApp.cpp` **13,103 行**、`InspectorPanel.cpp` **10,269 行**、`Renderer.cpp` 7,985 行、
`SceneSerializer.cpp` 5,136 行、`CharacterWindow.cpp` 5,289 行。

**后果**：改一处要通读上下文；本轮做属性重置按钮时就因为行号偏移导致
批量替换打偏（`sed` 只改到第一处），**这类风险随文件体积线性上升**。

### 4.2 文档膨胀且时效混乱 [实测]

**103 份 `docs/*.md`**，其中 **28 份是 10 月及更早**的快照。
已知至少 3 份（`developer_workflow_gaps` / `panel_gap_review_2026-10-27` /
`remaining_work_2026-10-27`）**开头已自己声明"已过期"**，但仍留在目录里。

**后果**：新读者无法判断哪份是现状。README 说「只看 `getting_started.md`，
其余 80 份是查询手册」——但手册本身没有版本标记。

### 4.3 性能基线只覆盖集显 [文档]

`perf_baseline.md` 明确：机器是 **Intel Iris Xe 集显**、1080p 约 39~42 fps，
`forward` 段占帧时间 50% 且随分辨率线性涨（**填充率瓶颈，改 CPU 无用**）。

**后果**：没有独显 / 4K / 高刷的数据，无法判断目标平台余量。

---

## 5 · 已完成（不要重复排期）

旧文档里被记成「断 / 未做」、**实测已经落地**的能力：

| 能力 | 证据 |
|---|---|
| 存档系统 | `engine/scene/SaveGame.*`（571 行）+ `SaveSlot.*` + `SaveGameState.*` |
| Prefab | `engine/scene/Prefab.*`（737 行）+ `PrefabSelfTest.cpp` |
| 稳定 GUID | `Components.h` 多处已用 guid 语义（含 prefab localId 区分） |
| 关卡流送 | `LevelStreamer.cpp`（272 行）+ `LevelManifest.cpp`（405 行） |
| 崩溃回收 | `CrashHandler.cpp` 有 minidump + 面包屑 + JSON 报告 |
| 打包 `.pak` | `ProjectBuild.cpp`（1,336 行），含压缩与 shader 直读 |
| CTest | 8 例纯 CPU 自检 |
| CI | `.github/workflows/ci.yml`，含可选 ASan/UBSan |
| Job System | `JobSystem.h` 有 `submit(deps)` + `parallelFor` |
| 手柄输入 | `InputMap` 有 `GamepadButton` / `GamepadAxis` + 死区 + 8 手柄 |
| 音频 3D / 流式 | `Mixer.h` 有 `spatialGain` / `evaluateSpatial`；`AudioClip` 有 `Streaming` 模式 |
| 导航 / 寻路 | `nav/` 六文件 + `RVO` 群体避让 |
| 动画全套 | 状态机 / 层与遮罩 / Root Motion / 动画事件 / `FabrikIK` / BlendSpace / 弹簧骨 |
| 材质编辑器 | P0→P4 全清，111 节点 + 材质图 VM + Node Group + OSL-like Script |
| 碰撞系统 | 2026-12-04 收口（静态体进物理世界 / Play 扫掠 / 自动碰撞 / 智能选形） |
| 属性重置按钮 | 2026-12-05 收口（37 字段，覆盖五段） |

---

## 6 · 建议的执行顺序

按**收益/成本比**排，不按模块重要性排：

| 序 | 事项 | 成本 | 为什么排这里 |
|---|---|---|---|
| 1 | **拆提交**（95 个未提交文件 → 5 笔） | 半天 | 零风险，且让后续所有改动可二分定位 |
| 2 | **推广 `widget.hitTest` / `ensureVisible` 到 230 个 verify 脚本** | 2~3 天 | 解法已存在，只差推广；预计能消掉 A2 家族的 ≥12 例红 |
| 3 | **规模压测夹具**（5k / 20k 实体合成场景 + 分段基线） | 1~2 天 | 不需要新功能，却能验证 MDI/Bindless/分簇这些架构假设是否成立 |
| 4 | ~~**W6 探针当辐照度源**~~ **已做（2026-12-11）** | — | 室内从"发平"到"可用"；见 [`gi_and_sky_2026-12-11.md`](gi_and_sky_2026-12-11.md) |
| 5 | **行为树** | 1 周 | AI 决策从零到可用，直接复用已有 `nav` 代理 |
| 6 | **Linux 平台支持** | 2~4 周 | 发行面从 1 个平台到 3 个；Vulkan/GLFW 天然跨平台，只是被显式关掉 |
| 7 | 撤销覆盖补齐（223 控件 vs 33 处） | 1 周 | 纯工程债，但直接影响日常可用性 |
| 8 | 文档加版本标记 / 归档过期文档 | 半天 | 让 103 份文档重新可信 |

---

## 7 · 复核方式

本文每条都可复现：

```bash
# 家底
find engine editor runtime launcher -name "*.cpp" -o -name "*.h" | xargs wc -l
grep -c "&EditorApp::panelDraw" editor/EditorApp.cpp
ctest -N

# 缺口
grep -n "APPLE\|UNIX\|LINUX\|Wayland" CMakeLists.txt
ls engine/foliage/ engine/net/ engine/gameplay/
grep -rln "BehaviorTree\|ragdoll\|lightmap\|DDGI" engine/

# 工程健康
grep -c "IsItemDeactivatedAfterEdit" editor/InspectorPanel.cpp
grep -rn "MessageBox" editor/ runtime/ engine/ | wc -l
git status --short | wc -l
```
