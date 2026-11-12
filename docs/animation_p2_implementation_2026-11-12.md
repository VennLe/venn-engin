# 动画平台 P2 施工记录 · 工业能力 + 调试

> 2026-11-12 · 对应设计：`docs/animation_platform_blueprint.md` §5 的 P2 行
> 性质：**施工记录**。设计文档按自身约定不追更，实现与设计的取舍以本文为准。
> 前置：`docs/animation_p1_implementation_2026-11-10.md`（P1 已交付，commit `f9a3b07`）。

---

## 0 · 一句话结论

P1 给出的「可组合图」上补齐了动作游戏的及格线能力：Montage+Slot、Additive、
Inertialization、Motion Warping / Distance Matching / Stride Warping、FABRIK /
Foot IK 共八类节点，以及 AnimGraph Debugger / 姿势快照 / Rewind 回放。
**三条判据全部实测通过**：每个能力配了数值自检与端到端 `verify_*`；
调试器读的权重就是求值器写进 `AnimNodeResult.weight` 的那一份，不是面板另算；
一次性动作叠在 locomotion 上，结束帧逐位回到基线。

继续坚持 P1 的 opt-in 纪律：老场景 `graphPath` 为空时完全不进图分支；
老图里没有 P2 节点时逐位不变；所有 P2 节点在权重 0 / 目标向量为零时逐位透传；
调试采集默认关闭，`ANIM-P2` 一行都不打。按用户 11-10 的约定，
**本轮没有启动 `run_regression.py --all`**。

---

## 1 · 做了什么（按数据流向）

```
 纯数学层（无状态 / 无 Vulkan 依赖）        图节点（拓扑序 = nodes[] 下标序）
──────────────────────────────────────────────────────────────────────────────
 MotionWarp.{h,cpp}                         montageSlot   additive
   warpStrideRateFor()  ← 复用 StrideMatch   inertialBlend motionWarp
   inertialDecay()                          strideWarp    fabrikIk
   warpRootTranslation()                    footIk        poseSnapshot
   distanceMatchTime()                      sequence 增加 rateParam
 FabrikIK.{h,cpp}                          （全部支持 .animgraph.json 读写）
   solveFabrik()         固定 8 次迭代       │
   applyFabrikChain()    weight=0 短路       │ 每节点写 AnimNodeResult
                                             │   .weight / .detail / .note
                                             v
 AnimatorComponent                       AnimGraphDebug（求值器输出端口）
   graphPath / graphParams                 NodeTrace[] / poseDigest / snapshot
   graphTriggers（一次性，消费即清空）        │
   + MYVK_ANIM_P2_{DEBUG,TRIGGER,PARAM}     ├── AnimGraphRecorder：环形 240 帧
                                             │   录参数 + POD 播放头 + 摘要
                                             v
 AnimatorSystem::tick                    AnimGraphDebuggerPanel
   consumePending(inst) → 合并参数           节点权重 / 姿势摘要 / 快照 /
   → evaluate(..., dbgPtr)                   Rewind 帧列表 + Replay frame
   → 后续 P0 / NLA / layers / 表演层 /      （按钮与 MYVK_EDITOR_ANIMDBG_SCRIPT
      约束 / 根运动照常叠加                   共用 doReplay → replayRecordedFrame）
```

### 1.1 新文件

| 文件 | 职责 |
|---|---|
| `engine/animation/MotionWarp.{h,cpp}` | 三个能力共用的**唯一一份**缩放数学：`warpStrideRateFor()` 直接调既有 `StrideMatch::strideRateFor`，不抄第二份除法；`inertialDecay()` 半衰期衰减；`warpRootTranslation()` 把根位移扭到目标点；`distanceMatchTime()` 在 `(time, distance)` 表里插值找播放头。退化输入（零向量 / 空表 / weight=0）全部在入口短路。 |
| `engine/animation/FabrikIK.{h,cpp}` | 三骨以上链的 FABRIK。`solveFabrik()` 固定迭代上限 8 + 固定容差，**不按收敛路径动态改次数**，保证同输入逐位确定；`applyFabrikChain()` 把解写回 `pose.rotation`，`weight=0` 提前返回。chain 必须连续父子链，不满足直接拒绝，不做按名猜祖先的隐式修补。 |
| `engine/animation/AnimGraphDebug.{h,cpp}` | `AnimGraphDebug::NodeTrace`（name/kind/weight/detail/note）、`poseDigestOf()` FNV-1a、`RewindFrame` / `RewindNodeState`（POD 播放头，避免头文件循环包含）、`AnimGraphRecorder` 环形缓冲，以及 `hasPoseState()` / `exactReplay` 语义。 |
| `editor/AnimGraphDebuggerPanel.{h,cpp}` | 浮动调试面板：capture 开关、十条节点权重行、姿势摘要、IK 目标、快照、Rewind 帧列表、`Replay frame`。五个 `DBG-*` 矩形锚点。 |
| `assets/graphs/P2_Industrial.animgraph.json` | 10 节点出厂演示图，覆盖八类 P2 节点。全部参数默认 0 / 零向量，注入参数或 trigger 才生效。 |
| `tools/verify_p2_animation.py` | **80 条**端到端断言，A/B/C/D 四组，13 个真编辑器进程。 |
| `docs/animation_p2_implementation_2026-11-12.md` | 本文。 |

### 1.2 接线改动

| 文件 | 改动 |
|---|---|
| `engine/animation/AnimGraph.{h,cpp}` | 新增 8 类节点 + `sequence.rateParam`；JSON 往返支持 `defaultVec3` / `vec3` 参数；`evaluate` 的 `AnimGraphDebug*` 输出端口做实；`AnimGraphInstance::pending` 承载「节点写给下一帧」的 `StrideRate` / `MatchTime`，`consumePending()` 在求值前合并，本帧 `ctx.params` 保持只读。 |
| `engine/ecs/Components.h` / `engine/scene/SceneSerializer.cpp` | `AnimatorComponent::graphTriggers` 一次性事件；只在非空时写盘，老场景不新增键。 |
| `engine/animation/AnimatorSystem.{h,cpp}` | `setDebugCapture()` / `lastGraphDebug()` / `recorder()` / `replayRecordedFrame()` / `setGraphVec3()`；解析三个自动化环境变量；图分支灌参数与 trigger 并在求值后清空；调试打开时录制 Rewind 帧；汇总区仅在 `m_debugCapture && m_lastGraphs > 0` 时打 `ANIM-P2`。 |
| `editor/EditorApp.{h,cpp}` / `editor/PanelRegistry.h` | 面板表新增 `"animdebugger"`（Debug 组），`kMaxPanels` 48 → 56 一次留够余量；选中实体 id 喂给面板。 |
| `engine/i18n/ZhTable.cpp` | 20 个调试面板词条的中文翻译。 |
| `engine/animation/AnimationSelfTest.cpp` | 38 条 `p2_*` 断言；`ANIM-TOTAL` 从 P1 的 538 长到 **576 / 0**。 |
| `tools/run_regression.py` / `tools/check_regression_map.py` | DEFAULT 末尾登记 `verify_p2_animation`；TRIGGERS 登记 12 条 glob；`AnimatorSystem.cpp → 三层顺序` 的期望集合同步加一条。 |

### 1.3 自动化钩子（与 UI 共用同一条路，不是验收旁路）

| 环境变量 | 作用 |
|---|---|
| `MYVK_ANIM_P2_DEBUG=1` | 打开调试采集与 `ANIM-P2` 日志；默认关闭。 |
| `MYVK_ANIM_P2_TRIGGER="Attack@30,Snapshot@60"` | 在指定帧插一次性 trigger，与组件的 `graphTriggers` 走同一个 `inst.params.triggers`。 |
| `MYVK_ANIM_P2_PARAM="WarpTarget=0,0,1;IKWeight=1"` | 注入 vec3 / float 图参数。 |
| `MYVK_EDITOR_ANIMDBG_SCRIPT="replay:1"` | **本轮补的缺口**：调 `doReplay()`，与面板 `Replay frame` 按钮共用 `AnimatorSystem::replayRecordedFrame()`。之前 Rewind 只有数值自检、没有真进程证据。 |

---

## 2 · 验收判据逐条对账

| 设计文档判据 | 实测证据 |
|---|---|
| 每个能力配数值自检 | 38 条 `p2_*`，`ANIM-TOTAL pass=576 fail=0`。含 `p2_all_nodes_disabled_bitwise`（全关时 `memcmp` 逐位等于老图）、`p2_montage_returns_to_base_bitwise`、`p2_rewind_exact_digest`、`p2_fabrik_deterministic`、`p2_debug_weight_from_evaluator`、`p2_scene_json_triggers`、`p2_json_roundtrip_all_nodes`。 |
| 端到端 `verify_*` | `tools/verify_p2_animation.py` → **80 PASS / 0 FAIL**；`run_regression.py p2_animation --no-cache` → `1/1 通过`（23.6 s）。 |
| 调试器读的权重与求值器输出一致 | 结构上由 `NodeTrace` 直接取 `AnimNodeResult.weight/detail/note` 保证。B/⑦ 把 `AdditiveLayer=0.8` / `Fabrik=1.0` / `FootIK=0.5` 注入后，日志里的权重逐字等于注入值；B/⑧ `Warp=2.000` 是节点自报的 scale，不是面板反算。 |
| 一次性动作叠在 locomotion 上不破相 | C/③ 触发帧与结束帧的 `ANIM-P0-POSE` 摘要逐位等于未触发基线；C/④ `AttackSlot=0.000` 证明淡入从 0 开始、不跳变；C/② `f=61 snapshot=(none)` 证明 trigger 不重播。 |
| 不回退 | B/① 老场景无 `ANIM-P0` / `ANIM-P1` / `ANIM-P2` / `ANIM-GRAPH-LOAD` 任何一行；B/④ 采集开关不改变求值结果（逐位）；B/⑪ 坏图逐位回到老链基线且有诊断；B/③ 不设 `DEBUG` 时一行 `ANIM-P2` 都不多。 |

另补三块外围证据：`check_regression_map.py` → **PASS**（含 [G] 报告契约，新脚本的收尾行被 `OK_RE` 认得）；
`verify_i18n_coverage.py` → **PASS**（20 个新词条无缺失）；13 个进程日志全部无
`VUID-` / `[ERROR]` / assert。

---

## 3 · 本轮真实修掉的问题

1. **Rewind 只有数值自检、没有端到端证据**。原实现里 `Replay frame` 是唯一入口，
   没有自动化注入点。补 `MYVK_EDITOR_ANIMDBG_SCRIPT=replay:<frame>`，把按钮逻辑
   抽成 `auto doReplay = ...` 后由脚本钩子与 `ImGui::Button` 共同调用；
   A 组加静态断言钉住「只有一个 `replayRecordedFrame` 调用点、只有一条
   `ANIM-P2-REWIND` 日志」，防止验收旁路。
2. **`ANIM-P2` 日志正则按数字下标取值越界**。这行有 9 个捕获组，脚本第一版
   按 10 个写，`snapshot` / `traces` 错位。改成命名捕获组
   `(?P<frame>...)`，全文改用 `r["digest"]` 这类字典访问。
3. **A 组静态契约把注释里的函数名也算进 `count`**。改成只数真实调用点，
   并让 `--only c` 在缺 B 组基线时直接报一条明确的前置失败，而不是拿空列表
   取下标炸掉。
4. **C 组依赖 B 组的基线字典**，单独跑 `--only c` 会 KeyError。加前置保护。

---

## 4 · 关键取舍（为什么这么做）

1. **不改写求值顺序**。P2 节点只挂进 P1 已有的图分支，之后 P0 / NLA / layers /
   表演层 / 约束 / 根运动照常叠加。图分支失败时回落老链，渲染侧 SSBO 一行没动。
2. **数学层单独成文件，不塞进节点**。三个 Warp 能力本质是同一类「实测位移
   ÷ clip 位移 → 缩放」运算；散在三个节点里会出现三份略有差异的除法，症状是
   「走路还行、起停脚滑一下」，而且没有断言能抓到。
3. **Stepping rate 不重写**。`warpStrideRateFor()` 只是给既有
   `StrideMatch::strideRateFor` 一个图节点入口和默认夹范围。
4. **FABRIK 固定迭代次数**。老场景的回归断言是 memcmp 级，按收敛路径动态改
   次数会让基线漂掉。两骨链仍走 `TwoBoneIK` 的闭式解，FABRIK 只管三骨以上。
5. **调试数据是求值器副产物，不是面板重算**。面板另算一份权重迟早会和真实
   求值分叉；`AnimGraphDebug*` 为空时 `evaluate` 只多一次 `if (debug)`。
6. **Rewind 是「拿录制参数 + POD 播放头重跑求值器」，不是画一条假轨迹**。
   `hasPoseState()` 为真的图（含 `poseSnapshot` 这种持有内部 `Pose` 的节点）
   会把 `exactReplay` 置 false，明确不承诺逐位复现；D 组用一张 5 节点无内部
   状态夹具图验 `digest` 逐位相等。
7. **trigger 是一次性事件，不是状态**。`AnimatorSystem::tick` 灌进
   `inst.params.triggers` 后立即清空组件，`evaluate` 后再清 inst，避免 Montage /
   Snapshot 每帧重播。

---

## 5 · 复现命令

```bash
cd /e/code/cpp/venn-engin
ninja -C build

# 数值自检
MYVK_ANIM_TEST=1 MYVK_NO_WINDOW_SAVE=1 ./build/bin/Editor.exe --selftest \
  | grep -E 'ANIM-TOTAL|ANIM-TEST p2_'

# 端到端（13 个真进程，约 30 s）
python tools/verify_p2_animation.py --keep --dump ../_venn_verify/p2_all.log

# 回归登记链路（单用例，不是全量）
python tools/run_regression.py p2_animation --no-cache

# 影响分析 + 中文化覆盖
python tools/check_regression_map.py
python tools/verify_i18n_coverage.py
```

日志锚点：`ANIM-GRAPH-LOAD`（图加载）、`ANIM-P1`（图求值汇总）、
`ANIM-P2`（调试采集汇总，含 `digest` / `joints` / `snapshot` / 10 条 `traces`）、
`ANIM-P2-REWIND`（重放结果）、`ANIM-P0-POSE`（jointMatrices 逐位摘要）、
`DBG-CAPTURE` / `DBG-NODE` / `DBG-IKTARGET` / `DBG-REWIND` / `DBG-REPLAY`
（面板矩形）。

---

## 6 · P1 三条历史边界在 P2 的实际状态（不粉饰）

| 边界 | P2 状态 | 说明 |
|---|---|---|
| 8 向动画只接 `_Fwd` | ◐ **能力早已齐，默认玩家仍未切** | P2 没动 `assets/game.json`。切默认会影响所有既有场景的像素基线，需要连同 `MF_*` 全套一起验，属独立一轮。 |
| `weapon_` 前缀硬编码 | ◐ **仍只关了运行时** | P2 没有给 `AssetC` 加读 `.bonemap.json` 的参数。`assetio/Ingest.cpp` 离线路径仍是前缀判断。 |
| retarget 不搬几何（伞悬浮） | ❌ **仍未关闭** | `BoneMap::attachments` 仍无消费方。P2 的 IK 只改姿势不搬顶点，这不是同一个问题；要关得同步改写源权重与源动画轨道，或在渲染侧做 socket 驱动偏移。顺延 P3。 |

另外两条同样未变：`MM_Fall_Loop` / `MM_Land` 还没进 HSM；`toon` 着色模型差异
属渲染侧，不在动画平台范围内。

---

## 7 · 已知边界 / 留给 P3

1. **没有可视化节点画布**。P2 的调试面板是「只读观测」，不是编辑器。
   改图仍然是「改 `.animgraph.json` → mtime 热重载」，美术要拖节点连线仍需
   `AnimatorGraphPanel` 升级。
2. **Rewind 不承诺含内部 `Pose` 状态的图逐位复现**（见 §4.6）。要覆盖
   Montage / Snapshot 的回放，得把内部姿势也录进环形帧，内存代价不小。
3. **`RetargetSource` 每次 `sample` 重构造 `RetargetFrame`**（P1 遗留）。
   上百角色要做骨架级 `dstToSrc` 缓存，与 P3 并行求值一起做。
4. **`blendSpace2D` 仍要求样本 clip 在目标骨架里存在**；「源包直接喂混合空间」
   的 `sourceClip` 回退分支没做。
5. **全量回归证据缺口仍在**。按用户 11-10 的明确要求，P0/P1/P2 三轮都没有
   补跑 `run_regression.py --all`；P0 轮次停在 `56/189`，且当时有 12 项红
   未复核。下次启动全量回归前应先处理这 12 项，再带上
   `verify_p0_authoring` / `verify_p1_animgraph` / `verify_p2_animation`。
6. **`ANIM-P0-POSE` / `ANIM-P1-*` / `ANIM-P2` 是验收锚点**，默认关闭或只在
   接线时打，不要拿来做生产埋点。
