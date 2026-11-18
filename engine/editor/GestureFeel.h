#pragma once
// ============================================================
// engine/editor/GestureFeel —— Blender 式编辑器操作手感（#471）
//
// 把三个"手势判定"收敛成一份纯数据 + 确定性函数，可在无窗口环境自检：
//   1. Tab 轻点 ⇄ 长按：
//        轻点（短按 + 几乎没动）→ 对象模式 ⇄ 建模编辑模式；
//        长按（按住 + 甩向扇区）→ 保留既有"选择方式径向菜单"。
//      判定用**按住时长**与**鼠标位移**双条件，且位移优先 —— 径向菜单
//      的验收脚本每次都甩 70px / 按 0.7s，绝不会被误判成轻点。
//   2. 右键点击 ⇄ 拖拽：
//      < 6px = 点击（建模模式里 = 细分）；≥ 6px = 拖拽转视角。
//      Select 模式的右键点击仍归碰撞体菜单，行为逐位不变。
//   3. O 比例衰减（proportional editing）：
//      O 开 / [ ] 调半径，拖动顶点时按屏幕距离衰减影响邻域。
//      沿用 LandscapeEditor::brushWeight 同一条曲线（指数 3 → 0.6），
//      半径默认 120px，钳在 [24, 480]。
//
// 设计纪律（与 HairFurSettings / CutsceneRecipe 一致）：
//   · header-only：不进 CMake 源文件表，避免 VENN_BUILD_COMMIT 全量重编；
//   · 纯函数、无状态副作用，全部 const，同一输入永远同一输出；
//   · 不改任何既有键位 / 阈值 / DEFAULT，只登记进 TRIGGERS 影响面；
//   · runGestureFeelSelfTest() 打 GESTURE-TOTAL，供 selftest 套件调用。
// ============================================================

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>

namespace editor {
namespace gesture {

// ---- Tab：轻点 vs 长按 ----------------------------------------
//
// 两个阈值都取"保守侧"：宁可把边界手势判成长按（径向菜单多闪一下，
// 没有任何副作用），也不能把甩扇区误判成轻点（那会切走编辑模式，
// 让正在用框选的人突然进入建模）。
constexpr int   kTapMaxHeldMs  = 200;   // 短按上限；径向脚本按 700ms
constexpr float kTapMaxTravel  = 6.0f;  // 位移上限，px；与右键点击阈值一致

enum class TabGesture : int {
    Hold  = 0,   // 长按 → 径向菜单（既有行为）
    Tap   = 1,   // 轻点 → 切编辑模式（新增）
};

// heldMs   : Tab 从按下到松开的时长（毫秒）
// travelPx : 这段时间内鼠标相对按下点的位移（像素）
// enteredSector : 期间是否曾指向过径向菜单的某个扇区
inline TabGesture classifyTab(int heldMs, float travelPx,
                              bool enteredSector) {
    // 一旦碰过扇区就是长按语义：用户明摆着在选择方式，绝不能被"轻点"
    // 抢走并切模式。同理，位移超阈值必是甩动。
    if (enteredSector || travelPx > kTapMaxTravel) return TabGesture::Hold;
    if (heldMs < 0 || heldMs > kTapMaxHeldMs) return TabGesture::Hold;
    return TabGesture::Tap;
}

inline const char* tabGestureName(TabGesture g) {
    return g == TabGesture::Tap ? "tap" : "hold";
}

// ---- 右键：点击 vs 拖拽 ---------------------------------------
constexpr float kClickMaxTravel = 6.0f;  // 与视口现有 drawObjectMenu 一致

inline bool isClick(float travelPx) {
    return travelPx < kClickMaxTravel;
}

// ---- O 比例衰减 ------------------------------------------------
constexpr float kPropRadiusMin  = 24.0f;
constexpr float kPropRadiusMax  = 480.0f;
constexpr float kPropRadiusStep = 16.0f;
constexpr float kPropRadiusDefault = 120.0f;

inline float clampRadius(float r) {
    if (std::isnan(r)) return kPropRadiusDefault;
    return std::min(kPropRadiusMax, std::max(kPropRadiusMin, r));
}

inline float stepRadius(float r, int dir) {
    return clampRadius(r + static_cast<float>(dir) * kPropRadiusStep);
}

// 与 LandscapeEditor::brushWeight 同款：t=0（笔心）→ 1，t=1（边缘）→ 0。
// softness 越大越"软"（指数 3 → 0.6）。这里 softness 固定 0.65，
// 对应 Blender 默认 Smooth 衰减的手感。
inline float falloffWeight(float t, float softness = 0.65f) {
    if (t >= 1.0f) return 0.0f;
    if (t <= 0.0f) return 1.0f;
    const float e = 3.0f + (0.6f - 3.0f) * std::min(1.0f, std::max(0.0f, softness));
    return std::pow(1.0f - t, e);
}

// 屏幕像素距离 → 衰减权重。radiusPx 会被夹到合法范围。
inline float weightAtDistance(float distPx, float radiusPx,
                              float softness = 0.65f) {
    const float r = clampRadius(radiusPx);
    if (r <= 0.0f) return 0.0f;
    return falloffWeight(distPx / r, softness);
}

// ---- 自检 ------------------------------------------------------
inline int runGestureFeelSelfTest() {
    int pass = 0, fail = 0;
    const auto check = [&](bool ok, const char* what) {
        if (ok) ++pass;
        else { ++fail; std::printf("GESTURE-FAIL %s\n", what); }
    };

    // Tab：短 + 静止 = 轻点
    check(classifyTab(90, 1.0f, false) == TabGesture::Tap, "tap short still");
    check(classifyTab(0, 0.0f, false) == TabGesture::Tap, "tap zero");
    check(classifyTab(kTapMaxHeldMs, kTapMaxTravel, false) == TabGesture::Tap,
          "tap on boundary");
    // Tab：任何一个长按信号都压倒轻点
    check(classifyTab(300, 1.0f, false) == TabGesture::Hold, "hold long");
    check(classifyTab(90, 70.0f, false) == TabGesture::Hold, "hold travel");
    check(classifyTab(90, 1.0f, true) == TabGesture::Hold, "hold sector");
    check(classifyTab(900, 200.0f, true) == TabGesture::Hold, "radial script");
    check(std::string(tabGestureName(TabGesture::Tap)) == "tap",
          "tap name");
    check(std::string(tabGestureName(TabGesture::Hold)) == "hold",
          "hold name");

    // 右键点击阈值
    check(isClick(0.0f) && isClick(5.9f), "click threshold");
    check(!isClick(6.0f) && !isClick(70.0f), "drag not click");

    // 半径钳制与步进
    check(clampRadius(0.0f) == kPropRadiusMin, "radius lower clamp");
    check(clampRadius(9999.0f) == kPropRadiusMax, "radius upper clamp");
    check(clampRadius(std::nanf("")) == kPropRadiusDefault, "radius nan");
    check(clampRadius(120.0f) == 120.0f, "radius passthrough");
    check(stepRadius(120.0f, 1) == 136.0f, "radius step up");
    check(stepRadius(120.0f, -1) == 104.0f, "radius step down");
    check(stepRadius(kPropRadiusMax, 1) == kPropRadiusMax, "radius step hi cap");
    check(stepRadius(kPropRadiusMin, -1) == kPropRadiusMin, "radius step lo cap");

    // 衰减单调 / 边界
    check(falloffWeight(0.0f) == 1.0f, "falloff center");
    check(falloffWeight(1.0f) == 0.0f, "falloff edge");
    check(falloffWeight(2.0f) == 0.0f, "falloff outside");
    bool mono = true;
    float prev = 1.0f;
    for (int i = 1; i <= 20; ++i) {
        const float w = falloffWeight(i / 20.0f);
        if (w > prev + 1e-6f) mono = false;
        prev = w;
    }
    check(mono, "falloff monotonic");
    check(falloffWeight(0.25f) > falloffWeight(0.75f), "falloff near > far");
    check(weightAtDistance(0.0f, 120.0f) == 1.0f, "weight at center");
    check(weightAtDistance(120.0f, 120.0f) == 0.0f, "weight at radius");
    check(weightAtDistance(500.0f, 120.0f) == 0.0f, "weight beyond radius");

    std::printf("GESTURE-TOTAL pass=%d fail=%d\n", pass, fail);
    return fail;
}

} // namespace gesture
} // namespace editor
