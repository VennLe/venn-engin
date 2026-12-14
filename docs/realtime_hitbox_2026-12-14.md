# P0-3 · 实时时间单位 + 判定框（2026-12-14）

方案文档 `docs/gameplay_ai_physics_plan_2026-12-14.md` §4 的落地。
结论先行：`tools/verify_realtime.py` **67/67 全绿**（A 35 / B 13 / C 5 / D 4 / E 10），
`--selftest gameplay` 从 255 涨到 **288/0**。

---

## 1. 调研改变了什么

方案 §4.2 写的是「用 `PhysicsWorld::overlapSphere` 做重叠判定」。
实现时改成**纯几何**（球 / 胶囊，最近距离平方比较），三条硬事实：

1. **角色不在物理世界里**。`ScenePhysics::buildSceneWorld` 只给
   `RigidBodyComponent` / `TriggerComponent` / `solid CollisionComponent` 建体，
   `CharacterControllerComponent` **一个体都不建**（角色是 `moveCharacter`
   推着一根胶囊走）。而受击体恰恰挂在角色身上 —— 用物理 overlap 会
   **打不到任何一个角色，且不报错**。这条是决定性的。
2. **编辑器 Play 的物理绑定只在 Play 态存在**（P0-2 的 `AiRuntime` 已经踩过
   `setPhysics(nullptr)`），判定框不该继承这个生命周期。
3. **确定性**：物理 broadphase 的遍历顺序不保证稳定，而伤害结算要消耗
   `streams().gameplay`（暴击）。顺序一飘，同一场景两次跑出不同结果。
   纯几何 + **按实体 id 排序**是逐位可复现的。

代价：形状只有球与胶囊（没有任意凸体 / 网格）。动作游戏的判定框 95% 是这两种；
凸体判定框（刀光）留给后面一轮，它得先解决「跟随骨骼」的问题。

---

## 2. 分层落点

```
gameplay/Realtime.{h,cpp}     冷却 / 判定框几何 / 窗口与去重（纯数据 + 纯函数）
gameplay/Stats.{h,cpp}        StatusDef 加 duration / tickInterval，StatusSet 加 tickTime(dt)
gameplay/GameplayTypes.*      StatusState 同步四个秒级字段
scene/RealtimeRuntime.{h,cpp} 桥：每帧推进 + 重叠判定 + 结算
ecs/Components.h              RealtimeComponent / HurtboxComponent
script/ScriptEngine.*         六个动词（.vks）
script/LuaBackend.cpp         六个 game.* 动词（未接线，见 §7）
```

`gameplay/` 那层仍然只依赖 `<string>` / `<vector>` / glm / `Stats.h`，
不碰 ECS / asset / Vulkan / physics —— 所以自检不需要窗口也不需要场景。

---

## 3. 秒级时钟：加一个时钟，不改旧的

回合制假设只活在「时间的单位」上，所以 `TurnQueue` **一行没动**，
卡牌模板照常用。「回合」成为「tick 源」的一种：

| | 回合制 | 实时 |
|---|---|---|
| 入口 | `StatusSet::tickTurn()` | `StatusSet::tickTime(dt)` |
| 减谁 | `turnsLeft` | `secondsLeft` |
| dot | `dotPerTurn` 每回合一次 | `dotPerTurn` 每 `tickInterval` 跳一次 |

`GameplayRuntime::attr()` / `damage()` / `addStatus()` **一行都不用改**。

### 三个「错了也不报错」的设计决定

1. **跳伤用累加器 + `while`，不是 `if`**。
   `if (acc >= interval)` 在 30fps / interval=0.1 下每帧 acc += 0.033，
   要 4 帧才发一次（本该 3.3 帧一次），而 120fps 下几乎每帧都发 ——
   症状是「**帧率越高掉血越快**」，且任意单一帧率下都看不出错。
   判据 T4 用 30fps 与 60fps 各跑 1 秒，两边都必须跳 10 次。

2. **两个时钟互不干扰**。`turnsLeft` 只被 `tickTurn()` 减，`secondsLeft`
   只被 `tickTime()` 减。宿主同时跑两个 tick = 一个「3 回合 / 3 秒」的状态
   撑 1.5 个单位，而两边各自的用例都过。所以 `RealtimeRuntime`
   **一行都不调 `tickTurn()`**。判据 T3 直接验这一条。

3. **`duration <= 0` = 不按秒计时**，默认 0 而不是「1 秒」。
   默认 1 秒会让既有全部状态在实时宿主里一秒后集体消失，
   而「既有场景逐字节不变」是硬约束。

另有两条对齐 `tickTurn()` 的语义（否则同一个状态在两个宿主里走出不同结果）：

- **先收集 dot、再推进寿命** → 到期那一跳照常结算（判据 T5）；
- **顺序 = 加入顺序**、**从后往前删**。

以及一条防爆：`kMaxDotsPerStatus = 64`，超出的累加器**清零**（不欠账 ——
欠账会在接下来几帧连续补跳，症状是「卡一下之后毒伤突然连跳十几下」）。判据 T10。

---

## 4. 冷却

`CooldownSet` 用 `vector` + 线性查（不是 `unordered_map`：存档写盘顺序要稳定）。
四条容易踩的语义：

- **`start(id, 0)` = 立刻可用（移除）**，不是「冷却 0 秒」。后者会让
  `has()` 永远为 true，UI 上是「技能图标一直转圈」。
- **覆盖而不是累加**。累加的症状是「连按两次技能，冷却变成两倍」。
- **`ready()` 对没登记过的 id 返回 true**（「没冷却就可用」），需要区分时先
  `has()`。
- **`restore()` 不覆盖 `duration`**。走 `start()` 恢复存档会把总时长盖成剩余值，
  于是「还剩 1 秒的 5 秒冷却」读档后读条变成 1/1，而 UI 上看不出任何错。
  `cooldownTotal` 这个脚本动词存在的唯一理由就是验这一条（判据 E）。

---

## 5. 判定框

### 几何：球是退化胶囊

`HitShapeWorld` 只有 `a` / `b` / `radius`，球是 `a == b`。于是重叠判定只需要
「线段-线段最近距离」**一个**函数 —— 不必为两种形状写两套代码（两套代码意味着
「球打胶囊」与「胶囊打胶囊」可能给出不同结果）。

- 全部退化情形显式处理（零长度线段 / 平行 / 点-线段），**不让除法产生 NaN**：
  NaN 参与 `<=` 恒为 false，症状是「两个明明重叠的框判成不重叠」，日志一行错都没有。
- **平方比较、不开 `sqrt`**；`!(d2 <= r*r)` 的写法让 NaN 走 false ——
  一个坏矩阵不该让判定框打全场（判据 S6a）。
- `hitShapeFromSpec` 的轴取 owner 世界矩阵的**第 2 列**（`m[2][0..2]`），不是第 2 行。
  glm 是列主序，取第 2 行得到的是**逆变换**的方向：对纯旋转它差一个转置，
  对非均匀缩放连长度都是错的。**胶囊两端对调在几何上对称，所以重叠判定不受影响**
  —— 这个错在「胶囊打胶囊」的用例里永远看不出来，只会在「谁用 a/b 的方向做别的事」
  （朝向特效 / 刀光方向）时突然变成一个方向反了的特效。判据 S7c 是唯一能钉住它的
  （非均匀缩放 + 旋转），写这条判据时才发现并修掉了这个 bug。

### 窗口与去重

- `startTime` / `endTime` 是**相对本次激活的秒**；`endTime <= 0` = 不自动结束
  （一直生效到显式 `hitStop`）。帧数据驱动（「只在动画第 12~18 帧生效」）靠这两个数。
- `Once`（挥砍 / 子弹）与 `Interval`（火焰 / 持续光束）两种去重。
- **去重表在重新激活时必须清空**。不清的症状是「第二刀砍不到人」，而第一刀一切正常
  —— 只测第一下的用例根本发现不了（判据 S9）。

---

## 6. 桥：`scene/RealtimeRuntime`

每帧：收齐受击体（**按 id 排序**）→ 收齐攻击者（**按 id 排序**）→
`GameplayRuntime::tickTime(dt)` → 冷却 + 判定框。

排序是**硬要求**：伤害结算消耗 `streams().gameplay`（暴击），而 `World::each`
的顺序随组件池的 swap-remove 变化。

### 三个「错了也不报错」的地方

1. **先判定、再推进 `elapsed`**。反过来的话脚本激活判定框的那一帧不生效，
   症状是「挥刀永远慢一帧」（与 AI tick 排在 nav 之前同一条理由）。
2. **去重记录在伤害结算之后**。唯一的例外是 `noGameplay` 那条路 —— 它**故意**记：
   配置错误不会在一次挥砍内被修好，不记的话每帧报一行会把日志淹掉
   （实测一次激活刷了 390 行）。
3. **无敌帧不记去重**。记了的话「目标在挥砍期间进了无敌帧」会导致这一刀整段失效，
   症状是「明明砍中了不掉血」。判据 C 组同时要求 `winInvuln >= 1` 与
   `winHits >= 1` —— 实现若把无敌记进去重表，`winHits` 会恒为 0。

### 查组件用自己的场景

`RealtimeRuntime` 判断「目标有没有玩法组件」时用**自己的 `m_scene`**，
不用 `m_gameplay->scene()` —— 后者要等宿主调过 `gp()` 才 attach。
用错场景查出来的答案是「没有」，症状是明明配了玩法组件却每帧报 `HIT-NOGAMEPLAY`
（本轮第一次跑 B 组就撞在这，390 帧全部误报）。宿主侧也必须走 `gp()` 而不是
直接取 `m_gameplay` 成员，否则伤害会打在**另一个场景的同名实体**上。

### 遥测

`*Stats` 每帧重置，而遥测 1 秒才打一行 —— 采到的是任意一帧。
所以「跑没跑 / 打得中吗」必须读窗口累计 `win*`（P0-2 已经踩过这条）。
两个宿主都打了 `EDITOR-RT` / `GAME-RT`，节流 1 秒。

---

## 7. 脚本动词

六个，全部作用于 **self**：`cooldownStart(id, seconds)` / `cooldownReady(id)` /
`cooldownLeft(id)` / `cooldownTotal(id)` / `hitStart(id)` / `hitStop(id)`。

与 `getAttr` / `getTeam` 同一条纪律：**宿主没装回调时报错**，不静默返回 0 ——
「冷却永远是 0（技能随便放）」与「宿主没接实时层」必须能分开。

**连招 / 取消 / 输入缓冲刻意不做成 C++ 动词**（方案 §4.3）：脚本已经有协程
（`wait` / `waitUntil`），写连招足够；在 C++ 里再发明一套状态机只会多一处
「与脚本层不同步」的地方。

Lua 侧（`game.cooldownStart` 等六个）也补上了，但 `LuaBackend` **从未接进运行时**
（`script.info` 里 `luaBackendWired: false`）—— 为「哪天接线」准备的。

---

## 8. 验证

| 组 | 内容 | 结果 |
|---|---|---|
| A | `--selftest gameplay` 的 R/S/T 33 条逐条点名 | 35/35 |
| B | 端到端命中 + 冷却（`GP-DAMAGE` 恰好 1 条 = Once 去重生效） | 13/13 |
| C | 无敌帧（`winInvuln>=1` 且 `winHits>=1` 同时成立） | 5/5 |
| D | 缺玩法组件的受击体不静默（`RT-HIT-NOGAMEPLAY`） | 4/4 |
| E | 存档往返（冷却 `left`/`total`、判定框规格、秒级状态定义与进度） | 10/10 |

既有自检全绿：`gameplay` 288/0、`script` 104/0、`lua` 44/0、`nav` 94/0、`ai` 140/0。
`check_regression_map` **PASS**；`check_feature_surface` **零新增欠账**
（失败项全是天空 / 大气 / 阴影 BVH 的既有 env 未登记）。

### 验证脚本踩到的两处

- **Debug 的 `Editor.exe` 链不出来**（P0-2 已查清：GNU ld 在 1,167,304 个输入节
  规模下静默崩溃）。脚本自动回退到 `build-rel/bin/Editor.exe`，判据是 MZ 魔数。
- **编辑器 Play 的 `simDt` 很细（约 0.0026）**，1 秒无敌要到第 391 帧才到期。
  C 组最初 `wait(2.0)` 余量太小，命中落在「最后一帧」；改成 `wait(4.0)`。

### 顺手修掉的两个既有问题

- `SCENE-LOST … reason=reader-ignores`：P0-2 加的 `ai` 键没登记进
  `kEntityKeys`（连带本轮的 `realtime` / `hurtbox` 一起补上）。
- `ComponentSchema.h` 的宏体中间**不能写注释**：行尾续行符遇到注释里的换行就断了，
  宏提前结束、后面的行变成游离代码，报的是
  `expected constructor, destructor, or type conversion` —— 与注释内容毫无关系。
  已把说明移到宏外面并在原地留了警告。

---

## 9. 改动清单

**新增**：`engine/gameplay/Realtime.{h,cpp}`、`engine/scene/RealtimeRuntime.{h,cpp}`、
`tools/verify_realtime.py`、本文件。

**修改**：`engine/gameplay/Stats.{h,cpp}`（秒级时钟 + `tickTime`）、
`engine/gameplay/GameplayTypes.{h,cpp}`（`StatusState` 四字段 + `presetInvulnerable`）、
`engine/scene/GameplayRuntime.{h,cpp}`（`tickTime(float)`）、
`engine/ecs/Components.h`（两个组件）、`engine/ecs/ComponentSchema.h`（表尾两行）、
`engine/scene/SceneSerializer.cpp`（`realtime` / `hurtbox` 块 + 状态秒级字段 +
`kEntityKeys`）、`engine/script/ScriptEngine.{h,cpp}`（六个动词）、
`engine/script/LuaBackend.cpp`（六个 `game.*`）、`runtime/RuntimeApp.{h,cpp}`、
`editor/EditorApp.{h,cpp}`、`tools/run_regression.py`、`tools/check_feature_surface.py`。

---

## 10. 未完成 / 已知问题

- **没有编辑器面板**。两个组件登记进了 `ComponentSchema`
  （`component.add realtime` / `hurtbox` 可用），脚本动词六个也在，
  但 Inspector **没有** `drawRealtimeSection` / `drawHurtboxSection` ——
  作者目前只能改场景 JSON 或走命令。特性登记里 `panel` 字段如实写了
  `component.add realtime / hurtbox`，没有假装有面板。
- **判定框只有球与胶囊**。凸体 / 网格判定框（刀光）需要先解决「跟随骨骼」。
- **判定框不跟随骨骼**。`HitSpec::offset` 是相对实体世界矩阵的本地偏移，
  挂在角色身上就跟着角色根走；「刀光跟着手骨」要接 `BoneAttachmentComponent`。
- **`LuaBackend` 仍未接线**，那六个 `game.*` 动词目前没有运行时消费者。
- **判定框与 `TriggerComponent` 没有打通**。触发器是「进入某个区域」的事件源，
  判定框是「攻击判定」，两套并存；需要时可以在 `RealtimeRuntime` 里把触发器的
  Enter 事件当成一次性的判定框激活。
