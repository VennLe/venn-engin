#pragma once
// ============================================================
// nav/RVO —— 局部避让（成熟度审视 P2 · 2026-11-12）
//
// ------------------------------------------------------------
// 它补的是什么洞
// ------------------------------------------------------------
// P2 审计：`engine/nav` 只有格子 A* + 视线平滑 —— **全局路径**层。
// 但「10 个 NPC 在同一条走廊对向而行」不会因为各自有 A* 路径就
// 互相让开：A* 只管「路怎么走」，不管「别人也在走」。局部避让
// （RVO 家族）补的正是这一格：每个 agent 在**本帧**从
// 「目标速度」与「邻居速度」解出一个新速度，保证一段时间内
// 不会互相穿透。
//
// ------------------------------------------------------------
// 为什么是简化 ORCA 而不是完整 ORCA
// ------------------------------------------------------------
// 完整 ORCA（Optimal Reciprocal Collision Avoidance）要解线性规划
// （每对邻居一个半平面约束）。本模块用的是它的**一阶近似**：
// 对每个邻居算「时间上最先撞上的那个」，把速度往**远离碰撞锥**
// 的方向推一小步，迭代 N 次收敛。对「群体 NPC 走廊避让」这个
// 目标场景，行为上与 ORCA 同族（速度让步、互不穿透、可调
// neighborDist），实现上 60 行可自检的纯数学。
//
// 确定性契约（与 A* 同一条红线）
// ------------------------------------------------------------
// · 同输入 → 同输出，逐位：邻居遍历按 index 排序，无 tie-break
//   悬浮（选「最先撞」邻居时用 (timeToImpact, index) 双键）。
// · 结果只有 XZ 平面（引擎的地面平面），Y 不参与。
// · **不**改 NavGrid / NavSystem 任何既有行为 —— RVO 是独立的
//   每帧求解层，调用方（AI tick）自己决定何时接。
//
// 口径
// ------------------------------------------------------------
// · agent 半径统一（radius），两 agent 中心距 < 2r 视为穿透。
// · preferredVelocity 由调用方给（通常是 A* 下一路径点方向 × 速度）。
// · solve() 一次 = 一帧。时间步 dt 与最大速度 maxSpeed 收敛参数。
// ============================================================

#include <glm/glm.hpp>

#include <cstdint>
#include <vector>

namespace nav {

struct RvoAgent {
    glm::vec2 pos{0.0f};
    glm::vec2 vel{0.0f};
    glm::vec2 preferredVel{0.0f};   // 目标速度（路径方向 × 速度上限）
    float radius = 0.5f;
};

struct RvoParams {
    float neighborDist = 4.0f;   // 只考虑这个距离内的邻居
    float maxSpeed = 4.0f;      // 速度上限（新速度会被 clamp）
    float timeHorizon = 1.2f;   // 「这段时间内不许撞」的预测窗（秒）
    float dt = 1.0f / 60.0f;    // 本帧时间步
    int iterations = 3;         // 收敛迭代数（3 = 平滑够用，0 = 不避让）
};

struct RvoStats {
    int agents = 0;
    int pairsConsidered = 0;    // 本帧真正参与求解的邻居对数
    float minSeparation = 0.0f; // 本帧结束时最近两 agent 中心距
    int penetrations = 0;       // 中心距 < 2r 的对数（收敛失败的证据）
    float maxSpeedChange = 0.0f;// 本帧最大单 agent 速度改动量
};

class RvoSolver {
public:
    // 求解一帧：agents 的 vel 会被就地改写为避让后的速度。
    // pos **不动** —— 位置积分是调用方的事（AI tick 自己加 pos += vel*dt），
    // RVO 只回答「这帧该用什么速度」。
    static RvoStats solve(std::vector<RvoAgent>& agents, const RvoParams& p);

    // 便捷仿真：跑 n 帧，每帧 solve + 积分（pos += vel*dt）。
    // 返回统计聚合（最后一帧的 pairs/minSeparation + 累计穿透数）。
    static RvoStats simulate(std::vector<RvoAgent>& agents, const RvoParams& p,
                             int frames);

    // 纯 CPU 自检。锚点 RVO-TEST <name> result=ok/fail，
    // 结尾 RVO-TOTAL pass=%d fail=%d。
    static int selfTest();
};

} // namespace nav
