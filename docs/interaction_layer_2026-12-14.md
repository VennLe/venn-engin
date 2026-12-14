# 交互层方案：让"开门"这类交互第一次能被做出来

2026-12-14 · 承接 [gameplay_ai_physics_plan_2026-12-14.md](gameplay_ai_physics_plan_2026-12-14.md)（P0-1 阵营 / P0-2 行为树 / P0-3 实时与判定框**已完成**）

> 本文是**方案**，不含实现。现状证据、缺口定位、数据模型、落地顺序与验收纪律都在这里。

---

## 0. 结论先行

| 优先级 | 做什么 | 解决什么 | 主要依赖 |
|---|---|---|---|
| **P0-4** | **交互骨架**：纯几何交互检测 + `InteractableComponent` + 事件总线 + 脚本动词 | "谁在什么时候碰到了什么"这一层**根本不存在**；今天的门只能靠距离轮询 | P0-3 的线段—线段最近距离（已有） |
| **P0-5** | **宿主一致性**：编辑器 Play 补齐脚本能力 + 变换写进物理体 + 能力矩阵自检 | 同一份脚本在编辑器里一半动词报错、门开了墙还在 | 无 |
| **P1-1** | 状态机 + 内建 tween + 状态存档统一 | 门/拉杆/宝箱的"开→关→锁"要手写；状态存盘有三套规则 | P0-4 |
| **P1-2** | 编辑器：Interactable 面板 / 范围 gizmo / **断链检测** / 交互清单 | 配错实体、钩子、旗标时现在**没有任何提示** | P0-4、P0-2 的加载期标红纪律 |
| **P2** | 预制件（门/拉杆/宝箱/拾取）+ 脚本模板 + `.vks` API 参考文档 | 每次从零写；`docs/script_api_reference.md` 描述的是**没接进运行时的 Lua API** | P0-4、P0-5 |

> **进度（2026-12-14）**：**P0-4 / P0-5 / P1-1 / P1-2 / P2 均已完成**，实现记录依次见
> [interaction_skeleton_2026-12-14.md](interaction_skeleton_2026-12-14.md)、
> [host_consistency_2026-12-14.md](host_consistency_2026-12-14.md)、
> [state_tween_2026-12-14.md](state_tween_2026-12-14.md)、
> [link_check_2026-12-14.md](link_check_2026-12-14.md)、
> [prefabs_templates_2026-12-14.md](prefabs_templates_2026-12-14.md)。
> **S0（把 Lua 接进运行时）：S0-a 已完成**（`VksBackend` 适配层 + 契约层补齐），
> 见 [vks_backend_s0a_2026-12-14.md](vks_backend_s0a_2026-12-14.md)；
> **S0-b / S0-c 未做**。摸底结论（三个方案没预见的约束）见
> [prefabs_templates_2026-12-14.md](prefabs_templates_2026-12-14.md) §6；
> **S0-a 实现时又发现第四个契约缺口（帧模型）**，见 vks_backend 文档 §1。

**一句话**：引擎不缺零件（脚本动词 100+、触发体、角色控制器、存档、旗标都在），缺的是把零件接成 **"事件 → 条件 → 动作 → 状态"** 这条链的中间层，以及**编辑器与运行时不是同一台机器**这件事。

### 三个需要你拍板的决策点

1. **玩法语言**：继续用 `.vks`（无函数、无表、只有扁平内建 + 协程），还是把已实现的 `LuaBackend` 接进运行时？
   交互逻辑一多，`.vks` 的"没有函数定义"会从设计变成天花板；而 `docs/script_api_reference.md`（106 个函数 / 12 个命名空间）**已经是一份 Lua 文档** —— 现在照着它写，一行都跑不起来。
2. **交互检测是否允许依赖物理世界**：我建议**不依赖**（纯几何），代价是不做"被门板夹住"这类物理反馈。
3. **P0-4 的动作是否声明式**：门/拉杆/宝箱这类占 90% 的交互，建议**用数据配**（Inspector 可视化），脚本只做逃生舱。

---

## 1. 现状：一扇门今天要怎么做

### 1.1 仓库里已经有一个门，它长这样

`assets/scripts/door_timer.vks`（全文）：

```
let busy = 0
on update {
    if (busy == 0 && dist(pos(self()), pos(player())) < 3.0) {
        busy = 1
        setRot(self(), vec3(0.0, 0.0, -90.0))
        print("DOOR-OPEN", name(self()), time)
        wait(2.0)
        setRot(self(), vec3(0.0, 0.0, 0.0))
        print("DOOR-CLOSED", name(self()), time)
        busy = 0
    }
}
```

它能跑。但它是一份**把所有缺失都写在脸上的样板**：距离轮询、手写互斥锁、手写 tween（这里是瞬移）、状态存在脚本变量里、没有提示、没有条件（锁/钥匙）、没有存盘。

### 1.2 七个"错了也不报错"的坑（全部已核实）

| # | 坑 | 证据 | 症状 |
|---|---|---|---|
| 1 | **编辑器 Play 没有任何接触/触发事件** | `ContactTracker` 全仓只在 `runtime/RuntimeApp.cpp` / `runtime/main.cpp` 出现，`editor/` **0 处** | `on trigger` / `on collide` / `on exit` 三个钩子在编辑器里**永远不触发**，脚本看着是对的 |
| 2 | **交互只能靠距离轮询** | `enemy_patrol.vks` 开头注释明确写了"刻意用距离判定而不是 `on collide`" | 没有 Enter/Exit 边沿语义；`near()` 是**全扫实体再排序**（`world.near` 文档自己写了"循环里每帧调会退化成 O(n²)"） |
| 3 | **脚本改变换，物理体不一定跟** | `setPos` 只有在 `act.setBodyPos` 安装时才写刚体，而**没有任何宿主安装它**（只有自检用）；`setRot` 只写 `TransformComponent` | 门板转开了，**看不见的墙还在**；只有运动学体靠 `syncKinematicFromScene` 跟着走 |
| 4 | **静态体 / 纯触发体永远不动** | `ScenePhysics.cpp` 给"只有 TriggerComponent"的实体兜底成 **Static** 体 | "门必须是运动学体"是一条**没人告诉你的规则**，配错没有任何警告 |
| 5 | **状态存盘有三套规则** | 实例 `vars` **不存盘**；`Scene::scriptVars`（世界黑板）**存盘**（`SceneSerializer.cpp:4939`、`SaveGameState.cpp:204`）；组件要存盘必须登记 `kEntityKeys` | 读档后门"忘了自己开过"，而日志干净 |
| 6 | **编辑器 Play 缺一半脚本能力** | `EditorApp.cpp` 只装了 `player/input/joints/flags/fx/game/nav/table`；**没装** `spawn / loadScene / playAnim / playSequence / showDialogue / openUI`；两个宿主都**没装** `bodyVel / setBodyVel / impulse / grounded` | 剧本在编辑器里跑到一半报 "not available in this host"；`grounded()` 恒 false（**静默**） |
| 7 | **文档与运行时不是同一套 API** | `docs/script_api_reference.md` 由 `Game.exe --selftest api` 从 `ApiTable.cpp` 生成，是 **Lua** 的 106 个函数；运行时跑的是 `.vks` 的扁平内建（且 `LuaBackend` 从未接进运行时） | 照文档写 `world.setRot(e, v)`，`.vks` 里根本不认；连角度单位都反了（Lua 弧度 / `.vks` 度） |

### 1.3 根因判断

不是"缺一个开门功能"。缺的是两件事：

1. **中间层**：事件（谁碰了谁）→ 条件（能不能）→ 动作（做什么）→ 状态（记在哪）。现在只有"动作"这一段比较全（脚本动词），其余三段散落在脚本的 `if` 里，且每个交互都要重写一遍。
2. **编辑器与运行时不是同一台机器**：能力差集（第 1、6 条）让"在编辑器里做游戏"这条迭代回路本身不成立 —— 而这正是"制作游戏有困难"的直接来源。

---

## 2. 设计原则

1. **交互检测走纯几何，不走物理接触。**
   复用 P0-3 判定框的"线段—线段最近距离"（球 = `a == b` 的退化胶囊），**零新增几何代码**。理由：① 编辑器与运行时逐位一致，不受"编辑器没有 ContactTracker"影响；② 不受"运动学 vs 运动学被求解器整对跳过"影响；③ 交互体积直接读 `CollisionComponent` 的形状（盒 / 胶囊 / 球），触发体仍然可用，但**不要求物理世界存在**。
2. **tick 住在 `engine/scene`，编辑器与运行时共用同一份**（与 `AiRuntime` / `RealtimeRuntime` 同一纪律）。
3. **声明式优先，脚本做逃生舱。** 90% 的交互（门、拉杆、宝箱、拾取、传送点、对话）应该**在 Inspector 里配**，不该写脚本。
4. **状态只有一个存法**：进 `InteractableComponent` 的显式字段，登记 `kEntityKeys` + `ComponentSchema`。
5. **"界面上能调、实际没接线"比没有更糟**（仓库既有纪律）：每个字段都要有消费方；断链必须在**加载期**报出来，不等运行时。

---

## 3. P0-4 · 交互骨架

### 3.1 分层

```
engine/interaction/Interaction.{h,cpp}   纯数据 + 纯函数：形状重叠差分、条件求值、
                                          事件/状态表、tween 曲线
                                          不碰 ECS / Vulkan / 脚本 → --selftest interaction 秒级
engine/scene/InteractionRuntime.{h,cpp}   桥：遍历带 InteractableComponent 的实体，
                                          调纯函数，产出事件 → 派发具名钩子 / 声明式动作 / HUD 提示
engine/ecs/Components.h                   InteractableComponent（配置 + 运行态分开写）
engine/scene/SceneSerializer.cpp          往返 + kEntityKeys 登记
engine/script/*                          动词与 `on event <name>` 钩子
```

### 3.2 数据模型（草案）

```cpp
// 交互的"形状"：默认用实体自己的 CollisionComponent（触发体积），
// 没有就退化成"半径 + 高度"的胶囊 —— 与 HurtboxComponent 同一口径。
struct InteractableComponent {
    // ---- 配置（序列化）----
    bool   enabled = true;
    std::string promptKey;        // i18n 键："ui.prompt.door"；空 = 不显示提示
    std::string inputAction = "Interact";   // 走 InputMap，不是键码
    float  radius = 1.6f;         // 没有触发体积时的退化半径
    float  height = 1.8f;
    bool   needLineOfSight = false;   // true → 用物理射线挡一下（物理世界缺失时打日志并放行）
    bool   autoTrigger = false;       // true = 走进去就触发（拾取物）；false = 要按键（门）
    float  cooldown = 0.0f;           // 复用 Realtime.cpp 的 CooldownSet
    std::string state;                 // 当前状态名（进存档）
    std::vector<InteractionRule> rules;   // 见下
    std::vector<std::string> events;   // 状态变化时 emit 的具名事件

    // ---- 运行态（不序列化）----
    std::vector<ecs::EntityId> inside;  // 上一帧在里面的"谁"（差分出 Enter/Exit）
    float stateTime = 0.0f;             // 进当前状态多久了
};
```

一条**规则** = 条件 + 动作（声明式）：

```cpp
struct InteractionRule {
    std::string on;        // "interact" | "enter" | "exit" | "event:<name>"
    std::string from;      // 状态机：当前状态（空 = 任意）
    std::string to;        // 目标状态（空 = 不换状态）
    std::vector<Condition> conditions;   // flag / attr / state / team / hasItem
    std::vector<Action>    actions;      // tween / setFlag / emit / call / sound / fx
    std::string callHook;  // 逃生舱：转交脚本 `on call <name>`
};
```

### 3.3 纯函数层要提供什么

- `overlapInteractable(shape, actorCapsule) -> bool`（平方比较、不开 sqrt、显式处理退化与 NaN —— 与 P0-3 同一条纪律）
- `diffOccupancy(prev, cur) -> {entered, exited}`（**差分**产出边沿语义，自带 tracker，**不依赖物理**）
- `evalConditions(conds, ctx) -> bool`（旗标 / 属性 / 状态 / 阵营，缺哪个上下文就**明确失败**，不静默 true）
- `stepStateMachine(rules, state, event) -> {newState, actions}`（纯函数；非法转移返回"无动作"，并记一条可查的 `INTERACT-NO-RULE`）
- `tweenValue(a, b, t, ease)`

### 3.4 事件总线（"诸多类似交互"的通用胶水）

拉杆 → 门、门 → 任务系统、拾取钥匙 → 门解锁 —— 这些**不该靠脚本互相找实体**。

- `emit(name, payload)`：按名广播，**不指向具体实体**（解耦）。
- 订阅：脚本新增 `on event <name> { ... }` 钩子（与 P0-2 的 `on call` 同构，**独立第三份协程**，理由与 `callCoro` 完全相同：共用会让 `wait` 互踩）。
- 事件名走 i18n 之外的**纯标识符**（`door.opened`），登记表可查、可在编辑器里断链检测。

### 3.5 脚本动词（`.vks` 与 Lua 同一张 `ApiTable`）

```
interact.prompt(self, "ui.prompt.door")   // 也可以直接在组件里配
interact.enable(self, bool)
interact.state(self) / interact.setState(self, "open")
interact.emit("door.opened")              // 全局事件
interact.call(target, "open")             // 复用 P0-2 的具名钩子
```

⚠ 与 P0-2 同一条纪律：**加载期**用 `hasCallHook` / 事件表把打错字的目标标红，而不是运行时静默。

### 3.6 开门示例（声明式，零脚本）

```json
"interactable": {
  "enabled": true,
  "promptKey": "ui.prompt.door",
  "inputAction": "Interact",
  "state": "closed",
  "rules": [
    { "on": "interact", "from": "closed", "to": "opening",
      "conditions": [ { "flag": "has_key", "op": ">=", "value": 1 } ],
      "actions": [ { "tween": "rotZ", "to": -90, "sec": 0.8, "ease": "outCubic" },
                   { "sound": "sfx/door_open" },
                   { "emit": "door.opened" } ] },
    { "on": "interact", "from": "closed", "to": "locked",
      "conditions": [ { "flag": "has_key", "op": "<", "value": 1 } ],
      "actions": [ { "sound": "sfx/door_locked" }, { "popup": "ui.door.locked" } ] }
  ]
}
```

同一件事的**脚本版**（逃生舱）只有三行，状态/存盘/tween 都不用手写：

```
on interact {
    if (state(self()) == "closed" && getFlag("has_key") >= 1) {
        setState(self(), "opening")
        tweenRot(self(), vec3(0,0,-90), 0.8)
    }
}
```

### 3.7 验收

- `--selftest interaction`：几何重叠 / 差分 / 条件 / 状态机 / tween 曲线，全纯函数。
- `tools/verify_interaction.py`：
  - **A** 纯函数；**B** 端到端开门（走近 → 提示 → 按键 → 门开 → **关着时挡人、开着时放行**）；
    **C** 事件总线（拉杆 → `emit` → 门 `on event`）；**D** 存档往返（读档后门仍是开的）；
    **E** **编辑器 Play 与 Game.exe 同一场景日志逐行比对**（这是本轮最重要的一条）。
- 登记 `check_feature_surface`（`interaction`）+ `run_regression`（`TRIGGERS` 独占）。

---

## 4. P0-5 · 宿主一致性

1. **编辑器 Play 补齐脚本能力**：`spawn / loadScene / playAnim / playSequence / showDialogue / openUI`。
   不打算补的，必须在调用时**明确报错**（现在是"没装 = 报错"，这条已经对了，别退化成静默 0）。
2. **变换 → 物理体**：给 `ScriptHost` 加 `setBodyTransform(e, pos, rot)`，让 `setPos` / `setRot` **同一帧**写进刚体；
   并在实体是**静态体 / 纯触发体**被脚本移动时打一条 `PHYS-STATIC-MOVED`（现在只有运动学体会跟着走）。
3. **能力矩阵自检** `--selftest hostcaps`：两个宿主各自打印"装了哪些回调"，**逐项比对**，差异必须是有意为之且登记在案。
   这条能一次性把第 6 条坑变成"可查询的事实"。
4. 验收：编辑器 Play 与 Game.exe 跑同一场景、同一脚本，日志逐行相同（E 组）。

---

## 5. P1-1 · 状态机 / tween / 存档

> **已完成（2026-12-14）**，实现记录见 [state_tween_2026-12-14.md](state_tween_2026-12-14.md)。
> 落地时与本节的三处偏差：① "非法转移告警"做成了**六类死规则**的加载期校验
> （`dead-from` / `empty-event-name` / `empty-action-name` / `unknown-cond-op` /
> `shadowed` / `no-effect`），比"非法转移"覆盖面大；② 可视化编辑给的是**规则表**
> （含上移下移，因为声明顺序 = 优先级），不是状态图；③ 跨实体的**断链检测**留在 P1-2。

- 状态机表（`rules`）已在 P0-4 的数据模型里；这里补**可视化编辑**与**非法转移告警**。
- **tween 必须内建**：`tweenPos / tweenRot / tweenScale(e, target, sec, ease)`，缓动曲线纯函数。
  门、抽屉、升降台、相机推拉全部复用；**脚本不用再手写 `lerp` + `time`**。
- 存档：`InteractableComponent::state` 进 `kEntityKeys`；读档后 `stateTime` 归零（不恢复"开到一半"）。
- ⚠ 既有纪律：加读端分支必须同时登记 `kEntityKeys`，否则只刷 `SCENE-LOST … reason=reader-ignores`，
  而"写端写了读端没读"是**静默丢组件**。

## 6. P1-2 · 编辑器

> **已完成（2026-12-14）**，实现记录见 [link_check_2026-12-14.md](link_check_2026-12-14.md)。
> 落地时与本节的三处偏差：① 断链检测**只查有权威来源的四类**（实体名 / 具名钩子 / 事件名），
> **旗标 / 提示键 / `inputAction` / 音效刻意不查** —— 前三个没有声明表可比对或查了必误报
> （`GameFlags` 是运行时动态表；i18n 词典的键是英文原文而 `promptKey` 写的是 id；
> `InputMap` 可运行时重绑定且两宿主不是同一份），音效动作在 `ActionKind` 里根本不存在；
> ② 交互清单面板**只读**（本节原文即如此，改动回 Inspector 规则表）；
> ③ 范围 gizmo **只在编辑态画**（Play 期间视口是游戏画面，编辑器叠加层一律不画）。

- Inspector：Interactable 面板（提示文本 / 按键 / 半径 / 状态表 / 规则表）。**已在 P0-4 / P1-1 落地。**
- 视口：交互范围 gizmo（与触发体积同一套线框）。
- **断链检测**（最值钱的一条）：加载期检查规则里引用的实体 / 具名钩子 / 旗标 / 事件 / 音效是否存在，
  不存在就在面板标红 —— 与 P0-2"行为树叶子打错字在加载期标红"同一条纪律。
- **交互清单面板**：全场景 interactable 列表 + 谁触发谁（事件连线只读视图）。

## 7. P2 · 预制件 / 模板 / 文档

> **已完成（2026-12-14）**，实现记录见 [prefabs_templates_2026-12-14.md](prefabs_templates_2026-12-14.md)。
> 落地时与本节的三处偏差：① 预制件**不带模型**（`assets/models` 里没有门 / 拉杆 / 宝箱
> 的 mesh，五个资产只有交互体 + 规则，外观要作者自己给）；② 文档单一事实源走的是
> **"诚实版"** —— 没有把 Lua 接进运行时（那是 S0，排在 P2 之后），而是给 `.vks` 补了
> 模板 + 在 Lua 文档顶部由生成器**写死**「运行时未接入」警告，把"照着写跑不起来"
> 降级成"文档明确告诉你别照着写"；③ 顺带修掉了文档头部**已经混进版本库**的运行日志
> 污染（根因是 `Game.exe --selftest api > 文件`，日志与 markdown 都在 stdout）。

- 预制件（`Prefab` 已有）：`door` / `lever` / `chest` / `pickup` / `portal`，各带触发体积 + Interactable + 默认规则。
- 脚本模板：`assets/scripts/templates/`。
- **文档单一事实源**：要么把 `LuaBackend` 接进运行时（决策点 1），要么为 `.vks` 单独生成一份参考文档，
  并在 `docs/script_api_reference.md` 顶部写明"这份是 Lua 的，运行时未接入"。
  **现状是最坏的**：文档存在、照着写、跑不起来。

---

## 8. 风险与明确不做

- **不做**：骨骼跟随的交互判定框（先用实体级胶囊）、与 `TriggerComponent` 的双向打通（触发体仍只服务物理事件）、
  运行时网格切割式的破坏、交互的撤销/重做。
- **风险 1**：纯几何检测没有"被门板夹住"的物理反馈 —— 需要时用运动学门 + 物理接触补，别把两套混在一处。
- **风险 2**：声明式规则一旦失控会变成"第二个脚本语言"。守住边界：**规则只表达"条件 + 动作 + 状态"**，
  循环 / 复杂算法一律 `callHook` 回脚本。
- **风险 3**：`on event` 是第三份协程，热重载对账必须同时覆盖 `coro` / `callCoro` / `eventCoro`，
  否则里面全是悬垂旧 AST 指针（与 P0-2 踩过的坑同源）。

---

## 9. 决策记录（2026-12-14 晚）

用户拍板：

1. **玩法语言 → Lua 接进运行时**（`.vks` 退为遗留）。
2. **本轮范围 → P0-4 交互骨架**。

### 9.1 摸底发现：`VksBackend` 根本不存在（改变成本估算）

`IScriptBackend` 这层契约是有的，`LuaBackend` 也实现了它；但 **`.vks` 一侧没有后端实现**
—— 全仓 `public IScriptBackend` 只有 `LuaBackend` 一处，`VksBackend` 只是注释里的设想。
`ScriptRuntime`（745 行）直接持有 `ScriptEngine m_engine` + `vector<unique_ptr<ScriptInstance>>`，
而 `ScriptInstance` 是 **`.vks` 专用**结构（`vars` / `coro` / `callCoro` / 断点 / 熔断记账都在里面）。

所以"把 Lua 接进运行时"不是"加一个 if"，而是三步：

| 步骤 | 内容 | 风险 |
|---|---|---|
| **S0-a** ✅ | 写 `VksBackend`：把 `ScriptProgram` / `ScriptInstance` 适配到 `ICompiledScript` / `IScriptInstance` | 中（热重载对账 / `callCoro` / 指令预算共用必须逐位保住） |
| **S0-b** | `ScriptRuntime` 改为**按扩展名分派**，实例表、面板、控制台、断点、具名钩子全部面向 `IScriptInstance` | 高（2511 行 `ScriptSelfTest` + `verify_script.py` + 编辑器面板 + 控制台命令都挂在旧结构上） |
| **S0-c** | `LuaBackend` 真正进 tick：`on call` / 接触事件 / 预算熔断在 Lua 侧对齐 | 中（`on call` 的落点从 `.vks` 变成双后端，P0-2 的行为树叶子要同时认两种后端） |

> **S0-a 落地偏差（2026-12-14）**：
> ① 契约层除了摸底列的三个缺口，**还缺第四个 —— 帧模型**（`.vks` 是一帧一次
> `runFrame`，四个独立动词会把 `on update` 跑两遍且不报错）→ 补了
> `IScriptInstance::frame(host, ScriptFrame&)` 作为每帧唯一入口；
> ② 适配层**不接进 `ScriptRuntime`**（那是 S0-b），先用 V 组 69 条自检把
> "与直连路径逐位一致"钉死；
> ③ 错误分类是**三态**（Compile / NoHook / Runtime），只有运行期错熔断 ——
> "没这个钩子"熔断会让一个拼错的行为树叶子永久停摆整个实例。
> 详见 [vks_backend_s0a_2026-12-14.md](vks_backend_s0a_2026-12-14.md)。

⚠ **S0 是 P0-4 的前置**（交互动词要落 `ApiTable`，而 `ApiTable` 是 Lua 的唯一事实源）。
但 **P0-4 的核心（几何检测 + 组件 + 状态机 + 事件总线）是语言无关的 C++**，可以先落地。

### 9.2 修订后的执行顺序

1. **P0-4 核心（语言无关）**：`Interaction.{h,cpp}` 纯函数 + `InteractableComponent` + `InteractionRuntime`
   + 序列化 + `--selftest interaction`。脚本逃生舱先走**已有的 `.vks` `on call`**（已接线、已验证）。
2. **S0-a / S0-b**：`VksBackend` + `ScriptRuntime` 分派，回归全绿（`script` 104/0 那套不许变红）。
3. **S0-c**：Lua 进 tick；交互动词补进 `ApiTable`，`docs/script_api_reference.md` 从"纸面文档"变成真文档。
4. **P0-5** 宿主一致性（与 S0 一起做最省：编辑器 Play 的能力差集在换后端时一并对齐）。
5. P1 / P2 按原计划。

### 9.3 这条路线上必须守住的既有纪律

- `LuaBackend` 是**全局一个 `lua_State`** + 指令预算钩子 → "一个死循环冻住全场"必须靠预算兜住，
  熔断语义要与 `.vks` 一致（只停一个实例）。
- 热重载对账：`on event` 是**第三份协程**，Lua 侧对应第三个 coroutine —— 换后端时别把它并进帧协程。
- `ctx.prints` / `callNamed` 的排空纪律（AI tick 在脚本 tick 之后，`runFrame` 开头会清 prints）跨后端必须一致。
- **不改任何既有 `verify_*.py` 的行为类判据**；S0-b 会动 `ScriptRuntime` 的结构，
  盯字面量的判据若确属正当重构，按纪律改成对同一不变量的表达并说明理由。

---

## 10. 与既有纪律的对照（别重复踩）

- GUI 验证脚本**串行**跑；两轮截图对比要冻结时间；不改既有 `verify_*.py` 的行为类判据。
- 遥测判据读**窗口累计**（`win*`），不读每帧值。
- 新增组件：`ComponentSchema.h` 登记（⚠ 宏体中间不能写注释）+ `kEntityKeys` 登记。
- `--only X` 单组运行时每组自己 `write_probe()`；探针相机不能在栅格面之下。
- Debug 的 `Editor.exe` 链不出来（GNU ld 2.46 静默崩溃）→ 端到端验证用 `build-rel/bin`。
