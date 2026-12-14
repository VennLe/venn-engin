#pragma once
// ============================================================
// render/IrradianceVolume —— 间接光探针体（GI-P0，2026-12-11）
//
// ---- 它补的是什么洞 ----
//   engine_gaps 的 P0/P1 里写着：「没有 GI / 光照烘焙 —— lightmap /
//   irradianceProbe / DDGI 在 engine/ 下只有 Mesh.h 命中（无关注释）。
//   做室内场景会明显发平。」
//
//   "发平"的根因很具体：pbr.frag 的环境漫反射来自 **IBL 辐照度立方体**，
//   而那张图是**天空**的余弦卷积 —— 它对场景里任何一个点都一视同仁。
//   于是一间四面是墙的屋子里，地板照样被"整片天"照亮，墙角不会变暗、
//   也没有颜色的互相染色。SSAO 只能压住屏幕上的接触阴影，量级完全不够。
//
//   本模块提供**世界空间**的间接光：把场景切成一张 3D 网格，每个格点
//   （探针）向四周发射射线，收集"这个位置能看到的辐亮度"并投影到
//   SH L1。片元按自己的世界坐标三线性取样 → 室内自然变暗、墙角有
//   渐变、暖色墙面会把邻近平地染暖。
//
// ---- 为什么是"CPU 烘焙的探针体"而不是 lightmap / DDGI ----
//   · **lightmap** 需要第二套 UV + 烘焙管线 + 资产格式，静态几何才成立，
//     而且要改 Mesh/材质/导入器 —— 那是一个独立的工程，不该塞进这一轮。
//   · **DDGI** 要 GPU 侧做光线追踪（本引擎没有 RT 管线），且需要每帧
//     更新探针、重建八面体图集；没有硬件光追时只能拿 BVH 在 compute
//     里软追，代价与复杂度都远超收益。
//   · **探针体**对几何没有任何要求（不需要 UV2、不需要改资产），
//     动态物体（角色）和静态几何吃同一份数据，烘一次可以复用很久，
//     运行时开销只有 3 次 3D 纹理采样。**它是"补上 GI"这件事上
//     收益/成本比最高的一档**，也是 UE 的 Volumetric Lightmap /
//     Unity 的 Light Probe Volume 走的同一条路。
//
// ---- 精度口径：SH L1，不是 L2 ----
//   每个探针存 4 个系数 × 3 通道 = 12 个 float。用 L1（而不是 L2 的 9 个
//   系数）是因为：
//     · 探针网格的**空间**分辨率本来就很低（格距 1~3 m），方向信息再细
//       也拼不出高频；L2 多出来的 5 个系数在 2 m 格距下几乎全是噪声。
//     · L1 只占 12 个 float → 正好 3 张 RGBA16F 的 3D 图（每通道一张
//       vec4(L1.xyz, L0)），片元只采 3 次；L2 要 27 个 float = 7 次采样。
//     · L1 有一个 L2 没有的好处：它在数学上**保证不会出现过冲**（L2 的
//       截断会在强方向性光源旁产生亮环）。这里仍然对结果做 max(0)。
//
// ---- 与着色器的契约 ----
//   三张图（binding 29/30/31）分别是 R / G / B 通道，每张 texel 存
//   vec4(L1x, L1y, L1z, L0)，其中 L0/L1 是该通道辐亮度的 SH L1 系数：
//       L0 = (1/4π) ∫ L dω        L1 = (3/4π) ∫ L ω dω
//   片元按法线 N 求**辐照度/π**（与 Environment 的 irradianceMap 同一口径，
//   pbr.frag 的漫反射是 kD * albedo * irradiance，不需要再除 π）：
//       E(N)/π = L0 + (2/3) · dot(L1, N)
//   推导见 IrradianceVolume.cpp 里 `projectSh` 的注释。
//
// ---- 已知边界（不撒谎）----
//   1. **遮挡是 AABB 级的**，不是三角形级：射线打到的是实体包围盒。
//      对"盒子搭的房间"完全正确；对手绘的凹形网格会多挡/少挡。
//      要三角形级需要给 Bvh 加三角形求交 + 逐三角形材质，那是下一档。
//   2. **贴图反照率按 baseColorFactor 近似** —— 没有回读贴图求均值。
//      贴图很花的墙面，间接光的颜色会偏。
//   3. **天空取 CPU 近似**：只含三段渐变 + 太阳盘/光晕，**不含云与星**。
//      云对间接光的影响本来就小，但阴天的漫射光比例会偏低。
//   4. **静态**：场景变了要重烘（`bake()`）。没有增量更新。
//   5. 探针落在几何体**内部**时判为无效，改用邻居膨胀填充 —— 这是
//      防止"墙里的探针把墙面渲黑"的标准做法，但它不能分辨薄墙两侧。
// ============================================================

#include "render/SkyParams.h"
#include "rhi/VulkanCommon.h"

#include <glm/glm.hpp>

#include <cstdint>
#include <memory>
#include <vector>

namespace rhi {
class Device;
class CommandPool;
class Buffer;
} // namespace rhi

namespace scene {
class Scene;
}

namespace render {

// 烘焙参数。改完要重新 bake()。
struct GiSettings {
    // 目标格距（米）。网格按场景包围盒自动切分：格距越小越准、烘得越慢。
    // 2 m 对"一间屋子"够用；大场景可以放到 4 m。
    float cellSize = 2.0f;

    // 探针总数上限。超出时按比例放大格距（而不是直接截断成扁网格 ——
    // 截断会让某些轴没有探针，那一侧的插值全靠边界钳制，等于没烘）。
    uint32_t maxProbes = 32768;

    // 每个探针发射的射线数（Fibonacci 球面均匀分布）。
    // 64 是"能看出室内外差别"的下限；256 以上肉眼差别很小。
    uint32_t raysPerProbe = 64;

    // 反弹次数。0 = 只收天空（等价于"给 IBL 加遮挡"）；
    // 1 = 加一次表面反弹；2 = 两次。**每多一次多一遍全网格射线**。
    uint32_t bounces = 2;

    // 射线最大长度（米）。超过它算"打到远处/天空" —— 远处物体的
    // 贡献本来就该并进天光。
    float maxRayDistance = 120.0f;

    // 间接光整体倍率（面板上的强度滑条会乘在这里之外，这里是烘焙口径）。
    float intensity = 1.0f;
};

struct GiStats {
    glm::uvec3 dims{0};
    uint32_t probes = 0;
    uint32_t validProbes = 0;     // 没落在几何体内部的探针数
    uint32_t rays = 0;            // 上一轮发射的总射线数
    double bakeMs = 0.0;          // 上一轮烘焙墙钟（毫秒）
    double uploadMs = 0.0;
    glm::vec3 gridMin{0.0f};
    glm::vec3 gridSize{0.0f};
    float cellSize = 0.0f;        // 实际格距（可能被 maxProbes 放大）
    uint32_t bounces = 0;
    bool baked = false;

    // ---- 辐照度统计（E/π，按 +Z 朝上的法线）----
    // 这三个数是"GI 到底有没有起作用"的**唯一硬证据**：
    //   · 封闭房间里 irrUp 必须显著小于 skyUp（天被挡住了）；
    //   · 开阔场景里两者应当接近（探针看到的几乎就是天）。
    // 只看截图亮度是不够的 —— 反弹光会把"变暗"抵消掉，量级对不对
    // 必须直接读探针。
    float irrUpMean = 0.0f;    // 有效探针的 E/π(N=+Z) 平均值
    float irrUpMin = 0.0f;     // 最暗的探针
    float skyUp = 0.0f;        // 纯天空（无遮挡）在 N=+Z 的 E/π，作参照
};

class IrradianceVolume {
public:
    IrradianceVolume(rhi::Device& device, rhi::CommandPool& cmdPool);
    ~IrradianceVolume();

    IrradianceVolume(const IrradianceVolume&) = delete;
    IrradianceVolume& operator=(const IrradianceVolume&) = delete;

    // 烘焙 + 上传。`scene` 会被只读遍历（BVH / 灯光 / 材质），
    // **必须在渲染线程、且场景已经加载完**时调用。
    // 天空取 `sky`（通常是 Renderer 当前的 m_skyParams）。
    // 失败（场景空 / 无几何）时返回 false，并保持上一份数据不变。
    bool bake(scene::Scene& scene, const GiSettings& settings,
              const SkyParams& sky);

    // 只清空（场景卸载时调）。之后 valid() == false，着色器走天空 IBL。
    void clear();

    bool valid() const { return m_valid; }
    const GiStats& stats() const { return m_stats; }
    const GiSettings& settings() const { return m_settings; }

    // ---- GPU 资源（Renderer 写进 set 0 的 binding 29/30/31）----
    // channel = 0/1/2 对应 R/G/B。无效时返回 VK_NULL_HANDLE，
    // 调用方必须绑缺省 1×1×1 图（见 Renderer::writeGlobalSet）。
    VkImageView view(int channel) const;
    VkSampler sampler() const { return m_sampler; }

    // ---- CPU 侧查询（验证脚本 / 调试视图用）----
    // 在世界坐标 p 处按法线 n 求 E/π（与着色器同一条公式、同一个三线性）。
    // 无效时返回 false。
    bool sampleIrradiance(const glm::vec3& p, const glm::vec3& n,
                          glm::vec3& outEOverPi) const;
    // 某探针的原始 SH（out[ch] = vec4(L1.xyz, L0)）。越界返回 false。
    bool probeSh(glm::uvec3 coord, glm::vec4 out[3]) const;
    // 探针是否有效（没落在几何体内部）。
    bool probeValid(glm::uvec3 coord) const;

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;

    rhi::Device& m_device;
    rhi::CommandPool& m_cmdPool;
    GiSettings m_settings;
    GiStats m_stats;

    // CPU 侧探针数据：m_sh[ch][i] = vec4(L1.xyz, L0)，i = x + y*nx + z*nx*ny
    std::vector<glm::vec4> m_sh[3];
    // 每个探针是否有效（没落在几何体内部）。**不是** m_valid ——
    // 那个是"有没有烘过"的 bool，两个名字撞过一次编译错误。
    std::vector<uint8_t> m_probeValid;
    glm::uvec3 m_dims{0};

    VkImage m_image[3] = {VK_NULL_HANDLE, VK_NULL_HANDLE, VK_NULL_HANDLE};
    VkDeviceMemory m_memory[3] = {VK_NULL_HANDLE, VK_NULL_HANDLE,
                                  VK_NULL_HANDLE};
    VkImageView m_view[3] = {VK_NULL_HANDLE, VK_NULL_HANDLE, VK_NULL_HANDLE};
    VkSampler m_sampler = VK_NULL_HANDLE;

    bool m_valid = false;

    void createSampler();
    void destroyImages();
    void createImages(glm::uvec3 dims);
    void upload();
};

// CPU 侧的天空辐亮度近似（只含三段渐变 + 太阳，**不含云/星**）。
// 供烘焙与自检使用；与 assets/shaders/sky_model.glsl 的 vennSkyRadiance
// 在"无云无星"时逐式对应。导出成自由函数是为了让验证脚本也能调。
glm::vec3 skyRadianceCpu(const SkyParams& sky, const glm::vec3& dirIn);

} // namespace render
