#pragma once
// ============================================================
// rhi/MemoryAllocator —— VMA 显存子分配（P1）
//
// 审计 §4 P1 点名：「VMA 已 vendored 却零使用」—— CMake 里 `vma`
// INTERFACE target 早就建好、头文件也在 third_party 里，但
// `rhi/Buffer.cpp` / `Image.cpp` / `assets/Texture.cpp` 全是逐资源
// `vkAllocateMemory`。几百个小 buffer 各占一个 VkDeviceMemory，既撞
// 驱动的最大分配数上限，也让显存碎片完全不可控。
//
// ------------------------------------------------------------
// 为什么是 opt-in（MYVK_VMA=1），而不是直接换掉
// ------------------------------------------------------------
// 211 个 verify_*.py 里有大量像素/日志基线，切换分配器会改变内存布局
// 与时序，一次全量替换无法在不开全量回归的前提下证明逐位等价（而项目
// 约定「不主动补跑全量回归」）。所以 P1 的落地是：
//   · 真实的 VMA 接入路径（Buffer / Image 两条主力）+ 可查询统计；
//   · 默认走原 `vkAllocateMemory`，行为逐位不变；
//   · `MYVK_VMA=1` 真进程冒烟 + `VMA-ALLOC`/`VMA-STATS` 锚点验证。
// 把它提成默认属于「回归授权」范畴，写进交付文档的顺延项。
//
// 头文件刻意**不 include vk_mem_alloc.h**：VMA 实现是 1.7 万行，拖进
// 每个包含 Buffer.h 的 TU 会把编译时间翻倍。这里用 `void*` 持有
// `VmaAllocation` 的不透明句柄，只在 MemoryAllocator.cpp 里 cast。
// ============================================================

#include "rhi/VulkanCommon.h"

#include <cstdint>
#include <string>

namespace rhi {

struct VmaRuntimeStats {
    bool enabled = false;       // MYVK_VMA=1
    bool initialized = false;   // vmaCreateAllocator 成功
    int allocations = 0;        // 当前存活的 allocation 数
    int totalAllocations = 0;   // 进程累计（退出时 live 通常为 0）
    std::uint64_t usedBytes = 0;   // 累计分配字节
    std::uint64_t blockBytes = 0;
    std::uint32_t libraryVersion = 0;
};

class VmaSuballocator {
public:
    static VmaSuballocator& get();

    bool shouldEnable() const;   // MYVK_VMA=1
    bool init(VkInstance instance, VkPhysicalDevice physical, VkDevice device);
    void shutdown(VkDevice device);
    bool active() const { return m_allocator != nullptr; }

    // 成功时 *outAlloc 是非空不透明句柄，调用方负责在析构时还回来。
    bool bindBuffer(VkDevice device, VkBuffer buffer,
                    VkMemoryPropertyFlags props, void** outAlloc);
    bool bindImage(VkDevice device, VkImage image,
                   VkMemoryPropertyFlags props, void** outAlloc);
    void freeAllocation(void* alloc);

    void* map(VkDevice device, void* alloc);
    void unmap(void* alloc);

    VmaRuntimeStats stats() const;

private:
    VmaSuballocator() = default;
    VmaSuballocator(const VmaSuballocator&) = delete;
    VmaSuballocator& operator=(const VmaSuballocator&) = delete;

    void* m_allocator = nullptr;   // VmaAllocator（不透明）
    VkDevice m_device = VK_NULL_HANDLE;
    int m_allocations = 0;
    int m_totalAllocations = 0;
    std::uint64_t m_usedBytes = 0;
    bool m_envRead = false;
    bool m_enabled = false;
    std::string m_lastError;
};

inline VmaSuballocator& vmaSuballocator() {
    return VmaSuballocator::get();
}

// ---- 纯 CPU 自检 ----
// 不创建 VkDevice、不调任何 Vulkan API；验证「未启用时全部安全回退」、
// 统计默认值、库版本可查、重复 shutdown 安全。
// 输出 `VMA-CHECK PASS/FAIL` 与 `VMA-TOTAL pass=N fail=0`。
int runMemoryAllocatorSelfTest();

} // namespace rhi
