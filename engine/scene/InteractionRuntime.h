#pragma once
// ============================================================
// scene/InteractionRuntime —— 世界 ↔ 交互的桥（P0-4，2026-12-14）
//
// 它只做四件事：
//   ① 每帧用**纯几何**算出"哪些角色在哪个交互体里"，并与上一帧**差分**
//      产出 Enter / Exit（不依赖物理世界，编辑器与运行时逐位一致）；
//   ② 按 `Interact` 输入（或 autoTrigger）产出 Interact 事件；
//   ③ 把事件交给规则（`interaction::matchRule`），执行动作
//      （tween / setFlag / emit / call）并推进状态；
//   ④ 把"玩家正站在门前"告诉宿主（提示 UI）。
//
// 为什么住在 `scene/`：要遍历 `ecs::World` 与 `scene::Scene`（世界矩阵），
// 而 `interaction/` 那一层是纯数据 + 纯函数。分层 `scene → interaction` 单向。
//
// ------------------------------------------------------------
// 为什么检测**不用物理**（与 `RealtimeRuntime` 判定框同一条理由）
// ------------------------------------------------------------
//   1. **编辑器 Play 没有 `ContactTracker`**（全仓只在 `runtime/`），于是
//      `on trigger` / `on collide` / `on exit` 在编辑器里永远不触发。
//   2. **角色不在物理世界里**（`CharacterControllerComponent` 一个体都不建）。
//   3. 确定性：纯几何 + 按实体 id 排序 = 同一场景跑两遍逐位相同。
//
// ------------------------------------------------------------
// 五个"错了也不报错"的地方
// ------------------------------------------------------------
// 1) **占用表写回前必须 `normalizeIds`**（升序 + 去重）。不做的症状是
//    "站在门里，门反复开关"。
// 2) **事件派发用队列，第二遍处理，且本遍 emit 的事件下一帧才派发**。
//    同步递归派发的症状是"拉杆 → 门 → 拉杆"互相触发把一帧跑成死循环。
// 3) **没有规则命中要计数并打日志**（`IA-NORULE`）。静默的症状是
//    "我配了交互，怎么没反应" —— 而作者会去查别的地方。
// 4) **tween 写的是 `TransformComponent` 的局部量**。实体有父节点时
//    这是"相对父节点"的值（门板挂在门轴下就是这个用法）；要世界坐标
//    请把交互体挂在根下。⚠ 物理体是否跟着走取决于它是不是运动学体
//    （静态体不跟）—— 见 docs/interaction_layer_2026-12-14.md §1.2 第 3/4 条。
// 5) **`m_scripts` 为空时 `call` 动作要报错**，不能静默成功。
// ============================================================

#include "ecs/Entity.h"
#include "interaction/Interaction.h"

#include <cstdint>
#include <functional>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace vks {
class ScriptRuntime;
}

namespace ecs {
struct InteractableComponent;
}

namespace scene {

class Scene;
class GameplayRuntime;

struct InteractionStats {
    // ---- 每帧值（**不能当判据**：遥测 1 秒才打一行，采到的是任意一帧）----
    int units = 0;       // 带 InteractableComponent 的实体数
    int actors = 0;      // 参与判定的角色数（带 CharacterControllerComponent）
    int overlaps = 0;    // 本帧几何重叠的（交互体, 角色）对
    int enters = 0;
    int exits = 0;
    int interacts = 0;
    int fired = 0;       // 本帧命中规则数
    int noRule = 0;      // 有事件但没有规则命中（**必须可见**）
    int tweens = 0;      // 本帧还在跑的补间数（规则动作的）
    int scriptTweens = 0;   // 本帧还在跑的**脚本**补间数（P1-1）
    int events = 0;      // 本帧派发的具名事件数

    // ---- 窗口累计（判据读这一组）----
    std::uint64_t winTicks = 0;
    std::uint64_t winEnters = 0;
    std::uint64_t winExits = 0;
    std::uint64_t winInteracts = 0;
    std::uint64_t winFired = 0;
    std::uint64_t winNoRule = 0;
    std::uint64_t winEvents = 0;
    std::uint64_t winScriptTweens = 0;   // 脚本发起的补间次数（P1-1）
    std::uint64_t winRuleIssues = 0;     // 加载期查出的死规则条数（P1-1）
    std::uint64_t winLinkIssues = 0;     // 加载期查出的断链条数（P1-2）
};

class InteractionRuntime {
public:
    static constexpr const char* kLogPrefix = "IA-";

    // 宿主能力。**全部可能是空的** —— 空 = 该能力在本宿主里不存在，
    // 依赖它的条件 / 动作**明确失败**（不静默成功）。
    using FlagGetFn = std::function<double(const std::string&)>;
    using FlagSetFn = std::function<bool(const std::string&, double)>;
    using PlayerFn = std::function<ecs::Entity()>;
    using InputFn = std::function<bool(const std::string&)>;
    using PromptFn = std::function<void(ecs::Entity, const std::string&)>;
    // 变换 → 刚体（P0-5）。宿主把 `act.syncBodyFromScene` 同一个 lambda 传进来：
    // tween 写完局部变换后**同一帧**把刚体摆过去 —— 否则"门板转开了，看不见的
    // 墙还在"（静态体没有任何东西会把它从场景同步回去）。空 = 不同步。
    using BodySyncFn = std::function<bool(ecs::Entity)>;

    void attach(Scene* s) { m_scene = s; }
    bool ready() const { return m_scene != nullptr; }
    Scene* scene() { return m_scene; }

    // 数值归 `GameplayRuntime`（`attr` 条件要算上状态加成，不能只读 base）。
    void setGameplay(GameplayRuntime* g) { m_gameplay = g; }
    void setScripts(vks::ScriptRuntime* s) { m_scripts = s; }
    void setFlagSink(FlagGetFn get, FlagSetFn set) {
        m_flagGet = std::move(get);
        m_flagSet = std::move(set);
    }
    void setPlayerSink(PlayerFn f) { m_player = std::move(f); }
    void setInputSink(InputFn f) { m_input = std::move(f); }
    void setPromptSink(PromptFn f) { m_prompt = std::move(f); }
    void setBodySink(BodySyncFn f) { m_bodySync = std::move(f); }

    // 清运行态（换场景 / 进 Play / Stop）。
    // ⚠ **不清组件里的状态与规则** —— 那是内容与进度，由场景文件管。
    void reset();

    // 每帧推进。**必须排在脚本之后**（脚本调的 `setInteractState` /
    // `emitEvent` 要在这一帧生效）且**物理 / 角色移动之后**（用这一帧的
    // 最终位置判定）。
    void tick(float dt);

    // ---- 脚本动词 ----
    // 返回 false = 实体没有 `InteractableComponent`。
    bool setState(ecs::Entity e, const std::string& state);
    std::string stateOf(ecs::Entity e) const;
    bool setEnabled(ecs::Entity e, bool on);
    bool isEnabled(ecs::Entity e) const;
    // 往事件总线丢一个具名事件（下一遍派发；见头文件第 2 条）。
    void emit(const std::string& name);

    // ---- 脚本内建 tween（P1-1，2026-12-14）----
    //
    // 脚本侧的 `tweenPos / tweenRot / tweenScale` 落到这里。**不要求实体有
    // `InteractableComponent`** —— 抽屉、升降台、相机推拉都不是交互体。
    //
    // ⚠ `channel` / `ease` 传的是**名字**（"pos" / "rot" / "scale" / "outCubic"），
    //   脚本层不认识 `interaction` 的枚举；认不出来就返回 false，由脚本层报错。
    // ⚠ **一个实体一个通道同一时刻只有一个 tween**：新来的顶掉旧的（脚本的
    //   和规则动作的都算）。两个 tween 同时写同一个通道时，列表里靠后的那个
    //   赢 —— 症状是"门一半开一半关、每帧来回抖"，而日志一行都没有。
    // ⚠ `seconds <= 0` = 立刻到位（与规则动作同一条纪律）。
    // 返回 false = 实体无效 / 没有变换 / 通道或缓动名不认识。
    bool tweenEntity(ecs::Entity e, const std::string& channel, const glm::vec3& to,
                     float seconds, const std::string& ease);
    // 停掉这个实体上**所有**补间（脚本的 + 规则动作的）。**停在当前值**，
    // 不跳到终值 —— "停"和"取消并回滚"是两件事。返回是否真的停掉了什么。
    bool stopTweens(ecs::Entity e);
    int activeScriptTweens() const { return static_cast<int>(m_scriptTweens.size()); }

    // ---- 加载期规则校验（P1-1）----
    //
    // 扫全场景交互体，逐条打 `IA-RULE-ISSUE`（按 entity/rule/code 去重）。
    // `reset()` 之后的第一帧会自动跑一次（两个宿主零改动），也可以手动调。
    // 返回查出的问题条数。
    int validateScene();

    // ---- 加载期断链校验（P1-2）----
    //
    // `validateScene` 只看**一张表内部**；这里查**跨实体**的引用：规则里写的
    // 实体名 / 钩子名 / 事件名在场景里到底存不存在。逐条打 `IA-LINK-ISSUE`
    // （按 entity/rule/code/detail 去重）+ 一行汇总 `IA-LINK-ISSUES`。
    // 与 `validateScene` 一样**只在加载期成立** → `reset()` 后首帧自动跑一次。
    //
    // ⚠ 三条"查不了就闭嘴"（误报比漏报更糟，作者会为消红去改本来正确的规则）：
    //   · 实体没有 `ScriptComponent` → 钩子**确定**不存在（照报）；
    //   · 脚本**没编译成功** → 钩子查不了（`known = false`，**不报**）；
    //   · 脚本里出现**动态** `emitEvent(变量)` → 事件名收集不全，整个
    //     "悬空事件"检查**全部关掉**（`eventBusKnown = false`）。
    // 返回查出的问题条数。
    int validateLinks();

    // 只查**一个**交互体的断链（面板按需调用；Inspector 与清单面板共用）。
    //
    // ⚠ 与 `validateLinks()` **同一条实现路径**（共用名字表与钩子查询），
    //   刻意不提供"面板自己攒一份"的入口 —— 两份跨实体名字解析必然漂移，
    //   而漂移的症状是"Inspector 说断了、清单说没断"这种最难查的错。
    // ⚠ 查不了（没有脚本运行时 / 脚本没编译 / 动态 emit）时返回**空**，
    //   不是"没问题"也不是"有问题" —— 面板据此不画红。
    std::vector<interaction::LinkIssue> validateLinksOf(ecs::Entity e);

    // 桥层汇总出来的名字表（面板 / 清单视图用；不持有实体，只存名字）。
    // ⚠ 每次 `validateLinks()` 重建 —— 它是**加载期快照**，不是实时状态。
    struct LinkTables {
        std::set<std::string> entityNames;      // 场景里所有实体名
        std::set<std::string> emittedEvents;    // 全场景会 emit 的事件名
        // 事件名 → emit 它的实体名（清单面板的"谁发什么"）
        std::vector<std::pair<std::string, std::string>> emitters;
        // 事件名 → 监听它的实体名（清单面板的"谁收什么"）
        std::vector<std::pair<std::string, std::string>> listeners;
        bool eventBusKnown = false;             // false = 有动态 emit，悬空检查已关
    };
    const LinkTables& linkTables() const { return m_links; }
    // 名字表是否还有效（`reset()` 之后为假 —— 面板要据此重建）。
    bool linkTablesBuilt() const { return m_linksBuilt; }

    const InteractionStats& stats() const { return m_stats; }
    std::string stateLine() const;

private:
    struct Actor {
        std::uint32_t id = 0;
        ecs::Entity entity{};
        interaction::VolumeWorld shape;
    };

    // 一条**脚本**发起的补间（规则动作的补间存在 `InteractableComponent::tweens`）。
    struct EntityTween {
        ecs::Entity e{};
        interaction::TweenRuntime t;
    };

    ecs::InteractableComponent* comp(ecs::Entity e);
    const ecs::InteractableComponent* comp(ecs::Entity e) const;

    // 产出并处理一个事件（Enter / Exit / Interact / Event）。
    void fire(ecs::Entity self, ecs::InteractableComponent& c,
              interaction::EventKind kind, const std::string& eventName,
              ecs::Entity actor);
    void applyRule(ecs::Entity self, ecs::InteractableComponent& c,
                   const interaction::Rule& r, ecs::Entity actor);
    // 第二遍：把队列里的具名事件派给所有匹配的交互体。
    void dispatchEvents(const std::vector<ecs::Entity>& order);
    // 顶掉同实体同通道的旧补间（保持"一个通道一个 tween"）。
    void cancelTweensOn(ecs::Entity e, interaction::TweenChannel ch);
    // 重建断链名字表（`validateLinks` / `validateLinksOf` 共用，见 .cpp）。
    void buildLinkTables();
    void warnOnce(const std::string& key, const char* fmt, ...);

    Scene* m_scene = nullptr;
    GameplayRuntime* m_gameplay = nullptr;
    vks::ScriptRuntime* m_scripts = nullptr;
    FlagGetFn m_flagGet;
    FlagSetFn m_flagSet;
    PlayerFn m_player;
    InputFn m_input;
    PromptFn m_prompt;
    BodySyncFn m_bodySync;

    InteractionStats m_stats;
    std::vector<std::string> m_pending;   // 本帧要派发的事件
    std::vector<std::string> m_next;      // 派发过程中新产生的（下一帧）
    std::vector<EntityTween> m_scriptTweens;   // 脚本发起的补间（P1-1）
    std::set<std::string> m_warned;       // 告警去重（不刷屏）
    bool m_validated = false;             // `reset()` 之后还没跑过加载期校验
    LinkTables m_links;                   // 断链校验汇总的名字表（P1-2）
    bool m_linksBuilt = false;            // 名字表已建（`validateLinksOf` 的前提）
    float m_dt = 0.0f;
    std::uint64_t m_frame = 0;
};

} // namespace scene
