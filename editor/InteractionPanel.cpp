// ============================================================
// editor/InteractionPanel.cpp —— 交互清单（P1-2）
//
// ⚠ 界面字面量**全部**包 `TRL()`：i18n 闸门的硬要求（与 NavPanel /
//   BehaviorTreePanel 同一条）。
// ⚠ 控件**不传 format 串**（i18n 的第三个盲区）。
// ============================================================

#include "InteractionPanel.h"

#include "DebugRects.h"
#include "Localization.h"

#include "core/Logger.h"
#include "ecs/Components.h"
#include "ecs/World.h"
#include "scene/Scene.h"

#include <imgui.h>

#include <algorithm>
#include <cstdio>
#include <set>
#include <string>

namespace editor {

std::vector<InteractionPanel::Row> InteractionPanel::collect(scene::Scene& scene) const {
    std::vector<Row> out;
    const ecs::World& w = scene.world();
    w.each<ecs::InteractableComponent>(
        [&](ecs::Entity e, const ecs::InteractableComponent& ia) {
            Row r;
            r.entity = e;
            const std::string* n = w.name(e);
            r.name = n ? *n : std::string();
            r.state = ia.state;
            r.shape = interaction::volumeShapeName(ia.volume.shape);
            r.enabled = ia.volume.enabled;
            r.autoTrigger = ia.autoTrigger;
            r.rules = static_cast<int>(ia.rules.size());
            // 死规则是**单表内部**的事，纯函数直接算（不需要运行时）。
            r.deadRules = static_cast<int>(
                interaction::validateRules(ia.rules, ia.state).size());
            // 断链是**跨实体**的事，要问运行时；查不了就留 0（不画红）。
            if (m_linkQuery) {
                r.brokenLinks = static_cast<int>(m_linkQuery(e).size());
            }
            out.push_back(std::move(r));
        });
    // ⚠ 按实体 id 排序：清单的顺序必须是确定的，否则同一场景两次打开顺序不同，
    //   自动化截图 / 断言会随机红（与 `InteractionRuntime` 里每处排序同一理由）。
    std::sort(out.begin(), out.end(),
              [](const Row& a, const Row& b) { return a.entity.id < b.entity.id; });
    return out;
}

void InteractionPanel::draw(scene::Scene& scene, ecs::Entity selected) {
    const std::vector<Row> rows = collect(scene);

    ImGui::Text(TRL("Interactables: %d"), static_cast<int>(rows.size()));
    ImGui::SetItemTooltip(TRL("Every entity with an Interactable component. "
                              "Click a row to select it."));
    logRect("IAP-LIST-HEADER", ImGui::GetItemRectMin(), ImGui::GetItemRectMax());

    if (rows.empty()) {
        ImGui::TextDisabled("%s", TRL("No interactables in this scene."));
        return;
    }

    // ---- 清单 ----
    const ImGuiTableFlags flags = ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg |
                                  ImGuiTableFlags_SizingStretchProp;
    if (ImGui::BeginTable("##ia_list", 6, flags)) {
        ImGui::TableSetupColumn(TRL("Name"));
        ImGui::TableSetupColumn(TRL("State"));
        ImGui::TableSetupColumn(TRL("Shape"));
        ImGui::TableSetupColumn(TRL("Trigger"));
        ImGui::TableSetupColumn(TRL("Rules"));
        ImGui::TableSetupColumn(TRL("Issues"));
        ImGui::TableHeadersRow();

        for (const Row& r : rows) {
            ImGui::TableNextRow();
            ImGui::PushID(static_cast<int>(r.entity.id));

            ImGui::TableNextColumn();
            const bool isSel = (r.entity == selected);
            // 名字可点选 —— 清单的价值就是"从这一行跳到那个实体"。
            if (ImGui::Selectable(r.name.empty() ? "(unnamed)" : r.name.c_str(), isSel,
                                  ImGuiSelectableFlags_SpanAllColumns)) {
                VK_LOG_INFO("IAP-SELECT entity=%u name=%s",
                            static_cast<unsigned>(r.entity.id), r.name.c_str());
            }
            logRect("IAP-ROW", ImGui::GetItemRectMin(), ImGui::GetItemRectMax());

            ImGui::TableNextColumn();
            if (r.state.empty()) {
                ImGui::TextDisabled("%s", TRL("(no state)"));
            } else {
                ImGui::TextUnformatted(r.state.c_str());
            }

            ImGui::TableNextColumn();
            ImGui::TextUnformatted(r.shape.c_str());

            ImGui::TableNextColumn();
            if (!r.enabled) {
                ImGui::TextDisabled("%s", TRL("disabled"));
            } else if (r.autoTrigger) {
                ImGui::TextUnformatted(TRL("auto"));
            } else {
                ImGui::TextUnformatted(TRL("key"));
            }

            ImGui::TableNextColumn();
            ImGui::Text("%d", r.rules);

            ImGui::TableNextColumn();
            const int bad = r.deadRules + r.brokenLinks;
            if (bad == 0) {
                ImGui::TextDisabled("%s", TRL("ok"));
            } else {
                // 死规则与断链分两个数：作者要去查的地方不同
                // （一个是"这张表说不通"，一个是"名字在场景里不存在"）。
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.45f, 0.40f, 1.0f));
                ImGui::Text("%d + %d", r.deadRules, r.brokenLinks);
                ImGui::PopStyleColor();
                ImGui::SetItemTooltip(TRL("dead rules + broken links"));
            }
            ImGui::PopID();
        }
        ImGui::EndTable();
    }

    // ---- 事件连线（只读）----
    ImGui::Separator();
    ImGui::Text(TRL("Event wiring"));
    ImGui::SetItemTooltip(TRL("Read-only: who emits each event and who listens "
                              "for it. Edit the rules in the Inspector."));

    if (!m_wires) {
        ImGui::TextDisabled("%s", TRL("No interaction runtime available."));
        return;
    }
    const std::vector<Wire> wires = m_wires();
    if (wires.empty()) {
        ImGui::TextDisabled("%s", TRL("No events in this scene."));
        return;
    }
    for (const Wire& wr : wires) {
        if (wr.orphan) {
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.62f, 0.30f, 1.0f));
        }
        ImGui::Text("%s", wr.event.c_str());
        if (wr.orphan) ImGui::PopStyleColor();
        ImGui::SetItemTooltip(TRL("One side of this event has no counterpart."));

        const auto join = [](const std::vector<std::string>& v) {
            std::string s;
            for (std::size_t i = 0; i < v.size(); ++i) {
                if (i) s += ", ";
                s += v[i];
            }
            return s.empty() ? std::string("(none)") : s;
        };
        ImGui::Indent();
        ImGui::TextDisabled("%s: %s", TRL("emitted by"), join(wr.emitters).c_str());
        ImGui::TextDisabled("%s: %s", TRL("listened by"), join(wr.listeners).c_str());
        ImGui::Unindent();
    }
}

// ---------------------------------------------------------------- 命令入口

std::string InteractionPanel::listLine(scene::Scene& scene) const {
    const std::vector<Row> rows = collect(scene);
    int rules = 0, dead = 0, links = 0;
    for (const Row& r : rows) {
        rules += r.rules;
        dead += r.deadRules;
        links += r.brokenLinks;
    }
    char buf[160];
    std::snprintf(buf, sizeof(buf), "IA-LIST units=%d rules=%d dead=%d links=%d",
                  static_cast<int>(rows.size()), rules, dead, links);
    return std::string(buf);
}

std::string InteractionPanel::wiresLine() const {
    if (!m_wires) return "IA-WIRE none";
    const std::vector<Wire> wires = m_wires();
    if (wires.empty()) return "IA-WIRE none";
    std::string out;
    for (const Wire& wr : wires) {
        char buf[320];
        // ⚠ 名字里**不能有空格**（全仓日志解析的硬约定：`(\S*)`）。实体名
        //   本身允许空格，这里用 `+` 连 —— 判据读的是"有没有这一行"，不是名字。
        const auto join = [](const std::vector<std::string>& v) {
            std::string s;
            for (std::size_t i = 0; i < v.size(); ++i) {
                if (i) s += "+";
                for (char c : v[i]) s.push_back(c == ' ' ? '_' : c);
            }
            return s.empty() ? std::string("none") : s;
        };
        std::snprintf(buf, sizeof(buf),
                      "IA-WIRE event=%s emitters=%s listeners=%s orphan=%d",
                      wr.event.c_str(), join(wr.emitters).c_str(),
                      join(wr.listeners).c_str(), wr.orphan ? 1 : 0);
        if (!out.empty()) out += "\n";
        out += buf;
    }
    return out;
}

} // namespace editor
