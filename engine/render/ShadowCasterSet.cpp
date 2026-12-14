#include "render/ShadowCasterSet.h"

#include "render/ShadowCull.h"

#include "scene/Scene.h"
#include "ecs/Components.h"
#include "assets/Mesh.h"

#include <cstdlib>
#include <cstring>

namespace render {

namespace {

// BVH 查询用的体积谓词：把**世界空间 AABB** 交给光源裁剪矩阵判一次。
//
// Bvh::query 要求 Volume 提供 `bool intersects(lo, hi) const`，
// 且必须是保守的（不能把可见的判成不可见）。`visibleInLightClip` 正是
// 这个语义 —— 它只在"整盒确定落在同一侧之外"时才返回 false。
//
// 为什么用世界 AABB 而不是 `clip * world` + 局部包围盒：
// 节点 / 叶子存的就是世界 AABB（`transformAabb` 的保守结果），
// 再乘 world 就重复了。世界 AABB ⊇ 实际几何，所以这一步只会**多**给候选，
// 真正的提交判定在 query() 里用老路径的精确判据重做一遍。
struct LightClipVolume {
    const glm::mat4* clip = nullptr;
    bool intersects(const glm::vec3& lo, const glm::vec3& hi) const {
        return visibleInLightClip(*clip, lo, hi);
    }
};

} // namespace

bool ShadowCasterSet::legacyEnabled() {
    // ⚠ static 缓存：这条路径每级/每层都会调到它，绝不能逐次 getenv。
    static const bool s_legacy = [] {
        const char* v = std::getenv("MYVK_SHADOW_LEGACY");
        return v != nullptr && std::strcmp(v, "0") != 0;
    }();
    return s_legacy;
}

void ShadowCasterSet::beginFrame(scene::Scene& scene, uint64_t stamp) {
    // 同一帧内第二次调用（级联阴影已经建过、局部阴影又来一次）直接返回：
    // 重建只是白付一遍全场景遍历，而且两边快照不一致反而更糟。
    if (stamp == m_stamp && m_scene == &scene) return;
    m_stamp = stamp;
    m_scene = &scene;

    // ⚠ 必须 static 缓存：`std::getenv` 要线性扫整个 environ。
    // 逐帧 / 逐实体调用就是 2026-12-11 修掉的那个 LOD bug 的同款
    // （5000 实体让 sync 从 1 ms 涨到 44 ms）。
    static const bool s_bvhOff = [] {
        const char* v = std::getenv("MYVK_SHADOW_BVH");
        return v != nullptr && std::strcmp(v, "0") == 0;
    }();
    m_useBvh = !s_bvhOff;

    m_casters.clear();
    m_unbounded.clear();
    m_items.clear();
    m_bounds.clear();

    // ---- 1) 收集投影体：世界矩阵 / jointBase 每帧只算一次 ----
    //
    // 过滤条件与老路径逐字对应（ShadowPass.cpp / LocalShadowPass.cpp）：
    //   · `forEachShadowCaster` 内部已经处理 castShadow / castShadowHidden；
    //   · `!mc.mesh || !mc.mesh->valid()` 的实体**不进快照** ——
    //     老路径也是在这个判断之后才 `++considered`，所以 `considered`
    //     的口径不变。
    scene.forEachShadowCaster([&](ecs::Entity e, ecs::MeshComponent& mc) {
        if (!mc.mesh || !mc.mesh->valid()) return;

        ShadowCaster c;
        c.entity = e;
        c.mesh = mc.mesh;
        c.world = scene.worldMatrix(e);
        c.hasBounds = mc.mesh->hasBounds();
        if (c.hasBounds) {
            c.lo = mc.mesh->boundsMin();
            c.hi = mc.mesh->boundsMax();
        }
        // 沿父链取**本实体**的 SkinnedMeshComponent（不能按 `const Mesh*`
        // 查表 —— 同一 FBX 的多个实例 Mesh 指针完全相同，第二个实例会
        // 覆盖第一个，影子跟着串姿势）。
        if (const auto* skc =
                scene.findInAncestors<ecs::SkinnedMeshComponent>(e)) {
            if (skc->jointBase >= 0) c.jointBase = skc->jointBase;
        }
        m_casters.push_back(c);
    });

    // ---- 2) 建索引项：只有带包围盒的才进 BVH ----
    std::vector<ecs::Entity> indexed;
    indexed.reserve(m_casters.size());
    for (uint32_t i = 0; i < m_casters.size(); ++i) {
        const ShadowCaster& c = m_casters[i];
        if (!c.hasBounds) {
            // 没有包围盒 → 老路径也不剔除它，每级/每层都必须提交。
            m_unbounded.push_back(i);
            continue;
        }
        scene::Bvh::Item item;
        // ⚠ 这里的 entity **不是真实实体**，而是"投影体下标"的载体：
        // Bvh 把 entity 当不透明句柄搬运（query 只是把叶子里的值 push_back
        // 出去），用它回传下标可以省掉一张 entity → index 的哈希表。
        // 真实实体另存在 m_indexedEntities 里，用于判断能否 refit。
        item.entity = ecs::Entity{i, 0u};
        item.bounds = scene::transformAabb(c.world, scene::BvhAabb{c.lo, c.hi});
        m_items.push_back(item);
        m_bounds.push_back(item.bounds);
        indexed.push_back(c.entity);
    }

    // ---- 3) 拓扑没变就只拟合包围盒 ----
    //
    // 顺序也要比：ECS 重新排列组件存储会让遍历顺序变化，这时"叶子槽位 ↔
    // 原始下标"的对应关系失效，refit 会把包围盒填到错的投影体上
    // —— 那是会漏影子的硬错误。
    bool sameSet = indexed.size() == m_indexedEntities.size();
    if (sameSet) {
        for (size_t i = 0; i < indexed.size(); ++i) {
            if (indexed[i] != m_indexedEntities[i]) {
                sameSet = false;
                break;
            }
        }
    }

    if (!sameSet) {
        m_bvh.build(m_items);
        m_indexedEntities.swap(indexed);
    } else {
        m_bvh.refit(m_bounds);
    }
}

void ShadowCasterSet::query(const glm::mat4& clip,
                            std::vector<uint32_t>& out) const {
    const glm::mat4* clipPtr = &clip;

    if (m_useBvh && !m_bvh.empty()) {
        LightClipVolume vol;
        vol.clip = clipPtr;
        m_entityScratch.clear();
        m_bvh.query(vol, m_entityScratch);

        // 候选 → 老路径的精确判定。BVH 已经用世界 AABB 剪过一遍，
        // 这里只是把"保守多给的"再筛掉，**提交集合与老路径完全一致**。
        for (const ecs::Entity& h : m_entityScratch) {
            const uint32_t i = h.id;
            if (i >= m_casters.size()) continue;  // 树与快照不同步：宁可不画
            const ShadowCaster& c = m_casters[i];
            if (c.hasBounds &&
                !visibleInLightClip(clip * c.world, c.lo, c.hi)) {
                continue;
            }
            out.push_back(i);
        }
    } else {
        // 线性扫描（MYVK_SHADOW_BVH=0）。仍然复用缓存的世界矩阵，
        // 所以它与 BVH 路径的差值就是"剪枝"这一项的净收益。
        //
        // ⚠ 没有包围盒的投影体在这里**必须跳过** —— 它们统一由函数末尾的
        // m_unbounded 追加，否则会被提交两次（画两遍，统计也翻倍）。
        for (uint32_t i = 0; i < m_casters.size(); ++i) {
            const ShadowCaster& c = m_casters[i];
            if (!c.hasBounds) continue;
            if (!visibleInLightClip(clip * c.world, c.lo, c.hi)) continue;
            out.push_back(i);
        }
    }

    // 没有包围盒的投影体：老路径也不剔除，每级/每层都提交。
    for (uint32_t i : m_unbounded) out.push_back(i);
}

} // namespace render
