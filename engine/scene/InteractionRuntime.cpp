// ============================================================
// scene/InteractionRuntime.cpp —— 世界 ↔ 交互的桥（P0-4）
// ============================================================

#include "scene/InteractionRuntime.h"

#include "core/Logger.h"
#include "ecs/Components.h"
#include "ecs/World.h"
#include "scene/GameplayRuntime.h"
#include "scene/Scene.h"
#include "script/ScriptRuntime.h"

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <string>
#include <vector>

namespace scene {

namespace {

// 交互体当前**局部**变换里对应通道的值。旋转以**度**为单位（与规则的
// `to` 同一口径），避免"规则写 -90、实现按弧度"的静默错位。
glm::vec3 readLocal(const ecs::TransformComponent& tc, interaction::TweenChannel ch) {
    switch (ch) {
        case interaction::TweenChannel::Pos: return tc.position;
        case interaction::TweenChannel::Rot:
            return glm::degrees(tc.rotation);
        case interaction::TweenChannel::Scale: return tc.scale;
    }
    return tc.position;
}

void writeLocal(ecs::TransformComponent& tc, interaction::TweenChannel ch,
                const glm::vec3& v) {
    switch (ch) {
        case interaction::TweenChannel::Pos: tc.position = v; break;
        case interaction::TweenChannel::Rot: tc.rotation = glm::radians(v); break;
        case interaction::TweenChannel::Scale: tc.scale = v; break;
    }
}

} // namespace

// ---------------------------------------------------------------- 基础

void InteractionRuntime::reset() {
    m_stats = InteractionStats{};
    m_pending.clear();
    m_next.clear();
    m_scriptTweens.clear();
    m_warned.clear();
    m_links = LinkTables{};   // 名字表是加载期快照，换场景必须重建
    m_linksBuilt = false;
    m_validated = false;   // 换场景 / 新一局：规则表要重新校验一遍
    m_frame = 0;
    m_dt = 0.0f;
}

ecs::InteractableComponent* InteractionRuntime::comp(ecs::Entity e) {
    if (!m_scene || !e.valid()) return nullptr;
    return m_scene->world().get<ecs::InteractableComponent>(e);
}

const ecs::InteractableComponent* InteractionRuntime::comp(ecs::Entity e) const {
    if (!m_scene || !e.valid()) return nullptr;
    return m_scene->world().get<ecs::InteractableComponent>(e);
}

void InteractionRuntime::warnOnce(const std::string& key, const char* fmt, ...) {
    if (!m_warned.insert(key).second) return;   // 同一条只打一次，不刷屏
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    VK_LOG_INFO("%s", buf);
}

// ---------------------------------------------------------------- 脚本动词

bool InteractionRuntime::setState(ecs::Entity e, const std::string& state) {
    ecs::InteractableComponent* c = comp(e);
    if (!c) return false;
    c->state = state;
    c->stateTime = 0.0f;
    return true;
}

std::string InteractionRuntime::stateOf(ecs::Entity e) const {
    const ecs::InteractableComponent* c = comp(e);
    return c ? c->state : std::string();
}

bool InteractionRuntime::setEnabled(ecs::Entity e, bool on) {
    ecs::InteractableComponent* c = comp(e);
    if (!c) return false;
    c->volume.enabled = on;
    return true;
}

bool InteractionRuntime::isEnabled(ecs::Entity e) const {
    const ecs::InteractableComponent* c = comp(e);
    return c && c->volume.enabled;
}

void InteractionRuntime::emit(const std::string& name) {
    if (name.empty()) return;
    // ⚠ 队列有上限：一条写错的规则（"自己 emit 自己"）不该把一帧跑成死循环。
    if (m_pending.size() >= 64) {
        warnOnce("emit-overflow", "%sEVENT-OVERFLOW name=%s dropped=1", kLogPrefix,
                 name.c_str());
        return;
    }
    m_pending.push_back(name);
}

// ---------------------------------------------------------------- 脚本内建 tween（P1-1）

void InteractionRuntime::cancelTweensOn(ecs::Entity e, interaction::TweenChannel ch) {
    // ⚠ 规则动作的补间存在组件里、脚本的在 `m_scriptTweens` 里 —— 两边都要顶掉，
    //   漏一边就是"两个 tween 抢同一个通道"（门每帧来回抖，日志无痕）。
    m_scriptTweens.erase(std::remove_if(m_scriptTweens.begin(), m_scriptTweens.end(),
                                        [&](const EntityTween& et) {
                                            return et.e == e && et.t.channel == ch;
                                        }),
                         m_scriptTweens.end());
    if (ecs::InteractableComponent* c = comp(e)) {
        c->tweens.erase(std::remove_if(c->tweens.begin(), c->tweens.end(),
                                       [&](const interaction::TweenRuntime& t) {
                                           return t.channel == ch;
                                       }),
                        c->tweens.end());
    }
}

bool InteractionRuntime::tweenEntity(ecs::Entity e, const std::string& channel,
                                     const glm::vec3& to, float seconds,
                                     const std::string& ease) {
    if (!m_scene) return false;
    if (!e.valid() || !m_scene->world().alive(e)) {
        warnOnce("tween-badentity", "%sTWEEN-BADENTITY channel=%s", kLogPrefix, channel.c_str());
        return false;
    }
    interaction::TweenChannel ch = interaction::TweenChannel::Rot;
    if (!interaction::parseTweenChannel(channel, ch)) {
        warnOnce("tween-badchannel-" + channel, "%sTWEEN-BADCHANNEL entity=%u channel=%s",
                 kLogPrefix, static_cast<unsigned>(e.id), channel.c_str());
        return false;
    }
    // 缓动名可以省略（默认 `outCubic`，与规则动作的默认值一致）；写了就必须认得。
    interaction::Ease es = interaction::Ease::OutCubic;
    if (!ease.empty() && !interaction::parseEase(ease, es)) {
        warnOnce("tween-badease-" + ease, "%sTWEEN-BADEASE entity=%u ease=%s", kLogPrefix,
                 static_cast<unsigned>(e.id), ease.c_str());
        return false;
    }
    ecs::TransformComponent* tc = m_scene->world().get<ecs::TransformComponent>(e);
    if (!tc) {
        warnOnce("tween-notransform-script", "%sTWEEN-NOTRANSFORM entity=%u channel=%s",
                 kLogPrefix, static_cast<unsigned>(e.id), channel.c_str());
        return false;
    }

    cancelTweensOn(e, ch);

    interaction::TweenRuntime t;
    interaction::tweenBegin(t, ch, readLocal(*tc, ch), to, seconds, es);
    ++m_stats.winScriptTweens;
    if (!t.active) {
        // 零时长 = 立刻到位（与规则动作同一条纪律）。缩放通道不同步刚体：
        // 碰撞形状的尺寸是建物理世界时烘进去的。
        writeLocal(*tc, ch, to);
        if (ch != interaction::TweenChannel::Scale && m_bodySync) m_bodySync(e);
        return true;
    }
    EntityTween et;
    et.e = e;
    et.t = t;
    m_scriptTweens.push_back(et);
    return true;
}

bool InteractionRuntime::stopTweens(ecs::Entity e) {
    if (!m_scene || !e.valid()) return false;
    const std::size_t before = m_scriptTweens.size();
    m_scriptTweens.erase(std::remove_if(m_scriptTweens.begin(), m_scriptTweens.end(),
                                        [&](const EntityTween& et) { return et.e == e; }),
                         m_scriptTweens.end());
    std::size_t removed = before - m_scriptTweens.size();
    // ⚠ **停在当前值**，不跳到终值 —— 终值是 `TweenRuntime::to`，而"停"要的是
    //   冻结。跳过去的话 `tweenStop` 就变成了"立刻完成"，两者语义完全不同。
    if (ecs::InteractableComponent* c = comp(e)) {
        removed += c->tweens.size();
        c->tweens.clear();
    }
    return removed > 0;
}

// ---------------------------------------------------------------- 加载期规则校验（P1-1）

int InteractionRuntime::validateScene() {
    if (!m_scene) return 0;
    ecs::World& w = m_scene->world();
    std::vector<ecs::Entity> order;
    w.each<ecs::InteractableComponent>(
        [&](ecs::Entity e, ecs::InteractableComponent&) { order.push_back(e); });
    std::sort(order.begin(), order.end(),
              [](ecs::Entity a, ecs::Entity b) { return a.id < b.id; });

    int issues = 0;
    for (ecs::Entity e : order) {
        const ecs::InteractableComponent* c = comp(e);
        if (!c) continue;
        // ⚠ 用**组件当前的状态**当"初始状态"：加载期它就是场景文件里写的那个；
        //   跑起来之后 state 会被规则改掉，那时再校验会把已经走过的转移
        //   误判成死规则（所以只在 `reset()` 后的第一帧自动跑一次）。
        const std::vector<interaction::RuleIssue> found =
            interaction::validateRules(c->rules, c->state);
        for (const interaction::RuleIssue& is : found) {
            ++issues;
            ++m_stats.winRuleIssues;
            char key[192];
            std::snprintf(key, sizeof(key), "ruleissue-%u-%d-%s-%s",
                          static_cast<unsigned>(e.id), is.rule,
                          interaction::ruleIssueCodeName(is.code), is.detail.c_str());
            warnOnce(key, "%sRULE-ISSUE entity=%u rule=%d code=%s detail=%s", kLogPrefix,
                     static_cast<unsigned>(e.id), is.rule,
                     interaction::ruleIssueCodeName(is.code), is.detail.c_str());
        }
    }
    if (issues > 0) {
        VK_LOG_INFO("%sRULE-ISSUES units=%d issues=%d", kLogPrefix,
                    static_cast<int>(order.size()), issues);
    }
    return issues;
}

// ---------------------------------------------------------------- 断链校验（P1-2）

namespace {

// 从脚本源码里抠出 `emitEvent("name")` 的字面量事件名。
// ⚠ 遇到**非字面量**参数（变量 / 拼接）立刻返回 false —— 调用方据此把整个
//   "悬空事件"检查关掉。漏收一个 emit 会把"确实有人发"的事件误报成悬空，
//   而误报比漏报更糟（作者会为消红去改本来正确的规则）。
bool scanEmitLiterals(const std::string& src, std::set<std::string>& out) {
    const std::string key = "emitEvent";
    std::size_t pos = 0;
    while ((pos = src.find(key, pos)) != std::string::npos) {
        pos += key.size();
        std::size_t p = pos;
        while (p < src.size() && (src[p] == ' ' || src[p] == '\t')) ++p;
        if (p >= src.size() || src[p] != '(') continue;   // 不是调用（注释 / 别的标识符）
        ++p;
        while (p < src.size() && (src[p] == ' ' || src[p] == '\t' || src[p] == '\n' ||
                                  src[p] == '\r')) {
            ++p;
        }
        if (p >= src.size()) return false;
        if (src[p] != '"') return false;   // 动态参数 → 收集不全
        ++p;
        std::string name;
        while (p < src.size() && src[p] != '"') name.push_back(src[p++]);
        if (p >= src.size()) return false;   // 没闭合引号：源码可疑，闭嘴
        if (!name.empty()) out.insert(name);
        pos = p;
    }
    return true;
}

} // namespace

// 重建名字表（实体名 / 事件收发两端）。`validateLinks` 与 `validateLinksOf`
// **共用这一份** —— 两份跨实体名字解析必然漂移，而漂移的症状是"Inspector
// 说断了、清单面板说没断"这种最难查的错。
void InteractionRuntime::buildLinkTables() {
    m_links = LinkTables{};
    if (!m_scene) return;
    ecs::World& w = m_scene->world();

    // ---- 实体名 ----
    w.each<ecs::NameComponent>([&](ecs::Entity e, ecs::NameComponent& n) {
        if (!n.name.empty()) m_links.entityNames.insert(n.name);
        (void)e;
    });

    std::vector<ecs::Entity> order;
    w.each<ecs::InteractableComponent>(
        [&](ecs::Entity e, ecs::InteractableComponent&) { order.push_back(e); });
    std::sort(order.begin(), order.end(),
              [](ecs::Entity a, ecs::Entity b) { return a.id < b.id; });

    const auto nameOf = [&w](ecs::Entity e) {
        const std::string* n = w.name(e);
        return n ? *n : std::string();
    };

    // ---- 事件收发两端 ----
    //
    // ⚠ `anyEmitter`（有**发射端**）才是"悬空判断可信"的前提，**不是**
    //   "场景里提到过事件"。只有监听端、一个 emit 都没有的场景里，"没被 emit"
    //   可能是作者还没连，也可能是脚本发的 —— 拿它当证据会把正在配的关卡
    //   报成一片红。
    bool anyEmitter = false;
    for (ecs::Entity e : order) {
        const ecs::InteractableComponent* c = comp(e);
        if (!c) continue;
        const std::string self = nameOf(e);
        for (const interaction::Rule& r : c->rules) {
            if (r.on == interaction::EventKind::Event && !r.eventName.empty()) {
                m_links.listeners.emplace_back(r.eventName, self);
            }
            for (const interaction::Action& a : r.actions) {
                if (a.kind != interaction::ActionKind::Emit || a.name.empty()) continue;
                anyEmitter = true;
                m_links.emittedEvents.insert(a.name);
                m_links.emitters.emplace_back(a.name, self);
            }
        }
    }

    // 脚本里的 `emitEvent("...")`：规则动作之外唯一的 emit 来源。
    // ⚠ 一旦某个脚本用了**动态**参数，`emittedEvents` 就不完整 →
    //   `eventBusKnown = false` → 悬空事件检查整体关闭。
    bool literalOnly = true;
    if (m_scripts) {
        vks::ScriptEngine& eng = m_scripts->engine();
        for (ecs::Entity e : order) {
            const ecs::ScriptComponent* sc = w.get<ecs::ScriptComponent>(e);
            if (!sc || sc->path.empty()) continue;
            vks::ScriptAsset* asset = eng.get(sc->path);
            vks::ScriptProgram* prog = asset ? asset->program() : nullptr;
            // ⚠ 脚本没编译成功 → 源码不可靠，但**不**关掉整个检查：
            //   编译失败本身已经有一条更直接的报错（`GAME-SCRIPT not runnable`），
            //   在这里再关一次只会让"修好脚本之后断链才浮出来"，反而更难查。
            //   源码仍然可读（`source()`），按字面量扫即可。
            if (!prog) continue;
            const std::size_t before = m_links.emittedEvents.size();
            if (!scanEmitLiterals(prog->source(), m_links.emittedEvents)) {
                literalOnly = false;
            }
            // 脚本里的 emit 同样算"有发射端"（与规则动作的 emit 同一口径）。
            if (m_links.emittedEvents.size() != before) anyEmitter = true;
            (void)e;
        }
    }
    // ⚠ `anyEmitter` 假 = 场景里一个 emit 来源都没有 → "没被 emit"不构成证据
    //   （作者可能还没连事件）→ 悬空检查整体闭嘴。
    m_links.eventBusKnown = anyEmitter && literalOnly;
    m_linksBuilt = true;
}

// 查**一个**交互体的断链。名字表必须已经建好（`buildLinkTables`）。
std::vector<interaction::LinkIssue> InteractionRuntime::validateLinksOf(ecs::Entity e) {
    std::vector<interaction::LinkIssue> out;
    if (!m_scene || !m_linksBuilt) return out;
    const ecs::InteractableComponent* c = comp(e);
    if (!c) return out;
    ecs::World& w = m_scene->world();

    interaction::LinkContext ctx;
    ctx.emittedEvents = m_links.emittedEvents;
    ctx.eventBusKnown = m_links.eventBusKnown;
    ctx.entityExists = [this](const std::string& n) {
        return m_links.entityNames.count(n) > 0;
    };
    // ⚠ `target` 空 = 交互体自己 → 按**当前这个实体**查脚本，不是按名字。
    //   所以闭包捕获 `e`，不能去名字表里再找一遍（同名实体有多个时会更糟）。
    ctx.hookOnEntity = [this, &w, e](const std::string& target, const std::string& hook,
                                     bool* known) {
        ecs::Entity t = e;
        if (!target.empty()) {
            t = ecs::Entity{};
            w.each<ecs::NameComponent>([&](ecs::Entity x, ecs::NameComponent& n) {
                if (!t.valid() && n.name == target) t = x;
            });
            if (!t.valid()) {
                // 目标不存在由 `entityExists` 报（`missing-target`），这里闭嘴。
                *known = false;
                return false;
            }
        }
        const ecs::ScriptComponent* sc = w.get<ecs::ScriptComponent>(t);
        if (!sc || sc->path.empty()) {
            // 实体**没有脚本** → 钩子确定不存在（不是"查不了"）。
            *known = true;
            return false;
        }
        if (!m_scripts) {
            *known = false;   // 没有脚本运行时：查不了
            return false;
        }
        vks::ScriptAsset* asset = m_scripts->engine().get(sc->path);
        vks::ScriptProgram* prog = asset ? asset->program() : nullptr;
        if (!prog || !prog->valid()) {
            // ⚠ 脚本**没编译成功** → 钩子表不权威，**不报**。
            //   把"脚本没编译好"报成"钩子不存在"会逼作者去改本来正确的规则。
            *known = false;
            return false;
        }
        *known = true;
        return prog->hasCallHook(hook);
    };
    return interaction::validateLinks(c->rules, ctx);
}

int InteractionRuntime::validateLinks() {
    if (!m_scene) return 0;
    buildLinkTables();

    std::vector<ecs::Entity> order;
    m_scene->world().each<ecs::InteractableComponent>(
        [&](ecs::Entity e, ecs::InteractableComponent&) { order.push_back(e); });
    std::sort(order.begin(), order.end(),
              [](ecs::Entity a, ecs::Entity b) { return a.id < b.id; });

    int issues = 0;
    for (ecs::Entity e : order) {
        for (const interaction::LinkIssue& is : validateLinksOf(e)) {
            ++issues;
            ++m_stats.winLinkIssues;
            char key[192];
            std::snprintf(key, sizeof(key), "linkissue-%u-%d-%s-%s",
                          static_cast<unsigned>(e.id), is.rule,
                          interaction::linkIssueCodeName(is.code), is.detail.c_str());
            warnOnce(key, "%sLINK-ISSUE entity=%u rule=%d code=%s detail=%s", kLogPrefix,
                     static_cast<unsigned>(e.id), is.rule,
                     interaction::linkIssueCodeName(is.code), is.detail.c_str());
        }
    }
    if (issues > 0) {
        VK_LOG_INFO("%sLINK-ISSUES units=%d issues=%d", kLogPrefix,
                    static_cast<int>(order.size()), issues);
    }
    return issues;
}

// ---------------------------------------------------------------- 事件与规则

void InteractionRuntime::fire(ecs::Entity self, ecs::InteractableComponent& c,
                              interaction::EventKind kind, const std::string& eventName,
                              ecs::Entity actor) {
    interaction::ConditionContext ctx;
    ctx.state = c.state;
    if (m_flagGet) {
        ctx.flag = [this](const std::string& k) { return m_flagGet(k); };
    }
    if (m_gameplay && m_gameplay->scene()) {
        ctx.attr = [this, actor](const std::string& k, double* out) {
            const ecs::GameplayComponent* gc =
                m_gameplay->scene()->world().get<ecs::GameplayComponent>(actor);
            if (!gc) return false;
            for (const gameplay::AttrState& a : gc->attributes) {
                if (a.name != k) continue;
                // 值走 `GameplayRuntime::attr`（含状态加成），存在性看组件 ——
                // 只读 `base` 的症状是"挂了加攻状态，交互条件却按基础值判"。
                *out = static_cast<double>(m_gameplay->attr(actor, k, a.base));
                return true;
            }
            return false;
        };
    }

    const int idx = interaction::matchRule(c.rules, kind, eventName, c.state, ctx);
    if (idx < 0) {
        ++m_stats.noRule;
        ++m_stats.winNoRule;
        // ⚠ 没有规则命中必须**说出来**（头文件第 3 条）。同一条只打一次。
        char key[128];
        std::snprintf(key, sizeof(key), "norule-%u-%s-%s-%s",
                      static_cast<unsigned>(self.id),
                      interaction::eventKindName(kind), eventName.c_str(), c.state.c_str());
        warnOnce(key, "%sNORULE entity=%u on=%s state=%s", kLogPrefix,
                 static_cast<unsigned>(self.id), interaction::eventKindName(kind),
                 c.state.c_str());
        return;
    }
    applyRule(self, c, c.rules[static_cast<std::size_t>(idx)], actor);
}

void InteractionRuntime::applyRule(ecs::Entity self, ecs::InteractableComponent& c,
                                   const interaction::Rule& r, ecs::Entity actor) {
    (void)actor;
    ++c.triggers;
    ++m_stats.fired;
    ++m_stats.winFired;

    if (!r.to.empty() && r.to != c.state) {
        c.state = r.to;
        c.stateTime = 0.0f;
    }
    if (c.cooldown > 0.0f) c.cooldownLeft = c.cooldown;

    ecs::World& w = m_scene->world();
    ecs::TransformComponent* tc = w.get<ecs::TransformComponent>(self);

    for (const interaction::Action& a : r.actions) {
        switch (a.kind) {
            case interaction::ActionKind::Tween: {
                if (!tc) {
                    warnOnce("tween-notransform", "%sTWEEN-NOTRANSFORM entity=%u channel=%s",
                             kLogPrefix, static_cast<unsigned>(self.id),
                             interaction::tweenChannelName(a.channel));
                    break;
                }
                // ⚠ 规则动作同样要顶掉同通道的旧补间（**包括脚本发起的**）——
                //   否则"脚本 tween 开门、规则 tween 关门"会同时写一个通道。
                cancelTweensOn(self, a.channel);
                interaction::TweenRuntime t;
                interaction::tweenBegin(t, a.channel, readLocal(*tc, a.channel), a.to,
                                        a.seconds, a.ease);
                if (t.active) {
                    c.tweens.push_back(t);
                } else {
                    // 零时长 = 立刻到位（头文件第 4 条的落点）。
                    writeLocal(*tc, a.channel, a.to);
                    // ⚠ 缩放通道不同步：碰撞形状的尺寸是建世界时烘进去的。
                    if (a.channel != interaction::TweenChannel::Scale && m_bodySync) {
                        m_bodySync(self);
                    }
                }
                break;
            }
            case interaction::ActionKind::SetFlag: {
                if (!m_flagSet) {
                    warnOnce("flag-nosink", "%sFLAG-NOSINK entity=%u key=%s", kLogPrefix,
                             static_cast<unsigned>(self.id), a.key.c_str());
                    break;
                }
                if (!m_flagSet(a.key, a.value)) {
                    warnOnce("flag-fail-" + a.key, "%sFLAG-FAIL entity=%u key=%s",
                             kLogPrefix, static_cast<unsigned>(self.id), a.key.c_str());
                }
                break;
            }
            case interaction::ActionKind::Emit: {
                // ⚠ 派发过程中产生的事件进 `m_next`，**下一帧**才派发
                //   （头文件第 2 条）—— 同步递归会互相触发成死循环。
                if (m_next.size() < 64) m_next.push_back(a.name);
                break;
            }
            case interaction::ActionKind::Call: {
                if (!m_scripts) {
                    warnOnce("call-noscript", "%sCALL-NOSCRIPT entity=%u hook=%s",
                             kLogPrefix, static_cast<unsigned>(self.id), a.name.c_str());
                    break;
                }
                ecs::Entity target = self;
                if (!a.target.empty()) {
                    target = ecs::Entity{};
                    w.each<ecs::NameComponent>([&](ecs::Entity e, ecs::NameComponent& n) {
                        if (!target.valid() && n.name == a.target) target = e;
                    });
                    if (!target.valid()) {
                        warnOnce("call-notarget-" + a.target,
                                 "%sCALL-NOTARGET entity=%u target=%s", kLogPrefix,
                                 static_cast<unsigned>(self.id), a.target.c_str());
                        break;
                    }
                }
                if (!m_scripts->callNamed(*m_scene, target, a.name, m_dt, m_frame)) {
                    warnOnce("call-fail-" + a.name, "%sCALL-FAIL entity=%u hook=%s",
                             kLogPrefix, static_cast<unsigned>(target.id), a.name.c_str());
                }
                break;
            }
        }
    }

    // 逃生舱：调交互体自己脚本的具名钩子。
    if (!r.callHook.empty()) {
        if (!m_scripts) {
            warnOnce("hook-noscript", "%sHOOK-NOSCRIPT entity=%u hook=%s", kLogPrefix,
                     static_cast<unsigned>(self.id), r.callHook.c_str());
        } else if (!m_scripts->callNamed(*m_scene, self, r.callHook, m_dt, m_frame)) {
            warnOnce("hook-fail-" + r.callHook, "%sHOOK-FAIL entity=%u hook=%s",
                     kLogPrefix, static_cast<unsigned>(self.id), r.callHook.c_str());
        }
    }
}

void InteractionRuntime::dispatchEvents(const std::vector<ecs::Entity>& order) {
    if (m_pending.empty()) return;
    // ⚠ 先整体搬走再派发：派发过程中新产生的事件进 `m_next`（下一帧）。
    std::vector<std::string> batch;
    batch.swap(m_pending);
    m_stats.events += static_cast<int>(batch.size());
    m_stats.winEvents += batch.size();

    for (const std::string& name : batch) {
        for (ecs::Entity e : order) {
            ecs::InteractableComponent* c = comp(e);
            if (!c || !c->volume.enabled) continue;
            // 只看"有 Event 规则"的交互体，避免对全场景做无谓的 matchRule。
            bool has = false;
            for (const interaction::Rule& r : c->rules) {
                if (r.on == interaction::EventKind::Event && r.eventName == name) {
                    has = true;
                    break;
                }
            }
            if (!has) continue;
            fire(e, *c, interaction::EventKind::Event, name, ecs::Entity{});
        }
    }
}

// ---------------------------------------------------------------- tick

void InteractionRuntime::tick(float dt) {
    if (!m_scene) return;
    // ---- ⓪ 加载期规则校验（`reset()` 之后只跑一次）----
    // 放在 `dt <= 0` 的早退**之前**：暂停 / 顿帧时也要把死规则报出来。
    // ⚠ 断链校验与规则校验**一起跑**：两者都在加载期成立，分两处跑容易漏掉一处。
    if (!m_validated) {
        m_validated = true;
        validateScene();
        validateLinks();
    }
    if (dt <= 0.0f) return;   // 顿帧 / 暂停：什么都不该推进

    m_dt = dt;
    ++m_frame;

    // ---- 每帧值清零，**窗口累计保留**（与 `RealtimeRuntime` 同一条纪律）----
    m_stats.units = 0;
    m_stats.actors = 0;
    m_stats.overlaps = 0;
    m_stats.enters = 0;
    m_stats.exits = 0;
    m_stats.interacts = 0;
    m_stats.fired = 0;
    m_stats.noRule = 0;
    m_stats.tweens = 0;
    m_stats.scriptTweens = 0;
    m_stats.events = 0;
    ++m_stats.winTicks;

    ecs::World& w = m_scene->world();

    // ---- ① 收齐角色（**按实体 id 排序**）----
    std::vector<Actor> actors;
    w.each<ecs::CharacterControllerComponent>(
        [&](ecs::Entity e, ecs::CharacterControllerComponent& cc) {
            if (!cc.enabled) return;
            Actor a;
            a.entity = e;
            a.id = e.id;
            // 角色原点在**脚底**，胶囊中心 = 脚 + (0,0,halfHeight+radius)
            // （与 `PlayerController::teleport` / `stepCharacter` 同一口径）。
            const glm::vec3 feet = m_scene->worldMatrix(e)[3];
            const glm::vec3 center =
                feet + glm::vec3(0.0f, 0.0f, cc.halfHeight + cc.radius);
            a.shape.a = center - glm::vec3(0.0f, 0.0f, cc.halfHeight);
            a.shape.b = center + glm::vec3(0.0f, 0.0f, cc.halfHeight);
            a.shape.radius = cc.radius;
            actors.push_back(a);
        });
    std::sort(actors.begin(), actors.end(),
              [](const Actor& a, const Actor& b) { return a.id < b.id; });
    m_stats.actors = static_cast<int>(actors.size());

    // ---- ② 收齐交互体（同样排序）----
    std::vector<ecs::Entity> order;
    w.each<ecs::InteractableComponent>(
        [&](ecs::Entity e, ecs::InteractableComponent&) { order.push_back(e); });
    std::sort(order.begin(), order.end(),
              [](ecs::Entity a, ecs::Entity b) { return a.id < b.id; });
    m_stats.units = static_cast<int>(order.size());

    const ecs::Entity player = m_player ? m_player() : ecs::Entity{};

    // ---- ③ 逐个交互体：占用差分 → 事件 ----
    std::vector<std::uint32_t> cur;
    for (ecs::Entity e : order) {
        ecs::InteractableComponent* c = comp(e);
        if (!c) continue;
        c->stateTime += dt;
        if (c->cooldownLeft > 0.0f) c->cooldownLeft = std::max(0.0f, c->cooldownLeft - dt);

        if (!c->volume.enabled) {
            // 关掉的交互体不产出任何事件，但**占用表必须清空** ——
            // 否则重新启用时会把"还在里面的人"当成一直没出去过。
            c->inside.clear();
            continue;
        }

        const interaction::VolumeWorld zone =
            interaction::volumeFromSpec(c->volume, m_scene->worldMatrix(e));

        cur.clear();
        for (const Actor& a : actors) {
            if (interaction::volumesOverlap(zone, a.shape)) cur.push_back(a.id);
        }
        // ⚠ 写回前必须规范化（头文件第 1 条）。
        interaction::normalizeIds(cur);
        const interaction::OccupancyDiff d = interaction::diffOccupancy(c->inside, cur);
        c->inside = cur;

        m_stats.overlaps += static_cast<int>(cur.size());

        for (std::uint32_t id : d.entered) {
            ++m_stats.enters;
            ++m_stats.winEnters;
            fire(e, *c, interaction::EventKind::Enter, "", w.handle(id));
        }
        for (std::uint32_t id : d.exited) {
            ++m_stats.exits;
            ++m_stats.winExits;
            fire(e, *c, interaction::EventKind::Exit, "", w.handle(id));
        }

        // ---- Interact ----
        if (c->autoTrigger) {
            // 拾取物 / 传送点：**进入**即触发（每帧都触发的话站在里面会刷屏）。
            for (std::uint32_t id : d.entered) {
                if (c->cooldownLeft > 0.0f) continue;
                ++m_stats.interacts;
                ++m_stats.winInteracts;
                fire(e, *c, interaction::EventKind::Interact, "", w.handle(id));
            }
        } else if (player.valid() && m_input && c->cooldownLeft <= 0.0f) {
            const bool inside = std::binary_search(cur.begin(), cur.end(), player.id);
            if (inside && m_input(c->inputAction)) {
                ++m_stats.interacts;
                ++m_stats.winInteracts;
                fire(e, *c, interaction::EventKind::Interact, "", player);
            }
        }

        // ---- 提示 ----
        if (!c->autoTrigger && !c->promptKey.empty() && m_prompt && player.valid()) {
            if (std::binary_search(cur.begin(), cur.end(), player.id)) {
                m_prompt(e, c->promptKey);
            }
        }
    }

    // ---- ④ 事件总线（第二遍）----
    dispatchEvents(order);
    // 本遍产生的事件留给下一帧（并入 `m_pending`）。
    if (!m_next.empty()) {
        m_pending.insert(m_pending.end(), m_next.begin(), m_next.end());
        m_next.clear();
        if (m_pending.size() > 64) m_pending.resize(64);
    }

    // ---- ⑤ 推进补间并写回局部变换 ----
    for (ecs::Entity e : order) {
        ecs::InteractableComponent* c = comp(e);
        if (!c || c->tweens.empty()) continue;
        ecs::TransformComponent* tc = w.get<ecs::TransformComponent>(e);
        std::vector<interaction::TweenRuntime> keep;
        bool moved = false;   // 这一帧有没有改过**位姿**（缩放不改形状，不同步）
        for (interaction::TweenRuntime& t : c->tweens) {
            glm::vec3 v(0.0f);
            const bool running = interaction::tweenAdvance(t, dt, &v);
            if (tc) {
                writeLocal(*tc, t.channel, v);
                if (t.channel != interaction::TweenChannel::Scale) moved = true;
            }
            if (running) {
                keep.push_back(t);
                ++m_stats.tweens;
            }
        }
        c->tweens.swap(keep);
        // ⚠ 同一帧同步刚体（P0-5）：晚一帧就是"门开了、墙还在"多留一帧，
        //   而静态体压根没人同步 —— 那一帧之后墙会永远在。
        if (moved && m_bodySync) m_bodySync(e);
    }

    // ---- ⑥ 脚本发起的补间（P1-1）----
    // 与规则动作的补间**同一段逻辑**，只是存的地方不同。⚠ 实体被销毁的补间
    //   直接丢掉（否则会一直往一个死句柄上写，而 `world().get` 返回 nullptr
    //   只会让它静默停住、永远不 active=false）。
    {
        std::vector<EntityTween> keep;
        for (EntityTween& et : m_scriptTweens) {
            if (!w.alive(et.e)) continue;
            ecs::TransformComponent* tc = w.get<ecs::TransformComponent>(et.e);
            glm::vec3 v(0.0f);
            const bool running = interaction::tweenAdvance(et.t, dt, &v);
            if (tc) {
                writeLocal(*tc, et.t.channel, v);
                if (et.t.channel != interaction::TweenChannel::Scale && m_bodySync) {
                    m_bodySync(et.e);
                }
            }
            if (running) {
                keep.push_back(et);
                ++m_stats.scriptTweens;
            }
        }
        m_scriptTweens.swap(keep);
    }
}

std::string InteractionRuntime::stateLine() const {
    char buf[360];
    std::snprintf(buf, sizeof(buf),
                  "units=%d actors=%d overlaps=%d winEnters=%llu winExits=%llu "
                  "winInteracts=%llu winFired=%llu winNoRule=%llu winEvents=%llu "
                  "winScriptTweens=%llu winRuleIssues=%llu winLinkIssues=%llu",
                  m_stats.units, m_stats.actors, m_stats.overlaps,
                  static_cast<unsigned long long>(m_stats.winEnters),
                  static_cast<unsigned long long>(m_stats.winExits),
                  static_cast<unsigned long long>(m_stats.winInteracts),
                  static_cast<unsigned long long>(m_stats.winFired),
                  static_cast<unsigned long long>(m_stats.winNoRule),
                  static_cast<unsigned long long>(m_stats.winEvents),
                  static_cast<unsigned long long>(m_stats.winScriptTweens),
                  static_cast<unsigned long long>(m_stats.winRuleIssues),
                  static_cast<unsigned long long>(m_stats.winLinkIssues));
    return buf;
}

} // namespace scene
