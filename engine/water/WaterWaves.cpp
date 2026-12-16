#include "water/WaterWaves.h"
#include "water/WaterSpectrum.h"  // #W-OPTICS：频谱/光学数据层自检并入本套件
#include "water/WaterFlood.h"     // #W-FLOOD：全域水位 / 深度差裁剪数据层
#include "water/WaterSplash.h"    // #W-SPLASH：浪尖水花数据层自检并入本套件

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace water {

float waveHeightAt(const WaterBody& b, float x, float z, float t,
                   float rippleScale) {
    const WaveDerived d = deriveWaves(b.waves);
    const float ripple = d.ripple * std::max(0.0f, rippleScale);
    if (d.amplitude <= 0.0f && ripple <= 0.0f) return 0.0f;

    // 两个波向：主涌浪沿 flowDir；细波交叉 60°/−60°（单一方向的
    // 细波在水面拉出平行的条纹，两个交叉方向才是「碎」的观感）。
    glm::vec2 dir = b.flowDir;
    if (glm::length(dir) < 1e-4f) dir = glm::vec2(1.0f, 0.0f);
    dir = glm::normalize(dir);
    const glm::vec2 crossA(-dir.y * 0.5f + dir.x * 0.866f,
                            dir.x * 0.5f + dir.y * 0.866f);
    const glm::vec2 crossB(dir.y * 0.5f + dir.x * 0.866f,
                           -dir.x * 0.5f + dir.y * 0.866f);

    const float g = 9.81f;
    // deep-water 色散近似：ω = sqrt(g·k)，k = 2π/λ。
    const float kMain = 6.2831853f / std::max(0.5f, d.wavelength);
    const float wMain = std::sqrt(g * kMain);
    float h = d.amplitude *
              std::sin(dir.x * x * kMain + dir.y * z * kMain - wMain * t);

    if (ripple > 0.0f) {
        // 细波：波长的 1/4 与 1/7，振幅 = 主振幅 × ripple × 0.08/0.05
        // （系数刻意小：细波是「让表面碎掉」，不是第二个浪系）。
        const float kA = kMain * 4.0f;
        const float kB = kMain * 7.0f;
        const float wA = std::sqrt(g * kA);
        const float wB = std::sqrt(g * kB);
        h += d.amplitude * ripple * 0.08f *
             std::sin(crossA.x * x * kA + crossA.y * z * kA - wA * t);
        h += d.amplitude * ripple * 0.05f *
             std::sin(crossB.x * x * kB + crossB.y * z * kB - wB * t);
    }
    return h;
}

void waveNormalAt(const WaterBody& b, float x, float z, float t,
                  float outN[3]) {
    const float e = 0.05f;
    const float hL = waveHeightAt(b, x - e, z, t);
    const float hR = waveHeightAt(b, x + e, z, t);
    const float hD = waveHeightAt(b, x, z - e, t);
    const float hU = waveHeightAt(b, x, z + e, t);
    // 法线 = normalize(−dh/dx, 1, −dh/dz)
    const float dx = (hR - hL) / (2.0f * e);
    const float dz = (hU - hD) / (2.0f * e);
    const float len = std::sqrt(dx * dx + 1.0f + dz * dz);
    outN[0] = -dx / len;
    outN[1] = 1.0f / len;
    outN[2] = -dz / len;
}

// ------------------------------------------------------------ 自检

namespace {

int g_pass = 0, g_fail = 0;

void check(const char* name, bool ok, const char* detail = "") {
    ++(ok ? g_pass : g_fail);
    std::printf("WATER-TEST %s result=%s %s\n", name,
                ok ? "ok" : "fail", detail);
}

} // namespace

int runWaterWavesSelfTest() {
    g_pass = g_fail = 0;

    // ① waves=0 → 逐位 0（deriveWaves 的严格 0 语义原样传导）
    {
        WaterBody b = makeDefault(Kind::Lake);
        b.waves = 0.0f;
        check("calm_zero_everywhere",
              waveHeightAt(b, 0, 0, 0) == 0.0f &&
                  waveHeightAt(b, 10.5f, -7.25f, 13.0f) == 0.0f);
    }
    // ② 有浪时高度有界：|h| ≤ 振幅 × (1 + ripple 系数和)
    {
        WaterBody b = makeDefault(Kind::Sea);   // waves=9.4 → 最汹涌
        const WaveDerived d = deriveWaves(b.waves);
        const float bound = d.amplitude * (1.0f + d.ripple * 0.13f) + 1e-4f;
        bool inBand = true;
        float maxH = 0.0f;
        for (int i = 0; i < 500; ++i) {
            const float h = waveHeightAt(
                b, i * 0.37f, i * -0.71f, i * 0.031f);
            maxH = std::max(maxH, std::fabs(h));
            if (std::fabs(h) > bound) { inBand = false; break; }
        }
        char det[64];
        std::snprintf(det, sizeof det, "maxH=%.3f bound=%.3f", maxH, bound);
        check("height_bounded", inBand, det);
    }
    // ③ 确定性：同 (x,z,t) 两次调用逐位一致
    {
        WaterBody b = makeDefault(Kind::River);
        const float a = waveHeightAt(b, 3.3f, 4.4f, 5.5f);
        const float c = waveHeightAt(b, 3.3f, 4.4f, 5.5f);
        check("deterministic", a == c);
    }
    // ④ t=0 主涌浪的空间周期性：沿流向平移一个主波长，高度相同。
    // ⚠ 必须用 rippleScale=0 隔离细波：细波方向 ±60°、波长 λ/4 与
    //   λ/7，叠加之后**整张波面根本没有 λ 周期**。早期判据拿总高度
    //   直接比，红得莫名其妙；现在断言名里的 main_wave 才名副其实。
    {
        WaterBody b = makeDefault(Kind::Lake);
        b.flowDir = glm::vec2(1.0f, 0.0f);
        b.waves = 5.0f;
        const WaveDerived d = deriveWaves(b.waves);
        const float h0 = waveHeightAt(b, 0.0f, 0.0f, 0.0f, 0.0f);
        const float hL = waveHeightAt(b, d.wavelength, 0.0f, 0.0f, 0.0f);
        check("spatial_period_main_wave",
              std::fabs(h0 - hL) < 1e-4f);
    }
    // ⑤ 法线朝上（n.y > 0.7：任何浪况下水面法线不会翻到朝下）
    {
        WaterBody b = makeDefault(Kind::Sea);
        bool up = true;
        for (int i = 0; i < 200; ++i) {
            float n[3];
            waveNormalAt(b, i * 0.9f, i * 1.3f, i * 0.05f, n);
            if (n[1] < 0.7f) { up = false; break; }
        }
        check("normal_points_up", up);
    }
    // ⑥ 静水法线 = (0,1,0) 逐位
    {
        WaterBody b = makeDefault(Kind::Pond);
        b.waves = 0.0f;
        float n[3];
        waveNormalAt(b, 5.0f, 5.0f, 1.0f, n);
        check("calm_normal_is_up",
              n[0] == 0.0f && n[1] == 1.0f && n[2] == 0.0f);
    }

    // 频谱/光学数据层的自检**并入本套件**（不新增 P2 模块 —— 既有
    // verify_engine_p2.py 硬断言 modules=9，套件总数也仍是 20）。
    const int specFail = waterspec::runWaterSpectrumSelfTest();
    const int floodFail = waterflood::runWaterFloodSelfTest();
    const int splashFail = watersplash::runSplashSelfTest();
    std::printf("WATER-TOTAL pass=%d fail=%d\n", g_pass,
                g_fail + specFail + floodFail + splashFail);
    return (g_fail + specFail + floodFail + splashFail) == 0 ? 0 : 1;
}

} // namespace water
