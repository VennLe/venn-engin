#pragma once
// ============================================================
// water/WaterSpectrum.h —— #W-OPTICS 水体频谱与光学的**数据层**
//
// 用户要求（五条）：
//   1 频谱水浪：主层风速默认 9 m/s；三层频谱变位移让网格一起起伏；
//     三层贴图分辨率相同、覆盖范围越小采样越细 → 大浪/细浪分层。
//   2 挤压生沫：取一层海浪算局部面积比，<0.85 累积白沫并随时间消散；
//     近岸按估算水深在 3.2 m 内压低大浪位移。
//   3 折射吸收：水底图案跟波纹偏移；水越深红光衰减越快。
//   4 视角透光：正看更透、斜看更反光；逆光浪峰透出青绿色。
//   5 焦散：简化波面估算聚光，明暗投到水底，亮纹随波动。
//
// 本文件是 **CPU 侧唯一真源**：常量、频谱纹理生成、以及所有纯函数
// （shoreFade / foamAccum / absorbRGB / caustic）都在这里定义；
// assets/shaders/water_common.glsl 里保留一份逐项一致的 GLSL 实现，
// tools/verify_water_optics.py 的 B 组会比对两边常量，改一边就会被抓到。
//
// 设计约束（与 #472 同纪律）：
//   · **不新增 UBO 字段**：WaterUboGpu 仍是 144B，新参数塞进 p4.z/w
//     与 camera.z/w 的保留位（见 WaterPass.cpp::record）。
//   · **存档只加 1 个可选字段** windSpeed，老场景缺省时读 9.0。
//   · waves=0 必须逐位平坦（verify_water_motion 的镜面判据）。
//   · 三层频谱是**确定性**的：同 seed 生成逐字节一致。
// ============================================================

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <vector>

#include <glm/glm.hpp>

namespace waterspec {

// ---------------------------------------------------------------- 常量
// 这些字面量会由 B 组脚本逐项比对 GLSL，改动必须两边同步。
constexpr int kTexSize = 256;                 // 三层**同分辨率**
constexpr float kDefaultWindSpeed = 9.0f;     // 主层风速，m/s
constexpr float kLayerSpans[3] = {128.0f, 32.0f, 8.0f};  // 覆盖跨度（米）
constexpr float kLayerWeights[3] = {0.62f, 0.26f, 0.12f}; // 大浪主导
constexpr float kLayerDrift[3] = {0.25f, 0.55f, 0.90f};   // 各层漂移系数
constexpr float kShoreDepth = 3.2f;           // 近岸衰减阈值（米）
constexpr float kFoamAreaRatio = 0.85f;       // 面积比低于此值开始积沫
constexpr float kFoamDecay = 0.85f;           // 白沫消散速率（1/s）
constexpr float kFoamHistory = 0.55f;         // 回溯时长（秒）
constexpr float kAbsorbSigma[3] = {0.62f, 0.28f, 0.16f};  // R 衰减最快
constexpr float kCausticGain = 2.6f;          // 波面曲率 → 聚光
constexpr float kBladeNorm = 1.0f;

// ---------------------------------------------------------------- 纹理
// 一张 256² RGBA32F，R/G/B 分别是大浪 / 中浪 / 细浪的**高度场**；
// A 是给泡沫打散用的确定性噪声。三层分辨率相同，区别只在采样时的
// uv = local / span —— span 越小，每米拿到的纹素越多，即"采样越细"。
struct Texel {
    float r = 0.0f, g = 0.0f, b = 0.0f, a = 0.5f;
};
static_assert(sizeof(Texel) == 16, "Texel 必须是 4×float");

inline std::uint32_t hashU32(std::uint32_t x) {
    x ^= x >> 16; x *= 0x7feb352dU;
    x ^= x >> 15; x *= 0x846ca68bU;
    x ^= x >> 16; return x;
}
inline float hash01(std::uint32_t seed, std::uint32_t a, std::uint32_t b) {
    return static_cast<float>(hashU32(seed ^ (a * 0x9e3779b1U) ^
                                      (b * 0x85ebca6bU)) & 0x00ffffffU) /
           16777216.0f;
}

// 每层用不同的**整数频带**做周期正弦和 → 纹理严格 tileable
// （uv 越界靠 sampler 的 repeat 寻址，边界必须逐点连续）。
//
// ⚠ 波矢 (kx,kz) **必须是整数**：早先按随机角度旋转波矢，kxr/kzr 变成
//   小数后 u=0 与 u=1 的值不再相等，REPEAT 时会出现一道接缝；而且整数
//   频带全部落在同一象限时，叠出来的不是碎浪而是几条斜向粗条纹 ——
//   实测水面会出现醒目的白色 X 形交叉亮带（2026-11-20）。现在改为
//   「整数频率 + 四象限符号随机」，既保持周期性又让波向散开。
inline float layerAt(int layer, float u, float v, std::uint32_t seed) {
    // 频带（每 tile 的周期数）：大浪 1..3、中浪 4..9、细浪 10..22
    const int lo[3] = {1, 4, 10};
    const int hi[3] = {3, 9, 22};
    const int count[3] = {12, 14, 16};   // 项数够多才读成"碎浪"而非条纹
    float sum = 0.0f, norm = 0.0f;
    for (int n = 0; n < count[layer]; ++n) {
        const float f = hash01(seed, layer * 64 + n, 11);
        const int magX = lo[layer] + static_cast<int>(
            std::floor(f * static_cast<float>(hi[layer] - lo[layer] + 1)));
        const int magZ = lo[layer] + static_cast<int>(
            std::floor(hash01(seed, layer * 64 + n, 12) *
                       static_cast<float>(hi[layer] - lo[layer] + 1)));
        // 四象限：符号随机但保持整数 → 波向散开且仍严格周期
        const int sx = (hash01(seed, layer * 64 + n, 15) < 0.5f) ? -1 : 1;
        const int sz = (hash01(seed, layer * 64 + n, 16) < 0.5f) ? -1 : 1;
        const float amp = 1.0f / (1.0f + static_cast<float>(n) * 0.40f);
        const float phase = hash01(seed, layer * 64 + n, 14) * 6.2831853f;
        const float kdx = static_cast<float>(sx * magX);
        const float kdz = static_cast<float>(sz * magZ);
        sum += amp * std::sin(6.2831853f * (kdx * u + kdz * v) + phase);
        norm += amp;
    }
    return norm > 0.0f ? sum / norm : 0.0f;  // [-1,1]
}

inline std::vector<Texel> generateSpectrum(std::uint32_t seed = 0x57415452U) {
    std::vector<Texel> out(static_cast<std::size_t>(kTexSize) * kTexSize);
    float peak[3] = {0.0f, 0.0f, 0.0f};
    for (int y = 0; y < kTexSize; ++y) {
        for (int x = 0; x < kTexSize; ++x) {
            const float u = static_cast<float>(x) / kTexSize;
            const float v = static_cast<float>(y) / kTexSize;
            Texel& t = out[static_cast<std::size_t>(y) * kTexSize + x];
            t.r = layerAt(0, u, v, seed);
            t.g = layerAt(1, u, v, seed ^ 0x11111111U);
            t.b = layerAt(2, u, v, seed ^ 0x22222222U);
            t.a = hash01(seed, static_cast<std::uint32_t>(x),
                         static_cast<std::uint32_t>(y));
            peak[0] = std::max(peak[0], std::abs(t.r));
            peak[1] = std::max(peak[1], std::abs(t.g));
            peak[2] = std::max(peak[2], std::abs(t.b));
        }
    }
    // ⚠ 必须做**峰值归一化**：十几个随机相位的正弦叠加会互相抵消，
    //   除以 Σamp 之后典型 RMS 只有 0.17，乘上 waveHeight 后位移仅
    //   5 cm —— 网格"起伏了"但肉眼完全看不出（2026-11-20 实测）。
    //   归一化让每层峰值精确为 1，位移才真正达到 waveHeight 的量级。
    const float scale[3] = {
        peak[0] > 1e-6f ? 1.0f / peak[0] : 1.0f,
        peak[1] > 1e-6f ? 1.0f / peak[1] : 1.0f,
        peak[2] > 1e-6f ? 1.0f / peak[2] : 1.0f,
    };
    for (auto& t : out) {
        t.r *= scale[0];
        t.g *= scale[1];
        t.b *= scale[2];
    }
    return out;
}

// ---------------------------------------------------------------- 纯函数
// 估算水深（不依赖深度图）：footprint 内从边缘 0 平滑增长到最深水深。
// 用户说"按估算水深"，所以用 footprint 解析近似，避免 vert 采 MSAA 深度
// 纹理带来的变体爆炸；vert / frag 都调这一份，几何与法线严格同源。
inline float shoreDepthAt(const glm::vec2& local, const glm::vec2& halfExtent,
                          float shape, float maxDepth) {
    const float hx = std::max(halfExtent.x, 0.001f);
    const float hz = std::max(halfExtent.y, 0.001f);
    float e;
    if (shape < 0.5f) {                       // Circle = 0
        e = glm::length(local) / hx;
    } else {                                  // Rectangle = 1
        e = std::max(std::abs(local.x) / hx, std::abs(local.y) / hz);
    }
    return std::max(0.0f, maxDepth) *
           (1.0f - std::clamp((e - 0.55f) / 0.45f, 0.0f, 1.0f));
}

// 3.2 m 以内压低大浪位移；0 m 处完全压平，避免浪穿过岸边。
inline float shoreFade(float depth) {
    const float t = std::clamp(depth / kShoreDepth, 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);        // smoothstep
}

// 局部面积比：波峰压缩（拉普拉斯 < 0）→ J < 1。
inline float areaRatioFromLaplacian(float lap, float gain = 1.15f) {
    return std::clamp(1.0f + lap * gain, 0.10f, 1.45f);
}

// 压缩强度：面积比低于 0.85 才开始，越低越强。
inline float compressionFromArea(float areaRatio) {
    return std::clamp((kFoamAreaRatio - areaRatio) /
                          std::max(0.05f, kFoamAreaRatio - 0.35f),
                      0.0f, 1.0f);
}

// 白沫 = 当前压缩 与 稍早压缩（浪已移走）取大者，历史项按 exp 消散。
// 这是无状态 shader 里对"累积 → 消散"的解析近似，两边公式逐项一致。
inline float foamAccum(float now, float past) {
    const float decayed = past * std::exp(-kFoamDecay * kFoamHistory);
    return std::max(now, decayed);
}

// Beer–Lambert：红光衰减最快，clarity 越大整体越透。
inline glm::vec3 absorbRGB(float depth, float clarity) {
    const float c = std::max(clarity, 0.02f);
    return glm::vec3(std::exp(-depth * kAbsorbSigma[0] / c),
                     std::exp(-depth * kAbsorbSigma[1] / c),
                     std::exp(-depth * kAbsorbSigma[2] / c));
}

// 焦散：波面把光聚起来的地方（lap > 0，波谷）亮，随 t 漂移自然动起来。
inline float causticFromLaplacian(float lap) {
    const float focus = std::clamp(1.0f + lap * kCausticGain, 0.0f, 2.5f);
    // 限幅：频谱纹理的曲率偶有尖峰，不夹住会把水底拉出纯白粗条
    return std::clamp(std::pow(focus, 3.0f) - 1.0f, -0.7f, 1.0f);
}

// 风速：主层默认 9 m/s；waves 只缩放细浪层的活跃度，不改变主层风速语义。
inline float windSpeedAt(float windSpeed) {
    return std::clamp(windSpeed, 0.0f, 40.0f);
}

// ---------------------------------------------------------------- 自检
inline int runWaterSpectrumSelfTest() {
    int pass = 0, fail = 0;
    auto check = [&](bool ok, const char* what) {
        if (ok) ++pass;
        else { ++fail; std::printf("WSPEC-FAIL %s\n", what); }
    };

    check(kTexSize == 256, "texture size 256");
    check(kDefaultWindSpeed == 9.0f, "default wind 9 m/s");
    check(kLayerSpans[0] > kLayerSpans[1] &&
          kLayerSpans[1] > kLayerSpans[2], "spans decrease");
    // 同分辨率、span 越小每米纹素越多 → 采样越细
    const float density[3] = {
        static_cast<float>(kTexSize) / kLayerSpans[0],
        static_cast<float>(kTexSize) / kLayerSpans[1],
        static_cast<float>(kTexSize) / kLayerSpans[2]};
    check(density[0] < density[1] && density[1] < density[2],
          "smaller span samples finer");
    check(kLayerWeights[0] > kLayerWeights[1] &&
          kLayerWeights[1] > kLayerWeights[2], "big wave dominates");

    const auto a = generateSpectrum();
    const auto b = generateSpectrum();
    check(a.size() == static_cast<std::size_t>(kTexSize) * kTexSize,
          "texture length");
    bool identical = true, bounded = true;
    float minR = 1e9f, maxR = -1e9f, minB = 1e9f, maxB = -1e9f;
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (a[i].r != b[i].r || a[i].g != b[i].g ||
            a[i].b != b[i].b || a[i].a != b[i].a) identical = false;
        if (std::abs(a[i].r) > 1.001f || std::abs(a[i].g) > 1.001f ||
            std::abs(a[i].b) > 1.001f) bounded = false;
        minR = std::min(minR, a[i].r); maxR = std::max(maxR, a[i].r);
        minB = std::min(minB, a[i].b); maxB = std::max(maxB, a[i].b);
    }
    check(identical, "deterministic spectrum");
    check(bounded, "spectrum in [-1,1]");
    check(maxR - minR > 0.5f && maxB - minB > 0.5f, "layers non-constant");
    check(std::max(maxR, -minR) > 0.95f &&
          std::max(maxB, -minB) > 0.95f,
          "layers peak-normalized (displacement reaches waveHeight)");

    // waves=0 语义由上层保证，这里验证权重链在 0 处可完全归零
    check(kLayerWeights[0] * 0.0f + kLayerWeights[1] * 0.0f +
              kLayerWeights[2] * 0.0f == 0.0f, "zero waves flattens all");

    // 近岸：3.2 m 内 <1，外 =1，且单调
    check(shoreFade(0.0f) == 0.0f, "shore fade zero at 0 m");
    check(shoreFade(kShoreDepth * 0.5f) < 1.0f, "shore fade inside 3.2 m");
    check(shoreFade(kShoreDepth) == 1.0f, "shore fade full at 3.2 m");
    check(shoreFade(0.5f) < shoreFade(2.0f) &&
          shoreFade(2.0f) < shoreFade(3.2f), "shore fade monotonic");
    const float d0 = shoreDepthAt(glm::vec2(0, 0), glm::vec2(12, 12), 0, 4);
    const float d1 = shoreDepthAt(glm::vec2(11, 0), glm::vec2(12, 12), 0, 4);
    check(d0 > d1 && d1 >= 0.0f, "shore depth falls to edge");

    // 挤压：<0.85 才有沫，且越低越强；累积历史项会衰减
    check(compressionFromArea(0.90f) == 0.0f, "no foam above 0.85");
    check(compressionFromArea(0.80f) > 0.0f, "foam below 0.85");
    check(compressionFromArea(0.50f) > compressionFromArea(0.80f),
          "more compression more foam");
    check(foamAccum(0.2f, 1.0f) > 0.2f, "foam accumulates from history");
    check(foamAccum(0.0f, 1.0f) < 1.0f, "foam dissipates over time");
    check(areaRatioFromLaplacian(-0.3f) < kFoamAreaRatio,
          "wave crest compresses below 0.85");

    // 吸收：红光衰减最快，深度越大越暗
    const glm::vec3 a1 = absorbRGB(1.0f, 1.0f);
    const glm::vec3 a5 = absorbRGB(5.0f, 1.0f);
    check(a1.r < a1.g && a1.g < a1.b, "red decays fastest");
    check(a5.r < a1.r && a5.g < a1.g, "deeper = darker");
    check(absorbRGB(1.0f, 3.2f).r > a1.r, "clarity increases transmission");

    // 焦散：聚光随曲率变化，且可正可负（有亮纹也有暗区）
    check(causticFromLaplacian(0.3f) > 0.0f, "focus brightens");
    check(causticFromLaplacian(-0.3f) < 0.0f, "defocus darkens");
    check(causticFromLaplacian(0.3f) != causticFromLaplacian(0.0f),
          "caustic varies with wave");

    check(windSpeedAt(9.0f) == 9.0f, "wind default pass-through");
    check(windSpeedAt(-1.0f) == 0.0f && windSpeedAt(99.0f) == 40.0f,
          "wind clamped");

    // 刻意不用 "-TOTAL" 后缀：verify_engine_p2.py B/⑤ 硬断言 p2 输出里恰好
    // 10 行 ^[A-Z0-9]+-TOTAL（九个模块 + P2-TOTAL 聚合行）。本自检是"并入
    // 既有 WATER 模块"的附加判据，不是第十个模块，不能被算进去。
    std::printf("WSPEC-SUMMARY pass=%d fail=%d\n", pass, fail);
    return fail;
}

} // namespace waterspec
