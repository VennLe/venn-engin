// assetio/RetargetMath.cpp —— 世界增量重定向的唯一数学实现。
// 设计说明与公式见头文件；`Ingest.cpp::adoptUeClips` 与运行时
// `animation::RetargetNode` 都走这里的 `retargetFrame`。

#include "assetio/RetargetMath.h"

#include <glm/gtc/quaternion.hpp>

#include <algorithm>

namespace assetio {

namespace {

bool consistent(const RetargetFrame& f) {
    const std::size_t ns = f.srcParent.size();
    const std::size_t nt = f.dstParent.size();
    if (f.srcRestLocal.size() != ns || f.srcLocal.size() != ns) return false;
    if (f.dstRestLocal.size() != nt || f.dstToSrc.size() != nt) return false;
    if (!f.dstStabilizer.empty() && f.dstStabilizer.size() != nt) return false;
    return true;
}

} // namespace

std::vector<glm::quat> worldRotations(const std::vector<int>& parent,
                                      const std::vector<glm::quat>& local) {
    const std::size_t n = std::min(parent.size(), local.size());
    std::vector<glm::quat> world(n, glm::quat(1.0f, 0.0f, 0.0f, 0.0f));
    // 与 Ingest.cpp 对 UE restPose 的处理逐字一致：不假设父先于子，
    // 反复扫到没有进展为止。restPose 实测「父在子后的条目: 0」，
    // 但容错留着 —— BoneMap 可以让用户改骨表顺序。
    std::vector<char> done(n, 0);
    std::size_t left = n;
    while (left > 0) {
        bool progress = false;
        for (std::size_t i = 0; i < n; ++i) {
            if (done[i]) continue;
            const int p = parent[i];
            if (p >= 0 && (static_cast<std::size_t>(p) >= n ||
                           !done[static_cast<std::size_t>(p)]))
                continue;
            world[i] = (p < 0)
                ? local[i]
                : world[static_cast<std::size_t>(p)] * local[i];
            done[i] = 1;
            --left;
            progress = true;
        }
        if (!progress) break;   // 有环：剩下的保持单位阵，不死循环
    }
    return world;
}

RetargetResult retargetFrame(const RetargetFrame& f) {
    RetargetResult r;
    if (!consistent(f)) return r;

    const std::size_t ns = f.srcParent.size();
    const std::size_t nt = f.dstParent.size();
    r.local.assign(nt, glm::quat(1.0f, 0.0f, 0.0f, 0.0f));
    r.valid.assign(nt, 0);

    // ---- 源侧：rest 与当前帧的世界旋转 ----
    const std::vector<glm::quat> srcRestW =
        worldRotations(f.srcParent, f.srcRestLocal);
    const std::vector<glm::quat> srcW =
        worldRotations(f.srcParent, f.srcLocal);

    // ---- 目标侧：rest 世界旋转 ----
    const std::vector<glm::quat> dstRestW =
        worldRotations(f.dstParent, f.dstRestLocal);

    const glm::quat cInv = glm::inverse(f.bridge);

    // ---- 目标世界旋转 = C·(W_src·W_src_rest⁻¹)·C⁻¹ · W_dst_rest ----
    std::vector<glm::quat> dstW(nt, glm::quat(1.0f, 0.0f, 0.0f, 0.0f));
    for (std::size_t i = 0; i < nt; ++i) {
        const int u = f.dstToSrc[i];
        const bool stab = !f.dstStabilizer.empty() &&
                          f.dstStabilizer[i] != 0;
        if (u < 0 || static_cast<std::size_t>(u) >= ns || stab) {
            // 未映射骨 / 稳定骨：世界旋转恒等于目标 rest。
            // 稳定骨靠下面的「父链反解」拿到一个抵消父骨旋转的局部 R，
            // 于是 FK 之后世界旋转仍恒为 rest —— 与 Ingest 的
            // stabilizer 分支同一套数学。
            dstW[i] = dstRestW[i];
            continue;
        }
        const glm::quat D = srcW[static_cast<std::size_t>(u)] *
                            glm::inverse(srcRestW[static_cast<std::size_t>(u)]);
        const glm::quat Dz = f.bridge * D * cInv;
        dstW[i] = Dz * dstRestW[i];
    }

    // ---- 反解局部 R：r(i) = W(parent)⁻¹ · W(i) ----
    for (std::size_t i = 0; i < nt; ++i) {
        const int u = f.dstToSrc[i];
        const bool stab = !f.dstStabilizer.empty() &&
                          f.dstStabilizer[i] != 0;
        if (u < 0 && !stab) continue;   // 没映射：调用方用 rest 回落
        const int p = f.dstParent[i];
        const glm::quat q =
            (p >= 0 && static_cast<std::size_t>(p) < nt)
                ? glm::inverse(dstW[static_cast<std::size_t>(p)]) * dstW[i]
                : dstW[i];
        r.local[i] = glm::normalize(q);
        r.valid[i] = 1;
    }
    return r;
}

glm::quat yUpToZUpBridge() {
    return glm::angleAxis(1.57079637f, glm::vec3(1.0f, 0.0f, 0.0f));
}

glm::vec3 bridgeVector(const glm::quat& c, const glm::vec3& v) {
    // qC 绕 X +90° 作用向量：(x,y,z) → (x,-z,y)。
    // 用四元数旋转而不是手写 swap，是为了让「改了桥接角度」这件事
    // 在 R 与 T 两边自动一致 —— 手写 swap 时改 R 忘改 T 是历史坑。
    return c * v;
}

glm::vec3 retargetTranslation(const glm::vec3& trackT,
                              const glm::vec3& srcRestT,
                              const glm::vec3& dstRestT,
                              float heightScale,
                              const glm::quat& bridge) {
    return dstRestT + bridgeVector(bridge, trackT - srcRestT) * heightScale;
}

} // namespace assetio
