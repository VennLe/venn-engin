#pragma once
// ============================================================
// ai/Perception —— 感知的纯几何层（P0-2）
//
// ------------------------------------------------------------
// 它补的是什么洞
// ------------------------------------------------------------
// 行为树的"条件"节点要问的问题其实只有几个：`看得见目标吗` / `距离多少`
// / `在攻击范围内吗` / `上次看到是什么时候`。而"发现玩家"这件事**没有
// 感知就无从写起** —— 这是行为树落地时最容易被漏掉的前置。
//
// ------------------------------------------------------------
// 为什么是"缓存到黑板"而不是"每个条件节点各查一次"
// ------------------------------------------------------------
// 一次树 tick 里，`visible` 这个条件可能被问很多遍（Selector 的每个分支
// 都在问）。而视锥判定要遍历候选目标、遮挡还要打射线 —— 那是本轮最贵的
// 一件事。所以桥层**每 N 帧跑一次感知**，把结果写进黑板：
//
//   visible / target / targetDist / lastSeenPos / lastSeenTime
//
// 条件节点只读黑板（O(1) 的键查找）。这也顺带解决了"AI 的记忆必须能存档"
// —— 黑板本来就要序列化，而组件运行态不存。
//
// ------------------------------------------------------------
// 边界
// ------------------------------------------------------------
// 本层是**纯几何**：视锥（角度 + 距离）+ 遮挡回调。它**不认识** physics，
// 也不认识 ecs —— 遮挡射线由宿主提供（`PhysicsWorld::raycast` 已有）。
// 这样 `--selftest ai` 不需要物理世界就能跑完。
//
// ------------------------------------------------------------
// 两条确定性纪律
// ------------------------------------------------------------
//   ① 候选目标**按下标**遍历；同距离时按**下标**决胜（与 RVO 的
//     `(timeToImpact, index)` 双键 tie-break 同一条纪律）——否则"两个敌人
//     一样远时选了谁"会随遍历顺序漂移。
//   ② 记忆衰减只用 `dt` 累加，不读墙上时间。
// ============================================================

#include "ai/BehaviorTree.h"

#include <cstdint>
#include <functional>
#include <vector>

namespace ai {

// ---------------------------------------------------------------- 参数

struct PerceptionParams {
    float viewDistance = 12.0f;   // 视距（米）
    // 视野半角（**度**，0..180）。180 = 全向（只剩距离与遮挡）。
    float viewHalfAngle = 60.0f;
    // 记忆时长（秒）：目标丢失后 `lastSeenPos` 还保留多久。<= 0 = 不记忆。
    float memorySeconds = 3.0f;
    // 贴身距离：这么近以内**不看角度**（被摸到了）。0 = 关掉这条。
    float proximity = 1.5f;
    // 垂直方向容差（米）。Z-up 引擎里楼层是常见误判来源：
    // 楼上的敌人不该"看见"楼下的目标。<= 0 = 不判。
    float verticalTolerance = 3.0f;
};

// ---------------------------------------------------------------- 候选

// 一个候选目标的几何快照（桥层从 ecs 现算后填进来）。
struct PerceiveTarget {
    uint32_t entityId = 0xFFFFFFFFu;
    uint32_t entityGen = 0;
    float x = 0.0f, y = 0.0f, z = 0.0f;
    // 是否与观察者**敌对**。⚠ 感知层**不自己判阵营** —— 阵营语义在
    // `gameplay/Team`，桥层用 `GameplayRuntime::isEnemyOf` 填这个字段。
    // 感知只负责几何，"是不是敌人"是玩法的事。
    bool hostile = true;
};

// 遮挡查询回调：`true` = 这条线段被挡住了。
// 宿主用 `PhysicsWorld::raycast` 实现；**空回调 = 不判遮挡**（只看视锥）。
using OcclusionFn = std::function<bool(float ax, float ay, float az, float bx, float by,
                                       float bz)>;

// ---------------------------------------------------------------- 结果

// 感知一次的结果。桥层把它写进黑板。
struct PerceptionResult {
    bool visible = false;         // 这一帧看得见吗
    uint32_t targetId = 0xFFFFFFFFu;
    uint32_t targetGen = 0;
    float targetDist = 0.0f;      // 到目标的距离（看不见时是 0，不是"上一次的距离"）
    float lastSeenX = 0.0f, lastSeenY = 0.0f, lastSeenZ = 0.0f;
    float lastSeenTime = -1.0f;   // 什么时候看到的（感知自己的时钟）；< 0 = 从没看到
    bool hasLastSeen = false;
};

// ---------------------------------------------------------------- 记忆

// 跨帧的感知状态（**不存盘** —— 记忆本身在黑板里，这里只是推进用的时钟）。
struct PerceptionState {
    float clock = 0.0f;   // 感知时钟（秒），每次 `aiPerceive` 累加 dt
};

// ---------------------------------------------------------------- 纯函数

// 视锥判定（不含遮挡）。纯几何，自检直接钉它。
//
// `eye` / `forward` 是观察者；`forward` **必须是单位向量**（桥层负责归一化，
// 这里不再归一化 —— 归一化两次的代价可以忽略，但"传进来的不是单位向量
// 时结果悄悄错了"更糟；桥层漏了归一化会在自检里被钉出来）。
//
// `proximity` 内不看角度。`verticalTolerance` > 0 时，垂直差超过它直接判不可见
// （**优先于**视锥判定：楼上楼下先排除，省掉一次角度计算）。
bool aiInViewCone(float eyeX, float eyeY, float eyeZ, float fwdX, float fwdY, float fwdZ,
                  float tx, float ty, float tz, const PerceptionParams& p);

// 跑一次感知。`state.clock` 累加 `dt`。
//
// 规则（顺序即优先级，写死是为了确定性）：
//   ① 只在 `hostile` 的候选里找（友军不该被"发现"）；
//   ② 视锥 + 遮挡都过才算看得见；
//   ③ 多个可见时取**最近**的；一样近取**下标小**的；
//   ④ 一个都看不见但记忆未过期 → `visible = false` 且 `hasLastSeen = true`
//      （"我记得他在那边"，追击节点靠这个回到最后位置）。
//
// ⚠ 返回值 `visible` 是"**这一帧**看得见"，不是"曾经看见过"。
//   两者混淆的症状是"敌人隔着墙还在朝你开枪"。
PerceptionResult aiPerceive(const PerceptionParams& p, const PerceptionState& state,
                            float eyeX, float eyeY, float eyeZ, float fwdX, float fwdY,
                            float fwdZ, const std::vector<PerceiveTarget>& targets,
                            const OcclusionFn& occluded, float dt);

// 把结果写进黑板（键名约定见 `ai` 命名空间下的常量）。
//
// 键名（与 `GameplayTypes` 的属性名同一风格，全小写）：
//   visible       bool
//   target        ent
//   targetDist    num
//   lastSeenPos   vec3
//   lastSeenTime  num
//   hasLastSeen   bool
//
// ⚠ `target` 在看不见时写**无效实体**（0xFFFFFFFF）而不是保留上一次的值 ——
//   留着旧目标的话，"攻击"节点会在目标消失后继续对着一个死实体打，
//   而伤害数字照样飘出来。
void aiWriteBlackboard(const PerceptionResult& r, Blackboard& bb);

// 记忆过期了吗（`memorySeconds <= 0` 恒为真 = 不记忆）。
bool aiMemoryExpired(const PerceptionParams& p, const PerceptionState& state,
                     const PerceptionResult& r);

// 把上一帧的记忆带进这一帧的新结果。
//
// 为什么需要单独一个函数：`aiPerceive` 每次返回的是**新算的**结果，
// 看不见时里面没有 `lastSeen*`。而"我记得他在那边"正是追击 / 搜索节点的
// 依据 —— 记忆丢了的话，敌人一转头就把玩家忘了。
//
// 规则：
//   · 这一帧看得见 → 新结果自带记忆，直接返回（`prev` 不起作用）；
//   · 看不见且 `prev` 有记忆、未过期 → 沿用 `prev` 的 `lastSeen*`，
//     `visible` 仍是 **false**（"我记得"≠"我看得见"，两者混淆的症状是
//     敌人隔着墙还在朝你开枪）；
//   · 记忆过期 / 没有记忆 → `hasLastSeen = false`。
PerceptionResult aiCarryMemory(const PerceptionParams& p, const PerceptionState& state,
                               const PerceptionResult& prev, PerceptionResult fresh);

} // namespace ai
