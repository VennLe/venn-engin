// ============================================================
// assetio/AutoRig.cpp —— 一键自动绑骨（静态人形网格 → 骨架 + 权重）
//
// 实现思路见 AutoRig.h 的文件头。这里只补三条**踩过才知道**的实现约定：
//
//   1. 薄层质心的 z 是**名义高度**，不是质心算出来的 z。
//      一条 1 cm 厚的层，其质心 z 就在层中心 —— 但那是"这层在哪里"，
//      不是"关节在哪里"。关节 z 用解剖比例给，横向位置才用质心。
//   2. 躯干薄层必须**掐掉手臂**（|lat| 上限），否则肩部那一层的质心
//      会被两条手臂拽到身体外侧，脊柱整根歪掉。
//   3. 距离反比的权重**必须分区闸门**。T-pose 下左手指尖与右腿的球面
//      距离只有 ~0.4 m，不闸门的话抬左手会把右腿带走 —— 这是所有
//      "距离权重"实现的第一号翻车点。
// ============================================================

#include "assetio/AutoRig.h"

#include <glm/gtc/matrix_inverse.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <unordered_map>

#include <nlohmann/json.hpp>

namespace assetio {

namespace {

// 点到线段的最短距离
float distPointSegment(const glm::vec3& p, const glm::vec3& a,
                       const glm::vec3& b) {
    const glm::vec3 ab = b - a;
    const float len2 = glm::dot(ab, ab);
    if (len2 < 1.0e-12f) return glm::length(p - a);
    float t = glm::dot(p - a, ab) / len2;
    t = std::clamp(t, 0.0f, 1.0f);
    return glm::length(p - (a + ab * t));
}

// shortest-arc 四元数：把单位向量 from 转到 to（避免拉 GTX 扩展头）。
// from ≈ -to 的奇异情形由调用方保证不出现（零长骨段已另路处理）。
glm::quat quatFromTo(const glm::vec3& from, const glm::vec3& to) {
    const glm::vec3 axis = glm::cross(from, to);
    const float w = 1.0f + glm::dot(from, to);
    glm::quat q;
    if (w < 1.0e-6f) {
        // 反向：任取一条与 from 正交的轴转 180°
        glm::vec3 orth = std::fabs(from.x) < 0.9f
                             ? glm::vec3(1.0f, 0.0f, 0.0f)
                             : glm::vec3(0.0f, 1.0f, 0.0f);
        orth = glm::normalize(glm::cross(from, orth));
        q = glm::quat(0.0f, orth);
    } else {
        q = glm::quat(w, axis);   // glm::quat(w, x, y, z) 不归一化也行，
    }                             // 但 shortest-arc 后必须归一化
    return glm::normalize(q);
}

// 四元数旋转向量（v' = q · v · q⁻¹，避免拉 GTX 扩展头）
glm::vec3 quatRotate(const glm::quat& q, const glm::vec3& v) {
    const glm::vec3 u(q.x, q.y, q.z);
    return v + 2.0f * glm::cross(u, glm::cross(u, v) + q.w * v);
}

// 把子网格变换烘进顶点，transform 置单位阵。
// 法线用**逆转置**：非均匀缩放（fbx 里很常见，cm→m 的 100 倍就属于此类）
// 下直接用 mat3(T) 会把法线拉歪，光照立刻不对。
void bakeTransforms(SourceModel& model) {
    for (SourceSubMesh& sm : model.subMeshes) {
        const glm::mat4& m = sm.transform;
        const bool identity =
            m[0][0] == 1.0f && m[1][1] == 1.0f && m[2][2] == 1.0f &&
            m[3][0] == 0.0f && m[3][1] == 0.0f && m[3][2] == 0.0f &&
            m[0][1] == 0.0f && m[0][2] == 0.0f && m[1][0] == 0.0f &&
            m[1][2] == 0.0f && m[2][0] == 0.0f && m[2][1] == 0.0f;
        if (identity) continue;

        const glm::mat3 nrm(glm::inverseTranspose(glm::mat3(m)));
        for (Vertex& v : sm.vertices) {
            const glm::vec3 p = glm::vec3(
                m * glm::vec4(glm::vec3(v.pos[0], v.pos[1], v.pos[2]), 1.0f));
            v.pos[0] = p.x;
            v.pos[1] = p.y;
            v.pos[2] = p.z;
            glm::vec3 n = nrm * glm::vec3(v.normal[0], v.normal[1], v.normal[2]);
            const float l = glm::length(n);
            n = (l > 1.0e-6f) ? n / l : glm::vec3(0.0f, 0.0f, 1.0f);
            v.normal[0] = n.x;
            v.normal[1] = n.y;
            v.normal[2] = n.z;
        }
        sm.transform = glm::mat4(1.0f);
    }
}

struct SliceStats {
    int n = 0;
    glm::vec3 centroid{0.0f};
};

} // namespace

// ------------------------------------------------------------
// 1D 密度主带 —— 道具会把量测撑爆（导出，Ingest 也用）
//
// 现场复现：Q 版角色（身高 1.56 m）手持一把**悬浮在头顶上方的长柄伞**，
// 伞尖到 3.25 m。全顶点 AABB 的高度 = 3.41 m，拿它当身高的后果是：
// 解剖比例表（肩 0.795H、颈 0.829H、头 0.886H）把整条手臂与头颈链
// 放到了**伞的区域**（比真实头顶还高 1 m），于是"顶点找最近骨段"
// 把脸绑到了小腿、头发绑到了脚背——绑定自检（写入=计算）完全通过，
// 渲染出来却是一具"脚长在脸上"的怪物。这类错误在日志里与"绑对了"
// 不可区分，必须**在量测源头**就把道具排掉。
//
// 做法：沿轴建 128 bin 直方图，从最密 bin 向两侧扩展。人体本体是
// 一团**连续分布**（每一层都有大量顶点），道具与本体之间有一段
// **真空隙**（悬浮伞的伞柄底与头顶之间空了 0.15 m ≈ 6 个 bin）。
// 遇到"连续 kGapBins 个密度 < 峰值 2%"的 bin 就停。阈值取 2% 而不是
// 更高：本体最薄的地方（头顶尖梢、脚踝）密度也有峰值的 4~20%，
// 而道具 bin 通常只有 3~5% —— 前者不能断，后者只在**真缝隙**处断。
MassBand dominantBand(const std::vector<float>& vals, float vLo, float vHi) {
    constexpr int kBins = 128;
    constexpr int kGapBins = 4;        // ≈3% 跨度的连续空隙即断
    constexpr float kCutFrac = 0.02f;  // 相对峰值密度的截断线
    MassBand r;
    if (!(vHi > vLo) || vals.empty()) {
        r.lo = vLo;
        r.hi = vHi;
        r.inside = static_cast<int>(vals.size());
        return r;
    }
    std::array<int, kBins> h{};
    const float inv = static_cast<float>(kBins) / (vHi - vLo);
    for (float v : vals) {
        int b = static_cast<int>((v - vLo) * inv);
        b = std::clamp(b, 0, kBins - 1);
        ++h[static_cast<std::size_t>(b)];
    }
    const int peak = static_cast<int>(
        std::max_element(h.begin(), h.end()) - h.begin());
    const float cut =
        static_cast<float>(h[static_cast<std::size_t>(peak)]) * kCutFrac;
    int loBin = peak;
    int gap = 0;
    for (int b = peak - 1; b >= 0; --b) {
        if (static_cast<float>(h[static_cast<std::size_t>(b)]) >= cut) {
            loBin = b;
            gap = 0;
        } else if (++gap >= kGapBins) {
            break;
        }
    }
    int hiBin = peak;
    gap = 0;
    for (int b = peak + 1; b < kBins; ++b) {
        if (static_cast<float>(h[static_cast<std::size_t>(b)]) >= cut) {
            hiBin = b;
            gap = 0;
        } else if (++gap >= kGapBins) {
            break;
        }
    }
    const float span = vHi - vLo;
    r.lo = vLo + span * static_cast<float>(loBin) / static_cast<float>(kBins);
    r.hi = vLo + span * static_cast<float>(hiBin + 1) / static_cast<float>(kBins);
    for (float v : vals)
        if (v >= r.lo && v <= r.hi) ++r.inside;
    return r;
}

namespace {

// 关节定义表：名字 + 父下标。下标递增（父恒在子之前，于是 topoOrder
// 就是 0..n-1，不需要再排）。
//
// 名字 = **UE5 Mannequin 的骨名**（`SK_Mannequin.uasset` 里那套：`pelvis` /
// `spine_01..03` / `clavicle_l` … `ball_r`）。这一条是整个"UE 方案"的
// 地基，不是命名口味：
//   · UE 的动画、Control Rig、挂点、Retarget Manager 全按这套名字找骨；
//   · 引擎的重定向层（`character/MannequinSkeleton`）的第一候选也是这套。
// 名字对得上 → `--autorig` 直接产出一具 Mannequin，装配时**不需要改名**，
// 只追加 UE 表里多出来的 12 根（spine_04/05、neck_02、ik_*、weapon_*）。
// 名字用的是别家那套（`Hips` / `LeftUpLeg`）→ 每次装配都要整体改名一次，
// 多一层会错的地方，而且错法是"某根骨没对上、姿势歪一格"，很难在日志里
// 看出是命名问题。
//
// `head_top` 是唯一一根 UE 没有的辅助骨：颅顶需要一根"末端桩"，
// 否则头顶与头发会被 `head` 那根短骨段拽走。UE 那边靠手工刷权重和 morph
// 解决，自动绑骨没有那个自由度，所以留着它 —— 重定向时按辅助骨原样保留。
struct JointDef {
    const char* name;
    int parent;
};

const JointDef kDefs[] = {
    {"pelvis", -1},        {"spine_01", 0},       {"spine_02", 1},
    {"spine_03", 2},       {"neck_01", 3},        {"head", 4},
    {"head_top", 5},       {"clavicle_l", 3},     {"upperarm_l", 7},
    {"lowerarm_l", 8},     {"hand_l", 9},         {"clavicle_r", 3},
    {"upperarm_r", 11},    {"lowerarm_r", 12},    {"hand_r", 13},
    {"thigh_l", 0},        {"calf_l", 15},        {"foot_l", 16},
    {"ball_l", 17},        {"thigh_r", 0},        {"calf_r", 19},
    {"foot_r", 20},        {"ball_r", 21},
};
constexpr int kJointCount = static_cast<int>(sizeof(kDefs) / sizeof(kDefs[0]));
constexpr int kHandR = 14;   // kDefs 里 hand_r 的下标（手持道具的挂点）

} // namespace

bool autoRigHumanoid(SourceModel& model, const AutoRigOptions& opt,
                     AutoRigReport* report, std::string* error) {
    auto fail = [&](const char* why) {
        if (error) *error = why;
        return false;
    };

    if (model.subMeshes.empty()) return fail("no_mesh");
    if (!model.joints.empty() && !opt.overwriteExisting)
        return fail("already_rigged (pass overwriteExisting to force)");
    if (opt.maxInfluences < 1 || opt.maxInfluences > 4)
        return fail("maxInfluences 必须在 1..4 之间（渲染管线固定 4 槽）");

    if (opt.bakeTransforms) bakeTransforms(model);

    // ---- 收集世界坐标（烘过之后就是顶点自己的坐标）----
    std::vector<glm::vec3> P;
    P.reserve(model.vertexCount());
    for (const SourceSubMesh& sm : model.subMeshes)
        for (const Vertex& v : sm.vertices)
            P.push_back(glm::vec3(v.pos[0], v.pos[1], v.pos[2]));
    if (P.size() < 200) return fail("too_few_vertices");

    // ---- ① 量测（主质量法）----
    //
    // 全顶点 AABB 只做**初量**。骨架比例（身高、臂展、朝向、薄层）的
    // 量测一律只用**主质量带**内的顶点 —— 见 dominantRange 的注释：
    // 悬浮伞把 AABB 撑到 3.41 m，而本体只有 1.56 m，比例表一错，
    // 后面每一步都错得理直气壮。
    glm::vec3 glo(1.0e30f), ghi(-1.0e30f);
    for (const glm::vec3& p : P) {
        glo = glm::min(glo, p);
        ghi = glm::max(ghi, p);
    }

    // 第一带：沿 Z（身高轴）截掉"举过头顶的道具"与"拖出很远的披风尖"
    std::vector<float> zs;
    zs.reserve(P.size());
    for (const glm::vec3& p : P) zs.push_back(p.z);
    MassBand zR = dominantBand(zs, glo.z, ghi.z);

    // 后面权重段还要拿 aR 判"带外"（道具聚合绑定），所以放函数级
    std::vector<glm::vec3> measured;
    int measuredArmAxis = 0;
    MassBand aR;

    // 臂展轴：在 **Z 带内**的顶点上判（伞面在 XY 上的展开不会再来捣乱
    // —— T-pose 臂展沿臂轴 ≈ 1.0 m，伞面残留 ≈ ±0.45，谁长谁是臂轴）
    {
        glm::vec3 blo(1.0e30f), bhi(-1.0e30f);
        for (const glm::vec3& p : P) {
            if (p.z < zR.lo || p.z > zR.hi) continue;
            blo = glm::min(blo, p);
            bhi = glm::max(bhi, p);
        }
        if (blo.x > bhi.x) { blo = glo; bhi = ghi; }   // Z 带异常时退回全量
        const glm::vec3 bext = bhi - blo;
        const int axis = (bext.x >= bext.y) ? 0 : 1;

        // 第二带：沿臂展轴截掉"横向悬空的离群件"（浮游炮、横持的长杆）
        std::vector<float> as;
        as.reserve(P.size());
        for (const glm::vec3& p : P)
            if (p.z >= zR.lo && p.z <= zR.hi) as.push_back(p[axis]);
        aR = dominantBand(as, blo[axis], bhi[axis]);

        // 量测集合 = 双带内的顶点。占比 < 50% 说明带判定失败（人体被
        // 误截成小团），退回全量 —— 宁可量到道具，也不能把本体截掉。
        for (const glm::vec3& p : P) {
            if (p.z < zR.lo || p.z > zR.hi) continue;
            if (p[axis] < aR.lo || p[axis] > aR.hi) continue;
            measured.push_back(p);
        }
        if (measured.size() * 2 < P.size()) {
            measured = P;
            zR = MassBand{glo.z, ghi.z, static_cast<int>(P.size())};
            aR = MassBand{glo[axis], ghi[axis], static_cast<int>(P.size())};
        }
        zR.inside = static_cast<int>(measured.size());
        measuredArmAxis = axis;
    }

    glm::vec3 lo(1.0e30f), hi(-1.0e30f);
    for (const glm::vec3& p : measured) {
        lo = glm::min(lo, p);
        hi = glm::max(hi, p);
    }
    const glm::vec3 ext = hi - lo;
    const float H = ext.z;
    if (H < 0.05f) return fail("degenerate_height");

    const int armAxis = measuredArmAxis;
    const int fwdAxis = 1 - armAxis;
    const glm::vec3 mid = (lo + hi) * 0.5f;

    float halfSpan = 0.0f;
    for (const glm::vec3& p : measured)
        halfSpan = std::max(halfSpan, std::fabs(p[armAxis] - mid[armAxis]));
    if (halfSpan < 0.02f * H) halfSpan = 0.02f * H;

    // 朝向：脚趾一定比身体质心更靠前。比"猜 +Y"可靠得多。
    // 质心也只取主质量带内的顶点 —— 伞面会把 cAll 拽向道具一侧。
    const float footTop = lo.z + 0.08f * H;
    glm::vec3 cAll(0.0f), cFeet(0.0f);
    int nFeet = 0;
    for (const glm::vec3& p : measured) {
        cAll += p;
        if (p.z <= footTop) {
            cFeet += p;
            ++nFeet;
        }
    }
    cAll /= static_cast<float>(measured.size());
    if (nFeet > 0) cFeet /= static_cast<float>(nFeet);
    float fwdSign = (cFeet[fwdAxis] - cAll[fwdAxis]) >= 0.0f ? 1.0f : -1.0f;
    if (std::fabs(cFeet[fwdAxis] - cAll[fwdAxis]) < 0.004f * H)
        fwdSign = 1.0f;   // 量不出来就取 +（并在报告里留原始量测）

    glm::vec3 up(0.0f, 0.0f, 1.0f);
    glm::vec3 fwd(0.0f);
    fwd[fwdAxis] = fwdSign;
    // 解剖学左：left = up × forward（右手系）。不靠 ±X 的约定。
    const glm::vec3 left = glm::normalize(glm::cross(up, fwd));

    auto latOf = [&](const glm::vec3& p) { return glm::dot(p - mid, left); };
    auto fwdOf = [&](const glm::vec3& p) { return glm::dot(p - mid, fwd); };

    // ---- ② 薄层量测 ----
    // side: 0 = 两侧都要；+1 = 只要 left 侧；-1 = 只要 right 侧
    // maxAbsLat > 0 时掐掉更外侧的顶点（躯干层不能把手臂算进来）
    // ⚠ 遍历的是 `measured`（主质量带）而不是全量 P —— 薄层质心若被
    //   道具顶点混进来，脊柱会被拽向道具一侧。
    auto sliceBand = [&](float zLo, float zHi, int side,
                         float maxAbsLat) -> SliceStats {
        SliceStats s;
        glm::vec3 acc(0.0f);
        for (const glm::vec3& p : measured) {
            if (p.z < zLo || p.z > zHi) continue;
            const float l = latOf(p);
            if (side > 0 && l < 0.0f) continue;
            if (side < 0 && l > 0.0f) continue;
            if (maxAbsLat > 0.0f && std::fabs(l) > maxAbsLat) continue;
            acc += p;
            ++s.n;
        }
        if (s.n) s.centroid = acc / static_cast<float>(s.n);
        return s;
    };

    // 手臂横向带（T-pose 与 A-pose 都成立：取 |lat| 落在某区间的顶点）
    auto armBand = [&](float latLo, float latHi, int side) -> SliceStats {
        SliceStats s;
        glm::vec3 acc(0.0f);
        for (const glm::vec3& p : measured) {
            if (p.z < lo.z + 0.45f * H) continue;   // 只在上半身找
            const float l = latOf(p) * static_cast<float>(side);
            if (l < latLo || l > latHi) continue;
            acc += p;
            ++s.n;
        }
        if (s.n) s.centroid = acc / static_cast<float>(s.n);
        return s;
    };

    const float torsoMaxLat = std::max(0.35f * halfSpan, 0.15f * H);
    const float gateTol = 0.02f * H;
    // 薄层半厚：0.02H ≈ 3.6 cm（1.8 m 的人）。窄了低模取不到 8 个顶点，
    // 宽了关节会被上下两段一起糊住。薄层质心的 **z 不可用**（它就在层
    // 中心），只有横向/前后分量有意义。
    const float bandHalf = 0.02f * H;

    // 躯干关节：横向/前后取薄层质心，z 用名义高度
    auto torso = [&](float zf) {
        const float z = lo.z + zf * H;
        const SliceStats s = sliceBand(z - bandHalf, z + bandHalf, 0,
                                       torsoMaxLat);
        glm::vec3 p = mid;
        p.z = z;
        if (s.n >= 8) {
            p += left * latOf(s.centroid);
            p += fwd * fwdOf(s.centroid);
        }
        return p;
    };

    // 单侧关节（腿）：横向跟着该侧的质心，但**保留符号**
    auto sided = [&](float zf, int side, float latFallback) {
        const float z = lo.z + zf * H;
        const SliceStats s = sliceBand(z - bandHalf, z + bandHalf, side,
                                       torsoMaxLat);
        glm::vec3 p = mid;
        p.z = z;
        if (s.n >= 8) {
            p += left * latOf(s.centroid);
            p += fwd * fwdOf(s.centroid);
        } else {
            p += left * (latFallback * static_cast<float>(side));
        }
        return p;
    };

    // ---- 解剖比例表（分数 = 身高 H 的占比）----
    //
    // 这组数字不是拍脑袋：人体测量学的标准比例，并与厂商原厂骨架
    // （`samba_dancing.fbx` 的 52 根骨）逐点核对过 —— 差距都在 1~2 cm。
    // 每个值后面的括号是"原厂值 / H"，改动时对着它比。
    //
    // ⚠ 这一层只给**纵向**与"够不着网格时"的兜底；只要薄层里有足够
    //   顶点，横向位置一律以**网格实测**为准（这正是自动绑骨比"套模板"
    //   强的地方）。
    std::array<glm::vec3, kJointCount> jp{};

    // 躯干链（括号里是 UE 骨的纵向典型值，改动时对着它比）
    jp[0] = torso(0.552f);   // pelvis       (0.552)
    jp[1] = torso(0.607f);   // spine_01     (0.607)
    jp[2] = torso(0.672f);   // spine_02     (0.672)
    jp[3] = torso(0.746f);   // spine_03     (0.746)
    jp[4] = torso(0.829f);   // neck_01      (0.829)
    jp[5] = torso(0.886f);   // head         (0.886)
    // head_top：头顶，用头部薄层的横向位置 + 包围盒顶
    {
        jp[6] = torso(0.960f);
        jp[6].z = hi.z;
    }

    // 手臂：先量肘与腕（|lat| 的分位带），再按解剖常数放肩
    //
    // ⚠ 分位带的系数是**对着原厂骨架校准过的**：halfSpan 是"中轴到指尖"，
    //   而肘在 0.474·halfSpan、腕在 0.758·halfSpan（手指占了最后 1/4）。
    //   早期版本按 0.55~0.72 取肘，量出来是"手肘长在手腕上"—— 因为手臂
    //   在 T-pose 下横向展开，|lat| 的分位直接就是骨长比例。
    const float shoulderZ = lo.z + 0.795f * H;   // 原厂 0.795
    for (int side = 1; side >= -1; side -= 2) {
        const SliceStats elbowS = armBand(0.42f * halfSpan, 0.52f * halfSpan, side);
        const SliceStats wristS = armBand(0.70f * halfSpan, 0.80f * halfSpan, side);
        glm::vec3 elbow = mid, wrist = mid;
        elbow.z = wrist.z = shoulderZ;
        if (elbowS.n >= 8) {
            elbow = elbowS.centroid;
        } else {
            elbow += left * (0.47f * halfSpan * side);
            elbow.z = shoulderZ;
        }
        if (wristS.n >= 8) {
            wrist = wristS.centroid;
        } else {
            wrist += left * (0.76f * halfSpan * side);
            wrist.z = shoulderZ;
        }

        // 肩（三角肌球心）：横向取身高的解剖常数 0.104H（原厂 0.1876/1.805），
        // 但不超过网格（袖珍模型上 0.104H 可能已经越过指尖）。
        float shoulderLat = 0.104f * H;
        shoulderLat = std::min(shoulderLat, 0.45f * halfSpan);
        glm::vec3 armP = mid;
        armP += left * (shoulderLat * static_cast<float>(side));
        armP.z = shoulderZ;
        armP += fwd * fwdOf(elbow);

        glm::vec3 clavP = mid;
        clavP += left * (shoulderLat * 0.35f * static_cast<float>(side));
        clavP.z = shoulderZ;
        clavP += fwd * fwdOf(jp[4]);

        if (side > 0) {
            jp[7] = clavP;   // clavicle_l
            jp[8] = armP;    // upperarm_l
            jp[9] = elbow;   // lowerarm_l
            jp[10] = wrist;  // hand_l
        } else {
            jp[11] = clavP;
            jp[12] = armP;
            jp[13] = elbow;
            jp[14] = wrist;
        }
    }

    // 腿：用 0.45H 处的左右分侧质心定大腿横向位置
    {
        const SliceStats legL = sliceBand(lo.z + 0.42f * H, lo.z + 0.48f * H,
                                          1, torsoMaxLat);
        const SliceStats legR = sliceBand(lo.z + 0.42f * H, lo.z + 0.48f * H,
                                          -1, torsoMaxLat);
        float hipLatL = 0.05f * H, hipLatR = 0.05f * H;
        // 股骨头位置：解剖常数 0.0505H（原厂 0.0912/1.805）比网格质心更准
        // —— 大腿在 0.45H 处的外形质心比股骨头**偏内** 1.5~2 cm（大腿是
        // 锥形，内侧更粗）。所以以常数为准，只把测出来的值当上下界。
        if (legL.n >= 8) {
            const float meas = std::fabs(latOf(legL.centroid));
            hipLatL = glm::clamp(0.0505f * H, meas * 0.75f, meas * 1.25f);
        }
        if (legR.n >= 8) {
            const float meas = std::fabs(latOf(legR.centroid));
            hipLatR = glm::clamp(0.0505f * H, meas * 0.75f, meas * 1.25f);
        }

        const int upLeg[2] = {15, 19};
        const int knee[2] = {16, 20};
        const int foot[2] = {17, 21};
        const int toe[2] = {18, 22};
        const int sideOf[2] = {1, -1};
        const float hipLat[2] = {hipLatL, hipLatR};

        for (int k = 0; k < 2; ++k) {
            const int s = sideOf[k];
            // 大腿根：z 固定在髋高，横向用测出来的
            glm::vec3 hip = mid;
            hip += left * (hipLat[k] * static_cast<float>(s));
            hip.z = lo.z + 0.515f * H;    // 原厂 thigh 在 0.515H
            hip += fwd * fwdOf(jp[0]);
            jp[upLeg[k]] = hip;

            jp[knee[k]] = sided(0.290f, s, hipLat[k]);          // 原厂 0.290
            // 踝：横向/前后在**小腿下段**（0.09H）量，z 落在解剖高 0.057H。
            // 直接在 0.057H 量会被脚跟拽偏 —— 脚踝那一层的质心在脚的
            // 前后中点，而踝关节明显偏前（实测偏后 3.3 cm）。
            glm::vec3 ankle = sided(0.090f, s, hipLat[k] * 0.95f);
            ankle.z = lo.z + 0.057f * H;
            jp[foot[k]] = ankle;

            // 脚趾：从踝沿朝向前伸 0.07H（原厂：趾根比踝前移 0.126 m / 1.805）。
            // z 取近地面 —— ball 是"蹬地点"，必须落在脚掌平面上，
            // 抬到踝高会导致走路时脚尖插不进地面、看起来像踩高跷。
            jp[toe[k]] = ankle + fwd * (0.07f * H);
            jp[toe[k]].z = lo.z + 0.006f * H;
        }
    }

    // ---- ③ 写骨架 ----
    //
    // rest 旋转**照抄 UE Mannequin 的 restPose**（读 --ue-clips 包）：
    // 量测位置 jp 只决定每根骨"在哪"，朝向由 rest 旋转定 —— 与 UE
    // 骨架逐骨一致后，动画包的 R 轨道（绝对局部旋转，采样器直接覆盖
    // Pose.rotation）直抄才语义正确。
    //
    // 这么做的原因（2026-11-09）：R 轨道不是"相对 rest 的增量"而是
    // "绝对局部旋转"，消费骨架的 rest 局部旋转必须与原骨架逐骨相同。
    // 这里走过两个弯：
    //   · 纯平移（局部轴 = 世界轴）：MM_Idle 微动碰巧看不出错，
    //     walk 的大摆直接把肢体甩错方向；
    //   · 自造"局部 X 沿骨方向"约定：几何上整齐，但 Manny 的 rest
    //     旋转是美术随手摆的（pelvis ≈ 绕 Z 178°、spine ≈ 180°），
    //     与任何"整齐"约定都对不上 —— 唯一正确的 rest 就是抄原版。
    //
    // glb 骨架树顶上还有一层 Armature（+90° 轴修正）。engine 的 glb
    // 直读路径保留整棵树所以无感；FBX(Z-up) 消费端没有这一层，把它
    // 与引擎的 Y-up→Z-up 根旋转（绕 X +90°，与 engine MeshLoader 同一
    // 常量）复合成前缀乘在**根骨**上：
    //     R_ours(root) = C·A·R_glb(root)，R_ours(child) = R_glb(child)
    // 于是"我们的 rest 世界旋转 == engine 里 UE 模型的 rest 世界旋转"，
    // 轨道覆盖后每一帧也一致。
    //
    // 蒙皮不受影响：invBind = Wb⁻¹（Wb = rest 世界矩阵，平移 = jp[i]），
    // 静止帧 jointMat = Wb·invBind = I，顶点绑定一字节不变。
    model.joints.clear();
    model.joints.resize(static_cast<std::size_t>(kJointCount));
    model.topoOrder.clear();
    {
        // UE 包的 restPose + Armature（读不到 = 全部回落"沿骨方向"）。
        std::unordered_map<std::string, glm::quat> ueRest;
        glm::quat qArm(1.0f, 0.0f, 0.0f, 0.0f);
        bool haveUeRest = false;
        if (!opt.ueClipsPath.empty()) {
            std::ifstream f(opt.ueClipsPath, std::ios::binary);
            if (f) {
                try {
                    nlohmann::json pkg = nlohmann::json::parse(f);
                    const auto readQ = [](const nlohmann::json& r) {
                        return glm::quat(
                            static_cast<float>(r.at(3).get<double>()),
                            static_cast<float>(r.at(0).get<double>()),
                            static_cast<float>(r.at(1).get<double>()),
                            static_cast<float>(r.at(2).get<double>()));
                    };
                    for (const auto& e :
                         pkg.value("restPose", nlohmann::json::array()))
                        ueRest[e.at("name").get<std::string>()] =
                            readQ(e.at("r"));
                    qArm = readQ(pkg.at("armature").at("rotation"));
                    haveUeRest = !ueRest.empty();
                } catch (...) {
                    haveUeRest = false;   // 包损坏 → 回落，别让导入失败
                }
            }
        }
        // 引擎 Y-up→Z-up 根旋转（绕 X +90°，与 engine MeshLoader 一致）。
        const glm::quat qUp = glm::quat_cast(glm::rotate(
            glm::mat4(1.0f), 1.57079637f, glm::vec3(1.0f, 0.0f, 0.0f)));
        const glm::quat qPref = qUp * qArm;

        // 世界旋转。kDefs 父先于子，沿序累乘。
        std::array<glm::quat, kJointCount> wRot{};
        for (int i = 0; i < kJointCount; ++i) {
            const int p = kDefs[i].parent;
            glm::quat w(1.0f, 0.0f, 0.0f, 0.0f);
            const auto it = ueRest.find(kDefs[i].name);
            if (haveUeRest && it != ueRest.end()) {
                // 照抄 UE rest 局部旋转；根骨再乘 up 修正前缀。
                const glm::quat loc =
                    (p < 0) ? (qPref * it->second) : it->second;
                w = (p >= 0) ? wRot[static_cast<std::size_t>(p)] * loc : loc;
            } else if (p >= 0) {
                // 包里没有（自造辅助骨如 head_top）：局部 X 对准骨方向
                // —— 在父局部系里表达，避免把父的旋转二次作用。
                const glm::quat pwInv = glm::inverse(
                    wRot[static_cast<std::size_t>(p)]);
                const glm::vec3 dir = quatRotate(
                    pwInv, jp[static_cast<std::size_t>(i)] -
                               jp[static_cast<std::size_t>(p)]);
                const float len = glm::length(dir);
                const glm::quat loc = (len > 1.0e-6f)
                    ? quatFromTo(glm::vec3(1.0f, 0.0f, 0.0f), dir / len)
                    : glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
                w = wRot[static_cast<std::size_t>(p)] * loc;
            }
            wRot[static_cast<std::size_t>(i)] = w;
        }

        for (int i = 0; i < kJointCount; ++i) {
            SourceJoint& j = model.joints[static_cast<std::size_t>(i)];
            j.name = kDefs[i].name;
            j.parent = kDefs[i].parent;
            const int p = kDefs[i].parent;
            const glm::quat& w = wRot[static_cast<std::size_t>(i)];
            // restLocal = T(父局部系里的骨向量) × R_local
            //   R_local = Rworld(parent)⁻¹ · Rworld(i)
            //   boneVec = Rworld(parent)⁻¹ · (jp[i] - jp[parent])
            // 推导保证 bind 世界矩阵 = 旋转 wRot[i] + 平移 jp[i]。
            glm::vec3 bv = jp[static_cast<std::size_t>(i)];
            glm::quat loc = w;
            if (p >= 0) {
                const glm::quat pwInv = glm::inverse(
                    wRot[static_cast<std::size_t>(p)]);
                loc = pwInv * w;
                bv = quatRotate(pwInv, jp[static_cast<std::size_t>(i)] -
                                       jp[static_cast<std::size_t>(p)]);
            }
            j.restLocal = glm::translate(glm::mat4(1.0f), bv) *
                          glm::mat4_cast(loc);
            // invBind = Wb⁻¹ = [Rᵀ | -Rᵀ·p]：先取逆旋转矩阵（平移 0），再
            // translate —— glm::translate(M, t) 是 M·T(t)，平移块落在
            // Rᵀ·t 上，恰好是 -Rᵀ·jp[i]。
            j.invBind = glm::mat4_cast(glm::inverse(w));
            j.invBind = glm::translate(j.invBind,
                                       -jp[static_cast<std::size_t>(i)]);
            j.externalChain = glm::mat4(1.0f);
            model.topoOrder.push_back(i);
        }
    }
    // 稳定道具骨：与 hand_r 共位、restLocal=I、invBind 取 hand_r 的。
    // 它不参与距离绑定（bones[] 只含前 kJointCount 根），只给道具子网格
    // 当挂点。adoptUeClips 会为它生成一条"抵消父骨旋转"的 R 轨道，
    // 于是道具的世界旋转恒定（伞始终竖直撑开）、平移跟着手走。
    // 静止帧 jointMat = W_rest(prop)·invBind(hand_r) = I，绑定不变。
    constexpr int kPropJoint = kJointCount;   // 追加在骨表末尾
    {
        SourceJoint j;
        j.name = "weapon_r";
        j.parent = kHandR;
        j.restLocal = glm::mat4(1.0f);
        j.invBind = model.joints[static_cast<std::size_t>(kHandR)].invBind;
        j.externalChain = glm::mat4(1.0f);
        model.joints.push_back(j);
        model.topoOrder.push_back(kPropJoint);
    }
    model.invMeshNode = glm::mat4(1.0f);

    // ---- ④ 权重 ----
    // 骨段 = 父关节 → 本关节。pelvis 没有父，给它一根很小的竖直"桩"，
    // 否则骨盆那一圈顶点会被三条向外的骨段平分，抬腿时屁股跟着走。
    struct Bone {
        int joint = 0;
        glm::vec3 a{0.0f}, b{0.0f};
        bool leftOnly = false;
        bool rightOnly = false;
    };
    std::vector<Bone> bones;
    bones.reserve(kJointCount);
    {
        Bone hips;
        hips.joint = 0;
        hips.a = jp[0] - up * (0.02f * H);
        hips.b = jp[0] + up * (0.03f * H);
        bones.push_back(hips);
    }
    for (int i = 1; i < kJointCount; ++i) {
        Bone b;
        b.joint = i;
        b.a = jp[static_cast<std::size_t>(kDefs[i].parent)];
        b.b = jp[static_cast<std::size_t>(i)];
        const std::string nm = kDefs[i].name;
        // 左右分区闸门。⚠ 认**后缀** `_l` / `_r`，不是前缀。
        // UE 的骨名把侧别放在末尾（`thigh_l` / `hand_r`），前缀判定在 UE
        // 命名下一根都不成立 —— 而闸门失效的症状（抬手时大腿跟着动）
        // 与"闸门关掉"一模一样：不崩、不报错，只在动画里露馅。
        if (nm.size() > 2 && nm.compare(nm.size() - 2, 2, "_l") == 0)
            b.leftOnly = true;
        if (nm.size() > 2 && nm.compare(nm.size() - 2, 2, "_r") == 0)
            b.rightOnly = true;
        bones.push_back(b);
    }

    const int maxInf = opt.maxInfluences;
    const float falloff = std::max(opt.weightFalloff, 1.0f);

    // ---- 道具子网格判定 ----
    //
    // 主质量带外的顶点（举过头顶的伞、横展开的浮游炮）如果照旧按
    // "最近骨段"绑，伞面会绑到头骨 —— 播 walk 时伞跟着脑袋一起点头。
    // 道具的正确语义是**挂在最近的末端骨上整体跟动**：
    //   · 悬浮在头顶的伞 → head_top（跟头）
    //   · 手持的武器     → hand（跟手）
    //   · 背上的翼/炮    → 最近的那根末端骨
    // 判据按**子网格**聚合（单个顶点在带外可能是裙摆的翘边）：一个
    // 子网格 >30% 的顶点在带外，就整个网格当道具，100% 绑到与它
    // AABB 最近的那根末端骨。本体部件（裙、发、脸）带外占比接近 0，
    // 不会被误伤。
    auto outsideBand = [&](const glm::vec3& p) {
        return p.z < zR.lo || p.z > zR.hi ||
               p[armAxis] < aR.lo || p[armAxis] > aR.hi;
    };
    std::vector<int> propJoint(model.subMeshes.size(), -1);
    {
        // 末端骨：hand_l / hand_r / head_top / ball_l / ball_r
        const int ends[] = {10, 14, 6, 18, 22};
        for (std::size_t si = 0; si < model.subMeshes.size(); ++si) {
            const SourceSubMesh& sm = model.subMeshes[si];
            if (sm.vertices.empty()) continue;
            int out = 0;
            glm::vec3 slo(1.0e30f), shi(-1.0e30f);
            for (const Vertex& v : sm.vertices) {
                const glm::vec3 p(v.pos[0], v.pos[1], v.pos[2]);
                if (outsideBand(p)) ++out;
                slo = glm::min(slo, p);
                shi = glm::max(shi, p);
            }
            if (out * 10 < static_cast<int>(sm.vertices.size()) * 3)
                continue;   // <30% 带外 → 本体部件，照常按距离绑
            int best = -1;
            float bestD = 1.0e30f;
            for (int e : ends) {
                const glm::vec3 q = jp[static_cast<std::size_t>(e)];
                const glm::vec3 c = glm::clamp(q, slo, shi);
                const float d = glm::length(q - c);
                if (d < bestD) {
                    bestD = d;
                    best = e;
                }
            }
            if (best >= 0) propJoint[si] = best;
        }
    }

    // ---- 手持长柄道具重定位（伞）----
    //
    // 现场：anime-girl 的伞在 FBX 里是**悬浮在头顶上方**的独立道具 ——
    // 本体 Z∈[-1.706,-0.080]，伞 Z∈[0.090,1.706]，伞柄尖比头顶还高
    // 0.17 m。上面把它整片绑到 head_top，播动画时伞跟着脑袋点头，
    // 但视觉上是一把"飘在半空、没人拿"的伞 —— 用户要的是"撑好伞"。
    //
    // 通用规则（不写死骨名/网格名）：把所有带外道具子网格当**一组**，
    // 若呈"长柄竖直"形态（Z 跨度 > 0.5×本体身高，且最低点高于本体
    // 顶端），就把整组平移，让握持端（最低 Z 一层顶点的质心）落到
    // hand_r，并把整组改绑 hand_r —— 于是伞随手动，静止时自然撑起。
    // 只平移、不缩放：贴图 UV / morph delta 都是相对量，一个字节不动。
    // 横持的武器、背上的翼（不满足"最低点高于头顶"）不会误伤。
    {
        std::vector<std::size_t> cand;
        glm::vec3 clo(1.0e30f), chi(-1.0e30f);
        for (std::size_t si = 0; si < model.subMeshes.size(); ++si) {
            if (propJoint[si] < 0) continue;
            cand.push_back(si);
            for (const Vertex& v : model.subMeshes[si].vertices) {
                const glm::vec3 p(v.pos[0], v.pos[1], v.pos[2]);
                clo = glm::min(clo, p);
                chi = glm::max(chi, p);
            }
        }
        const float bodyTop = zR.hi;
        const bool longShaft = !cand.empty() &&
            (chi.z - clo.z) > 0.5f * H && clo.z > bodyTop;
        if (longShaft) {
            glm::vec3 grip(0.0f);
            int gn = 0;
            const float cut = clo.z + 0.05f * (chi.z - clo.z);
            for (std::size_t si : cand)
                for (const Vertex& v : model.subMeshes[si].vertices) {
                    const glm::vec3 p(v.pos[0], v.pos[1], v.pos[2]);
                    if (p.z <= cut) { grip += p; ++gn; }
                }
            if (gn > 0) {
                grip /= static_cast<float>(gn);
                const glm::vec3 shift =
                    jp[static_cast<std::size_t>(kHandR)] - grip;
                for (std::size_t si : cand) {
                    for (Vertex& v : model.subMeshes[si].vertices)
                        for (int k = 0; k < 3; ++k) v.pos[k] += shift[k];
                    // 挂到稳定道具骨而非 hand_r：hand_r 的 MM_Idle 首帧
                    // 世界旋转增量约 56.5°，直接绑会把伞甩成"斜举"。
                    propJoint[si] = kPropJoint;
                }
                if (report)
                    report->propsRelocated = static_cast<int>(cand.size());
            }
        }
    }

    // ---- 附件连通片：垂坠部件的"整片跟随" ----
    //
    // 长发披到背后、裙摆罩住双腿 —— 这些部件几何上跨进别的骨段领地，
    // 纯距离绑定会把头发绑到手/前臂、裙子绑到脚趾（动画一播就被撕成
    // 碎片）。它们与本体**不连通**（独立子网格、独立顶点），是一片
    // 一片"挂"在身上的。按索引邻接做连通片分析：全局最大的那片 =
    // 本体（躯干四肢连成一体，照常按距离绑，手/脚/头各归其位）；其余
    // 每片取**质心**找最近的骨段整片跟随 —— 质心不被垂坠的端梢拉偏，
    // 配合左右闸门天然选中正确的骨（发片质心在头后 → head，裙片质心
    // 在骨盆 → spine/pelvis）。
    std::vector<int> fixedJoint;   // 全局顶点序（子网格偏移+局部下标），<0 = 不固定
    {
        fixedJoint.assign(model.vertexCount(), -1);
        std::vector<std::vector<int>> patchOf(model.subMeshes.size());
        int bestMesh = -1, bestPatch = -1, bestCount = 0;
        for (std::size_t si = 0; si < model.subMeshes.size(); ++si) {
            const SourceSubMesh& sm = model.subMeshes[si];
            auto& pid = patchOf[si];
            pid.assign(sm.vertices.size(), -1);
            // 道具是整片固定到末端骨的，不参与本体主片/附件片判定 ——
            // 伞平移到手边后顶点数不少，混进来会把"最大片"抢走。
            if (propJoint[si] >= 0) continue;
            if (sm.indices.size() < 3) continue;
            std::vector<std::vector<int>> adj(sm.vertices.size());
            for (std::size_t k = 0; k + 2 < sm.indices.size(); k += 3) {
                const int a = sm.indices[k];
                const int b = sm.indices[k + 1];
                const int c = sm.indices[k + 2];
                if (a < 0 || b < 0 || c < 0 ||
                    a >= static_cast<int>(sm.vertices.size()) ||
                    b >= static_cast<int>(sm.vertices.size()) ||
                    c >= static_cast<int>(sm.vertices.size())) continue;
                adj[static_cast<std::size_t>(a)].push_back(b);
                adj[static_cast<std::size_t>(b)].push_back(a);
                adj[static_cast<std::size_t>(b)].push_back(c);
                adj[static_cast<std::size_t>(c)].push_back(b);
                adj[static_cast<std::size_t>(c)].push_back(a);
                adj[static_cast<std::size_t>(a)].push_back(c);
            }
            // UV 接缝两侧的顶点**位置相同但下标不同**，纯索引邻接会把
            // 一整块身体切成几十个假连通片 —— 最大片于是变成头发，
            // 全身被误判成"附件片"整片绑到头骨（复现过：主片判定
            // 失败，躯干四肢 1.1 万顶点全部跟头走）。按位置量化合并
            //（0.1 mm 网格）补上这些"隐形"邻接。
            {
                std::unordered_map<std::uint64_t, int> cell;
                cell.reserve(sm.vertices.size() * 2);
                for (std::size_t vi = 0; vi < sm.vertices.size(); ++vi) {
                    const glm::vec3 p(sm.vertices[vi].pos[0],
                                      sm.vertices[vi].pos[1],
                                      sm.vertices[vi].pos[2]);
                    const auto q = [](float f) {
                        return static_cast<std::int64_t>(
                            std::llround(f * 1.0e4f));
                    };
                    const std::int64_t x = q(p.x), y = q(p.y), z = q(p.z);
                    const std::uint64_t key =
                        (static_cast<std::uint64_t>(static_cast<
                             std::uint64_t>(static_cast<std::uint32_t>(x))) *
                         73856093u) ^
                        (static_cast<std::uint64_t>(static_cast<
                             std::uint64_t>(static_cast<std::uint32_t>(y))) *
                         19349663u) ^
                        (static_cast<std::uint64_t>(static_cast<
                             std::uint64_t>(static_cast<std::uint32_t>(z))) *
                         83492791u);
                    auto it = cell.find(key);
                    if (it == cell.end()) {
                        cell.emplace(key, static_cast<int>(vi));
                    } else {
                        adj[static_cast<std::size_t>(it->second)]
                            .push_back(static_cast<int>(vi));
                        adj[vi].push_back(it->second);
                    }
                }
            }
            int np = 0;
            for (std::size_t v0 = 0; v0 < sm.vertices.size(); ++v0) {
                if (pid[v0] >= 0) continue;
                std::vector<int> stack;   // 栈式 BFS：递归会爆栈
                stack.push_back(static_cast<int>(v0));
                pid[v0] = np;
                int cnt = 0;
                while (!stack.empty()) {
                    const int u = stack.back();
                    stack.pop_back();
                    ++cnt;
                    for (int w : adj[static_cast<std::size_t>(u)])
                        if (pid[static_cast<std::size_t>(w)] < 0) {
                            pid[static_cast<std::size_t>(w)] = np;
                            stack.push_back(w);
                        }
                }
                if (cnt > bestCount) {
                    bestCount = cnt;
                    bestMesh = static_cast<int>(si);
                    bestPatch = np;
                }
                ++np;
            }
        }

        // 每片（主片除外）→ **上端锚点** → 最近骨段 → 整片固定。
        //
        // 为什么不用平均距离：垂到脚踝的长发束、拖地的裙摆，整片跨
        // 1.5 m，平均距离会被"垂坠的末端"带偏（发束末端贴着腿，脚骨
        // 的平均距离反而更近）。垂坠件物理上挂在**附着点**上：发根在
        // 头、裙腰在脊柱、背包在背 —— 取片内 Z 最高 10% 顶点的质心做
        // 锚点，锚点就在附着骨旁边。左右闸门也以锚点 lat 判定（附着
        // 侧别比整片的平均侧别更明确）。
        if (bestMesh >= 0) {
            std::vector<std::vector<std::vector<std::size_t>>> pv(
                model.subMeshes.size());
            std::vector<std::vector<int>> pb(model.subMeshes.size());
            for (std::size_t si = 0; si < model.subMeshes.size(); ++si) {
                const SourceSubMesh& sm = model.subMeshes[si];
                const auto& pid = patchOf[si];
                if (pid.empty()) continue;
                const int np = 1 + static_cast<int>(
                    *std::max_element(pid.begin(), pid.end()));
                pv[si].resize(static_cast<std::size_t>(np));
                pb[si].assign(static_cast<std::size_t>(np), -1);
                for (std::size_t vi = 0; vi < sm.vertices.size(); ++vi) {
                    const int p = pid[vi];
                    if (p < 0) continue;
                    if (si == static_cast<std::size_t>(bestMesh) &&
                        p == bestPatch) continue;   // 主片走距离绑定
                    pv[si][static_cast<std::size_t>(p)].push_back(vi);
                }
            }
            for (std::size_t si = 0; si < model.subMeshes.size(); ++si) {
                const SourceSubMesh& sm = model.subMeshes[si];
                for (std::size_t p = 0; p < pv[si].size(); ++p) {
                    auto& list = pv[si][p];
                    if (list.empty()) continue;
                    // 片内 Z 最高的 10%（至少 4 个）顶点的质心 = 锚点
                    const std::size_t k =
                        std::max<std::size_t>(4, list.size() / 10);
                    auto zOf = [&](std::size_t vi) {
                        return sm.vertices[vi].pos[2];
                    };
                    const std::size_t cut = list.size() - k;
                    std::nth_element(
                        list.begin(), list.begin() +
                            static_cast<std::ptrdiff_t>(cut), list.end(),
                        [&](std::size_t a, std::size_t b) {
                            return zOf(a) < zOf(b);
                        });
                    glm::vec3 anchor(0.0f);
                    for (std::size_t i = cut; i < list.size(); ++i)
                        anchor += glm::vec3(sm.vertices[list[i]].pos[0],
                                            sm.vertices[list[i]].pos[1],
                                            sm.vertices[list[i]].pos[2]);
                    anchor /= static_cast<float>(list.size() - cut);

                    const float lat = latOf(anchor);
                    int best = -1;
                    float bestD = 1.0e30f;
                    for (const Bone& b : bones) {
                        // 附件片只允许绑**躯干竖链**（pelvis/spine/neck/
                        // head）。侧发束的锚点在耳垂高度，几何上距肩骨段
                        // 只有几厘米 —— 不加限制会绑到 upperarm，走路甩臂
                        // 时头发跟着甩。躯干链摆动幅度小，"贴身的软附件"
                        // 跟躯干走是唯一不穿模的选择；真挂在手/脚上的东西
                        // 是道具，走上面的道具分支（末端骨）。
                        if (b.joint > 6) continue;
                        if (b.leftOnly && lat < -gateTol) continue;
                        if (b.rightOnly && lat > gateTol) continue;
                        const float d = distPointSegment(anchor, b.a, b.b);
                        if (d < bestD) {
                            bestD = d;
                            best = b.joint;
                        }
                    }
                    pb[si][p] = best;
                }
            }
            std::size_t vb = 0;
            for (std::size_t si = 0; si < model.subMeshes.size(); ++si) {
                const auto& pid = patchOf[si];
                for (std::size_t vi = 0; vi < pid.size(); ++vi) {
                    const int p = pid[vi];
                    if (p < 0) continue;
                    if (si == static_cast<std::size_t>(bestMesh) &&
                        p == bestPatch) continue;
                    if (pb[si][static_cast<std::size_t>(p)] >= 0)
                        fixedJoint[vb + vi] = pb[si][static_cast<std::size_t>(p)];
                }
                vb += pid.size();
            }
        }
    }

    int riggedCount = 0;
    float maxErr = 0.0f;
    float maxInfSeen = 0.0f;

    std::size_t vbase = 0;
    for (std::size_t si = 0; si < model.subMeshes.size(); ++si) {
        SourceSubMesh& sm = model.subMeshes[si];
        const int propJ = propJoint[si];
        for (std::size_t vi = 0; vi < sm.vertices.size(); ++vi) {
            Vertex& v = sm.vertices[vi];
            if (propJ >= 0) {
                // 道具：整网格一根末端骨、全权重。距离绑定在这里只会
                // 给出"靠近哪根绑哪根"的碎片权重，动画一播就散架。
                v.joints[0] = static_cast<std::uint32_t>(propJ);
                v.joints[1] = v.joints[2] = v.joints[3] = 0;
                v.weights[0] = 1.0f;
                v.weights[1] = v.weights[2] = v.weights[3] = 0.0f;
                ++riggedCount;
                maxInfSeen = std::max(maxInfSeen, 1.0f);
                continue;
            }

            const int fj = fixedJoint.empty()
                               ? -1
                               : fixedJoint[vbase + vi];
            if (fj >= 0) {
                // 附件片（头发/裙摆/腰饰）：质心定骨、整片跟随。
                v.joints[0] = static_cast<std::uint32_t>(fj);
                v.joints[1] = v.joints[2] = v.joints[3] = 0;
                v.weights[0] = 1.0f;
                v.weights[1] = v.weights[2] = v.weights[3] = 0.0f;
                ++riggedCount;
                maxInfSeen = std::max(maxInfSeen, 1.0f);
                continue;
            }

            const glm::vec3 p(v.pos[0], v.pos[1], v.pos[2]);
            const float lat = latOf(p);

            float wBest[4] = {0.0f, 0.0f, 0.0f, 0.0f};
            int jBest[4] = {0, 0, 0, 0};
            int used = 0;

            for (const Bone& b : bones) {
                if (b.leftOnly && lat < -gateTol) continue;
                if (b.rightOnly && lat > gateTol) continue;
                const float d = distPointSegment(p, b.a, b.b);
                const float w = 1.0f / std::pow(d + 1.0e-4f, falloff);
                if (!(w > 0.0f) || !std::isfinite(w)) continue;

                // 插入到有序的前 maxInf 个（数组小，插入排序最省事）
                int pos = used;
                while (pos > 0 && wBest[pos - 1] < w) {
                    if (pos < maxInf) {
                        wBest[pos] = wBest[pos - 1];
                        jBest[pos] = jBest[pos - 1];
                    }
                    --pos;
                }
                if (pos < maxInf) {
                    wBest[pos] = w;
                    jBest[pos] = b.joint;
                    if (used < maxInf) ++used;
                }
            }

            float sum = 0.0f;
            for (int i = 0; i < used; ++i) sum += wBest[i];
            if (sum <= 0.0f) {
                // 兜底：全被闸门挡掉（拓扑怪到没有一条骨段靠近它）。
                // 给它 Hips 全权重，至少不会在渲染时"消失到原点"。
                v.joints[0] = 0;
                v.joints[1] = v.joints[2] = v.joints[3] = 0;
                v.weights[0] = 1.0f;
                v.weights[1] = v.weights[2] = v.weights[3] = 0.0f;
                continue;
            }

            float acc = 0.0f;
            for (int i = 0; i < 4; ++i) {
                if (i < used) {
                    const float nw = wBest[i] / sum;
                    v.joints[i] = static_cast<std::uint32_t>(jBest[i]);
                    v.weights[i] = nw;
                    acc += nw;
                } else {
                    v.joints[i] = 0;
                    v.weights[i] = 0.0f;
                }
            }
            maxErr = std::max(maxErr, std::fabs(acc - 1.0f));
            maxInfSeen = std::max(maxInfSeen, static_cast<float>(used));
            ++riggedCount;
        }
        vbase += sm.vertices.size();
    }

    // 包围盒不变（顶点没动），但保险起见重算一次 —— 烘变换之后它的
    // 语义就是"顶点 AABB"，与运行时/CLI 的口径一致。
    {
        glm::vec3 rlo(1.0e30f), rhi(-1.0e30f);
        for (const SourceSubMesh& sm : model.subMeshes)
            for (const Vertex& v : sm.vertices) {
                const glm::vec3 p(v.pos[0], v.pos[1], v.pos[2]);
                rlo = glm::min(rlo, p);
                rhi = glm::max(rhi, p);
            }
        if (rlo.x <= rhi.x) {
            model.boundsMin = rlo;
            model.boundsMax = rhi;
            model.radius = std::max(glm::length(rhi - rlo) * 0.5f, 0.01f);
        }
    }

    if (report) {
        report->height = H;
        report->fullHeight = ghi.z - glo.z;   // 含道具的全 AABB 高度（对照）
        report->armSpan = ext[static_cast<std::size_t>(armAxis)];
        report->armAxis = armAxis;
        report->fwdAxis = fwdAxis;
        report->fwdSign = fwdSign;
        report->halfSpan = halfSpan;
        report->jointCount = static_cast<int>(model.joints.size());
        report->vertices = static_cast<int>(P.size());
        report->measuredVerts = static_cast<int>(measured.size());
        report->propSubmeshes = static_cast<int>(std::count_if(
            propJoint.begin(), propJoint.end(), [](int j) { return j >= 0; }));
        report->verticesRigged = riggedCount;
        report->maxWeightError = maxErr;
        report->maxInfluences = maxInfSeen;
        report->jointNames.clear();
        report->jointPositions.clear();
        for (std::size_t i = 0; i < model.joints.size(); ++i) {
            report->jointNames.emplace_back(model.joints[i].name);
            // 稳定道具骨与 hand_r 共位（restLocal=I、无独立 jp）。
            report->jointPositions.push_back(
                i < static_cast<std::size_t>(kJointCount)
                    ? jp[i]
                    : jp[static_cast<std::size_t>(kHandR)]);
        }
    }
    return true;
}

} // namespace assetio
