#pragma once
// ============================================================
// render/GrassGpuPass —— #472 草 GPU 实例化 + 风场
//
// 为什么是「前向 Pass 内一条新管线」，不是独立 RenderPass：
//   草要吃场景深度（被石头/角色正确遮挡），独立 Pass 得重写深度测试，
//   WaterPass 那种做法在这里纯属自找麻烦。借前向的 sharedLayout 之后，
//   set 0 的绑定原封不动，切管线零成本。
//
// 为什么不复用 set0/binding13 的实例 SSBO：
//   那是前向合批的私有槽，firstInstance 与 DRAW-BATCH 统计绑死。草用
//   VK_VERTEX_INPUT_RATE_INSTANCE 的逐实例顶点属性，完全独立 ——
//   verify_instancing 的「开关前后像素等价」不受影响。
//
// 老场景零变化：没有启用的 HairFurComponent 时，sync 不建任何缓冲、
// record 一条命令都不录，连日志都不打。
// ============================================================

#include "foliage/GrassField.h"

#include "rhi/VulkanCommon.h"

#include <glm/glm.hpp>

#include <cstdint>
#include <memory>
#include <vector>

namespace assets { class Mesh; }
namespace rhi { class Buffer; class Device; class Pipeline; }

namespace render {

// 渲染层收集到的「一片草地」。表面采样由本 pass 从网格现算，
// Renderer 只需把组件参数、世界矩阵与网格指针交过来。
struct GrassFieldSpec {
    fur::HairFurSettings settings{};
    glm::mat4 model{1.0f};
    const assets::Mesh* surface = nullptr;
    std::uint32_t entityId = 0;
};

class GrassGpuPass {
public:
    struct InitInfo {
        rhi::Device* device = nullptr;
        // 前向管线的 layout（借用，不拥有）。descriptor set 0 已经由
        // recordFrame 绑好，草管线用同一份 layout 就不会打断它。
        VkPipelineLayout sharedLayout = VK_NULL_HANDLE;
        VkRenderPass renderPass = VK_NULL_HANDLE;
        VkSampleCountFlagBits samples = VK_SAMPLE_COUNT_1_BIT;
        std::uint32_t framesInFlight = 3;
    };

    GrassGpuPass() = default;
    ~GrassGpuPass();
    GrassGpuPass(const GrassGpuPass&) = delete;
    GrassGpuPass& operator=(const GrassGpuPass&) = delete;

    bool init(const InitInfo& info);
    void shutdown();
    bool ready() const { return m_pipeline != nullptr; }

    // 每帧调用。只有参数 / 网格 / 变换变了才重建实例缓冲；
    // 相机位置只影响 record 里的 instanceCount（距离 LOD）。
    void sync(const std::vector<GrassFieldSpec>& specs,
              const glm::vec3& camPos);

    // 在前向 Pass 内、不透明绘制之后调用。dt 用于推进风相位。
    void record(VkCommandBuffer cmd, std::uint32_t frameIndex, float dt);

    std::uint32_t instanceCount() const {
        return static_cast<std::uint32_t>(m_instances.size());
    }
    std::uint32_t fieldCount() const {
        return static_cast<std::uint32_t>(m_ranges.size());
    }
    float windTime() const { return m_time; }

private:
    struct Range {
        std::uint32_t first = 0;
        std::uint32_t count = 0;
        glm::vec3 center{0.0f};
        fur::HairFurSettings settings{};
    };

    bool createGeometry();
    bool createPipeline();
    bool ensureInstanceBuffers(std::uint32_t needed);
    std::uint64_t signatureOf(const std::vector<GrassFieldSpec>& specs) const;
    void rebuild(const std::vector<GrassFieldSpec>& specs);

    rhi::Device* m_device = nullptr;
    InitInfo m_info{};

    std::unique_ptr<rhi::Buffer> m_bladeVerts;
    std::unique_ptr<rhi::Buffer> m_bladeIndices;
    // 每帧一份，避免 sync 写实例时 GPU 还在读上一帧。
    std::vector<std::unique_ptr<rhi::Buffer>> m_instanceBufs;
    std::unique_ptr<rhi::Pipeline> m_pipeline;

    std::vector<grassfield::GrassInstance> m_instances;
    std::vector<Range> m_ranges;
    glm::vec3 m_camPos{0.0f};
    float m_time = 0.0f;
    std::uint32_t m_indexCount = 0;
    std::uint64_t m_signature = 0;
    bool m_initialized = false;
};

} // namespace render
