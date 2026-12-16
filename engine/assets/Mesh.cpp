#include "assets/Mesh.h"
#include "core/Logger.h"
#include "rhi/Device.h"
#include "rhi/CommandPool.h"
#include "rhi/Buffer.h"

#include <algorithm>
#include <cmath>
#include <cstdint>

#include <glm/gtc/constants.hpp>

namespace assets {

// ---------------- 网格上传 / 绘制 ----------------

Mesh::~Mesh() {
    // Buffer 由 rhi 层 RAII 管理；此处延迟到 Device 销毁前由 AssetManager 释放
    delete m_vertexBuffer;
    delete m_indexBuffer;
    m_vertexBuffer = nullptr;
    m_indexBuffer = nullptr;
}

// ---------------- morp（§14）----------------

// ---------------- 顶点输入属性表（§13 / §15）----------------
//
// 位置 0..9 的**全表**。按 location 升序（Vulkan 要求），偏移一律取
// `offsetof(Vertex, ...)` —— 手写数字是"改字段忘了改这里"的经典来源。
VkVertexInputAttributeDescription Vertex::attributeAt(int location) {
    VkVertexInputAttributeDescription a{};
    a.binding = 0;
    a.location = static_cast<uint32_t>(location);
    switch (location) {
        case 0: a.format = VK_FORMAT_R32G32B32_SFLOAT;    a.offset = offsetof(Vertex, pos);        break;
        case 1: a.format = VK_FORMAT_R32G32B32_SFLOAT;    a.offset = offsetof(Vertex, normal);     break;
        case 2: a.format = VK_FORMAT_R32G32_SFLOAT;       a.offset = offsetof(Vertex, uv);         break;
        case 3: a.format = VK_FORMAT_R32G32B32A32_UINT;   a.offset = offsetof(Vertex, joints);     break;
        case 4: a.format = VK_FORMAT_R32G32B32A32_SFLOAT; a.offset = offsetof(Vertex, weights);    break;
        case 5: a.format = VK_FORMAT_R32G32B32A32_SFLOAT; a.offset = offsetof(Vertex, color);      break;
        case 6: a.format = VK_FORMAT_R32G32_SFLOAT;       a.offset = offsetof(Vertex, uv2);        break;
        case 7: a.format = VK_FORMAT_R32_UINT;            a.offset = offsetof(Vertex, morphBase);  break;
        case 8: a.format = VK_FORMAT_R32_UINT;            a.offset = offsetof(Vertex, morphCount); break;
        case 9: a.format = VK_FORMAT_R32G32B32A32_SFLOAT; a.offset = offsetof(Vertex, tangent);    break;
        default: break;   // 调用方保证不越界；越界给一条"未定义但无害"的
    }
    return a;
}

std::vector<VkVertexInputAttributeDescription> Vertex::attributesFor(
    std::initializer_list<int> locations) {
    std::vector<VkVertexInputAttributeDescription> out;
    out.reserve(locations.size());
    for (int loc : locations) {
        if (loc < 0 || loc > 9) continue;
        out.push_back(attributeAt(loc));
    }
    return out;
}

std::vector<VkVertexInputAttributeDescription> Vertex::attributeDescriptions(
    int count) {
    // 连续前缀（0..count-1）。**只有"真的只读前几条"的管线能用它** ——
    // 主前向读 0..5 + 7/8/9（跳过 6），必须走 attributeDescriptions()。
    std::vector<VkVertexInputAttributeDescription> out;
    if (count < 0) count = 0;
    if (count > 10) count = 10;
    out.reserve(static_cast<std::size_t>(count));
    for (int i = 0; i < count; ++i) out.push_back(attributeAt(i));
    return out;
}

void Mesh::setMorph(std::vector<MorphDelta> deltas,
                    std::vector<std::string> names,
                    std::vector<MorphChannel> channels) {
    m_morphDeltas = std::move(deltas);
    m_morphNames = std::move(names);
    m_morphChannels = std::move(channels);
}

void Mesh::upload(rhi::Device& device, rhi::CommandPool& cmdPool,
                  std::vector<Vertex> vertices, std::vector<uint32_t> indices) {
    if (vertices.empty() || indices.empty()) {
        throw std::runtime_error("Mesh::upload: empty mesh data");
    }
    m_vertices = std::move(vertices);
    m_indices = std::move(indices);
    m_indexCount = static_cast<uint32_t>(m_indices.size());

    // ---- 局部 AABB（算一次，供阴影范围 / 拾取 / 贴地使用）----
    m_boundsMin = m_vertices[0].pos;
    m_boundsMax = m_vertices[0].pos;
    for (const Vertex& v : m_vertices) {
        m_boundsMin = glm::min(m_boundsMin, v.pos);
        m_boundsMax = glm::max(m_boundsMax, v.pos);
    }
    m_hasBounds = true;

    delete m_vertexBuffer;
    delete m_indexBuffer;

    m_vertexBuffer = rhi::Buffer::createDeviceLocal(
        device, cmdPool, m_vertices.data(),
        m_vertices.size() * sizeof(Vertex),
        VK_BUFFER_USAGE_VERTEX_BUFFER_BIT)
        .release();

    m_indexBuffer = rhi::Buffer::createDeviceLocal(
        device, cmdPool, m_indices.data(),
        m_indices.size() * sizeof(uint32_t),
        VK_BUFFER_USAGE_INDEX_BUFFER_BIT)
        .release();
}

void Mesh::draw(VkCommandBuffer cmd) const {
    drawInstanced(cmd, 1, 0);
}

void Mesh::bindGeometry(VkCommandBuffer cmd) const {
    if (!m_vertexBuffer || !m_indexBuffer) return;

    VkBuffer vbs[] = {m_vertexBuffer->get()};
    VkDeviceSize offsets[] = {0};
    vkCmdBindVertexBuffers(cmd, 0, 1, vbs, offsets);
    vkCmdBindIndexBuffer(cmd, m_indexBuffer->get(), 0, VK_INDEX_TYPE_UINT32);
}

void Mesh::drawInstanced(VkCommandBuffer cmd, uint32_t instanceCount,
                         uint32_t firstInstance) const {
    if (!m_vertexBuffer || !m_indexBuffer) return;

    bindGeometry(cmd);
    vkCmdDrawIndexed(cmd, m_indexCount, instanceCount, 0, 0, firstInstance);
}

// ---------------- 几何生成 ----------------

void Mesh::addFace(std::vector<Vertex>& verts, std::vector<uint32_t>& idx,
                   glm::vec3 n, glm::vec3 u, glm::vec3 v, float half,
                   bool offsetAlongNormal) {
    uint32_t base = static_cast<uint32_t>(verts.size());
    // 4 角顺序 (a,b) = (-,-) (+,-) (+,+) (-,+)，且 u×v = n ⇒ 从外侧看为 CCW
    glm::vec2 uvs[4] = {{0, 0}, {1, 0}, {1, 1}, {0, 1}};
    float signs[4][2] = {{-1, -1}, {1, -1}, {1, 1}, {-1, 1}};
    // 立方体的每个面需要沿法线偏移半尺寸；平面等单个面不需要偏移
    glm::vec3 center = offsetAlongNormal ? n * half : glm::vec3(0.0f);
    for (int i = 0; i < 4; ++i) {
        Vertex vtx;
        vtx.pos = center + u * (signs[i][0] * half) + v * (signs[i][1] * half);
        vtx.normal = n;
        vtx.uv = uvs[i];
        // 切线 = UV.x 的增长方向 = 这个面的 u 轴（addFace 的入参已保证
        // u、v、n 两两正交且 u×v=n，所以 u 直接就是单位切线）。
        // w = +1（副切线手性）：v 方向 = cross(n, u) 与 v 同向。
        // §13 落盘至今没有消费者，A4（各向异性头发）是它的第一个消费者。
        vtx.tangent = glm::vec4(u, 1.0f);
        verts.push_back(vtx);
    }
    idx.push_back(base + 0);
    idx.push_back(base + 1);
    idx.push_back(base + 2);
    idx.push_back(base + 0);
    idx.push_back(base + 2);
    idx.push_back(base + 3);
}

// Y-up 临时坐标 → 引擎世界坐标（Z-up 右手系）的固定变换：
// 绕 X 轴 +90°，(x, y, z) → (x, -z, y)。旋转保持手性，所以法线方向、
// 三角形绕序（CCW）都不用改 —— 直接对 pos / normal 做同样的映射即可。
// 基元（cube/sphere/plane）先生成再过一遍这个函数，生成代码保持可读。
static inline glm::vec3 toZup(const glm::vec3& p) {
    return {p.x, -p.z, p.y};
}

std::vector<Vertex> makeCubeVertices(float size) {
    std::vector<Vertex> verts;
    std::vector<uint32_t> idx;
    float h = size * 0.5f;
    // 6 个面：n 为外法线，u×v = n
    Mesh::addFace(verts, idx, {0, 0, 1}, {1, 0, 0}, {0, 1, 0}, h);    // +Z
    Mesh::addFace(verts, idx, {0, 0, -1}, {-1, 0, 0}, {0, 1, 0}, h);  // -Z
    Mesh::addFace(verts, idx, {1, 0, 0}, {0, 0, -1}, {0, 1, 0}, h);   // +X
    Mesh::addFace(verts, idx, {-1, 0, 0}, {0, 0, 1}, {0, 1, 0}, h);   // -X
    Mesh::addFace(verts, idx, {0, 1, 0}, {1, 0, 0}, {0, 0, -1}, h);   // +Y
    Mesh::addFace(verts, idx, {0, -1, 0}, {1, 0, 0}, {0, 0, 1}, h);   // -Y
    for (auto& v : verts) {
        v.pos = toZup(v.pos);
        v.normal = toZup(v.normal);
        // ⚠ 切线必须跟法线一起转。漏了这一句不会编译错、也不会运行错，
        //   只会让立方体上每条棱的高光条带都指向"Y-up 时代"的方向 ——
        //   在球上验不出来，只有在立方体上对比才看得见。
        v.tangent = glm::vec4(toZup(glm::vec3(v.tangent)), v.tangent.w);
    }
    return verts;
}

std::vector<uint32_t> makeCubeIndices() {
    std::vector<uint32_t> idx;
    for (uint32_t f = 0; f < 6; ++f) {
        uint32_t base = f * 4;
        idx.insert(idx.end(), {base + 0, base + 1, base + 2,
                               base + 0, base + 2, base + 3});
    }
    return idx;
}

std::vector<Vertex> makePlaneVertices(float size) {
    std::vector<Vertex> verts;
    std::vector<uint32_t> idx;
    float h = size * 0.5f;
    // 水平面朝上：n=(0,0,1)，u=(1,0,0)，v=(0,1,0)，u×v=n
    // 注意 offsetAlongNormal=false：平面居中于原点（z=0），不沿法线偏移
    Mesh::addFace(verts, idx, {0, 0, 1}, {1, 0, 0}, {0, 1, 0}, h, false);
    return verts;
}

std::vector<uint32_t> makePlaneIndices() {
    return {0, 1, 2, 0, 2, 3};
}

// ------------------------------------------------------------
// UV 球：经纬网格参数化
//   y: 0..rings    → phi   = v * PI      （北极 → 南极）
//   x: 0..segments → theta = u * 2PI     （绕 Z 轴一周）
// 绕序沿用全项目约定：从球外侧看为逆时针（CCW）
// ------------------------------------------------------------
std::vector<Vertex> makeSphereVertices(float radius, int segments, int rings) {
    std::vector<Vertex> verts;
    verts.reserve(static_cast<size_t>(segments + 1) * (rings + 1));

    for (int y = 0; y <= rings; ++y) {
        const float v = static_cast<float>(y) / static_cast<float>(rings);
        const float phi = v * glm::pi<float>();
        const float sinPhi = std::sin(phi);
        const float cosPhi = std::cos(phi);

        for (int x = 0; x <= segments; ++x) {
            const float u = static_cast<float>(x) / static_cast<float>(segments);
            const float theta = u * glm::two_pi<float>();

            // 极轴 = 世界 +Z（Z-up）。⚠ 必须用与 toZup 相同的旋转
            // (x,y,z)→(x,-z,y) —— 直接交换 y/z 分量是反射（det=-1），
            // 会把绕序翻成 CW，球就内外翻了。
            glm::vec3 n{sinPhi * std::cos(theta), -sinPhi * std::sin(theta),
                        cosPhi};

            Vertex vert;
            vert.pos = n * radius;
            vert.normal = n;  // 单位球上：外法线就等于归一化位置
            vert.uv = {u, v};
            // 切线 = UV.x（经度 theta）的增长方向。对 n 求 theta 的导数：
            //   dn/dθ = (-sinφ·sinθ, -sinφ·cosθ, 0)
            // 归一化后就是 (-sinθ, -cosθ, 0) —— 与 φ 无关，**处处是纬线方向**。
            // 这正好是"天使环沿纬线绕一圈"的那条环，也是本引擎内置几何里
            // 唯一能拿来做 A4（各向异性）像素验收的曲面：环是一条纬线，
            // 在屏幕上是一条水平弧，方向可断言。
            // w = +1：副切线 = cross(n, T)，与 +v（朝南极）同向。
            vert.tangent = glm::vec4(-std::sin(theta), -std::cos(theta), 0.0f,
                                     1.0f);
            verts.push_back(vert);
        }
    }
    return verts;
}

std::vector<uint32_t> makeSphereIndices(int segments, int rings) {
    std::vector<uint32_t> idx;
    idx.reserve(static_cast<size_t>(segments) * rings * 6);
    const uint32_t stride = static_cast<uint32_t>(segments + 1);

    for (int y = 0; y < rings; ++y) {
        for (int x = 0; x < segments; ++x) {
            const uint32_t a =
                static_cast<uint32_t>(y) * stride + static_cast<uint32_t>(x);
            const uint32_t b = a + stride;  // 下一圈同经度
            // 两个三角形组成一个网格四边形
            idx.push_back(a);
            idx.push_back(a + 1);
            idx.push_back(b);
            idx.push_back(a + 1);
            idx.push_back(b + 1);
            idx.push_back(b);
        }
    }
    return idx;
}

// ------------------------------------------------------------
// 圆柱：轴向 = 世界 +Z（Z-up），高 = 2×radius，居中于原点。
//   行 y=0 是顶圈（z=+h），y 递增往下到 y=segments? 不 —— 这里用
//   rings = 2（顶圈 / 底圈），侧面网格四边形沿用与球相同的
//   (a, a+1, b) 索引模式（a+1 = 同圈下一条边，b = 下一圈同角度）。
//   端盖用三角扇：注意角度参数化与球一致（cosθ, -sinθ），θ 递增
//   从 +Z 上方看是顺时针，所以顶盖要倒序扇出才是 CCW。
// ------------------------------------------------------------
std::vector<Vertex> makeCylinderVertices(float radius, int segments) {
    std::vector<Vertex> verts;
    verts.reserve(static_cast<size_t>(segments + 1) * 2 + 2);

    const float h = radius;  // 高 = 2×radius → 半高 = radius

    // 侧面顶点：两圈（顶 / 底），法线水平朝外
    for (int ring = 0; ring < 2; ++ring) {
        const float z = (ring == 0) ? h : -h;
        for (int x = 0; x <= segments; ++x) {
            const float theta = (static_cast<float>(x) /
                                 static_cast<float>(segments)) *
                                glm::two_pi<float>();
            glm::vec3 n{std::cos(theta), -std::sin(theta), 0.0f};
            Vertex v;
            v.pos = n * radius + glm::vec3(0.0f, 0.0f, z);
            v.normal = n;
            v.uv = {static_cast<float>(x) / static_cast<float>(segments),
                    ring == 0 ? 0.0f : 1.0f};
            verts.push_back(v);
        }
    }

    // 顶盖中心 + 底盖中心（法线沿 ±Z）
    Vertex topCenter;
    topCenter.pos = {0.0f, 0.0f, h};
    topCenter.normal = {0.0f, 0.0f, 1.0f};
    topCenter.uv = {0.5f, 0.5f};
    verts.push_back(topCenter);

    Vertex botCenter;
    botCenter.pos = {0.0f, 0.0f, -h};
    botCenter.normal = {0.0f, 0.0f, -1.0f};
    botCenter.uv = {0.5f, 0.5f};
    verts.push_back(botCenter);

    return verts;
}

std::vector<uint32_t> makeCylinderIndices(int segments) {
    std::vector<uint32_t> idx;
    idx.reserve(static_cast<size_t>(segments) * 6 + segments * 3 * 2);
    const uint32_t stride = static_cast<uint32_t>(segments + 1);
    const uint32_t topCenter = stride * 2;        // 侧面顶点之后
    const uint32_t botCenter = topCenter + 1;

    // 侧面（与球同模式：ring0 = 顶圈，ring1 = 底圈）
    for (int x = 0; x < segments; ++x) {
        const uint32_t a = static_cast<uint32_t>(x);
        const uint32_t b = a + stride;
        idx.push_back(a);
        idx.push_back(a + 1);
        idx.push_back(b);
        idx.push_back(a + 1);
        idx.push_back(b + 1);
        idx.push_back(b);
    }

    // 顶盖：θ 递增从 +Z 上方看是顺时针 → 扇形倒序（center, v+1, v）才是 CCW
    for (int x = 0; x < segments; ++x) {
        idx.push_back(topCenter);
        idx.push_back(static_cast<uint32_t>(x) + 1);
        idx.push_back(static_cast<uint32_t>(x));
    }
    // 底盖：从 -Z 下方看顺序正好相反
    for (int x = 0; x < segments; ++x) {
        const uint32_t base = stride + static_cast<uint32_t>(x);
        idx.push_back(botCenter);
        idx.push_back(base);
        idx.push_back(base + 1);
    }
    return idx;
}

// ============================================================
// 浮空岛（星蚀浮岛，2026-12-16）
// ============================================================
// 旋转体（lathe）：母线从顶面草甸中心 → 顶面边缘 → 侧壁 → 底部尖端，
// 绕 +Z 旋转。Z-up：顶面在 z≈0，尖端在 z<0（岛"挂"在原点下方）。
//
// 母线用分段函数而非连续曲线，理由是"能站着 + 一眼认出是浮岛"：
//   · 顶面 zTop 段：平坦圆盘（可站立，法线朝 +Z）
//   · 顶缘 lip 段：短距离外扩到最大半径（草甸盖住岩体的檐）
//   · 侧壁 wall 段：向下收窄
//   · 锥底 tip 段：收到半径 0 的尖端（垂挂碎石的感觉）
// 岩体的周向/纵向扰动只在 wall/tip 段，顶面绝不扰动 —— 否则玩家
// 站上去会踩到斜面（浮岛的核心玩法是"顶上能走能建"）。
namespace {

struct IslandRing {
    float z;      // 该环的世界 z（半径由 profile 决定）
    float radius;
    bool  grass;  // 顶面草甸（否则岩石）
};

// 简单确定性 hash（不引入随机依赖；同一 seed 每次结果逐位相同）
float islandHash(int i, int seed) {
    std::uint32_t x = static_cast<std::uint32_t>(i * 374761393 + seed * 668265263);
    x = (x ^ (x >> 13)) * 1274126177u;
    x = x ^ (x >> 16);
    return (static_cast<float>(x & 0xFFFFu) / 65535.0f) * 2.0f - 1.0f;
}

std::vector<IslandRing> islandProfile(float radius, int rings, int seed) {
    // 五段比例：顶面(0..0.22) / 檐(0.22..0.30) / 壁(0.30..0.72) / 锥(0.72..1)
    // z 从 0 单调下降到 -1.35×radius。顶面平坦，其余逐渐收窄。
    const float totalDepth = radius * 1.35f;
    std::vector<IslandRing> prof;
    prof.reserve(static_cast<size_t>(rings) + 1);
    for (int i = 0; i <= rings; ++i) {
        const float t = static_cast<float>(i) / static_cast<float>(rings);
        IslandRing r;
        if (t <= 0.22f) {
            // 顶面草甸：几乎平坦（微微起伏 < 0.6% 半径，不影响站立）
            const float u = t / 0.22f;
            r.radius = radius * (0.90f + 0.10f * u);
            r.z = -radius * 0.012f * u;
            r.grass = true;
        } else if (t <= 0.30f) {
            const float u = (t - 0.22f) / 0.08f;
            r.radius = radius * (0.90f + 0.10f * u);  // 到最大半径
            r.z = -radius * (0.012f + 0.05f * u);
            r.grass = true;  // 草甸盖过檐口一点
        } else if (t <= 0.72f) {
            const float u = (t - 0.30f) / 0.42f;
            r.radius = radius * (1.0f - 0.42f * u);
            r.z = -radius * (0.062f + 0.52f * u);
            r.grass = false;
        } else {
            const float u = (t - 0.72f) / 0.28f;
            r.radius = radius * (0.58f * (1.0f - u));
            r.z = -radius * (0.582f + 0.768f * u);
            r.grass = false;
        }
        // 岩体扰动：仅侧壁与锥底，幅度随深度增大（越往下越嶙峋）
        if (!r.grass) {
            const float depth = (-r.z) / totalDepth;
            const float amp = radius * 0.06f * depth;
            const float n = islandHash(i, seed);
            r.radius = std::max(radius * 0.02f, r.radius + amp * n);
            r.z += amp * 0.5f * islandHash(i + 7919, seed);
        }
        prof.push_back(r);
    }
    // 顶面中心补一个环（半径 0），形成完整的圆盘顶面
    prof.insert(prof.begin(), IslandRing{0.0f, 0.0f, true});
    return prof;
}

} // namespace

void buildFloatingIslandMesh(float radius, int segments, int rings, int seed,
                             std::vector<Vertex>& verts,
                             std::vector<uint32_t>& idx) {
    if (segments < 3) segments = 3;
    if (rings < 4) rings = 4;
    if (radius <= 0.0f) radius = 1.0f;

    const auto prof = islandProfile(radius, rings, seed);
    const int rows = static_cast<int>(prof.size());
    const uint32_t stride = static_cast<uint32_t>(segments + 1);
    verts.clear();
    idx.clear();
    verts.reserve(static_cast<size_t>(rows) * stride);

    // 风格锚点（《星蚀浮岛》Style Bible）：顶面苔绿、岩体偏冷紫灰。
    // 旧值 rock=(0.46,0.44,0.42) 在黄昏暖光下会被推成米黄，岛体看起来
    // 像一块土锥而不是"被星蚀撕裂的浮岛"；冷紫灰让暗面自然接住阴影色。
    const glm::vec3 grassColor{0.46f, 0.70f, 0.40f};  // 苔绿（顶面）
    const glm::vec3 rockColor{0.34f, 0.32f, 0.46f};   // 冷紫灰（岩体）

    for (int j = 0; j < rows; ++j) {
        const IslandRing& ring = prof[j];
        const glm::vec3 tint = ring.grass ? grassColor : rockColor;
        for (int s = 0; s <= segments; ++s) {
            const float u = static_cast<float>(s) / static_cast<float>(segments);
            const float theta = u * glm::two_pi<float>();
            Vertex v;
            v.pos = {ring.radius * std::cos(theta),
                     -ring.radius * std::sin(theta), ring.z};
            // 法线：顶面朝 +Z，侧壁径向朝外并略向上（用相邻环估算斜率）
            if (j == 0) {
                v.normal = {0.0f, 0.0f, 1.0f};
            } else {
                const IslandRing& prev = prof[j - 1];
                const float dr = ring.radius - prev.radius;
                const float dz = ring.z - prev.z;  // < 0（向下）
                glm::vec3 radial{std::cos(theta), -std::sin(theta), 0.0f};
                // 侧壁法线 = 径向 - (dr/|dz|) 修正；坡越陡越接近纯径向
                const float slope = dz != 0.0f ? dr / (-dz) : 0.0f;
                v.normal = glm::normalize(radial + glm::vec3(0.0f, 0.0f, slope));
            }
            v.uv = {u, static_cast<float>(j) / static_cast<float>(rows - 1)};
            v.color = glm::vec4(tint, 1.0f);  // alpha=1 钉死，不受风场
            verts.push_back(v);
        }
    }

    // 绕序：与球/cylinder 一致（从外侧看 CCW）。
    // 行 j 增大 = 从上往下；列 s 增大 = θ 增大（顺时针俯视）。
    // 用 (a, b, a+1) 其中 b = 下一行同列，保持外法线朝外。
    idx.reserve(static_cast<size_t>(rows - 1) * segments * 6);
    for (int j = 0; j < rows - 1; ++j) {
        for (int s = 0; s < segments; ++s) {
            const uint32_t a = static_cast<uint32_t>(j) * stride + s;
            const uint32_t b = a + stride;
            idx.push_back(a);
            idx.push_back(b);
            idx.push_back(a + 1);
            idx.push_back(a + 1);
            idx.push_back(b);
            idx.push_back(b + 1);
        }
    }
}

int runFloatingIslandSelfTest() {
    int fail = 0;
    auto check = [&](const char* name, bool ok, const char* detail) {
        VK_LOG_INFO("ISLAND-T %s detail=%s result=%s", name, detail,
                    ok ? "PASS" : "FAIL");
        if (!ok) ++fail;
    };

    std::vector<Vertex> v1, v2;
    std::vector<uint32_t> i1, i2;
    buildFloatingIslandMesh(10.0f, 24, 12, 7, v1, i1);
    buildFloatingIslandMesh(10.0f, 24, 12, 7, v2, i2);

    check("verts-nonempty", !v1.empty(), "v");
    check("indices-multiple-of-3", (i1.size() % 3) == 0, "m3");
    // rows = rings+1（母线采样）+ 1（补的中心环）= 14 → (14-1)×24×6
    check("index-count", i1.size() == static_cast<size_t>(13) * 24 * 6,
          "idx=1872");

    // 确定性：同参同 seed 逐顶点一致（pos+color）
    bool deterministic = v1.size() == v2.size();
    for (size_t k = 0; deterministic && k < v1.size(); ++k) {
        deterministic = (v1[k].pos == v2[k].pos) &&
                        (v1[k].color == v2[k].color);
    }
    check("deterministic", deterministic, "same-seed");

    // 顶面平坦且法线朝 +Z：中心环 z=0，normal=(0,0,1)
    bool topFlat = !v1.empty() && v1[0].pos.z == 0.0f &&
                   v1[0].normal.z > 0.99f;
    check("top-flat", topFlat, "z0");

    // 底面收尖：最低点 z < -12（radius 1.35 倍 + 扰动），且最低环半径很小
    float minZ = 1e9f, lastRingMaxR = 0.0f;
    for (const auto& v : v1) {
        minZ = std::min(minZ, v.pos.z);
    }
    const int rows = static_cast<int>(v1.size()) / 25;
    for (int s = 0; s < 25; ++s) {
        const auto& p = v1[static_cast<size_t>(rows - 1) * 25 + s].pos;
        lastRingMaxR = std::max(lastRingMaxR, std::sqrt(p.x * p.x + p.y * p.y));
    }
    check("bottom-tip", minZ < -12.0f && lastRingMaxR < 1.0f, "tap");

    // 侧壁法线朝外：取中间某环的顶点，径向分量点积位置径向 > 0
    bool outward = true;
    if (rows > 3) {
        const auto& v = v1[static_cast<size_t>(2) * 25 + 6];
        const glm::vec2 posR{v.pos.x, v.pos.y};
        const glm::vec2 nrmR{v.normal.x, v.normal.y};
        outward = glm::dot(posR, nrmR) > 0.0f;
    }
    check("side-normal-outward", outward, "dot");

    // 分段递减不退化：低分段也能生成
    std::vector<Vertex> v3;
    std::vector<uint32_t> i3;
    buildFloatingIslandMesh(5.0f, 3, 4, 0, v3, i3);
    // rings=4 → 母线 5 行 + 中心 1 行 = 6 行 → (6-1)×3×6
    check("min-segments", !v3.empty() && i3.size() == 5u * 3u * 6u, "s3");

    // 不同 seed 产生不同岩体（顶面草甸不扰动 → 必须一致）
    std::vector<Vertex> v4;
    std::vector<uint32_t> i4;
    buildFloatingIslandMesh(10.0f, 24, 12, 99, v4, i4);
    bool seedMatters = false;
    bool topSame = true;
    // 顶面草甸占母线比例约 0.22+0.08=0.30；rows-1 段对应 t=0..1。
    // 前 ~30% 的行（含补的中心环）都不该被 seed 扰动。
    const int topRows = 1 + static_cast<int>((12 + 1) * 0.30f);  // ≈ 5 行
    for (size_t k = 0; k < static_cast<size_t>(topRows) * 25; ++k) {
        if (v1[k].pos != v4[k].pos) topSame = false;
    }
    // 从侧壁起始行往后扫
    for (size_t k = static_cast<size_t>(topRows) * 25;
         k < v1.size() && !seedMatters; ++k) {
        if (v1[k].pos != v4[k].pos) seedMatters = true;
    }
    check("top-invariant-to-seed", topSame, "same");
    check("seed-varies-rock", seedMatters, "diff");

    VK_LOG_INFO("ISLAND-TOTAL fail=%d", fail);
    return fail;
}

// ============================================================
// 植被 / 岩石的内置网格：**已搬到 FoliageMesh.cpp**（2026-10-28 精细化重写）
// ============================================================
// 拆出去的理由不只是"文件太长"：那一组网格现在有 400 多行、五个形状各带
// 自己的比例表（草 9 片/树 6 团冠/石头 14×9…），和这里的 cube/sphere/
// cylinder 那套基础图元已经不是同一类东西了。留在一起会让"想找 cube 在哪"
// 要翻过一整片植被代码。

} // namespace assets
