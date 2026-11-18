#pragma once
// ============================================================
// engine/foliage/HairFurSettings —— 毛发/草坪参数数据层（P0）
//
// 把 Blender「粒子属性 → 毛发系统」里的全部参数收敛成一份纯数据结构 +
// 确定性求值函数。这一层不碰渲染、不碰 ECS：所有函数都是 const / 无状态，
// 同一个 seed + 同一个 index 永远给出同一根草，便于存档、自检与复现。
//
// 设计纪律（与 UiMetrics / CutsceneRecipe 一致）：
//   · header-only：不加 CMake 源文件，避免 VENN_BUILD_COMMIT 触发全量重编；
//   · 默认 enabled=false → 老场景读不到 hairFur 键时行为逐位不变；
//   · 根径单位 = **米**，默认 0.003 m（0.3 厘米）。Blender 里的 0.3 是
//     场景单位倍率，直接当米会得到 30 cm 粗的"草"，所以这里按用户裁定
//     采用 0.3 cm 口径，超过 0.02 m 给警告而不是静默夹死；
//   · 随机数用整数 hash，不用 std::random —— 同一场景存档两次必须逐字节一致。
// ============================================================

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>

namespace fur {

// Blender 的 child type 三档：无子级 / 插值（父级之间插值）/ 桥接。
// 默认 Interpolate —— 用户流程里明确"把子级类型改成插值"。
enum class ChildType : int {
    None = 0,
    Interpolate = 1,
    Bridge = 2,
    Count = 3,
};

inline const char* childTypeName(ChildType t) {
    switch (t) {
        case ChildType::None:        return "None";
        case ChildType::Interpolate: return "Interpolate";
        case ChildType::Bridge:      return "Bridge";
        default:                     return "?";
    }
}

inline ChildType clampChildType(int v) {
    if (v < 0 || v >= static_cast<int>(ChildType::Count))
        return ChildType::Interpolate;
    return static_cast<ChildType>(v);
}

// 单根草的确定性采样结果。渲染层拿它生成实例变换，不自己掷随机数。
struct StrandSample {
    float lengthScale = 1.0f;   // 长度倍率（"别让草整齐的太假"）
    float yawRad = 0.0f;        // 朝向，黄金角 + 抖动
    float leanRad = 0.0f;       // 倾斜（弧度）
    float phase = 0.0f;         // 摆动相位
    float widthScale = 1.0f;    // 宽度倍率
};

struct HairFurSettings {
    // ---- 总开关与高级设置 ----
    bool enabled = false;       // 默认关：老场景无 hairFur 键 → 零行为变化
    bool advanced = false;      // "高级设置"折叠开关，只影响 UI 与噪声参数可见性

    // ---- 数量 ----
    int count = 4096;           // 毛发总数（"增加数量"）
    int displayCount = 2048;    // 显示数量上限（"按喜好调整显示数量"）

    // ---- 形态 ----
    float length = 0.12f;       // 毛发长度，米。"留短"：12 cm
    float roughness = 0.85f;    // 粗糙度（喂给 PBR 材质）
    float rootDiameter = 0.003f;// 根部直径，米 = 0.3 cm（用户裁定口径）
    float tipDiameter = 0.0004f;// 尖端直径，米（从根到尖渐细）

    // ---- 动力学：布朗运动 + 阻尼 ----
    float brownian = 0.18f;     // 布朗运动强度（0 = 完全静止）
    float damping = 0.86f;      // 阻尼 [0,1]，越大摆动越小、越快停

    // ---- 子级 ----
    ChildType childType = ChildType::Interpolate;
    float childBridge = 0.55f;  // 插值/桥接权重 [0,1]

    // ---- 不整齐化（用户明确"别让草整齐的太假"）----
    float jitterLength = 0.38f; // 长度抖动 ±38%
    float jitterYaw = 0.55f;    // 朝向抖动倍率
    float jitterLean = 0.28f;   // 倾斜抖动，弧度

    // ---- 距离显示数量（运行时 LOD，P2 接渲染）----
    float displayNear = 4.0f;   // 近端满显示距离，米
    float displayFar = 40.0f;   // 远端归零距离，米

    std::uint32_t seed = 0x46555221u; // 'FUR!'
};

// ---------------------------------------------------------------- 工具
inline float clamp01(float x) {
    return x < 0.0f ? 0.0f : (x > 1.0f ? 1.0f : x);
}

inline float clampf(float x, float lo, float hi) {
    return x < lo ? lo : (x > hi ? hi : x);
}

// splitmix32：确定性整数 hash。不用 std::random / time，存档可复现。
inline std::uint32_t hash32(std::uint32_t x) {
    x += 0x9e3779b9u;
    x = (x ^ (x >> 16)) * 0x21f0aaadu;
    x = (x ^ (x >> 15)) * 0x864a575bu;
    return x ^ (x >> 15);
}

inline float hash01(std::uint32_t seed, std::uint32_t index,
                    std::uint32_t channel) {
    const std::uint32_t h = hash32(seed ^ (index * 0x9e3779b9u) ^
                                   (channel * 0x85ebca6bu));
    return static_cast<float>(h) / 4294967296.0f;
}

// 把越界参数夹回合法域。Inspector 与场景读入都走这里，保证求值函数
// 拿到的永远是干净数据。返回实际改动的字段数（自检/日志用）。
inline int clampSettings(HairFurSettings& s) {
    int changed = 0;
    auto ci = [&](int& v, int lo, int hi) {
        const int c = std::max(lo, std::min(hi, v));
        if (c != v) { v = c; ++changed; }
    };
    auto cf = [&](float& v, float lo, float hi) {
        const float c = clampf(v, lo, hi);
        if (c != v) { v = c; ++changed; }
    };
    ci(s.count, 0, 200000);
    ci(s.displayCount, 0, 200000);
    cf(s.length, 0.005f, 4.0f);
    cf(s.roughness, 0.0f, 1.0f);
    cf(s.rootDiameter, 0.0001f, 0.5f);
    cf(s.tipDiameter, 0.00001f, 0.5f);
    if (s.tipDiameter > s.rootDiameter) { s.tipDiameter = s.rootDiameter; ++changed; }
    cf(s.brownian, 0.0f, 2.0f);
    cf(s.damping, 0.0f, 1.0f);
    cf(s.childBridge, 0.0f, 1.0f);
    cf(s.jitterLength, 0.0f, 1.0f);
    cf(s.jitterYaw, 0.0f, 2.0f);
    cf(s.jitterLean, 0.0f, 1.5f);
    cf(s.displayNear, 0.0f, 500.0f);
    cf(s.displayFar, 0.0f, 1000.0f);
    if (s.displayFar > 0.0f && s.displayNear > s.displayFar) {
        s.displayNear = s.displayFar; ++changed;
    }
    return changed;
}

// 根径合理性检查：0.3 m（用户原始输入）会命中这条，提示改用 0.003 m。
// 只报告不夹死 —— 作者可能是故意做粗杆状植被。
inline bool rootDiameterWarns(float meters) {
    return meters > 0.02f;
}

// ---------------------------------------------------------------- 确定性求值
inline StrandSample strandAt(const HairFurSettings& s, int index) {
    StrandSample out;
    const std::uint32_t i = static_cast<std::uint32_t>(std::max(0, index));
    const float a = hash01(s.seed, i, 0);
    const float b = hash01(s.seed, i, 1);
    const float c = hash01(s.seed, i, 2);
    const float d = hash01(s.seed, i, 3);
    const float e = hash01(s.seed, i, 4);

    // 黄金角打底：即使 jitter=0 也不会排成栅格；再用抖动打散周期性。
    const float golden = static_cast<float>(i) * 2.39996323f;
    out.yawRad = golden + s.jitterYaw * (b - 0.5f) * 6.28318530718f;
    out.leanRad = s.jitterLean * (c * 2.0f - 1.0f);
    out.lengthScale = clampf(1.0f + s.jitterLength * (a * 2.0f - 1.0f),
                             0.15f, 3.0f);
    out.widthScale = clampf(0.72f + 0.56f * e, 0.4f, 1.6f);
    out.phase = d * 6.28318530718f;
    return out;
}

// 布朗运动 + 阻尼。确定性、有界、无状态：
//   · 阻尼 = 1 → 位移严格为 0；
//   · 阻尼 = 0 → 两个不同频率的正弦叠加，模拟无阻尼抖动；
//   · 任意参数下 |out| <= brownian，不会把草甩到天上去。
inline float swayOffset(const HairFurSettings& s, float phase,
                        float timeSec) {
    if (!s.enabled || s.brownian <= 0.0f) return 0.0f;
    const float damp = clamp01(s.damping);
    const float amp = s.brownian * (1.0f - damp);
    const float t = timeSec * (1.0f + 0.4f * damp);
    const float slow = std::sin(phase + t * 2.3f);
    const float fast = std::sin(phase * 1.7f + t * 5.1f);
    return amp * (0.62f * slow + 0.38f * (1.0f - damp) * fast);
}

// 距离 → 显示数量比例，smoothstep 平滑过渡，避免近远处突然跳变。
inline float displayFractionAt(const HairFurSettings& s, float distance) {
    if (s.displayFar <= s.displayNear) return 1.0f;
    const float t = clamp01((distance - s.displayNear) /
                            (s.displayFar - s.displayNear));
    return 1.0f - t * t * (3.0f - 2.0f * t);
}

inline int visibleCountAt(const HairFurSettings& s, float distance) {
    const int cap = std::min(s.count, s.displayCount);
    if (cap <= 0) return 0;
    const float f = displayFractionAt(s, distance);
    const int n = static_cast<int>(std::floor(cap * f + 0.5f));
    return clampf(static_cast<float>(n), 0.0f, static_cast<float>(cap));
}

// 子级插值权重：None → 0；Interpolate/Bridge → 由 childBridge 控制。
// 逐段调用时 seg/segCount 给出沿毛发长度的位置，越靠尖端混合越强。
inline float childInterpolationAt(const HairFurSettings& s, int seg,
                                  int segCount) {
    if (s.childType == ChildType::None || segCount <= 0) return 0.0f;
    const float t = clamp01(static_cast<float>(seg) /
                            static_cast<float>(segCount));
    const float base = s.childType == ChildType::Bridge ? 1.0f : s.childBridge;
    return clamp01(base * (0.35f + 0.65f * t));
}

// ---------------------------------------------------------------- 自检
inline int runHairFurSelfTest() {
    int pass = 0, fail = 0;
    auto check = [&](bool ok, const char* what) {
        if (ok) { ++pass; }
        else { ++fail; std::printf("FUR-FAIL %s\n", what); }
    };

    const HairFurSettings d;
    check(!d.enabled, "default disabled");
    check(!d.advanced, "default advanced off");
    check(std::fabs(d.rootDiameter - 0.003f) < 1e-6f,
          "default root diameter is 0.003 m");
    check(std::fabs(d.length - 0.12f) < 1e-6f, "default length 0.12 m");
    check(d.childType == ChildType::Interpolate, "default child = Interpolate");
    check(d.count == 4096 && d.displayCount == 2048,
          "default count / displayCount");
    check(d.count >= d.displayCount, "displayCount <= count");
    check(!rootDiameterWarns(d.rootDiameter), "0.003 m does not warn");
    check(rootDiameterWarns(0.3f), "0.3 m warns (Blender unit trap)");
    check(std::strcmp(childTypeName(ChildType::Interpolate),
                      "Interpolate") == 0, "child name stable");
    check(clampChildType(999) == ChildType::Interpolate,
          "invalid child type falls back");

    // 确定性：同 seed 同 index 必须逐字段相等
    const StrandSample a = strandAt(d, 17);
    const StrandSample b = strandAt(d, 17);
    check(std::fabs(a.lengthScale - b.lengthScale) < 1e-7f &&
          std::fabs(a.yawRad - b.yawRad) < 1e-7f &&
          std::fabs(a.phase - b.phase) < 1e-7f,
          "strandAt deterministic");
    HairFurSettings other = d;
    other.seed = d.seed + 1u;
    check(std::fabs(strandAt(other, 17).phase - a.phase) > 1e-6f,
          "different seed differs");

    // 不整齐：128 根的长度与朝向必须有实际离散度
    float minLen = 1e9f, maxLen = -1e9f;
    for (int i = 0; i < 128; ++i) {
        const StrandSample s = strandAt(d, i);
        minLen = std::min(minLen, s.lengthScale);
        maxLen = std::max(maxLen, s.lengthScale);
    }
    check(maxLen - minLen > 0.25f, "lengths are not uniform");
    check(a.lengthScale >= 0.15f && a.lengthScale <= 3.0f,
          "length scale bounded");

    // 布朗 + 阻尼：关掉为 0，damping=1 为 0，任意参数有界
    HairFurSettings s2 = d;
    s2.enabled = true;
    check(std::fabs(swayOffset(s2, 0.3f, 1.0f)) > 1e-8f,
          "brownian moves when enabled");
    s2.damping = 1.0f;
    check(std::fabs(swayOffset(s2, 0.3f, 1.0f)) < 1e-8f,
          "damping=1 freezes sway");
    HairFurSettings s3 = d;
    s3.enabled = true;
    s3.damping = 0.0f;
    s3.brownian = 0.7f;
    bool bounded = true;
    for (int i = 0; i < 256; ++i) {
        const float v = swayOffset(s3, i * 0.1f, i * 0.05f);
        if (std::fabs(v) > 0.7f + 1e-6f) bounded = false;
    }
    check(bounded, "sway bounded by brownian");
    check(std::fabs(swayOffset(d, 0.0f, 0.0f)) < 1e-8f,
          "disabled system never sways");

    // 距离显示数量
    check(std::fabs(displayFractionAt(d, 0.0f) - 1.0f) < 1e-6f,
          "near = full density");
    check(std::fabs(displayFractionAt(d, 100.0f)) < 1e-6f,
          "far = zero density");
    bool monotonic = true;
    int prev = visibleCountAt(d, 0.0f);
    for (int i = 1; i <= 32; ++i) {
        const int cur = visibleCountAt(d, i * 2.0f);
        if (cur > prev) monotonic = false;
        prev = cur;
    }
    check(monotonic, "visible count non-increasing with distance");
    check(visibleCountAt(d, 0.0f) == d.displayCount,
          "visible count starts at displayCount");

    // 子级插值
    HairFurSettings s4 = d;
    s4.childType = ChildType::None;
    check(std::fabs(childInterpolationAt(s4, 4, 4)) < 1e-8f,
          "child None = no interpolation");
    check(childInterpolationAt(d, 4, 4) > childInterpolationAt(d, 0, 4),
          "interpolation grows toward tip");
    check(clampf(childInterpolationAt(d, 4, 4), 0.0f, 1.0f) ==
          childInterpolationAt(d, 4, 4), "interpolation in [0,1]");

    // clamp：越界输入被纠正
    HairFurSettings bad = d;
    bad.count = -5;
    bad.displayCount = 999999;
    bad.length = -1.0f;
    bad.damping = 3.0f;
    bad.rootDiameter = 100.0f;
    check(clampSettings(bad) > 0, "clampSettings reports changes");
    check(bad.count == 0 && bad.displayCount == 200000 &&
          bad.length == 0.005f && bad.damping == 1.0f &&
          bad.rootDiameter == 0.5f, "clamped values legal");
    check(clampSettings(bad) == 0, "clampSettings idempotent");

    std::printf("FUR-TOTAL pass=%d fail=%d strands=%d\n",
                pass, fail, d.count);
    return fail;
}

} // namespace fur
