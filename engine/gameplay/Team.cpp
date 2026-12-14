// ============================================================
// gameplay/Team.cpp —— 阵营关系（P0-1，2026-12-14）
//
// 纯函数，不碰 ECS / Vulkan。见 Team.h 的两条语义说明。
// ============================================================

#include "gameplay/Team.h"

namespace gameplay {

TeamRelation teamRelation(int teamA, int teamB) {
    // 只有一条规则：team 不同即敌对。不查表、不做特判 —— 特判（比如
    // "team -1 是中立，对谁都友好"）会在没有阵营区分的场景里悄悄改变
    // 旧行为，而那正是本轮要守住的东西。
    return teamA == teamB ? TeamRelation::Ally : TeamRelation::Enemy;
}

bool teamsAreDistinguished(const std::vector<int>& teams) {
    // 少于两个单位必然没有区分（一个单位的场景里"敌方"只能是空的）。
    if (teams.size() < 2) return false;
    const int first = teams[0];
    for (std::size_t i = 1; i < teams.size(); ++i) {
        if (teams[i] != first) return true;
    }
    return false;
}

const char* teamRelationName(TeamRelation r) {
    return r == TeamRelation::Ally ? "ally" : "enemy";
}

} // namespace gameplay
