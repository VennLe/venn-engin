#include "animation/MotionMatching.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace animation {
namespace {

int g_pass = 0;

int check(bool ok, const char* name, int& failures) {
    if (ok) {
        ++g_pass;
    } else {
        ++failures;
        std::printf("  [FAIL] %s\n", name);
    }
    return ok ? 0 : 1;
}

}  // namespace

float featureCost(const MotionFeature& a, const MotionFeature& b,
                  const std::vector<float>& weights) {
    if (a.values.size() != b.values.size())
        return std::numeric_limits<float>::infinity();
    float sum = 0.0f;
    for (std::size_t i = 0; i < a.values.size(); ++i) {
        const float w = i < weights.size() ? weights[i] : 1.0f;
        const float d = a.values[i] - b.values[i];
        sum += w * d * d;
    }
    return sum;
}

MatchResult findBestMatch(const MotionDatabase& db, const MatchQuery& query,
                          const std::vector<float>& weights) {
    MatchResult best;
    for (std::size_t i = 0; i < db.frames.size(); ++i) {
        const MotionFrame& f = db.frames[static_cast<int>(i)];
        if (query.excludeClip >= 0 && f.clipIndex == query.excludeClip &&
            query.minTimeSkip > 0.0f &&
            std::fabs(f.time - query.currentTime) < query.minTimeSkip) {
            continue;
        }
        const float c = featureCost(query.feature, f.feature, weights);
        if (!std::isfinite(c)) continue;
        if (query.maxCost >= 0.0f && c > query.maxCost) continue;
        // 严格小于：平局保留下标最小的帧，确定性。
        if (c < best.cost) {
            best.cost = c;
            best.frameIndex = static_cast<int>(i);
            best.found = true;
        }
    }
    return best;
}

void Inertializer::reset() {
    m_offset.clear();
    m_velocity.clear();
}

void Inertializer::capture(const std::vector<float>& from,
                           const std::vector<float>& to) {
    const std::size_t n = std::min(from.size(), to.size());
    m_offset.assign(n, 0.0f);
    m_velocity.assign(n, 0.0f);
    for (std::size_t i = 0; i < n; ++i)
        m_offset[i] = from[i] - to[i];
}

void Inertializer::advance(float dt) {
    if (m_offset.empty() || !(dt > 0.0f)) return;
    const float w = 2.2f / m_halfLife;   // 由 halfLife 推的角频率
    // 临界阻尼：x'' = -w²x - 2w·x'。半隐式欧拉，固定 dt 时逐位确定。
    for (std::size_t i = 0; i < m_offset.size(); ++i) {
        const float acc = -w * w * m_offset[i] - 2.0f * w * m_velocity[i];
        m_velocity[i] += acc * dt;
        m_offset[i] += m_velocity[i] * dt;
    }
}

void Inertializer::apply(std::vector<float>& pose) const {
    const std::size_t n = std::min(pose.size(), m_offset.size());
    for (std::size_t i = 0; i < n; ++i) pose[i] += m_offset[i];
}

float Inertializer::magnitude() const {
    float sum = 0.0f;
    for (float v : m_offset) sum += v * v;
    return std::sqrt(sum);
}

bool Inertializer::settled(float epsilon) const {
    return magnitude() <= epsilon &&
           std::all_of(m_velocity.begin(), m_velocity.end(),
                       [epsilon](float v) { return std::fabs(v) <= epsilon; });
}

int runMotionMatchingSelfTest() {
    int failures = 0;
    g_pass = 0;
    std::printf("MOTION-MATCHING selftest\n");

    // ① 代价函数：自反 / 对称 / 权重 / 维度不一致。
    MotionFeature a{{0.0f, 1.0f, 2.0f}};
    MotionFeature b{{1.0f, 1.0f, 2.0f}};
    MotionFeature shortF{{0.0f, 1.0f}};
    check(featureCost(a, a, {}) == 0.0f,
          "self cost is exactly zero", failures);
    check(featureCost(a, b, {}) == 1.0f &&
              featureCost(a, b, {}) == featureCost(b, a, {}),
          "unit-distance cost and symmetry", failures);
    check(featureCost(a, b, {4.0f}) == 4.0f,
          "weights scale the squared distance", failures);
    check(std::isinf(featureCost(a, shortF, {})),
          "dimension mismatch returns +inf", failures);

    // ② 检索：最近邻、平局取小下标、空库、全跳过、maxCost。
    MotionDatabase db;
    db.frames.push_back({0, 0.0f, MotionFeature{{5.0f, 5.0f}}, {}});
    // frame 1 故意比最优差一截；frame 2/3 **特征完全相同**，用来真正
    // 检验「平局取下标最小」。若把 frame 1 也写成 0.1，它和 2/3 会形成
    // 三向平局，"tie keeps lowest index" 就变成了一句空话。
    db.frames.push_back({0, 0.5f, MotionFeature{{0.2f, 0.0f}}, {}});
    db.frames.push_back({1, 0.2f, MotionFeature{{0.0f, 0.1f}}, {}});
    db.frames.push_back({1, 0.3f, MotionFeature{{0.0f, 0.1f}}, {}});
    MatchQuery q;
    q.feature = MotionFeature{{0.0f, 0.0f}};
    MatchResult r = findBestMatch(db, q, {});
    check(r.found && r.frameIndex == 2 &&
              std::fabs(r.cost - 0.01f) < 1.0e-5f,
          "nearest frame selected, tie keeps lowest index", failures);
    const MatchResult r2 = findBestMatch(db, q, {});
    check(r2.frameIndex == r.frameIndex && r2.cost == r.cost,
          "search is bit-deterministic", failures);

    MotionDatabase empty;
    check(!findBestMatch(empty, q, {}).found,
          "empty database reports not found", failures);

    q.maxCost = 0.005f;
    check(!findBestMatch(db, q, {}).found,
          "maxCost filters out all candidates", failures);
    q.maxCost = -1.0f;

    q.excludeClip = 1;
    q.currentTime = 0.25f;
    q.minTimeSkip = 0.2f;
    // clip 1 的两帧都被跳过（|0.2-0.25|=0.05, |0.3-0.25|=0.05），
    // 于是只能选 clip 0 里更近的 0.1 那一帧。
    r = findBestMatch(db, q, {});
    check(r.found && r.frameIndex == 1,
          "minTimeSkip prevents immediate re-match to current pose", failures);
    q.minTimeSkip = 0.0f;
    r = findBestMatch(db, q, {});
    check(r.found && r.frameIndex == 2,
          "minTimeSkip=0 disables the constraint", failures);

    // ③ 惯性化：capture 后叠加能还原旧姿势；advance 收敛。
    Inertializer in;
    in.setHalfLife(0.1f);
    std::vector<float> from{1.0f, -2.0f, 0.5f};
    std::vector<float> to{0.0f, 0.0f, 0.0f};
    in.capture(from, to);
    std::vector<float> posed = to;
    in.apply(posed);
    check(posed == from,
          "capture + apply reproduces the outgoing pose at switch time",
          failures);
    check(!in.settled(), "fresh offset is not settled", failures);
    for (int i = 0; i < 120; ++i) in.advance(1.0f / 60.0f);
    check(in.settled() && in.magnitude() < 1.0e-3f,
          "critically-damped offset decays to zero", failures);

    // halfLife 更小 → 同样步数收得更快。
    Inertializer slow, fast;
    slow.setHalfLife(0.4f);
    fast.setHalfLife(0.05f);
    slow.capture(from, to);
    fast.capture(from, to);
    for (int i = 0; i < 12; ++i) {
        slow.advance(1.0f / 60.0f);
        fast.advance(1.0f / 60.0f);
    }
    check(fast.magnitude() < slow.magnitude(),
          "smaller halfLife settles faster", failures);

    // 确定性 + reset + 空状态安全。
    Inertializer d1, d2;
    d1.capture(from, to);
    d2.capture(from, to);
    for (int i = 0; i < 30; ++i) {
        d1.advance(1.0f / 60.0f);
        d2.advance(1.0f / 60.0f);
    }
    check(d1.offset() == d2.offset(),
          "inertializer integration is bit-deterministic", failures);
    in.reset();
    in.advance(1.0f / 60.0f);
    std::vector<float> keep{3.0f};
    in.apply(keep);
    check(in.magnitude() == 0.0f && keep[0] == 3.0f,
          "reset / empty state is a no-op", failures);

    std::printf("MOTION-TOTAL pass=%d fail=%d\n", g_pass, failures);
    return failures;
}

}  // namespace animation
