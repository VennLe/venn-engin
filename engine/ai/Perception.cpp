// ============================================================
// ai/Perception.cpp —— 感知纯几何实现（P0-2）
// ============================================================

#include "ai/Perception.h"

#include <cmath>

namespace ai {

namespace {
constexpr float kPi = 3.14159265358979323846f;
constexpr float kDegToRad = kPi / 180.0f;
} // namespace

bool aiInViewCone(float eyeX, float eyeY, float eyeZ, float fwdX, float fwdY, float fwdZ,
                  float tx, float ty, float tz, const PerceptionParams& p) {
    const float dx = tx - eyeX;
    const float dy = ty - eyeY;
    const float dz = tz - eyeZ;

    // 垂直容差**先**判：楼上的敌人不该"看见"楼下的目标，而且这条比角度便宜。
    if (p.verticalTolerance > 0.0f && std::fabs(dz) > p.verticalTolerance) return false;

    const float distSq = dx * dx + dy * dy + dz * dz;
    if (p.viewDistance > 0.0f && distSq > p.viewDistance * p.viewDistance) return false;

    const float dist = std::sqrt(distSq);

    // 贴身：不看角度（被摸到了）。距离为 0 时也走这条（否则要除以 0）。
    if (p.proximity > 0.0f && dist <= p.proximity) return true;

    // 半角 >= 180° = 全向，只剩距离（与垂直容差，上面已判）。
    if (p.viewHalfAngle >= 180.0f) return true;
    if (p.viewHalfAngle <= 0.0f) return false;

    // 角度判定用**点积**，不用 acos：cos 在 [0,180°] 单调，符号比较即可，
    // 省一次反三角。阈值 = cos(halfAngle)。
    const float cosLimit = std::cos(p.viewHalfAngle * kDegToRad);
    if (dist <= 1e-6f) return true;   // 重合：算看得见（避免 0/0）
    const float dot = (dx * fwdX + dy * fwdY + dz * fwdZ) / dist;
    return dot >= cosLimit;
}

PerceptionResult aiPerceive(const PerceptionParams& p, const PerceptionState& state,
                            float eyeX, float eyeY, float eyeZ, float fwdX, float fwdY,
                            float fwdZ, const std::vector<PerceiveTarget>& targets,
                            const OcclusionFn& occluded, float dt) {
    PerceptionResult r;
    // 记忆沿用上一帧的结果由调用方保留（`r` 是新算的），所以这里只管
    // "这一帧看不看得见"；记忆的保留在下面按 `state.clock` 判断。
    const float now = state.clock + (dt > 0.0f ? dt : 0.0f);

    int bestIdx = -1;
    float bestDist = 0.0f;
    for (std::size_t i = 0; i < targets.size(); ++i) {
        const PerceiveTarget& t = targets[i];
        if (!t.hostile) continue;   // 友军不参与"发现"
        if (!aiInViewCone(eyeX, eyeY, eyeZ, fwdX, fwdY, fwdZ, t.x, t.y, t.z, p)) continue;

        // 遮挡：空回调 = 不判。
        if (occluded && occluded(eyeX, eyeY, eyeZ, t.x, t.y, t.z)) continue;

        const float dx = t.x - eyeX;
        const float dy = t.y - eyeY;
        const float dz = t.z - eyeZ;
        const float d = std::sqrt(dx * dx + dy * dy + dz * dz);

        // 最近者胜；**严格小于**才换 —— 一样近时保留先来的（下标小），
        // 这就是确定性的来源（与 RVO 的双键 tie-break 同一纪律）。
        if (bestIdx < 0 || d < bestDist) {
            bestIdx = static_cast<int>(i);
            bestDist = d;
        }
    }

    if (bestIdx >= 0) {
        const PerceiveTarget& t = targets[static_cast<std::size_t>(bestIdx)];
        r.visible = true;
        r.targetId = t.entityId;
        r.targetGen = t.entityGen;
        r.targetDist = bestDist;
        r.lastSeenX = t.x;
        r.lastSeenY = t.y;
        r.lastSeenZ = t.z;
        r.lastSeenTime = now;
        r.hasLastSeen = true;
        return r;
    }

    // 看不见。记忆由调用方通过 `aiMergeMemory` 保留（见下）。
    r.visible = false;
    return r;
}

bool aiMemoryExpired(const PerceptionParams& p, const PerceptionState& state,
                     const PerceptionResult& r) {
    if (!r.hasLastSeen) return true;
    if (p.memorySeconds <= 0.0f) return true;   // 不记忆
    return (state.clock - r.lastSeenTime) > p.memorySeconds;
}

PerceptionResult aiCarryMemory(const PerceptionParams& p, const PerceptionState& state,
                               const PerceptionResult& prev, PerceptionResult fresh) {
    if (fresh.visible) return fresh;   // 看得见：记忆就是这一帧的
    if (aiMemoryExpired(p, state, prev)) {
        fresh.hasLastSeen = false;
        return fresh;
    }
    // 看不见但还记得：沿用 prev 的位置与时刻，`visible` 保持 false。
    fresh.visible = false;
    fresh.targetId = 0xFFFFFFFFu;
    fresh.targetGen = 0;
    fresh.targetDist = 0.0f;
    fresh.lastSeenX = prev.lastSeenX;
    fresh.lastSeenY = prev.lastSeenY;
    fresh.lastSeenZ = prev.lastSeenZ;
    fresh.lastSeenTime = prev.lastSeenTime;
    fresh.hasLastSeen = true;
    return fresh;
}

void aiWriteBlackboard(const PerceptionResult& r, Blackboard& bb) {
    bb.setBool("visible", r.visible);
    bb.set("target", BtValue::entity(r.visible ? r.targetId : 0xFFFFFFFFu,
                                     r.visible ? r.targetGen : 0u));
    bb.setNumber("targetDist", r.visible ? r.targetDist : 0.0f);
    bb.setBool("hasLastSeen", r.hasLastSeen);
    if (r.hasLastSeen) {
        bb.set("lastSeenPos", BtValue::vec3(r.lastSeenX, r.lastSeenY, r.lastSeenZ));
        bb.setNumber("lastSeenTime", r.lastSeenTime);
    } else {
        // 没有记忆时把键**删掉**而不是写 0 —— 留着上一次的 lastSeenPos 会让
        // "回最后位置"节点走到一个早已无关的地方。
        bb.erase("lastSeenPos");
        bb.erase("lastSeenTime");
    }
}

} // namespace ai
