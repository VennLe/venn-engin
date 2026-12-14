#pragma once
// ============================================================
// ai/BehaviorTree —— 行为树的纯数据 + 纯函数内核（P0-2）
//
// ------------------------------------------------------------
// 它补的是什么洞
// ------------------------------------------------------------
// `nav/NavSystem.h` 的头注释写着「它**不**做决策：打谁、什么时候去、去哪，
// 全部由脚本 / **行为树** / 关卡作者设的 `goal` 决定」。决策层一直空着，
// 于是敌人的行为只能靠脚本硬写 if/else —— 一旦要"巡逻 → 看见玩家 → 追击
// → 丢失 → 回岗"，脚本里就是一堆互相打结的标志位。
//
// ------------------------------------------------------------
// 分层（沿用本仓既有纪律）
// ------------------------------------------------------------
//   ai/BehaviorTree.{h,cpp}   纯数据 + 纯函数：节点 / 黑板 / 一次 tick
//                             **不碰 ECS / Vulkan / 脚本 / 物理**
//                             → `--selftest ai` 秒级跑完
//   ai/Perception.{h,cpp}     纯几何：视锥 / 距离 / 遮挡回调 / 记忆
//   scene/AiRuntime.{h,cpp}   桥：遍历带 BehaviorTreeComponent 的实体，
//                             调纯函数，把结果落到 NavAgent / 脚本 / 伤害
//
// 本层只认识"节点返回三态"，**不认识**什么是 nav、什么是脚本函数。
// 动作与条件一律是**名字 + 参数**，由桥层解析（`BtOp` 表）。这样内核
// 永远不需要因为"新增一个动作"而改动 —— 也不需要因为桥层没装而假装成功。
//
// ------------------------------------------------------------
// 三态（Running 是最容易被漏掉的一格）
// ------------------------------------------------------------
//   Success  这一刻做完了
//   Failure  这一刻做不成
//   Running  还在做，下一帧接着来
//
// ⚠ 没有 `Running` 的行为树只能做"一次性判断"，做不了持续动作（追击、
//   移动中、读条）。新手实现最常漏的就是它，症状是"敌人每帧都从巡逻点
//   重新起步，永远走不到玩家身边"，而日志里每个节点都是 Success。
//
// ------------------------------------------------------------
// 确定性纪律（与 nav 对齐）
// ------------------------------------------------------------
//   · 子节点一律**按下标**遍历，不看任何哈希顺序；
//   · 黑板是**有序**键值表（按 key 字典序），遍历顺序稳定；
//   · 内核里**没有随机**：要随机必须由桥层走 `gameplay::RandomStreams`
//     的对应流（与卡牌"表现层的随机不能碰牌序"是同一条纪律）；
//   · 同输入 → 同输出，逐位。自检有"同一棵树 + 同一黑板跑两遍逐位相同"。
// ============================================================

#include <cstdint>
#include <string>
#include <vector>

namespace ai {

// ---------------------------------------------------------------- 三态

enum class BtStatus : uint8_t { Success = 0, Failure = 1, Running = 2 };

const char* btStatusName(BtStatus s);

// ---------------------------------------------------------------- 节点类型

enum class BtKind : uint8_t {
    // ---- 组合 ----
    Selector = 0,  // 任一成功即成功（"挑一个能做的"）
    Sequence,      // 全部成功才成功（"按顺序做完"）
    Parallel,      // 全部一起跑，按 policy 收口
    // ---- 装饰 ----
    Invert,        // 反转结果（Running 不变）
    Cooldown,      // 成功后 a 秒内再进直接 Failure（**不 tick 子节点**）
    Timeout,       // 子节点 Running 超过 a 秒 → Failure（并收尾子节点）
    Retry,         // 子节点 Failure 时最多再试 a 次；**每帧只试一次**，
                   // 还有额度时返回 Running（下一帧再试），额度用完才 Failure
    // ---- 叶子 ----
    Condition,     // 问一句，只能 Success / Failure（**不许 Running**）
    Action,        // 做一件事，可以 Running
};

const char* btKindName(BtKind k);
// 解析失败返回 false（未知名字不猜）。
bool btKindFromName(const std::string& s, BtKind& out);
bool btKindIsLeaf(BtKind k);
bool btKindIsDecorator(BtKind k);
bool btKindIsComposite(BtKind k);

// Parallel 的收口方式。
enum class BtParallelPolicy : uint8_t {
    RequireOne = 0,  // 任一成功即整体成功（并行的"或"）
    RequireAll,      // 全部成功才成功（并行的"与"）
};

const char* btPolicyName(BtParallelPolicy p);
bool btPolicyFromName(const std::string& s, BtParallelPolicy& out);

// ---------------------------------------------------------------- 节点

struct BtNode {
    BtKind kind = BtKind::Action;
    // 调试名（面板 / 日志显示）。空 = 用 kind+op 拼。
    std::string name;

    // ---- 叶子（Condition / Action）----
    // 操作名，由**桥层**的 `BtOp` 表解析（如 `visible` / `moveTo` /
    // `callScript`）。内核不解释它。
    std::string op;
    // 字符串参数：黑板键名 / 脚本函数名 / 状态 id。
    std::string arg;
    // 数值参数：阈值 / 时长 / 次数（含义随 op / 装饰类型定）。
    float a = 0.0f;
    float b = 0.0f;

    // ---- Parallel ----
    BtParallelPolicy policy = BtParallelPolicy::RequireOne;

    // ---- 组合 / 装饰 ----
    // **下标**引用（不是指针）：JSON 往返安全、热重载后不悬空、
    // 遍历顺序天然确定。必须是 `nodes` 里的小标，且整体构成一棵树。
    std::vector<int> children;

    // 画布坐标（编辑器摆位用；内核不读）。
    float x = 0.0f;
    float y = 0.0f;
};

// ---------------------------------------------------------------- 树

struct BtTree {
    std::string name;
    std::vector<BtNode> nodes;
    int root = -1;

    bool empty() const { return root < 0 || nodes.empty(); }
};

// ---------------------------------------------------------------- 黑板

// 黑板值的四种类型。**没有**"任意 JSON" —— 黑板是 AI 的工作内存，
// 类型越窄，存档与确定性越好保证。
enum class BtValueKind : uint8_t { Number = 0, Bool, Vec3, Entity };

struct BtValue {
    BtValueKind kind = BtValueKind::Number;
    float num = 0.0f;          // Number / Bool(0|1)
    float x = 0.0f, y = 0.0f, z = 0.0f;   // Vec3
    uint32_t entityId = 0xFFFFFFFFu;      // Entity（槽位 + 代际）
    uint32_t entityGen = 0;

    static BtValue number(float v) {
        BtValue o;
        o.kind = BtValueKind::Number;
        o.num = v;
        return o;
    }
    static BtValue boolean(bool v) {
        BtValue o;
        o.kind = BtValueKind::Bool;
        o.num = v ? 1.0f : 0.0f;
        return o;
    }
    static BtValue vec3(float x_, float y_, float z_) {
        BtValue o;
        o.kind = BtValueKind::Vec3;
        o.x = x_;
        o.y = y_;
        o.z = z_;
        return o;
    }
    static BtValue entity(uint32_t id, uint32_t gen = 0) {
        BtValue o;
        o.kind = BtValueKind::Entity;
        o.entityId = id;
        o.entityGen = gen;
        return o;
    }

    bool asBool() const { return num != 0.0f; }
    bool isEntityValid() const { return entityId != 0xFFFFFFFFu; }
};

// 有序键值表。
//
// 为什么**不用** `std::unordered_map`：遍历顺序不确定 → 面板上的黑板快照
// 每次跳来跳去，存档 diff 全是噪音，确定性判据也钉不住。
// 为什么**不用** `std::map`：AI 的黑板是个位数到几十个键，二分查找的
// 优势在这个规模上不存在，而 `vector` 的遍历/拷贝/存档都更直白。
class Blackboard {
public:
    // 找不到返回 nullptr（**不**插入）。
    const BtValue* find(const std::string& key) const;
    // 读数值（没有 / 类型不对 → `fallback`）。类型不对**不**静默当 0：
    // 调用方要区分"没有这个键"与"这个键是别的东西"，见 `find`。
    float number(const std::string& key, float fallback = 0.0f) const;
    bool boolean(const std::string& key, bool fallback = false) const;

    // 写入（存在则覆盖，保持原位；不存在则按字典序插入）。
    void set(const std::string& key, BtValue v);
    void setNumber(const std::string& key, float v) { set(key, BtValue::number(v)); }
    void setBool(const std::string& key, bool v) { set(key, BtValue::boolean(v)); }

    bool erase(const std::string& key);
    void clear() { m_entries.clear(); }

    bool empty() const { return m_entries.empty(); }
    std::size_t size() const { return m_entries.size(); }

    struct Entry {
        std::string key;
        BtValue value;
    };
    // 按 key 字典序（**稳定**，面板与存档都靠它）。
    const std::vector<Entry>& entries() const { return m_entries; }

    // 逐位相同（确定性判据用）。
    bool equals(const Blackboard& o) const;

private:
    std::vector<Entry> m_entries;
};

// ---------------------------------------------------------------- 运行态

// 每个节点一份。**不随资产存盘**（资产是 `BtTree`，这份是"跑到哪了"）。
struct BtNodeState {
    BtStatus last = BtStatus::Failure;  // 上一次返回（面板高亮用）
    bool everRan = false;               // 这个节点有没有被走到过
    float elapsed = 0.0f;               // Running 已持续多久（Timeout 用）
    float cooldownLeft = 0.0f;          // Cooldown 剩余
    int retriesUsed = 0;                // Retry 已用次数
    bool running = false;               // 上一帧是不是 Running（中断收尾判据）
    // 叶子动作的**跨帧私有数据**由桥层按 (nodeIndex) 存 —— 内核不给
    // 它位置，否则"资产节点"与"运行态"就混在一起了。
};

struct BtState {
    std::vector<BtNodeState> nodes;
    uint64_t ticks = 0;   // 这棵树被 tick 了几次

    void reset() {
        nodes.clear();
        ticks = 0;
    }
};

// ---------------------------------------------------------------- 桥层能力

// 叶子解析器。桥层实现，内核只管调。
//
// ⚠ `Condition` 的返回值会被内核**强制夹成 Success/Failure**：条件是
//   一句问话，"正在问"没有意义。桥层返回 Running 会被记成 Failure ——
//   宁可判失败，也不要让一个条件把整棵树挂住（症状是"敌人卡在原地，
//   而每个节点都显示 Running"）。
//
// ⚠ `Action` 可以返回 Running，跨帧存活。
struct BtOps {
    // 返回值含义：`false` = **不认识这个 op**（不是"执行失败"）。
    // 内核会把"不认识"记成 Failure 并打一行日志（`BT-UNKNOWN-OP`），
    // 而不是静默当成成功 —— 拼错 op 名是最常见的错。
    //
    // `self` 是这棵树所在的实体（桥层自己知道，但内核把它原样传回来，
    // 省得桥层在 lambda 里捕获并和内核的遍历顺序纠缠）。
    bool (*condition)(void* user, int nodeIndex, const BtNode& n, const Blackboard& bb,
                      BtStatus& out) = nullptr;
    bool (*action)(void* user, int nodeIndex, const BtNode& n, Blackboard& bb, float dt,
                   BtStatus& out) = nullptr;
    // 中断收尾：一个上一帧 Running 的节点这一帧**没被走到**（父节点切走了）。
    // 典型实现：`navStop`、停掉正在播的动画、清掉半截状态。
    //
    // ⚠ 漏了它的症状是"敌人一边追击一边还保持着上一个动作的移动目标"，
    //   **不报错**。所以内核保证：只要上一帧 Running、这一帧没走到，
    //   就一定回调（递归到叶子）。
    void (*abort)(void* user, int nodeIndex, const BtNode& n, Blackboard& bb) = nullptr;

    void* user = nullptr;
};

// ---------------------------------------------------------------- tick

// 一次 tick。从 `root` 出发，按下标遍历。
//
// `dt` 只给需要累计时间的装饰器与动作用；`dt <= 0` 时**时间不前进**
// （Cooldown / Timeout 的计时器不扣）—— 暂停时不该有人偷偷把冷却走完。
//
// 返回根节点的三态。`tree.empty()` 或 `ops` 缺必要回调 → Failure。
BtStatus btTick(const BtTree& tree, BtState& st, Blackboard& bb, const BtOps& ops, float dt);

// 强制中断整棵树（实体死亡 / 离场 / 换场景）：把所有 Running 的节点
// 走一遍 `abort`，并清掉运行态。`tree` 为空时是空操作。
void btAbortAll(const BtTree& tree, BtState& st, Blackboard& bb, const BtOps& ops);

// ---------------------------------------------------------------- 校验

struct BtIssue {
    std::string code;
    std::string detail;
};

struct BtValidation {
    bool ok = true;
    std::vector<BtIssue> issues;
};

// 静态校验。**加载即校验**，坏树不进运行：
//   · root 越界 / 树空
//   · children 下标越界 / 自引用 / 环
//   · 同一节点被两个父节点引用（行为树是树，不是图 —— 共享子节点会让
//     "中断收尾"把别人的动作也停掉）
//   · 叶子带 children（叶子不该有子节点）
//   · 组合 / 装饰没有 children
//   · 叶子缺 `op`
//   · 装饰器参数为负（负冷却 / 负超时没有意义）
BtValidation btValidate(const BtTree& tree);

// 节点总数（含不可达节点）。可达节点数另给 —— 两者不等说明有孤岛。
int btReachableCount(const BtTree& tree);

// ---------------------------------------------------------------- JSON

// 资产形态（`.vbt`）。字段顺序固定；同输入 → 同输出。
std::string btToJson(const BtTree& tree);
bool btFromJson(const std::string& text, BtTree& out);

// 黑板存档（AI 的"记忆"必须能存，否则读档后敌人立刻失忆）。
std::string blackboardToJson(const Blackboard& bb);
bool blackboardFromJson(const std::string& text, Blackboard& out);

} // namespace ai
