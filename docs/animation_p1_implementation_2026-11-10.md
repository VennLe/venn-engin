# 动画平台 P1 施工记录 · 可组合求值图 + 骨架契约 + 运行时重定向

> 2026-11-10 · 对应设计：`docs/animation_platform_blueprint.md` §5 的 P1 行
> 性质：**施工记录**。设计文档按自身约定不追更，实现与设计的取舍以本文为准。
> 前置：`docs/animation_p0_implementation_2026-11-10.md`（P0 已交付，commit `17418f1`）。

---

## 0 · 一句话结论

动画求值从「`AnimatorSystem.cpp` 里写死的九段 `if`」旁边多出一条**可组合图路径**，
骨架从「硬编码 35 骨表 + 每角色烤一套 clip」旁边多出一层**骨架契约**，
UE 源包从「只能离线烘焙」变成「运行时也能重定向」。**所有新路径都是 opt-in**：
老场景 `graphPath` 为空时连 `graphFor()` 都不调，逐位不变。

五条判据里 ①②③④ 全部实测通过；⑤ 的三条历史边界按 §5 如实记账：一条关闭、
一条只关了运行时尚差离线、一条没关（顺延 P2）。按用户 11-10 的约定，
**本轮没有启动 `run_regression.py --all`**；跑的是 P1 自己的单用例验收。

---

## 1 · 做了什么（按数据流向）

```
 资产（不可变，可按路径共享）              每实体状态                 求值
──────────────────────────────────────────────────────────────────────────────
 .animgraph.json ── AnimGraph ────────┐
   nodes[] = 拓扑序（inputs 下标 < 自己）
   parameters[] = 默认值              ├── AnimatorSystem::graphFor()
 .bonemap.json  ── BoneMap           │      · 键 = graphPath + boneMapPath
 .retarget.json ── RetargetProfile   │      · 图 / profile / bonemap 三个 mtime
 ue_clips.json  ── RetargetSource ───┘      · 9.6 MB 源包按路径全局共享一次
        （pimpl，只留 R + root/pelvis T，S 全丢）
                                            │
 AnimatorComponent                          │
   graphPath / boneMapPath / graphParams ────┤
   + CharacterControllerComponent.velocity ──┤  ← 8 向图每帧的真实输入
                                            v
                          AnimGraphInstance（播放头 / HSM 当前态 / 参数）
                                            │
   5.0g  sequence / blendSpace2D / retarget / stateMachine /
         layeredBlend / constraint / rootMotion / output
                                            │
        ┌─────────────── 图有效 → 短路 5.0 / fade / 5.0d 四条老采样分支 ────┐
        v                                                                  │
   m_pose → EditClip(P0) → NLA → layers → 表演层 → 约束(P0) → 根运动       │
        → poseToJoints → jointMatrices → Renderer(SSBO，不动)               │
        └──── 老九段仍在：graphPath 为空时这一条完全不进，逐位不变 ─────────┘
```

### 1.1 新文件

| 文件 | 职责 |
|---|---|
| `assetio/RetargetMath.{h,cpp}` | **唯一一份**世界增量重定向 R 数学：`RetargetFrame` / `retargetFrame()` / `worldRotations()` / `yUpToZUpBridge()` / `retargetTranslation()`。离线 `Ingest.cpp::adoptUeClips` 与运行时 `RetargetSource::sample` 共用；自检里保留「抽函数之前 `Ingest.cpp` 的原样副本」做逐位 golden 对拍。 |
| `engine/animation/SkeletonContract.{h,cpp}` | 20 个 `BoneSlot`、`SkeletonProfile::mannequin()`、`BoneMap`（候选名 / `resolved` / `propBones` / `attachments`）、`RetargetProfile`、JSON 读写。`BoneMap::mannequin()` 从 `assetio::MannequinMap` 派生候选名，不抄第二份 35 骨表。 |
| `engine/animation/RetargetSource.{h,cpp}` | 只读 UE 源包；按路径全局共享；精确同名优先、槽位回退；只保留 R 与 root/pelvis T；调 `assetio::retargetFrame()`。 |
| `engine/animation/AnimGraph.{h,cpp}` | `IAnimNode` / `AnimGraph` / `AnimGraphInstance` / `ParamBlock` / `.animgraph.json` 读写 / `makeDefault()`。节点最小集 8 类，拓扑序即数组序。 |
| `assets/graphs/*.animgraph.json` / `*.bonemap.json` / `*.retarget.json` | `DefaultAnimGraph`（九段对照模板）、`BS_Locomotion2D`（17 个可编辑样本点）、`Retarget_Manny`（判据②载体）、UE Mannequin 映射与重定向策略。 |
| `tools/verify_p1_animgraph.py` | 76 条端到端断言，A/B/C/D 四组。 |

### 1.2 接线改动

| 文件 | 改动 |
|---|---|
| `assetio/Ingest.cpp` | 删掉内联 FK 公式，改调 `retargetFrame()`。**T 轨道仍保留精确 `upSwap`**，保证 `.vmesh` 重烤与 P0 产物逐位一致。 |
| `engine/ecs/Components.h` / `engine/scene/SceneSerializer.cpp` | `AnimatorComponent` 新增 `graphPath` / `boneMapPath` / `graphParams`；三个字段只在非空时写盘，老场景输出逐字节不变。 |
| `engine/animation/AnimatorSystem.{h,cpp}` | `graphFor()` 按路径 + 三份 mtime 缓存；tick 在**底座采样之前**插 5.0g 图求值分支，图有效时短路四条老采样分支，之后的 P0 / 老链照常叠加。新增 `ANIM-P1` / `ANIM-P1-GRAPH` / `ANIM-P1-RELOAD` / `ANIM-GRAPH-LOAD` / `ANIM-P1-BONEMAP` / `RETARGET-SRC` 锚点（老场景全 0 时一行不打）。 |
| `editor/InspectorPanel.{h,cpp}` / `engine/i18n/ZhTable.cpp` | 两个路径输入框 + `INS-ANIM-GRAPH` / `INS-ANIM-BONEMAP` 矩形锚点 + 中文词条。 |
| `engine/animation/AnimationSelfTest.cpp` | 29 条 `p1_*` 断言；`ANIM-TOTAL` 从 P0 的 509 长到 **538 / 0**。 |
| `CMakeLists.txt` | `assets/graphs` 进「每次都拷」白名单，`assets/ue/mannequin/ue_clips.json` 用 `copy_if_different` 单独拷（整个 `assets/ue` 有 37 MB，运行时只需要这个 9.6 MB JSON）。**不登记的后果是干净构建里 `graphs/...` 相对路径根本解析不到**；B 组 `ship` 用例专门钉这一条。 |
| `tools/run_regression.py` / `tools/check_regression_map.py` | 新用例登记 DEFAULT + TRIGGERS，`assets/graphs` 与 UE 源包补进 `WATCH_ROOTS`，并同步两处硬编码期望集合；`check_regression_map.py` 实测 PASS。 |

### 1.3 三个设计决定（与蓝图 §3.2 的取舍）

1. **`evaluate` 是纯函数，状态提到 `AnimGraphInstance`。** 设计草稿的
   `IAnimNode::advance(dt)` 会让图资产带可变状态、P3 并行求值必须推倒重来。
   现在图资产只读、可被 N 个角色共享；播放头 / HSM 当前态按实体存。
2. **拓扑序即 `nodes` 数组序。** 加载时校验「每个输入下标都小于自己」，
   求值一遍线性扫完，不用每 tick 跑 Kahn；编辑器拖坏顺序会在加载时点名哪条边。
3. **图只替换「底座采样」段。** EditClip / NLA / layers / 表演层 / 约束 /
   根运动 / `poseToJoints` 全部照旧。这是逐段迁移，不是一次性重写求值器，
   也是判据①能用结构而非数值对拍保证的原因。

---

## 2 · 本轮修掉的两个真问题

1. **`graphFor()` 只盯图文件 mtime（功能性缺陷，判据④原本不成立）。**
   缓存键也只有 `graphPath`，于是在 Inspector 里换 `boneMapPath` 会命中旧
   `resolved`，改 BoneMap 文件存盘也不会重新解析。修成：
   - 键 = `graphPath + '\n' + boneMapPath`；
   - 图 / RetargetProfile / BoneMap **三份 mtime 组成复合签名**，任一变化即重载；
   - 新增 `loadedOnce`，坏图不在每帧反复解析，等 mtime 变了再试；
   - 只改依赖文件**不抬 `revision`**（不重灌参数默认值），否则改映射时
     正在跑的 `Speed` / `Direction` 会跳回默认；
   - 重载原因打 `ANIM-P1-RELOAD ... graph=? profile=? bonemap=?`。
   C1 用例在同一进程里把 `slots=5` 走到 `slots=0`，姿势摘要同步从 A 走到 B。

2. **`Retarget` 节点不认时间轴。** 非 Play 态宿主把 `time` 拖到 0.5，
   `Sequence` 会跟、`Retarget` 却永远定格第 0 帧。补齐与 `Sequence` 一致的
   `timeParam` / `ctx.hostTime` 语义（含 JSON 往返），编辑器预览与确定性
   验收摘要都才成立。

另有一个**自检夹具**缺陷（不是引擎 bug）：`p1_samples_editable_affects_pose`
原本让两个样本点指向同一段 clip、播放头又停在 t=0，权重怎么变姿势都逐位
相同。改为两段 t=0 姿势不同的 clip 后判据才真的能抓住回归。

### 2.1 8 向图的最后一环

`BS_Locomotion2D.animgraph.json` 的 17 个样本（`MM_Idle` + Walk/Jog × 8 向）
都指向 `ue_clips.json` 里真实存在的 clip，但**没人喂 Direction 就永远只用正
前方**。本轮在 `AnimatorSystem::tick` 的图分支里，从
`CharacterControllerComponent` 每帧灌 `Speed`（水平速度）与 `Direction`
（`moveAngleDegFrom(velocity, bodyYaw)`，正 = 角色左侧，与样本角度同约定）。
运行时值盖过静态 `graphParams`，但**不写回组件** —— 否则编辑器存盘会把播放
中的速度固化进场景。两条 `p1_controller_*` 自检分别钉住「真的生效」与
「不污染组件」。样本速度环取 4.5 / 9.0 m/s，与 `Locomotion` 的
`maxSpeed` / sprint 对齐。

---

## 3 · 复现命令

```bash
cd /e/code/cpp/venn-engin
cmake --build build --parallel 8

# A 数值自检（29 条 p1_*，逐位 memcmp / golden 对拍）
MYVK_ANIM_TEST=1 ./build/bin/Editor.exe --selftest

# B/C/D 真编辑器 + 真 AnimatorSystem（76 条断言；C 组两个 300 帧进程）
py -3.12 tools/verify_p1_animgraph.py
py -3.12 tools/verify_p1_animgraph.py --only a,b      # 只跑数值 + 姿势摘要
py -3.12 tools/verify_p1_animgraph.py --keep --dump out.log

# 影响分析基线（静态，不是全量回归）
py -3.12 tools/check_regression_map.py
```

场景里启用图路径的最小配置：

```json
"animator": {
  "graphPath": "graphs/Retarget_Manny.animgraph.json",
  "boneMapPath": "graphs/ue_manny.bonemap.json",
  "graphParams": { "Speed": 0.0, "Direction": 0.0 }
}
```

`graphPath` 留空 = 老九段；坏路径 = 回落老链并打
`ANIM-P1 problem=graph_load_failed:...`，不会静默给静止姿势。

---

## 4 · 验收数据（本轮实测）

| 判据 | 证据 | 结果 |
|---|---|---|
| ① 老场景逐位一致 | `p1_empty_graph_bitwise` / `p1_bad_graph_bitwise` / `p1_scene_json_legacy_clean`；B 组 `D_bad == D0 == 6f4e03377eaa9578`；老场景零 `ANIM-P1` / `ANIM-GRAPH-LOAD` 日志 | PASS |
| ② 同一份 `MM_Idle` 不重烤就能播 | `p1_retarget_hetero_skeleton`；B 组目标骨架没有 `MM_Idle`，`RETARGET-SRC ok=1 bones=3 clips=1 tracks=1`（S 轨道被丢），摘要非 rest | PASS |
| ③ 8 向样本点可拖且生效 | `p1_samples_editable_affects_pose`；B 组 `5ce9dbf3b8b3683e → 77d70d2e142bde36`；**C2 单进程热重载** `graph=1`，摘要从 A 走到 B | PASS |
| ④ 换 BoneMap 视口实时预览 | **C1 单进程热重载** `bonemap=1`，`slots=[5,0]`，摘要 `51fdcbfdaa67d897 → fd92e0a471b998bb`，前后分别对上独立基线 | PASS |
| ⑤ 三条已知边界 | 见 §5，一条关闭、一条部分、一条顺延 | 部分 |
| 运行时输入闭环 | `p1_controller_feeds_direction` / `p1_controller_does_not_write_component` | PASS |
| 数值自检 | `ANIM-TOTAL pass=538 fail=0`（P0 是 509，净增 29 条 `p1_*`） | PASS |
| 端到端 | `verify_p1_animgraph.py` **76 PASS / 0 FAIL** | PASS |
| 影响分析 | `check_regression_map.py` PASS（190 例，181 例已登记映射） | PASS |
| 全量回归 | **按用户约定未启动**；P0 轮次 `56/189` 提前终止的历史欠账仍在 | 未验 |

---

## 5 · `character_ingest.md` §6 三条边界的实际状态（不粉饰）

| 边界 | 状态 | 说明 |
|---|---|---|
| **8 向动画只接 `_Fwd`** | ✅ **能力已关闭**，默认未切换 | 17 样本图 + 每帧 `Speed` / `Direction` 输入 + 可热拖已齐。但 `game.json` 的默认玩家仍是老九段 + `_Fwd` 三段；要启用得在场景里写 `graphPath`。把它设成出厂默认会影响所有既有场景的像素基线，留到下一轮连同 `MF_*` 全套验收一起切。 |
| **`weapon_` 前缀硬编码** | ◐ **运行时路径已关闭，离线路径仍在** | 运行时 `RetargetSource::sample` 用 `BoneMap::propBones`（数据驱动、可热换）；`assets/graphs/ue_manny.bonemap.json` 里改名即生效。离线 `assetio/Ingest.cpp:470` 仍是前缀判断 —— `assetio` 不能反向依赖 `engine/animation`，要关得给 `AssetC` 加一个读 `.bonemap.json` 的参数，属 P2。 |
| **retarget 路径不搬几何（伞悬浮）** | ❌ **未关闭** | `BoneMap::attachments` 目前只是声明 + JSON 往返，**没有任何消费方**。真搬几何要同步改写源权重与源动画轨道，或在渲染侧做 socket 驱动的道具偏移；两者都超出 P1「不改渲染蒙皮链」的边界，顺延 P2。 |

另外两条未变：`MM_Fall_Loop` / `MM_Land` 还没进 HSM（图里已能挂，等 P2 的
过渡条件与空中相位一起做）；`toon` 着色模型差异属渲染侧，不在本轮。

---

## 6 · 已知边界 / 留给 P2

1. **`blendSpace2D` 节点要求样本 clip 在目标骨架里存在**：异构骨架若一段
   clip 都没烤，样本会被全部跳过 → 节点返回 false → 回落老链。要让
   `BlendSpace` 与 `Retarget` 串成「源包直接喂混合空间」，得给节点加一个
   `sourceClip` 回退分支。
2. **`attachments` 无消费方**（见 §5）。
3. **图编辑器仍是「改 JSON → mtime 热重载」**，没有可视化节点画布与
   拖拽手柄。`verify_p1_animgraph.py` 的 C 组证明了「改文件下一帧就变」，
   但美术要在画布上拖样本点仍需 P2 的 `AnimatorGraphPanel` 升级。
4. **`RetargetSource` 每次 `sample` 都重构造 `RetargetFrame`**：20 骨角色
   每帧 20 次四元数运算可接受，上百角色要先做骨架级 `dstToSrc` 缓存（P3）。
5. **`ANIM-P0-POSE` / `ANIM-P1-*` 是验收锚点**，默认关闭或只在接线时打，
   不要拿来做生产埋点。
6. **全量回归证据缺口**：按用户 11-10 的明确要求，本轮不补跑
   `run_regression.py --all`；下次回归需先复核 P0 轮次那 12 项红，
   再带上 `verify_p0_authoring` 与 `verify_p1_animgraph`。
