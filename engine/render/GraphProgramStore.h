#pragma once
// ============================================================
// render/GraphProgramStore —— 材质图指令流的 GPU 承载（P3/P4）
//
// 把 materialgraph::MGProgram 的定长指令数组上传到一个常驻 SSBO，
// pbr.frag 的通用解释器按页表 graph.x/y 指定的区间执行。
//
// 设计要点：
//   · 单个 HOST_VISIBLE buffer，容量 kMaxInstructions 条；
//   · 程序是"稀疏注册 + 稳定槽位"：材质第一次带图时分配一段，
//     之后内容变了就原地重写（缓冲对象不变 → 描述符不用刷新）；
//   · 没有图的材质 graph.y = 0，解释器一个寄存器都不碰 → 逐像素基线。
//
// 与 GpuMaterialPage.graph 的契约：
//   graph.x = 指令起始下标, graph.y = 条数, graph.z = closure 掩码。
// ============================================================

#include "material/MaterialGraphProgram.h"

#include <vulkan/vulkan.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace rhi { class Device; class Buffer; }

namespace render {

// 32 B / 指令，与 MaterialGraphProgram.h 的 MGInstr / GLSL MGInstr 逐字节一致。
struct GpuGraphInstr {
    std::uint32_t op, dst, a, b;   // h
    float imm[4];                  // imm
};
// 必须能直接 memcpy materialgraph::MGInstr 的数组（逐字节同构）。
static_assert(sizeof(GpuGraphInstr) == sizeof(materialgraph::MGInstr),
              "GPU 指令与 CPU 指令必须逐字节同构（32B）");
static_assert(offsetof(GpuGraphInstr, imm) ==
                  offsetof(materialgraph::MGInstr, imm),
              "imm 偏移必须一致");

class GraphProgramStore {
public:
    static constexpr uint32_t kMaxInstructions = 8192;

    GraphProgramStore() = default;
    ~GraphProgramStore();
    GraphProgramStore(const GraphProgramStore&) = delete;
    GraphProgramStore& operator=(const GraphProgramStore&) = delete;

    bool init(rhi::Device& device);
    VkBuffer buffer() const;
    VkDeviceSize bufferBytes() const { return sizeof(GpuGraphInstr) * kMaxInstructions; }

    // 上传一段指令，返回起始下标。count=0 或超额返回 0（= 无程序）。
    // 相同 sign 重复注册会原地覆盖（sign 是图的稳定 digest 字符串）。
    uint32_t upload(const std::vector<GpuGraphInstr>& instr, const char* sign);

private:
    rhi::Device* m_device = nullptr;
    std::unique_ptr<rhi::Buffer> m_buffer;
    GpuGraphInstr* m_mapped = nullptr;
    uint32_t m_cursor = 0;
    // sign → (起始下标, 指令条数)。必须是实例成员：函数内 static 会
    // 在 Renderer 重建后把新 buffer 的偏移当成旧的，读到别人的指令。
    std::unordered_map<std::string, std::pair<uint32_t, uint32_t>> m_slots;
    bool m_ready = false;
};

}  // namespace render
