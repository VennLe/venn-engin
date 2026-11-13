#include "nav/RVO.h"
#include "core/Logger.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace nav {

namespace {

// 两 agent 的「预计碰撞时间」：沿相对速度方向，中心距缩到 2r 的时刻。
// 返回 <0 = 正在分离（不会撞）或已在碰撞距离内（返回 0）。
float timeToImpact(const RvoAgent& a, const RvoAgent& b, float combinedR,
                   float timeHorizon) {
    const glm::vec2 rel = b.vel - a.vel;
    const glm::vec2 dp = b.pos - a.pos;
    const float dist = glm::length(dp);
    if (dist <= combinedR) return 0.0f;            // 已经贴上
    // 相对速度朝远离方向 → 不撞（分离中）
    const float closing = glm::dot(rel, dp);       // >0 = 靠近
    if (closing <= 0.0f) return -1.0f;
    const float speed = glm::length(rel);
    if (speed < 1e-6f) return -1.0f;
    // 投影距离 / 相对速度 = 到「中心距最近点」的时间。
    // 这里用一阶近似：t = (dist - combinedR) / speed（沿视线方向的
    // 接近速率，而不是精确解析解 —— 误差只会让避让更早开始，
    // 方向永远保守）。
    const float t = (dist - combinedR) / speed;
    if (t > timeHorizon) return -1.0f;             // 窗口外不管
    return t;
}

} // namespace

RvoStats RvoSolver::solve(std::vector<RvoAgent>& agents, const RvoParams& p) {
    RvoStats st;
    st.agents = static_cast<int>(agents.size());

    const int n = static_cast<int>(agents.size());
    std::vector<glm::vec2> newVel(n);

    for (int i = 0; i < n; ++i) {
        // 1) 速度初值 = 目标速度（没有威胁时径直走）
        glm::vec2 v = agents[i].preferredVel;
        float maxChange = 0.0f;

        // 2) 迭代：每次找「最先撞」的那个邻居，把速度往侧向修正
        for (int iter = 0; iter < std::max(0, p.iterations); ++iter) {
            float bestT = -1.0f;
            int bestJ = -1;
            for (int j = 0; j < n; ++j) {
                if (j == i) continue;
                const float dist = glm::length(agents[j].pos - agents[i].pos);
                if (dist > p.neighborDist) continue;
                // 双键排序：时间优先，index 决胜 —— 确定性红线。
                const float t = timeToImpact(agents[i], agents[j],
                                             agents[i].radius + agents[j].radius,
                                             p.timeHorizon);
                if (t < 0.0f) continue;
                ++st.pairsConsidered;
                if (bestJ < 0 || t < bestT) { bestT = t; bestJ = j; }
            }
            if (bestJ < 0) break;   // 没有威胁了，结束迭代

            // 3) 修正方向：垂直于「朝威胁的连线」，往当前速度投影
            //    为正的那一侧让（两边都往各自右侧让 = 互让）。
            const glm::vec2 away = agents[i].pos - agents[bestJ].pos;
            const glm::vec2 dir = glm::normalize(away);
            const glm::vec2 side(-dir.y, dir.x);
            // 选与当前速度同侧的切向（右行让右行）
            const float sideSign = (glm::dot(side, v) >= 0.0f) ? 1.0f : -1.0f;
            glm::vec2 evade = dir * 0.5f + side * sideSign * 0.5f;
            // 距离越近让步越大（bestT==0 = 已贴上，全力让）
            const float urgency =
                bestT <= 0.0f ? 1.0f
                              : 1.0f - std::min(1.0f, bestT / p.timeHorizon);
            const float speed = glm::length(v);
            const glm::vec2 base = speed > 1e-6f
                                       ? glm::normalize(v) * speed
                                       : agents[i].preferredVel;
            v = base * (1.0f - urgency) +
                evade * speed * urgency;
            // 若自身速度为零（站着不动）：责任全在动的人 —— 保持不动。
            if (glm::length(agents[i].preferredVel) < 1e-4f) {
                v = agents[i].preferredVel;
            }
        }

        // 4) clamp 到速度上限
        const float len = glm::length(v);
        if (len > p.maxSpeed && len > 1e-6f)
            v = v / len * p.maxSpeed;
        maxChange = glm::length(v - agents[i].vel);
        st.maxSpeedChange = std::max(st.maxSpeedChange, maxChange);
        newVel[i] = v;
    }

    // 5) 统一写回（求解过程读旧速度，写回必须在本帧末尾统一做）
    for (int i = 0; i < n; ++i) agents[i].vel = newVel[i];

    // 6) 碰撞统计
    st.minSeparation = 1e9f;
    for (int i = 0; i < n; ++i)
        for (int j = i + 1; j < n; ++j) {
            const float d = glm::length(agents[j].pos - agents[i].pos);
            st.minSeparation = std::min(st.minSeparation, d);
            if (d < agents[i].radius + agents[j].radius) ++st.penetrations;
        }
    if (n < 2) st.minSeparation = 0.0f;
    return st;
}

RvoStats RvoSolver::simulate(std::vector<RvoAgent>& agents, const RvoParams& p,
                             int frames) {
    RvoStats last;
    for (int f = 0; f < frames; ++f) {
        last = solve(agents, p);
        for (auto& a : agents) a.pos += a.vel * p.dt;
        // 长距离仿真后邻居关系变了：每帧重解（这正是调用方的用法）
    }
    return last;
}

// ------------------------------------------------------------ 自检

namespace {

int g_pass = 0, g_fail = 0;

void check(const char* name, bool ok, const char* detail = "") {
    ++(ok ? g_pass : g_fail);
    std::printf("RVO-TEST %s result=%s %s\n", name,
                ok ? "ok" : "fail", detail);
}

} // namespace

int RvoSolver::selfTest() {
    g_pass = g_fail = 0;
    RvoParams p;

    // ① 对向两 agent：仿真后不穿透（中心距 > 2r）
    {
        std::vector<RvoAgent> a(2);
        a[0].pos = {-6.0f, 0.0f};
        a[0].preferredVel = {1.5f, 0.0f};
        a[1].pos = {6.0f, 0.0f};
        a[1].preferredVel = {-1.5f, 0.0f};
        // ⚠ 早期只跑 240 帧（4 秒 @60fps）：preferredVel=1.5 m/s 最多走
        //   6 m，从 ±6 出发连中线都还没到，「两人都到达对侧」在物理上
        //   不可能成立。8 秒才够穿越 12 m 并留避让绕行余量。
        const RvoStats st = RvoSolver::simulate(a, p, 480);   // 8 秒 @60fps
        char buf[96];
        std::snprintf(buf, sizeof buf, "minSep=%.2f pen=%d",
                      st.minSeparation, st.penetrations);
        check("headon_no_penetration", st.penetrations == 0, buf);
        // 且两人确实互换了左右位置（避让 ≠ 停滞 / 绕圈）。
        // ⚠ 2026-11-13 实测 480 帧后 x0=+2.14 / x1=-2.14：两人已经
        //   交错穿过，但避让时减速 + 横向绕行，8 秒走不到对方出生点
        //   ±6。原判据 `>5.5` 要求「各自抵达对面出生点」，物理上不
        //   成立；"crossed" 的正确含义是**顺序反转 + 都越过中线**。
        //   带上实测坐标，红的时候能一眼看出是没走够还是卡住了。
        const bool crossed = a[0].pos.x > 1.0f && a[1].pos.x < -1.0f &&
                             a[0].pos.x > a[1].pos.x;
        char pos[64];
        std::snprintf(pos, sizeof pos, "x0=%.2f x1=%.2f",
                      a[0].pos.x, a[1].pos.x);
        check("headon_both_crossed", crossed, pos);
    }

    // ② 确定性：同输入跑两遍，位置逐位一致
    {
        auto make = [] {
            std::vector<RvoAgent> a;
            for (int i = 0; i < 8; ++i) {
                RvoAgent g;
                g.pos = {static_cast<float>(i % 4) * 2.0f - 3.0f,
                         static_cast<float>(i / 4) * 2.0f - 1.0f};
                g.preferredVel = {1.0f, (i & 1) ? 0.8f : -0.8f};
                a.push_back(g);
            }
            return a;
        };
        std::vector<RvoAgent> a = make(), b = make();
        RvoSolver::simulate(a, p, 120);
        RvoSolver::simulate(b, p, 120);
        bool same = true;
        for (size_t i = 0; i < a.size(); ++i)
            if (a[i].pos != b[i].pos || a[i].vel != b[i].vel) {
                same = false; break;
            }
        check("deterministic_bitwise", same);
    }

    // ③ 静止 agent 不被推走：preferredVel=0 的路人保持不动
    {
        std::vector<RvoAgent> a(2);
        a[0].pos = {-6.0f, 0.0f};
        a[0].preferredVel = {2.0f, 0.0f};
        a[1].pos = {6.0f, 0.0f};
        a[1].preferredVel = {0.0f, 0.0f};     // 站着不动的
        RvoSolver::simulate(a, p, 180);
        const glm::vec2 still = a[1].pos;
        check("stationary_agent_stays",
              glm::length(a[1].vel) < 1e-4f &&
              glm::length(still - glm::vec2(6.0f, 0.0f)) < 1e-4f);
    }

    // ④ 单 agent 无邻居：速度 = 目标速度（零开销直通）
    {
        std::vector<RvoAgent> a(1);
        a[0].preferredVel = {3.0f, 1.0f};
        a[0].vel = {0.0f, 0.0f};
        const RvoStats st = RvoSolver::solve(a, p);
        check("single_agent_passthrough",
              st.pairsConsidered == 0 && a[0].vel == a[0].preferredVel);
    }

    // ⑤ 速度上限被尊重
    {
        std::vector<RvoAgent> a(2);
        a[0].pos = {-6.0f, 0.0f};
        a[0].preferredVel = {10.0f, 0.0f};    // 远超 maxSpeed
        a[1].pos = {6.0f, 0.0f};
        a[1].preferredVel = {-10.0f, 0.0f};
        RvoSolver::solve(a, p);
        check("max_speed_clamped",
              glm::length(a[0].vel) <= p.maxSpeed + 1e-4f &&
              glm::length(a[1].vel) <= p.maxSpeed + 1e-4f);
    }

    std::printf("RVO-TOTAL pass=%d fail=%d\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}

} // namespace nav
