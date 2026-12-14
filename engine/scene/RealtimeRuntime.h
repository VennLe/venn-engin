#pragma once
// ============================================================
// scene/RealtimeRuntime —— 世界 ↔ 实时玩法的桥（P0-3，2026-12-14）
//
// 它只做三件事：
//   ① 每帧推进**冷却**（`gameplay::CooldownSet`）；
//   ② 把秒级状态寿命交给 `GameplayRuntime::tickTime(dt)`（数值仍归它管）；
//   ③ 每帧做**判定框重叠**并结算伤害 —— 伤害一律走
//      `GameplayRuntime::damage()`，护甲 / 易伤 / 护盾 / 明细不许另写一套。
//
// 为什么住在 `scene/`：要遍历 `ecs::World` 与 `scene::Scene`（世界矩阵），
// 而 `gameplay/` 那一层是纯数据 + 纯函数。分层 `scene → gameplay` 单向。
//
// ------------------------------------------------------------
// 为什么判定框**不用物理**（`PhysicsWorld::overlapSphere`）
// ------------------------------------------------------------
// 方案文档 §4.2 写的是用 `overlapSphere` 做重叠判定。实现时改成**纯几何**
// （球 / 胶囊，最近距离平方比较），理由是三条硬事实：
//
//   1. **角色不在物理世界里**。`ScenePhysics::buildSceneWorld` 只给
//      `RigidBodyComponent` / `TriggerComponent` / `solid CollisionComponent`
//      建体 —— `CharacterControllerComponent` **一个体都不建**（角色是
//      `moveCharacter` 推着一根胶囊走）。而受击体恰恰挂在角色身上：
//      用物理 overlap 会**打不到任何一个角色**，且不报错。
//   2. **编辑器 Play 的物理绑定只在 Play 态存在**（`AiRuntime` 已经踩过
//      `setPhysics(nullptr)`），判定框不该继承这个生命周期。
//   3. **确定性**：物理 broadphase 的遍历顺序不保证稳定，而伤害结算要消耗
//      `streams().gameplay` 的随机（暴击）。顺序一飘，同一场景两次跑出不同
//      结果。纯几何 + 按实体 id 排序是逐位可复现的。
//
// 代价：形状只有球与胶囊（没有任意凸体 / 网格）。动作游戏的判定框 95% 是
// 这两种 —— 凸体判定框留给"刀光"那一轮，需要先解决"跟随骨骼"的问题。
//
// ------------------------------------------------------------
// 三个"错了也不报错"的地方
// ------------------------------------------------------------
// 1) **先判定、再推进 `elapsed`**。反过来的话脚本激活判定框的那一帧不生效，
//    症状是"挥刀永远慢一帧"（与 AI tick 排在 nav 之前是同一条理由）。
// 2) **去重记录必须在伤害结算之后**。先记后结算的话，一个"没有玩法组件的
//    受击体"会把目标永久记进本次激活的去重表 —— 唯一的例外是
//    `noGameplay` 那条路（它**故意**记：配置错误不会在一次挥砍内被修好，
//    不记的话每帧报一行会把日志淹掉，实测一次激活刷了 390 行）。
// 3) **无敌帧不记去重**。记了的话"目标在挥砍期间进了无敌帧"会导致这一刀
//    整段失效 —— 症状是"明明砍中了不掉血"。
// ============================================================

#include "ecs/Entity.h"
#include "gameplay/Realtime.h"

#include <cstdint>
#include <string>
#include <vector>

namespace ecs {
struct RealtimeComponent;
struct HurtboxComponent;
} // namespace ecs

namespace scene {

class Scene;
class GameplayRuntime;

struct RealtimeStats {
    // ---- 每帧值（**不能当判据**：遥测 1 秒才打一行，采到的是任意一帧）----
    int units = 0;          // 带 RealtimeComponent 的实体数
    int ticked = 0;         // 本帧推进了几个单位
    int cooldownsDone = 0;  // 本帧转好的冷却条数
    int activeHits = 0;     // 本帧开着窗的判定框数
    int overlaps = 0;       // 本帧几何重叠的（判定框, 受击体）对
    int hits = 0;           // 本帧**真正结算了伤害**的次数
    int skippedInvuln = 0;  // 因无敌帧跳过
    int skippedDedupe = 0;  // 因去重跳过
    int noGameplay = 0;     // 重叠了但目标没有玩法组件（**必须可见**）
    int expired = 0;        // 本帧自己到期的判定框数

    // ---- 窗口累计（判据读这一组）----
    std::uint64_t winTicks = 0;
    std::uint64_t winCooldowns = 0;
    std::uint64_t winOverlaps = 0;
    std::uint64_t winHits = 0;
    std::uint64_t winNoGameplay = 0;
    std::uint64_t winInvuln = 0;
};

class RealtimeRuntime {
public:
    static constexpr const char* kLogPrefix = "RT-";

    void attach(Scene* s) { m_scene = s; }
    bool ready() const { return m_scene != nullptr; }
    Scene* scene() { return m_scene; }

    // 数值与阵营归 `GameplayRuntime`（伤害结算、敌我判定都走它）。
    // ⚠ 没接它 = 判定框照样算重叠但**不结算伤害**，并计入 `noGameplay`。
    void setGameplay(GameplayRuntime* g) { m_gameplay = g; }

    // 清运行态（换场景 / 进 Play / Stop）。
    // ⚠ 不清组件里的冷却与判定框规格 —— 那是内容与进度，由场景文件管。
    void reset();

    // 每帧推进。**必须排在脚本之后**（脚本调的 `hitStart` 要在这一帧生效）
    // 且**物理之后**（用这一帧的最终位置判定）。
    void tick(float dt);

    // ---- 冷却 ----
    // 返回 false = 实体没有 `RealtimeComponent`（或 id 为空）。
    bool cooldownStart(ecs::Entity e, const std::string& id, float seconds);
    bool cooldownReady(ecs::Entity e, const std::string& id) const;
    float cooldownLeft(ecs::Entity e, const std::string& id) const;
    // 总时长（读条用）。⚠ 见 `ScriptEngine.cpp` 的 `Builtin::CooldownTotal`。
    float cooldownTotal(ecs::Entity e, const std::string& id) const;
    bool cooldownHas(ecs::Entity e, const std::string& id) const;
    std::string cooldownLine(ecs::Entity e) const;

    // ---- 判定框 ----
    // 激活 / 停止一个判定框（按 id 找）。`id` 查不到 → false。
    // ⚠ 同名判定框有多个时激活**第一个**并打一行 WARN —— 静默只激活一个
    //   会让"我配了两个同名刀光"变成一个永远不出现的 bug。
    bool hitStart(ecs::Entity e, const std::string& id);
    bool hitStop(ecs::Entity e, const std::string& id);
    bool hitActive(ecs::Entity e, const std::string& id) const;
    // 本次激活累计命中几次（面板 / 判据）。
    int hitCount(ecs::Entity e, const std::string& id) const;
    std::string hitLine(ecs::Entity e) const;

    const RealtimeStats& stats() const { return m_stats; }
    std::string stateLine() const;

private:
    ecs::RealtimeComponent* comp(ecs::Entity e);
    const ecs::RealtimeComponent* comp(ecs::Entity e) const;
    // 保证 `hitRuntime` 与 `hitboxes` 下标对齐（组件可能是外部摆的 / 读档来的）。
    static void syncRuntime(ecs::RealtimeComponent& c);
    // 找 id 对应的下标（-1 = 没有）。
    static int findHitbox(const ecs::RealtimeComponent& c, const std::string& id);

    Scene* m_scene = nullptr;
    GameplayRuntime* m_gameplay = nullptr;
    RealtimeStats m_stats;
};

} // namespace scene
