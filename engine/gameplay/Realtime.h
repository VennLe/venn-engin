#pragma once
// ============================================================
// gameplay/Realtime —— 实时玩法的**时间单位**与**判定框**（P0-3）
//
// ------------------------------------------------------------
// 为什么是"加一层"而不是"改 TurnQueue"
// ------------------------------------------------------------
// `Stats` 的属性 / 修正器 / 伤害明细是**通用**的，回合制假设只活在
// "时间的单位"上：`turnsLeft` 是整数回合。所以这里**不碰** `TurnQueue`
// —— 卡牌模板（`templates/card_battler`）还在用它，而回合制本身是一个
// 合法的玩法。正确做法是让"回合"成为"tick 源"的一种：
//
//     回合制：现有 `StatusSet::tickTurn()` 一行不改；
//     实时  ：`StatusSet::tickTime(dt)` 推进秒级寿命与跳伤。
//
// `GameplayRuntime::attr()` / `damage()` / `addStatus()` 因此**一行都不用改**，
// 两个宿主共用同一套数值。
//
// ------------------------------------------------------------
// 分层
// ------------------------------------------------------------
// 纯数据 + 纯函数：只依赖 `<string>` / `<vector>` / `glm` / `gameplay/Stats.h`，
// 不碰 ECS / asset / Vulkan / physics —— 所以 `--selftest gameplay` 不需要
// 窗口，也不需要场景。桥在 `scene/RealtimeRuntime`。
//
// ------------------------------------------------------------
// 四个"错了也不报错"的地方（都在各自注释里再写一遍）
// ------------------------------------------------------------
// 1) **跳伤必须用累加器 + `while`，不是 `if`**。`if (acc >= interval)` 在
//    30fps / interval=0.1 下每帧 acc += 0.033，10 帧才发 1 次而本该发 3 次
//    —— 症状是"**帧率越高掉血越快**"，而两帧率下每个 tick 看起来都对。
// 2) **两个时钟互不干扰**：`turnsLeft` 只由 `tickTurn` 减，`secondsLeft`
//    只由 `tickTime` 减。宿主同时跑两个 tick = 3 秒的状态撑 1.5 秒。
// 3) **去重表必须在重新激活时清空**。不清的症状是"第二刀砍不到人"，
//    而第一刀一切正常 —— 典型的"只测第一下"的用例根本发现不了。
// 4) **判定框与受击框的几何必须用平方比较**。`sqrt` 会引入误差，而
//    NaN（退化胶囊 / 零长度线段）参与 `<=` 恒为 false → **静默不命中**。
// ============================================================

#include "gameplay/Stats.h"

#include <glm/glm.hpp>

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace gameplay {

// ---------------------------------------------------------------- 冷却

// 一条冷却的快照（组件里存的就是它）。
struct CooldownState {
    std::string id;
    // 剩余秒。**`<= 0` 即转好**（不要用 `== 0` 判 —— 浮点累减永远差一帧）。
    float remaining = 0.0f;
    // 总时长。纯粹给读条用（UI 要画进度条），不参与任何判定。
    // 留着的理由：没有它，读条得自己再存一份"这次冷却多长"，而那一份
    // 与这一份不同步的症状是"读条满了技能却没放出来"。
    float duration = 0.0f;
};

// 一组冷却。
//
// ⚠ 用 **vector + 线性查**而不是 `unordered_map`（与 `AttributeSet` /
//   `ai::Blackboard` 同一条纪律）：冷却数是个位数到几十，线性查完全够，
//   而 `unordered_map` 的遍历顺序不保证跨实现一致 —— 存档写盘顺序一乱，
//   场景文件的 diff 全是噪音。
class CooldownSet {
public:
    // 开始 / 覆盖一条冷却。
    //
    // ⚠ `seconds <= 0` = **立刻可用**（移除这条冷却），而不是"报错"：
    //   "重置冷却"是一个合法操作（技能刷新 / 击杀返还）。而返回 false
    //   只表示"这条冷却本来就不存在、没什么可移除的"，让调用方能区分
    //   "我重置了一个真的在冷却的技能"与"我重置了一个没冷却的东西"。
    //   静默把 0 当成"冷却 0 秒"会让 `cooldownStart(x, 0)` 之后
    //   `has(x)` 永远是 true，UI 上表现为"技能图标一直转圈"。
    bool start(const std::string& id, float seconds);

    // 推进。返回**本帧刚刚转好**的条数（给日志 / 音效用，不参与判定）。
    int tick(float dt);

    // 能不能用。⚠ 没登记过的 id 返回 **true**（"没冷却就可用"），这与
    //   "冷却好了"在语义上无法区分 —— 需要区分时先 `has()`。
    bool ready(const std::string& id) const;
    bool has(const std::string& id) const;
    // 剩余秒（没登记 → 0）。
    float remaining(const std::string& id) const;
    // 总时长（没登记 → 0）。
    float duration(const std::string& id) const;

    // 读档专用：直接放回一条快照（**不走 `start()`**）。
    // ⚠ 走 `start()` 恢复存档是错的：它会把 `duration` 覆盖成 `remaining`，
    //   于是"还剩 1 秒的 5 秒冷却"读档后读条变成 1/1。
    void restore(const CooldownState& s);

    bool remove(const std::string& id);
    void clear();

    std::size_t size() const { return m_list.size(); }
    const CooldownState& at(std::size_t i) const { return m_list[i]; }
    const std::vector<CooldownState>& list() const { return m_list; }

    std::string line() const;   // `dash=1.20/2.00 fire=0.00/0.00`

private:
    CooldownState* find(const std::string& id);
    const CooldownState* find(const std::string& id) const;

    std::vector<CooldownState> m_list;
};

// ---------------------------------------------------------------- 判定框

enum class HitShape : int {
    Sphere = 0,
    Capsule = 1,   // 沿本地 Z 的胶囊（a → b 两端点 + 半径）
};

const char* hitShapeName(HitShape s);
bool parseHitShape(const std::string& s, HitShape& out);

// 一次激活内"同一个目标能吃几下"。
enum class HitRepeat : int {
    Once = 0,      // 只吃一下（挥砍 / 子弹）
    Interval = 1,  // 每 `repeatInterval` 秒可以再吃一下（火焰 / 持续光束）
};

const char* hitRepeatName(HitRepeat r);
bool parseHitRepeat(const std::string& s, HitRepeat& out);

// 攻击判定的规格（纯数据）。挂在攻击者身上的 `ecs::RealtimeComponent` 里。
struct HitSpec {
    std::string id;                      // "slash" / "fire_aura"
    HitShape shape = HitShape::Sphere;
    float radius = 0.5f;
    // 胶囊沿**本地 Z** 的半高（球忽略）。两端点 = 中心 ± Z·halfHeight。
    float halfHeight = 0.0f;
    // 相对 owner 的**本地偏移**（世界 = owner 世界矩阵 × offset）。
    // ⚠ 与碰撞体同理，本地偏移要过完整的 owner 世界矩阵（含旋转与缩放），
    //   否则"角色转身了判定框没转"—— 挥砍打不到身后的敌人。
    glm::vec3 offset{0.0f, 0.0f, 0.0f};

    // 伤害规格。结算一律走 `GameplayRuntime::damage()` ——
    // 护甲 / 易伤 / 护盾 / 明细是伤害系统的规则，判定框不许另写一套。
    DamageSpec damage;

    // 生效窗口（**相对本次激活的秒**）。
    // ⚠ `endTime <= 0` = 不自动结束，一直生效到显式 `stopHit`。
    //   而 `startTime > 0` 是"前摇"：激活后这段时间内**不判定**。
    //   两者都为 0 = 激活当帧立刻生效、直到显式停。
    //   帧数据驱动（"只在动画第 12~18 帧生效"）就是靠这两个数。
    float startTime = 0.0f;
    float endTime = 0.0f;

    HitRepeat repeat = HitRepeat::Once;
    // `Interval` 时两次命中之间的最小间隔（秒）。`Once` 时忽略。
    float repeatInterval = 0.0f;

    // 只打敌人（默认）。⚠ 关闭它 = **连自己与友军一起打**（自爆 / AOE），
    //   这是一个明确的作者选择，不是"漏了过滤"。
    //   阵营语义走 `GameplayRuntime::isEnemyOf`（没有阵营区分时退化成
    //   "除自己以外的都是别人"，P0-1 已经把那条退化钉住了）。
    bool hostileOnly = true;

    // 部位标签（"head" / "body" / "weak"）。空 = 任何受击体都吃。
    // 受击体的 `acceptTag` 非空时**必须相等**才结算 —— "只有打头才掉血"
    // 靠的就是这两行。⚠ 标签拼错不会报错，只会"打头不掉血"，所以面板上
    // 要把两侧的标签都显示出来。
    std::string tag;

    // 显式开关（默认开）。关掉的判定框不参与判定但仍在组件里（面板可见）。
    bool enabled = true;
};

// 世界空间里的一个判定形状。**球是 `a == b` 的退化胶囊** —— 所以重叠判定
// 只需要实现"线段-线段最近距离"一个函数，不必为两种形状写两套代码
// （两套代码意味着"球打胶囊"与"胶囊打胶囊"可能给出不同的结果，而那正是
// 判定框最常见的错位来源）。
struct HitShapeWorld {
    glm::vec3 a{0.0f, 0.0f, 0.0f};
    glm::vec3 b{0.0f, 0.0f, 0.0f};
    float radius = 0.0f;
};

// 由规格 + owner 世界矩阵算出世界空间形状。
//
// ⚠ 缩放：`radius` / `halfHeight` 是**本地尺寸**，会被 owner 的世界缩放
//   放大（"把角色拉大一倍，判定框跟着大"是作者想要的行为）。缩放取
//   矩阵三列长度的**平均** —— 非均匀缩放下没有唯一正确答案，取平均
//   至少不会让判定框突然比角色还小。
HitShapeWorld hitShapeFromSpec(const HitSpec& spec, const glm::mat4& ownerWorld);

// 两个形状是否重叠。
//
// ⚠ 内部用**平方**比较（不开 `sqrt`）：省一次开方，也避免 NaN。
//   退化情形（零长度线段 / 平行线段 / 点-点）全部显式处理 —— 让除法
//   产生 NaN 再靠比较吃掉是**最阴**的一种写法：NaN 参与 `<=` 恒为 false，
//   症状是"两个重叠的框判成不重叠"，而日志一行错都没有。
bool hitShapesOverlap(const HitShapeWorld& atk, const HitShapeWorld& hurt);

// 两形状的最近距离平方（调试 / 面板用；重叠判定走 `hitShapesOverlap`）。
float hitShapesDistanceSq(const HitShapeWorld& a, const HitShapeWorld& b);

// ---------------------------------------------------------------- 判定运行态

// 一次激活的运行态。**不存盘**（与 `ai::BtState` 同一条纪律）：
// "这一刀挥到哪了"不是内容；读档后这一刀本来就重来。
struct HitRuntime {
    bool active = false;
    // 激活后经过的秒（与 `startTime` / `endTime` 比）。
    float elapsed = 0.0f;
    // 已命中过的目标（实体 id）与"下次允许命中的时刻"（`elapsed` 轴）。
    // ⚠ 平行数组而不是 `unordered_map`：遍历顺序要稳定（同一帧多个目标
    //   同时命中时，伤害结算顺序必须可复现）。
    std::vector<std::uint32_t> hitIds;
    std::vector<float> hitNextAt;
    // 本次激活累计命中次数（遥测 / 判据）。
    int hits = 0;

    void reset() {
        active = false;
        elapsed = 0.0f;
        hitIds.clear();
        hitNextAt.clear();
        hits = 0;
    }
};

// 这一帧某个判定框**该判定吗**（窗口是否开着）。
// `endTime <= 0` = 不自动结束。
bool hitWindowOpen(const HitSpec& spec, const HitRuntime& rt);

// 目标现在能不能再吃一下（去重）。
//
// ⚠ `rt` 里没有这个目标 = 没吃过 → true。
// ⚠ 判定框关掉 / 重新激活时 `HitRuntime::reset()` **必须**被调 ——
//   不清的症状是"第二刀砍不到人"。
bool hitTargetAllowed(const HitSpec& spec, const HitRuntime& rt, std::uint32_t targetId);

// 记一次命中（按 `targetId` 找或新建一条）。
void hitRecordTarget(const HitSpec& spec, HitRuntime& rt, std::uint32_t targetId);

// 判定窗口是否**已经自己结束**（`endTime > 0 && elapsed >= endTime`）。
bool hitWindowExpired(const HitSpec& spec, const HitRuntime& rt);

// ---------------------------------------------------------------- 实时状态标签
//
// `invulnerable`（无敌帧）/ `superArmor`（霸体）/ `stun`（硬直）就是
// **带 duration 的状态**，直接走 `StatusDef` —— 不新开一套机制，
// 复用 `StatusSet` 的叠加 / 到期 / 重建语义（方案 §4.3）。
//
// 这三个 id 是**约定**：判定框结算时会查 `invulnerable`；有目标加了它
// 就不再吃伤害（见 `RealtimeRuntime::tick`）。拼错不会报错，只会
// "无敌帧没生效"——所以 id 做成常量，别手写字符串。
extern const char* const kStatusInvulnerable;   // "invulnerable"
extern const char* const kStatusSuperArmor;     // "superArmor"
extern const char* const kStatusStun;           // "stun"

// 一个"实时状态"预设（duration 秒、到期自动消失）。
// ⚠ `turns` 会被强制设成 1：`StatusSet::add()` 拒绝 `turns <= 0`
//   （"would never tick"）。实时宿主根本不调 `tickTurn()`，所以这个 1
//   永远不会被减 —— **两个时钟互不干扰**这条纪律的必然结果。
StatusDef realtimeStatus(const std::string& id, float duration);

// ---------------------------------------------------------------- 自检

// R/S/T 三组（冷却 / 判定框几何与去重 / 实时状态语义）。
// 与 `runCardTableSelfTest` 同一条约定：通过条数从 `passOut` 并回
// `GAMEPLAY-TOTAL`，失败数作为返回值。
int runRealtimeSelfTest(int* passOut = nullptr);

} // namespace gameplay
