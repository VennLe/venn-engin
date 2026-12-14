// ============================================================
// editor/InteractableView.cpp —— 交互体积线框（P1-2）
// ============================================================

#include "InteractableView.h"

#include "core/Logger.h"
#include "ecs/Components.h"
#include "interaction/Interaction.h"
#include "scene/Scene.h"

#include <imgui.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <string>

namespace editor {
namespace {

constexpr int kRingSegments = 24;     // 纬线环的边数
constexpr int kArcSegments = 6;       // 每条经线在**单个球冠**上的弧段数
constexpr int kMeridians = 12;        // 经线条数（每 30° 一条）
constexpr float kPi = 3.14159265358979323846f;

// 交互区用**品红**，与碰撞框的青 / 选中的金黄 / 编辑中的橙都不同 ——
// 一个实体上同时有碰撞框与交互区时必须能一眼分清（见头文件）。
const ImU32 kColIdle = IM_COL32(232, 120, 232, 150);      // 普通交互区：品红
const ImU32 kColSelected = IM_COL32(255, 120, 200, 235);  // 选中：亮粉
// 关掉的交互体（`volume.enabled == false`）用暗灰 —— 它不会产出任何事件，
// 画成"和正常的一样"会让作者以为它还在工作（`InteractionRuntime` 里关掉后
// 会清空占用表，但**不**产出事件）。
const ImU32 kColDisabled = IM_COL32(128, 128, 128, 110);

void pushSeg(std::vector<glm::vec3>& out, const glm::vec3& a, const glm::vec3& b) {
    out.push_back(a);
    out.push_back(b);
}

} // namespace

void InteractableView::buildSegments(const glm::vec3& a, const glm::vec3& b, float radius,
                                     std::vector<glm::vec3>& out) {
    out.clear();
    if (!(radius > 0.0f)) return;   // 含 NaN / 零半径：没东西可画

    // 轴 = a→b。球是 a == b 的退化胶囊（长度 0）→ 整根就是一个球，
    // 两条路径走同一段代码（与 `interaction::VolumeWorld` 同一口径）。
    const glm::vec3 axis = b - a;
    const float len = glm::length(axis);
    const glm::vec3 up = len > 1e-6f ? axis / len : glm::vec3(0.0f, 0.0f, 1.0f);

    // 找两个与轴垂直的基向量（Gram-Schmidt）。轴退化时任取一组。
    glm::vec3 ref = std::fabs(up.z) < 0.9f ? glm::vec3(0.0f, 0.0f, 1.0f)
                                            : glm::vec3(1.0f, 0.0f, 0.0f);
    glm::vec3 u = glm::normalize(glm::cross(up, ref));
    glm::vec3 v = glm::normalize(glm::cross(up, u));

    const float h = 0.5f * len;   // 圆柱段半高

    // ---- (1) 经线：北极 → 上半球 → 圆柱 → 下半球 → 南极 ----
    // 与 `ColliderView::buildSegments` 同一画法（UE / Unity 调试胶囊的口径），
    // 这样两种线框看起来是同一套语言，只是颜色不同。
    for (int m = 0; m < kMeridians; ++m) {
        const float ang = 2.0f * kPi * static_cast<float>(m) / static_cast<float>(kMeridians);
        const glm::vec3 dir = u * std::cos(ang) + v * std::sin(ang);

        glm::vec3 prev = b + up * radius;            // 北极
        for (int i = 1; i <= kArcSegments; ++i) {
            const float t = 0.5f * kPi * static_cast<float>(i) /
                            static_cast<float>(kArcSegments);
            const glm::vec3 p = b + dir * (radius * std::sin(t)) + up * (radius * std::cos(t));
            pushSeg(out, prev, p);
            prev = p;
        }
        if (h > 1e-6f) {
            const glm::vec3 low = a + dir * radius;
            pushSeg(out, prev, low);
            prev = low;
        }
        for (int i = 1; i <= kArcSegments; ++i) {
            const float t = 0.5f * kPi * static_cast<float>(i) /
                            static_cast<float>(kArcSegments);
            const glm::vec3 p = a + dir * (radius * std::cos(t)) - up * (radius * std::sin(t));
            pushSeg(out, prev, p);
            prev = p;
        }
    }

    // ---- (2) 纬线环：圆柱两端赤道 + 两端 45° 环 ----
    {
        const float rc = radius * 0.70710678f;    // r/√2：45° 处的半径
        const float zc = radius * 0.70710678f;    // 球冠中心到 45° 环的高度差
        const glm::vec3 centers[4] = {b, a, b + up * zc, a - up * zc};
        const float radii[4] = {radius, radius, rc, rc};
        for (int k = 0; k < 4; ++k) {
            // 球（h == 0）时上下两个赤道环重合 —— 画两遍没意义，去掉一个。
            if (h <= 1e-6f && k == 1) continue;
            glm::vec3 prev = centers[k] + u * radii[k];
            for (int i = 1; i <= kRingSegments; ++i) {
                const float ang = 2.0f * kPi * static_cast<float>(i) /
                                  static_cast<float>(kRingSegments);
                const glm::vec3 p = centers[k] + (u * std::cos(ang) + v * std::sin(ang)) * radii[k];
                pushSeg(out, prev, p);
                prev = p;
            }
        }
    }
}

void InteractableView::draw(EditorContext& ctx, const glm::vec2& vpPos,
                            const glm::vec2& vpSize, ImDrawList* dl, bool showAll) {
    // Play 期间视口里是游戏画面，编辑器叠加层一律不画（见头文件）。
    if (!ctx.isEditing() || !dl) return;

    scene::Scene& sc = ctx.activeScene();
    // 用 **const** 的 world 遍历：非 const 的 each() 会为不存在的组件类型
    // 现场建一个空池，等于每帧往场景里塞垃圾（与 ColliderView 同一条纪律）。
    const ecs::World& w = sc.world();

    const glm::mat4 viewProj = PickingSystem::viewProj(sc.camera(), vpSize);
    const ecs::Entity sel = ctx.selection();

    w.each<ecs::InteractableComponent>(
        [&](ecs::Entity e, const ecs::InteractableComponent& ia) {
            const bool isSel = (e == sel);
            if (!showAll && !isSel) return;

            // ⚠ 用 `volumeFromSpec` 的**世界**结果，不是本地规格 —— 见头文件。
            //   画出来的必须就是判定用的那个形状，否则 gizmo 是在骗人。
            const interaction::VolumeWorld zone =
                interaction::volumeFromSpec(ia.volume, sc.worldMatrix(e));
            buildSegments(zone.a, zone.b, zone.radius, m_segments3);
            if (m_segments3.empty()) return;

            const std::size_t n = m_segments3.size();
            m_screen.resize(n);
            m_ok.assign(n, 0);
            for (std::size_t i = 0; i < n; ++i) {
                if (PickingSystem::worldToScreen(viewProj, vpPos, vpSize, m_segments3[i],
                                                 m_screen[i])) {
                    m_ok[i] = 1;
                }
            }

            const ImU32 col = !ia.volume.enabled ? kColDisabled
                              : isSel             ? kColSelected
                                                  : kColIdle;
            const float thick = isSel ? 2.0f : 1.3f;
            for (std::size_t i = 0; i + 1 < n; i += 2) {
                if (!m_ok[i] || !m_ok[i + 1]) continue;
                dl->AddLine(ImVec2(m_screen[i].x, m_screen[i].y),
                            ImVec2(m_screen[i + 1].x, m_screen[i + 1].y), col, thick);
            }

            // 自动化签名（`MYVK_LOG_RECTS=1`）：只打签名变化，不刷屏。
            // 判据据此断言"交互体真的在视口里多出一个框"。
            if (std::getenv("MYVK_LOG_RECTS")) {
                const std::string* nm = w.name(e);
                static std::string lastSig;
                const std::string sig = (nm ? *nm : std::string("?")) + "|" +
                                        interaction::volumeShapeName(ia.volume.shape) +
                                        "|" + std::to_string(ia.rules.size()) + "|" +
                                        (ia.volume.enabled ? "1" : "0");
                if (sig != lastSig) {
                    lastSig = sig;
                    VK_LOG_INFO("INTERACTABLE-SIG '%s' shape=%s rules=%zu enabled=%d",
                                nm ? nm->c_str() : "?",
                                interaction::volumeShapeName(ia.volume.shape),
                                ia.rules.size(), ia.volume.enabled ? 1 : 0);
                }
            }
        });
}

} // namespace editor
