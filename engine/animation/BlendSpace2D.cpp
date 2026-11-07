// animation/BlendSpace2D 的实现。设计说明全在头文件里。

#include "animation/BlendSpace2D.h"

#include <algorithm>
#include <cmath>

namespace animation {

namespace {

// 把角度归一到 [-180, 180)。
float wrapDeg(float d) {
    d = std::fmod(d + 180.0f, 360.0f);
    if (d < 0.0f) d += 360.0f;
    return d - 180.0f;
}

// 把一份权重塞进结果表：同一个 clip 出现两次（兜底把两个方向塌到同一个
// 样本）时**合并**，而不是留两条 —— 采样层按槽逐个采，重复采样同一段
// 等于白采一次、还多一次姿势混合。
void addSample(Space2DResult& r, const std::string& clip, float w) {
    if (clip.empty() || w <= 1.0e-5f) return;
    for (int i = 0; i < r.count; ++i) {
        if (r.samples[i].clip == clip) {
            r.samples[i].weight += w;
            return;
        }
    }
    if (r.count >= Space2DResult::kMaxSamples) {
        // 理论上到不了（两层 × 两侧 = 4）。真到了就丢掉最小的那一份，
        // 而不是静默截断最后一份 —— 后者会让"最远的方向"永远不生效。
        int smallest = 0;
        for (int i = 1; i < r.count; ++i)
            if (r.samples[i].weight < r.samples[smallest].weight) smallest = i;
        if (r.samples[smallest].weight >= w) return;
        r.samples[smallest].clip = clip;
        r.samples[smallest].weight = w;
        return;
    }
    r.samples[r.count].clip = clip;
    r.samples[r.count].weight = w;
    ++r.count;
}

} // namespace

void BlendSpace2D::setSamples(std::string idleClip,
                              std::vector<std::string> walkRing,
                              std::vector<std::string> runRing, float walkAt,
                              float runAt, std::string walkFwdAlias,
                              std::string runFwdAlias) {
    m_idle = std::move(idleClip);
    m_ring[0] = std::move(walkRing);
    m_ring[1] = std::move(runRing);
    m_alias[0] = std::move(walkFwdAlias);
    m_alias[1] = std::move(runFwdAlias);
    m_walkAt = std::max(walkAt, 0.0f);
    m_runAt = std::max(runAt, m_walkAt);

    m_ringCount = 0;
    for (int t = 0; t < 2; ++t) {
        bool any = false;
        for (const std::string& c : m_ring[t])
            if (!c.empty()) any = true;
        if (any && static_cast<int>(m_ring[t].size()) == kDirCount)
            ++m_ringCount;
        else if (any)
            m_ring[t].clear();   // 长度不对 = 直接当没有（别半张表参与插值）
    }
    m_empty = m_idle.empty() && m_ringCount == 0;
}

std::string BlendSpace2D::ringClip(int tier, int slot) const {
    if (tier < 0 || tier > 1) return std::string();
    if (slot < 0 || slot >= kDirCount) return std::string();
    if (static_cast<int>(m_ring[tier].size()) == kDirCount) {
        const std::string& c = m_ring[tier][static_cast<size_t>(slot)];
        if (!c.empty()) return c;
    }
    // 兜底：该方向的样本缺了 → 用这一层的 `_Fwd`（槽 0），再不行用别名。
    if (static_cast<int>(m_ring[tier].size()) == kDirCount &&
        !m_ring[tier][0].empty())
        return m_ring[tier][0];
    return m_alias[tier];
}

Space2DResult BlendSpace2D::evaluate(float speed, float angleDeg) const {
    Space2DResult r;
    if (m_empty) return r;

    const float s = std::max(speed, 0.0f);
    const float a = wrapDeg(angleDeg);
    r.speed = s;
    r.angleDeg = a;

    // ---- 方向：相邻两个槽 ----
    //
    // 8 个槽等角 45°，所以 /45 取整就是槽号，小数部分就是插值系数。
    // 负角度绕回：-90° → (180 - (-90))/45 = 6 → kDirRight ✓
    const float t = (a + 180.0f) / 45.0f;      // [0, 8)
    int lo = static_cast<int>(std::floor(t));
    float u = t - static_cast<float>(lo);
    lo %= kDirCount;
    if (lo < 0) lo += kDirCount;
    const int hi = (lo + 1) % kDirCount;
    // 槽号是从 kDirBwd(-180/180) 开始数的（a=-180 → t=0 → 槽 4 是 180°）。
    // 上面的 lo 是**按角度升序**的序号，要换成 DirSlot：
    //   角度 -180,-135,-90,-45,0,45,90,135
    //   槽    4    5    6    7   0  1  2  3
    static const int kFromDegOrder[kDirCount] = {kDirBwd,     kDirBwdRight,
                                                 kDirRight,   kDirFwdRight,
                                                 kDirFwd,     kDirFwdLeft,
                                                 kDirLeft,    kDirBwdLeft};
    const int sLo = kFromDegOrder[lo];
    const int sHi = kFromDegOrder[hi];

    // ---- 速度：层间 ----
    //
    // 三档：0（中心 Idle）、walkAt（走环）、runAt（跑环）。
    //   区间 [0, walkAt]        → Idle ↔ 走环
    //   区间 [walkAt, runAt]    → 走环 ↔ 跑环
    //   >= runAt                → 跑环
    const bool hasWalk = m_ringCount > 0;
    const bool hasRun = m_ringCount > 1;
    // "中心"只在有 idle、且速度落在第一段里时参与。
    const float walkAt = m_walkAt > 0.0f ? m_walkAt : m_runAt;
    const float runAt = m_runAt > walkAt ? m_runAt : walkAt;

    if (!hasWalk) {
        // 只有 Idle：速度再大也只能播它（资产缺 8 方向集时的退化）。
        addSample(r, m_idle, 1.0f);
    } else if (s <= walkAt || !hasRun) {
        const float w = (walkAt > 1.0e-5f) ? std::min(s / walkAt, 1.0f) : 1.0f;
        if (w >= 1.0f) {
            addSample(r, ringClip(0, sLo), (1.0f - u) * w);
            addSample(r, ringClip(0, sHi), u * w);
        } else {
            addSample(r, m_idle, 1.0f - w);
            addSample(r, ringClip(0, sLo), (1.0f - u) * w);
            addSample(r, ringClip(0, sHi), u * w);
        }
    } else {
        const float span = std::max(runAt - walkAt, 1.0e-5f);
        const float w = std::clamp((s - walkAt) / span, 0.0f, 1.0f);
        if (w <= 0.0f) {
            addSample(r, ringClip(0, sLo), 1.0f - u);
            addSample(r, ringClip(0, sHi), u);
        } else if (w >= 1.0f) {
            addSample(r, ringClip(1, sLo), 1.0f - u);
            addSample(r, ringClip(1, sHi), u);
        } else {
            addSample(r, ringClip(0, sLo), (1.0f - w) * (1.0f - u));
            addSample(r, ringClip(0, sHi), (1.0f - w) * u);
            addSample(r, ringClip(1, sLo), w * (1.0f - u));
            addSample(r, ringClip(1, sHi), w * u);
        }
    }

    // ---- 归一化 + 主导段 ----
    //
    // 兜底会让某些份额丢掉（方向、层都缺样本时），所以这里一定要重归一化：
    // 否则"权重和 = 0.5"会让采样层混出一个 50% 的姿势 —— 视觉上就是
    // "角色缩了/淡了"，而没人会想到去查样本缺失。
    float sum = 0.0f;
    for (int i = 0; i < r.count; ++i) sum += r.samples[i].weight;
    if (sum <= 1.0e-6f) {
        // 一个可用样本都没有（表里有名字但 clip 实际不存在）。
        r.count = 0;
        return r;
    }
    int mainIdx = 0;
    for (int i = 0; i < r.count; ++i) {
        r.samples[i].weight /= sum;
        if (r.samples[i].weight > r.samples[mainIdx].weight) mainIdx = i;
    }
    r.mainClip = r.samples[mainIdx].clip;
    r.mainWeight = r.samples[mainIdx].weight;

    // 语义槽：名字前缀里有 "_Bwd"/"_Left" 之类不影响"这是走还是跑"，
    // 所以按"这段是跑环还是走环"判 —— 比按名字猜稳。
    r.slot = kSlotIdle;
    if (r.mainClip == m_idle) {
        r.slot = kSlotIdle;
    } else {
        r.slot = kSlotWalk;
        for (int i = 0; i < kDirCount; ++i) {
            if (hasRun && r.mainClip == ringClip(1, i)) {
                r.slot = kSlotRun;
                break;
            }
        }
    }
    return r;
}

BlendSpace2D makeLocomotionSpace2D(const std::vector<std::string>& clipNames,
                                   const std::string& idleClip,
                                   const std::string& walkPrefix,
                                   const std::string& runPrefix, float walkAt,
                                   float runAt) {
    auto has = [&](const std::string& n) {
        return !n.empty() &&
               std::find(clipNames.begin(), clipNames.end(), n) !=
                   clipNames.end();
    };
    auto ringFor = [&](const std::string& prefix) {
        std::vector<std::string> ring(kDirCount);
        int found = 0;
        for (int i = 0; i < kDirCount; ++i) {
            const std::string n = prefix + dirSlotSuffix(i);
            if (has(n)) {
                ring[static_cast<size_t>(i)] = n;
                ++found;
            }
        }
        return std::make_pair(ring, found);
    };

    auto walk = ringFor(walkPrefix);
    auto run = ringFor(runPrefix);

    // 一层环要"至少有 2 个方向"才算可用：只找到 `_Fwd` 一个的时候，二维
    // 插值退化成"永远播 Fwd"，那就该老老实实走一维混合空间（否则日志里
    // 说"在用二维"，实际方向完全不起作用 —— 这种"配置看着开着、功能没
    // 生效"是最难查的一类）。
    if (walk.second < 2) walk.first.clear();
    if (run.second < 2) run.first.clear();

    BlendSpace2D bs;
    bs.setSamples(has(idleClip) ? idleClip : std::string(), walk.first,
                  run.first, walkAt, runAt, walkPrefix, runPrefix);
    return bs;
}

} // namespace animation
