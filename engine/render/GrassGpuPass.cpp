#include "render/GrassGpuPass.h"

#include "assets/Mesh.h"
#include "core/Logger.h"
#include "render/ShaderPath.h"
#include "rhi/Buffer.h"
#include "rhi/Device.h"
#include "rhi/Pipeline.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

namespace render {

namespace {

constexpr std::uint32_t kBladeVerts = (grassfield::kBladeSegments + 1) * 2;
constexpr std::uint32_t kBladeIndices = grassfield::kBladeSegments * 6;

struct BladeVertex {
    glm::vec4 posHeight;  // x = ±半宽(归一化), y = h, w = h
};
static_assert(sizeof(BladeVertex) == 16, "blade stride");

void mixHash(std::uint64_t& h, std::uint64_t v) {
    h ^= v + 0x9e3779b97f4a7c15ULL + (h << 6) + (h >> 2);
}

std::uint64_t bitsOf(float f) {
    std::uint32_t u = 0;
    std::memcpy(&u, &f, sizeof(u));
    return u;
}

// 从承载网格按**面积加权**采出世界空间的表面点。
// 细分过的平面 / O 衰减推过的地形都能直接贴合 —— 这正是 #471 的产出
// 与 #472 的交汇点：草长在变形后的三角面上，不是悬在包围盒平面上。
std::vector<grassfield::SurfaceSample> sampleSurface(
    const assets::Mesh* mesh, const glm::mat4& model,
    std::uint32_t seed, std::uint32_t want) {
    std::vector<grassfield::SurfaceSample> out;
    if (want == 0) return out;
    out.reserve(want);

    const bool hasTris = mesh && mesh->indices().size() >= 3 &&
                         mesh->vertices().size() >= 3;
    if (!hasTris) {
        // 退化路径：没有网格时铺在实体局部的单位 XZ 平面上。
        for (std::uint32_t i = 0; i < want; ++i) {
            const float a = static_cast<float>(i) * 2.39996323f;
            const float r = std::sqrt(fur::hash01(seed, i, 41));
            const glm::vec3 local(std::cos(a) * r * 0.5f, 0.0f,
                                  std::sin(a) * r * 0.5f);
            out.push_back(grassfield::SurfaceSample{
                glm::vec3(model * glm::vec4(local, 1.0f)),
                glm::vec3(0.0f, 1.0f, 0.0f)});
        }
        return out;
    }

    const auto& verts = mesh->vertices();
    const auto& idx = mesh->indices();
    const std::size_t triCount = idx.size() / 3;

    // 面积 CDF：大三角分到更多草，避免细密处堆成一坨。
    std::vector<float> cdf;
    cdf.reserve(triCount + 1);
    cdf.push_back(0.0f);
    for (std::size_t t = 0; t < triCount; ++t) {
        const glm::vec3& p0 = verts[idx[t * 3 + 0]].pos;
        const glm::vec3& p1 = verts[idx[t * 3 + 1]].pos;
        const glm::vec3& p2 = verts[idx[t * 3 + 2]].pos;
        const float area = 0.5f * glm::length(glm::cross(p1 - p0, p2 - p0));
        cdf.push_back(cdf.back() + area);
    }
    const float total = cdf.back();
    if (total <= 1e-9f) {
        // 退化成零面积网格：全部落在第一个点，至少不崩。
        out.assign(want, grassfield::SurfaceSample{
            glm::vec3(model * glm::vec4(verts[idx[0]].pos, 1.0f)),
            glm::vec3(0.0f, 1.0f, 0.0f)});
        return out;
    }

    // 分层采样 + hash 抖动：确定性，且比纯随机更均匀。
    for (std::uint32_t i = 0; i < want; ++i) {
        const float target =
            (static_cast<float>(i) + fur::hash01(seed, i, 42)) /
            static_cast<float>(want) * total;
        const auto it = std::lower_bound(cdf.begin() + 1, cdf.end(), target);
        const std::size_t t = std::min<std::size_t>(
            static_cast<std::size_t>(it - cdf.begin() - 1), triCount - 1);
        const glm::vec3& p0 = verts[idx[t * 3 + 0]].pos;
        const glm::vec3& p1 = verts[idx[t * 3 + 1]].pos;
        const glm::vec3& p2 = verts[idx[t * 3 + 2]].pos;
        const glm::vec2 uv = grassfield::barycentricAt(seed,
                                                       static_cast<int>(i));
        const glm::vec3 p = p0 * uv.x + p1 * uv.y + p2 * (1.0f - uv.x - uv.y);
        glm::vec3 n = glm::cross(p1 - p0, p2 - p0);
        n = glm::length(n) > 1e-8f ? glm::normalize(glm::mat3(model) * n)
                                   : glm::vec3(0.0f, 1.0f, 0.0f);
        out.push_back(grassfield::SurfaceSample{
            glm::vec3(model * glm::vec4(p, 1.0f)), n});
    }
    return out;
}

} // namespace

GrassGpuPass::~GrassGpuPass() { shutdown(); }

bool GrassGpuPass::init(const InitInfo& info) {
    m_info = info;
    m_device = info.device;
    if (!m_device || info.sharedLayout == VK_NULL_HANDLE ||
        info.renderPass == VK_NULL_HANDLE) {
        VK_LOG_WARN("GRASS-INIT skipped (device/layout/renderpass missing)");
        return false;
    }
    if (!createGeometry() || !createPipeline()) return false;
    m_initialized = true;
    VK_LOG_INFO("GRASS-INIT ready bladeVerts=%u bladeIndices=%u samples=%u",
                kBladeVerts, kBladeIndices,
                static_cast<unsigned>(info.samples));
    return true;
}

void GrassGpuPass::shutdown() {
    m_pipeline.reset();
    m_bladeVerts.reset();
    m_bladeIndices.reset();
    m_instanceBufs.clear();
    m_instances.clear();
    m_ranges.clear();
    m_signature = 0;
    m_initialized = false;
}

bool GrassGpuPass::createGeometry() {
    // 一片 4 段渐细草叶：每层左右两点，三角形按层串起来。
    std::vector<BladeVertex> verts;
    verts.reserve(kBladeVerts);
    for (int i = 0; i <= grassfield::kBladeSegments; ++i) {
        const float h = static_cast<float>(i) /
                        static_cast<float>(grassfield::kBladeSegments);
        const float half = 0.5f * std::pow(1.0f - h, 0.7f);
        verts.push_back(BladeVertex{glm::vec4(-half, h, 0.0f, h)});
        verts.push_back(BladeVertex{glm::vec4(half, h, 0.0f, h)});
    }
    std::vector<std::uint32_t> idx;
    idx.reserve(kBladeIndices);
    for (int i = 0; i < grassfield::kBladeSegments; ++i) {
        const std::uint32_t b = static_cast<std::uint32_t>(i * 2);
        idx.push_back(b);     idx.push_back(b + 1); idx.push_back(b + 2);
        idx.push_back(b + 1); idx.push_back(b + 3); idx.push_back(b + 2);
    }
    m_indexCount = static_cast<std::uint32_t>(idx.size());

    const VkMemoryPropertyFlags hostMem =
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
        VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    m_bladeVerts = std::make_unique<rhi::Buffer>(
        *m_device, verts.size() * sizeof(BladeVertex),
        VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, hostMem);
    m_bladeVerts->writeData(verts.data(), verts.size() * sizeof(BladeVertex));
    m_bladeIndices = std::make_unique<rhi::Buffer>(
        *m_device, idx.size() * sizeof(std::uint32_t),
        VK_BUFFER_USAGE_INDEX_BUFFER_BIT, hostMem);
    m_bladeIndices->writeData(idx.data(), idx.size() * sizeof(std::uint32_t));
    return true;
}

bool GrassGpuPass::createPipeline() {
    rhi::PipelineDesc d;
    d.vertSpv = vkutil::readFile(resolveShaderPath("grass.vert.spv"));
    d.fragSpv = vkutil::readFile(resolveShaderPath("grass.frag.spv"));
    if (d.vertSpv.empty() || d.fragSpv.empty()) {
        VK_LOG_WARN("GRASS-SHADER-MISSING vert=%zu frag=%zu",
                    d.vertSpv.size(), d.fragSpv.size());
        return false;
    }

    VkVertexInputBindingDescription vb{};
    vb.binding = 0;
    vb.stride = sizeof(BladeVertex);
    vb.inputRate = VK_VERTEX_INPUT_RATE_VERTEX;
    d.vertexBindings.push_back(vb);
    vb.binding = 1;
    vb.stride = sizeof(grassfield::GrassInstance);
    vb.inputRate = VK_VERTEX_INPUT_RATE_INSTANCE;
    d.vertexBindings.push_back(vb);

    VkVertexInputAttributeDescription va{};
    va.format = VK_FORMAT_R32G32B32A32_SFLOAT;
    va.location = 0; va.binding = 0; va.offset = 0;
    d.vertexAttributes.push_back(va);
    va.location = 2; va.binding = 1; va.offset = 0;
    d.vertexAttributes.push_back(va);
    va.location = 3; va.binding = 1; va.offset = 16;
    d.vertexAttributes.push_back(va);
    va.location = 4; va.binding = 1; va.offset = 32;
    d.vertexAttributes.push_back(va);

    // 直接借用前向管线布局：set 0 已经绑好，push range 完全一致。
    d.sharedLayout = m_info.sharedLayout;
    d.pushConstant.stageFlags =
        VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
    d.pushConstant.offset = 0;
    d.pushConstant.size = 128;
    d.renderPass = m_info.renderPass;
    d.samples = m_info.samples;
    d.depthTest = true;
    d.depthWrite = true;
    d.blendEnable = false;
    d.cullMode = VK_CULL_MODE_NONE;  // 草叶两面都要看得见
    d.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;

    m_pipeline = std::make_unique<rhi::Pipeline>(*m_device, d);
    return m_pipeline->get() != VK_NULL_HANDLE;
}

bool GrassGpuPass::ensureInstanceBuffers(std::uint32_t needed) {
    const std::size_t frames = std::max<std::uint32_t>(1, m_info.framesInFlight);
    const VkDeviceSize bytes =
        static_cast<VkDeviceSize>(std::max<std::uint32_t>(1, needed)) *
        sizeof(grassfield::GrassInstance);
    const bool same = m_instanceBufs.size() == frames &&
                      m_instanceBufs.front() &&
                      m_instanceBufs.front()->size() >= bytes;
    if (same) return true;

    m_instanceBufs.clear();
    m_instanceBufs.reserve(frames);
    const VkMemoryPropertyFlags hostMem =
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
        VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    for (std::size_t i = 0; i < frames; ++i) {
        m_instanceBufs.push_back(std::make_unique<rhi::Buffer>(
            *m_device, bytes, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, hostMem));
    }
    return true;
}

std::uint64_t GrassGpuPass::signatureOf(
    const std::vector<GrassFieldSpec>& specs) const {
    std::uint64_t h = 0xcbf29ce484222325ULL;
    for (const auto& f : specs) {
        const auto& s = f.settings;
        mixHash(h, f.entityId);
        mixHash(h, reinterpret_cast<std::uintptr_t>(f.surface));
        if (f.surface) {
            mixHash(h, f.surface->vertices().size());
            mixHash(h, f.surface->indices().size());
        }
        mixHash(h, s.seed);
        mixHash(h, static_cast<std::uint64_t>(s.count));
        mixHash(h, static_cast<std::uint64_t>(s.displayCount));
        mixHash(h, bitsOf(s.length));
        mixHash(h, bitsOf(s.rootDiameter));
        mixHash(h, bitsOf(s.brownian));
        mixHash(h, bitsOf(s.damping));
        mixHash(h, bitsOf(s.jitterLength));
        mixHash(h, bitsOf(s.jitterYaw));
        mixHash(h, bitsOf(s.jitterLean));
        mixHash(h, bitsOf(s.displayNear));
        mixHash(h, bitsOf(s.displayFar));
        mixHash(h, bitsOf(s.roughness));
        for (int c = 0; c < 4; ++c)
            for (int r = 0; r < 4; ++r) mixHash(h, bitsOf(f.model[c][r]));
    }
    return h;
}

void GrassGpuPass::rebuild(const std::vector<GrassFieldSpec>& specs) {
    m_instances.clear();
    m_ranges.clear();
    for (const auto& spec : specs) {
        if (!spec.settings.enabled) continue;
        fur::HairFurSettings s = spec.settings;
        fur::clampSettings(s);
        const int capI = std::min(s.count, s.displayCount);
        std::uint32_t cap = static_cast<std::uint32_t>(std::max(0, capI));
        const auto used = static_cast<std::uint32_t>(m_instances.size());
        cap = std::min<std::uint32_t>(
            cap, used < grassfield::kMaxInstances
                     ? grassfield::kMaxInstances - used : 0u);
        if (cap == 0) continue;

        const auto samples = sampleSurface(spec.surface, spec.model, s.seed, cap);
        const auto field = grassfield::buildField(s, samples, cap);
        if (field.empty()) continue;

        Range r;
        r.first = static_cast<std::uint32_t>(m_instances.size());
        r.count = static_cast<std::uint32_t>(field.size());
        r.settings = s;
        r.center = glm::vec3(spec.model[3]);
        if (!samples.empty()) {
            glm::vec3 sum(0.0f);
            for (const auto& p : samples) sum += p.position;
            r.center = sum / static_cast<float>(samples.size());
        }
        m_instances.insert(m_instances.end(), field.begin(), field.end());
        m_ranges.push_back(r);
    }

    if (m_instances.empty()) {
        m_instanceBufs.clear();
        return;
    }
    if (!ensureInstanceBuffers(
            static_cast<std::uint32_t>(m_instances.size()))) return;
    const std::size_t bytes = m_instances.size() * sizeof(grassfield::GrassInstance);
    for (auto& b : m_instanceBufs) b->writeData(m_instances.data(), bytes);
    VK_LOG_INFO("GRASS-FIELD built fields=%zu instances=%zu",
                m_ranges.size(), m_instances.size());
}

void GrassGpuPass::sync(const std::vector<GrassFieldSpec>& specs,
                        const glm::vec3& camPos) {
    m_camPos = camPos;
    if (!m_initialized) return;
    const std::uint64_t sig = signatureOf(specs);
    if (sig == m_signature && !m_instances.empty()) return;
    m_signature = sig;
    rebuild(specs);
}

void GrassGpuPass::record(VkCommandBuffer cmd, std::uint32_t frameIndex,
                          float dt) {
    if (!m_initialized || !m_pipeline || m_instances.empty() ||
        m_instanceBufs.empty()) return;
    m_time += dt;

    const std::size_t slot = frameIndex % m_instanceBufs.size();
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_pipeline->get());
    VkBuffer vbs[2] = {m_bladeVerts->get(), m_instanceBufs[slot]->get()};
    VkDeviceSize offsets[2] = {0, 0};
    vkCmdBindVertexBuffers(cmd, 0, 2, vbs, offsets);
    vkCmdBindIndexBuffer(cmd, m_bladeIndices->get(), 0, VK_INDEX_TYPE_UINT32);

    const VkPipelineLayout layout = m_pipeline->layout();
    std::uint32_t drawn = 0;
    std::uint32_t calls = 0;
    for (const Range& r : m_ranges) {
        const float dist = glm::length(r.center - m_camPos);
        std::uint32_t visible = static_cast<std::uint32_t>(
            fur::visibleCountAt(r.settings, dist));
        visible = std::min(visible, r.count);
        if (visible == 0) continue;
        const grassfield::GrassWind w =
            grassfield::makeWind(r.settings, m_time);
        // 借用前向 sharedLayout，其 push range 的 stageFlags 是
        // VERTEX|FRAGMENT（虽然草只在 VS 里读）。这里必须逐位一致，
        // 否则 VUID-vkCmdPushConstants-offset-01796 会刷验证层错误。
        vkCmdPushConstants(cmd, layout,
                           VK_SHADER_STAGE_VERTEX_BIT |
                               VK_SHADER_STAGE_FRAGMENT_BIT,
                           0, static_cast<std::uint32_t>(sizeof(w)), &w);
        vkCmdDrawIndexed(cmd, m_indexCount, visible, 0, 0, r.first);
        drawn += visible;
        ++calls;
    }
    VK_LOG_INFO("GRASS-GPU fields=%u drawn=%u drawCalls=%u time=%.3f",
                static_cast<unsigned>(m_ranges.size()), drawn, calls, m_time);
}

} // namespace render
