#pragma once
// ============================================================
// animation/FabrikIK —— P2 多骨链 IK（FABRIK）+ 写回局部姿势
//
// 与 `TwoBoneIK.h` 的分工：两骨链有闭式解，用解析解（快、无迭代、确定性）；
// 三骨以上的链（脊柱 / 尾巴 / 手指 / 带脚趾的腿）没有闭式解，用 FABRIK。
// 头文件里那段「为什么解析解优于 FABRIK」只对两骨成立，别把它误读成
// 「本引擎不打算做 FABRIK」。
//
// ------------------------------------------------------------
// 确定性是硬约束
// ------------------------------------------------------------
// `solveFabrik` 用**固定迭代上限**（默认 8 次）+ 固定容差，绝不按收敛路径
// 做动态次数。同一输入两次调用必须逐位相同 —— 老场景开着 IK 的回归断言
// 是 memcmp 级的，一次多迭代就会让基线漂掉。
//
// ------------------------------------------------------------
// 坐标空间
// ------------------------------------------------------------
// `positions` / `target` 都在 **glTF 场景空间（Y-up）**，与 `Pose` /
// `poseToWorld` 同一套（见 TwoBoneIK.h 的注释）。引擎 Z-up 那一转在
// `PushConstants::model`，不在这一层。传错空间的症状是「脚去够头顶」。
//
// 写回局部旋转的前提：chain 必须是**连续父子链**（chain[i] 是
// chain[i+1] 的 parent）。不满足直接拒绝，不做「按名字猜最近祖先」的
// 隐式修补 —— 那种修补在骨架改过一次之后会静默选错骨。
// ============================================================

#include "animation/Pose.h"

#include <glm/glm.hpp>

#include <vector>

namespace animation {

struct FabrikResult {
    std::vector<glm::vec3> positions;  // 解出的关节世界位置（根保持不动）
    float endError = 0.0f;             // 末端到目标的距离（解之后）
    int iterations = 0;                // 实际迭代次数（<= 上限）
    bool applied = false;
};

FabrikResult solveFabrik(const std::vector<glm::vec3>& positions,
                         const glm::vec3& target,
                         int maxIterations = 8,
                         float tolerance = 1.0e-4f);

struct FabrikPoseResult {
    std::vector<glm::vec3> positions;  // FABRIK 解（供调试 / 自检）
    float endError = 0.0f;
    int iterations = 0;
    bool applied = false;
};

// 把 FABRIK 解写回 `pose.rotation`（局部四元数）。
//   weight = 0 → 提前返回，pose **逐位不变**（与 TwoBoneIK 同一约定）；
//   weight = 1 → 链上非末端骨按解出的段方向旋转，子骨自然跟随。
// 只对 chain 里的骨改局部旋转；链外骨不动。
FabrikPoseResult applyFabrikChain(const assets::Skeleton& skel, Pose& pose,
                                  const std::vector<int>& chain,
                                  const glm::vec3& target,
                                  float weight = 1.0f,
                                  int maxIterations = 8,
                                  float tolerance = 1.0e-4f);

} // namespace animation
