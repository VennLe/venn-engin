// ============================================================
// scene/RealtimeRuntime.cpp —— 世界 ↔ 实时玩法的桥（P0-3）
// ============================================================

#include "scene/RealtimeRuntime.h"

#include "core/Logger.h"
#include "ecs/Components.h"
#include "scene/GameplayRuntime.h"
#include "scene/Scene.h"

#include <algorithm>
#include <cstdio>
#include <string>
#include <vector>

namespace scene {

namespace {

} // namespace

// ---------------------------------------------------------------- 基础

void RealtimeRuntime::reset() {
    m_stats = RealtimeStats{};
}

ecs::RealtimeComponent* RealtimeRuntime::comp(ecs::Entity e) {
    if (!m_scene || !e.valid()) return nullptr;
    return m_scene->world().get<ecs::RealtimeComponent>(e);
}

const ecs::RealtimeComponent* RealtimeRuntime::comp(ecs::Entity e) const {
    if (!m_scene || !e.valid()) return nullptr;
    return m_scene->world().get<ecs::RealtimeComponent>(e);
}

void RealtimeRuntime::syncRuntime(ecs::RealtimeComponent& c) {
    if (c.hitRuntime.size() == c.hitboxes.size()) return;
    c.hitRuntime.resize(c.hitboxes.size());
}

int RealtimeRuntime::findHitbox(const ecs::RealtimeComponent& c, const std::string& id) {
    for (std::size_t i = 0; i < c.hitboxes.size(); ++i) {
        if (c.hitboxes[i].id == id) return static_cast<int>(i);
    }
    return -1;
}

// ---------------------------------------------------------------- 冷却

bool RealtimeRuntime::cooldownStart(ecs::Entity e, const std::string& id, float seconds) {
    ecs::RealtimeComponent* c = comp(e);
    if (!c || id.empty()) return false;

    gameplay::CooldownSet set;
    for (const gameplay::CooldownState& s : c->cooldowns) set.restore(s);
    const bool changed = set.start(id, seconds);
    c->cooldowns = set.list();
    return changed;
}

bool RealtimeRuntime::cooldownReady(ecs::Entity e, const std::string& id) const {
    const ecs::RealtimeComponent* c = comp(e);
    if (!c) return true;   // 没有组件 = 没冷却（与 `CooldownSet::ready` 同语义）
    gameplay::CooldownSet set;
    for (const gameplay::CooldownState& s : c->cooldowns) set.restore(s);
    return set.ready(id);
}

float RealtimeRuntime::cooldownLeft(ecs::Entity e, const std::string& id) const {
    const ecs::RealtimeComponent* c = comp(e);
    if (!c) return 0.0f;
    gameplay::CooldownSet set;
    for (const gameplay::CooldownState& s : c->cooldowns) set.restore(s);
    return set.remaining(id);
}

bool RealtimeRuntime::cooldownHas(ecs::Entity e, const std::string& id) const {
    const ecs::RealtimeComponent* c = comp(e);
    if (!c) return false;
    gameplay::CooldownSet set;
    for (const gameplay::CooldownState& s : c->cooldowns) set.restore(s);
    return set.has(id);
}

float RealtimeRuntime::cooldownTotal(ecs::Entity e, const std::string& id) const {
    const ecs::RealtimeComponent* c = comp(e);
    if (!c) return 0.0f;
    gameplay::CooldownSet set;
    for (const gameplay::CooldownState& s : c->cooldowns) set.restore(s);
    return set.duration(id);
}

std::string RealtimeRuntime::cooldownLine(ecs::Entity e) const {
    const ecs::RealtimeComponent* c = comp(e);
    if (!c) return std::string("(no realtime component)");
    gameplay::CooldownSet set;
    for (const gameplay::CooldownState& s : c->cooldowns) set.restore(s);
    return set.line();
}

// ---------------------------------------------------------------- 判定框控制

bool RealtimeRuntime::hitStart(ecs::Entity e, const std::string& id) {
    ecs::RealtimeComponent* c = comp(e);
    if (!c) return false;
    syncRuntime(*c);
    const int i = findHitbox(*c, id);
    if (i < 0) return false;

    // 同名判定框：只激活第一个，但**必须喊出来**。
    int same = 0;
    for (const gameplay::HitSpec& s : c->hitboxes) {
        if (s.id == id) ++same;
    }
    if (same > 1) {
        VK_LOG_INFO("%sHIT-DUP entity=%u id=%s count=%d (only the first is activated)",
                    kLogPrefix, static_cast<unsigned>(e.id), id.c_str(), same);
    }

    gameplay::HitRuntime& rt = c->hitRuntime[static_cast<std::size_t>(i)];
    // ⚠ `reset()` 清掉去重表 —— 不清的症状是"第二刀砍不到人"。
    rt.reset();
    rt.active = true;
    return true;
}

bool RealtimeRuntime::hitStop(ecs::Entity e, const std::string& id) {
    ecs::RealtimeComponent* c = comp(e);
    if (!c) return false;
    syncRuntime(*c);
    const int i = findHitbox(*c, id);
    if (i < 0) return false;
    c->hitRuntime[static_cast<std::size_t>(i)].reset();
    return true;
}

bool RealtimeRuntime::hitActive(ecs::Entity e, const std::string& id) const {
    const ecs::RealtimeComponent* c = comp(e);
    if (!c) return false;
    const int i = findHitbox(*c, id);
    if (i < 0) return false;
    return i < static_cast<int>(c->hitRuntime.size()) &&
           c->hitRuntime[static_cast<std::size_t>(i)].active;
}

int RealtimeRuntime::hitCount(ecs::Entity e, const std::string& id) const {
    const ecs::RealtimeComponent* c = comp(e);
    if (!c) return 0;
    const int i = findHitbox(*c, id);
    if (i < 0 || i >= static_cast<int>(c->hitRuntime.size())) return 0;
    return c->hitRuntime[static_cast<std::size_t>(i)].hits;
}

std::string RealtimeRuntime::hitLine(ecs::Entity e) const {
    const ecs::RealtimeComponent* c = comp(e);
    if (!c) return std::string("(no realtime component)");
    if (c->hitboxes.empty()) return std::string("(none)");
    std::string s;
    char buf[200];
    for (std::size_t i = 0; i < c->hitboxes.size(); ++i) {
        const gameplay::HitSpec& h = c->hitboxes[i];
        const bool act = i < c->hitRuntime.size() && c->hitRuntime[i].active;
        const int hits = i < c->hitRuntime.size() ? c->hitRuntime[i].hits : 0;
        std::snprintf(buf, sizeof(buf), "%s[%s %s dmg=%.1f win=%.2f..%.2f %s hits=%d%s]",
                      s.empty() ? "" : " ", h.id.c_str(), gameplay::hitShapeName(h.shape),
                      static_cast<double>(h.damage.amount),
                      static_cast<double>(h.startTime), static_cast<double>(h.endTime),
                      gameplay::hitRepeatName(h.repeat), hits,
                      h.enabled ? "" : " off");
        s += buf;
        (void)act;
    }
    return s;
}

// ---------------------------------------------------------------- tick

void RealtimeRuntime::tick(float dt) {
    if (!m_scene) return;
    if (dt <= 0.0f) return;   // 顿帧 / 暂停：什么都不该推进

    // ---- 每帧值清零，**窗口累计保留** ----
    //
    // ⚠ 与 P0-2 的 AI 遥测同一条纪律：`*Stats` 每帧重置，而宿主遥测 1 秒
    //   才打一行 → 采到的是任意一帧。所以"跑没跑 / 打得中吗"必须读 `win*`。
    //   这里**不能**写 `m_stats = RealtimeStats{}` —— 那会把 `win*` 一起清掉，
    //   窗口累计就退化成每帧值，判据又开始掷骰子。
    m_stats.units = 0;
    m_stats.ticked = 0;
    m_stats.cooldownsDone = 0;
    m_stats.activeHits = 0;
    m_stats.overlaps = 0;
    m_stats.hits = 0;
    m_stats.skippedInvuln = 0;
    m_stats.skippedDedupe = 0;
    m_stats.noGameplay = 0;
    m_stats.expired = 0;
    ++m_stats.winTicks;

    // ---- ① 收齐受击体（**按实体 id 排序**）----
    //
    // ⚠ 排序是**硬要求**：伤害结算要消耗 `streams().gameplay`（暴击），而
    //   `World::each` 的顺序随组件池的 swap-remove 变化。不排序的话，同一场景
    //   两次跑会走出不同的暴击序列 —— 而"可复现"是这套数值层的地基。
    struct Hurt {
        ecs::Entity entity;
        gameplay::HitShapeWorld shape;
        std::string acceptTag;
        bool enabled = true;
    };
    std::vector<Hurt> hurts;
    m_scene->world().each<ecs::HurtboxComponent>(
        [&](ecs::Entity e, ecs::HurtboxComponent& h) {
            if (!h.enabled) return;
            Hurt r;
            r.entity = e;
            r.acceptTag = h.acceptTag;
            gameplay::HitSpec spec;
            spec.shape = h.shape;
            spec.radius = h.radius;
            spec.halfHeight = h.halfHeight;
            spec.offset = h.offset;
            r.shape = gameplay::hitShapeFromSpec(spec, m_scene->worldMatrix(e));
            hurts.push_back(std::move(r));
        });
    std::sort(hurts.begin(), hurts.end(),
              [](const Hurt& a, const Hurt& b) { return a.entity.id < b.entity.id; });

    // ---- ② 收齐攻击者（同样排序）----
    std::vector<ecs::Entity> owners;
    m_scene->world().each<ecs::RealtimeComponent>(
        [&](ecs::Entity e, ecs::RealtimeComponent&) { owners.push_back(e); });
    std::sort(owners.begin(), owners.end(),
              [](ecs::Entity a, ecs::Entity b) { return a.id < b.id; });

    m_stats.units = static_cast<int>(owners.size());

    // ---- ③ 秒级状态（数值归 `GameplayRuntime`）----
    // ⚠ 排在判定框**之前**：这一帧刚跳完的毒 / 刚到期的无敌帧要先落地，
    //   判定框读到的才是这一帧的最终状态（"无敌帧最后一帧不该吃伤害"）。
    if (m_gameplay) m_gameplay->tickTime(dt);

    // ---- ④ 冷却 + 判定框 ----
    for (const ecs::Entity& e : owners) {
        ecs::RealtimeComponent* c = comp(e);
        if (!c || !c->enabled) continue;
        ++m_stats.ticked;
        syncRuntime(*c);

        // 冷却：build → tick → store（与 `GameplayRuntime` 的 load/store 同构）。
        {
            gameplay::CooldownSet set;
            for (const gameplay::CooldownState& s : c->cooldowns) set.restore(s);
            const int done = set.tick(dt);
            if (done > 0) {
                m_stats.cooldownsDone += done;
                m_stats.winCooldowns += static_cast<std::uint64_t>(done);
            }
            c->cooldowns = set.list();
        }

        const glm::mat4 ownerWorld = m_scene->worldMatrix(e);

        for (std::size_t i = 0; i < c->hitboxes.size(); ++i) {
            gameplay::HitSpec& spec = c->hitboxes[i];
            gameplay::HitRuntime& rt = c->hitRuntime[i];
            if (!spec.enabled || !rt.active) continue;

            // 自动结束：窗口过期就整条收尾（去重表一起清）。
            if (gameplay::hitWindowExpired(spec, rt)) {
                rt.reset();
                ++m_stats.expired;
                continue;
            }

            // ⚠ **先判定、再推进 `elapsed`**（见头文件第 1 条）。
            const bool open = gameplay::hitWindowOpen(spec, rt);
            if (open) {
                ++m_stats.activeHits;
                const gameplay::HitShapeWorld atk =
                    gameplay::hitShapeFromSpec(spec, ownerWorld);

                for (const Hurt& h : hurts) {
                    // 阵营：默认只打敌人。`hostileOnly=false` = 连自己与友军一起打。
                    if (spec.hostileOnly) {
                        if (!m_gameplay) continue;   // 没接数值层 → 无从判敌我
                        if (!m_gameplay->isEnemyOf(e, h.entity)) continue;
                    }
                    // 部位标签（"只有打头才掉血"）。
                    if (!h.acceptTag.empty() && h.acceptTag != spec.tag) continue;

                    if (!gameplay::hitShapesOverlap(atk, h.shape)) continue;
                    ++m_stats.overlaps;
                    ++m_stats.winOverlaps;

                    // 无敌帧：跳过，且**不记去重**（见头文件第 3 条）。
                    if (m_gameplay &&
                        m_gameplay->stacksOf(h.entity, gameplay::kStatusInvulnerable) > 0) {
                        ++m_stats.skippedInvuln;
                        ++m_stats.winInvuln;
                        continue;
                    }

                    if (!gameplay::hitTargetAllowed(spec, rt, h.entity.id)) {
                        ++m_stats.skippedDedupe;
                        continue;
                    }

                    // ⚠ 查组件用**自己的** `m_scene`，不用 `m_gameplay->scene()`：
                    //   后者要等宿主调过 `gp()` 才 attach，而"目标到底有没有
                    //   玩法组件"这个问题与数值层接没接**无关** —— 用错场景
                    //   查出来的答案是"没有"，症状是明明配了玩法组件却每帧报
                    //   `HIT-NOGAMEPLAY`（本轮第一次跑 B 组就撞在这）。
                    if (!m_scene->world().get<ecs::GameplayComponent>(h.entity) ||
                        !m_gameplay) {
                        // ⚠ 命中了却无处结算：必须**看得见**。静默的症状是
                        //   "砍中了没反应"，而真正原因是受击体缺玩法组件。
                        //
                        // ⚠ 这里**要记去重**：配置错误不会在一次挥砍的 0.15 秒
                        //   内被修好，而不记的话每帧报一行会把真正有用的日志
                        //   淹掉（实测一次激活刷了 390 行）。代价是"这一刀补上
                        //   组件也打不到"，而日志已经喊了原因。
                        ++m_stats.noGameplay;
                        ++m_stats.winNoGameplay;
                        VK_LOG_INFO("%sHIT-NOGAMEPLAY owner=%u target=%u hit=%s "
                                    "(target has Hurtbox but no GameplayComponent)",
                                    kLogPrefix, static_cast<unsigned>(e.id),
                                    static_cast<unsigned>(h.entity.id), spec.id.c_str());
                        gameplay::hitRecordTarget(spec, rt, h.entity.id);
                        continue;
                    }

                    // 伤害规格：source 空就补一个能看出是谁打的。
                    gameplay::DamageSpec ds = spec.damage;
                    if (ds.source.empty()) ds.source = "hit:" + spec.id;

                    // ⚠ **先结算成功再记去重**（见头文件第 2 条）。
                    m_gameplay->damage(e, h.entity, ds);
                    gameplay::hitRecordTarget(spec, rt, h.entity.id);
                    ++m_stats.hits;
                    ++m_stats.winHits;
                }
            }

            rt.elapsed += dt;
            // 推进之后再查一次过期：这一帧就是最后一帧，下一帧开头收尾。
        }
    }
}

std::string RealtimeRuntime::stateLine() const {
    char buf[256];
    std::snprintf(buf, sizeof(buf),
                  "units=%d ticked=%d cd=%d hits=%d overlaps=%d noGameplay=%d "
                  "winHits=%llu winOverlaps=%llu winCd=%llu winNoGp=%llu winInvuln=%llu",
                  m_stats.units, m_stats.ticked, m_stats.cooldownsDone, m_stats.hits,
                  m_stats.overlaps, m_stats.noGameplay,
                  static_cast<unsigned long long>(m_stats.winHits),
                  static_cast<unsigned long long>(m_stats.winOverlaps),
                  static_cast<unsigned long long>(m_stats.winCooldowns),
                  static_cast<unsigned long long>(m_stats.winNoGameplay),
                  static_cast<unsigned long long>(m_stats.winInvuln));
    return buf;
}

} // namespace scene
