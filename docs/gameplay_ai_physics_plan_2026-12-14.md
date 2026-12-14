# 玩法层三缺口改进方案（AI 决策 / 物理进阶 / 玩法框架去卡牌化）

2026-12-14 · 承接 [engine_gaps_2026-12-10.md](engine_gaps_2026-12-10.md) §2.1–2.3

> 本文是**方案**，不含实现。三块缺口的现状、可复用面、关键约束与落地顺序都在这里。
> 每一项的验收纪律与本仓一致：纯 CPU 自检（`--selftest <suite>`）+ `tools/verify_*.py`
> GUI 用例 + 登记 `check_feature_surface` / `run_regression`。

---

## 0. 结论先行

| 优先级 | 做什么 | 为什么这个顺序 | 主要依赖 |
|---|---|---|---|
| **P0-1** | 阵营 / 目标选择 | AI 感知与伤害目标解析**都卡在它**；`GameplayRuntime` 注释已写明"加阵营时的唯一改动点" | 无（`GameplayComponent::team` 字段已存在，只是没被用） |
| **P0-2** | 行为树内核 + 组件 + 编辑器 | AI 决策层完全缺失；`NavSystem` 头注释本来就写着"决策由脚本/**行为树**决定" | P0-1（感知要认阵营）、脚本按名调用 |
| **P0-3** | 实时时间单位（duration / cooldown）+ 判定框 | 动作玩法（FPS/ARPG/平台跳跃）缺的不是"回合制的替代品"，而是**时间单位与判定框** | 无 |
| **P1** | 布娃娃 | 物理层 90% 现成（关节 5 种 + 限位 + 马达），缺的全是"骨架 ↔ 刚体"的装配 | 骨骼（已有 UE 35 骨标准骨架） |
| **P2** | 射线悬挂车辆 | 需要新的力学模型（悬挂力 / 侧偏），但不需要新求解器 | `PhysicsWorld::raycast`（已有） |
| **P2** | 预切割破坏 | 运行时网格切割是另一个量级的工程；预切割是工业界标准做法 | 凸包 / 凸体（已有） |

**一句话**：三块缺口里，只有"玩法框架"需要动既有代码（而且只需把**时间单位**从回合抽象出来，不重写 Stats），另两块都是**在现成地基上盖新楼**。

---

## 1. 现状盘点：可复用面 vs 真缺口

### 1.1 AI

**已有的（比审计文档说的更好）**

- `engine/nav/`：`NavGrid` / `NavBake` / `NavSystem` / `NavSerialize` / `RVO`，寻路与局部避让都是完整的，且都有确定性契约（RVO 按 index 排序邻居、`(timeToImpact, index)` 双键 tie-break）。
- `NavAgentComponent` 字段已经很像一个"被驱动者"：`goal` / `hasGoal` / `reached` / `failed` / `speed` / `turnSpeed` / `arriveDist` / `repathInterval` / `autoStart`。
- 脚本 `nav` 命名空间 4 个动词：`moveTo` / `arrived` / `failed` / `stop` —— **正好是行为树动作节点要的东西**。

**真缺口**

1. **决策层**（行为树 / 状态机）零实现。
2. **感知**零实现：视野 / 听觉 / 记忆 / 目标丢失。没有感知，"发现玩家"这个条件节点根本无从写起 —— **这是最容易被漏掉的前置**。
3. **阵营语义**零实现：`GameplayRuntime::firstOtherGameplayEntity` 的注释写得很直白 —— "本引擎还没有阵营概念，所以'敌方'就是'别人'"，`GameplayComponent::team` 存在但"只用于显示分组，不影响数值"。
4. **RVO 没有被接进移动**：`NavSystem` 头注释明确说两条移动路都**不**做绕开动态障碍，而 `RvoSolver::solve()` 是"独立的每帧求解层，调用方（AI tick）自己决定何时接" —— **缺的就是那个 AI tick**。所以"10 个 NPC 对向走互相穿过去"现在是真的会穿。

### 1.2 物理

**已有的（这块地基很扎实）**

- 关节 5 种：`Fixed` / `Ball` / `Hinge` / `Slider` / `Distance`，且每种都展开成 1~6 行**标量约束**，与接触共用同一个顺序冲量求解器。
- 限位（`useLimit` / `lowerLimit` / `upperLimit`）、马达（`useMotor` / `motorSpeed` / `maxMotorForce`）、Baumgarte 位置修正、累积冲量热启动。
- 脚本 `game` 命名空间里**已有 9 个关节动词**：`joint` / `jointAnchors` / `jointAxis` / `jointLimit` / `jointMotor` / `jointOn` / `jointRemove` / `jointKind` / `jointTarget` —— 也就是说**脚本层现在就能手工搭一套关节链**。
- `PhysicsWorld` 门面齐全：固定步长 + 累加器 + 子步上限、宽相 SAP、休眠与岛唤醒、射线 / 球重叠 / 点查询、角色控制器、高度场地形。
- 骨骼：UE5 Mannequin **35 根骨的标准骨架**（骨名与层级固定），且有 `mannequinBoneDeforms(index)` 区分形变骨与非形变骨（`ik_*` / `weapon_*`）。

**真缺口**：全是"内容表达"层 —— 骨架↔刚体的自动装配、动画↔物理的切换与回写、车辆力学、破坏。

### 1.3 玩法框架

**`gameplay/` 的真实分层（这是好消息）**

```
gameplay/   纯数据 + 纯函数，不碰 ECS / asset / Vulkan  → --selftest gameplay 秒级跑完
scene/      GameplayRuntime 遍历 ecs::World 把纯函数串到实体上（scene → gameplay 单向）
```

`Stats` 的四条语义（求值顺序 Override→Flat→AddPct→MulPct→clamp、clamp 只做一次、状态走重建不走增量、伤害回传明细）是**与回合制无关的**。

**回合制假设的精确落点**（只有这几处，不是整个模块）

| 位置 | 现状 | 动作玩法需要 |
|---|---|---|
| `StatModifier::turnsLeft` | 每回合末减 1，-1 = 永久 | 秒 / 触发源（tick 源） |
| `StatusState::turnsLeft` / `dotPerTurn` | 回合 | 持续时间 + 跳伤间隔 |
| `GameplayComponent::inTurnQueue` / `gauge` | 行动条（CTB） | 冷却（cooldown） |
| `GameplayRuntime::tickTurn()` / `advance()` / `endTurn()` | 回合推进 | 实时 tick |

**真缺口**：① 时间单位是"回合" ② 没有判定框（hitbox / hurtbox）③ 没有实时玩法状态（霸体 / 硬直 / 无敌帧 / 连招取消）。

---

## 2. 方案 A · 行为树（P0-2）

### 2.1 落点与分层

沿用本仓已有的分层纪律：

```
engine/ai/BehaviorTree.{h,cpp}      纯数据 + 纯函数：节点定义、状态枚举、一次 tick
                                    不碰 ECS / Vulkan / 脚本 → --selftest ai 秒级跑完
engine/ai/Perception.{h,cpp}        纯函数：视锥 / 距离 / 遮挡判定（射线由宿主给回调）
engine/scene/AiRuntime.{h,cpp}      桥：遍历带 BehaviorTreeComponent 的实体，
                                    调纯函数，把结果落到 NavAgentComponent / 脚本动作
engine/ecs/Components.h             BehaviorTreeComponent（只存资产路径 + 黑板 + 运行态）
```

`NavSystem` **一行都不用改** —— 它头注释已经声明"它不做决策"。行为树只做一件事：**决定 `goal` 什么时候变成什么**。

### 2.2 数据模型（建议）

- **节点类型**：`Selector`（任一成功）/ `Sequence`（全部成功）/ `Parallel` / `Decorator`（Invert / Cooldown / Timeout / Retry）/ `Condition` / `Action`。
- **黑板（Blackboard）**：**必须做成组件里的显式键值表**（`std::vector<BlackboardEntry>` 或有序 map），不序列化到运行态的部分明确分开 —— 参照 `NavAgentComponent` 把"序列化字段"与"运行态"分开的写法。键名约定与 `GameplayTypes` 的属性名同一风格（`hp` / `attack`）。
- **返回三态** `Success / Failure / Running`，`Running` 让动作跨帧存活（追击、移动中）。**没有 `Running` 的行为树只能做"一次性判断"，做不了持续动作** —— 这是新手实现最常漏的一点。
- **资产格式**：JSON（与场景 / 材质同一套序列化纪律），`ai` 目录下的 `.vbt`。

### 2.3 三个必须先补的前提（否则行为树落地即卡住）

**① 阵营 / 目标选择（P0-1）**

`GameplayComponent::team` 字段已存在，只是没人用。改动点收敛在一处：

```cpp
// GameplayRuntime::firstOtherGameplayEntity —— 注释已写明：
// "加阵营时的唯一改动点：把这里换成按 team 过滤。"
```

建议同时补：目标选择按 `team` + 可选的仇恨 / 距离排序（`targetQuery`）。

**② 感知**

行为树的"条件"节点要问的问题其实只有几个：`看得见目标吗` / `距离多少` / `目标是否在攻击范围` / `上次看到是什么时候`。建议感知做成 **AiRuntime 里每 N 帧跑一次的结果缓存**（写在黑板上：`visible` / `lastSeenPos` / `lastSeenTime`），而不是让每个条件节点各查一次 —— 条件节点在一次树 tick 里可能被问很多遍。

- 视锥判定是**纯几何**（角度 + 距离 + 遮挡射线），可以做纯函数自检；
- 遮挡射线由宿主提供回调（`PhysicsWorld::raycast` 已有），感知层不认识 physics；
- **AI 的"记忆"必须进黑板而不是组件运行态**，否则存档 / 重开会丢。

**③ 脚本按名调用**

Lua 后端目前**没有"从 C++ 调用某个 Lua 函数"的入口** —— 只有反向的 `addExternalFunction`（C++ → Lua 命名空间）。行为树的动作节点如果要执行脚本，只有两条路：

- **(推荐) 新增窄接口**：`callFunction(instance, name, args)`，只允许调**实例模板表里的无参 / 固定 arity 函数**。理由：动作节点本来就应该是"一句动词"，不是"一段脚本"。
- 或者：行为树只**发事件**，脚本自己监听 —— 这会让行为树与脚本之间的因果变得不可追踪，不建议。

同时注意 Lua 后端的既有纪律：全局一个 `lua_State`、指令预算熔断、库白名单（无 io / os / debug / package）、`math.random` 摘掉。行为树叶子调用**必须走同一套预算**，否则一个叶子里的死循环会冻住全场。

### 2.4 编辑器：复用 `AnimGraphCanvas`

行为树是节点图，而 `engine/animation/AnimGraphCanvas.h` 已经有一套画布抽象：

```
CanvasNode / CanvasEdge / CanvasGraph / CanvasIssue / CanvasValidation
canvasTypeCompatible() / autoLayoutCanvas() / canvasFromJson()
```

**建议直接复用画布层**（节点拖拽 / 连线 / 类型校验 / 自动布局 / JSON 往返），只新写"行为树节点面板"（每种节点的参数表单）。行为树的画布比动画图简单（树形、无环、边有方向），复用是净赚。

调试可视化是行为树一半的价值：当前激活路径高亮 + 每个节点最后一次返回状态 + 黑板快照。没有这个，策划改完行为只能"跑起来看"。

### 2.5 确定性纪律（必须与 nav 对齐）

- 节点遍历顺序固定（子节点按下标）；
- 条件节点**不许直接用随机**；要随机必须走 `gameplay::RandomStreams` 的对应流（与卡牌"表现层的随机不能碰牌序"是同一条纪律）；
- 同输入 → 同输出，逐位；黑板键顺序稳定（用有序容器或按下标遍历）；
- 自检要有"同一棵树 + 同一黑板，跑两遍结果逐位相同"的判据。

### 2.6 坑（预判）

1. **行为树改 `goal` 与 `NavSystem::repathInterval` 会打架**：`repathInterval` 的注释写明它是**防抖**（目标每帧微动时不设下限会每帧跑 A*）。行为树的"追击"节点如果每帧把 `goal` 设成玩家位置，会把这个防抖变成"每帧 A*"。**动作节点应在目标移动超过阈值时才改 goal**，并把阈值写进节点参数。
2. **RVO 要在这里接上**：`RvoSolver::solve()` 改写的是 `agents[].vel`，`pos` 由调用方积分；而 `NavSystem::tick` 走的是"沿路径推 speed*dt"。接 RVO 需要在 AI tick 里**先把 preferredVelocity 交给 RVO，再用避让后的速度驱动移动** —— 这不是一行接入，要处理"有物理胶囊（写期望速度）"与"无（直接写 Transform）"两条路。
3. **`Running` 状态跨帧的清理**：节点被中断（父节点切走）时必须让动作**收尾**（`stop` 掉 nav、清掉正在播的动画），否则症状是"敌人一边追击一边还保持着上一个动作的移动目标"，**不报错**。

---

## 3. 方案 B · 物理进阶

### 3.1 布娃娃（P1，本块里性价比最高）

**关节层已经够用**：`Ball`（球窝）+ `Hinge`（铰链）+ 限位 + 马达，正是布娃娃要的。真正要做的是四件事：

**① 骨架 → 刚体 / 关节的自动装配**

`MannequinSkeleton` 的 35 根骨名固定，且有 `mannequinBoneDeforms()` 区分形变骨 —— 这让"按骨名表生成布娃娃"变成**数据驱动**而不是硬编码：

- 每个形变骨 → 一个胶囊 / 盒刚体（尺寸从骨的静止长度推，半径可配）；
- 相邻骨 → `Ball` 或 `Hinge` 关节（轴向由骨链方向推），**铰链限位从"人不能反折"的经验值表来**（膝 / 肘只允许一个方向弯）；
- `ik_*` / `weapon_*` 等非形变骨**不建刚体**。

建议做成**布娃娃资产**（`.vrag`，JSON）：骨名 → 形状 / 质量 / 关节类型 / 限位。这样一个人形可以有多套（轻 / 重 / 夸张）。**不要硬编码成"只有 Mannequin 能用"** —— 骨架名固定只是当前的好条件，不是约束。

**② 动画 → 物理的切换**

死亡 / 被击飞时：`AnimatorComponent` 停止驱动骨骼 → 每个肢体刚体用**当前骨骼世界变换**初始化（位置 / 朝向 / 线速度 / 角速度，后者从动画的速度推或直接给冲量）。这一步最容易出"布娃娃从 T-pose 弹开"，因为切换那一帧的姿势必须与动画**逐位衔接**。

**③ 物理 → 骨骼的回写**

求解完把每个肢体刚体的世界变换写回对应骨的世界矩阵，再按骨架层级反解 `local = inverse(parentWorld) * world`（`MannequinSkeleton` 的重定向已经用过这一手）。**必须有一帧写回验证**：刚体静止时，骨骼姿势与布娃娃姿态一致。

**④ 碰撞过滤**

相邻肢体不能互相碰撞（否则关节会被自己的接触顶开），需要"同一布娃娃内部跳过接触"或按关节邻接对过滤。`Contact` / `Narrowphase` 层要加一个**过滤回调或"同组"标记**（`RigidBody::flags` 追加一位 `kBodyNoSelfCollideGroup`，或每体带一个 `groupId`）。

**必须提前知道的两个物理限制**

- **求解器迭代数**：当前 `velocityIterations = 8` / `baumgarte = 0.2`。布娃娃是**长链**（一条腿 3~4 节），顺序冲量在长链上会明显偏软（关节被拉开、肢体像橡皮）。要么给布娃娃单独调高迭代 / 用更小步长（`fixedTimeStep` 1/120），要么接受"略微拉长"。**这是"能跑"和"看着对"的分界**，要在自检里钉住"静止布娃娃的关节最大拉伸量"。
- **不支持偏心质心**：`RigidBody` 注释写明"要支持偏心刚体，得在冲量公式里加 r_com 修正；本引擎不做"，且"所有内置形状都以质心为原点"。肢体用胶囊 / 盒（质心在几何中心）没问题，但**不能用"刚体原点 ≠ 形状原点"的摆法**，骨骼关节锚点要通过 `Joint::localAnchorA/B`（局部空间）表达。

**脚本层已经能原型**：`game.joint*` 9 个动词意味着**今天就能用脚本搭一套关节链验证手感**，不必等 C++ 装配做完。原型跑通了再固化成资产，是风险最低的路径。

### 3.2 车辆（P2）

建议做**射线悬挂车辆**（raycast vehicle），不做刚体车轮：

- 每个车轮每帧从悬挂顶端向下 `PhysicsWorld::raycast`（已有），按压缩量算弹簧力 + 阻尼力，作用在车体上；
- 轮胎力：纵向（驱动 / 制动）+ 侧向（按侧偏角或简化成"侧向速度 × 抓地系数"）；
- 引擎 / 变速箱可选（不做也能玩）；手感参数（重心、悬挂刚度、抓地曲线）做成资产。

**为什么不做刚体车轮**：车轮与地面的接触要靠窄相稳定处理高速旋转的圆柱，摩擦模型也要跟着改，而射线悬挂是工业界最成熟、算力最省、最好调的方案。

**要补的**：`PhysicsWorld` 需要一个"在某个点上施加力"的入口（`RigidBody::applyForce(f, point)` 已有，缺的是**在世界层面按射线结果施力**的封装），以及车体与地形的接触（高度场已有）。

### 3.3 破坏（P2）

**不要做运行时网格切割**。建议走**预切割（pre-fractured）**：

- 作者在编辑器里把可破坏物预先拆成若干凸块（引擎只有凸体 + 凸包，凸块正好是能直接用的形状）；
- 运行时这些凸块原本"粘"在一起（一个静态体 / 或一组由 `Fixed` 关节连起来的刚体）；
- 达到阈值（受击 / 累积伤害 / 支撑被破坏）时**解除对应关节**，每块变成独立动态刚体。

这条路的成本在**编辑器侧的切割工具**（凸分解 + 切面封口），不在运行时。而"运行时切割"要处理网格布尔、凸分解、UV / 法线重建 —— 是另一个量级的工程，且**必须先有凸分解才能做**，与预切割共用前置。

---

## 4. 方案 C · 玩法框架去卡牌化（P0-3）

### 4.1 不要重写 Stats —— 抽象时间单位

`Stats` 的属性 / 修正器 / 伤害明细是通用的，**回合制假设只在"时间的单位"上**。所以：

```
gameplay/Stats.h         加 duration（秒）与 tickInterval（跳伤间隔），与 turnsLeft 并存
gameplay/Realtime.{h,cpp} 新增：Cooldown / 持续效果 / 判定框 的**纯数据 + 纯函数**
scene/RealtimeRuntime     新增桥：每帧推进持续效果与冷却（与 GameplayRuntime 并列）
```

**关键设计决定：不要把 `TurnQueue` 删掉或改写。** 卡牌模板（`templates/card_battler`）还在用，而且回合制本身是一个合法玩法。正确做法是**让"回合"成为"tick 源"的一种**：

- 回合制：现有 `tickTurn()` 不变；
- 实时：`RealtimeRuntime::tick(dt)` 推进秒级持续效果与冷却。

这样 `GameplayRuntime::attr()` / `damage()` / `addStatus()` **一行不用改**，两个宿主都能用。

### 4.2 判定框（hitbox / hurtbox）

`TriggerComponent` 已有 Enter / Stay / Exit 事件，但它的语义是"触发器"（进入某个区域），不是"攻击判定"。动作玩法要的是：

- **攻击体**：带 owner、伤害规格（`gameplay::DamageSpec`）、一次性 / 持续、命中去重（同一目标在一次挥砍里只吃一下）；
- **受击体**：挂在角色身上，可与攻击体分属不同层；
- **判定窗口**：攻击只在动画的某几帧生效（帧数据驱动）。

**建议**：`gameplay/Realtime.h` 里定义 `HitSpec`（纯数据：伤害规格 / 形状 / 生效帧窗 / 去重策略），`scene/RealtimeRuntime` 负责每帧用 `PhysicsWorld::overlapSphere` 或窄相查询做重叠判定并结算伤害。**伤害结算仍然走 `GameplayRuntime::damage()`** —— 复用同一套护甲 / 易伤 / 明细。

### 4.3 实时玩法状态

动作玩法需要的是一组**状态标签**而不是回合：`invulnerable`（无敌帧）/ `superArmor`（霸体）/ `stun`（硬直）/ `combo window`。这些**天然就是"状态"**，建议直接做成 `StatusDef` 的一种（带 duration），而不是新开一套机制 —— 复用 `StatusSet` 的叠加 / 到期 / 重建语义。

实时状态机（连招 / 取消 / 输入缓冲）建议**留在脚本层**（脚本已有协程 `engine.wait` / `waitUntil`，写连招足够），不要在 C++ 里再发明一套 —— 除非需要编辑器可视化。

---

## 5. 落地顺序与验收

```
P0-1 阵营 ──┬─> P0-2 行为树（内核 → 组件 → 编辑器 → 感知）
            └─> P0-3 实时时间单位 + 判定框
P1  布娃娃（先用脚本 joint* 原型 → 再做资产装配 → 碰撞过滤 → 迭代数调优）
P2  车辆（射线悬挂） / 破坏（预切割）
```

每一项的验收（与本仓既有纪律一致）：

| 层 | 手段 |
|---|---|
| 纯数据 / 纯函数 | `--selftest ai` / `--selftest physics` 扩展新断言（秒级，无窗口） |
| 端到端 | `tools/verify_*.py`（GUI，**串行**、冻结时间、A/B + 对照组） |
| 元数据 | `check_feature_surface`（新 env / UI 必须登记）、`check_regression_map`、`run_regression` 的 `DEFAULT` + `TRIGGERS` |

**行为树的判据建议**：
- 纯函数层：给定树 + 黑板 + tick 序列，断言每个节点每帧的返回状态（`Running` 跨帧存活是重点）；
- 端到端：冻结两个时钟，写一个"巡逻 → 发现 → 追击 → 攻击"的最小敌人，断言 `NavAgentComponent::goal` 的**变化次数**与 `reached` 的时序，而不是只看截图。

**布娃娃的判据建议**：
- 骨架 → 刚体装配后，静止姿势与动画姿势**逐位一致**（切换那一帧不能弹）；
- 静止布娃娃的关节最大拉伸量（量化"橡皮感"）；
- 碰撞过滤：布娃娃内部不产生接触（`PhysicsStats::contactPoints` 不因自身肢体增加）。

---

## 6. 风险与不建议做的

1. **不要把行为树做成"引擎里的 AI"**。`NavSystem` 头注释已经定了调："把决策塞进来的那一刻，这套东西就变成引擎里的一个 AI，而引擎应该有 AI 的**组件**，不是 AI。"行为树的落点是**组件 + 资产**，不是 `NavSystem` 的分支。
2. **不要为了动作玩法重写 Stats**。回合制假设只在时间单位上（§4.1 表格那四行），抽象出来即可，重写会把已经钉死的四条求值语义（求值顺序 / clamp 一次 / 重建不增量 / 明细回传）全部重新置于风险中。
3. **不要做运行时网格切割**（§3.3）。
4. **不要给每个 AI 每帧全树求值**。感知与决策分开：感知按 N 帧 / 事件驱动缓存到黑板，树只在"需要重新决策"时跑（但**反应式分支**如"被打断 / 死亡"必须每帧检查）。
5. **Lua 叶子调用必须走既有预算**（全局单 state + 指令预算熔断），否则一个叶子的死循环会冻住全场，`.vks` 那条"只停一个实例"的纪律就没了。
6. **布娃娃的"橡皮感"是迭代数 / 步长问题，不是装配问题**。先接受"略微拉长"并量化（自检钉住拉伸量），再决定要不要加子步 —— 提前优化会让装配阶段的问题难以定位。

---

## 7. 现状 → 目标 的可复用面速查

| 需求 | 现成的东西 | 缺的东西 |
|---|---|---|
| 敌人沿路径走 | `NavSystem` + `NavAgentComponent` + 脚本 `nav.*` | 决策层 |
| 敌人互相让开 | `RvoSolver::solve()` | **调用它的 AI tick**（现在没人接） |
| 发现玩家 | `PhysicsWorld::raycast`（遮挡判定） | 视锥 / 记忆 / 阵营 |
| 行为可视化编辑 | `AnimGraphCanvas`（节点 / 连线 / 校验 / 布局 / JSON） | 行为树节点面板 |
| 敌人动作执行脚本 | `ScriptEngine`（协程、预算、库白名单） | C++ → Lua 按名调用 |
| 布娃娃关节 | `Joints`（5 种 + 限位 + 马达）+ 脚本 `game.joint*` | 骨架 ↔ 刚体装配、动画切换与回写、自身碰撞过滤 |
| 车辆 | `PhysicsWorld::raycast` + `applyForce(f, point)` | 悬挂 / 轮胎力学模型 |
| 破坏 | 凸体 / 凸包 / `Fixed` 关节 | 预切割编辑器工具 |
| 属性 / 状态 / 伤害 | `Stats`（四条语义已钉死）+ `GameplayRuntime` | 实时时间单位 |
| 判定框 | `TriggerComponent`（Enter/Stay/Exit）+ `overlapSphere` | 攻击体 / 受击体 / 帧窗 / 命中去重 |
