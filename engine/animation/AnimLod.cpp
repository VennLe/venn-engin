// ============================================================
// animation/AnimLod.cpp —— P3 LOD / 流式 / pose 缓存实现
// ============================================================

#include "animation/AnimLod.h"

#include <algorithm>
#include <cstring>

namespace animation {

// ---- AnimLodController ---------------------------------------------------

AnimLodLevel AnimLodController::levelFor(float distance,
                                         const AnimLodConfig& cfg) {
    if (distance >= cfg.frozenDistance) return AnimLodLevel::Frozen;
    if (distance >= cfg.coarseDistance) return AnimLodLevel::Coarse;
    if (distance >= cfg.reducedDistance) return AnimLodLevel::Reduced;
    return AnimLodLevel::Full;
}

float AnimLodController::hzFor(AnimLodLevel level,
                               const AnimLodConfig& cfg) {
    switch (level) {
        case AnimLodLevel::Full:    return cfg.fullHz;
        case AnimLodLevel::Reduced: return cfg.reducedHz;
        case AnimLodLevel::Coarse:  return cfg.coarseHz;
        case AnimLodLevel::Frozen:  return 0.0f;
        default:                    return 0.0f;
    }
}

bool AnimLodController::due(std::uint32_t entityId, AnimLodLevel level,
                            float nowSeconds) {
    Entry& e = m_entries[entityId];
    const bool changed = e.level != level;
    e.level = level;
    if (level == AnimLodLevel::Frozen) return false;
    const float hz = hzFor(level, m_cfg);
    if (hz <= 0.0f) { e.lastEval = nowSeconds; return true; }
    const float period = 1.0f / hz;
    if (changed || nowSeconds - e.lastEval >= period) {
        e.lastEval = nowSeconds;
        return true;
    }
    return false;
}

void AnimLodController::forget(std::uint32_t entityId) {
    m_entries.erase(entityId);
}

void AnimLodController::reset() {
    m_entries.clear();
    m_stats = AnimLodStats{};
}

void AnimLodController::note(AnimLodLevel level, bool isDue) {
    switch (level) {
        case AnimLodLevel::Full:    ++m_stats.full; break;
        case AnimLodLevel::Reduced: ++m_stats.reduced; break;
        case AnimLodLevel::Coarse:  ++m_stats.coarse; break;
        case AnimLodLevel::Frozen:  ++m_stats.frozen; break;
        default: break;
    }
    if (isDue) ++m_stats.evaluated;
    else ++m_stats.skipped;
}

// ---- ClipStreamer --------------------------------------------------------

void ClipStreamer::beginFrame() {
    m_stats = ClipStreamStats{};
    m_frameTouched.clear();
    m_frameOverBudget.clear();
    m_stats.uniqueClips = m_heat.size();
    for (const auto& kv : m_heat)
        if (kv.second.resident) ++m_stats.residentClips;
}

void ClipStreamer::touch(const std::string& clipName) {
    ++m_stats.touches;
    m_frameTouched.insert(clipName);
    m_stats.touchedClips = m_frameTouched.size();
    m_stats.uniqueClips = m_heat.size() +
                          (m_heat.find(clipName) == m_heat.end() ? 1u : 0u);
    Heat& h = m_heat[clipName];
    ++h.touches;
    // 常驻名额按**首次出现的顺序**给，不做 LRU 抖动：动画 clip 的热度
    // 在一帧内会随可见实体数剧烈变化，用 LRU 会让同一批角色每帧换进
    // 换出，反而制造加载尖刺。预算外的 clip 只统计为 overBudget。
    const bool fit = m_stats.residentClips < m_maxResident;
    if (!h.resident && fit) {
        h.resident = true;
        ++m_stats.residentClips;
    }
    if (!h.resident && m_frameOverBudget.insert(clipName).second)
        ++m_stats.overBudget;
}

void ClipStreamer::reset() {
    m_heat.clear();
    m_frameTouched.clear();
    m_frameOverBudget.clear();
    m_stats = ClipStreamStats{};
}

// ---- PoseCache -----------------------------------------------------------

std::uint32_t PoseCache::makeSignature(std::uint32_t seed, const void* data,
                                       std::size_t bytes) {
    std::uint32_t h = seed ? seed : 0x811c9dc5u;
    const auto* p = static_cast<const unsigned char*>(data);
    for (std::size_t i = 0; i < bytes; ++i) {
        h ^= p[i];
        h *= 0x01000193u;
    }
    return h;
}

void PoseCache::foldU32(std::uint32_t& h, std::uint32_t v) {
    h = makeSignature(h, &v, sizeof(v));
}

void PoseCache::foldFloat(std::uint32_t& h, float v) {
    std::uint32_t bits = 0;
    std::memcpy(&bits, &v, sizeof(bits));   // ⚠ 按位比，不用 == 的容差
    foldU32(h, bits);
}

bool PoseCache::shouldReuse(std::uint32_t entityId,
                            const PoseCacheKey& key) {
    auto it = m_last.find(entityId);
    if (it != m_last.end() && it->second == key) {
        ++m_stats.hits;
        return true;
    }
    if (it == m_last.end()) {
        m_last.emplace(entityId, key);
        ++m_stats.tracked;
    } else {
        it->second = key;
    }
    ++m_stats.misses;
    return false;
}

void PoseCache::invalidate(std::uint32_t entityId) {
    if (m_last.erase(entityId) != 0 && m_stats.tracked > 0)
        --m_stats.tracked;
}

void PoseCache::reset() {
    m_last.clear();
    m_stats = PoseCacheStats{};
}

} // namespace animation
