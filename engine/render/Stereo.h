#pragma once
// ============================================================
// render/Stereo —— 立体渲染 / multiview 的**几何契约层**（成熟度审视 P3）
//
// ------------------------------------------------------------
// 它补的是什么洞
// ------------------------------------------------------------
// 审计 §4 P3「VR / multiview / OpenXR」：库里 `OpenXR` 只在审计文档
// 出现，`multiview` 只在阴影相关文件里被顺带提过。引擎现在只有一个
// 单目 `CameraComponent`，要接 VR 得在 Renderer 里各处现算「左眼偏移
// 多少、投影怎么偏、viewport 切哪一半」—— 这类常数最容易写反，且
// 写反了在单目截图里**完全看不出来**。本模块把这几件事收成可自检的
// 纯函数，让「接 runtime」变成一个填参调用，而不是再抄一遍矩阵。
//
// ------------------------------------------------------------
// 边界（不撒谎）
// ------------------------------------------------------------
// 本轮交付**立体几何 + 视图/viewport 分配 + XR 坐标契约**。真正的
// OpenXR runtime 接入（session / swapchain / 双目 renderpass / 预测
// 显示时间 / `VK_KHR_multiview` 设备特性与管线）不在本轮，交付文档
// §5 明确顺延。全部函数 opt-in：不调用时单目路径逐位不变。
//
// 坐标口径
// ------------------------------------------------------------
// · 头部姿态用右手系，局部 +X = 右，局部 +Y = 上，局部 -Z = 前。
// · IPD 沿**头部局部 +X** 施加，不沿世界 X —— 歪头时两眼仍在同一
//   条水平线上，这是 VR 里最典型的「写反了会晕」的坑。
// · 投影矩阵为 Vulkan 约定（右手、深度 [0,1]、w = -z）。
// · fov 用四边切线值（tan half-angle），左/下通常为负 —— 这样能直接
//   表达 HMD 的非对称视锥，不需要额外的 centerShift 参数。
// ============================================================

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <cstdint>
#include <string>

namespace render {

enum class StereoEye : int { Left = 0, Right = 1 };
enum class StereoLayout : int {
    SideBySide = 0,  // 单 texture 左右各半，兼容最老的 VR 中间层
    TopBottom = 1,
    Multiview = 2,   // 两眼各一个 view index，viewport 相同
};

const char* stereoLayoutName(StereoLayout l);

// 四边切线值。left < right、bottom < top 是唯一硬约束。
struct EyeFov {
    float left = -1.0f;
    float right = 1.0f;
    float bottom = -1.0f;
    float top = 1.0f;

    bool valid() const;
};

struct StereoHeadPose {
    glm::vec3 position{0.0f};
    glm::quat orientation{1.0f, 0.0f, 0.0f, 0.0f};
};

struct StereoConfig {
    float ipd = 0.064f;    // 瞳距（米）
    float nearPlane = 0.05f;
    float farPlane = 1000.0f;
    StereoLayout layout = StereoLayout::SideBySide;
    uint32_t width = 1920;
    uint32_t height = 1080;

    bool valid() const;
};

struct ViewportRect {
    int x = 0, y = 0, w = 0, h = 0;
};

struct StereoEyeView {
    StereoEye eye = StereoEye::Left;
    glm::vec3 eyePosition{0.0f};
    glm::mat4 view{1.0f};
    glm::mat4 projection{1.0f};
    ViewportRect viewport;
    int viewIndex = 0;   // 供 VK_KHR_multiview 的 view index 使用
};

struct StereoFrame {
    StereoEyeView left;
    StereoEyeView right;
};

EyeFov symmetricFov(float tanHalfFovY, float aspect);

// 眼睛的世界位置：head + 局部右轴 × (±ipd/2)。
glm::vec3 eyePositionFor(const StereoHeadPose& head, StereoEye eye, float ipd);

// off-axis 透视投影。near/far 非法时返回 false 且不写 out。
bool perspectiveForFov(const EyeFov& fov, float nearPlane, float farPlane,
                       glm::mat4& out);
glm::mat4 viewForEye(const StereoHeadPose& head, StereoEye eye, float ipd);

ViewportRect viewportForEye(const StereoConfig& cfg, StereoEye eye);

// multiview 的 view index → 眼。`viewCount != 2` 或越界返回 -1，
// 让调用方没法"悄悄把第 3 个 view 当成左眼"。
int viewIndexToEye(int viewIndex, int viewCount);
int eyeToViewIndex(StereoEye eye);

bool buildStereoFrame(const StereoConfig& cfg, const StereoHeadPose& head,
                      const EyeFov& fovLeft, const EyeFov& fovRight,
                      StereoFrame& out);

// ------------------------------------------------------------
// OpenXR(Y-up, 右手) → 引擎(Z-up, 右手) 的坐标契约
// ------------------------------------------------------------
// 绕 X 轴 +90°：(x, y, z)_XR → (x, -z, y)_Engine。
// 姿态用同一个旋转做共轭qx·q·qx⁻¹，保证"位置与朝向同一套约定"。
glm::vec3 xrPositionToEngine(const glm::vec3& p);
glm::quat xrOrientationToEngine(const glm::quat& q);
glm::vec3 enginePositionToXr(const glm::vec3& p);

int runStereoSelfTest();

}  // namespace render
