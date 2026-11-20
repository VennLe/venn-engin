#pragma once
// ============================================================
// foliage/GrassField.h —— #472「让草真正长出来」的数据层
//
// P0 给了 16 个参数与确定性求值，但渲染侧完全没读 HairFurComponent，
// 所以场景里看不到草。本文件负责把参数变成**可上传给 GPU 的实例数据**，
// 并定义与 grass.vert 逐字节一致的布局契约。
//
// 三条设计约束（都是为了「老场景零变化」）：
//   ① **不新增任何存档字段**。风场强度直接由 brownian 派生、阻尼由
//      damping 派生 —— SceneSerializer 的 16 字段往返、ComponentSchema
//      的 48/21/24 计数、Inspector 的面板结构一概不动。
//   ② 实例位置是**纯确定性函数**（沿用 strandAt 的整数 hash + 黄金角），
//      不存逐根状态，同场景任何时候生成都逐字节一致。
//   ③ enabled 默认 false；渲染层只在显式启用时才建缓冲、才发 draw。
//
// 距离 LOD 不重建数据：黄金角序列的前 N 项本身就是均匀散布，所以
// 一次性生成 cap = min(count, displayCount) 个实例，每帧只把
// visibleCountAt(distance) 作为 instanceCount 传进 vkCmdDrawIndexed。
// 风场全在顶点着色器里算，CPU 每帧零工作。
// ============================================================

#include "foliage/HairFurSettings.h"

#include <glm/glm.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <vector>

namespace grassfield {

// 单场景草实例上限。count/displayCount 的合法域是 0..200000，但真正
// 上传的实例缓冲要受显存与绘制预算约束，这里给一个明确的安全线。
constexpr std::uint32_t kMaxInstances = 65536u;
constexpr int kBladeSegments = 4;

// ---------------------------------------------------------------- GPU 布局
// 与 grass.vert 的 location 2/3/4 逐字段一致（binding 1, stride 48,
// VK_VERTEX_INPUT_RATE_INSTANCE）。改这里必须同步改 shader 的三个 in。
struct GrassInstance {
    glm::vec4 posLength;  // xyz = 根部世界坐标, w = 草叶长度(米)
    glm::vec4 rotPhase;   // x = yaw(rad), y = lean(rad), z = 相位(rad),
                          // w = 草叶全宽(米)
    glm::vec4 tint;       // rgb = 逐实例颜色变体, a = 保留(1)
};
static_assert(sizeof(GrassInstance) == 48, "GrassInstance 布局变了");

// 与 grass.vert 的 push_constant 块一致。前 64 字节是 mat4 占位，
// 让它与 render::PushConstants 的 range（offset 0, size 128）完全对齐 ——
// 这样草管线可以直接借用前向管线的 sharedLayout，切管线不打断 set 绑定。
struct GrassWind {
    glm::mat4 reserved{};    //  0..63  前向的 model，草不用
    glm::vec4 dirTime{};     // 64..79  xyz = 风向(单位向量), w = 时间(秒)
    glm::vec4 params{};      // 80..95  x = 强度 y = 布朗 z = 阻尼 w = 根径
    glm::vec4 rootColor{};   // 96..111 rgb = 根部色
    glm::vec4 tipColor{};    // 112..127 rgb = 尖部色
};
static_assert(sizeof(GrassWind) == 128, "GrassWind 布局变了");

// 渲染层从承载网格采出的一个表面点（已变换到世界空间）。
struct SurfaceSample {
    glm::vec3 position{0.0f};
    glm::vec3 normal{0.0f, 1.0f, 0.0f};
};

// ---------------------------------------------------------------- 确定性求值
// 三角形内的均匀重心坐标（sqrt(u) 变换，避免在顶点处聚集）。
inline glm::vec2 barycentricAt(std::uint32_t seed, int index) {
    const float u = fur::hash01(seed, static_cast<std::uint32_t>(index), 11);
    const float v = fur::hash01(seed, static_cast<std::uint32_t>(index), 12);
    const float s = std::sqrt(fur::clamp01(u));
    return glm::vec2(1.0f - s, fur::clamp01(v) * s);
}

// 从 P0 参数派生风场。没有新增字段：
//   · 强度 = brownian（P0 默认 0.18，阻尼 0.86）
//   · 方向 = 固定的世界斜风，时间由渲染层每帧写入
//   · 颜色受 roughness 影响：越粗糙越偏黄绿、越深
inline GrassWind makeWind(const fur::HairFurSettings& s, float timeSec) {
    GrassWind w;
    w.dirTime = glm::vec4(0.83205f, 0.0f, 0.55470f, timeSec);  // normalize(3,0,2)
    w.params = glm::vec4(s.brownian, s.brownian, s.damping, s.rootDiameter);
    const float r = fur::clamp01(s.roughness);
    const float dark = 0.72f + 0.28f * (1.0f - r);
    w.rootColor = glm::vec4(0.075f * dark, 0.175f * dark, 0.045f * dark, 1.0f);
    w.tipColor = glm::vec4((0.30f + 0.10f * r) * dark,
                           (0.56f + 0.06f * r) * dark,
                           (0.13f + 0.02f * r) * dark, 1.0f);
    return w;
}

// 单根草的实例数据。位置/法线由渲染层按网格面积加权采样给出，
// 其余全部由 strandAt 的确定性 hash 推导。
inline GrassInstance makeInstance(const fur::HairFurSettings& s,
                                  const SurfaceSample& surf, int index) {
    const fur::StrandSample q = fur::strandAt(s, index);
    GrassInstance g;
    g.posLength = glm::vec4(surf.position, s.length * q.lengthScale);
    // 0.3 cm 的根径直接当叶宽会细到几乎看不见；按 P0 的 widthScale
    // 抖动后再给一个 4 mm 的可见下限（不改变存档语义，只是显示口径）。
    const float width = std::max(s.rootDiameter * q.widthScale * 2.0f, 0.004f);
    g.rotPhase = glm::vec4(q.yawRad, q.leanRad, q.phase, width);

    const std::uint32_t i = static_cast<std::uint32_t>(std::max(0, index));
    const float bright = 0.82f + 0.36f * fur::hash01(s.seed, i, 21);
    const float warmth = (fur::hash01(s.seed, i, 22) - 0.5f) * 0.14f;
    g.tint = glm::vec4(bright + warmth, bright, bright - warmth, 1.0f);
    return g;
}

// 与 grass.vert 里风摆动的数学**逐项一致**。CPU 侧保留一份是为了自检能
// 在不跑 GPU 的情况下验证有界性/根部固定/阻尼语义。
//   · h = 0（根部）→ 位移严格为 0
//   · brownian = 0 → 无风
//   · damping = 1 → 高频项消失，幅度减半
//   · |位移| <= brownian * length * 1.0
inline glm::vec3 windDisplacement(const GrassWind& w, float phase, float h,
                                  float length, const glm::vec3& root) {
    const float strength = std::max(0.0f, w.params.x);
    if (strength <= 0.0f || h <= 0.0f) return glm::vec3(0.0f);
    glm::vec3 dir = glm::vec3(w.dirTime);
    const float len = glm::length(dir);
    dir = len > 1e-5f ? dir / len : glm::vec3(1.0f, 0.0f, 0.0f);

    const float t = w.dirTime.w;
    const float damp = fur::clamp01(w.params.z);
    const float brown = std::max(0.0f, w.params.y);
    const float amp = strength * (1.0f - damp * 0.5f);
    const float spatial = (root.x * dir.x + root.z * dir.z) * 0.35f;
    const float slow = std::sin(phase + t * 2.3f + spatial);
    const float fast = std::sin(phase * 1.7f + t * 5.1f);
    const float gust = 0.62f * slow + 0.38f * (1.0f - damp) * fast * brown;
    const float bend = std::pow(fur::clamp01(h), 1.6f);
    return dir * (amp * gust * bend * length);
}

// 一批草的确定性生成：从表面采样表里按 index 取点，生成 cap 个实例。
// surface 为空时退化到原点平面（渲染层会保证正常路径不为空）。
inline std::vector<GrassInstance> buildField(const fur::HairFurSettings& s,
                                             const std::vector<SurfaceSample>& surface,
                                             std::uint32_t cap) {
    std::vector<GrassInstance> out;
    const std::uint32_t n = std::min(cap, kMaxInstances);
    if (n == 0 || !s.enabled) return out;
    out.reserve(n);
    for (std::uint32_t i = 0; i < n; ++i) {
        const SurfaceSample& p = surface.empty()
            ? SurfaceSample{}
            : surface[i % surface.size()];
        out.push_back(makeInstance(s, p, static_cast<int>(i)));
    }
    return out;
}

// ---------------------------------------------------------------- 自检
inline int runGrassFieldSelfTest() {
    int pass = 0, fail = 0;
    auto check = [&](bool ok, const char* what) {
        if (ok) { ++pass; }
        else { ++fail; std::printf("GRASS-FAIL %s\n", what); }
    };

    check(sizeof(GrassInstance) == 48, "instance stride 48");
    check(sizeof(GrassWind) == 128, "wind push 128");

    fur::HairFurSettings s;
    s.enabled = true;
    check(!fur::HairFurSettings{}.enabled, "default disabled");

    // 表面采样表：一小片地面
    std::vector<SurfaceSample> surf;
    for (int i = 0; i < 17; ++i)
        surf.push_back(SurfaceSample{glm::vec3(i * 0.13f, 0.0f, (i % 5) * 0.21f),
                                     glm::vec3(0.0f, 1.0f, 0.0f)});

    const auto a = buildField(s, surf, 256);
    const auto b = buildField(s, surf, 256);
    check(a.size() == 256, "field size");
    check(a.size() == b.size(), "deterministic size");
    bool identical = true;
    auto vecEq = [](const glm::vec4& x, const glm::vec4& y) {
        return x.x == y.x && x.y == y.y && x.z == y.z && x.w == y.w;
    };
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (!vecEq(a[i].posLength, b[i].posLength) ||
            !vecEq(a[i].rotPhase, b[i].rotPhase) ||
            !vecEq(a[i].tint, b[i].tint)) {
            identical = false; break;
        }
    }
    check(identical, "deterministic content");

    // 离散度：长度/相位/宽度都要真的散开，不是一整片整齐的假草
    float minLen = 1e9f, maxLen = -1e9f, minPhase = 1e9f, maxPhase = -1e9f;
    for (const auto& g : a) {
        minLen = std::min(minLen, g.posLength.w);
        maxLen = std::max(maxLen, g.posLength.w);
        minPhase = std::min(minPhase, g.rotPhase.z);
        maxPhase = std::max(maxPhase, g.rotPhase.z);
    }
    check(maxLen - minLen > 0.02f, "length jitter spread");
    check(maxPhase - minPhase > 3.0f, "phase spread");
    check(a[0].rotPhase.w >= 0.004f, "visible blade width floor");
    check(a[0].posLength.w > 0.0f, "positive length");

    // enabled=false → 不生成任何实例（老场景零变化的落点）
    fur::HairFurSettings off;
    check(buildField(off, surf, 256).empty(), "disabled yields nothing");
    check(buildField(s, surf, 0).empty(), "zero cap yields nothing");
    check(buildField(s, {}, 1).size() == 1, "empty surface fallback");
    check(buildField(s, surf, kMaxInstances + 10).size() == kMaxInstances,
          "instance cap");

    // 风：根部固定、无布朗即无风、有界、随 h 单调（同一相位下）
    const GrassWind w = makeWind(s, 3.25f);
    check(std::abs(glm::length(glm::vec3(w.dirTime)) - 1.0f) < 1e-4f,
          "wind dir normalized");
    check(w.params.x == s.brownian && w.params.z == s.damping,
          "wind derived from P0 params");
    check(glm::length(windDisplacement(w, 1.0f, 0.0f, s.length,
                                       glm::vec3(0.0f))) == 0.0f,
          "root pinned");

    fur::HairFurSettings calm = s; calm.brownian = 0.0f;
    const GrassWind wc = makeWind(calm, 3.25f);
    check(glm::length(windDisplacement(wc, 1.0f, 1.0f, s.length,
                                       glm::vec3(0.0f))) == 0.0f,
          "zero brownian = no wind");

    bool bounded = true, grows = true;
    float prev = -1.0f;
    for (int i = 0; i <= 20; ++i) {
        const float h = static_cast<float>(i) / 20.0f;
        const glm::vec3 d = windDisplacement(w, 0.7f, h, 0.12f,
                                             glm::vec3(1.0f, 0.0f, 2.0f));
        if (glm::length(d) > s.brownian * 0.12f * 1.001f + 1e-6f)
            bounded = false;
        const float mag = std::abs(d.x) + std::abs(d.z);
        if (mag + 1e-7f < prev) grows = false;
        prev = mag;
    }
    check(bounded, "wind displacement bounded");
    check(grows, "bend grows with height");

    // 阻尼 = 1 时幅度必须小于无阻尼
    fur::HairFurSettings stiff = s; stiff.damping = 1.0f;
    fur::HairFurSettings loose = s; loose.damping = 0.0f;
    const float dStiff = glm::length(windDisplacement(
        makeWind(stiff, 3.25f), 0.7f, 1.0f, 0.12f, glm::vec3(0.0f)));
    const float dLoose = glm::length(windDisplacement(
        makeWind(loose, 3.25f), 0.7f, 1.0f, 0.12f, glm::vec3(0.0f)));
    check(dStiff < dLoose, "damping reduces sway");

    // 距离 LOD 直接复用 P0：近处不少于远处
    check(fur::visibleCountAt(s, 2.0f) >= fur::visibleCountAt(s, 60.0f),
          "LOD decreases with distance");
    check(fur::visibleCountAt(s, 2.0f) > 0, "LOD near is positive");

    // 重心坐标落在单纯形内
    bool baryOk = true;
    for (int i = 0; i < 64; ++i) {
        const glm::vec2 uv = barycentricAt(s.seed, i);
        if (uv.x < 0.0f || uv.y < 0.0f || uv.x + uv.y > 1.0001f) baryOk = false;
    }
    check(baryOk, "barycentric in simplex");

    std::printf("GRASS-TOTAL pass=%d fail=%d\n", pass, fail);
    return fail;
}

} // namespace grassfield
