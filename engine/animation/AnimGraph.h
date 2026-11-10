#pragma once
// ============================================================
// animation/AnimGraph —— P1 可组合求值图
//
// 取代什么：`AnimatorSystem::tick` 里那段**写死的九段顺序**（采样 → fade →
// 混合空间 → EditClip → NLA → layers → 表演层 → 约束 → 根运动）。P1 不删它
// （老场景仍走原路径，逐位不变），而是在旁边提供一条 opt-in 的图路径。
//
// ------------------------------------------------------------
// 三个设计决定（与 docs/animation_platform_blueprint.md §3.2 的取舍）
// ------------------------------------------------------------
// ① **资产不可变，状态按实体**：`AnimGraph` 是纯描述（节点 + 连线 + 参数
//    默认值），可以被 N 个角色共享；`AnimGraphInstance` 是每实体一份的
//    播放头 / 状态机当前态 / 转移进度。UE 也是这个分法。设计文档给的
//    `IAnimNode::advance(dt)` 是「节点自带播放头」的写法，那会让图资产
//    具有可变状态、P3 并行求值必须推倒重来 —— 这里把状态提出去，
//    `evaluate` 退化为真正的纯函数（见下）。
//
// ② **拓扑序即数组序**：`.animgraph.json` 的 `nodes` 数组按依赖顺序排列
//    （源节点在前、汇合节点在后），加载时用 `inputs` 校验「每个输入的下标
//    都小于自己」。这让求值器一遍线性扫完，不需要每次 tick 跑一遍 Kahn
//    排序；编辑器拖动节点时若破坏顺序，校验会直接报出是哪一条边。
//
// ③ **老场景零分支**：`AnimatorComponent::graphPath` 为空 → `AnimatorSystem`
//    连 `graphFor()` 都不调。图路径与九段老路径互斥，共用后面的
//    `poseToJoints` / 主姿势 / 骨骼挂点。判据①由结构保证，不靠数值对拍。
//
// ------------------------------------------------------------
// 节点集（P1 最小集；Montage / Inertialization / FABRIK 留 P2）
// ------------------------------------------------------------
//   源     SequencePlayer   采一段 clip（播放头由参数或宿主给）
//          BlendSpace2D     可编辑样本点 + 反距离权重，8 向可拖
//          Retarget         从 UE 源包读 clip，运行时重定向到本骨架
//   编排   StateMachine     HSM：状态 → 子节点，条件转移 + crossfade
//          LayeredBlend     两输入按骨遮罩混合
//   后处理 Constraint       接 P0 的 ConstraintStack
//          RootMotion       提取根骨位移（只读，不写 Transform）
//   汇     Output           终节点
// ============================================================

#include "animation/Pose.h"
#include "animation/SkeletonContract.h"

#include <glm/glm.hpp>

#include <array>
#include <cstdint>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

namespace animation {

class ConstraintStack;
struct AnimGraphDebug;
struct AnimGraphInstance;
struct AnimGraphDeps;
class RetargetSource;

// ---- 参数块：图与外界的唯一数据接口 ----
// 只做「按名字取值」，不解释语义。Speed / MoveDir / Grounded / Attack 这些
// 名字由资产定义，引擎不硬编码。trigger 被消费后由宿主清零（与
// `AnimController` 的 trigger 语义一致）。
struct ParamBlock {
    std::map<std::string, float> floats;
    std::map<std::string, int> ints;
    std::map<std::string, bool> bools;
    std::map<std::string, glm::vec2> vec2s;
    std::set<std::string> triggers;

    float getFloat(const std::string& n, float def = 0.0f) const;
    int getInt(const std::string& n, int def = 0) const;
    bool getBool(const std::string& n, bool def = false) const;
    glm::vec2 getVec2(const std::string& n,
                      const glm::vec2& def = glm::vec2(0.0f)) const;
    bool hasTrigger(const std::string& n) const;
    void setFloat(const std::string& n, float v) { floats[n] = v; }
};

// ---- 根运动增量（P1 只读产出，落 Transform 仍由老链负责）----
// ⚠ 刻意不叫 `RootMotionDelta`：那个名字已被 `animation/RootMotion.h`
//    占用，而且语义不同（那边是**已写入实体 Transform** 的引擎世界增量，
//    这边只是图节点吐出来的骨架空间读数）。同名会静默改变老代码含义。
struct GraphRootDelta {
    glm::vec3 translation{0.0f};
    float yaw = 0.0f;
    bool valid = false;
};

// ---- 节点求值上下文 / 结果 ----
struct AnimNodeContext {
    AnimNodeContext(const assets::Skeleton& s, const ParamBlock& p)
        : skeleton(s), params(p) {}

    const assets::Skeleton& skeleton;
    const ParamBlock& params;
    float dt = 0.0f;
    // 宿主给的播放头（编辑器非 Play 态拖时间轴时用它；Play 态由实例推进）。
    float hostTime = 0.0f;
    bool playing = true;
    // 上游节点的输出，按本节点的 `inputs` 顺序排列。由求值器填好。
    const std::vector<Pose>* upstream = nullptr;
    const Pose& input(int port) const;
    bool hasInput(int port) const;

    // ---- P1 可选外部依赖（由 AnimatorSystem 按实体注入，可全为 nullptr）----
    // `Retarget` 节点三者缺一就回落；其它节点不用它们，所以老图零开销。
    const RetargetSource* source = nullptr;
    const BoneMap* boneMap = nullptr;
    const RetargetProfile* retargetProfile = nullptr;
    const ConstraintStack* constraints = nullptr;

    AnimGraphDebug* debug = nullptr;   // release 下 nullptr
};

struct AnimNodeResult {
    Pose pose;
    float weight = 1.0f;
    GraphRootDelta root;
    bool valid = false;
};

// ---- 每节点一份的可变状态（放在 AnimGraphInstance 里）----
struct AnimNodeState {
    float time = 0.0f;            // 播放头
    int curState = 0;             // StateMachine 当前态
    int prevState = -1;           // 正在从哪个态淡出
    float blendT = 1.0f;          // 转移进度 0..1，1 = 无转移
    float blendDur = 0.15f;       // 本次转移时长（采纳转移时写入）
    std::string curStateName;
};

// ---- 节点契约 ----
class IAnimNode {
public:
    virtual ~IAnimNode() = default;
    // **纯函数**：只读 ctx / state，结果写 res。不得读文件、不得碰全局变量。
    // 返回 false = 这个节点这一帧没有产出（缺 clip / 参数没配），求值器
    // 会把它标记成 invalid 并让下游走回落，而不是静默给个静止姿势。
    virtual bool evaluate(const AnimNodeContext& ctx, AnimNodeState& state,
                          AnimNodeResult& res) const = 0;
    // 由求值器在 evaluate 之前调用一次，推进播放头 / 转移进度。
    virtual void advance(AnimNodeState& state, float dt,
                         const ParamBlock& params) const;
    virtual const char* kindName() const = 0;
};

// ---- 图调试输出（默认关闭；P2 的 AnimGraph Debugger 会读它）----
struct AnimGraphDebug {
    struct NodeTrace {
        std::string name;
        std::string kind;
        float weight = 0.0f;
        bool valid = false;
    };
    std::vector<NodeTrace> nodes;
};

// ---- 图资产 ----
class AnimGraph {
public:
    struct Node {
        std::string name;
        std::vector<int> inputs;     // 上游节点下标，全部 < 自身下标
        std::unique_ptr<IAnimNode> impl;
        // 编辑器画布坐标（不参与求值）
        float x = 0.0f;
        float y = 0.0f;
    };

    struct ParamDefault {
        std::string name;
        std::string type;            // float / int / bool / vec2 / trigger
        float f = 0.0f;
        int i = 0;
        bool b = false;
        glm::vec2 v{0.0f};
    };

    std::string name;
    std::string retargetProfilePath;   // `.retarget.json`，空 = 默认内置策略
    std::vector<Node> nodes;
    std::vector<ParamDefault> paramDefaults;
    int outputNode = -1;
    std::string error;              // 非空 = 这份图不可用（不崩、回落老链）

    bool valid() const { return error.empty() && outputNode >= 0 &&
                                !nodes.empty(); }
    int nodeCount() const { return static_cast<int>(nodes.size()); }
    int findNode(const std::string& name) const;

    // 把参数默认值灌进一个 ParamBlock（调用方可再覆写）。
    void fillDefaults(ParamBlock& out) const;

    // 求值：按数组序（= 拓扑序）逐节点算，返回 Output 节点的结果。
    // `inst.states` 长度不足时自动补齐，图改了热重载也不会越界。
    bool evaluate(const assets::Skeleton& skel, const ParamBlock& params,
                  float dt, float hostTime, bool playing,
                  AnimGraphInstance& inst, AnimNodeResult& out,
                  const AnimGraphDeps* deps = nullptr,
                  AnimGraphDebug* debug = nullptr) const;

    // JSON I/O。加载失败返回 false，`error` 写中文原因。
    bool load(const std::string& path, std::string& err);
    bool save(const std::string& path, std::string& err) const;

    // DefaultAnimGraph：把现有九段顺序表达成一张图，作为「新建图」的模板
    // 资产与迁移对照。**不是**老场景的默认路径（见文件头决定③）。
    static AnimGraph makeDefault();
};

// ---- 求值时由宿主注入的外部依赖（全可空）----
// 单独成一个结构而不是往 `evaluate` 后面堆 4 个参数：以后 P2 加
// MontageSlot / PoseSnapshot 时不用改所有调用点。
struct AnimGraphDeps {
    const RetargetSource* source = nullptr;
    const BoneMap* boneMap = nullptr;
    const RetargetProfile* retargetProfile = nullptr;
    const ConstraintStack* constraints = nullptr;
};

// ---- 每实体一份的运行时状态 ----
struct AnimGraphInstance {
    std::vector<AnimNodeState> states;
    ParamBlock params;
    std::uint64_t graphRevision = 0;   // 图热重载时用于识别
};

// ---- 从 JSON 构造一张图（供自检 / 工具直接调用）----
bool parseAnimGraphJson(const std::string& text, AnimGraph& out,
                        std::string& err);
std::string animGraphToJson(const AnimGraph& g);

} // namespace animation
