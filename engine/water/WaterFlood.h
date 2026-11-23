#pragma once
// ============================================================
// water/WaterFlood —— 全域水位（absolute water level）+ 深度差裁剪的数据层
//
// ------------------------------------------------------------
// 它要解决的是什么
// ------------------------------------------------------------
// 旧水体是"圈出来的湖"：先选圆形/矩形 footprint，再在这个范围里生成
// 网格。岸线是**画出来的**，不是地形决定的 —— 于是浅滩、岛屿、多个
// 洼地都得手工描形状，而且近岸水深只能按 footprint 解析估算。
//
// 全域水位把这个关系反过来：
//
//     水位是一个绝对高度 Z；放一张覆盖目标区域的大平面固定在这个 Z 上；
//     地形低于 Z 的像素有水，高于或贴近 Z 的像素没有水。
//
// 判定不需要任何"湖的轮廓"，逐像素用**真实场景深度**即可：
//
//     SceneDepth − PixelDepth = 视线方向水深 D
//     h = D · |viewDir.z|      = 垂直水深（斜视修正）
//     WaterMask = saturate((h − minDepth) / shoreFade)
//     h < minDepth             → discard（消掉平地那层薄水膜）
//
// ------------------------------------------------------------
// 本引擎比 UE 材质图更直接的一点
// ------------------------------------------------------------
// UE 材质里只能拿到深度值，所以要把 D 乘 |viewDir.z| 才能换算成垂直
// 水深。本通道（见 WaterPass.h 文件头）本来就采 sceneDepth 并用
// `invViewProj` **重建了场景世界坐标** `sceneW`，于是垂直水深直接就是
//
//     h = waterLevel − sceneW.z
//
// 不需要斜视修正，也不受视角拉伸影响。`verticalDepthFromView()` 仍然
// 提供，是为了把 UE 那条公式钉成可自检的对照（以及给没有 invViewProj
// 的其它通道复用），不是水面片元的实际算法。
//
// ------------------------------------------------------------
// 默认关闭
// ------------------------------------------------------------
// `WaterBody::floodEnabled` 默认 false。关的时候 UBO / 网格 / 着色路径
// 与改动前**逐位一致**，老场景不需要迁移、既有 196 例回归不受影响。
// 模式开关编码在 `WaterUboGpu::camera.z` 的符号上（见 WaterPass.cpp），
// 因此 UBO 保持 144 B、`static_assert` 与既有静态判据一字不动。
// ============================================================

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace waterflood {

// WaterMask 的过渡宽度（米）。UE 材质图里的 ShoreFade。
constexpr float kDefaultShoreFade = 0.35f;
constexpr float kShoreFadeMin = 0.02f;
constexpr float kShoreFadeMax = 4.0f;

// 低于这个垂直水深就彻底不渲染（米）。用户点名的 "5cm → discard"，
// 目的是别在平地上留一层薄薄的水膜。
constexpr float kDefaultMinDepth = 0.05f;
constexpr float kMinDepthMax = 0.5f;

// 全域平面的覆盖半宽（米）。用户提醒"大平面有 overdraw，范围圈到洼地
// 附近即可，别铺满整张地图"，所以这是可调参数而不是无限大平面。
constexpr float kDefaultCoverage = 96.0f;
constexpr float kCoverageMin = 8.0f;
constexpr float kCoverageMax = 256.0f;

inline float clampShoreFade(float v) {
    return std::clamp(v, kShoreFadeMin, kShoreFadeMax);
}
inline float clampMinDepth(float v) {
    return std::clamp(v, 0.0f, kMinDepthMax);
}
inline float clampCoverage(float v) {
    return std::clamp(v, kCoverageMin, kCoverageMax);
}

// 垂直水深。地形高于水位 → 0（没有水），不是负数。
inline float verticalDepth(float waterLevel, float terrainZ) {
    return std::max(waterLevel - terrainZ, 0.0f);
}

// UE 材质图的斜视修正：视线方向水深 × 视角方向的 Z 分量。
// 正视（viewDirZ=1）时两者相等；斜着看 D 被拉长，乘回去才是垂直水深。
inline float verticalDepthFromView(float viewDepth, float viewDirZ) {
    return std::max(viewDepth * std::fabs(viewDirZ), 0.0f);
}

// WaterMask：接到片元输出的 alpha（本通道开了 SRC_ALPHA 混合）。
// 与 GLSL `vennFloodMask()` **逐项一致**，改动必须两边同步。
inline float floodMask(float vDepth, float shoreFade, float minDepth) {
    if (vDepth < minDepth) return 0.0f;
    const float fade = std::max(shoreFade, 1e-4f);
    return std::clamp((vDepth - minDepth) / fade, 0.0f, 1.0f);
}

// ------------------------------------------------------------
// 自检：**并入** water::runWaterWavesSelfTest()（P2 的 WATER 模块）。
// 输出行刻意叫 FLOOD-SUMMARY 而不是 FLOOD-TOTAL ——
// verify_engine_p2.py B/⑤ 硬断言 p2 输出恰好 10 行 `^[A-Z0-9]+-TOTAL`。
// ------------------------------------------------------------
inline int runWaterFloodSelfTest() {
    int pass = 0, fail = 0;
    const auto check = [&](const char* name, bool ok) {
        if (ok) { ++pass; }
        else { ++fail; std::printf("FLOOD-FAIL %s\n", name); }
    };

    // ① 绝对水位：地形低于水位才有水；高于水位夹到 0
    check("terrain below level has depth",
          std::fabs(verticalDepth(3.55f, 1.45f) - 2.10f) < 1e-5f);
    check("terrain above level is dry",
          verticalDepth(3.55f, 4.80f) == 0.0f);
    check("terrain exactly at level is dry",
          verticalDepth(3.55f, 3.55f) == 0.0f);

    // ② 消水膜：D < 5cm → 0；阈值边界本身也是 0
    const float fade = kDefaultShoreFade;
    const float mind = kDefaultMinDepth;
    check("no film on flat ground",
          floodMask(0.0f, fade, mind) == 0.0f);
    check("below minDepth is discarded",
          floodMask(0.049f, fade, mind) == 0.0f);
    check("minDepth boundary is still dry",
          floodMask(mind, fade, mind) == 0.0f);

    // ③ Saturate(D / ShoreFade)：过渡带单调、到顶夹 1
    check("full mask at minDepth+shoreFade",
          floodMask(mind + fade, fade, mind) == 1.0f);
    check("full mask clamped in deep basin",
          floodMask(12.0f, fade, mind) == 1.0f);
    bool mono = true;
    float prev = -1.0f;
    for (int i = 0; i <= 40; ++i) {
        const float m = floodMask(i * 0.02f, fade, mind);
        if (m < prev || m < 0.0f || m > 1.0f) { mono = false; break; }
        prev = m;
    }
    check("mask monotonically increases and stays in [0,1]", mono);
    check("narrower shoreFade reaches full mask sooner",
          floodMask(0.10f, 0.02f, mind) >
          floodMask(0.10f, 0.90f, mind));

    // ④ 斜视修正（UE 材质图那条公式的对照）
    check("view depth equals vertical depth when looking straight down",
          std::fabs(verticalDepthFromView(2.0f, 1.0f) - 2.0f) < 1e-6f);
    check("grazing view shortens vertical depth",
          std::fabs(verticalDepthFromView(2.0f, 0.70710678f) -
                    std::sqrt(2.0f)) < 1e-5f);
    check("negative view dir is clamped",
          verticalDepthFromView(-3.0f, 0.5f) == 0.0f);

    // ⑤ 参数夹取：面板拖到极端也不会让 shader 除零 / 出现负宽度
    check("shoreFade clamped", clampShoreFade(-9.0f) == kShoreFadeMin &&
          clampShoreFade(99.0f) == kShoreFadeMax);
    check("minDepth clamped", clampMinDepth(-1.0f) == 0.0f &&
          clampMinDepth(99.0f) == kMinDepthMax);
    check("coverage clamped", clampCoverage(0.0f) == kCoverageMin &&
          clampCoverage(9999.0f) == kCoverageMax);

    // ⑥ 多水位：同一个地形点在不同绝对水位下得到不同水深
    //    （山上湖 + 山下塘 = 两张平面，各自一个 level）
    const float ground = 2.0f;
    check("two absolute levels are independent",
          verticalDepth(7.0f, ground) > verticalDepth(4.0f, ground) &&
          verticalDepth(4.0f, ground) > verticalDepth(1.0f, ground));

    std::printf("FLOOD-SUMMARY pass=%d fail=%d\n", pass, fail);
    return fail;
}

} // namespace waterflood
