// ============================================================
// editor/CutsceneWizardWindow.cpp —— 过场一键装配向导
// ============================================================

#include "CutsceneWizardWindow.h"

#include "EditorContext.h"
#include "DebugRects.h"
#include "Localization.h"
#include "PanelDock.h"

#include "ecs/Components.h"
#include "scene/CameraMove.h"
#include "scene/CameraSystem.h"
#include "scene/Scene.h"
#include "scene/SceneSerializer.h"
#include "dialogue/DialogueAsset.h"
#include "sequence/SequenceAsset.h"
#include "assets/AssetPath.h"
#include "core/Logger.h"

#include "imgui.h"

#include <algorithm>
#include <cstdio>
#include <filesystem>

namespace editor {
namespace {

constexpr const char* kWinId = "###panel_cutwiz";

// 与 EditorApp.cpp 的 assetRelative 同一道处理：写场景前先剥 "assets/" 前缀，
// 否则会落到 assets/assets/scenes/...（目录不存在 → 静默失败，2026-10-31 踩过）。
std::string assetRelative(const std::string& p) {
    static const std::string kPrefix = "assets/";
    if (p.size() > kPrefix.size() && p.compare(0, kPrefix.size(), kPrefix) == 0)
        return p.substr(kPrefix.size());
    return p;
}

// 把"资产名"清洗成合法文件名/id：只留 [A-Za-z0-9_-]，空则回落 opening。
std::string sanitizeName(const std::string& raw) {
    std::string s;
    for (const char c : raw) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                        (c >= '0' && c <= '9') || c == '_' || c == '-';
        s.push_back(ok ? c : '_');
    }
    if (s.empty()) s = "opening";
    return s;
}

} // namespace

CutsceneWizardWindow::CutsceneWizardWindow(EditorContext& ctx) : m_ctx(ctx) {
    m_name = "opening";
    std::snprintf(m_nameBuf, sizeof(m_nameBuf), "%s", m_name.c_str());
    std::snprintf(m_musicBuf, sizeof(m_musicBuf), "calm_loop");
    m_lines.push_back("……又是这个梦。");
    m_lines.push_back("今天的风，好像有点不一样。");
}

void CutsceneWizardWindow::open(const std::string& name) {
    m_open = true;
    if (!name.empty()) {
        m_name = sanitizeName(name);
        std::snprintf(m_nameBuf, sizeof(m_nameBuf), "%s", m_name.c_str());
    }
}

void CutsceneWizardWindow::close() { m_open = false; }

void CutsceneWizardWindow::captureSelection() {
    // 从当前选中的实体拿位置与朝向作为主体（若没有则保留手填值）。
    // 这里只取世界位置；旋转取 Z 分量作为 facingYaw。
    const ecs::Entity sel = m_ctx.selection();
    if (!sel.valid()) {
        m_ctx.notify(TR("Select a subject entity first (or type coordinates)"));
        return;
    }
    auto* tr = m_ctx.editorScene().world().get<ecs::TransformComponent>(sel);
    if (!tr) {
        m_ctx.notify(TR("Selected entity has no transform"));
        return;
    }
    m_subjectX = tr->position.x;
    m_subjectY = tr->position.y;
    m_subjectZ = tr->position.z + 0.9f;  // 抬到胸口高度
    m_facingDeg = tr->rotation.z * 180.0f / 3.14159265358979323846f;
    m_ctx.notify(TR("Subject pose captured from selection"));
}

void CutsceneWizardWindow::preview() {
    recipe::RecipeInput in;
    in.preset = static_cast<recipe::ShotPreset>(m_preset);
    in.name = sanitizeName(m_nameBuf);
    in.subject = glm::vec3(m_subjectX, m_subjectY, m_subjectZ);
    in.facingYaw = m_facingDeg * 3.14159265358979323846f / 180.0f;
    in.duration = m_duration;
    in.fov = m_fov;
    in.radius = m_radius;
    in.lines = m_lines;
    in.music = m_musicBuf[0] ? m_musicBuf : "";

    const recipe::RecipeResult r = recipe::build(in);
    m_lastKeys = static_cast<int>(r.seq.cameraKeys.size());
    m_lastEvents = static_cast<int>(r.seq.events.size());
    m_lastError = r.error;
    m_lastOk = r.error.empty() && !r.seq.cameraKeys.empty();
    VK_LOG_INFO("CUTWIZ-PREVIEW preset=%s keys=%d events=%d lines=%zu",
                recipe::presetName(in.preset), m_lastKeys, m_lastEvents,
                m_lines.size());
}

int CutsceneWizardWindow::assemble(std::string& err) {
    err.clear();
    if (!m_ctx.isEditing()) {
        err = TR("Stop Play mode before assembling a cutscene");
        m_lastError = err;
        m_lastOk = false;
        return 2;
    }

    recipe::RecipeInput in;
    in.preset = static_cast<recipe::ShotPreset>(m_preset);
    in.name = sanitizeName(m_nameBuf);
    in.subject = glm::vec3(m_subjectX, m_subjectY, m_subjectZ);
    in.facingYaw = m_facingDeg * 3.14159265358979323846f / 180.0f;
    in.duration = m_duration;
    in.fov = m_fov;
    in.radius = m_radius;
    in.lines = m_lines;
    in.music = m_musicBuf[0] ? m_musicBuf : "";

    recipe::RecipeResult r = recipe::build(in);
    if (!r.error.empty() || r.seq.cameraKeys.empty()) {
        err = r.error.empty() ? "recipe produced no camera keys" : r.error;
        m_lastError = err;
        m_lastOk = false;
        return 3;
    }

    // ---- 相对 assets/ 的两条路径（与 Inspector / demo 的口径一致）----
    m_lastSeqPath = "sequences/" + in.name + ".seq.json";
    m_lastDlgPath = "dialogues/" + in.name + ".dlg.json";

    ecs::Entity director{};
    ecs::Entity camA{};
    ecs::Entity camB{};

    // ---- 事务：建实体 + 挂组件 + 反解机位，一次 undo 可撤 ----
    m_ctx.structuralEdit("Assemble cutscene " + in.name, [&]() {
        scene::Scene& sc = m_ctx.editorScene();
        ecs::World& w = sc.world();

        director = sc.createObject("Director_" + in.name);
        ecs::SequencerComponent sq;
        sq.sequencePath = m_lastSeqPath;
        sq.enabled = true;
        sq.playing = true;
        sq.loop = false;
        sq.startTime = 0.0f;
        sq.speed = 1.0f;
        sq.priority = 10;
        w.add<ecs::SequencerComponent>(director, sq);

        if (r.hasDialogue) {
            ecs::DialogueComponent dc;
            dc.dialoguePath = m_lastDlgPath;
            dc.enabled = true;
            dc.autoStart = false;  // 由时间轴 Line 事件点名（演示场景同款）
            dc.cps = 24.0f;
            dc.priority = 10;
            w.add<ecs::DialogueComponent>(director, dc);
        }

        // 相机实体：没有它运镜会被静默丢弃（C1 §1 的第一个坑）。
        const int camCount = (in.preset == recipe::ShotPreset::TwoShot) ? 2 : 1;
        for (int i = 0; i < camCount; ++i) {
            const ecs::Entity cam = sc.createObject(
                camCount == 1 ? "CutsceneCam_" + in.name
                              : (i == 0 ? "CutsceneCam_A" : "CutsceneCam_B"));
            ecs::CameraComponent cc;
            cc.fov = in.fov;
            cc.priority = 100 + i;
            cc.enabled = true;
            cc.collideWithWorld = false;  // 过场相机不该被弹簧臂推着走
            w.add<ecs::CameraComponent>(cam, cc);

            // 用配方第一帧（B 机位用半程那帧）反解实体 rotation。
            const std::size_t keyIdx = (i == 0)
                ? 0
                : std::min<std::size_t>(r.seq.cameraKeys.size() - 1,
                                        r.seq.cameraKeys.size() / 2);
            const auto& key = r.seq.cameraKeys[keyIdx];
            auto* tr = w.get<ecs::TransformComponent>(cam);
            if (tr) {
                tr->position = key.position;
                scene::CameraPose pose;
                pose.position = key.position;
                pose.yaw = key.yaw;
                pose.pitch = key.pitch;
                pose.fov = key.fov;
                tr->rotation = scene::cameraEulerFor(pose);
            }
            if (i == 0) camA = cam;
            else        camB = cam;
        }

        // 多机位 marker 绑实体 guid（16 位 hex 由 guidToHex 写盘）。
        if (in.preset == recipe::ShotPreset::TwoShot) {
            recipe::bindShotCameras(
                r.seq,
                camA.valid() ? w.guid(camA) : 0ULL,
                camB.valid() ? w.guid(camB) : 0ULL);
        }
    });

    // ---- 写盘：走引擎既有的临时文件 + rename，失败 err 是人话 ----
    if (!sequence::saveSequence(m_lastSeqPath, r.seq, err)) {
        m_lastError = err;
        m_lastOk = false;
        return 4;
    }
    if (r.hasDialogue) {
        if (!dialogue::saveDialogue(m_lastDlgPath, r.dlg, err)) {
            m_lastError = err;
            m_lastOk = false;
            return 5;
        }
    } else {
        m_lastDlgPath.clear();
    }

    // ---- 保存场景，让组件 path 落盘；选中 Director 方便接着调 ----
    const std::string sceneAbs =
        assets::resolveAssetPath(assetRelative(m_ctx.scenePath()));
    scene::SceneIoResult save = scene::saveScene(m_ctx.editorScene(), sceneAbs);
    if (!save.ok) {
        err = save.error;
        m_lastError = err;
        m_lastOk = false;
        return 6;
    }
    m_ctx.dirty() = false;
    // 一键装配会连带存下当前场景里**已有的**未保存改动（等价于 Ctrl+S）。
    // 记一条日志便于追溯：万一用户之后问"我的改动什么时候没了"，有据可查。
    VK_LOG_INFO("CUTWIZ-SCENE-SAVE path=%s entities=%d", sceneAbs.c_str(),
                save.entities);
    if (director.valid()) m_ctx.select(director);

    m_lastKeys = static_cast<int>(r.seq.cameraKeys.size());
    m_lastEvents = static_cast<int>(r.seq.events.size());
    m_lastOk = true;
    m_lastError.clear();

    VK_LOG_INFO("CUTWIZ-ASSEMBLE name=%s preset=%s seq=%s dlg=%s "
                "keys=%d events=%d cams=%d dur=%.2f",
                in.name.c_str(), recipe::presetName(in.preset),
                m_lastSeqPath.c_str(),
                r.hasDialogue ? m_lastDlgPath.c_str() : "(none)",
                m_lastKeys, m_lastEvents,
                in.preset == recipe::ShotPreset::TwoShot ? 2 : 1, in.duration);
    return 0;
}

void CutsceneWizardWindow::runInjectedScript() {
    if (m_injected) return;
    const char* env = std::getenv("MYVK_EDITOR_CUTWIZ_SCRIPT");
    if (!env || !*env) return;
    m_injected = true;

    // 极简命令：assemble / preview（与 TLED_SCRIPT 同一条"只跑一次"纪律）。
    const std::string cmd = env;
    VK_LOG_INFO("CUTWIZ-INJECT cmd=%s", cmd.c_str());
    if (cmd == "assemble") {
        std::string err;
        const int rc = assemble(err);
        VK_LOG_INFO("CUTWIZ-INJECT-RESULT rc=%d err=%s", rc, err.c_str());
    } else if (cmd == "preview") {
        preview();
    } else {
        VK_LOG_WARN("CUTWIZ-INJECT-REJECT cmd=%s reason=unknown", cmd.c_str());
    }
}

void CutsceneWizardWindow::draw(bool& open) {
    if (!m_open) return;

    ImGuiWindowFlags wf = 0;
    const bool docked = applyDockHint(wf);
    if (!docked) {
        const ImGuiIO& io = ImGui::GetIO();
        ImGui::SetNextWindowSizeConstraints(ImVec2(480.0f, 420.0f),
                                            ImVec2(FLT_MAX, FLT_MAX));
        ImGui::SetNextWindowSize(ImVec2(600.0f, 680.0f), ImGuiCond_FirstUseEver);
        ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.30f,
                                       io.DisplaySize.y * 0.10f),
                                ImGuiCond_FirstUseEver);
    }

    std::string title = TR("Cutscene wizard");
    title += kWinId;
    if (!ImGui::Begin(title.c_str(), docked ? nullptr : &open, wf)) {
        ImGui::End();
        return;
    }
    logRect("CUTWIZ-WIN", ImGui::GetWindowPos(),
            ImVec2(ImGui::GetWindowPos().x + ImGui::GetWindowWidth(),
                   ImGui::GetWindowPos().y + ImGui::GetWindowHeight()));

    runInjectedScript();
    drawForm();
    ImGui::Separator();
    drawResult();

    ImGui::End();
    if (!open) close();
}

void CutsceneWizardWindow::drawForm() {
    ImGui::TextUnformatted(TR("Assemble a playable cutscene without writing JSON."));
    ImGui::TextWrapped("%s", TR("Pick a shot template, point at a subject, add a couple of lines. The wizard builds camera keys, events, dialogue and the scene rig."));
    ImGui::Separator();

    ImGui::InputText(TR("Asset name"), m_nameBuf, sizeof(m_nameBuf));
    logRect("CUTWIZ-NAME", ImGui::GetItemRectMin(), ImGui::GetItemRectMax());

    const char* presets[] = {
        recipe::presetLabel(recipe::ShotPreset::Establish),
        recipe::presetLabel(recipe::ShotPreset::Orbit),
        recipe::presetLabel(recipe::ShotPreset::TwoShot),
        recipe::presetLabel(recipe::ShotPreset::Locked),
        recipe::presetLabel(recipe::ShotPreset::CraneUp),
    };
    ImGui::Combo(TR("Shot template"), &m_preset, presets, 5);

    ImGui::SliderFloat(TR("Duration (s)"), &m_duration, 1.0f, 30.0f, "%.1f");
    ImGui::SliderFloat(TR("FOV (deg)"), &m_fov, 20.0f, 90.0f, "%.0f");
    ImGui::SliderFloat(TR("Distance (m)"), &m_radius, 1.5f, 20.0f, "%.1f");

    ImGui::Separator();
    ImGui::TextUnformatted(TR("Subject (look-at point)"));
    ImGui::PushItemWidth(-90.0f);
    ImGui::DragFloat3("##cutwiz_subject", &m_subjectX, 0.05f);
    ImGui::PopItemWidth();
    ImGui::SameLine();
    if (ImGui::Button(TR("From selection"))) captureSelection();
    ImGui::SliderFloat(TR("Facing (deg)"), &m_facingDeg, -180.0f, 180.0f, "%.0f");

    ImGui::Separator();
    ImGui::TextUnformatted(TR("Dialogue lines (one per line)"));
    ImGui::InputTextMultiline("##cutwiz_lines", m_lineBuf, sizeof(m_lineBuf),
                              ImVec2(-1.0f, 70.0f));

    ImGui::InputTextWithHint(TR("Music event"), "calm_loop", m_musicBuf,
                             sizeof(m_musicBuf));
    ImGui::Checkbox(TR("Create Director + cameras in scene"), &m_createRig);

    // 多行台词缓冲 → m_lines（每帧同步，空行丢弃）。
    m_lines.clear();
    std::string cur;
    for (const char c : m_lineBuf) {
        if (c == '\n') {
            if (!cur.empty()) m_lines.push_back(cur);
            cur.clear();
        } else if (c) {
            cur.push_back(c);
        }
    }
    if (!cur.empty()) m_lines.push_back(cur);

    ImGui::Separator();
    if (ImGui::Button(TR("Preview"))) preview();
    ImGui::SameLine();
    if (ImGui::Button(TR("Assemble cutscene"))) {
        logRect("CUTWIZ-ASSEMBLE-BTN", ImGui::GetItemRectMin(),
                ImGui::GetItemRectMax());
        std::string err;
        const int rc = assemble(err);
        if (rc != 0) m_ctx.notify(std::string(TR("Assembly failed")) + ": " + err);
        else m_ctx.notify(TR("Cutscene assembled — press Play"));
    }
}

void CutsceneWizardWindow::drawResult() {
    if (m_lastOk) {
        ImGui::TextColored(ImVec4(0.35f, 0.85f, 0.55f, 1.0f), "%s",
                           TR("Last assembly: OK"));
        ImGui::Text("%s", TR("Sequence"));
        ImGui::SameLine();
        ImGui::TextColored(ImVec4(0.65f, 0.80f, 1.0f, 1.0f), "%s",
                           m_lastSeqPath.c_str());
        if (!m_lastDlgPath.empty()) {
            ImGui::Text("%s", TR("Dialogue"));
            ImGui::SameLine();
            ImGui::TextColored(ImVec4(0.65f, 0.80f, 1.0f, 1.0f), "%s",
                               m_lastDlgPath.c_str());
        }
        ImGui::Text("%s %d  ·  %s %d", TR("Camera keys"), m_lastKeys,
                    TR("Events"), m_lastEvents);
    } else if (!m_lastError.empty()) {
        ImGui::TextColored(ImVec4(1.0f, 0.45f, 0.40f, 1.0f), "%s: %s",
                           TR("Last assembly failed"), m_lastError.c_str());
    } else {
        ImGui::TextDisabled("%s", TR("No assembly yet."));
    }
}

} // namespace editor
