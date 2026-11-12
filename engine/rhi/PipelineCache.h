#pragma once
// ============================================================
// rhi/PipelineCache —— VkPipelineCache 磁盘持久化
//
// 审计 §4 P1 点名：「全库零命中，只有进程内 unordered_map」。也就是每次
// 启动都要把上百条 SPIR-V 变体重新编译一遍，冷启动几秒到几十秒；而
// Vulkan 本来就提供 `vkGetPipelineCacheData` 把编译结果落盘复用。
//
// ------------------------------------------------------------
// 三条纪律
// ------------------------------------------------------------
// ① **身份绑定**：cache 数据只对「同一驱动 + 同一 GPU + 同一驱动的
//    pipelineCacheUUID」有效。文件头写 vendorID / deviceID /
//    driverVersion / UUID，读时逐项比对，任一不符就当 miss 重新建 ——
//    绝不能把 A 卡的缓存喂给 B 卡（驱动允许忽略，但也可能直接崩）。
// ② **损坏必须静默回退，不能让引擎起不来**：截断 / magic 错 /
//    校验和不符 / 旧版本一律当作「没有缓存」，打一行 WARN 继续。
//    落盘用 `.tmp` + rename，写一半掉电也不会毁掉上一份好缓存。
// ③ **生命周期挂在 Device 上**：`Device::~Device()` 在 vkDestroyDevice
//    之前调 `shutdown(device)`，先 flush 再销毁 cache handle。反过来
//    顺序会在已销毁的 VkDevice 上调用 Vulkan API。
//
// 文件层（encode/decode/load）是**纯 CPU 函数**，不碰 Vulkan 句柄，
// 因此 `runPipelineCacheSelfTest()` 能在无 GPU 的 CTest 里跑完整校验。
// ============================================================

#include "rhi/VulkanCommon.h"

#include <cstdint>
#include <string>
#include <vector>

namespace rhi {

class Device;

constexpr std::uint32_t kPipelineCacheMagic = 0x434b5056;  // "VPKC" 小端
constexpr std::uint32_t kPipelineCacheVersion = 1;

struct CacheFile {
    std::uint32_t version = kPipelineCacheVersion;
    std::uint32_t vendorID = 0;
    std::uint32_t deviceID = 0;
    std::uint32_t driverVersion = 0;
    std::uint8_t uuid[VK_UUID_SIZE] = {};
    std::vector<std::uint8_t> payload;  // vkGetPipelineCacheData 的原始字节
};

// ---- 纯 CPU 文件层（自检直接测这一层）----
std::vector<std::uint8_t> encodeCacheFile(const CacheFile& f);
bool decodeCacheFile(const std::uint8_t* data, std::size_t size, CacheFile& out,
                     std::string& err);
std::uint64_t cacheChecksum(const std::uint8_t* data, std::size_t size);

// 从磁盘读一份**身份匹配且校验通过**的 payload。
// 返回 false 时 reason 是给日志 / 自检看的短标签（no_file / bad_magic /
// bad_version / truncated / checksum / identity / read_error）。
bool loadCachePayload(const std::string& path,
                      const VkPhysicalDeviceProperties& props,
                      std::vector<std::uint8_t>& payload, std::string& reason,
                      std::size_t* fileBytes = nullptr);

// 按当前 props 编码并原子落盘；返回写入字节数（0 = 失败）。
std::size_t saveCachePayload(const std::string& path,
                             const VkPhysicalDeviceProperties& props,
                             const std::vector<std::uint8_t>& payload);

struct PipelineCacheStats {
    int loadHit = 0;
    int loadMiss = 0;
    int saveCount = 0;
    std::size_t loadedBytes = 0;
    std::size_t savedBytes = 0;
    int pipelinesCreated = 0;
    std::string lastReason;
    bool enabled = true;
    std::string path;
};

class PipelineCacheStore {
public:
    static PipelineCacheStore& get();

    // 取（必要时创建）该 VkDevice 的 cache handle。返回 VK_NULL_HANDLE
    // 表示「本次不用缓存」，调用方把它直接传给 vkCreate*Pipelines 即可。
    VkPipelineCache acquire(Device& device);

    // 每次成功创建一条管线后调用：把该 cache 标脏，flush 时才真写盘。
    void notePipelineCreated(VkDevice device);

    void flushAll();
    void shutdown(VkDevice device);

    void setEnabled(bool on) { m_enabled = on; }
    bool enabled() const { return m_enabled; }
    void setPath(const std::string& p) { m_pathOverride = p; }
    const PipelineCacheStats& stats() const { return m_stats; }

    // 默认路径：<cwd>/cache/pipeline.cache；`MYVK_PIPELINE_CACHE_PATH` 覆盖。
    std::string defaultPath() const;

private:
    PipelineCacheStore();
    ~PipelineCacheStore() = default;
    PipelineCacheStore(const PipelineCacheStore&) = delete;
    PipelineCacheStore& operator=(const PipelineCacheStore&) = delete;

    struct Entry {
        VkDevice device = VK_NULL_HANDLE;
        VkPipelineCache handle = VK_NULL_HANDLE;
        VkPhysicalDeviceProperties props{};
        std::string path;
        bool dirty = false;
    };
    std::vector<Entry> m_entries;
    PipelineCacheStats m_stats;
    bool m_enabled = true;
    std::string m_pathOverride;
    bool m_envRead = false;
    void readEnvOnce();
};

// 便捷入口，供 Pipeline.cpp / ComputePipeline.cpp 用。
VkPipelineCache pipelineCacheFor(Device& device);

// ---- 纯 CPU 自检 ----
// 输出 `PCACHE-CHECK PASS/FAIL` 与 `PCACHE-TOTAL pass=N fail=0`。
int runPipelineCacheSelfTest();

} // namespace rhi
