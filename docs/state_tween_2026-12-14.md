# P1-1 · 状态机 / 内建 tween / 存档统一（实现记录）

2026-12-14 · 承接 [interaction_skeleton_2026-12-14.md](interaction_skeleton_2026-12-14.md)（P0-4）
与 [host_consistency_2026-12-14.md](host_consistency_2026-12-14.md)（P0-5）
· 方案见 [interaction_layer_2026-12-14.md](interaction_layer_2026-12-14.md) §5

---

## 0. 结论

| 方案 §5 的条目 | 状态 | 落点 |
|---|---|---|
| 状态机表 + **非法转移告警** | ✅ | `interaction::validateRules`（纯函数）+ `InteractionRuntime::validateScene` + 面板标红 |
| 状态机表 **可视化编辑** | ✅ | `InspectorPanel::drawInteractableSection`（规则 / 条件 / 动作增删 + 上移下移） |
| **tween 内建**（脚本不用手写 `lerp` + `time`） | ✅ | 脚本四动词 `tweenPos / tweenRot / tweenScale / tweenStop` → `act.tweenEntity` / `act.stopTweens` |
| 存档：`state` 进 `kEntityKeys`、读档后 `stateTime` 归零 | ✅（P0-4 已写，**本轮钉住**） | 桥层自检 B18a–e |

验收：`verify_interaction.py` **49/49**（A 36 + B/C 7 + D 6），`--selftest interaction`
**INTERACTION-ALL 97/0**（纯函数 59 + 桥层 38），`verify_hostcaps.py` **40/40**
（能力表 71 → **73** 条），`SCRIPT-TOTAL 104/0` 与 `verify_interaction` 的既有判据**一条未改**。

---

## 1. 状态机校验（加载期）

### 1.1 纯函数层：`interaction::validateRules(rules, initialState)`

返回 `std::vector<RuleIssue>`（`code` / `rule` 下标 / 不含空格的 `detail`）。六类问题：

| code | 判据 | 症状（不校验的话） |
|---|---|---|
| `dead-from` | `from` 既不是初始状态、也不是任何规则的 `to` | 这条规则**永不命中**；作者去查旗标 / 按键 / 实体 |
| `empty-event-name` | `on == Event` 但事件名为空 | `emit("")` 被总线直接丢掉，规则永不命中 |
| `empty-action-name` | `emit` / `call` 动作没有名字 | 动作存在但什么都不做 |
| `unknown-cond-op` | 比较符不认识 | 条件恒 false；**状态条件写成 `>=` 会静默退化成 `==`** |
| `shadowed` | 与前面某条**同触发 + 条件逐字相同** | 声明顺序取第一条，后面这条永不命中 |
| `no-effect` | 没有 `to` / 动作 / `callHook` | 命中了什么都不发生 |

⚠ **只做一层可达性**：某个 `to` 是由一条自己就不可达的规则产生的，依赖它的 `from`
不会被判成死规则（那要不动点迭代；一层已覆盖状态名拼错 / 忘了配初始 `state` 这类手误）。

⚠ **只在加载期成立**：`validateRules` 的可达性起点是"初始状态"。跑到一半再校验，会把
**已经走过的转移**误报成死规则（门已经是 `open` → `from=closed` 看着像死规则）。
所以桥层**只在 `reset()` 之后的第一帧自动跑一次**（`m_validated`），不每帧跑。

### 1.2 桥层：`InteractionRuntime::validateScene()`

- 扫全场景交互体（按实体 id 排序），逐条打 `IA-RULE-ISSUE entity=… rule=… code=… detail=…`
  （按 `entity/rule/code/detail` 去重，不刷屏）+ 一行汇总 `IA-RULE-ISSUES units=… issues=…`；
- `reset()` 后的**第一帧自动跑**（放在 `dt <= 0` 早退**之前**：暂停 / 顿帧时也要报）；
  也可以手动调（返回条数）；
- 遥测 `winRuleIssues`（窗口累计，判据读这一组）；
- ⚠ 与 `IA-NORULE` 的分工：`IA-NORULE` 是**运行期**"有事件没规则"，
  `IA-RULE-ISSUE` 是**加载期**"这条规则根本不可能命中"。两者互不替代。

### 1.3 编辑器

`InspectorPanel::drawInteractableSection` 把 `validateRules` 的结果直接标红（规则标题 + 面板顶部
各一份），并给每条问题一句人话解释（`ruleIssueHint`）。

---

## 2. 内建 tween

### 2.1 脚本四动词

```
tweenPos(e, vec3(x,y,z), sec)            tweenRot(e, vec3(x,y,z), sec)     // 旋转是**度**
tweenPos(e, vec3(x,y,z), sec, "outCubic")                                  // 第四个参数可选
tweenStop(e)                                                               // 停在当前值
```

- 缓动名：`linear` / `inQuad` / `outQuad` / `inOutQuad` / `outCubic` / `inOutCubic`，
  省略 = `outCubic`（与规则动作的默认值一致）；曲线是纯函数 `interaction::easeValue`。
- 落点：`ScriptWorldActions::tweenEntity` / `stopTweens`（`ScriptEngine.h`）→
  `InteractionRuntime::tweenEntity` / `stopTweens`。
- ⚠ **脚本层不认识 `interaction` 的枚举**：`channel` / `ease` 传的是**名字**，认不认得由宿主判，
  返回 false 时脚本层翻译成一句可读的报错（与 `syncBodyFromScene` 只传实体同一思路）。
- ⚠ 与交互四件不同：这三个**要求显式传实体**（相机、平台、别的门板都要能动）。
- ⚠ **不要求实体是交互体** —— 抽屉 / 升降台 / 相机推拉都不是。
- `seconds <= 0` = **立刻到位**（零时长是合法配置，不是"永远不动"）。

### 2.2 桥层的不变量

- **一个实体一个通道同一时刻只有一个 tween**。新来的顶掉旧的 —— 脚本的（`m_scriptTweens`）
  和规则动作的（`InteractableComponent::tweens`）**两边都顶**。漏一边就是"两个 tween 抢一个通道"：
  列表里靠后的赢，症状是门每帧来回抖，而日志一行都没有。
- `tweenStop` **停在当前值**，不跳到终值（"停"和"取消并回滚"是两件事）。
- 位姿通道每帧同步刚体（`m_bodySink` → P0-5 的 `syncBodyFromScene`）；**缩放通道不同步**
  （碰撞形状的尺寸是建物理世界时烘进去的）。
- 实体被销毁的补间直接丢弃（否则会永远往一个死句柄上写）。
- 非法参数（无效实体 / 没有 Transform / 不认识的通道或缓动名）→ `warnOnce` + 返回 false，
  **不静默排队**。

### 2.3 宿主

两个宿主都装（`verify_hostcaps.py` 的 `MUST_BE_INSTALLED` 新增两条，矩阵 71 → **73** 条）：
runtime `73/67`、editor `73/65`，差集仍只有 `act.loadScene` / `act.openUI`。

---

## 3. 存档统一

P0-4 已经把 `state` 写进 `SceneSerializer` 并登记了 `kEntityKeys`；本轮**用自检钉住**读档语义
（B18a–e）：

| 读档后 | 值 | 理由 |
|---|---|---|
| `state` | **保留** | 这一局的进度（"这扇门开着"） |
| `stateTime` | **归零** | 不恢复"进这个状态多久了" |
| `tweens` | **清空** | 不恢复"开到一半"——门要么全开要么全关 |
| `inside` | **清空** | 站在门里读档会被当成"刚进入"（Enter 重放一次） |
| `triggers` | **归零** | 进度计数，刻意不存盘 —— **判据不能跨存档依赖它** |

⚠ 存档走 `captureSaveGame` / `applySaveGame`，与场景文件**同一条**
`entityToJson` / `entityApplyComponents`，所以这里没有第二套解析需要维护。

---

## 4. 验证数字

| 项 | 结果 |
|---|---|
| `--selftest interaction` | `INTERACTION-TOTAL 59/0`（+13 条 S 组）+ `INTERACTION-BRIDGE-TOTAL 38/0`（+19 条）= **97/0** |
| `tools/verify_interaction.py` | **49/49**（A 36 / B+C 7 / D 6） |
| `tools/verify_hostcaps.py` | **40/40**（A 10 / B 15 / C 7 / D 8） |
| `--selftest script` | `SCRIPT-TOTAL 104/0`（无回归） |
| `check_component_schema.py` | 29 项 PASS |
| `check_regression_map.py` | PASS |
| `check_feature_surface.py` | 17 条**既有**欠账，**未新增** |

新增自检点名（`verify_interaction.py` A 组）：`S2` / `S8` / `S9` / `B11c` / `B12a` / `B14a` /
`B15a` / `B16` / `B17a` / `B18b` / `B18c` / `B18d`。

D 组（编辑器 Play）：`IA-RULE-ISSUE code=dead-from` + `code=no-effect` 各一条、
**恰好两条（健康的表不误报）**、`VKS-PRINT … IA-TWEEN-START`、`winScriptTweens=2`、
没有 `IA-TWEEN-BAD*`。

---

## 5. 踩到的坑

1. **校验器不能在运行中调用**。第一版 B17 直接在主场景上调 `validateScene()`，结果把门
   （已是 `open`）和监听者（已是 `pulled`）的规则报成 `dead-from` —— 那两条转移**已经走过**了。
   改成在**独立的新场景**上验，并断言"只有那两条坏规则被报出来"（`n == 2`），
   顺带把"健康表不误报"变成判据（误报比漏报更糟：作者会为消红去改本来正确的规则）。
2. **`.vks` 的 `let` 只允许在顶层**（P0-5 已记），D 组夹具照此写。
3. **加内建动词必须三处同改**（`enum` / `kBuiltins[]` / `switch`），且**只能在 `Count_` 之前追加**
   —— 中间插一条会让后面所有动词整体错位一格，而 `static_assert` 只比长度、拦不住。

---

## 6. 改动清单

| 文件 | 改了什么 |
|---|---|
| `engine/interaction/Interaction.{h,cpp}` | `RuleIssueCode` / `RuleIssue` / `validateRules` + 自检 S 组 13 条 |
| `engine/scene/InteractionRuntime.{h,cpp}` | `tweenEntity` / `stopTweens` / `activeScriptTweens` / `validateScene` / `cancelTweensOn`；`m_scriptTweens` / `m_validated`；遥测 `winScriptTweens` / `winRuleIssues`；首帧自动校验；规则 tween 顶掉同通道旧 tween |
| `engine/scene/InteractionSelfTest.cpp` | B11–B18（脚本 tween / 通道互斥 / stop / 非法参数 / 零时长 / 加载期校验 / 存档往返）+ `nullAssets()` |
| `engine/script/ScriptEngine.{h,cpp}` | `act.tweenEntity` / `act.stopTweens`；`TweenPos/TweenRot/TweenScale/TweenStop` 四动词 |
| `engine/script/HostCaps.cpp` | 登记 `act.tweenEntity` / `act.stopTweens`（71 → 73） |
| `runtime/RuntimeApp.cpp` · `editor/EditorApp.cpp` | 两个宿主都装 tween 两件 |
| `editor/InspectorPanel.cpp` | 规则表可视化编辑 + `ruleIssueHint` 标红 |
| `tools/verify_interaction.py` | A 组 +13 条点名判据、新增 D 组（**只增不改**） |
| `tools/verify_hostcaps.py` | `MUST_BE_INSTALLED` 加两条 |

---

## 7. 明确没做

- **断链检测**（规则里引用的实体 / 具名钩子 / 旗标 / 事件 / 音效是否存在）—— 属 **P1-2**。
  本轮的 `validateRules` 只看**单张规则表内部**的自洽性，不跨实体查名字。
- **交互清单面板**（全场景 interactable 列表 + 事件连线只读视图）—— P1-2。
- **视口范围 gizmo** —— P1-2。
- **Lua 侧 `ApiTable` 未补 tween 动词** —— S0-a/b/c（把 Lua 接进运行时）未做，
  `docs/script_api_reference.md` 里仍然查不到 `tweenRot`。
- **状态机可视化（状态图）** —— 面板给的是规则表，不是图。
