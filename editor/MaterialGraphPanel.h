#pragma once
// ============================================================
// editor/MaterialGraphPanel —— 材质节点图只读面板（P0）
//
// P0 只做一件事：把一个已有 `.vmat` 的参数画成一张等价节点图。
// 不写回参数、不生成 GLSL、不编译、不产生任何 .spv，画布也不允许编辑。
// 参数化材质仍是唯一真源 —— 这张图只是它的另一种视图。
// ============================================================

#include "GraphCanvas.h"

#include "material/MaterialGraph.h"

#include <string>

namespace editor {

class MaterialGraphPanel {
public:
    // vmatRel：相对 assets/ 的路径，例如 "assets/materials/crate.vmat"。
    // 返回 false 时窗口仍会打开并显示失败原因，绝不静默无反应。
    bool open(const std::string& vmatRel);
    // 空手开窗（View 菜单 / 托盘）：显示提示，而不是静默无反应。
    void openEmpty();
    void draw(bool& keepOpen);
    void close();
    bool isOpen() const { return m_open; }
    const std::string& path() const { return m_path; }

private:
    void rebuildCanvas();
    void drawLibrary();
    void drawInspector();

    bool         m_open = false;
    bool         m_loaded = false;
    std::string  m_path;
    std::string  m_failure;
    materialgraph::MaterialGraph       m_graph;
    materialgraph::MaterialParamsView  m_params;
    materialgraph::MGValidation        m_validation;
    GraphCanvas  m_canvas;
};

}  // namespace editor
