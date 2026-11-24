#include "GraphCanvas.h"

#include "DebugRects.h"

#include <imgui.h>

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace editor {
namespace {

constexpr float kNodeW      = 196.0f;
constexpr float kHeaderH    = 26.0f;
constexpr float kPortStep   = 20.0f;
constexpr float kPortRadius = 4.5f;
constexpr float kMinH       = 58.0f;
constexpr float kGridStep   = 40.0f;

const ImU32 kBg      = IM_COL32(26, 28, 34, 255);
const ImU32 kGrid    = IM_COL32(44, 47, 56, 255);
const ImU32 kNodeBg  = IM_COL32(48, 53, 64, 255);
const ImU32 kNodeSel = IM_COL32(62, 74, 96, 255);
const ImU32 kNodeEdge= IM_COL32(96, 108, 132, 255);
const ImU32 kText    = IM_COL32(224, 230, 240, 255);
const ImU32 kValue   = IM_COL32(158, 198, 238, 255);
const ImU32 kLink    = IM_COL32(130, 178, 226, 255);
const ImU32 kPort    = IM_COL32(196, 214, 240, 255);
const ImU32 kOutput  = IM_COL32(232, 178, 108, 255);

std::string tagIndex(const char* prefix, int i) {
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%s-%d", prefix, i);
    return std::string(buf);
}

}  // namespace

void GraphCanvas::clear() {
    m_nodes.clear();
    m_edges.clear();
    m_selected = -1;
    m_hover = -1;
    m_fitOnce = false;
}

void GraphCanvas::setGraph(std::vector<GraphCanvasNode> nodes,
                           std::vector<GraphCanvasEdge> edges) {
    m_nodes = std::move(nodes);
    m_edges = std::move(edges);
    m_selected = -1;
    m_hover = -1;
    m_fitOnce = false;
}

ImVec2 GraphCanvas::toScreen(const ImVec2& origin, const ImVec2& p) const {
    return ImVec2(origin.x + m_pan.x + p.x * m_zoom,
                  origin.y + m_pan.y + p.y * m_zoom);
}
ImVec2 GraphCanvas::toCanvas(const ImVec2& origin, const ImVec2& p) const {
    return ImVec2((p.x - origin.x - m_pan.x) / m_zoom,
                  (p.y - origin.y - m_pan.y) / m_zoom);
}

float GraphCanvas::nodeHeight(const GraphCanvasNode& n) const {
    const std::size_t rows = std::max(n.inputs.size(), n.outputs.size());
    return std::max(kMinH, kHeaderH + static_cast<float>(rows) * kPortStep + 8.0f);
}

int GraphCanvas::nodeIndexById(std::uint32_t id) const {
    for (std::size_t i = 0; i < m_nodes.size(); ++i)
        if (m_nodes[i].id == id) return static_cast<int>(i);
    return -1;
}

GraphCanvas::Layout GraphCanvas::layoutOf(const ImVec2& origin,
                                          const GraphCanvasNode& n) const {
    Layout l;
    // MGNode::pos 是 glm::vec2（IR 层保持中性），画布只认 ImVec2。
    const ImVec2 a = toScreen(origin, ImVec2(n.pos.x, n.pos.y));
    const float w = kNodeW * m_zoom;
    const float h = nodeHeight(n) * m_zoom;
    l.min = a;
    l.max = ImVec2(a.x + w, a.y + h);
    const float step = kPortStep * m_zoom;
    const float y0 = a.y + kHeaderH * m_zoom;
    for (std::size_t i = 0; i < n.inputs.size(); ++i)
        l.inPts.push_back(ImVec2(a.x, y0 + step * (static_cast<float>(i) + 0.5f)));
    for (std::size_t i = 0; i < n.outputs.size(); ++i)
        l.outPts.push_back(ImVec2(a.x + w,
                                  y0 + step * (static_cast<float>(i) + 0.5f)));
    return l;
}

void GraphCanvas::fit() {
    if (m_nodes.empty()) return;
    float minX = 1e9f, minY = 1e9f, maxX = -1e9f, maxY = -1e9f;
    for (const GraphCanvasNode& n : m_nodes) {
        minX = std::min(minX, n.pos.x);
        minY = std::min(minY, n.pos.y);
        maxX = std::max(maxX, n.pos.x + kNodeW);
        maxY = std::max(maxY, n.pos.y + nodeHeight(n));
    }
    m_zoom = 1.0f;
    m_pan = ImVec2(-minX + 24.0f, -minY + 24.0f);
    (void)maxX; (void)maxY;
    m_fitOnce = true;
}

void GraphCanvas::draw(const char* canvasId, const ImVec2& size) {
    if (size.x < 8.0f || size.y < 8.0f) return;
    if (!m_fitOnce) fit();

    const ImVec2 origin = ImGui::GetCursorScreenPos();
    ImDrawList* dl = ImGui::GetWindowDrawList();

    dl->AddRectFilled(origin, ImVec2(origin.x + size.x, origin.y + size.y),
                      kBg);
    const float step = kGridStep * m_zoom;
    if (step > 6.0f) {
        for (float x = std::fmod(m_pan.x, step); x < size.x; x += step)
            dl->AddLine(ImVec2(origin.x + x, origin.y),
                        ImVec2(origin.x + x, origin.y + size.y), kGrid);
        for (float y = std::fmod(m_pan.y, step); y < size.y; y += step)
            dl->AddLine(ImVec2(origin.x, origin.y + y),
                        ImVec2(origin.x + size.x, origin.y + y), kGrid);
    }

    // 只读画布：只接收缩放/平移/点选，不接收任何编辑手势。
    ImGui::InvisibleButton(
        canvasId, size,
        ImGuiButtonFlags_MouseButtonLeft |
        ImGuiButtonFlags_MouseButtonMiddle |
        ImGuiButtonFlags_MouseButtonRight);
    const bool hovered = ImGui::IsItemHovered();
    const ImVec2 itemMin = ImGui::GetItemRectMin();
    const ImVec2 itemMax = ImGui::GetItemRectMax();
    logRect("MG-CANVAS", itemMin, itemMax);

    ImGuiIO& io = ImGui::GetIO();
    if (hovered && io.MouseWheel != 0.0f) {
        const ImVec2 before = toCanvas(origin, io.MousePos);
        m_zoom = std::clamp(m_zoom * (1.0f + io.MouseWheel * 0.12f),
                            0.35f, 2.5f);
        const ImVec2 after = toCanvas(origin, io.MousePos);
        m_pan.x += (after.x - before.x) * m_zoom;
        m_pan.y += (after.y - before.y) * m_zoom;
    }
    if (hovered && (ImGui::IsMouseDragging(ImGuiMouseButton_Middle) ||
                    ImGui::IsMouseDragging(ImGuiMouseButton_Right))) {
        m_pan.x += io.MouseDelta.x;
        m_pan.y += io.MouseDelta.y;
    }

    std::vector<Layout> layouts;
    layouts.reserve(m_nodes.size());
    for (const GraphCanvasNode& n : m_nodes)
        layouts.push_back(layoutOf(origin, n));

    // 命中测试（只读：只改选中态，不改图）。
    m_hover = -1;
    if (hovered) {
        for (int i = static_cast<int>(layouts.size()) - 1; i >= 0; --i) {
            const Layout& l = layouts[i];
            if (io.MousePos.x >= l.min.x && io.MousePos.x <= l.max.x &&
                io.MousePos.y >= l.min.y && io.MousePos.y <= l.max.y) {
                m_hover = i;
                break;
            }
        }
    }
    if (hovered && ImGui::IsItemClicked(ImGuiMouseButton_Left))
        m_selected = m_hover;

    dl->PushClipRect(itemMin, itemMax, true);

    // 连线：三次贝塞尔，控制点沿水平方向推开。
    for (const GraphCanvasEdge& e : m_edges) {
        const int fi = nodeIndexById(e.from);
        const int ti = nodeIndexById(e.to);
        if (fi < 0 || ti < 0) continue;
        const Layout& a = layouts[fi];
        const Layout& b = layouts[ti];
        if (e.fromPort >= a.outPts.size() || e.toPort >= b.inPts.size()) continue;
        const ImVec2 p0 = a.outPts[e.fromPort];
        const ImVec2 p3 = b.inPts[e.toPort];
        const float bend = std::clamp(std::fabs(p3.x - p0.x) * 0.45f,
                                      32.0f, 180.0f) * m_zoom;
        dl->AddBezierCubic(p0, ImVec2(p0.x + bend, p0.y),
                           ImVec2(p3.x - bend, p3.y), p3,
                           kLink, 1.8f * m_zoom);
    }

    int portTag = 0;
    bool firstNodeTagged = false;
    bool firstPortTagged = false;
    for (std::size_t i = 0; i < m_nodes.size(); ++i) {
        const GraphCanvasNode& n = m_nodes[i];
        const Layout& l = layouts[i];
        const bool selected = (static_cast<int>(i) == m_selected);
        dl->AddRectFilled(l.min, l.max,
                          selected ? kNodeSel : kNodeBg, 6.0f * m_zoom);
        dl->AddRect(l.min, l.max, kNodeEdge, 6.0f * m_zoom, 0,
                    selected ? 2.2f : 1.2f);

        if (m_zoom > 0.5f) {
            dl->AddText(ImVec2(l.min.x + 9.0f, l.min.y + 6.0f),
                        kText, n.title.c_str());
            if (!n.value.empty())
                dl->AddText(ImVec2(l.min.x + 9.0f,
                                   l.min.y + kHeaderH * m_zoom + 2.0f),
                            kValue, n.value.c_str());
        }

        const std::string nodeTag = tagIndex("MG-NODE", static_cast<int>(i));
        logRect(nodeTag.c_str(), l.min, l.max);
        if (!firstNodeTagged) {
            logRect("MG-NODE", l.min, l.max);
            firstNodeTagged = true;
        }

        for (std::size_t p = 0; p < l.inPts.size(); ++p) {
            const ImVec2& q = l.inPts[p];
            dl->AddCircleFilled(q, kPortRadius * m_zoom, kPort);
            const ImVec2 a(q.x - kPortRadius, q.y - kPortRadius);
            const ImVec2 b(q.x + kPortRadius, q.y + kPortRadius);
            const std::string pt = tagIndex("MG-PORT", portTag++);
            logRect(pt.c_str(), a, b);
            if (!firstPortTagged) {
                logRect("MG-PORT", a, b);
                firstPortTagged = true;
            }
            if (m_zoom > 0.6f && p < n.inputs.size())
                dl->AddText(ImVec2(q.x + 8.0f, q.y - 7.0f),
                            kText, n.inputs[p].c_str());
        }
        for (std::size_t p = 0; p < l.outPts.size(); ++p) {
            const ImVec2& q = l.outPts[p];
            dl->AddCircleFilled(q, kPortRadius * m_zoom, kOutput);
            const ImVec2 a(q.x - kPortRadius, q.y - kPortRadius);
            const ImVec2 b(q.x + kPortRadius, q.y + kPortRadius);
            const std::string pt = tagIndex("MG-PORT", portTag++);
            logRect(pt.c_str(), a, b);
            if (!firstPortTagged) {
                logRect("MG-PORT", a, b);
                firstPortTagged = true;
            }
        }
    }
    dl->PopClipRect();
}

}  // namespace editor
