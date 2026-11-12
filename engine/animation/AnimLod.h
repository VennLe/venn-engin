#pragma once
// ============================================================
// animation/AnimLod —— P3 动画 LOD / 流式热度 / pose 缓存
//
// 三件东西共用一条纪律：**默认全关，开启也只做「少算」，不做「算得不同」**。
// 降频（URO）跳过的那一帧直接复用上一帧的 `jointMatrices`，不重新采样、
// 不重新插值，因此不存在「LOD 插值出来的第三种姿势」；LOD 只改变
// **哪一帧更新**，不改变任何一帧的求值结果。这是能拿 memcmp 级摘要
// 对拍的前提，也是它与「换个简化骨架」那种 LOD 的根本区别。
//
//   · AnimLodController：按距离分四档 → 更新频率 30/15/8/0 Hz，
//     并给出是否跳过 IK / Spring / 附加层、参与骨数上限。
//   · ClipStreamer：clip 热度表 + 常驻预算。⚠ 当前 `.vmesh` 把 clip
//     内嵌在模型里，**全部常驻**，本类不假装能卸载它；它负责的是
//     「哪些 clip 真的被本帧用到」这份可观测数据，以及未来外部
//     `.vanim` 资产的驻留决策（见施工文档 §7 边界）。
//   · PoseCache：静止 / 参数未变时命中，整帧求值直接跳过。
//     ⚠ 只用于「无表演层组件、无图 / 层 / NLA / 约束」的纯 clip 实体，
//     否则弹簧骨、IK 这些**自带状态**的组件会被一起冻住。
//
// ⚠ 三者都是每实体状态、无全局可变单例；与 P1 定下的节点契约一致，
//   P3 的并行求值可以在主线程之外查询它们而不引入数据竞争。
// ============================================================

#include <cstddef>
#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace assets {
struct Skeleton;
struct AnimationClip;
}

namespace animation {

enum class AnimLodLevel : int {
    Full = 0,      // 近处：每帧求值，30 Hz（即不降频，跟随引擎帧率）
    Reduced = 1,   // 中距：15 Hz
    Coarse = 2,    // 远处：8 Hz
    Frozen = 3,    // 极远：不更新，姿势保持上一帧
    Count = 4
};

struct AnimLodConfig {
    float reducedDistance = 25.0f;
    float coarseDistance = 60.0f;
    float frozenDistance = 120.0f;
    float reducedHz = 15.0f;
    float coarseHz = 8.0f;
    float fullHz = 0.0f;        // 0 = 不降频（跟随引擎帧率）
    bool skipIKAtReduced = true;
    bool skipSpringAtCoarse = true;
    int coarseBoneCap = 0;      // 0 = 不裁剪（裁剪需要渲染侧配合，见 §7）
};

struct AnimLodDecision {
    AnimLodLevel level = AnimLodLevel::Full;
    float hz = 0.0f;            // 0 = 每帧 / 不更新
    bool skipIK = false;
    bool skipSpring = false;
    int boneCap = 0;
    bool due = true;            // 本帧是否该求值
};

struct AnimLodStats {
    int full = 0, reduced = 0, coarse = 0, frozen = 0;
    int skipped = 0;            // 本帧因 URO 跳过的实体数
    int evaluated = 0;
};

class AnimLodController {
public:
    void configure(const AnimLodConfig& cfg) { m_cfg = cfg; }
    const AnimLodConfig& config() const { return m_cfg; }

    static AnimLodLevel levelFor(float distance, const AnimLodConfig& cfg);
    static float hzFor(AnimLodLevel level, const AnimLodConfig& cfg);

    // 按实体维护「上次求值时刻」。level 变化时立即放行一帧（否则从
    // Full 切到 Frozen 的那一帧可能永远等不到更新，姿势停在旧档）。
    bool due(std::uint32_t entityId, AnimLodLevel level, float nowSeconds);
    void forget(std::uint32_t entityId);
    void reset();

    void beginFrame() { m_stats = AnimLodStats{}; }
    void note(AnimLodLevel level, bool isDue);
    const AnimLodStats& stats() const { return m_stats; }

private:
    struct Entry {
        float lastEval = -1.0e30f;
        AnimLodLevel level = AnimLodLevel::Full;
    };
    AnimLodConfig m_cfg;
    std::map<std::uint32_t, Entry> m_entries;
    AnimLodStats m_stats;
};

// ---- 流式热度表 ---------------------------------------------------------
struct ClipStreamStats {
    std::size_t touchedClips = 0;   // **本帧**碰到的不同 clip 数
    std::size_t uniqueClips = 0;    // 历史累计见过的不同 clip 数
    std::size_t residentClips = 0;  // 当前常驻集大小（跨帧保持）
    std::size_t overBudget = 0;     // 本帧超预算的不同 clip 数
    int touches = 0;
};

class ClipStreamer {
public:
    void configure(std::size_t maxResident) { m_maxResident = maxResident; }
    std::size_t maxResident() const { return m_maxResident; }

    // 每帧重置「本帧」量，但常驻集是跨帧状态，不能一起清零 ——
    // 清零会让第二帧的 residentClips 报 0（第一版就踩了）。
    void beginFrame();
    // 只有**本帧真的求值了**的实体才 touch：被 URO / PoseCache 跳过的
    // 实体不该把冷 clip 顶成热的（这是流式的核心语义）。
    void touch(const std::string& clipName);
    const ClipStreamStats& stats() const { return m_stats; }
    std::size_t uniqueClips() const { return m_heat.size(); }
    void reset();

private:
    struct Heat {
        int touches = 0;
        bool resident = false;
    };
    std::size_t m_maxResident = 8;
    std::map<std::string, Heat> m_heat;
    std::set<std::string> m_frameTouched;
    std::set<std::string> m_frameOverBudget;
    ClipStreamStats m_stats;
};

// ---- pose 缓存 ----------------------------------------------------------
struct PoseCacheKey {
    const assets::Skeleton* skel = nullptr;
    const assets::AnimationClip* clip = nullptr;
    float time = 0.0f;
    std::uint32_t signature = 0;   // 其余影响姿势的组件字段摘要

    bool operator==(const PoseCacheKey& o) const {
        return skel == o.skel && clip == o.clip && time == o.time &&
               signature == o.signature;
    }
};

struct PoseCacheStats {
    int hits = 0, misses = 0, tracked = 0;
    float hitRate() const {
        const int total = hits + misses;
        return total == 0 ? 0.0f : static_cast<float>(hits) / total;
    }
};

class PoseCache {
public:
    void beginFrame() { m_stats.hits = 0; m_stats.misses = 0; }
    // 命中 = 与上一帧同一份输入 → 调用方可以整帧跳过求值。
    bool shouldReuse(std::uint32_t entityId, const PoseCacheKey& key);
    void invalidate(std::uint32_t entityId);
    void reset();
    const PoseCacheStats& stats() const { return m_stats; }

    // 把零散字段折成一个签名（FNV-1a）。调用方负责把所有会影响姿势的
    // 字段都喂进来；漏一个字段的症状是「改了动画但画面不动」。
    static std::uint32_t makeSignature(std::uint32_t seed, const void* data,
                                       std::size_t bytes);
    static void foldFloat(std::uint32_t& h, float v);
    static void foldU32(std::uint32_t& h, std::uint32_t v);

private:
    std::map<std::uint32_t, PoseCacheKey> m_last;
    PoseCacheStats m_stats;
};

} // namespace animation
