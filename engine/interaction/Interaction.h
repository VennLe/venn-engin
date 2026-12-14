#pragma once
// ============================================================
// interaction/Interaction —— 交互的**纯数据 + 纯函数**（P0-4，2026-12-14）
//
// ------------------------------------------------------------
// 为什么需要这一层
// ------------------------------------------------------------
// 引擎的零件很齐（脚本动词 100+ / 触发体 / 角色控制器 / 旗标 / 存档），
// 但"谁在什么时候碰到了什么 → 能不能 → 做什么 → 记在哪"这条链**只有
// "做什么"那一段是通的**：事件要靠距离轮询（`on trigger` 在编辑器里
// 永远不触发，见 docs/interaction_layer_2026-12-14.md §1.2），条件散在
// 脚本的 `if` 里，状态有三套存盘规则。本模块把另外三段补齐，且**不做
// 任何 ECS / 物理 / Vulkan / 脚本依赖** —— `--selftest interaction` 秒级跑完。
//
// ------------------------------------------------------------
// 为什么检测**不走物理**（与 P0-3 判定框同一条理由）
// ------------------------------------------------------------
//   1. 编辑器 Play **没有** `ContactTracker`（全仓只在 runtime/），于是
//      `on trigger` / `on collide` / `on exit` 在编辑器里永远不触发 ——
//      "在编辑器里做游戏"这条迭代回路直接没了。
//   2. 角色（`CharacterControllerComponent`）**不在物理世界里**，而交互
//      恰恰发生在角色与物体之间。
//   3. 确定性：纯几何 + 按实体 id 排序 = 同一场景跑两遍逐位相同。
//
// 代价：**形状只有球与胶囊**（直接复用 `gameplay::HitShapeWorld` 与
// `hitShapesOverlap`，零新增几何代码）。盒形交互区请用"竖直胶囊 + 半径"
// 表达 —— 门前的交互区、拾取物、传送点都是这个形状。
//
// ------------------------------------------------------------
// 四个"错了也不报错"的地方（都在各自实现处再写一遍）
// ------------------------------------------------------------
// 1) **占用表必须排序 + 去重**。不排序的话"上一帧在里、这一帧也在里"
//    会因为遍历顺序变化被误判成 Exit + Enter —— 症状是"站在门里，门
//    反复开关"。
// 2) **条件缺上下文 = false，不是 true**。`flag` 回调没装时若返回 true，
//    "没拿到钥匙也能开门"；而日志一行都没有。
// 3) **规则按声明顺序取第一条命中**。多条同时命中时"取哪条"必须是
//    确定的，否则同一场景两次跑出不同结果。
// 4) **tween 的 `seconds <= 0` = 立刻到位**，不是"永远不动"。零时长
//    tween 是合法配置（"瞬移"），把它当成"没配"会让门永远关着。
// ============================================================

#include "gameplay/Realtime.h"

#include <glm/glm.hpp>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <set>
#include <string>
#include <vector>

namespace interaction {

// ---------------------------------------------------------------- 体积

enum class VolumeShape : int {
    Sphere = 0,
    Capsule = 1,   // 沿本地 Z 的胶囊（中心 ± Z·halfHeight）
};

const char* volumeShapeName(VolumeShape s);
bool parseVolumeShape(const std::string& s, VolumeShape& out);

// 交互体积的规格（纯数据）。挂在实体上的 `ecs::InteractableComponent` 里。
struct VolumeSpec {
    VolumeShape shape = VolumeShape::Capsule;
    float radius = 1.6f;
    // 胶囊沿**本地 Z** 的半高（球忽略）。两端点 = 中心 ± Z·halfHeight。
    float halfHeight = 0.9f;
    // 相对实体的**本地偏移**（世界 = 实体世界矩阵 × offset）。
    // ⚠ 必须过完整的实体世界矩阵（含旋转与缩放），否则"门转了 90 度，
    //   交互区没跟着转"—— 症状是"从正面走近没反应，从侧面走近反而能开"。
    glm::vec3 offset{0.0f, 0.0f, 0.0f};
    bool enabled = true;
};

// 世界空间里的形状。**球是 `a == b` 的退化胶囊** —— 与判定框同一口径。
using VolumeWorld = gameplay::HitShapeWorld;

// 由规格 + 实体世界矩阵算出世界形状。
//
// ⚠ 缩放：`radius` / `halfHeight` 是**本地尺寸**，会被世界缩放放大
//   （与 `hitShapeFromSpec` 同一规则：取三列长度的平均）。
VolumeWorld volumeFromSpec(const VolumeSpec& spec, const glm::mat4& ownerWorld);

// 两个形状是否重叠。⚠ 内部平方比较、不开 sqrt；NaN 形状**永不重叠**
//   （一个坏矩阵不该让交互区"吸"住全场）。
bool volumesOverlap(const VolumeWorld& a, const VolumeWorld& b);

// ---------------------------------------------------------------- 占用差分

// 规范化一张占用表：**升序 + 去重**。差分前两边都必须过这一道。
void normalizeIds(std::vector<std::uint32_t>& ids);

// 上一帧与这一帧的占用表之差（两边必须已规范化）。
struct OccupancyDiff {
    std::vector<std::uint32_t> entered;   // 这一帧新进来的
    std::vector<std::uint32_t> exited;    // 这一帧出去的
};

OccupancyDiff diffOccupancy(const std::vector<std::uint32_t>& prev,
                            const std::vector<std::uint32_t>& cur);

// ---------------------------------------------------------------- 条件

enum class CondKind : int {
    Flag = 0,    // 全局旗标（`GameFlags`）
    State = 1,   // 交互体自己当前的状态名
    Attr = 2,    // 交互者的玩法属性（`GameplayRuntime::attr`）
};

const char* condKindName(CondKind k);
bool parseCondKind(const std::string& s, CondKind& out);

struct Condition {
    CondKind kind = CondKind::Flag;
    std::string key;        // 旗标名 / 状态名 / 属性名
    // 比较符：`>=` `<=` `>` `<` `==` `!=`。空 = `>=`（"非零即真"）。
    std::string op;
    double value = 1.0;
};

// 求值上下文。**回调为空 = 该条件恒 false**（见文件头第 2 条）。
struct ConditionContext {
    std::function<double(const std::string&)> flag;
    std::function<bool(const std::string&, double*)> attr;
    std::string state;      // 交互体当前状态
};

bool evalCondition(const Condition& c, const ConditionContext& ctx);
// 全部成立才为真（空列表 = 无条件成立）。
bool evalConditions(const std::vector<Condition>& cs, const ConditionContext& ctx);

// ---------------------------------------------------------------- 动作

enum class TweenChannel : int { Pos = 0, Rot = 1, Scale = 2 };

const char* tweenChannelName(TweenChannel c);
bool parseTweenChannel(const std::string& s, TweenChannel& out);

enum class Ease : int {
    Linear = 0,
    InQuad = 1,
    OutQuad = 2,
    InOutQuad = 3,
    OutCubic = 4,
    InOutCubic = 5,
};

const char* easeName(Ease e);
bool parseEase(const std::string& s, Ease& out);

// 缓动曲线。`t` 夹到 [0,1]；`Linear` 恒等。
float easeValue(Ease e, float t);

enum class ActionKind : int {
    Tween = 0,     // 补间实体的**局部**变换（pos / rot / scale）
    SetFlag = 1,   // 写全局旗标
    Emit = 2,      // 广播具名事件（事件总线）
    Call = 3,      // 调脚本具名钩子 `on call <name>`（逃生舱）
};

const char* actionKindName(ActionKind k);
bool parseActionKind(const std::string& s, ActionKind& out);

struct Action {
    ActionKind kind = ActionKind::Tween;

    // ---- Tween ----
    TweenChannel channel = TweenChannel::Rot;
    // 目标值。⚠ 旋转是**度**（"门转 -90 度"比 -1.5708 好写，与 `.vks`
    //   的 `setRot` 同一口径）；位置 / 缩放是**局部空间**的绝对值。
    glm::vec3 to{0.0f, 0.0f, 0.0f};
    float seconds = 0.3f;
    Ease ease = Ease::OutCubic;

    // ---- SetFlag ----
    std::string key;
    double value = 1.0;

    // ---- Emit / Call ----
    std::string name;       // 事件名 / 钩子名
    std::string target;     // Call 的目标实体名（空 = 交互体自己）
};

// ---------------------------------------------------------------- 规则

enum class EventKind : int {
    Enter = 0,      // 有角色进了体积
    Exit = 1,       // 有角色离开了体积
    Interact = 2,   // 按键交互（或 autoTrigger 的进入）
    Event = 3,      // 收到具名事件（事件总线）
};

const char* eventKindName(EventKind k);
bool parseEventKind(const std::string& s, EventKind& out);

struct Rule {
    EventKind on = EventKind::Interact;
    // `on == Event` 时的事件名。
    std::string eventName;
    // 状态机：当前状态（空 = 任意状态都算）与目标状态（空 = 不换状态）。
    std::string from;
    std::string to;
    std::vector<Condition> conditions;
    std::vector<Action> actions;
    // 逃生舱：命中后调交互体自己脚本的 `on call <name>`。空 = 不调。
    std::string callHook;
};

// 按声明顺序找**第一条**命中的规则；没有命中返回 -1。
int matchRule(const std::vector<Rule>& rules, EventKind on, const std::string& eventName,
              const std::string& state, const ConditionContext& ctx);

// ---------------------------------------------------------------- 状态机校验（P1-1）
//
// 规则表是**数据**，写错了不会有任何编译期或运行期报错 —— 症状统一是
// "我配了规则，怎么没反应"，而作者会去查旗标、查按键、查实体。
// 这一层在**加载期**把能静态看出来的死规则挑出来（与 P0-2 行为树
// "叶子打错字在加载期标红"同一条纪律），纯函数、不碰 ECS，编辑器面板
// 与桥层共用同一份。
//
// ⚠ 只做**一层可达性**：某个 `to` 是由一条自己就不可达的规则产生的，
//   依赖它的 `from` 不会被判成死规则（那需要不动点迭代，而"一层"已经
//   覆盖了 95% 的手误：状态名拼错 / 忘了配初始 state）。
enum class RuleIssueCode : int {
    // `from` 既不是初始状态、也不是任何规则的 `to` → 这条规则**永不命中**。
    DeadFrom = 0,
    // `on == Event` 但事件名为空 → 永不命中（`emit("")` 会被总线直接丢掉）。
    EmptyEventName,
    // `emit` / `call` 动作没有名字 → 动作存在但什么都不做。
    EmptyActionName,
    // 条件的比较符不认识 → 条件恒 false（`evalCondition` 对未知符返回 false）。
    //   状态条件只认 `==` / `!=`，写成 `>=` 会**静默退化成 `==`**。
    UnknownCondOp,
    // 与前面某条规则**完全同键且条件逐字相同** → 永远被第一条挡住。
    Shadowed,
    // 没有 `to`、没有动作、没有 `callHook` → 命中了什么都不发生。
    NoEffect,
};

const char* ruleIssueCodeName(RuleIssueCode c);

struct RuleIssue {
    RuleIssueCode code = RuleIssueCode::NoEffect;
    int rule = -1;          // 规则下标
    // ⚠ **不能有空格**（全仓自检 / 日志解析的硬约定：`(\S*)`）。
    std::string detail;
};

// 返回值按 (规则下标, 检出顺序) 排列；空 = 这张表没问题。
std::vector<RuleIssue> validateRules(const std::vector<Rule>& rules,
                                     const std::string& initialState);

// ---------------------------------------------------------------- 断链检测（P1-2）
//
// `validateRules` 只看**一张表内部**自洽；这一层查**跨实体**的引用：
// 规则里写的名字在场景里到底存不存在。症状与 P1-1 同源（"我配了规则，
// 怎么没反应"），但作者会去看完全不同的地方 —— 所以两类必须分开报。
//
// ⚠⚠ **只有"有权威来源"的名字才查**。这一条是这一层的设计核心，
//   比"查得全"重要得多：
//
//   · **查** 实体名 —— 场景里有一份完整的实体表（`NameComponent`），
//     写错就是写错，没有第二种解释。
//   · **查** 具名钩子 —— `ScriptProgram::hooks()` 是编译产物，权威。
//     ⚠ 但脚本**没编译成功 / 还没加载**时它不权威 → 那是 `unknown`，
//     **不是** issue（见 `LinkContext::hookOnEntity` 的 `known` 出参）。
//     把"脚本没编译好"报成"钩子不存在"会逼作者去改本来正确的规则。
//   · **查** 事件名 —— 事件总线的收发两端都在场景里（`emit` 动作 /
//     `on event` 规则），全场景没有任何 `emit` 的事件是**确定**的悬空。
//   · **不查** 旗标 —— `GameFlags` 是**运行时动态表**，"未设过 = 0"
//     是它的正确语义（见 `scene/GameFlags.h` 文件头）。没有任何声明表
//     可比对，查它必然把"第 3 章才设的旗标"误报成断链。
//   · **不查** 提示键（`promptKey`）—— i18n 词典的键是**英文原文**，
//     而提示键写的是 `ui.prompt.door` 这种 id，两者不是同一张表。
//   · **不查** `inputAction` —— `InputMap` 的动作可以在运行时重绑定、
//     也可能由宿主在启动时 `defineAction`；而且编辑器与运行时不是同一份
//     InputMap（见 P0-5）。查它会在"动作存在但这个宿主没定义"时误报。
//
// ⚠ 与 P1-1 同一条纪律：**只在加载期成立**（`reset()` 后首帧跑一次）。
//   跑起来之后状态已经变了，那时再查会把已经用过的名字当成"没被引用"。

enum class LinkIssueCode : int {
    // `call` 动作的 `target` 在场景里找不到这个实体名。
    MissingTarget = 0,
    // `call` 动作的 `name` 在**目标实体**的脚本里没有对应的 `on call`。
    MissingHook,
    // 规则的 `callHook` 在**自己**的脚本里没有对应的 `on call`。
    MissingSelfHook,
    // `on event <name>` 的事件名，全场景没有任何地方 `emit` 它。
    // ⚠ 只在"场景里确实有别的交互体"时才算悬空（一个 emit 都没配的场景
    //   说明作者还没开始连事件，报出来只是噪音）。
    OrphanEvent,
};

const char* linkIssueCodeName(LinkIssueCode c);

struct LinkIssue {
    LinkIssueCode code = LinkIssueCode::MissingTarget;
    int rule = -1;          // 规则下标
    // ⚠ **不能有空格**（全仓自检 / 日志解析的硬约定：`(\S*)`）。
    std::string detail;
};

// 名字"存不存在"的查询表。**全部可以是空的** —— 空 = 这一类查不了，
// **不报**（与"条件缺上下文 = false"刻意相反：那边缺了要失败，
// 这边缺了要闭嘴。误报比漏报更糟）。
struct LinkContext {
    // 目标实体名 → 这个实体上有没有叫 `name` 的 `on call` 钩子。
    //   返回 false 且 `*known == false` = **脚本没编译 / 没加载，查不了**
    //   → 跳过这一条，不报 issue。
    std::function<bool(const std::string& entity, const std::string& hook, bool* known)>
        hookOnEntity;
    // 场景里有没有叫这个名字的实体。
    std::function<bool(const std::string&)> entityExists;
    // 全场景**被 emit 过**的事件名（规则动作的 `emit` + 脚本的 `emitEvent`）。
    // 空集合 + `eventBusKnown == false` = 查不了。
    std::set<std::string> emittedEvents;
    // 场景里有没有**任何** `emit` 动作 / `on event` 规则（决定 OrphanEvent
    // 报不报：完全没有事件系统的场景不该被噪音淹没）。
    bool eventBusKnown = false;
};

// 返回值按 (规则下标, 检出顺序) 排列；空 = 没有断链（或都查不了）。
std::vector<LinkIssue> validateLinks(const std::vector<Rule>& rules,
                                     const LinkContext& ctx);

// ---------------------------------------------------------------- tween 运行态

// 一次补间的运行态。**不存盘**（与 `HitRuntime` / `ai::BtState` 同一条纪律）：
// "门开到一半"不是内容，读档后门要么全开要么全关。
struct TweenRuntime {
    bool active = false;
    TweenChannel channel = TweenChannel::Rot;
    glm::vec3 from{0.0f, 0.0f, 0.0f};
    glm::vec3 to{0.0f, 0.0f, 0.0f};
    float seconds = 0.0f;
    float elapsed = 0.0f;
    Ease ease = Ease::OutCubic;

    void reset() {
        active = false;
        elapsed = 0.0f;
    }
};

// 开始一次补间。`seconds <= 0` = 立刻到位（`out` 直接给 `to`，`active=false`）。
void tweenBegin(TweenRuntime& t, TweenChannel ch, const glm::vec3& from,
                const glm::vec3& to, float seconds, Ease ease);

// 推进。返回 **仍在跑** 吗；`out` 拿到这一帧的值（`active == false` 时是终值）。
bool tweenAdvance(TweenRuntime& t, float dt, glm::vec3* out);

// 进度 0..1（未激活 = 1）。
float tweenProgress(const TweenRuntime& t);

// ---------------------------------------------------------------- 自检

// V 体积几何 / D 占用差分 / C 条件 / R 规则 / T tween。
// 通过条数从 `passOut` 并回 `INTERACTION-TOTAL`，失败数作为返回值。
int runInteractionSelfTest(int* passOut = nullptr);

} // namespace interaction
