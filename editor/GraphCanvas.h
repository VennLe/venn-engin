#pragma once
// ============================================================
// editor/GraphCanvas —— 公共节点画布控件（第一版：只读）
//
// ------------------------------------------------------------
// 为什么抽这一层
// ------------------------------------------------------------
// 仓库里 AnimatorGraphPanel / CurveEditorPanel / TimelineEditorWindow /
// UiEditorWindow 各自写了一份 ImDrawList 交互（背景、缩放平移、命中、
// 贝塞尔连线）。材质节点图不该再抄第五份。这一版把**只读渲染 +
// 缩放平移 + 命中测试 + logRect 锚点**抽出来，调用方只提供中性的
// GraphCanvasNode / GraphCanvasEdge，不认识材质 IR。
//
// ⚠ P0 边界：本控件**不允许编辑**。没有增删节点、连线、拖动节点的
//   入口；`readOnly()` 恒为 true。P1 接可编辑能力时再加命令/撤销，
//   那时也不该把编辑逻辑塞回控件里（控件只报命中结果）。
//
// 稳定锚点：MG-CANVAS / MG-NODE / MG-NODE-<i> / MG-PORT / MG-PORT-<i>。
// 前三个不带后缀的「总锚点」是为了让 launcher_kit.wait_rect 的整词
// 匹配能拿到值（带下标的 tag 不会被 "MG-NODE" 命中）。
// ============================================================

#include <imgui.h>
#include <glm/glm.hpp>

#include <cstdint>
#include <string>
#include <vector>

namespace editor {

struct GraphCanvasNode {
    std::uint32_t id = 0;
    std::string   title;
    std::string   value;                 // 常量摘要，画在节点主体里
    std::vector<std::string> inputs;    // 端口标签（决定节点高度）
    std::vector<std::string> outputs;
    glm::vec2     pos{0.0f};            // 画布坐标
};

struct GraphCanvasEdge {
    std::uint32_t from = 0, fromPort = 0;
    std::uint32_t to   = 0, toPort   = 0;
};

class GraphCanvas {
public:
    void setGraph(std::vector<GraphCanvasNode> nodes,
                  std::vector<GraphCanvasEdge> edges);
    void clear();
    void draw(const char* canvasId, const ImVec2& size);

    bool readOnly() const { return true; }
    int  selectedNode() const { return m_selected; }
    void fit();

private:
    struct Layout {
        ImVec2 min, max;                 // 屏幕坐标下的节点框
        std::vector<ImVec2> inPts, outPts;
    };

    ImVec2 toScreen(const ImVec2& origin, const ImVec2& p) const;
    ImVec2 toCanvas(const ImVec2& origin, const ImVec2& p) const;
    float  nodeHeight(const GraphCanvasNode& n) const;
    Layout layoutOf(const ImVec2& origin, const GraphCanvasNode& n) const;
    int    nodeIndexById(std::uint32_t id) const;

    std::vector<GraphCanvasNode> m_nodes;
    std::vector<GraphCanvasEdge> m_edges;
    ImVec2 m_pan{0.0f, 0.0f};
    float  m_zoom = 1.0f;
    bool   m_fitOnce = false;
    int    m_hover = -1;
    int    m_selected = -1;
};

}  // namespace editor
