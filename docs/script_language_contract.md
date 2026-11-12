# 脚本语言契约 · 当前到底该写 `.vks` 还是 `.lua`

> 状态指针：**2026-11-12 定稿；P1 追加「运行时明确告警」，结论不变，本文件仍是唯一权威**。
> 施工依据：`docs/engine_maturity_audit_2026-11-12.md` P0-8「消除脚本语言二义」。
> 定稿口径来自本机源码 grep + 目录实测，不是设计意图；改动前请重跑 §8 的命令。
> P1（鲁棒性阶段）只升级了**失败可观测性**：非 `.vks` 路径现在会打
> `SCR-LANG ... status=not_executed` 告警；**双后端接线仍在 P2**（§7）。

---

## 0 · 一句话结论

> **现在写 `.vks`。不要写 `.lua`。**
>
> 运行时唯一接线的后端是 `vks::ScriptRuntime`（自研树遍历 VM，只认 `.vks`）。
> Lua 5.4 后端**代码写完了、自检也全绿，但一行都没接进运行时**；
> `docs/script_api.md` 从第一页教的是那份尚未接线的目标形态，
> 照它写出来的 `.lua` 文件**不会被加载**。P0 之前连"语言不对"都不提示；
> **P1 起运行时会打一条明确告警**（§4），但依然不会执行。

这条二义对普通开发者的代价是「照官方文档写完，脚本没反应」；
对 AI 驱动开发的代价更贵——AI 会读到 `script_api.md` 的 106 个函数，
生成一份语法正确、语义合理、但引擎根本不执行的代码，而且拿不到结构化错误。
所以收敛方式不是"再补一份说明"，而是**给一个可查询的事实源**：`script.info`（§5）。

---

## 1 · 当前二进制里的四条事实

| # | 事实 | 证据（可复核） |
| --- | --- | --- |
| 1 | 运行时脚本内核是 `vks::ScriptRuntime`，直接持有 `.vks` 的 AST（`ScriptProgram`），不是 `IScriptBackend` | `engine/script/ScriptRuntime.cpp/.h`；`engine/script/ScriptBackend.h:8-17` 自承「换一种脚本语言 = 重写 ScriptRuntime」是**改造前**的状态 |
| 2 | 资产扫描与工程模板只认 `.vks` | `engine/project/AssetScan.cpp:109` `isScript()` 返回 `endsWith(rel, ".vks")`；`ProjectCreate.cpp:1001` 检查 `assets/scripts/main.vks` |
| 3 | `LuaBackend` 实现了 `IScriptBackend`，但只在自检里被实例化 | `engine/script/LuaBackend.cpp` 全文件；`LuaBackend be;` 的 10 处出现**全在** `engine/script/LuaSelfTest.cpp`；`grep IScriptBackend` 在 `ScriptRuntime` 里零命中 |
| 4 | 仓库里一个 `.lua` 资产都没有 | `assets/scripts/` 4 份 `.vks`、`assets/scenes/runtime_test/` 2 份 `.vks`；`find assets -name "*.lua"` 为空。而 `docs/script_api.md` 的示例路径是 `assets/scripts/patrol.lua` |

补充两条容易误判的：

- `ScriptComponent::path` 的注释写的是「一个实体最多挂一个脚本文件（.vks）」
  （`engine/ecs/Components.h`）——**这条注释是对的**，别改。
- `LuaBackend::accepts()` 确实接受 `.lua`（`LuaBackend.cpp:1818-1823`），
  但没有任何生产代码调用到它；「后端支持」≠「引擎加载」。

---

## 2 · 二义是怎么来的

```text
2026-10-30  script_language_assessment.md   .vks 自研 VM，84 个内建函数，6/42 组件可达
2026-11-03  lua_cpp_split.md               定下「Lua 决策 / C++ 执行」的分工
            ApiTable + LuaBackend 落地      106 个 API、熔断、热重载，自检 93/0
            script_api.md 改写为 Lua 版      ← 文档切换了语言
------ 分界线 ------
            脚本运行时没有切换               ← 代码没有切换
            ScriptRuntime 仍持有 .vks AST
            IScriptBackend 尚未被持有
2026-11-12  P0-8 收敛：本文件 + script.info 命令
```

也就是说：**文档和 API 参考先走到了目标态，接线留在了半路**。
两份文档各自都没写错，错的是它们没有标注自己描述的是"现在"还是"将来"。

---

## 3 · 现在该怎么做（普通开发者 / AI 同一条）

| 你要做的事 | 正确做法 |
| --- | --- |
| 给实体挂脚本 | 写 `.vks`，路径填进 `ScriptComponent::path`；Content Browser 过滤器列的是 `*.vks` |
| 查有哪些内建函数 | `docs/script_language_assessment.md`（能力边界）+ `engine/script/ScriptEngine.cpp` 的 `kBuiltins[]`（权威表） |
| 查生命周期 / 钩子语义 | `docs/script_framework.md`、`.vks` 示例 `assets/scripts/*.vks` |
| 让 AI 生成玩法脚本 | **先发 `script.info`**，把 `activeExtension` 喂给 AI；别让它自己从文档目录里挑语言 |
| 看到 `docs/script_api.md` | 知道那是**目标态 Lua 参考**，现在不能直接用（§6） |

⚠ **不要**把 `.lua` 文件挂到 `ScriptComponent` 上想"试试能不能跑"：
`AssetScan::isScript()` 不认它，脚本不会执行。
P0 时症状是"文件在、组件在、就是没有任何反应"（审计报告 §2 的静默失败）；
**P1 起 `ScriptRuntime::syncInstances()` 会打一条 `SCR-LANG` 告警**，
`diagnose.lastErrors` 也能捞到——从"静默"变成"可判定"，但不是"能跑"。

---

## 4 · 症状对照

| 症状 | 真因 | 怎么处理 |
| --- | --- | --- |
| 照 `script_api.md` 写了 `function M:Tick(dt)`，脚本没反应 | 写的是 Lua，运行时只加载 `.vks` | 改用 `.vks` 语法；或读 §7 的迁移状态 |
| 新建工程里没有脚本入口 | 模板生成的是 `assets/scripts/main.vks` | 正常；别去找 `main.lua` |
| 面板 Script 下拉里看不到我的 `.lua` | `isScript()` 只认 `.vks` | 正常，不是刷新问题 |
| `script.info` 的 `nonVksPaths` 非空 | 场景里有实体挂了非 `.vks` 路径 | 把这些路径改回 `.vks`，或删掉组件 |
| 日志里出现 `SCR-LANG ... status=not_executed`（P1 新增） | 同上——运行时在实例同步点给明确告警 | 这就是上一行的机器可读形态；处理方式相同 |

---

## 5 · 可判定入口：`script.info`

P0 把这条事实做成了命令，而不是又一份需要人去读的文档。
`command.list` 里能枚举到它，`--agent` 会话里随时可查：

```text
→ {"id":"1","cmd":"script.info","params":{}}
← VK-AGENT {"event":"result","id":"1","ok":true,"code":"OK","data":{
     "activeBackend": "vks",
     "activeExtension": ".vks",
     "luaBackend": "IMPLEMENTED_NOT_WIRED",
     "luaBackendWired": false,
     "authoritativeDoc": "docs/script_language_contract.md",
     "targetApiDoc": "docs/script_api.md",
     "targetApiDocStatus": "describes the Lua 5.4 target shape (106 API entries); not loadable by the running engine",
     "scriptEntities": 2,
     "scriptPaths": ["scripts/enemy_patrol.vks", "scripts/pickup.vks"],
     "nonVksPaths": [],
     "note": "ScriptComponent paths ending in .lua are NOT executed: LuaBackend is only instantiated in LuaSelfTest.cpp. ..."
   }, ...}
```

三个字段值得 AI 特别用：

- `activeExtension` —— 决定生成文件的后缀和语法，**不要从文档路径推断**。
- `luaBackendWired` —— 一旦接线完成会翻成 `true`，届时本文件的结论才失效。
- `nonVksPaths` —— 场景里所有"挂了但根本不会执行"的脚本路径，直接列出，不用扫盘。

实现在 `editor/AgentCommands.cpp`（`script.info` 注册块），是纯 `Read` 权限，
不改任何状态；`tools/verify_engine_p0.py` 的 A / B 组会钉住它的存在与字段。

---

## 6 · 文档职责表（以后别再互相打架）

| 文档 | 描述的对象 | 现在能不能照着写 |
| --- | --- | --- |
| **`docs/script_language_contract.md`（本文件）** | **当前二进制的事实** | **权威，先读** |
| `docs/script_language_assessment.md` | 2026-10-30 的 `.vks` 能力评估（84 函数 / 6 组件） | 是，但数字是快照，重跑自检再说 |
| `docs/script_framework.md` | `.vks` 语言与运行时设计 | 是 |
| `docs/script_api.md` | **目标态 Lua 5.4** 的用法与钩子 | **否**（照写不会被加载） |
| `docs/script_api_reference.md` | 自动生成的 106 条 Lua API 速查 | 否（同上，是目标态） |
| `docs/lua_cpp_split.md` | C++/Lua 的分工约定（设计决策） | 不是代码手册 |
| `docs/script_roadmap.md` | 分阶段施工记录 | 历史快照 |

`README.md` §7 与 `docs/getting_started.md` §7 的任务索引已经指向本文件。

---

## 7 · 什么时候会切到 Lua（以及各阶段做什么）

切换的**唯一判据**：`ScriptRuntime` 真正持有 `IScriptBackend`，
并且 `ScriptComponent::path` 按扩展名分派到 `LuaBackend`，
同时 `script.info` 的 `luaBackendWired` 翻成 `true`。

到时候还必须先解决三件事，否则会出现"切了语言、旧工程全哑"：

1. **旧资产迁移**：6 份 `.vks` 示例 + 所有现存场景里的 `ScriptComponent::path`
   需要转换或保留双后端并存期。
2. **API 对齐**：`.vks` 的 84 个内建函数与 Lua 的 106 个 `ApiTable` 条目不是
   一一对应（角度制 / 弧度制、`nav.goto` 保留字等差异，`ApiTable.cpp` 有注记）。
3. **回归登记**：脚本相关用例要能在两套后端下分别跑通。

**P0 交付**：一个权威结论、一个可查询命令（`script.info`）、
三处文档纠偏、一份症状对照表。
**P1 追加**：`SCR-LANG` 运行时告警——把「挂了 `.lua` 却静默不跑」
从玄学变成日志与 `diagnose.lastErrors` 都能抓到的可判定事件。
**P1 仍不做接线**：接线要先给 `ScriptRuntime` 抽出后端分派层，
断点 / 热重载 / 实例状态 / 统计四条链各做一遍双后端版本，改动面会
外溢到全部 `.vks` 回归用例——这属于 P2 的「功能大块」，不属于
「鲁棒性与工程健康」。P2 施工时以本节的三件事为验收前置。

---

## 8 · 复核命令

```bash
# 事实 2 / 3 / 4
grep -n "bool isScript" engine/project/AssetScan.cpp
grep -rn "LuaBackend be;" engine/script/ | grep -v LuaSelfTest      # 应为空
find assets -name "*.lua"                                          # 应为空
find assets -name "*.vks"

# 事实 5：真进程查询（Editor.exe --agent）
python tools/verify_engine_p0.py --only a,b

# P1 告警：非 .vks 路径在实例同步点可判定
grep -n "SCR-LANG" engine/script/ScriptRuntime.cpp

# 中文界面词条与静态契约
python tools/verify_i18n_coverage.py
```

> ⚠ 按项目约定，本节**不启动** `run_regression.py --all`；
> 只有用户再次明确要求时才跑全量回归。
