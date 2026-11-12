#pragma once
// ============================================================
// animation/MotionWarp —— P2 步幅 / 距离 / 根位移扭曲的纯数学层
//
// 为什么单独成文件：P2 的三个能力（Stride Warping / Distance Matching /
// Motion Warping）都是「同一类运算」——把**实测的位移/速度**与**clip 自带
// 的位移/速度**对上，然后按一个系数缩放。把它们塞进图节点里会出现三份
// 略有差异的除法，症状是「走路看着还行、起停时脚滑一下」，而且没有任何
// 断言能抓到。这里只放无状态纯函数，图节点与 `AnimationSelfTest.cpp`
// 调同一份实现。
//
// ⚠ 端点精确：weight=0 / rate 未夹时结果必须逐位等于「不做」，否则老图
//   配了节点却没启用时也会漂。所有函数都在入口短路。
// ============================================================

#include "animation/StrideMatch.h"   // 复用既有 StrideRate / strideRateFor

#include <glm/glm.hpp>

#include <vector>

namespace animation {

// ---- Stride Warping ----------------------------------------------------
// ⚠ **不重复实现**：`StrideMatch::strideRateFor` 已经是这份引擎里唯一一份
//   「速度 → 播放速率」的实现（含坡度残差 / 慢走不夹下限 / 没量出自然步速
//   就原样返回）。P2 只是给它一个图节点专用的入口和默认夹范围，避免第二份
//   除法在某天漂掉（这正是 MotionWarp.cpp 文件头写的那类病）。
//   `StrideRate` 字段：rate / residual / clamped / verticalResidual。
StrideRate warpStrideRateFor(float moveSpeed, float nominalSpeed,
                             float minRate = 0.5f,
                             float maxRate = 2.0f);

// ---- Inertialization ---------------------------------------------------
// 惯性混合的残余比例：半衰期指数衰减，t=0 → 1，t→∞ → 0。
// 端点精确：halfLife <= 0 直接返回 0（等价于硬切）。
float inertialDecay(float elapsed, float halfLife);

// ---- Motion Warping ----------------------------------------------------
// 把根位移从「clip 本来要走的方向/距离」扭到目标点。
//
//   scale = targetDistance / |rootDelta|（夹在 [0, maxScale]）
//   输出   = normalize(targetDir) * targetDistance
//
// targetDir 为零向量时保留原方向（只缩距离）；rootDelta 为零时只按目标
// 方向走 —— 两种退化都要有定义，否则起停那一帧会冒 NaN。
struct RootWarpResult {
    glm::vec3 translation{0.0f};
    float scale = 1.0f;
    bool applied = false;
};

RootWarpResult warpRootTranslation(const glm::vec3& rootDelta,
                                   const glm::vec3& targetDir,
                                   float targetDistance,
                                   float maxScale = 2.0f);

// ---- Distance Matching -------------------------------------------------
// 在 (time, distanceToTarget) 采样表里找与「剩余距离」最贴近的时间点。
// 线性插值到两个相邻样本之间（不是取最近样本 —— 那会让播放头一格一格跳）。
// 空表 / 长度不一致 → valid=false，time=0。
struct DistanceMatchResult {
    float time = 0.0f;
    float error = 0.0f;
    bool valid = false;
};

DistanceMatchResult distanceMatchTime(const std::vector<float>& times,
                                      const std::vector<float>& distances,
                                      float remainingDistance);

} // namespace animation
