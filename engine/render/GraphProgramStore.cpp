#include "render/GraphProgramStore.h"

#include "rhi/Buffer.h"
#include "rhi/Device.h"
#include "core/Logger.h"

#include <cstring>
#include <string>
#include <unordered_map>

namespace render {

GraphProgramStore::~GraphProgramStore() = default;

bool GraphProgramStore::init(rhi::Device& device) {
    m_device = &device;
    m_buffer = std::make_unique<rhi::Buffer>(
        device, bufferBytes(), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
            VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    m_mapped = static_cast<GpuGraphInstr*>(m_buffer->map());
    if (!m_mapped) {
        VK_LOG_ERROR("GraphProgramStore: map failed");
        return false;
    }
    std::memset(m_mapped, 0, bufferBytes());
    m_cursor = 0;
    m_slots.clear();
    m_ready = true;
    VK_LOG_INFO("GraphProgramStore: ready (maxInstr=%u bytes=%llu)",
                kMaxInstructions,
                static_cast<unsigned long long>(bufferBytes()));
    return true;
}

VkBuffer GraphProgramStore::buffer() const {
    return m_buffer ? m_buffer->get() : VK_NULL_HANDLE;
}

uint32_t GraphProgramStore::upload(const std::vector<GpuGraphInstr>& instr,
                                   const char* sign) {
    if (!m_ready || instr.empty()) return 0;
    if (instr.size() > kMaxInstructions) return 0;

    const std::string key = sign ? sign : "";
    const auto it = m_slots.find(key);
    uint32_t start = 0;
    // 命中缓存还要求指令条数一致：同一个 sign 理论上条数必然相同，
    // 这里显式校验，避免外部传错 sign 时把相邻程序踩掉。
    if (!key.empty() && it != m_slots.end() &&
        it->second.second == instr.size()) {
        start = it->second.first;
    } else {
        start = m_cursor;
        m_cursor += static_cast<uint32_t>(instr.size());
        if (m_cursor > kMaxInstructions) return 0;
        if (!key.empty()) m_slots[key] = {start, static_cast<uint32_t>(instr.size())};
    }
    std::memcpy(m_mapped + start, instr.data(),
                instr.size() * sizeof(GpuGraphInstr));
    return start + 1;  // 0 保留给"无程序"
}

}  // namespace render
