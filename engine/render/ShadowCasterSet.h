#pragma once
// ============================================================
// render/ShadowCasterSet —— 一帧内所有阴影通道共用的投影体快照
//
// 为什么需要它
// ------------------------------------------------------------
// 2026-12-11 的规模实测（docs/scale_evidence_2026-12-11.md §2）：
// 50000 实体时 CPU `record` 39.23 ms，其中 **34.04 ms（87%）在阴影通道**。
// 原因是两个叠加的浪费：
//
//   1. **每级联各遍历一遍全场景**。级联有 4 级，局部阴影最多 12 层，
//      每级/每层都重新 `scene.forEachShadowCaster(...)`，
//      并对每个实体重新 `scene.worldMatrix(e)`（沿父链累乘 + 重建
//      localMatrix）。50000 实体 × 4 级 = 100,002 次世界矩阵。
//   2. **不走 BVH**。实测 100,002 次里只有 20,924 次真正提交
//      —— **79% 的遍历是白跑的**，但 CPU 照样付了全部的钱。
//
// 本类把这两件事各做一次：
//   · `beginFrame()`：一帧调一次，收集所有投影体（实体 / 网格 / 世界矩阵
//     / 局部包围盒 / 蒙皮 jointBase）并建好（或拟合）一棵 BVH；
//   · `query(clip, out)`：每个级联 / 每个局部阴影层调一次，
//     先用 BVH 整棵子树剪枝，再对候选做**与老路径逐字节相同的精确判定**。
//
// ⚠ 正确性纪律：**BVH 只用于剪枝，绝不改变提交集合**。
//   · BVH 节点与叶子存的是**世界空间 AABB**（`transformAabb` 的保守结果），
//     体积谓词用 `visibleInLightClip(clip, 世界lo, 世界hi)`；
//   · 候选再过一遍老路径的 `visibleInLightClip(clip * world, 局部lo, 局部hi)`。
//     世界 AABB ⊇ 实际几何，所以 BVH 只会**多**给候选，不会少给；
//     精确判定与老路径完全一致 → `submitted` 逐字节不变。
//     于是 `tools/verify_csm.py` / `verify_local_shadow.py` 里
//     "submitted / considered" 的断言不需要改一个字。
//   · `considered` 保持老语义（= 有效投影体数，每级/每层各记一次），
//     它衡量的是"不剔除要遍历多少"，与实现方式无关。
//
// 遥测
// ------------------------------------------------------------
// `lastNodeVisits()` / `lastLeafTests()` 直接取自 `scene::Bvh`：
// 剪枝有没有真的发生，看这两个数与 `size()` 的比值即可。
// 若 BVH 退化成"把整棵树走完"，nodeVisits 会逼近 nodeCount()。
// ============================================================

#include "ecs/Entity.h"
#include "scene/Bvh.h"

#include <glm/glm.hpp>

#include <cstdint>
#include <vector>

namespace assets {
class Mesh;
}

namespace scene {
class Scene;
}

namespace render {

// 一个投影体在一帧内的快照。
//
// `world` 是**帧内只算一次**的世界矩阵 —— 级联 4 级 + 局部阴影若干层
// 全部复用它。这是本类一半的收益来源（另一半是 BVH 剪枝）。
struct ShadowCaster {
    ecs::Entity entity{};
    const assets::Mesh* mesh = nullptr;
    glm::mat4 world{1.0f};
    // 网格局部包围盒。`hasBounds == false` 时不参与剔除（每级都提交），
    // 与老路径 `if (mc.mesh->hasBounds() && !visible...)` 逐字对应。
    glm::vec3 lo{0.0f};
    glm::vec3 hi{0.0f};
    bool hasBounds = false;
    // 沿父链取到的 `SkinnedMeshComponent::jointBase`；-1 = 非蒙皮。
    // 同样每帧只查一次（老路径是每级联查一次）。
    int jointBase = -1;
};

class ShadowCasterSet {
public:
    // 收集本帧的投影体并建/拟合 BVH。在录制任何阴影通道之前调用。
    //
    // `stamp` 由调用方给一个"本帧唯一"的值（Renderer 传 m_currentFrame
    // 加上帧计数）。同一帧内重复调用（级联阴影 + 局部阴影各调一次）会
    // 直接返回 —— 否则局部阴影会拿上一级联的快照去画，而级联与局部之间
    // 场景可能已经变了。**跨帧必须变**，否则会一直复用旧快照。
    void beginFrame(scene::Scene& scene, uint64_t stamp);

    uint32_t size() const { return static_cast<uint32_t>(m_casters.size()); }
    const ShadowCaster& at(uint32_t i) const { return m_casters[i]; }

    // 把"与 `clip`（世界 → 光源裁剪空间）可能相交"的投影体下标**追加**到 out。
    // out 不会被清空（与 Bvh::query 一致，方便一次遍历多个体积）。
    //
    // `MYVK_SHADOW_BVH=0` 时关掉剪枝、退回线性扫描 —— 它仍然复用缓存的
    // 世界矩阵，所以这个开关单独隔离出"**BVH 剪枝**"这一项收益，
    // 与"世界矩阵跨级联复用"互不干扰（A/B 用）。
    void query(const glm::mat4& clip, std::vector<uint32_t>& out) const;

    // BVH 是否启用（false = 线性扫描）。
    bool bvhEnabled() const { return m_useBvh; }

    // `MYVK_SHADOW_LEGACY=1` → 两个阴影通道退回 2026-12-11 之前的老路径
    // （每级/每层各自 `forEachShadowCaster` + 逐实体 `worldMatrix`）。
    // 存在的唯一理由是**测量**：只有同一构建、同一夹具上的前后对比才可辩护，
    // 而规模文档里"阴影通道自己的 A/B"一直是缺口。
    // 默认关闭 —— 这条路径在 50000 实体下比新路径慢一个数量级。
    static bool legacyEnabled();

    // 上一次 query 的剪枝遥测（直接取自 scene::Bvh）。
    uint32_t lastNodeVisits() const { return m_bvh.lastQueryNodeVisits(); }
    uint32_t lastLeafTests() const { return m_bvh.lastQueryLeafTests(); }
    size_t nodeCount() const { return m_bvh.nodeCount(); }

private:
    std::vector<ShadowCaster> m_casters;
    // 没有包围盒的投影体：不参与剔除，每级/每层都必须提交。
    std::vector<uint32_t> m_unbounded;

    scene::Bvh m_bvh;
    std::vector<scene::Bvh::Item> m_items;
    // 与 m_items 同序的世界包围盒（refit 要求"按 build 时的原始顺序"）。
    std::vector<scene::BvhAabb> m_bounds;
    // 上一帧被索引的**真实**实体序列：同序 → refit（O(N) 无排序无分配），
    // 变了 → 整棵重建。与 Scene::spatialIndex 的策略一致。
    std::vector<ecs::Entity> m_indexedEntities;

    // query 的输出缓冲（Bvh::query 只吐 ecs::Entity，这里复用避免每层分配）。
    mutable std::vector<ecs::Entity> m_entityScratch;

    bool m_useBvh = true;
    // beginFrame 的去重键：同一 stamp + 同一 Scene 只收集一次。
    uint64_t m_stamp = ~0ull;
    const void* m_scene = nullptr;
};

} // namespace render
