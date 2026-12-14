// ============================================================
// scene/InteractionSelfTest.cpp —— 交互桥层无窗口端到端自检（P0-4）
// ============================================================

#include "scene/InteractionSelfTest.h"

#include "assets/AssetManager.h"
#include "core/Logger.h"
#include "ecs/Components.h"
#include "ecs/World.h"
#include "interaction/Interaction.h"
#include "scene/InteractionRuntime.h"
#include "scene/Scene.h"
#include "scene/SceneSerializer.h"

#include <nlohmann/json.hpp>

#include <cmath>
#include <cstdio>
#include <map>
#include <string>
#include <vector>

namespace scene {

namespace {

int g_bPass = 0;
int g_bFail = 0;

// 读端用的空 AssetManager：**没有设备**，只能安全地处理"没有资产块"的实体
// （与 `PersistenceSelfTest` 同一个夹具）。
assets::AssetManager& nullAssets() {
    static assets::AssetManager am{assets::TextureContext{}};
    return am;
}

void bCheck(bool ok, const char* name, const std::string& detail = {}) {
    if (ok) ++g_bPass;
    else ++g_bFail;
    // ⚠ detail 里不能有空格（验收脚本用 `(\S*)` 解析）。
    VK_LOG_INFO("IA-BRIDGE-TEST %s actual=%d expected=1 tol=0 detail=%s result=%s", name,
                ok ? 1 : 0, detail.c_str(), ok ? "PASS" : "FAIL");
}

std::string f3(float v) {
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%.3f", static_cast<double>(v));
    return buf;
}

// 一扇门：竖直胶囊交互区 + 一条"按键开锁"的规则。
ecs::InteractableComponent makeDoor(float radius, const std::string& state) {
    ecs::InteractableComponent c;
    c.volume.shape = interaction::VolumeShape::Capsule;
    c.volume.radius = radius;
    c.volume.halfHeight = 1.0f;
    c.promptKey = "ui.prompt.door";
    c.inputAction = "Interact";
    c.state = state;

    interaction::Rule r;
    r.on = interaction::EventKind::Interact;
    r.from = "closed";
    r.to = "open";
    interaction::Condition needKey;
    needKey.kind = interaction::CondKind::Flag;
    needKey.key = "has_key";
    needKey.op = ">=";
    needKey.value = 1.0;
    r.conditions.push_back(needKey);
    interaction::Action tween;
    tween.kind = interaction::ActionKind::Tween;
    tween.channel = interaction::TweenChannel::Rot;
    tween.to = glm::vec3(0.0f, 0.0f, -90.0f);   // 度
    tween.seconds = 0.5f;
    tween.ease = interaction::Ease::Linear;
    r.actions.push_back(tween);
    interaction::Action flag;
    flag.kind = interaction::ActionKind::SetFlag;
    flag.key = "door_opened";
    flag.value = 1.0;
    r.actions.push_back(flag);
    c.rules.push_back(r);
    return c;
}

} // namespace

int runInteractionBridgeSelfTest(int* passOut) {
    g_bPass = 0;
    g_bFail = 0;

    Scene sc;
    ecs::World& w = sc.world();

    // ---- 角色：原点在脚底，胶囊 0.35 / 0.55 ----
    const ecs::Entity player = sc.createObject("Player");
    {
        ecs::CharacterControllerComponent cc;
        cc.radius = 0.35f;
        cc.halfHeight = 0.55f;
        w.add<ecs::CharacterControllerComponent>(player, cc);
    }

    // ---- 门 A：交互区离玩家 10 m（初始在外面）----
    const ecs::Entity door = sc.createObject("Door");
    w.add<ecs::InteractableComponent>(door, makeDoor(1.5f, "closed"));
    w.get<ecs::TransformComponent>(door)->position = glm::vec3(10.0f, 0.0f, 0.0f);

    // ---- 拉杆：autoTrigger，发一条具名事件 ----
    const ecs::Entity lever = sc.createObject("Lever");
    {
        ecs::InteractableComponent c;
        c.volume.shape = interaction::VolumeShape::Sphere;
        c.volume.radius = 1.0f;
        c.autoTrigger = true;
        interaction::Rule r;
        r.on = interaction::EventKind::Interact;
        interaction::Action emit;
        emit.kind = interaction::ActionKind::Emit;
        emit.name = "lever.pulled";
        r.actions.push_back(emit);
        c.rules.push_back(r);
        w.add<ecs::InteractableComponent>(lever, c);
        w.get<ecs::TransformComponent>(lever)->position = glm::vec3(20.0f, 0.0f, 0.0f);
    }

    // ---- 监听者：收到 `lever.pulled` 就把状态改成 "pulled" ----
    // ⚠ 交互体**关掉**（`volume.enabled = false`）= 整个不参与（连事件也不收）。
    //   所以"只收事件"的做法是把它摆在远处，而不是关掉它。
    const ecs::Entity listener = sc.createObject("Listener");
    {
        ecs::InteractableComponent c;
        c.volume.shape = interaction::VolumeShape::Sphere;
        c.volume.radius = 0.5f;
        c.state = "idle";
        interaction::Rule r;
        r.on = interaction::EventKind::Event;
        r.eventName = "lever.pulled";
        r.from = "idle";
        r.to = "pulled";
        c.rules.push_back(r);
        w.add<ecs::InteractableComponent>(listener, c);
        w.get<ecs::TransformComponent>(listener)->position = glm::vec3(-50.0f, 0.0f, 0.0f);
    }

    InteractionRuntime rt;
    rt.attach(&sc);
    std::map<std::string, double> flags;
    flags["has_key"] = 1.0;
    bool pressed = false;
    rt.setFlagSink([&flags](const std::string& n) {
                auto it = flags.find(n);
                return it == flags.end() ? 0.0 : it->second;
            },
            [&flags](const std::string& n, double v) {
                flags[n] = v;
                return true;
            });
    rt.setPlayerSink([player]() { return player; });
    rt.setInputSink([&pressed](const std::string& a) {
        return pressed && a == "Interact";
    });
    rt.setPromptSink([](ecs::Entity, const std::string&) {});

    // ---- B1 初始在体积外 → 零事件 ----
    rt.tick(0.1f);
    bCheck(rt.stats().winEnters == 0 && rt.stats().winInteracts == 0,
           "B1.no-event-when-outside", "enters=" + std::to_string(rt.stats().winEnters));

    // ---- B2 把门挪到玩家身上 → Enter；门没有 enter 规则 → noRule 必须计数 ----
    w.get<ecs::TransformComponent>(door)->position = glm::vec3(0.0f, 0.0f, 0.0f);
    rt.tick(0.1f);
    bCheck(rt.stats().winEnters == 1, "B2a.enter-fired",
           "enters=" + std::to_string(rt.stats().winEnters));
    bCheck(rt.stats().winNoRule == 1, "B2b.no-rule-is-counted",
           "noRule=" + std::to_string(rt.stats().winNoRule));

    // ---- B3 按键 → 规则命中 → 状态 / 旗标 / tween ----
    pressed = true;
    rt.tick(0.1f);
    pressed = false;
    ecs::InteractableComponent* dc = w.get<ecs::InteractableComponent>(door);
    bCheck(dc && dc->state == "open", "B3a.state-changed",
           dc ? dc->state : std::string("(none)"));
    bCheck(flags.count("door_opened") == 1 && flags["door_opened"] == 1.0,
           "B3b.flag-written");
    bCheck(dc && !dc->tweens.empty(), "B3c.tween-started");

    // ---- B4 tween 跑完 → 旋转真的到 -90°（-1.5708 弧度）----
    for (int i = 0; i < 8; ++i) rt.tick(0.1f);
    const ecs::TransformComponent* dtc = w.get<ecs::TransformComponent>(door);
    bCheck(dtc && std::fabs(dtc->rotation.z + 1.5708f) < 1e-3f, "B4.tween-reaches-target",
           dtc ? f3(dtc->rotation.z) : std::string("(none)"));
    bCheck(dc && dc->tweens.empty(), "B4b.tween-finished");

    // ---- B5 玩家走远 → Exit ----
    w.get<ecs::TransformComponent>(player)->position = glm::vec3(30.0f, 0.0f, 0.0f);
    rt.tick(0.1f);
    bCheck(rt.stats().winExits == 1, "B5.exit-fired",
           "exits=" + std::to_string(rt.stats().winExits));

    // ---- B6 事件总线：拉杆 autoTrigger → emit → **下一帧**派发 ----
    w.get<ecs::TransformComponent>(player)->position = glm::vec3(20.0f, 0.0f, 0.0f);
    const std::uint64_t eventsBefore = rt.stats().winEvents;
    rt.tick(0.1f);   // 进入拉杆 → Interact → emit（进 m_next）
    ecs::InteractableComponent* lc = w.get<ecs::InteractableComponent>(listener);
    bCheck(lc && lc->state == "idle", "B6a.event-not-dispatched-same-frame",
           lc ? lc->state : std::string("(none)"));
    rt.tick(0.1f);   // 事件派发
    bCheck(lc && lc->state == "pulled", "B6b.event-dispatched-next-frame",
           lc ? lc->state : std::string("(none)"));
    bCheck(rt.stats().winEvents > eventsBefore, "B6c.event-counted");

    // ---- B7 autoTrigger 只在进入时触发一次（站在里面不刷屏）----
    const std::uint64_t interactsBefore = rt.stats().winInteracts;
    for (int i = 0; i < 5; ++i) rt.tick(0.1f);
    bCheck(rt.stats().winInteracts == interactsBefore, "B7.auto-trigger-is-edge-only",
           "delta=" + std::to_string(rt.stats().winInteracts - interactsBefore));

    // ---- B8 冷却：把玩家挪回门前，连续按键只触发一次 ----
    w.get<ecs::TransformComponent>(player)->position = glm::vec3(0.0f, 0.0f, 0.0f);
    dc->state = "closed";
    dc->cooldown = 5.0f;
    rt.tick(0.1f);   // 重新进入
    const std::uint64_t firedBefore = rt.stats().winFired;
    pressed = true;
    for (int i = 0; i < 5; ++i) rt.tick(0.1f);
    pressed = false;
    bCheck(rt.stats().winFired - firedBefore == 1, "B8.cooldown-blocks-repeat",
           "delta=" + std::to_string(rt.stats().winFired - firedBefore));

    // ---- B9 关掉交互体 → 不产出事件，占用表清空 ----
    dc->volume.enabled = false;
    rt.tick(0.1f);
    bCheck(dc->inside.empty(), "B9a.disabled-clears-occupancy",
           "n=" + std::to_string(dc->inside.size()));
    const std::uint64_t entersBefore = rt.stats().winEnters;
    rt.tick(0.1f);
    bCheck(rt.stats().winEnters == entersBefore, "B9b.disabled-emits-nothing");

    // ---- B10 存盘必须写出 interactable 块与当前状态 ----
    std::string text;
    const SceneIoResult io = sceneToJson(sc, text, /*includeEmpty=*/true);
    bool hasBlock = false;
    bool hasState = false;
    bool hasRules = false;
    if (io.ok) {
        const nlohmann::json root = nlohmann::json::parse(text, nullptr, false);
        if (root.is_object() && root.contains("entities") && root["entities"].is_array()) {
            for (const nlohmann::json& e : root["entities"]) {
                if (!e.is_object() || !e.contains("interactable")) continue;
                hasBlock = true;
                const nlohmann::json& jb = e["interactable"];
                if (jb.is_object() && jb.contains("state")) hasState = true;
                if (jb.is_object() && jb.contains("rules")) hasRules = true;
            }
        }
    }
    bCheck(io.ok && hasBlock, "B10a.json-has-interactable-block");
    bCheck(hasState, "B10b.json-has-state");
    bCheck(hasRules, "B10c.json-has-rules");

    // ================================================================ P1-1

    // ---- B11 脚本内建 tween：**不要求实体是交互体**（抽屉 / 升降台 / 相机）----
    const ecs::Entity drawer = sc.createObject("Drawer");
    w.get<ecs::TransformComponent>(drawer)->position = glm::vec3(40.0f, 0.0f, 0.0f);
    {
        const bool ok = rt.tweenEntity(drawer, "pos", glm::vec3(42.0f, 0.0f, 0.0f), 1.0f, "linear");
        bCheck(ok && rt.activeScriptTweens() == 1, "B11a.script-tween-started",
               "n=" + std::to_string(rt.activeScriptTweens()));
        for (int i = 0; i < 5; ++i) rt.tick(0.1f);   // 0.5 / 1.0 s → 线性中点
        const ecs::TransformComponent* d = w.get<ecs::TransformComponent>(drawer);
        bCheck(d && std::fabs(d->position.x - 41.0f) < 1e-3f, "B11b.script-tween-midpoint",
               d ? f3(d->position.x) : std::string("(none)"));
        for (int i = 0; i < 6; ++i) rt.tick(0.1f);
        bCheck(d && std::fabs(d->position.x - 42.0f) < 1e-3f && rt.activeScriptTweens() == 0,
               "B11c.script-tween-reaches-target",
               d ? f3(d->position.x) : std::string("(none)"));
    }

    // ---- B12 一个实体一个通道**只留一个** tween：新的顶掉旧的 ----
    {
        rt.tweenEntity(drawer, "rot", glm::vec3(0.0f, 0.0f, 30.0f), 1.0f, "linear");
        rt.tweenEntity(drawer, "rot", glm::vec3(0.0f, 0.0f, 60.0f), 1.0f, "linear");
        bCheck(rt.activeScriptTweens() == 1, "B12a.one-tween-per-channel",
               "n=" + std::to_string(rt.activeScriptTweens()));
        for (int i = 0; i < 12; ++i) rt.tick(0.1f);
        const ecs::TransformComponent* d = w.get<ecs::TransformComponent>(drawer);
        bCheck(d && std::fabs(glm::degrees(d->rotation.z) - 60.0f) < 1e-2f,
               "B12b.latest-tween-wins",
               d ? f3(glm::degrees(d->rotation.z)) : std::string("(none)"));
    }

    // ---- B13 不同通道互不影响（pos + scale 同时跑）----
    {
        rt.tweenEntity(drawer, "pos", glm::vec3(50.0f, 0.0f, 0.0f), 1.0f, "linear");
        rt.tweenEntity(drawer, "scale", glm::vec3(2.0f, 2.0f, 2.0f), 1.0f, "linear");
        bCheck(rt.activeScriptTweens() == 2, "B13a.channels-are-independent",
               "n=" + std::to_string(rt.activeScriptTweens()));
        for (int i = 0; i < 12; ++i) rt.tick(0.1f);
        const ecs::TransformComponent* d = w.get<ecs::TransformComponent>(drawer);
        bCheck(d && std::fabs(d->position.x - 50.0f) < 1e-3f &&
                   std::fabs(d->scale.x - 2.0f) < 1e-3f,
               "B13b.both-channels-finish",
               d ? f3(d->position.x) + "," + f3(d->scale.x) : std::string("(none)"));
    }

    // ---- B14 `tweenStop` **停在当前值**，不跳到终值 ----
    {
        rt.tweenEntity(drawer, "pos", glm::vec3(60.0f, 0.0f, 0.0f), 2.0f, "linear");
        for (int i = 0; i < 5; ++i) rt.tick(0.1f);   // 0.5 / 2.0 → 25%
        const bool stopped = rt.stopTweens(drawer);
        const float x = w.get<ecs::TransformComponent>(drawer)->position.x;   // 50 + 10×0.25
        bCheck(stopped && std::fabs(x - 52.5f) < 1e-2f && rt.activeScriptTweens() == 0,
               "B14a.stop-freezes-in-place", f3(x));
        rt.tick(0.1f);
        bCheck(std::fabs(w.get<ecs::TransformComponent>(drawer)->position.x - 52.5f) < 1e-2f,
               "B14b.stopped-tween-does-not-resume");
    }

    // ---- B15 非法参数必须被**拒**（不静默排队）----
    {
        const bool badChannel = rt.tweenEntity(drawer, "wobble", glm::vec3(0.0f), 1.0f, "linear");
        const bool badEase = rt.tweenEntity(drawer, "pos", glm::vec3(0.0f), 1.0f, "bounce");
        const bool badEntity = rt.tweenEntity(ecs::Entity{}, "pos", glm::vec3(0.0f), 1.0f, "");
        bCheck(!badChannel && !badEase && !badEntity, "B15a.bad-args-are-rejected");
        bCheck(rt.activeScriptTweens() == 0, "B15b.rejected-tweens-are-not-queued",
               "n=" + std::to_string(rt.activeScriptTweens()));
    }

    // ---- B16 零时长 = 立刻到位（瞬移是合法配置）----
    {
        const bool ok = rt.tweenEntity(drawer, "rot", glm::vec3(0.0f, 0.0f, -90.0f), 0.0f, "linear");
        const ecs::TransformComponent* d = w.get<ecs::TransformComponent>(drawer);
        bCheck(ok && d && std::fabs(glm::degrees(d->rotation.z) + 90.0f) < 1e-2f &&
                   rt.activeScriptTweens() == 0,
               "B16.zero-duration-is-instant",
               d ? f3(glm::degrees(d->rotation.z)) : std::string("(none)"));
    }

    // ---- B17 加载期规则校验：死规则必须被报出来，**健康的表不能误报** ----
    //
    // ⚠ 在**独立的新场景**上验：主场景跑到这里时门已经是 "open"、监听者已经是
    //   "pulled"，拿"当前状态"当可达性起点会把**已经走过的转移**误报成死规则
    //   （`validateRules` 的可达性是"初始状态 ∪ 所有 to"，只对**加载期**成立，
    //   所以桥层只在 `reset()` 后的第一帧自动跑一次）。
    {
        Scene sc2;
        ecs::World& w2 = sc2.world();
        // 一扇正常的门（`makeDoor`：from=closed / to=open + tween + setFlag）→ 零问题。
        const ecs::Entity okDoor = sc2.createObject("OkDoor");
        w2.add<ecs::InteractableComponent>(okDoor, makeDoor(1.5f, "closed"));
        // 一条死规则（from 拼错）+ 一条"命中了什么都不发生"的规则。
        const ecs::Entity broken = sc2.createObject("BrokenRule");
        ecs::InteractableComponent c;
        c.volume.shape = interaction::VolumeShape::Sphere;
        c.volume.radius = 0.5f;
        c.state = "closed";
        interaction::Rule dead;
        dead.on = interaction::EventKind::Interact;
        dead.from = "opne";   // 拼错 → 永不命中
        dead.to = "open";
        interaction::Action em;
        em.kind = interaction::ActionKind::Emit;
        em.name = "x";
        dead.actions.push_back(em);
        c.rules.push_back(dead);
        interaction::Rule noop;
        noop.on = interaction::EventKind::Enter;   // 没有 to / 动作 / 钩子
        c.rules.push_back(noop);
        w2.add<ecs::InteractableComponent>(broken, c);

        InteractionRuntime rt2;
        rt2.attach(&sc2);
        rt2.tick(0.1f);   // 首帧自动校验（不需要任何 sink）
        bCheck(rt2.stats().winRuleIssues == 2, "B17a.only-the-broken-rules-are-reported",
               "n=" + std::to_string(rt2.stats().winRuleIssues));
        bCheck(rt2.validateScene() == 2, "B17b.validate-is-repeatable",
               "n=" + std::to_string(rt2.validateScene()));
    }

    // ---- B18 存档往返：state 保留、`stateTime` 归零、**不恢复"开到一半"** ----
    {
        dc->volume.enabled = true;
        dc->state = "open";
        dc->stateTime = 3.5f;
        interaction::TweenRuntime t;
        interaction::tweenBegin(t, interaction::TweenChannel::Rot, glm::vec3(0.0f),
                                glm::vec3(0.0f, 0.0f, -90.0f), 5.0f, interaction::Ease::Linear);
        dc->tweens.push_back(t);   // "开到一半"不该被存下来

        std::string text2;
        const SceneIoResult io2 = sceneToJson(sc, text2, /*includeEmpty=*/true);
        Scene reload;
        const SceneIoResult io3 = sceneFromJson(reload, nullAssets(), text2);
        const ecs::InteractableComponent* rc = nullptr;
        if (io2.ok && io3.ok) {
            reload.world().each<ecs::InteractableComponent>(
                [&](ecs::Entity e, const ecs::InteractableComponent& c2) {
                    const ecs::NameComponent* n = reload.world().get<ecs::NameComponent>(e);
                    if (n && n->name == "Door") rc = &c2;
                });
        }
        bCheck(rc != nullptr, "B18a.reloaded-has-door");
        bCheck(rc && rc->state == "open", "B18b.state-survives-reload",
               rc ? rc->state : std::string("(none)"));
        bCheck(rc && rc->stateTime == 0.0f, "B18c.state-time-resets",
               rc ? f3(rc->stateTime) : std::string("(none)"));
        bCheck(rc && rc->tweens.empty() && rc->inside.empty(),
               "B18d.half-open-tween-is-not-restored");
        // ⚠ `triggers` 是**进度计数**，刻意不存盘 —— 判据不能跨存档依赖它。
        bCheck(rc && rc->triggers == 0, "B18e.trigger-counter-is-not-saved");
    }

    // ---- B19 加载期断链校验：跨实体引用必须在加载期报出来（P1-2）----
    //
    // ⚠ 同样在**独立新场景**上验（与 B17 同一条理由：加载期快照）。
    // ⚠ 这里**没有脚本运行时**（`m_scripts` 为空）→ 钩子一律 `known=false`
    //   → 钩子类断链**不该报**（"查不了就闭嘴"）。能验的是不依赖脚本的三类：
    //   目标实体不存在、事件悬空、以及"实体没有脚本 → 钩子确定不存在"。
    {
        Scene sc3;
        ecs::World& w3 = sc3.world();

        // 一个**没有脚本**的目标实体：钩子确定不存在（照报）。
        const ecs::Entity plain = sc3.createObject("PlainTarget");

        // 发射端：一条 `emit` → 事件总线里确实有 "door.opened"。
        const ecs::Entity lever = sc3.createObject("Lever");
        {
            ecs::InteractableComponent c;
            c.volume.shape = interaction::VolumeShape::Sphere;
            c.volume.radius = 0.5f;
            c.state = "off";
            interaction::Rule r;
            r.on = interaction::EventKind::Interact;
            r.from = "off";
            r.to = "on";
            interaction::Action em;
            em.kind = interaction::ActionKind::Emit;
            em.name = "door.opened";
            r.actions.push_back(em);
            c.rules.push_back(r);
            w3.add<ecs::InteractableComponent>(lever, c);
        }

        // 接收端：一个悬空事件 + 一个指向不存在实体的 call + 一个指向无脚本实体的 call。
        const ecs::Entity listener = sc3.createObject("Listener");
        {
            ecs::InteractableComponent c;
            c.volume.shape = interaction::VolumeShape::Sphere;
            c.volume.radius = 0.5f;
            c.state = "closed";

            interaction::Rule orphan;
            orphan.on = interaction::EventKind::Event;
            orphan.eventName = "door.clsoed";   // 拼错 → 全场景没人 emit
            orphan.to = "open";
            c.rules.push_back(orphan);

            interaction::Rule okEv;
            okEv.on = interaction::EventKind::Event;
            okEv.eventName = "door.opened";     // 有人 emit → 不该报
            okEv.to = "closed";
            c.rules.push_back(okEv);

            interaction::Rule noTarget;
            noTarget.on = interaction::EventKind::Interact;
            noTarget.to = "open";
            interaction::Action miss;
            miss.kind = interaction::ActionKind::Call;
            miss.name = "open";
            miss.target = "NoSuchEntity";
            noTarget.actions.push_back(miss);
            c.rules.push_back(noTarget);

            interaction::Rule noScript;
            noScript.on = interaction::EventKind::Interact;
            noScript.to = "open";
            interaction::Action hook;
            hook.kind = interaction::ActionKind::Call;
            hook.name = "open";
            hook.target = "PlainTarget";   // 存在，但**没有脚本**
            noScript.actions.push_back(hook);
            c.rules.push_back(noScript);

            w3.add<ecs::InteractableComponent>(listener, c);
        }
        (void)plain;

        InteractionRuntime rt3;
        rt3.attach(&sc3);
        const int n = rt3.validateLinks();
        // 恰好三条：悬空事件 + 目标不存在 + 无脚本目标的钩子。
        // 多了说明**误报**（作者会为消红去改本来正确的规则）。
        bCheck(n == 3, "B19a.only-the-broken-links-are-reported", "n=" + std::to_string(n));
        bCheck(rt3.stats().winLinkIssues == 3, "B19b.link-issues-are-counted",
               "n=" + std::to_string(rt3.stats().winLinkIssues));

        // 名字表（清单面板的数据源）：事件收发两端都要在。
        const InteractionRuntime::LinkTables& lt = rt3.linkTables();
        bCheck(lt.emittedEvents.count("door.opened") == 1, "B19c.emitted-event-collected");
        bCheck(!lt.listeners.empty() && !lt.emitters.empty(), "B19d.wiring-table-is-built",
               "emitters=" + std::to_string(lt.emitters.size()) + ",listeners=" +
                   std::to_string(lt.listeners.size()));
        bCheck(lt.eventBusKnown, "B19e.event-bus-is-known");

        // 没有 emit 的场景 → `eventBusKnown == false` → 悬空检查整体闭嘴。
        Scene sc4;
        ecs::World& w4 = sc4.world();
        const ecs::Entity lonely = sc4.createObject("Lonely");
        {
            ecs::InteractableComponent c;
            c.volume.shape = interaction::VolumeShape::Sphere;
            c.volume.radius = 0.5f;
            c.state = "closed";
            interaction::Rule r;
            r.on = interaction::EventKind::Event;
            r.eventName = "nobody.emits.this";
            r.to = "open";
            c.rules.push_back(r);
            w4.add<ecs::InteractableComponent>(lonely, c);
        }
        InteractionRuntime rt4;
        rt4.attach(&sc4);
        bCheck(rt4.validateLinks() == 0 && !rt4.linkTables().eventBusKnown,
               "B19f.no-emitter-anywhere-means-silence",
               "n=" + std::to_string(rt4.validateLinks()));
    }

    VK_LOG_INFO("INTERACTION-BRIDGE-TOTAL pass=%d fail=%d", g_bPass, g_bFail);
    if (passOut) *passOut = g_bPass;
    return g_bFail;
}

} // namespace scene
