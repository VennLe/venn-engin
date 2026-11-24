#include "MaterialGraphPanel.h"

#include "DebugRects.h"
#include "Localization.h"

#include "core/Logger.h"

#include <imgui.h>

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace editor {
namespace {

std::string readTextFile(const std::string& rel) {
    // rel 的口径是「相对 assets/」（ContentBrowser 的
    // makeAssetRelative 就是这么给的），但自动化也可能直接塞一个
    // "assets/..." 前缀；cwd 又可能是 build/bin 或源码根。四种候选
    // 一起试，避免「面板开了却说找不到文件」这类假故障。
    namespace fs = std::filesystem;
    const std::string candidates[] = {
        rel,
        "assets/" + rel,
        "../" + rel,
        "../assets/" + rel,
    };
    for (const std::string& p : candidates) {
        std::error_code ec;
        if (!fs::is_regular_file(p, ec)) continue;
        std::ifstream f(p, std::ios::binary);
        if (!f) continue;
        std::ostringstream ss;
        ss << f.rdbuf();
        return ss.str();
    }
    return std::string();
}

std::string valueSummary(const materialgraph::MGValue& v) {
    char buf[128];
    switch (v.type) {
        case materialgraph::MGType::Float:
            std::snprintf(buf, sizeof(buf), "%.4f", static_cast<double>(v.f[0]));
            return std::string(buf);
        case materialgraph::MGType::Vec3:
            std::snprintf(buf, sizeof(buf), "(%.3f, %.3f, %.3f)",
                          static_cast<double>(v.f[0]), static_cast<double>(v.f[1]),
                          static_cast<double>(v.f[2]));
            return std::string(buf);
        case materialgraph::MGType::Vec4:
            std::snprintf(buf, sizeof(buf), "(%.3f, %.3f, %.3f, %.3f)",
                          static_cast<double>(v.f[0]), static_cast<double>(v.f[1]),
                          static_cast<double>(v.f[2]), static_cast<double>(v.f[3]));
            return std::string(buf);
        case materialgraph::MGType::Bool:
            return v.b ? "true" : "false";
        default:
            return v.s.empty() ? std::string("-") : v.s;
    }
}

}  // namespace

bool MaterialGraphPanel::open(const std::string& vmatRel) {
    m_path = vmatRel;
    m_open = true;
    m_loaded = false;
    m_failure.clear();
    m_canvas.clear();

    const std::string text = readTextFile(vmatRel);
    if (text.empty()) {
        m_failure = "file-not-found";
        VK_LOG_WARN("MATGRAPH-OPEN path=%s state=failed reason=%s readonly=1",
                    vmatRel.c_str(), m_failure.c_str());
        return false;
    }
    if (!materialgraph::paramsFromVmatJson(text, m_params)) {
        m_failure = "not-a-material-document";
        VK_LOG_WARN("MATGRAPH-OPEN path=%s state=failed reason=%s readonly=1",
                    vmatRel.c_str(), m_failure.c_str());
        return false;
    }

    m_graph = materialgraph::graphFromParams(m_params, vmatRel);
    m_validation = materialgraph::validateGraph(m_graph);
    rebuildCanvas();
    m_loaded = true;

    VK_LOG_INFO("MATGRAPH-OPEN path=%s nodes=%zu edges=%zu digest=%s "
                "valid=%d readonly=1",
                vmatRel.c_str(), m_graph.nodes.size(), m_graph.edges.size(),
                materialgraph::graphDigestHex(m_graph).c_str(),
                m_validation.ok ? 1 : 0);
    return true;
}

void MaterialGraphPanel::openEmpty() {
    m_path.clear();
    m_failure.clear();
    m_open = true;
    m_loaded = false;
    m_canvas.clear();
}

void MaterialGraphPanel::close() {
    m_open = false;
    m_loaded = false;
    m_canvas.clear();
}

void MaterialGraphPanel::rebuildCanvas() {
    std::vector<GraphCanvasNode> nodes;
    nodes.reserve(m_graph.nodes.size());
    for (const materialgraph::MGNode& n : m_graph.nodes) {
        GraphCanvasNode c;
        c.id = n.id;
        c.pos = n.pos;
        if (const materialgraph::MGNodeDesc* d =
                materialgraph::findNodeDesc(n.type)) {
            c.title = d->label;
            for (const materialgraph::MGPort& p : d->inputs)
                c.inputs.push_back(p.label);
            for (const materialgraph::MGPort& p : d->outputs)
                c.outputs.push_back(p.label);
        } else {
            c.title = n.type;
        }
        if (!n.params.empty()) c.value = valueSummary(n.params[0]);
        nodes.push_back(std::move(c));
    }
    std::vector<GraphCanvasEdge> edges;
    edges.reserve(m_graph.edges.size());
    for (const materialgraph::MGEdge& e : m_graph.edges)
        edges.push_back(GraphCanvasEdge{e.fromNode, e.fromPort,
                                        e.toNode, e.toPort});
    m_canvas.setGraph(std::move(nodes), std::move(edges));
}

void MaterialGraphPanel::drawLibrary() {
    ImGui::TextUnformatted(TR("Node library"));
    ImGui::Separator();
    ImGui::TextDisabled("%s", TR("Read-only (P0)"));
    ImGui::Spacing();
    for (std::size_t i = 0; i < materialgraph::nodeDescCount(); ++i) {
        const materialgraph::MGNodeDesc& d = materialgraph::nodeDesc(i);
        // 注册表标签是技术标识符，逐字展示、不翻译。
        ImGui::Bullet();
        ImGui::TextUnformatted(d.label);
        if (d.stage == materialgraph::MGStage::Vertex)
            ImGui::SameLine(), ImGui::TextDisabled("(P4)");
    }
}

void MaterialGraphPanel::drawInspector() {
    ImGui::TextUnformatted(TR("Properties"));
    ImGui::Separator();
    ImGui::Text("%s: %s", TR("Source"), m_path.c_str());
    ImGui::Text("%s: %zu", TR("Nodes"), m_graph.nodes.size());
    ImGui::Text("%s: %zu", TR("Edges"), m_graph.edges.size());
    ImGui::Text("%s: %d", TR("Cost"), materialgraph::graphCost(m_graph));
    ImGui::Text("%s: %s", TR("Digest"),
                materialgraph::graphDigestHex(m_graph).c_str());
    ImGui::Spacing();
    ImGui::Text("%s: %s", TR("Validation"),
                m_validation.ok ? TR("Valid") : TR("Invalid"));
    for (const materialgraph::MGIssue& i : m_validation.issues)
        ImGui::TextDisabled("%s: %s", i.code.c_str(), i.detail.c_str());

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::TextUnformatted(TR("Output slots"));
    for (std::uint32_t s = 0; s < materialgraph::kMaterialSlotCount; ++s) {
        const materialgraph::MGSlot slot = static_cast<materialgraph::MGSlot>(s);
        const materialgraph::MGOutputBinding* b = nullptr;
        for (const materialgraph::MGOutputBinding& cand : m_graph.outputs)
            if (cand.slot == slot) { b = &cand; break; }
        if (!b) continue;
        std::string val;
        for (const materialgraph::MGNode& n : m_graph.nodes) {
            if (n.id == b->source.fromNode && !n.params.empty()) {
                val = valueSummary(n.params[0]);
                break;
            }
        }
        ImGui::TextDisabled("%s", materialgraph::slotLabel(slot));
        ImGui::SameLine(150.0f);
        ImGui::TextUnformatted(val.c_str());
    }
}

void MaterialGraphPanel::draw(bool& keepOpen) {
    if (!m_open) return;
    ImGui::SetNextWindowSize(ImVec2(1020.0f, 660.0f),
                             ImGuiCond_FirstUseEver);
    // 稳定 ID 必须是 ###panel_<id>，底栏托盘按这个名字找窗口。
    const std::string title = std::string(TR("Material Graph")) +
                              "###panel_matgraph";
    if (!ImGui::Begin(title.c_str(), &keepOpen, ImGuiWindowFlags_NoCollapse)) {
        ImGui::End();
        return;
    }
    logRect("MATGRAPH-WIN", ImGui::GetWindowPos(),
            ImVec2(ImGui::GetWindowPos().x + ImGui::GetWindowSize().x,
                   ImGui::GetWindowPos().y + ImGui::GetWindowSize().y));

    if (!m_loaded) {
        ImGui::TextUnformatted(TR("No material open"));
        ImGui::TextDisabled("%s", TR("Open a .vmat from the Content Browser"));
        if (!m_failure.empty())
            ImGui::TextDisabled("%s", m_failure.c_str());
        ImGui::End();
        return;
    }

    const float w = ImGui::GetContentRegionAvail().x;
    ImGui::BeginChild("##mg_library", ImVec2(190.0f, 0), true);
    drawLibrary();
    ImGui::EndChild();
    ImGui::SameLine();

    ImGui::BeginChild("##mg_graph", ImVec2(std::max(220.0f, w - 470.0f), 0),
                      true);
    ImGui::TextUnformatted(TR("Graph"));
    ImGui::Separator();
    const ImVec2 avail = ImGui::GetContentRegionAvail();
    m_canvas.draw("##mg_canvas", ImVec2(avail.x,
                                        std::max(80.0f, avail.y - 4.0f)));
    ImGui::EndChild();
    ImGui::SameLine();

    ImGui::BeginChild("##mg_inspector", ImVec2(260.0f, 0), true);
    drawInspector();
    ImGui::EndChild();
    ImGui::End();
}

}  // namespace editor
