# 阵营 / 目标选择（P0-1）

2026-12-14 · 承接 [gameplay_ai_physics_plan_2026-12-14.md](gameplay_ai_physics_plan_2026-12-14.md) §0 的 P0-1

---

## 0. 做了什么

`ecs::GameplayComponent::team` 早就存在，但注释写着「只用于显示分组，不影响数值」；
`GameplayRuntime::firstOtherGameplayEntity` 的注释更直白 ——

> 本引擎还没有阵营概念，所以"敌方"就是"别人"。

这一轮把 `team` 变成**真正的阵营语义**，并让卡牌目标解析、脚本动词都按它走。
它是 P0-2（行为树）的前置：AI 的"发现敌人"条件节点没有阵营就无从写起。

**核心约束：既有场景必须逐字节不变。** 全仓场景文件里**一个 `team` 字段都没写**
（全部缺省 0），如果直接按"team 不同才是敌人"过滤，`target=enemy` 的牌会一夜之间
打不出伤害（`missed=1`，而牌正常进弃牌堆，看不出是阵营问题）。

---

## 1. 阵营语义（`engine/gameplay/Team.{h,cpp}`）

纯数据 + 纯函数，不碰 ECS —— 与 `gameplay/` 那一层的既有纪律一致
（`--selftest gameplay` 不需要场景与设备）。

```cpp
enum class TeamRelation : int { Ally = 0, Enemy = 1 };

TeamRelation teamRelation(int teamA, int teamB);          // 不同即敌对，对称
bool teamsAreDistinguished(const std::vector<int>& teams); // 至少两个不同的值
```

**两条规则，都是"两种实现都看起来很合理"的地方，所以写死在一处：**

1. **关系只看 team 值，且对称**。本轮**不做敌对表**（`0` 与 `1` 敌对、`1` 与 `2` 友方
   那种）—— 那需要作者维护一张关系矩阵，而"三方混战"用"两两不同即互相敌对"就能覆盖，
   且不会有"表没配全"的静默错误。
2. **没有阵营区分时，"敌方"没有定义**。调用方必须先问 `teamsAreDistinguished()`，
   没有区分时退化成旧语义"除自己以外的都是别人"。

⚠ 纯函数层**不区分"自己"**：同一个实体与另一个同 team 实体的 team 值相同，
函数给不出区别。"是不是自己"由运行时按**实体 id** 判（`relationOf`）。

---

## 2. 兼容退化（本轮最要紧的一格）

| 场景 | `hasTeamDistinction()` | `enemiesOf(e)` | `alliesOf(e)` |
|---|---|---|---|
| 有两个以上不同 team | true | team 不同的（不含自己） | team 相同的（**含**自己） |
| 全场景 team 相同（含全 0） | false | 除自己以外全部（**旧行为**） | 只有自己（**旧行为**） |

`GameplayRuntime` 的每个关系 / 列表查询都先问一次 `hasTeamDistinction()`，
所以既有场景的卡牌目标解析、随机目标、`AllAllies` 全部逐字节不变。

代价是"一个场景里所有单位都是 team 0"永远被当成无阵营 —— 这是刻意的兼容选择。

---

## 3. `GameplayRuntime` 的阵营 API

```cpp
int  teamOf(ecs::Entity e, int fallback = 0) const;
bool hasTeamDistinction() const;
gameplay::TeamRelation relationOf(ecs::Entity a, ecs::Entity b) const;
bool isEnemyOf(ecs::Entity a, ecs::Entity b) const;   // 自己永远不是自己的敌人
bool isAllyOf(ecs::Entity a, ecs::Entity b) const;    // 含自己
std::vector<ecs::Entity> enemiesOf(ecs::Entity e) const;  // 不含自己
std::vector<ecs::Entity> alliesOf(ecs::Entity e) const;   // 含自己
ecs::Entity firstEnemyOf(ecs::Entity exclude) const;
```

**`firstOtherGameplayEntity` 改名成 `firstEnemyOf`**（3 个调用点同步更新）。
旧名字的语义是"第一个别人"，阵营引入后那个名字是**错的**（会把友军当目标），
留着比改名更危险。

`enemiesOf` / `alliesOf` 只问一次 `hasTeamDistinction()` —— 逐个实体调 `relationOf`
会让每次比较都重扫一遍场景（O(n²)），单位数几十时无所谓，但那是白花的。

---

## 4. `castCard` 的目标解析

| `CardTarget` | 之前 | 现在 |
|---|---|---|
| `Enemy` | `comp(target) && target.id != owner.id` | `comp(target) && isEnemyOf(owner, target)` |
| `AllEnemies` | 除自己以外全部 | `enemiesOf(owner)` |
| `Random` | 从上面那个池里抽 | 同上（池已变成敌方） |
| `Self` | owner | owner（不变） |
| `AllAllies` | owner（"我方 = 自己一个人"） | `alliesOf(owner)`（无区分时仍只有自己） |

`Enemy` 那条多出来的校验是必要的：`castCard` 是**公开入口**，脚本可以显式传任何实体，
不校验的话"友军被打"会静默发生。

---

## 5. 脚本动词

**Lua**（显式实体参数，与 `game.stat` 一致）

| 动词 | 签名 | 说明 |
|---|---|---|
| `game.team` | `entity -> number` | 没有玩法组件 → 0 |
| `game.setTeam` | `entity, integer -> boolean` | **没有玩法组件 → false 且什么都不做**（不凭空 `add` 一个不完整的玩法单位） |
| `game.isEnemy` | `entity, entity -> boolean` | 第二个是不是第一个的敌人 |
| `game.enemyCount` | `entity -> integer` | 敌方数量 |
| `game.enemies` | `entity -> entity[]` | 敌方列表；没有敌人 → **空表**（不是 nil） |

**`.vks`**（`team()` / `setTeam(n)` / `enemyCount()` 作用于 self，`isEnemy(e)` 显式传对方）

⚠ 两个后端都遵守既有纪律：**宿主要没装回调就报错**，不静默返回 0 ——
"阵营永远是 0"和"宿主没接"必须能分开（与 `gameplayHasAttr` 同一条）。

`ScriptHost::act` 加了 5 个回调，**编辑器 Play 与 Game.exe 两端都接**（不接的话症状是
"编辑器里阵营永远是 0、Game.exe 里正常"）。

---

## 6. 验证

### 6.1 纯函数：`--selftest gameplay` 的 Q 组 **12/12**

关系判定 / 对称性 / 负 team 不特判 / 区分判定（空 / 单个 / 全相同 / 两值 / 三方 /
只有最后一个不同）/ 便捷谓词一致 / 名字。

`GAMEPLAY-TOTAL pass=255 fail=0`（原 243 + Q 组 12）。

### 6.2 端到端：`tools/verify_team.py` **26/26**

| 组 | 场景 | 实测 |
|---|---|---|
| A 纯函数 | Q 组逐条点名 | 14/14 |
| **B 有阵营区分** | 2×team0 + 1×team1 | `team()=0`、`enemyCount()=1`、`isEnemy(TeamEnemy)=true`、`isEnemy(TeamAlly)=false` |
| **C 无阵营区分** | 3×team0 | `team()=0`、`enemyCount()=2`、`isEnemy(别人)=true`、`isEnemy(另一个别人)=true` |

C 组是本轮的回归护栏 —— 它证明"没有阵营区分时退化成旧行为"真的成立。

### 6.3 回归

| 用例 | 结果 |
|---|---|
| `verify_cards` | **PASS**（卡牌目标解析 + 同步后的 255 条判据） |
| `verify_gameplay` | **PASS**（含 `team` 字段的存档往返） |
| `verify_script` | **PASS** 23/23 |
| `verify_inspector` | PASS |
| `--selftest script` / `--selftest lua` | `SCRIPT-TOTAL 104/0` / `LUA-TOTAL 44/0` |
| `check_regression_map` | **PASS** |
| `check_feature_surface` | 17 条失败 —— **全是既有欠账**，本轮零新增（`team` 已登记） |

---

## 7. 改动清单

| 文件 | 改了什么 |
|---|---|
| `engine/gameplay/Team.{h,cpp}` | **新增**，阵营关系纯函数 |
| `engine/scene/GameplayRuntime.{h,cpp}` | 8 个阵营查询；`firstOtherGameplayEntity` → `firstEnemyOf`；`castCard` 目标解析按阵营 |
| `engine/gameplay/GameplaySelfTest.cpp` | Q 组 12 条断言 |
| `engine/ecs/Components.h` | `team` 注释更新（不再是"只用于显示分组"） |
| `engine/script/ScriptEngine.{h,cpp}` | `act` 加 5 个回调；`.vks` enum / kBuiltins / `Evaluator::call` 三处同步 |
| `engine/script/LuaBackend.cpp` | 5 个 `l_game_*` + kImpls 登记 |
| `engine/script/ApiTable.cpp` | 5 条 API 登记 |
| `runtime/RuntimeApp.cpp` / `editor/EditorApp.cpp` | 两端填充 5 个回调 |
| `editor/InspectorPanel.cpp` | team 范围 0..1 → 0..15；hint 说明阵营语义 |
| `tools/verify_team.py` | **新增**，26 条断言 |
| `tools/verify_cards.py` | 条数基线 243 → 255（见 §8） |
| `tools/check_feature_surface.py` | 登记 `team` 特性 |
| `tools/run_regression.py` | `DEFAULT` + `TRIGGERS` 登记 `verify_team` |

---

## 8. 判据改动说明

`verify_cards.py` 的 A 组有一条 `pass=243 fail=0` 的判据，注释写着
「⚠ 加断言时必须同步改这个数 —— 不然"少跑了一组"看不出来」。

这条守的**不变量是"条数 = 已知各组之和"**，不是 `243` 这个字面量。新增 Q 组 12 条后
基线必须跟着走，改成 `pass=255 fail=0` 并注明来源 —— 与上一轮
`MaterialSelfTest` 的位序掩码追加 bit 27 后同步 `0x7FFFFFFu` → `0xFFFFFFFu`
是同一类处理。**行为类判据（像素差 / 三角形数 / 伤害数值）一条没动。**

---

## 9. 还没做的

- **敌对表**：现在只有"team 不同即敌对"。要支持"0 与 1 敌对、1 与 2 友方"需要一张
  关系矩阵，且要防"表没配全"的静默错误。
- **感知**：视野 / 听觉 / 记忆 / 目标丢失 —— 行为树（P0-2）的条件节点要问的问题，
  现在只有阵营这个前置。
- **仇恨 / 目标优先级**：`firstEnemyOf` 取的是"第一个敌方"，没有按距离或仇恨排序。
- **中立阵营**：负 team 目前只是"另一个不同的值"，没有中立语义（不主动攻击、
  被打了才还手）。
- **卡牌配表里的阵营**：`CardDef` 没有"只打某个阵营"的表达，现在只有
  Enemy / AllEnemies / Self / AllAllies / Random / None 六种目标。
