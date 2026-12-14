# P0-2 · 行为树 + 感知（2026-12-14）

> 补的是审计里的第一条：**「AI 只有寻路没有决策 —— nav + RVO 完整，但 BehaviorTree 零命中，敌人行为得靠脚本硬写 if/else」**。
> 上一轮 P0-1 已经把阵营补上（行为树感知的前置）。本轮交付决策层本体。

---

## 0. 调研改变了什么

方案文档（`gameplay_ai_physics_plan_2026-12-14.md`）里有两处假设与代码实际不符，实现前查清了：

| 方案里的假设 | 代码实际 | 影响 |
|---|---|---|
| 叶子节点调 **Lua** 函数（新增 `callFunction`） | **Lua 后端从未接进运行时** —— `LuaBackend` 实现了 `IScriptBackend`，但全仓只在 `LuaSelfTest.cpp` 里实例化；`ScriptRuntime` 只跑 `.vks` | 按名调用的落点必须改成 `.vks` |
| `.vks` 可以有函数 | `.vks` **刻意不做函数**（`ScriptEngine.h` 的 `HookKind` 注释：「加了函数定义就等于把整个语言推向真语言」） | 落点改成**具名钩子** `on call <name>` |

`AgentCommands.cpp` 的 `script.info` 命令把这件事做成了可查询的事实（`luaBackendWired: false`），所以这不是猜测。

---

## 1. 分层与落点

```
engine/ai/BehaviorTree.{h,cpp}   纯数据 + 纯函数：节点 / 黑板 / 一次 tick
                                 不碰 ECS / Vulkan / 脚本 / 物理 → --selftest ai
engine/ai/Perception.{h,cpp}     纯几何：视锥 / 距离 / 遮挡回调 / 记忆
engine/ai/AiSelfTest.{h,cpp}     八组断言（--selftest ai）
engine/scene/AiRuntime.{h,cpp}   桥：遍历组件 → 感知缓存 → tick → 落到 nav / 脚本 / 伤害
engine/ecs/Components.h          BehaviorTreeComponent（资产 + 参数 + 黑板 / 运行态分开）
engine/script/ScriptEngine.*     on call <name> 具名钩子（解析 + ScriptProgram::callNamed）
engine/script/ScriptRuntime.*    callNamed（独立协程 + 共用指令预算 + 热重载对账）
editor/BehaviorTreePanel.*       Authoring ▸ Behavior Tree
```

`NavSystem` **一行都没改** —— 它头注释本来就写着「它**不**做决策：打谁、什么时候去、去哪，全部由脚本 / **行为树** / 关卡作者设的 `goal` 决定」。行为树只做一件事：**决定 `goal` 什么时候变成什么**。

---

## 2. 内核（`ai/BehaviorTree`）

### 2.1 三态，`Running` 是最容易被漏的一格

`Success` / `Failure` / `Running`。没有 `Running` 的行为树只能做一次性判断，做不了持续动作（追击、移动中、读条）。漏了它的症状是**「敌人每帧都从巡逻点重新起步，永远走不到玩家身边」，而日志里每个节点都是 Success**。

### 2.2 节点类型

| 类型 | 语义 | 关键点 |
|---|---|---|
| `Selector` | 任一成功即成功 | 成功后**后面的兄弟不 tick**（"挑一个能做的"不该全做一遍） |
| `Sequence` | 全部成功才成功 | 中间失败即短路 |
| `Parallel` | 全跑，按 policy 收口 | **兄弟都要 tick**（这正是它与 Selector 的区别） |
| `Invert` | 反转 | `Running` **不反转**（"正在做"没有反面） |
| `Cooldown` | 成功后 a 秒内直接 Failure | 冷却中**不 tick 子节点**（省掉昂贵动作）；`dt<=0` 不扣冷却 |
| `Timeout` | Running 超 a 秒 → Failure | **超时即中断**，必须收尾子节点 |
| `Retry` | 失败时最多再试 a 次 | **每帧只试一次**，有额度时返回 Running |
| `Condition` | 问一句 | 结果**强制夹成 Success/Failure**（见下） |
| `Action` | 做一件事 | 可以 Running |

### 2.3 三个"错了也不报错"的设计决定

**① 中断收尾（`abort`）**

上一帧 `Running`、这一帧**没被走到**的节点（父节点切走 / Selector 提前返回 / Timeout 超时），内核保证回调 `abort`，且**递归到叶子** —— 只停组合节点等于把移动目标留着。漏了它的症状是**「敌人一边追击一边还保持着上一个动作的移动目标」**，不报错。

桥层在 `abort` 里真的调 `nav->stop()` 并清掉叶子的私有数据。

**② 条件节点不许 `Running`**

桥层返回 Running 会被内核夹成 Failure。条件是问话，"正在问"没有意义；让它把树挂住的话，症状是**「敌人卡在原地，而每个节点都显示 Running」**。

**③ 未知 op 不静默成功**

桥层返回 `false`（"不认识这个 op"），内核打一行 `BT-UNKNOWN-OP` 并记 Failure。拼错 op 名是最常见的错，静默成功会让敌人**"什么都做了"却什么都没发生**。

### 2.4 `Retry` 为什么不当帧循环

自检里我一开始写的是"当帧重试到用完次数"，跑出来 `traced=2` 而非 3 —— 实现是每帧一次。**判据写错了，不是实现错了**：同一帧里世界状态没变，一个确定性的条件/动作再跑一遍必然同样失败，当帧重试是纯浪费，而"跑 N 遍"还会把这一帧的指令预算吃掉 N 份。

正确语义：**每帧只试一次，失败且还有额度时返回 `Running`**（下一帧再试），额度用完才 `Failure`。这条与 `Cooldown` / `Timeout` 的时间语义一致。

### 2.5 环检测的坑

显式栈的三色 DFS **不能"pop 就置黑"**：A→B→A 里回到 A 时，A 若已是黑色就看不出环。节点必须**保持灰色直到所有子节点走完**，所以栈帧里要记"下一个待走的子节点下标"。自检的 `E 组`专门钉这一条（每个节点仍只有一个父亲，光靠"单一父亲"查不出环）。

### 2.6 确定性

- 子节点按下标遍历；黑板按 key 字典序（`vector` + 二分，不用 `unordered_map` —— 遍历顺序不确定会让面板快照跳来跳去、存档 diff 全是噪音）；
- 内核**没有随机**。要随机必须由桥层走 `gameplay::RandomStreams::gameplay`（与卡牌"表现层的随机不能碰牌序"同一条纪律）；
- 自检有"同一棵树 + 同一黑板跑两遍逐位相同"。

### 2.7 资产

JSON（`.vbt`）。**加载即校验**，坏树不进运行：环 / 悬空引用 / 共享子节点 / 叶子带 children / 叶子缺 op / 负时长。

⚠ **一个节点解析失败 → 整份资产拒绝**。下标是位置引用，跳过一个节点会让后面所有 `children` 错位到别的节点上 —— 那样的树能跑，但跑的是另一棵树。

---

## 3. 感知（`ai/Perception`）

### 3.1 为什么缓存到黑板

一次树 tick 里 `visible` 这个条件可能被问很多遍（Selector 的每个分支都在问），而视锥判定要遍历候选 + 打射线，是本轮最贵的一件事。所以桥层按 `senseInterval`（默认 0.1 秒）跑一次感知，把结果写进黑板，条件节点只读黑板（O(1) 键查找）。

键名：`visible` / `target` / `targetDist` / `lastSeenPos` / `lastSeenTime` / `hasLastSeen`。

### 3.2 记忆与 `visible` 的区别

`aiCarryMemory` 在看不见时沿用 `lastSeen*`（未过期），但 **`visible` 保持 false**。"我记得他在那边" ≠ "我看得见" —— 混淆的症状是**敌人隔着墙还在朝你开枪**。

`aiWriteBlackboard` 在看不见时把 `target` 写成**无效实体**（不是保留上一次的值）：留着旧目标的话，攻击节点会在目标消失后继续对着一个死实体打，而伤害数字照样飘出来。

### 3.3 边界

感知层是纯几何：视锥（角度 + 距离）+ 遮挡回调。**不认识 physics**，遮挡射线由宿主注入（`PhysicsWorld::raycast`）；**不认识阵营**，敌对判定由桥层用 `GameplayRuntime::enemiesOf`（P0-1）先筛。

判定顺序即优先级（写死是为了确定性）：垂直容差 → 视距 → 贴身（不看角度）→ 视锥角（点积比符号，不用 acos）。多个可见时取最近，一样近取**下标小**的（与 RVO 的 `(timeToImpact, index)` 双键 tie-break 同一条纪律）。

---

## 4. 脚本按名调用（`on call <name>`）

`.vks` 没有函数，所以形态是**具名钩子**：

```
on start { ... }              # 帧相位触发
on call onAttack { ... }      # 只由外部按名字显式触发
```

- **不进帧相位**：`runFrame` 永远不跑它。漏了这条，行为树的叶子每帧都会被顺带执行一遍（症状：敌人每帧都在攻击）。
- **名字必需**、**不收括号参数**（行为树叶子只传"一句动词"，没有参数可给；允许 `on call foo(x)` 会让人以为 x 有值）。
- **同名只允许一个**（编译期报错）。两个同名钩子的话"按名调用调哪个"是未定义的，症状是"改了一处另一处也跑"。
- **独立协程**：`ScriptInstance::callCoro` 是**第二份**协程。与帧协程共用的话，叶子里的 `wait` 会和 `on update` 的帧栈互相踩（症状：敌人卡在 wait 里再也不更新，不报错）。
- **共用指令预算**：`ctx.steps` 不清零、累加到 `stepsLastFrame`。各自清零的话，一个叶子里的死循环就能冻住全场。
- **热重载对账覆盖第二份协程**。漏了这条，热重载后 `callCoro` 里全是悬垂的旧 AST 指针，下次叶子触发时直接踩内存（症状：改完脚本后敌人随机崩）。
- **没这个名字必须报错**（走 `reportError` 的去重路径），不静默成功。

Lua 后端的 `hookIndexOf` 显式给 `HookKind::Call` 返回 **-1**（不是落到默认的 `return 1`）—— 否则会把它当 `Tick` 跑一遍。

---

## 5. 桥（`scene/AiRuntime`）

### 5.1 tick 顺序

**AI → nav**。行为树这一帧设的 `goal` 要被同一帧的 nav 推进；排在之后就是"敌人永远慢一帧"，追玩家时看得出跟着影子走。（与 `tickNav` 自己"必须排在物理之前"同一条理由。）

### 5.2 op 表（桥层解析，内核不认识）

**条件**：`visible` / `hasTarget` / `hasLastSeen` / `inRange(a)` / `bbNum(arg)>=a` / `bbFlag(arg)` / `random(pct)`（走 `RandomStreams::gameplay`）

**动作**：`moveTo(arg, a)` / `stop` / `wait(a)` / `setFlag` / `setNum` / `callScript(arg)` / `attack(a)` / `face(arg)`

### 5.3 追击与防抖

`NavAgentComponent::repathInterval` 的注释写明它是**防抖**不是性能优化。`moveTo` **只在目标移动超过阈值（节点参数 `a`，默认 0.25 米）时才改 `goal`** —— 每帧改 goal 会让防抖白设，几十个代理就是每帧几毫秒的纯浪费。

### 5.4 黑板要存档

`BehaviorTreeComponent` 用四张 `std::map` 存黑板（数值 / 布尔 / 向量 / 实体），桥层每帧在 `ai::Blackboard` 与组件之间搬运。AI 的记忆丢了的话，读档后敌人立刻失忆，搜索节点会走回一个早已无关的位置。

⚠ 实体引用**槽位 + 代际都存**：只存槽位的话，实体被销毁复用后黑板会静默指向别人。

⚠ 黑板写回时**先清再灌** —— 被 `aiWriteBlackboard` 删掉的键（无记忆时的 `lastSeenPos`）必须真的从组件里消失。

---

## 6. 验证

### 6.1 `--selftest ai` —— **140/140 PASS**

| 组 | 内容 |
|---|---|
| A 内核语义 | 各节点类型；每条都构造"两种实现会给出不同结果"的输入 |
| B Running 与中断 | 跨帧存活 / 被跳过的 Running 必收尾 / 递归到叶子 / Parallel 收口 / `btAbortAll` / 换树后运行态重置 |
| C 黑板 | 字典序 / 覆盖保持原位 / 类型不匹配不当 0 / 逐位相等 / 实体带代际 |
| D 确定性 | 同一棵树 + 同一黑板跑两遍，遍历序列 / 黑板 / 最终状态全部逐位相同 |
| E 校验 | 环 / 悬空 / 自引用 / 共享子节点 / 叶子带 children / 缺 op / 负时长 / 孤岛 |
| F JSON | 往返逐字段 / 再存一次文本相同 / 坏节点整份拒绝 / 未知 policy 不拒整份 / 黑板坏类型不猜成 0 |
| G 感知几何 | 视锥 / 贴身 / 垂直容差 / 遮挡 / 最近者胜 + 下标决胜 / 友军不被发现 |
| H 感知记忆 | 看不见时保留 `lastSeen` / 过期 / `visible` 不被污染 / 看不见时 `target` 置无效 / `dt=0` 时钟不前进 |

### 6.2 受影响的既有自检

| 项 | 结果 |
|---|---|
| `--selftest script` | **104/0** |
| `--selftest lua` | **44/0** |
| `--selftest gameplay` | **255/0** |
| `--selftest nav` | **94/0** |

### 6.3 元检查

- `check_regression_map` **PASS**（`verify_behavior_tree` 已登记）。
- `check_feature_surface`：本轮新增的 `behavior_tree` 已登记，**零新增欠账**（失败项全是天空 / 大气 / 阴影 BVH 的既有 env 未登记）。

### 6.4 `tools/verify_behavior_tree.py` —— **33/33 PASS**

```bash
# 全量 A~E（B~E 需要编辑器窗口；默认用 Debug 的 Editor.exe）
python tools/verify_behavior_tree.py

# Debug 的 Editor.exe 链不出来时（见 §8.1），换 RelWithDebInfo 那套
VENN_EDITOR_BIN=<repo>/build-rel/bin python tools/verify_behavior_tree.py
```

| 组 | 内容 | 结果 |
|---|---|---|
| A 内核自检 | 跑 `--selftest ai` 并核对 6 条关键断言（Running 收尾 / 递归到叶子 / 记忆不污染 `visible` / 两遍逐位相同 / 环检出 / 坏节点整份拒绝） | 9/9 |
| B 脚本按名调用 | 空 tree 路径不静默 / `on start` 跑过 / **具名钩子不被帧相位顺带执行** | 4/4 |
| C 端到端 | 树加载 / preload / tick 遥测 / 1 个 agent / tick 过 / 感知跑过 / **看得见正前方 4 米的玩家** / `callScript` 叶子真的调了脚本 / **`on call` 钩子打出伤害** / `ai` 块读进组件 | 11/11 |
| D 存档往返 | 读端报出 `ai` 块 / tree 路径对 / **黑板四张表各一个键都读回来** | 4/4 |
| E 不静默 | 坏树（有环）被拒绝并报错 / 实体照常读入 / **未知 op 打 `BT-UNKNOWN-OP`** / 未知 op 的树照常加载 | 5/5 |

⚠ 判据口径（为什么这么选）：

- 端到端**读脚本自己的 print**，不读"敌人动没动" —— 动作有没有真的落到 nav / 伤害上只有脚本看得到返回值。
- 感知判据钉**具体数字**（`winVisible` / `winSensed`），不钉"敌人转没转" —— 视锥判定的三种错法都能让敌人"看起来在动"，数字不会骗人。
- E 组必须断言**日志里真的报了错** —— 行为树最大的坑就是"拼错 op 名，敌人什么都做了却什么都没发生，而日志一行都没有"。
- 遥测读 **`win*`（1 秒窗口累计）** 而不是每帧值 —— `AiStats` 每帧重置、感知按 0.1s 节流，读每帧值等于赌采样点（详见 §9.3）。

---

## 7. 改动清单

**新增**：`engine/ai/BehaviorTree.{h,cpp}`、`engine/ai/Perception.{h,cpp}`、`engine/ai/AiSelfTest.{h,cpp}`、`engine/scene/AiRuntime.{h,cpp}`、`editor/BehaviorTreePanel.{h,cpp}`、`tools/verify_behavior_tree.py`

**修改**：`runtime/main.cpp`（注册 `--selftest ai`）、`engine/ecs/Components.h`（`BehaviorTreeComponent`）、`engine/scene/SceneSerializer.cpp`（`ai` 块往返）、`engine/script/ScriptEngine.{h,cpp}`（`HookKind::Call` / `HookBlock::callName` / 解析 / `hasCallHook` / `callNamed`）、`engine/script/ScriptRuntime.{h,cpp}`（`callNamed` / `callCoro` / 热重载对账 / `resetInstance` / **`callNamed` 排空 print**）、`engine/script/LuaBackend.cpp`（`hookIndexOf` 返回 -1 + `fireHook` 早退）、`runtime/RuntimeApp.{h,cpp}`（**AI tick 遥测补窗口累计**）、`editor/EditorApp.{h,cpp}`（**补 `EDITOR-AI tick` 遥测 + 窗口累计**）、`tools/run_regression.py`、`tools/check_feature_surface.py`

---

## 8. 未完成 / 已知问题

### 8.1 ⚠ Debug 的 `Editor.exe` 链接失败（已定位到 ld，绕开方式已落地）

`Editor.exe` 链接时 `collect2.exe: error: ld returned 5 exit status`，**无任何诊断信息**，产出的 exe 前 64 字节全零（PE 头没写进去，`Exec format error`）。

**实测结论**：是 GNU ld（binutils 2.46）自身在 Debug 规模下静默崩溃，**不是本轮代码写错**。

| 证据 | 结果 |
| --- | --- |
| 全部输入可读 | 86 个 obj + 6 个库 `objdump -f` 全过，0 坏文件 |
| 退出码 | 5 / 1 / 116 **反复横跳**（同一命令同一输入） |
| ld 输出 | stdout / stderr **一个字节都没有**（连 `--verbose` 的版本横幅都没有） |
| 产物 | 495MB，首 64 字节全零、首 1MB 与尾 1MB 有内容 → **写完大部分节区、在写 PE 头之前死** |
| 峰值内存 | 仅 **2.97 GB**（提交量 15.9G 可用）→ **不是 OOM** |
| 链接选项 | `--out-implib` / `-static` / `-lcomdlg32` / 版本参数 / 输出名 **逐个摘掉都照崩**；`--gc-sections` / `--no-keep-memory` / `--reduce-memory-overheads` / `--strip-debug` / obj 打成 `.a` 也都无效 |
| 排除法 | Editor 链接行**去掉全部 editor obj 仍然崩**，而 Game 链接行**改名成 `Editor.exe` + `libEditor.dll.a` + 额外的 `-lcomdlg32` 照样成功** → 与本轮新增的 5 个 TU 无关 |
| 规模对比 | Debug：Engine 783,612 节 + Editor 383,692 节 = **1,167,304**；Game 只链 783,612 → 正常。RelWithDebInfo：42,237 + 19,390 = **61,627** → 正常 |

`ld -r`（可重定位输出）能复现出一条**硬上限**：85 个 obj → 输出 64,614 节（COFF 节号 16 位，上限 65,535），加第 86 个就崩。但最终链接会合并节（Game.exe 只有 38 个输出节），所以那是另一个上限，不解释最终链接的失败。**真正的触发条件没有找到**，只知道它随 Debug 的输入节总量单调恶化。

**绕开方式（已落地）**：B~E 组改用 **RelWithDebInfo** 的 `Editor.exe` 验收 —— 它能正常链出，行为与 Debug 一致：

```bash
VENN_EDITOR_BIN=E:/code/cpp/venn-engin/build-rel/bin \
python tools/verify_behavior_tree.py
```

`verify_behavior_tree.py` 只在显式给了 `VENN_EDITOR_BIN` 时才重定向编辑器（及其 cwd / 夹具目录），**默认不变**；`--selftest ai`（A 组）始终走 Debug 的 `Game.exe`。

**还没做的**：把 Debug 的 `Editor.exe` 真正链出来。可选方向按代价排序 —— ① 升级/换链接器（msys64 目前只有 GNU ld，没有 lld）；② 把编辑器拆成 exe + 静态库分段链接；③ 给 Debug 编辑器目标降调试信息（`-g1`）换回链接余量。

### 8.2 画布只做了表格投影

面板复用了 `AnimGraphCanvas` 的数据模型与 `autoLayoutCanvas` / JSON 往返，但 `AnimGraphCanvas` 本身只提供**数据与校验**层（它头注释写着"不画 ImGui 节点"）。所以第一版面板是**表格 + 参数表单**，不是可拖线的节点画布。拖线要新写一个画布控件，是独立的一轮。

### 8.3 编辑器 Play 未接物理遮挡

`EditorApp::tickAi` 里 `setPhysics(nullptr)` —— 遮挡判定退化为"只看视锥"。接上 `m_binding.world` 是后续一行的事，但本轮没验，所以没接。

### 8.4 RVO 仍未接入

方案文档 §2.6 提到 RVO 要在 AI tick 里接上（"先把 preferredVelocity 交给 RVO，再用避让后的速度驱动移动"），本轮**没有做** —— 它要处理"有物理胶囊（写期望速度）"与"无（直接写 Transform）"两条路，不是本轮范围。现在 NPC 对向走仍会互相穿过。

---

## 9. 端到端验收时抓出来并修掉的三个真 bug

B~E 组第一次跑起来就红了三条，追下去**全是实现 bug，不是判据写错**。它们都是"不报错、看起来在跑、实际没发生"的那一类：

1. **具名钩子的 `print` 永远进不了日志**（`ScriptRuntime::callNamed`）。
   `runFrame` 开头会 `ctx.prints->clear()`，而行为树 tick 排在脚本 tick **之后**（AI 设的 goal 要被同一帧 nav 推进）。两条合起来：钩子里打的 print 在下一帧开头被清掉。
   症状：`callNamed` 成功、`SCR-CALL` 一行不报、脚本确实跑完了，**日志里什么都没有**。
   修法：`callNamed` 自己排空 `inst->prints`（成功与失败两条路都排空 —— 报错那条早退的话"先 print 再炸"的现场就没了，与 tick 里那条注释同一个理由）。

2. **编辑器侧根本没有 AI tick 遥测**（`EditorApp::tickAi`）。
   验证脚本等的是 `EDITOR-AI tick agents=…`，而这行日志只写在 `RuntimeApp` 里。症状是"行为树在跑（`GP-DAMAGE` 刷屏）但判据一直等不到遥测"。

3. **遥测的 `sensed` / `visible` 是每帧值，采样等于掷骰子**。
   `AiStats` 每帧重置，感知按 `senseInterval`(0.1s) 节流 —— 60fps 下约 5/6 的帧 `sensed=0`；而遥测 1 秒才打一行，采到的是任意一帧。第一轮就采到了 `sensed=0`，而感知其实一直在跑。
   修法：两个宿主的遥测都补一份**窗口累计**（`winTicks` / `winSensed` / `winVisible` / `winScriptCalls`），判据改读 `win*`。

另外验证脚本自己有两处与判据对不上，一并修了（判据本身没动）：

- **C 组夹具的树里没有 `callScript` 叶子** —— 判据要验"攻击叶子调到了 `on call` 钩子"，树里却只有原生 `attack`。`GP-DAMAGE` 照样刷屏，看起来"攻击叶子在工作"，实际验的不是那件事。现在 `engage` 序列是 `visible → callScript onAttack → attack`。
- **E 组组名写着"未知 op / 坏树不静默"，却只测了坏树**。补了未知 op 的端到端用例（树合法能加载、桥层不认识那个 op → 必须打 `BT-UNKNOWN-OP`）。这条只能端到端验 —— A 组自检走的是 Fixture 的最小 op 表，验不到桥层自己的 op 表。
