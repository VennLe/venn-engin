#pragma once
// ============================================================
// editor/GraphCanvas —— 公共节点画布控件（P1：只读 + 可编辑双模）
//
// ------------------------------------------------------------
// P0 → P1 的变化
// ------------------------------------------------------------
// P0 的 `readOnly()` 恒为 true。P1 增加 `setEditable(bool)`：
//   · **默认仍为只读**——材质图窗口打开时保持 P0 的 readonly=1 语义，
//     编辑是显式 opt-in，避免误改资产，也让 P0 的 D3 判据继续成立；
//   · 只读分支逐行保持 P0 行为（缩放/平移/单选/三个锚点不变）；
//   · 可编辑分支增加多选、框选、拖动、端口连线、右键菜单、自动排布。
//
// ⚠ 控件**只报命中结果**，不认识材质 IR、不写撤销、不碰磁盘。所有
//   业务动作通过 Callbacks 交给上层 MaterialGraphPanel。这一点是 P0
//   头文件里就写下的边界，P1 依旧遵守。
//
// 稳定锚点（P0 保留）：MG-CANVAS / MG-NODE / MG-PORT（+ 带下标版本）。
// 不带后缀的「总锚点」是给 launcher_kit.wait_rect 整词匹配用的。
// ============================================================

#include <imgui.h>
#include <glm/glm.hpp>

#include <cstdint>
#include <functional>
#include <string>
#include <utility>
#include <vector>

namespace editor {

struct GraphCanvasNode {
    std::uint32_t id = 0;
    std::string   title;
    std::string   value;
    std::vector<std::string> inputs;
    std::vector<std::string> outputs;
    glm::vec2     pos{0.0f};            // 画布坐标（节点左上角）
};

struct GraphCanvasEdge {
    std::uint32_t from = 0, fromPort = 0;
    std::uint32_t to   = 0, toPort   = 0;
};

enum class GraphCanvasAction {
    DeleteSelection,
    DuplicateSelection,
    AutoLayout,
    ResetView,
};

struct GraphCanvasPaletteItem {
    std::string key;      // 交给 onAddNode 的技术标识符
    std::string label;    // 菜单显示
};

// 注释框：纯视觉，由上层把 IR 的 meta 投影过来。
struct GraphCanvasComment {
    glm::vec2   pos{0.0f};
    glm::vec2   size{220.0f, 96.0f};
    std::string text;
};

struct GraphCanvasCallbacks {
    std::function<void(const std::vector<std::uint32_t>&)> onSelection;
    std::function<void(std::uint32_t id, const glm::vec2& pos)> onNodeMove;
    std::function<void(std::uint32_t from, std::uint32_t fromPort,
                       std::uint32_t to, std::uint32_t toPort)> onConnect;
    std::function<void(const std::string& key, const glm::vec2& pos)> onAddNode;
    std::function<void(GraphCanvasAction)> onAction;
};

class GraphCanvas {
public:
    void setGraph(std::vector<GraphCanvasNode> nodes,
                  std::vector<GraphCanvasEdge> edges);
    // 只更新位置/标题/值，**不重置选中态与 fit**（编辑态每帧同步时用）。
    void applyGraph(const std::vector<GraphCanvasNode>& nodes,
                    const std::vector<GraphCanvasEdge>& edges);
    void clear();
    void draw(const char* canvasId, const ImVec2& size);

    void setEditable(bool v) { m_editable = v; }
    bool readOnly() const { return !m_editable; }
    void setCallbacks(GraphCanvasCallbacks cb) { m_cb = std::move(cb); }
    void setPalette(std::vector<GraphCanvasPaletteItem> items) {
        m_palette = std::move(items);
    }
    void setComments(std::vector<GraphCanvasComment> frames) {
        m_comments = std::move(frames);
    }

    const std::vector<std::uint32_t>& selection() const { return m_selection; }
    void setSelection(const std::vector<std::uint32_t>& ids);
    int  selectedNode() const { return m_selected; }
    void fit();

private:
    struct Layout {
        ImVec2 min, max;
        std::vector<ImVec2> inPts, outPts;
    };

    ImVec2 toScreen(const ImVec2& origin, const ImVec2& p) const;
    ImVec2 toCanvas(const ImVec2& origin, const ImVec2& p) const;
    float  nodeHeight(const GraphCanvasNode& n) const;
    Layout layoutOf(const ImVec2& origin, const GraphCanvasNode& n) const;
    int    nodeIndexById(std::uint32_t id) const;
    bool   hitPort(const ImVec2& origin, const std::vector<Layout>& layouts,
                   const ImVec2& screen, int& nodeIdx, std::uint32_t& port,
                   bool& isOutput) const;
    void   drawEditableInput(const ImVec2& origin, const ImVec2& itemMin,
                             const ImVec2& itemMax,
                             const std::vector<Layout>& layouts);
    void   drawContextMenu(const ImVec2& origin);

    std::vector<GraphCanvasNode> m_nodes;
    std::vector<GraphCanvasEdge> m_edges;
    std::vector<GraphCanvasPaletteItem> m_palette;
    std::vector<GraphCanvasComment> m_comments;
    GraphCanvasCallbacks m_cb;
    std::vector<std::uint32_t> m_selection;
    ImVec2 m_pan{0.0f, 0.0f};
    float  m_zoom = 1.0f;
    bool   m_fitOnce = false;
    bool   m_editable = false;
    int    m_hover = -1;
    int    m_selected = -1;

    // 编辑态交互状态
    int    m_dragNode = -1;
    ImVec2 m_dragOffset{0.0f, 0.0f};
    bool   m_dragMoved = false;
    bool   m_boxSelect = false;
    ImVec2 m_boxStart{0.0f, 0.0f};
    ImVec2 m_boxEnd{0.0f, 0.0f};
    int    m_linkFromNode = -1;      // 节点下标
    std::uint32_t m_linkFromPort = 0;
    ImVec2 m_contextPos{0.0f, 0.0f};
};

}  // namespace editor
