// animation/MotionWarp.cpp —— P2 步幅 / 距离 / 根位移扭曲。
// 设计取舍见头文件；这里所有函数都是无状态纯函数，不读文件、不碰全局。

#include "animation/MotionWarp.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>

namespace animation {

namespace {
constexpr float kEps = 1.0e-6f;
} // namespace

StrideRate warpStrideRateFor(float moveSpeed, float nominalSpeed,
                             float minRate, float maxRate) {
    // 一层薄封装，语义完全交给 StrideMatch：没量出自然步速 / 没移动时
    // 返回 rate=1、residual=0，「一个字节都不改」的既有硬性质保留。
    return strideRateFor(moveSpeed, nominalSpeed, minRate, maxRate);
}

float inertialDecay(float elapsed, float halfLife) {
    if (!(halfLife > 0.0f)) return 0.0f;       // 硬切
    if (elapsed <= 0.0f) return 1.0f;          // 端点精确
    return std::exp2(-elapsed / halfLife);
}

RootWarpResult warpRootTranslation(const glm::vec3& rootDelta,
                                   const glm::vec3& targetDir,
                                   float targetDistance,
                                   float maxScale) {
    RootWarpResult r;
    r.translation = rootDelta;                  // 默认逐位等于「不做」
    const float orig = glm::length(rootDelta);
    const float dirLen = glm::length(targetDir);
    const bool hasTarget =
        std::fabs(targetDistance) > kEps || dirLen > kEps;
    if (!hasTarget) return r;                  // 没有目标 = 不扭曲

    glm::vec3 dir(0.0f);
    if (dirLen > kEps) dir = targetDir / dirLen;
    else if (orig > kEps) dir = rootDelta / orig;
    else return r;                             // 既无方向也无原位移：不动

    if (maxScale <= 0.0f) maxScale = 2.0f;
    const float limit = (orig > kEps) ? orig * maxScale
                                      : std::fabs(targetDistance);
    const float want = std::min(std::fabs(targetDistance), limit);
    r.translation = dir * want;
    r.scale = (orig > kEps) ? want / orig : 1.0f;
    r.applied = true;
    return r;
}

DistanceMatchResult distanceMatchTime(const std::vector<float>& times,
                                      const std::vector<float>& distances,
                                      float remainingDistance) {
    DistanceMatchResult r;
    const std::size_t n = std::min(times.size(), distances.size());
    if (n == 0) return r;
    if (n == 1) {
        r.time = times[0];
        r.error = std::fabs(distances[0] - remainingDistance);
        r.valid = true;
        return r;
    }

    // 采样表按「剩余距离单调递减」组织（起跳时离目标最远，落地时为 0）。
    // 先找跨越点，找不到再退到误差最小的样本 —— 非单调表也能用，只是
    // 匹配结果可能不唯一，这里取第一个跨越区间，保证确定性。
    float bestErr = std::numeric_limits<float>::infinity();
    std::size_t best = 0;
    for (std::size_t i = 0; i + 1 < n; ++i) {
        const float a = distances[i];
        const float b = distances[i + 1];
        const bool cross =
            (a - remainingDistance) * (b - remainingDistance) <= 0.0f;
        if (cross && std::fabs(a - b) > kEps) {
            const float t = (a - remainingDistance) / (a - b);
            r.time = times[i] + (times[i + 1] - times[i]) *
                                    std::clamp(t, 0.0f, 1.0f);
            r.error = 0.0f;
            r.valid = true;
            return r;
        }
        const float e = std::fabs(a - remainingDistance);
        if (e < bestErr) { bestErr = e; best = i; }
        const float e2 = std::fabs(b - remainingDistance);
        if (e2 < bestErr) { bestErr = e2; best = i + 1; }
    }
    r.time = times[best];
    r.error = bestErr;
    r.valid = true;
    return r;
}

} // namespace animation
