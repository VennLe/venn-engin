// ============================================================
// physics/IslandGround —— 岛面圆盘：场景收集 + 自检（见 IslandGround.h）
// ============================================================

#include "physics/IslandGround.h"

#include "ecs/Components.h"
#include "scene/Scene.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>

namespace physics {

std::vector<IslandDisc> collectIslandDiscs(scene::Scene& scene) {
    std::vector<IslandDisc> discs;
    ecs::World& w = scene.world();
    w.each<ecs::MeshComponent>([&](ecs::Entity e, const ecs::MeshComponent& mc) {
        if (mc.params.primitive != ecs::MeshPrimitive::Island) return;
        // 隐藏的岛不支撑（"藏起来的东西不该挡路"与碰撞体 solid=false 同理）。
        if (const ecs::VisibilityComponent* v = w.get<ecs::VisibilityComponent>(e);
            v && !v->visible) {
            return;
        }
        const glm::mat4 m = scene.worldMatrix(e);
        const glm::vec3 pos(m[3]);
        // 缩放烘进形状：与刚体同一口径（"把岛拉大，碰撞跟着变大"）。
        // XY 各取列长的绝对值，半径乘较大者 —— 非等比缩放时宁可支撑圈
        // 稍大，也不要"人站在岛缘上却掉下去"。
        const float sx = glm::length(glm::vec3(m[0]));
        const float sy = glm::length(glm::vec3(m[1]));
        IslandDisc d;
        d.center = glm::vec2(pos);
        d.topZ = pos.z;
        d.radius = mc.params.radius * std::max(sx, sy);
        discs.push_back(d);
    });
    return discs;
}

// ------------------------------------------------------------ 自检

namespace {

int g_pass = 0;
int g_fail = 0;

void icheck(const char* what, bool ok, const std::string& detail = "") {
    if (ok) {
        ++g_pass;
        std::printf("ISLANDG-TEST pass %s%s%s\n", what,
                    detail.empty() ? "" : " — ", detail.c_str());
    } else {
        ++g_fail;
        std::printf("ISLANDG-TEST FAIL %s%s%s\n", what,
                    detail.empty() ? "" : " — ", detail.c_str());
    }
}

} // namespace

int runIslandGroundSelfTest() {
    g_pass = 0;
    g_fail = 0;
    std::printf("ISLANDG-TEST begin (no window)\n");

    // ---- A. 单盘：包含 / 边缘 / 足迹外扩 ----
    std::vector<IslandDisc> one = {{glm::vec2(0.0f, 0.0f), 12.0f, 50.0f}};
    float top = 0.0f;
    // ⚠ 判定与 detail 里读 out 参数必须**先算完再格式化**：C++ 实参求值
    //   顺序未指定，把两者写进同一个调用会让 detail 读到上一条的旧值
    //   （A1 第一跑就露馅：detail 打出 top=0）。
    const bool a1 = islandTopZAt(one, 0.0f, 0.0f, 0.0f, top) &&
                    std::fabs(top - 12.0f) < 1.0e-5f;
    icheck("A1 盘心命中且高度 = 顶面", a1, "top=" + std::to_string(top));
    icheck("A2 盘内任意点命中",
           islandTopZAt(one, 30.0f, -40.0f, 0.0f, top) &&
               std::fabs(top - 12.0f) < 1.0e-5f,
           "top=" + std::to_string(top));
    icheck("A3 盘外一点不命中（不开 sqrt 的平方比较）",
           !islandTopZAt(one, 50.1f, 0.0f, 0.0f, top));
    icheck("A4 足迹外扩：盘外 footRadius 以内算支撑（站岛缘脚搭在外面）",
           islandTopZAt(one, 50.3f, 0.0f, 0.35f, top) &&
               std::fabs(top - 12.0f) < 1.0e-5f,
           "top=" + std::to_string(top));
    icheck("A5 足迹再往外就不算", !islandTopZAt(one, 51.0f, 0.0f, 0.35f, top));

    // ---- B. 多盘重叠：取最高顶面 ----
    std::vector<IslandDisc> two = {{glm::vec2(0.0f, 0.0f), 12.0f, 50.0f},
                                   {glm::vec2(10.0f, 0.0f), 30.0f, 50.0f}};
    const bool b1 = islandTopZAt(two, 5.0f, 0.0f, 0.0f, top) &&
                    std::fabs(top - 30.0f) < 1.0e-5f;
    icheck("B1 重叠区站高的那块", b1, "top=" + std::to_string(top));
    // (-45,0)：距低盘心 45 ≤ 50（盘内）、距高盘心 55 > 50（盘外）。
    // ⚠ 别用 (-40,0)——它距高盘心恰好 50，压在边界上，判进高盘才是对的。
    const bool b2 = islandTopZAt(two, -45.0f, 0.0f, 0.0f, top) &&
                    std::fabs(top - 12.0f) < 1.0e-5f;
    icheck("B2 只有低盘覆盖的点用低盘", b2, "top=" + std::to_string(top));

    // ---- C. 退化与确定性 ----
    std::vector<IslandDisc> degenerate = {{glm::vec2(0.0f, 0.0f), 5.0f, 0.0f},
                                          {glm::vec2(1.0f, 1.0f), 7.0f, 3.0f}};
    const bool c1 = islandTopZAt(degenerate, 1.0f, 1.0f, 0.0f, top) &&
                    std::fabs(top - 7.0f) < 1.0e-5f;
    icheck("C1 零半径盘被跳过，不遮住别的盘", c1, "top=" + std::to_string(top));
    const std::vector<IslandDisc> none;
    icheck("C2 空表 = 没有岛面地面", !islandTopZAt(none, 0.0f, 0.0f, 0.0f, top));
    float again = 0.0f;
    const bool h1 = islandTopZAt(one, 30.0f, -40.0f, 0.0f, top);
    const bool h2 = islandTopZAt(one, 30.0f, -40.0f, 0.0f, again);
    icheck("C3 同一查询两次结果逐位一致", h1 == h2 && top == again,
           "top=" + std::to_string(top) + "/" + std::to_string(again));

    std::printf("ISLANDG-TOTAL pass=%d fail=%d\n", g_pass, g_fail);
    return g_fail;
}

} // namespace physics
