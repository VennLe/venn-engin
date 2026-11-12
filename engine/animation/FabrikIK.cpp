// animation/FabrikIK.cpp —— P2 多骨链 IK。算法与坐标约定见头文件。

#include "animation/FabrikIK.h"

#include "assets/Skeleton.h"

#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>

namespace animation {

namespace {
constexpr float kEps = 1.0e-6f;

// 链方向退化（两段共线且长度 0）时给一个稳定的备用轴，绝不 normalize
// 零向量 —— 那会产出 NaN，画面上是整条腿消失而日志一行错都没有。
glm::vec3 safeDir(const glm::vec3& v, const glm::vec3& fallback) {
    const float len = glm::length(v);
    if (len > kEps) return v / len;
    const float fl = glm::length(fallback);
    if (fl > kEps) return fallback / fl;
    return glm::vec3(1.0f, 0.0f, 0.0f);
}

glm::quat rotationOf(const glm::mat4& m) {
    return glm::normalize(glm::quat_cast(glm::mat3(m)));
}

// 从单位向量 a 转到 b 的最短弧四元数。用手写而不是 glm::rotation 是为了
// 不引入 GLM_GTX 实验扩展（那需要 GLM_ENABLE_EXPERIMENTAL 且各版本行为
// 有差）；反平行情形必须显式给一根垂直轴，否则 cross 是零向量 → NaN。
glm::quat arcQuat(const glm::vec3& a, const glm::vec3& b) {
    const float d = glm::dot(a, b);
    if (d > 1.0f - kEps) return glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
    if (d < -1.0f + kEps) {
        glm::vec3 axis = glm::cross(glm::vec3(1.0f, 0.0f, 0.0f), a);
        if (glm::length(axis) <= kEps)
            axis = glm::cross(glm::vec3(0.0f, 1.0f, 0.0f), a);
        return glm::angleAxis(3.14159265f, glm::normalize(axis));
    }
    return glm::normalize(glm::quat(1.0f + d, glm::cross(a, b)));
}
} // namespace

FabrikResult solveFabrik(const std::vector<glm::vec3>& positions,
                         const glm::vec3& target,
                         int maxIterations, float tolerance) {
    FabrikResult r;
    const std::size_t n = positions.size();
    if (n < 2) return r;
    if (maxIterations < 1) maxIterations = 1;
    r.positions = positions;

    std::vector<float> len(n - 1, 0.0f);
    float total = 0.0f;
    for (std::size_t i = 0; i + 1 < n; ++i) {
        len[i] = glm::length(positions[i + 1] - positions[i]);
        total += len[i];
    }
    if (!(total > kEps)) return r;

    const glm::vec3 root = positions[0];
    const float reach = glm::length(target - root);

    // 目标超出链长：整条链朝目标伸直，不迭代（迭代也只会收敛到同一结果，
    // 但会在每次循环里反复 normalize 同一个方向，白烧 CPU）。
    if (reach >= total) {
        const glm::vec3 dir = safeDir(target - root,
                                      positions[n - 1] - positions[0]);
        for (std::size_t i = 0; i + 1 < n; ++i)
            r.positions[i + 1] = r.positions[i] + dir * len[i];
        r.endError = glm::length(r.positions[n - 1] - target);
        r.iterations = 1;
        r.applied = true;
        return r;
    }

    for (int it = 0; it < maxIterations; ++it) {
        // backward：先把末端钉到目标，再往回拉每一节
        r.positions[n - 1] = target;
        for (std::size_t i = n - 1; i-- > 0;) {
            const glm::vec3 dir =
                safeDir(r.positions[i] - r.positions[i + 1],
                        positions[i] - positions[i + 1]);
            r.positions[i] = r.positions[i + 1] + dir * len[i];
        }
        // forward：把根钉回原位，再往外推
        r.positions[0] = root;
        for (std::size_t i = 0; i + 1 < n; ++i) {
            const glm::vec3 dir =
                safeDir(r.positions[i + 1] - r.positions[i],
                        positions[i + 1] - positions[i]);
            r.positions[i + 1] = r.positions[i] + dir * len[i];
        }
        r.iterations = it + 1;
        if (glm::length(r.positions[n - 1] - target) <= tolerance) break;
    }
    r.endError = glm::length(r.positions[n - 1] - target);
    r.applied = true;
    return r;
}

FabrikPoseResult applyFabrikChain(const assets::Skeleton& skel, Pose& pose,
                                  const std::vector<int>& chain,
                                  const glm::vec3& target,
                                  float weight, int maxIterations,
                                  float tolerance) {
    FabrikPoseResult out;
    const int n = static_cast<int>(chain.size());
    const int joints = skel.jointCount();
    if (n < 3 || weight <= 0.0f) return out;   // w=0 逐位不变

    // 连续父子链是硬前提；拒绝而不是猜。
    for (int i = 0; i < n; ++i) {
        if (chain[static_cast<std::size_t>(i)] < 0 ||
            chain[static_cast<std::size_t>(i)] >= joints) return out;
        if (i + 1 < n &&
            skel.joints[static_cast<std::size_t>(
                chain[static_cast<std::size_t>(i + 1)])].parent !=
                chain[static_cast<std::size_t>(i)]) return out;
    }

    // 世界矩阵只用来取每个关节的**位置**（平移列）。旋转另用局部四元数
    // 沿 topoOrder 累乘 —— 走矩阵分解会把非均匀 scale 混进旋转里。
    std::vector<glm::mat4> world;
    poseToWorld(skel, pose, world);
    if (static_cast<int>(world.size()) < joints) return out;

    std::vector<glm::vec3> p(static_cast<std::size_t>(n));
    for (int i = 0; i < n; ++i)
        p[static_cast<std::size_t>(i)] =
            glm::vec3(world[static_cast<std::size_t>(
                chain[static_cast<std::size_t>(i)])][3]);

    const FabrikResult solved =
        solveFabrik(p, target, maxIterations, tolerance);
    if (!solved.applied) return out;
    out.positions = solved.positions;
    out.endError = solved.endError;
    out.iterations = solved.iterations;

    // 每根骨的世界旋转（不含 scale），从局部四元数沿拓扑序累乘。
    std::vector<glm::quat> wrot(static_cast<std::size_t>(joints),
                                glm::quat(1.0f, 0.0f, 0.0f, 0.0f));
    for (int j : skel.topoOrder) {
        if (j < 0 || j >= joints) continue;
        const int par = skel.joints[static_cast<std::size_t>(j)].parent;
        const glm::quat base =
            (par >= 0) ? wrot[static_cast<std::size_t>(par)]
                       : rotationOf(skel.joints[static_cast<std::size_t>(j)]
                                        .externalChain);
        wrot[static_cast<std::size_t>(j)] =
            glm::normalize(base * pose.rotation[static_cast<std::size_t>(j)]);
    }

    const int first = chain[0];
    const int firstParent = skel.joints[static_cast<std::size_t>(first)].parent;
    glm::quat parentPrime =
        (firstParent >= 0)
            ? wrot[static_cast<std::size_t>(firstParent)]
            : rotationOf(skel.joints[static_cast<std::size_t>(first)]
                             .externalChain);

    const glm::quat kIdentity(1.0f, 0.0f, 0.0f, 0.0f);
    for (int i = 0; i + 1 < n; ++i) {
        const int j = chain[static_cast<std::size_t>(i)];
        const glm::vec3 oldDir =
            safeDir(p[static_cast<std::size_t>(i + 1)] -
                        p[static_cast<std::size_t>(i)],
                    glm::vec3(1.0f, 0.0f, 0.0f));
        const glm::vec3 newDir =
            safeDir(solved.positions[static_cast<std::size_t>(i + 1)] -
                        solved.positions[static_cast<std::size_t>(i)],
                    oldDir);
        const glm::quat delta = arcQuat(oldDir, newDir);
        // weight<1 时按权重缩放这段修正，而不是把完整解硬套上去。
        const glm::quat deltaW =
            (weight >= 1.0f) ? delta
                             : glm::slerp(kIdentity, delta, weight);
        const glm::quat worldPrime =
            glm::normalize(deltaW * wrot[static_cast<std::size_t>(j)]);
        const glm::quat localPrime =
            glm::normalize(glm::inverse(parentPrime) * worldPrime);
        pose.rotation[static_cast<std::size_t>(j)] = glm::normalize(
            glm::slerp(pose.rotation[static_cast<std::size_t>(j)],
                       localPrime, weight));
        parentPrime = worldPrime;   // 下一骨的父世界旋转（链是连续父子）
    }

    out.applied = true;
    return out;
}

} // namespace animation
