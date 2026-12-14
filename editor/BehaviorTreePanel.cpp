// ============================================================
// editor/BehaviorTreePanel.cpp
//
// ⚠ 界面字面量**全部**包 `TRL()`：i18n 闸门的硬要求（与 NavPanel 同一条）。
// ⚠ 控件**不传 format 串**（i18n 的第三个盲区）。
// ============================================================

#include "BehaviorTreePanel.h"

#include "Localization.h"

#include "core/Logger.h"
#include "ecs/Components.h"
#include "scene/AiRuntime.h"
#include "scene/Scene.h"

#include <imgui.h>

#include <cstdio>
#include <string>

namespace editor {

namespace {

std::string lbl(const char* shown, const char* tag) {
    return std::string(TRL(shown)) + "##" + tag;
}

// 节点类型下拉（顺序 = `BtKind` 的枚举序）。
const ai::BtKind kKinds[] = {
    ai::BtKind::Selector, ai::BtKind::Sequence, ai::BtKind::Parallel,
    ai::BtKind::Invert,   ai::BtKind::Cooldown, ai::BtKind::Timeout,
    ai::BtKind::Retry,    ai::BtKind::Condition, ai::BtKind::Action,
};

} // namespace

// ---------------------------------------------------------------- 画布 ↔ 树

void BehaviorTreePanel::syncCanvasFromTree() {
    m_canvas.nodes.clear();
    m_canvas.edges.clear();
    m_canvas.nodes.reserve(m_tree.nodes.size());
    for (std::size_t i = 0; i < m_tree.nodes.size(); ++i) {
        const ai::BtNode& n = m_tree.nodes[i];
        animation::CanvasNode cn;
        cn.id = std::to_string(i);
        cn.type = ai::btKindName(n.kind);
        cn.x = n.x;
        cn.y = n.y;
        // 画布宽度跟着节点文本长度走（比动画图多一个 op / arg 要显示）。
        cn.w = 200.0f;
        cn.h = ai::btKindIsLeaf(n.kind) ? 96.0f : 64.0f;
        // 叶子没有输入端口；组合 / 装饰有一个。
        cn.inputCount = ai::btKindIsLeaf(n.kind) ? 0 : 1;
        cn.outputType = "node";
        m_canvas.nodes.push_back(std::move(cn));
    }
    for (std::size_t i = 0; i < m_tree.nodes.size(); ++i) {
        for (int c : m_tree.nodes[i].children) {
            if (c < 0 || c >= static_cast<int>(m_tree.nodes.size())) continue;
            animation::CanvasEdge e;
            e.from = std::to_string(i);
            e.to = std::to_string(c);
            e.toPort = 0;
            m_canvas.edges.push_back(std::move(e));
        }
    }
}

void BehaviorTreePanel::syncTreeFromCanvas() {
    // 只写**坐标**：结构（children / kind / op）以树为准 —— 画布不增删节点。
    // 理由见文件头：画布是求值图的一层可编辑投影，不是第二份真源。
    for (const animation::CanvasNode& cn : m_canvas.nodes) {
        const int idx = std::atoi(cn.id.c_str());
        if (idx < 0 || idx >= static_cast<int>(m_tree.nodes.size())) continue;
        m_tree.nodes[static_cast<std::size_t>(idx)].x = cn.x;
        m_tree.nodes[static_cast<std::size_t>(idx)].y = cn.y;
    }
}

// ---------------------------------------------------------------- 命令入口

std::string BehaviorTreePanel::load(const IoFn& io) {
    if (!io) {
        m_status = "AI-LOAD failed reason=no-io-host";
        return m_status;
    }
    const std::string line = io(false, m_path, m_tree);
    // 读失败时宿主**不能**把 `m_tree` 写坏（"读失败保留原内容"，与
    // NavPanel::loadGrid 同一条）。这里只同步画布。
    syncCanvasFromTree();
    m_validated = false;
    m_status = line;
    return m_status;
}

std::string BehaviorTreePanel::save(const IoFn& io) {
    if (!io) {
        m_status = "AI-SAVE failed reason=no-io-host";
        return m_status;
    }
    // 存之前把画布坐标落回树，否则拖了半天的布局一存就丢。
    syncTreeFromCanvas();
    const std::string line = io(true, m_path, m_tree);
    m_status = line;
    return m_status;
}

std::string BehaviorTreePanel::validate() const {
    const ai::BtValidation v = ai::btValidate(m_tree);
    char buf[256];
    if (v.ok) {
        std::snprintf(buf, sizeof(buf), "AI-VALIDATE ok=1 nodes=%zu reachable=%d root=%d",
                      m_tree.nodes.size(), ai::btReachableCount(m_tree), m_tree.root);
    } else {
        std::string codes;
        for (const ai::BtIssue& i : v.issues) {
            if (!codes.empty()) codes += ",";
            codes += i.code;
        }
        std::snprintf(buf, sizeof(buf), "AI-VALIDATE ok=0 issues=%zu codes=%s",
                      v.issues.size(), codes.c_str());
    }
    return buf;
}

std::string BehaviorTreePanel::treeLine() const {
    char buf[192];
    std::snprintf(buf, sizeof(buf), "AI-TREE path=%s nodes=%zu reachable=%d root=%d",
                  m_path.c_str(), m_tree.nodes.size(), ai::btReachableCount(m_tree),
                  m_tree.root);
    return buf;
}

std::string BehaviorTreePanel::applyLayout() {
    syncCanvasFromTree();
    const bool ok = animation::autoLayoutCanvas(m_canvas, 90.0f, 30.0f);
    if (!ok) {
        // ⚠ 自动布局对**有环 / 空图**返回 false 且**不修改** m_canvas ——
        //   画布是树形投影，有环只可能是树本身坏了。
        m_status = "AI-LAYOUT failed reason=cycle-or-empty";
        return m_status;
    }
    syncTreeFromCanvas();
    m_status = "AI-LAYOUT ok=1 nodes=" + std::to_string(m_canvas.nodes.size());
    return m_status;
}

std::string BehaviorTreePanel::blackboardLine(scene::AiRuntime& ai, ecs::Entity e) const {
    const ai::Blackboard bb = ai.blackboardOf(e);
    if (bb.empty()) return "AI-BB empty=1";
    std::string out = "AI-BB n=" + std::to_string(bb.size());
    for (const auto& entry : bb.entries()) {
        out += " " + entry.key + "=";
        switch (entry.value.kind) {
        case ai::BtValueKind::Number:
            out += std::to_string(entry.value.num);
            break;
        case ai::BtValueKind::Bool:
            out += entry.value.num != 0.0f ? "true" : "false";
            break;
        case ai::BtValueKind::Vec3:
            out += "(" + std::to_string(entry.value.x) + "," +
                   std::to_string(entry.value.y) + "," + std::to_string(entry.value.z) + ")";
            break;
        case ai::BtValueKind::Entity:
            out += "ent#" + std::to_string(entry.value.entityId);
            break;
        }
    }
    return out;
}

// ---------------------------------------------------------------- 面板

void BehaviorTreePanel::draw(scene::Scene& scene, scene::AiRuntime& ai, ecs::Entity selected,
                             const IoFn& io, const AttachFn& attach) {
    ImGui::Begin(TRL("Behavior Tree"));

    // ---- 资产路径 + 读写 ----
    char pathBuf[128];
    std::snprintf(pathBuf, sizeof(pathBuf), "%s", m_path.c_str());
    if (ImGui::InputText(lbl("Tree", "ai_path").c_str(), pathBuf, sizeof(pathBuf)))
        m_path = pathBuf;
    if (ImGui::Button(TRL("Load"))) load(io);
    ImGui::SameLine();
    if (ImGui::Button(TRL("Save"))) save(io);
    ImGui::SameLine();
    if (ImGui::Button(TRL("Auto Layout"))) applyLayout();
    ImGui::SameLine();
    if (ImGui::Button(TRL("Validate"))) {
        m_validation = ai::btValidate(m_tree);
        m_validated = true;
        m_status = validate();
    }

    // ---- 校验结果（红字）----
    if (m_validated) {
        if (m_validation.ok) {
            ImGui::TextColored(ImVec4(0.4f, 0.9f, 0.4f, 1.0f), "%s", TRL("Tree is valid"));
        } else {
            for (const ai::BtIssue& i : m_validation.issues) {
                ImGui::TextColored(ImVec4(1.0f, 0.4f, 0.4f, 1.0f), "%s: %s",
                                   i.code.c_str(), i.detail.c_str());
            }
        }
    }

    ImGui::Separator();
    ImGui::Text("%s", treeLine().c_str());

    // ---- 节点表（画布的表格投影：真正的连线绘制留给画布控件）----
    // ⚠ 这里刻意用表格而不是自己画连线：`AnimGraphCanvas` 只提供**数据与
    //   校验**层（见它的头注释"不画 ImGui 节点"），所以本面板第一版也是
    //   "能看能改"而不是"能拖线"。拖线要新写一个画布控件，那是独立的一轮。
    if (ImGui::BeginTable("ai_nodes", 6,
                          ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg |
                              ImGuiTableFlags_ScrollY)) {
        ImGui::TableSetupColumn(TRL("#"));
        ImGui::TableSetupColumn(TRL("Kind"));
        ImGui::TableSetupColumn(TRL("Name"));
        ImGui::TableSetupColumn(TRL("Op"));
        ImGui::TableSetupColumn(TRL("Arg"));
        ImGui::TableSetupColumn(TRL("Children"));
        ImGui::TableHeadersRow();

        for (std::size_t i = 0; i < m_tree.nodes.size(); ++i) {
            ai::BtNode& n = m_tree.nodes[i];
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            const bool isRoot = (static_cast<int>(i) == m_tree.root);
            if (isRoot) ImGui::TextColored(ImVec4(1.0f, 0.85f, 0.3f, 1.0f), "%zu*", i);
            else ImGui::Text("%zu", i);

            ImGui::TableNextColumn();
            const std::string kindTag = "kind##ai_k" + std::to_string(i);
            if (ImGui::BeginCombo(kindTag.c_str(), ai::btKindName(n.kind))) {
                for (ai::BtKind k : kKinds) {
                    const bool sel = (k == n.kind);
                    if (ImGui::Selectable(ai::btKindName(k), sel)) {
                        n.kind = k;
                        syncCanvasFromTree();
                    }
                    if (sel) ImGui::SetItemDefaultFocus();
                }
                ImGui::EndCombo();
            }

            ImGui::TableNextColumn();
            {
                char buf[64];
                std::snprintf(buf, sizeof(buf), "%s", n.name.c_str());
                const std::string tag = "name##ai_n" + std::to_string(i);
                if (ImGui::InputText(tag.c_str(), buf, sizeof(buf))) n.name = buf;
            }

            ImGui::TableNextColumn();
            {
                char buf[64];
                std::snprintf(buf, sizeof(buf), "%s", n.op.c_str());
                const std::string tag = "op##ai_o" + std::to_string(i);
                if (ImGui::InputText(tag.c_str(), buf, sizeof(buf))) n.op = buf;
            }

            ImGui::TableNextColumn();
            {
                char buf[64];
                std::snprintf(buf, sizeof(buf), "%s", n.arg.c_str());
                const std::string tag = "arg##ai_a" + std::to_string(i);
                if (ImGui::InputText(tag.c_str(), buf, sizeof(buf))) n.arg = buf;
            }

            ImGui::TableNextColumn();
            {
                std::string kids;
                for (int c : n.children) {
                    if (!kids.empty()) kids += ",";
                    kids += std::to_string(c);
                }
                ImGui::Text("%s", kids.empty() ? "-" : kids.c_str());
            }
        }
        ImGui::EndTable();
    }

    ImGui::Separator();

    // ---- 选中节点：数值参数 + 调试状态 ----
    if (m_selectedNode >= 0 && m_selectedNode < static_cast<int>(m_tree.nodes.size())) {
        ai::BtNode& n = m_tree.nodes[static_cast<std::size_t>(m_selectedNode)];
        ImGui::Text("%s %d", TRL("Node"), m_selectedNode);
        ImGui::SetNextItemWidth(140.0f);
        ImGui::DragFloat(lbl("a", "ai_na").c_str(), &n.a, 0.05f);
        ImGui::SetNextItemWidth(140.0f);
        ImGui::DragFloat(lbl("b", "ai_nb").c_str(), &n.b, 0.05f);
        if (n.kind == ai::BtKind::Parallel) {
            int p = (n.policy == ai::BtParallelPolicy::RequireOne) ? 0 : 1;
            if (ImGui::Combo(lbl("Policy", "ai_np").c_str(), &p,
                             "Require One\0Require All\0")) {
                n.policy = p == 0 ? ai::BtParallelPolicy::RequireOne
                                  : ai::BtParallelPolicy::RequireAll;
            }
        }
        // 调试可视化：上一次这个节点返回了什么（Running 高亮）。
        // ⚠ 只在 Play 里才有意义 —— 编辑态一次都不 tick。
        const ecs::BehaviorTreeComponent* c =
            selected.valid() ? scene.world().get<ecs::BehaviorTreeComponent>(selected) : nullptr;
        if (c) {
            ImGui::Text("%s: %s", TRL("Entity status"),
                        ai::btStatusName(ai.lastStatusOf(selected)));
        }
    }

    ImGui::Separator();

    // ---- 选中实体：挂 / 摘 + 黑板快照 ----
    if (selected.valid()) {
        ecs::BehaviorTreeComponent* c =
            scene.world().get<ecs::BehaviorTreeComponent>(selected);
        if (!c) {
            if (ImGui::Button(TRL("Attach Behavior Tree"))) {
                if (attach) m_status = attach(scene, selected, m_path);
            }
        } else {
            ImGui::Text("%s: %s", TRL("Attached"), c->treePath.c_str());
            if (ImGui::Button(TRL("Attach Current Tree"))) {
                if (attach) m_status = attach(scene, selected, m_path);
            }
            // 黑板快照：调试的一半价值在这里。
            ImGui::Text("%s", blackboardLine(ai, selected).c_str());
        }
    } else {
        ImGui::TextDisabled("%s", TRL("Select an entity to attach a behavior tree"));
    }

    if (!m_status.empty()) {
        ImGui::Separator();
        ImGui::TextWrapped("%s", m_status.c_str());
    }
    ImGui::End();
}

} // namespace editor
