#include "MaterialGraphPanel.h"

#include "DebugRects.h"
#include "EditorContext.h"
#include "Localization.h"
#include "MaterialGraphEditCommand.h"

#include "core/Logger.h"
#include "material/MaterialGraphCompile.h"  // P2 Unit-1：opt-in / 分派 / 片段
#include "material/MaterialGraphEdit.h"
#include "material/MaterialGraphVmatIo.h"

#include <imgui.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace editor {
namespace {

// rel 的口径是「相对 assets/」，但自动化也可能直接塞 assets/ 前缀；
// cwd 又可能是 build/bin 或源码根。四种候选一起试。
std::string readTextFile(const std::string& rel, std::string& absOut) {
    namespace fs = std::filesystem;
    const std::string candidates[] = {
        rel, "assets/" + rel, "../" + rel, "../assets/" + rel,
    };
    for (const std::string& p : candidates) {
        std::error_code ec;
        if (!fs::is_regular_file(p, ec)) continue;
        std::ifstream f(p, std::ios::binary);
        if (!f) continue;
        std::ostringstream ss;
        ss << f.rdbuf();
        absOut = fs::absolute(p, ec).string();
        return ss.str();
    }
    absOut.clear();
    return std::string();
}

std::string valueSummary(const materialgraph::MGValue& v) {
    char buf[128];
    switch (v.type) {
        case materialgraph::MGType::Float:
            std::snprintf(buf, sizeof(buf), "%.4f", static_cast<double>(v.f[0]));
            return std::string(buf);
        case materialgraph::MGType::Vec2:
            std::snprintf(buf, sizeof(buf), "(%.3f, %.3f)",
                          static_cast<double>(v.f[0]),
                          static_cast<double>(v.f[1]));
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

void anchor(const char* tag) {
    logRect(tag, ImGui::GetItemRectMin(), ImGui::GetItemRectMax());
}

ImU32 colorOf(const materialgraph::MaterialParamsView& p) {
    return ImGui::ColorConvertFloat4ToU32(
        ImVec4(std::clamp(p.baseColor.x, 0.0f, 1.0f),
               std::clamp(p.baseColor.y, 0.0f, 1.0f),
               std::clamp(p.baseColor.z, 0.0f, 1.0f),
               std::clamp(p.baseColor.w, 0.0f, 1.0f)));
}

}  // namespace

MaterialGraphPanel::MaterialGraphPanel(EditorContext* ctx) : m_ctx(ctx) {
    setupCanvas();
}

void MaterialGraphPanel::setupCanvas() {
    GraphCanvasCallbacks cb;
    cb.onSelection = [this](const std::vector<std::uint32_t>& ids) {
        m_selection = ids;
    };
    cb.onNodeMove = [this](std::uint32_t id, const glm::vec2& p) {
        edit("Move node", "pos:" + std::to_string(id),
             [id, p](materialgraph::MaterialGraph& g) {
                 materialgraph::setNodePos(g, id, p);
             });
    };
    cb.onConnect = [this](std::uint32_t from, std::uint32_t fromPort,
                          std::uint32_t to, std::uint32_t toPort) {
        edit("Connect", "connect",
             [from, fromPort, to, toPort](materialgraph::MaterialGraph& g) {
                 materialgraph::MGEdge e;
                 e.fromNode = from; e.fromPort = fromPort;
                 e.toNode = to;     e.toPort = toPort;
                 // 决策⓪：P2 关闭时走 P1 原 connect()，一字不改；
                 // 只有 opt-in 打开才用 connectP2() 放开类型化运算边。
                 if (materialgraph::materialGraphP2Enabled())
                     materialgraph::connectP2(g, e);
                 else
                     materialgraph::connect(g, e);
             });
    };
    cb.onAddNode = [this](const std::string& key, const glm::vec2& p) {
        edit("Add node", "add",
             [key, p](materialgraph::MaterialGraph& g) {
                 const std::uint32_t id =
                     materialgraph::materialGraphP2Enabled()
                         ? materialgraph::addNodeP2(g, key, p, nullptr)
                         : materialgraph::addNode(g, key, p, nullptr);
                 VK_LOG_INFO("MG-NODE-ADD type=%s id=%u p2=%d",
                             key.c_str(), id,
                             materialgraph::materialGraphP2Enabled() ? 1 : 0);
             });
    };
    cb.onAction = [this](GraphCanvasAction a) { doAction(a); };
    m_canvas.setCallbacks(std::move(cb));

    std::vector<GraphCanvasPaletteItem> palette;
    const bool p2 = materialgraph::materialGraphP2Enabled();
    for (std::size_t i = 0; i < materialgraph::nodeDescCount(); ++i) {
        const materialgraph::MGNodeDesc& d = materialgraph::nodeDesc(i);
        const bool foldable = materialgraph::isFoldableNodeType(d.key);
        // 默认仍只有 P1 的 5 个常量节点；P2 只放开 Fragment 运算节点。
        // VertexOffset 是 P4 哨兵，Unit-1 / Unit-2 都不碰。
        if (!foldable &&
            (!p2 || std::string(d.key) == "VertexOffset" ||
             std::string(d.key) == "Output" ||
             d.stage != materialgraph::MGStage::Fragment)) {
            continue;
        }
        palette.push_back(GraphCanvasPaletteItem{d.key, d.label});
    }
    m_canvas.setPalette(std::move(palette));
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
    std::vector<GraphCanvasComment> comments;
    for (const materialgraph::MGCommentFrame& f :
             materialgraph::commentFrames(m_graph)) {
        GraphCanvasComment c;
        c.pos = f.pos; c.size = f.size; c.text = f.text;
        comments.push_back(std::move(c));
    }
    m_canvas.setEditable(m_editable);
    if (!m_canvasBuilt) {
        m_canvas.setGraph(std::move(nodes), std::move(edges));
        m_canvasBuilt = true;
    } else {
        m_canvas.applyGraph(nodes, edges);
    }
    m_canvas.setComments(std::move(comments));
}

bool MaterialGraphPanel::open(const std::string& vmatRel) {
    m_path = vmatRel;
    m_open = true;
    m_loaded = false;
    m_dirty = false;
    m_failure.clear();
    m_selection.clear();
    m_canvasBuilt = false;
    m_canvas.clear();

    const std::string text = readTextFile(vmatRel, m_absPath);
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

    m_baseline = m_params;
    m_graph = materialgraph::graphFromParams(m_params, vmatRel);
    m_validation = materialgraph::validateGraph(m_graph);
    rebuildCanvas();
    m_loaded = true;

    // opt-in：默认保持 P0 的只读语义，编辑必须显式打开。
    if (const char* p = std::getenv("MYVK_MATERIAL_GRAPH")) {
        if (*p && *p != '0') m_editable = true;
    }
    m_canvas.setEditable(m_editable);   // rebuildCanvas 早于 env 解析
    VK_LOG_INFO("MATGRAPH-OPEN path=%s nodes=%zu edges=%zu digest=%s "
                "valid=%d readonly=1",
                vmatRel.c_str(), m_graph.nodes.size(), m_graph.edges.size(),
                materialgraph::graphDigestHex(m_graph).c_str(),
                m_validation.ok ? 1 : 0);

    // GUI 验收注入口：走与用户完全相同的 edit()/save() 链，不抄后门。
    // 只改一个常量，落到临时沙箱文件（由 MYVK_MATGRAPH_OPEN 指定），
    // 绝不碰 assets/materials 下的 14 个既有资产。
    if (const char* a = std::getenv("MYVK_MATGRAPH_P1_AUTO")) {
        if (*a && *a != '0') {
            m_editable = true;
            m_canvas.setEditable(true);
            edit("Set metallic", "param:2",
                 [](materialgraph::MaterialGraph& g) {
                     materialgraph::setNodeParam(
                         g, 2, materialgraph::MGValue::scalar(0.42f));
                 });
            VK_LOG_INFO("MATGRAPH-P1-AUTO path=%s dirty=%d",
                        vmatRel.c_str(), m_dirty ? 1 : 0);
            save();
        }
    }
    return true;
}

void MaterialGraphPanel::openEmpty() {
    m_path.clear();
    m_failure.clear();
    m_open = true;
    m_loaded = false;
    m_dirty = false;
    m_canvasBuilt = false;
    m_canvas.clear();
}

void MaterialGraphPanel::close() {
    m_open = false;
    m_loaded = false;
    m_canvas.clear();
    m_canvasBuilt = false;
}

void MaterialGraphPanel::setEditable(bool v) {
    m_editable = v;
    m_canvas.setEditable(v);
    VK_LOG_INFO("MATGRAPH-EDIT on=%d path=%s", v ? 1 : 0, m_path.c_str());
}

// ------------------------------------------------------------
// 撤销 / 快回路
// ------------------------------------------------------------
void MaterialGraphPanel::applyGraphJson(const std::string& json,
                                       bool recompute) {
    materialgraph::MaterialGraph g;
    if (!materialgraph::graphFromJson(json, g)) {
        VK_LOG_WARN("MATGRAPH-APPLY failed reason=bad-json");
        return;
    }
    m_graph = g;
    m_validation = materialgraph::validateGraph(m_graph);
    if (recompute) {
        materialgraph::MaterialParamsView p;
        if (materialgraph::foldGraphToParams(m_graph, p)) m_params = p;
    }
    rebuildCanvas();
    VK_LOG_INFO("MATGRAPH-APPLY recompute=%d digest=%s",
                recompute ? 1 : 0,
                materialgraph::graphDigestHex(m_graph).c_str());
}

void MaterialGraphPanel::pushCommand(
    const char* label, const std::string& mergeKey,
    const std::string& before, const std::string& after,
    std::uint64_t beforeDigest, std::uint64_t afterDigest) {
    if (!m_ctx) return;
    const double now = ImGui::GetTime();
    auto* top = dynamic_cast<MaterialGraphEditCommand*>(
        m_ctx->commands().topCommand());
    // 与 EditorApp::onFeatureParamUndo 同款三重条件：同 key / 500ms /
    // 栈顶就是我上次推的那条。
    if (m_lastCmd && top == m_lastCmd && m_lastKey == mergeKey &&
        (now - m_lastTime) < 0.5) {
        m_lastCmd->mergeAfter(after, afterDigest);
        VK_LOG_INFO("MG-UNDO-PUSH kind=merge key=%s", mergeKey.c_str());
    } else {
        auto cmd = std::make_unique<MaterialGraphEditCommand>(
            label, m_path, mergeKey,
            [this](const std::string& j, bool r) { applyGraphJson(j, r); },
            before, after, beforeDigest, afterDigest);
        m_lastCmd = cmd.get();
        m_ctx->commands().pushAlreadyApplied(std::move(cmd));
        VK_LOG_INFO("MG-UNDO-PUSH kind=push key=%s", mergeKey.c_str());
    }
    m_lastKey = mergeKey;
    m_lastTime = now;
}

void MaterialGraphPanel::edit(
    const char* label, const std::string& mergeKey,
    const std::function<void(materialgraph::MaterialGraph&)>& fn) {
    if (!m_editable || !m_loaded) return;
    const std::string before = materialgraph::graphToJson(m_graph);
    const std::uint64_t d0 = materialgraph::graphDigest(m_graph);

    materialgraph::MaterialGraph trial = m_graph;
    fn(trial);
    const materialgraph::MGValidation v =
        materialgraph::validateGraph(trial);
    if (!v.ok) {
        VK_LOG_WARN("MATGRAPH-EDIT rejected label=%s code=%s",
                    label, v.issues.empty() ? "?" :
                    v.issues.front().code.c_str());
        return;
    }

    const std::string after = materialgraph::graphToJson(trial);
    if (before == after) return;
    m_graph = trial;
    m_validation = v;

    // 快回路：图变了就重新折叠 13 槽。P1 默认 classify 恒为 FoldToParams，
    // 所以这里永不生成 GLSL / 永不编译；P2 opt-in 的 varying 图走预览路径，
    // 不硬塞进 13 槽，也不再无意义地打 not-foldable 警告。
    const materialgraph::MGCompilePath path =
        materialgraph::classifyGraph(m_graph);
    if (path == materialgraph::MGCompilePath::FoldToParams) {
        materialgraph::MaterialParamsView folded;
        if (materialgraph::foldGraphToParams(m_graph, folded)) {
            m_params = folded;
        } else {
            VK_LOG_WARN("MATGRAPH-FOLD failed reason=not-foldable path=%s",
                        m_path.c_str());
        }
    } else {
        VK_LOG_INFO("MATGRAPH-EDIT path=EmitGLSL preview-only nodes=%zu "
                    "digest=%s path=%s",
                    m_graph.nodes.size(),
                    materialgraph::graphDigestHex(m_graph).c_str(),
                    m_path.c_str());
    }
    rebuildCanvas();
    m_dirty = true;
    pushCommand(label, mergeKey, before, after, d0,
                materialgraph::graphDigest(m_graph));
    VK_LOG_INFO("MATGRAPH-EDIT label=%s key=%s nodes=%zu edges=%zu "
                "digest=%s path=%s",
                label, mergeKey.c_str(), m_graph.nodes.size(),
                m_graph.edges.size(),
                materialgraph::graphDigestHex(m_graph).c_str(),
                m_path.c_str());
}

void MaterialGraphPanel::doAction(GraphCanvasAction action) {
    if (action == GraphCanvasAction::ResetView) {
        m_canvas.fit();
        return;
    }
    const std::vector<std::uint32_t> sel = m_canvas.selection();
    switch (action) {
        case GraphCanvasAction::DeleteSelection:
            edit("Delete nodes", "delete",
                 [sel](materialgraph::MaterialGraph& g) {
                     materialgraph::removeNodes(g, sel);
                 });
            break;
        case GraphCanvasAction::DuplicateSelection:
            edit("Duplicate nodes", "duplicate",
                 [sel](materialgraph::MaterialGraph& g) {
                     materialgraph::duplicateNodes(
                         g, sel, glm::vec2(36.0f, 36.0f));
                 });
            break;
        case GraphCanvasAction::AutoLayout:
            edit("Auto layout", "layout",
                 [](materialgraph::MaterialGraph& g) {
                     materialgraph::autoLayout(g);
                 });
            break;
        default: break;
    }
}

bool MaterialGraphPanel::save() {
    if (!m_loaded || m_absPath.empty()) {
        VK_LOG_WARN("MATGRAPH-SAVE failed reason=no-source path=%s",
                    m_path.c_str());
        return false;
    }
    materialgraph::MaterialParamsView folded;
    if (!materialgraph::foldGraphToParams(m_graph, folded)) {
        VK_LOG_WARN("MATGRAPH-SAVE failed reason=not-foldable path=%s",
                    m_path.c_str());
        return false;
    }
    std::string err;
    if (!materialgraph::writeVmatFromParamsView(m_absPath, folded, &err)) {
        VK_LOG_WARN("MATGRAPH-SAVE failed reason=%s path=%s",
                    err.c_str(), m_path.c_str());
        return false;
    }
    m_params = folded;
    m_baseline = folded;
    m_dirty = false;
    VK_LOG_INFO("MATGRAPH-SAVE path=%s abs=%s digest=%s metallic=%.4f "
                "readonly=0",
                m_path.c_str(), m_absPath.c_str(),
                materialgraph::graphDigestHex(m_graph).c_str(),
                static_cast<double>(folded.metallic));
    return true;
}

// ------------------------------------------------------------
// UI
// ------------------------------------------------------------
void MaterialGraphPanel::drawToolbar() {
    bool editable = m_editable;
    if (ImGui::Checkbox(TR("Enable editing"), &editable)) setEditable(editable);
    anchor("MG-EDIT");
    ImGui::SameLine();
    ImGui::TextDisabled("%s", m_editable ? TR("Editing") : TR("Read only"));
    ImGui::SameLine();
    if (!m_editable) ImGui::BeginDisabled();
    if (ImGui::Button(TR("Add constant"))) {
        const glm::vec2 p(60.0f + 12.0f * static_cast<float>(m_graph.nodes.size()),
                          40.0f);
        edit("Add node", "add",
             [p](materialgraph::MaterialGraph& g) {
                 const std::uint32_t id =
                     materialgraph::addNode(g, "ConstScalar", p, nullptr);
                 VK_LOG_INFO("MG-NODE-ADD type=ConstScalar id=%u", id);
             });
    }
    anchor("MG-ADD");
    ImGui::SameLine();
    if (ImGui::Button(TR("Duplicate"))) doAction(GraphCanvasAction::DuplicateSelection);
    anchor("MG-DUP");
    ImGui::SameLine();
    if (ImGui::Button(TR("Delete"))) doAction(GraphCanvasAction::DeleteSelection);
    anchor("MG-DELETE");
    ImGui::SameLine();
    if (ImGui::Button(TR("Auto layout"))) doAction(GraphCanvasAction::AutoLayout);
    anchor("MG-LAYOUT");
    ImGui::SameLine();
    if (ImGui::Button(TR("Comment"))) {
        auto frames = materialgraph::commentFrames(m_graph);
        materialgraph::MGCommentFrame f;
        f.pos = glm::vec2(10.0f, 10.0f);
        f.text = "note";
        frames.push_back(f);
        edit("Add comment", "comment",
             [frames](materialgraph::MaterialGraph& g) {
                 materialgraph::setCommentFrames(g, frames);
             });
    }
    anchor("MG-COMMENT");
    if (!m_editable) ImGui::EndDisabled();

    ImGui::SameLine();
    if (!m_dirty) ImGui::BeginDisabled();
    if (ImGui::Button(TR("Save"))) save();
    anchor("MG-SAVE");
    if (!m_dirty) ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Button(TR("A/B"))) {
        m_showAB = !m_showAB;
        VK_LOG_INFO("MATGRAPH-AB on=%d a=%.4f b=%.4f",
                    m_showAB ? 1 : 0,
                    static_cast<double>(m_baseline.metallic),
                    static_cast<double>(m_params.metallic));
    }
    anchor("MG-AB");

    // ---- P4：把当前图编成 GPU VM 指令并设为活动程序 --------------
    // 译文只用 ZhTable / SDF 图集已有的字符，不引入新字形。
    const bool gpuReady = m_ctx && m_ctx->materialGraphApplyAvailable();
    if (!gpuReady) ImGui::BeginDisabled();
    ImGui::SameLine();
    if (ImGui::Button(TR("Apply to GPU"))) {
        m_gpuApplySlot = m_ctx->applyMaterialGraph(m_graph);
        VK_LOG_INFO("MATGRAPH-GPU-APPLY slot=%u nodes=%zu digest=%s",
                    m_gpuApplySlot, m_graph.nodes.size(),
                    materialgraph::graphDigestHex(m_graph).c_str());
    }
    anchor("MG-APPLY");
    ImGui::SameLine();
    if (ImGui::Button(TR("Clear GPU"))) {
        m_ctx->clearMaterialGraph();
        m_gpuApplySlot = 0;
        VK_LOG_INFO("MATGRAPH-GPU-CLEAR");
    }
    anchor("MG-GPU-CLEAR");
    if (!gpuReady) ImGui::EndDisabled();
    ImGui::SameLine();
    if (m_gpuApplySlot) ImGui::TextDisabled(TR("GPU #%u"), m_gpuApplySlot);
    else ImGui::TextDisabled(TR("GPU off"));
    ImGui::Separator();
}

void MaterialGraphPanel::drawLibrary() {
    ImGui::TextUnformatted(TR("Node library"));
    ImGui::Separator();
    ImGui::TextDisabled("%s", m_editable ? TR("Editing") : TR("Read only"));
    ImGui::Spacing();
    const bool p2 = materialgraph::materialGraphP2Enabled();
    for (std::size_t i = 0; i < materialgraph::nodeDescCount(); ++i) {
        const materialgraph::MGNodeDesc& d = materialgraph::nodeDesc(i);
        const bool foldable = materialgraph::isFoldableNodeType(d.key);
        const bool p4Sentinel = d.stage == materialgraph::MGStage::Vertex;
        const bool sinkOnly = std::string(d.key) == "Output";
        if (!foldable && (!p2 || p4Sentinel || sinkOnly)) {
            // P1 判据 B3 依赖这里的灰显 + continue；P4 在任何阶段都不可选。
            ImGui::Bullet();
            ImGui::TextDisabled("%s (%s)", d.label ? d.label : d.key,
                                p4Sentinel ? "P4" : "P2");
            continue;
        }
        ImGui::PushID(static_cast<int>(i));
        if (ImGui::Selectable(d.label, false) && m_editable) {
            const glm::vec2 p(60.0f + 12.0f * static_cast<float>(i),
                              40.0f + 18.0f * static_cast<float>(i));
            edit("Add node", "add",
                 [key = std::string(d.key), p, foldable](
                     materialgraph::MaterialGraph& g) {
                     const std::uint32_t id =
                         foldable ? materialgraph::addNode(g, key, p, nullptr)
                                  : materialgraph::addNodeP2(g, key, p, nullptr);
                     VK_LOG_INFO("MG-NODE-ADD type=%s id=%u p2=%d",
                                 key.c_str(), id, foldable ? 0 : 1);
                 });
        }
        ImGui::PopID();
    }
}

void MaterialGraphPanel::drawPreview() {
    ImGui::TextUnformatted(TR("Preview"));
    ImGui::Separator();
    const float w = 240.0f, h = 96.0f;
    ImGui::Dummy(ImVec2(w, h));
    const ImVec2 p0 = ImGui::GetItemRectMin();
    const ImVec2 p1 = ImGui::GetItemRectMax();
    logRect("MG-PREVIEW", p0, p1);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(p0, p1, IM_COL32(24, 26, 32, 255), 4.0f);

    // 纯 CPU 双圆：复用 MaterialLibraryPanel::drawCard 的色块范式。
    // 离屏 RT 是 Renderer 全局单例（会和 CharacterWindow 互抢），
    // 且 MDI 开启时 recordOffscreenTarget() 整体跳过 —— P1 不碰它。
    const int circles = m_showAB ? 2 : 1;
    for (int i = 0; i < circles; ++i) {
        const materialgraph::MaterialParamsView& p =
            (m_showAB && i == 0) ? m_baseline : m_params;
        const ImVec2 c(p0.x + w * (circles == 2 ? 0.28f + 0.44f * i : 0.5f),
                       p0.y + h * 0.5f);
        const float r = 32.0f;
        dl->AddCircleFilled(c, r, colorOf(p), 32);
        // metallic / roughness 调制的简易高光环（仍然是纯 CPU 绘制）
        const int glow = static_cast<int>(std::clamp(
            p.metallic * 0.6f + (1.0f - p.roughness) * 0.4f, 0.0f, 1.0f) * 200);
        dl->AddCircle(c, r - 3.0f,
                      IM_COL32(160 + glow / 3, 170 + glow / 3,
                               190 + glow / 4, 255), 32, 2.0f);
        const char* label = (m_showAB && i == 0) ? "A" : "B";
        dl->AddText(ImVec2(c.x - 4.0f, p1.y - 16.0f),
                    IM_COL32(224, 230, 240, 255), label);
    }
    if (m_showAB)
        ImGui::TextDisabled(TR("A: %.3f  B: %.3f"),
                            static_cast<double>(m_baseline.metallic),
                            static_cast<double>(m_params.metallic));
}

namespace {

// Blender 的软限制：拖动滑条走窄范围，键盘输入允许更大范围。
void inlineParamRange(const materialgraph::MGNode& n, std::size_t index,
                      float& lo, float& hi) {
    lo = -10.0f;
    hi = 10.0f;
    const char* label = materialgraph::nodeParamLabel(n, index);
    const std::string type = n.type;
    if (materialgraph::isFoldableNodeType(type) ||
        std::string(label) == "Factor" || std::string(label) == "Fac" ||
        std::string(label) == "Min" || std::string(label) == "Max") {
        lo = 0.0f; hi = 1.0f;
    } else if (std::string(label) == "Scale" ||
               std::string(label) == "Detail" ||
               std::string(label) == "Gamma") {
        lo = 0.0f; hi = 16.0f;
    } else if (std::string(label) == "Hue") {
        lo = -1.0f; hi = 1.0f;
    } else if (std::string(label) == "Contrast" ||
               std::string(label) == "Bright") {
        lo = -1.0f; hi = 1.0f;
    } else if (std::string(label) == "Position 1" ||
               std::string(label) == "Position 2" ||
               std::string(label) == "Position 3") {
        lo = 0.0f; hi = 1.0f;
    } else if (std::string(label) == "Switch" ||
               std::string(label) == "Index") {
        lo = 0.0f; hi = 3.0f;
    }
    if (type == "MathExp") { lo = -8.0f; hi = 8.0f; }
}

bool isColorParam(const materialgraph::MGNode& n, std::size_t index) {
    const std::string type = n.type;
    if (type == "ConstVec3" || type == "ConstColor" ||
        type == "ColorMix" || type == "ColorRampMulti")
        return true;
    const char* label = materialgraph::nodeParamLabel(n, index);
    const std::string l = label ? label : "";
    return l == "Color" || l == "Low" || l == "High" ||
           l == "Color 0" || l == "Color 1" || l == "Color 2" ||
           l == "Color 3";
}

}  // namespace

void MaterialGraphPanel::drawPropertyEditor() {
    ImGui::Spacing();
    ImGui::TextUnformatted(TR("Node properties"));
    ImGui::Separator();
    if (m_selection.empty() || !m_editable) {
        ImGui::TextDisabled("%s", TR("Select a node to edit"));
        anchor("MG-PROP");   // 锚点恒在，验收脚本不依赖「必须先点中节点」
        return;
    }
    const std::uint32_t id = m_selection.front();
    materialgraph::MGNode* n = nullptr;
    for (materialgraph::MGNode& cand : m_graph.nodes)
        if (cand.id == id) { n = &cand; break; }
    if (!n) {
        ImGui::TextDisabled("%s", TR("Select a node to edit"));
        anchor("MG-PROP");
        return;
    }
    ImGui::PushID(static_cast<int>(id));
    ImGui::TextDisabled("%s #%u", n->type.c_str(), id);
    if (n->params.empty()) {
        ImGui::TextDisabled("%s", "No inline values");
        ImGui::TextDisabled("%s", TR("GLSL preview / Unit-1 writes no .spv"));
        anchor("MG-PROP");
        ImGui::PopID();
        return;
    }

    bool changed = false;
    std::size_t appliedIndex = 0;
    materialgraph::MGValue applied;
    for (std::size_t i = 0; i < n->params.size(); ++i) {
        const materialgraph::MGValue old = n->params[i];
        materialgraph::MGValue next = old;
        bool one = false;
        const char* rawLabel = materialgraph::nodeParamLabel(*n, i);
        const std::string label = rawLabel ? rawLabel : "Value";
        ImGui::PushID(static_cast<int>(i));
        if (old.type == materialgraph::MGType::Float) {
            float lo = 0.0f, hi = 1.0f;
            inlineParamRange(*n, i, lo, hi);
            const std::string sliderId = "##s" + std::to_string(i);
            const std::string inputId = "##v" + std::to_string(i);
            ImGui::TextUnformatted(label.c_str());
            one = ImGui::SliderFloat(sliderId.c_str(), &next.f[0], lo, hi);
            ImGui::SameLine();
            one = ImGui::InputFloat(inputId.c_str(), &next.f[0],
                                    0.0f, 0.0f, "%.6f") || one;
        } else if (old.type == materialgraph::MGType::Vec2) {
            ImGui::TextUnformatted(label.c_str());
            one = ImGui::DragFloat2("##v", next.f, 0.01f, -100.0f, 100.0f,
                                    "%.4f");
            ImGui::SameLine();
            one = ImGui::InputFloat2("##i", next.f, "%.4f") || one;
        } else if (old.type == materialgraph::MGType::Vec3) {
            ImGui::TextUnformatted(label.c_str());
            if (isColorParam(*n, i)) {
                one = ImGui::ColorEdit3("##v", next.f,
                                        ImGuiColorEditFlags_NoInputs);
            } else {
                one = ImGui::DragFloat3("##v", next.f, 0.01f,
                                        -100.0f, 100.0f, "%.4f");
                ImGui::SameLine();
                one = ImGui::InputFloat3("##i", next.f, "%.4f") || one;
            }
        } else if (old.type == materialgraph::MGType::Vec4) {
            ImGui::TextUnformatted(label.c_str());
            one = ImGui::ColorEdit4("##v", next.f,
                                    ImGuiColorEditFlags_NoInputs);
        } else if (old.type == materialgraph::MGType::Bool) {
            one = ImGui::Checkbox(label.c_str(), &next.b);
        } else {
            char buf[256];
            std::snprintf(buf, sizeof(buf), "%s", old.s.c_str());
            one = ImGui::InputText(label.c_str(), buf, sizeof(buf));
            if (one) next.s = buf;
        }
        ImGui::PopID();
        if (one && !changed) {
            changed = true;
            appliedIndex = i;
            applied = next;
        }
    }
    anchor("MG-PROP");
    if (changed) {
        edit("Set value", "param:" + std::to_string(id) + ":" +
                              std::to_string(appliedIndex),
             [id, appliedIndex, applied](materialgraph::MaterialGraph& g) {
                 materialgraph::setNodeParamAt(g, id, appliedIndex, applied);
             });
    }
    ImGui::PopID();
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
    const materialgraph::MGCompilePath path =
        materialgraph::classifyGraph(m_graph);
    ImGui::Text("%s: %s", TR("Compile path"),
                materialgraph::compilePathName(path));
    if (path == materialgraph::MGCompilePath::EmitGLSL)
        ImGui::TextDisabled("%s", TR("GLSL preview / Unit-1 writes no .spv"));
    ImGui::Spacing();
    ImGui::Text("%s: %s", TR("Validation"),
                m_validation.ok ? TR("Valid") : TR("Invalid"));
    for (const materialgraph::MGIssue& i : m_validation.issues)
        ImGui::TextDisabled("%s: %s", i.code.c_str(), i.detail.c_str());

    drawPreview();
    drawPropertyEditor();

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

    drawToolbar();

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
