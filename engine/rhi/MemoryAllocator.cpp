#include "rhi/MemoryAllocator.h"

#include "core/Logger.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>

// VMA 是单头文件库：**整个工程只能有一个 TU** 定义 VMA_IMPLEMENTATION。
// 这个 TU 就是那个唯一的位置。VMA 实现体量大且自带一些未使用静态函数，
// 在 GCC/MinGW 的 -Wall -Wextra 下会刷屏，故局部静音。
#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wall"
#pragma GCC diagnostic ignored "-Wextra"
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wunused-variable"
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#endif
#define VMA_IMPLEMENTATION
#include <vk_mem_alloc.h>
#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic pop
#endif

namespace rhi {

VmaSuballocator& VmaSuballocator::get() {
    static VmaSuballocator s;
    return s;
}

bool VmaSuballocator::shouldEnable() const {
    const char* v = std::getenv("MYVK_VMA");
    return v && v[0] && v[0] != '0';
}

bool VmaSuballocator::init(VkInstance instance, VkPhysicalDevice physical,
                           VkDevice device) {
    if (m_allocator) return true;
    if (!m_envRead) {
        m_envRead = true;
        m_enabled = shouldEnable();
    }
    if (!m_enabled) return false;
    if (instance == VK_NULL_HANDLE || physical == VK_NULL_HANDLE ||
        device == VK_NULL_HANDLE)
        return false;

    VmaAllocatorCreateInfo ci{};
    ci.instance = instance;
    ci.physicalDevice = physical;
    ci.device = device;
    // 保守声明 1.0：引擎没有用到 1.1+ 的分配相关特性，写低版本能让
    // VMA 走最稳的静态函数路径，也避免动到既有 Instance 的 API 版本。
    ci.vulkanApiVersion = VK_API_VERSION_1_0;

    VmaAllocator allocator = VK_NULL_HANDLE;
    const VkResult r = vmaCreateAllocator(&ci, &allocator);
    if (r != VK_SUCCESS || !allocator) {
        m_lastError = "vmaCreateAllocator failed";
        VK_LOG_WARN("VMA-ALLOC init=0 result=%d", static_cast<int>(r));
        return false;
    }
    m_allocator = reinterpret_cast<void*>(allocator);
    m_device = device;
    VK_LOG_INFO("VMA-ALLOC init=1 version=%u device=%p", VMA_VERSION,
                reinterpret_cast<void*>(device));
    return true;
}

void VmaSuballocator::shutdown(VkDevice device) {
    if (!m_allocator) return;
    if (device != VK_NULL_HANDLE && device != m_device) return;
    VK_LOG_INFO("VMA-STATS total=%d live=%d usedBytes=%llu onShutdown",
                m_totalAllocations, m_allocations,
                static_cast<unsigned long long>(m_usedBytes));
    vmaDestroyAllocator(reinterpret_cast<VmaAllocator>(m_allocator));
    m_allocator = nullptr;
    m_device = VK_NULL_HANDLE;
    m_allocations = 0;
    m_usedBytes = 0;
}

namespace {

VmaAllocationCreateInfo makeAllocInfo(VkMemoryPropertyFlags props) {
    VmaAllocationCreateInfo aci{};
    // ⚠ 真进程里踩过的坑（VMA 3.4.0, vk_mem_alloc.h:4259）：
    //   `VMA_MEMORY_USAGE_AUTO*` **只能**配 `vmaCreateBuffer/vmaCreateImage`
    //   （它们知道 VkBufferCreateInfo 的细节）；配
    //   `vmaAllocateMemoryForBuffer/Image` 会直接 assert：
    //   "AUTO* values can only be used with functions like vmaCreateBuffer".
    //   我们这两条路径是先由 rhi 自己 vkCreateBuffer/vkCreateImage、再只借
    //   VMA 分配内存，所以必须走 UNKNOWN + 显式 requiredFlags。
    //   requiredFlags 与原来 `findMemoryType(req.memoryTypeBits, memoryProps)`
    //   用的是同一组 props，内存类型选择语义等价。
    aci.usage = VMA_MEMORY_USAGE_UNKNOWN;
    constexpr VkMemoryPropertyFlags kMask =
        VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT |
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
        VK_MEMORY_PROPERTY_HOST_COHERENT_BIT |
        VK_MEMORY_PROPERTY_HOST_CACHED_BIT;
    aci.requiredFlags = props & kMask;
    aci.preferredFlags = props & kMask;
    return aci;
}

} // namespace

bool VmaSuballocator::bindBuffer(VkDevice device, VkBuffer buffer,
                                 VkMemoryPropertyFlags props,
                                 void** outAlloc) {
    if (outAlloc) *outAlloc = nullptr;
    if (!m_allocator || device != m_device || buffer == VK_NULL_HANDLE)
        return false;
    VmaAllocationCreateInfo aci = makeAllocInfo(props);
    VmaAllocation alloc = VK_NULL_HANDLE;
    VmaAllocationInfo info{};
    VkResult r = vmaAllocateMemoryForBuffer(
        reinterpret_cast<VmaAllocator>(m_allocator), buffer, &aci, &alloc,
        &info);
    if (r != VK_SUCCESS || !alloc) return false;
    r = vmaBindBufferMemory(reinterpret_cast<VmaAllocator>(m_allocator),
                            alloc, buffer);
    // `info.offset` 是 allocation 相对 VMA block 的偏移；**不需要**回传给
    // Buffer：`vmaMapMemory()` 返回的已经是"指向该 allocation 起点"的指针
    // （VMA 内部把块内偏移加好了），所以 `Buffer::map()` 与原路径一样
    // 从 0 开始用即可。若在这里对 offset!=0 回退，子分配就永远用不上，
    // 等于把 VMA 接成了摆设。
    (void)info;
    if (r != VK_SUCCESS) {
        vmaFreeMemory(reinterpret_cast<VmaAllocator>(m_allocator), alloc);
        if (outAlloc) *outAlloc = nullptr;
        return false;
    }
    ++m_allocations;
    ++m_totalAllocations;
    m_usedBytes += info.size;
    if (outAlloc) *outAlloc = reinterpret_cast<void*>(alloc);
    return true;
}

bool VmaSuballocator::bindImage(VkDevice device, VkImage image,
                                VkMemoryPropertyFlags props,
                                void** outAlloc) {
    if (outAlloc) *outAlloc = nullptr;
    if (!m_allocator || device != m_device || image == VK_NULL_HANDLE)
        return false;
    VmaAllocationCreateInfo aci = makeAllocInfo(props);
    VmaAllocation alloc = VK_NULL_HANDLE;
    VmaAllocationInfo info{};
    VkResult r = vmaAllocateMemoryForImage(
        reinterpret_cast<VmaAllocator>(m_allocator), image, &aci, &alloc,
        &info);
    if (r != VK_SUCCESS || !alloc) return false;
    r = vmaBindImageMemory(reinterpret_cast<VmaAllocator>(m_allocator),
                           alloc, image);
    if (r != VK_SUCCESS) {
        vmaFreeMemory(reinterpret_cast<VmaAllocator>(m_allocator), alloc);
        return false;
    }
    ++m_allocations;
    ++m_totalAllocations;
    m_usedBytes += info.size;
    if (outAlloc) *outAlloc = reinterpret_cast<void*>(alloc);
    return true;
}

void VmaSuballocator::freeAllocation(void* alloc) {
    if (!m_allocator || !alloc) return;
    vmaFreeMemory(reinterpret_cast<VmaAllocator>(m_allocator),
                  reinterpret_cast<VmaAllocation>(alloc));
    if (m_allocations > 0) --m_allocations;
}

void* VmaSuballocator::map(VkDevice device, void* alloc) {
    (void)device;
    if (!m_allocator || !alloc) return nullptr;
    void* ptr = nullptr;
    const VkResult r = vmaMapMemory(
        reinterpret_cast<VmaAllocator>(m_allocator),
        reinterpret_cast<VmaAllocation>(alloc), &ptr);
    return r == VK_SUCCESS ? ptr : nullptr;
}

void VmaSuballocator::unmap(void* alloc) {
    if (!m_allocator || !alloc) return;
    vmaUnmapMemory(reinterpret_cast<VmaAllocator>(m_allocator),
                   reinterpret_cast<VmaAllocation>(alloc));
}

VmaRuntimeStats VmaSuballocator::stats() const {
    VmaRuntimeStats s;
    s.enabled = m_envRead ? m_enabled : shouldEnable();
    s.initialized = m_allocator != nullptr;
    s.allocations = m_allocations;
    s.totalAllocations = m_totalAllocations;
    s.usedBytes = m_usedBytes;
    s.libraryVersion = static_cast<std::uint32_t>(VMA_VERSION);
    return s;
}

// ---------------------------------------------------------------- 自检

int runMemoryAllocatorSelfTest() {
    int pass = 0, fail = 0;
    auto check = [&](const char* name, bool ok, const std::string& d = "") {
        std::printf("VMA-CHECK %s %s %s\n", ok ? "PASS" : "FAIL", name,
                    d.c_str());
        ok ? ++pass : ++fail;
    };

    auto& a = VmaSuballocator::get();
    const auto s0 = a.stats();
    check("library_vendored", s0.libraryVersion >= VK_MAKE_VERSION(3, 0, 0),
          std::to_string(s0.libraryVersion));
    check("default_inactive", !s0.initialized && s0.allocations == 0 &&
          s0.totalAllocations == 0 && s0.usedBytes == 0);

    // 没 init 时所有入口必须安全回退（这正是默认路径逐位不变的依据）。
    void* out = reinterpret_cast<void*>(1);
    check("bind_buffer_safe_fallback",
          !a.bindBuffer(VK_NULL_HANDLE, VK_NULL_HANDLE, 0, &out) &&
          out == nullptr, "out reset to null");
    out = reinterpret_cast<void*>(1);
    check("bind_image_safe_fallback",
          !a.bindImage(VK_NULL_HANDLE, VK_NULL_HANDLE, 0, &out) &&
          out == nullptr, "out reset to null");
    check("map_safe_fallback",
          a.map(VK_NULL_HANDLE, nullptr) == nullptr);
    a.unmap(nullptr);
    a.freeAllocation(nullptr);
    check("free_unmap_noop_safe", true);
    a.shutdown(VK_NULL_HANDLE);
    a.shutdown(VK_NULL_HANDLE);
    check("shutdown_idempotent", !a.active());

    check("stats_enabled_matches_env",
          a.stats().enabled == a.shouldEnable());

    std::printf("VMA-TOTAL pass=%d fail=%d\n", pass, fail);
    return fail;
}

} // namespace rhi
