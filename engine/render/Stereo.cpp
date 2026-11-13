#include "render/Stereo.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace render {
namespace {

int g_pass = 0;

int check(bool ok, const char* name, int& failures) {
    if (ok) {
        ++g_pass;
    } else {
        ++failures;
        std::printf("  [FAIL] %s\n", name);
    }
    return ok ? 0 : 1;
}

}  // namespace

const char* stereoLayoutName(StereoLayout l) {
    switch (l) {
        case StereoLayout::TopBottom: return "TopBottom";
        case StereoLayout::Multiview: return "Multiview";
        default:                     return "SideBySide";
    }
}

bool EyeFov::valid() const {
    return left < right && bottom < top &&
           std::isfinite(left) && std::isfinite(right) &&
           std::isfinite(bottom) && std::isfinite(top);
}

bool StereoConfig::valid() const {
    return ipd > 0.0f && nearPlane > 0.0f && farPlane > nearPlane &&
           width > 0 && height > 0;
}

EyeFov symmetricFov(float tanHalfFovY, float aspect) {
    EyeFov f;
    const float t = std::fabs(tanHalfFovY);
    f.top = t;
    f.bottom = -t;
    f.right = t * (aspect > 0.0f ? aspect : 1.0f);
    f.left = -f.right;
    return f;
}

glm::vec3 eyePositionFor(const StereoHeadPose& head, StereoEye eye, float ipd) {
    const glm::vec3 right = head.orientation * glm::vec3(1.0f, 0.0f, 0.0f);
    const float side = (eye == StereoEye::Left) ? -0.5f : 0.5f;
    return head.position + right * (side * ipd);
}

bool perspectiveForFov(const EyeFov& fov, float nearPlane, float farPlane,
                       glm::mat4& out) {
    if (!fov.valid() || !(nearPlane > 0.0f) || !(farPlane > nearPlane))
        return false;
    const float n = nearPlane, f = farPlane;
    const float L = fov.left * n, R = fov.right * n;
    const float B = fov.bottom * n, T = fov.top * n;

    // 列主序；Vulkan 右手 / 深度 [0,1] / w = -z。
    glm::mat4 m(0.0f);
    m[0][0] = 2.0f * n / (R - L);
    m[1][1] = 2.0f * n / (T - B);
    m[2][0] = (R + L) / (R - L);
    m[2][1] = (T + B) / (T - B);
    m[2][2] = f / (n - f);
    m[2][3] = -1.0f;
    m[3][2] = (f * n) / (n - f);
    out = m;
    return true;
}

glm::mat4 viewForEye(const StereoHeadPose& head, StereoEye eye, float ipd) {
    const glm::vec3 p = eyePositionFor(head, eye, ipd);
    const glm::mat3 R = glm::mat3_cast(head.orientation);
    const glm::mat3 Rt = glm::transpose(R);
    glm::mat4 view(1.0f);
    // 手工拼 3x3 旋转，避免额外引入 matrix_inverse 扩展头。
    for (int c = 0; c < 3; ++c)
        for (int r = 0; r < 3; ++r)
            view[c][r] = Rt[c][r];
    view[3] = glm::vec4(-(Rt * p), 1.0f);
    return view;
}

ViewportRect viewportForEye(const StereoConfig& cfg, StereoEye eye) {
    ViewportRect v;
    const int w = static_cast<int>(cfg.width);
    const int h = static_cast<int>(cfg.height);
    if (cfg.layout == StereoLayout::Multiview) {
        v = {0, 0, w, h};
        return v;
    }
    if (cfg.layout == StereoLayout::TopBottom) {
        const int half = h / 2;
        v.w = w;
        v.h = (eye == StereoEye::Left) ? half : h - half;
        v.y = (eye == StereoEye::Left) ? 0 : half;
        return v;
    }
    const int half = w / 2;
    v.h = h;
    v.w = (eye == StereoEye::Left) ? half : w - half;
    v.x = (eye == StereoEye::Left) ? 0 : half;
    return v;
}

int viewIndexToEye(int viewIndex, int viewCount) {
    if (viewCount != 2 || viewIndex < 0 || viewIndex >= viewCount) return -1;
    return viewIndex;   // 0 = Left, 1 = Right
}

int eyeToViewIndex(StereoEye eye) {
    return eye == StereoEye::Right ? 1 : 0;
}

bool buildStereoFrame(const StereoConfig& cfg, const StereoHeadPose& head,
                      const EyeFov& fovLeft, const EyeFov& fovRight,
                      StereoFrame& out) {
    if (!cfg.valid() || !fovLeft.valid() || !fovRight.valid()) return false;

    StereoFrame f;
    const StereoEye eyes[2] = {StereoEye::Left, StereoEye::Right};
    const EyeFov fovs[2] = {fovLeft, fovRight};
    StereoEyeView* dst[2] = {&f.left, &f.right};
    for (int i = 0; i < 2; ++i) {
        StereoEyeView& v = *dst[i];
        v.eye = eyes[i];
        v.eyePosition = eyePositionFor(head, eyes[i], cfg.ipd);
        v.view = viewForEye(head, eyes[i], cfg.ipd);
        if (!perspectiveForFov(fovs[i], cfg.nearPlane, cfg.farPlane,
                               v.projection))
            return false;
        v.viewport = viewportForEye(cfg, eyes[i]);
        v.viewIndex = eyeToViewIndex(eyes[i]);
    }
    out = f;
    return true;
}

glm::vec3 xrPositionToEngine(const glm::vec3& p) {
    return glm::vec3(p.x, -p.z, p.y);
}

glm::quat xrOrientationToEngine(const glm::quat& q) {
    // 绕 X 轴 +90° 的四元数：w=cos45°, x=sin45°。
    constexpr float kS = 0.7071067811865476f;
    const glm::quat qx(kS, kS, 0.0f, 0.0f);
    return glm::normalize(qx * q * glm::conjugate(qx));
}

glm::vec3 enginePositionToXr(const glm::vec3& p) {
    return glm::vec3(p.x, p.z, -p.y);
}

int runStereoSelfTest() {
    int failures = 0;
    g_pass = 0;
    std::printf("STEREO selftest\n");

    StereoConfig cfg;
    cfg.ipd = 0.064f;
    cfg.nearPlane = 0.1f;
    cfg.farPlane = 100.0f;
    cfg.width = 1920;
    cfg.height = 1080;
    StereoHeadPose head;
    head.position = glm::vec3(1.0f, 2.0f, 3.0f);

    // ① IPD 沿头部局部右轴；歪头 90° 后仍沿局部轴而不是世界 X。
    const glm::vec3 l0 = eyePositionFor(head, StereoEye::Left, cfg.ipd);
    const glm::vec3 r0 = eyePositionFor(head, StereoEye::Right, cfg.ipd);
    check(std::fabs(glm::length(r0 - l0) - cfg.ipd) < 1.0e-6f,
          "eye separation equals IPD", failures);
    check(std::fabs((l0.x + r0.x) * 0.5f - head.position.x) < 1.0e-6f &&
          std::fabs((l0.y + r0.y) * 0.5f - head.position.y) < 1.0e-6f,
          "eye midpoint is head position", failures);
    const glm::quat yaw90 = glm::angleAxis(
        3.14159265358979323846f * 0.5f, glm::vec3(0.0f, 1.0f, 0.0f));
    head.orientation = yaw90;
    const glm::vec3 l1 = eyePositionFor(head, StereoEye::Left, cfg.ipd);
    const glm::vec3 r1 = eyePositionFor(head, StereoEye::Right, cfg.ipd);
    check(std::fabs(r1.z - l1.z) > 0.06f,
          "IPD follows head local right axis after yaw", failures);
    head.orientation = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);

    // ② 对称投影无水平偏斜；非对称投影左右反号。
    const EyeFov sym = symmetricFov(1.0f, 16.0f / 9.0f);
    glm::mat4 p;
    check(perspectiveForFov(sym, 0.1f, 100.0f, p) &&
              std::fabs(p[2][0]) < 1.0e-6f &&
              std::fabs(p[2][3] + 1.0f) < 1.0e-6f,
          "symmetric frustum has no horizontal skew, w = -z", failures);
    check(std::fabs(p[0][0] - 2.0f * 0.1f /
                          ((sym.right - sym.left) * 0.1f)) < 1.0e-5f,
          "frustum X scale matches tan-half-angle", failures);
    EyeFov skewedL = sym; skewedL.left -= 0.2f;
    EyeFov skewedR = sym; skewedR.right += 0.2f;
    glm::mat4 pl, pr;
    perspectiveForFov(skewedL, 0.1f, 100.0f, pl);
    perspectiveForFov(skewedR, 0.1f, 100.0f, pr);
    check(pl[2][0] < 0.0f && pr[2][0] > 0.0f,
          "off-axis eyes skew in opposite directions", failures);
    glm::mat4 untouched(1.0f);
    check(!perspectiveForFov(sym, 0.0f, 100.0f, untouched) &&
          !perspectiveForFov(sym, 10.0f, 5.0f, untouched) &&
          !perspectiveForFov(EyeFov{1, -1, -1, 1}, 0.1f, 100.0f, untouched),
          "invalid near/far/fov rejected", failures);

    // ③ view 矩阵把眼睛位置映到原点。
    const glm::mat4 vl = viewForEye(head, StereoEye::Left, cfg.ipd);
    const glm::vec4 origin = vl * glm::vec4(l0, 1.0f);
    check(glm::length(glm::vec3(origin)) < 1.0e-5f,
          "view matrix maps eye position to origin", failures);

    // ④ viewport：两半不重叠、恰好铺满；multiview 两眼全屏。
    for (StereoLayout layout : {StereoLayout::SideBySide,
                                StereoLayout::TopBottom}) {
        cfg.layout = layout;
        const ViewportRect a = viewportForEye(cfg, StereoEye::Left);
        const ViewportRect b = viewportForEye(cfg, StereoEye::Right);
        const bool disjoint = (layout == StereoLayout::SideBySide)
                                  ? (a.x + a.w == b.x)
                                  : (a.y + a.h == b.y);
        const bool full = (layout == StereoLayout::SideBySide)
                              ? (b.x + b.w == static_cast<int>(cfg.width))
                              : (b.y + b.h == static_cast<int>(cfg.height));
        check(disjoint && full && a.w > 0 && a.h > 0 && b.w > 0 && b.h > 0,
              "stereo viewports tile the surface exactly", failures);
    }
    cfg.layout = StereoLayout::Multiview;
    const ViewportRect mv = viewportForEye(cfg, StereoEye::Right);
    check(mv.x == 0 && mv.y == 0 && mv.w == 1920 && mv.h == 1080,
          "multiview uses full viewport for both eyes", failures);

    // ⑤ view index 契约：只认 2-view，越界返回 -1。
    check(viewIndexToEye(0, 2) == 0 && viewIndexToEye(1, 2) == 1 &&
              viewIndexToEye(2, 2) == -1 && viewIndexToEye(0, 1) == -1 &&
              viewIndexToEye(-1, 2) == -1 &&
              eyeToViewIndex(StereoEye::Left) == 0 &&
              eyeToViewIndex(StereoEye::Right) == 1,
          "view index <-> eye mapping is strict", failures);

    // ⑥ buildStereoFrame 组装与非法配置。
    StereoFrame frame;
    check(buildStereoFrame(cfg, head, sym, sym, frame) &&
              frame.left.viewIndex == 0 && frame.right.viewIndex == 1 &&
              frame.left.eyePosition.x < frame.right.eyePosition.x,
          "buildStereoFrame assembles ordered eye views", failures);
    StereoConfig bad = cfg; bad.ipd = 0.0f;
    check(!buildStereoFrame(bad, head, sym, sym, frame),
          "invalid stereo config rejected", failures);
    const StereoFrame f2 = frame;
    StereoFrame f3;
    buildStereoFrame(cfg, head, sym, sym, f3);
    bool same = true;
    for (int c = 0; c < 4; ++c)
        for (int r = 0; r < 4; ++r)
            same = same && f2.left.view[c][r] == f3.left.view[c][r] &&
                   f2.right.projection[c][r] == f3.right.projection[c][r];
    check(same, "stereo frame build is bit-deterministic", failures);

    // ⑦ OpenXR Y-up → 引擎 Z-up 轴变换与往返。
    const glm::vec3 upXr(0.0f, 1.0f, 0.0f);
    const glm::vec3 upEng = xrPositionToEngine(upXr);
    check(std::fabs(upEng.z - 1.0f) < 1.0e-6f &&
          std::fabs(upEng.y) < 1.0e-6f,
          "XR up maps to engine +Z", failures);
    for (glm::vec3 v : {glm::vec3(1, 2, 3), glm::vec3(-4, 0.5f, 7)}) {
        const glm::vec3 back = enginePositionToXr(xrPositionToEngine(v));
        check(glm::length(back - v) < 1.0e-5f,
              "XR position conversion roundtrip", failures);
    }
    const glm::quat qr = xrOrientationToEngine(
        glm::angleAxis(0.7f, glm::vec3(0, 1, 0)));
    const glm::vec3 rotated = qr * glm::vec3(1, 0, 0);
    check(std::isfinite(rotated.x) && std::isfinite(rotated.y) &&
              std::isfinite(rotated.z) &&
              std::fabs(glm::length(rotated) - 1.0f) < 1.0e-5f,
          "XR orientation conversion stays a unit rotation", failures);

    std::printf("STEREO-TOTAL pass=%d fail=%d\n", g_pass, failures);
    return failures;
}

}  // namespace render
