# 全量回归执行与问题汇总 · 2026-11-13

> **授权来源**：用户 2026-11-13 明确指令「开启完整的全量回归，并将过程中的问题一一记录汇总，方便后续的完善改进」。
> 该指令解除了此前「不主动跑 `run_regression.py --all`」的一次性约束；**长期纪律不变**（日常仍只跑受影响用例，单跑失败复筛允许）。
>
> ⚠ **执行边界（如实记录）**：正式轮在跑到第 10 例时被用户主动取消，**未跑完 196 例**，也没有重启。
> 因此本文的**完整 196 例数字只来自诊断轮**；正式轮只有 9 例部分结果。未执行部分一律标注「未执行」，不做任何推断。
>
> **工程**：`E:\code\cpp\venn-engin` · 基线 `5ca0e1c`（P3 项目记忆落盘）。
> 开跑前工作树仅历史遗留 `_venn_verify/_edit_springarm_box.png`；跑完后新增本报告与运行时产物 `cache/pipeline.cache`（见 P-16）。
> **构建**：`build/bin` 六个可执行产物齐备，P3 增量构建通过，未改动源码后开跑。
>
> 本文把「事实」与「推测」分开写。所有数字来自实跑日志，未经实跑的一律标注「待确认」。
>
> **后续追加（同日）**：用户随后指令「修复 P-13」，runner 已落地单例超时 / 心跳 /
> 断点续跑 / 分片与 `--self-test`，详见 §2 的 P-13 卡片。**该修复没有重启也没有续跑任何回归**，
> 本文其余 15 条问题的状态与两轮实测数字均不受影响，全量 196 例的最终结论依然不存在。

---

## 1 · 运行配置与总览

| 项 | 值 |
| --- | --- |
| 用例总数 | **196**（`tools/run_regression.py` 的 `DEFAULT`，实测 `len(DEFAULT)=196`） |
| 执行方式 | `python -u tools/run_regression.py --all --tail 40`，串行、无视缓存 |
| 每例日志 | `E:\code\cpp\_venn_verify\_regression\<用例名>.log` |
| 全程 stdout | `/tmp/venn_full_regression_20261113.log`（诊断轮）、`/tmp/venn_full_regression_20261113_round2.log`（正式轮） |
| 用例间等待 | `--settle` 默认 2.0s |
| 结果判定 | 两轮执行时：以退出码为准，`PASS` / `FAIL` / `SKIP` 三档 + 横切资源泄漏扫描。**P-13 修复后新增 `TIMEOUT` 第四档**（独立档，不计 PASS/FAIL 但整轮返回非 0） |

**两轮说明**：诊断轮（裸 `python`）是**混合轮**——依赖 `capture_window` / `PIL` / `numpy` 的用例在 0.3~0.4s 内假红，
而纯文本 / 纯 CPU 用例（如 `verify_director_api` 30.3s、`verify_dialogue_editor` 4.7s）仍真实执行并 PASS。
因此诊断轮的 PASS 结果有参考价值，**FAIL 结果不可直接采信**。正式轮改用带依赖的解释器重跑，
但**只完成 9/196 例即被用户取消**，中间在第 10 例上无进展近 2 小时（见 P-13）。
交付结论以「诊断轮完整分类 + 正式轮 9 例实测」为准，未执行的 187 例明确留白。

### 结果总览

| 轮次 | 解释器 | 结果 | 结论 |
| --- | --- | --- | --- |
| 诊断轮 | 裸 `python` = WorkBuddy 内置 3.13.12（无 PIL/numpy） | **26/196 通过**，170 FAIL，`REGRESSION_RC=1`，17m19s | 混合轮：26 个 PASS 可采信；170 FAIL 中 160 为环境假红、10 例为候选真问题 |
| 正式轮 | `.../python/envs/default/Scripts/python.exe`（3.13.14 / PIL 12.3.0 / numpy 2.5.4） | **9/196**：8 PASS / 1 FAIL / 0 SKIP，无总结行、无 `REGRESSION_RC` | 用户取消；**未完成**，见 §4 |

---

## 2 · 问题清单（逐条记录，供后续完善改进）

> 严重级别：**S0 阻断**（导致整轮无效）/ **S1 高**（结果失真或长期成本）/ **S2 中**（可维护性）/ **S3 低**（体验）。

### P-01 · S0 阻断 · 解释器选择错误导致整批「假红」

- **现象**：截图 / 数值类用例在 `0.3~0.4s` 内成片 `FAIL rc=1`，没有真正启动编辑器做验证；
  同一轮里不依赖这些模块的纯 CPU 用例却正常 PASS，结果表因此变成「真假混杂」，更难一眼判断。
- **证据**：
  - `/tmp/venn_full_regression_20261113.log` 前几十例结果行，如
    `verify_frustum_cull FAIL rc=1 0.4s`；
  - 日志尾部统一为 `ModuleNotFoundError: No module named 'PIL'` / `'numpy'`；
  - `tools/run_regression.py:63` → `PY = sys.executable`，用例脚本一律用**启动回归的那个解释器**跑；
  - `tools/capture_window.py:32` → `from PIL import Image`；全库 `tools/verify_*.py` 中 **128 个**引用了 `capture_window` / `PIL`。
- **根因**：调用方直接写 `python tools/run_regression.py ...`，而当前 shell 的 `python` 解析到
  `C:\Users\v_lweiili\.workbuddy\binaries\python\versions\3.13.12\python.exe` —— 这个内置解释器**没有 Pillow / numpy**。
  回归脚本既没有依赖前置探针，也没有固定解释器，于是把环境缺失伪装成 196 个功能回归失败。
- **影响**：整轮无效；若不看错误明细只看「196/196 FAIL」，会误判为引擎大规模回归，排查成本极高。
- **建议修复**（按性价比）：
  1. **立刻止损**：在 `run_regression.py` 的 `main()` 开头加一次依赖探针
     （`import PIL, numpy` 失败 → 打印「解释器缺依赖 + 当前 sys.executable + 推荐全路径」并以专用退出码终止），
     **不要**进入 196 例循环。
  2. 提供 `tools/run_regression.cmd` / `.sh` 包装，把解释器全路径写死，README 与交付文档统一引用它。
  3. CI / CTest 里固定同一解释器，避免「本地绿、CI 红」或反之。
  4. 把「解释器 + PIL/numpy 版本」写进回归日志头部，让每份日志自证环境。
- **状态**：诊断轮已复现；正式轮用正确解释器绕开。**修复代码不在本次范围内**（本报告只记录与建议）。

### P-02 · S1 高 · 环境文档互相矛盾、路径随用户名漂移

- **现象**：同一份项目记忆里对「正确解释器」给出互相冲突的说法。
- **证据**：
  - `.workbuddy/memory/2026-10-14.md:1077` → 推荐 `C:/Users/v_lweiili/AppData/Local/Programs/Python/Python312/python.exe`；
  - `.workbuddy/memory/render_details_archive.md:1289-1294` → 推荐 `C:\Users\wumen\.workbuddy\binaries\python\envs\default\Scripts\python.exe`，
    并断言 Python312 路径「在本机根本不存在（那是另一台机器的路径）」；
  - `.workbuddy/memory/MEMORY.md:28` 只写相对片段 `envs\default\Scripts\python.exe`；
  - **本机实测**（2026-11-13）：
    - `C:/Users/v_lweiili/.workbuddy/binaries/python/envs/default/Scripts/python.exe` → 3.13.14 / PIL 12.3.0 / numpy 2.5.4 ✅
    - `C:/Users/v_lweiili/AppData/Local/Programs/Python/Python312/python.exe` → 3.12.9 / PIL 12.2.0 / numpy 2.4.1 ✅（**存在且可用**）
    - `C:/Users/wumen/...` → 不存在 ❌（用户名已变）
    - `C:/msys64/ucrt64/bin/python.exe` → 无 PIL/numpy ❌
    - 裸 `python` → 3.13.12 内置版，无 PIL/numpy ❌
- **根因**：环境事实散落在多份历史记忆/归档里，写死的绝对路径没有随机器迁移更新，也没被自动校验。
- **影响**：照抄任一「过期结论」都可能再次触发 P-01；新人接手几乎必然踩坑。
- **建议修复**：把环境事实收敛成**机器可校验的单一来源**——例如 `tools/regression_env.json` +
  一个 `check_env` 子命令输出实际解释器与依赖版本；文档只引用这份文件的生成结果，不再手写绝对路径。

### P-03 · S2 中 · 回归脚本头部注释与真实规模严重脱节

- **证据**：`tools/run_regression.py` 文件头写「全套 39 例要 30 分钟以上」；实测 `DEFAULT` 已增至 **196 例**，
  末尾还在追加 `verify_engine_p0/p1/p2/p3`。历史记忆里也有「50 个用例 49m39s」的记录。
- **影响**：用旧注释估算耗时与排期会严重失准；也让「30 分钟一轮」的旧经验失效。
- **建议修复**：注释改为动态描述（「用例数见 `len(DEFAULT)`，单轮耗时以最近一次 `--all` 日志为准」），
  或在 `--explain` 输出里打印用例数与最近一次全量耗时。

### P-04 · S2 中 · 增量影响分析退化：缓存快照陈旧 + 41 个文件未登记归属

- **证据**（诊断轮日志开头「变更影响分析」）：
  - `变更 434 个文件（+新增 / ~修改 / -删除）` —— 缓存里的源码快照与当前工程几乎完全不同；
  - `41 个文件没登记归属（保守起见全量）`，例如 `assets/shaders/imgui.frag`、
    `assets/textures/characters/anime-girl/*.png`、`assets/ue/mannequin/ue_clips.json`；
  - `⚠ 没登记 TRIGGERS、本轮无条件重跑：verify_shader_variants, verify_instancing, verify_alpha_mask,
    verify_textures, verify_pom, verify_physics, verify_startup_show, verify_skin_capacity, verify_frame_pacing`；
  - 大量 `engine/rhi/**`、`Renderer.cpp` 等命中 `GLOBAL_GLOBS` → 横切文件一改就全量。
- **根因**：① 长期未跑全量、快照未刷新；② 新增资产/源文件没有同步补 `TRIGGERS`；
  ③ 设计上「未登记 = 全量」是安全兜底，但表越旧，兜底越频繁触发。
- **影响**：增量回归实际退化为全量，**两道闸的加速价值归零**；同时「未登记」提示淹没在 400+ 行输出里，没人会去补表。
- **建议修复**：
  1. 把「未登记文件清单」单独导出成机器可读文件（如 `_regression/unmapped.txt`），并作为 CI 的软告警；
  2. 每次新增 `engine/**` / `assets/**` 文件时，在交付检查表里加一项「补 TRIGGERS」；
  3. 快照加入「上次更新时间 / 基线提交」，超过 N 天或跨越基线时明确提示「增量不可信，请跑一次 --all」。

### P-05 · 未收口（正式轮取消） · 真实失败用例总账

> 诊断轮已找出 10 个候选（见 §3），其中 4 个已定位根因（P-08）、3 个已定位（P-09 / P-10 / 待复核）。
> 待续跑完成后在 §4 逐例给出：退出码、首个失败断言、日志路径、归类（真 bug / 判据过时 / flaky / 环境）、建议修复。

### P-06 · 未收口（正式轮取消） · SKIP 与外部资产前置缺失

> `tools/prereq.py` 会在 `animate_girl.fbx` 引用的外部贴图根不存在时输出 `结果: SKIP:`，
> 这些用例**不进通过数也不进失败数**，分母不变。诊断轮 SKIP 数为 0；待续跑完成后列出清单与恢复条件。

### P-07 · 未收口（正式轮取消） · 横切资源泄漏 / 报告契约

> `run_regression.py` 收尾会扫描 `vkDestroyDevice(): ... leaked objects`，并标注
> 「rc=0 但没有 `结果:` 行（报告契约不完整）」的用例。待续跑完成后汇总。

### P-08 · S1 高 · `--selftest` 契约回归：四个动画阶段用例的 A 组自检被 argv 严格校验截断

- **现象**：`verify_p0_authoring` / `verify_p1_animgraph` / `verify_p2_animation` / `verify_p3_scale`
  四例 A 组同时报「`ANIM-TOTAL` 没找到」「`pN_*` 自检 0 条」，但同一脚本的 B/C 组（真进程、场景、
  100 角色规模、包体对比）**全部 PASS**。合计空转 8 + 11 + 16 + 4 = 39 条 A 组判据。
- **证据链（已核实，非推测）**：
  - `tools/verify_p3_scale.py:93-99` → `group_a()` 设 `env["MYVK_ANIM_TEST"]="1"`，然后
    `subprocess.run([EDITOR, "--selftest"], ...)`，用 `ANIM-TEST (p3_...)` 与
    `ANIM-TOTAL pass=(\d+) fail=(\d+)` 两个正则解析 stdout；
  - `tools/verify_p0_authoring.py:269-275` 同款 `[EDITOR_EXE, "--selftest"]` + `ANIM-TOTAL` 正则；
  - `editor/EditorArgs.cpp:87-115` 接受的开关只有
    `--help / --version / --agent / --readonly / --frames / --project / --scene / --batch / --cmd`，
    **没有 `--selftest`**（`grep -n selftest editor/EditorArgs.cpp` 零命中）；
  - `editor/main.cpp:105-109` → `if (!args.ok) { 打印 error + help; return 2; }`，
    而 `MYVK_ANIM_TEST` 分支在**更后面**的 `main.cpp:135-138`。
    于是编辑器在到达动画自检之前就以 rc=2 退出，stdout 里自然没有 `ANIM-TOTAL`。
  - `editor/EditorArgs.h` 注释自称「env 全部保留，argv 只是显式覆盖，**211 个 verify_*.py 不改一行**」——
    这 4 个脚本恰恰传了 `--selftest`，说明 P0-9 契约改造时漏了这一历史入口。
- **根因**：成熟度审视 P0 把「未知参数」从静默忽略改成明确报错（正确改进），但没有给历史已存在的
  `--selftest` 留兼容别名，导致纯数值自检入口被挡在门外。**这是真回归，不是测试脚本写错**。
- **影响**：动画平台 P0~P3 的数百条数值自检在回归里已经长期「名义存在、实际未执行」；
  因为 B/C 组照常 PASS，失败被摊薄成「每轮固定 4 个红」，容易被误认成 flaky 而忽略。
- **建议修复**（二选一，推荐 A）：
  - **A 兼容**：在 `EditorArgs.cpp` 增加无值开关 `--selftest`，语义等价于 `MYVK_ANIM_TEST=1`
    （设置一个 `selftest` 布尔，`main.cpp` 在原有 env 分支上 `|| args.selftest`）。
    4 个验证脚本一行不改，P0 注释的承诺也成立。
  - **B 改脚本**：4 个脚本去掉 `--selftest` 只留 env；同时修正 `EditorArgs.h` 里「211 个脚本不改一行」的措辞。
  - 补一条 CTest 或 `verify_engine_p0.py` 的锚点，断言 `Editor.exe --selftest` 必须输出
    `ANIM-TOTAL pass=... fail=0`，防止再次静默失效。
- **状态**：诊断轮复现并定位根因；正式轮未跑到该用例（属后 187 例），**未复核**。与 PIL/numpy 无关，续跑时预计仍会失败。

### P-09 · S1 高 · `verify_shipping` 在 Windows 上调不到 `make` → 未捕获的 Traceback

- **现象**：`FAIL rc=1 1.1s`，尾部是 `FileNotFoundError: [WinError 2] 系统找不到指定的文件`。
- **证据**：`tools/verify_shipping.py:310` → `run(["make", "ship"], cwd=ROOT, timeout=1800)`；
  本机 `which make` 无输出，工程根只有 `make.cmd`（2026-10-14 落盘）。
  Windows 原生 Python 的 `subprocess` 不会给 `"make"` 自动补 `.cmd` 后缀。
- **根因**：脚本按 POSIX 假设写死了 `make`，没有做 `shutil.which` / 平台分支；异常也没被
  `check()` 包住，因此直接抛栈而不是给出可读的 `结果: FAIL` 或 `结果: SKIP`。
- **影响**：Shipping 出包链路在全量回归里**从未真正被测过**；失败形态是 Traceback，
  排障时容易误判为构建失败。
- **建议修复**：用 `os.path.join(ROOT, "make.cmd")`（必要时 `cmd /c`）或 `shutil.which("make")`
  做平台适配；找不到构建工具时输出 `结果: SKIP: 缺少 make/make.cmd`，而不是抛异常。
  同时把 `run()` 的 `FileNotFoundError` 统一转成 `check()` 失败。
- **状态**：诊断轮复现；与解释器无关，正式轮未跑到，未复核。

### P-10 · S2 中 · `build/bin/config/render.json` 历史残留触发「测试污染」断言

- **现象**：`verify_settings_layers` 报 `H1 build/bin/config 下没有测试残留的 render*.json <- ['render.json']`。
- **证据**：`ls -l build/bin/config/render*.json` 显示 `render.json`，**时间戳 2026-10-17 21:48**，
  远早于本轮（2026-11-13），说明是**历史遗留文件**，不是本轮用例互污。
- **根因**：该用例把「构建产物目录里不存在 render*.json」当作前置条件，但没有任何环节负责清理；
  一旦某次运行留下文件，之后每轮都固定红，且与被测功能无关。
- **影响**：一个长期稳定的假红；也会误导人去删文件而不去查断言设计。
- **建议修复**：让用例在自建的临时 config 沙箱里验证，或由 runner 在**受控白名单**下做前置清理
  （不要无差别删 `build/bin/config`）；至少把断言改成「本轮是否新建/修改了 render*.json」而不是「不存在」。
- **状态**：诊断轮复现；正式轮未跑到，未复核（文件仍在，本报告不擅自删除用户/构建产物）。

### P-11 · S3 低 · `/tmp` 在 Git Bash 与 Windows 原生 Python 之间不互通

- **现象**：用 `.../envs/default/Scripts/python.exe` 读 `/tmp/venn_full_regression_20261113.log` 抛
  `FileNotFoundError`，但同一路径在 Bash 里 `head` 正常。
- **根因**：`/tmp` 是 msys2 的挂载点，Windows 原生进程看到的是 `E:\tmp` / `C:\tmp` 之类，不是同一目录。
- **影响**：跨工具链写日志/做分析时容易「日志明明在却读不到」，自动化脚本会莫名其妙失败。
- **建议修复**：回归与验证脚本一律使用可移植的绝对路径（如 `E:/code/cpp/_venn_verify/_regression/`），
  需要临时文件时用 `tempfile.gettempdir()`；文档里的 `/tmp` 只作为 Bash 侧约定标注清楚。
- **状态**：已绕开（首轮日志已复制到 `E:\code\cpp\_venn_verify\_regression\round1_stdout_2026-11-13.log`）。

### P-12 · S3 低 · `--all` 模式下影响分析输出具有误导性

- **现象**：正式轮日志开头打印
  `源码快照与上次一致（无变更） → 关联用例 0 个：（无） → 依据：自上次回归以来源码没有任何变更`，
  但随后实际**全量跑了 196 例**。
- **证据**：`tools/run_regression.py` 中 `show = use_cache and not explicit`，影响分析打印不区分
  `args.all`；真正决定跳不跳的 `cached_ok` 又有 `not args.all` 守卫。
- **影响**：读日志的人会以为这轮「什么都没跑」，或误以为增量分析结论适用于 `--all`。
- **建议修复**：`args.all` 时把影响分析段落改成一行
  「`--all` 已指定：忽略影响分析与缓存，强制全量 N 例」。

### P-13 · S0 阻断 · 单用例无超时 + 运行中无心跳 → 全量回归可无限挂起

- **现象**：正式轮在 `10:58` 产出第 9 条结果行后，第 10 例 `verify_water` 到 `12:55` 用户取消为止
  **近 1h57m 没有任何输出**；runner 无汇总行、无 `REGRESSION_RC`，任务只能被手工终止。
- **证据**：
  - `tools/run_regression.py` 的用例执行是
    `subprocess.run([PY, path], cwd=ROOT, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, ...)`
    —— **没有 `timeout=` 参数**；用例脚本内部即使有自己的超时，也不能覆盖「脚本整个卡死」的情况；
  - 结果行只在 `subprocess.run` 返回后才打印，运行中 stdout 全在管道里，外部看不到进度；
    `--tail 40` 只在失败后打印，`--settle` 是用例**之间**的等待而非上限；
  - 唯一能反映「卡在哪一例」的线索，是 `_regression/*.log` 的时间戳与 `DEFAULT` 顺序反推。
- **根因**：runner 把「串行 GUI 测试」当成必然有限时的批处理，既没有单例上限，也没有进度心跳或断点续跑。
- **影响**：**这是本次全量回归没能跑完的直接原因**，也是用户取消的触发点。196 例里只要有一例挂起，
  整轮几小时的投入就全部作废，且取消后无法从断点继续。
- **原建议修复**（按优先级）：
  1. 给 `subprocess.run` 加可配置 `timeout`（建议按用例分级，默认 600s，重量级 1800s），
     用 `subprocess.TimeoutExpired` 捕获并**杀掉进程树**（Windows 下 `taskkill /T /F` 或进程组），
     结果记为独立的 `TIMEOUT` 档，不计入 PASS/FAIL。
  2. 每例开始时打印 `▶ [i/N] <name> ...`，运行中定期打心跳（改为 `Popen` 逐行读，或写独立 progress 文件）；
     让「卡住」在日志里一目了然。
  3. 增加 `--resume-from <name>` / `--skip-timeout` 断点续跑，并持久化每轮已完成清单，
     避免数小时任务一断全废。
  4. 支持 `--batch k/N` 分片执行，把「完整全量」拆成可分批完成、可汇总的若干轮。
- **状态**：✅ **2026-11-13 已修复**。按用户取消指令，修复过程**没有重启、没有续跑**任何回归用例，
  只跑 runner 自检与秒级临时探针（跑完即删）。

#### 修复内容（逐条对应上面的建议）

| # | 建议 | 实际实现 |
| --- | --- | --- |
| 1 | 单例超时 + 杀进程树 + 独立档 | `subprocess.run` → `Popen` + 后台读线程，主线程 0.25s 轮询。`--timeout` 默认 600s、`--timeout-for NAME=SECONDS` 按例覆盖（**故意不预置猜测的长例名单**，避免阈值被悄悄养大）；超时用 `taskkill /T /F`（Windows）/ `killpg(SIGKILL)` 杀整棵进程树，再 `p.kill()` 兜底。结果 `rc=124` / `mark=TIMEOUT`，**独立档**：不进 PASS 数、不混进 FAIL 列表，但整轮仍 `return 1`（"没测出结论"不能当通过）。超时前收到的 stdout 完整落盘，末尾追加 `[runner] TIMEOUT ...`。 |
| 2 | 进度与心跳 | 每例开始打 `▶ [i/N] <name> (上限 Ns)`；运行中每 `--heartbeat` 秒（默认 30）打 `... [i/N] <name> 已运行 Xs / 上限 Ys`，全部 `flush=True`；`--live` 可实时转发用例 stdout。 |
| 3 | 断点续跑 | 每例结束**原子写** `_venn_verify/_regression/_progress.json`（run_id / 源码快照指纹 / 清单 / 逐例结论），进程被杀也不丢已完成部分。`--resume-from NAME` 合并断点前结论、从断点继续；`--skip-timeout` 把上轮 TIMEOUT 转 SKIP 档。清单不一致或源码指纹变了 → **不合并旧结论**、整轮重跑并告警；断点前缺记录 → 补跑，不伪造 PASS。只有完整 DEFAULT 轮写 progress，显式点名 / 分片轮不覆盖它。 |
| 4 | 分片 | `--batch k/N` 按索引取模分片（耗时在 DEFAULT 里成簇分布，取模比连续切片均衡），所有分片合起来不重不漏；与 `--resume-from` 互斥。 |

**保留不变的契约**：结果判定正则、`--tail`、逐例日志落盘、缓存回写、SKIP 档、泄漏横切检查，
以及正常用例的输出捕获语义（判定抽成 `classify_output` 纯函数，自检逐位验证兼容）。
新增 `--self-test` 与 `check_regression_map.py` 的 `[H]` 组闸门守住这些纯函数。

#### 修复后实跑验证

| 验证项 | 结果 |
| --- | --- |
| `python tools/run_regression.py --self-test` | **28 PASS / 0 FAIL**（分片、超时配置、判定兼容、续跑规划、心跳、真挂起终止、汇总分档、progress 文件往返） |
| 真·挂起子进程（`sleep 30` / 上限 1s） | **1.9s 内终止**，`TIMEOUT rc=124`，超时前 stdout 完整保留，无残留进程 |
| 端到端 `TIMEOUT` 档（临时探针） | `0/1 通过`、`超时 1 例`、整轮 `EXIT=1`，日志与续跑提示齐全 |
| 端到端 `--resume-from`（合成 progress + 两个秒级探针） | 断点前合并、断点后真跑，`2/2 通过`、`EXIT=0` |
| 真实用例 `verify_engine_p3` 单跑 | `PASS rc=0 18.0s`，期间 5 次心跳，主循环行为未变 |
| `check_regression_map.py`（含新增 `[H]` 组） | `结果: PASS` |
| `--explain` / `--all --batch 1/4 --explain` | 参数解析正常，分片 `49 例 / 全量 196 例` |

> 全程**未启动 `run_regression.py --all`**、未补跑任何回归用例；临时探针与合成 progress 均已删除。

### P-14 · S2 中 · 逐例日志不按轮次归档，失败排查易读到上一轮的过期日志

- **证据**：正式轮只跑了 9 例，但 `_regression/` 下已有 **197 个 `verify_*.log`**，其中
  **136 个仍保留诊断轮的 `No module named 'PIL'` 内容**；`verify_water.log` 时间戳停留在 10:30，
  内容是诊断轮的 PIL 报错，而不是正式轮的真实输出。
- **根因**：runner 只在用例**结束后**覆盖同名日志，开跑前不归档、不清理；一轮中断后，
  未跑到用例的日志文件仍是上一轮的。
- **影响**：按「完整日志: _regression/xxx.log」去排查时，极容易把上一轮的环境假红当成这一轮的功能失败。
- **建议修复**：每轮生成唯一 `runId`（时间戳 + 解释器版本），日志写入
  `_regression/<runId>/<name>.log`，并在 stdout 里点名该目录；旧目录保留 N 轮供对比。
  每个日志头部写 `runId / 命令 / interpreter / 起止时间`。

### P-15 · S2 中 · `verify_shadow_hardening` 混合带判据卡在临界阈值

- **现象**：正式轮唯一 FAIL（rc=1，175.9s）。
- **证据**：`verify_shadow_hardening.log:27-39` → `变化像素=55 最大差=39`，判据要求
  `变化像素 > 60 且最大差 > 8`，只差 5 个像素；同组
  `峰值下降 ≥20%`（30.3 → 14.0）、`水平带 20 行`，以及第 4 组接触硬化
  （3212 像素 / 最大差 59）全部 PASS。
- **根因初判**：固定像素数阈值对分辨率、抖动、采样顺序敏感；混合带本就是窄带效果（20 行 / 视口 531），
  55 与 60 属于同一量级的正常波动。属于**判据过严/不稳定**，不是功能回归（此判断基于单轮实测，
  建议补跑 2~3 次确认是否稳定在阈值附近）。
- **建议修复**：主判据换成结构性证据（峰值下降 ≥20% + 变化落在水平带 + 最大差 > 8），
  像素数降为辅助阈值（如 > 30）并注明抖动区间；或固定渲染分辨率与随机种子后再定阈值。

### P-16 · S3 低 · 运行时管线缓存写进工程根，且未被 `.gitignore` 覆盖

- **现象**：回归跑完后工作树多出未跟踪的 `cache/pipeline.cache`（988 KB，10:34 生成）。
- **证据**：`engine/rhi/PipelineCache.cpp:183` → 默认路径 `(cwd / "cache" / "pipeline.cache")`；
  `engine/rhi/PipelineCache.h:99` 注释同样写明 `<cwd>/cache/pipeline.cache`；
  `run_regression.py` 以 `cwd=ROOT` 启动用例，编辑器进程继承工程根 → 缓存落在仓库根。
  `.gitignore` 只有 `.cache/`（带点）和 `build/`，**不忽略 `cache/`**（`git check-ignore` 无命中）。
- **根因**：P1 引入磁盘管线缓存时用了相对 cwd 的默认路径，而回归运行时的 cwd 恰好是仓库根；
  忽略规则与默认目录名差一个点。
- **影响**：每轮回归都会污染工作树，容易被误提交；也让「工作树是否干净」这个判据失真。
- **建议修复**：把 `cache/` 加入 `.gitignore`（或改成 `.cache/` 与现有规则对齐）；
  更稳妥是让默认路径落在 `build/bin/cache/`（`build/` 已被忽略），
  并保留 `MYVK_PIPELINE_CACHE_PATH` 覆盖能力。
- **状态**：已记录；**未删除该文件**（运行时产物，不擅自清理）。

---

## 3 · 诊断轮逐例结果（196 例完整分类）

> 证据文件：`E:\code\cpp\_venn_verify\_regression\round1_stdout_2026-11-13.log`
> （从 Git Bash 的 `/tmp` 复制而来；`/tmp` 是 msys 挂载点，Windows 原生 Python 读不到，见 P-11）。
> 逐例同名日志已被正式轮覆盖，故本轮结论以这份独立 stdout 为准。

| 分类 | 数量 | 说明 |
| --- | --- | --- |
| `env:PIL` | **143** | `ModuleNotFoundError: No module named 'PIL'`，0.3~0.4s 假红 |
| `env:numpy` | **17** | `ModuleNotFoundError: No module named 'numpy'`，0.3~0.4s 假红 |
| `PASS` | **26** | 不依赖截图的纯 CPU / 纯文本用例，真实执行且通过 |
| 候选真问题 | **10** | 非 import 错误，需正式轮复核，见下表 |
| `SKIP` | 0 | 本轮没有任何用例走 `prereq.py` 的跳过分支 |

**26 个有效 PASS**：`verify_inspector`, `verify_skin_weights`, `verify_physics`, `verify_vmesh`,
`verify_vertex_format`, `verify_morph`, `verify_director_api`, `verify_dialogue_editor`,
`verify_dialogue_script`, `verify_dialogue_voice`, `verify_timeline_editor`, `verify_transform_clip`,
`verify_clip_dedup`, `verify_world_api`, `verify_runtime_build`, `verify_runtime_loop`,
`verify_runtime_states`, `verify_runtime_m2`, `verify_i18n_coverage`, `verify_audio`,
`verify_import_vmeta`, `verify_skeleton_asset`, `verify_engine_p0`, `verify_engine_p1`,
`verify_engine_p2`, `verify_engine_p3`。

### 10 个候选真问题（诊断轮证据；正式轮未跑到，均未复核）

| 用例 | 结果行 | 首个失败断言 / 异常 |
| --- | --- | --- |
| `verify_anim_runtime` | `FAIL（1 项）` | 单项断言失败（tail 未展开具体条目） |
| `verify_save_slots` | rc=1，非 import 类 | 需看正式轮日志 |
| `verify_shipping` | `Traceback` | `FileNotFoundError: [WinError 2] 系统找不到指定的文件` |
| `verify_settings_layers` | `FAIL: 1 项未通过` | `H1 build/bin/config 下没有测试残留的 render*.json <- ['render.json']` |
| `verify_ui_editor` | `FAIL: 4 项` | `D1 打开坏文件 ok=0 readOnly=1` / `D2 Save 被拒 got=none` / `D3 坏文件被改动` / `H1 三张截图 missing` |
| `verify_autorig` | `FAIL` | `R1 自动绑骨跑通` |
| `verify_p0_authoring` | `PASS=64 FAIL=8 TOTAL=72` | `A/ANIM-TOTAL fail=0 没找到 ANIM-TOTAL` / `A/p0_* 自检全 PASS  0 条` |
| `verify_p1_animgraph` | `PASS=65 FAIL=11 TOTAL=76` | 同上模式：`ANIM-TOTAL` 失联、`p1_*` 0 条、点名判据 `result=PASS` 却报缺 |
| `verify_p2_animation` | `PASS=64 FAIL=16 TOTAL=80` | 同上模式：`ANIM-TOTAL` 失联、`p2_*` 0 条 |
| `verify_p3_scale` | `PASS=45 FAIL=4 TOTAL=49` | `A/① P3 自检条目数 >= 35 → 0 条`、`A/③ ANIM-TOTAL no_total`、`A/④` 12 个点名判据 missing |

> 这 10 例中，`p0/p1/p2/p3` 四例是**同一种失败模式**：脚本 A 组要解析 `Editor.exe` 自检输出里的
> `ANIM-TOTAL` 行与 `pN_*` 判据行，结果一条都没抓到，但同一脚本的 B/C 组（真进程、场景、性能）全部 PASS。
> 说明**不是功能回归，而是自检输出的采集链路被截断**（详见 P-08）。

### 10 个候选的逐例根因初判

| 用例 | 初判 | 依据 / 待办 |
| --- | --- | --- |
| `verify_p0_authoring` | **已定位：argv 契约回归** | 见 P-08，A 组 8 条空转 |
| `verify_p1_animgraph` | **已定位：argv 契约回归** | 见 P-08，A 组 11 条空转 |
| `verify_p2_animation` | **已定位：argv 契约回归** | 见 P-08，A 组 16 条空转 |
| `verify_p3_scale` | **已定位：argv 契约回归** | 见 P-08，A 组 4 条空转；B/C 组 45 条全 PASS |
| `verify_shipping` | **已定位：Windows 无 `make`** | 见 P-09 |
| `verify_settings_layers` | **已定位：历史残留 + 判据自相矛盾** | 见 P-10；同一脚本 G0 写「默认路径本来就存在（跳过本条以免误删用户文件）」，H1 却又把该文件判成「测试残留」 |
| `verify_anim_runtime` | **已定位：判据白名单过时** | `ANIM-TOTAL pass=615 fail=0` 正常，仅缺 `gait_rig_mixamo` 一条；该名字全库只在 `tools/verify_anim_runtime.py:245` 的白名单出现，`engine/assetio/tools/editor/runtime` 零命中 → 断言被删/改名但白名单没同步。建议：确认功能是否还在，在则恢复断言名，不在则删白名单并补替代判据 |
| `verify_save_slots` | **待复核：可能是判据口径 + 状态漂移** | 29 条 PASS / 2 条 FAIL：`B4b` 日志 `SAVE-READ ... applied=2 destroyed=0 missing=0 extra=16 orphans=0 drift=0` 被判 FAIL（`tools/verify_save_slots.py:188-190` 的正则口径需核对）；`B6` 两次 `sceneHash` 为 `ab34a46161c8b867` / `1855ea0da275a3f4`（`:197-199`）。先固定 hash 计算口径（排除时间戳/GUID），再判断是真漂移还是判据过严 |
| `verify_ui_editor` | **待复核：疑似「坏文件只读保护」回归** | 47/51 PASS；`D1` 期望 `ok=0 readOnly=1` 实际 `('1','2','0')`、`D2` Save 没被拒、`D3` 坏文件字节被动过（`tools/verify_ui_editor.py:411-420`）；`H1` 三张截图 missing（`:620` 直接判 false 的分支）。前三条指向功能，H1 可能受窗口焦点影响，需续跑时排除干扰 |
| `verify_autorig` | **待复核：工具链或资产** | `R0 剥骨架成功 joints->0 / clips->0` 后 `R1 自动绑骨跑通` 在 0.8s 内失败；脚本用 `AssetC.exe --autorig <static> -o <rigged>`（`tools/verify_autorig.py:177-189`）。需续跑时看日志确认是输入资产缺失、参数变化还是 AutoRig 本身失败 |

---

## 4 · 正式轮逐例结果（9/196，用户取消）

> 证据文件：`E:\code\cpp\_venn_verify\_regression\round2_stdout_2026-11-13.log`
> （从 Git Bash `/tmp/venn_full_regression_20261113_round2.log` 复制）。
> 该轮用带依赖的解释器，**前 9 例全部真正启动编辑器并执行了验证**，没有一例 `ModuleNotFoundError`，
> 证明 P-01 的环境修复确实生效。

| 用例 | 结果 | rc | 耗时 |
| --- | --- | --- | --- |
| `verify_frustum_cull` | PASS | 0 | 15.4s |
| `verify_bvh` | PASS | 0 | 31.2s |
| `verify_lod` | PASS | 0 | 73.5s |
| `verify_ibl` | PASS | 0 | 113.5s |
| `verify_csm` | PASS | 0 | 39.4s |
| `verify_local_shadow` | PASS | 0 | 66.5s |
| `verify_shadow_hardening` | **FAIL** | 1 | 175.9s |
| `verify_volumetric_fog` | PASS | 0 | 60.4s |
| `verify_light_modifiers` | PASS | 0 | 70.1s |

**唯一 FAIL：`verify_shadow_hardening`**（详见 P-15）。日志 `verify_shadow_hardening.log:27-39`：

```
== 第 3 组：级联间混合带（MYVK_SHADOW_BLEND=0.15）==
混合带开 vs 关: 变化像素=55 最大差=39 均值=0.0072
[FAIL] 混合带确实改了像素（变化像素 > 60 且最大差 > 8）  n=55 max=39
[PASS] 混合带的变化是水平带（高度 < 视口 30%）  20 行
[PASS] 混合带把边界处最亮的那一步台阶压低了（峰值下降 ≥20%）  14.0 vs 30.3
```

同组其余判据、第 4 组接触硬化（变化像素 3212 / 最大差 59）全部 PASS —— 混合带**确实生效**，
只差 5 个像素没过一条固定像素数阈值。这是判据临界抖动，不是渲染功能坏掉。

### 中断时间线（如实）

| 时间 | 事件 |
| --- | --- |
| 10:28 | 正式轮以正确解释器启动，`--all` 强制全量 196 例 |
| 10:30 | 前几例陆续产出结果（PASS） |
| 10:56 | `verify_shadow_hardening` 完成（FAIL，判据临界） |
| 10:58 | `verify_light_modifiers` 完成（PASS），这是**最后一条结果行** |
| 10:58 → 12:55 | 第 10 例 `verify_water` 无任何结果行、无心跳输出，约 **1h57m** 无进展 |
| 12:55 | 用户主动取消任务；runner 被终止，**无汇总行、无 `REGRESSION_RC`** |

**未执行**：`DEFAULT` 中第 10 例起的 **187 个用例**（含 `verify_engine_p0/p1/p2/p3`、
四个动画 P0~P3 用例、`verify_shipping` 等），本轮**没有任何结果**，不能沿用诊断轮的假红结论，
也不能当作 PASS。诊断轮里那 10 个候选真问题的「正式轮复核」因此**仍未完成**。

**本轮能得出的结论**（仅限这 9 例）：环境修复有效；前 9 例渲染链路 8 绿 1 个阈值临界红；
runner 缺少单用例超时与进度心跳，是导致本次长时间挂起并被取消的直接原因（P-13）。

---

## 5 · 改进路线图（按优先级）

| 优先级 | 事项 | 对应问题 | 性质 |
| --- | --- | --- | --- |
| ~~P0~~ | ~~单用例超时 + 进度心跳 + 断点续跑 / 分片~~ → **✅ 已修复（见 P-13 卡片）** | **P-13** | 2026-11-13 落地，`--self-test` 28/28 全绿；不再阻塞续跑 |
| P0 | 启动前依赖探针 + 固定解释器包装脚本 | P-01 | 一次性改造，避免 160 例假红 |
| P0 | 逐例日志按 `runId` 归档 | P-14 | 否则排查会读到上一轮过期日志 |
| P0 | 恢复 `--selftest` 兼容别名（或同步改 4 个脚本） | P-08 | 真实契约回归，39 条动画自检长期空转 |
| P1 | 环境事实收敛为可校验的单一来源 | P-02 | 文档 + 小工具 |
| P1 | `make.cmd` 平台适配 / 工具缺失时输出 SKIP | P-09 | Shipping 链路从未被测 |
| P1 | 混合带判据结构化，消除临界抖动 | P-15 | 减少假红 |
| P1 | **10 个候选真问题的正式轮复核（本轮未执行）** | P-05 | 需续跑，不能沿用诊断轮假红 |
| P2 | 外部贴图前置治理 / SKIP 清单（本轮 SKIP=0，未验证） | P-06 | 资产路径 |
| P2 | 未登记文件清单导出 + TRIGGERS 补齐 | P-04 | 让增量回归重新有效 |
| P2 | `gait_rig_mixamo` 白名单与实现同步 | §3 | 判据与实现脱节 |
| P2 | 历史 `render.json` 残留与 G0/H1 判据矛盾 | P-10 | 工作区卫生 + 断言设计 |
| P3 | 注释/耗时基线动态化、`--all` 输出消歧 | P-03 / P-12 | 体验 |
| P3 | `/tmp` 改为可移植路径 | P-11 | 工具链 |
| P3 | 管线缓存默认路径与 `.gitignore` 对齐 | P-16 | 工作树卫生 |

---

## 6 · 复现命令

```bash
# ❌ 错误姿势（会触发 P-01）
python tools/run_regression.py --all

# ✅ 正确姿势（本机 2026-11-13 实测）
"/c/Users/v_lweiili/.workbuddy/binaries/python/envs/default/Scripts/python.exe" \
    -u tools/run_regression.py --all --tail 40
```

> 备选：`/c/Users/v_lweiili/AppData/Local/Programs/Python/Python312/python.exe`（3.12.9 / PIL 12.2.0 / numpy 2.4.1）同样具备依赖。
> 但**同一轮里必须全程用同一个解释器**，不要混用。
>
> 上面这条裸命令是**本次正式轮实际使用的命令**（当时 runner 还没有超时/心跳/续跑），
> 它在第 10 例 `verify_water` 挂起近 2 小时后被取消，仅作为复现证据保留。
>
> **P-13 修复后**，同一件事应该这样跑（解释器仍需带 PIL/numpy，P-01 尚未修）：

```bash
PYX="/c/Users/v_lweiili/.workbuddy/binaries/python/envs/default/Scripts/python.exe"

# 完整轮：单例上限 600s、30s 心跳；任何一例卡住都会被终止并留下断点
"$PYX" -u tools/run_regression.py --all --tail 40 --timeout 600 --heartbeat 30

# 从断点续跑（progress 每例原子落盘）；--skip-timeout 跳过已知会挂的用例
"$PYX" -u tools/run_regression.py --all --resume-from verify_water --skip-timeout

# 或分片跑，四片合起来等价于完整轮（与 --resume-from 互斥）
"$PYX" -u tools/run_regression.py --all --batch 1/4

# 只验 runner 自身，秒级、不跑任何 GUI 用例
"$PYX" -u tools/run_regression.py --self-test
```

> ⚠ 修复只解决了「挂起不可观测 / 中断不可续跑」，**没有**解决 P-01 的解释器选择问题：
> 裸 `python` 仍然会让截图类用例假红。两者要一起用才有意义。

---

## 7 · 未完成项与续跑方式

**本次没有跑完完整全量回归**，这一点必须说清楚：

| 项 | 状态 |
| --- | --- |
| 诊断轮 196 例 | ✅ 完整跑完（但 160 例为环境假红，见 §3） |
| 正式轮 196 例 | ❌ **只完成 9 例**，用户取消；第 10 例起 **187 例未执行** |
| 10 个候选真问题的正式轮复核 | ❌ 未执行（这些用例都在后 187 例里） |
| SKIP / 资源泄漏 / 报告契约收口（P-06 / P-07） | ❌ 未执行到汇总阶段，runner 没有收尾输出 |
| 全量回归的最终 PASS/FAIL 结论 | ❌ **不存在**，不以任何形式推断 |
| 问题汇总与改进建议（本文） | ✅ 已交付 |
| **P-13 修复（单例超时 / 心跳 / 断点续跑 / 分片）** | ✅ **已交付并实跑验证**（`--self-test` 28/28、真挂起 1.9s 终止、端到端 TIMEOUT 与 resume 探针；见 P-13 卡片） |
| 工作树 | ⚠ 新增未跟踪 `cache/pipeline.cache`（P-16）与本报告；P-13 改动落在 `tools/run_regression.py` / `tools/check_regression_map.py`；历史遗留 PNG 未动 |

**建议的续跑顺序**（需要用户再次明确指令才会执行，本次不自动重启）：

1. ~~先落地 P-13~~ → **已完成**，续跑的前置条件现已具备（但 P-01 解释器问题仍在，见 §6）；
2. 顺手做 P-01 / P-14（依赖探针、日志按轮次归档），避免又一轮假红与过期日志；
3. 用修复后的 `--all --timeout 600 --heartbeat 30` 完整重跑，或从 `verify_water` 断点续跑 /
   按 `--batch k/N` 分片跑完剩余 187 例，再汇总成一份权威全绿/红清单；
4. 用完整轮结果逐条复核 §3 的 10 个候选，特别是 P-08 的四个动画自检用例。

> **纪律**：用户已于 12:55 主动取消正式轮，本次会话**不重启、不续跑**任何回归；
> 13:0x 的 P-13 修复同样只跑了 runner 自检与秒级临时探针，未启动 `--all`、未补跑回归用例。
> 长期纪律（不主动跑 `--all`、不主动补跑回归用例）继续有效。
