# 现代动画平台蓝图 · 现状评估与成熟方案设计

> 2026-11-10 · 性质：**设计提案（正文「现状」与「方案」段落不追更，仅维护本状态指针）**
> 状态指针：**P0 / P1 / P2 / P3 已落地，四阶段收官**。施工记录与实测数据分别见
> `docs/animation_p0_implementation_2026-11-10.md`、
> `docs/animation_p1_implementation_2026-11-10.md`、
> `docs/animation_p2_implementation_2026-11-12.md` 与
> `docs/animation_p3_implementation_2026-11-12.md`（P1 §5 / P2 §6 / P3 §7 记有
> 历史边界的实际关闭情况，不粉饰）。本文 §5 的 P0~P3 行是当时的**设计意图**，
> 实现范围与取舍以四份施工记录为准。
> 特别提示：§5 把「并行求值」排在 P3 第一位，但 P3 实测 100 角色整帧 tick
> 只从 11171.82 µs 降到 10769.29 µs（1.04×），真正有效的是动画 LOD（5.21×）
> 与 pose 缓存（35.80×）。这个排序对当前代码形状不成立，见 P3 施工记录 §0 / §4.1。
> 证据基准：commit `7c14af4`，全仓 `engine/animation/` 28 个模块 + `editor/` 动画面板 + `assetio/` 接入管线。
> 文中「现状」均带 `文件:行号`；「方案」段落明确标注为提案，两者不要混读。
>
> 与既有文档的分工：
> - `animation_authoring_roadmap.md` = 对着 Blender 流程线逐项补面板（**作者工具的施工记录**）
> - `character_pipeline_roadmap.md` = 让角色能在场景里跑起来（**运行时链路的施工记录**）
> - `usability_2026-11-03.md` = 入口可见性（**人机接口的体检**）
> - `character_ingest.md` = 一键 FBX 接入（**离线管线的施工记录**）
> - **本文 = 架构方向**：这些施工记录各自都对，但拼起来不是一台「现代动画引擎」。本文回答该往哪个方向重构，以及按什么顺序。

---

## 0 · 一句话结论

**这台引擎的动画运行时求值做得比多数 hobby 引擎细（232 处数值断言、分层 / 遮罩 / 事件 / 根运动 / IK / BlendSpace / NLA 全有），缺的不是功能，是三个结构性抽象：统一的动画资产模型、可组合的求值图、骨架契约层。「操作性差」是这三者的外在症状，不是独立的 UI 问题。**

因此优先级必须是：

> **先闭合断链（P0）→ 再换求值架构（P1）→ 然后才补工业能力（P2/P3）。**
> 在现有这条「组件当黑板 + 写死求值顺序」的链上继续堆 Motion Matching / Montage / Control Rig，只会让每条新特性都变成 `AnimatorSystem.cpp` 里又一段固定顺序的 `if`。

一个可直接感知的反证：上一轮给 `anime-girl` 接伞 + 套 20 段 UE 动画，完整复现要 6 步（`docs/character_ingest.md:263`）——敲 `AssetC.exe` 命令行、`-o` 指定产物、`--asset-root` 指定根、手工 `cp` 到 `build/bin/assets`、手改 `game.json` 的 `idleClip/walkClip/runClip`、再跑 Python 脚本截图确认。功能全通了，但**开发者必须知道 6 个互不相干的入口**。

---

## 1 · 现状评估

### 1.1 成熟度矩阵

评分口径：`0` 无 / `1` 只有概念或空壳 / `2` 部分可用 / `3` 可用但受限 / `4` 接近商业引擎 / `5` 商业引擎水准。

| 维度 | 评分 | 现状 | 关键证据 | 商业引擎参照 |
|---|---|---|---|---|
| 骨骼采样与蒙皮输出 | **4** | `samplePose → poseToJoints` 拆层正确，局部 TRS 混合，SSBO `jointBase` 索引合批 | `Pose.h:5-30`、`Renderer.cpp:5987-6053` | UE `FCompactPose` / Unity `AnimationStream` |
| 分层 / 遮罩 / 事件 / 根运动 | **3** | 实装且语义讲究（`[prev,new)` 事件、根运动跨圈丢弃、表演层必须在混合后） | `AnimatorSystem.cpp:1186-1234`、`AnimEvent.h:14-40`、`RootMotion.h:11-42` | UE AnimGraph / Unity Playable |
| 状态机 | **2** | 扁平 FSM、`Any State`、`hasExitTime`、顺序即优先级；参数仅 float/bool/trigger，条件 6 算子 | `AnimController.h:23-44,89-103`；`AnimController.cpp` 搜 `blendTree\|subState\|hierarch` 0 命中 | UE HSM + BlendTree / Unity Animator |
| 混合与过渡 | **2** | crossfade + BlendSpace 1D/2D；但 2D 是硬编码「中心 + 8 等角 45° 环」，样本由代码构造、不可编辑 | `BlendSpace2D.h:14-30,50-77`、`Locomotion.cpp:351-367` | UE `UBlendSpace` 可编辑样本 |
| 程序化 / IK | **2** | 两骨解析 IK + LookAt + SpringBone 接了；`ConstraintStack`（25 KB）**只在编辑器预览跑** | `AnimatorSystem.cpp:443-467`；`ConstraintStack::evaluate` 调用点仅 `CharacterWindow.cpp:468,497,4021` | UE Control Rig / IK Rig |
| 重定向与骨架抽象 | **1** | 100% 离线烘焙；唯一骨表是硬编码 35 骨常量；跨比例靠「丢掉除 pelvis 外全部 T 轨道」启发式 | `MannequinMap.h:3-15,41-43`、`Ingest.h:30-43`、`assetc/main.cpp:504-505` | UE IK Retargeter / Unity Avatar |
| 动画资产模型 | **1** | clip 内嵌 `.vmesh`；编辑器 `EditClip` 是另一套格式，写盘后运行时不读 | `Skeleton.h:183`、`SkeletonAsset.h:30-32`、roadmap `:80,82` | 独立 AnimSequence / AnimationClip 资产 |
| 作者工具 | **2** | Pose Mode / Dope / 骨骼曲线 / NLA / 状态机图 / 底部坞都在，且能写盘；**结果进不了游戏** | `CharacterWindow.cpp:2225-2250,2975`、`BoneCurvePanel.cpp:906,966`、`AnimatorGraphPanel.cpp:138-142` | UE Animation Editor 全家桶 |
| 调试与可观测 | **1** | 只有 Pose Mode 旋转 gizmo + 日志；无节点权重、无姿势快照、无回放 | `CharacterWindow.h:282-284`；全仓 `Rewind\|AnimGraph Debugger` 0 命中 | UE Rewind Debugger / AnimGraph 实时权重 |
| 性能与规模 | **1.5** | 单线程逐实体串行、每帧全量采样；仅离线误差有界抽帧，无量化 / 流式 / LOD / pose 缓存 | `Skeleton.h:110-111`、`AnimatorSystem.h:160-190`、`AnimOps.h:3-20` | UE 并行 AnimGraph / Unity Jobs+Burst |

**合计 ≈ 19.5 / 50。** 形状很清楚：**「算得对」这条线 3~4 分，「做得出来 / 看得见 / 跑得动」这条线 1~2 分。** `docs/usability_2026-11-03.md:37` 自述验收代码 / 引擎代码 = **41%**（20.3 万行 / 49.5 万行），正是这个形状的成因——系统的「细」主要体现在**可断言性**，而不是作者链和运行时架构的完整度。

### 1.2 四个结构性病根

#### A · 数据模型双轨（最致命）

运行时 `assets::AnimationClip` 挂在 `Skeleton` 上、内嵌在 `.vmesh`（`Skeleton.h:183`）；独立 `.vskel` 明确「clips 保持为空」（`SkeletonAsset.h:30-32`）。编辑器侧 `EditClip` / `.animclip.json` 是另一套结构（`ClipEdit.h:187`），只被 `editor/*` 与自检引用，`AnimatorSystem.cpp` 既不 include `ClipEdit.h` 也不 include `CurveBake.h`。

后果是三个「做了但没用」：

- 打的骨骼关键帧 → 存进 `.animclip.json` → 游戏不读；
- `Curve.h` 的贝塞尔手柄 / 7 种缓动 / 5 种 HandleType 齐全 → 「运行时还不读缓动表（只影响预览）」（`animation_authoring_roadmap.md:80`）；
- `ConstraintStack` 完整实现 → 「预览之外还没接运行时」（`:81`）；NLA strip 里的事件与曲线同样不进运行时（`:82`）。

**这不是三个 bug，是同一个：** 编辑器与运行时没有共同的资产类型。

#### B · 求值不可组合

`RuntimeApp::simulate` 先由 `Locomotion` / `BlendSpace` 把结果**写进组件字段**（`RuntimeApp.cpp:2428`、`Components.h:216-266,506-575`），`AnimatorSystem::tick` 再按**写死的 9 段顺序**读：

```
5.1 底座采样 → 5.3 BlendSpace 混合 → 5.4 NLA → 5.5 附加层
→ 6 表演层 (LookAt → IK → SpringBone) → 6.5 RootMotion → poseToJoints
```
（`AnimatorSystem.cpp:1180-1234`，每段注释都写着「位置是硬约束」）

组件是黑板，顺序是 C++ 源码。想加一个「上半身 additive 挥手」或「受伤时全身 IK 接管」，唯一做法是往这段函数里插一个 `if`，并把「它必须在哪一段之前」写进注释。这直接解释了为什么 `Montage / Additive / Inertialization / Motion Warping` 全是 0 命中——不是没想到，是**没有可插的位置**。

#### C · 骨架是硬编码表，不是契约

`MannequinMap.h` 是「唯一一份」35 骨常量表，含源骨名候选串（含 3ds Max Biped 全名）与 Copy/Lerp/Follow/AtOrigin 四种生成策略。重定向全部在 `AssetC --ingest-character` 装配期离线完成，产物是**每个角色一份重烤过的 clip 集合**。

没有 `SkeletonProfile` / `BoneMap` / `RetargetProfile` 这类运行时实体；`boneDigest`（`Skeleton.h:139-144`）只是一致性校验，不是兼容层；`LeaderPose` 按骨名抄局部姿态，明确不处理不同骨数 / 不同比例。

这套做法是「给每个角色烤一套动画」，而不是「一份动画给所有兼容骨架播」。上一轮的三个已知边界全是它的直接后果：

- `mannequin_unarmed.anim.json:7` 自述「UE 的 8 个方向这里只用 `_Fwd`」——因为要接 8 向就得改状态机 JSON + 改 `BlendSpace2D` 的硬编码环；
- `character_ingest.md:250-252`：retarget 路径不搬几何，伞仍悬在头顶；
- `character_ingest.md:258-259`：`weapon_` 前缀硬编码为稳定道具骨，换名要改 C++。

#### D · 操作性：第一用户是验收脚本

`usability_2026-11-03.md:22-37` 的量化结论不需要复述，补一条与动画直接相关的：让角色播一段动画有 **5 条路径**（Animator 组件 / 状态机面板 / Dope·NLA / `anim.clip` 控制台 / 脚本动词，`:122`），搜「动画」出 12 条结果，47 个面板默认只开 3 个（`:108`）。

`AnimationDock`（2026-11-05）把六张面板收拢到底部通栏、让 3D 视口保持可见，方向是对的——但它**只搬了布局，没改数据链**。六张面板各自写各自的旁路资产，仍然没有一个「把这段动画变成游戏里能播的资产」的动作。

### 1.3 为什么不能「继续加特性」

按现状，加 `Montage` 需要：在组件上加字段 → 在 `Locomotion` 里算优先级 → 在 `AnimatorSystem::tick` 固定顺序里插一段 → 在 Inspector 加控件 → 写 verify 脚本。每加一个特性，这段函数的分支数 +1，注释里的「硬约束」+1 条，回归面积线性膨胀。这正是过去十轮里 `AnimatorSystem.cpp` 涨到 1250+ 行的机制。

---

## 2 · 目标架构：现代引擎该给开发者什么

### 2.1 四条设计原则

| # | 原则 | 含义 | 对现状的修正 |
|---|---|---|---|
| 1 | **一切皆资产** | 骨架、动画序列、动画图、重定向配置、混合空间、Montage 都是可独立创建 / 复用 / 热重载的资产，ContentBrowser 里看得见 | 修 A：消灭「clip 内嵌 mesh」「状态机是 JSON 旁挂组件」 |
| 2 | **求值是一张图** | 节点只认三类端口（Pose / Value / Time），图是数据不是 C++；加特性 = 加节点，不是改主循环 | 修 B |
| 3 | **骨架是契约** | 骨名可变，角色槽位不变；映射、比例、rest 朝向修正都是资产 | 修 C：35 骨硬编码表降级为一份内置 Profile |
| 4 | **作者态与运行态共用求值器** | 编辑器里调的曲线 / 约束 / 层权重，Play 里逐位一致；调试器读的就是这张图 | 修 A + D，并让「所见即所得」成为结构保证而非约定 |

### 2.2 四层职责

| 层 | 输入 | 输出 | 开发者感知 |
|---|---|---|---|
| **作者层** | DCC 文件、鼠标键盘 | 资产 + 参数 | 一个 Animation Workspace：左边资产/骨架树，中间视口 + 图，底部时间轴，右边参数与调试 |
| **资产层** | 作者操作 | `Skeleton` / `AnimSequence` / `AnimGraph` / `RetargetProfile` / `BlendSpace` / `Montage` | 拖 FBX → 向导 → 生成 5 类可复用资产 |
| **求值层** | 参数黑板 + 时间 | `Pose` + 根运动增量 | 图上拖节点、连线、实时看权重 |
| **运行时层** | 图 + 多线程调度 | `jointMatrices` → SSBO | 无感；性能开关在角色/项目设置里 |

**贯穿全层的可观测性**：实时节点权重、姿势快照对比、录制回放、慢放与断点。调试不是事后补的面板，而是求值器自带的输出端口。

### 2.3 对标参照

| 能力 | UE5 | Unity | 本方案 |
|---|---|---|---|
| 求值抽象 | AnimGraph / AnimBP 节点 | PlayableGraph | `AnimGraph` 节点图（P1） |
| 骨架映射 | IK Rig + IK Retargeter | Avatar / Humanoid | `SkeletonProfile` + `BoneMap`（P1） |
| 状态机 | HSM + State Alias + BlendTree | Animator Controller | `.animgraph` 里的 HSM 子图（P1） |
| 一次性动作 | Montage + Slot | Playable 混合 | Montage + Slot 节点（P2） |
| 程序化 | Control Rig | Animation Rigging | Constraint / IK / Rig 节点（P2） |
| 调试 | Rewind Debugger | Animation Debugger | 图权重 + 姿势快照 + 回放（P2） |

---

## 3 · 关键设计（提案）

### 3.1 `AnimSequence` 独立资产

**格式**：`.animseq` 二进制（曲线数据）+ `.animseq.meta` JSON（人可读元数据、可进版本控制）。`.vmesh` 只保留 mesh + skeleton + **clip 引用表**；旧格式继续可读，加载时把内嵌 clip 惰性提升为运行时序列对象（避免一次性迁移全仓资产）。

**通道泛化**——这是修「只有骨骼 TRS」（`Skeleton.h:33-42`）的关键：

```cpp
enum class ChannelTarget : uint8_t {
    BoneTRS,        // 现有：joint + T/R/S
    MorphWeight,    // 表情、blendshape → 现在只能手拨滑条，不进 clip
    CustomFloat,    // 材质参数 / 特效强度 / 自定义属性
    Event,          // Notify 轨道
};
struct AnimChannel {
    ChannelTarget target;
    uint32_t       key;        // bone index / morph slot / hash(name)
    InterpMode     interp;     // Constant / Linear / Bezier / Step
    CurveHandle    handles;    // 贝塞尔切线 + 缓动，运行时真的读
    CompressedKeys keys;
};
```

**元数据内嵌**：`additiveBase`（delta 相对哪一段）、`rootMotionMode`、`loop` / `syncMarkers`、`retargetSourceProfile`、`compressionScheme`、事件表。

**关于事件归属要翻案**：现在 `AnimEvent.h:35-42` 把事件挂在组件上，理由是「clip 是只读导入产物，重烤即丢」。这个判断在 clip 内嵌 `.vmesh` 时完全正确；一旦 clip 成为独立资产，理由就不成立了——**事件应该回到 clip 里**（UE AnimNotify / Unity AnimationEvent 都如此），否则「同一个 Walk 给 20 个角色用」要复制 20 份事件表。保留组件级 `eventOverrides` 作为场景特例即可。

同理，贝塞尔与缓动从「只影响预览」升级为运行时真实插值：`CurveBake` 从单向烘焙器改成 `AnimSequence` 的序列化实现，编辑器与运行时读同一份 `AnimChannel`。

### 3.2 `AnimGraph` 可组合求值

**节点契约**（三类端口，纯函数式，无全局状态）：

```cpp
struct AnimNodeContext {
    const Skeleton&      skeleton;
    const ParamBlock&    params;     // float/int/bool/trigger/vec2/enum
    float                dt;
    const Pose&          input;      // 上游 pose
    const AnimGraphDebug* debug;     // 可观测性输出，release 下 nullptr
};
struct AnimNodeResult {
    Pose             pose;
    float            weight;
    RootMotionDelta  root;
};
class IAnimNode {
public:
    virtual AnimNodeResult evaluate(const AnimNodeContext&) = 0;
    virtual void           advance(float dt) {}   // 有内部播放头的节点
};
```

**节点集**（P1 最小集 → P2 完整集）：

| 类别 | 节点 |
|---|---|
| 源 | `SequencePlayer`、`AdditivePlayer`、`PoseSnapshot`、`SubGraph` |
| 混合 | `BlendSpace1D/2D`、`LayeredBlendPerBone`、`BlendTreeNode`、`Crossfade(Inertialization)` |
| 编排 | `StateMachine(HSM)`、`MontageSlot`、`SyncGroup` |
| 后处理 | `Retarget`、`TwoBoneIK`、`FabrikIK`、`FootIK`、`LookAt`、`SpringBone`、`ConstraintStack`、`RootMotionExtract` |
| 值 | `ParamExpr`、`CurveRemap`、`TrajectoryPredict`（P3） |

**图是资产**（`.animgraph.json`）：节点、连线、参数默认值、节点布局坐标。运行时按拓扑序求值，`AnimatorSystem::tick` 从「9 段固定顺序」退化成「加载图 + 跑图」。

**迁移策略（很重要）**：把现有 `AnimatorSystem.cpp:1180-1234` 的 9 段顺序**原样生成一份 `DefaultAnimGraph` 模板**，老场景不指定图就吃这份模板，用现有 232 条数值断言做逐位回归。然后逐个把硬编码段落替换成节点——每替换一段跑一次全量回归。**绝不一次性重写求值器。**

**共用求值器**：编辑器非 Play 态传 `dt=0` 走同一张图（现有 `AnimatorSystem` 已支持 `dt=0` 只重算不推进，`AnimatorSystem.h:12-15`）。这一条一落地，A 类三个「做了但没用」同时消失，且不需要为每个编辑器面板单独接运行时。

### 3.3 状态机升级：HSM + 状态内混合树

`.anim.json` v1 保留可读；v2 把状态从「一个 clip」升级为「一个子图」：

```json
{
  "version": 2,
  "parameters": [
    { "name": "Speed", "type": "float", "default": 0 },
    { "name": "MoveDir", "type": "vec2", "default": [0, 0] },
    { "name": "Grounded", "type": "bool", "default": true },
    { "name": "Attack", "type": "trigger" }
  ],
  "states": [
    { "name": "Locomotion", "graph": "graphs/BS_Locomotion2D.animgraph",
      "subStates": ["Idle","Walk","Run"], "entry": "Idle" },
    { "name": "Airborne", "graph": "graphs/Air.animgraph" }
  ],
  "transitions": [
    { "from": "Locomotion", "to": "Airborne", "blend": "inertialization",
      "duration": 0.12, "conditions": [ { "expr": "!Grounded" } ] },
    { "from": "Any", "to": "Montage:Attack", "slot": "UpperBody",
      "conditions": [ { "param": "Attack", "op": "trigger" } ] }
  ],
  "syncGroups": [ { "name": "Locomotion", "leader": "highestWeight" } ]
}
```

要点：参数扩到 `vec2/enum`；条件支持表达式或脚本回调（不必做完整 AnimBP 可视化脚本）；转移混合可选 `crossfade / inertialization`；`SyncGroup` 从单个 `blendSyncPhase` 布尔（`Locomotion.cpp:493`）升级为带相位标记的资产。

直接收益：`mannequin_unarmed.anim.json:7` 的「8 向只接 `_Fwd`」变成在 `BS_Locomotion2D` 图上拖 8 个样本点，而不是改 C++ 的 `BlendSpace2D.h:50-77` 等角环。

### 3.4 骨架契约与运行时重定向

三层资产，把 `MannequinMap.h` 的 35 骨硬编码表降级为「一份内置 Profile」：

| 资产 | 内容 | 取代什么 |
|---|---|---|
| `SkeletonProfile` | 角色槽位定义：`root / pelvis / spine / neck / head / clavicle / upperarm / lowerarm / hand / thigh / calf / foot` + 可选 twist / 虚拟骨；与具体骨名解耦 | `MannequinMap` 的骨名常量 |
| `BoneMap` | 源骨名 → 槽位；含 rest 朝向修正、比例、twist 分配；可从 3ds Max Biped / Mixamo / UE / VRM 模板派生 | `MannequinBoneDef.from` 候选串 |
| `RetargetProfile` | 比例策略、T 轨道处理、世界增量重定向参数、IK 链定义 | `Ingest.h:30-43` 的三条铁律 |

**运行时 `Retarget` 节点**：把上一轮 `adoptUeClips` 已经验证过的**世界增量重定向算法**（`Ingest.cpp`：`D = W_ue(t)·W_ue_rest⁻¹` → 坐标桥接 → 按目标父链反解局部 R）从离线烘焙提升为图上节点。算法本身已经过了 FK 对拍验证，搬的是执行时机，不是重写数学。

收益是决定性的：

- 一份 UE `MM_Idle` 可以在 89 骨 Manny、24 骨 `anime_girl_rerig`、299 骨原生骨架上同时播，**不再为每个角色重烤 20 段 clip**；
- 换骨架 / 换比例是改 `BoneMap` 资产并**在视口里实时预览**（现状：重跑 `AssetC` 命令行 + 手工同步 + 截图）；
- 稳定道具骨从 `weapon_` 前缀硬编码（`character_ingest.md:258-259`）变成骨架资产里显式声明的 `Socket` + `PropBone` 角色；
- retarget 路径「不搬几何」的边界（`:250-252`）可以在 BoneMap 里配一条「附件重定位规则」，编辑期预览、装配期应用，不必改源权重。

### 3.5 程序化层与一次性动作

- **接线**：`ConstraintStack::evaluate` 从「只在 `CharacterWindow` 预览」变成 `PostProcess` 图节点；`LookAt / TwoBoneIK / SpringBone` 各自成节点，顺序由连线决定，不再由 `AnimatorSystem.cpp:443-467` 的注释保证。
- **IK 体系**：两骨解析解 → `FabrikIK` 多骨链（`TwoBoneIK.h:9,21` 已预留「FABRIK 留给多骨链」）→ `FootIK`（射线取地面 + 骨盆补偿 + 脚步锁定）。`RootMotion` 与 `FootIK` 的协同在图上有明确的数据依赖边，而不是靠「6.5 段必须在 6 段之后」的源码顺序。
- **Montage + Slot**：攻击 / 受击 / 交互这类一次性动作叠在 locomotion 之上，带 `section` / `branch point` / Slot 遮罩（上半身 / 全身 / 仅手臂）。这是当前 0 命中但对动作游戏最刚需的一块。
- **轻量 Control Rig**：不做 UE 那种完整可视化脚本 VM，而是把 `Constraint / IK / LookAt / Spring` 当作可连线的程序化节点，配一份可保存的 rig 图。够用且不会重演「再来 25 KB 只在预览里跑的代码」。

### 3.6 动作质量工业能力

| 能力 | 解决什么 | 前置 |
|---|---|---|
| `Inertialization` | 替代 crossfade：从当前姿势按速度衰减到目标，避免「两步交叠 / 腿打结」 | AnimGraph + pose 速度估计 |
| `Stride Warping` | 步幅与移动速度不匹配时压缩/拉伸步态（现有 `StrideMatch` 可升级） | 同上 + 脚接触标记 |
| `Distance Matching` | 起步 / 停步 / 转身按剩余距离选 clip 时间，而不是固定播放 | 轨迹预测 + 曲线标记 |
| `Motion Warping` | 翻越 / 攀爬 / 交互时把根运动对齐到世界目标点 | RootMotion 节点 + Warp Target |
| `Sync Group` 资产化 | walk↔run 相位对齐，避免「混合期两条腿各走各的」 | 相位标记曲线 |
| `Motion Matching`（P3 可选） | 大动作库按轨迹 + pose 特征检索；需要特征库与预处理管线 | 以上全部 + 动画数据库 |

前四项是**现代动作游戏的及格线**；`Motion Matching` 是加分项，不进 P0~P2 关键路径。

### 3.7 性能与规模

现状硬约束：`Skeleton.h:110-111` 明确「引擎目前单线程渲染，没有并发采样同一具骨架的路径」，求值逐实体串行（`AnimatorSystem.h:289`），每帧全量 `samplePose`，`m_pose*` 四个成员只是**复用缓冲**不是结果缓存。

| 项 | 设计 | 落点 |
|---|---|---|
| 并行求值 | 按实体拆 job，图内无共享可变状态（节点契约纯函数化后自然成立）；worker 池 + 帧栅栏；消除 `Skeleton.cpp` 的 `thread_local` 缓冲 | P3，但 P1 的节点契约必须先无全局状态，否则到时推倒重来 |
| 压缩 | 现有 `AnimOps::reduceTrack` 误差有界抽帧保留；新增四元数 48/32-bit 量化、T 16-bit + 每轨范围、常量轨折叠、PCA / 曲线拟合；`AnimOps.h:10-16`「为什么不做量化」的前提（采样器与存储未分层）在 `AnimChannel` 落地后消失 | P3 |
| 流式 | clip 按热度分级；Montage / 过场按需加载；首帧只保证 locomotion 常驻 | P3 |
| 动画 LOD | 远处降频（30→15 Hz）、跳过 IK/Spring、按遮罩裁剪参与骨数、URO | P3 |
| pose 缓存 / 增量 | 静止 pose 命中缓存；节点脏标记；参数未变且 clip 未推进时直接复用上一帧 | P2 |
| GPU 上传 | **保留现有 `jointBase` + 持久化映射 SSBO**（`Renderer.cpp:4901-4924,5987-6053`）。这是全系统里已经做对的部分，不要动 | 不改 |

### 3.8 可观测性

- **AnimGraph Debugger**：Play 中在图上实时显示激活节点、每个节点的权重、参数值、播放头、当前转移；节点契约里的 `debug` 输出端口直接喂它。
- **姿势快照对比**：任取两帧 / 两个角色，逐骨角度差热图（上一轮排查 `hand_r` 56.5° 世界增量把伞甩斜时，就是靠手写 `_probe_fk.py` 离线算的——这应该是一个按钮）。
- **Rewind Debugger**：环形缓冲录 N 秒的 pose + 参数 + 事件 + 根运动轨迹，支持倒放 / 单帧 / 断点 / 慢放。
- **与现有验收体系的关系**：调试数据来自同一个求值器，`tools/verify_*` 继续读日志断言即可，不另写一套「调试专用求值」。

---

## 4 · 开发者工作流：把操作性变成结构保证

### 4.1 六个高频任务

| 任务 | 现在要做什么 | 目标交互 |
|---|---|---|
| 导入新角色并套动画 | `AssetC.exe` 命令行（`-o` / `--asset-root` / `--strip-skin`）→ `cp` 到 `build/bin` → 手改 `game.json` → 跑 verify | 拖 FBX 进 ContentBrowser → 三步向导 → 点「设为玩家」 |
| 做一段新动画 | Pose Mode 打帧 → 存 `.animclip.json` → **游戏不生效** | 在 Animation Workspace 里打帧 → 自动存 `AnimSequence` → 视口与 Play 同时生效 |
| 配一套移动 | 改 `Locomotion.cpp` / `game.json` 的 `blendSpace` 数值 / `.anim.json` 文本 | 在图上拖 BlendSpace 样本点、连状态、拖转移曲线；参数来自黑板 |
| 加一个一次性动作 | 无（0 命中） | 新建 Montage → 指定 Slot 与遮罩 → 事件里挂音效 / 伤害窗口 |
| 换骨架 / 重定向 | 重跑 `AssetC` 全量重烤 20 clip | 换 `BoneMap` 资产 → 视口实时预览 → 所有 clip 自动复用 |
| 排查「姿势不对」 | 写 Python 探针读 `.vmesh` 做离线 FK，看日志猜 | 打开 Rewind → 暂停 → 看节点权重 / 逐骨角度 / 姿势 diff |

### 4.2 一键角色接入的编辑器化（把上一轮命令行搬进 UI）

承接 `AnimationDock` 与 `CharacterStudioPanel`，做成**一个向导**，而不是再加一个面板：

```
① 选骨架方案
   [保留原生骨架 + 权重]  [剥离原骨 → 按 Profile 标准化重建]
   右侧实时显示骨数、匹配上的槽位、未匹配骨的警告
② 选动画来源
   RetargetProfile: [UE5 Mannequin ▾]   动画包: [ue_clips.json ▾]
   可逐条勾选 20 段 clip；可微调 BoneMap 映射、道具挂点、材质贴图
   中央视口实时预览 Idle / Walk / 任选一帧，伞与贴图立即可见
③ 生成与装配
   产出 Skeleton / AnimGraph / BoneMap / 材质引用，全部落盘可见
   勾选「设为初始玩家」→ 自动写 player 配置
   [生成] 一次点击，无命令行、无手工 cp、无手改 game.json
```

每一步都能回退，产物在 ContentBrowser 里看得见；`AssetC --ingest-character` 保留为 CI / 批处理后端（现有验收脚本不破坏）。**向导只是把已有能力暴露出来，不重写 `assetio`。**

### 4.3 可见性原则

针对 `usability_2026-11-03.md` 的结论：

- 命令面板按**任务**组织（「导入角色」「新建动画」「调试姿势」），不是按 137 条命令名；
- 新建资产给模板，默认值必须能直接跑出画面；
- 报错给「下一步做什么」，而不是只打 `ANIM-CTL-BAD` 这类日志码；
- GUI 必须覆盖 100% 高频任务；环境变量 / 控制台 / verify 脚本**保留给自动化**，但不再是人完成任务的唯一途径。

建议加一个非功能性验收指标：**「导入一个新角色到能在游戏里跑起来」的交互次数**，从当前 6 步命令行降到 ≤3 次交互。这比再加 100 条 `check()` 更能衡量「操作性」。

---

## 5 · 分阶段落地路线

| 阶段 | 目标 | 交付物 | 验收判据 | 不改什么 |
|---|---|---|---|---|
| **P0 · 闭合作者链** | 让编辑器里做的动画真的进游戏 | `AnimSequence` 独立资产 + `EditClip → AnimSequence` 转换；`CurveBake` 贝塞尔 / 缓动进运行时插值；`ConstraintStack` 成为求值链一环；`Animation Workspace` 第一版（现有六面板共用一份 clip） | ① 编辑器打的关键帧在 Play 里生效；② 贝塞尔手柄改完 Play 姿势跟着变；③ 约束预览 == 运行姿势；④ 现有 232 条 anim 自检 + 全量 `run_regression.py` 逐位不变 | 不动求值顺序、不动 `.vmesh` 读取兼容、不动 SSBO |
| **P1 · 换求值架构 + 骨架契约** | 从「写死顺序」变「可组合图」；从「每角色烤一套 clip」变「一份 clip 给所有兼容骨架」 | `IAnimNode` / `AnimGraph` / `.animgraph.json` / `DefaultAnimGraph` 模板；HSM + BlendTree + 可编辑 BlendSpace 节点；`SkeletonProfile` / `BoneMap` / `RetargetProfile` + 运行时 `Retarget` 节点；接入向导 | ① 老场景不指定图 → 与 P0 逐位一致；② 同一份 `MM_Idle` 不重烤就能在 24 骨 rerig 角色播；③ 8 向样本点在图上可拖且生效；④ 换 BoneMap 视口实时预览；⑤ `character_ingest.md` 的三条已知边界关闭 | 不做 Montage / MotionMatching / 并行求值；`.anim.json` v1 仍可读 |
| **P2 · 工业能力 + 调试** | 达到动作游戏及格线 | Montage+Slot、Additive、Inertialization、Motion Warping / Distance Matching / Stride Warping、FABRIK / Foot IK、AnimGraph Debugger、姿势快照、Rewind 回放 | 每个能力配数值自检 + 端到端 `verify_*`；调试器读的权重与求值器输出一致；一次性动作叠在 locomotion 上不破相 | 不引入完整 AnimBP 脚本 VM |
| **P3 · 规模化** | 上百角色 / 大动作库 | 并行求值 + 消除 `thread_local`、量化压缩、动画 LOD / 流式、pose 缓存；可选 Motion Matching、FBX 增量重导入 / Live Link | perf 基线对比（100 角色 anim CPU 时间）、内存与包体对比 | 不改 GPU 蒙皮链 |

**排序理由**：P0 不产出任何「新功能」，却是唯一能让已有 10 个编辑器面板从「演示」变成「工具」的一步；P1 是所有 P2 能力的挂载点，先做 P2 会全部落回 `AnimatorSystem.cpp` 的 `if` 里；P3 依赖 P1 的节点契约无全局状态，所以契约必须在 P1 定死。

---

## 6 · 与现有代码的文件级映射

| 现有文件 | 改造动作 |
|---|---|
| `engine/assets/Skeleton.h:33-42,183` | `AnimTrack` → `AnimChannel`；`Skeleton::clips` 改为引用表，内嵌 clip 兼容读取 |
| `engine/assets/SkeletonAsset.h:30-32` | `.vskel` 承载 `SkeletonProfile` / Socket / 虚拟骨；clips 仍不内嵌 |
| `engine/animation/AnimController.h:23-44` | `.anim.json` v2：HSM / 子图 / 表达式条件 / 混合策略；v1 保留读取 |
| `engine/animation/AnimatorSystem.cpp:1180-1234` | 9 段固定顺序 → `DefaultAnimGraph` 模板 + 通用图求值器；逐段替换、逐段回归 |
| `engine/animation/Locomotion.cpp:351-367` | 样本构造 → 读 `BlendSpace` 资产；状态写黑板改为写 ParamBlock |
| `engine/animation/BlendSpace2D.h:14-30,50-77` | 硬编码等角 8 向环 → 通用样本点 + Delaunay / 反距离权重 |
| `engine/animation/ClipEdit.h` / `CurveBake.h` / `Curve.h` | `EditClip` → `AnimSequence` 序列化；贝塞尔 / 缓动进运行时插值 |
| `engine/animation/Constraint.h` | `ConstraintStack` 成为 `PostProcess` 节点，接进求值器 |
| `engine/animation/RootMotion.h`、`TwoBoneIK.h` | 各自成节点；新增 `FabrikIK` / `FootIK` / `Warp` 节点 |
| `assetio/MannequinMap.{h,cpp}` | 35 骨表降级为一份内置 `SkeletonProfile`；骨名候选串迁到 `BoneMap` 模板 |
| `assetio/Ingest.cpp`（`adoptUeClips`） | 世界增量重定向算法抽成可复用库，离线烘焙与运行时 `Retarget` 节点共用 |
| `assetio/AnimOps.h` | 抽帧保留；新增量化 / 常量折叠 / 曲线拟合 |
| `assetc/main.cpp` / `docs/character_ingest.md` | 保留为 CI 批处理后端；编辑器向导调用同一批 `assetio` 函数 |
| `editor/AnimatorGraphPanel.{h,cpp}` | 从「编辑 `.anim.json`」升级为「编辑 `.animgraph.json`」；保留拖拽与优先级语义 |
| `editor/AnimationDock.{h,cpp}` / `CharacterStudioPanel` | 升级为 Animation Workspace + 接入向导；布局机制不动 |
| `Renderer.cpp:4901-4924,5987-6053` | **不改**（jointBase + 持久化映射 SSBO 已做对） |

---

## 7 · 明确不做 / 边界

1. **不重写渲染蒙皮链**：`jointBase + SSBO` 合批是现有设计里最健康的部分。
2. **不做完整 Animation Blueprint 可视化脚本 VM**：图资产 + 表达式 + 脚本回调足够，避免再造一门语言（参见 `docs/script_language_assessment.md` 的既有结论）。
3. **不做 DCC 内嵌插件 / 实时 Live Link 作为 P0**：先把 FBX/glTF 增量重导入做稳；Live Link 放 P3 可选。
4. **Motion Matching 不进关键路径**：它需要 pose 特征库、轨迹预测和一套全新的资产管理，收益只对大动作库成立。
5. **保持读取兼容**：`.vmesh` 内嵌 clip、`.vskel`、`.anim.json` v1、`.animclip.json`、现有 205 个 verify 脚本与 374 个环境变量全部继续可用。任何阶段都不得要求「迁移全仓资产才能跑」。
6. **本文是方向文档，不是施工记录**：落地时在 `docs/animation_authoring_roadmap.md` / 新建的阶段文档里记录实际改动与行号，本文不追更。

---

## 8 · 与既有 roadmap 的合并关系

| 既有待办 | 并入 |
|---|---|
| `animation_authoring_roadmap.md:78-82` 的「半有」四项（曲线缓动 / 约束 / NLA 事件与曲线 / Inherit Rotation 没人读）、R10 Drivers | **P0** |
| `character_pipeline_roadmap.md` A3~A7 的分层 / 驱动层目标 | **P1**（AnimGraph 一旦落地，这些是节点而非独立系统） |
| `usability_2026-11-03.md:229-231` 的面板按任务分组、Play 改名 | **P0** 的 Animation Workspace |
| `character_ingest.md:248-259` 的四条已知边界（retarget 不搬几何、8 向只接 `_Fwd`、`weapon_` 硬编码、材质默认灰） | **P1**（前三条）/ 渲染侧另行处理（第四条） |
| `docs/remaining_work_2026-10-27.md:611` 的 `BlendTree / footIk = 0/0` | **P1 / P2** |
| 8 向动画未接、`MM_Fall_Loop` / `MM_Land` 未进状态机 | **P1**（BlendTree + HSM 后自然消失） |

---

## 9 · 验收口径

每个阶段都必须同时满足三类判据，缺一不算完成：

1. **数值自检**：新增能力写进 `AnimationSelfTest.cpp`（现 232 处 `report()`），纯函数级边界判定可脱离窗口跑；
2. **端到端验证**：`tools/verify_*` 覆盖真实编辑器 / Play 路径，不能只测函数；
3. **不回退**：全量 `run_regression.py` + 老场景逐位回归（`MYVK_ANIM_TEST=1` 的 `memcmp` 级对比传统保留）。

外加一条面向「操作性」的新指标：**完成本文 §4.1 六个任务各自的交互步数**，每个阶段记录一次。这台引擎过去把「可断言性」做到了 41% 的代码占比；下一阶段该把同样的严谨度投到「开发者能不能不用读源码就把动画做出来」。
