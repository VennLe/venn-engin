# S0-a · `.vks` 后端适配层（`VksBackend`）

> 2026-12-14。方案 §8 的 S0 三步之第一步。
> 产出：`engine/script/VksBackend.{h,cpp}`（新增）、`ScriptBackend.h` 契约补齐、
> `ScriptSelfTest.cpp` 的 V 组（69 条）。

---

## 0. 这一步做了什么 / 没做什么

**做了**

1. `ScriptBackend.h` 契约层补齐 —— 摸底时列的三个缺口（具名钩子 / 断点 /
   指令预算）之外，**又发现第四个：帧模型本身**。
2. `VksBackend`：`ScriptProgram` → `ICompiledScript`，`.vks` 实例 → `IScriptInstance`。
3. V 组自检：判据是"**适配层与 `ScriptRuntime` 直连路径行为逐位一致**"，
   不是"适配层能跑"。

**没做**（S0-b / S0-c）

- `ScriptRuntime` **一行没改**。它现在还是直接持有 `ScriptProgram`。
  适配层目前**没有任何运行时调用方**，唯一用户是 V 组自检 —— 这是刻意的：
  先把"行为一致"钉死，再换 tick 内核。
- `LuaBackend` **一行没改**（新增的契约方法全部带默认实现，它照旧能编译，
  `LUA-TOTAL 44/0` 未变）。

---

## 1. 第四个契约缺口：帧模型

契约原来只有四个独立动词：`beginPlay` / `tick` / `fireHook` / `resume`。

这对 Lua 天然合适（`BeginPlay` / `Tick` / `OnCollide` 是三个真函数），但
`.vks` 是**一帧一次** `ScriptProgram::runFrame`，相位写死在实现里：

```
① 声明区（开头连续的 let）→ ② on start → ③ 接触事件 → ④ 顶层语句 → ⑤ on update
```

于是"先调 `beginPlay`、再调 `tick`"在 `.vks` 上是**错的**：它会把 `on update`
跑两遍、把顶层语句跑两遍，而**一行错都不报** —— 症状是"变量每帧多加一次"。

所以补了 `IScriptInstance::frame(host, ScriptFrame&)` 作为**每帧唯一入口**：

- 默认实现是"Lua 形状"：`beginPlay` → `tick` → `resume`；
- `VksInstance` **覆盖**它，一次 `runFrame` 跑完五个相位。

`ScriptFrame` 的时间字段（`time` / `dt` / `frame` / `simFrame`）全是**入参** ——
时间语义（`localTime` 自累加 vs 预览态 `simTime`）是宿主级的，换语言不该换它。

### 补齐的其余契约方法（全部带默认实现）

| 位置 | 方法 | 默认 | 为什么默认这样 |
|---|---|---|---|
| `ICompiledScript` | `hasNamedHook(name)` | `false` | 后端没接具名钩子时，P1-2 断链检测会报成 `missing-hook` —— 必须由后端显式覆盖 |
| `ICompiledScript` | `executableLines()` | `nullptr` | 不支持按行断点 / 没编译成功 |
| `IScriptInstance` | `frame()` | Lua 形状 | 见上 |
| `IScriptInstance` | `callNamed(host, f, name)` | `false` | 没接具名钩子 |
| `IScriptInstance` | `started()` | `true` | 宿主拼 Idle / Running |
| `IScriptInstance` | `paused()` / `pauseLine()` / `resumePaused()` / `stepPaused()` | `false` / `0` | 不支持断点 |
| `IScriptInstance` | `lastErrorIsCompile()` | `false` | 面板上编译错与运行期错要不同颜色 |
| `IScriptInstance` | `stepsThisFrame()` | `0` | 预算记账 |
| `IScriptInstance` | `restartCount()` | `0` | 热重载重启计数 |
| `IScriptInstance` | `drainPrints(out)` | 空 | 取走并清空本帧 print |
| `IScriptInstance` | `resetRuntime()` | 空 | 面板 Reset |
| `IScriptBackend` | `supportsBreakpoints()` | `false` | 宿主据此决定断点表喂不喂 |

⚠ `hasHook(HookKind::Call)` **恒为 false**（`VksCompiled` 里显式挡）：
具名钩子永远不该由帧相位触发，放过去症状是"敌人每帧都在攻击"。

---

## 2. 五条"看起来对实际错"

### ① `frame()` 必须覆盖，不能"四个动词各转一次"

`VksInstance::beginPlay` / `tick` / `resume` 全部是**不跑 + 不报错**的空实现，
并在 V3 里钉了一条负向判据：**直接调这三个动词，`upd` 不许变**。
如果哪天有人把 `tick()` 改成"跑一次 `runFrame`"，`upd` 会变 2 —— 那正是错误
实现的指纹。

### ② `fireHook` 必须缓冲到 `frame()`

`.vks` 的相位规定接触事件在 `on update` **之前**（相位 ③ 在 ⑤ 之前），所以
`fireHook` 只排队，由 `frame()` 一次性交给 `runFrame`。
⚠ `ScriptRuntime` 现在的行为**就是**缓冲（`m_contacts` 每帧重建 `in.contacts`），
所以这一条同时是"与直连路径一致"的要求。

**V3 的判据特意用了非交换运算**（`seq * 10 + 1`）：

- 正确（缓冲 → start 先、collide 后）→ start 把 0 变 1，collide 覆盖成 **5**；
- 错误（立刻执行 → collide 先、start 后）→ collide 置 5，start 变 **51**。

加法判据在这里**没用**（`0+1` 与 `1+0` 撞在一起），所以选了乘法。

⚠ 交出去之后**必须清空** `m_pending`：`runFrame` 靠 `coro.contactIndex` 记住
"跑到第几个"，下一帧再喂一遍同样的数组会把已经跑过的事件**重跑**。

### ③ `callNamed` 的步数是累加不是覆盖

`runFrame` 开头 `ctx.steps = 0`，而 `callNamed` 是 `ctx.steps += ...`。
适配层两份 ctx 各自从 0 开始，由 `m_steps` 统一记账：
**`frame()` 清零、`callNamed()` 累加**。覆盖的话，一个行为树叶子就能绕过
"每帧每实例一份"的诊断预算。

### ④ `runFrame` 开头会 `ctx.prints->clear()`

所以 `callNamed` 打的 print 必须在**下一次 `frame()` 之前**排空，否则整帧消失
且不报错。适配层把 prints 存在实例上，宿主调 `drainPrints()` 取走。
`drainPrints` 可多次调用（第二次拿到空），所以 tick 与 AI tick 各排一次是安全的。

### ⑤ 热重载要对账两份协程

`m_coro`（帧）+ `m_callCoro`（具名钩子）。漏掉后者 = 帧栈里全是悬垂的旧 AST
指针，症状是"改完脚本后敌人随机崩"。

`reload()` 的返回值有**两种含义**，别混：

- `false` = **什么都没做**（不是本后端的产物 / 没编译成功）→ 实例继续用**旧**
  程序跑（与 `ScriptAsset::load()` "失败时保留上一次可用的程序" 同一语义）；
- `true` = 已跟上新版本，**可能整体重启过**（看 `restartCount()` 变没变）。

---

## 3. 错误分类：只有运行期错才熔断

`VksInstance::ErrKind` 三态，与 `ScriptRuntime` 逐条对齐：

| 类别 | 熔断？ | `lastErrorIsCompile()` | 理由 |
|---|---|---|---|
| `Compile` | **否** | 真 | 编译错可能是热重载中途态，下帧再试 |
| `NoHook` | **否** | 假 | 一个拼错的行为树叶子不该让整个实例从此不再执行 |
| `Runtime` | **是** | 假 | P4 纪律：熔断，不重试到成功为止 |

⚠ 第一版把"没这个钩子"写成了熔断 —— 与 `ScriptRuntime::callNamed`（只
`reportError` 不置 `failed`）**不一致**，是自查时对着源码核出来的。
若不改，症状是"一个拼错字的叶子让敌人永久停摆"。

---

## 4. 自检 V 组（9 组 69 条）

| 组 | 判据 | 重点 |
|---|---|---|
| V1 | 编译产物契约 | 失败产物**版本号是 0**、失败**不消耗**版本号、`hasHook(Call)` 恒假 |
| V2 | ★ **与直连路径逐位一致** | 变量表 + **每帧步数**（20 帧逐帧比）+ 状态位 + 快照排序 |
| V3 | ★ 相位顺序 | `seq=5` 而非 `51`；update 一帧只跑一次；旧动词不推进相位 |
| V4 | ★ 具名钩子 | 步数**累加**（6 → 13）；print 排得出来；没这个名字报错但**不熔断** |
| V5 | 热重载 | 同结构保状态 / 结构变 → 重启 / 编译失败 → 什么都不做 / 空指针被拒 |
| V6 | 断点 | 行号校验、暂停时**不置 `started`**、停在语句之前、放行 |
| V7 | 熔断 vs 编译错 | 运行期错熔断；编译错**不**熔断；`resetRuntime` 解除熔断 |
| V8 | `wait` 挂起 | `waiting()` 为真、跨帧恢复 |
| V9 | 后端分派 | 给错后端的产物 → **空实例**而不是崩 |

**V2 为什么连每帧步数都比**：变量对了可能是"多跑一次又少跑一次"的巧合，
而步数是逐帧的指纹。实测 `d0=14 d19=10 a0=14 a19=10`，20 帧逐帧相同。

---

## 5. 踩到的坑

1. **`reattach` 对空帧栈永远成功**。V5 第一版没用 `wait`，于是"结构变 → 重启"
   假红（`restart=0 vars=6`）—— 适配层是对的，`ScriptRuntime` 也是这个行为。
   判据必须**先让协程挂起**（脚本里写 `wait`）才有帧栈可对账。
   反过来（真该重启没重启）才是危险的：悬垂指针 → "改完脚本后随机崩"。

2. **变量表里不只有脚本变量**。V2 第一版断言"恰好 2 个变量"，实测 `size=7` ——
   还有 `time` / `dt` / `frame` / `simFrame` 这些内置只读量。判据改成
   "真的按名字升序 + 关心的两个都在"。

3. **"停在语句之前"不等于"什么都没跑"**。V6 断在第 4 行 → 第 3 行已跑过 →
   `n == 1` 而不是 0。第一版断言 `n == 0` 假红。

4. **`verify_script.py` 硬编码 `build/bin`**（与 `verify_fx` / `verify_nav` /
   `verify_dialogue_branch` 同一个既有坑），Debug 产物是坏文件 → `WinError 1392`。
   补了与 `verify_prefab.py` 同一套 `_usable_exe()` + `build-rel` 回退。
   ⚠ **只改路径解析，23 条断言一个字没动**。

5. **`build-rel/bin/Editor.exe` 从 668 MB 变成 25 MB**。旧的那个是失败链接留下
   的坏产物（记忆里记过这条坑）；新的 MZ 魔数正常，`verify_interaction.py`
   66/66 跑通。

---

## 6. 验收数字

| 项 | 结果 |
|---|---|
| `SCRIPT-TOTAL` | **182 / 0**（113 → 182，+69） |
| `LUA-TOTAL` | 44 / 0（未变，`LuaBackend` 一行没改） |
| `PREFAB-TOTAL` | 71 / 0 |
| `INTERACTION-TOTAL` + `BRIDGE` | 72 / 0 + 44 / 0 |
| `HOSTCAPS-TOTAL` | 8 / 0 |
| `AI-TOTAL` | 140 / 0 |
| `tools/verify_script.py` | **PASS 23 / 23** |
| `tools/verify_interaction.py` | **PASS 66 / 66** |
| `check_regression_map.py` | PASS（`engine/script/**` 已被 `verify_script` 认领） |
| `check_component_schema.py` | PASS 29 项 |
| `check_feature_surface.py` | 仍 17 条**既有**欠账，未新增 |
| `VennRuntime` / `VennEditor` | 均链接成功、MZ 魔数正常 |

---

## 7. 改动清单

| 文件 | 改动 |
|---|---|
| `engine/script/ScriptBackend.h` | 契约补齐：`ScriptFrame`、`ICompiledScript::{hasNamedHook, executableLines}`、`IScriptInstance::{frame, callNamed, started, paused, pauseLine, resumePaused, stepPaused, lastErrorIsCompile, stepsThisFrame, restartCount, drainPrints, resetRuntime}`、`IScriptBackend::supportsBreakpoints`；`reload` 返回值语义写清 |
| `engine/script/VksBackend.h` | 新建：`VksCompiled` / `VksInstance` / `VksBackend` |
| `engine/script/VksBackend.cpp` | 新建 |
| `engine/script/ScriptEngine.h` / `.cpp` | 新增自由函数 `makeScriptCoroutine()`；`ScriptEngine::makeCoroutine()` 转调它（适配层不持有 `ScriptEngine`，两条路造出来的协程必须同一个） |
| `engine/script/ScriptSelfTest.cpp` | 新增 V 组 9 组 69 条；`installMock` 拆出 `makeServices` + 新增 `makeHost`（V 组不经过 `ScriptRuntime`，但宿主能力必须同一份） |
| `tools/verify_script.py` | `_usable_exe()` + `build-rel` 回退（**仅路径解析**） |

---

## 8. 明确没做 / 留给 S0-b、c

- **`ScriptRuntime` 未接适配层**（S0-b）。届时要动的：`tick` 主体、实例表从
  `ScriptInstance` 换成中立包装、`stateOf` / `sortedVars` / `reportError` /
  断点三件 / `currentInstance` 全部面向 `IScriptInstance`。
- ⚠ `warnUnsupportedScript` + `SCR-LANG` 被 `verify_engine_p1.py` C/③ 与
  `check_regression_map.py` **钉死字面量** —— S0-b 要改成对同一不变量
  （"非 `.vks` 的脚本有明确告警"）的表达并说明理由。
- ⚠ **`LuaInstance::fireHook` 现在是立刻执行** → 首帧 `OnCollide` 会**早于**
  `BeginPlay`。S0-c 接 Lua 进 tick 时必须改成缓冲（与 `VksInstance` 一致）。
- ⚠ `LuaBackend::hookIndexOf` 把 `HookKind::Call` 映射成 `-1` → 行为树叶子对
  Lua 是**静默无操作**。S0-c 要接真函数（用户已拍板"Lua 用真函数"）。
- Lua `ApiTable` 仍未补交互动词。
- 文档 `docs/script_api_reference.md` 头部的「Lua 未接入」警告块要等 S0-c 完成
  后删。
