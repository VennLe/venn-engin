# P2 · 预制件 / 脚本模板 / 文档单一事实源（实现记录）

2026-12-14 · 承接 [link_check_2026-12-14.md](link_check_2026-12-14.md)（P1-2）
· 方案见 [interaction_layer_2026-12-14.md](interaction_layer_2026-12-14.md) §7

---

## 0. 结论

| 方案 §7 的条目 | 状态 | 落点 |
|---|---|---|
| 预制件 `door` / `lever` / `chest` / `pickup` / `portal` | ✅ | `assets/prefabs/*.vprefab.json`（各带触发体积 + `InteractableComponent` + 默认规则） |
| 脚本模板 `assets/scripts/templates/` | ✅ | `interact_hook.vks` / `teleport.vks` / `timed_state.vks` |
| **文档单一事实源** | ✅（**诚实版**） | 新增 `--selftest apidoc` 直接落盘（不再靠 shell 重定向）；Lua 文档顶部由生成器写死「运行时未接入」警告 |

验收：`--selftest prefab` **PREFAB-TOTAL 71/0**（+35 条）、`--selftest script`
**SCRIPT-TOTAL 113/0**（+9 条）、`verify_prefab.py` **PASS**（A~F 组，含新增 F 组 7 条）、
`INTERACTION-ALL 116/0`、`HOSTCAPS-TOTAL 8/0` 无回归；`check_regression_map` PASS、
`check_component_schema` 29 项 PASS。

> ⚠ **S0（把 Lua 接进运行时）本轮未做** —— 用户拍板要做，但按约定的顺序
> 「先 P2 三条，再 S0 三步」，本轮只交付 P2。S0 的摸底结论见 §5。

---

## 1. 预制件五件

`Prefab` 系统（G18）此前已完备（解析 / 实例化 / 覆盖 / Apply / Revert / `syncInstances` + 自检），
**但 `assets/` 下一个预制件资产都没有** —— 本轮是纯新增资产。

| 资产 | 节点 | 交互 | 语义 |
|---|---|---|---|
| `door` | 1 | 按键 | `closed → open` 转 90° + `emit door.opened` + `setFlag door_opened`；再按关回去 |
| `lever` | 1 | 按键 | `off → on` 扳 45° + `emit lever.pulled`；再按扳回 |
| `chest` | 1 | 按键 | `closed → open` 翻盖 + `emit chest.opened`；**开了关不上**（一次性语义） |
| `pickup` | 1 | **auto** | 走进去就拿：缩到 0 + `emit pickup.taken`；第二条是「吸收重复进入」的规则 |
| `portal` | 2 | **auto** | 走进去 `call teleport` 回脚本；第二个节点 `PortalTarget` 是落点 |

### 1.1 三处「差点做错」的地方（都写进了资产注释）

1. **门不能自己 emit 一个自己又监听的事件**。事件总线**不排除发射者自己**
   （`dispatchEvents` 遍历全场景），下一帧会再命中一次 tween —— 而 P1-1 钉过
   「一个实体一个通道同时只有一个 tween，新来的顶掉旧的」，症状是**门开到一半动画重启**。
   所以门 emit 的是给**别人**听的 `door.opened` / `door.closed`，自己只靠 `interact` 驱动。
2. **门板不能设 `enabled: false`**。第一版把「门框 + 门板」拆成两个节点、门板禁用，
   但 `dispatchEvents` 和 tick 主循环**都会跳过禁用的交互体** —— 那样门板收不到事件。
   改回单节点。
3. **portal 不能用状态机防重复**。第一版写了 `idle → firing` / `firing → idle` 两条规则，
   而 `autoTrigger` **每次进入都触发**，结果是**每隔一次才生效**。防刷屏交给 `cooldown`。

### 1.2 规则动作的能力边界（写进资产注释，免得作者以为是 bug）

- **tween 只作用于交互体自己**（`InteractionRuntime::applyRule` 用 `self`）——
  没有「移动别的实体」这个 kind。**传送必须回脚本**（`portal` 用 `call` 逃生舱）。
  这不是遗漏：给规则一个"能改任意实体"的口子，声明式规则就退化成第二个脚本语言（方案 §8 风险 2）。
- **`ActionKind` 里没有「关掉体积」**（只有 `tween` / `setFlag` / `emit` / `call`）——
  要彻底关掉交互体只能回脚本 `setInteractable(false)`。
- **缩放通道不同步物理形状** —— 缩到 0 只是视觉消失。

### 1.3 判据是「资产真的能用」，不是「文件存在」

`--selftest prefab` 新增 35 条（`prefab_interact_*`），每个资产 7 条：
能解析 + 节点数对 + 能实例化 + **根实体真的带上了 `Interactable`** +
初始状态 + 规则条数 + **`validateRules` 零死规则** + **`validateLinks` 零条**。

后两条是重点：预制件是**给作者照着抄的范例**，一份自带死规则的范例会被抄进整个关卡，
而死规则只在加载期报、跑起来一声不吭。

---

## 2. 脚本模板

| 模板 | 演示什么 |
|---|---|
| `interact_hook.vks` | 交互体的逃生舱：`on call onInteract` / `on call onDisable`；状态存组件（进存档）vs 实例变量（不存盘） |
| `teleport.vks` | 配合 `portal` 预制件：`on call teleport`；`find` 找不到返回空句柄必须先判 `exists` |
| `timed_state.vks` | 规则表**没有计时器** → 帧协程里累加 `dt` 到点改状态 |

### 2.1 写模板时踩到的两个语法坑（**都是「不崩不红」那一类**）

1. **`.vks` 没有 `return` 语句**（语句只有 `if` / `while` / `let` / `foreach` / 赋值 /
   表达式 / wait 家族）。第一版 `teleport.vks` 写了 `return` → 整份脚本 not runnable、
   **不报错、print 一行都不打**。改用**嵌套 if** 表达「提前返回」。
2. **`.vks` 没有 `time_step()`**。`dt` / `time` / `frame` / `simFrame` 是**内置只读量**
   （不用括号）。第一版写了 `time_step()`。

⚠ 模板是给作者**照着抄**的，一份编译不过的模板比没有模板更糟（作者会以为是自己抄错了），
所以 `--selftest script` 加了 T 组：**读三份模板 → 断言 `compile()` 返回 true +
真的有帧钩子 + 具名钩子真的在**（`teleport` 那条是 `portal` 预制件 `"call": "teleport"` 的落点，
两份资产分开维护、漂移起来没人发现）。

---

## 3. 文档单一事实源

### 3.1 修掉一个已经混进版本库的污染

`docs/script_api_reference.md` **前 6 行是运行日志**：

```
[INFO ] === Venn Engine - Runtime (Game.exe) ===
[INFO ] GAME-LOG path=C:\Users\wumen\AppData\Local\Venn\venn\logs\runtime-20261103-215722.log
...
```

根因：当初是 `Game.exe --selftest api > docs/script_api_reference.md` 落的盘，
而**运行日志与 markdown 都在 stdout**。

修法治本：新增 `writeApiMarkdown(path, err)` + `--selftest apidoc`，**直接写文件、
不经过 stdout**；排版抽成 `buildApiMarkdown()` 一份，两个出口共用
（两份排版必然漂移，症状是"文档里的表和终端打出来的不一样"，没人会去比）。

### 3.2 顺带发现文档已经漂移

重新生成后：旧文档写「共 **106** 个函数」，代码里实际是 **111** 个 ——
这轮加的阵营 / 实时 / 交互 / tween 动词都没进文档。这正是「文档是第二份真相」的实证。

### 3.3 诚实版：Lua 文档顶部写死警告

生成器在文档头部写死一段（S0 完成后删掉）：

> ⚠⚠ **这份是 Lua 的 API，运行时目前不执行 `.lua`。**
> `ScriptRuntime` 现在只跑 `.vks`；给实体的 Script 组件填 `.lua` 路径不会执行
> （日志里有一条 `SCR-LANG … status=not_executed`）。

方案 §7 说现状是"最坏的：文档存在、照着写、跑不起来"。这一条把它降级成
"文档存在、**并且明确告诉你别照着写**"。

---

## 4. 验证数字

| 项 | 结果 |
|---|---|
| `--selftest prefab` | **PREFAB-TOTAL 71/0**（36 → 71，+35 条 `prefab_interact_*`） |
| `--selftest script` | **SCRIPT-TOTAL 113/0**（104 → 113，+9 条 T 组） |
| `tools/verify_prefab.py` | **PASS**（A~F 组；新增 F 组 7 条） |
| `--selftest interaction` | `INTERACTION-ALL 116/0`（无回归） |
| `--selftest hostcaps` | `HOSTCAPS-TOTAL 8/0`（无回归） |
| `check_regression_map.py` | PASS |
| `check_component_schema.py` | 29 项 PASS |

### 4.1 改了一处既有判据（按纪律说明理由）

`verify_prefab.py` 的 **A2** 原来钉的是「**36** 条全过」。本轮加了 35 条 → 71 条，
钉字面量会假红。**同一不变量是"自检全绿"**，不是"恰好 36 条" ——
条数是实现细节，加判据本来就该让它变。改成：

```python
check("A2 自检全绿（fail=0 且条数自洽）",
      fail_lines == 0 and ok_lines > 0 and ok_lines == total_ok, ...)
```

汇总行是自检自己打的，两边对不上才说明解析出了问题。**其余判据一条未改。**

---

## 5. 踩到的坑

1. **`build-rel/bin/assets/prefabs/` 压根不存在** —— CMake 只拷 `scenes` / `scripts` /
   `data` / `i18n`，没有 `prefabs`。症状很隐蔽：开发机上自检**碰巧**能从源目录找到资产
   （所以单跑 `--selftest prefab` 是绿的），但 `verify_prefab.py` 用 `cwd=BIN` 跑就全红，
   报错是 `cannot open` —— 看起来像资产没提交。补了 `VennPrefabsCopy` 目标。
2. **`verify_prefab.py` 硬编码 `build/bin`**（Debug 链不出来 → exe 是坏文件，首 2 字节全零）。
   按 `verify_interaction.py` 的先例加回退。⚠ 路径是 `ROOT/build-rel/bin`（与 `build/bin`
   **同级**），第一版写成 `dirname(BIN)/build-rel/bin` = `build/build-rel/bin`，
   症状是"两个目录都不可用"而其实 build-rel 好得很。
3. **F 组第一版等 `SCENE-INTERACT`** —— 那是**读场景 JSON** 时打的锚点，
   而 `prefab.instantiate` 是把预制件摆进**内存场景**、不走读盘，所以那一行永远不会出现。
   症状是"交互体没建出来"而其实建出来了。改用 `PREFAB-INSTANCE` + 存盘后读场景文件。
4. **`tap.lines` 是属性不是方法** —— 写成 `tap.lines()` 会 TypeError，
   而它发生在判据中途（前面几条已经打完了）。

---

## 6. S0 摸底结论（本轮未做，为下一轮铺路）

方案 §9.1 的结论**基本成立但需要修订**：

**好消息**：`IScriptBackend` / `ICompiledScript` / `IScriptInstance` 契约层**已经写完且质量很高**，
`LuaBackend` 也**完整实现**了它（编译产物 + 实例 + 协程 resume + 热重载换 `__index` +
指令预算钩子 + 库白名单）。**S0-a 不用从零写，缺的是接线。**

**三个方案没预见的约束**：

1. **`warnUnsupportedScript` 被既有回归钉死**。`verify_engine_p1.py` C/③ 断言
   `ScriptRuntime.cpp` 里必须同时出现 `warnUnsupportedScript` 和 `SCR-LANG` 字面量，
   `check_regression_map.py` 也把它登记成契约。而这个函数的存在意义就是"非 `.vks` 不执行"
   —— S0 删掉它，这两条立刻变红。属"盯实现细节字面量、代码被正当重构"，
   要改成对同一不变量的表达（"非 `.vks` 路径必须给出可判定的信号"）并说明理由。
2. **断点 / 具名钩子 / 指令预算三条链都是 `.vks` 专用，且穿过 `ScriptInstance` 公开字段**：
   `paused` / `pauseLine`（`ScriptDebugPanel` 读）、`callNamed` + `hasCallHook`
   （P0-2 行为树叶子 + **P1-2 断链检测的 `hookOnEntity` 都依赖它**）、
   `stepsLastFrame` 共用预算（漏了叶子就能绕过熔断）。**`IScriptInstance` 接口里没有这三个概念**
   —— S0-b 不只是"实例表换类型"，得先给契约层补三个方法。
3. **`LuaBackend` 把 `HookKind::Call` 映射成 `-1`**（"本后端没有对应物"）。S0-c 之前，
   **行为树叶子对 Lua 脚本是静默无操作**，而 P1-2 的断链检测会把它报成 `missing-hook`。
   用户已拍板：**Lua 侧用真函数**（`function M.open() end`），与 `LuaBackend` 已有的
   模板表 + `__index` 设计天然契合。

**耦合面比方案估计的小**：`ScriptSelfTest.cpp`（2511 行）里 173 处摸 `ScriptInstance`，
但**只有 5 个 helper**（`varNum` / `varBool` / `varStr` / `varEntity` / `varVec`）碰 `.vars`；
外部（编辑器 3 个面板 + `RuntimeApp`）只读**语言无关**字段（`failed` / `waitingNow` /
`errorKind` / `lastError` / `pauseLine` / `runCount`）—— 这些应该留在外层记录上。

---

## 7. 改动清单

| 文件 | 改了什么 |
|---|---|
| `assets/prefabs/{door,lever,chest,pickup,portal}.vprefab.json` | **新建**五件 |
| `assets/scripts/templates/{interact_hook,teleport,timed_state}.vks` | **新建**三份模板 |
| `engine/scene/PrefabSelfTest.cpp` | 新增 `testInteractPrefabs()`（35 条）+ include `interaction/Interaction.h` |
| `engine/script/ScriptSelfTest.cpp` | 新增 T 组（9 条）：模板必须能编译 + 钩子真的在 |
| `engine/script/LuaSelfTest.{h,cpp}` | 排版抽成 `buildApiMarkdown()`；新增 `writeApiMarkdown`；文档头部写死「Lua 未接入」警告 |
| `runtime/main.cpp` | 新增 `--selftest apidoc`；`api` 注释补「落盘别用这条」 |
| `CMakeLists.txt` | 新增 `VennPrefabsCopy` 目标（`assets/prefabs` → 产物） |
| `tools/verify_prefab.py` | A2 改成对同一不变量的表达；新增 F 组 7 条；`build-rel` 回退 |
| `docs/script_api_reference.md` | 重新生成（去掉日志污染、106 → 111、带警告） |

---

## 8. 明确没做

- **S0（把 Lua 接进运行时）** —— 用户已拍板要做，按约定顺序排在 P2 之后（见 §6）。
- 交互预制件**不带模型** —— 五个资产只有交互体 + 规则，没绑 mesh（`assets/models` 里没有
  门 / 拉杆 / 宝箱模型）。作者拖进场景后要自己给外观。
- `chest` / `pickup` 的旗标键是**全局的**（`chest_opened` / `pickup_taken`）——
  同一关放多个会互相串，per-instance 计数要改键或回脚本。已在资产注释里写明。
