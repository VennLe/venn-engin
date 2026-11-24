#pragma once
// ============================================================
// editor/AssetEditorHost —— 资产编辑器多标签外壳（P0 第一版）
//
// E24 规划里它就是「材质节点图 / 曲线编辑器」共用的宿主。P0 只挂
// 一个材质标签，但把「请求 → 打开标签 → 显隐由面板表唯一真源驱动」
// 这条链先立起来，P1 加第二个编辑器时不必重排窗口逻辑。
//
// ⚠ 显隐不在本类里存：EditorApp 那一格 panelOpen("matgraph") 才是
//   唯一真源，本类只在 draw 里跟随，避免「勾着却不显示 / 关了还画」。
// ============================================================

#include "MaterialGraphPanel.h"

#include <string>

namespace editor {

class AssetEditorHost {
public:
    void openMaterial(const std::string& vmatRel);
    void openEmpty();
    void draw(bool& keepOpen);
    void close();
    bool isOpen() const { return m_panel.isOpen(); }
    const std::string& currentPath() const { return m_panel.path(); }

private:
    MaterialGraphPanel m_panel;
};

}  // namespace editor
