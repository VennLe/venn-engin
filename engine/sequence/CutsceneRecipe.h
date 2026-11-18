#pragma once
// ============================================================
// sequence/CutsceneRecipe —— 过场"配方"数据层（一键装配的数学核心）
//
// 把**演出意图**（用哪个模板、主体在哪、朝哪、多长、说什么台词）
// 翻译成 SequenceAsset + DialogueAsset，全程不碰文件系统、不碰场景、
// 不碰编辑器 —— 所以能在 --selftest 里纯 CPU 验算。
//
// 写盘 / 建实体 / 填 guid 是编辑器向导（CutsceneWizardWindow）的事：
//   · 数据层产出 shots[] 的 marker 与 label，cameraGuid 留 0，
//     由向导建完相机实体后 bindShotCameras() 填进去。
//   · 台词 id 就是资产名（与 docs/dialogue.md 的约定一致）。
//
// ------------------------------------------------------------
// ⚠ 机位反解必须和引擎同一套约定（engine/scene/CameraSystem.cpp 的 poseFromWorld）
//   forward = (-cos(pitch)·cos(yaw), +cos(pitch)·sin(yaw), -sin(pitch))
//   yaw     = atan2(fwd.y, -fwd.x)
//   pitch   = asin(-fwd.z)         （正 = 相机在上方俯视）
// 千万别用"常见 FPS 那套 yaw=atan2(dx,dz)"：那样生成的过场在编辑器里
// 看着对、进 Play 差 90°，而两边各自自洽 —— 没有日志能看出来。
// 自检的 look-at 点积断言钉的就是这一条。
// ============================================================

#include "dialogue/DialogueAsset.h"
#include "sequence/SequenceAsset.h"

#include "core/Logger.h"

#include <glm/glm.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

namespace recipe {

// ---------------------------------------------------------------- 模板
enum class ShotPreset : int {
    Establish = 0,  // 建立镜头：远景高位推近主体，开场引子
    Orbit = 1,      // 环绕：绕主体 -60°→+60°，展示全身
    TwoShot = 2,    // 正反打：两台实体机位在半程硬切（用 shots[] marker）
    Locked = 3,     // 固定机位：只打一帧，最省事的对白机位
    CraneUp = 4,    // 升降：低机位贴身 → 升高拉远，收尾用
    Count = 5,
};

inline const char* presetName(ShotPreset p) {
    switch (p) {
    case ShotPreset::Establish: return "Establish";
    case ShotPreset::Orbit:     return "Orbit";
    case ShotPreset::TwoShot:   return "TwoShot";
    case ShotPreset::Locked:    return "Locked";
    case ShotPreset::CraneUp:   return "CraneUp";
    default:                    return "Establish";
    }
}

inline const char* presetLabel(ShotPreset p) {
    switch (p) {
    case ShotPreset::Establish: return "Establish · 远景推近";
    case ShotPreset::Orbit:     return "Orbit · 环绕展示";
    case ShotPreset::TwoShot:   return "TwoShot · 正反打切镜";
    case ShotPreset::Locked:    return "Locked · 固定机位";
    case ShotPreset::CraneUp:   return "CraneUp · 升降拉远";
    default:                    return "Establish · 远景推近";
    }
}

inline bool parsePreset(const std::string& s, ShotPreset& out) {
    if (s == "Establish") { out = ShotPreset::Establish; return true; }
    if (s == "Orbit")     { out = ShotPreset::Orbit; return true; }
    if (s == "TwoShot")   { out = ShotPreset::TwoShot; return true; }
    if (s == "Locked")    { out = ShotPreset::Locked; return true; }
    if (s == "CraneUp")   { out = ShotPreset::CraneUp; return true; }
    return false;
}

// ---------------------------------------------------------------- 输入
struct RecipeInput {
    ShotPreset preset = ShotPreset::Establish;
    // 关注点（通常是主体胸口高度）。所有关键帧都朝它看。
    glm::vec3 subject{0.0f, 0.0f, 0.9f};
    // 主体朝向（弧度，对应实体 rotation.z）。azimuth=0 = 站在主体正前方。
    float facingYaw = 0.0f;
    float duration = 8.0f;
    float fov = 45.0f;
    float radius = 5.0f;            // 基准距离（米）
    std::string name = "opening";   // 资产名 = 台词 id
    std::vector<std::string> lines; // 空 = 不生成对话资产
    std::string music;              // 空 = 不写 Music 事件
};

struct RecipeResult {
    sequence::SequenceAsset seq;
    dialogue::DialogueAsset dlg;
    bool hasDialogue = false;
    std::string error;
};

namespace detail {

// 引擎约定下的机位前向（与 poseFromWorld 互为逆运算）。
inline glm::vec3 forwardOf(float yaw, float pitch) {
    const float cp = std::cos(pitch);
    return glm::vec3(-cp * std::cos(yaw), cp * std::sin(yaw), -std::sin(pitch));
}

// 在主体周围取一点：heading 是主体朝向，azimuthDeg 是相对它的方位角。
inline glm::vec3 orbitPoint(const glm::vec3& center, float heading,
                            float azimuthDeg, float radius, float height) {
    const float a = heading + glm::radians(azimuthDeg);
    return glm::vec3(center.x + std::cos(a) * radius,
                     center.y + std::sin(a) * radius,
                     center.z + height);
}

// 由"相机位置 → 关注点"反解引擎口径的 yaw/pitch。
inline sequence::SeqCameraKey makeKey(float t, const glm::vec3& cam,
                                      const glm::vec3& target, float fov,
                                      sequence::Ease ease) {
    sequence::SeqCameraKey k;
    k.t = t;
    k.position = cam;
    const glm::vec3 f = glm::normalize(target - cam);
    k.yaw = std::atan2(f.y, -f.x);
    k.pitch = std::asin(std::clamp(-f.z, -1.0f, 1.0f));
    k.fov = fov;
    k.ease = ease;
    return k;
}

inline float clampDuration(float d) {
    return std::max(0.5f, std::min(600.0f, d));
}

} // namespace detail

// ---------------------------------------------------------------- 构建
inline RecipeResult build(const RecipeInput& in) {
    using namespace detail;
    RecipeResult out;
    const float dur = clampDuration(in.duration);
    const float radius = std::max(0.8f, in.radius);
    const glm::vec3& sub = in.subject;
    const auto smooth = sequence::Ease::Smooth;
    const auto linear = sequence::Ease::Linear;

    out.seq.name = in.name;
    out.seq.loop = false;
    out.seq.duration = dur;  // 必须显式写：拖拽末帧才不会"看起来没生效"
    out.seq.comment = "Auto-assembled by Cutscene Wizard. "
                      "yaw/pitch are radians; ease describes the segment "
                      "from this key to the next.";

    auto add = [&](float t, float az, float r, float h, float fov,
                   sequence::Ease ease) {
        out.seq.cameraKeys.push_back(
            makeKey(std::min(t, dur),
                    orbitPoint(sub, in.facingYaw, az, radius * r, h),
                    sub, fov, ease));
    };

    switch (in.preset) {
    case ShotPreset::Establish:
        add(0.0f,        -35.0f, 1.60f, 1.60f, in.fov * 1.10f, smooth);
        add(dur * 0.35f, -20.0f, 1.25f, 1.10f, in.fov,          smooth);
        add(dur * 0.70f,  -8.0f, 0.95f, 0.55f, in.fov * 0.92f,  smooth);
        add(dur,           0.0f, 0.80f, 0.30f, in.fov * 0.90f,  smooth);
        break;
    case ShotPreset::Orbit:
        add(0.0f,        -60.0f, 1.10f, 0.55f, in.fov, linear);
        add(dur * 0.25f, -30.0f, 1.10f, 0.55f, in.fov, linear);
        add(dur * 0.50f,   0.0f, 1.10f, 0.55f, in.fov, linear);
        add(dur * 0.75f,  30.0f, 1.10f, 0.55f, in.fov, linear);
        add(dur,          60.0f, 1.10f, 0.55f, in.fov, linear);
        break;
    case ShotPreset::TwoShot:
        // 关键帧轨是"没绑定 marker 时"的回落机位；两个实体机位由 shots[] 接管。
        add(0.0f,        -25.0f, 1.15f, 0.60f, in.fov, smooth);
        add(dur * 0.50f,  25.0f, 1.15f, 0.60f, in.fov, smooth);
        add(dur,         -10.0f, 1.15f, 0.60f, in.fov, smooth);
        {
            sequence::SeqShot a;
            a.t = 0.0f;
            a.label = "A 正面";
            out.seq.shots.push_back(a);
            sequence::SeqShot b;
            b.t = dur * 0.5f;
            b.label = "B 反打";
            out.seq.shots.push_back(b);
        }
        break;
    case ShotPreset::Locked:
        add(0.0f, 0.0f, 1.0f, 0.60f, in.fov, smooth);
        break;
    case ShotPreset::CraneUp:
        add(0.0f,        -10.0f, 0.70f, -0.35f, in.fov * 0.90f, smooth);
        add(dur * 0.50f,   0.0f, 1.00f,  0.60f, in.fov,          smooth);
        add(dur,          10.0f, 1.50f,  2.00f, in.fov * 1.12f,  smooth);
        break;
    default:
        out.error = "unknown preset";
        return out;
    }

    // ---- 事件：全部 t < duration（t == duration 的事件永远不发）----
    sequence::SeqEvent fadeIn;
    fadeIn.t = 0.0f;
    fadeIn.kind = "Fade";
    fadeIn.payload = "in";
    out.seq.events.push_back(fadeIn);

    if (!in.lines.empty()) {
        sequence::SeqEvent line;
        line.t = dur * 0.40f;
        line.kind = "Line";
        line.payload = in.name;  // 文件名就是台词 id
        out.seq.events.push_back(line);
    }
    if (!in.music.empty()) {
        sequence::SeqEvent music;
        music.t = dur * 0.65f;
        music.kind = "Music";
        music.payload = in.music;
        out.seq.events.push_back(music);
    }
    sequence::SeqEvent fadeOut;
    fadeOut.t = std::max(0.0f, dur - 0.2f);
    fadeOut.kind = "Fade";
    fadeOut.payload = "out";
    out.seq.events.push_back(fadeOut);

    // ---- 台词骨架：id 按 l1..lN，next 串起来，最后一句结束 ----
    if (!in.lines.empty()) {
        out.hasDialogue = true;
        out.dlg.name = in.name;
        out.dlg.startId = "l1";
        for (std::size_t i = 0; i < in.lines.size(); ++i) {
            dialogue::DlgNode n;
            n.id = "l" + std::to_string(i + 1);
            n.speaker = "";
            n.text = in.lines[i];
            if (i + 1 < in.lines.size()) n.nextId = "l" + std::to_string(i + 2);
            out.dlg.nodes.push_back(std::move(n));
        }
    }
    return out;
}

// 向导建完相机实体后，把 guid 填进 shots[]（数据层不知道实体 guid）。
inline void bindShotCameras(sequence::SequenceAsset& seq,
                            std::uint64_t camA, std::uint64_t camB) {
    if (seq.shots.size() > 0) seq.shots[0].cameraGuid = camA;
    if (seq.shots.size() > 1) seq.shots[1].cameraGuid = camB;
}

// ---------------------------------------------------------------- 自检
// 返回失败条数（0 = 全过）。打印 RECIPE-TOTAL。
inline int runCutsceneRecipeSelfTest() {
    int pass = 0, fail = 0;
    auto ck = [&](bool ok, const char* what) {
        if (ok) ++pass;
        else { ++fail; VK_LOG_WARN("RECIPE-FAIL %s", what); }
    };

    // A · 模板名往返
    for (int i = 0; i < static_cast<int>(ShotPreset::Count); ++i) {
        ShotPreset p = static_cast<ShotPreset>(i);
        ShotPreset back = ShotPreset::Locked;
        ck(parsePreset(presetName(p), back) && back == p, "preset name roundtrip");
    }

    // B · 每个模板：写回→解析往返 + 朝向主体 + 事件时刻合法 + 确定性
    for (int i = 0; i < static_cast<int>(ShotPreset::Count); ++i) {
        RecipeInput in;
        in.preset = static_cast<ShotPreset>(i);
        in.name = "recipe_test";
        in.subject = glm::vec3(1.5f, -0.5f, 1.0f);
        in.facingYaw = 0.6f;
        in.duration = 7.0f;
        in.lines = {"第一句", "第二句"};
        in.music = "calm_loop";

        const RecipeResult r = build(in);
        const RecipeResult r2 = build(in);
        ck(r.error.empty(), "build has no error");
        ck(!r.seq.cameraKeys.empty(), "has camera keys");
        ck(sequence::toJson(r.seq) == sequence::toJson(r2.seq), "deterministic sequence");

        std::string err;
        const std::string text = sequence::toJson(r.seq);
        sequence::SequenceAsset parsed;
        ck(sequence::parseSequence(text, "recipe_test.seq.json", parsed), "sequence parses");
        ck(parsed.valid, "sequence valid");
        ck(parsed.cameraKeys.size() == r.seq.cameraKeys.size(), "key count preserved");
        ck(std::fabs(parsed.duration - 7.0f) < 1.0e-3f, "duration preserved");

        bool sorted = true;
        for (std::size_t k = 1; k < parsed.cameraKeys.size(); ++k)
            if (parsed.cameraKeys[k].t < parsed.cameraKeys[k - 1].t) sorted = false;
        ck(sorted, "keys sorted by t");

        bool aimed = true;
        for (const auto& key : parsed.cameraKeys) {
            const glm::vec3 f = detail::forwardOf(key.yaw, key.pitch);
            const glm::vec3 want = glm::normalize(in.subject - key.position);
            if (glm::dot(f, want) < 0.999f) aimed = false;
        }
        ck(aimed, "all keys look at subject");

        bool eventsOk = true;
        for (const auto& ev : parsed.events)
            if (ev.t < 0.0f || ev.t >= parsed.duration) eventsOk = false;
        ck(eventsOk, "events strictly before duration");

        if (in.preset == ShotPreset::TwoShot)
            ck(parsed.shots.size() == 2 && parsed.shots[0].label == "A 正面",
               "two-shot markers");

        if (r.hasDialogue) {
            dialogue::DialogueAsset dp;
            const std::string dtext = dialogue::toJson(r.dlg);
            ck(dialogue::parseDialogue(dtext, "recipe_test.dlg.json", dp), "dialogue parses");
            ck(dp.valid && dp.nodes.size() == 2, "dialogue nodes preserved");
            ck(dp.startId == "l1" && dp.nodes[0].nextId == "l2", "dialogue chain");
            ck(dialogue::toJson(r.dlg) == dialogue::toJson(build(in).dlg),
               "deterministic dialogue");
        }
    }

    // C · 无台词时不产对话资产；bindShotCameras 填 guid
    {
        RecipeInput in;
        in.preset = ShotPreset::Locked;
        in.lines.clear();
        RecipeResult r = build(in);
        ck(!r.hasDialogue && r.dlg.nodes.empty(), "no dialogue when no lines");

        in.preset = ShotPreset::TwoShot;
        r = build(in);
        bindShotCameras(r.seq, 0x1122334455667788ULL, 0x8877665544332211ULL);
        ck(r.seq.shots[0].cameraGuid == 0x1122334455667788ULL &&
           r.seq.shots[1].cameraGuid == 0x8877665544332211ULL,
           "bind shot cameras");
    }

    VK_LOG_INFO("RECIPE-TOTAL pass=%d fail=%d presets=%d", pass, fail,
                static_cast<int>(ShotPreset::Count));
    return fail;
}

} // namespace recipe
