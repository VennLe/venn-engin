#pragma once
// ============================================================
// physics/IslandGround —— 浮空岛"顶面圆盘"地面（星蚀浮岛纵切片）
//
// ------------------------------------------------------------
// 为什么不是一块刚体（薄圆柱）
// ------------------------------------------------------------
// 浮岛的顶面是一张"半径 r 的水平圆盘，顶面 z = 实体世界 z"，边缘之外
// **没有地面**。用刚体近似会同时踩到三个坑：
//   · 岛缘：薄圆柱的顶面/侧面法线竞争，走出边缘那一帧会出现"贴地抖动"
//     或者被侧面法线弹开 —— 而语义上这一帧就该开始下落；
//   · 岛下：滑翔艇要从岛底下飞过，刚体做不到"只挡上面不挡下面"
//     （除非切成天知道多少块拼形状）；
//   · 数量：一个场景十几座岛，每座都进 broadphase 只为了一个
//     "f(x,y) 的解析答案"，宽相开销全白给。
// 所以走与 Heightfield 同一条思路：**解析查询，不进 broadphase**。
// 贴地探针（stepCharacter ⑥）把它当作第三个地面候选，与高度场/物理体
// 走同一个 `tryGround` 竞争。
//
// ------------------------------------------------------------
// 圆盘从哪来
// ------------------------------------------------------------
// `collectIslandDiscs(scene)`（IslandGround.cpp）在 buildSceneWorld 里
// 把场景中所有 `MeshPrimitive::Island` 实体读成圆盘列表：
//   · center / topZ 来自实体**世界矩阵**的平移（island mesh 的顶面在
//     局部 z = 0，见 buildFloatingIslandMesh）；
//   · radius = 图元 radius × max(|scale.x|, |scale.y|)（与刚体"缩放烘进
//     形状"同一口径）。
// ⚠ 旋转没有参与：岛被 pitch/roll 之后顶面不再是水平面，圆盘近似失真。
//   目前没有这种合法用法（岛总是摆正的）；真需要斜岛时应换成凸体碰撞，
//   而不是给圆盘加倾斜补偿。
// ============================================================

#include <glm/glm.hpp>

#include <vector>

namespace scene {
class Scene;
}

namespace physics {

struct IslandDisc {
    glm::vec2 center{0.0f};
    float topZ = 0.0f;   // 顶面草甸的世界高度
    float radius = 1.0f; // 顶面草甸半径（米，已乘实体 XY 缩放）
};

// (x,y) 处的岛面高度。
//
// `footRadius` 是足迹外扩：中心点在盘外、但足迹圆与盘相交也算支撑 ——
// 与地形的"足迹内最高点"同一语义（角色用胶囊半径，相机/射线探针传 0）。
// 多座岛重叠时取**最高**顶面（站最高的那块）。
//
// 返回 false = 该点不在任何岛上（调用方据此把这一点当"悬空"处理）。
inline bool islandTopZAt(const std::vector<IslandDisc>& discs, float x, float y,
                         float footRadius, float& outTopZ) {
    bool hit = false;
    float best = 0.0f;
    const float foot = footRadius > 0.0f ? footRadius : 0.0f;
    for (const IslandDisc& d : discs) {
        if (d.radius <= 0.0f) continue;
        const float dx = x - d.center.x;
        const float dy = y - d.center.y;
        // 平方比较：与引擎判定框同一纪律（不开 sqrt）。
        const float rr = d.radius + foot;
        if (dx * dx + dy * dy <= rr * rr) {
            if (!hit || d.topZ > best) {
                best = d.topZ;
                hit = true;
            }
        }
    }
    if (hit) outTopZ = best;
    return hit;
}

// 场景 → 圆盘列表。收集失败（场景没有岛）返回空表 —— 空表本身就是
// "这个场景没有岛面地面"的语义，调用方无需单独判错。
std::vector<IslandDisc> collectIslandDiscs(scene::Scene& scene);

// ------------------------------------------------------------ 自检
// 纯数学，无窗口无设备：包含/边缘/足迹外扩/多岛取高/空表。
// 由 `Game.exe --selftest island` 调用。
int runIslandGroundSelfTest();

} // namespace physics
