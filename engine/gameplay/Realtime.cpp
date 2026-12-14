// ============================================================
// gameplay/Realtime.cpp —— 实时时间单位 + 判定框（P0-3）
//
// 三组自检（R 冷却 / S 判定框 / T 实时状态）在本文件末尾，与
// `CardTable.cpp` 的 N 组同一条理由：纯函数自检不碰场景，与 `GameplaySelfTest`
// 的 G~Q 组分开，才不会让"一红"同时指着两件事。
// ============================================================

#include "gameplay/Realtime.h"

#include "core/Logger.h"

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

namespace gameplay {

// ---------------------------------------------------------------- 名字互转

const char* hitShapeName(HitShape s) {
    return s == HitShape::Capsule ? "capsule" : "sphere";
}

bool parseHitShape(const std::string& s, HitShape& out) {
    if (s == "sphere" || s == "ball") { out = HitShape::Sphere; return true; }
    if (s == "capsule") { out = HitShape::Capsule; return true; }
    return false;
}

const char* hitRepeatName(HitRepeat r) {
    return r == HitRepeat::Interval ? "interval" : "once";
}

bool parseHitRepeat(const std::string& s, HitRepeat& out) {
    if (s == "once" || s == "single") { out = HitRepeat::Once; return true; }
    if (s == "interval" || s == "repeat") { out = HitRepeat::Interval; return true; }
    return false;
}

const char* const kStatusInvulnerable = "invulnerable";
const char* const kStatusSuperArmor = "superArmor";
const char* const kStatusStun = "stun";

StatusDef realtimeStatus(const std::string& id, float duration) {
    StatusDef d;
    d.id = id;
    d.name = id;
    // ⚠ `turns` 必须是 1 而不是 0：`StatusSet::add()` 拒绝 `turns <= 0`
    //   （"would never tick"）。实时宿主根本不调 `tickTurn()`，所以这个 1
    //   永远不会被减 —— 两个时钟互不干扰的直接后果。
    //   ⚠ 但它不是"回合制的 1 回合"：万一有人在实时宿主里误调了
    //   `tickTurn()`，这个状态会被立刻摘掉。那正是"两个时钟互不干扰"
    //   要防的错法，所以 `RealtimeRuntime` 一行都不调 `tickTurn()`。
    d.turns = 1;
    d.maxStacks = 1;
    d.rule = StackRule::Refresh;
    d.duration = duration > 0.0f ? duration : 0.0f;
    return d;
}

// ---------------------------------------------------------------- 冷却

CooldownState* CooldownSet::find(const std::string& id) {
    for (CooldownState& c : m_list) {
        if (c.id == id) return &c;
    }
    return nullptr;
}

const CooldownState* CooldownSet::find(const std::string& id) const {
    for (const CooldownState& c : m_list) {
        if (c.id == id) return &c;
    }
    return nullptr;
}

bool CooldownSet::start(const std::string& id, float seconds) {
    if (id.empty()) return false;
    if (seconds <= 0.0f) {
        // 见头文件：`<= 0` = 立刻可用（移除），不是报错。
        return remove(id);
    }
    CooldownState* c = find(id);
    if (c) {
        // 覆盖而不是累加。累加的症状是"连按两次技能，冷却变成两倍"。
        c->remaining = seconds;
        c->duration = seconds;
        return true;
    }
    CooldownState n;
    n.id = id;
    n.remaining = seconds;
    n.duration = seconds;
    m_list.push_back(std::move(n));
    return true;
}

int CooldownSet::tick(float dt) {
    if (dt <= 0.0f) return 0;
    int finished = 0;
    for (CooldownState& c : m_list) {
        if (c.remaining <= 0.0f) continue;
        c.remaining -= dt;
        if (c.remaining <= 0.0f) {
            // 夹到 0 而不是留下一个负数：负数会让 `remaining()` 在 UI 上
            // 画出"负的进度"，而 `ready()` 早就是 true 了。
            c.remaining = 0.0f;
            ++finished;
        }
    }
    return finished;
}

bool CooldownSet::ready(const std::string& id) const {
    const CooldownState* c = find(id);
    // ⚠ `<= 0` 而不是 `== 0`：浮点累减永远差一帧。
    return !c || c->remaining <= 0.0f;
}

bool CooldownSet::has(const std::string& id) const { return find(id) != nullptr; }

float CooldownSet::remaining(const std::string& id) const {
    const CooldownState* c = find(id);
    return c ? c->remaining : 0.0f;
}

float CooldownSet::duration(const std::string& id) const {
    const CooldownState* c = find(id);
    return c ? c->duration : 0.0f;
}

void CooldownSet::restore(const CooldownState& s) {
    if (s.id.empty()) return;
    CooldownState* c = find(s.id);
    if (c) { *c = s; return; }
    m_list.push_back(s);
}

bool CooldownSet::remove(const std::string& id) {
    for (std::size_t i = 0; i < m_list.size(); ++i) {
        if (m_list[i].id == id) {
            m_list.erase(m_list.begin() + static_cast<std::ptrdiff_t>(i));
            return true;
        }
    }
    return false;
}

void CooldownSet::clear() { m_list.clear(); }

std::string CooldownSet::line() const {
    std::string s;
    char buf[96];
    for (const CooldownState& c : m_list) {
        std::snprintf(buf, sizeof(buf), "%s=%.2f/%.2f ", c.id.c_str(),
                      static_cast<double>(c.remaining),
                      static_cast<double>(c.duration));
        s += buf;
    }
    if (!s.empty()) s.pop_back();
    return s.empty() ? std::string("(none)") : s;
}

// ---------------------------------------------------------------- 判定框几何

namespace {

inline float clamp01(float v) { return v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v); }

// 线段 P1→P2 与 Q1→Q2 的最近距离平方。
//
// 全部退化情形都**显式**处理（零长度线段 / 平行 / 点-线段），不让除法产生
// NaN：NaN 参与 `<=` 恒为 false，症状是"两个明明重叠的框判成不重叠"，
// 而日志一行错都没有。
float segSegDistSq(const glm::vec3& p1, const glm::vec3& p2,
                   const glm::vec3& q1, const glm::vec3& q2) {
    const glm::vec3 d1 = p2 - p1;
    const glm::vec3 d2 = q2 - q1;
    const glm::vec3 r = p1 - q1;
    const float a = glm::dot(d1, d1);
    const float e = glm::dot(d2, d2);
    const float f = glm::dot(d2, r);

    // 阈值取"长度平方"，不是绝对 epsilon：线段长度可以是 0.001 米
    // （判定框半径也可能是毫米级），绝对阈值会把它们误判成退化。
    constexpr float kEps = 1.0e-12f;

    float s = 0.0f;
    float t = 0.0f;
    if (a <= kEps && e <= kEps) {
        // 两条都是点
        return glm::dot(r, r);
    }
    if (a <= kEps) {
        // P 是点：只优化 t
        t = clamp01(f / e);
    } else {
        const float c = glm::dot(d1, r);
        if (e <= kEps) {
            // Q 是点：只优化 s
            s = clamp01(-c / a);
        } else {
            const float b = glm::dot(d1, d2);
            const float denom = a * e - b * b;
            // 平行（denom≈0）时 s 没有唯一解，取 0 再让下面夹 t / 回修 s。
            if (denom > kEps * a * e) s = clamp01((b * f - c * e) / denom);
            t = (b * s + f) / e;
            if (t < 0.0f) {
                t = 0.0f;
                s = clamp01(-c / a);
            } else if (t > 1.0f) {
                t = 1.0f;
                s = clamp01((b - c) / a);
            }
        }
    }
    const glm::vec3 d = (p1 + d1 * s) - (q1 + d2 * t);
    return glm::dot(d, d);
}

} // namespace

HitShapeWorld hitShapeFromSpec(const HitSpec& spec, const glm::mat4& ownerWorld) {
    HitShapeWorld w;
    const glm::vec3 center =
        glm::vec3(ownerWorld * glm::vec4(spec.offset, 1.0f));

    // 轴取本地 Z 的世界方向（归一化）。**先归一化再乘长度** —— 归一化放在
    // 外面的话，缩放会同时作用于方向与长度，而方向被缩放拉偏就不再是 Z。
    //
    // ⚠⚠ 这里必须取**第 2 列**（`m[2][0..2]`），不是第 2 行（`m[0..2][2]`）：
    //   glm 是**列主序**，`m[c][r]`；"本地 Z 轴在世界里的方向"是矩阵的第 2
    //   列。取第 2 行得到的是**逆变换**的方向 —— 对纯旋转它差一个转置
    //   （方向反了），对非均匀缩放连长度都是错的。
    //   胶囊两端对调在几何上对称，所以**重叠判定不受影响**，于是这个错在
    //   "胶囊打胶囊"的用例里永远看不出来；它只会在"谁用 a/b 的方向做别的
    //   事"（朝向特效 / 刀光方向）时突然变成一个方向反了的特效。
    const glm::vec3 axisCol(ownerWorld[2][0], ownerWorld[2][1], ownerWorld[2][2]);
    const float axisLen = glm::length(axisCol);
    const glm::vec3 axis = axisLen > 1.0e-6f ? (axisCol / axisLen)
                                             : glm::vec3(0.0f, 0.0f, 1.0f);

    // 半径取 XY 两列长度的平均：胶囊沿 Z，径向就在 XY 平面里。
    const float sx = glm::length(glm::vec3(ownerWorld[0][0], ownerWorld[1][0],
                                           ownerWorld[2][0]));
    const float sy = glm::length(glm::vec3(ownerWorld[0][1], ownerWorld[1][1],
                                           ownerWorld[2][1]));
    const float radial = 0.5f * (sx + sy);

    w.radius = spec.radius * radial;
    if (spec.shape == HitShape::Capsule && spec.halfHeight > 0.0f) {
        const float hh = spec.halfHeight * axisLen;
        w.a = center - axis * hh;
        w.b = center + axis * hh;
    } else {
        // 球：a == b 的退化胶囊。
        w.a = center;
        w.b = center;
    }
    return w;
}

float hitShapesDistanceSq(const HitShapeWorld& a, const HitShapeWorld& b) {
    return segSegDistSq(a.a, a.b, b.a, b.b);
}

bool hitShapesOverlap(const HitShapeWorld& atk, const HitShapeWorld& hurt) {
    const float r = atk.radius + hurt.radius;
    if (!(r > 0.0f)) return false;   // 半径都非正（含 NaN）→ 不判
    const float d2 = segSegDistSq(atk.a, atk.b, hurt.a, hurt.b);
    // ⚠ 平方比较、不开 sqrt。`!(d2 <= r*r)` 的写法让 NaN 走 false ——
    // NaN 永远不该被当成"重叠"，否则一个坏矩阵会让判定框打全场。
    return d2 <= r * r;
}

// ---------------------------------------------------------------- 判定运行态

bool hitWindowOpen(const HitSpec& spec, const HitRuntime& rt) {
    if (!rt.active) return false;
    if (rt.elapsed < spec.startTime) return false;
    if (spec.endTime > 0.0f && rt.elapsed >= spec.endTime) return false;
    return true;
}

bool hitWindowExpired(const HitSpec& spec, const HitRuntime& rt) {
    return rt.active && spec.endTime > 0.0f && rt.elapsed >= spec.endTime;
}

bool hitTargetAllowed(const HitSpec& spec, const HitRuntime& rt,
                      std::uint32_t targetId) {
    for (std::size_t i = 0; i < rt.hitIds.size(); ++i) {
        if (rt.hitIds[i] != targetId) continue;
        if (spec.repeat == HitRepeat::Once) return false;
        // Interval：到点才能再吃。
        return rt.elapsed >= rt.hitNextAt[i];
    }
    return true;
}

void hitRecordTarget(const HitSpec& spec, HitRuntime& rt, std::uint32_t targetId) {
    ++rt.hits;
    for (std::size_t i = 0; i < rt.hitIds.size(); ++i) {
        if (rt.hitIds[i] != targetId) continue;
        rt.hitNextAt[i] = rt.elapsed +
                          (spec.repeat == HitRepeat::Interval ? spec.repeatInterval : 0.0f);
        return;
    }
    rt.hitIds.push_back(targetId);
    rt.hitNextAt.push_back(
        rt.elapsed + (spec.repeat == HitRepeat::Interval ? spec.repeatInterval : 0.0f));
}

// ================================================================ 自检

namespace {

int g_rPass = 0;
int g_rFail = 0;

void rtCheck(bool ok, const char* name, const std::string& detail = {}) {
    if (ok) ++g_rPass;
    else ++g_rFail;
    VK_LOG_INFO("GAMEPLAY-TEST %s actual=%d expected=1 tol=0 detail=%s result=%s", name,
                ok ? 1 : 0, detail.c_str(), ok ? "PASS" : "FAIL");
}

std::string f2(float v) {
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%.4f", static_cast<double>(v));
    return buf;
}

HitShapeWorld ball(glm::vec3 c, float r) {
    HitShapeWorld w;
    w.a = c;
    w.b = c;
    w.radius = r;
    return w;
}

HitShapeWorld capsule(glm::vec3 a, glm::vec3 b, float r) {
    HitShapeWorld w;
    w.a = a;
    w.b = b;
    w.radius = r;
    return w;
}

// ---------------------------------------------------------------- R 冷却
void groupCooldown() {
    // R1 start → 不可用、剩余正确
    {
        CooldownSet c;
        c.start("dash", 2.0f);
        rtCheck(!c.ready("dash") && c.has("dash") && c.remaining("dash") == 2.0f &&
                    c.duration("dash") == 2.0f,
                "R1.start-blocks", c.line());
    }
    // R2 推进到期 → 可用
    {
        CooldownSet c;
        c.start("dash", 1.0f);
        c.tick(0.6f);
        const bool mid = !c.ready("dash");
        c.tick(0.5f);
        rtCheck(mid && c.ready("dash") && c.remaining("dash") == 0.0f,
                "R2.tick-expires", c.line());
    }
    // R3 没登记的 id：ready 为真但 has 为假（两者必须能分开）
    {
        CooldownSet c;
        rtCheck(c.ready("never") && !c.has("never") && c.remaining("never") == 0.0f,
                "R3.unknown-is-ready", c.line());
    }
    // R4 `start(id, 0)` = 移除冷却（立刻可用），而不是"冷却 0 秒"
    {
        CooldownSet c;
        c.start("dash", 2.0f);
        const bool removed = c.start("dash", 0.0f);
        rtCheck(removed && !c.has("dash") && c.ready("dash"), "R4.zero-clears", c.line());
    }
    // R5 覆盖而不是累加
    {
        CooldownSet c;
        c.start("dash", 2.0f);
        c.start("dash", 1.0f);
        rtCheck(c.remaining("dash") == 1.0f && c.duration("dash") == 1.0f &&
                    c.size() == 1,
                "R5.override-not-accumulate", c.line());
    }
    // R6 restore 不覆盖 duration（读档后读条不能变 1/1）
    {
        CooldownSet c;
        CooldownState s;
        s.id = "dash";
        s.remaining = 1.0f;
        s.duration = 5.0f;
        c.restore(s);
        rtCheck(c.remaining("dash") == 1.0f && c.duration("dash") == 5.0f,
                "R6.restore-keeps-duration", c.line());
    }
    // R7 帧率无关：1 秒冷却，30fps 与 60fps 都在同一时刻转好
    {
        auto run = [](float dt) {
            CooldownSet c;
            c.start("dash", 1.0f);
            int frames = 0;
            while (!c.ready("dash") && frames < 1000) {
                c.tick(dt);
                ++frames;
            }
            return frames * dt;
        };
        const float t30 = run(1.0f / 30.0f);
        const float t60 = run(1.0f / 60.0f);
        // 容差 = 各自一帧（累减是"过了才转好"，两档帧率必然差在一帧以内）
        rtCheck(std::fabs(t30 - 1.0f) <= 1.0f / 30.0f + 1e-4f &&
                    std::fabs(t60 - 1.0f) <= 1.0f / 60.0f + 1e-4f,
                "R7.framerate-independent", "t30=" + f2(t30) + " t60=" + f2(t60));
    }
    // R8 dt <= 0 不推进（顿帧 / 暂停）
    {
        CooldownSet c;
        c.start("dash", 1.0f);
        const int n = c.tick(0.0f) + c.tick(-0.5f);
        rtCheck(n == 0 && c.remaining("dash") == 1.0f, "R8.nonpositive-dt-noop", c.line());
    }
    // R9 确定性：同样操作两份，line() 逐字相同（vector 而不是 unordered_map）
    {
        auto build = [] {
            CooldownSet c;
            c.start("b", 2.0f);
            c.start("a", 1.0f);
            c.start("c", 3.0f);
            c.tick(0.5f);
            return c.line();
        };
        rtCheck(build() == build(), "R9.deterministic-order", build());
    }
}

// ---------------------------------------------------------------- S 判定框
void groupHitbox() {
    // S1 球-球：边界两侧各取一点（**恰好边界上的点不能当判据** —— 浮点
    //    往返误差会让它随机翻面）。
    {
        const bool inside = hitShapesOverlap(ball({0, 0, 0}, 1.0f), ball({1.5f, 0, 0}, 1.0f));
        const bool outside = hitShapesOverlap(ball({0, 0, 0}, 1.0f), ball({2.5f, 0, 0}, 1.0f));
        rtCheck(inside && !outside, "S1.sphere-sphere");
    }
    // S2 胶囊-胶囊（平行、相距 1 米、半径各 0.5 → 恰好贴上；取 0.9 / 1.1）
    {
        const bool near = hitShapesOverlap(capsule({0, 0, -1}, {0, 0, 1}, 0.5f),
                                           capsule({0.9f, 0, -1}, {0.9f, 0, 1}, 0.5f));
        const bool far = hitShapesOverlap(capsule({0, 0, -1}, {0, 0, 1}, 0.5f),
                                          capsule({1.1f, 0, -1}, {1.1f, 0, 1}, 0.5f));
        rtCheck(near && !far, "S2.capsule-parallel");
    }
    // S3 交叉胶囊（X 形）：中点最近
    {
        const bool cross = hitShapesOverlap(capsule({-1, 0, 0}, {1, 0, 0}, 0.3f),
                                            capsule({0, -1, 0}, {0, 1, 0}, 0.3f));
        // 错开：一条在 z=5
        const bool apart = hitShapesOverlap(capsule({-1, 0, 0}, {1, 0, 0}, 0.3f),
                                            capsule({0, -1, 5}, {0, 1, 5}, 0.3f));
        rtCheck(cross && !apart, "S3.capsule-cross");
    }
    // S4 退化胶囊（零长度）= 球，且**不产生 NaN**
    {
        const float d2 = hitShapesDistanceSq(capsule({0, 0, 0}, {0, 0, 0}, 1.0f),
                                             capsule({1, 0, 0}, {1, 0, 0}, 1.0f));
        const bool ok = std::isfinite(d2) && std::fabs(d2 - 1.0f) < 1e-4f;
        rtCheck(ok, "S4.degenerate-no-nan", "d2=" + f2(d2));
    }
    // S5 平行线段（denom≈0）不产生 NaN
    {
        const float d2 = hitShapesDistanceSq(capsule({0, 0, 0}, {0, 0, 10}, 0.5f),
                                             capsule({2, 0, 0}, {2, 0, 10}, 0.5f));
        const bool ok = std::isfinite(d2) && std::fabs(d2 - 4.0f) < 1e-3f;
        rtCheck(ok, "S5.parallel-no-nan", "d2=" + f2(d2));
    }
    // S6 NaN 形状**永不命中**（一个坏矩阵不该让判定框打全场）；而半径 0 的
    //    形状是正常的"一个点"，落在球里就该命中 —— 两者别混成一条判据。
    {
        HitShapeWorld nan;
        nan.a = glm::vec3(std::nanf(""), 0.0f, 0.0f);
        nan.b = nan.a;
        nan.radius = 1.0f;
        const bool nanHits = hitShapesOverlap(nan, ball({0, 0, 0}, 1.0f));
        const bool pointHits = hitShapesOverlap(ball({0, 0, 0}, 0.0f), ball({0, 0, 0}, 1.0f));
        const bool pointMisses = hitShapesOverlap(ball({5, 0, 0}, 0.0f), ball({0, 0, 0}, 1.0f));
        rtCheck(!nanHits, "S6a.nan-never-hits");
        rtCheck(pointHits && !pointMisses, "S6b.zero-radius-is-a-point");
    }
    // S7 hitShapeFromSpec：缩放放大 + 旋转转向
    {
        HitSpec spec;
        spec.shape = HitShape::Capsule;
        spec.radius = 0.5f;
        spec.halfHeight = 1.0f;
        spec.offset = glm::vec3(0.0f, 0.0f, 1.0f);
        // 缩放 2 倍：半径 1.0、半高 2.0、中心 z = 2
        glm::mat4 m(1.0f);
        m = glm::scale(m, glm::vec3(2.0f, 2.0f, 2.0f));
        const HitShapeWorld w = hitShapeFromSpec(spec, m);
        const bool scaleOk = std::fabs(w.radius - 1.0f) < 1e-4f &&
                             std::fabs(w.a.z - 0.0f) < 1e-4f &&
                             std::fabs(w.b.z - 4.0f) < 1e-4f;
        // 绕 X 转 90°：本地 Z 不再指向世界 Z。
        // ⚠ 判据看的是**轴方向**（`b - a`），不是 `b` 的绝对值 —— `offset`
        //   本身也沿本地 Z，被同一个旋转推了一段，绝对值里混了两件事。
        // ⚠ 也**不钉符号**（`+Y` 还是 `-Y` 取决于 `glm::rotate` 的手性约定）。
        glm::mat4 r(1.0f);
        r = glm::rotate(r, 1.5707963f, glm::vec3(1.0f, 0.0f, 0.0f));
        const HitShapeWorld w2 = hitShapeFromSpec(spec, r);
        const glm::vec3 dir2 = w2.b - w2.a;
        const bool rotOk = std::fabs(std::fabs(dir2.y) - 2.0f) < 1e-3f &&
                           std::fabs(dir2.z) < 1e-3f;
        rtCheck(scaleOk, "S7a.scale-applies", "r=" + f2(w.radius) + " bz=" + f2(w.b.z));
        rtCheck(rotOk, "S7b.rotation-turns-axis",
                "dy=" + f2(dir2.y) + " dz=" + f2(dir2.z));

        // S7c **非均匀缩放**下轴长取第 2 列（不是第 2 行）：
        //   缩放 (1,1,3) + 绕 X 转 90°。正确实现：轴长 = 3 → |b-a| = 2*1*3 = 6。
        //   取第 2 行的错误实现会给 2（长度被转置掉）。这条是唯一能钉住
        //   "列 vs 行"的判据 —— 纯旋转 / 均匀缩放下两者看不出差别。
        glm::mat4 nr(1.0f);
        nr = glm::rotate(nr, 1.5707963f, glm::vec3(1.0f, 0.0f, 0.0f));
        nr = glm::scale(nr, glm::vec3(1.0f, 1.0f, 3.0f));
        const HitShapeWorld w3 = hitShapeFromSpec(spec, nr);
        const float len3 = glm::length(w3.b - w3.a);
        rtCheck(std::fabs(len3 - 6.0f) < 1e-3f, "S7c.axis-uses-column",
                "len=" + f2(len3));
    }
    // S8 判定窗口：前摇 / 到期 / 不自动结束
    {
        HitSpec spec;
        spec.startTime = 0.2f;
        spec.endTime = 0.5f;
        HitRuntime rt;
        rt.active = true;
        rt.elapsed = 0.1f;
        const bool before = hitWindowOpen(spec, rt);
        rt.elapsed = 0.3f;
        const bool inside = hitWindowOpen(spec, rt);
        rt.elapsed = 0.5f;
        const bool after = hitWindowOpen(spec, rt);
        const bool expired = hitWindowExpired(spec, rt);
        HitSpec endless = spec;
        endless.endTime = 0.0f;
        rt.elapsed = 99.0f;
        const bool neverEnds = hitWindowOpen(endless, rt) && !hitWindowExpired(endless, rt);
        rtCheck(!before && inside && !after && expired && neverEnds, "S8.window");
    }
    // S9 去重 Once：同一个目标第二次不 allowed；reset 后重新 allowed
    {
        HitSpec spec;
        spec.repeat = HitRepeat::Once;
        HitRuntime rt;
        rt.active = true;
        const bool first = hitTargetAllowed(spec, rt, 7u);
        hitRecordTarget(spec, rt, 7u);
        const bool second = hitTargetAllowed(spec, rt, 7u);
        const bool other = hitTargetAllowed(spec, rt, 8u);
        rt.reset();
        rt.active = true;
        const bool again = hitTargetAllowed(spec, rt, 7u);
        rtCheck(first && !second && other && again, "S9.dedupe-once",
                "hits=" + std::to_string(rt.hits));
    }
    // S10 去重 Interval：到点才能再吃
    {
        HitSpec spec;
        spec.repeat = HitRepeat::Interval;
        spec.repeatInterval = 0.5f;
        HitRuntime rt;
        rt.active = true;
        rt.elapsed = 1.0f;
        hitRecordTarget(spec, rt, 7u);
        rt.elapsed = 1.2f;
        const bool tooSoon = hitTargetAllowed(spec, rt, 7u);
        rt.elapsed = 1.6f;
        const bool ok = hitTargetAllowed(spec, rt, 7u);
        rtCheck(!tooSoon && ok, "S10.dedupe-interval");
    }
    // S11 未激活的判定框不开窗
    {
        HitSpec spec;
        HitRuntime rt;
        rt.elapsed = 0.0f;
        rtCheck(!hitWindowOpen(spec, rt), "S11.inactive-closed");
    }
}

// ---------------------------------------------------------------- T 实时状态
void groupRealtimeStatus() {
    // T1 realtimeStatus 的形状
    {
        const StatusDef d = realtimeStatus(kStatusInvulnerable, 0.5f);
        rtCheck(d.id == "invulnerable" && d.duration == 0.5f && d.turns == 1 &&
                    d.tickInterval == 0.0f,
                "T1.realtime-status-shape");
    }
    // T2 tickTime 推进秒级寿命、到期移除
    {
        StatusSet set;
        set.add(realtimeStatus("burn", 1.0f));
        set.tickTime(0.5f);
        const bool alive = set.has("burn") && std::fabs(set.secondsLeft("burn") - 0.5f) < 1e-4f;
        set.tickTime(0.6f);
        rtCheck(alive && !set.has("burn"), "T2.seconds-expire");
    }
    // T3 两个时钟互不干扰：tickTime 不减 turnsLeft，tickTurn 不减 secondsLeft
    {
        StatusDef d;
        d.id = "both";
        d.turns = 3;
        d.duration = 3.0f;
        StatusSet set;
        set.add(d);
        set.tickTime(1.0f);
        const int turnsAfterTime = set.turnsLeft("both");
        set.tickTurn();
        const float secondsAfterTurn = set.secondsLeft("both");
        rtCheck(turnsAfterTime == 3 && std::fabs(secondsAfterTurn - 2.0f) < 1e-4f,
                "T3.clocks-independent",
                "turns=" + std::to_string(turnsAfterTime) + " sec=" + f2(secondsAfterTurn));
    }
    // T4 跳伤帧率无关（30fps 与 60fps 在 1 秒内跳的次数相同）
    {
        auto count = [](float dt) {
            StatusDef d;
            d.id = "burn";
            d.turns = 1;
            d.duration = 10.0f;
            d.dotPerTurn = 2.0f;
            d.tickInterval = 0.1f;
            StatusSet set;
            set.add(d);
            int n = 0;
            const int frames = static_cast<int>(1.0f / dt + 0.5f);
            for (int i = 0; i < frames; ++i) n += static_cast<int>(set.tickTime(dt).size());
            return n;
        };
        const int n30 = count(1.0f / 30.0f);
        const int n60 = count(1.0f / 60.0f);
        // 1 秒 / 0.1 = 10 跳。容差 1（累加器跨帧边界时会差一跳）
        rtCheck(std::abs(n30 - 10) <= 1 && std::abs(n60 - 10) <= 1 && n30 == n60,
                "T4.dot-framerate-independent",
                "n30=" + std::to_string(n30) + " n60=" + std::to_string(n60));
    }
    // T5 到期那一跳照常结算（与 tickTurn 同语义：先收集后推进）
    {
        StatusDef d;
        d.id = "burn";
        d.turns = 1;
        d.duration = 0.15f;
        d.dotPerTurn = 3.0f;
        d.tickInterval = 0.1f;
        StatusSet set;
        set.add(d);
        set.tickTime(0.1f);                     // 第一跳
        const std::size_t last = set.tickTime(0.1f).size();   // 第二跳 + 到期
        rtCheck(last == 1 && !set.has("burn"), "T5.expiring-tick-still-dots",
                "last=" + std::to_string(last));
    }
    // T6 Refresh 刷新 secondsLeft（与 turnsLeft 同一条 max 规则）
    {
        StatusSet set;
        set.add(realtimeStatus("burn", 3.0f));
        set.tickTime(2.0f);
        set.add(realtimeStatus("burn", 3.0f));
        const float left = set.secondsLeft("burn");
        rtCheck(std::fabs(left - 3.0f) < 1e-4f, "T6.refresh-extends-seconds", f2(left));
    }
    // T7 restore 原样恢复秒数与累加器（不按 def 重算）
    {
        StatusDef d;
        d.id = "burn";
        d.turns = 1;
        d.duration = 5.0f;
        d.dotPerTurn = 1.0f;
        d.tickInterval = 1.0f;
        StatusSet set;
        const bool ok = set.restore(d, 1, 1, 1.25f, 0.6f);
        const float sec = set.secondsLeft("burn");
        const float acc = set.at(0).tickAccum;
        rtCheck(ok && std::fabs(sec - 1.25f) < 1e-4f && std::fabs(acc - 0.6f) < 1e-4f,
                "T7.restore-keeps-progress", "sec=" + f2(sec) + " acc=" + f2(acc));
    }
    // T8 tickInterval <= 0 的状态在实时里**不跳伤**（回合制 dot 不被吃掉）
    {
        StatusDef d;
        d.id = "poison";
        d.turns = 3;
        d.dotPerTurn = 5.0f;      // 回合制的毒
        d.duration = 10.0f;       // 但有秒级寿命
        StatusSet set;
        set.add(d);
        const std::size_t dots = set.tickTime(5.0f).size();
        rtCheck(dots == 0 && set.has("poison"), "T8.turn-dot-not-eaten-by-time",
                "dots=" + std::to_string(dots));
    }
    // T9 dt <= 0 不推进
    {
        StatusSet set;
        set.add(realtimeStatus("burn", 1.0f));
        const std::size_t dots = set.tickTime(0.0f).size();
        rtCheck(dots == 0 && std::fabs(set.secondsLeft("burn") - 1.0f) < 1e-4f,
                "T9.nonpositive-dt-noop");
    }
    // T10 一次调用最多补 kMaxDotsPerStatus 跳，且累加器清零（不欠账）
    {
        StatusDef d;
        d.id = "burn";
        d.turns = 1;
        d.duration = 1000.0f;
        d.dotPerTurn = 1.0f;
        d.tickInterval = 0.001f;
        StatusSet set;
        set.add(d);
        const std::size_t n = set.tickTime(10.0f).size();   // 本该 10000 跳
        const float acc = set.at(0).tickAccum;
        rtCheck(n == static_cast<std::size_t>(StatusSet::kMaxDotsPerStatus) && acc == 0.0f,
                "T10.dot-clamp-no-debt", "n=" + std::to_string(n) + " acc=" + f2(acc));
    }
}

} // namespace

int runRealtimeSelfTest(int* passOut) {
    g_rPass = 0;
    g_rFail = 0;
    VK_LOG_INFO("== selftest: realtime (P0-3 cooldown / hitbox / duration) ==");
    groupCooldown();
    groupHitbox();
    groupRealtimeStatus();
    if (passOut) *passOut = g_rPass;
    return g_rFail;
}

} // namespace gameplay
