#pragma once
// ============================================================
// scene/AiRuntime —— 世界 ↔ 行为树的桥（P0-2，2026-12-14）
//
// ------------------------------------------------------------
// 它只做三件事，一件都不多
// ------------------------------------------------------------
//   ① 遍历带 `BehaviorTreeComponent` 的实体，按 `senseInterval` 跑感知，
//      把结果写进黑板（缓存，条件节点只读黑板）；
//   ② 调 `ai::btTick`（纯函数内核）；
//   ③ 把动作节点的结果落到 `NavAgentComponent` / 脚本 / 伤害。
//
// 为什么住在 `scene/`：`ai/` 那一层是纯数据 + 纯函数（不认识 ecs、不认识
// nav、不认识 physics），所以 `--selftest ai` 才能在没有任何场景/设备时
// 跑完。分层上 `scene → ai` 单向，`ai → ecs` 不存在。
//
// ------------------------------------------------------------
// `NavSystem` 一行都不用改
// ------------------------------------------------------------
// 它的头注释已经声明「它**不**做决策」。行为树只做一件事：**决定 `goal`
// 什么时候变成什么**。
//
// ⚠ 但"改 goal"有个坑：`NavAgentComponent::repathInterval` 的注释写明它是
//   **防抖**（目标每帧微动时不设下限会每帧跑一次 A*）。追击节点如果每帧把
//   `goal` 设成玩家位置，这个防抖就白设了。所以本桥层的 `moveTo` 动作
//   **只在目标移动超过阈值时才改 goal**（阈值是动作节点的参数 `a`）。

#include "ai/BehaviorTree.h"
#include "ai/Perception.h"
#include "ecs/Entity.h"

#include <glm/glm.hpp>

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace ecs {
struct BehaviorTreeComponent;
}
namespace gameplay {
class RandomStreams;
}
namespace nav {
class NavSystem;
}
namespace physics {
class PhysicsWorld;
}
namespace scene {
class Scene;
class GameplayRuntime;
}
namespace vks {
class ScriptRuntime;
}

namespace scene {

// 一次 AI tick 的统计（遥测 / 自动化判据）。
struct AiStats {
    int agents = 0;        // 带行为树组件的实体数
    int ticked = 0;        // 这一帧真的 tick 了树的
    int sensed = 0;        // 这一帧跑了感知的
    int visible = 0;       // 这一帧看得见目标的
    int unknownOps = 0;    // 遇到不认识的动作 / 条件（必须打日志，见实现）
    int scriptCalls = 0;   // 这一帧调了具名钩子的
    uint64_t navRequests = 0;   // 累计改过几次 goal（防抖判据）
};

class AiRuntime {
public:
    // 可选依赖。全部可空 —— 自检 / 无头运行时一个都不填也能跑（空 = 对应
    // 动作静默无效，**不是**崩溃，与 `ScriptServices` 同一条纪律）。
    void setNav(nav::NavSystem* n) { m_nav = n; }
    void setPhysics(const physics::PhysicsWorld* p) { m_physics = p; }
    void setScripts(vks::ScriptRuntime* s) { m_scripts = s; }
    void setGameplay(GameplayRuntime* g) { m_gameplay = g; }
    void setRandom(gameplay::RandomStreams* r) { m_random = r; }

    const AiStats& stats() const { return m_stats; }

    // 加载 / 换树。资产由宿主解析后把文本喂进来（本层不碰 AssetManager，
    // 与 `NavSerialize` 同一个理由：自检要能在没有设备时跑）。
    // 失败返回 false 并写 `err`。
    bool loadTree(const std::string& path, const std::string& jsonText, std::string* err);

    // 某棵树的加载状态（面板显示）。
    bool treeLoaded(const std::string& path) const;

    // 唯一的 tick。`dt <= 0` 时**只**跑感知缓存与树的"零时间"tick
    // （冷却 / 超时不前进），与 `NavSystem::tick` 的 `dt<=0 直接返回` 不同：
    // AI 在暂停时仍要能"想"（否则恢复瞬间所有敌人同时动）。
    void tick(Scene& sc, float dt, uint64_t renderFrame);

    // 强制中断所有正在 Running 的动作（离场 / 换场景 / Stop）。
    void abortAll(Scene& sc);

    // 清掉所有运行态（换场景 / 重开）。
    void reset();

    // 某个实体当前的黑板快照（面板 / 调试用）。找不到返回空黑板。
    ai::Blackboard blackboardOf(ecs::Entity e) const;

    // 某个实体上一次 tick 的根节点状态（面板高亮）。
    ai::BtStatus lastStatusOf(ecs::Entity e) const;

private:
    struct Agent {
        std::string treePath;
        std::shared_ptr<const ai::BtTree> tree;
        ai::BtState state;
        ai::Blackboard bb;
        ai::PerceptionState sense;
        ai::PerceptionResult lastSense;
        ai::BtStatus lastStatus = ai::BtStatus::Failure;
        // 每个叶子动作的跨帧私有数据（按 nodeIndex 存）。
        // 内核不给它位置 —— 资产节点与运行态必须分开。
        struct LeafData {
            bool hasGoal = false;      // 上次设的 goal（防抖阈值判据）
            glm::vec3 goal{0.0f};
            float elapsed = 0.0f;
        };
        std::unordered_map<int, LeafData> leaf;
        bool loaded = false;
    };

    Agent* find(ecs::Entity e);
    const Agent* find(ecs::Entity e) const;

    // 组件 ↔ 黑板（组件用 map 存，ai::Blackboard 用有序 vector）。
    static void loadBlackboard(const ecs::BehaviorTreeComponent& c, ai::Blackboard& bb);
    static void storeBlackboard(const ai::Blackboard& bb, ecs::BehaviorTreeComponent& c);

    // op 表
    bool condition(ecs::Entity self, int nodeIndex, const ai::BtNode& n,
                   const ai::Blackboard& bb, ai::BtStatus& out);
    bool action(ecs::Entity self, int nodeIndex, const ai::BtNode& n, ai::Blackboard& bb,
                float dt, ai::BtStatus& out);
    void abort(ecs::Entity self, int nodeIndex, const ai::BtNode& n, ai::Blackboard& bb);

    void runSense(Scene& sc, ecs::Entity self, ecs::BehaviorTreeComponent& c, Agent& ag,
                  float dt);

    nav::NavSystem* m_nav = nullptr;
    const physics::PhysicsWorld* m_physics = nullptr;
    vks::ScriptRuntime* m_scripts = nullptr;
    GameplayRuntime* m_gameplay = nullptr;
    gameplay::RandomStreams* m_random = nullptr;

    // 资产表：路径 → 树。同一份树被多个实体共享（与脚本"编译产物按路径
    // 共享"同一条）。
    std::unordered_map<std::string, std::shared_ptr<const ai::BtTree>> m_trees;
    std::unordered_map<uint32_t, Agent> m_agents;   // 按 entity id
    AiStats m_stats;

    // op 回调是**无捕获的函数指针**（`ai::BtOps` 要能被内核直接调），
    // 所以"当前是哪个实体"与"当前场景"走成员而不是 lambda 捕获。
    Scene* m_lastScene = nullptr;
    uint64_t m_lastFrame = 0;
    ecs::Entity m_currentSelf{};
};

} // namespace scene
