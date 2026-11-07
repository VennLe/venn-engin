#pragma once
// ============================================================
// scene/EulerXYZ —— 旋转矩阵 → **引擎约定**的 XYZ 欧拉角
//
// ------------------------------------------------------------
// 为什么需要它
// ------------------------------------------------------------
// `ecs::TransformComponent::localMatrix()` 的重建顺序是
// `T · Rx · Ry · Rz · S`，即 **R = Rx·Ry·Rz**（XYZ 约定）。
//
// 而 `glm::eulerAngles()` 是 **YXZ**（R = Ry·Rx·Rz，与 Unity 同约定）。
// 拿它去写 `TransformComponent::rotation`，只要矩阵里**同时有 X 和 Z
// 两个轴的旋转**，重建出来的姿态就不是原来那个 —— 欧拉角只是"同一个
// 旋转的另一种写法"这句话，只在**约定一致**时成立。
//
// 两个踩过的坑（都验证过）：
//   · 物理写回（`ScenePhysics`）：翻滚的箱子画出来朝向错位 —— 物理算得
//     完全正确，只是画不对，所以只会在截图里被发现。
//   · 模型装配（`scene/ModelInstance`）：UE 导出的 glb 里 mesh 节点自带
//     绕 X +90°（Y-up→Z-up），装配时再预乘一个绕 Z 的朝向补偿。矩阵
//     `Rz(90°)·Rx(90°)` 用 YXZ 分解再按 XYZ 重建，补偿角落到别的轴上，
//     结果是**角色脸朝后 180°**（"前进时倒着走"），而朝向自检用的是同一
//     份数据、一路绿。
//
// 所以：任何"把矩阵写回 TransformComponent::rotation"的地方，都必须用
// 这一份分解，不要用 `glm::eulerAngles`。
// ============================================================

#include <glm/glm.hpp>

#include <algorithm>
#include <cmath>

namespace scene {

// 展开 R = Rx·Ry·Rz：（记 sa=sin x 等）
//     [ cb·cc          -cb·sc          sb    ]
//     [ sa·sb·cc+ca·sc -sa·sb·sc+ca·cc -sa·cb ]
//     [ -ca·sb·cc+sa·sc ca·sb·sc+sa·cc  ca·cb ]
// 于是 y = asin(R02)、x = atan2(-R12, R22)、z = atan2(-R01, R00)。
// glm 是列主序（m[col][row]），所以 R(r,c) = m[c][r]。
inline glm::vec3 eulerXYZFromMatrix(const glm::mat3& m) {
    const float sb = glm::clamp(m[2][0], -1.0f, 1.0f);   // R(0,2)
    const float cb = std::sqrt(std::max(0.0f, 1.0f - sb * sb));
    glm::vec3 e(0.0f);
    e.y = std::asin(sb);
    if (cb > 1.0e-5f) {
        e.x = std::atan2(-m[2][1], m[2][2]);   // -R(1,2), R(2,2)
        e.z = std::atan2(-m[1][0], m[0][0]);   // -R(0,1), R(0,0)
    } else {
        // 万向节锁（y = ±90°）：x 与 z 只剩一个自由度，把 x 钉成 0，
        // 剩下的全给 z。两个分支的差别只在 sb 的符号。
        e.x = 0.0f;
        e.z = (sb > 0.0f) ? std::atan2(m[0][1], m[1][1])
                          : std::atan2(-m[0][1], m[1][1]);
    }
    return e;
}

} // namespace scene
