#pragma once
// ============================================================
// ui/DebugRects —— 把 ImGui 控件的真实屏幕矩形打一行日志
//
// ⚠ 2026-10-19（启动器 M1）：从 `editor/DebugRects.h` 下沉到引擎。
//    为什么要搬：启动器（`launcher/LauncherApp`）是**另一个进程**，它
//    不属于 `editor/`，但它的验收脚本要用**同一套**锚点格式（`TAG=(x,y)-(x2,y2)`）
//    去点控件。复制一份的话，两边的阈值 / 去抖 / 日志格式迟早漂移 ——
//    而漂移的表现是"某个 verify 脚本突然抓不到矩形"，看着像脚本坏了。
//    `editor/DebugRects.h` 现在只剩一行转发，调用点一个字没改。
//
// 为什么需要它：
//   ImGui 的坐标就是**客户区物理像素**，和 PrintWindow 截出来的图 1:1。
//   自动化截图脚本（tools/verify_*.py）因此可以直接用这些坐标去点控件，
//   不用在截图里"猜"按钮在哪 —— 猜坐标是踩过坑的（DPI 缩放 + 窗口移动
//   会让写死的坐标整体偏掉，而且偏了不报错，只是点不中，很难查）。
//
// 用法：设 MYVK_LOG_RECTS=1 启动，日志里就会出现形如
//   CB-RECT up=(8,485)-(41,518) center=(24,501)
//   的行。**只在矩形明显变化时**才打 —— 窗口刚起来时 ImGui 还没拿到
//   最终尺寸（GLFW 恢复上一次的窗口大小、脚本又会 SetWindowPos），
//   首帧那一次的坐标是错的；只有重打才能拿到 resize 之后的真值。
//   脚本侧按 tag 取**最后一条**即可。
//
// ⚠⚠ 被 ImGui 裁掉的控件 `GetItemRectMin/Max` **照样返回真实坐标**
//   （它们没被 clamp）。所以"锚点有值"**不等于**"控件可点" —— 实测踩过：
//   Reset 按钮被挤出窗口右缘，rect 正常打出来，鼠标点下去却点到别处。
//
// ------------------------------------------------------------
// P0（2026-11-17）：把上面这条**从注释升级成数据**
// ------------------------------------------------------------
// 新增 WidgetRegistry：每个 tag 每帧登记 {rect, clip, visible, fullyVisible,
// clipped, window, order, frame}，并可由 Agent 命令查询：
//   widget.list / widget.rect / widget.hitTest / widget.ensureVisible
//
// 三条兼容纪律（改动前逐条核对过 tools/launcher_kit.py:57 的 RECT_RE）：
//  1. 日志**前缀逐字不变**：`TAG=(x,y)-(x2,y2) center=(cx,cy)` 仍是前导串，
//     VISIBLE/FULL/CLIPPED/WINDOW 只追加在后面 —— `re.search` 照样命中，
//     196 例回归里所有 wait_rect / last_rect 一个字都不用改。
//  2. 注册表**不受 MYVK_LOG_RECTS 门控**：只开门控日志打印，不开门控登记。
//     否则手动会话里 widget.rect 查不到东西，命令就成摆设。
//  3. `ensureVisible` 是**下一帧消费的 pending**：Agent 命令在 stdin 线程
//     到达，不能在那一刻碰 ImGui；登记时若 id 命中 pending，就地
//     SetScrollFromPosY —— 此时一定处在目标窗口的 Begin/End 之间。
// ============================================================

#include "core/Logger.h"

#include <cfloat>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include <imgui.h>
#include <imgui_internal.h>

namespace ui {

// 一个控件锚点的完整几何。**rect 保留未裁剪原值**（脚本点坐标还用它），
// clip / visible 是新增的"可点性"信息，两者不要混。
struct WidgetRect {
    float x0 = 0.0f, y0 = 0.0f, x1 = 0.0f, y1 = 0.0f;   // 未裁剪矩形
    float cx0 = 0.0f, cy0 = 0.0f, cx1 = 0.0f, cy1 = 0.0f; // 当前窗口 ClipRect
    bool visible = false;       // 矩形与 clip 有交集（哪怕只有 1px）
    bool fullyVisible = false;  // 矩形完全落在 clip 内
    float clippedX = 0.0f;      // 左右超出量之和（px）
    float clippedY = 0.0f;      // 上下超出量之和（px）
    int order = 0;              // 帧内登记顺序 → 粗略 z-order（越大越靠上）
    std::uint64_t frame = 0;    // ImGui::GetFrameCount()，用来判 stale
    std::string window;         // 所属 ImGui 窗口名
};

class WidgetRegistry {
public:
    static WidgetRegistry& instance() {
        static WidgetRegistry r;   // inline 函数里的局部静态：跨 TU 唯一
        return r;
    }

    void put(const std::string& id, const WidgetRect& w) {
        std::lock_guard<std::mutex> lk(m_mu);
        m_items[id] = w;
    }

    bool get(const std::string& id, WidgetRect& out) const {
        std::lock_guard<std::mutex> lk(m_mu);
        const auto it = m_items.find(id);
        if (it == m_items.end()) return false;
        out = it->second;
        return true;
    }

    std::vector<std::pair<std::string, WidgetRect>> snapshot() const {
        std::lock_guard<std::mutex> lk(m_mu);
        std::vector<std::pair<std::string, WidgetRect>> out;
        out.reserve(m_items.size());
        for (const auto& kv : m_items) out.push_back(kv);
        return out;
    }

    std::size_t size() const {
        std::lock_guard<std::mutex> lk(m_mu);
        return m_items.size();
    }

    void requestEnsureVisible(const std::string& id) {
        std::lock_guard<std::mutex> lk(m_mu);
        m_pending = id;
    }

    bool consumeEnsureVisible(const std::string& id) {
        std::lock_guard<std::mutex> lk(m_mu);
        if (m_pending.empty() || m_pending != id) return false;
        m_pending.clear();
        return true;
    }

    std::string pending() const {
        std::lock_guard<std::mutex> lk(m_mu);
        return m_pending;
    }

    int nextOrder(std::uint64_t frame) {
        std::lock_guard<std::mutex> lk(m_mu);
        if (frame != m_orderFrame) {
            m_orderFrame = frame;
            m_order = 0;
        }
        return m_order++;
    }

    // 点是否落在该控件「可点」的区域里：先看 clip，再看 rect，再看 z。
    // reason 给的是人话，供脚本把"点了没反应"翻译成明确诊断。
    static bool hit(const WidgetRect& w, float px, float py, std::string& reason) {
        if (!w.visible) {
            reason = "outside clip rect (scrolled out / clipped by parent)";
            return false;
        }
        if (px < w.cx0 || px > w.cx1 || py < w.cy0 || py > w.cy1) {
            reason = "point outside clip rect";
            return false;
        }
        if (px < w.x0 || px > w.x1 || py < w.y0 || py > w.y1) {
            reason = "point outside widget rect";
            return false;
        }
        reason = "hit";
        return true;
    }

private:
    mutable std::mutex m_mu;
    std::unordered_map<std::string, WidgetRect> m_items;
    std::string m_pending;
    std::uint64_t m_orderFrame = 0;
    int m_order = 0;
};

inline WidgetRegistry& widgetRegistry() { return WidgetRegistry::instance(); }

inline void logRect(const char* tag, const ImVec2& a, const ImVec2& b) {
    ImGuiWindow* win = ImGui::GetCurrentWindow();
    // ⚠ 前景 DrawList 上的锚点（SplitLayout 的分隔条 / 角落抓手）打在
    //   ImGui 的默认窗口 "Debug##Default" 里，它的 ClipRect 只是某个内部
    //   调试窗口的范围，**不代表任何滚动容器**。拿它判可见性会把明明能点的
    //   分隔条误报成 VISIBLE=0（实测 SPLIT-0=(298,460)-(302,842) 被算成
    //   CLIPPED=0,382）。这类锚点没有有意义的 clip，退化为整个客户区。
    const bool implicitWindow = !win || !win->Name ||
        std::strncmp(win->Name, "Debug##Default", 14) == 0;
    const ImVec2 disp = ImGui::GetIO().DisplaySize;
    const float c0x = implicitWindow ? 0.0f : win->ClipRect.Min.x;
    const float c0y = implicitWindow ? 0.0f : win->ClipRect.Min.y;
    const float c1x = implicitWindow
        ? (disp.x > 0.0f ? disp.x : FLT_MAX) : win->ClipRect.Max.x;
    const float c1y = implicitWindow
        ? (disp.y > 0.0f ? disp.y : FLT_MAX) : win->ClipRect.Max.y;

    WidgetRect w;
    w.x0 = a.x; w.y0 = a.y; w.x1 = b.x; w.y1 = b.y;
    w.cx0 = c0x; w.cy0 = c0y; w.cx1 = c1x; w.cy1 = c1y;
    w.visible = (b.x > c0x && a.x < c1x && b.y > c0y && a.y < c1y);
    w.fullyVisible = (a.x >= c0x && b.x <= c1x && a.y >= c0y && b.y <= c1y);
    w.clippedX = std::max(0.0f, c0x - a.x) + std::max(0.0f, b.x - c1x);
    w.clippedY = std::max(0.0f, c0y - a.y) + std::max(0.0f, b.y - c1y);
    w.frame = static_cast<std::uint64_t>(ImGui::GetFrameCount());
    w.window = (win && win->Name) ? win->Name : "";
    w.order = widgetRegistry().nextOrder(w.frame);
    widgetRegistry().put(tag, w);

    // ensureVisible 的 pending 只能在「目标控件正在被绘制」这一刻消费，
    // 此时 ImGui 的当前窗口就是它所属窗口，SetScrollFromPosY 才会滚对地方。
    if (widgetRegistry().consumeEnsureVisible(tag) && win && !implicitWindow) {
        ImGui::SetScrollFromPosY(a.y - win->Pos.y, 0.5f);
    }

    if (!std::getenv("MYVK_LOG_RECTS")) return;

    struct Rect {
        float x0, y0, x1, y1;
        bool visible, fully;
    };
    static std::unordered_map<std::string, Rect> last;

    const auto it = last.find(tag);
    if (it != last.end()) {
        const Rect& r = it->second;
        constexpr float kEps = 4.0f;
        if (std::fabs(r.x0 - a.x) < kEps && std::fabs(r.y0 - a.y) < kEps &&
            std::fabs(r.x1 - b.x) < kEps && std::fabs(r.y1 - b.y) < kEps &&
            r.visible == w.visible && r.fully == w.fullyVisible) {
            return;   // 没动，不刷屏
        }
    }
    last[tag] = Rect{a.x, a.y, b.x, b.y, w.visible, w.fullyVisible};
    // ⚠ 前缀逐字不动：tools/launcher_kit.py 的 RECT_RE 靠 `center=(cx,cy)` 收尾。
    VK_LOG_INFO("%s=(%.0f,%.0f)-(%.0f,%.0f) center=(%.0f,%.0f) "
                "VISIBLE=%d FULL=%d CLIPPED=%.0f,%.0f WINDOW=%s",
                tag, a.x, a.y, b.x, b.y, (a.x + b.x) * 0.5f,
                (a.y + b.y) * 0.5f, w.visible ? 1 : 0,
                w.fullyVisible ? 1 : 0, w.clippedX, w.clippedY,
                w.window.c_str());
}

} // namespace ui
