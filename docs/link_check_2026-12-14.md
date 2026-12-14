# P1-2 · 断链检测 / 交互清单 / 范围 gizmo（实现记录）

2026-12-14 · 承接 [interaction_skeleton_2026-12-14.md](interaction_skeleton_2026-12-14.md)（P0-4）、
[host_consistency_2026-12-14.md](host_consistency_2026-12-14.md)（P0-5）
与 [state_tween_2026-12-14.md](state_tween_2026-12-14.md)（P1-1）
· 方案见 [interaction_layer_2026-12-14.md](interaction_layer_2026-12-14.md) §6

---

## 0. 结论

| 方案 §6 的条目 | 状态 | 落点 |
|---|---|---|
| ① Inspector Interactable 面板（提示文本 / 按键 / 半径 / 状态表 / 规则表） | ✅（P0-4 / P1-1 已落地） | `InspectorPanel::drawInteractableSection` |
| ② 视口交互范围 gizmo | ✅ | `editor/InteractableView`（品红线框，**画世界空间形状**） |
| ③ **断链检测**（加载期查跨实体引用，面板标红） | ✅ | `interaction::validateLinks`（纯函数）+ `InteractionRuntime::{validateLinks, validateLinksOf}` + `IA-LINK-ISSUE` |
| ④ **交互清单面板**（全场景列表 + 事件连线只读视图） | ✅ | `editor/InteractionPanel` + `interaction.list` / `interaction.wires` |

验收：`--selftest interaction` **INTERACTION-ALL 116/0**（纯函数 72，含 L 组 13 条；
桥层 44，含 B19 六条）；`verify_interaction.py` **66/66**（A 42 / B+C 7 / D 6 / **新增 E 11**）；
`verify_hostcaps.py` **40/40**；`SCRIPT-TOTAL 104/0` 与 `HOSTCAPS-TOTAL 8/0` 无回归。
既有判据**一条未改**（只增）。

---

## 1. 断链检测

### 1.1 设计核心：只有「有权威来源」的名字才查

方案 §6 写的是"检查规则里引用的**实体 / 具名钩子 / 旗标 / 事件 / 音效**是否存在"。
逐项核实后**只查四类**，另外三类**刻意不查**：

| 名字 | 查不查 | 理由 |
|---|---|---|
| 实体名 | ✅ `missing-target` | 场景里有一份完整的实体表（`NameComponent`），写错就是写错 |
| 具名钩子 | ✅ `missing-hook` / `missing-self-hook` | `ScriptProgram` 的钩子表是**编译产物**，权威 |
| 事件名 | ✅ `orphan-event` | 事件总线收发两端都在场景里 |
| **旗标** | ❌ | `GameFlags` 是**运行时动态表**，"未设过 = 0"是它的正确语义；**没有任何声明表**可比对 → 查它必然把"第 3 章才设的旗标"误报成断链 |
| **提示键** `promptKey` | ❌ | 写的是 `ui.prompt.door` 这种 id，而 i18n 词典（`engine/i18n/ZhTable.cpp`）的键是**英文原文**，两者不是同一张表 |
| **`inputAction`** | ❌ | 动作可运行时重绑定、也可能由宿主启动时 `defineAction`；编辑器与运行时不是同一份 `InputMap`（P0-5 已钉） |
| **音效** | ❌ | `ActionKind` 只有 `Tween / SetFlag / Emit / Call` —— **根本没有音效动作**，无从查起 |

### 1.2 「查不了就闭嘴」——与「条件缺上下文 = false」刻意相反

`LinkContext` 的回调**全部可空**，空 = 这一类查不了 = **不报**。
误报比漏报更糟（P1-1 已钉：作者会为消红去改本来正确的规则）。三条闭嘴：

1. **脚本没编译成功 / 没加载** → `hookOnEntity` 置 `*known = false` → 不报。
   把"脚本没编译好"报成"钩子不存在"会逼作者去改本来正确的规则。
2. **实体没有 `ScriptComponent`** → `*known = true` + 返回 false —— 钩子**确定**不存在，照报。
3. **脚本里出现动态 `emitEvent(变量)`** → `scanEmitLiterals` 返回 false →
   `eventBusKnown = false` → **悬空事件检查整体关闭**（字面量扫不全就不拿它当证据）。

### 1.3 纯函数层：`interaction::validateLinks(rules, ctx)`

返回 `std::vector<LinkIssue>`（`code` / `rule` 下标 / 不含空格的 `detail`），按 (规则下标, 检出顺序) 排列。

- 空 `target` = 交互体**自己** → 桥层按当前实体查脚本，**不去名字表再找一遍**（同名实体有多个时会更糟）。
- **目标不存在时只报一条**（`missing-target`）就 `continue` —— 钩子自然也查不了，
  同一处配错不刷两行红。
- 空 `name` 交给 `validateRules` 的 `empty-action-name`，**不重复报**。
- 悬空事件的前提是 `eventBusKnown`：**只有发射端存在**才是悬空判断可信的依据，
  不是"场景里提到过事件"（见 §5 坑 1）。

### 1.4 桥层：名字表 + 两个入口

```cpp
struct LinkTables {
    std::set<std::string> entityNames;                  // 场景里所有实体名
    std::set<std::string> emittedEvents;                // 全场景会 emit 的事件名
    std::vector<std::pair<std::string, std::string>> emitters;   // 事件名 → 谁发
    std::vector<std::pair<std::string, std::string>> listeners;  // 事件名 → 谁收
    bool eventBusKnown = false;                         // false = 悬空检查已关
};
```

- `buildLinkTables()` —— **唯一一份**跨实体名字解析，`validateLinks()`（全场景）与
  `validateLinksOf(e)`（面板按需）**共用**。两份实现必然漂移，症状是"Inspector 说断了、
  清单面板说没断"这种最难查的错。
- `validateLinks()` —— 逐实体（按 id 排序）打 `IA-LINK-ISSUE entity=… rule=… code=… detail=…`
  （按 `entity/rule/code/detail` 去重）+ 汇总 `IA-LINK-ISSUES units=… issues=…`；
  遥测 `winLinkIssues`（窗口累计，判据读这一组）。
- **与规则校验一起在 `!m_validated` 时跑**（放在 `dt <= 0` 早退之前）：两者都在加载期成立，
  分两处跑容易漏掉一处。
- `reset()` 清 `m_links` 与 `m_linksBuilt`。

---

## 2. 视口范围 gizmo（`editor/InteractableView`）

- **画世界空间形状**：线框由 `interaction::volumeFromSpec(spec, worldMatrix)` 的结果
  （世界线段 `a→b` + 半径）生成，**不是**拿本地 `radius` / `halfHeight` 自己拼一遍。
  两份几何换算必然漂移，症状是"线框比判定区小一圈"这种只能靠肉眼量出来的错 —— 而 gizmo 的
  全部价值就是"画的就是判的"。实体有旋转 / 缩放 / offset 时尤其要命。
- **球 = `a == b` 的退化胶囊**，两条路径走同一段代码（与 `gameplay::HitShapeWorld` 同口径）。
  经线 12 条 + 纬线环 4 圈（球时上下赤道环重合，去掉一个）。
- 颜色：普通**品红** / 选中**亮粉** / **关掉**的交互体**暗灰**（关掉后不产出任何事件，
  画成正常色会让作者以为它还在工作）。
- **刻意不合并进 `ColliderView`**：一个是"挡住人的"、一个是"能交互的"，同一实体上两者可共存，
  颜色必须不同。
- **只在编辑态画**（Play 期间视口是游戏画面，编辑器叠加层一律不画）；视口显示菜单有
  `Interaction volumes` 开关（关掉只画选中项）。
- 自动化签名：`MYVK_LOG_RECTS=1` 下打 `INTERACTABLE-SIG '<name>' shape=… rules=… enabled=…`
  （只在签名变化时打）。

---

## 3. 交互清单面板（`editor/InteractionPanel`）

- **只读**（方案 §6 明确要求）：事件连线是跨实体的，改一端会影响另一端；放进这个面板编辑
  等于把"声明顺序 = 优先级"这条最微妙的不变量交给一个看不见规则表的界面。改动回 Inspector。
- **不持有场景 / 运行时**，全部走注入回调（`setLinkQuery` / `setWires`）——
  与 `BehaviorTreePanel` 同一条边界。这让"按钮"和"控制台命令"能走**同一个**函数，判据才验得到。
- 清单行按**实体 id 排序**（顺序必须确定，否则截图 / 断言随机红）；
  死规则直接调纯函数 `validateRules`（单表内部，不需要运行时），断链问回调（**查不了就留 0**）。
- 事件连线：悬空（有人收没人发 / 反过来）标橙。
- 命令入口与面板同一条路：
  `interaction.list` → `IA-LIST units=… rules=… dead=… links=…`；
  `interaction.wires` → 每行 `IA-WIRE event=… emitters=… listeners=… orphan=…`
  （名字里的空格换成 `_`，日志解析硬约定）。
- 界面字面量全部包 `TRL()`，控件不传 format 串（i18n 闸门）。

---

## 4. 验证数字

| 项 | 结果 |
|---|---|
| `--selftest interaction` | `INTERACTION-TOTAL 72/0`（+13 条 L 组）+ `INTERACTION-BRIDGE-TOTAL 44/0`（+6 条 B19）= **116/0** |
| `tools/verify_interaction.py` | **66/66**（A 42 / B+C 7 / D 6 / **E 11**） |
| `tools/verify_hostcaps.py` | **40/40** |
| `--selftest script` | `SCRIPT-TOTAL 104/0`（无回归） |
| `--selftest hostcaps` | `HOSTCAPS-TOTAL 8/0`（无回归） |
| `check_component_schema.py` | 29 项 PASS |
| `check_regression_map.py` | PASS（新增 `editor/InteractableView.*` / `editor/InteractionPanel.*` 登记） |
| `check_feature_surface.py` | 17 条**既有**欠账，**未新增**（`MYVK_LOG_RECTS` 已在白名单） |

新增自检点名（`verify_interaction.py` A 组）：`L2` / `L5` / `L7` / `L8` / `B19a` / `B19f`。

**E 组**（新增 11 条，分三趟编辑器）：
- **Play 一趟**验断链：`orphan-event` / `missing-target` / `missing-hook` 各一，
  且**恰好 3 条**（`Healthy` / `Lever` 不误报）；
- **编辑态单独一趟**验 gizmo（`INTERACTABLE-SIG` + `rules=1`）—— 线框只在编辑态画，
  不能搭 Play 那次的便车；
- **两条命令各一趟**验清单与连线（`units=3`、`door.opend orphan=1`、`door.opened orphan=0`）。

---

## 5. 踩到的坑

1. **`anyEmitter` 才是悬空判断可信的前提，不是"场景里提到过事件"**。
   第一版把 `anyEvent` 定义成"场景里提到过事件（监听端也算）"，于是"只有一个悬空监听"
   的场景反而被当成有事件系统、照样报 —— 拿它当证据会把正在配的关卡报成一片红。
   改为**只有发射端存在**才算（规则 `emit` 动作 + 脚本字面量 emit）。修后 B19 全绿。
2. **编辑态 `m_ia` 从没 attach 过**。`tickInteraction` 只在 **Play** 里跑，所以编辑态下
   `ready()` 恒假 → 面板与命令全部静默返回空。症状是"清单面板打开是空的、控制台打
   `IA-WIRE none`、断链一条不报" —— **看起来像"没有断链"，其实是根本没查**。
   新增 `EditorApp::ensureInteractionAttached()`（只装读侧：不 tick、不装输入 / 玩家 / 旗标 sink）。
3. **编辑态 `m_ia.reset()` 每帧都跑**（`EditorApp.cpp` 的 `!usingRuntime()` 分支），
   名字表每帧被作废而场景指针没变 → `ensureInteractionAttached` 的早退条件只比场景指针时，
   面板一直拿上一局的旧名字表。修：桥层公开 `linkTablesBuilt()`，早退条件带上它。
4. **`linkIssuesOf` 第一版自己攒名字表** —— 在 `EditorApp` 里重建了一份 `LinkContext` / 钩子查询，
   与桥层逻辑重复。当场判定违反"两份跨实体名字解析必然漂移"纪律，重构为桥层提供
   `validateLinksOf(e)` + `buildLinkTables()`，`EditorApp` 只做转发。
5. **`run_probe_cmd` 每次调用末尾删探针** → 上一条命令跑完就删了，下一条加载到空场景
   （表现为"`interaction.wires` 打出 `none` 而手工单跑是对的"）。修：`run_probe_cmd` 不删探针，
   E 组末尾统一 `remove_probe()`。
6. **`wait_tag` 提前返回** —— `IA-WIRE ` 这种前缀会匹配到面板每帧打的行就 break，
   命令真正的输出还在后面。改为只挑**命令才会打**的片段（`IA-LIST units=` / `IA-WIRE event=`）。

---

## 6. 改动清单

| 文件 | 改了什么 |
|---|---|
| `engine/interaction/Interaction.{h,cpp}` | `LinkIssueCode` / `LinkIssue` / `LinkContext` / `linkIssueCodeName` / `validateLinks` + 自检 L 组 13 条 |
| `engine/scene/InteractionRuntime.{h,cpp}` | `LinkTables` / `buildLinkTables` / `linkTables` / `linkTablesBuilt` / `validateLinks` / `validateLinksOf`；`scanEmitLiterals`；`m_links` / `m_linksBuilt`；遥测 `winLinkIssues`；首帧与规则校验一起跑 |
| `engine/scene/InteractionSelfTest.cpp` | B19a–f（只报断链 / 计数 / 名字表 / `eventBusKnown` / 无发射端闭嘴） |
| `editor/InteractableView.{h,cpp}` | **新建**：交互体积线框（世界空间形状 / 品红 / 只在编辑态） |
| `editor/InteractionPanel.{h,cpp}` | **新建**：只读交互清单 + 事件连线 + `listLine` / `wiresLine` |
| `editor/InspectorPanel.{h,cpp}` | `setLinkQuery` + `linkIssueHint`；断链用橙色 `?` 与死规则的红 `!` **分两组**；规则标题在 `dead \|\| broken` 时变色 |
| `editor/ViewportPanel.{h,cpp}` | 画线框（碰撞框之后、手柄之前）+ `Interaction volumes` 显示开关 |
| `editor/EditorApp.{h,cpp}` | `m_iaPanel` / `panelDrawInteraction` / `linkIssuesOf` / `interactionWires` / `ensureInteractionAttached` / `m_iaLinkScene`；面板表新增 `interaction`；控制台 `interaction.list` / `interaction.wires` |
| `tools/verify_interaction.py` | `run_probe_cmd` + **E 组 11 条** + A 组 6 条点名（**只增不改**） |
| `tools/run_regression.py` | `verify_interaction` 的 `TRIGGERS` 补 `editor/InteractableView.*` / `editor/InteractionPanel.*`（本轮独有） |

---

## 7. 明确没做

- **旗标 / 提示键 / `inputAction` / 音效不查** —— 见 §1.1，前三个无权威表或查了必误报，
  音效动作根本不存在。理由逐条写在 `Interaction.h` 头注释里。
- **交互清单面板只读** —— 方案 §6 明确要求；改动回 Inspector 规则表。
- **状态机状态图** —— 仍未做（P1-1 已记：面板给的是规则表）。
- **Lua 侧 `ApiTable` 未补 tween / 交互动词** —— S0-a/b/c（把 Lua 接进运行时）未做，
  `docs/script_api_reference.md` 是 **Lua** 的 106 个函数，`.vks` 一行都跑不起来。
