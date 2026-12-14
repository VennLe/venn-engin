// ============================================================
// scene/AiRuntime.cpp —— 行为树桥层实现（P0-2，2026-12-14）
//
// 三条最容易踩的坑（都写在实现旁边，因为症状都不报错）：
//   ① 追击每帧改 goal → `repathInterval` 的防抖白设 → 每帧跑 A*。
//      修法：`moveTo` 只在目标移动超过阈值时才改 goal。
//   ② 上一帧 Running 的动作被父节点切走时没收尾 → 敌人一边追击一边还留着
//      上一个动作的移动目标。修法：内核保证回调 `abort`，本层在 abort 里
//      真的 `navStop`。
//   ③ 不认识的 op 静默成功 → 拼错动作名的树"什么都做了"却什么都没发生。
//      修法：返回 false（内核打 `BT-UNKNOWN-OP` 并记 Failure）。
// ============================================================

#include "scene/AiRuntime.h"

#include "ai/BehaviorTree.h"
#include "ai/Perception.h"
#include "core/Logger.h"
#include "ecs/Components.h"
#include "gameplay/GameRandom.h"
#include "nav/NavSystem.h"
#include "physics/PhysicsWorld.h"
#include "scene/GameplayRuntime.h"
#include "scene/Scene.h"
#include "script/ScriptRuntime.h"

#include <cmath>
#include <cstdio>

namespace scene {

namespace {

// 前向向量：引擎是 Z-up，欧拉角顺序 X→Y→Z。这里按"朝向 = 绕 Z 转 yaw"
// 取水平前向 —— 感知是水平视锥，不需要俯仰。
glm::vec3 forwardOf(const ecs::TransformComponent* t) {
    if (!t) return glm::vec3(1.0f, 0.0f, 0.0f);
    const float yaw = t->rotation.z;
    return glm::vec3(std::cos(yaw), std::sin(yaw), 0.0f);
}

// 读黑板里的实体引用（`target`）。
ecs::Entity entityOf(const ai::Blackboard& bb, const std::string& key) {
    const ai::BtValue* v = bb.find(key);
    if (!v || v->kind != ai::BtValueKind::Entity) return ecs::Entity{};
    if (!v->isEntityValid()) return ecs::Entity{};
    ecs::Entity e;
    e.id = v->entityId;
    e.generation = v->entityGen;
    return e;
}

} // namespace

// ---------------------------------------------------------------- 黑板搬运

void AiRuntime::loadBlackboard(const ecs::BehaviorTreeComponent& c, ai::Blackboard& bb) {
    // 组件里的四张 map 已经按 key 排序（`std::map`），所以灌进 `ai::Blackboard`
    // 的顺序也是确定的 —— 与"遍历顺序稳定"那条纪律一致。
    for (const auto& kv : c.bbNumbers) bb.set(kv.first, ai::BtValue::number(kv.second));
    for (const auto& kv : c.bbBools) bb.set(kv.first, ai::BtValue::boolean(kv.second));
    for (const auto& kv : c.bbVec3s) {
        bb.set(kv.first, ai::BtValue::vec3(kv.second.x, kv.second.y, kv.second.z));
    }
    for (const auto& kv : c.bbEntities) {
        bb.set(kv.first, ai::BtValue::entity(kv.second.id, kv.second.generation));
    }
}

void AiRuntime::storeBlackboard(const ai::Blackboard& bb, ecs::BehaviorTreeComponent& c) {
    // ⚠ 先清再灌：黑板里被删掉的键（`aiWriteBlackboard` 在无记忆时会 erase
    //   `lastSeenPos`）必须真的从组件里消失。不清的话，组件里会永远留着
    //   上一次的 `lastSeenPos`，而"回最后位置"节点会走到一个早已无关的地方。
    c.bbNumbers.clear();
    c.bbBools.clear();
    c.bbVec3s.clear();
    c.bbEntities.clear();
    for (const auto& e : bb.entries()) {
        switch (e.value.kind) {
        case ai::BtValueKind::Number:
            c.bbNumbers[e.key] = e.value.num;
            break;
        case ai::BtValueKind::Bool:
            c.bbBools[e.key] = e.value.num != 0.0f;
            break;
        case ai::BtValueKind::Vec3:
            c.bbVec3s[e.key] = glm::vec3(e.value.x, e.value.y, e.value.z);
            break;
        case ai::BtValueKind::Entity: {
            ecs::BehaviorTreeComponent::BbEntity be;
            be.id = e.value.entityId;
            be.generation = e.value.entityGen;
            c.bbEntities[e.key] = be;
            break;
        }
        }
    }
}

// ---------------------------------------------------------------- 资产

bool AiRuntime::loadTree(const std::string& path, const std::string& jsonText,
                         std::string* err) {
    auto tree = std::make_shared<ai::BtTree>();
    if (!ai::btFromJson(jsonText, *tree)) {
        if (err) *err = "behavior tree JSON parse failed: " + path;
        VK_LOG_WARN("AI-TREE path=%s status=parse-failed", path.c_str());
        return false;
    }
    // ⚠ 加载即校验：坏树不进运行。环 / 悬空引用 / 叶子缺 op 全部在这里挡掉，
    //   而不是等运行时"跑出一棵别的树"（下标是位置引用，错位不报错）。
    const ai::BtValidation v = ai::btValidate(*tree);
    if (!v.ok) {
        std::string detail;
        for (const ai::BtIssue& i : v.issues) {
            if (!detail.empty()) detail += ";";
            detail += i.code + ":" + i.detail;
        }
        if (err) *err = "behavior tree invalid (" + detail + "): " + path;
        VK_LOG_WARN("AI-TREE path=%s status=invalid detail=%s", path.c_str(), detail.c_str());
        return false;
    }
    m_trees[path] = tree;
    VK_LOG_INFO("AI-TREE path=%s status=loaded nodes=%zu root=%d", path.c_str(),
                tree->nodes.size(), tree->root);
    return true;
}

bool AiRuntime::treeLoaded(const std::string& path) const {
    return m_trees.find(path) != m_trees.end();
}

// ---------------------------------------------------------------- 实例

AiRuntime::Agent* AiRuntime::find(ecs::Entity e) {
    auto it = m_agents.find(e.id);
    if (it == m_agents.end()) return nullptr;
    return &it->second;
}

const AiRuntime::Agent* AiRuntime::find(ecs::Entity e) const {
    auto it = m_agents.find(e.id);
    if (it == m_agents.end()) return nullptr;
    return &it->second;
}

ai::Blackboard AiRuntime::blackboardOf(ecs::Entity e) const {
    const Agent* a = find(e);
    return a ? a->bb : ai::Blackboard{};
}

ai::BtStatus AiRuntime::lastStatusOf(ecs::Entity e) const {
    const Agent* a = find(e);
    return a ? a->lastStatus : ai::BtStatus::Failure;
}

void AiRuntime::reset() {
    m_agents.clear();
    m_stats = AiStats{};
}

// ---------------------------------------------------------------- 感知

void AiRuntime::runSense(Scene& sc, ecs::Entity self, ecs::BehaviorTreeComponent& c,
                         Agent& ag, float dt) {
    const ecs::TransformComponent* t = sc.world().get<ecs::TransformComponent>(self);
    if (!t) return;
    const glm::vec3 eye = t->position;
    const glm::vec3 fwd = forwardOf(t);

    ai::PerceptionParams p;
    p.viewDistance = c.viewDistance;
    p.viewHalfAngle = c.viewHalfAngle;
    p.memorySeconds = c.memorySeconds;
    p.proximity = c.proximity;
    p.verticalTolerance = c.verticalTolerance;

    // 候选目标 = 所有带玩法组件的**敌方**实体。阵营判定交给
    // `GameplayRuntime::isEnemyOf`（P0-1）—— 感知层只管几何。
    std::vector<ai::PerceiveTarget> targets;
    if (m_gameplay) {
        const std::vector<ecs::Entity> enemies = m_gameplay->enemiesOf(self);
        targets.reserve(enemies.size());
        for (const ecs::Entity& en : enemies) {
            const ecs::TransformComponent* et = sc.world().get<ecs::TransformComponent>(en);
            if (!et) continue;
            ai::PerceiveTarget pt;
            pt.entityId = en.id;
            pt.entityGen = en.generation;
            pt.x = et->position.x;
            pt.y = et->position.y;
            pt.z = et->position.z;
            pt.hostile = true;   // `enemiesOf` 已经筛过了
            targets.push_back(pt);
        }
    }

    // 遮挡：宿主给回调，感知层不认识 physics。
    const physics::PhysicsWorld* pw = m_physics;
    ai::OcclusionFn occluded;
    if (pw) {
        occluded = [pw](float ax, float ay, float az, float bx, float by, float bz) {
            const glm::vec3 o(ax, ay, az);
            const glm::vec3 d(bx - ax, by - ay, bz - az);
            const float len = std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z);
            if (len <= 1e-4f) return false;
            // 射线打到自己身上不算遮挡 —— 起点在自身体内时会立刻命中自己。
            // 这里没有"忽略自己"的入口（`raycast` 的 ignore 是 BodyId），
            // 所以退一步：只认**比目标更近**的命中。
            const physics::RayHit h = pw->raycast(o, d / len, len);
            return h.hit && h.distance < len - 0.05f;
        };
    }

    const ai::PerceptionResult fresh =
        ai::aiPerceive(p, ag.sense, eye.x, eye.y, eye.z, fwd.x, fwd.y, fwd.z, targets,
                       occluded, dt);
    // 记忆合并：看不见时保留 lastSeen（未过期），但 `visible` 保持 false。
    ag.lastSense = ai::aiCarryMemory(p, ag.sense, ag.lastSense, fresh);
    if (dt > 0.0f) ag.sense.clock += dt;
    ai::aiWriteBlackboard(ag.lastSense, ag.bb);

    ++m_stats.sensed;
    if (ag.lastSense.visible) ++m_stats.visible;
}

// ---------------------------------------------------------------- op 表 · 条件

bool AiRuntime::condition(ecs::Entity self, int nodeIndex, const ai::BtNode& n,
                          const ai::Blackboard& bb, ai::BtStatus& out) {
    (void)nodeIndex;
    const std::string& op = n.op;

    // ---- 感知相关（读黑板缓存，不重算几何）----
    if (op == "visible") {
        out = bb.boolean("visible", false) ? ai::BtStatus::Success : ai::BtStatus::Failure;
        return true;
    }
    if (op == "hasTarget") {
        out = entityOf(bb, "target").valid() ? ai::BtStatus::Success : ai::BtStatus::Failure;
        return true;
    }
    if (op == "hasLastSeen") {
        out = bb.boolean("hasLastSeen", false) ? ai::BtStatus::Success
                                               : ai::BtStatus::Failure;
        return true;
    }
    // `inRange(a)`：目标距离 <= a。`a <= 0` 时用组件的 attackRange（下面在
    // action 里处理），这里只认显式阈值。
    if (op == "inRange") {
        const float dist = bb.number("targetDist", 0.0f);
        const float lim = n.a > 0.0f ? n.a : 2.0f;
        out = (bb.boolean("visible", false) && dist <= lim) ? ai::BtStatus::Success
                                                            : ai::BtStatus::Failure;
        return true;
    }
    // `bbNum(arg) >= a`：读黑板数值比阈值。
    if (op == "bbNum") {
        const float v = bb.number(n.arg, 0.0f);
        out = (v >= n.a) ? ai::BtStatus::Success : ai::BtStatus::Failure;
        return true;
    }
    if (op == "bbFlag") {
        out = bb.boolean(n.arg, false) ? ai::BtStatus::Success : ai::BtStatus::Failure;
        return true;
    }
    // `random(pct)`：按百分比掷骰。⚠ **必须**走 `RandomStreams::gameplay`
    // （确定性纪律：条件节点不许直接用随机）。
    if (op == "random") {
        if (!m_random) {
            out = ai::BtStatus::Failure;
            return true;
        }
        out = (m_random->gameplay.nextFloat() * 100.0f < n.a) ? ai::BtStatus::Success
                                                             : ai::BtStatus::Failure;
        return true;
    }
    (void)self;
    return false;   // 不认识 → 内核打 BT-UNKNOWN-OP 并记 Failure
}

// ---------------------------------------------------------------- op 表 · 动作

bool AiRuntime::action(ecs::Entity self, int nodeIndex, const ai::BtNode& n,
                       ai::Blackboard& bb, float dt, ai::BtStatus& out) {
    const std::string& op = n.op;

    // ---- `moveTo` ----
    // arg = 黑板键名（`target` / `lastSeenPos` / `home`），a = 防抖阈值（米）。
    //
    // ⚠ 只在目标移动超过阈值时才改 goal —— `repathInterval` 是**防抖**不是
    //   性能优化（见 NavAgentComponent 的注释），每帧改 goal 会让它白设，
    //   几十个代理就是每帧几毫秒的纯浪费。
    if (op == "moveTo") {
        if (!m_nav) {
            out = ai::BtStatus::Failure;
            return true;
        }
        const ai::BtValue* v = bb.find(n.arg);
        if (!v || v->kind != ai::BtValueKind::Vec3) {
            // 目标不存在：失败（不是"到了"）。混成成功的话，Sequence 会往下
            // 走到"攻击"，而敌人根本没到目标身边。
            out = ai::BtStatus::Failure;
            return true;
        }
        const glm::vec3 goal(v->x, v->y, v->z);

        Agent* ag = find(self);
        Agent::LeafData* ld = ag ? &ag->leaf[nodeIndex] : nullptr;
        const float threshold = n.a > 0.0f ? n.a : 0.25f;
        bool needRepath = true;
        if (ld && ld->hasGoal) {
            const glm::vec3 d = goal - ld->goal;
            if (d.x * d.x + d.y * d.y + d.z * d.z <= threshold * threshold) {
                needRepath = false;
            }
        }
        if (needRepath) {
            m_nav->gotoPoint(*m_lastScene, self, goal);
            ++m_stats.navRequests;
            if (ld) {
                ld->hasGoal = true;
                ld->goal = goal;
            }
        }

        const ecs::NavAgentComponent* na =
            m_lastScene ? m_lastScene->world().get<ecs::NavAgentComponent>(self) : nullptr;
        if (!na) {
            out = ai::BtStatus::Failure;
            return true;
        }
        if (na->failed) {
            // 走不过去：失败（让 Selector 换分支）。⚠ 必须和 `reached` 成对判，
            // 只等 reached 的话会永远 Running（而 Running 不报错）。
            out = ai::BtStatus::Failure;
            return true;
        }
        if (na->reached) {
            out = ai::BtStatus::Success;
            return true;
        }
        out = ai::BtStatus::Running;
        return true;
    }

    // ---- `stop` ---- 停下（成功一次）
    if (op == "stop") {
        if (m_nav && m_lastScene) m_nav->stop(*m_lastScene, self);
        if (Agent* ag = find(self)) {
            for (auto& kv : ag->leaf) kv.second.hasGoal = false;
        }
        out = ai::BtStatus::Success;
        return true;
    }

    // ---- `wait(a)` ---- 原地等 a 秒（Running），到点 Success
    if (op == "wait") {
        Agent* ag = find(self);
        if (!ag) {
            out = ai::BtStatus::Failure;
            return true;
        }
        Agent::LeafData& ld = ag->leaf[nodeIndex];
        if (dt > 0.0f) ld.elapsed += dt;
        out = (ld.elapsed >= n.a) ? ai::BtStatus::Success : ai::BtStatus::Running;
        return true;
    }

    // ---- `setFlag(arg)` / `setNum(arg, a)` ---- 写黑板
    if (op == "setFlag") {
        bb.setBool(n.arg, n.a == 0.0f ? true : (n.a > 0.0f));
        out = ai::BtStatus::Success;
        return true;
    }
    if (op == "setNum") {
        bb.setNumber(n.arg, n.a);
        out = ai::BtStatus::Success;
        return true;
    }

    // ---- `callScript(arg)` ---- 调这个实体脚本里的 `on call <arg>`
    //
    // ⚠ 叶子调脚本必须走 `ScriptRuntime::callNamed`（同一套指令预算 +
    //   独立协程），不能自己开一个 Lua state 或绕过预算 —— 否则一个叶子里的
    //   死循环能冻住全场。
    if (op == "callScript") {
        if (!m_scripts || !m_lastScene) {
            out = ai::BtStatus::Failure;
            return true;
        }
        ++m_stats.scriptCalls;
        const bool ok = m_scripts->callNamed(*m_lastScene, self, n.arg, dt, m_lastFrame);
        // 脚本调用是"一句动词"：跑完即成功（它自己内部的 wait 归它管）。
        out = ok ? ai::BtStatus::Success : ai::BtStatus::Failure;
        return true;
    }

    // ---- `attack(a)` ---- 对 `target` 造成 a 点伤害（走 GameplayRuntime）
    if (op == "attack") {
        if (!m_gameplay) {
            out = ai::BtStatus::Failure;
            return true;
        }
        const ecs::Entity tgt = entityOf(bb, "target");
        if (!tgt.valid()) {
            out = ai::BtStatus::Failure;
            return true;
        }
        gameplay::DamageSpec spec;
        spec.amount = n.a > 0.0f ? n.a : 10.0f;
        spec.type = gameplay::DamageType::Physical;
        // 伤害来源标成行为树，伤害明细里能看出这一下是 AI 打的而不是牌打的。
        // 节点没起名字时退化成 "ai:attack"（空 source 在明细里看不出是谁打的）。
        spec.source = n.name.empty() ? std::string("ai:attack") : ("ai:" + n.name);
        m_gameplay->damage(self, tgt, spec);
        out = ai::BtStatus::Success;
        return true;
    }

    // ---- `face(arg)` ---- 转向黑板里的一个点（Running 一帧即成功）
    if (op == "face") {
        const ai::BtValue* v = bb.find(n.arg);
        if (!v || v->kind != ai::BtValueKind::Vec3 || !m_lastScene) {
            out = ai::BtStatus::Failure;
            return true;
        }
        ecs::TransformComponent* t =
            m_lastScene->world().get<ecs::TransformComponent>(self);
        if (!t) {
            out = ai::BtStatus::Failure;
            return true;
        }
        const float dx = v->x - t->position.x;
        const float dy = v->y - t->position.y;
        if (dx * dx + dy * dy > 1e-6f) t->rotation.z = std::atan2(dy, dx);
        out = ai::BtStatus::Success;
        return true;
    }

    return false;   // 不认识
}

// ---------------------------------------------------------------- 中断收尾

void AiRuntime::abort(ecs::Entity self, int nodeIndex, const ai::BtNode& n,
                      ai::Blackboard& bb) {
    (void)bb;
    // ⚠ 这一层必须真的把动作停下来。漏了它的症状是"敌人一边追击一边还保持着
    //   上一个动作的移动目标"，**不报错**（内核保证会调到这里）。
    if (n.op == "moveTo" || n.op == "stop") {
        if (m_nav && m_lastScene) m_nav->stop(*m_lastScene, self);
    }
    if (Agent* ag = find(self)) {
        auto it = ag->leaf.find(nodeIndex);
        if (it != ag->leaf.end()) {
            it->second.hasGoal = false;
            it->second.elapsed = 0.0f;
        }
    }
}

// ---------------------------------------------------------------- tick

void AiRuntime::tick(Scene& sc, float dt, uint64_t renderFrame) {
    m_lastScene = &sc;
    m_lastFrame = renderFrame;
    m_stats = AiStats{};

    // ⚠ 先把实体列表收齐再遍历：回调里会 `find()` 写 `m_agents`（新实体
    //   第一次 tick 时插入），边遍历边插入 unordered_map 会让迭代器失效。
    std::vector<ecs::Entity> ents;
    sc.world().each<ecs::BehaviorTreeComponent>(
        [&](ecs::Entity e, ecs::BehaviorTreeComponent&) { ents.push_back(e); });

    for (const ecs::Entity e : ents) {
        ecs::BehaviorTreeComponent* c = sc.world().get<ecs::BehaviorTreeComponent>(e);
        if (!c || !c->enabled || c->treePath.empty()) continue;
        ++m_stats.agents;

        Agent& ag = m_agents[e.id];
        if (ag.treePath != c->treePath) {
            // 换了树 → 运行态整份作废（节点下标换了之后，沿用的冷却会挂到
            // 别的节点上）。
            ag = Agent{};
            ag.treePath = c->treePath;
        }
        auto tit = m_trees.find(c->treePath);
        if (tit == m_trees.end()) {
            // 资产没加载：报一次错，不静默（静默的症状是"敌人站着不动，
            // 日志一行都没有"）。
            if (!c->treeLoaded || c->lastError.empty()) {
                c->lastError = "behavior tree not loaded: " + c->treePath;
                VK_LOG_WARN("AI-AGENT entity=%u path=%s status=not-loaded",
                            static_cast<unsigned>(e.id), c->treePath.c_str());
            }
            c->treeLoaded = false;
            continue;
        }
        c->treeLoaded = true;
        ag.tree = tit->second;
        ag.loaded = true;

        // 黑板：组件 → 运行时（每帧同步一次，组件是权威的存档形态）。
        loadBlackboard(*c, ag.bb);

        // ---- 感知（按 senseInterval 节流）----
        c->senseTimer += dt > 0.0f ? dt : 0.0f;
        c->senseClock = ag.sense.clock;
        if (c->senseInterval <= 0.0f || c->senseTimer >= c->senseInterval) {
            runSense(sc, e, *c, ag, c->senseTimer);
            c->senseTimer = 0.0f;
        }

        // ---- 行为树 ----
        ai::BtOps ops;
        ops.user = this;
        ops.condition = [](void* user, int idx, const ai::BtNode& n, const ai::Blackboard& bb,
                           ai::BtStatus& out) {
            AiRuntime* self = static_cast<AiRuntime*>(user);
            return self->condition(self->m_currentSelf, idx, n, bb, out);
        };
        ops.action = [](void* user, int idx, const ai::BtNode& n, ai::Blackboard& bb, float dt,
                       ai::BtStatus& out) {
            AiRuntime* self = static_cast<AiRuntime*>(user);
            return self->action(self->m_currentSelf, idx, n, bb, dt, out);
        };
        ops.abort = [](void* user, int idx, const ai::BtNode& n, ai::Blackboard& bb) {
            AiRuntime* self = static_cast<AiRuntime*>(user);
            self->abort(self->m_currentSelf, idx, n, bb);
        };

        m_currentSelf = e;
        ag.lastStatus = ai::btTick(*ag.tree, ag.state, ag.bb, ops, dt);
        ++ag.state.ticks;
        ++m_stats.ticked;

        // 黑板写回组件（记忆要能存档）。
        storeBlackboard(ag.bb, *c);
        c->lastStatus = static_cast<int>(ag.lastStatus);
        c->ticks = ag.state.ticks;
        c->senseClock = ag.sense.clock;
    }
}

void AiRuntime::abortAll(Scene& sc) {
    m_lastScene = &sc;
    for (auto& kv : m_agents) {
        Agent& ag = kv.second;
        if (!ag.tree) continue;
        ai::BtOps ops;
        ops.user = this;
        ops.abort = [](void* user, int idx, const ai::BtNode& n, ai::Blackboard& bb) {
            AiRuntime* self = static_cast<AiRuntime*>(user);
            self->abort(self->m_currentSelf, idx, n, bb);
        };
        // `abortAll` 没有"当前实体"上下文 —— 每个 Agent 自己就是实体。
        m_currentSelf.id = kv.first;
        ai::btAbortAll(*ag.tree, ag.state, ag.bb, ops);
    }
}

} // namespace scene
