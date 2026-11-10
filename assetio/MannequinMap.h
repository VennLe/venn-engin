#pragma once
// ============================================================
// assetio/MannequinMap —— UE5 Mannequin 骨骼表（**唯一一份**）
//
// 为什么这张表住在这里（assetio）而不是 engine/character（2026-11-07）：
//   · engine/character 的 `retargetToMannequin`（装配时对有骨模型做重定向）
//     要用它；
//   · AssetC 的新 `--ingest-character`（一键接入：无骨走 AutoRig、有骨走
//     重定向、再合并 UE 动画包）**也要用它** —— 而 AssetC 刻意不链接引擎
//     库（Vulkan 依赖），它只链 assetio。
// 表放 assetio、两边引用，就没有"两处各写一份然后走岔了"的可能 ——
// 朝向反 180° 和"添加人称角色还是旧骨骼"两个 bug 都是那一类。
//
// 表数据 2026-11-06 定稿（engine/character/MannequinSkeleton.cpp），搬家时
// 逐字未改。改这张表时**不需要**再改 engine 侧 —— 那边是 include 这里的。
// ============================================================

#include <string>

namespace assetio {

// 一根 UE 骨从哪来（决定重定向时它的世界变换怎么算）。
enum class MannequinOrigin : unsigned char {
    Copy = 0,     // 源骨架里有对应骨（`from` 候选名命中）→ 世界矩阵照抄
    Lerp = 1,     // 源里没有 → 在 from/to 两根源骨的连线上按 t 插值
    Follow = 2,   // 非形变骨 → 世界矩阵与 `follow` 表骨完全重合
    AtOrigin = 3, // 非形变根（root / ik_*_root）→ 世界原点
};

struct MannequinBoneDef {
    const char* name;         // UE 骨名
    int parent;               // 表内下标，-1 = 根
    MannequinOrigin origin;
    const char* from;         // Copy/Lerp 的源骨名候选（逗号分隔）
    const char* to;           // Lerp 的终点源骨名
    float t;                  // Lerp 参数（0..1）
    int follow;               // Follow 的目标表内下标
    bool deform;              // UE 的 bDeform
};

// UE5 Mannequin 的完整骨骼表（35 根，拓扑序）。
const MannequinBoneDef* mannequinBones();
int mannequinBoneCount();

// 按名字取骨下标（精确、区分大小写）；-1 = 没有。
int mannequinBoneIndex(const std::string& name);
bool mannequinBoneDeforms(int index);

} // namespace assetio
