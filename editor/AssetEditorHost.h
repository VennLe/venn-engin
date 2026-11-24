#pragma once
// ============================================================
// editor/AssetEditorHost —— 资产编辑器多标签外壳（P1）
//
// P0 是单标签空壳，P1 兑现 E24 里「框架」两个字：标签条、脏标记 `*`、
// 同路径重复打开只激活不重载、Ctrl+S 保存当前标签。
//
// ⚠ 显隐仍不在本类里存：EditorApp 那一格 panelOpen("matgraph") 才是
//   唯一真源，本类只在 draw 里跟随，避免「勾着却不显示 / 关了还画」。
// ============================================================

#include "MaterialGraphPanel.h"

#include <memory>
#include <string>
#include <vector>

namespace editor {
class EditorContext;
}

namespace editor {

class AssetEditorHost {
public:
    explicit AssetEditorHost(EditorContext& ctx);

    void openMaterial(const std::string& vmatRel);
    void openEmpty();
    void draw(bool& keepOpen);
    void close();                 // 清掉所有标签（面板表关闭时）
    void closeActive();           // 标签条上的 ×

    bool isOpen() const { return !m_panels.empty(); }
    bool isDirty() const;
    bool save();
    std::size_t tabCount() const { return m_panels.size(); }
    const std::string& currentPath() const;

private:
    void drawTabBar(bool& keepOpen);
    MaterialGraphPanel* active();
    const MaterialGraphPanel* active() const;

    EditorContext* m_ctx = nullptr;
    std::vector<std::unique_ptr<MaterialGraphPanel>> m_panels;
    int m_active = 0;
};

}  // namespace editor
