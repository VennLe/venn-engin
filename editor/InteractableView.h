#pragma once
// ============================================================
// editor/InteractableView —— 交互体积在视口里的可视化（P1-2，2026-12-14）
//
// ------------------------------------------------------------
// 为什么需要它
// ------------------------------------------------------------
// 交互体积是**纯几何**的（球 / 胶囊），不建物理体、不进物理世界 ——
// 所以它**没有** `ColliderView` 那样的线框可看。作者在 Inspector 里把半径
// 从 1.6 拖到 2.4，场景里什么都不会变，而"走到哪儿才算进了门"是配交互时
// 最常调的那个量。
//
// ------------------------------------------------------------
// 画的是**世界空间形状**，不是本地规格
// ------------------------------------------------------------
// 线框必须由 `interaction::volumeFromSpec(spec, worldMatrix)` 的结果
// （`HitShapeWorld` = 世界空间的线段 a→b + 半径）生成，而不是拿本地的
// `radius` / `halfHeight` 自己拼一遍。理由与 `volumeFromSpec` 内部刻意转成
// `HitSpec` 同一口径：**两份几何换算必然漂移**，而漂移的症状是"线框比判定
// 区小一圈"这种只能靠肉眼量出来的错 —— gizmo 的全部价值就是"画的就是判的"。
// 实体有旋转 / 缩放 / offset 时这一点尤其要命。
//
// ------------------------------------------------------------
// 与 ColliderView 的关系
// ------------------------------------------------------------
// 同样是 ImGui draw list + X-ray（透视可见），理由完全一样（见
// `ColliderView.h` 文件头）。刻意**不合并**进 `ColliderView`：
//   · 碰撞框画的是 `CollisionComponent`（物理用），这里画的是
//     `InteractableComponent`（纯几何用），两者可以同时存在也可以都没有；
//   · 颜色必须不同 —— 一个实体上同时有碰撞框与交互区时，作者要能一眼分清
//     "挡住人的"和"能交互的"。
//
// ⚠ 只在**编辑态**画：Play 期间视口里是游戏画面，编辑器叠加层一律不画
//   （与 `ColliderView::draw` 同一条纪律）。
// ============================================================

#include "EditorContext.h"
#include "PickingSystem.h"

#include <glm/glm.hpp>

#include <vector>

struct ImDrawList;

namespace editor {

class InteractableView {
public:
    // 画场景里所有交互体的体积线框（**只在编辑态**）。
    // `showAll` = false 时只画选中项（默认让全场景线框保持安静）。
    void draw(EditorContext& ctx, const glm::vec2& vpPos, const glm::vec2& vpSize,
              ImDrawList* dl, bool showAll);

    bool showAll() const { return m_showAll; }
    void setShowAll(bool v) { m_showAll = v; }

private:
    // 把一个世界空间形状拆成线段（成对端点，存进 m_segments3）。
    // 球 = a == b 的退化胶囊，所以两条路径是同一段代码。
    static void buildSegments(const glm::vec3& a, const glm::vec3& b, float radius,
                              std::vector<glm::vec3>& out);

    std::vector<glm::vec3> m_segments3;
    std::vector<glm::vec2> m_screen;
    std::vector<char> m_ok;
    bool m_showAll = true;
};

} // namespace editor
