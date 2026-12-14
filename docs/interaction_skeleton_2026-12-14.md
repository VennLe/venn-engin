# P0-4 · 交互骨架（2026-12-14）

> 方案在 [`interaction_layer_2026-12-14.md`](interaction_layer_2026-12-14.md)，本篇是**实现记录**：
> 实际落了什么、验证数字是多少、哪些没做。
>
> 一句话：引擎的零件很齐（脚本动词 100+ / 触发体 / 角色控制器 / 旗标 / 存档），缺的是
> **"谁在什么时候碰到了什么 → 能不能 → 做什么 → 记在哪"**这条链的中间三段。
> 这一轮把它补齐，代价是**只有球 / 胶囊两种交互体积**，且**规则只能改 JSON**（面板只读）。

---

## 1. 交付了什么

| 层 | 文件 | 职责 |
|---|---|---|
| 纯函数 | `engine/interaction/Interaction.{h,cpp}` | 体积几何 / 占用差分 / 条件 / 规则 / tween / 自检（零 ECS·物理·Vulkan·脚本依赖） |
| 桥 | `engine/scene/InteractionRuntime.{h,cpp}` | 遍历实体 → 差分出 Enter/Exit → 产出 Interact → 命中规则执行动作 → 推进 tween → 事件总线 → 提示宿主 |
| 桥自检 | `engine/scene/InteractionSelfTest.{h,cpp}` | 无窗口端到端（内存场景 + 脚本 + 旗标 + 输入 + 存盘往返） |
| 组件 | `engine/ecs/Components.h` · `InteractableComponent` | 体积 / 提示 / 输入 / autoTrigger / 冷却 / 状态 / 规则（+ 不序列化的运行态） |
| 序列化 | `ComponentSchema.h` · `SceneSerializer.cpp` | 表尾登记 + `kEntityKeys` + 写端 / 读端 |
| 脚本 | `ScriptEngine.{h,cpp}` | 四个内建：`interactState` / `setInteractState` / `emitEvent` / `setInteractable` |
| 宿主 | `runtime/RuntimeApp.*` · `editor/EditorApp.*` · `runtime/main.cpp` | 接线 + 遥测 + `--selftest interaction` |
| 面板 | `editor/InspectorPanel.{h,cpp}` | 最小 Inspector（体积 / 开关 / 提示 / 状态 / 规则计数） |
| 验证 | `tools/verify_interaction.py` + 回归 / 特性面 / 组件表登记 | A 纯函数+桥层、B 读端、C 宿主接线 |

**开门这件事现在的完整配置**（与 `verify_interaction.py` 的探针一致）：

```json
{ "name": "Door",
  "interactable": {
    "shape": "capsule", "radius": 1.6, "halfHeight": 1.0,
    "prompt": "ui.prompt.door", "input": "Interact", "auto": false,
    "state": "closed",
    "rules": [{ "on": "interact", "from": "closed", "to": "open",
      "actions": [
        { "kind": "tween", "channel": "rot", "to": [0, 0, -90], "sec": 0.4, "ease": "outCubic" },
        { "kind": "setFlag", "key": "door_opened", "value": 1.0 },
        { "kind": "emit", "name": "door.opened" } ] }] } }
```

要"带钥匙才能开"就在规则里加 `conditions: [{"kind":"flag","key":"has_key","op":">=","value":1}]`；
要"拉杆开这扇门"就把门的规则改成 `on: "event", "eventName: "lever.pulled"`。

---

## 2. 数据模型

`ecs::InteractableComponent`（`Components.h` 尾部）：

| 字段 | 序列化 | 说明 |
|---|---|---|
| `volume`（`interaction::VolumeSpec`） | ✅ | shape（sphere / capsule）+ radius + halfHeight + offset + enabled |
| `promptKey` | ✅ | i18n 键（`ui.prompt.door`），空 = 不提示 |
| `inputAction` | ✅ | **InputMap 动作名**（默认 `"Interact"`），不是键码 |
| `autoTrigger` | ✅ | true = 走进去就触发（拾取物 / 传送点）；false = 要按键 |
| `cooldown` | ✅ | 两次触发的最小间隔（秒），0 = 无 |
| `state` | ✅ | 当前状态名。**空 = 不被状态机接管**（`from` 非空的规则因此不会命中） |
| `rules` | ✅ | `vector<interaction::Rule>` |
| `inside` / `tweens` / `stateTime` / `cooldownLeft` / `triggers` | ❌ | 运行态：占用表 / 在跑的补间 / 状态计时 / 冷却剩余 / 累计命中 |

`tweens` 不存盘是刻意的（与 `HitRuntime` / `ai::BtState` 同一条纪律）："门开到一半"不是内容，
读档后门要么全开要么全关。

---

## 3. 纯函数层：`interaction/Interaction`

- **体积只有球与胶囊**，且**球是 `a == b` 的退化胶囊** —— 直接复用 `gameplay::HitShapeWorld`
  与 `hitShapesOverlap`（P0-3 判定框同一套），**零新增几何代码**。
  `volumeFromSpec` 刻意先转成 `HitSpec` 再调 `hitShapeFromSpec`，避免"两份几何换算各改一次"漂移。
  `radius` / `halfHeight` 是**本地尺寸**（会被世界缩放放大），`offset` 过**完整实体世界矩阵**。
- **占用差分**：`normalizeIds`（升序 + 去重）后 `diffOccupancy(prev, cur)` 出 Enter / Exit。
- **条件**：`flag` / `state` / `attr` 三种；比较符 `>= <= > < == !=`，空 = `>=`（非零即真）。
  `attr` 走 `GameplayRuntime::attr`（含状态加成），只读 `base` 的症状是"挂了加攻状态，交互条件却按基础值判"。
- **规则**：`matchRule` 按**声明顺序取第一条命中**，没有命中返回 -1。
- **动作四种**：`tween`（局部变换，**旋转用度**）/ `setFlag` / `emit` / `call`（脚本 `on call` 具名钩子，逃生舱）；
  另有规则级 `callHook`（命中后调交互体自己的钩子）。
- **tween**：`seconds <= 0` = **立刻到位**（零时长是合法配置"瞬移"，不是"永远不动"）。

四个"错了也不报错"（实现处各写一遍）：占用表不规范化 → 门反复开关；条件缺上下文返回 true →
没钥匙也能开门；多条命中不确定 → 同一场景两次跑出不同结果；零时长当成没配 → 门永远关着。

---

## 4. 桥层：`scene/InteractionRuntime`

每帧四件事：① 纯几何算出"哪些角色在哪个交互体里"并**差分**出 Enter / Exit；
② 按 `Interact` 输入（或 autoTrigger）产出 Interact；③ 交给规则执行动作、推进状态与 tween；
④ 把"玩家正站在门前"告诉宿主（提示 UI）。

**检测不走物理**，理由与 P0-3 判定框相同：编辑器 Play **没有** `ContactTracker`（全仓只在 `runtime/`），
角色（`CharacterControllerComponent`）**不在物理世界里**，而交互恰恰发生在两者之间。
换来的是确定性（纯几何 + 按实体 id 排序 = 跑两遍逐位相同）与编辑器可用。

**帧内顺序**：脚本 → 物理 / 角色移动 → 实时（`tickRealtime`）→ 交互（`tickInteraction`）。
排在脚本之后，脚本调的 `setInteractState` / `emitEvent` 才当帧生效；排在移动之后，用的才是这一帧的最终位置。
编辑器侧排在 `runCollision` 之后。

五个"错了也不报错"：

1. 占用表写回前必须 `normalizeIds`；
2. **事件两遍派发**：本遍 `emit` 的事件进 `m_next`，**下一帧**才派发（同步递归 = 拉杆↔门互相触发跑成死循环）；
   队列上限 64，写错的"自己 emit 自己"只丢事件并打 `IA-EVENT-OVERFLOW`；
3. **没有规则命中要计数并打 `IA-NORULE`**（按 `entity/kind/event/state` 去重，不刷屏）；
4. tween 写的是 `TransformComponent` 的**局部量**（门板挂在门轴下就是这个用法；静态物理体不跟）；
5. `m_scripts` / `m_flagSet` 等宿主能力为空时，`call` / `setFlag` **明确报错**，不静默成功。

**派发只给"有该事件规则"的交互体**（`dispatchEvents` 先扫一遍 `r.on == Event && r.eventName == name`），
避免对全场景做无谓的 `matchRule`。

⚠ **关于 `noRule`**：Enter / Exit 也会走 `fire()`，所以**只配了 `interact` 规则的交互体，
玩家走进去时 `winNoRule` 会 +1 并打一行 `IA-NORULE on=enter`**。这是**有意的**（`B2b.no-rule-is-counted` 钉住）：
它告诉你"这个体积走进去什么都不会发生"，在漏配 `enter` 规则时很有用 —— 但它**不是错误**，
别把它当成回归（`verify_interaction.py` 的 C 组也不拿它当判据）。

**遥测**：每帧值（`units/actors/overlaps/enters/exits/interacts/fired/noRule/tweens/events`）
与**窗口累计** `win*` 两组；**判据只读 `win*`**（1 秒才打一行，采到的是任意一帧）。
`stateLine()` 就是 `GAME-IA` / `EDITOR-IA` 那一行。

---

## 5. 脚本动词

`ScriptEngine` 追加四个内建（enum / `kBuiltins[]` / 求值器 switch 三处同步，且只在 `Builtin::Count_` 之前追加）：

| 动词 | 参数 | 落点 |
|---|---|---|
| `interactState(e)` | 1 读 | `InteractionRuntime::stateOf` |
| `setInteractState(e, s)` | 2 写 | `setState` |
| `emitEvent(name)` | 1 写 | 事件总线（下一帧派发） |
| `setInteractable(e, on)` | 2 写 | `setEnabled` |

**回调没装就报错**，不静默返回成功。`ApiTable`（Lua 侧唯一事实源）**这一轮没动** —— 等 S0-c。

---

## 6. 序列化与编辑器

- `ComponentSchema.h` **表尾**追加一行（⚠ 宏体中间不能写注释，续行符遇到注释里的换行就断）；
- `SceneSerializer.cpp`：`kEntityKeys` 登记 `"interactable"`（漏登记只会刷 `SCENE-LOST … reason=reader-ignores`，
  而写端写了读端没读是**静默丢组件**）；读端打 `SCENE-INTERACT entity=%u shape=… radius=… state=… rules=%d ok=1`，
  非 object 打 `ok=0 reason=not-an-object`；
- `InspectorPanel`：Gameplay / All 页新增 Interactable 段（锚点 `INS-IA-HEADER` / `INS-IA-BODY` / `INS-IA-REMOVE`），
  可改 Enabled / Shape / Radius / Half Height / Auto Trigger / Input Action / Cooldown / Prompt Key / State，
  **规则只读计数**（可视化编辑留给 P1）。

---

## 7. 验证

**A · 纯函数 + 桥层无窗口**（`Game.exe --selftest interaction`）：

```
INTERACTION-TOTAL pass=46 fail=0          # V 体积 / D 占用差分 / C 条件 / R 规则 / T tween
INTERACTION-BRIDGE-TOTAL pass=19 fail=0   # B1–B10 端到端（含存盘往返）
INTERACTION-ALL pass=65 fail=0
```

**B / C · 读端 + 宿主接线**（编辑器 Play 探针场景，Player + autoTrigger 门）：

```
SCENE-INTERACT entity=2 shape=capsule radius=1.600 state=closed rules=1 ok=1
EDITOR-IA units=1 actors=1 overlaps=1 winEnters=1 winExits=0 winInteracts=1 winFired=1 winNoRule=1 winEvents=1
```

`tools/verify_interaction.py` **31/31 PASS**（22 条点名判据 + 读端 3 条 + 遥测 4 条 + 收尾）。

**静态闸门**：`check_component_schema` 29 项 PASS；`check_regression_map` PASS（含报告契约 G 组）；
`check_feature_surface`：`无 UI 面: 0`，裸 env 仍是**既有 17 条**欠账（GI / 大气散射 / 阴影 BVH），**本轮未新增**。

**相邻自检无回归**：`script 104/0`、`lua 44/0`、`gameplay 288/0`、`sceneio 39/0`、`save 101/0`、`ai 140/0`。

### 验证踩到的三处

1. **Debug 的 `Game.exe` 被失败的链接写成坏文件**（首 2 字节全零，Python 报
   `OSError: [WinError 1392] 文件或目录损坏且无法读取`）→ `verify_flags.py` 加 `_usable_exe()`（按 MZ 魔数判）
   与 `resolve_game()`（Debug 优先、坏了退 `build-rel/bin`，`VENN_GAME_BIN` 可覆盖）；
2. **桥层自检覆盖了纯函数组的 `passOut`**（`INTERACTION-ALL pass=19`）→ `main.cpp` 改用两个独立计数相加；
3. **`Listener` 用 `volume.enabled=false` 时连事件也不派发** → 桥自检里改成"摆在远处但 enabled"。

### 基线同步（不是放宽判据）

`check_component_schema.py` 的三个基线随组件表一起同步：组件 48→51、可加组件子集 24→27、DEFAULT 197→207
（P0-2 / P0-3 的既有漂移在本轮一并对齐，脚本里写明了理由）。

---

## 8. 改动清单

**新增**：`engine/interaction/Interaction.{h,cpp}`、`engine/scene/InteractionRuntime.{h,cpp}`、
`engine/scene/InteractionSelfTest.{h,cpp}`、`tools/verify_interaction.py`、
`docs/interaction_layer_2026-12-14.md`（方案）、本篇。

**修改**：`engine/ecs/Components.h`（`InteractableComponent`）、`engine/ecs/ComponentSchema.h`（表尾登记）、
`engine/scene/SceneSerializer.cpp`（`kEntityKeys` + 写端 / 读端）、`engine/script/ScriptEngine.{h,cpp}`（四动词）、
`runtime/RuntimeApp.{h,cpp}` · `runtime/main.cpp` · `editor/EditorApp.{h,cpp}`（接线 / 遥测 / 自检项）、
`editor/InspectorPanel.{h,cpp}`（面板）、`CMakeLists.txt`（新源文件）、
`tools/verify_flags.py`（`resolve_game`）、`tools/run_regression.py`（DEFAULT + TRIGGERS 独占登记）、
`tools/check_feature_surface.py`（`interaction` 特性行）、`tools/check_component_schema.py`（基线）。

---

## 9. 未完成 / 已知问题

- **规则表只能改 JSON**（面板只有计数）；可视化规则编辑、状态机视图、tween 曲线预览都留给 P1。
- **提示没接 HUD**：`prompt` sink 现在只在变化时打 `GAME-IA-PROMPT` / `EDITOR-IA-PROMPT`；HUD 槽位待做。
- **脚本收不到事件**：`emit` 只进规则，**没有 `on event` 脚本钩子**（`on call` 有）。
- **Lua 还没进运行时**（S0-a/b/c，见方案 §9.1）：交互动词未补进 `ApiTable`，`docs/script_api_reference.md` 仍是纸面文档。
- **P0-5 宿主一致性**未做（编辑器 Play 的能力差集）→ **同日已补齐**，见
  [`host_consistency_2026-12-14.md`](host_consistency_2026-12-14.md)。
- **交互体积只有球 / 胶囊**：盒形要用"竖直胶囊 + 半径"近似。
- **tween 写局部变换 + 静态物理体不跟**（P0-4 时的状态）→ **P0-5 已修**：交互 tween 现在通过
  `setBodySink` 把刚体一起摆过去，静态体被挪会打 `PHYS-STATIC-MOVED`；
  但**运动学体刻意不预摆**（交给 `syncKinematicFromScene`），`scale` 通道也不同步。
- **Debug 链接崩溃**（GNU ld 2.46 静默崩溃，零诊断）：现在 `Editor.exe` **和** `Game.exe` 都链不出来，
  端到端验证全部走 `build-rel/bin`。⚠ 硬编码 `F.GAME` 的三个脚本
  （`verify_fx.py` / `verify_nav.py` / `verify_dialogue_branch.py`）在 Debug 修好前会撞 `WinError 1392` ——
  它们不走 `resolve_game()`（改它们要连资产路径一起对齐，本轮没动）。
