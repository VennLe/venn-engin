# 全量回归执行与问题汇总 · 2026-11-13

> **授权来源**：用户 2026-11-13 明确指令「开启完整的全量回归，并将过程中的问题一一记录汇总，方便后续的完善改进」。
> 该指令解除了此前「不主动跑 `run_regression.py --all`」的一次性约束；**长期纪律不变**（日常仍只跑受影响用例，单跑失败复筛允许）。
>
> ⚠ **执行边界（如实记录）**：正式轮在跑到第 10 例时被用户主动取消；随后用户明确指令
> 「继续跑剩余 187 例」，round3 续跑从断点跑到 **62/196** 后再次被用户中断。
> **这三轮都没有跑完 196 例**，当时完整全量回归的 PASS/FAIL 最终结论不存在；
> 未执行部分一律标注「未执行」，不做任何推断。详见 §8。
>
> ✅ **重要更新（2026-11-16）**：后续 round5 分三段把 **196 例全部跑完并到达 runner 收尾**，
> 最终 **149 PASS / 47 FAIL / 0 SKIP / 0 TIMEOUT**。本文前半部分是各轮历史记录，
> **最终事实以 §10 为准**；下面的「完整结论不存在 / 134 例留白」等表述仅对当时那一轮成立。
>
> **工程**：`E:\code\cpp\venn-engin` · 基线 `77fabff`（P-13 修复）。
> 开跑前工作树仅历史遗留 `_venn_verify/_edit_springarm_box.png`；跑完后新增本报告与运行时产物 `cache/pipeline.cache`（见 P-16）。
> **构建**：`build/bin` 六个可执行产物齐备，P3 增量构建通过，未改动源码后开跑。
>
> 本文把「事实」与「推测」分开写。所有数字来自实跑日志，未经实跑的一律标注「未复筛 / 未执行」。
>
> **后续追加（同日，三次）**：
> ①「修复 P-13」→ runner 落地单例超时 / 心跳 / 断点续跑 / 分片 / `--self-test`（见 P-13 卡片），未重启回归；
> ②「继续跑剩余 187 例」→ round3 从 `verify_water` 断点续跑，实跑 53 例至 62/196 后被中断（见 §8）；
> ③「继续未完成的任务」→ 收口本报告，**未重启、未续跑**任何回归（见 §7 纪律段）。
>
> **再后续（2026-11-14 ~ 11-16）**：先修 P-17、完成 12 例单跑复筛（§9），
> 然后按用户「继续续跑剩余的134例」分三段跑完 196 例（§10）。
> 两次 turn 中断都由 `_progress.json` 断点接住，没有重跑任何已有结论。

---

## 1 · 运行配置与总览

| 项 | 值 |
| --- | --- |
| 用例总数 | **196**（`tools/run_regression.py` 的 `DEFAULT`，实测 `len(DEFAULT)=196`） |
| 执行方式 | 诊断轮/正式轮：`--all --tail 40`，串行、无视缓存；round3：`--all --no-cache --resume-from verify_water --timeout 900 --heartbeat 30 --tail 12` |
| 每例日志 | `E:\code\cpp\_venn_verify\_regression\<用例名>.log`；round3 的 12 个 FAIL 日志已另存 `round3_logs/`（防止续跑覆盖，见 P-14） |
| 全程 stdout | `E:\code\cpp\_venn_verify\_regression\round{1,2,3}_stdout_2026-11-13.log`（已由 `/tmp` 转存为 Windows 持久路径，见 P-11） |
| 用例间等待 | `--settle` 默认 2.0s |
| 结果判定 | 前两轮：`PASS` / `FAIL` / `SKIP` 三档 + 横切资源泄漏扫描。**P-13 修复后新增 `TIMEOUT` 第四档**（独立档，不计 PASS/FAIL 但整轮返回非 0） |

**三轮说明**：诊断轮（裸 `python`）是**混合轮**——依赖 `capture_window` / `PIL` / `numpy` 的用例在 0.3~0.4s 内假红，
而纯文本 / 纯 CPU 用例仍真实执行并 PASS，故其 PASS 可采信、FAIL 不可直接采信。
正式轮改用带依赖的解释器，但**只完成 9/196 例即被用户取消**（第 10 例上无进展近 2 小时，见 P-13）。
round3 是 P-13 修复后的**断点续跑**：合并正式轮前 9 例真实结论，从 `verify_water` 真跑 53 例至 **62/196** 后再次被用户中断。
**没有任何一轮跑完 196 例**，完整结论不存在；134 例明确留白。
（2026-11-16 补：这三轮的留白已由 round5 全部补齐，见 §10 / 下表末行。）

### 结果总览

| 轮次 | 解释器 | 结果 | 结论 |
| --- | --- | --- | --- |
| 诊断轮 | 裸 `python` = WorkBuddy 内置 3.13.12（无 PIL/numpy） | **26/196 通过**，170 FAIL，`REGRESSION_RC=1`，17m19s | 混合轮：26 个 PASS 可采信；170 FAIL 中 160 为环境假红、10 例为候选真问题 |
| 正式轮 | `.../python/envs/default/Scripts/python.exe`（3.13.14 / PIL 12.3.0 / numpy 2.5.4） | **9/196**：8 PASS / 1 FAIL / 0 SKIP，无总结行、无 `REGRESSION_RC` | 用户取消；**未完成**，见 §4 |
| round3 续跑 | 同上（正确解释器）+ P-13 runner | **62/196**：50 PASS / 12 FAIL / 0 SKIP / **0 TIMEOUT**，75 条心跳；第 63 例刚启动即被中断 | 用户中断；**未完成**，见 §8。断点完整，`--resume-from verify_bottom_bar` 可续跑 134 例 |
| **round5 全量（最终）** | 同上 + P-13/P-17 runner，分三段断点续跑 | **196/196**：**149 PASS / 47 FAIL / 0 SKIP / 0 TIMEOUT**，runner 正常收尾 | ✅ **完整结论已存在**，见 §10；两次中断均从断点接住，无重跑 |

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

### P-05 · 部分收口（round3 中断） · 真实失败用例总账

> 诊断轮已找出 10 个候选（见 §3），其中 4 个已定位根因（P-08）、3 个已定位（P-09 / P-10 / 待复核）。
> **round3 已把前 62 例的真实结果逐条列出**（12 个 FAIL 的现象 / 证据 / 归类见 §8.3），
> 其中 11 例是本轮新跑、1 例（`verify_shadow_hardening`）来自正式轮合并结论。
> 但 runner **没有跑到收尾阶段**，§3 的 10 个候选真问题全部位于后 134 例（如
> `verify_p0_authoring` 在 #189、`verify_p3_scale` 在 #192），**一个都没有被复核**。
> 因此总账仍不完整，不做任何推断。

### P-06 · 部分收口（round3 中断） · SKIP 与外部资产前置缺失

> `tools/prereq.py` 会在 `animate_girl.fbx` 引用的外部贴图根不存在时输出 `结果: SKIP:`，
> 这些用例**不进通过数也不进失败数**，分母不变。
> 实测：诊断轮 SKIP=0、正式轮 SKIP=0、**round3 SKIP=0**（62 例里 `verify_character_window` #28 已 PASS 29.6s）。
> 含外部资产前置的 5 例中，只有 `verify_character_window` 被跑到；
> `verify_pose_mode` / `verify_rig_edit` / `verify_weights` / `verify_constraints` 都在后 134 例，**未执行**。
> 恢复条件与完整清单仍需续跑后收口。

### P-07 · 部分收口（round3 中断） · 横切资源泄漏 / 报告契约

> `run_regression.py` 收尾会扫描 `vkDestroyDevice(): ... leaked objects`，并标注
> 「rc=0 但没有 `结果:` 行（报告契约不完整）」的用例。**round3 未到收尾阶段，泄漏总扫描没有执行**；
> stdout 里 `leaked objects` 命中 0 次只说明逐例日志尾部没出现该字串，不能当作「无泄漏」结论。
>
> **本轮新发现的报告契约缺口**：3 个 `rc=4` 用例（`verify_add_menu` / `verify_mesh_params` /
> `verify_primitive_roundtrip`）提前 `return 4`，逐例日志里**完全没有 `结果:` 收尾行**；
> runner 只在 `rc==0` 且无判定行时打印「报告契约不完整」，**对 `rc≠0` 且无收尾行的情况不提示**，
> 于是失败原因只能靠人工翻日志。建议把该提示扩展到所有非 SKIP 的用例。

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
- **状态**：诊断轮复现并定位根因；正式轮与 round3 均未跑到该用例（属后 134 例），**未复核**。
  与 PIL/numpy 无关，续跑时预计仍会失败（但未经实跑，不作断言）。
  → **2026-11-17 更新**：完整轮 §10.3 已由 5 份真实日志坐实；同日按方案 A 的加强版
  **根治**（Editor 侧统一自检注册表 + CTest 契约锁），见 §11 与
  `docs/engine_optimization_plan_2026-11-17.md` §3.1。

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

### P-17 · S1 高 · `plan_resume` 的 `active` 在 main 里被丢弃（runner 续跑缺陷）

- **现象**：`plan_resume()` 会返回 `active`（本轮真正要跑的用例集合），但 main 把它赋给 `_active`
  后**再没使用**（`tools/run_regression.py:4464`）；主循环只靠 `carried` / `timeout_skip_set` 跳过。
- **证据**：`grep -n "active" tools/run_regression.py` 在 main 段只有那一处赋值，4486 行起的循环没有
  `if n not in active: continue`。进度文件有效时两者恰好等价（断点前用例都在 `carried` 里），
  但**没有 progress 文件时** `plan_resume` 返回 `active = names[index(rf):]`，主循环却遍历完整
  `names`，把断点前用例全部重跑一遍。
- **影响面**：用户以为「从断点续跑」，实际全量重跑；对 196 例的数小时任务等于白等。
  本轮是靠**先构造 progress**（把正式轮前 9 例真实结论转录进去）规避的。
- **建议修复**：主循环加 `if n not in active_set: continue`；`--self-test` 增加一条
  「无 progress 的 `--resume-from` 只跑断点之后」的真进程断言。
- **状态**：**✅ 已修复（2026-11-14）**，见下方「修复落地」。
- **修复落地**（`tools/run_regression.py`）：
  1. `main` 里 `_active` → `active`，派生 `active_set`，主循环 `if n not in active_set: continue`
     （紧跟 `carried` / `timeout_skip_set` 两个分支之后，保证沿用旧结论与 SKIP 档先出结论）。
  2. **分母守恒闸门**：有 progress 时断言「沿用旧结论 ∪ 显式跳过 ∪ 本轮实跑 == 整份清单」，
     缺一例就 `ap.error` 当场停 —— 避免 active 再被谁改坏后跑出一轮分母对不上的结论。
     没有 progress 时**不套用**该断言：`plan_resume` 的语义就是「只跑断点之后」，
     断点前用例本来没有结论，不进本轮分母（否则会把正常退化判成漏跑）。
  3. 续跑开跑前打印「本轮实跑 N 例 / 合并旧结论 M 例 / 清单共 L 例 + 首例/末例序号」，
     「以为在续跑、其实在重跑」这类误判从日志第一屏就能排除。
  4. 新增 `--plan` 干跑：只摊开规划、一例不跑、不写 progress。
  5. `PROGRESS_PATH` 支持 `MYVK_PROGRESS_PATH` 覆盖，自检才能用真子进程造「没有 progress」的场景；
     `run_case` 增 `env` 透传（仅自检用）。
  6. `--self-test` 新增 6 条：3 条纯函数（无 progress 时断点前不进 active、缺记录时三分法守恒）
     + 3 条**真子进程**（`--plan` rc=0、实跑 187 例而非 196 例、首例正是 `verify_water`），
     另有「`--plan` 不写 progress」。
- **验证**：`--self-test` **35/35 PASS**（原 28 条 + 新增 7 条）；
  `check_regression_map.py` `[H]` 组 PASS；
  真 progress 干跑：`--resume-from verify_bottom_bar --plan` → 实跑 134 / 合并 62 / 清单 196，
  首例 `verify_bottom_bar`(#63)、末例 `verify_engine_p3`(#196)。

### P-18 · S1 高 · 像素/统计阈值临界成片假红（至少 6 例）

- **证据**（全部来自 round3 真实日志）：

  | 用例 | 实测 | 判据阈值 |
  | --- | --- | --- |
  | `verify_shadow_hardening` | 变化像素 `55`，最大差 `39` | `> 60 且 > 8` |
  | `verify_render_queue` | 绿色占比 `0.534` | `> 0.55` |
  | `verify_taa` | `407 / 323988 = 0.126%` | `< 视口 0.1%` |
  | `verify_camfx` | 运动模糊差异 `n=2325 max=80` | `diff(..., 3000)` |
  | `verify_add_menu` | `diff=0.17` | 断言 3 的画面差异下限 |
  | `verify_toon_shading` | `std_toon/std_def = 0.94` | `> 1.15` |

- **共同特征**：都是「差一点点」或方向与历史基线不符，而**同一用例的结构性判据几乎全 PASS**
  （如阴影混合带的峰值下降 30.3→14.0、Toon 两档量化的 8 条色带判据）。
- **根因初判**：绝对像素数 / 标准差阈值依赖固定分辨率、曝光与随机种子；渲染细节微调后
  阈值失去意义。**未做单跑复筛，不能断言全部是抖动**。
- **建议修复**：主判据换成结构性证据 + 归一化比例，阈值留抖动带；固定视口尺寸与随机种子；
  把「> N 像素」改为「相对基线比例 + 上下界」。

### P-19 · S1 高 · UI 自动化鼠标交互 / 锚点成片失效（至少 6 例）

- **证据**：`verify_add_menu`（`断言 3: FAIL`）、`verify_mesh_params`（`Size 控件矩形 现有: []`）、
  `verify_primitive_roundtrip`（`Size 控件矩形 缺失`、无 `MESH-PARAMS` 日志）、
  `verify_joints`（7 条 `INS-JOINT-*` 锚点没出现、`i_add=-1`）、
  `verify_particles`（5 项：`Expand all`/`Collapse all` 点了 4 次 modules 仍为 4、`PANEL-XCLOSE=0`、
  右键菜单第 `-1` 行）、`verify_content_browser`（拖拽视口 / Hierarchy 两个子用例全 FAIL，
  `HIER-COLHDR` 同值重复 20 次）。
- **关键背景**：诊断轮这批用例全部因 PIL 缺失假红，正式轮只跑到前 9 例，
  所以 **round3 是它们在「正确解释器」下的第一次真实执行**——「成片失败」是首次暴露，
  不是本轮引入的回归。
- **已排除的假设**：FAIL 序号为 7/20/24/29-31/35/40/43/46/56/62，**分散而非连续聚集**；
  期间 #28 `verify_character_window`、#32 `verify_collider_gizmo`、#61 `verify_inspector` 等 UI 用例 PASS，
  不像「窗口焦点从某刻起被全局抢走」。`config/editor_layout.json` 停在 2026-11-05，
  日志明确 `LAYOUT-SAVE SKIPPED` / `window geometry NOT saved (automation run)`，排除布局漂移。
- **建议修复**：先对这 6 例**单跑复筛**区分真 bug 与串行污染；检查鼠标坐标是否依赖固定 DPI / 分辨率；
  给 UI 用例加统一的窗口状态前置断言，并把 rc=4 的「锚点拿不到」输出成结构化诊断行。
- **状态**：**未复筛**，根因待定，不臆断为引擎缺陷。

### P-20 · S2 中 · `verify_menu_wiring` 场景实体数异常（疑似工作区污染）

- **现象**：`B2 场景里只有 1 个可选实体` 实测 `n=156`；复制后全选 `n=312`（期望 2）；
  `F1 Project Settings 打开的是画质面板` 得 `None`。
- **证据**：156 → 312 正好翻倍，说明「复制」逻辑本身生效，问题是**基线场景已经不是单 Cube 场景**。
  `tools/verify_*.py` 里至少 21 个脚本引用 `assets/scenes`，前序 #29/#30 等用例可能往里写过场景。
- **影响面**：所有依赖「干净初始场景」的 GUI 用例都会连锁失真。
- **建议修复**：每个 GUI 用例启动前显式指定/清空场景（不要用「最近打开」），
  runner 在用例间做工作区卫生检查；先单跑复筛确认。
- **状态**：**未复筛**，仅记录现象与可疑来源。

### P-21 · S2 中 · `verify_toon_shading` 判据基线过时

- **证据**：脚本 `tools/verify_toon_shading.py:240` 的注释写「实测 94.6 vs 77.4（1.22 倍），方向稳定」，
  本轮实测 `std_def=30.8 / std_toon=28.8`（**0.94 倍，方向反转**）。
- **但功能没坏**：同组及其余判据共 8 条全 PASS（两档量化分支生效、黑 SDF 让 std 从 28.8 塌到 0.9、
  rampwhite/rampblack 色带 B/R 0.965 vs 0.000、G 通道压到 0）。
- **根因初判**：「亮度标准差」是两档量化的**间接代理指标**，对采样区、曝光、分辨率敏感；
  历史基线数值来自另一套画面条件，已不适用。
- **建议修复**：改用直接指标（直方图双峰性 / 中间调像素占比 / 两档峰值间距），
  或固定采样区与曝光后重新标定阈值。

### P-22 · S2 中 · GUI 用例偶发无限挂起（flaky，非稳定死锁）

- **证据**：正式轮 #10 `verify_water` 近 2 小时无任何输出 → 用户取消；
  round3 同一用例在**相同构建、相同解释器**下 `PASS rc=0 42.08s`。
- **结论**：那次挂起是偶发，不是可稳定复现的死锁。**P-13 的 900s 上限本轮一次都没触发**
  （0 TIMEOUT），但 75 条心跳与逐例原子 progress 正是让「偶发挂起」不再能毁掉整轮的保障。
- **建议修复**：保留超时，不要因为一次没触发就放宽；对挂起用例单独查窗口焦点 / 驱动 / 等待条件。
- **状态**：事实已记录，根因未查。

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
| 候选真问题 | **10** | 非 import 错误，需续跑复核（round3 仍未跑到），见下表 |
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
也不能当作 PASS。诊断轮里那 10 个候选真问题的复核因此**仍未完成**
（round3 只跑到 62/196，这 10 个用例仍全部落在未执行的 134 例里）。

**本轮能得出的结论**（仅限这 9 例）：环境修复有效；前 9 例渲染链路 8 绿 1 个阈值临界红；
runner 缺少单用例超时与进度心跳，是导致本次长时间挂起并被取消的直接原因（P-13）。

---

## 5 · 改进路线图（按优先级）

| 优先级 | 事项 | 对应问题 | 性质 |
| --- | --- | --- | --- |
| ~~P0~~ | ~~单用例超时 + 进度心跳 + 断点续跑 / 分片~~ → **✅ 已修复并经 round3 实战验证** | **P-13** | `--self-test` 28/28；本轮 75 条心跳 / 0 TIMEOUT / 中断后 progress 完整 |
| ~~P0~~ | ~~修 P-17：主循环丢弃 `plan_resume.active`~~ → **✅ 已修复（2026-11-14）** | **P-17** | `--self-test` 35/35；新增 `--plan` 干跑 + 3 条真子进程断言 |
| **P0** | **对 12 个 FAIL 单跑复筛，区分真 bug / 判据抖动 / 串行污染** | **P-18~P-21** | **✅ 已完成（2026-11-14）**，逐例结论见 §9 |
| ~~P0~~ | ~~启动前依赖探针~~ → **✅ 已修（2026-11-17）**：开跑前检查 PIL/numpy，缺依赖直接拦下 | P-01 | 见 §11 |
| ~~P0~~ | ~~逐例日志按 `runId` 归档~~ → **✅ 已修（2026-11-17）**：每例双写 latest + `runs/<执行段>/` 永不覆盖 | P-14 | 见 §11 |
| ~~P0~~ | ~~恢复 `--selftest` 兼容别名~~ → **✅ 已根治（2026-11-17）**：Editor 侧 15 套件统一注册表 + CTest 契约锁 | P-08 | 见 §11；不是简单加别名，是把自检入口做成一等公民 |
| P1 | 像素/统计判据结构化，消除临界抖动（至少 5 例） | P-15 / P-18 / P-21 | 减少假红；换结构性指标、留容差带 |
| P1 | UI 用例窗口状态前置断言 + 结构化诊断（至少 6 例） | P-19 / P-07 | `rc=4` 且无 `结果:` 行的用例要能自解释 |
| P1 | GUI 用例场景隔离（禁止「最近场景」） | P-20 | 消除 156 实体基线污染 |
| P1 | 环境事实收敛为可校验的单一来源 | P-02 | 文档 + 小工具 |
| P1 | `make.cmd` 平台适配 / 工具缺失时输出 SKIP | P-09 | Shipping 链路从未被测 |
| ~~P1~~ | ~~续跑剩余 134 例并复核 10 个候选真问题~~ → **✅ 已完成（2026-11-16）**：196 例全部跑完，149 PASS / 47 FAIL，见 §10 | P-05 / P-08 | 10 个候选已有真日志；P-08 由 5 例坐实，升为最高优先级 |
| P2 | 外部贴图前置治理 / SKIP 清单 | P-06 | 前三轮 SKIP 均为 0，4 个前置用例仍未执行 |
| P2 | 未登记文件清单导出 + TRIGGERS 补齐 | P-04 | 让增量回归重新有效 |
| P2 | `gait_rig_mixamo` 白名单与实现同步 | §3 | 判据与实现脱节 |
| P2 | 历史 `render.json` 残留与 G0/H1 判据矛盾 | P-10 | 工作区卫生 + 断言设计 |
| P2 | 挂起用例单独查根因（flaky，不要放宽超时） | P-22 | 窗口焦点 / 驱动 / 等待条件 |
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

# round3 实际命令（13:27 启动，跑到 62/196 被中断）
"$PYX" -u tools/run_regression.py --all --no-cache \
    --resume-from verify_water --timeout 900 --heartbeat 30 --tail 12

# ✅ 当前断点：从 verify_bottom_bar 续跑剩余 134 例（active=134 / carried=62 / 指纹一致）
"$PYX" -u tools/run_regression.py --all --no-cache \
    --resume-from verify_bottom_bar --timeout 900 --heartbeat 30 --tail 12

# 或分片跑，四片合起来等价于完整轮（与 --resume-from 互斥）
"$PYX" -u tools/run_regression.py --all --batch 1/4

# 只验 runner 自身，秒级、不跑任何 GUI 用例
"$PYX" -u tools/run_regression.py --self-test
```

> ⚠ 修复只解决了「挂起不可观测 / 中断不可续跑」，**没有**解决 P-01 的解释器选择问题：
> 裸 `python` 仍然会让截图类用例假红。两者要一起用才有意义。
>
> ⚠ 续跑前**不要改 `WATCH_ROOTS` 内的源码**（`engine/` `editor/` `runtime/` `launcher/`
> `templates/` `assetio/` `assetc/` `assets/*` `CMakeLists.txt` / `Makefile` / `make.cmd`），
> 否则 `src_digest` 变化会让 `plan_resume` 拒绝合并旧结论、整轮重跑。
> `docs/` 与 `tools/` 不在快照内，改它们是安全的。

---

## 7 · 未完成项与续跑方式

> **2026-11-16 结案说明**：本节记录的是「当时」的未完成状态，保留原样作为历史。
> 后续 round5 已把 196 例全部跑完并到达 runner 收尾（149 PASS / 47 FAIL），
> **不再存在「134 例未执行」**；最终结论见 §10，路线图状态见 §10.7。

**本次没有跑完完整全量回归**，这一点必须说清楚：

| 项 | 状态 |
| --- | --- |
| 诊断轮 196 例 | ✅ 完整跑完（但 160 例为环境假红，见 §3） |
| 正式轮 | ❌ 只完成 **9 例**（8 PASS / 1 FAIL），用户 12:55 取消 |
| **round3 断点续跑** | ⚠ 完成 **62/196**（50 PASS / 12 FAIL / 0 SKIP / 0 TIMEOUT），用户 14:21 中断；第 63 例起 **134 例未执行**，详见 §8 |
| 10 个候选真问题的复核 | ❌ **仍未执行**——全部位于后 134 例（#189~#196 等） |
| SKIP / 资源泄漏 / 报告契约收口（P-06 / P-07） | ⚠ 部分：SKIP 实测 0，但 runner 没到收尾阶段，泄漏总扫描未执行 |
| 全量回归的最终 PASS/FAIL 结论 | ❌ **不存在**，不以任何形式推断 |
| 问题汇总与改进建议（本文） | ✅ 已交付（16 + 6 = 22 条问题卡片） |
| **P-13 修复** | ✅ 已交付并**经本轮实战验证**（75 条心跳、0 TIMEOUT、中断后 progress 完整可续跑） |
| 工作树 | ⚠ 未跟踪 `cache/pipeline.cache`（P-16）与历史遗留 PNG 均未动；本报告与项目记忆为新增/更新文档 |

**建议的续跑顺序**（需要用户再次明确指令才会执行）：

1. 断点已就绪：`--resume-from verify_bottom_bar` → `active=134 / carried=62 / warns=[]`，
   `_progress.json` 的 `src_digest` 与当前源码一致，**直接续跑即可，不必重跑前 62 例**；
2. 建议顺手修 P-17（主循环丢弃 `active`）→ **2026-11-14 已修**，并做 P-01 依赖探针 / P-14 日志按轮次归档；
3. 跑完 134 例，用完整轮结果逐条复核 §3 的 10 个候选，特别是 P-08 的四个动画自检用例；
4. 对本轮 12 个 FAIL **单跑复筛**，把「真 bug / 判据临界 / 串行污染」分开（本轮未复筛，故不臆断）。

> **纪律（累计三次中断）**：12:55 用户取消正式轮；14:21 用户中断 round3 续跑；
> 16:0x「继续未完成的任务」只把汇总收口，**未重启、未续跑、未单跑复筛任何回归用例**。
> 长期纪律（不主动跑 `--all`、不主动补跑回归用例）继续有效；续跑需要用户再次明确指令。

---

## 8 · round3 断点续跑实测（62/196，用户中断）

### 8.1 授权与运行配置

- **授权**：用户 2026-11-13 13:23 明确指令「继续跑剩余 187 例」。
- **命令**：

  ```bash
  PYX="/c/Users/v_lweiili/.workbuddy/binaries/python/envs/default/Scripts/python.exe"
  "$PYX" -u tools/run_regression.py --all --no-cache \
      --resume-from verify_water --timeout 900 --heartbeat 30 --tail 12
  ```

- **解释器**：3.13.14 / PIL 12.3.0 / numpy 2.5.4（P-01 的正确姿势），子用例由 `PY = sys.executable` 继承。
- **断点构造**：正式轮当时还没有 progress 机制，因此从
  `round2_stdout_2026-11-13.log` 把**前 9 例真实结果**（8 PASS / 1 FAIL）转录进 `_progress.json`：
  `run_id=20261113-round2`、`names=完整 DEFAULT(196)`、`src_digest=794352cce3257648`
  （用 `progress_digest(source_snapshot())` 现场计算）。
  `plan_resume` 启动前校验：`carried=9 / active=187 / warnings=[]`。
  **必须构造 progress 的原因见 P-17**：没有它，`--resume-from` 会因 `active` 被丢弃而重跑前 9 例。
- **启动**：13:27，打印 9 行「断点续跑：沿用上一轮结论」后从 `▶ [10/196] verify_water` 开跑。
- **日志**：stdout → `E:\code\cpp\_venn_verify\_regression\round3_stdout_2026-11-13.log`（334 行）；
  逐例日志 → 同目录 `<用例名>.log`；12 个 FAIL 日志另存 `round3_logs/`（见 8.7）。

### 8.2 实测数字（全部来自日志，非推断）

| 项 | 值 |
| --- | --- |
| 有结论的用例 | **62 / 196** = 9 例合并 + **53 例真跑** |
| 结果分布 | **50 PASS / 12 FAIL / 0 SKIP / 0 TIMEOUT / 0 脚本不存在** |
| 心跳 | **75 条** `已运行 Xs / 上限 900s`；`▶ [i/N]` 起始行 53 条 |
| 最长用例 | `verify_camfx` 171.1s、`verify_particles` 161.8s、`verify_fx` 131.0s —— 均远低于 900s |
| 超时 | **0 次触发**；`verify_water` **PASS 42.08s**（见 P-22） |
| 中断位置 | `▶ [63/196] verify_bottom_bar` 已打印，但**没有结果行** |
| 收尾 | **无** `N/M 通过` / 跳过 / 失败汇总，**无** `REGRESSION_RC`（runner 未到收尾阶段） |
| 断点 | `_progress.json` 62 条，`src_digest` 与当前源码**一致**，无 `.tmp` 残留 |
| 残留进程 | 无 `Editor.exe` / `Game.exe` / `AssetC.exe` / 回归 Python 残留 |
| 续跑规划 | `plan_resume(..., "verify_bottom_bar")` → `active=134 / carried=62 / warns=[]` |

**未执行的关键用例**（全部在后 134 例，序号来自 `DEFAULT`）：
#73 `verify_anim_runtime`、#134 `verify_shipping`、#145 `verify_settings_layers`、
#148 `verify_ui_editor`、#168 `verify_autorig`、#189~#192 动画 P0~P3 四例、
#193~#196 `verify_engine_p0~p3`。**§3 的 10 个候选真问题一个都没有被复核**。

### 8.3 62 例逐例结论

- **50 例 PASS**（合并 8 + 真跑 42）：
  `frustum_cull, bvh, lod, ibl, csm, local_shadow, volumetric_fog, light_modifiers`（合并 8）；
  `water, water_motion, template_scene, gamestart_edit, shader_variants, shader_hotreload, fxaa,
  instancing, alpha_mask, sss, outline, hair_aniso, eye_shading, material_page, inspector_tabs,
  nav_gizmo, character_window, collider_gizmo, player, collision_play, third_person_camera,
  drop_to_floor, material_roundtrip, material_chips, screenspace, textures, gpu_timing, viewmodes,
  auto_exposure, color_lut, drs, hiz, mdi, bindless, pom, decals, reflection_probe, fx, gameplay,
  cards, nav, inspector`（真跑 42）。
- **0 例 SKIP**：含外部资产前置的 5 例中只有 #28 `verify_character_window` 被跑到并 PASS 29.6s，
  其余 4 例未执行（P-06）。
- **12 例 FAIL** 逐条如下（日志均在 `E:\code\cpp\_venn_verify\_regression\round3_logs\`）：

| # | 用例 | rc | 耗时 | 首条 / 关键失败证据 | 主归类 |
| --- | --- | --- | --- | --- | --- |
| 7 | `verify_shadow_hardening` | 1（合并） | 175.9s（正式轮） | 变化像素 `55` vs `>60`；峰值下降 30.3→14.0 等 5 条 PASS | 阈值临界（P-15） |
| 20 | `verify_toon_shading` | 1 | 81.4s | `std_toon=28.8 / std_def=30.8`（要求 >1.15×），其余 8 条 PASS | 判据基线过时（P-21） |
| 24 | `verify_render_queue` | 1 | 34.6s | 绿色占比 `0.534` vs `>0.55`，三条同源断言 | 阈值临界（P-18） |
| 29 | `verify_add_menu` | 4 | 16.6s | `断言 3 (Mesh>Cube 落进场景): FAIL`，`diff=0.17`；无 `结果:` 行 | UI 锚点（P-19 / P-07） |
| 30 | `verify_mesh_params` | 4 | 56.9s | `Size 控件矩形 现有: []`、`Segments 控件矩形 缺失` | UI 锚点（P-19） |
| 31 | `verify_menu_wiring` | 1 | 38.6s | `SELECT all n=156`（期望 1）、复制后 `n=312`（期望 2）、F1 面板 `None` | 场景污染（P-20） |
| 35 | `verify_joints` | 4 | 84.9s | `A10 Arm last=(-0.422,0,3.090)` + 7 条 `INS-JOINT-*` 锚点缺失 | UI 锚点（P-19） |
| 40 | `verify_primitive_roundtrip` | 4 | 38.4s | `Size 控件矩形 缺失`、`没有 MESH-PARAMS 日志` | UI 锚点（P-19） |
| 43 | `verify_camfx` | 1 | 171.1s | `B4 运动模糊 n=2325 max=80` vs `diff(...,3000)` | 阈值临界（P-18） |
| 46 | `verify_taa` | 1 | 56.4s | `C1 差异 407 / 323988 = 0.126%` vs `< 0.1%` | 阈值临界（P-18） |
| 56 | `verify_particles` | 1 | 161.8s | 5 项：`Expand all`/`Collapse all` 点了 4 次 modules 仍 =4、`PANEL-XCLOSE=0`、`I1 open=0`、`I2 第 -1 行` | UI 锚点（P-19） |
| 62 | `verify_content_browser` | 1 | 53.1s | `verify_asset_drag (视口)` 与 `(Hierarchy)` 子用例全 FAIL；`HIER-COLHDR` 同值重复 20 次 | UI 锚点（P-19） |

### 8.4 归类汇总（互斥主类，合计 12）

| 类别 | 例数 | 用例 | 对应卡片 |
| --- | --- | --- | --- |
| 像素/统计阈值临界、判据基线过时 | 5 | shadow_hardening、toon_shading、render_queue、camfx、taa | P-15 / P-18 / P-21 |
| UI 自动化锚点 / 鼠标交互失效 | 6 | add_menu、mesh_params、primitive_roundtrip、joints、particles、content_browser | P-19 / P-07 |
| 场景状态污染 | 1 | menu_wiring | P-20 |

**必须说清的两点**：① FAIL 序号 7/20/24/29-31/35/40/43/46/56/62 **分散**、期间多个 UI 用例 PASS，
不是「从某刻起全局失效」；② 这 12 例**全部没有单跑复筛**，所以「真 bug / 判据抖动 / 串行污染」
目前只是归类初判，**不是结论**。
（追加 2026-11-14：已逐例单跑复筛，**12/12 复现 FAIL、0 例串行污染**，初判得到修正，见 §9。）

### 8.5 P-13 修复的实战验证（本轮最大收获）

| 能力 | 本轮表现 |
| --- | --- |
| `--timeout 900` | 0 次触发；但 53 例全部带上独立上限，任何一例挂起都不会再毁掉整轮 |
| `--heartbeat 30` | 75 条心跳正常输出，长用例（171.1s / 161.8s）过程可见 |
| `▶ [i/N]` 起始行 | 53 条，中断位置一眼定位到 `verify_bottom_bar` |
| `_progress.json` 原子落盘 | **62 条完整保留**，进程被杀也没有丢已完成结论；指纹仍匹配 |
| 断点续跑 | 中断后 `plan_resume` 直接给出 `active=134 / carried=62 / warns=[]`，无需重跑 |
| 进程树 | 中断后无残留 `Editor.exe` / 回归 Python 孤儿进程 |

对照正式轮「第 10 例挂起近 2 小时、几小时投入全废」，P-13 的目标已经达成。

### 8.6 证据保全

`E:\code\cpp\_venn_verify\_regression\round3_logs\` 共 14 个文件：
`round3_stdout_2026-11-13.log`、12 个 FAIL 的逐例日志、`_progress_at_break.json`（断点快照）。
**归档原因**：续跑会覆盖 `<用例名>.log`，先备份才能保证本轮证据不被后一轮冲掉（P-14 的实际缓解措施，
脚本本身的按轮归档仍未实现）。另有 `round3_observations.md` 记录增量观察。

### 8.7 续跑方式（**需要用户再次明确指令**）

```bash
PYX="/c/Users/v_lweiili/.workbuddy/binaries/python/envs/default/Scripts/python.exe"
"$PYX" -u tools/run_regression.py --all --no-cache \
    --resume-from verify_bottom_bar --timeout 900 --heartbeat 30 --tail 12
```

> 前置条件已全部满足：正确解释器、完整 progress、指纹一致、无残留进程。
> **不要改动 `WATCH_ROOTS` 内的源码**（`engine/` `editor/` `assets/*` `CMakeLists.txt` 等），
> 否则指纹变化会让 `plan_resume` 拒绝合并、整轮重跑；`docs/` 与 `tools/` 不在快照内，改它们安全。

### 8.8 本轮明确未完成

- 剩余 **134 例**未执行，完整 196 例 PASS/FAIL 结论不存在；
- 12 个 FAIL **未单跑复筛**，无法区分真 bug 与串行状态污染；
- runner **未到收尾**：泄漏总扫描、`N/M 通过` 汇总、`REGRESSION_RC` 都没有；
- P-17 未修、P-01 / P-14 未修、§3 的 10 个候选真问题未复核；
  （追加：**P-17 已于 2026-11-14 修复**；12 个 FAIL 已于同日单跑复筛，见 §9；P-01 / P-14 仍未修）
  （追加 2026-11-16：剩余 134 例已由 round5 跑完，完整结论见 §10；P-01 / P-14 仍未修）
- 本轮没有修改任何引擎源码、没有重跑任何已有结论的用例。

---

## 9 · 12 个 FAIL 的单跑复筛（2026-11-14）

> **授权**：用户 2026-11-14「按 §5 路线图先修 P-17、做 12 个 FAIL 的单跑复筛」。
> **目的**：把「真 bug / 判据抖动 / 串行状态污染」分开 —— §8.4 的归类只是初判，不是结论。

### 9.1 方法

- 每个用例**一个独立回归进程 × 一个独立编辑器进程**，跑完即退出，`sleep 3` 后再起下一个
  （`round4_rerun.sh`）→ 不存在「上一例留下的场景 / 焦点 / 面板状态」。
- 命令：`"$PYX" -u tools/run_regression.py <用例名> --no-cache --tail 60`
  解释器同 §8（3.13.14 / PIL 12.3.0 / numpy 2.5.4）；显式点名 → 不写 `_progress.json`、
  不读缓存，不影响 round3 的断点。
- 全程 **16m38s**（08:20:50 → 08:37:28），0 次超时、0 次残留进程。
- 日志：`E:/code/cpp/_venn_verify/_regression/round4_logs/`
  （`round4_stdout.log` 汇总 + 12 份 `<用例名>_stdout.log` + 12 份 `<用例名>.log`）。

### 9.2 总览

**12/12 全部单跑复现 FAIL，0 例是串行状态污染。**

这条否证比任何单例结论都重要：round3 的 12 个 FAIL 不是「跑久了环境脏了」，
而是**可稳定复现**的问题。序号分散（7/20/24/29-31/35/40/43/46/56/62）也由此得到解释。

| # | 用例 | round3 | round4 单跑 | 复现 | 主判定 |
| --- | --- | --- | --- | --- | --- |
| 7 | `verify_shadow_hardening` | rc=1 175.9s | rc=1 **166.7s** | ✅ | 判据过严（P-15） |
| 20 | `verify_toon_shading` | rc=1 81.4s | rc=1 **85.6s** | ✅ | 判据基线过时（P-21） |
| 24 | `verify_render_queue` | rc=1 34.6s | rc=1 **34.6s** | ✅ | 判据阈值（P-18） |
| 29 | `verify_add_menu` | rc=4 16.6s | rc=4 **16.3s** | ✅ | 判据阈值（P-18） |
| 30 | `verify_mesh_params` | rc=4 56.9s | rc=4 **56.3s** | ✅ | 自动化命中（P-19，**根因已定位**） |
| 31 | `verify_menu_wiring` | rc=1 38.6s | rc=1 **41.6s** | ✅ | 场景未隔离（P-20，**根因已定位**） |
| 35 | `verify_joints` | rc=4 84.9s | rc=4 **79.6s** | ✅ | 自动化可达性（P-19） |
| 40 | `verify_primitive_roundtrip` | rc=4 38.4s | rc=4 **38.3s** | ✅ | 自动化命中（同 mesh_params 根因） |
| 43 | `verify_camfx` | rc=1 171.1s | rc=1 **163.5s** | ✅ | 判据阈值（P-18） |
| 46 | `verify_taa` | rc=1 56.4s | rc=1 **59.6s** | ✅ | 判据临界（P-18） |
| 56 | `verify_particles` | rc=1 161.8s | rc=1 **154.2s** | ✅ | 自动化命中（P-19） |
| 62 | `verify_content_browser` | rc=1 53.1s | rc=1 **55.3s** | ✅ | 自动化命中（P-19） |

耗时与 round3 同量级（±7s），无「越跑越慢」迹象。

### 9.3 逐例结论与证据

**判据类（6 例）—— 功能有证据是好的，红在阈值/基线**

| 用例 | 实测（round3 → round4） | 判据 | 关键反证 |
| --- | --- | --- | --- |
| shadow_hardening | 像素 `55/55`，最大差 `39/39` | `>60` 且 `>8` | 同一份日志里峰值下降 30.3→14.0、`水平带 20 行`、第 4 组接触硬化 3212 像素 **全部 PASS**；两次实测**逐位相同** ⇒ 稳定值不是抖动，是阈值卡在 55 |
| toon_shading | `std toon=28.8 / default=30.8`（两次完全相同） | toon 高 15%以上 | 同组 `Toon 与 Default 差异像素 56865/56865 = 100.0%` ⇒ 分支确实生效；红的是「更两极」这条期望，基线是旧画面 |
| render_queue | 绿色占比 `0.534/0.534` | `>0.55` | 第 1 组 `0.000`、反向 sortOrder 又回 `0.000` ⇒ 排序**二元翻转正确**；0.534 只是远球投影占近球轮廓的比例 |
| camfx | B4 `n=2325 max=80 mean=1.24` | `n≥3000` | 同一脚本 B3 自己接受 `n(1.0)=1962` 为「差异规模单调」，B5a 4545 PASS ⇒ 3000 这个门槛与 B3 的 1962 **不自洽** |
| taa | `407 → 413 px`（0.126% → 0.127%） | `<0.1%` | 两次都在 0.127% 附近，是在亚像素抖动带里，判据卡在噪声上沿 |
| add_menu | 视口平均差 `0.17/0.17`，`added 'Cube'` 日志为真 | `>0.5` | **截图 `addmenu_01_after_cube.png` 里立方体就在视口正中**（1m 立方体在视口里只占约 20×20 px，均值被大面积背景摊薄）；两次 0.17 逐位相同 |

**UI 自动化类（5 例）—— 根因两个，都不是「功能没了」**

| 用例 | 现象 | 已定位根因 |
| --- | --- | --- |
| mesh_params | `没有 MESH-PARAMS 日志` / `Size 控件矩形 现有: []` | **R1：锚点整个落在 Inspector 面板可视区之外**（下方给出坐标） |
| primitive_roundtrip | `Size 控件矩形 缺失` / `没有 MESH-PARAMS 日志` | **R1 同根** |
| joints | 16 条红：`INS-JOINT-*` 全丢 + E4 朝向 | D 段（Inspector 关节 UI）全红，但 A/C/E 段（存盘往返、四种关节运动学、Fixed 对照）**全绿** ⇒ 物理与序列化没问题，红在「切到 Physics 页签后关节段没出现」 |
| particles | E1b/E2b（Expand/Collapse all）、H6（× 关闭）、I1/I2（级联） | `modules=4 点了 4 次`、`PANEL-XCLOSE=0`：点击没生效；而 D/H 段其余 **20+ 条全绿**（12 个模块字段、逐发射器参数、预设贴图、渐变条、爆发表、底栏按钮把面板叫回来） |
| content_browser | Hierarchy 拖拽子用例 FAIL | 同一脚本 `视口 PASS / Hierarchy FAIL`，`HIER-COLHDR` 连续 20 行同值（tap 未去重，非新证据） |

**场景污染类（1 例）**

| 用例 | 现象 | 已定位根因 |
| --- | --- | --- |
| menu_wiring | `SELECT all n=156`（期望 1）、`HIER-DUP n=156`、复制后 `n=312` | **R2：编辑器启动恢复了上一次打开的场景** —— 截图标题栏是 `assets/scenes/anime_town.json`，Hierarchy 显示 `158 entities`（156 原始 + 测试加的两件）。B2/D1 是同一根因；F1（Project Settings 画质面板 None）是另一条，未定位 |

### 9.4 R1（已用坐标证实）：Inspector 内容高于面板，锚点落在面板外

诊断脚本 `round4_logs/diag_mesh_params.py`（只读，不改工程）启动编辑器 → Shift+A 加 Cube → 直接 dump 锚点：

```
INS-PANEL     =(1253,370)-(1577,785)   ← 面板可视区：底边 y=785，客户区高 844
INS-MESH-HEADER=(1326,822)-(1554,856)  ← Mesh 段标题栏：y0=822 > 785，y1=856 > 844
VP-RECT       =(310,139)-(1243,778)
```

`INS-MESH-HEADER` 的中心是 `(1440,839)` —— **已经在面板下沿之外、甚至超出客户区**。
脚本 `verify_mesh_params.py` 用 `wait_rect()` 拿到这个矩形就直接点击，
点击落在面板外的空白/标题栏上，Mesh 段永远展不开，于是 `MESH-PARAMS` 一行都不打。

- **不是功能缺失**：`INS-MESH-HEADER` 能出现 ⇒ 实体确有 `MeshComponent`、`drawMeshSection` 进入了；
  灯的 `LIGHT-PARAMS` 全 PASS ⇒ 面板本身工作正常。
- **为什么稳定复现**：面板高度由 `--size 1600x900`（客户区 1578×844）固定，锚点 y 也就固定。
- **修法（脚本侧，优先）**：`wait_rect` 之后先断言 `rect` 落在 `INS-PANEL` 内；
  不在就滚轮/拖动滚动条把目标滚进可视区再点；顺带把「锚点在面板外」做成一条独立诊断，
  别再伪装成「没有 MESH-PARAMS 日志」。
- **修法（产品侧，可选）**：Mesh/Joint 这类"排在很后面"的段落，考虑折叠默认值或把
  Transform/Visibility 之外的内容做成可折叠收纳，减少首次进入就必须滚动的距离。

### 9.5 与 §5 路线图的对应

| §5 事项 | 复筛后状态 |
| --- | --- |
| P-17 修 active | ✅ 已修（35/35 自检，含 3 条真子进程断言） |
| 12 例单跑复筛 | ✅ 12/12 复现 FAIL，无串行污染（§9.2） |
| P-15 / P-18 / P-21「判据结构化」 | 6 例确认是阈值/基线问题，**改判据即可由红转绿**；优先级可提前 |
| P-19「UI 用例前置断言 + 结构化诊断」 | 5 例确认是命中/可达性；R1 已给出可直接落地的判定条件（锚点必须在面板矩形内） |
| P-20「GUI 用例场景隔离」 | menu_wiring 的 156 实体已由截图证实是「恢复上次场景」，**必须禁止恢复**才能有确定基线 |

### 9.6 明确没做的

- 没有改任何判据、没有改任何引擎源码、没有改 `verify_*.py` —— 本轮只做「复筛 + 定性」；
  改判据会改变 196 例的语义，需要单独授权。
- `verify_joints` 的 D 段、`verify_particles` 的 Expand/Collapse/× 三处点击、`verify_content_browser`
  的 Hierarchy 拖拽，**只到「点击未生效」这一层**，没有继续挖到具体是锚点坐标、焦点还是控件命中盒。
- `menu_wiring` 的 F1（Project Settings 画质面板 `None`）没有解释。

---

## 10 · 完整 196 例全量回归：最终结论（2026-11-14 启动 → 11-16 收口）

> **授权**：用户 2026-11-14「继续续跑剩余的134例」；中途两次 turn 中断后
> 分别以「继续未完成的任务」明确续跑。
> **这一节推翻了本文开头的「完整结论不存在」** —— 现在 196 例**全部有结论**，
> 前面的 §1/§7/§8 保留为各轮的历史记录，最终事实以本节为准。

### 10.1 运行事实

| 项 | 值 |
| --- | --- |
| 清单 | **196**（`DEFAULT`） |
| 最终结论 | **149 PASS / 47 FAIL / 0 SKIP / 0 TIMEOUT / 0「脚本不存在」** |
| 通过率 | **149/196 = 76.0%** |
| runner 收尾 | `进度已落盘：_progress.json（196/196 例有结论）` → `149/196 通过` + 47 例失败名单；**到了收尾阶段**（前三轮都没有）。stdout 经 `tee` 转发，runner 自身的 `return 1` 被管道掩码，日志中没有 `REGRESSION_RC=` 行 |
| 横切检查 | 无 `== 横切检查` 段 ⇒ 本轮日志里没有 `vkDestroyDevice` 泄漏报告 |
| 断点 | `_progress.json` 196 条、`src_digest=794352cce3257648` 全程未变、无 `.tmp` 残留 |
| 超时 | **0 次**；最长 `verify_launcher_create` 267.1s，远低于 900s 上限；`verify_water` 本轮沿用 round3 PASS 42.08s |
| 分段 | ① 11-14 08:45 从 `verify_bottom_bar` 跑到 #79（turn 中断）→ ② 16:20 从 `verify_vertex_format` 跑到 #150（turn 中断）→ ③ 11-16 23:58 从 `verify_audio` 跑到 #196（**收尾完成**） |
| 日志 | `E:/code/cpp/_venn_verify/_regression/round5_stdout_2026-11-14.log`（三段用 `tee -a` 追加，含分隔符）；逐例日志同目录 `<用例名>.log`；结论表 `round5_summary.md`；观察 `round5_observations.md` |
| 命令 | `"$PYX" -u tools/run_regression.py --all --no-cache --resume-from <断点> --timeout 900 --heartbeat 30 --tail 12` |

> 三段中「断点前结论沿用」的行会重复打印，但**没有一例被重跑**：`active` 由
> P-17 修复后的主循环严格执行（62 → 79 → 150 → 196 条递增，指纹一致）。
> 这正是 P-13 + P-17 的价值：两次中断、跨 2 天，没有浪费任何一条既有结论。
>
> **工作区卫生**：本轮重写了 6 张被 git 跟踪的 `_venn_verify/e14/vp_*.png` 基线截图
> （`vp_alloff / vp_display_menu / vp_nohud_a / vp_nohud_b / vp_overlays / vp_prefs_reload`）。
> 新截图已另存 `round5_artifacts/` 保全，再用 `git checkout --` 把 6 个文件恢复到已提交版本，
> **不把运行时产物混进提交**。这与 §9.3 `verify_viewport` 的 V3b 基线漂移是同一现象，
> 也再次印证 P-10 / P-14：截图类用例应当写到按轮次归档的目录里。

### 10.2 47 例 FAIL 分组

| 组 | 例数 | 用例 | 性质 |
| --- | --- | --- | --- |
| **A** round3 的 12 例（§9 已单跑复筛） | 12 | shadow_hardening, toon_shading, render_queue, add_menu, mesh_params, menu_wiring, joints, primitive_roundtrip, camfx, taa, particles, content_browser | 6 判据 + 5 UI 自动化 + 1 场景未隔离，**12/12 稳定复现** |
| **B** 动画自检契约（**P-08 实锤**） | 5 | `p0_authoring`, `p1_animgraph`, `p2_animation`, `p3_scale`, `anim_runtime` | A 组自检**一条都没跑**（见 10.3） |
| **C** 我修 P-17 自己引入的回归 | 3 | `engine_p1`, `engine_p2`, `engine_p3` | 裸 env `MYVK_PROGRESS_PATH` 未登记 ⇒ 特性闸门红 1 条；**已修且 3/3 复筛 PASS**（见 10.4） |
| **D** 脚本自身崩溃 / 环境缺失 | 3 | `multi_terrain`, `terrain_editor`, `shipping` | 见 10.5 |
| **E** UI 自动化命中 / 锚点（R1 家族） | 11 | `viewport`, `camera_move`, `character_import`, `save_panel`, `settings_layers`, `ui2`, `ui_editor`, `script_editor`, `material_import`, `multiselect`, `layout_drag` | 与 §9.4 R1 同类：锚点在面板外 / 点击未生效 / 判据耦合场景状态 |
| **F** 判据、基线、资源与数值 | 13 | `morph`, `anim_layers`, `save_slots`, `expression`, `ui_actions`, `capsule_shape`, `package`, `skin_capacity`, `launcher_display`, `autorig`, `procanim`, `char_preview`, `brush_ring` | 见 10.6 |

合计 12+5+3+3+11+13 = **47**。

### 10.3 P-08 被完整轮证实：39 条动画自检长期空转

四份动画验收脚本的 A 组在同一个位置全红，证据逐字一致：

```
[FAIL] A/ANIM-TOTAL fail=0        没找到 ANIM-TOTAL
[FAIL] A/p0_* 自检全 PASS          0 条，失败=[]
[FAIL] A/点名 p0_empty_path_bitwise  result=PASS      ← 点名断言查不到自检输出行
[FAIL] A/① P3 自检条目数 >= 35     0 条
[FAIL] A/③ ANIM-TOTAL fail=0 且总数 >= 615  no_total
```

`tools/verify_p0_authoring.py:269` 调用 `[EDITOR_EXE, "--selftest"]` + `MYVK_ANIM_TEST` env，
但 P0 引入严格 argv 校验后 `--selftest` 成了未知参数（`EditorArgs.cpp` 无该分支，
`main.cpp:105` 先 `return 2`，`MYVK_ANIM_TEST` 在 `:135` 之后才处理）→ 自检进程
**根本没跑**，A 组拿不到任何输出，被 B/C 组的 PASS 掩盖至今。
`verify_anim_runtime` 的 `ANIM-TOTAL pass=615 fail=0` + `缺少断言: gait_rig_mixamo`
则是同一条链上的白名单/断言脱节（§5 的 P2 项）。

**这是本轮最有价值的发现**：完整轮之前，这 5 例从未被跑到，所以 §3 只能把它列为
「候选真问题」；现在有 5 份真实日志坐实，修 `--selftest` 兼容别名应排到路线图最前。

### 10.4 自引入回归：已修并复筛

- `verify_engine_p1/p2/p3` 各自 `PASS=45/45/48 FAIL=1`，唯一红项都是
  「特性闸门 `check_feature_surface` 结果 PASS」：
  `D 裸 env 未登记: MYVK_PROGRESS_PATH  tools/run_regression.py`。
- 根因是**我在 P-17 修复里**给 `PROGRESS_PATH` 加了 `MYVK_PROGRESS_PATH` 覆盖，
  却没在 `tools/check_feature_surface.py` 的 `ALLOW_EXACT` 白名单登记。
- 处理：按「路径覆盖 / 纯测试钩子」口径补登记并写明理由；
  `check_feature_surface.py` → **结果: PASS（50 个特性全部有 UI 面；无裸 env 漏网）**；
  `run_regression.py --self-test` 35/35、`check_regression_map.py` PASS；
  三例单跑复筛 `verify_engine_p1/p2/p3` → **3/3 通过**（`round5_postfix_3cases.log`）。
- **口径说明**：全量轮的权威数字仍是 **149/196**；把这三例按复筛后计入是
  **152/196**，两者都如实记录，不混为一谈。
- ⚠ P-14 再现：这三例的 `<用例名>.log` 已被复筛覆盖，原始 FAIL 证据只保存在
  `round5_stdout_2026-11-14.log` 的 `--tail 12` 尾部。

### 10.5 D 组：脚本自身崩溃（不是引擎功能回归）

| 用例 | 证据 |
| --- | --- |
| `multi_terrain` | `verify_multi_terrain.py:77 next(e for e in scene["entities"] if "terrain" in e)` → `StopIteration`；`PROBE terrains=6`（模板场景里已无名字带 terrain 的实体） |
| `terrain_editor` | `PIL ImageFile._save` → `ValueError: cannot write empty image`（截图区域为空） |
| `shipping` | `subprocess.CreateProcess → FileNotFoundError [WinError 2]`，traceback 落在 **WorkBuddy 内置 3.13.12**，对应 §3 的 **P-09**（`make.cmd` 平台适配 / 工具缺失应输出 SKIP） |

### 10.6 其余新 FAIL 的关键数值（供逐条改进）

| 用例 | 关键证据 |
| --- | --- |
| `viewport` (#67) | `V3b 天空/色调逐位不变` 参考 `[149.45 158.92 173.71]` vs `[198.46 208.10 215.67]`，最大通道差 **49.185**（要求 <1.0）；V7d2~V8 其余 8 条全 PASS → 基线过时 |
| `camera_move` (#103) | 12 项红，含 `B2b 锚点横向都在面板内（没被裁掉）`、`B7a 能把 Bake 按钮滚进可视区` → **§9.4 R1 再次独立复现** |
| `save_slots` (#92) | `B4b/B6 sceneHash 8ad8… vs 87f8…`，`applied=2 extra=16 drift=0` → 与 P-20「启动恢复上次场景」同源 |
| `settings_layers` (#145) | `H1 build/bin/config 下没有测试残留的 render*.json` got `['render.json']` → **P-10 历史残留** |
| `capsule_shape` (#128) | `A5 直段 36 行（至少 138）`、`A2 中点行宽=80/88` → 轮廓判据与几何不符 |
| `package` (#133) | `B13` 6 个地形/材质/贴图资源没有打进包（其余 G1~G4、J10~J15 全 PASS） |
| `launcher_display` (#163) | HiRes 客户区 **3840×2088**，期望 1920×1080（正好 2×，疑似 DPI 缩放）；三张截图尺寸不一致 |
| `morph` (#81) | `E1 VFMT 行` FAIL，`loaded=1 fbxFallback=1`（28 项里只红这 1 项） |
| `skin_capacity` (#138) | `ANIM-SKIN-CAP caps=[]`、`from=None need=None`，但 `B/C` 两条（jointBase 不重叠、无 OVERFLOW）PASS；与 P3 蒙皮扩容相关，需单独复核 |
| `anim_layers` (#84) | `④ Allow=spine2 上半身动了 0.00%` / 下半身没动，其余 9 条 PASS |
| `expression` (#107) | `C4 自动眨眼 count=1`（2 秒内要求 ≥3）；40/41 PASS，疑似计时抖动 |
| `char_preview` (#176) | `P7 起跳 v0=4.42 / 0.70m`，期望 1.00m；12/13 PASS |
| `procanim` (#169) | `A4 走：脚的前向位移 0.079m`（要求 0.4~1.3m）；21 通过 / 5 失败 |
| `brush_ring` (#180) | `A 圆环画出来了 0 px` |
| `material_import` (#183) | `没有 INS-MATSRC-INIT` |
| `multiselect` (#185) | 12 项：Ctrl+点 / Shift+点 / 批量拖拽 / 一次撤销 全部没生效 |
| `ui_actions` (#110) | rc=6，`[A] 退出码 0` / `[A] fail=0` 两条包装层断言红，E 组真鼠标 5 条全 PASS |
| `ui_editor` (#148) | 53/56 PASS，`D1 打开坏文件` 等 3 项红 |
| `script_editor` (#157) | Reset 相关 6 项（`vars_after=None`、`red=0.00%`、`kv_lines=0`），15 PASS |
| `autorig` (#168) | `R1 自动绑骨跑通` FAIL（`R0 剥骨架` PASS） |
| `ui2` (#147) | 11 项未通过（需看逐例日志） |
| `save_panel` (#139) | 7 项：`B1 点 Save → SAVEPANEL op=save ok=1` 等 |
| `layout_drag` (#131) | `D1 拖到格子中部产生了 LAYOUT-MERGE`（E4~F7 其余全 PASS） |
| `character_import` (#74) | 唯一红项「点完之后 Animator 段出现」；G3 存盘重开链全 PASS |
| `joints` (#35, §9 已复筛) | 见 §9.3 |

### 10.7 路线图（§5）收口状态

| §5 事项 | 状态 |
| --- | --- |
| P-13 单用例超时 / 心跳 / 断点 | ✅ 三次中断、跨 2 天，196 条结论一条没丢 |
| P-17 主循环按 active 续跑 | ✅ 三段续跑分别合并 62 / 79 / 150 条，无重跑 |
| 12 例单跑复筛 | ✅ §9 |
| **续跑剩余 134 例 + 复核 §3 的 10 个候选** | ✅ **本轮完成**；10 个候选中至少 `anim_runtime / shipping / settings_layers / p0~p3 / skin_capacity` 已拿到真日志 |
| **P-08 恢复 `--selftest` 别名** | ✅ **2026-11-17 已根治**（Editor 15 套件注册表 + CTest `engine.selftest_anim` 契约锁），见 §11 |
| P-01 依赖探针 / P-14 日志按轮归档 / P-12 `--all` 消歧 | ✅ **2026-11-17 已修**，见 §11 |
| P-09 / P-10 / P-15 / P-18~P-21 | ❌ 判据与脚本侧治理仍未动，现已全部有实测证据 |

### 10.8 明确没做的

- 没有改任何引擎源码、`verify_*.py` 判据或 `DEFAULT` 清单；本轮唯一代码改动是
  **补登记 `MYVK_PROGRESS_PATH`**（`tools/check_feature_surface.py`，属 `tools/`，
  不在 `WATCH_ROOTS`，`src_digest` 未变）。
- 47 例 FAIL **没有逐例单跑复筛**（只有 §9 的 12 例和 10.4 的 3 例复筛过）；
  本节给的是「全量轮一次实测 + 日志证据」，不是「已定性」。
- 没有重跑整轮；`149/196` 是这一轮的唯一权威结论。

---

## 11 · 2026-11-17 针对性优化落地（P-08 根治 + 工具侧三处 + 一处自检修复）

> **授权**：用户「分析报告的结论，请从专业游戏引擎的角度做针对性的优化和改进」。
> **完整分析 / 后续路线**：`docs/engine_optimization_plan_2026-11-17.md`。
> 本节只记「这一轮真实改了什么、验证到什么」，不重复方案文档里的设计。

### 11.1 结论重读：红是成簇的，不是 47 个独立问题

按**根因所在的引擎工程域**重组 47 例（与 §10.2 的编号分组会交叉），得到四个放大器：

| 放大器 | 一次制造 | 代表证据 |
| --- | --- | --- |
| A1 自检入口契约断裂 | 5 例 + 39 条空转 | 四份日志统一 `没找到 ANIM-TOTAL` |
| A2 UI 锚点是未裁剪坐标 | ≥12 例 | §9.4 坐标、`camera_move` B2b/B7a 独立复现 |
| A3 恢复上次场景 / 工作区残留 | ≥3 例 | `n=156`、`extra=16`、`render.json` |
| A4 绝对像素阈值 + 过时基线 | ≥10 例 | `55 vs >60`、`0.534 vs >0.55`、`0.17 vs 0.5` |

**因此没有逐例改判据** —— 逐个放宽 30 处阈值是最贵、且会剪掉安全网的做法。
本轮只做「恢复测试可信度」这一类改动。

### 11.2 落地清单

| 文件 | 改动 |
| --- | --- |
| `editor/EditorArgs.h/.cpp` | 新增 `--selftest[=<suite>]`（无值默认 `anim`，兼容 4 个历史脚本）、`--selftest=all`、`--list-selftests`；help 与注释更正「211 个脚本不改一行」的历史措辞 |
| `editor/main.cpp` | 15 个纯 CPU 自检收敛为 `kSelftestSuites[]` 注册表 + `all` 汇总 + `EDITOR-SELFTEST-TOTAL`；argv 解析前移到所有 env 钩子之前；**15 个 env 钩子一个没动** |
| `CMakeLists.txt` | CTest 新增 `engine.selftest_anim`（必须输出 `ANIM-TOTAL ... fail=0`）与 `engine.selftest_list` 两条契约锁 |
| `tools/run_regression.py` | P-01 依赖探针、P-14 日志双写归档（latest + `runs/<执行段>/`）、P-12 `--all` 消歧、`--self-test` 新增 3 条断言 |
| `engine/ui2/Ui2SelfTest.cpp` | 过期负向样本修复（见 11.4） |

### 11.3 修复前 / 修复后实测

编译：`ninja -C build -j 2 VennEditor` 两次均 `BUILD_RC=0`、`error: 0`；
`build/bin/Editor.exe` 更新为 2026-11-17 01:07 / 01:11。

| 项 | 修复前 | 修复后 |
| --- | --- | --- |
| `Editor.exe --selftest` | **rc=2** `unknown argument '--selftest'` | **rc=0** `ANIM-TOTAL pass=615 fail=0` |
| 4 个动画脚本 A 组 | 39 条自检空转、5 例全红（§10.3） | **4/4 PASS**（29.3/26.6/25.6/15.3s） |
| `--list-selftests` | 无此入口 | rc=0，15 个套件 |
| `--selftest=all` | 无此入口 | **rc=0，`suites=15 pass=15 fail=0`** |
| `--selftest=ui2` | 无此入口 | rc=0，`UI2-TOTAL pass=132 fail=0` |
| `--selftest=bogus` | rc=2（未知参数） | rc=2 且列出 15 个合法套件 |
| CTest 自检契约 2 条 | 未注册 | **2/2 Passed**（0.29s / 0.04s） |
| CTest 全量 | 6 条 | **8/8 Passed，0.64s** |
| `verify_engine_p0/p1/p2/p3` | — | **4/4 PASS** |
| `verify_ui_actions` | 全量轮 #110 rc=6 | **PASS**（随 UI2 自检修复转绿） |
| `run_regression.py --self-test` | 35/35 | **38/38** |
| `check_regression_map.py` / `check_feature_surface.py` | PASS | PASS（后者仅 1 条既有诊断警告） |

证据：`E:/code/cpp/_venn_verify/_regression/round6_selftest/`（`anim/list/all/all_after/ui2_alone/ui2_after/bogus.log`）、
`round6_preselftest.txt`（修复前 rc=2）、`round6_anim4.log`、`round6_gates.log`、
`build_20261117.log` / `build_20261117_ui2.log`。

### 11.4 新增卡片 P-23：`--selftest=all` 照出的 ui2 过期负向样本

- **现象**：第一次跑 `--selftest=all` 得 `suites=15 pass=14 fail=1`；单独
  `--selftest=ui2` 同样红：`UI2-TOTAL pass=131 fail=1`，
  `uidoc_reject_unknown_type actual=accepted expected=rejected`。
- **根因**：`engine/ui2/Ui2SelfTest.cpp` 里负向样本写死 `"slider"`，后来
  `UiWidgetType::Slider` 成为合法控件 → 「验证拒绝未知类型」退化成「验证接受合法类型」。
  而 `MYVK_UI2_TEST` **从没被注册进 CTest**，这条红长期无人看见（与 P-08 同源：
  入口不是一等公民，就没有 CI 会替你看）。
- **修法**：换成保留前缀哨兵名 `__venn_unknown_widget__`，并把
  「哨兵本身确实未知（`!typeFromName`）」并进同一条断言；**条目数不变**，
  不影响 `verify_ui2.py` 的「UI2-TOTAL pass 与行数一致」校验。
- **结果**：`UI2-TOTAL pass=132 fail=0`、`--selftest=all` 15/15、
  `verify_ui_actions` 由红转绿。
- **意义**：这是「可汇总运行」的直接收益 —— 单跑也红、但从未进 CI 的孤立套件，
  只有在统一入口里跑一次 `all` 才会浮出来。

### 11.5 仍未解决（如实记录）

- `verify_ui2` 仍 FAIL 1 项：「词典里的每个非 ASCII 字符都在图集里」
  （字体图集覆盖，与本次改动无关，属 §3.7 真候选，未擅自修）。
- A2 / A3 / A4 三个放大器、§3.7 的 12 个真候选、P-01 的「固定解释器包装脚本」、
  P-09/P-10/P-15/P-18~P-21 判据治理、§3.11 构建增量性 —— 都只有方案，未实施。
- **⚠ 口径**：本轮改了 `editor/` 与 `engine/ui2/` 源码 → `WATCH_ROOTS` 内
  `src_digest` 变化。**`149/196` 是改动前那一轮的唯一权威结论**，旧
  `_progress.json` 指纹已不能与当前源码合并；源码变了本来就该重新起轮。
  **没有重跑全量、没有续跑**（既有纪律：全量只在用户明确授权时启动）。
- 没有改任何 `verify_*.py` 判据、没有改 196 例 `DEFAULT` 清单、没有改引擎渲染/动画算法、
  没有删除 `build/bin/config/render.json`。

---

## 12 · P0 阶段落地：UI 架构三项（2026-11-17 第二轮）

用户指令 `先完成P0阶段任务`，指「现代专业游戏引擎视角的 UI / 面板布局改进」中的 P0 三项：
**① 控件几何契约（可见性 + 稳定 ID + 查询命令）② 布局树可变 + 工作区预设工程化
③ DPI 全链路归一**。完整设计与文件级清单见
`docs/engine_optimization_plan_2026-11-17.md` §7，本节只记**过程问题与复筛结论**。

### 12.1 新增卡片 P-24：验收建模错误制造的 6 条假红（不是引擎缺陷）

- **现象**：首轮 `verify_p0_landed.py` 得 `P0-LANDED-TOTAL pass=11 fail=6`，集中在
  「batch 返回 11 条响应 / workspace.saveAs 失败 / tree[] 未生成 / LAYOUT-TREE 未出现」。
- **三个叠加根因**：
  1. Agent 响应字段是 **`correlationId`**，验收脚本按请求里的 `"id"` 收集 → `got 0`；
  2. `workspace.saveAs / workspace.apply / layout.splitPane` 是 `Write + NotUndoable`，
     batch 请求缺顶层 `"force": true`，引擎**正确**返回 `NOT_UNDOABLE ... pass force=true`；
  3. `--batch` 在**首帧**把所有请求一次执行完就发 `bye` 退出，此时控件还没绘制，
     `widget.list` 只能是 `count=0 frame=1`、`widget.rect` 只能是 `UNAVAILABLE`。
- **修法**：验收脚本改两段式 —— batch 只验命令面 / 布局树 / DPI 口径；控件几何放到
  `--agent` 常驻 stdio 会话，等注册表填充后再查（与 `verify_engine_p0.py` B 组同源），
  并按 `correlationId` 收集、写命令补 `force`。
- **结果**：`P0-LANDED-TOTAL pass=24 fail=0`；常驻会话 frame=5 时 105 个控件，
  `MENU-FILE` rect `[5,3,53,32]` / clip `[0,0,1600,34]` / `VISIBLE=1`，
  `hitTest` 中心点 `hit=true`、`(-500,-500)` → `reason=point outside clip rect`。
- **教训**：与 P-08 同源 —— **通道契约（首帧执行 / 字段名 / 权限闸门）不明确时，
  自动化会把「自己建模错了」报成「功能没实现」**。以后新增 `--agent` 命令验收，
  先固定这三项再写判据。

### 12.2 新增卡片 P-25：前景 DrawList 锚点被误判为不可见（真 bug，已修）

- **现象**：首轮 batch 日志里
  `SPLIT-0=(298,460)-(302,842) ... VISIBLE=0 FULL=0 CLIPPED=0,382 WINDOW=Debug##Default` ——
  明明能点、也在客户区内的分隔条被判成不可点。
- **根因**：`SplitLayout` 的分隔条锚点打在 ImGui **前景 DrawList** 上，
  `ImGui::GetCurrentWindow()` 返回默认窗口 `Debug##Default`，它的 `ClipRect`
  不代表任何滚动容器；拿它求交必然错判。若带着这个误判接入 `click_anchor` 的
  `VISIBLE=0` 拦截，会直接误伤布局拖拽类用例。
- **修法**：`engine/ui/DebugRects.h` 识别 `implicitWindow`，对这类锚点把 clip 退化为
  整个 `DisplaySize` 客户区；`ensureVisible` 也跳过（没有可滚的父容器）。
- **结果**：常驻会话里 5 条 `SPLIT-*` 全部 `VISIBLE=1`；`verify_layout_drag` 单跑 PASS。
- **附带验证**：`logRect` 追加 `VISIBLE/FULL/CLIPPED/WINDOW` 后，187 行带新字段的锚点
  用旧 `RECT_RE` 逐条解析，**0 行不匹配** —— 前缀逐字兼容的纪律成立。

### 12.3 P0 影响面定点复筛（8/9 PASS）

`run_regression.py --no-cache --timeout 300`，显式点名 9 例（不写 `_progress.json`）：

| 用例 | 结果 | 备注 |
| --- | --- | --- |
| `verify_camera_move` | PASS 13.3s | 走 `launcher_kit.click_anchor`，新可见性拦截未误伤 |
| `verify_camera_preview` | PASS 9.0s | 同上 |
| `verify_launcher_code` | PASS 10.3s | 启动器进程共用 `DebugRects.h`，新字段兼容 |
| `verify_launcher_create` | PASS 272.7s | 慢但通过，未触发 300s 上限 |
| `verify_launcher_open` | PASS 8.3s | |
| `verify_quality_presets` | PASS 45.3s | |
| `verify_inspector_tabs` | PASS 68.9s | 大量 `INS-*` 锚点，旧正则兼容 |
| `verify_layout_drag` | PASS 53.3s | 直接覆盖 P-25 风险面 |
| **`verify_mesh_params`** | **FAIL rc=4** | **既有红，非本轮引入** |

`verify_mesh_params` 的失败仍是 §9.4 的 R1 家族：`Cube 参数签名 没有 MESH-PARAMS 日志`、
`拿到 Size 控件矩形 现有: []`。它用**脚本内自定义的 `wait_rect`**，
不经过本轮改的 `launcher_kit.click_anchor`；日志里也没有 `WIDGET-NOT-VISIBLE` /
`WIDGET-ENSURE-FAILED`。§9 的 12 例单跑复筛早已确认该例稳定复现，
**属于待治理的 A2 判据债，不是 P0 回归**。

### 12.4 其余验证与口径

- 编译 `BUILD_RC=0`（54 步 / `error: 0`）；CTest `8/8`；
  `Editor.exe --selftest=all` `suites=15 pass=15 fail=0`（含 `LAYOUT-TOTAL 113/0`）；
  工具三件套 `--self-test 38/38` / `check_regression_map.py` PASS /
  `check_feature_surface.py` PASS。
- 布局：`LAYOUT-SPLIT ... result=3 nodes=4`、`p0_split.json version=3 nodes=4`、
  `b=[1,2,3,-1]`、`LAYOUT-TREE applied nodes=4 root=0`；v2 老档仍 `src=legacy`。
- DPI：默认 `scale=1.0`；三档 1.0/1.5/2.0 生效、越界 `rc=2`；
  `--dpi-aware` 参数链路在本机（系统缩放 150%）实测 `DPI-SCALE scale=1.50 fontPx=27px`。
  ⚠ **范围边界**：本轮只归一坐标口径，**没有让 UI 尺寸随 scale 放大**
  （`SplitLayout` 面板常量 / `Style::ScaleAllSizes` / 写死控件尺寸均保持逻辑像素原值）；
  任务卡里的「布局常量乘 `dpiScale`」未实施，完整 HiDPI 视觉适配属 A4 / P2。
- ⚠ **没有跑全量 `--all`、没有续跑**。`149/196` 仍是**改动前**那一轮的唯一权威结论；
  本轮改了 `editor/`、`engine/ui/`、`engine/core/`、`tools/`，`src_digest` 已变化，
  旧 `_progress.json` 不能与当前源码合并。本节 8/9 只是 P0 影响面的定点复筛，
  **不是全量结论，也不能替换 §10 的 149/196**。
- 没有改任何 `verify_*.py` 判据、没有改 196 例 `DEFAULT` 清单、没有改渲染/动画算法。

---

## 13 · P1 阶段落地：UI 架构三项（2026-11-17 第三轮）

> 交付主文档：`docs/ui_arch_p1_delivery_2026-11-17.md`。本节只记**回归口径与影响面结论**。

### 13.1 范围澄清（同名分期）

本轮是上一轮「UI 设计与面板布局改进余地」分析里的 **UI 架构 P1**（组件元数据 SSOT /
设置五层 / 密度与导航），**不是** `engine_optimization_plan_2026-11-17.md` §4 的
「回归改进 P1（A2/A3/A4）」，也不是成熟度 §4 的 P3 或动画平台 P0~P3。
A2/A3/A4 仍只是方案，未实施。

### 13.2 交付与验收

| 验证 | 结果 |
| --- | --- |
| `tools/verify_p1_ui_arch.py` 专项（7 组 A~G） | **`P1-UI-TOTAL pass=34 fail=0`** |
| `tools/check_component_schema.py` 静态闸门 | **29 项全绿** |
| 纯 CPU 自检 | `SCHEMA-TOTAL 21/0`、`SETTINGS-TOTAL 11/0`、`--selftest=all` **17/17**（P0 的 15 套件 + `componentschema` / `settings`） |
| CTest | `100% tests passed out of 8`（`engine.selftest_list` 断言同步到 `suites=17`） |
| 编译 | `BUILD_RC=0`（改 `CMakeLists.txt` 触发 416 步全量重编，§3.11 的坑被完整复现一次） |
| 工具三件套 | `--self-test 38/38` / `check_regression_map.py` PASS / `check_feature_surface.py` PASS（50 特性、0 裸 env） |
| 默认不变 | 不开 opt-in 时零 `NAV-*` / `SETTINGS-*` 日志、命令面板无 `agent.*`、默认布局文件无新增段 |

### 13.3 影响面定点复筛：17 例

命令：`run_regression.py --no-cache --timeout 300 --tail 8 <17 个显式用例名>`
（显式点名不写 `_progress.json`）。第一轮 `TgwQMt` 与 CMake 全量重编并发，得 9/17，
日志出现 `PermissionError: [WinError 32]`、`未找到窗口`；**重编完成后**第二轮 `pnKYw3`
重跑，得 **11/17 PASS / 6 FAIL**。第一轮多出来的 `command_palette` /
`material_chips` / `gamestart_edit` 三条红在第二轮全部转绿，坐实是并发占用所致，不是 P1 回归。

| # | 用例 | 第二轮 | 定性 |
| --- | --- | --- | --- |
| 1 | `inspector` | PASS 9.8s | |
| 2 | `inspector_tabs` | PASS 68.4s | 大量 `INS-*` 锚点，表改造未扰动 |
| 3 | `command_palette` | PASS 13.8s | 默认零投影，SSR 榜首断言不受影响 |
| 4 | `layout_drag` | **FAIL** rc=1 55.8s | `D1 拖到格子中部产生了 LAYOUT-MERGE`，与 §10.6 #131 **逐字一致**；P0 复筛曾 PASS ⇒ 既有抖动红 |
| 5 | `layout_slots` | PASS 4.3s | |
| 6 | `editor_defaults` | PASS 5.0s | |
| 7 | `content_browser` | **FAIL** rc=1 51.6s | `verify_asset_drag (Hierarchy)`，§9.3 / #62 既有红（R1 家族） |
| 8 | `engine_p0` | **FAIL** rc=1 6.0s | **本轮自引入**，见 13.4；修复后单跑 **PASS 7.8s** |
| 9 | `engine_p3` | PASS 5.3s | |
| 10 | `ui_actions` | PASS 20.1s | |
| 11 | `viewport` | **FAIL** rc=1 139.4s | `V3b` 参考 `[149.45 158.92 173.71]` vs `[198.46 208.10 215.67]`，最大通道差 **49.185**，与 §10.6 #67 逐字一致 ⇒ 基线过时 |
| 12 | `launcher_project` | PASS 4.5s | |
| 13 | `startup_show` | PASS 7.0s | |
| 14 | `mesh_params` | **FAIL** rc=4 56.3s | §9.4 R1 既有红（`没有 MESH-PARAMS 日志`），P0 复筛同样红 |
| 15 | `ui2` | **FAIL** rc=1 126.9s | 2 项：`词典非 ASCII 缺 13 字`（§11.5 既有）、`TAA 开/关下 UI 区域逐位一致`（归档 3 轮里 2 FAIL / 1 PASS，且 `011129` 轮 PASS 在本轮改动之前 ⇒ 既有抖动） |
| 16 | `material_chips` | PASS 22.6s | |
| 17 | `gamestart_edit` | PASS 14.5s | |

**净结论**：6 条红里 **5 条是 196 例基线里已存在的红**（数值逐字可对齐），
**1 条是本轮自引入且已当场修掉**。修复后等价于 12/17 PASS。
没有出现「基线原本 PASS、本轮变 FAIL」的用例。

### 13.4 新增卡片 P-26 · S2 中 · 专项验收脚本未登记进 `VK-AGENT` 协议家族白名单

- **现象**：`verify_engine_p0` `PASS=53 FAIL=1 TOTAL=54`，唯一红是
  `C/⑤ VK-AGENT 前缀与既有锚点零冲突  ['verify_p1_ui_arch.py']`。
- **根因**：C/⑤ 扫描 `tools/verify_*.py` 里含字面量 `"VK-AGENT "` 的脚本，白名单
  只登记 `verify_engine_p0~p3.py`。P0 的专项脚本放在**工程外**
  （`E:/code/cpp/_venn_verify/_regression/verify_p0_landed.py`），从未触发；本轮为
  可复现性把 P1 专项脚本**收进仓库 `tools/`**，正好命中这条登记表。
- **修法**：仅在白名单 tuple 增加一行 `verify_p1_ui_arch.py` 并订正注释；
  判据表达式 `not collisions`、阈值、196 例 `DEFAULT` 一律未动。脚本内注释原文即
  「每加一个 Pn 验收脚本都要在这里同步登记」，属于**设计好的维护动作**，不是放宽判据。
- **验证**：单跑 `verify_engine_p0` `PASS rc=0 7.8s`；四个静态闸门复核全 PASS。
- **取舍**：专项脚本入库比放工程外多一条登记成本，但换来可版本化、可进 CI 的复现能力，
  保留入库方案。

### 13.5 口径与明确没做的

- ⚠ **没有跑全量 `--all`、没有续跑**。`149 PASS / 47 FAIL` 仍是**改动前**那一轮的唯一
  权威结论；本轮改了 `editor/`、`engine/ecs/`、`engine/ui/`、`tools/`、`CMakeLists.txt`，
  `src_digest` 已变化，旧 `_progress.json` 不能与当前源码合并。13.3 只是 P1 影响面的
  定点复筛，**不是全量结论，也不能替换 §10**。
- 没有改任何 `verify_*.py` **判据**（唯一改动是 13.4 的登记表 +1 行）、没有改 196 例
  `DEFAULT` 清单、没有调任何阈值、没有改渲染/动画算法。
- `_venn_verify/e14/*.png` 6 张是 `verify_viewport.py` 的**运行时产物**，本轮被复筛
  覆写，已 `git checkout --` 还原，不混进提交（延续 §10.2 的纪律）。
- P2（设计系统 token 化、字体与本地化闭环、多显示器）与 A2/A3/A4 回归改进路线均未动；
  `component.set` 字段表目前仅 6 行，Hierarchy 树虚拟化顺延。
  （此为 P1 交付当时的真实状态；UI 架构 P2 已在第四轮交付，见 §14。A2/A3/A4 仍未动。）

---

## 14 · P2 阶段落地：UI 架构五项（2026-11-17 第四轮）

> 交付主文档：`docs/ui_arch_p2_delivery_2026-11-17.md`。本节只记回归口径与影响面结论。

### 14.1 范围澄清

本轮是 **UI 架构 P2**（设计系统 token / 字体本地化闭环 / 多显示器 viewports /
Tab 序焦点环 / 对比度 ≥4.5），不是 `engine_optimization_plan_2026-11-17.md` §4 的
「回归改进 P2」（真候选复筛 / 结果分档 / DPI 平台 SKIP）。后者仍未实施。

### 14.2 交付与验收

| 验证 | 结果 |
| --- | --- |
| `tools/verify_p2_ui_arch.py` 专项（A~F 六组） | **`P2-UI-TOTAL pass=42 fail=0`** |
| `tools/check_font_coverage.py` 静态闸门 | **`FONTCOV-TOTAL pass=15 fail=0`** |
| `Game.exe --selftest theme` | `THEME 22/0`（历史计数未变）、`METRICS 22/0`、`CONTRAST 12/0 low=19`、`VPORT 6/0`、`UIFOCUS 9/0` |
| Editor `--selftest=all` | **`EDITOR-SELFTEST-TOTAL suites=17 pass=17 fail=0`** |
| CTest | **`100% tests passed out of 8`** |
| 编译 | `BUILD_RC=0`（未改 CMake；12 步增量 + 32 步全目标重链） |
| 工具闸门 | 组件表 29 项 / 回归映射 / 特性面（50 特性 0 裸 env）/ runner 38/38 全 PASS |

**修掉一条基线真红**：`verify_ui2` 的「词典非 ASCII 都在图集里」缺 13 字，
根因是词典增长后没重生成产物（2026-10 同类事故复现）。重生成图集
**1328 → 1341 字形**并同步 `build/bin` 副本后，**单跑 `verify_ui2` 由 FAIL 转 PASS**
（本轮 14 例复筛里同样 PASS 112.2s）。新增秒级静态闸门把该断言前移到 CI。

### 14.3 影响面定点复筛：14 例（11/14 PASS）

命令：`run_regression.py --no-cache --timeout 300 <14 个显式用例名>`，
显式点名不写 `_progress.json`。日志 `p2_spotcheck.log`。

| 用例 | 结果 | 定性 |
| --- | --- | --- |
| `theme_language` | PASS 59.8s | |
| `theme_anime` | PASS 21.0s | |
| `ui2` | **PASS 112.2s** | **本轮从基线红转绿**（字形覆盖修复） |
| `hud` | PASS 25.5s | `UI2-FOCUS` 判据未动 |
| `ui_actions` | PASS 20.1s | |
| `inspector` | PASS 8.0s | |
| `inspector_tabs` | FAIL 68.1s | `两次独立运行 object 页逐像素一致 差异 8828`；**单跑复验 PASS 72.6s**（`runs/20261117-040601-51564`）⇒ 既有双跑确定性抖动（A4 家族），非 P2 引入 |
| `material_chips` | PASS 22.6s | |
| `content_browser` | FAIL 55.6s | `verify_asset_drag (Hierarchy)`，§9.3 / #62 既有红 |
| `command_palette` | PASS 13.8s | |
| `viewport` | FAIL 139.0s | `V3b` 参考 `[149.45 158.92 173.71]` vs `[198.46 208.10 215.67]`，最大通道差 **49.185**，与 §10.6 #67 逐字一致 ⇒ 基线过时 |
| `viewport_bar` | PASS 102.2s | |
| `editor_defaults` | PASS 8.5s | |
| `engine_p0` | PASS 4.5s | 新增专项脚本未触发 C/⑤（不含 `VK-AGENT` 字面量） |

**净结论**：3 条红中 2 条与 196 例基线逐字一致，1 条单跑转绿；
加上单跑复验后 **12/14 PASS**。没有「基线 PASS → 本轮稳定 FAIL」的用例。

### 14.4 过程中抓到的真问题

- **P2-编译**：初版 `UiViewportConfig.h` 引用当前 ImGui 分支不存在
  `ImGuiConfigFlags_ViewportsEnable` / `UpdatePlatformWindows` /
  `RenderPlatformWindowsDefault`，`BUILD_RC=1`。按 P0「不换 docking 分支」纪律
  改为能力探测 + 如实报告（`VPORT-UNSUPPORTED`），重编转绿，
  并把「不得引用这些符号」写进专项 A 组。
- **P2-产物**：只更新仓库里的 SDF 图集不够——运行时读 `build/bin/assets/ui/fonts/`
  副本，导致 `UI2-FONT glyphs=1328` 与仓库 JSON `1341` 不一致的新红。
  同步构建副本后转绿。
- **P2-验收建模（脚本自身，两处）**：opt-in env 实际在各自 header 读，
  脚本却只在 `ImGuiManager.cpp` 找；静态扫描把**注释里**提到的 API 名误判为
  代码引用。两处修脚本不修代码，与 P-24 同类。

### 14.5 口径与明确没做的

- ⚠ **没有跑全量 `--all`、没有续跑**。`149 PASS / 47 FAIL` 仍是**改动前**那一轮的
  唯一权威结论；本轮改了 `engine/ui/`、`assets/ui/fonts/`、`tools/`、文档，
  `src_digest` 已变化，旧 `_progress.json` 不能与当前源码合并。14.3 只是影响面
  定点复筛，**不是全量结论**。
- 没有改任何 `verify_*.py` 判据、没有改 196 例 `DEFAULT`、没有调阈值，
  没有改主题颜色（对比度 19 处低对比只报告不判红，整改需连带重算像素基线）。
- **没做的**：多视口渲染（当前 ImGui 分支无 API，需换分支）、逐面板 Tab 拦截、
  多页 SDF 图集（单页利用率 74.1%，闸门已留预警）、对比度整改、
  A2/A3/A4 与构建增量性。

---

## 15 · 过场一键装配向导（2026-11-18）

> 需求："`.json` 需要手写太繁琐，可否自动装配" → 确认落地形态为**编辑器向导**。
> 交付文档：`docs/cutscene_wizard_2026-11-18.md`。

### 15.1 落地

* `engine/sequence/CutsceneRecipe.h`：header-only 配方层，5 个镜头模板 → 关键帧 /
  事件 / 台词；机位反解严格用 `poseFromWorld` 同一套约定，自检 look-at 点积 ≥ 0.999。
* `editor/CutsceneWizardWindow.{h,cpp}`：面板（菜单 + 托盘 + `MYVK_EDITOR_CUTWIZ`
  请求 + `MYVK_EDITOR_CUTWIZ_SCRIPT` 注入），一键建 Director / 相机、写两份资产、
  保存场景；建实体走 `structuralEdit`，一次 Ctrl+Z 可撤。
* 接线：`EditorApp.{h,cpp}` / `EditorContext.h` / `editor/main.cpp` 的 `cutrecipe` 套件。
* `tools/verify_cutscene_wizard.py` 端到端；`tools/run_regression.py` 登记影响面（**不进 DEFAULT**）。

### 15.2 本轮闸门

| 闸门 | 结果 |
|---|---|
| `Editor.exe --selftest=cutrecipe` | `RECIPE-TOTAL pass=78 fail=0 presets=5` |
| `tools/verify_cutscene_wizard.py` | `CUTWIZ-TOTAL pass=19 fail=0` |
| `check_font_coverage.py` | `FONTCOV-TOTAL pass=15 fail=0` |
| `verify_i18n_coverage.py` | PASS（新增词条全部有中文） |
| `check_regression_map.py` | PASS |

### 15.3 口径与明确没做的

- ⚠ **没有跑全量 `--all`、没有续跑**。`149 PASS / 47 FAIL` 仍是改动前那一轮的
  唯一权威结论。本轮是新增能力 + 文档，只有专项与静态闸门，不是全量结论。
- 没有改 `verify_*.py` 判据、没有改 196 例 `DEFAULT`、没有调阈值。
- 没做的：成品资产自动拷回源树（只写 `build/bin/assets/`）、撤销写盘、装配结果
  实时预览、视口里拖模板机位。这些均记为已知边界，不是 bug。

---

## 16 · 毛发 / 草坪系统 P0（2026-11-18）

> 需求：Blender 式「平面 → 草地材质 → Tab → 细分 → O 衰减 → 粒子毛发 →
> 布朗/阻尼 → 子级插值 → 根径 0.3」。用户裁定：分阶段全做；根径按 0.3 cm（0.003 m）。
> 交付文档：`docs/hair_fur_p0_2026-11-18.md`。

### 16.1 落地

* `engine/foliage/HairFurSettings.h`（新）：header-only 参数层，16 字段；
  `strandAt` 用黄金角 + 整数 hash 保证确定性，`swayOffset` 布朗+阻尼有界，
  `displayFractionAt` 距离显示数量，`runSelfTest` 29 条。
* `ecs::HairFurComponent` + `ComponentSchema.h`（47→48 / 20→21 / 23→24）+
  `SceneSerializer` 16 字段读写 + `InspectorPanel` 粒子页签内 `Hair / Fur` 分区。
* 自检套件 `hairfur`（第 19 个）；`tools/verify_hair_fur.py` 端到端 A~D。

### 16.2 问题卡片 P-27：`hasNonMeshContent` 漏登记 hairFur

* **现象**：`scene.save` 日志写 `1 entities, 1 skipped`，但文件里 `entities=[]`，
  16 个参数全部丢失。
* **根因**：`SceneSerializer.cpp` 的写端（~L3626）与读端（~L4399）各有一份
  `hasNonMeshContent` 白名单，都不含 `hairFur`；只有毛发组件的无网格实体
  （草是实例，没有 MeshComponent）被当空壳跳过。源码注释明确"改一处必须改两处"。
* **修复**：两处同时加 `je.contains("hairFur") ||`，判据表达式与阈值未改。
* **验证**：`all 16 parameters round-tripped 16/16 identical`。

### 16.3 本轮闸门

| 闸门 | 结果 |
|---|---|
| `Editor.exe --selftest=hairfur` | `FUR-TOTAL pass=29 fail=0` |
| `--selftest=componentschema` | `SCHEMA-TOTAL pass=21 fail=0 components=48 sections=21 addable=24` |
| `--selftest=all` | `EDITOR-SELFTEST-TOTAL suites=19 pass=19 fail=0` |
| `tools/verify_hair_fur.py` | `HAIRFUR-TOTAL pass=10 fail=0` |
| `check_font_coverage.py` | `FONTCOV-TOTAL pass=15 fail=0`（图集 1341→1343，补「坪」「朗」） |
| i18n / schema / 回归映射闸门 | 全 PASS |

### 16.4 口径

- ⚠ **没有跑全量 `--all`**。`149 PASS / 47 FAIL` 仍是改动前唯一权威结论。
- 未改 `verify_*.py` 判据、阈值、196 例 `DEFAULT`；新脚本只在 TRIGGERS 登记影响面。
- 根径 0.3 m 会橙字警告 + `INS-HAIR-ROOTWARN` 日志，但不夹死。
- P0 只做参数/组件/面板/存档，**场景里还看不到草**；GPU 实例化与风场是 P2。
