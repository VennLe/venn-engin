#pragma once
// ============================================================
// assets/AssetBudget —— 资产引用计数 / 显存预算 / 可回收集
//
// 审计 §4 P1 点名：`AssetManager.h:194-204` 的几张 unordered_map「只增不减」
// —— 换场景、换关卡、导入几十张贴图之后，显存一直涨到进程退出。
// 这条欠账的**根因不是没有 free，而是没有"谁还在用"的信息**：直接按
// LRU 删缓存，删到下一帧还被材质引用的那张就是 use-after-free。
//
// ------------------------------------------------------------
// 语义（决定它为什么不会误删）
// ------------------------------------------------------------
// · 资产登记时 refs = 1（一次成功加载 = 一个持有者）。
// · 只有宿主**显式 release** 之后 refs 才归零，才进入可回收集。
//   默认没有任何调用方 release → GC 一个都收不走 → **行为与 P1 之前
//   逐位一致**，211 个验证脚本不需要改。
// · `pinned` 用于常驻资产（缺省贴图 / 编辑器图标 / 默认角色），
//   refs 归零也不收。
// · `collectable()` 只是给出「可以删谁」的确定性列表，真正 erase 由
//   `AssetManager::collectGarbage()` 执行 —— 预算层不碰 GPU 对象。
//
// 纯 CPU 模块：不 include Vulkan、不碰 VkDeviceMemory，CTest 可直接跑。
// ============================================================

#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace assets {

struct AssetRecord {
    std::string key;
    std::uint64_t vramBytes = 0;
    std::uint64_t ramBytes = 0;
    int refs = 0;
    bool pinned = false;
};

struct AssetBudgetStats {
    int tracked = 0;
    int collectable = 0;
    int pinned = 0;
    int gcRuns = 0;
    int gcFreedAssets = 0;
    std::uint64_t totalVram = 0;
    std::uint64_t totalRam = 0;
    std::uint64_t gcFreedVram = 0;
    std::uint64_t vramLimit = 0;
    std::uint64_t ramLimit = 0;
    bool overBudget = false;
};

class AssetBudget {
public:
    // 默认 512 MiB 显存 / 256 MiB 内存预算。预算**只报警不自动删**：
    // 自动回收需要知道场景引用，那是上层的事。
    void setLimits(std::uint64_t vram, std::uint64_t ram);

    // 幂等登记：同一 key 重复 track 只更新字节数，不重置 refs。
    void track(const std::string& key, std::uint64_t vram,
               std::uint64_t ram, bool pinned = false);
    void retain(const std::string& key);
    // 返回 true 表示这次 release 让 refs 归零（可以进可回收集）。
    bool release(const std::string& key);
    void pin(const std::string& key, bool on);

    // 按 key 字典序返回，保证验证脚本的输出稳定。
    std::vector<std::string> collectable() const;
    bool isCollectable(const std::string& key) const;
    bool has(const std::string& key) const;
    const AssetRecord* find(const std::string& key) const;

    // 真正删除记账。由 AssetManager::collectGarbage() 在对象销毁后调用。
    void forget(const std::string& key);
    void noteGcRun(int freedAssets, std::uint64_t freedVram);

    AssetBudgetStats stats() const;
    void reset();

private:
    // std::map 而不是 unordered_map：collectable() 要确定性顺序。
    std::map<std::string, AssetRecord> m_records;
    AssetBudgetStats m_counters;
    std::uint64_t m_vramLimit = 512ull * 1024 * 1024;
    std::uint64_t m_ramLimit = 256ull * 1024 * 1024;
    void recalc();
};

// 纹理显存估算：RGBA8 全 mip 链按 4/3 上界。只用于预算报警 / GC 收益
// 统计，不是精确值 —— 压缩纹理（BC/DDS）实际更小。
std::uint64_t estimateTextureBytes(std::uint32_t width, std::uint32_t height,
                                   std::uint32_t mipLevels);

// ---- 纯 CPU 自检 ----
// 输出 `BUDGET-CHECK PASS/FAIL` 与 `BUDGET-TOTAL pass=N fail=0`。
int runAssetBudgetSelfTest();

} // namespace assets
