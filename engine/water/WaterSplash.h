#pragma once
// ============================================================
// water/WaterSplash.h —— 浪尖水花的**纯数据层**（#W-SPLASH）
//
// 为什么单独一层：水花"该不该发、发多少、飞多高"是物理/玩法决策，
// 必须由 WaterBody 的浪况确定性派生；而"怎么画粒子"属于 fx 粒子系统。
// 把决策放这里、渲染只消费结果，才能保证：
//   · 编辑器与运行时用同一份参数（两宿主不漂移）；
//   · 自检能脱离 GPU 验证（waves=0 必须零水花，否则平静水面乱冒水珠）；
//   · 老场景 splash=0 → 一个粒子都不派生，基线逐位不变。
//
// ⚠ 不新增 UBO 字段：水花走 fx 粒子系统自己的描述符，WaterUboGpu 仍 144 B。
// ⚠ 位置不追求"精确浪尖"：浪尖高度是 shader 逐像素算的，CPU 无从得知。
//   水花沿水面**边界**环形发射（Circle 边缘），靠浪况调密度与初速 ——
//   视觉上就是"拍岸的碎浪溅起水花"，符合岸边白沫的位置，且确定、无状态。
// ============================================================

#include "water/WaterBody.h"

#include <glm/glm.hpp>

#include <algorithm>
#include <cmath>

namespace watersplash {

// 一个水体派生出的水花参数（全部可直接填进 fx::ParticleEmitterComponent）
struct SplashConfig {
    float rate = 0.0f;        // 每秒发射数；0 = 不发射
    float lifetime = 0.0f;    // 水珠寿命（秒）
    float startSpeed = 0.0f;  // 初速（米/秒）—— 决定溅起高度
    float startSize = 0.0f;   // 水珠尺寸（米）
    float gravity = -9.8f;    // 重力（Z-up：负 z 向下）
    float spread = 0.0f;      // 方向扩散半角（度）
    float emissive = 0.0f;    // 自发光亮度
    glm::vec4 color{0.75f, 0.86f, 0.92f, 1.0f};  // 水珠颜色（带一点青）
};

// 浪况 → 水花强度。阈值 4.0：低于它（平静湖/池塘）不溅水花。
// 这样 verify_water_motion 的 waves=0 镜面判据天然满足（rate 严格 0）。
inline float splashStrength(const water::WaterBody& b) {
    if (b.splash <= 0.0f) return 0.0f;
    // 浪高是**硬门控**：低于 4 m 的平静水面一律不溅水花。流速只能在这之后
    // 做加成，绝不能作为独立通路绕过门控 —— 否则平静湖（flowSpeed 默认
    // 非零、waves=3）也会乱冒水珠，与 waves=0 镜面纪律和自检意图都矛盾。
    if (b.waves <= 4.0f) return 0.0f;
    const float waveT = std::clamp((b.waves - 4.0f) / 6.0f, 0.0f, 1.0f);
    const float flowT = std::clamp(b.flowSpeed / 2.0f, 0.0f, 1.0f);
    return std::clamp(b.splash * std::clamp(waveT + 0.45f * flowT, 0.0f, 1.0f),
                      0.0f, 1.0f);
}

// 强度 → 发射器参数。全部线性/单调，给定 body 逐位确定。
inline SplashConfig splashConfig(const water::WaterBody& b) {
    SplashConfig c;
    const float s = splashStrength(b);
    if (s <= 0.0f) return c;             // rate/寿命/初速全 0 = 完全不发射
    const water::WaveDerived wd = water::deriveWaves(b.waves);
    c.rate = 6.0f + 46.0f * s;           // 6..52 颗/秒
    c.lifetime = 0.45f + 0.45f * s;      // 0.45..0.90 s（水珠落得比烟快）
    // 初速与浪高挂钩：浪越高溅得越高，但夹到 4.5 m/s 免得飞过岸边
    c.startSpeed = std::min(1.2f + 3.3f * s + wd.amplitude * 1.5f, 4.5f);
    c.startSize = 0.035f + 0.045f * s;   // 3.5..8 cm 的小水珠
    c.spread = 18.0f + 22.0f * s;        // 半角，溅开一片而不是一条线
    c.emissive = 0.35f + 0.45f * s;      // 不抢高光，只是让水珠在暗处可见
    // 湍流（高浪）水花更白，平静时偏青透
    const float white = 0.35f + 0.55f * s;
    c.color = glm::vec4(0.55f + 0.35f * white,
                        0.78f + 0.20f * white,
                        0.86f + 0.14f * white, 1.0f);
    return c;
}

// 自检（并入 WSPEC，见 WaterWaves.cpp）。返回失败数。
inline int runSplashSelfTest() {
    int fail = 0;
    auto check = [&](bool ok, const char* what) {
        if (!ok) { ++fail; std::printf("WSPEC-FAIL splash: %s\n", what); }
    };
    water::WaterBody calm = water::makeDefault(water::Kind::Lake);
    calm.splash = 1.0f;
    calm.waves = 0.0f;
    check(splashStrength(calm) == 0.0f, "calm water emits no splash");
    check(splashConfig(calm).rate == 0.0f, "calm water has zero rate");

    water::WaterBody off = water::makeDefault(water::Kind::Sea);
    off.splash = 0.0f;
    check(splashStrength(off) == 0.0f, "splash=0 keeps legacy (no splash)");

    water::WaterBody mild = water::makeDefault(water::Kind::Lake);
    mild.splash = 1.0f; mild.waves = 3.0f;
    check(splashStrength(mild) == 0.0f, "below wave threshold no splash");

    water::WaterBody rough = water::makeDefault(water::Kind::Sea);
    rough.splash = 1.0f; rough.waves = 9.4f;
    const SplashConfig rc = splashConfig(rough);
    check(rc.rate > 0.0f && rc.lifetime > 0.0f && rc.startSpeed > 0.0f,
          "rough sea emits splash");
    check(rc.startSpeed <= 4.5f, "splash speed bounded");
    check(rc.startSize > 0.0f && rc.startSize < 0.1f, "splash droplet size sane");

    // 单调：浪越大，发射率与初速都不减
    water::WaterBody mid = rough; mid.waves = 6.5f;
    check(splashConfig(mid).rate <= rc.rate, "rate monotonic in waves");
    check(splashConfig(mid).startSpeed <= rc.startSpeed, "speed monotonic in waves");

    // 确定性：同一 body 两次派生逐值相同
    const SplashConfig a = splashConfig(rough), b = splashConfig(rough);
    check(a.rate == b.rate && a.startSpeed == b.startSpeed &&
          a.color == b.color, "splash deterministic");
    return fail;
}

} // namespace watersplash
