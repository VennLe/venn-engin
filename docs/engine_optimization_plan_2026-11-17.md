# 从专业游戏引擎视角重读 196 例全量回归：结论分析与针对性改进

> 日期：2026-11-17
> 事实源：`docs/full_regression_report_2026-11-13.md`（§9 单跑复筛 / §10 完整轮最终结论）、
> `E:/code/cpp/_venn_verify/_regression/round5_stdout_2026-11-14.log`、`round5_summary.md`、
> 逐例日志 `round4_logs/` 与 `_regression/*.log`。
> 基线结论：**149 PASS / 47 FAIL / 0 SKIP / 0 TIMEOUT，149/196 = 76.0%**。

> ⚠ **同名分期澄清（2026-11-17）**：本文 §4 的「P0/P1/P2」是**回归改进路线**；
> §7 的「P0 三项」及后续 `docs/ui_arch_p1_delivery_2026-11-17.md` 的「P1」是
> **UI 架构路线**（控件几何契约 / 可变布局树 / DPI → 组件元数据 SSOT / 设置五层 /
> 密度与导航）。两套分期互不覆盖，本文 §4 的 P1 状态不因 UI P1 交付而改变。
> UI P1 把 `--selftest=all` 的套件数从 15 提到 17，§7.5 的 15/15 是当时结论。

---

## 0 · 执行摘要：76% 不是质量分

**第一判断：47 个 FAIL 里，指向引擎运行时算法缺陷的很少；绝大多数是验证体系的架构债。**
把「通过率」当成引擎质量分，会得出完全错误的改进顺序 —— 逐个去改 47 处判据是最贵、
也最容易把安全网剪掉的做法。

**第二判断：本轮最严重的发现不是任何一个红，而是「安全网自己失效了数月而无人察觉」。**
`verify_p0_authoring / p1_animgraph / p2_animation / p3_scale` 的 A 组共 39 条数值自检
因为 `--selftest` 被 argv 严格校验判为未知参数而**一条都没跑**，却被同一脚本 B/C 组的 PASS
摊薄成「每轮固定 4 个红」，长期被当成 flaky 忽略（§10.3）。一个会让测试静默消失的契约，
比一个会让测试变红的 bug 危险得多。

**第三判断：红是成簇的，不是 47 个独立问题。** 归纳出四个「放大器」，每个一次制造
5~16 个红：

| 放大器 | 一次制造 | 典型证据 |
| --- | --- | --- |
| **A1 自检入口契约断裂** | 5 例 + 39 条空转 | 四份日志统一 `没找到 ANIM-TOTAL`、`0 条自检` |
| **A2 UI 锚点是未裁剪坐标** | ≥12 例 | `INS-MESH-HEADER=(1326,822)-(1554,856)` 落在 `INS-PANEL=(1253,370)-(1577,785)` 之外（§9.4）；`camera_move` 的 `B2b 锚点横向都在面板内` / `B7a 把 Bake 按钮滚进可视区` 独立复现 |
| **A3 启动恢复上次场景 / 工作区残留** | ≥3 例 | `menu_wiring` 的 `SELECT all n=156`（标题栏 `anime_town.json`）、`save_slots` 的 `extra=16`、`settings_layers` 的 `render.json` |
| **A4 绝对像素阈值 + 过时基线** | ≥10 例 | `55 vs >60`、`0.534 vs >0.55`、`0.127% vs <0.1%`、`2325 vs 3000`、`0.17 vs 0.5`、V3b 通道差 49.185 |

修 4 个放大器，比修 30 个判据更有价值，而且**不会降低检出能力**。

**本轮已落地**（详见 §5）：A1 的根治（Editor 自检入口一等公民化 + CTest 契约锁）、
测试基础设施三处（依赖探针 / 日志按执行段归档 / `--all` 输出消歧），
以及新汇总入口立刻照出的 `ui2` 过期负向样本修复 —— 39 条动画自检恢复、
`--selftest=all` 15/15、CTest 8/8、`verify_ui_actions` 由红转绿。
A2~A4 与真候选复核给出可直接施工的设计（§3），但**没有改任何 `verify_*.py` 判据** ——
改判据会改变 196 例的语义，需要单独授权。

---

## 1 · 结论重读：从「用例维度」翻译到「引擎工程域」

§10.2 的 A~F 是按用例编号分组，适合对账；做改进要按**根因所在的工程域**重组，
两组会交叉。下面这张表是改进用的事实源：

| 引擎域 | 主判定 | 代表用例与证据 | 这是什么问题 |
| --- | --- | --- | --- |
| **L0 纯 CPU 自检 / 契约** | 测试未执行 | p0~p3 A 组 39 条空转、`anim_runtime` 白名单脱节 | **可观测性**：入口不是一等公民、契约没有 CI 锁 |
| **L2 渲染判定** | 判据，不是功能 | shadow_hardening 峰值下降 30.3→14.0 与接触硬化 3212 px 全 PASS；render_queue `0.000↔0.534` 二元翻转正确；toon 差异像素 100% | **没有 golden image 工程化**：绝对阈值、无设备指纹、无容差预算、基线未版本化 |
| **L3 编辑器 UI 自动化** | 命中失败，不是功能 | Mesh 段标题栏在面板外；`INS-JOINT-*` 全丢但存盘往返与四种关节运动学全绿；particles 20+ 条全绿而 Expand/× 点击无效 | **用屏幕坐标而不是控件树**：没有 `hit-test` / `ensure-visible` 前置断言 |
| **L4 场景 / 状态隔离** | 基线被污染 | 恢复 `anime_town.json`（158 entities）、`sceneHash 8ad8… vs 87f8…`、`render.json` 历史残留 | **测试不是 hermetic**：没有临时 profile 沙箱、断言把「不存在」当前置 |
| **平台 / 窗口几何** | 环境假设 | `make` 在 Windows 找不到（Traceback）、HiRes 客户区 3840×2088 正好 2×、`/tmp` Git Bash 与原生 Python 不互通 | **平台矩阵与 DPI 归一化缺失**，缺 SKIP 语义分档 |
| **资源 / 打包 / 动画数据** | **真候选，未定性** | `package` B13 六个资源未入包、`skin_capacity caps=[]`、`morph fbxFallback=1`、`autorig R1` | 需要单跑复筛 + 人工看画面，不是判据问题 |
| **数值 / 玩法参数** | **真候选，未定性** | `anim_layers` Allow=spine2 上下半身 0.00%、`procanim` 脚位移 0.079m、`char_preview` 起跳 0.70m vs 1.00m、`capsule_shape` 直段 36 行、`expression` 眨眼 count=1 | 物理/动画参数与判据需逐条对照设计意图 |
| **脚本自身崩溃** | 工具缺陷 | `multi_terrain` `StopIteration`、`terrain_editor` `cannot write empty image` | 异常没被 `check()` 包住，红的是脚本不是引擎 |

**专业判断的关键分野**：`rc=4` 且没有 `结果:` 行的用例（多数 UI 类）、以及 Traceback
（shipping / terrain_editor），在成熟引擎的 CI 里根本不该进入 PASS/FAIL 统计 ——
它们是 **ERROR / INFRA** 档，代表「这次没有测出结论」。当前 runner 把它们混进 FAIL，
会持续稀释失败信号的可信度。这是 §3.9 要补的分档。

---

## 2 · 对照：生产级引擎的验证分层长什么样

| 层 | 内容 | 确定性要求 | 隔离要求 | 判定方式 | 本工程现状 |
| --- | --- | --- | --- | --- | --- |
| **L0** | 纯 CPU 数值自检（数学 / 动画采样 / 序列化 / 协议） | 固定种子、无时钟依赖、毫秒级 | 无共享状态 | `*-TOTAL pass=N fail=0` + rc | 30+ 个 `run*SelfTest()` 已存在，Editor 侧入口散在 15 个 env 里，且 `--selftest` 契约断过 |
| **L1** | 契约 / 特性面（命令表、schema、UI 面登记） | 静态可判定 | 只读仓库 | 结构化断言 | `check_feature_surface` / `check_regression_map` 已 PASS，但只在被点名时跑 |
| **L2** | 渲染 golden image | 固定设备 / 驱动 / DPI / 色彩空间 / 随机种子 / commit | 独立截图目录 | 感知差分 + 容差预算 + 版本化基线 | 用**全屏均值 / 占比 / 绝对数字**判定，基线 PNG 被回归运行重写（§10.1 的 6 张 e14 截图） |
| **L3** | 编辑器 UI 自动化 | 固定窗口几何与布局 | 每例独立布局 profile | 控件树 ID → `ensureVisible` → `hitTest` → 点击 | 靠日志 dump 出的**未裁剪矩形**盲点，面板滚动后必然落空 |
| **L4** | E2E / 打包 / 发布 | 平台矩阵显式 | 临时工程沙箱 | 结果 + 产物清单 | 启动恢复「最近场景」、config 残留、`make` 平台假设 |

**根本问题**：工程把这 5 层混成一条扁平的 196 例 `DEFAULT` 清单，用同一个 runner、
同一台机器、同一种「找 `结果:` 行」的正则、同一个 PASS/FAIL 二值判定。
于是 L0 的契约断掉可以静默数月，L2 的基线漂移看起来和真回归一模一样，
L3 的坐标落空和功能缺失无法区分，L4 的环境残留每轮固定制造几个红。

改进方向不是「让 47 个红变绿」，而是**让每一层的失败信号都能直接指出该改哪里**。

---

## 3 · 针对性改进（按域，可直接施工）

### 3.1 【已落地】L0：把自检入口做成一等公民（P-08 根治）

- **根因**：`Game.exe --selftest <suite>` 早就有统一分派，Editor 只有 15 个 env 早退钩子。
  P0-9 把未知 argv 改成报错（本身是正确改进）后，4 个历史脚本的 `--selftest` 变成 rc=2，
  自检根本没进程可跑。
- **改法**（本轮）：
  - `editor/EditorArgs.h/.cpp`：新增 `--selftest[=<suite>]`（不带值默认 `anim`，
    兼容 4 个脚本）、`--selftest=all`、`--list-selftests`；help 与注释更正。
  - `editor/main.cpp`：新增 `kSelftestSuites[]` 注册表，把 15 个纯 CPU 自检收敛成
    「名称 / 等价 env / 退出码函数」三元组；`all` 依次跑完并输出
    `EDITOR-SELFTEST-TOTAL suites=N pass=N fail=M`；argv 解析移到所有 env 钩子之前，
    让「argv 显式覆盖 env」名副其实。**env 钩子一个都没动**。
  - `CMakeLists.txt`：CTest 新增 `engine.selftest_anim`（`--selftest` 必须输出
    `ANIM-TOTAL pass=[0-9]+ fail=0`）与 `engine.selftest_list`，把这条契约钉死。
- **为什么是根治**：契约不再是「某个脚本碰巧传了某个参数」，而是可枚举、可单独调用、
  可汇总、有 CI 断言的一等入口。下次谁再改 argv 校验，CTest 立刻红。
- **验收**：见 §5。

### 3.2 【已落地】L0/L1：测试基础设施三处（P-01 / P-14 / P-12）

`tools/run_regression.py`：
- **依赖探针**：开跑前检查当前 `sys.executable` 是否具备 `PIL` / `numpy`，打印版本；
  缺失直接 `ap.error` 退出（纯干跑 `--plan` / `--explain` / `--self-test` 不受限）。
  §3 那 160 例假红的根因从此在第 0 秒被拦住，而不是事后靠人分辨。
- **日志按执行段归档**：每例同时写 `LOG_DIR/<用例名>.log`（latest，兼容
  `round5_analyze.py` 等外部分析工具）和 `LOG_DIR/runs/<时间戳-pid>/<用例名>.log`
  （永不覆盖的事实源）。§10.4「复筛冲掉全量轮原始 FAIL 证据」不再发生。
- **`--all` 输出消歧**：明确打印「忽略影响分析与缓存，强制全量 N 例」，
  不再出现「关联用例 0 个」却实际跑 196 例的误导。

### 3.3 【方案 · P1】L3：从坐标盲点改为控件树 + 可见性前置（A2 根治）

`editor/InspectorPanel.cpp:424-431` 的注释其实已经写明根因：
`logRect` 报的是 `GetItemRectMin/Max` **未裁剪**坐标，控件滚出 `##insp_content` 子窗口后
照样有坐标，照中心点下去必然落到面板外。注释还说「验收脚本靠 `INS-PANEL` 判断锚点是不是
被滚出可视区」—— 但脚本并没有做这个判断。**这是引擎侧已经提供信息、自动化侧没消费**。

- **引擎侧（推荐，一次修掉所有脚本）**：
  1. `editor/DebugRects.h` 的 `logRect` 增一个可见性字段：用
     `ImGui::IsItemVisible()` / 当前 window 的 clip rect 求交，输出
     `INS-*-RECT ... VISIBLE=0/1 CLIPPED=<dx,dy>`。信息由引擎统一产生，
     20 个脚本不必各自实现几何判断。
  2. `editor/AgentCommands.cpp` 增加只读查询命令 `ui.rect(id)` / `ui.hitTest(id,x,y)`
     与写命令 `ui.ensureVisible(id)`（内部 `SetScrollHereY` 后再返回裁剪后矩形），
     让自动化按 ImGui ID 定位，而不是靠日志正则猜坐标。
  3. 产品侧顺手修 UX：Inspector 把 Mesh / Joint 这类排在很后面的段落默认折叠，
     或按实体类型把长段收纳 —— 真实用户同样要滚很远才能看到 Mesh 参数。
- **脚本侧**：抽一个公共 `click_anchor(name)` helper，前置断言
  `rect ⊂ INS-PANEL ∧ VISIBLE=1`，不满足先 `ui.ensureVisible` 再点；
  断言失败时输出结构化诊断（锚点矩形 / 面板矩形 / 滚动位置），
  而不是伪装成「没有 MESH-PARAMS 日志」。
- **验收**：`verify_mesh_params`、`verify_primitive_roundtrip`、`verify_camera_move` 的
  B2b/B7a 先转绿；再扩到 `joints / particles / content_browser / save_panel /
  material_import / multiselect / layout_drag`。
- **预期收益**：A2 放大器一次消掉 ≥12 个红，且**提高**了检出能力（真被裁掉的控件会明确报错）。

### 3.4 【方案 · P1】L2：Golden Image 工程化，而不是调低阈值（A4 根治）

**纪律：不要把 `>60` 改成 `>50`。** 那等于把安全网剪掉；§9 的证据表明功能本身是好的，
红在「判据没有表达设计意图」。逐例给替代判据：

| 用例 | 现状判据 | 建议的结构性判据 |
| --- | --- | --- |
| shadow_hardening | 混合带像素 `>60` | 用「峰值下降 30.3→14.0」+「接触硬化像素数 >0」+「水平带行数」三项组合，这些都是同组已 PASS 的真实证据 |
| render_queue | 绿占比 `>0.55` | 用「sortOrder 反向前后占比二元翻转」（`0.000 ↔ 0.534`）判定排序正确，占比阈值降为「显著 >0」 |
| toon_shading | toon std 比 default 高 15% | 用「Toon 与 Default 差异像素 = 100%」证明分支生效 + 「色阶数减少」验证卡通化，替代绝对 std 比较 |
| add_menu | 全屏平均像素差 `>0.5` | 用「实体数 +1」+「视口中心 ROI 局部差分」；1m 立方体只占约 20×20 px，全屏均值必然被背景摊薄（截图里立方体确实在正中） |
| camfx | B4 `n≥3000` | 与同脚本 B3 接受 `n(1.0)=1962` 的单调性判据统一，改为「随强度单调递增」而非绝对门槛 |
| taa | `<0.1%` | 改为「相对基线的变化落在亚像素噪声带内」+ 多次采样取中位数，避免卡在 0.127% 的噪声上沿 |
| viewport V3b | 逐位不变（差 49.185） | 天空/色调是**有意变更**的功能，应更新 golden baseline 并显式记录变更原因，而不是继续拿旧图比对 |

配套基建：
- 建立 `baseline/manifest.json`：设备 / 驱动 / DPI 缩放 / 色彩空间 / 随机种子 /
  源码 commit / 渲染分辨率，截图与判据都带这份指纹；指纹不匹配时输出
  `SKIP/基线不适用` 而不是 FAIL。
- 截图写进按轮归档目录（§3.2 的 `runs/<segment>/` 已铺好路），
  **不再写回被 git 跟踪的 `_venn_verify/e14/vp_*.png`**（§10.1 那 6 张）。
- 容差预算分档：逐位不变（确定性算子）/ 感知差分（光照后处理）/ 统计区间（粒子、TAA）。

### 3.5 【方案 · P1】L4：临时 profile 沙箱，让测试 hermetic（A3 根治）

- runner 每例分配 `%TEMP%/venn-regression/<runId>/<case>/`，
  启动时显式 `--project <sandbox> --scene <干净模板>`，**禁止恢复「最近场景」**；
  需要资产时从只读资源库软链/拷贝，用完即弃。
- `settings_layers` 的 `H1` 从「`render*.json` 不存在」改成「本轮是否新建/修改」；
  历史残留由 runner 在**受控白名单**下清理，不无差别删 `build/bin/config`。
- 管线缓存（P-16）默认落到沙箱，并对齐 `.gitignore`。
- **验收**：`menu_wiring` 的 `SELECT all n` 稳定为 1、`save_slots` 的 `sceneHash` 一致、
  `settings_layers` 的 H1 不再被 2026-10-17 的文件卡住。

### 3.6 【方案 · P2】DPI 与窗口几何归一

`launcher_display` 的 HiRes 客户区 **3840×2088** 正好是期望 1920×1080 的 2×，
三张截图尺寸不一致 —— 这不是分辨率 bug，是 **DPI awareness 未声明**：
进程被系统按物理像素缩放，而自动化按逻辑像素算坐标。

- 为 `Editor.exe` / `Launcher.exe` / `Game.exe` 声明 per-monitor DPI aware
  （manifest 或 `SetProcessDpiAwarenessContext`），或在启动参数里显式传缩放因子；
- 所有 `wait_rect` / 点击坐标统一走一个 `logical→physical` 换算 helper；
- 回归前置断言记录「窗口客户区尺寸 + DPI 缩放」，不匹配就 `SKIP/几何不适用`。

### 3.7 【方案 · P2】真候选复核清单（不要在定性前改判据）

下面这些**可能**是真功能问题，但也可能是判据/设计意图脱节。每一例都要
「单跑复筛 + 看画面/看数据 + 对照设计文档」三步，再决定改代码还是改判据：

| 用例 | 现象 | 建议的判别实验 |
| --- | --- | --- |
| `skin_capacity` | `ANIM-SKIN-CAP caps=[]`，但 jointBase 不重叠 / 无 OVERFLOW 两条 PASS | 检查 P3 蒙皮扩容的日志锚点是否还叫这个名字；可能是**观测点改名**而非功能缺失 |
| `package` B13 | 6 个地形/材质/贴图资源没进包，其余 G/J 组全 PASS | 对照资源引用图，确认是漏打包还是「按引用裁剪」的预期行为 |
| `anim_layers` | `Allow=spine2` 上下半身 0.00% | 确认 Allow 列表语义是「掩码」还是「根骨」，再对照骨架层级 |
| `procanim` / `char_preview` | 脚位移 0.079m / 起跳 0.70m | 检查是否固定时间步与重力参数被改过；这类数值必须有设计文档锚定 |
| `capsule_shape` / `brush_ring` | 直段 36 行 / 圆环 0 px | 先看渲染截图，判定是几何没画还是 ROI 取错 |
| `autorig` / `morph` / `expression` | R1 / VFMT 行 / 眨眼 count=1 | 单跑复筛排除计时抖动后，再查实现 |

### 3.8 【方案 · P2】重建增量分析（P-04）

`TRIGGERS` 是手工维护的字符串表，41 个文件未登记归属、缓存快照陈旧 ——
「改一个字节，影响分析说 0 个用例」（P-12）会让增量回归退化成全量。
建议改成：以构建图（`ninja -t deps` / 编译依赖）+ 内容哈希自动生成归属，
`--all` 时明确禁用影响分析（输出消歧本轮已修）。

### 3.9 【方案 · P2】结果分档与横切资源检查

- 把 runner 的判定从 `PASS/FAIL/SKIP/TIMEOUT` 扩成
  `PASS / FAIL / SKIP:环境 / SKIP:外部资产 / SKIP:平台 / INFRA:脚本异常 / TIMEOUT`。
  `rc=4` 无 `结果:` 行、Traceback、依赖缺失都归 INFRA，**不计入功能失败率**。
  这样 47 这个数字才有可比性。
- 补 Vulkan 资源生命周期横切检查：device 创建/销毁计数、VMA 分配快照、
  每例前后资源数对比，输出 `== 横切检查 ==` 段（本轮日志里这一段是缺的）。
- 对 `verify_water` 的 flaky 挂起（P-22）做 quarantine：单独分片、固定重试次数、
  记录窗口焦点 / 驱动信息，**不放宽超时**。

### 3.10 【方案 · P3】平台矩阵与体验

- `verify_shipping`：`make` → `shutil.which("make") or os.path.join(ROOT, "make.cmd")`，
  `run()` 的 `FileNotFoundError` 统一转成 `结果: SKIP: 缺少构建工具`（P-09）。
- `/tmp` 一律改 `tempfile.gettempdir()` 或工程外绝对路径（P-11）。
- 注释里的耗时基线动态化（P-03）；`Game.exe --selftest <suite>` 与
  `Editor.exe --selftest <suite>` 的 help 互相引用，避免再次出现「两个入口契约不同」。

### 3.11 【方案 · P2】构建增量性：别把 git describe 注入每个编译单元

**本次实测发现**（2026-11-17 编译验证时）：改 `CMakeLists.txt` 触发 CMake 重配后，
`ninja -C build VennEditor` 把 `engine/render/*.cpp`、`editor/*.cpp` 等**全部**重编。
检查 g++ 命令行可见：

```
-DVENN_BUILD_COMMIT=\"766caa9\" -DVENN_GIT_DESCRIBE=\"766caa9-dirty\"
```

这两个值作为全局编译定义出现在**每一个 TU** 上。于是任何一次提交、甚至工作树变
dirty，都会让所有 obj 的编译命令行变化 → 全量重编（Debug + `-g`，300+ 个大 TU，
十几分钟起步）再链接一个 469 MB 的 exe。

- **影响**：CI 每次提交都全量构建；本地改一行也要等十几分钟；
  「改完立刻跑针对性验证」这个反馈回路被破坏 —— 而快速反馈正是验证体系有没有用
  的前提。它也解释了为什么 P-08 这种入口契约问题能长期不被发现：验证太贵，就没人验。
- **改法**：configure 阶段生成 `build/generated/BuildInfo.cpp`，只让这**一个** TU
  带 git 宏并定义 `kVennBuildCommit` / `kVennGitDescribe`；其余 TU 只 `extern` 引用，
  编译命令行不再含易变的 commit 字符串。或者更彻底：把版本信息放运行时读取的
  资源文件，彻底移出编译定义。
- **验收**：只改 `editor/main.cpp` 后 `ninja -C build -n VennEditor` 应只列出
  **1 个编译 + 1 个链接**；跨提交构建应只重编 `BuildInfo.cpp`。
- **与验证体系的关系**：这是 §2 分层里 L0「毫秒级 / 秒级反馈」的构建侧前置条件，
  优先级应高于任何判据微调。

---

## 4 · 优先级：按「信号增益 / 成本」排，不按红的数量

| 序 | 事项 | 层 | 信号增益 | 成本 | 状态 |
| --- | --- | --- | --- | --- | --- |
| P0 | 自检入口一等公民 + CTest 契约锁 | L0 | **极高**：恢复 39 条自检，杜绝静默失效 | 低 | **本轮已落地** |
| P0 | 依赖探针 / 日志归档 / `--all` 消歧 | L0/L1 | 高：消除假红与证据丢失 | 低 | **本轮已落地** |
| P1 | 控件树 + 可见性前置（A2） | L3 | **极高**：一次覆盖 ≥12 例 | 中 | **引擎侧基础层已落地 §7**；脚本判据接入未做 |
| P1 | 临时 profile 沙箱（A3） | L4 | 高：约 3~5 例 + 消除基线漂移 | 中 | 方案 §3.5 |
| P1 | Golden Image 工程化（A4） | L2 | 高：约 10 例 + 保住检出能力 | 中高 | 方案 §3.4 |
| P1 | `BuildInfo.cpp`：git 描述移出全局编译定义 | 构建 | 高：恢复增量构建，让「改完立刻验」成为可能 | 低中 | 方案 §3.11（本次编译实测发现） |
| P2 | 12 个真候选单跑复筛 + 定性 | L0~L4 | 中：决定哪些要改引擎代码 | 中 | 方案 §3.7 |
| P2 | 结果分档 + 资源横切检查 | CI | 中：让失败率可比 | 低中 | 方案 §3.9 |
| P2 | DPI awareness / 平台 SKIP | L4 | 中：消除 2 例环境红 | 低中 | **Editor 侧 opt-in 已落地 §7**；Launcher/Game 与平台 SKIP 未做 |
| P3 | 增量分析重建 / 注释动态化 | CI | 低中 | 中高 | 方案 §3.8 / §3.10 |

**预期不是「把 FAIL 改成 PASS」，而是让每个 FAIL 都变成可行动信号**：
修完 A1~A4 后，剩下的红应该都落在 §3.7 的真候选清单里 —— 那才是引擎团队真正要花时间的地方。

---

## 5 · 本轮落地清单与验证

| 文件 | 改动 |
| --- | --- |
| `editor/EditorArgs.h` | 新增 `selftest` / `listSelftests` 字段；更正「211 个脚本不改一行」的历史措辞 |
| `editor/EditorArgs.cpp` | `--selftest[=<suite>]`（无值默认 `anim`）、`--list-selftests`、help 增补；兼容 `--selftest --frames N` 不误吃参数 |
| `editor/main.cpp` | 新增 15 套件注册表 + `all` 汇总 + `EDITOR-SELFTEST-TOTAL`；argv 解析前移到所有 env 钩子之前；env 钩子保持不动 |
| `CMakeLists.txt` | CTest 新增 `engine.selftest_anim` / `engine.selftest_list` 两条契约锁；`^--` 分支统一处理 argv 形态 |
| `tools/run_regression.py` | 依赖探针（P-01）、日志双写归档（P-14）、`--all` 消歧（P-12）、`--self-test` 新增 3 条纯函数断言 |
| `engine/ui2/Ui2SelfTest.cpp` | 负向样本 `"slider"` → `__venn_unknown_widget__` 哨兵名，并把「哨兵确实未知」并进断言；条目数不变 |

**验证命令与结果**：见 §5.1（编译与 CTest）、§5.2（工具侧自检）。

### 5.1 编译、自检入口与 CTest（全部实测）

**编译**：`ninja -C build -j 2 VennEditor` 两次，均 `BUILD_RC=0`、`error: 0`；
`build/bin/Editor.exe` 更新为 2026-11-17 01:07 / 01:11。
第一次因 CMake 重配 + `VENN_BUILD_COMMIT` 变化触发 416 步全量重编（见 §3.11），
`editor/main.cpp.obj` 在 `[403/416]` 成功编译；第二次只改一个 TU，11 步增量完成。

**修复前 / 修复后对照**（`round6_selftest/`）：

| 命令 | 修复前（旧 exe） | 修复后（新 exe） |
| --- | --- | --- |
| `Editor.exe --selftest` | **rc=2** `unknown argument '--selftest'` | **rc=0** `ANIM-TOTAL pass=615 fail=0` |
| 4 个动画脚本 A 组 | 39 条自检空转、5 例全红（§10.3） | **4/4 PASS**（29.3 / 26.6 / 25.6 / 15.3s） |
| `--list-selftests` | 无此入口 | rc=0，`EDITOR-SELFTEST-TOTAL suites=15` |
| `--selftest=all` | 无此入口 | **rc=0，`suites=15 pass=15 fail=0`** |
| `--selftest=ui2` | 无此入口 | rc=0，`UI2-TOTAL pass=132 fail=0` |
| `--selftest=bogus` | 未知参数 rc=2 | rc=2 且列出 15 个合法套件 |
| `ctest --test-dir build -R engine.selftest` | 未注册 | **2/2 Passed**（0.29s / 0.04s） |
| `ctest --test-dir build`（全量） | 6 条 | **8/8 Passed，0.64s** |

**`--selftest=all` 的额外收获（真实新发现）**：第一次汇总跑出 `14/15`，
`ui2` 套件单独复现 `UI2-TOTAL pass=131 fail=1`：
`uidoc_reject_unknown_type actual=accepted expected=rejected`。
根因是 `engine/ui2/Ui2SelfTest.cpp` 的负向样本写死 `"slider"`，后来
`UiWidgetType::Slider` 成了合法控件，断言从「验证拒绝未知类型」退化成
「验证接受合法类型」；而 `MYVK_UI2_TEST` 从没进过 CTest，所以这条红长期无人看见。
本轮换成保留前缀哨兵名 `__venn_unknown_widget__`，并把「哨兵本身确实未知」
并进同一条断言（条目数不变，不影响 `verify_ui2.py` 的行数校验），
重编后 `UI2-TOTAL pass=132 fail=0`、`--selftest=all` 15/15。

> 这正是把自检入口做成一等公民的价值：**可汇总运行**才能暴露
> 「单跑也红、但从没被注册进 CI」的孤立套件。CTest 8 条合计 0.64 秒，
> 是 §2 里 L0「秒级反馈」的第一个可用支点。

**针对性复跑 6 例**（`round6_gates.log`）：
`verify_engine_p0/p1/p2/p3` 4/4 PASS、`verify_ui_actions` **PASS**
（全量轮 #110 是 rc=6，`[A] fail=0` 那条包装层断言随 UI2 自检修复转绿）、
`verify_ui2` 仍 FAIL 1 项「词典里的每个非 ASCII 字符都在图集里」——
与本次改动无关，是字体图集覆盖的独立真候选，**未擅自修**。

**工具侧**：`--self-test` 38/38、`check_regression_map.py` PASS、
`check_feature_surface.py` PASS（仅 1 条既有诊断项警告）。

### 5.2 工具侧

```
run_regression.py --self-test                 → P13-RUNNER-TOTAL pass=38 fail=0
check_regression_map.py                     → 结果: PASS
check_feature_surface.py                   → 结果: PASS（50 个特性全部有 UI 面）
裸 python 调 probe_dependencies()           → 正确报出 PIL / numpy 双缺失
--all --plan                                → 「忽略影响分析与缓存，强制全量 196 例」
                                             实跑 134 / 合并 62 / 首例 #63
真实单跑 verify_engine_p0 / p2 / p3       → 3/3 PASS（旧 exe，静态契约部分）；
                                             探针打印 PIL 12.3.0 / numpy 2.5.4，
                                             归档落到 runs/20261117-004513-63784/
Editor.exe --selftest（修复前旧 exe）      → rc=2，unknown argument '--selftest'
                                             （round6_preselftest.txt，P-08 复现）
```

---

## 6 · 口径警告与明确没做的

- ⚠ **本轮改了 `editor/` 与 `engine/ui2/` 源码 → `WATCH_ROOTS` 内的 `src_digest` 变化**。
  `149/196` 是**改动前**那一轮的唯一权威结论；`_progress.json` 的旧指纹已不能与当前源码合并。
  这是正确行为（源码变了本来就该重新起轮），但必须如实说明，**不能拿旧数字冒充新代码的结论**。
- **没有重跑全量回归、没有续跑**：遵守既有纪律，全量只在用户明确授权时启动。
- **没有改任何 `verify_*.py` 判据、没有改 196 例 `DEFAULT` 清单、没有改引擎渲染/动画算法**。
  §3.3~§3.7 是设计，不是已实施；改判据会改变 196 例语义，需单独授权。
- **没有删除 `build/bin/config/render.json`**、没有动用户/构建产物；
  6 张被回归重写的 e14 基线截图此前已另存并恢复，本轮未再触碰。
- 47 例 FAIL 中只有 §9 的 12 例与 §10.4 的 3 例做过单跑复筛；
  其余是「全量轮一次实测 + 日志证据」，**不是定性结论**。

---

## 7 · P0 阶段落地：UI 架构三项（2026-11-17 第二轮）

用户指令 `先完成P0阶段任务`，指的是「现代专业游戏引擎视角的 UI / 面板布局改进」中的
P0 三项。这一轮的定位是**补抽象层，不是补功能**：引擎不缺面板、不缺拖拽，缺的是
「控件几何可查询」「布局树可持久化」「像素口径可归一」这三条基础设施契约。
**A2 / A4 的脚本判据治理不在 P0 范围内**，本节不声称 47 个红被消掉。

### 7.1 三条兼容纪律（动工前逐条核对）

1. `logRect` 日志**前缀逐字不变**：`TAG=(x,y)-(x2,y2) center=(cx,cy)` 仍是前导串，
   `VISIBLE / FULL / CLIPPED / WINDOW` 只追加在后面 —— `tools/launcher_kit.py` 的
   `RECT_RE`（`re.search`）与 196 例里所有 `wait_rect / last_rect` 一行都不用改。
2. 控件注册表**不受 `MYVK_LOG_RECTS` 门控**：只门控日志打印，不门控登记；
   否则手动会话里 `widget.rect` 查不到东西，命令就是摆设。
3. DPI **默认 opt-out**：`scale=1.0`，HiDPI 必须显式 `--dpi-aware` / `--dpi-scale`。
   196 例是绝对像素基线，默认改缩放等于一次性打断全部几何判据。
4. 不换 ImGui docking / viewports 分支，保留自研 `SplitLayout` 的确定性布局；
   布局存档 v2 → v3 **平滑迁移**，不整份作废。
5. 不改 CMake：`VENN_BUILD_COMMIT` 是注入每个 TU 的全局宏（§3.11），改一次 CMake
   就要全量重编 416 步。DPI 换算因此做成 header-only 的 `engine/core/Dpi.h`。

### 7.2 P0-① 控件几何契约（A2 的引擎侧基础层）

| 文件 | 改动 |
| --- | --- |
| `engine/ui/DebugRects.h` | 新增 `WidgetRect` / `WidgetRegistry`（rect、clip、visible、fullyVisible、clipped、window、order、frame）；`logRect` 追加可见性字段；`ensureVisible` 走「下一帧在绘制时消费的 pending」 |
| `editor/AgentCommands.cpp` | 新增 5 条只读命令：`ui.dpi` / `widget.list` / `widget.rect` / `widget.hitTest` / `widget.ensureVisible` |
| `tools/launcher_kit.py` | `RECT_META_RE` / `DPI_SCALE_RE` / `rect_meta()`；`click_anchor` 遇 `VISIBLE=0` 不再静默点空（先 `scroll_into_view`，失败则 `WIDGET-ENSURE-FAILED`）；`click / click_rect / click_in_panel` 接受 `dpi_scale` |

命名决策：用 `widget.*` 而非方案草稿里的 `ui.*` —— `EditorApp.cpp` 已有 ui2 控制台
命令 `ui.rect`，同名会造成语义混淆。命令表总数从 270 → **280**。

`ensureVisible` **不能在 Agent 的 stdin 线程里直接碰 ImGui**：请求到达时不在目标窗口
的 `Begin/End` 之间。实现是排队 pending，下一帧 `logRect` 绘制该锚点时消费并
`SetScrollFromPosY`；调用方随后用 `widget.rect` 复查 `VISIBLE=1`。

**修掉的一个真 bug**：前景 DrawList 上的分隔条锚点（`SPLIT-*`）打在 ImGui 默认窗口
`Debug##Default` 里，它的 `ClipRect` 不代表任何滚动容器。首轮验收实测
`SPLIT-0=(298,460)-(302,842) VISIBLE=0 CLIPPED=0,382 WINDOW=Debug##Default` ——
明明能点的分隔条被判成不可点，会误伤布局拖拽用例。`DebugRects.h` 现在识别
`implicitWindow`，对这类锚点把 clip 退化为整个 `DisplaySize` 客户区，
`ensureVisible` 也跳过它们（没有可滚的父容器）。

### 7.3 P0-② 布局树可变 + 工作区预设工程化

| 文件 | 改动 |
| --- | --- |
| `editor/EditorLayoutIO.h/.cpp` | `kFormatVersion 2 → 3`、`kMinCompatibleVersion=2`；`LayoutNodeState` + `LayoutState::tree[]` / `rootNode`；显式路径 IO 与默认路径的自动化守卫分离；`config/workspaces/<name>.json` 命名预设（含路径穿越校验） |
| `editor/SplitLayout.h/.cpp` | `exportTree() / importTree() / splitLeaf()`；`importTree` 校验下标严格递增、比例合法、槽位合法，**失败不改状态** |
| `editor/EditorApp.h/.cpp` | `load/saveEditorLayoutToDisk(pathOverride)`、4 个命名预设接口、`splitPane()`；v3 走 tree 导入/导出，v2 走 legacy split/slots；日志带 `src=tree|legacy` |
| `editor/AgentCommands.cpp` | 新增 `workspace.list / saveAs / apply / remove` 与 `layout.splitPane` |

`kLayoutSplitNodes=3` 从「树的上限」降级为「出厂树长度 / 旧 `split[]` 长度」。
`splitLeaf` 把非空叶子切成新节点，原面板留在新节点 A 侧、B 侧留空（`movePanel` 的后继位）。
`importTree` 的严格校验是为了防止坏存档把布局树改成环或悬空下标。

### 7.4 P0-③ DPI 全链路归一

| 文件 | 改动 |
| --- | --- |
| `engine/core/Dpi.h`（新建） | header-only：`dpiScale()` / `setDpiScale()` / `toPhysical()` / `toLogical()`，clamp 到 0.5~4.0，默认 1.0 |
| `editor/EditorArgs.h/.cpp` | `--dpi-aware`（`SetProcessDpiAwarenessContext` per-monitor v2）、`--dpi-scale <f>` |
| `editor/main.cpp` | `DPI-INIT` 日志，按参数设定 autoDetect / scale |
| `engine/ui/ImGuiManager.cpp` | `init()` 读 `glfwGetWindowContentScale`；字体图集按 `18 * dpiScale` 光栅化；`beginFrame()` 里 `FontGlobalScale = m_fontScale / dpiScale`（抵消物理像素放大，保持逻辑字号） |
| `tools/launcher_kit.py` | `dpi_scale_from_log()`；点击前 `logical → physical` 一次换算 |

**本轮 DPI 的边界（重要，别按「完整 HiDPI 适配」理解）**：归一的是**坐标口径**
（日志坐标 / 点击换算 / 字体图集的光栅化密度），**没有让 UI 尺寸随 scale 放大** ——
`SplitLayout` 的面板常量、ImGui `Style::ScaleAllSizes`、写死的窗口与控件尺寸
都保持逻辑像素原值。所以 `--dpi-scale 1.5` 下字体图集是 27px、但布局大小不变，
自动化锚点仍按同一套逻辑坐标工作。这是刻意的取舍：P0 要解决的是 §3.6 那类
「3840×2088 被当成 1920×1080」的口径错位，不是重做 HiDPI 视觉适配；
后者会改动 196 例的全部几何基线，属 A4 / P2 范畴。任务卡里写的
「布局常量乘 `dpiScale` / `ScaleAllSizes`」**本轮未实施**，如实列出。

### 7.5 验收（全部实测，专项脚本在工程外 `_venn_verify/_regression/`）

两段式建模：`--batch` 在**首帧**把所有请求一次执行完就发 bye 退出，此时控件还没绘制，
`widget.*` 必然 `UNAVAILABLE`；所以 batch 只验命令面 / 布局树 / DPI，控件几何放到
`--agent` **常驻 stdio 会话**里等注册表填充后再查（与 `verify_engine_p0.py` B 组同源）。
首轮 `P0-LANDED-TOTAL pass=11 fail=6` 全部来自这个建模错误 + 两处脚本写法：
响应字段是 `correlationId` 不是 `id`；Write + NotUndoable 命令要顶层 `"force": true`。
**引擎行为在这三处都是正确的**，不是功能缺陷。

| 验证 | 结果 |
| --- | --- |
| `verify_p0_landed.py` 专项 | **`P0-LANDED-TOTAL pass=24 fail=0`** |
| 编译 | `BUILD_RC=0`，54 步，`error: 0`（`build_p0_20261117b.log`） |
| CTest | `100% tests passed out of 8` |
| `Editor.exe --selftest=all` | `suites=15 pass=15 fail=0`；内含 `LAYOUT-TOTAL pass=113 fail=0` |
| 工具三件套 | `--self-test` 38/38；`check_regression_map.py` PASS；`check_feature_surface.py` PASS |
| 控件注册表 | 常驻会话 frame=5 时 105 个控件；`MENU-FILE` rect `[5,3,53,32]` / clip `[0,0,1600,34]` / `VISIBLE=1` |
| hitTest | 中心点 `hit=true reason=hit`；`(-500,-500)` → `hit=false reason=point outside clip rect` |
| 可见性误判修复 | 5 条 `SPLIT-*` 全部 `VISIBLE=1` |
| 旧 `RECT_RE` 兼容 | 187 行带新字段的锚点，**0 行不匹配** |
| 可变树 | `LAYOUT-SPLIT ... result=3 nodes=4`；`p0_split.json version=3 nodes=4`，`b=[1,2,3,-1]`；`LAYOUT-TREE applied nodes=4 root=0` |
| v2 迁移 | `LAYOUT-LOAD ... src=legacy`，不再因版本不符整份作废 |
| DPI | 默认 `scale=1.0`；`--dpi-scale 1.0/1.5/2.0` 三档生效；`--dpi-scale 9` 明确 `rc=2` |
| DPI opt-in | `--dpi-aware` → `DPI-INIT aware=1 autoDetect=1`，本机 content scale 1.5 → `DPI-SCALE scale=1.50 fontPx=27px`；`--dpi-aware --dpi-scale 1.5` → `autoDetect=0 explicit=1`，显式值覆盖自动探测 |
| UI 用例定点复筛 | **8/9 PASS**：`camera_move / camera_preview / launcher_code / launcher_create / launcher_open / quality_presets / inspector_tabs / layout_drag` 全绿；`mesh_params` 仍 FAIL（§9.4 R1 既有红） |

### 7.6 明确没做的（口径）

- **没有改任何 `verify_*.py` 判据、没有改 196 例 `DEFAULT` 清单、没有改渲染/动画算法**；
  A2 的「20 个脚本各自前置断言」、A4 的 Golden Image 工程化仍只是 §3.3 / §3.4 的方案。
- `Launcher.exe` / `Game.exe` 的 DPI awareness 未做；`--dpi-aware` 只在本机
  （系统缩放 150%、非外接 HiDPI 显示器）验证了参数链路与字体图集换算，
  **没有做跨显示器 DPI 切换的实机视觉验证**。
- ⚠ **日志口径细节（已知，未改）**：`DPI-INIT` 里的 `scale=` 是**命令行初值**，
  autoDetect 模式下随后会被 `glfwGetWindowContentScale` 覆盖，所以同一进程里
  可能出现 `DPI-INIT ... scale=1.00` 紧接 `DPI-SCALE scale=1.50`。
  **权威值看 `DPI-SCALE` 日志或 `ui.dpi` 命令**。本轮没有为这个诊断字段再改一次
  `main.cpp`（避免最后一行改动让已验证的二进制失效），留作 P1 小改进。
- 浮动面板（`imgui.ini`）、窗口几何（`editor_window.ini`）、偏好（`editor_prefs.json`）
  仍是三套独立持久化，**没有合成单一布局模型**；完整 docking / viewports 抽象未做。
- **没有跑全量 `--all`**，也没有续跑：既有纪律是全量只在用户明确授权时启动。
  `149/196` 仍是**改动前**那一轮的唯一权威结论；本轮改了 `editor/`、`engine/ui/`、
  `engine/core/` 与 `tools/`，`src_digest` 已变化，旧 `_progress.json` 不能与当前源码合并。
- 47 例 FAIL 中只有 §9 的 12 例、§10.4 的 3 例做过单跑复筛；本轮只补了 P0 影响面的
  定点复筛，**不是全量结论**。

---

## 8 · P1 阶段落地：UI 架构三项（2026-11-17 第三轮）

> 主交付：`docs/ui_arch_p1_delivery_2026-11-17.md`；回归口径与逐例定性：
> `docs/full_regression_report_2026-11-13.md` §13。本节只做指针，避免两份文档结论漂移。
> ⚠ 这里是**UI 架构 P1**，不是本文 §4 的**回归改进 P1（A2/A3/A4）**；后者仍未实施。

- **P1-① 组件/字段元数据表 SSOT**：新增 `engine/ecs/ComponentSchema.h`
  （47 组件 / 20 分区 / 6 个 `component.set` 可写字段），`AgentCommands.cpp` 的
  `hasComponent/addComponent/component.set` 与 `InspectorPanel.cpp` 的
  `sectionKeywords/podKindOf/resetSection` 全部改为表派生；新增
  `tools/check_component_schema.py` 静态闸门（29 项，秒级、不跑 GUI）。
  诚实边界：新增组件的 4 处**行为实现**（struct / 绘制函数体 / 序列化 / i18n）仍需手写。
- **P1-② Settings Registry**：新增 `editor/SettingsRegistry.h`，
  `Default → Project → User → Workspace → CommandLine` 五层覆盖；
  `--profile <dir>` 把 `layout.json / prefs.json / window.ini / imgui.ini` 收进单一目录，
  `--set k=v` / `--size WxH` 进命令行层。**默认 opt-in**，没有 profile 时旧 CWD 路径逐位不变。
- **P1-③ 密度与导航**：折叠状态持久化（`MYVK_EDITOR_INSP_PERSIST`）、
  命令面板投影 49 条 `agent.*`（`MYVK_EDITOR_CMDPAL_ALL`）、
  命令命中列表与 ContentBrowser 列表视图接 `ImGuiListClipper`（`MYVK_EDITOR_VIRTUALIZE`）。
  三项均 opt-in；Hierarchy 递归树虚拟化顺延（会改变 `HIER-ROW <i>` 行号语义）。
- **验收**：专项 `P1-UI-TOTAL 34/34`、静态闸门 29 项、纯 CPU 自检
  `SCHEMA 21/0` / `SETTINGS 11/0` / `--selftest=all 17/17`、CTest `8/8`、`BUILD_RC=0`。
  影响面 17 例定点复筛 **11/17 PASS**：5 条与 196 例基线逐字一致的既有红
  （`layout_drag` D1 / `content_browser` / `viewport` V3b / `mesh_params` R1 / `ui2`），
  1 条本轮自引入的 P-26（`verify_engine_p0` C/⑤ 登记表漏登）修复后单跑转绿 → 等价 12/17，
  **没有「基线 PASS → 本轮 FAIL」的用例**。
- **没做的**：A2/A3/A4、§3.11 构建增量性仍未动；UI 架构 P2 已于后续交付（见 §9）；
  **没有跑全量 `--all`、没有续跑**，`149/196` 仍是改动前那轮的唯一权威结论，
  旧 `_progress.json` 指纹已不能与当前源码合并。

---

## 9 · P2 阶段落地：UI 架构五项（2026-11-17 第四轮）

> 主交付：`docs/ui_arch_p2_delivery_2026-11-17.md`；回归口径：
> `docs/full_regression_report_2026-11-13.md` §14。
> ⚠ 这里是 **UI 架构 P2**，不是本文 §4 的回归改进 P2（真候选复筛 / 结果分档 / DPI 平台 SKIP）。

- **① 度量 token 化**：`engine/ui/UiMetrics.h` 收拢旧 `applyBaseMetrics()` 写死值，
  `ImGuiTheme.cpp` 改表驱动；Default 档 13 个数字由自检钉死，
  三档密度 opt-in（`MYVK_EDITOR_UI_DENSITY`），**默认零视觉变化**。
- **② 字体与本地化闭环**：重生成 SDF 图集 **1328 → 1341 字形**，修掉
  `verify_ui2`（「缺 13 字」）这条基线真红；新增秒级静态闸门
  `tools/check_font_coverage.py`（15/15），把「词典 ⊆ 图集」从事后 GUI 断言前移到 CI。
- **③ 多显示器 viewports**：编译实测**当前 ImGui 分支没有多视口 API**；
  按 P0「不换 docking 分支」纪律，交付配置层 + 能力探测 + 如实报告
  （`VPORT-UNSUPPORTED`），不硬接不存在的符号，默认零变化。
- **④ Tab 序与焦点环**：`engine/ui/UiFocusOrder.h` 提供登记 / 排序 / 环形遍历数据层，
  默认禁用、保持 ImGui 声明序；UI2 既有 `UI2-FOCUS` 判据一行未动。
  逐面板 Tab 拦截顺延。
- **⑤ 对比度 ≥4.5**：`engine/ui/UiContrast.h` 实现 WCAG 2.1 公式与全主题测量，
  独立输出 `CONTRAST-*`（不并入 `THEME-TOTAL`）。**不改任何颜色**，
  19 处低对比只报告（`low=19`），整改需连带重算像素基线。
- **验收**：专项 `P2-UI-TOTAL 42/42`、字形闸门 15/15、`Game.exe --selftest theme`
  五组全绿、`Editor --selftest=all 17/17`、CTest `8/8`、`BUILD_RC=0`、
  `verify_ui2` 由红转绿、`verify_theme_anime` PASS；工具闸门全 PASS。
- **没做的**：多视口渲染（需换 ImGui 分支）、逐面板焦点环、多页图集、
  19 处低对比整改、A2/A3/A4 与构建增量性；**没有跑全量 `--all`**。

---

## 附 · 证据索引

| 用途 | 路径 |
| --- | --- |
| 完整轮唯一事实源 | `docs/full_regression_report_2026-11-13.md`（§9 复筛 / §10 最终结论） |
| 三段续跑 stdout | `E:/code/cpp/_venn_verify/_regression/round5_stdout_2026-11-14.log` |
| 逐例结论表 | `E:/code/cpp/_venn_verify/_regression/round5_summary.md` |
| 12 例单跑复筛日志 | `E:/code/cpp/_venn_verify/_regression/round4_logs/` |
| R1 坐标诊断 | `round4_logs/diag_mesh_params.py` / `.out` / `_round4_mesh_diag.png` |
| 断点进度（改动前指纹） | `E:/code/cpp/_venn_verify/_regression/_progress.json`（196 条） |
| P0 专项验收脚本（工程外） | `E:/code/cpp/_venn_verify/_regression/verify_p0_landed.py`（两段式：batch + `--agent` 常驻会话） |
| P0 验收输出 / batch / 会话日志 | `_regression/verify_p0_run2.log` / `p0_batch_stdout.log` / `p0_session_stdout.log` |
| P0 重编日志 | `_regression/build_p0_20261117b.log`（54 步，`BUILD_RC=0`） |
| P0 影响面定点复筛 | `_regression/p0_spotcheck.log`、`_regression/runs/20261117-020831-9080/` |
| **UI 架构 P1 交付文档** | `docs/ui_arch_p1_delivery_2026-11-17.md` |
| P1 专项验收 / 输出 | `tools/verify_p1_ui_arch.py` / `_regression/verify_p1_ui_arch.log` |
| P1 静态覆盖闸门 | `tools/check_component_schema.py` |
| P1 重编日志 | `_regression/build_p1_20261117*.log`（末次 `...g.log`） |
| P1 影响面定点复筛（两轮） | `_regression/p1_spotcheck.log`（与重编并发，9/17）/ `_regression/p1_spotcheck2.log`（重编后，11/17） |
| P1 回归口径与 P-26 卡片 | `docs/full_regression_report_2026-11-13.md` §13 |
| P1 修复后 `engine_p0` 单跑 | `_regression/runs/20261117-032636-37508/verify_engine_p0.log` |
| **UI 架构 P2 交付文档** | `docs/ui_arch_p2_delivery_2026-11-17.md` |
| P2 专项验收 / 输出 | `tools/verify_p2_ui_arch.py` / `_regression/p2_verify.log` |
| P2 字形覆盖闸门 | `tools/check_font_coverage.py` |
| P2 主题自检 / 编译 | `_regression/p2_theme_selftest.log` / `build_p2_20261117b.log` / `build_p2_all_targets.log` |
| P2 `verify_ui2` 修复前后 | `_regression/p2_ui2_after_font.log` / `p2_ui2_after_sync.log` |
| P2 影响面定点复筛 | `_regression/p2_spotcheck.log` |
