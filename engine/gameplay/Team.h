#pragma once
// ============================================================
// gameplay/Team —— 阵营关系（P0-1，2026-12-14）
//
// ------------------------------------------------------------
// 为什么单独一个文件
// ------------------------------------------------------------
// 本仓 `gameplay/` 这一层的纪律是**纯数据 + 纯函数**，不碰 ECS / asset /
// Vulkan —— 所以 `--selftest gameplay` 才能在没有任何场景与设备时秒级跑完。
// 阵营关系正好是这种形状：给两个 team 整数，回答"他们是不是敌对"。
//
// 运行时那一侧（`scene/GameplayRuntime`）负责把它接到实体上：遍历
// `ecs::World`、判断"这个场景有没有阵营区分"、把结果喂给卡牌目标解析。
//
// ------------------------------------------------------------
// 两条语义（都是"两种实现都看起来很合理"的地方，所以写死在这里）
// ------------------------------------------------------------
// 1) **关系只看 team 值，且对称**。team 相同 = 友方，不同 = 敌方。
//    本轮**不做敌对表**（`0` 与 `1` 敌对、`1` 与 `2` 友方那种）——
//    那需要作者维护一张关系矩阵，而"三方混战"这类需求在第一版里
//    用"两两不同 team 即互相敌对"就能覆盖，且不会有"表没配全"的
//    静默错误。
//
// 2) **没有阵营区分时，"敌方"没有定义**。
//    这是本轮最容易踩的坑：全仓既有场景**一个 `team` 字段都没写**
//    （全部缺省 = 0）。如果直接按"team 不同才是敌人"过滤，
//    `firstEnemyOf` 会返回空 → 卡牌模板的 `target=enemy` 一夜之间
//    打不出伤害（`missed=1`，而牌正常进弃牌堆，看不出是阵营问题）。
//    所以调用方必须先问 `teamsAreDistinguished()`：没有区分时退化成
//    旧语义"除自己以外的都是别人"。
//    代价是"一个场景里所有单位都是 team 0"永远被当成无阵营 ——
//    这与旧行为逐字节一致，是刻意的兼容选择。
//
// ⚠ 这里**不区分"自己"**：同一个实体与另一个同 team 实体的 team 值相同，
//   纯函数给不出区别。"是不是自己"由调用方按实体 id 判（见
//   `GameplayRuntime::relationOf`）。
// ============================================================

#include <vector>

namespace gameplay {

enum class TeamRelation : int {
    Ally = 0,   // 同一个 team
    Enemy = 1,  // 不同 team
};

// 两个 team 之间的关系（只看 team 值，对称）。
TeamRelation teamRelation(int teamA, int teamB);

inline bool teamsHostile(int teamA, int teamB) {
    return teamRelation(teamA, teamB) == TeamRelation::Enemy;
}
inline bool teamsFriendly(int teamA, int teamB) {
    return teamRelation(teamA, teamB) == TeamRelation::Ally;
}

// 这批 team 里**是否存在阵营区分**（至少有两个不同的值）。
// 空 / 只有一个 / 全相同 → false（调用方必须退化成"别人就是敌人"）。
bool teamsAreDistinguished(const std::vector<int>& teams);

const char* teamRelationName(TeamRelation r);

} // namespace gameplay
