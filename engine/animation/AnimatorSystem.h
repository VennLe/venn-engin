#pragma once
// ============================================================
// animation/AnimatorSystem —— 推进动画时间并刷新关节矩阵
//
// 为什么要有它（2026-10-18，角色链 A0-3）：
//   在这次改动之前，`SkinnedMeshComponent::time` 在**全仓库只有一个写入点**
//   —— `editor/CharacterWindow.cpp` 的时间轴滑条。运行时没有任何系统去加
//   这个时间，于是 Game.exe 里的角色永远定格在第 0 帧。
//   这也解释了为什么"动画在动"这件事过去无法自动化：没有时间轴就没有
//   可断言的量。
//
// 职责（与 `Renderer::updateSkinning` 的分工，见
// `docs/character_pipeline_roadmap.md` §3.3）：
//   * 本类：推进 time、采样、产出 `sk.jointMatrices`
//   * Renderer：分配 jointBase、把 jointMatrices 拷进 SSBO、绑描述符
// 这样拆开之后，动画逻辑可以**不开窗口**跑（`MYVK_ANIM_TEST=1`），
// 数值断言才成立。
//
// ⚠ 每帧都要调（不只是 Play 时）：编辑器在非 Play 态也要显示"当前 time
//   处"的姿势（用户拖时间轴 / 改 clip 要立刻看到）。dt 传 0 → 不推进时间，
//   只按当前 time 重算姿势 —— 语义与拆分前 `updateSkinning` 每帧采样一致。
//
// ============================================================
// A1（2026-10-19）：`AnimatorComponent` 上线 —— 谁是 time 的权威
// ============================================================
// 两条路径，按"实体上有没有 AnimatorComponent"分：
//
//   · 没有（老场景 / 角色预览窗口的私有预览场景）
//       → 读 `SkinnedMeshComponent` 的 time/speed/playing/loop。
//         行为与 A0 **逐位相同**（这条是硬约束：老场景渲染基线不许飘）。
//   · 有
//       → 读 `AnimatorComponent` 的那四项（**权威**），然后把它们
//         **镜像**回 `SkinnedMeshComponent` 的同名字段。镜像不是可有可无的
//         同步：`Renderer::updateSkinning` 的兜底采样、`ANIM-SKIN` 日志、
//         控制台 `anim.time`、以及所有读 `sk.time` 的截图断言都吃那一份。
//         镜像的写入点**只有本文件一处** —— 多一个写入点，症状就是
//         "拖了时间轴又弹回去"。
//
// 为什么"多份 Pose"这一条 A1 不落成代码：A2 的 crossfade 需要 `m_poseA` /
//   `m_poseB` 两份采样缓冲，但 A1 只用得到一份。**刻意不加一个没人用的
//   成员** —— 空字段会被后来的人读成"混合已经支持了"（项目里"界面上能调、
//   实际没接线"比没有更糟的同一条判断）。A1 准备好的是**结构**：采样、
//   时间推进、关节矩阵输出全部收在这一个系统里，A2 只需要在这里加第二次
//   `samplePose` 和一条 `blendPose`。
// ============================================================

#include "animation/AnimController.h"
#include "animation/AnimEvent.h"
// P3（2026-11-12）：规模化 —— 并行批量采样 / LOD / 流式热度 / pose 缓存
#include "animation/AnimParallel.h"
#include "animation/AnimLod.h"
#include "animation/AnimGraph.h"      // P1：可组合求值图
#include "animation/RetargetSource.h" // P1：UE 源包（运行时重定向）
#include "animation/SkeletonContract.h" // P1：BoneMap / RetargetProfile
#include "animation/BoneAttachment.h"
#include "animation/BoneMask.h"
#include "animation/ClipEdit.h"      // P0：EditClip / ResolvedTrack / overlay
#include "animation/Constraint.h"    // P0：ConstraintStack
#include "animation/LeaderPose.h"
#include "animation/LookAt.h"
#include "animation/Pose.h"
#include "animation/SpringBone.h"
#include "animation/StrideMatch.h"
#include "animation/TwoBoneIK.h"
#include "scene/Scene.h"

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace animation {

class AnimatorSystem {
public:
    AnimatorSystem() = default;
    // P3：AnimParallelBatch 持有常驻 worker 线程，禁止按值复制。
    AnimatorSystem(const AnimatorSystem&) = delete;
    AnimatorSystem& operator=(const AnimatorSystem&) = delete;

    // 推进 + 采样。dt 的单位是秒；dt <= 0 → 只刷新姿势，不推进时间。
    // 返回本次处理的蒙皮实体数。
    int tick(scene::Scene& scene, float dt);

    // 已跑的帧数 / 上一帧的实体数 / 其中走 Animator 路径的数量
    // （调试与自检用；后两个是 A1 新加的）
    uint64_t frames() const { return m_frames; }
    int lastEntityCount() const { return m_lastEntities; }
    int lastAnimatorCount() const { return m_lastAnimators; }
    // 本帧真的跑了弹簧物理 / 真的转了头的实体数（自检与 ANIM-SPRING 锚点用）
    int lastSpringCount() const { return m_lastSpring; }
    int lastLookAtCount() const { return m_lastLookAt; }
    // 本帧真的解算了 IK 的实体数 / 其中"没落在目标上"的（够不着）
    int lastIKCount() const { return m_lastIK; }
    int lastIKMissCount() const { return m_lastIKMiss; }
    // 本帧摆好的骨骼挂点数 / 解析失败的（宿主或骨名对不上）
    int lastAttachCount() const { return m_lastAttach.placed; }
    int lastAttachUnresolved() const { return m_lastAttach.unresolved; }

    // ---- 主姿势（Leader pose，2026-11-05）----
    // 本帧配了 leaderName 的实体数 / 其中真的按 leader 摆好的 /
    // 找不到 leader（回退成自己采样）的。
    // `followers - applied - missing` 只会是"骨架还没加载完"，稳态下必须是 0。
    int lastLeaderFollowers() const { return m_lastLeader.followers; }
    int lastLeaderApplied() const { return m_lastLeader.applied; }
    int lastLeaderMissing() const { return m_lastLeader.missingLeader; }
    int lastLeaderMissingBones() const { return m_lastLeader.missingBones; }
    // 本帧真的由状态机驱动的实体数（A2b）
    int lastControllerCount() const { return m_lastControllers; }
    // 本帧状态机采纳的转移总数
    int lastTransitionCount() const { return m_lastTransitions; }
    // 本帧配了附加层的实体数 / 其中真的混合了至少一层的（B1）
    // 两者之差 = "配了层但一段都没生效"（clip 空 / weight 0 / 遮罩一根都
    // 没命中），这是配错时最常见的形态，必须能从日志一眼看出来。
    int lastLayerCount() const { return m_lastLayers; }
    int lastLayerApplied() const { return m_lastLayersApplied; }
    // 本帧发出的事件数（B2）。与 `eventsThisFrame()` 直接相关：
    // 前者给日志/断言，后者给消费方（脚本 / 音频 / 特效）。
    int lastEventCount() const { return m_lastEvents; }
    // ---- P0 作者链（2026-11-10）----
    // 本帧真的把 EditClip 叠到底座上的实体数 / 写过的通道数 /
    // 约束栈真的改过 pose 的条数。三个都是 0 时整条作者链没接线，
    // 与「配了路径但文件读不到」是同一类故障，日志里能一眼分开。
    int lastEditOverlayCount() const { return m_lastEditOverlays; }
    int lastEditChannelCount() const { return m_lastEditChannels; }
    int lastConstraintAppliedCount() const { return m_lastConstraintsApplied; }
    // ---- P1 可组合求值图（2026-11-10）----
    // 配了图的实体数 / 其中真的由图产出底座的 / 图内节点数合计 /
    // 本帧发生的图热重载次数。全 0 = 老场景（走九段老路径）。
    int lastGraphCount() const { return m_lastGraphs; }
    int lastGraphApplied() const { return m_lastGraphsApplied; }
    int lastGraphNodes() const { return m_lastGraphNodes; }
    const std::string& lastGraphProblem() const { return m_lastGraphProblem; }
    // ---- P2 工业能力 + 调试（2026-11-11）----
    // 打开后：每帧收集节点权重 / 姿势摘要、录 Rewind 帧、打 `ANIM-P2`
    // 锚点。默认关（老场景与 P1 图场景零新增日志），编辑器面板的开关、
    // 环境变量 `MYVK_ANIM_P2_DEBUG=1`、自检都可以打开它。
    void setDebugCapture(bool on);
    bool debugCapture() const { return m_debugCapture; }
    const AnimGraphDebug& lastGraphDebug() const { return m_lastDebug; }
    const AnimGraphRecorder* recorder(uint32_t entityId) const;
    int lastMontageCount() const { return m_lastP2Montages; }
    int lastWarpCount() const { return m_lastP2Warps; }
    int lastGraphIKCount() const { return m_lastP2IKs; }
    // 用录制的参数 + 节点播放头重跑一遍图求值器，输出姿势摘要。
    // 返回 false = 没这个实体 / 没这一帧 / 图已失效。
    bool replayRecordedFrame(uint32_t entityId, uint64_t frame,
                             uint64_t& digestOut);
    // 编辑器调试面板直接改某个实体的 vec3 图参数（IK / warp 目标点）。
    // 不写回组件，所以存盘不会把调试时的目标点固化进场景。
    void setGraphVec3(uint32_t entityId, const std::string& name,
                      const glm::vec3& v);
    // 本帧真的提取了根运动位移的实体数（B3）。注意它统计的是
    // **"提到了非零增量"**，不是"配了 rootMotion ≠ Off" —— 两者之差 =
    // 配了但一步没走（骨选错 / 动画是原地做的 / 第一帧）。
    int lastRootMotionCount() const { return m_lastRootMotion; }
    // ---- NLA（R9，2026-10-29）----
    // 本帧配了 NLA 轨的实体数 / 时间轴上**摆了几条** strip / 其中真的
    // 混进姿势的 / 想混但混不进去的。
    // `strips` 与 `applied` 之差**不是**错误：区间外的 strip 天然不生效。
    // 真正要看的是 `skipped` —— 它只统计"落在区间内、却因为配置问题没生效"
    // 的那些（clip 名找不到 / 遮罩一根骨没命中 / span 为 0）。
    int lastNlaCount() const { return m_lastNla; }
    int lastNlaStripCount() const { return m_lastNlaStrips; }
    int lastNlaApplied() const { return m_lastNlaApplied; }
    int lastNlaSkipped() const { return m_lastNlaSkipped; }
    const std::string& lastNlaProblem() const { return m_lastNlaProblem; }
    // 本帧最近一次提取用的骨名 + 位移量（ANIM-ROOTMOTION 锚点用）。
    const std::string& lastRootBone() const { return m_lastRootBone; }

    // ---- 相位速率曲线（A4b，2026-10-30）----
    //
    // 开着的时候，**推进播放头**这一步不再是 `time += dt * speed`，而是
    // "按相位积分"：承重期的播放速率按 `nominal / v(φ)` 微调，让脚在世界
    // 里真的钉住（不只是**平均**不滑）。见 `StridePhaseCurve` 的注释。
    //
    // ⚠ 默认**关**。它改变的是所有循环 clip 的播放头轨迹，逐位基线会飘
    //   （`verify_procanim` / `verify_anim_runtime` 的 time 断言都吃这个）。
    //   所以它是一个**显式开关**，由应用层打开，而不是"默认更好就默认开"。
    // ⚠ 与 `Locomotion` 的 `strideMatch` 是**两层**，不是二选一：
    //   · `strideMatch` 决定 `speed`（常量倍率，收掉平均滑步）；
    //   · 本开关决定 `speed` 在一圈内怎么分配（收掉残余起伏）。
    //   只开本开关、不开 strideMatch 时，基准速率是 1× —— 不会被放大。
    void setStrideCurve(bool on) { m_strideCurveOn = on; }
    bool strideCurveOn() const { return m_strideCurveOn; }
    // 本帧真的按相位曲线推进了播放头的实体数（0 而开关是开的 = 量不出曲线）
    int lastStrideCurveCount() const { return m_lastStrideCurve; }

    // ---- P3 规模化（2026-11-12）----
    //
    // 三个开关**默认全关**：关的时候 tick 连这些对象都不查，老场景与
    // P0/P1/P2 场景逐位不变。开启时各自只做「少算」不做「算得不同」：
    //   · parallel → 主循环前把可精确复现的实体收成一批，worker 池并行
    //     采样底座姿势，主循环命中缓存直接取用（同一份 samplePose）；
    //   · lod      → 按距离降频，未到期的帧直接沿用上一帧 jointMatrices；
    //   · cache    → 输入签名未变的纯 clip 实体整帧跳过求值。
    // ⚠ 三者可以任意组合；组合时先 LOD 再 cache 再 parallel。
    void setParallelSampling(bool on, int threads = 0);
    bool parallelSampling() const { return m_p3Parallel; }
    void setAnimLod(bool on) { m_p3Lod = on; }
    bool animLod() const { return m_p3Lod; }
    void setPoseCaching(bool on) { m_p3Cache = on; }
    bool poseCaching() const { return m_p3Cache; }
    // 只打开「tick 计时 + ANIM-P3 汇总」，**完全不改求值行为**。
    // 这是 perf 对照组的基准：关闭并行时也要量得到同一个数。
    void setMeasure(bool on) { m_p3Measure = on; }
    bool measure() const { return m_p3Measure; }
    double accumulatedTickUs() const { return m_p3TickUs; }
    int measuredFrames() const { return m_p3TickFrames; }
    void resetMeasurement() { m_p3TickUs = 0.0; m_p3TickFrames = 0; }
    // LOD 的距离原点（相机位置）。默认世界原点，EditorApp 可按帧喂。
    void setLodCamera(const glm::vec3& p) { m_lodCamera = p; }
    const glm::vec3& lodCamera() const { return m_lodCamera; }

    const AnimParallelStats& lastParallelStats() const { return m_lastParallel; }
    const AnimLodStats& lastLodStats() const { return m_lod.stats(); }
    const PoseCacheStats& lastPoseCacheStats() const {
        return m_poseCache.stats();
    }
    const ClipStreamStats& lastStreamStats() const {
        return m_streamer.stats();
    }
    int lastParallelHits() const { return m_p3Hits; }
    int lastParallelMisses() const { return m_p3Misses; }
    int lastP3Skipped() const { return m_p3Skipped; }

    // ---- 本帧发出的事件（B2，2026-10-26）----
    //
    // 每次 `tick` 开头清空，逐条 push。**消费方必须在同一帧里读完**
    // （下一帧就被清掉了）—— 这是刻意的：事件是"这一帧发生的事"，
    // 攒起来让下游"稍后处理"会让音效晚一帧、伤害判定在死亡之后才结算。
    //
    // ⚠ 引擎内部**不消费**这个数组，只打 `ANIM-EVENT` 锚点。谁是消费方
    //   由应用层决定（`runtime/RuntimeApp` 或脚本）—— 引擎里塞一个默认
    //   实现（比如"自动播音效"）会让"没接线的系统"看起来像接好了。
    const std::vector<FiredAnimEvent>& eventsThisFrame() const {
        return m_frameEvents;
    }

private:
    // 采样缓冲（复用，避免每帧分配）。
    //   m_pose      = 目标 clip 的姿势（每帧都采）
    //   m_poseFrom  = 过渡 / 混合空间里**另一段**的姿势（fading 或
    //                 blending 时采；两者互斥，共用一份缓冲）
    //   m_poseMix   = blendPose 的输出（同样两者共用）
    // 三份都要**成员**而不是局部变量：blendPose 的输出不能与输入同址，
    // 而每帧构造 Pose 会反复分配 3 × jointCount 个向量。
    Pose m_pose;
    Pose m_poseFrom;
    Pose m_poseMix;
    // `ANIM-BLEND begin` 的节流（2026-11-06）。
    //
    // 语义是"**开始**混合的那一帧打一条"，不是"每帧一条"：走路时混合空间
    // 一直在跑，每帧一条日志等于每帧一次 I/O，而 I/O 会把帧节奏拖出尖刺
    // （实测 `verify_frame_pacing` 的 p90 直接翻倍、不锁 vsync 的对照从
    // 200+ fps 掉到 104）。这两个位配合来判"上一次有没有在混"。
    bool m_blendedThisTick = false;   // 本帧有实体在混
    bool m_blendLogArmed = false;     // 本帧允许打一条 begin（上一帧没混）
    // 上一次打 `ANIM-BLEND begin` 的帧号。
    //
    // 光靠"上一帧没混"还不够：速度在混合区边缘抖动时，混合开关会**每
    // 几帧翻转一次**，于是 begin 也跟着每几帧打一条 —— 实测 40 ms 的帧
    // 尖刺中位间隔正好等于日志间隔（`verify_frame_pacing` 的 A4 从 0/128
    // 涨到 52/126）。0.5 s 的最短间隔把 I/O 挡在帧节奏之外：这条锚点是
    // "混合真的发生过"的证据，不是逐帧遥测。
    unsigned long long m_lastBlendLogFrame = 0;
    // 附加层采样缓冲（B1）。与上面三份同理：**成员**而不是局部变量，
    // 否则每帧每层都要分配 3 × jointCount 个向量（4 层 × 63 骨 × 60 fps
    // = 每秒 4.5 万次分配）。
    Pose m_poseLayer;

    // ---- 表演层后处理（L2 LookAt / L1 IK / L4 弹簧骨）----
    //
    // 三者最终都落在 `Pose::rotation` 上（**局部**旋转），所以必须在
    // `poseToJoints` 之前跑 —— 写进世界矩阵就没有"再 FK 一次"的机会了。
    // 区别只在**改几根骨**：
    //   · LookAt   一根（头 / 颈）
    //   · IK       两根（root + mid；末端那根只被读，不被写）
    //   · 弹簧骨   一条前缀链上的 N 根（每根一个四元数）
    // 三者**都不写平移**：骨长不变是 FK 的前提，也是"脚落在目标上"能用
    // 余弦定理解的前提。
    //
    // ⚠ 顺序是 **LookAt → IK → 弹簧骨**，三条理由：
    //   ① LookAt 与 IK 都是"目标驱动"的旋转修正，弹簧骨是**动力学**；
    //      动力学必须读"最终姿势"，否则头发会慢一帧（反向时快速转头能
    //      看到头发慢半拍）。
    //   ② IK 排在 LookAt 之后：接触约束（脚落地、手握物）应该是最接近
    //      最终姿势的那一层修正 —— 它要吃掉前面所有层留下的误差。
    //   ③ 前两层默认不重叠（腿/臂 vs 头），但**不假设**它们不重叠：
    //      `rootBone` 完全可以配成 `neck` —— 那时顺序就有语义（LookAt 先
    //      摆头，IK 再按目标校正）。固定顺序的价值不是"反正互不影响"，
    //      而是"同一帧两次求值逐位相同"这条可断言的性质（
    //      `ik_deterministic` 断的就是它）。
    void applyPerformance(const assets::Skeleton& skel, Pose& pose,
                          uint32_t entityId, float dt,
                          const ecs::LookAtComponent* la,
                          const ecs::TwoBoneIKComponent* ik,
                          const ecs::SpringBoneComponent* sb);

    // ---- 附加动画层（B1，2026-10-26）----
    //
    // 就地改 `pose`：逐层采样 → 按骨骼遮罩混合进 pose。
    //
    // ⚠ 必须在 `applyPerformance` **之前**、`poseToJoints` 之前：
    //   弹簧骨/LookAt/IK 都要读"最终姿势"，否则头发会跟着底座（下半身）
    //   的头走、脚部 IK 会把上层动画的腿又拉回去。
    // ⚠ 这里**只写局部 TRS**，不碰平移以外的世界量 —— 与表演层同一个理由。
    //
    // 返回本帧真的混合进去的层数（0 = 一层都没生效）。
    int applyLayers(const assets::Skeleton& skel, Pose& pose,
                    ecs::AnimatorComponent& an, float dt, bool advance,
                    uint32_t entityId);

    // ---- NLA（R9，2026-10-29）----
    //
    // 就地改 `pose`：推进 `an.nlaTime`，然后把时间轴上此刻有效的 strip
    // 逐条盖上去。返回本帧真的混进去的 strip 数。
    //
    // ⚠ 位置是硬约束：**在底座之后、`applyLayers` 之前**。
    //   理由是"谁盖住谁"：底座是玩法权威（idle/run/attack 由代码决定），
    //   NLA 是作者排好的演出叠加，层（B1）是表演性质的覆盖（挥手/瞄准）。
    //   三者从下往上的优先级正好是这个顺序。反过来的话，一条 weight=1 的
    //   strip 会让角色**再也攻击不了**（状态机切了 clip，姿势被 NLA 盖回）。
    // ⚠ 空 `nlaTracks` 时本函数立刻返回（**逐位不变**，老场景一帧不变）。
    int applyNla(const assets::Skeleton& skel, Pose& pose,
                 ecs::AnimatorComponent& an, float dt, bool advance);

    // ---- 动画事件分发（B2，2026-10-26）----
    //
    // 把 `track` 在 `[prevTime, newTime)` 里跨过的事件全部 push 进
    // `m_frameEvents`。纯粹的"落库"动作，判定本身在
    // `animation::collectAnimEvents`（那是能脱离场景跑用例的纯函数）。
    //
    // `layer` 非空 → 事件带上层名（附加层的事件要能和底座区分开，
    // 否则"上层挥拳的 Hit 事件"会被当成底座跑步的）。
    void dispatchEvents(const AnimEventTrack& track, float prevTime,
                        float newTime, float duration, bool looped,
                        uint32_t entityId, const std::string& layer);
    // 一次分发最多 push 多少条（防一个巨大 dt 把日志/队列打爆）。超出的
    // 只计数不发 —— 判据是"稳态下一次跨圈的事件数远小于它"。
    static constexpr int kMaxEventsPerDispatch = 32;
    std::vector<int> m_eventScratch;   // collectAnimEvents 的输出缓冲

    // ---- 根运动（B3，2026-10-26）----
    //
    // 就地改 `pose`（把增量扣掉 = in-place），并按 mode 决定要不要写
    // `TransformComponent`。返回"本帧真的提到了位移"。
    //
    // ⚠ 位置是硬约束：**在 applyPerformance 之后、poseToJoints 之前**。
    //   取的是"最终姿势"里根骨的世界矩阵 —— 否则 IK / 弹簧骨算完之后
    //   根骨的位置跟渲染出来的差一点点，位移会缓慢打滑。
    // ⚠ `wrapped` = 这一帧播放头刚回绕过 → **增量必须丢弃**（见 RootMotion.h）。
    // ⚠ `advance == false`（编辑器非 Play）时也不提取：拖时间轴 = 任意跳帧，
    //   每一跳都会被当成一次位移，角色会跟着滑条在场景里乱窜。
    bool applyRootMotion(const assets::Skeleton& skel, Pose& pose,
                         ecs::AnimatorComponent& an,
                         ecs::TransformComponent* tf, bool wrapped,
                         bool advance);

    // 遮罩解算缓存。key = 骨架地址 + spec 摘要 —— 同一具骨架被 20 个角色
    // 共用时只算一次（每次算要沿父链走 n·depth 步）。
    // ⚠ 用 `std::map` 而不是 `unordered_map`：返回的是**引用**，
    //   unordered_map rehash 会让引用失效（与 rigFor 同一个坑）。
    const BoneMask& maskFor(const assets::Skeleton& skel,
                            const BoneMaskSpec& spec);
    std::map<std::string, BoneMask> m_maskCache;

    // NLA 求值的临时缓冲（采样姿势 / rest 基准 / 遮罩缓存）。
    // 由系统持有一份就够 —— 求值是逐实体串行的，不存在重入。
    NlaScratch m_nlaScratch;

    // 弹簧拓扑缓存。key = (骨架, 前缀表) —— 同一角色实例化多次时共用一份，
    // 不然每个实例都要做一次静止姿势 FK。
    struct RigKey {
        const assets::Skeleton* skel = nullptr;
        std::string prefixes;
        bool operator<(const RigKey& o) const {
            if (skel != o.skel) return skel < o.skel;
            return prefixes < o.prefixes;
        }
    };
    const SpringRig& rigFor(const assets::Skeleton& skel,
                            const std::vector<std::string>& prefixes);
    std::map<RigKey, SpringRig> m_rigCache;

    // ---- 主姿势（Leader pose，2026-11-05）----
    //
    // 把本帧 leader 产出的**局部姿态**按骨名搬到 follower 上，再算 follower
    // 自己的关节矩阵（见 `animation/LeaderPose.h` 的完整说明）。
    //
    // ⚠ 位置是硬约束：**在主遍历之后、骨骼挂点之前**。
    //   · 在遍历之后：follower 的姿势源是 leader **这一帧**刚算出来的结果，
    //     不能反过来（那要么差一帧，要么依赖实体顺序）；
    //   · 在挂点之前：挂点读的是 `jointMatrices`，晚一步就是"帽子跟着
    //     上一帧的头走"。
    LeaderPoseStats applyLeaderPoses(scene::Scene& scene, int followersPlanned,
                                     int preMissed,
                                     const std::string& preProblem);

    // follower 实体 id → leader 实体 id（每帧由预扫描重建）。
    std::unordered_map<uint32_t, uint32_t> m_leaderOf;
    // 本帧**被指为 leader** 的实体。只有它们需要在算完姿势后留一份副本
    // —— 没有 follower 指过来时零拷贝，老场景的开销严格为 0。
    std::unordered_set<uint32_t> m_leadersWanted;
    // 本帧主遍历留下的姿态副本。**只在内存里**：姿势是"这一帧正在发生的
    // 事"，读档时不该恢复。
    std::unordered_map<uint32_t, Pose> m_leaderPoses;
    LeaderPoseStats m_lastLeader;

    // 每角色运行时状态。按 `Entity::id` 索引（**只在内存里**）：
    // 质点位置与"上一帧施加的偏转"都是"这一帧正在发生的事"，不进存档。
    // 实体删除后由 cleanupStates 清掉 —— 不清理的话，长时间编辑会一直涨。
    std::unordered_map<uint32_t, SpringBoneState> m_spring;
    std::unordered_map<uint32_t, LookAtState> m_lookAt;
    void cleanupStates(const std::vector<uint32_t>& seen);

    // ---- 控制器资产的加载缓存（A2b）----
    // key = `AnimatorComponent::controllerPath` 原样字符串。
    // **按路径缓存而不是按实体**：同一份 humanoid.anim.json 被 20 个角色
    // 引用时只该解析一次 JSON。用 `shared_ptr` 是因为失败也要缓存
    // （`error` 非空的对象）—— 不缓存失败的话，配错路径的实体每帧都会
    // 重新 fopen 一次，20 个角色 = 每秒 1200 次失败的磁盘访问。
    const AnimController* controllerFor(const std::string& path);
    std::map<std::string, std::shared_ptr<AnimController>> m_ctlCache;

    // ---- P0 作者链资产缓存（2026-11-10）----
    //
    // 两级缓存，理由与 `controllerFor` 相同但多一层：
    //   · 文件级（按路径）：一份 `.anim.json` / `venn.constraints` 被 20 个
    //     角色引用时只该 fopen 一次；**失败也缓存**，配错路径不该每帧 I/O。
    //   · 骨架级（按 `const Skeleton*`）：`resolveEditTracks` 要把骨名解析成
    //     下标，`loadConstraints` 要按当前骨架解析骨名 —— 同一份资产用在
    //     两具不同骨架上时解析结果不同，不能共用。
    //
    // mtime 热重载：编辑器存盘后 Play 不用重启。每帧对**同一个路径**只
    // stat 一次（`checkedFrame`），20 个角色共用一个文件 = 每帧 1 次 stat。
    // ⚠ 空路径永远不进这两个函数 —— 老场景连 stat 都不做。
    struct EditFile {
        std::filesystem::file_time_type stamp{};
        uint64_t checkedFrame = 0;
        bool valid = false;
        // 文件不存在 / 不可 stat 时打一次诊断，别每帧刷日志。文件后来出现
        // （或修好路径）时清掉，让下次失败还能重新报一次。
        bool missLogged = false;
        EditClip clip;
        int eased = 0;
    };
    struct ConFile {
        std::filesystem::file_time_type stamp{};
        uint64_t checkedFrame = 0;
        bool valid = false;
        bool missLogged = false;
    };
    const std::vector<ResolvedTrack>* editClipFor(
        const std::string& path, const assets::Skeleton& skel);
    const ConstraintStack* constraintsFor(
        const std::string& path, const assets::Skeleton& skel);
    std::map<std::string, EditFile> m_editFiles;
    std::map<std::string,
             std::map<const assets::Skeleton*, std::vector<ResolvedTrack>>>
        m_editResolved;
    std::map<std::string, ConFile> m_conFiles;
    std::map<std::string,
             std::map<const assets::Skeleton*, ConstraintStack>> m_conCache;

    // ---- P1 图求值资产缓存（2026-11-10）----
    //
    // 与 P0 同样的两级 / mtime 纪律，多两样东西：
    //   · `RetargetSource` 是 9.6 MB 的 UE 包，**按路径全局共享**（不是按图、
    //     也不是按实体）—— 20 个角色用同一个包只解析一次；
    //   · `BoneMap::resolved` 绑具体骨架，所以按骨架各存一份解析结果。
    // ⚠ 空 `graphPath` 永远不进 `graphFor`，老场景连 stat 都不做。
    // ⚠ 缓存键是 `graphPath + '\n' + boneMapPath`：在 Inspector 里换一张
    //   BoneMap 必须命中**另一个** GraphFile，否则会一直用旧映射（判据④）。
    //   profileStamp / boneMapStamp 让「只改了映射或策略文件、图本身没动」
    //   也能触发热重载 —— 否则改 BoneMap 存盘后视口不会实时更新。
    struct GraphFile {
        std::filesystem::file_time_type stamp{};        // 图
        std::filesystem::file_time_type profileStamp{}; // RetargetProfile
        std::filesystem::file_time_type boneMapStamp{}; // BoneMap
        uint64_t checkedFrame = 0;
        uint64_t revision = 0;
        bool valid = false;
        bool missLogged = false;
        bool loadedOnce = false;      // 坏图不在每帧反复解析，等 mtime 变了再试
        AnimGraph graph;
        RetargetProfile profile;
        std::shared_ptr<RetargetSource> source;
        BoneMap boneMap;             // 内置模板（boneMapPath 为空时）
    };
    GraphFile* graphFor(const std::string& graphPath,
                        const std::string& boneMapPath,
                        const assets::Skeleton& skel);
    std::map<std::string, GraphFile> m_graphFiles;
    std::map<std::string, std::shared_ptr<RetargetSource>> m_retargetSources;
    // 每实体一份图运行时状态（播放头 / 状态机当前态）。按实体 id 存，
    // 图热重载时只清受影响实体的 revision，不整体重置（否则所有角色
    // 会在某个人改图那一帧一起跳回第 0 帧）。
    std::map<uint32_t, AnimGraphInstance> m_graphInstances;
    int m_lastGraphs = 0;
    int m_lastGraphsApplied = 0;
    int m_lastGraphNodes = 0;
    std::string m_lastGraphProblem;

    // ---- P2 调试 / Rewind（2026-11-11）----
    // 只在 `m_debugCapture` 打开时创建 recorder，且只对真的走图路径的实体
    // 创建。老场景一个字节都不多。
    bool m_debugCapture = false;
    AnimGraphDebug m_lastDebug;
    std::map<uint32_t, std::shared_ptr<AnimGraphRecorder>> m_recorders;
    struct GraphEntityRef {
        const assets::Skeleton* skel = nullptr;
        std::string graphPath;
        std::string boneMapPath;
    };
    std::map<uint32_t, GraphEntityRef> m_graphEntityRefs;
    // 自动化钩子 `MYVK_ANIM_P2_TRIGGER="Attack@30,Snapshot@60"`，
    // 每帧检查一次；交互入口是 `AnimatorComponent::graphTriggers`。
    std::vector<std::pair<uint64_t, std::string>> m_scriptedTriggers;
    bool m_scriptedTriggersLoaded = false;
    int m_lastP2Montages = 0;
    int m_lastP2Warps = 0;
    int m_lastP2IKs = 0;

    // ---- 相位速率曲线的缓存（A4b）----
    //
    // key = 骨架地址 + clip 名 + **时长（毫秒）**。
    //   带时长是必须的：同一个 clip 名被重新烤过（时长变了）还留旧曲线的话，
    //   查表用的是旧相位 —— 症状是"改了动画，滑步忽然回来了"，而日志上
    //   `ANIM-STRIDE-CURVE` 一切正常（它只报"量过"）。
    // 量一次要采样 60~480 帧全身 FK，所以只在新 clip 时量。
    // 量失败（不是步态 / 非人形）也**缓存**（存一条 invalid），否则那个实体
    // 会每帧重量一次。
    // ⚠ 用 `std::map`：与 maskFor / rigFor 同一个理由（返回引用，rehash 会
    //   让引用失效）。不过这里返回的是 `const*` 且只在函数内用，风险更低。
    const StridePhaseCurve* strideCurveFor(const assets::Skeleton& skel,
                                           const assets::AnimationClip& clip);
    std::map<std::string, StridePhaseCurve> m_strideCurves;
    bool m_strideCurveOn = false;
    int m_lastStrideCurve = 0;

    uint64_t m_frames = 0;
    // 真实帧间隔（秒）。**只给物理用**，见 tick 里的说明。
    std::chrono::steady_clock::time_point m_lastWall{};
    float m_wallDt = 0.0f;
    int m_lastEntities = 0;
    int m_lastAnimators = 0;     // 其中挂了 AnimatorComponent 的
    int m_lastSpring = 0;        // 本帧真的跑了物理的实体数（ANIM-SPRING 用）
    int m_lastLookAt = 0;        // 本帧真的转了头的实体数
    int m_lastIK = 0;            // 本帧真的解算了 IK 的实体数
    int m_lastIKMiss = 0;        // 其中够不着的（目标超出可达范围）
    // ANIM-IK 锚点用的"最后一个实体的账"。只报最后一个是刻意的：
    // 同时有 20 个角色在跑时，逐条打印会把日志读成"20 个不同的问题"，
    // 而实际只关心"有没有生效 + 差多少"（自检走数值断言，不看日志）。
    float m_lastIKTarget = 0.0f;
    float m_lastIKActual = 0.0f;
    float m_lastIKBend = 0.0f;
    std::string m_lastIKEndBone;
    AttachmentStats m_lastAttach;
    // 上一帧的挂点解析失败数 —— 只在**变化**时打日志。
    // 放成员而不是函数内 static：两个场景会共用一个计数，自检里立刻串味。
    int m_lastAttachUnresolvedSeen = 0;
    int m_lastControllers = 0;   // 本帧真的被状态机驱动的实体数
    int m_lastTransitions = 0;   // 本帧采纳的转移总数
    int m_lastLayers = 0;        // 本帧配了附加层的实体数
    int m_lastLayersApplied = 0; // 其中真的混进去至少一层的
    // NLA（R9）：配了轨的实体数 / 本帧真的混进去的 strip 总数 /
    // 想混但混不进去的（clip 名错、遮罩空、包络端点）。
    // `strips` 与 `applied` **同时报**是刻意的：它们是"配了几条"和
    // "几条真的生效"，两者相等才是正常的；`skipped` 单独一列而不并进
    // `applied` 的反面 —— "区间外"的 strip 也不生效，但那是正常的。
    int m_lastNla = 0;
    int m_lastNlaStrips = 0;
    int m_lastNlaApplied = 0;
    int m_lastNlaSkipped = 0;
    std::string m_lastNlaProblem;   // 本帧第一个问题（clip:xxx / mask:empty）
    int m_lastEvents = 0;        // 本帧发出的事件数（B2）
    // P0 作者链：本帧叠加 / 写通道 / 约束生效的计数（tick 开头清零）
    int m_lastEditOverlays = 0;
    int m_lastEditChannels = 0;
    int m_lastConstraintsApplied = 0;
    std::vector<FiredAnimEvent> m_frameEvents;   // 本帧的事件（tick 开头清空）
    int m_lastRootMotion = 0;    // 本帧真的提到了非零根位移的实体数（B3）
    std::string m_lastRootBone;  // 最近一次用到的根骨名（"配错了没"只能靠它）
    float m_lastRootDist = 0.0f; // 最近一次的位移模长（米）
    float m_lastRootYaw = 0.0f;  // 最近一次的朝向增量（弧度）
    bool m_rootBoneMissing = false;  // 本帧有实体填了骨名但找不到（B3）

    // ---- P3 规模化状态 -------------------------------------------------
    // ⚠ `m_parallel` 持有常驻 worker 线程，因此 AnimatorSystem 不可拷贝
    //   （本来也没有拷贝点；这里显式删掉，避免将来有人按值传系统）。
    bool m_p3Parallel = false;
    bool m_p3Lod = false;
    bool m_p3Cache = false;
    bool m_p3Measure = false;
    double m_p3TickUs = 0.0;      // 累计 tick 墙钟（微秒）
    int m_p3TickFrames = 0;
    std::chrono::steady_clock::time_point m_p3TickStart{};
    glm::vec3 m_lodCamera{0.0f};
    float m_p3Clock = 0.0f;      // LOD 用的单调时钟（dt 累加，自检可复现）
    AnimParallelBatch m_parallel{1};
    AnimLodController m_lod;
    ClipStreamer m_streamer;
    PoseCache m_poseCache;

    std::vector<AnimSampleRequest> m_p3Requests;   // 本帧预扫描的请求
    std::vector<Pose> m_p3Poses;                   // 与请求同序的输出
    // entityId → m_p3Requests 下标。用 map 而不是 unordered_map 只为
    // 与本项目其它缓存一致（数量小，差异常数级）。
    std::map<uint32_t, std::size_t> m_p3Index;
    AnimParallelStats m_lastParallel;
    int m_p3Hits = 0;
    int m_p3Misses = 0;
    int m_p3Skipped = 0;        // LOD + PoseCache 跳过的实体合计
    // 预扫描：只挑「主循环里 time 能被精确预测、且没有额外姿态源」的实体。
    // 返回是否收进批次。
    bool queueParallelSample(uint32_t entityId, ecs::AnimatorComponent* an,
                             ecs::SkinnedMeshComponent& sk, float dt,
                             bool advance);
};

} // namespace animation
