#include "assets/AssetBudget.h"

#include "core/Logger.h"

#include <algorithm>
#include <cstdio>

namespace assets {

void AssetBudget::setLimits(std::uint64_t vram, std::uint64_t ram) {
    m_vramLimit = vram;
    m_ramLimit = ram;
    recalc();
}

void AssetBudget::track(const std::string& key, std::uint64_t vram,
                        std::uint64_t ram, bool pinned) {
    auto it = m_records.find(key);
    if (it == m_records.end()) {
        AssetRecord rec;
        rec.key = key;
        rec.vramBytes = vram;
        rec.ramBytes = ram;
        rec.refs = 1;
        rec.pinned = pinned;
        m_records.emplace(key, std::move(rec));
    } else {
        // 幂等：重复登记只更新尺寸，绝不把 refs 重置回 1（那会让一个
        // 正在被引用的资产看起来像刚加载）。
        it->second.vramBytes = vram;
        it->second.ramBytes = ram;
        if (pinned) it->second.pinned = true;
    }
    recalc();
}

void AssetBudget::retain(const std::string& key) {
    auto it = m_records.find(key);
    if (it != m_records.end()) ++it->second.refs;
}

bool AssetBudget::release(const std::string& key) {
    auto it = m_records.find(key);
    if (it == m_records.end()) return false;
    // 返回值的语义是「**这一次** release 让 refs 归零」。已经是 0 时
    // 再 release 不是又一次归零事件，必须返回 false，否则上层会重复
    // 记一次 GC 事件，也会让「release 不下溢」这条判据失效。
    if (it->second.refs <= 0) return false;
    --it->second.refs;
    return it->second.refs == 0;
}

void AssetBudget::pin(const std::string& key, bool on) {
    auto it = m_records.find(key);
    if (it != m_records.end()) it->second.pinned = on;
}

bool AssetBudget::isCollectable(const std::string& key) const {
    auto it = m_records.find(key);
    return it != m_records.end() && it->second.refs <= 0 &&
           !it->second.pinned;
}

bool AssetBudget::has(const std::string& key) const {
    return m_records.find(key) != m_records.end();
}

const AssetRecord* AssetBudget::find(const std::string& key) const {
    auto it = m_records.find(key);
    return it == m_records.end() ? nullptr : &it->second;
}

std::vector<std::string> AssetBudget::collectable() const {
    std::vector<std::string> out;
    for (const auto& kv : m_records)
        if (kv.second.refs <= 0 && !kv.second.pinned) out.push_back(kv.first);
    return out;  // std::map 已按 key 排序
}

void AssetBudget::forget(const std::string& key) {
    m_records.erase(key);
    recalc();
}

void AssetBudget::noteGcRun(int freedAssets, std::uint64_t freedVram) {
    ++m_counters.gcRuns;
    m_counters.gcFreedAssets += freedAssets;
    m_counters.gcFreedVram += freedVram;
    VK_LOG_INFO("ASSET-GC freed=%d bytes=%llu runs=%d",
                freedAssets, static_cast<unsigned long long>(freedVram),
                m_counters.gcRuns);
}

void AssetBudget::recalc() {
    m_counters.tracked = static_cast<int>(m_records.size());
    m_counters.collectable = static_cast<int>(collectable().size());
    m_counters.pinned = 0;
    m_counters.totalVram = 0;
    m_counters.totalRam = 0;
    for (const auto& kv : m_records) {
        const AssetRecord& r = kv.second;
        m_counters.totalVram += r.vramBytes;
        m_counters.totalRam += r.ramBytes;
        if (r.pinned) ++m_counters.pinned;
    }
    m_counters.vramLimit = m_vramLimit;
    m_counters.ramLimit = m_ramLimit;
    m_counters.overBudget = m_counters.totalVram > m_vramLimit ||
                            m_counters.totalRam > m_ramLimit;
}

AssetBudgetStats AssetBudget::stats() const { return m_counters; }

void AssetBudget::reset() {
    m_records.clear();
    m_counters = AssetBudgetStats{};
    recalc();
}

std::uint64_t estimateTextureBytes(std::uint32_t width, std::uint32_t height,
                                   std::uint32_t mipLevels) {
    const std::uint64_t base = static_cast<std::uint64_t>(width) * height * 4u;
    // 全 mip 链上界：1 + 1/4 + 1/16 + ... < 4/3
    return mipLevels > 1 ? (base * 4u / 3u) : base;
}

// ---------------------------------------------------------------- 自检

int runAssetBudgetSelfTest() {
    int pass = 0, fail = 0;
    auto check = [&](const char* name, bool ok, const std::string& d = "") {
        std::printf("BUDGET-CHECK %s %s %s\n", ok ? "PASS" : "FAIL", name,
                    d.c_str());
        ok ? ++pass : ++fail;
    };

    AssetBudget b;
    check("initial_empty", b.stats().tracked == 0 &&
          b.collectable().empty() && !b.stats().overBudget);

    b.track("textures/a.png", 1024, 512);
    b.track("textures/b.png", 2048, 1024);
    auto s = b.stats();
    check("track_counts", s.tracked == 2 && s.totalVram == 3072 &&
          s.totalRam == 1536, std::to_string(s.totalVram));
    check("default_refs_block_gc", b.collectable().empty());

    b.track("textures/a.png", 4096, 2048);
    check("track_idempotent", b.stats().tracked == 2 &&
          b.stats().totalVram == 6144, std::to_string(b.stats().totalVram));

    b.retain("textures/a.png");
    check("release_once_still_held", !b.release("textures/a.png"));
    check("release_twice_collectable", b.release("textures/a.png") &&
          b.isCollectable("textures/a.png"));
    check("release_no_underflow", !b.release("textures/a.png") &&
          b.isCollectable("textures/a.png"));
    check("release_unknown_safe", !b.release("does/not/exist"));

    b.track("textures/pinned.png", 100, 100, true);
    b.release("textures/pinned.png");
    check("pinned_never_collectable",
          !b.isCollectable("textures/pinned.png") && b.stats().pinned == 1);
    b.pin("textures/pinned.png", false);
    check("unpin_enables_collect", b.isCollectable("textures/pinned.png"));

    const auto list = b.collectable();
    check("collectable_sorted",
          list.size() == 2 && list[0] < list[1],
          list.empty() ? "-" : list[0] + "," + list[1]);

    b.setLimits(1000, 1000);
    check("over_budget_detected", b.stats().overBudget);
    b.setLimits(1ull << 40, 1ull << 40);
    check("limit_reset_clears_flag", !b.stats().overBudget);

    b.noteGcRun(2, 4196);
    check("gc_run_accounted", b.stats().gcRuns == 1 &&
          b.stats().gcFreedAssets == 2 && b.stats().gcFreedVram == 4196);
    b.forget("textures/a.png");
    check("forget_removes", !b.has("textures/a.png") &&
          b.stats().tracked == 2);

    check("estimate_mip_chain",
          estimateTextureBytes(64, 64, 1) == 64ull * 64 * 4 &&
          estimateTextureBytes(64, 64, 4) == (64ull * 64 * 4) * 4 / 3);

    b.reset();
    check("reset_clears_all", b.stats().tracked == 0 &&
          b.stats().gcRuns == 0 && b.collectable().empty());

    std::printf("BUDGET-TOTAL pass=%d fail=%d\n", pass, fail);
    return fail;
}

} // namespace assets
