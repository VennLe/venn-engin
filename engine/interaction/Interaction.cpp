// ============================================================
// interaction/Interaction.cpp —— 交互的纯函数实现（P0-4）
//
// 五组自检（V 体积 / D 占用差分 / C 条件 / R 规则 / T tween）在本文件末尾：
// 纯数据 + 纯函数，不碰 ECS / 场景 / 物理 / 脚本，几毫秒跑完。
// ============================================================

#include "interaction/Interaction.h"

#include "core/Logger.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <set>
#include <string>
#include <vector>

namespace interaction {

// ---------------------------------------------------------------- 名字互转

const char* volumeShapeName(VolumeShape s) {
    return s == VolumeShape::Capsule ? "capsule" : "sphere";
}

bool parseVolumeShape(const std::string& s, VolumeShape& out) {
    if (s == "sphere" || s == "ball") { out = VolumeShape::Sphere; return true; }
    if (s == "capsule") { out = VolumeShape::Capsule; return true; }
    return false;
}

const char* condKindName(CondKind k) {
    switch (k) {
        case CondKind::Flag: return "flag";
        case CondKind::State: return "state";
        case CondKind::Attr: return "attr";
    }
    return "flag";
}

bool parseCondKind(const std::string& s, CondKind& out) {
    if (s == "flag") { out = CondKind::Flag; return true; }
    if (s == "state") { out = CondKind::State; return true; }
    if (s == "attr") { out = CondKind::Attr; return true; }
    return false;
}

const char* tweenChannelName(TweenChannel c) {
    switch (c) {
        case TweenChannel::Pos: return "pos";
        case TweenChannel::Rot: return "rot";
        case TweenChannel::Scale: return "scale";
    }
    return "rot";
}

bool parseTweenChannel(const std::string& s, TweenChannel& out) {
    if (s == "pos" || s == "position") { out = TweenChannel::Pos; return true; }
    if (s == "rot" || s == "rotation") { out = TweenChannel::Rot; return true; }
    if (s == "scale") { out = TweenChannel::Scale; return true; }
    return false;
}

const char* easeName(Ease e) {
    switch (e) {
        case Ease::Linear: return "linear";
        case Ease::InQuad: return "inQuad";
        case Ease::OutQuad: return "outQuad";
        case Ease::InOutQuad: return "inOutQuad";
        case Ease::OutCubic: return "outCubic";
        case Ease::InOutCubic: return "inOutCubic";
    }
    return "linear";
}

bool parseEase(const std::string& s, Ease& out) {
    if (s == "linear") { out = Ease::Linear; return true; }
    if (s == "inQuad") { out = Ease::InQuad; return true; }
    if (s == "outQuad") { out = Ease::OutQuad; return true; }
    if (s == "inOutQuad") { out = Ease::InOutQuad; return true; }
    if (s == "outCubic") { out = Ease::OutCubic; return true; }
    if (s == "inOutCubic") { out = Ease::InOutCubic; return true; }
    return false;
}

const char* actionKindName(ActionKind k) {
    switch (k) {
        case ActionKind::Tween: return "tween";
        case ActionKind::SetFlag: return "setFlag";
        case ActionKind::Emit: return "emit";
        case ActionKind::Call: return "call";
    }
    return "tween";
}

bool parseActionKind(const std::string& s, ActionKind& out) {
    if (s == "tween") { out = ActionKind::Tween; return true; }
    if (s == "setFlag" || s == "flag") { out = ActionKind::SetFlag; return true; }
    if (s == "emit" || s == "event") { out = ActionKind::Emit; return true; }
    if (s == "call" || s == "hook") { out = ActionKind::Call; return true; }
    return false;
}

const char* eventKindName(EventKind k) {
    switch (k) {
        case EventKind::Enter: return "enter";
        case EventKind::Exit: return "exit";
        case EventKind::Interact: return "interact";
        case EventKind::Event: return "event";
    }
    return "interact";
}

bool parseEventKind(const std::string& s, EventKind& out) {
    if (s == "enter") { out = EventKind::Enter; return true; }
    if (s == "exit") { out = EventKind::Exit; return true; }
    if (s == "interact") { out = EventKind::Interact; return true; }
    if (s == "event") { out = EventKind::Event; return true; }
    return false;
}

// ---------------------------------------------------------------- 体积

VolumeWorld volumeFromSpec(const VolumeSpec& spec, const glm::mat4& ownerWorld) {
    // ⚠ 刻意**转成 `HitSpec` 再调 `hitShapeFromSpec`**，而不是在这里重写
    //   一遍"取第 2 列当 Z 轴 / 取 XY 两列长度平均当径向缩放"。两份几何
    //   换算必然漂移，而漂移的症状是"交互区比判定框大一圈"这种只能靠
    //   肉眼量出来的错。
    gameplay::HitSpec h;
    h.shape = spec.shape == VolumeShape::Capsule ? gameplay::HitShape::Capsule
                                                 : gameplay::HitShape::Sphere;
    h.radius = spec.radius;
    h.halfHeight = spec.halfHeight;
    h.offset = spec.offset;
    return gameplay::hitShapeFromSpec(h, ownerWorld);
}

bool volumesOverlap(const VolumeWorld& a, const VolumeWorld& b) {
    return gameplay::hitShapesOverlap(a, b);
}

// ---------------------------------------------------------------- 占用差分

void normalizeIds(std::vector<std::uint32_t>& ids) {
    std::sort(ids.begin(), ids.end());
    ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
}

OccupancyDiff diffOccupancy(const std::vector<std::uint32_t>& prev,
                            const std::vector<std::uint32_t>& cur) {
    OccupancyDiff d;
    // ⚠ 两边都**假定已规范化**（升序 + 去重）。没规范化就进来的话，
    //   "同一帧里两个 actor 在里面"会被算成一进一出 —— 症状是门反复开关。
    //   桥层每帧写回前必须先 `normalizeIds`。
    std::size_t i = 0, j = 0;
    while (i < prev.size() && j < cur.size()) {
        if (prev[i] == cur[j]) { ++i; ++j; continue; }
        if (prev[i] < cur[j]) { d.exited.push_back(prev[i]); ++i; continue; }
        d.entered.push_back(cur[j]);
        ++j;
    }
    while (i < prev.size()) { d.exited.push_back(prev[i]); ++i; }
    while (j < cur.size()) { d.entered.push_back(cur[j]); ++j; }
    return d;
}

// ---------------------------------------------------------------- 条件

namespace {

bool compareOp(const std::string& op, double lhs, double rhs) {
    if (op.empty() || op == ">=") return lhs >= rhs;
    if (op == "<=") return lhs <= rhs;
    if (op == ">") return lhs > rhs;
    if (op == "<") return lhs < rhs;
    if (op == "==") return std::fabs(lhs - rhs) < 1.0e-6;
    if (op == "!=") return std::fabs(lhs - rhs) >= 1.0e-6;
    // ⚠ 未知比较符 = **不成立**（不是"当成 >= 放行"）。放行的症状是
    //   "条件写错了门却开了"，而作者只会去查旗标。
    return false;
}

} // namespace

bool evalCondition(const Condition& c, const ConditionContext& ctx) {
    switch (c.kind) {
        case CondKind::Flag: {
            // ⚠ 回调为空 = 恒 false（见头文件第 2 条）。
            if (!ctx.flag) return false;
            return compareOp(c.op, ctx.flag(c.key), c.value);
        }
        case CondKind::State: {
            // 状态比较是**字符串**比较：`op` 只能是 `==` / `!=`（空按 `==`）。
            const bool eq = ctx.state == c.key;
            if (c.op == "!=") return !eq;
            return eq;
        }
        case CondKind::Attr: {
            if (!ctx.attr) return false;
            double v = 0.0;
            if (!ctx.attr(c.key, &v)) return false;   // 没有这个属性 = 不成立
            return compareOp(c.op, v, c.value);
        }
    }
    return false;
}

bool evalConditions(const std::vector<Condition>& cs, const ConditionContext& ctx) {
    for (const Condition& c : cs) {
        if (!evalCondition(c, ctx)) return false;
    }
    return true;   // 空列表 = 无条件成立
}

// ---------------------------------------------------------------- 规则

int matchRule(const std::vector<Rule>& rules, EventKind on, const std::string& eventName,
              const std::string& state, const ConditionContext& ctx) {
    for (std::size_t i = 0; i < rules.size(); ++i) {
        const Rule& r = rules[i];
        if (r.on != on) continue;
        if (on == EventKind::Event && r.eventName != eventName) continue;
        // `from` 空 = 任意状态都算；非空必须**逐字相等**（不做大小写折叠 ——
        // 状态名拼错就该不命中，而不是碰巧命中另一个）。
        if (!r.from.empty() && r.from != state) continue;
        if (!evalConditions(r.conditions, ctx)) continue;
        // ⚠ 第一条命中即返回（声明顺序 = 优先级）。多条同时命中时"取哪条"
        //   必须是确定的，否则同一场景两次跑出不同结果。
        return static_cast<int>(i);
    }
    return -1;
}

// ---------------------------------------------------------------- 状态机校验（P1-1）

const char* ruleIssueCodeName(RuleIssueCode c) {
    switch (c) {
        case RuleIssueCode::DeadFrom: return "dead-from";
        case RuleIssueCode::EmptyEventName: return "empty-event-name";
        case RuleIssueCode::EmptyActionName: return "empty-action-name";
        case RuleIssueCode::UnknownCondOp: return "unknown-cond-op";
        case RuleIssueCode::Shadowed: return "shadowed";
        case RuleIssueCode::NoEffect: return "no-effect";
    }
    return "unknown";
}

namespace {

bool knownOp(CondKind kind, const std::string& op) {
    // ⚠ 状态条件只认 `==` / `!=`：`evalCondition` 对其它符是**静默按 `==` 处理**
    //   的（不是恒 false），所以这里必须单独挑出来报。
    if (kind == CondKind::State) return op.empty() || op == "==" || op == "!=";
    return op.empty() || op == ">=" || op == "<=" || op == ">" || op == "<" ||
           op == "==" || op == "!=";
}

bool sameTrigger(const Rule& a, const Rule& b) {
    if (a.on != b.on) return false;
    if (a.on == EventKind::Event && a.eventName != b.eventName) return false;
    return a.from == b.from;
}

bool sameConditions(const std::vector<Condition>& a, const std::vector<Condition>& b) {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (a[i].kind != b[i].kind || a[i].key != b[i].key || a[i].op != b[i].op ||
            a[i].value != b[i].value) {
            return false;
        }
    }
    return true;
}

} // namespace

std::vector<RuleIssue> validateRules(const std::vector<Rule>& rules,
                                     const std::string& initialState) {
    std::vector<RuleIssue> out;
    const auto add = [&out](RuleIssueCode code, int rule, std::string detail) {
        RuleIssue is;
        is.code = code;
        is.rule = rule;
        is.detail = std::move(detail);
        out.push_back(std::move(is));
    };

    // 可达状态 = 初始状态 ∪ 所有规则的 `to`（**一层**，见头文件注释）。
    std::set<std::string> reachable;
    if (!initialState.empty()) reachable.insert(initialState);
    for (const Rule& r : rules) {
        if (!r.to.empty()) reachable.insert(r.to);
    }

    for (std::size_t i = 0; i < rules.size(); ++i) {
        const Rule& r = rules[i];
        const int idx = static_cast<int>(i);

        if (r.on == EventKind::Event && r.eventName.empty()) {
            add(RuleIssueCode::EmptyEventName, idx, "on=event");
        }
        if (!r.from.empty() && reachable.count(r.from) == 0) {
            add(RuleIssueCode::DeadFrom, idx, "from=" + r.from);
        }
        if (r.to.empty() && r.actions.empty() && r.callHook.empty()) {
            add(RuleIssueCode::NoEffect, idx, "no-to-no-action-no-hook");
        }
        for (const Action& a : r.actions) {
            if ((a.kind == ActionKind::Emit || a.kind == ActionKind::Call) && a.name.empty()) {
                add(RuleIssueCode::EmptyActionName, idx,
                    std::string("kind=") + actionKindName(a.kind));
            }
        }
        for (const Condition& c : r.conditions) {
            if (!knownOp(c.kind, c.op)) {
                add(RuleIssueCode::UnknownCondOp, idx,
                    std::string("kind=") + condKindName(c.kind) + ",op=" + c.op);
            }
        }
        // 遮蔽：与前面某条**同触发 + 同条件** → 声明顺序取第一条，后面这条永不命中。
        for (std::size_t j = 0; j < i; ++j) {
            if (sameTrigger(rules[j], r) &&
                sameConditions(rules[j].conditions, r.conditions)) {
                add(RuleIssueCode::Shadowed, idx, "by=" + std::to_string(static_cast<int>(j)));
                break;
            }
        }
    }
    return out;
}

// ---------------------------------------------------------------- 断链检测（P1-2）

const char* linkIssueCodeName(LinkIssueCode c) {
    switch (c) {
        case LinkIssueCode::MissingTarget: return "missing-target";
        case LinkIssueCode::MissingHook: return "missing-hook";
        case LinkIssueCode::MissingSelfHook: return "missing-self-hook";
        case LinkIssueCode::OrphanEvent: return "orphan-event";
    }
    return "unknown";
}

std::vector<LinkIssue> validateLinks(const std::vector<Rule>& rules,
                                     const LinkContext& ctx) {
    std::vector<LinkIssue> out;
    const auto add = [&out](LinkIssueCode code, int rule, std::string detail) {
        LinkIssue is;
        is.code = code;
        is.rule = rule;
        is.detail = std::move(detail);
        out.push_back(std::move(is));
    };

    for (std::size_t i = 0; i < rules.size(); ++i) {
        const Rule& r = rules[i];
        const int idx = static_cast<int>(i);

        // ---- 事件名悬空：`on event <name>` 但全场景没人 emit ----
        // ⚠ 前提是 `eventBusKnown`（场景里确实有事件在收发）。一个 emit 都
        //   没配的场景报这个只是噪音 —— 作者还没开始连事件，不是配错了。
        if (r.on == EventKind::Event && !r.eventName.empty() && ctx.eventBusKnown &&
            ctx.emittedEvents.count(r.eventName) == 0) {
            add(LinkIssueCode::OrphanEvent, idx, "event=" + r.eventName);
        }

        // ---- 逃生舱：自己脚本里的 `on call <callHook>` ----
        if (!r.callHook.empty() && ctx.hookOnEntity) {
            bool known = false;
            const bool has = ctx.hookOnEntity(std::string(), r.callHook, &known);
            // ⚠ `known == false` = 脚本没编译 / 没加载 → **不报**。
            //   把"脚本没编译好"报成"钩子不存在"会逼作者去改本来正确的规则。
            if (known && !has) {
                add(LinkIssueCode::MissingSelfHook, idx, "hook=" + r.callHook);
            }
        }

        for (const Action& a : r.actions) {
            if (a.kind != ActionKind::Call) continue;
            // 空名字由 `validateRules` 报（`empty-action-name`），这里不重复。
            if (a.name.empty()) continue;

            // 目标实体：空 = 交互体自己（桥层按 self 解析，不查名字）。
            const std::string& target = a.target;
            if (!target.empty() && ctx.entityExists && !ctx.entityExists(target)) {
                add(LinkIssueCode::MissingTarget, idx,
                    "target=" + target + ",hook=" + a.name);
                // ⚠ 目标都不存在，钩子自然也查不了 —— 不再报第二条，
                //   免得同一处配错刷两行红。
                continue;
            }
            if (ctx.hookOnEntity) {
                bool known = false;
                const bool has = ctx.hookOnEntity(target, a.name, &known);
                if (known && !has) {
                    add(LinkIssueCode::MissingHook, idx,
                        "target=" + (target.empty() ? std::string("self") : target) +
                            ",hook=" + a.name);
                }
            }
        }
    }
    return out;
}

// ---------------------------------------------------------------- tween

float easeValue(Ease e, float t) {
    if (!(t > 0.0f)) return 0.0f;   // 含 NaN
    if (t > 1.0f) t = 1.0f;
    switch (e) {
        case Ease::Linear: return t;
        case Ease::InQuad: return t * t;
        case Ease::OutQuad: return t * (2.0f - t);
        case Ease::InOutQuad:
            return t < 0.5f ? 2.0f * t * t : 1.0f - 2.0f * (1.0f - t) * (1.0f - t);
        case Ease::OutCubic: {
            const float u = 1.0f - t;
            return 1.0f - u * u * u;
        }
        case Ease::InOutCubic: {
            if (t < 0.5f) return 4.0f * t * t * t;
            const float u = -2.0f * t + 2.0f;
            return 1.0f - (u * u * u) * 0.5f;
        }
    }
    return t;
}

void tweenBegin(TweenRuntime& t, TweenChannel ch, const glm::vec3& from,
                const glm::vec3& to, float seconds, Ease ease) {
    t.channel = ch;
    t.from = from;
    t.to = to;
    t.seconds = seconds;
    t.elapsed = 0.0f;
    t.ease = ease;
    // ⚠ `seconds <= 0` = **立刻到位**，不是"永远不动"（头文件第 4 条）。
    t.active = seconds > 0.0f;
}

bool tweenAdvance(TweenRuntime& t, float dt, glm::vec3* out) {
    if (!t.active) {
        if (out) *out = t.to;
        return false;
    }
    if (dt > 0.0f) t.elapsed += dt;
    if (t.elapsed >= t.seconds) {
        t.elapsed = t.seconds;
        t.active = false;
        if (out) *out = t.to;
        return false;
    }
    const float k = easeValue(t.ease, t.elapsed / t.seconds);
    if (out) *out = t.from + (t.to - t.from) * k;
    return true;
}

float tweenProgress(const TweenRuntime& t) {
    if (!t.active) return 1.0f;
    if (!(t.seconds > 0.0f)) return 1.0f;
    const float p = t.elapsed / t.seconds;
    return p < 0.0f ? 0.0f : (p > 1.0f ? 1.0f : p);
}

// ================================================================ 自检

namespace {

int g_iPass = 0;
int g_iFail = 0;

void iCheck(bool ok, const char* name, const std::string& detail = {}) {
    if (ok) ++g_iPass;
    else ++g_iFail;
    // ⚠ detail 里**不能有空格**（全仓自检的硬约定：验收脚本用 `(\S*)` 解析）。
    VK_LOG_INFO("INTERACT-TEST %s actual=%d expected=1 tol=0 detail=%s result=%s", name,
                ok ? 1 : 0, detail.c_str(), ok ? "PASS" : "FAIL");
}

std::string f2(float v) {
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%.4f", static_cast<double>(v));
    return buf;
}

VolumeSpec capsuleSpec(float radius, float halfHeight) {
    VolumeSpec s;
    s.shape = VolumeShape::Capsule;
    s.radius = radius;
    s.halfHeight = halfHeight;
    return s;
}

VolumeSpec sphereSpec(float radius) {
    VolumeSpec s;
    s.shape = VolumeShape::Sphere;
    s.radius = radius;
    s.halfHeight = 0.0f;
    return s;
}

glm::mat4 translate(glm::vec3 p) {
    glm::mat4 m(1.0f);
    m[3][0] = p.x;
    m[3][1] = p.y;
    m[3][2] = p.z;
    return m;
}

} // namespace

int runInteractionSelfTest(int* passOut) {
    g_iPass = 0;
    g_iFail = 0;

    // ---------------- V 体积几何 ----------------
    {
        // V1 球形交互区：中心点落在半径内 / 外。
        const VolumeWorld zone = volumeFromSpec(sphereSpec(1.5f), translate({0, 0, 0}));
        const VolumeWorld near1 = volumeFromSpec(sphereSpec(0.35f), translate({1.2f, 0, 0}));
        const VolumeWorld far1 = volumeFromSpec(sphereSpec(0.35f), translate({3.0f, 0, 0}));
        iCheck(volumesOverlap(zone, near1), "V1a.sphere-inside");
        iCheck(!volumesOverlap(zone, far1), "V1b.sphere-outside");
    }
    {
        // V2 竖直胶囊：正上方（沿 Z）算重叠，水平远处不算。
        const VolumeWorld zone = volumeFromSpec(capsuleSpec(1.0f, 2.0f), translate({0, 0, 0}));
        const VolumeWorld above = volumeFromSpec(sphereSpec(0.3f), translate({0, 0, 2.5f}));
        const VolumeWorld side = volumeFromSpec(sphereSpec(0.3f), translate({3.0f, 0, 0}));
        iCheck(volumesOverlap(zone, above), "V2a.capsule-above");
        iCheck(!volumesOverlap(zone, side), "V2b.capsule-side");
    }
    {
        // V3 **offset 过完整世界矩阵**：实体平移后交互区跟着走。
        //    漏乘平移的症状是"把门挪了位置，交互区还在原地"。
        VolumeSpec s = sphereSpec(1.0f);
        s.offset = glm::vec3(0.0f, 0.0f, 1.0f);
        const VolumeWorld w = volumeFromSpec(s, translate({10.0f, 0.0f, 0.0f}));
        iCheck(std::fabs(w.a.x - 10.0f) < 1e-4f && std::fabs(w.a.z - 1.0f) < 1e-4f,
               "V3.offset-follows-entity", "x=" + f2(w.a.x) + ",z=" + f2(w.a.z));
    }
    {
        // V4 世界缩放放大交互区（作者把物体拉大一倍，交互区跟着大）。
        glm::mat4 m(1.0f);
        m[0][0] = 2.0f;
        m[1][1] = 2.0f;
        m[2][2] = 2.0f;
        const VolumeWorld w = volumeFromSpec(sphereSpec(1.0f), m);
        iCheck(std::fabs(w.radius - 2.0f) < 1e-4f, "V4.world-scale", "r=" + f2(w.radius));
    }
    {
        // V5 零半径是"一个点"，不是"永不命中"；NaN 形状**永不重叠**。
        const VolumeWorld zone = volumeFromSpec(sphereSpec(1.0f), translate({0, 0, 0}));
        VolumeWorld point;
        point.a = point.b = glm::vec3(0.5f, 0.0f, 0.0f);
        point.radius = 0.0f;
        VolumeWorld nanShape;
        nanShape.a = nanShape.b = glm::vec3(std::nanf(""), 0.0f, 0.0f);
        nanShape.radius = 1.0f;
        iCheck(volumesOverlap(zone, point), "V5a.zero-radius-is-a-point");
        iCheck(!volumesOverlap(zone, nanShape), "V5b.nan-never-overlaps");
    }
    {
        // V6 禁用体积不参与（由桥层判断，这里锁住"规格字段存在"）。
        VolumeSpec s = sphereSpec(1.0f);
        s.enabled = false;
        iCheck(!s.enabled, "V6.spec-has-enabled");
    }

    // ---------------- D 占用差分 ----------------
    {
        std::vector<std::uint32_t> prev{1, 2, 3};
        std::vector<std::uint32_t> cur{2, 3, 4};
        const OccupancyDiff d = diffOccupancy(prev, cur);
        iCheck(d.entered.size() == 1 && d.entered[0] == 4, "D1.entered",
               "n=" + std::to_string(d.entered.size()));
        iCheck(d.exited.size() == 1 && d.exited[0] == 1, "D2.exited",
               "n=" + std::to_string(d.exited.size()));
    }
    {
        // D3 顺序变了但集合相同 → **零事件**。这是"站在门里门反复开关"
        //    那条坑的直接判据。
        std::vector<std::uint32_t> prev{3, 1, 2};
        std::vector<std::uint32_t> cur{1, 2, 3};
        normalizeIds(prev);
        normalizeIds(cur);
        const OccupancyDiff d = diffOccupancy(prev, cur);
        iCheck(d.entered.empty() && d.exited.empty(), "D3.reorder-is-not-an-event");
    }
    {
        // D4 重复 id 规范化后只算一次。
        std::vector<std::uint32_t> ids{5, 5, 2, 2, 5};
        normalizeIds(ids);
        iCheck(ids.size() == 2 && ids[0] == 2 && ids[1] == 5, "D4.normalize-dedup",
               "n=" + std::to_string(ids.size()));
    }
    {
        // D5 空 → 有 / 有 → 空。
        const OccupancyDiff a = diffOccupancy({}, {7});
        const OccupancyDiff b = diffOccupancy({7}, {});
        iCheck(a.entered.size() == 1 && a.exited.empty(), "D5a.first-enter");
        iCheck(b.exited.size() == 1 && b.entered.empty(), "D5b.last-exit");
    }

    // ---------------- C 条件 ----------------
    {
        ConditionContext ctx;
        ctx.flag = [](const std::string& k) { return k == "has_key" ? 1.0 : 0.0; };
        ctx.state = "closed";
        Condition c;
        c.kind = CondKind::Flag;
        c.key = "has_key";
        c.op = ">=";
        c.value = 1.0;
        iCheck(evalCondition(c, ctx), "C1a.flag-true");
        c.key = "other";
        iCheck(!evalCondition(c, ctx), "C1b.flag-false");
    }
    {
        // C2 未知比较符 = **不成立**（放行的话"条件写错门却开了"）。
        ConditionContext ctx;
        ctx.flag = [](const std::string&) { return 5.0; };
        Condition c;
        c.kind = CondKind::Flag;
        c.key = "x";
        c.op = "=>";
        c.value = 1.0;
        iCheck(!evalCondition(c, ctx), "C2.unknown-op-is-false");
    }
    {
        // C3 **回调为空 = 恒 false**。返回 true 的症状是"没接旗标系统也能开门"。
        ConditionContext ctx;
        Condition c;
        c.kind = CondKind::Flag;
        c.key = "has_key";
        c.op = ">=";
        c.value = 1.0;
        iCheck(!evalCondition(c, ctx), "C3a.missing-flag-ctx-is-false");
        Condition s;
        s.kind = CondKind::Attr;
        s.key = "hp";
        s.op = ">";
        s.value = 0.0;
        iCheck(!evalCondition(s, ctx), "C3b.missing-attr-ctx-is-false");
    }
    {
        // C4 状态条件是字符串比较；`!=` 取反。
        ConditionContext ctx;
        ctx.state = "open";
        Condition c;
        c.kind = CondKind::State;
        c.key = "open";
        iCheck(evalCondition(c, ctx), "C4a.state-eq");
        c.op = "!=";
        iCheck(!evalCondition(c, ctx), "C4b.state-ne");
        c.op = "";
        c.key = "Open";   // 大小写不同 = 不命中（不做折叠）
        iCheck(!evalCondition(c, ctx), "C4c.state-case-sensitive");
    }
    {
        // C5 属性条件：没有这个属性 = 不成立。
        ConditionContext ctx;
        ctx.attr = [](const std::string& k, double* out) {
            if (k != "hp") return false;
            *out = 30.0;
            return true;
        };
        Condition c;
        c.kind = CondKind::Attr;
        c.key = "hp";
        c.op = ">=";
        c.value = 50.0;
        iCheck(!evalCondition(c, ctx), "C5a.attr-below");
        c.value = 10.0;
        iCheck(evalCondition(c, ctx), "C5b.attr-above");
        c.key = "mp";
        iCheck(!evalCondition(c, ctx), "C5c.attr-missing");
    }
    {
        // C6 多条件：全部成立才真；空列表 = 无条件成立。
        ConditionContext ctx;
        ctx.flag = [](const std::string& k) { return k == "a" ? 1.0 : 0.0; };
        Condition a;
        a.kind = CondKind::Flag;
        a.key = "a";
        a.op = ">=";
        a.value = 1.0;
        Condition b = a;
        b.key = "b";
        iCheck(evalConditions({}, ctx), "C6a.empty-is-true");
        iCheck(evalConditions({a}, ctx), "C6b.single-true");
        iCheck(!evalConditions({a, b}, ctx), "C6c.all-must-hold");
    }

    // ---------------- R 规则 ----------------
    {
        std::vector<Rule> rules;
        Rule locked;
        locked.on = EventKind::Interact;
        locked.from = "locked";
        locked.to = "closed";
        Rule open;
        open.on = EventKind::Interact;
        open.from = "closed";
        open.to = "open";
        rules.push_back(locked);
        rules.push_back(open);

        ConditionContext ctx;
        iCheck(matchRule(rules, EventKind::Interact, "", "closed", ctx) == 1,
               "R1.from-matches");
        iCheck(matchRule(rules, EventKind::Interact, "", "open", ctx) == -1,
               "R2.no-rule-for-state");
        iCheck(matchRule(rules, EventKind::Enter, "", "closed", ctx) == -1,
               "R3.event-kind-must-match");
        iCheck(matchRule(rules, EventKind::Interact, "", "locked", ctx) == 0,
               "R4.first-match-wins-by-order");
    }
    {
        // R5 条件不成立 → 规则不命中（不是"命中但动作不执行"）。
        std::vector<Rule> rules;
        Rule r;
        r.on = EventKind::Interact;
        r.to = "open";
        Condition c;
        c.kind = CondKind::Flag;
        c.key = "has_key";
        c.op = ">=";
        c.value = 1.0;
        r.conditions.push_back(c);
        rules.push_back(r);

        ConditionContext ctx;
        ctx.flag = [](const std::string&) { return 0.0; };
        iCheck(matchRule(rules, EventKind::Interact, "", "closed", ctx) == -1,
               "R5a.condition-blocks");
        ctx.flag = [](const std::string&) { return 1.0; };
        iCheck(matchRule(rules, EventKind::Interact, "", "closed", ctx) == 0,
               "R5b.condition-passes");
    }
    {
        // R6 事件规则按**事件名**区分；`on == Event` 时名字必须相等。
        std::vector<Rule> rules;
        Rule r;
        r.on = EventKind::Event;
        r.eventName = "lever.pulled";
        r.to = "open";
        rules.push_back(r);
        ConditionContext ctx;
        iCheck(matchRule(rules, EventKind::Event, "lever.pulled", "closed", ctx) == 0,
               "R6a.event-name-matches");
        iCheck(matchRule(rules, EventKind::Event, "lever.other", "closed", ctx) == -1,
               "R6b.event-name-differs");
    }
    {
        // R7 `from` 空 = 任意状态都算（"无论门现在什么状态，拉杆都能拉"）。
        std::vector<Rule> rules;
        Rule r;
        r.on = EventKind::Event;
        r.eventName = "reset";
        rules.push_back(r);
        ConditionContext ctx;
        iCheck(matchRule(rules, EventKind::Event, "reset", "anything", ctx) == 0,
               "R7.empty-from-matches-any-state");
    }

    // ---------------- S 状态机校验（P1-1）----------------
    {
        // 夹具：一条"能用的"规则（带一个 emit 动作）。
        const auto emitRule = [](const std::string& from, const std::string& to) {
            Rule r;
            r.on = EventKind::Interact;
            r.from = from;
            r.to = to;
            Action em;
            em.kind = ActionKind::Emit;
            em.name = "door.changed";
            r.actions.push_back(em);
            return r;
        };
        const auto has = [](const std::vector<RuleIssue>& v, RuleIssueCode code, int rule) {
            for (const RuleIssue& is : v) {
                if (is.code == code && is.rule == rule) return true;
            }
            return false;
        };

        // S1 一张正常的开/关表：零问题（校验器不能对合法配置误报）。
        {
            std::vector<Rule> rules{emitRule("closed", "open"), emitRule("open", "closed")};
            iCheck(validateRules(rules, "closed").empty(), "S1.clean-table-has-no-issue");
        }
        // S2 `from` 拼错（"opne"）→ 这条规则永不命中，必须报出来。
        {
            std::vector<Rule> rules{emitRule("opne", "open")};
            const auto v = validateRules(rules, "closed");
            iCheck(has(v, RuleIssueCode::DeadFrom, 0), "S2.typo-state-is-dead-from",
                   "n=" + std::to_string(v.size()));
        }
        // S3 `to` 产生的状态算可达（"open" 不是初始状态，但第一条规则能产生它）。
        {
            std::vector<Rule> rules{emitRule("closed", "open"), emitRule("open", "closed")};
            iCheck(!has(validateRules(rules, "closed"), RuleIssueCode::DeadFrom, 1),
                   "S3.to-makes-state-reachable");
        }
        // S4 忘了配初始状态 → 所有 `from` 非空的规则都是死的。
        {
            std::vector<Rule> rules{emitRule("closed", "open")};
            iCheck(has(validateRules(rules, ""), RuleIssueCode::DeadFrom, 0),
                   "S4.missing-initial-state-kills-rules");
        }
        // S5 `from` 为空 = 任意状态都算 → 不该被判成死规则。
        {
            Rule r = emitRule("", "open");
            iCheck(!has(validateRules({r}, "closed"), RuleIssueCode::DeadFrom, 0),
                   "S5.empty-from-is-not-dead");
        }
        // S6 `on=event` 但事件名为空 → 永不命中（`emit("")` 会被总线丢掉）。
        {
            Rule r;
            r.on = EventKind::Event;
            r.to = "open";
            Action em;
            em.kind = ActionKind::Emit;
            em.name = "x";
            r.actions.push_back(em);
            iCheck(has(validateRules({r}, "closed"), RuleIssueCode::EmptyEventName, 0),
                   "S6.empty-event-name");
        }
        // S7 `emit` / `call` 没有名字 → 动作存在但什么都不做。
        {
            Rule r;
            r.on = EventKind::Interact;
            r.to = "open";
            Action call;
            call.kind = ActionKind::Call;   // name 空
            r.actions.push_back(call);
            iCheck(has(validateRules({r}, "closed"), RuleIssueCode::EmptyActionName, 0),
                   "S7.empty-action-name");
        }
        // S8 未知比较符；状态条件写成 `>=` 会**静默退化成 `==`**，必须报。
        {
            Rule r = emitRule("closed", "open");
            Condition c;
            c.kind = CondKind::Flag;
            c.key = "has_key";
            c.op = "=>";
            r.conditions.push_back(c);
            Condition s;
            s.kind = CondKind::State;
            s.key = "locked";
            s.op = ">=";
            r.conditions.push_back(s);
            const auto v = validateRules({r}, "closed");
            int n = 0;
            for (const RuleIssue& is : v) {
                if (is.code == RuleIssueCode::UnknownCondOp) ++n;
            }
            iCheck(n == 2, "S8.unknown-op-is-reported", "n=" + std::to_string(n));
        }
        // S9 遮蔽：同触发 + 同条件 → 后面那条永远被第一条挡住；
        //    条件不同则**不算**（第一条条件不成立时后面那条还要能命中）。
        {
            Rule a = emitRule("closed", "open");
            Rule b = emitRule("closed", "open");
            Rule c = emitRule("closed", "locked");
            Condition need;
            need.kind = CondKind::Flag;
            need.key = "has_key";
            need.op = ">=";
            need.value = 1.0;
            c.conditions.push_back(need);
            const auto v = validateRules({a, b, c}, "closed");
            iCheck(has(v, RuleIssueCode::Shadowed, 1) && !has(v, RuleIssueCode::Shadowed, 2),
                   "S9.shadowed-only-when-identical");
        }
        // S10 命中了什么都不发生（没有 to / 动作 / 钩子）。
        {
            Rule r;
            r.on = EventKind::Enter;
            iCheck(has(validateRules({r}, "closed"), RuleIssueCode::NoEffect, 0),
                   "S10.no-effect-rule");
        }
        // S11 只有 `callHook` 也算有效果（逃生舱不该被当成空规则）。
        {
            Rule r;
            r.on = EventKind::Enter;
            r.callHook = "onEnter";
            iCheck(!has(validateRules({r}, "closed"), RuleIssueCode::NoEffect, 0),
                   "S11.callhook-counts-as-effect");
        }
        // S12 下标必须指对规则（面板按它标红，错了会红到别人身上）。
        {
            std::vector<Rule> rules{emitRule("closed", "open"), emitRule("opne", "closed")};
            const auto v = validateRules(rules, "closed");
            bool ok = false;
            for (const RuleIssue& is : v) {
                if (is.code == RuleIssueCode::DeadFrom) ok = (is.rule == 1);
            }
            iCheck(ok, "S12.issue-index-points-at-the-rule");
        }
        // S13 名字互转（面板 / 日志按它显示）。
        {
            bool ok = true;
            for (RuleIssueCode c : {RuleIssueCode::DeadFrom, RuleIssueCode::EmptyEventName,
                                    RuleIssueCode::EmptyActionName,
                                    RuleIssueCode::UnknownCondOp, RuleIssueCode::Shadowed,
                                    RuleIssueCode::NoEffect}) {
                if (std::string(ruleIssueCodeName(c)).empty()) ok = false;
            }
            iCheck(ok, "S13.issue-code-names");
        }
    }

    // ---------------- L 断链检测（P1-2）----------------
    {
        const auto hasL = [](const std::vector<LinkIssue>& v, LinkIssueCode code, int rule) {
            for (const LinkIssue& is : v) {
                if (is.code == code && is.rule == rule) return true;
            }
            return false;
        };
        const auto callRule = [](const std::string& target, const std::string& hook) {
            Rule r;
            r.on = EventKind::Interact;
            r.to = "open";
            Action a;
            a.kind = ActionKind::Call;
            a.name = hook;
            a.target = target;
            r.actions.push_back(a);
            return r;
        };
        // 一份"全都能查到"的名字表：实体 `Door` / `Lever` 存在，
        // `Door` 有钩子 `open`，自己（空串）有钩子 `onEnter`。
        const auto fullCtx = []() {
            LinkContext ctx;
            ctx.entityExists = [](const std::string& n) { return n == "Door" || n == "Lever"; };
            ctx.hookOnEntity = [](const std::string& e, const std::string& h, bool* known) {
                *known = true;
                if (e.empty()) return h == "onEnter";
                if (e == "Door") return h == "open";
                return false;
            };
            ctx.emittedEvents = {"door.opened"};
            ctx.eventBusKnown = true;
            return ctx;
        };

        // L1 一张全部对得上的表：零问题（**误报比漏报更糟**）。
        {
            Rule r = callRule("Door", "open");
            r.callHook = "onEnter";
            iCheck(validateLinks({r}, fullCtx()).empty(), "L1.clean-table-has-no-link-issue");
        }
        // L2 `call` 的目标实体不存在 → 报，且**不再**报第二条（同一处配错刷两行红）。
        {
            const auto v = validateLinks({callRule("Dorr", "open")}, fullCtx());
            iCheck(hasL(v, LinkIssueCode::MissingTarget, 0) &&
                       !hasL(v, LinkIssueCode::MissingHook, 0),
                   "L2.missing-target-reported-once", "n=" + std::to_string(v.size()));
        }
        // L3 目标存在但没有这个钩子 → 报。
        {
            iCheck(hasL(validateLinks({callRule("Lever", "open")}, fullCtx()),
                        LinkIssueCode::MissingHook, 0),
                   "L3.missing-hook-on-existing-target");
        }
        // L4 规则自己的 `callHook` 不存在 → 报。
        {
            Rule r;
            r.on = EventKind::Enter;
            r.callHook = "onEntter";   // 拼错
            iCheck(hasL(validateLinks({r}, fullCtx()), LinkIssueCode::MissingSelfHook, 0),
                   "L4.missing-self-hook");
        }
        // L5 `on event` 但全场景没人 emit → 悬空。
        {
            Rule r;
            r.on = EventKind::Event;
            r.eventName = "door.closed";
            r.to = "closed";
            iCheck(hasL(validateLinks({r}, fullCtx()), LinkIssueCode::OrphanEvent, 0),
                   "L5.orphan-event-is-reported");
            r.eventName = "door.opened";
            iCheck(!hasL(validateLinks({r}, fullCtx()), LinkIssueCode::OrphanEvent, 0),
                   "L5b.emitted-event-is-not-orphan");
        }
        // L6 ⚠ 场景里一个事件都没配 → **不报**悬空（作者还没开始连事件，不是配错）。
        {
            Rule r;
            r.on = EventKind::Event;
            r.eventName = "door.opened";
            r.to = "open";
            LinkContext ctx = fullCtx();
            ctx.emittedEvents.clear();
            ctx.eventBusKnown = false;
            iCheck(validateLinks({r}, ctx).empty(), "L6.no-event-bus-means-silence");
        }
        // L7 ⚠ 脚本没编译 / 没加载 → `known == false` → **不报**。
        //    把"脚本没编译好"报成"钩子不存在"会逼作者去改本来正确的规则。
        {
            LinkContext ctx = fullCtx();
            ctx.hookOnEntity = [](const std::string&, const std::string&, bool* known) {
                *known = false;
                return false;
            };
            Rule r = callRule("Door", "open");
            r.callHook = "onEnter";
            iCheck(validateLinks({r}, ctx).empty(), "L7.uncompiled-script-is-not-an-issue");
        }
        // L8 回调全空 → 全都不报（查不了就闭嘴，与"条件缺上下文 = false"刻意相反）。
        {
            LinkContext ctx;   // 什么都不装
            Rule r = callRule("Nowhere", "nope");
            r.callHook = "nope";
            r.on = EventKind::Event;
            r.eventName = "nobody.emits.this";
            iCheck(validateLinks({r}, ctx).empty(), "L8.no-context-means-silence");
        }
        // L9 空 target = 交互体自己（桥层按 self 解析），**不查实体名**。
        {
            iCheck(!hasL(validateLinks({callRule("", "open")}, fullCtx()),
                         LinkIssueCode::MissingTarget, 0),
                   "L9.empty-target-is-self");
        }
        // L10 空名字由 `validateRules` 报，这里不重复（同一处只报一条）。
        {
            const auto v = validateLinks({callRule("Nowhere", "")}, fullCtx());
            iCheck(v.empty(), "L10.empty-name-left-to-validate-rules");
        }
        // L11 名字互转（面板 / 日志按它显示）。
        {
            bool ok = true;
            for (LinkIssueCode c : {LinkIssueCode::MissingTarget, LinkIssueCode::MissingHook,
                                    LinkIssueCode::MissingSelfHook,
                                    LinkIssueCode::OrphanEvent}) {
                if (std::string(linkIssueCodeName(c)).empty()) ok = false;
            }
            iCheck(ok, "L11.link-code-names");
        }
        // L12 下标必须指对规则（面板按它标红，错了会红到别人身上）。
        {
            std::vector<Rule> rules{callRule("Door", "open"), callRule("Dorr", "open")};
            bool ok = false;
            for (const LinkIssue& is : validateLinks(rules, fullCtx())) {
                if (is.code == LinkIssueCode::MissingTarget) ok = (is.rule == 1);
            }
            iCheck(ok, "L12.issue-index-points-at-the-rule");
        }
    }

    // ---------------- T tween ----------------
    {
        // T1 线性中点。
        TweenRuntime t;
        tweenBegin(t, TweenChannel::Pos, {0, 0, 0}, {10, 0, 0}, 2.0f, Ease::Linear);
        glm::vec3 v(0.0f);
        const bool running = tweenAdvance(t, 1.0f, &v);
        iCheck(running && std::fabs(v.x - 5.0f) < 1e-4f, "T1.linear-mid", "x=" + f2(v.x));
    }
    {
        // T2 跑满时长 → 终值 + 不再 active。
        TweenRuntime t;
        tweenBegin(t, TweenChannel::Rot, {0, 0, 0}, {0, 0, -90}, 1.0f, Ease::OutCubic);
        glm::vec3 v(0.0f);
        tweenAdvance(t, 0.5f, &v);
        const bool running = tweenAdvance(t, 0.6f, &v);
        iCheck(!running && std::fabs(v.z + 90.0f) < 1e-4f, "T2.reaches-target",
               "z=" + f2(v.z));
    }
    {
        // T3 **`seconds <= 0` = 立刻到位**（瞬移是合法配置）。
        TweenRuntime t;
        tweenBegin(t, TweenChannel::Pos, {0, 0, 0}, {1, 2, 3}, 0.0f, Ease::Linear);
        glm::vec3 v(0.0f);
        const bool running = tweenAdvance(t, 0.016f, &v);
        iCheck(!running && std::fabs(v.x - 1.0f) < 1e-4f && std::fabs(v.z - 3.0f) < 1e-4f,
               "T3.zero-duration-is-instant");
    }
    {
        // T4 缓动端点：0 → 0、1 → 1，且单调。
        bool ok = true;
        for (Ease e : {Ease::Linear, Ease::InQuad, Ease::OutQuad, Ease::InOutQuad,
                       Ease::OutCubic, Ease::InOutCubic}) {
            if (std::fabs(easeValue(e, 0.0f)) > 1e-5f) ok = false;
            if (std::fabs(easeValue(e, 1.0f) - 1.0f) > 1e-5f) ok = false;
            float prev = 0.0f;
            for (int i = 1; i <= 10; ++i) {
                const float v = easeValue(e, static_cast<float>(i) / 10.0f);
                if (v < prev - 1e-5f) ok = false;
                prev = v;
            }
        }
        iCheck(ok, "T4.ease-endpoints-and-monotonic");
    }
    {
        // T5 进度与越界：`elapsed` 超过时长后进度夹在 1。
        TweenRuntime t;
        tweenBegin(t, TweenChannel::Scale, {1, 1, 1}, {2, 2, 2}, 1.0f, Ease::Linear);
        iCheck(std::fabs(tweenProgress(t)) < 1e-5f, "T5a.progress-starts-at-zero");
        glm::vec3 v(0.0f);
        tweenAdvance(t, 5.0f, &v);
        iCheck(std::fabs(tweenProgress(t) - 1.0f) < 1e-5f, "T5b.progress-clamped");
        iCheck(std::fabs(v.x - 2.0f) < 1e-4f, "T5c.value-at-end");
    }
    {
        // T6 名字互转往返（存档写的是字符串，拼错必须被 parse 拒掉）。
        bool ok = true;
        for (VolumeShape s : {VolumeShape::Sphere, VolumeShape::Capsule}) {
            VolumeShape back = VolumeShape::Sphere;
            if (!parseVolumeShape(volumeShapeName(s), back) || back != s) ok = false;
        }
        for (EventKind k : {EventKind::Enter, EventKind::Exit, EventKind::Interact,
                            EventKind::Event}) {
            EventKind back = EventKind::Enter;
            if (!parseEventKind(eventKindName(k), back) || back != k) ok = false;
        }
        for (ActionKind k : {ActionKind::Tween, ActionKind::SetFlag, ActionKind::Emit,
                             ActionKind::Call}) {
            ActionKind back = ActionKind::Tween;
            if (!parseActionKind(actionKindName(k), back) || back != k) ok = false;
        }
        for (Ease e : {Ease::Linear, Ease::InQuad, Ease::OutQuad, Ease::InOutQuad,
                       Ease::OutCubic, Ease::InOutCubic}) {
            Ease back = Ease::Linear;
            if (!parseEase(easeName(e), back) || back != e) ok = false;
        }
        VolumeShape dummy = VolumeShape::Sphere;
        iCheck(ok && !parseVolumeShape("pyramid", dummy), "T6.name-roundtrip");
    }

    VK_LOG_INFO("INTERACTION-TOTAL pass=%d fail=%d", g_iPass, g_iFail);
    if (passOut) *passOut = g_iPass;
    return g_iFail;
}

} // namespace interaction
