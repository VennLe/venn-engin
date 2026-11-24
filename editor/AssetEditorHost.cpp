#include "AssetEditorHost.h"

namespace editor {

void AssetEditorHost::openMaterial(const std::string& vmatRel) {
    (void)m_panel.open(vmatRel);   // 失败时面板自己会显示原因
}

void AssetEditorHost::openEmpty() {
    m_panel.openEmpty();
}

void AssetEditorHost::draw(bool& keepOpen) {
    if (!keepOpen) {
        m_panel.close();
        return;
    }
    m_panel.draw(keepOpen);
}

void AssetEditorHost::close() {
    m_panel.close();
}

}  // namespace editor
