// editor/AnimGraphDebuggerPanel.cpp —— P2 AnimGraph Debugger。
// 数据全部来自 AnimatorSystem 的求值输出，面板不另算一份权重。

#include "AnimGraphDebuggerPanel.h"

#include "DebugRects.h"
#include "Localization.h"

#include "animation/AnimatorSystem.h"
#include "core/Logger.h"

#include <imgui.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

namespace editor {

namespace {
void tag(const char* id) {
    ui::logRect(id, ImGui::GetItemRectMin(), ImGui::GetItemRectMax());
}
} // namespace

void AnimGraphDebuggerPanel::draw(animation::AnimatorSystem& sys,
                                  std::uint32_t entityId) {
    if (!m_open) {
        if (m_wasOpen) VK_LOG_INFO("PANEL animdebugger open=0");
        m_wasOpen = false;
        return;
    }
    if (!m_wasOpen) {
        m_wasOpen = true;
        m_capture = sys.debugCapture();
        VK_LOG_INFO("PANEL animdebugger open=1 capture=%d",
                    m_capture ? 1 : 0);
    }

    const std::string title =
        std::string(TR("Animation graph debugger")) + "##animdebugger";
    ImGui::SetNextWindowSize(ImVec2(470.0f, 430.0f),
                             ImGuiCond_FirstUseEver);
    if (!ImGui::Begin(title.c_str(), &m_open)) {
        ImGui::End();
        return;
    }

    if (ImGui::Checkbox(TRL("Capture node weights##cap"), &m_capture)) {
        sys.setDebugCapture(m_capture);
        VK_LOG_INFO("ANIM-P2-CAPTURE enabled=%d", m_capture ? 1 : 0);
    }
    tag("DBG-CAPTURE");

    const animation::AnimGraphDebug& dbg = sys.lastGraphDebug();
    char buf[160];
    std::snprintf(buf, sizeof(buf), "%016llx",
                  static_cast<unsigned long long>(dbg.poseDigest));
    ImGui::Text("%s %s  %s %d", TR("Pose digest"), buf,
                TR("joints"), dbg.poseJoints);
    ImGui::Text("%s %d %d %d", TR("montage/warp/ik"),
                sys.lastMontageCount(), sys.lastWarpCount(),
                sys.lastGraphIKCount());
    ImGui::Text("%s %s", TR("Snapshot"),
                dbg.snapshot.empty() ? "(none)" : dbg.snapshot.c_str());
    ImGui::Separator();
    ImGui::TextUnformatted(TR("Node weights (from evaluator)"));

    for (const auto& n : dbg.nodes) {
        ImGui::PushID(n.name.c_str());
        std::snprintf(buf, sizeof(buf), "%.3f", n.weight);
        ImGui::Text("%s [%s] %s", n.name.c_str(), n.kind.c_str(),
                    n.note.empty() ? "-" : n.note.c_str());
        ImGui::SameLine();
        ImGui::ProgressBar(n.weight, ImVec2(90.0f, 0.0f), buf);
        tag("DBG-NODE");
        if (n.detail != 0.0f) {
            ImGui::SameLine();
            ImGui::Text("%.4f", n.detail);
        }
        ImGui::PopID();
    }
    if (dbg.nodes.empty())
        ImGui::TextUnformatted(TR("No graph active (enable capture first)"));

    ImGui::Separator();
    ImGui::TextUnformatted(TR("IK / warp target"));
    if (ImGui::InputFloat3(TRL("IK target##ikt"), m_ikTarget, "%.2f")) {
        sys.setGraphVec3(entityId, "IKTarget",
                         glm::vec3(m_ikTarget[0], m_ikTarget[1],
                                   m_ikTarget[2]));
        VK_LOG_INFO("ANIM-P2-IKTARGET ent=%u v=%.2f,%.2f,%.2f",
                    static_cast<unsigned>(entityId), m_ikTarget[0],
                    m_ikTarget[1], m_ikTarget[2]);
    }
    tag("DBG-IKTARGET");

    ImGui::Separator();
    ImGui::TextUnformatted(TR("Rewind"));
    const animation::AnimGraphRecorder* rec = sys.recorder(entityId);
    if (!rec || rec->size() == 0) {
        ImGui::TextUnformatted(
            TR("No recorded frames (capture + graph path required)"));
    } else {
        const auto& frames = rec->frames();
        const int maxIdx = static_cast<int>(rec->size()) - 1;
        if (m_rewindIndex > maxIdx) m_rewindIndex = maxIdx;
        if (ImGui::SliderInt(TRL("Rewind frame##rw"), &m_rewindIndex,
                             0, maxIdx))
            m_lastReplayOk = false;
        tag("DBG-REWIND");
        // 环形缓冲有效帧从头开始的位置：这里按 frames() 顺序找第
        // m_rewindIndex 条有效帧；录制未写满时 slots 尾部是空帧。
        const std::size_t start =
            (rec->size() < frames.size())
                ? 0
                : static_cast<std::size_t>(m_rewindIndex);
        const animation::RewindFrame* f = nullptr;
        if (start < frames.size()) f = &frames[start];
        if (f) {
            std::snprintf(buf, sizeof(buf), "%016llx",
                          static_cast<unsigned long long>(f->poseDigest));
            ImGui::Text("%s %llu %s %s %s %s", TR("frame"),
                        static_cast<unsigned long long>(f->frame),
                        TR("digest"), buf, TR("replay"),
                        f->exactReplay ? "exact" : "pose-state");
            ImGui::Text("%s %zu", TR("nodes"), f->traces.size());
            // 按钮与验收注入共用这一条通路：重放必须由 AnimatorSystem 拿
            // 录制参数 + 节点播放头重跑求值器，面板不能另算一份假摘要。
            auto doReplay = [&](const animation::RewindFrame& frame) {
                std::uint64_t got = 0;
                m_lastReplayOk = sys.replayRecordedFrame(
                    entityId, frame.frame, got);
                m_lastReplayDigest = got;
                m_lastReplayMatch = m_lastReplayOk &&
                                    got == frame.poseDigest;
                VK_LOG_INFO("ANIM-P2-REWIND ent=%u frame=%llu ok=%d "
                            "match=%d digest=%016llx",
                            static_cast<unsigned>(entityId),
                            static_cast<unsigned long long>(frame.frame),
                            m_lastReplayOk ? 1 : 0,
                            m_lastReplayMatch ? 1 : 0,
                            static_cast<unsigned long long>(got));
            };
            if (ImGui::Button(TRL("Replay frame##rp"))) doReplay(*f);
            tag("DBG-REPLAY");

            // ---- 验收注入：`MYVK_EDITOR_ANIMDBG_SCRIPT="replay[:帧号]"` ----
            // 不点鼠标也能验 Rewind，但走的仍是上面按钮的同一条
            // `AnimatorSystem::replayRecordedFrame()`，不是验收旁路。
            // 只在确实录到帧之后跑一次；不设 env 时只有一个 static bool
            // + 一次 getenv，老场景零开销。
            static bool s_replayScriptRan = false;
            const char* dbgScript = std::getenv("MYVK_EDITOR_ANIMDBG_SCRIPT");
            if (dbgScript && dbgScript[0] && !s_replayScriptRan) {
                const animation::RewindFrame* target = nullptr;
                if (std::strcmp(dbgScript, "replay") == 0) {
                    target = f;
                } else if (std::strncmp(dbgScript, "replay:", 7) == 0) {
                    const std::uint64_t want = static_cast<std::uint64_t>(
                        std::strtoull(dbgScript + 7, nullptr, 10));
                    target = rec->find(want);
                }
                if (target) {
                    s_replayScriptRan = true;
                    doReplay(*target);
                }
            }
            if (m_lastReplayOk) {
                std::snprintf(buf, sizeof(buf), "%016llx",
                              static_cast<unsigned long long>(
                                  m_lastReplayDigest));
                ImGui::Text("%s %s %s %s", TR("Replay digest"), buf,
                            TR("match"),
                            m_lastReplayMatch ? "yes" : "no");
            }
        }
    }
    ImGui::End();
}

} // namespace editor
