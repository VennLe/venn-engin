#pragma once
// ============================================================
// core/Dpi —— 逻辑像素 / 物理像素的单一换算口径（P0 2026-11-17）
//
// 为什么是 header-only：改 CMakeLists 会把 VENN_BUILD_COMMIT 这个全局宏
//   重新注入所有编译单元，触发 416 步全量重编（见优化方案 §3.11）。
//   这里只有几个 inline 函数，放头文件零构建成本。
//
// ⚠⚠ 默认值 1.0，**默认不改变进程的 DPI awareness**。
//   196 例回归的锚点、截图、点击坐标全部按「DPI unaware / 100%」标定；
//   一旦默认声明 per-monitor aware，客户区与日志坐标会整体偏 2×，
//   一次打断整轮回归。所以归一能力做成 **显式 opt-in**：
//     --dpi-aware            声明 per-monitor aware v2
//     --dpi-aware + GLFW    由 glfwGetWindowContentScale 自动取 scale
//     --dpi-scale <float>   显式覆盖（自动化 / 无 GLFW scale 的环境）
//   等 A2 把锚点从绝对像素换成稳定 ID 后，再把默认值切到系统实测值。
//
// 为什么**不**调用 ImGui::GetStyle().ScaleAllSizes(scale)：
//   ImGui_ImplGlfw_NewFrame() 已经把 io.DisplaySize 设成逻辑窗口尺寸、
//   io.DisplayFramebufferScale 设成 (fbW/w, fbH/h)。整个 draw list 在渲染
//   时由后端统一乘一次 scale；再手工 ScaleAllSizes 会双重放大。
//   同理，SplitLayout.cpp 里那 20+ 个硬编码像素常量**一个都不用改** ——
//   它们本来就是逻辑像素，这正是选标准 DPI 路径的收益。
//
// 唯一需要按 scale 重建的是**字体图集**：图集按 base*scale 光栅化，再由
// FontGlobalScale = userScale / scale 把逻辑字号拉回 base，物理字形才是
// base*scale 的真实像素密度，HiDPI 下不糊。scale=1 时逐位等于改动前。
// ============================================================

#include <algorithm>

namespace core {

constexpr float kDpiScaleMin = 0.5f;
constexpr float kDpiScaleMax = 4.0f;

// 只在主线程读写：main() 解析 argv 后设置，ImGuiManager 每帧读。
inline float& dpiScaleStorage() {
    static float s = 1.0f;
    return s;
}
inline bool& dpiAutoDetectStorage() {
    static bool b = false;
    return b;
}

inline float dpiScale() { return dpiScaleStorage(); }
inline bool dpiAutoDetect() { return dpiAutoDetectStorage(); }

inline void setDpiScale(float s) {
    if (!(s > 0.0f)) s = 1.0f;   // NaN / 0 / 负一律回默认
    dpiScaleStorage() = std::clamp(s, kDpiScaleMin, kDpiScaleMax);
}
inline void setDpiAutoDetect(bool b) { dpiAutoDetectStorage() = b; }

inline float toPhysical(float logicalPx) { return logicalPx * dpiScale(); }
inline float toLogical(float physicalPx) { return physicalPx / dpiScale(); }

} // namespace core
