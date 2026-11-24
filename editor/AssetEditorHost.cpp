#include "AssetEditorHost.h"

#include "DebugRects.h"
#include "EditorContext.h"
#include "Localization.h"

#include "core/Logger.h"

#include <imgui.h>

#include <algorithm>
#include <filesystem>

namespace editor {
namespace {

const std::string kEmptyPath;

std::string shortName(const std::string& path) {
    if (path.empty()) return std::string("(empty)");
    namespace fs = std::filesystem;
    return fs::path(path).filename().string();
}

}  // namespace

AssetEditorHost::AssetEditorHost(EditorContext& ctx) : m_ctx(&ctx) {}

MaterialGraphPanel* AssetEditorHost::active() {
    if (m_panels.empty()) return nullptr;
    m_active = std::clamp(m_active, 0,
                          static_cast<int>(m_panels.size()) - 1);
    return m_panels[static_cast<std::size_t>(m_active)].get();
}

const MaterialGraphPanel* AssetEditorHost::active() const {
    if (m_panels.empty()) return nullptr;
    const int i = std::clamp(m_active, 0,
                             static_cast<int>(m_panels.size()) - 1);
    return m_panels[static_cast<std::size_t>(i)].get();
}

void AssetEditorHost::openMaterial(const std::string& vmatRel) {
    // 同路径已开 → 只激活，绝不重载（会丢掉未保存的编辑）。
    for (std::size_t i = 0; i < m_panels.size(); ++i) {
        if (m_panels[i]->path() == vmatRel) {
            m_active = static_cast<int>(i);
            VK_LOG_INFO("MATGRAPH-TAB activate=%zu total=%zu path=%s",
                        i, m_panels.size(), vmatRel.c_str());
            return;
        }
    }
    auto p = std::make_unique<MaterialGraphPanel>(m_ctx);
    (void)p->open(vmatRel);
    m_panels.push_back(std::move(p));
    m_active = static_cast<int>(m_panels.size()) - 1;
    VK_LOG_INFO("MATGRAPH-TAB open=%zu total=%zu path=%s",
                m_panels.size() - 1, m_panels.size(), vmatRel.c_str());
}

void AssetEditorHost::openEmpty() {
    auto p = std::make_unique<MaterialGraphPanel>(m_ctx);
    p->openEmpty();
    m_panels.push_back(std::move(p));
    m_active = static_cast<int>(m_panels.size()) - 1;
}

void AssetEditorHost::close() {
    m_panels.clear();
    m_active = 0;
}

void AssetEditorHost::closeActive() {
    if (m_panels.empty()) return;
    const int i = std::clamp(m_active, 0,
                             static_cast<int>(m_panels.size()) - 1);
    VK_LOG_INFO("MATGRAPH-TAB close=%d path=%s", i,
                m_panels[static_cast<std::size_t>(i)]->path().c_str());
    m_panels.erase(m_panels.begin() + i);
    m_active = m_panels.empty() ? 0
             : std::clamp(i, 0, static_cast<int>(m_panels.size()) - 1);
}

bool AssetEditorHost::isDirty() const {
    for (const auto& p : m_panels)
        if (p->isDirty()) return true;
    return false;
}

bool AssetEditorHost::save() {
    MaterialGraphPanel* p = active();
    if (!p) return false;
    const bool ok = p->save();
    VK_LOG_INFO("MATGRAPH-SAVE-ALL ok=%d tabs=%zu", ok ? 1 : 0,
                m_panels.size());
    return ok;
}

const std::string& AssetEditorHost::currentPath() const {
    const MaterialGraphPanel* p = active();
    return p ? p->path() : kEmptyPath;
}

void AssetEditorHost::drawTabBar(bool& keepOpen) {
    if (m_panels.empty()) return;
    bool firstTagged = false;
    for (std::size_t i = 0; i < m_panels.size(); ++i) {
        const bool isActive = (static_cast<int>(i) == m_active);
        const std::string label = shortName(m_panels[i]->path()) +
                                  (m_panels[i]->isDirty() ? " *" : "") +
                                  "##mgtab" + std::to_string(i);
        ImGui::PushID(static_cast<int>(i));
        // 不用 TabItemButton：它必须在 BeginTabBar 里，且第二参数是 flags
        // 不是「是否选中」。这里手绘标签，与 ViewportTabs.cpp 同款。
        if (isActive)
            ImGui::PushStyleColor(ImGuiCol_Button,
                                  ImVec4(0.24f, 0.38f, 0.58f, 1.0f));
        if (ImGui::Button(label.c_str())) {
            m_active = static_cast<int>(i);
        }
        if (isActive) ImGui::PopStyleColor();
        if (!firstTagged) {
            logRect("MG-TAB", ImGui::GetItemRectMin(),
                    ImGui::GetItemRectMax());
            firstTagged = true;
        }
        ImGui::SameLine();
        if (ImGui::SmallButton("x")) {
            closeActive();
            ImGui::PopID();
            if (m_panels.empty()) { keepOpen = false; return; }
            return;   // 本帧标签数组已变，别继续遍历
        }
        ImGui::SameLine();
        ImGui::PopID();
    }
    ImGui::NewLine();
}

void AssetEditorHost::draw(bool& keepOpen) {
    if (!keepOpen) {
        close();
        return;
    }
    if (m_panels.empty()) return;
    drawTabBar(keepOpen);
    if (!keepOpen || m_panels.empty()) return;
    MaterialGraphPanel* p = active();
    if (p) p->draw(keepOpen);
}

}  // namespace editor
