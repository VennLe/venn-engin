#pragma once
// ============================================================
// editor/MaterialGraphPanel —— 材质节点图面板（P1：只读 + 可编辑）
//
// ------------------------------------------------------------
// 默认只读，编辑是 opt-in
// ------------------------------------------------------------
// 打开时仍然保持 P0 的 `readonly=1` 语义（MATGRAPH-OPEN 日志口径不变，
// P0 的 D3 判据继续成立）。用户点「Enable editing」或设
// `MYVK_MATERIAL_GRAPH=1` 才进入可编辑模式 —— 材质是共享资产，默认
// 只读能避免误改，也让「打开看看」这件事没有副作用。
//
// 编辑全部走 `edit()`：before/after 完整 IR JSON → MaterialGraphEditCommand
// → EditorContext::commands()。连续拖动按同 mergeKey + 500ms + 栈顶
// 三重条件合并（与 EditorApp::onFeatureParamUndo 同款）。
//
// 快回路：每次拓扑/常量改动后 foldGraphToParams() 重新折叠 13 槽，
// 供右栏 A/B 预览与 Ctrl+S 写回。绝不生成 GLSL、不编译、不产生 .spv。
// ============================================================

#include "GraphCanvas.h"

#include "material/MaterialGraph.h"

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace editor {

class EditorContext;
class MaterialGraphEditCommand;

class MaterialGraphPanel {
public:
    explicit MaterialGraphPanel(EditorContext* ctx = nullptr);

    // vmatRel：相对 assets/ 的路径，例如 "materials/crate.vmat"。
    // 返回 false 时窗口仍会打开并显示失败原因，绝不静默无反应。
    bool open(const std::string& vmatRel);
    void openEmpty();
    void draw(bool& keepOpen);
    void close();
    bool isOpen() const { return m_open; }
    const std::string& path() const { return m_path; }

    bool isDirty() const { return m_dirty; }
    bool isEditable() const { return m_editable; }
    void setEditable(bool v);
    bool save();

private:
    void setupCanvas();
    void rebuildCanvas();
    void drawToolbar();
    void drawLibrary();
    void drawInspector();
    void drawPreview();
    void drawPropertyEditor();
    void applyGraphJson(const std::string& json, bool recompute);
    void edit(const char* label, const std::string& mergeKey,
              const std::function<void(materialgraph::MaterialGraph&)>& fn);
    void pushCommand(const char* label, const std::string& mergeKey,
                     const std::string& before, const std::string& after,
                     std::uint64_t beforeDigest, std::uint64_t afterDigest);
    void doAction(GraphCanvasAction action);

    EditorContext* m_ctx = nullptr;
    bool         m_open = false;
    bool         m_loaded = false;
    bool         m_editable = false;
    bool         m_dirty = false;
    bool         m_showAB = false;
    bool         m_canvasBuilt = false;
    std::string  m_path;
    std::string  m_absPath;
    std::string  m_failure;
    std::string  m_lastKey;
    MaterialGraphEditCommand* m_lastCmd = nullptr;   // 栈持有对象的裸指针
    double       m_lastTime = 0.0;
    materialgraph::MaterialGraph       m_graph;
    materialgraph::MaterialParamsView  m_params;
    materialgraph::MaterialParamsView  m_baseline;   // A/B 的 A
    materialgraph::MGValidation        m_validation;
    std::vector<std::uint32_t>         m_selection;
    std::uint32_t m_gpuApplySlot = 0;  // P4：当前活动 GPU program 槽，0=未应用
    GraphCanvas  m_canvas;
};

}  // namespace editor
