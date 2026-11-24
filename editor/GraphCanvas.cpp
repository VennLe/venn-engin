#include "GraphCanvas.h"

#include "DebugRects.h"
#include "Localization.h"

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
const ImU32 kComment = IM_COL32(88, 74, 52, 90);
const ImU32 kBox     = IM_COL32(120, 180, 240, 255);
const ImU32 kPending = IM_COL32(232, 178, 108, 255);

std::string tagIndex(const char* prefix, int i) {
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%s-%d", prefix, i);
    return std::string(buf);
}

bool selected(const std::vector<std::uint32_t>& sel, std::uint32_t id) {
    return std::find(sel.begin(), sel.end(), id) != sel.end();
}

}  // namespace

void GraphCanvas::clear() {
    m_nodes.clear();
    m_edges.clear();
    m_comments.clear();
    m_selection.clear();
    m_selected = -1;
    m_hover = -1;
    m_fitOnce = false;
    m_dragNode = -1;
    m_boxSelect = false;
    m_linkFromNode = -1;
}

void GraphCanvas::setGraph(std::vector<GraphCanvasNode> nodes,
                           std::vector<GraphCanvasEdge> edges) {
    m_nodes = std::move(nodes);
    m_edges = std::move(edges);
    m_comments.clear();
    m_selection.clear();
    m_selected = -1;
    m_hover = -1;
    m_fitOnce = false;
}

void GraphCanvas::applyGraph(const std::vector<GraphCanvasNode>& nodes,
                             const std::vector<GraphCanvasEdge>& edges) {
    // 保留选中态：按 id 重新映射，不重置 pan/zoom。
    m_nodes = nodes;
    m_edges = edges;
    m_selected = -1;
    for (std::size_t i = 0; i < m_nodes.size(); ++i)
        if (!m_selection.empty() && m_nodes[i].id == m_selection.front())
            m_selected = static_cast<int>(i);
    m_dragNode = -1;
    m_boxSelect = false;
}

void GraphCanvas::setSelection(const std::vector<std::uint32_t>& ids) {
    m_selection = ids;
    m_selected = -1;
    if (!ids.empty()) {
        for (std::size_t i = 0; i < m_nodes.size(); ++i)
            if (m_nodes[i].id == ids.front()) { m_selected = static_cast<int>(i); break; }
    }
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

bool GraphCanvas::hitPort(const ImVec2& origin,
                          const std::vector<Layout>& layouts,
                          const ImVec2& screen, int& nodeIdx,
                          std::uint32_t& port, bool& isOutput) const {
    (void)origin;
    const float r = kPortRadius * m_zoom + 5.0f;
    for (int i = static_cast<int>(layouts.size()) - 1; i >= 0; --i) {
        const Layout& l = layouts[i];
        for (std::size_t p = 0; p < l.inPts.size(); ++p) {
            const ImVec2& q = l.inPts[p];
            if (std::fabs(screen.x - q.x) <= r && std::fabs(screen.y - q.y) <= r) {
                nodeIdx = i; port = static_cast<std::uint32_t>(p);
                isOutput = false; return true;
            }
        }
        for (std::size_t p = 0; p < l.outPts.size(); ++p) {
            const ImVec2& q = l.outPts[p];
            if (std::fabs(screen.x - q.x) <= r && std::fabs(screen.y - q.y) <= r) {
                nodeIdx = i; port = static_cast<std::uint32_t>(p);
                isOutput = true; return true;
            }
        }
    }
    return false;
}

void GraphCanvas::fit() {
    if (m_nodes.empty()) return;
    float minX = 1e9f, minY = 1e9f;
    for (const GraphCanvasNode& n : m_nodes) {
        minX = std::min(minX, n.pos.x);
        minY = std::min(minY, n.pos.y);
    }
    m_zoom = 1.0f;
    m_pan = ImVec2(-minX + 24.0f, -minY + 24.0f);
    m_fitOnce = true;
}

// ------------------------------------------------------------
// 编辑态输入：多选 / 框选 / 拖动 / 端口连线 / 右键菜单
// ------------------------------------------------------------
void GraphCanvas::drawEditableInput(const ImVec2& origin,
                                    const ImVec2& itemMin,
                                    const ImVec2& itemMax,
                                    const std::vector<Layout>& layouts) {
    ImGuiIO& io = ImGui::GetIO();
    (void)itemMin; (void)itemMax;

    if (ImGui::IsItemClicked(ImGuiMouseButton_Left)) {
        int pi = -1;
        std::uint32_t pp = 0;
        bool isOut = false;
        const bool onPort = hitPort(origin, layouts, io.MousePos, pi, pp, isOut);

        if (onPort && isOut) {
            m_linkFromNode = pi;
            m_linkFromPort = pp;
        } else if (onPort && !isOut && m_linkFromNode >= 0) {
            if (m_linkFromNode != pi && m_cb.onConnect)
                m_cb.onConnect(m_nodes[m_linkFromNode].id, m_linkFromPort,
                               m_nodes[pi].id, pp);
            m_linkFromNode = -1;
        } else if (m_hover >= 0) {
            const std::uint32_t id = m_nodes[m_hover].id;
            if (io.KeyCtrl) {
                auto it = std::find(m_selection.begin(), m_selection.end(), id);
                if (it != m_selection.end()) m_selection.erase(it);
                else m_selection.push_back(id);
            } else if (!selected(m_selection, id)) {
                m_selection.assign(1, id);
            }
            m_selected = m_hover;
            m_dragNode = m_hover;
            m_dragOffset = ImVec2(
                io.MousePos.x - layouts[m_hover].min.x,
                io.MousePos.y - layouts[m_hover].min.y);
            m_dragMoved = false;
            if (m_cb.onSelection) m_cb.onSelection(m_selection);
        } else {
            m_selection.clear();
            m_selected = -1;
            m_linkFromNode = -1;
            m_boxSelect = true;
            m_boxStart = io.MousePos;
            m_boxEnd = io.MousePos;
            if (m_cb.onSelection) m_cb.onSelection(m_selection);
        }
    }

    if (ImGui::IsItemActive()) {
        if (m_dragNode >= 0) {
            // 用 IsItemActive 而不是 IsMouseDragging：拖到画布外时前者
            // 仍然成立，后者会中途断开（节点卡在边界上）。
            const ImVec2 p = toCanvas(origin,
                ImVec2(io.MousePos.x - m_dragOffset.x,
                       io.MousePos.y - m_dragOffset.y));
            const glm::vec2 old = m_nodes[m_dragNode].pos;
            if (std::fabs(p.x - old.x) > 0.01f ||
                std::fabs(p.y - old.y) > 0.01f) {
                m_nodes[m_dragNode].pos = glm::vec2(p.x, p.y);
                m_dragMoved = true;
            }
        } else if (m_boxSelect) {
            m_boxEnd = io.MousePos;
        }
    }

    if (ImGui::IsMouseReleased(ImGuiMouseButton_Left)) {
        if (m_dragNode >= 0 && m_dragMoved && m_cb.onNodeMove) {
            const GraphCanvasNode& n = m_nodes[m_dragNode];
            m_cb.onNodeMove(n.id, n.pos);
        }
        if (m_boxSelect) {
            const float x0 = std::min(m_boxStart.x, m_boxEnd.x);
            const float y0 = std::min(m_boxStart.y, m_boxEnd.y);
            const float x1 = std::max(m_boxStart.x, m_boxEnd.x);
            const float y1 = std::max(m_boxStart.y, m_boxEnd.y);
            m_selection.clear();
            if (x1 - x0 > 3.0f || y1 - y0 > 3.0f) {
                for (std::size_t i = 0; i < layouts.size(); ++i) {
                    const Layout& l = layouts[i];
                    if (l.min.x <= x1 && l.max.x >= x0 &&
                        l.min.y <= y1 && l.max.y >= y0)
                        m_selection.push_back(m_nodes[i].id);
                }
            }
            m_selected = m_selection.empty() ? -1
                       : nodeIndexById(m_selection.front());
            if (m_cb.onSelection) m_cb.onSelection(m_selection);
        }
        m_dragNode = -1;
        m_dragMoved = false;
        m_boxSelect = false;
    }

    if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) {
        m_contextPos = toCanvas(origin, io.MousePos);
        ImGui::OpenPopup("##mg_canvas_ctx");
    }
}

void GraphCanvas::drawContextMenu(const ImVec2& origin) {
    (void)origin;
    if (!ImGui::BeginPopup("##mg_canvas_ctx")) return;
    if (ImGui::BeginMenu(TR("Add node"))) {
        for (const GraphCanvasPaletteItem& item : m_palette)
            if (ImGui::MenuItem(item.label.c_str()) && m_cb.onAddNode)
                m_cb.onAddNode(item.key, glm::vec2(m_contextPos.x,
                                                   m_contextPos.y));
        ImGui::EndMenu();
    }
    ImGui::Separator();
    if (ImGui::MenuItem(TR("Delete selection")) && m_cb.onAction)
        m_cb.onAction(GraphCanvasAction::DeleteSelection);
    if (ImGui::MenuItem(TR("Duplicate selection")) && m_cb.onAction)
        m_cb.onAction(GraphCanvasAction::DuplicateSelection);
    ImGui::Separator();
    if (ImGui::MenuItem(TR("Auto layout")) && m_cb.onAction)
        m_cb.onAction(GraphCanvasAction::AutoLayout);
    if (ImGui::MenuItem(TR("Reset view")) && m_cb.onAction)
        m_cb.onAction(GraphCanvasAction::ResetView);
    ImGui::EndPopup();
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

    if (m_editable) {
        drawEditableInput(origin, itemMin, itemMax, layouts);
    } else if (hovered && ImGui::IsItemClicked(ImGuiMouseButton_Left)) {
        // P0 只读分支逐行保持原样：单选、不进撤销、不回调。
        m_selected = m_hover;
    }

    dl->PushClipRect(itemMin, itemMax, true);

    // 注释框（纯视觉，画在最底层）
    for (const GraphCanvasComment& c : m_comments) {
        const ImVec2 a = toScreen(origin, ImVec2(c.pos.x, c.pos.y));
        const ImVec2 b(a.x + c.size.x * m_zoom, a.y + c.size.y * m_zoom);
        dl->AddRectFilled(a, b, kComment, 4.0f);
        dl->AddText(ImVec2(a.x + 8.0f, a.y + 6.0f), kValue, c.text.c_str());
    }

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

    // 正在拖的连线预览
    if (m_editable && m_linkFromNode >= 0 &&
        m_linkFromNode < static_cast<int>(layouts.size()) &&
        m_linkFromPort < layouts[m_linkFromNode].outPts.size()) {
        dl->AddLine(layouts[m_linkFromNode].outPts[m_linkFromPort],
                    io.MousePos, kPending, 2.0f);
    }

    int portTag = 0;
    bool firstNodeTagged = false;
    bool firstPortTagged = false;
    for (std::size_t i = 0; i < m_nodes.size(); ++i) {
        const GraphCanvasNode& n = m_nodes[i];
        const Layout& l = layouts[i];
        const bool isSel = m_editable ? selected(m_selection, n.id)
                                     : (static_cast<int>(i) == m_selected);
        dl->AddRectFilled(l.min, l.max,
                          isSel ? kNodeSel : kNodeBg, 6.0f * m_zoom);
        dl->AddRect(l.min, l.max, kNodeEdge, 6.0f * m_zoom, 0,
                    isSel ? 2.2f : 1.2f);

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

    if (m_editable) {
        if (m_boxSelect) {
            ImGui::GetWindowDrawList()->AddRect(
                ImVec2(std::min(m_boxStart.x, m_boxEnd.x),
                       std::min(m_boxStart.y, m_boxEnd.y)),
                ImVec2(std::max(m_boxStart.x, m_boxEnd.x),
                       std::max(m_boxStart.y, m_boxEnd.y)),
                kBox, 0.0f, 0, 1.5f);
        }
        drawContextMenu(origin);
    }
}

}  // namespace editor
