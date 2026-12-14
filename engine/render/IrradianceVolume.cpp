// ============================================================
// render/IrradianceVolume.cpp —— 间接光探针体的烘焙与上传
//
// 整体流程（bake）：
//   1. 收集遮挡体：遍历可渲染实体 → 世界 AABB + 反照率 + 自发光，
//      建一棵**自己的** scene::Bvh（不借用 Scene 的那棵 —— 那棵索引的是
//      "可见 + 有网格"的实体，烘焙要的集合可能与它不同，而且烘焙期间
//      场景不该被改动）。
//   2. 定网格：场景包围盒按 cellSize 切分，探针总数超限时**等比放大
//      格距**（绝不截断某一轴 —— 截断会让那一片的插值全靠边界钳制）。
//   3. 逐探针（core::jobs() 并行，按 chunk 提交）：
//        · 落在任一遮挡体 AABB 内部 → 判无效（稍后膨胀填充）；
//        · 否则沿 Fibonacci 球面发射 N 条射线：
//            未命中 → 天空辐亮度（skyRadianceCpu）
//            命中   → 命中点的出射辐亮度 = albedo/π · E_direct + emissive
//                     （E_direct = 太阳 + 局部光，各带一条阴影射线）
//                   + albedo/π · E_indirect（上一次迭代的探针体，迭代 0 为 0）
//        · 把 N 个样本投影到 SH L1。
//   4. 膨胀填充无效探针（从有效邻居取平均，迭代若干轮）。
//   5. 转 half float 上传到 3 张 RGBA16F 3D 图。
// ============================================================

#include "render/IrradianceVolume.h"

#include "core/JobSystem.h"
#include "core/Logger.h"
#include "rhi/Buffer.h"
#include "rhi/CommandPool.h"
#include "rhi/Device.h"
#include "scene/Bvh.h"
#include "scene/Light.h"
#include "scene/Scene.h"
#include "assets/Material.h"
#include "assets/Mesh.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <unordered_map>

namespace render {

namespace {

constexpr VkFormat kGiFormat = VK_FORMAT_R16G16B16A16_SFLOAT;

// ------------------------------------------------------------
// float → half（IEEE 754 binary16）
//
// 为什么不用 GPU 端转换：烘焙在 CPU 上完成，直接写 half 能省一次
// staging 的 32F 中转；RGBA16F 的**线性过滤**是 Vulkan 核心保证的，
// RGBA32F 不是（要 VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT），
// 所以这里必须落到 16F。
//
// 舍入策略：就近舍入（round-to-nearest-even 的近似：先加 0x1000 再截断）。
// 探针数据的量级在 0~20 之间，这个精度绰绰有余。
// ------------------------------------------------------------
uint16_t floatToHalf(float f) {
    uint32_t x;
    std::memcpy(&x, &f, sizeof(x));

    const uint32_t sign = (x >> 16) & 0x8000u;
    const int32_t exp = static_cast<int32_t>((x >> 23) & 0xFFu) - 127 + 15;
    uint32_t mant = x & 0x7FFFFFu;

    if (((x >> 23) & 0xFFu) == 0xFFu) {          // Inf / NaN
        return static_cast<uint16_t>(sign | 0x7C00u | (mant ? 0x200u : 0u));
    }
    if (exp >= 0x1F) {                            // 溢出 → Inf
        return static_cast<uint16_t>(sign | 0x7C00u);
    }
    if (exp <= 0) {                               // 次正规 / 0
        if (exp < -10) return static_cast<uint16_t>(sign);
        mant |= 0x800000u;
        const uint32_t shift = static_cast<uint32_t>(14 - exp);
        const uint32_t half = (mant + (1u << (shift - 1))) >> shift;
        return static_cast<uint16_t>(sign | half);
    }
    // 常规数：保留 10 位尾数，就近舍入
    const uint32_t rounded = mant + 0x00001000u;
    uint32_t out = sign | (static_cast<uint32_t>(exp) << 10) | (rounded >> 13);
    if (rounded & 0x00800000u) {                  // 尾数进位 → 指数 +1
        out = sign | ((static_cast<uint32_t>(exp) + 1u) << 10);
    }
    return static_cast<uint16_t>(out);
}

float smoothstep01(float e0, float e1, float x) {
    // 与 GLSL 的 smoothstep 同式。**刻意支持 e0 > e1**（sky_model.glsl 里
    // 有一处 `smoothstep(0.0, -0.45, d.z)` 就是反向的）—— GLSL 在反向
    // 边界下行为未定义，但各家实现都是同一个线性公式，CPU 侧照抄它
    // 才能与着色器对得上。
    const float t = std::clamp((x - e0) / (e1 - e0), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

// ------------------------------------------------------------
// 遮挡体
// ------------------------------------------------------------
struct Occluder {
    scene::BvhAabb box;
    glm::vec3 albedo{0.5f};
    glm::vec3 emissive{0.0f};
};

// 射线 / AABB 求交，额外返回**进入面法线**。
// Bvh::raycast 只给距离；法线要靠这里补 —— 命中点的受光面朝向直接决定
// 反弹光的强弱，没有法线就只能拿 -dir 顶替（那会让所有墙面都被当成
// "正对着探针"，间接光整体偏亮）。
//
// 起点落在盒内时返回 false（探针在几何体内部的情形由调用方单独判）。
bool traceBox(const glm::vec3& o, const glm::vec3& d,
              const scene::BvhAabb& b, float& tHit, glm::vec3& nOut) {
    float tmin = -3.0e38f;
    float tmax = 3.0e38f;
    int axis = -1;
    float sign = 0.0f;

    for (int a = 0; a < 3; ++a) {
        const float oa = o[a];
        const float da = d[a];
        if (std::fabs(da) < 1e-8f) {
            if (oa < b.min[a] || oa > b.max[a]) return false;
            continue;
        }
        const float inv = 1.0f / da;
        float t0 = (b.min[a] - oa) * inv;
        float t1 = (b.max[a] - oa) * inv;
        float s = -1.0f;                 // 从 min 面进入 → 法线指向 -axis
        if (t0 > t1) {
            std::swap(t0, t1);
            s = 1.0f;                    // 从 max 面进入 → 法线指向 +axis
        }
        if (t0 > tmin) {
            tmin = t0;
            axis = a;
            sign = s;
        }
        tmax = std::min(tmax, t1);
        if (tmin > tmax) return false;
    }
    if (tmax < 0.0f) return false;        // 盒子整体在射线背后
    if (tmin < 0.0f) return false;        // 起点在盒内
    tHit = tmin;
    nOut = glm::vec3(0.0f);
    if (axis >= 0) nOut[axis] = sign;
    else nOut = -d;                       // 退化（不该发生）→ 用 -dir 兜底
    return true;
}

// Bvh::query 的体积谓词：一个退化成点的小盒。
struct PointVolume {
    glm::vec3 p;
    float r;
    bool intersects(const glm::vec3& lo, const glm::vec3& hi) const {
        return !(p.x < lo.x - r || p.x > hi.x + r || p.y < lo.y - r ||
                 p.y > hi.y + r || p.z < lo.z - r || p.z > hi.z + r);
    }
};

bool pointInsideBox(const glm::vec3& p, const scene::BvhAabb& b, float shrink) {
    return p.x > b.min.x + shrink && p.x < b.max.x - shrink &&
           p.y > b.min.y + shrink && p.y < b.max.y - shrink &&
           p.z > b.min.z + shrink && p.z < b.max.z - shrink;
}

// Fibonacci 球面均匀方向。第 i 个（i = 0..n-1）。
glm::vec3 fibonacciDir(uint32_t i, uint32_t n) {
    const float golden = 2.39996323f;               // π · (3 - √5)
    const float z = 1.0f - (2.0f * (static_cast<float>(i) + 0.5f)) /
                              static_cast<float>(n);
    const float r = std::sqrt(std::max(0.0f, 1.0f - z * z));
    const float phi = golden * static_cast<float>(i);
    return glm::vec3(r * std::cos(phi), r * std::sin(phi), z);
}

} // namespace

// ============================================================
// CPU 大气散射 —— 与 sky_model.glsl 的 vennAirmass / vennSkyAtmosphere
// **逐式对应**（含 Kasten–Young 大气质量）。
//
// ---- 为什么 CPU 侧必须有这一段 ----
//   2026-12-11 踩过：大气散射刚加进来时只改了着色器，烘焙链（IBL 立方体
//   与本文件的 GI 探针）读的还是三段渐变。于是开了散射之后**背景变蓝了，
//   球面反射和探针里的天光还是老的** —— 正是 sky_model.glsl 顶上那段
//   注释警告的"背景变了反射没变"，而且它不会报错，只会让画面悄悄对不上。
//   探针的 `skyUp` 参照值也一起错了（它就是拿这个函数投影出来的），
//   于是 `ratio` 遥测会跟着说谎。
//
// ⚠ 系数与相函数必须与着色器逐位一致：β_R / β_M / 标高 / g = 0.76。
//   改着色器里的任何一个数，这里都要跟着改。
// ============================================================
float airmassCpu(float cosZ) {
    const float c = std::clamp(cosZ, 0.0f, 1.0f);
    const float zDeg = std::acos(c) * 180.0f / 3.14159265358979f;
    const float k = 0.50572f *
                    std::pow(std::max(96.07995f - zDeg, 1.0f), -1.6364f);
    return 1.0f / (c + k);
}

// 返回视线方向的内散射辐亮度；sunTrans 输出太阳方向的透过率。
glm::vec3 skyAtmosphereCpu(const glm::vec3& dir, const glm::vec3& sunDir,
                           const glm::vec4& atmo, glm::vec3& sunTrans) {
    const float kPi = 3.14159265359f;
    const glm::vec3 betaR =
        glm::vec3(5.802e-3f, 13.558e-3f, 33.1e-3f) * std::max(atmo.z, 0.0f);
    const glm::vec3 betaM = glm::vec3(3.996e-3f) * std::max(atmo.y, 0.0f);
    const float hR = 8.0f;
    const float hM = 1.2f;

    const glm::vec3 tauView =
        (betaR * hR + betaM * hM) * airmassCpu(dir.z);
    const glm::vec3 tauSun =
        (betaR * hR + betaM * hM) * airmassCpu(sunDir.z);

    const glm::vec3 transView = glm::exp(-tauView);
    sunTrans = glm::exp(-tauSun);

    const float mu = glm::dot(dir, sunDir);
    const float phaseR = 3.0f / (16.0f * kPi) * (1.0f + mu * mu);
    const float g = 0.76f;
    const float phaseM =
        3.0f / (8.0f * kPi) * ((1.0f - g * g) * (1.0f + mu * mu)) /
        ((2.0f + g * g) *
         std::pow(std::max(1.0f + g * g - 2.0f * g * mu, 1e-4f), 1.5f));

    const glm::vec3 scatter =
        (betaR * phaseR + betaM * phaseM) /
        glm::max(betaR + betaM, glm::vec3(1e-6f));
    return scatter * (1.0f - transView) * sunTrans * std::max(atmo.w, 0.0f);
}

// ============================================================
// CPU 天空辐亮度
//
// 与 assets/shaders/sky_model.glsl 的 vennSkyRadiance **逐式对应**，但
// 只覆盖"无云无星"的分支：烘焙需要的是**大尺度**的环境光，云的细节对
// 间接光的贡献本来就在噪声以下（云是亮的，但它遮住的天也是亮的，两者
// 大部分互相抵消）。把云的 fbm 搬到 CPU 上重算一遍只会让烘焙慢 5 倍。
//
// ⚠ 三个 smoothstep 的边界值必须与着色器一致：0.08/0.50（地面→地平线）、
// 0.50/0.64（地平线→天顶）、0.0/-0.45（地平线以下压暗）。改着色器时
// 这里要跟着改，否则"探针里的天光"和"背景上的天"会对不上。
//
// ⚠ 段落**顺序**也与着色器一致：底色 → 散射替换 → 地平线以下压暗 →
//   曝光 → 太阳。散射必须在压暗/曝光**之前**混进去，否则地平线以下
//   那一档压暗会作用在散射结果上，与 GPU 侧对不上。
// ============================================================
glm::vec3 skyRadianceCpu(const SkyParams& sky, const glm::vec3& dirIn) {
    const glm::vec3 d = glm::normalize(dirIn);
    const float t = std::clamp(d.z * 0.5f + 0.5f, 0.0f, 1.0f);

    const glm::vec3 lower = glm::mix(sky.ground, sky.horizon,
                                     smoothstep01(0.08f, 0.50f, t));
    const glm::vec3 upper = glm::mix(sky.horizon, sky.zenith,
                                     smoothstep01(0.50f, 0.64f, t));
    glm::vec3 col = t < 0.5f ? lower : upper;

    // 太阳方向要先算出来：散射要用它求 τ_sun 与相函数。
    glm::vec3 sd = sky.sunDirection;
    const float len2 = glm::dot(sd, sd);
    sd = len2 < 1e-8f ? glm::vec3(0.0f, 0.0f, 1.0f) : sd / std::sqrt(len2);

    // ---------- 大气散射（与着色器同一条混合）----------
    glm::vec3 sunTrans(1.0f);
    if (sky.atmosphere > 0.001f) {
        const glm::vec4 atmo(sky.atmosphere, sky.mieScale, sky.rayleighScale,
                             sky.atmosphereIntensity);
        glm::vec3 scat = skyAtmosphereCpu(d, sd, atmo, sunTrans);
        // 地平线以下：散射模型在那里没有意义，压暗并混回地面色。
        scat = glm::mix(scat, sky.ground * 0.5f,
                        smoothstep01(0.0f, -0.25f, d.z));
        col = glm::mix(col, scat, std::clamp(sky.atmosphere, 0.0f, 1.0f));
    }

    col *= glm::mix(1.0f, 0.42f, smoothstep01(0.0f, -0.45f, d.z));
    col *= std::max(sky.exposure, 0.0f);

    // 太阳盘 + 光晕
    const float mu = glm::dot(d, sd);
    const float radius = std::max(sky.sunAngularRadius, 0.002f);
    const float disk = smoothstep01(std::cos(radius), std::cos(radius * 0.82f),
                                    mu);
    float halo = std::pow(std::max(mu, 0.0f), 12.0f) * 0.55f +
                 std::pow(std::max(mu, 0.0f), 3.0f) * 0.14f;
    halo *= std::max(sky.horizonGlow, 0.0f);

    glm::vec3 sunTint =
        glm::mix(glm::vec3(1.0f, 0.96f, 0.88f), sky.horizon, 0.35f);
    // 散射打开时太阳盘乘它自己那条路径的透过率 —— 低太阳角自然变橙红。
    sunTint *= sunTrans;
    col += sunTint * std::max(sky.sunIntensity, 0.0f) * (disk * 18.0f + halo);

    return glm::max(col, glm::vec3(0.0f));
}

// ============================================================
// Impl：烘焙期临时数据（遮挡体表、BVH、灯表）
// ============================================================
struct IrradianceVolume::Impl {
    std::vector<Occluder> occluders;
    std::unordered_map<uint32_t, uint32_t> entityToOccluder;
    scene::Bvh bvh;
    std::vector<scene::LightInstance> lights;
    glm::vec3 sunDir{0.0f, 0.0f, -1.0f};   // 光的**传播**方向
    glm::vec3 sunRadiance{0.0f};          // color × intensity
    bool sunEnabled = false;
};

namespace {

// 命中一条射线：返回最近遮挡体、距离与进入面法线。
bool traceScene(const std::vector<Occluder>& occ,
                const std::unordered_map<uint32_t, uint32_t>& map,
                const scene::Bvh& bvh, const glm::vec3& o, const glm::vec3& d,
                float tMax, uint32_t& idxOut, float& tOut, glm::vec3& nOut) {
    scene::BvhRay r;
    r.origin = o;
    r.dir = d;
    const scene::BvhHit h = bvh.raycast(r, tMax);
    if (!h.hit) return false;
    const auto it = map.find(h.entity.id);
    if (it == map.end()) return false;

    float t = 0.0f;
    glm::vec3 n(0.0f, 0.0f, 1.0f);
    if (!traceBox(o, d, occ[it->second].box, t, n)) {
        // BVH 说命中、精确 slab 却说没命中：只会发生在"射线起点贴脸"
        // 的数值边界上，退回 BVH 的距离即可。
        t = h.distance;
        n = -d;
    }
    idxOut = it->second;
    tOut = t;
    nOut = n;
    return true;
}

} // namespace

// ============================================================
// 构造 / 析构
// ============================================================
IrradianceVolume::IrradianceVolume(rhi::Device& device, rhi::CommandPool& cmdPool)
    : m_impl(std::make_unique<Impl>()), m_device(device), m_cmdPool(cmdPool) {
    createSampler();
    // 先建一份 1×1×1 的缺省图并清零：binding 29/30/31 **永远**要绑到
    // 有效视图（否则建任何读它的管线时验证层报 layout-07988）。
    // 着色器那边由 giParams.x == 0 整段跳过，缺省图的内容不会被读。
    m_dims = glm::uvec3(1);
    for (auto& v : m_sh) v.assign(1, glm::vec4(0.0f));
    m_probeValid.assign(1, 0);
    createImages(glm::uvec3(1));
    upload();
}

IrradianceVolume::~IrradianceVolume() {
    m_device.waitIdle();
    destroyImages();
    if (m_sampler != VK_NULL_HANDLE) {
        vkDestroySampler(m_device.get(), m_sampler, nullptr);
        m_sampler = VK_NULL_HANDLE;
    }
}

void IrradianceVolume::createSampler() {
    VkSamplerCreateInfo ci{};
    ci.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    ci.magFilter = VK_FILTER_LINEAR;
    ci.minFilter = VK_FILTER_LINEAR;
    ci.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    ci.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    ci.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    ci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    ci.borderColor = VK_BORDER_COLOR_FLOAT_OPAQUE_BLACK;
    VK_CHECK(vkCreateSampler(m_device.get(), &ci, nullptr, &m_sampler));
}

void IrradianceVolume::destroyImages() {
    VkDevice dev = m_device.get();
    for (int c = 0; c < 3; ++c) {
        if (m_view[c] != VK_NULL_HANDLE) {
            vkDestroyImageView(dev, m_view[c], nullptr);
            m_view[c] = VK_NULL_HANDLE;
        }
        if (m_image[c] != VK_NULL_HANDLE) {
            vkDestroyImage(dev, m_image[c], nullptr);
            m_image[c] = VK_NULL_HANDLE;
        }
        if (m_memory[c] != VK_NULL_HANDLE) {
            vkFreeMemory(dev, m_memory[c], nullptr);
            m_memory[c] = VK_NULL_HANDLE;
        }
    }
}

void IrradianceVolume::createImages(glm::uvec3 dims) {
    VkDevice dev = m_device.get();
    for (int c = 0; c < 3; ++c) {
        VkImageCreateInfo ci{};
        ci.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
        ci.imageType = VK_IMAGE_TYPE_3D;
        ci.format = kGiFormat;
        ci.extent = {dims.x, dims.y, dims.z};
        ci.mipLevels = 1;
        ci.arrayLayers = 1;
        ci.samples = VK_SAMPLE_COUNT_1_BIT;
        ci.tiling = VK_IMAGE_TILING_OPTIMAL;
        ci.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        ci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        VK_CHECK(vkCreateImage(dev, &ci, nullptr, &m_image[c]));

        VkMemoryRequirements req{};
        vkGetImageMemoryRequirements(dev, m_image[c], &req);
        VkMemoryAllocateInfo ai{};
        ai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        ai.allocationSize = req.size;
        ai.memoryTypeIndex = m_device.findMemoryType(
            req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        VK_CHECK(vkAllocateMemory(dev, &ai, nullptr, &m_memory[c]));
        VK_CHECK(vkBindImageMemory(dev, m_image[c], m_memory[c], 0));

        VkImageViewCreateInfo vi{};
        vi.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        vi.image = m_image[c];
        vi.viewType = VK_IMAGE_VIEW_TYPE_3D;
        vi.format = kGiFormat;
        vi.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        vi.subresourceRange.levelCount = 1;
        vi.subresourceRange.layerCount = 1;
        VK_CHECK(vkCreateImageView(dev, &vi, nullptr, &m_view[c]));
    }
}

VkImageView IrradianceVolume::view(int channel) const {
    // 故意**不**看 m_valid：未烘焙时返回构造期建的 1×1×1 缺省图，
    // 描述符永远有效（与 SSAO 缺省白图 / vfog 缺省透明图同一套路）。
    if (channel < 0 || channel > 2) return VK_NULL_HANDLE;
    return m_view[channel];
}

void IrradianceVolume::clear() {
    m_device.waitIdle();
    destroyImages();
    m_dims = glm::uvec3(1);
    for (auto& v : m_sh) v.assign(1, glm::vec4(0.0f));
    m_probeValid.assign(1, 0);
    // 重建 1×1×1 缺省图 —— binding 永远要有有效视图（见构造函数的说明）。
    createImages(glm::uvec3(1));
    upload();
    m_stats = GiStats{};
}

// ============================================================
// 上传：三张 3D 图
// ============================================================
void IrradianceVolume::upload() {
    const size_t texels = static_cast<size_t>(m_dims.x) * m_dims.y * m_dims.z;
    if (texels == 0) return;

    const auto t0 = std::chrono::steady_clock::now();

    const VkDeviceSize bytes = texels * 4 * sizeof(uint16_t);
    rhi::Buffer staging(m_device, bytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                            VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);

    VkCommandBuffer cmd = m_cmdPool.beginOneTime();
    for (int c = 0; c < 3; ++c) {
        std::vector<uint16_t> half(texels * 4);
        for (size_t i = 0; i < texels; ++i) {
            const glm::vec4& v = m_sh[c][i];
            half[i * 4 + 0] = floatToHalf(v.x);
            half[i * 4 + 1] = floatToHalf(v.y);
            half[i * 4 + 2] = floatToHalf(v.z);
            half[i * 4 + 3] = floatToHalf(v.w);
        }
        staging.writeData(half.data(), bytes);

        VkImageMemoryBarrier b{};
        b.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        b.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        b.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.image = m_image[c];
        b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        b.srcAccessMask = 0;
        b.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                             VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0,
                             nullptr, 1, &b);

        VkBufferImageCopy region{};
        region.bufferOffset = 0;
        region.bufferRowLength = 0;
        region.bufferImageHeight = 0;
        region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        region.imageSubresource.mipLevel = 0;
        region.imageSubresource.baseArrayLayer = 0;
        region.imageSubresource.layerCount = 1;
        region.imageOffset = {0, 0, 0};
        region.imageExtent = {m_dims.x, m_dims.y, m_dims.z};
        vkCmdCopyBufferToImage(cmd, staging.get(), m_image[c],
                               VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1,
                               &region);

        VkImageMemoryBarrier b2 = b;
        b2.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        b2.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        b2.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        b2.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT,
                             VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0,
                             nullptr, 0, nullptr, 1, &b2);
    }
    m_cmdPool.endAndSubmit(cmd);

    m_stats.uploadMs =
        std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - t0)
            .count();
}

// ============================================================
// bake
// ============================================================
bool IrradianceVolume::bake(scene::Scene& scene, const GiSettings& settings,
                            const SkyParams& sky) {
    const auto tStart = std::chrono::steady_clock::now();
    m_settings = settings;
    Impl& im = *m_impl;

    // ---------- 1) 收集遮挡体 ----------
    im.occluders.clear();
    im.entityToOccluder.clear();
    std::vector<scene::Bvh::Item> items;

    scene.forEachRenderable([&](ecs::Entity e, ecs::MeshComponent& mc,
                                ecs::MaterialComponent& matc) {
        if (!mc.mesh || !mc.mesh->valid() || !mc.mesh->hasBounds()) return;
        const glm::mat4 world = scene.worldMatrix(e);
        scene::BvhAabb local;
        local.min = mc.mesh->boundsMin();
        local.max = mc.mesh->boundsMax();

        Occluder oc;
        oc.box = scene::transformAabb(world, local);
        const assets::Material* mat = matc.material;
        if (!mat && !matc.slots.empty()) mat = matc.slots[0].material;
        if (mat) {
            // 反照率：贴图按 baseColorFactor 近似（见头文件"已知边界"2）。
            oc.albedo = glm::clamp(glm::vec3(mat->baseColorFactor), 0.0f,
                                   1.0f);
            oc.emissive = mat->emissive;
        }
        im.entityToOccluder[e.id] =
            static_cast<uint32_t>(im.occluders.size());
        items.push_back({e, oc.box});
        im.occluders.push_back(oc);
    });

    if (im.occluders.empty()) {
        VK_LOG_WARN("IrradianceVolume: 场景里没有可遮挡的几何，跳过烘焙");
        return false;
    }
    im.bvh.build(items);

    // ---------- 2) 灯光 ----------
    im.lights.clear();
    scene.collectLights(im.lights);
    {
        const scene::Light& sun = scene.light();
        const float len = glm::length(sun.direction);
        im.sunDir = len > 1e-6f ? sun.direction / len
                                : glm::vec3(0.0f, 0.0f, -1.0f);
        im.sunRadiance = sun.color * sun.intensity;
        im.sunEnabled = scene.sunVisible() && sun.intensity > 0.0f;
    }

    // ---------- 3) 网格 ----------
    scene::BvhAabb root = im.bvh.rootBounds();
    // 上下各留半格：边界上的探针要能覆盖到最外侧的几何表面。
    const glm::vec3 extent = glm::max(root.max - root.min, glm::vec3(0.01f));
    float cell = std::max(settings.cellSize, 0.05f);

    glm::uvec3 dims;
    for (int iter = 0; iter < 64; ++iter) {
        dims = glm::uvec3(
            std::max(2u, static_cast<uint32_t>(std::ceil(extent.x / cell)) + 1u),
            std::max(2u, static_cast<uint32_t>(std::ceil(extent.y / cell)) + 1u),
            std::max(2u, static_cast<uint32_t>(std::ceil(extent.z / cell)) + 1u));
        const uint64_t total = uint64_t(dims.x) * dims.y * dims.z;
        if (total <= settings.maxProbes) break;
        cell *= 1.15f;   // 等比放大格距，而不是截断某一轴
    }

    const uint32_t nx = dims.x, ny = dims.y, nz = dims.z;
    const size_t total = static_cast<size_t>(nx) * ny * nz;
    m_dims = dims;

    const glm::vec3 gridMin = root.min - glm::vec3(cell * 0.5f);
    const glm::vec3 gridSize = glm::vec3(cell) * glm::vec3(dims - 1u);
    const glm::vec3 invCell = 1.0f / glm::vec3(cell);

    // ---------- 4) 逐探针射线 ----------
    // 上一轮的 SH（迭代 0 时全零）。用两份 buffer 交替，避免同一次迭代里
    // 读到正在写的值 —— 那会让结果依赖探针的处理顺序。
    std::vector<glm::vec4> prev[3], next[3];
    for (int c = 0; c < 3; ++c) {
        prev[c].assign(total, glm::vec4(0.0f));
        next[c].assign(total, glm::vec4(0.0f));
    }
    std::vector<uint8_t> valid(total, 1);

    const uint32_t rays = std::max(8u, settings.raysPerProbe);
    const uint32_t bounces = std::max(1u, settings.bounces + 1);
    uint64_t totalRays = 0;

    // 探针落在几何体内部的判定：把盒子各向内收一点，避免"贴墙的探针"
    // 因为数值误差被误判成在墙里。
    const float shrink = std::min(cell * 0.05f, 0.02f);

    for (uint32_t iter = 0; iter < bounces; ++iter) {
        const bool usePrev = iter > 0;
        const int chunk = 128;
        const int chunks = static_cast<int>((total + chunk - 1) / chunk);

        core::jobs().parallelFor(chunks, [&](int ci) {
            // 每个 job 自带一份临时缓冲（worker 只写自己的槽 —— 与
            // JobSystem 的确定性契约一致）。
            std::vector<ecs::Entity> hits;
            std::vector<uint32_t> localLights;
            hits.reserve(16);
            localLights.reserve(16);
            const size_t begin = static_cast<size_t>(ci) * chunk;
            const size_t end = std::min(total, begin + chunk);
            for (size_t i = begin; i < end; ++i) {
                const uint32_t ix = static_cast<uint32_t>(i % nx);
                const uint32_t iy = static_cast<uint32_t>((i / nx) % ny);
                const uint32_t iz = static_cast<uint32_t>(i / (size_t(nx) * ny));
                const glm::vec3 p = gridMin + glm::vec3(ix, iy, iz) * cell;

                // 探针在几何体内部 → 无效。
                // 用 BVH 查"包含这个点的小盒"而不是遍历全部遮挡体：
                // 5 万实体 × 3 万探针 = 15 亿次盒子测试，直接跑不完。
                hits.clear();
                im.bvh.query(PointVolume{p, 1e-3f}, hits);
                bool inside = false;
                for (const ecs::Entity& he : hits) {
                    const auto it = im.entityToOccluder.find(he.id);
                    if (it == im.entityToOccluder.end()) continue;
                    if (pointInsideBox(p, im.occluders[it->second].box,
                                       shrink)) {
                        inside = true;
                        break;
                    }
                }
                if (inside) {
                    valid[i] = 0;
                    for (int c = 0; c < 3; ++c) next[c][i] = glm::vec4(0.0f);
                    continue;
                }
                valid[i] = 1;

                // 每探针预筛一次灯：射程够得着这个探针所在格的才留下。
                // 不筛的话每条射线都要遍历全场景的灯 —— 512 盏灯 ×
                // 3 万探针 × 64 条射线 = 10 亿次距离判断。
                localLights.clear();
                for (uint32_t li = 0; li < im.lights.size(); ++li) {
                    const scene::LightInstance& L0 = im.lights[li];
                    const float range = L0.positionRange.w;
                    if (range <= 0.0f) continue;
                    const glm::vec3 d = glm::vec3(L0.positionRange) - p;
                    // 多留一格：命中点可能在探针的相邻格里
                    const float reach = range + cell;
                    if (glm::dot(d, d) <= reach * reach) {
                        localLights.push_back(li);
                    }
                }

                // SH L1 累加器。
                // sumL0[c] = Σ L_c           → L0 系数
                // sumL1[c] = Σ L_c · ω       → L1 系数（**每个颜色通道各一个
                //   三维向量**，所以用 mat3：第 c 列就是通道 c 的 L1）
                glm::vec3 sumL0(0.0f);
                glm::mat3 sumL1(0.0f);

                for (uint32_t r = 0; r < rays; ++r) {
                    const glm::vec3 dir = fibonacciDir(r, rays);
                    uint32_t occIdx = 0;
                    float t = 0.0f;
                    glm::vec3 n(0.0f, 0.0f, 1.0f);

                    glm::vec3 L;
                    if (!traceScene(im.occluders, im.entityToOccluder, im.bvh,
                                    p, dir, settings.maxRayDistance, occIdx, t,
                                    n)) {
                        L = skyRadianceCpu(sky, dir);
                    } else {
                        const Occluder& oc = im.occluders[occIdx];
                        const glm::vec3 hp = p + dir * t;
                        const glm::vec3 hpBiased = hp + n * 0.02f;

                        // ---- 直射光（太阳 + 局部光），各带一条阴影射线 ----
                        glm::vec3 eDirect(0.0f);
                        if (im.sunEnabled) {
                            const glm::vec3 toSun = -im.sunDir;
                            const float ndl = glm::dot(n, toSun);
                            if (ndl > 0.0f) {
                                uint32_t ti;
                                float tt;
                                glm::vec3 tn;
                                if (!traceScene(im.occluders,
                                                im.entityToOccluder, im.bvh,
                                                hpBiased, toSun, 1.0e6f, ti,
                                                tt, tn)) {
                                    eDirect += im.sunRadiance * ndl;
                                }
                            }
                        }
                        for (uint32_t lii : localLights) {
                            const scene::LightInstance& li = im.lights[lii];
                            const glm::vec3 toL =
                                glm::vec3(li.positionRange) - hp;
                            const float dist2 = glm::dot(toL, toL);
                            const float range = li.positionRange.w;
                            if (range <= 0.0f || dist2 > range * range) continue;
                            const float dist = std::sqrt(std::max(dist2, 1e-8f));
                            const glm::vec3 ldir = toL / dist;
                            const float ndl = glm::dot(n, ldir);
                            if (ndl <= 0.0f) continue;

                            const int type =
                                static_cast<int>(li.cosOuterType.y + 0.5f);
                            float atten = 1.0f / (dist2 + 1.0f);
                            // 射程窗口：与着色器的距离衰减尾部对齐
                            const float w = dist / range;
                            atten *= std::clamp(1.0f - w * w * w * w, 0.0f,
                                                1.0f);
                            if (type == 1) {   // 射灯：锥角
                                const float cosOuter = li.cosOuterType.x;
                                const float cosInner =
                                    li.directionCosInner.w;
                                const float cosA =
                                    glm::dot(-ldir, glm::vec3(
                                                        li.directionCosInner));
                                if (cosA <= cosOuter) continue;
                                atten *= std::clamp(
                                    (cosA - cosOuter) /
                                        std::max(cosInner - cosOuter, 1e-4f),
                                    0.0f, 1.0f);
                            }
                            if (atten <= 0.0f) continue;

                            uint32_t ti;
                            float tt;
                            glm::vec3 tn;
                            if (traceScene(im.occluders, im.entityToOccluder,
                                           im.bvh, hpBiased, ldir, dist, ti, tt,
                                           tn)) {
                                continue;   // 被挡
                            }
                            eDirect += glm::vec3(li.colorIntensity) *
                                       li.colorIntensity.w * ndl * atten;
                        }

                        // ---- 上一次迭代的间接光 ----
                        glm::vec3 eIndirect(0.0f);
                        if (usePrev) {
                            // 三线性取上一轮探针（按法线求 E/π 再乘 π 还原）
                            const glm::vec3 g =
                                (hp + n * (cell * 0.5f) - gridMin) * invCell;
                            const glm::vec3 gc =
                                glm::clamp(g, glm::vec3(0.0f),
                                           glm::vec3(dims) - 1.001f);
                            const glm::ivec3 i0(static_cast<glm::ivec3>(gc));
                            const glm::vec3 f = gc - glm::vec3(i0);
                            glm::vec3 acc(0.0f);
                            for (int dz = 0; dz < 2; ++dz) {
                                for (int dy = 0; dy < 2; ++dy) {
                                    for (int dx = 0; dx < 2; ++dx) {
                                        const glm::ivec3 q = glm::min(
                                            i0 + glm::ivec3(dx, dy, dz),
                                            glm::ivec3(dims) - 1);
                                        const size_t qi =
                                            size_t(q.x) + size_t(q.y) * nx +
                                            size_t(q.z) * nx * ny;
                                        const float w =
                                            (dx ? f.x : 1.0f - f.x) *
                                            (dy ? f.y : 1.0f - f.y) *
                                            (dz ? f.z : 1.0f - f.z);
                                        glm::vec3 e(0.0f);
                                        for (int c = 0; c < 3; ++c) {
                                            const glm::vec4 sh = prev[c][qi];
                                            e[c] = sh.w +
                                                   (2.0f / 3.0f) *
                                                       glm::dot(glm::vec3(sh),
                                                                n);
                                        }
                                        acc += glm::max(e, glm::vec3(0.0f)) * w;
                                    }
                                }
                            }
                            eIndirect = acc * 3.14159265f;   // E/π → E
                        }

                        // 出射辐亮度 = albedo/π · E + emissive
                        L = oc.albedo * (eDirect + eIndirect) *
                                (1.0f / 3.14159265f) +
                            oc.emissive;
                    }

                    L *= settings.intensity;
                    sumL0 += L;
                    for (int c = 0; c < 3; ++c) sumL1[c] += L[c] * dir;
                }

                // ---------- SH L1 投影 ----------
                //   L0 = (1/4π) ∫ L dω        ≈ (1/N) Σ L
                //   L1 = (3/4π) ∫ L ω dω      ≈ (3/N) Σ L ω
                // 片元求辐照度：E(N) = ∫ L max(0, N·ω) dω
                //                    ≈ π·L0 + (2π/3)·(L1·N)
                // （对 L(ω) = L0 + L1·ω 展开积分即可得到；常数场 L=c 时
                //   L0=c、L1=0 → E = πc ✔）
                // 存的是 E/π = L0 + (2/3)(L1·N)，与 Environment 的
                // irradianceMap 同一口径，pbr.frag 不必再除 π。
                const float invN = 1.0f / static_cast<float>(rays);
                const glm::vec3 L0 = sumL0 * invN;
                for (int c = 0; c < 3; ++c) {
                    const glm::vec3 L1c = sumL1[c] * (3.0f * invN);
                    next[c][i] = glm::vec4(L1c, L0[c]);
                }
            }
        });
        totalRays += static_cast<uint64_t>(total) * rays;

        for (int c = 0; c < 3; ++c) prev[c].swap(next[c]);
    }

    // ---------- 5) 无效探针膨胀填充 ----------
    // 落在几何体内部的探针会被着色器三线性采样到（墙面正贴着它），
    // 不填的话墙会被渲成一片死黑。做法：反复用"有效邻居的平均"填，
    // 直到填满或没有新进展。
    for (int c = 0; c < 3; ++c) m_sh[c] = prev[c];
    m_probeValid = valid;
    {
        std::vector<uint8_t> filled = valid;
        for (int pass = 0; pass < 8; ++pass) {
            std::vector<uint8_t> nextFilled = filled;
            bool changed = false;
            for (size_t i = 0; i < total; ++i) {
                if (filled[i]) continue;
                const uint32_t ix = static_cast<uint32_t>(i % nx);
                const uint32_t iy = static_cast<uint32_t>((i / nx) % ny);
                const uint32_t iz = static_cast<uint32_t>(i / (size_t(nx) * ny));

                glm::vec4 acc[3] = {glm::vec4(0.0f), glm::vec4(0.0f),
                                    glm::vec4(0.0f)};
                float wsum = 0.0f;
                for (int dz = -1; dz <= 1; ++dz) {
                    for (int dy = -1; dy <= 1; ++dy) {
                        for (int dx = -1; dx <= 1; ++dx) {
                            const int qx = int(ix) + dx;
                            const int qy = int(iy) + dy;
                            const int qz = int(iz) + dz;
                            if (qx < 0 || qy < 0 || qz < 0 ||
                                qx >= int(nx) || qy >= int(ny) ||
                                qz >= int(nz)) {
                                continue;
                            }
                            const size_t qi = size_t(qx) + size_t(qy) * nx +
                                              size_t(qz) * nx * ny;
                            if (!filled[qi]) continue;
                            const float w = (dx == 0 && dy == 0 && dz == 0)
                                                ? 0.0f
                                                : 1.0f;
                            for (int c = 0; c < 3; ++c) acc[c] += m_sh[c][qi] * w;
                            wsum += w;
                        }
                    }
                }
                if (wsum > 0.0f) {
                    for (int c = 0; c < 3; ++c) {
                        m_sh[c][i] = acc[c] / wsum;
                    }
                    nextFilled[i] = 1;
                    changed = true;
                }
            }
            filled.swap(nextFilled);
            if (!changed) break;
        }
    }

    // ---------- 6) 上传 ----------
    if (m_image[0] != VK_NULL_HANDLE &&
        (m_stats.dims.x != dims.x || m_stats.dims.y != dims.y ||
         m_stats.dims.z != dims.z)) {
        destroyImages();
    }
    if (m_image[0] == VK_NULL_HANDLE) createImages(dims);
    upload();

    uint32_t validCount = 0;
    for (uint8_t v : m_probeValid) validCount += v ? 1u : 0u;

    // ---- 辐照度统计 ----
    // E/π(N=+Z) = L0 + (2/3)·L1.z，逐通道算完取亮度。
    {
        double sum = 0.0;
        float mn = 3.0e38f;
        for (size_t i = 0; i < total; ++i) {
            if (!m_probeValid[i]) continue;
            const float er = m_sh[0][i].w + (2.0f / 3.0f) * m_sh[0][i].z;
            const float eg = m_sh[1][i].w + (2.0f / 3.0f) * m_sh[1][i].z;
            const float eb = m_sh[2][i].w + (2.0f / 3.0f) * m_sh[2][i].z;
            const float e = 0.2126f * er + 0.7152f * eg + 0.0722f * eb;
            sum += e;
            mn = std::min(mn, e);
        }
        m_stats.irrUpMean = validCount ? static_cast<float>(sum / validCount) : 0.0f;
        m_stats.irrUpMin = validCount ? mn : 0.0f;

        // 纯天空参照：把 skyRadianceCpu 投影到 SH L1（无遮挡）。
        const uint32_t kSamples = 256;
        glm::vec3 sL0(0.0f);
        glm::mat3 sL1(0.0f);
        for (uint32_t r = 0; r < kSamples; ++r) {
            const glm::vec3 dir = fibonacciDir(r, kSamples);
            const glm::vec3 L = skyRadianceCpu(sky, dir);
            sL0 += L;
            for (int c = 0; c < 3; ++c) sL1[c] += L[c] * dir;
        }
        const float inv = 1.0f / static_cast<float>(kSamples);
        const float er = sL0.r * inv + (2.0f / 3.0f) * sL1[0].z * (3.0f * inv);
        const float eg = sL0.g * inv + (2.0f / 3.0f) * sL1[1].z * (3.0f * inv);
        const float eb = sL0.b * inv + (2.0f / 3.0f) * sL1[2].z * (3.0f * inv);
        m_stats.skyUp = 0.2126f * er + 0.7152f * eg + 0.0722f * eb;
    }

    m_stats.dims = dims;
    m_stats.probes = static_cast<uint32_t>(total);
    m_stats.validProbes = validCount;
    m_stats.rays = static_cast<uint32_t>(
        std::min<uint64_t>(totalRays, 0xFFFFFFFFull));
    m_stats.gridMin = gridMin;
    m_stats.gridSize = gridSize;
    m_stats.cellSize = cell;
    m_stats.bounces = bounces - 1;
    m_stats.baked = true;
    m_stats.bakeMs =
        std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - tStart)
            .count();
    m_valid = true;

    VK_LOG_INFO("GI-STATS probes=%u (%ux%ux%u) valid=%u rays=%u bounces=%u "
                "cell=%.2fm bake=%.1fms upload=%.1fms occluders=%zu lights=%zu "
                "irrUp=%.4f irrMin=%.4f skyUp=%.4f ratio=%.3f",
                m_stats.probes, dims.x, dims.y, dims.z, validCount,
                m_stats.rays, m_stats.bounces, cell, m_stats.bakeMs,
                m_stats.uploadMs, im.occluders.size(), im.lights.size(),
                m_stats.irrUpMean, m_stats.irrUpMin, m_stats.skyUp,
                m_stats.skyUp > 1e-6f ? m_stats.irrUpMean / m_stats.skyUp
                                      : 0.0f);
    return true;
}

// ============================================================
// CPU 侧查询
// ============================================================
bool IrradianceVolume::sampleIrradiance(const glm::vec3& p, const glm::vec3& n,
                                        glm::vec3& outEOverPi) const {
    if (!m_valid || m_dims.x == 0) return false;
    const glm::vec3 cell =
        glm::vec3(m_stats.gridSize) / glm::vec3(m_dims - 1u);
    const glm::vec3 g = (p - m_stats.gridMin) / cell;
    const glm::vec3 gc =
        glm::clamp(g, glm::vec3(0.0f), glm::vec3(m_dims) - 1.001f);
    const glm::ivec3 i0(static_cast<glm::ivec3>(gc));
    const glm::vec3 f = gc - glm::vec3(i0);

    glm::vec3 acc(0.0f);
    for (int dz = 0; dz < 2; ++dz) {
        for (int dy = 0; dy < 2; ++dy) {
            for (int dx = 0; dx < 2; ++dx) {
                const glm::ivec3 q =
                    glm::min(i0 + glm::ivec3(dx, dy, dz),
                             glm::ivec3(m_dims) - 1);
                const size_t qi = size_t(q.x) + size_t(q.y) * m_dims.x +
                                  size_t(q.z) * m_dims.x * m_dims.y;
                const float w = (dx ? f.x : 1.0f - f.x) *
                                (dy ? f.y : 1.0f - f.y) *
                                (dz ? f.z : 1.0f - f.z);
                for (int c = 0; c < 3; ++c) {
                    const glm::vec4 sh = m_sh[c][qi];
                    acc[c] += (sh.w + (2.0f / 3.0f) * glm::dot(glm::vec3(sh), n)) * w;
                }
            }
        }
    }
    outEOverPi = glm::max(acc, glm::vec3(0.0f));
    return true;
}

bool IrradianceVolume::probeSh(glm::uvec3 coord, glm::vec4 out[3]) const {
    if (!m_valid) return false;
    if (coord.x >= m_dims.x || coord.y >= m_dims.y || coord.z >= m_dims.z) {
        return false;
    }
    const size_t i = size_t(coord.x) + size_t(coord.y) * m_dims.x +
                     size_t(coord.z) * m_dims.x * m_dims.y;
    for (int c = 0; c < 3; ++c) out[c] = m_sh[c][i];
    return true;
}

bool IrradianceVolume::probeValid(glm::uvec3 coord) const {
    if (!m_valid) return false;
    if (coord.x >= m_dims.x || coord.y >= m_dims.y || coord.z >= m_dims.z) {
        return false;
    }
    const size_t i = size_t(coord.x) + size_t(coord.y) * m_dims.x +
                     size_t(coord.z) * m_dims.x * m_dims.y;
    return m_probeValid[i] != 0;
}

} // namespace render
