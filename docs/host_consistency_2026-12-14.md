# P0-5 · 宿主一致性（2026-12-14）

> 方案在 [`interaction_layer_2026-12-14.md`](interaction_layer_2026-12-14.md) §4，本篇是**实现记录**：
> 实际落了什么、验证数字是多少、哪些没做。
>
> 一句话：P0-4 让"门能开"成立，但**同一个剧本在编辑器 Play 和 Game.exe 里跑出两种结果**这件事
> 没有任何地方可查。这一轮把"两个宿主各装了哪些脚本能力""脚本改了变换刚体跟不跟"
> "同一场景同一脚本两边说的话一不一样"三件事变成**可查询、可 diff、可判红的事实**。

---

## 1. 交付了什么

| 事项 | 文件 | 职责 |
|---|---|---|
| 能力矩阵 | `engine/script/HostCaps.{h,cpp}` | 把"装了哪些 `std::function`"变成可查询 / 可 diff 的表 + 表自检 |
| 自检项 | `runtime/main.cpp` | `--selftest hostcaps` |
| 变换 → 刚体 | `engine/physics/ScenePhysics.{h,cpp}` | `syncBodyFromScene(...)`（两个宿主**同一份**） |
| 脚本侧接线 | `engine/script/ScriptEngine.{h,cpp}` | `syncBody` + `setPos` / `setRot` / `move*` / `rotate*` 写完变换后同步 |
| 交互侧接线 | `engine/scene/InteractionRuntime.{h,cpp}` | `setBodySink` —— tween 改了位姿的**那一帧**同步 |
| 共享化 | `engine/animation/AnimSwitch.{h,cpp}` · `engine/scene/SpawnModel.{h,cpp}` | 从 `RuntimeApp` 提到引擎（编辑器 Play 与 Game.exe 共用） |
| 宿主 | `runtime/RuntimeApp.*` · `editor/EditorApp.*` | 装能力 / 打矩阵 / 编辑器补齐对话 tick |
| 验证 | `tools/verify_hostcaps.py` + 回归 / 特性面 / 组件表登记 | A 表完整性 / B 两宿主 diff / C 逐行比对 / D 刚体锚点 |

---

## 2. 能力矩阵（`HostCaps`）

`ScriptHost` 里每个回调都是 `std::function`，**装没装没有任何地方可查** —— 症状是剧本在编辑器里
跑到一半报 `not available in this host`，或者更糟：某个动词静默返回 0。

- `hostCaps(host)` → 每个回调一行，**按 name 字典序**（顺序固定，与宿主无关）；
- `hostCapsReport` / `logHostCaps` → `HOSTCAP host=<tag> name=<n> installed=<0|1>` + 一行
  `HOSTCAP-SUMMARY host=<tag> total=<n> installed=<m>`，两个宿主的输出可以**逐行 diff**；
- `hostFromServices(svc)` → 两个宿主手里拿的是 `ScriptServices`，这里拼一个等价的 `ScriptHost`；
- 表用宏 `VENN_CAP("名字", expr)` 登记，当前 **71 条**（`host.*` 6 + `act.joints.*` 9 + `act.*` 56）。

**⚠ 没有反射 → 必须有闸门**：漏登记一行 = 这个能力在两个宿主里都"查不到"，而矩阵 diff 会报
"两边一致"—— 静默的洞。所以 `verify_hostcaps.py` 的 A 组**解析 `ScriptEngine.h` 的
`std::function` 字段声明**与 `HostCaps.cpp` 的登记逐个比对（`declared=71 registered=71`）。

`--selftest hostcaps`（H1–H8）：条数下限 / 无重复 / 已排序 / 名字带 group 前缀 /
默认宿主全 0 / 装一个只亮一个（证明探针真读字段）/ 报告行数 = 条数 + 1 / summary 行存在。

### 两个宿主的实际差集

```
HOSTCAP-SUMMARY host=runtime total=71 installed=65
HOSTCAP-SUMMARY host=editor  total=71 installed=63
```

差异**恰好两条**，且都登记在 `verify_hostcaps.py` 的 `ALLOWED_GAPS` 里：

| 能力 | 为什么编辑器不装 |
|---|---|
| `act.loadScene` | 编辑器 Play 换场景要同时处理编辑场景 / undo 栈 / 面板状态，这一轮不做；**装了半套比不装更糟**，保持明确报错 |
| `act.openUI` | 编辑器视口没有 Game UI 画布 / 绑定 / 输入那套（字幕同理） |

本轮要求**两个宿主都装**的五条（`MUST_BE_INSTALLED`）：`playSequence` / `playAnim` / `spawn` /
`showDialogue` / `syncBodyFromScene`。

---

## 3. 变换 → 刚体（`physics::syncBodyFromScene`）

**口径**：刚体的世界位姿是**碰撞体**的世界矩阵 `scene.worldMatrix(e) * cc->localMatrix()`，
不是实体的。方案里原本写的是 `setBodyTransform(e, pos, rot)`，实现时改成 `syncBodyFromScene(e)`
—— 让脚本层去算 `cc->localMatrix()` 是把 physics 概念漏进 script，且两处各算一次必然漂移。
宿主只管"这个实体改过了，你去对一遍"。

**三个分支**：

| 刚体类型 | 行为 |
|---|---|
| 动态体 | `world.setTransform(...)` 立刻摆过去，打 `PHYS-BODY-SYNC entity=… body=… type=dynamic pos=(…)` |
| **运动学体** | **不摆**，只打 `type=kinematic mode=deferred-to-syncKinematic` |
| 静态体（`staticColliders`） | 摆过去 + **额外打一行 `PHYS-STATIC-MOVED`**（各按实体去重） |

⚠ **运动学体不能预摆**：`syncKinematicFromScene` 用「位置差 / dt」推速度让被撞的动态体被推开；
先把刚体摆到新位置会把速度差抹成 0，平台从"推着东西走"退化成"瞬移"。

**脚本侧**（`ScriptEngine.cpp`）：`syncBody(e)` 只在**写完**变换之后调（早调一步就把旧位姿同步过去了，
症状是"门板转了、碰撞体没转"）。`setPos` 优先走它、没装才退回老的 `setBodyPos`；
**`setRot` 以前完全不碰刚体**，这一轮补上；`move` / `moveBy` / `rotate` / `rotateBy` 同步；
**`scale` / `scaleBy` 刻意不同步** —— 碰撞形状尺寸是建物理世界时烘进去的。

**交互侧**（`InteractionRuntime`）：`setBodySink` 挂同一份实现；tween 循环里用 `moved` 标记，
**本帧改过位姿才同步**；零时长（立刻到位）的规则也同步。

---

## 4. 编辑器 Play 补齐的脚本能力

这四件以前**只有运行时装**（编辑器里脚本调它们直接报 `not available in this host`），
而"在编辑器里做游戏"这条迭代回路缺的就是这一段。实现全部走**引擎侧同一份**，不是抄一份：

| 能力 | 实现 |
|---|---|
| `playSequence` | `sequence::activeSequencerSystem().cue(...)`（编辑器本来就 tick 过场） |
| `showDialogue` | `dialogue::activeDialogueSystem().cue(...)` + 一次性 `EDITOR-DLG-NOSUBTITLE` **诚实记账** |
| `playAnim` | `animation::playAnimOnEntity(..., "EDITOR")` |
| `spawn` | `scene::spawnModelEntity(..., "EDITOR")` |

**顺带补上的一处漏洞**：编辑器 Play **根本没 tick 对话系统** —— 过场的 `kind=Line` 早就在
`cue()` 对话，却没人推进它，表现是"对话永远停在第一句且日志干净"。Play 分支里补了
`dialogue::activeDialogueSystem().tick(activeScene(), simDt)`（排在过场之后），
新一局（`m_collisionFrames == 0`）里把过场与对话一起 `resetRuntime`。

**共享化而不是复制**：`switchAnimClip` / `spawnModelEntity` 从 `RuntimeApp.cpp` 提到引擎
（`AnimSwitch` / `SpawnModel`，带 `logTag` 参数），运行时传 `"RUNTIME"` 保持
`RUNTIME-SWITCH-ANIM` / `RUNTIME-SPAWN` 锚点与既有 verify 判据**逐字不变**，编辑器用 `EDITOR-` 前缀
（本工程惯例：看一行日志就知道是 Play 里跑的还是出包后跑的）。

---

## 5. 验证

`tools/verify_hostcaps.py` **38/38 PASS**：

```
-- A · 表完整性（静态解析 + 自检）--            10/10
   declared=71 registered=71 · HOSTCAPS-TOTAL pass=8 fail=0
-- B · 两宿主能力矩阵 --                        13/13
   名字集合相同 · diff=['act.loadScene','act.openUI']（全在白名单）
   白名单两条真的差着 · MUST_BE_INSTALLED 五条两边都装 · summary 对得上
-- C · 同一场景同一脚本 --                       7/7
   runtime 10 行 == editor 10 行（逐行相同）
-- D · 变换 → 刚体 --                            8/8
   两个宿主各四条锚点：dynamic / kinematic(deferred) / static / PHYS-STATIC-MOVED
```

C 组比的是**同一份脚本在两个宿主里说的话**（两边前缀不同 —— `GAME-SCRIPT print` vs `VKS-PRINT`，
只取冒号后的正文）：

```
E2E-01 start / E2E-02 flag 1 / E2E-03 table false / E2E-04 found true
E2E-05 state closed / E2E-06 state open / E2E-07 toggle true / E2E-08 toggle true
E2E-09 emit 1 / E2E-10 moved 1
```

D 组的实际日志（两个宿主逐字相同）：

```
PHYS-BODY-SYNC entity=3 body=1 type=dynamic pos=(1.000,0.000,2.000)
PHYS-BODY-SYNC entity=4 body=2 type=kinematic mode=deferred-to-syncKinematic
PHYS-BODY-SYNC entity=5 body=3 type=static pos=(3.000,0.000,2.000)
PHYS-STATIC-MOVED entity=5 body=3 name=HC_Static （脚本 / 交互改了它的变换…）
```

**静态闸门**：`check_component_schema` 29 项 PASS；`check_regression_map` PASS（含报告契约 G 组）；
`check_feature_surface`：`无 UI 面: 0`，裸 env 仍是**既有 17 条**欠账（GI / 大气散射 / 阴影 BVH），
**本轮未新增**（`MYVK_HOSTCAPS` 进了 `ALLOW_EXACT` 并写明理由：诊断 dump，`verify_hostcaps.py`
的唯一数据源，不改变任何行为）。

**相邻自检无回归**：`hostcaps 8/0`、`interaction 65/0`（46+19）、`script 104/0`；
`verify_interaction.py` **31/31 PASS**。

### 验证踩到的两处（都是夹具，不是引擎）

1. **`.vks` 的 `let` 只允许在顶层**（`ScriptEngine.cpp` 的 `parseLet`：`m_depth > 0` 直接报
   `let is only allowed at the top level`）。写错了**不会崩、不会红** —— 整个脚本
   `not runnable`，E2E 行一条都不打，表现成"两个宿主都没跑起来"，很容易误判成宿主问题。
   正确写法：**顶层声明 + 块内普通赋值**。
2. **交互动词四件全部作用于 self**（`kBuiltins` 里 `interactState` 的 arity 是 **0**）：
   从别的实体写 `interactState(door)` 会在**编译期**报 `expects 0 argument(s), got 1`，
   整份脚本 not runnable。所以探针脚本**必须挂在门实体上**。

### 基线同步（不是放宽判据）

`check_component_schema.py` 的 DEFAULT 基线 **207 → 208**（P0-5 登记 `verify_hostcaps`）；
脚本里写明了理由 —— 那条判据本来就是"数量硬断言"，加用例必须同步。

---

## 6. 改动清单

**新增**：`engine/script/HostCaps.{h,cpp}`、`engine/animation/AnimSwitch.{h,cpp}`、
`engine/scene/SpawnModel.{h,cpp}`、`tools/verify_hostcaps.py`、本篇。

**修改**：`engine/script/ScriptEngine.{h,cpp}`（`ScriptWorldActions::syncBodyFromScene` + `syncBody`
+ `setRot` / `move*` / `rotate*` 同步）、`engine/scene/InteractionRuntime.{h,cpp}`（`setBodySink`）、
`engine/physics/ScenePhysics.{h,cpp}`（`syncBodyFromScene` + `PHYS-STATIC-MOVED`）、
`runtime/RuntimeApp.{h,cpp}`（转发 + 装能力 + 打矩阵）、`runtime/main.cpp`（`--selftest hostcaps`）、
`editor/EditorApp.{h,cpp}`（装能力 + 对话 tick + 打矩阵）、`CMakeLists.txt`（新源文件）、
`tools/run_regression.py`（DEFAULT + TRIGGERS）、`tools/check_feature_surface.py`（`ALLOW_EXACT`）、
`tools/check_component_schema.py`（基线）。

TRIGGERS 只登记**独有**文件（`engine/script/HostCaps.*` / `engine/animation/AnimSwitch.*` /
`engine/scene/SpawnModel.*` / `tools/verify_hostcaps.py`）—— `ScriptEngine.*` / `RuntimeApp.*` /
`EditorApp.*` / `engine/physics/**`（横切）/ `engine/scene/Scene.*`（横切）都已被别的用例认领。

---

## 7. 未完成 / 已知问题

- **`loadScene` / `openUI` 仍是编辑器缺口**（有意，登记在案）。前者要处理编辑场景 / undo 栈 / 面板状态，
  后者要 Game UI 画布 —— 都不是"补一个 lambda"能了的事。
- **编辑器 Play 没有字幕画布**：`showDialogue` 的对话逻辑会推进、语音会播，但视口不画字幕
  （字幕是 Game.exe 的 `SubtitleBox`），已用一次性 `EDITOR-DLG-NOSUBTITLE` 记账。
- **`syncBodyFromScene` 只同步位姿，不改碰撞形状**：`scale` / `scaleBy` 刻意不同步
  （形状尺寸是建物理世界时烘进去的）—— 脚本放大一个箱子，碰撞体仍是原尺寸。
- **两个宿主都没装 `bodyPos` / `setBodyPos` / `bodyVel` / `setBodyVel` / `impulse` / `grounded`**
  （矩阵里 6 条全 0）—— 脚本读不到刚体速度、也推不动它。这一轮只做"变换 → 刚体"单向。
- **Lua 仍未接进运行时**（S0-a/b/c）：`ApiTable` 没补 `syncBodyFromScene`，能力矩阵只覆盖 `.vks` 宿主。
- **Debug 链接崩溃**（GNU ld 2.46 静默崩溃）：`Editor.exe` 与 `Game.exe` 在 Debug 下都链不出来，
  本轮验证全部走 `build-rel/bin`（`verify_hostcaps.py` 与 `verify_interaction.py` 同一条回退）。
  ⚠ 硬编码 `F.GAME` 的三个脚本（`verify_fx.py` / `verify_nav.py` / `verify_dialogue_branch.py`）
  在 Debug 修好前会撞 `WinError 1392`。
