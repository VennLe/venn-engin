#pragma once
// ============================================================
// animation/MotionMatching —— 特征检索 + 惯性化过渡（成熟度审视 P3）
//
// ------------------------------------------------------------
// 它补的是什么洞
// ------------------------------------------------------------
// 动画平台 P1 的 AnimGraph 已经有 BlendSpace（按速度参数在两个 clip
// 之间插值），但那是**参数驱动**：开发者得先手工定义"速度 0→idle、
// 300→walk、600→run"。Motion Matching 反过来：给一段期望动作（轨迹
// + 当前姿势），从动作库里找最像的一帧直接接上去。审计 §4 P3 把它
// 列为高级能力，库里此前只在蓝图文档里被提了一句。
//
// ------------------------------------------------------------
// 边界（不撒谎）
// ------------------------------------------------------------
// 本轮交付**纯 CPU 的特征库 / 代价检索 / 惯性化过渡**，不接运行时
// AnimatorSystem、不做动作库烘焙（从 FBX 抽特征）、不做轨迹预测 /
// 脚锁 / 智能剪枝（KD-tree）。opt-in：不调用时现有求值链逐位不变。
// 检索是线性扫描，动作库上万帧时需要后续换索引结构。
//
// 确定性契约
// ------------------------------------------------------------
// · 同输入 → 同结果，逐位：遍历按数组序，只有 cost **严格更小**才
//   替换，因此平局取下标最小的帧，不存在悬挂 tie-break。
// · 惯性化用固定 dt 的半隐式欧拉，不读时钟、不用随机数。
// ============================================================

#include <cstddef>
#include <limits>
#include <vector>

namespace animation {

struct MotionFeature {
    std::vector<float> values;
};

struct MotionFrame {
    int clipIndex = 0;
    float time = 0.0f;
    MotionFeature feature;
    // 扁平化的姿势数值（关节局部 TRS 展开）。本模块只做搬运，不解释
    // 每个槽位的含义 —— 那是骨架契约层的事。
    std::vector<float> pose;
};

struct MotionDatabase {
    std::vector<MotionFrame> frames;
};

struct MatchQuery {
    MotionFeature feature;
    // 避免"刚从这一帧切走又立刻切回来"造成抖动：同 clip 且时间差小于
    // minTimeSkip 的候选直接跳过。<=0 表示不做此约束。
    int excludeClip = -1;
    float currentTime = 0.0f;
    float minTimeSkip = 0.0f;
    float maxCost = -1.0f;   // <0 = 不设上限
};

struct MatchResult {
    bool found = false;
    int frameIndex = -1;
    float cost = std::numeric_limits<float>::infinity();
};

// 加权平方欧氏距离。维度不一致返回 +inf（宁可明确失败，也不要静默
// 按较短的那一维算出一个"看起来很匹配"的假结果）。weights 空 = 全 1，
// 短于特征维度时缺的按 1 处理。
float featureCost(const MotionFeature& a, const MotionFeature& b,
                  const std::vector<float>& weights);

MatchResult findBestMatch(const MotionDatabase& db, const MatchQuery& query,
                          const std::vector<float>& weights);

// ------------------------------------------------------------
// 惯性化过渡（Inertialization）
// ------------------------------------------------------------
// 切换瞬间记下 `from - to` 的差，之后用临界阻尼弹簧把它衰减到 0，
// 叠加在新姿势上。相比 crossfade 不需要同时求值两套姿势，且天然
// 保留速度连续性。halfLife 越小收得越快。
class Inertializer {
public:
    void setHalfLife(float seconds) { m_halfLife = seconds > 0.0f ? seconds : 0.1f; }
    float halfLife() const { return m_halfLife; }

    void reset();
    void capture(const std::vector<float>& from,
                 const std::vector<float>& to);
    void advance(float dt);
    void apply(std::vector<float>& pose) const;
    float magnitude() const;
    bool settled(float epsilon = 1.0e-3f) const;

    const std::vector<float>& offset() const { return m_offset; }

private:
    float m_halfLife = 0.1f;
    std::vector<float> m_offset;
    std::vector<float> m_velocity;
};

int runMotionMatchingSelfTest();

}  // namespace animation
