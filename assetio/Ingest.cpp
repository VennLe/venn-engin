#include "assetio/Ingest.h"

#include "assetio/AutoRig.h"
#include "assetio/MannequinMap.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <system_error>

#include <nlohmann/json.hpp>

namespace assetio {

namespace {

// ---- 骨名查找：与 `assets::Skeleton::findJoint` 同语义（那边是正主，
// 这里是对 SourceModel 的同款实现 —— 精确（不分大小写）→ 包含 + 跳末端
// 辅助骨。两轮的过滤规则一个字都不能差，差了就是"重定向结果随宿主而变"。
bool isEndTip(const std::string& lowered) {
    return lowered.find("end") != std::string::npos ||
           lowered.find("tip") != std::string::npos ||
           lowered.find("nub") != std::string::npos;
}

std::string asciiLower(const std::string& s) {
    std::string out = s;
    std::transform(out.begin(), out.end(), out.begin(),
                   [](unsigned char c) {
                       return static_cast<char>(std::tolower(c));
                   });
    return out;
}

int findJointAny(const std::vector<SourceJoint>& joints,
                 const std::string& name) {
    if (name.empty() || joints.empty()) return -1;
    // 第一轮：精确（不分大小写），不过滤末端辅助骨。
    const std::string want = asciiLower(name);
    for (std::size_t i = 0; i < joints.size(); ++i) {
        if (asciiLower(joints[i].name) == want) return static_cast<int>(i);
    }
    // 第二轮：包含，跳末端辅助骨（Head_end / *_tip / *Nub）。
    for (std::size_t i = 0; i < joints.size(); ++i) {
        const std::string lowered = asciiLower(joints[i].name);
        if (isEndTip(lowered)) continue;
        if (lowered.find(want) != std::string::npos)
            return static_cast<int>(i);
    }
    return -1;
}

// `spec` 是逗号分隔的候选骨名，按顺序试第一个命中的 —— 与 engine 侧
// `resolveAny` 同款（显式写多个候选是为了顺序确定，不让匹配规则掷骰子）。
int resolveAny(const std::vector<SourceJoint>& joints, const char* spec) {
    if (spec == nullptr || *spec == '\0') return -1;
    std::string cur;
    for (const char* p = spec;; ++p) {
        if (*p == ',' || *p == '\0') {
            if (!cur.empty()) {
                const int j = findJointAny(joints, cur);
                if (j >= 0) return j;
            }
            cur.clear();
            if (*p == '\0') break;
        } else {
            cur.push_back(*p);
        }
    }
    return -1;
}

// 源骨架的静止世界矩阵。约定与 engine 侧 `restWorlds` 一致：
// 根骨乘 `externalChain`（armature 节点那两三层的静止链）。
void restWorlds(const SourceModel& m, std::vector<glm::mat4>& out) {
    const int n = static_cast<int>(m.joints.size());
    out.assign(static_cast<std::size_t>(n), glm::mat4(1.0f));
    std::vector<int> order = m.topoOrder;
    if (static_cast<int>(order.size()) != n) {
        order.resize(static_cast<std::size_t>(n));
        for (int i = 0; i < n; ++i) order[static_cast<std::size_t>(i)] = i;
    }
    for (int j : order) {
        if (j < 0 || j >= n) continue;
        const SourceJoint& jt = m.joints[static_cast<std::size_t>(j)];
        const glm::mat4 pw =
            (jt.parent >= 0 && jt.parent < n)
                ? out[static_cast<std::size_t>(jt.parent)]
                : jt.externalChain;
        out[static_cast<std::size_t>(j)] = pw * jt.restLocal;
    }
}

// 35 根 UE 骨是否全部按名在骨架里（幂等判据）。
bool allUeBonesPresent(const std::vector<SourceJoint>& joints) {
    for (int i = 0; i < mannequinBoneCount(); ++i) {
        const char* ue = mannequinBones()[i].name;
        bool found = false;
        for (const SourceJoint& j : joints) {
            if (asciiLower(j.name) == asciiLower(ue)) { found = true; break; }
        }
        if (!found) return false;
    }
    return true;
}

} // namespace

// ============================================================
// 骨架归一：原生骨架 → UE Mannequin
//
// 逻辑与 engine/character 的 `retargetToMannequin` 逐段对齐（同一张骨表、
// 同一条"下标不动"），只是操作对象从 `assets::Skeleton` 换成
// `SourceModel` 的 joints/clips —— 那边是装配时跑（每次 Play），这边是
// 导入时跑一次并落盘。**改这里必须对着那边改，反之亦然**；两边共用的
// 骨表与判据已经收进 `assetio/MannequinMap.h`，能共用的都共用了。
// ============================================================
bool retargetSourceToMannequin(SourceModel& m, IngestReport& rep) {
    const int n = static_cast<int>(m.joints.size());
    rep.sourceJoints = n;
    if (n <= 0) return false;

    if (allUeBonesPresent(m.joints)) {
        rep.skelAction = IngestReport::SkelAction::AlreadyMannequin;
        rep.resultJoints = n;
        rep.ueBones = mannequinBoneCount();
        return true;
    }

    std::vector<glm::mat4> sw;
    restWorlds(m, sw);

    const int kCount = mannequinBoneCount();
    const MannequinBoneDef* kBones = mannequinBones();

    // ---- ① 决定每根 UE 表骨落在哪个存储槽（-1 = 还没定）----
    std::vector<int> tableToSlot(static_cast<std::size_t>(kCount), -1);
    std::vector<int> slotToTable(static_cast<std::size_t>(n), -1);
    std::vector<int> appended;
    std::vector<char> slotUsed(static_cast<std::size_t>(n), 0);

    for (int i = 0; i < kCount; ++i) {
        const MannequinBoneDef& def = kBones[i];
        if (def.origin == MannequinOrigin::Copy) {
            int s = resolveAny(m.joints, def.from);
            // 幂等兜底：别名都没中时，看源里是否已经叫这个 UE 名。
            if (s < 0) s = findJointAny(m.joints, def.name);
            if (s >= 0 && s < n && !slotUsed[static_cast<std::size_t>(s)]) {
                tableToSlot[static_cast<std::size_t>(i)] = s;
                slotToTable[static_cast<std::size_t>(s)] = i;
                slotUsed[static_cast<std::size_t>(s)] = 1;
                ++rep.copied;
            } else {
                ++rep.missing;
                rep.missingSources.push_back(std::string(def.name) + "<-" +
                                             (def.from ? def.from : "?"));
            }
        } else {
            const int exist = findJointAny(m.joints, def.name);
            if (exist >= 0 && exist < n &&
                !slotUsed[static_cast<std::size_t>(exist)]) {
                tableToSlot[static_cast<std::size_t>(exist)] = exist;
                slotToTable[static_cast<std::size_t>(exist)] = i;
                slotUsed[static_cast<std::size_t>(exist)] = 1;
            } else {
                appended.push_back(i);
            }
        }
    }
    // 缺料的 Copy 骨也走追加（保持骨架完整，只是位置退化到父骨）。
    for (int i = 0; i < kCount; ++i) {
        if (tableToSlot[static_cast<std::size_t>(i)] < 0 &&
            kBones[i].origin == MannequinOrigin::Copy) {
            appended.push_back(i);
        }
    }

    const int total = n + static_cast<int>(appended.size());
    for (int k = 0; k < static_cast<int>(appended.size()); ++k) {
        tableToSlot[static_cast<std::size_t>(appended[static_cast<std::size_t>(k)])] =
            n + k;
        ++rep.synthesized;
    }
    for (int i = 0; i < kCount; ++i)
        if (tableToSlot[static_cast<std::size_t>(i)] >= 0) ++rep.ueBones;
    for (int s = 0; s < n; ++s)
        if (slotToTable[static_cast<std::size_t>(s)] < 0) ++rep.keptAux;

    std::vector<SourceJoint> dj(static_cast<std::size_t>(total));
    std::vector<glm::mat4> dw(static_cast<std::size_t>(total), glm::mat4(1.0f));

    // ---- ② 先算"源槽"（下标 0..n-1）：一个字节都不动 ----
    for (int s = 0; s < n; ++s) {
        const SourceJoint& sj = m.joints[static_cast<std::size_t>(s)];
        SourceJoint& o = dj[static_cast<std::size_t>(s)];
        const int t = slotToTable[static_cast<std::size_t>(s)];
        o.name = (t >= 0) ? kBones[t].name : sj.name;
        o.parent = sj.parent;
        o.restLocal = sj.restLocal;
        o.invBind = sj.invBind;
        o.externalChain = sj.externalChain;
        dw[static_cast<std::size_t>(s)] = sw[static_cast<std::size_t>(s)];
    }

    // ---- ③ 追加的 UE 骨（下标 n..total-1），按表序（拓扑序）----
    for (int k = 0; k < static_cast<int>(appended.size()); ++k) {
        const int t = appended[static_cast<std::size_t>(k)];
        const int slot = n + k;
        const MannequinBoneDef& def = kBones[t];
        SourceJoint& o = dj[static_cast<std::size_t>(slot)];
        o.name = def.name;
        o.parent = -1;

        glm::mat4 world(1.0f);
        switch (def.origin) {
        case MannequinOrigin::AtOrigin:
            world = glm::mat4(1.0f);
            break;
        case MannequinOrigin::Follow: {
            const int fslot =
                tableToSlot[static_cast<std::size_t>(def.follow)];
            world = (fslot >= 0) ? dw[static_cast<std::size_t>(fslot)]
                                 : glm::mat4(1.0f);
            break;
        }
        case MannequinOrigin::Lerp: {
            const int a = resolveAny(m.joints, def.from);
            const int b = resolveAny(m.joints, def.to);
            if (a >= 0 && b >= 0) {
                // 位置插值、旋转沿用起点骨：这几根骨都在原骨链的直线上，
                // 局部轴与起点骨一致才不会让下游的 restLocal 拧一下。
                world = sw[static_cast<std::size_t>(a)];
                world[3] = glm::mix(sw[static_cast<std::size_t>(a)][3],
                                    sw[static_cast<std::size_t>(b)][3],
                                    def.t);
            } else {
                ++rep.missing;
                rep.missingSources.push_back(
                    std::string(def.name) + "<-" +
                    (def.from ? def.from : "?") + ".." +
                    (def.to ? def.to : "?"));
            }
            break;
        }
        case MannequinOrigin::Copy: {
            const int a = resolveAny(m.joints, def.from);
            if (a >= 0) world = sw[static_cast<std::size_t>(a)];
            break;
        }
        }

        dw[static_cast<std::size_t>(slot)] = world;
        o.invBind = glm::inverse(world);
        o.externalChain = glm::mat4(1.0f);
        o.restLocal = glm::mat4(1.0f);   // ④ 里统一算
    }

    // ---- ④ 父下标 + restLocal ----
    for (int slot = 0; slot < total; ++slot) {
        SourceJoint& o = dj[static_cast<std::size_t>(slot)];
        int parent = -1;
        if (slot < n) {
            const int tslot = slotToTable[static_cast<std::size_t>(slot)];
            if (tslot >= 0 && kBones[tslot].parent >= 0) {
                parent = tableToSlot[static_cast<std::size_t>(
                    kBones[tslot].parent)];
            } else {
                parent = m.joints[static_cast<std::size_t>(slot)].parent;
            }
        } else {
            const int def =
                appended[static_cast<std::size_t>(slot - n)];
            parent = (kBones[def].parent >= 0)
                         ? tableToSlot[static_cast<std::size_t>(
                               kBones[def].parent)]
                         : -1;
        }
        if (parent < 0 || parent >= total || parent == slot) parent = -1;
        o.parent = parent;

        const glm::mat4 pw =
            (parent >= 0) ? dw[static_cast<std::size_t>(parent)]
                          : glm::mat4(1.0f);
        o.restLocal = glm::inverse(pw) * dw[static_cast<std::size_t>(slot)];
    }

    // ---- ⑤ 拓扑序（Kahn；追加骨在末尾、父却在中间，存储序≠拓扑序）----
    {
        std::vector<int> indeg(static_cast<std::size_t>(total), 0);
        std::vector<std::vector<int>> kids(static_cast<std::size_t>(total));
        for (int i = 0; i < total; ++i) {
            const int p = dj[static_cast<std::size_t>(i)].parent;
            if (p >= 0) {
                kids[static_cast<std::size_t>(p)].push_back(i);
                ++indeg[static_cast<std::size_t>(i)];
            }
        }
        std::vector<int> queue;
        for (int i = 0; i < total; ++i)
            if (indeg[static_cast<std::size_t>(i)] == 0) queue.push_back(i);
        std::vector<int> topo;
        topo.reserve(static_cast<std::size_t>(total));
        for (std::size_t head = 0; head < queue.size(); ++head) {
            const int cur = queue[head];
            topo.push_back(cur);
            for (int c : kids[static_cast<std::size_t>(cur)])
                if (--indeg[static_cast<std::size_t>(c)] == 0)
                    queue.push_back(c);
        }
        // 有环（不该发生）：剩余按原序补齐，至少不丢骨。
        for (int i = 0; i < total &&
             static_cast<int>(topo.size()) < total; ++i) {
            if (std::find(topo.begin(), topo.end(), i) == topo.end())
                topo.push_back(i);
        }
        m.topoOrder = topo;
    }

    // ---- ⑥ 动画：轨道下标一个都不用改（源骨都在原下标上）----
    // m.clips 照抄 —— "下标不动"机制让源动画原样可用。

    m.joints = std::move(dj);
    rep.skelAction = IngestReport::SkelAction::Retargeted;
    rep.resultJoints = total;
    // missing > 0 不算失败：骨架仍然完整（缺的 UE 骨已退化追加），只是那几
    // 根骨吃不到源姿势 —— 源骨架命名太不标准时动画会局部发僵。报告行里
    // missing=N / missingSources 一目了然，调用方自己决定要不要拦。
    return true;
}

// ============================================================
// UE 动画包合并
// ============================================================
bool adoptUeClips(SourceModel& m, const std::string& jsonPath,
                  IngestReport& rep) {
    std::ifstream f(jsonPath, std::ios::binary);
    if (!f) {
        std::printf("ASSETC FAIL reason=ue_clips_not_found path=%s\n",
                    jsonPath.c_str());
        return false;
    }
    nlohmann::json pkg = nlohmann::json::parse(
        f, /*cb=*/nullptr, /*allow_exceptions=*/true,
        /*ignore_comments=*/false);

    rep.ueHeight = pkg.value("sourceHeight", 1.8054f);
    const nlohmann::json& clips = pkg.at("clips");
    rep.pkgClips = static_cast<int>(clips.size());

    // ---- 世界增量重定向（2026-11-10 定案）----
    //
    // UE 包的 R 轨道是「UE 骨架局部轴系下的**绝对**局部旋转」（采样器
    // setRest → 轨道值覆盖 Pose.rotation）。直抄到别的骨架上有两个坑：
    //   · 坐标系：UE 骨架树顶有 Armature 层（绕 X +90°），engine 的 glb
    //     直读路径保留整棵树；FBX(Z-up) 骨架没有这层。
    //   · 拓扑：UE 有 89 骨（含 spine_04/05、neck_02、twist、手指），
    //     而我们的骨架可能只有 23 骨。直抄局部旋转时，被跳过的中间骨
    //     的旋转就丢了，链式 FK 累乘必然分叉 —— 现场是角色弯腰前倾、
    //     手臂后甩，t=0 相对静止帧位移 0.45~1.6 m。
    //
    // 搬的应该是**每根骨相对自己 rest 的世界旋转增量**：
    //     D_ue(i,t) = W_ue(i,t) · W_ue_rest(i)⁻¹        （Y-up 世界系）
    //     D_z (i,t) = C · D_ue · C⁻¹                     （共轭到 Z-up）
    //     W_ours(i,t) = D_z(i,t) · W_rest_ours(i)
    //     r_ours(i,t) = W_ours(parent,t)⁻¹ · W_ours(i,t)  （按目标父链反解）
    // 其中 C = 绕 X +90°（实测：UE rest FK 的 head Y=1.626 / foot Y=0.082，
    // C 单独就能把它变 Z-up 正立，Δz=+1.543；多乘 Armature 那层 = 180°
    // 会把角色翻过去 —— 早期那版 qPref = C·A 就是栽在这里）。
    //
    // 两个关键性质，让它对**任意**目标骨架都成立：
    //   ① W_ue 是全链 FK，所以 UE 有而目标没有的中间骨，其旋转已经
    //      累积在同名下游骨的 W_ue 里 —— 跳骨不丢信息；
    //   ② invBind 按 rest 世界矩阵算，jointMat = W(t)·invBind = D_z，
    //      rest 自身的世界旋转被完全抵消 —— 所以目标骨架的 rest 旋转
    //      怎么定义都行，AutoRig 不需要为动画改 rest。
    //
    // T 轨道另走增量语义（骨长语义，只保留 root/pelvis），S 全丢。
    //
    // ---------- UE 侧骨架（restPose）----------
    struct UeBone {
        std::string name;
        int parent = -1;
        glm::quat restR{1.0f, 0.0f, 0.0f, 0.0f};
        glm::vec3 restT{0.0f};
    };
    const auto readQ = [](const nlohmann::json& r) {
        return glm::quat(static_cast<float>(r.at(3).get<double>()),
                        static_cast<float>(r.at(0).get<double>()),
                        static_cast<float>(r.at(1).get<double>()),
                        static_cast<float>(r.at(2).get<double>()));
    };
    std::vector<UeBone> ue;
    std::map<std::string, int> ueByName;
    {
        // restPose 的 parent 是**骨名**（根骨为 null），先按名字收下来
        // 再统一转下标 —— 骨表里父未必排在子前面，不能边读边查。
        std::vector<std::string> parentNames;
        for (const auto& e : pkg.value("restPose", nlohmann::json::array())) {
            UeBone b;
            b.name = e.at("name").get<std::string>();
            const auto& t = e.at("t");
            b.restT = glm::vec3(static_cast<float>(t.at(0).get<double>()),
                                static_cast<float>(t.at(1).get<double>()),
                                static_cast<float>(t.at(2).get<double>()));
            b.restR = readQ(e.at("r"));
            const auto& p = e.at("parent");
            parentNames.push_back(p.is_null()
                                      ? std::string()
                                      : p.get<std::string>());
            ueByName[b.name] = static_cast<int>(ue.size());
            ue.push_back(std::move(b));
        }
        for (std::size_t i = 0; i < ue.size(); ++i) {
            auto it = ueByName.find(parentNames[i]);
            ue[i].parent = (parentNames[i].empty() || it == ueByName.end())
                               ? -1 : it->second;
        }
    }
    // UE rest 世界旋转（沿 restPose 父链累乘；父先于子才能一遍算完）。
    std::vector<glm::quat> ueWorldRest(ue.size(), glm::quat(1.0f, 0.0f, 0.0f, 0.0f));
    {
        std::vector<char> done(ue.size(), 0);
        std::size_t left = ue.size();
        while (left > 0) {
            bool progress = false;
            for (std::size_t i = 0; i < ue.size(); ++i) {
                if (done[i]) continue;
                const int p = ue[i].parent;
                if (p >= 0 && !done[static_cast<std::size_t>(p)]) continue;
                ueWorldRest[i] = (p < 0)
                    ? ue[i].restR
                    : ueWorldRest[static_cast<std::size_t>(p)] * ue[i].restR;
                done[i] = 1;
                --left;
                progress = true;
            }
            if (!progress) break;   // 环：剩下保持单位阵
        }
    }

    // Y-up → Z-up 共轭（绕 X +90°）。C 作用向量：(x,y,z) → (x,-z,y)。
    const glm::quat qC = glm::angleAxis(1.57079637f, glm::vec3(1.0f, 0.0f, 0.0f));
    const glm::quat qCInv = glm::inverse(qC);
    auto upSwap = [](const glm::vec3& v) {
        return glm::vec3(v.x, -v.z, v.y);
    };

    // ---------- 目标骨架侧 ----------
    // rest 世界旋转：只取 restLocal 的旋转块（restLocal = T·R，无缩放）。
    // 按 topoOrder 累乘，保证父先于子。
    std::vector<glm::quat> ourRestWorld(m.joints.size(),
                                        glm::quat(1.0f, 0.0f, 0.0f, 0.0f));
    std::vector<glm::quat> ourRestLocal(m.joints.size(),
                                        glm::quat(1.0f, 0.0f, 0.0f, 0.0f));
    for (std::size_t i = 0; i < m.joints.size(); ++i) {
        ourRestLocal[i] = glm::quat_cast(
            glm::mat3(m.joints[i].restLocal));
    }
    for (int idx : m.topoOrder) {
        if (idx < 0 || idx >= static_cast<int>(m.joints.size())) continue;
        const int p = m.joints[static_cast<std::size_t>(idx)].parent;
        ourRestWorld[static_cast<std::size_t>(idx)] =
            (p >= 0 && p < static_cast<int>(m.joints.size()))
                ? ourRestWorld[static_cast<std::size_t>(p)] *
                      ourRestLocal[static_cast<std::size_t>(idx)]
                : ourRestLocal[static_cast<std::size_t>(idx)];
    }
    // 目标骨的局部 rest 平移（T 增量锚点），不是世界位置。
    std::vector<glm::vec3> ourRestT(m.joints.size(), glm::vec3(0.0f));
    for (std::size_t i = 0; i < m.joints.size(); ++i)
        ourRestT[i] = glm::vec3(m.joints[i].restLocal[3]);

    // 骨名 → 目标下标；以及目标下标 → UE 下标（-1 = UE 没有这根骨）。
    std::map<std::string, int> byName;
    for (std::size_t i = 0; i < m.joints.size(); ++i)
        byName[asciiLower(m.joints[i].name)] = static_cast<int>(i);
    std::vector<int> ourToUe(m.joints.size(), -1);
    for (std::size_t i = 0; i < m.joints.size(); ++i) {
        auto it = ueByName.find(m.joints[i].name);
        if (it != ueByName.end()) ourToUe[i] = it->second;
    }

    // 稳定道具骨：AutoRig 给手持道具挂的辅助骨（weapon_*）。UE 包里
    // 没有同名骨，若不给它轨道，采样器会用 rest 局部旋转，FK 时它照样
    // 跟着父骨（hand_r）转 —— 伞就会被甩成斜举。给它一条"抵消父骨
    // 旋转"的 R 轨道：每帧令其世界旋转恒等于 rest 世界旋转，于是
    //     r(i,t) = W(parent,t)⁻¹ · W_rest(i)
    // FK 世界旋转 = W(parent,t)·r = W_rest(i)（恒定），
    // FK 平移仍来自父链（restLocal.T=0，与 hand_r 共位）→ 跟手平移。
    // 静止帧 r=I，jointMat = W_rest·invBind(hand_r) = I，绑定不变。
    std::vector<char> stabilizer(m.joints.size(), 0);
    for (std::size_t i = 0; i < m.joints.size(); ++i) {
        const std::string low = asciiLower(m.joints[i].name);
        if (ourToUe[i] < 0 && low.compare(0, 7, "weapon_") == 0)
            stabilizer[i] = 1;
    }

    // 身高比。⚠ 必须用**主质量带**的高度，不能用全 AABB：
    // anime-girl 举一把伞到头顶上方，全 AABB 3.41 m、本体 1.56 m，
    // 拿 3.41 当身高的后果是 pelvis 的位移 ×1.89 —— 走路第一步就
    // 蹿出去半米，静止帧上看不出任何异常（位移缩放只作用于 T 轨道）。
    // 详见 AutoRig.h 里 dominantBand 的注释。
    {
        float lo = 1.0e30f, hi = -1.0e30f;
        std::vector<float> zs;
        zs.reserve(m.vertexCount());
        for (const SourceSubMesh& sm : m.subMeshes)
            for (const Vertex& v : sm.vertices) {
                zs.push_back(v.pos[2]);
                lo = std::min(lo, v.pos[2]);
                hi = std::max(hi, v.pos[2]);
            }
        const MassBand band = dominantBand(zs, lo, hi);
        rep.modelHeight = band.hi - band.lo;
    }
    if (rep.modelHeight <= 0.01f || rep.ueHeight <= 0.01f) {
        rep.heightScale = 1.0f;
        std::printf("ASSETC WARN reason=height_unknown model=%f ue=%f\n",
                    rep.modelHeight, rep.ueHeight);
    } else {
        rep.heightScale = std::clamp(rep.modelHeight / rep.ueHeight,
                                     0.3f, 3.0f);
    }

    std::set<std::string> existingClips;
    for (const SourceClip& c : m.clips) existingClips.insert(c.name);
    std::set<std::string> missingBones;

    // 一条 UE R 轨道的采样器（线性时间轴 + 最短弧 slerp）。
    struct RotTrack {
        int ueIdx = -1;
        std::vector<float> times;
        std::vector<glm::quat> quats;
        glm::quat at(float t) const {
            const std::size_t n = times.size();
            if (n == 0) return glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
            if (t <= times.front()) return quats.front();
            if (t >= times.back()) return quats.back();
            std::size_t lo = 0, hi = n - 1;
            while (lo + 1 < hi) {
                const std::size_t mid = (lo + hi) / 2;
                if (times[mid] <= t) lo = mid; else hi = mid;
            }
            const float span = times[hi] - times[lo];
            const float f = (span > 0.0f) ? (t - times[lo]) / span : 0.0f;
            glm::quat b = quats[hi];
            if (glm::dot(quats[lo], b) < 0.0f)
                b = glm::quat(-b.w, -b.x, -b.y, -b.z);
            return glm::normalize(glm::slerp(quats[lo], b, f));
        }
    };

    for (const nlohmann::json& jc : clips) {
        SourceClip clip;
        clip.name = jc.at("name").get<std::string>();
        clip.duration = jc.value("duration", 0.0f);
        if (existingClips.count(clip.name)) {
            ++rep.skippedClips;
            continue;
        }

        // ---- 收集本 clip 的 UE R 轨道（按 UE 骨名，不按目标骨名）----
        std::vector<RotTrack> rotTracks(ue.size());
        std::vector<float> axis;      // 统一时间轴：取最长的一条 R 轨道
        for (const nlohmann::json& jt : jc.at("tracks")) {
            if (jt.value("path", -1) != 1) continue;
            auto it = ueByName.find(jt.at("joint").get<std::string>());
            if (it == ueByName.end()) continue;
            RotTrack& rt = rotTracks[static_cast<std::size_t>(it->second)];
            rt.ueIdx = it->second;
            for (const auto& t : jt.at("times"))
                rt.times.push_back(t.get<float>());
            const auto& vals = jt.at("values");
            for (std::size_t i = 0; i + 4 <= vals.size(); i += 4)
                rt.quats.push_back(glm::quat(
                    static_cast<float>(vals[i + 3].get<double>()),
                    static_cast<float>(vals[i + 0].get<double>()),
                    static_cast<float>(vals[i + 1].get<double>()),
                    static_cast<float>(vals[i + 2].get<double>())));
            if (rt.times.size() > axis.size()) axis = rt.times;
        }
        if (axis.empty()) {
            ++rep.skippedClips;
            continue;
        }

        // ---- 逐帧：UE FK → 世界增量 → 共轭 → 目标 FK 反解 ----
        std::vector<std::vector<glm::quat>> outR(m.joints.size());
        for (std::size_t i = 0; i < m.joints.size(); ++i)
            if (ourToUe[i] >= 0 || stabilizer[i])
                outR[i].reserve(axis.size());

        std::vector<glm::quat> ueW(ue.size(),
                                  glm::quat(1.0f, 0.0f, 0.0f, 0.0f));
        std::vector<glm::quat> ourW(m.joints.size(),
                                   glm::quat(1.0f, 0.0f, 0.0f, 0.0f));
        for (float t : axis) {
            // UE 世界旋转：按 restPose 顺序（父先于子）累乘。
            for (std::size_t i = 0; i < ue.size(); ++i) {
                const RotTrack& rt = rotTracks[i];
                const glm::quat q = (rt.ueIdx >= 0) ? rt.at(t) : ue[i].restR;
                const int p = ue[i].parent;
                ueW[i] = (p >= 0) ? ueW[static_cast<std::size_t>(p)] * q : q;
            }
            // 目标世界旋转 = D_z · W_rest_ours
            for (std::size_t i = 0; i < m.joints.size(); ++i) {
                if (ourToUe[i] < 0) {
                    ourW[i] = ourRestWorld[i];
                    continue;
                }
                const int u = ourToUe[i];
                const glm::quat D = ueW[static_cast<std::size_t>(u)] *
                    glm::inverse(ueWorldRest[static_cast<std::size_t>(u)]);
                const glm::quat Dz = qC * D * qCInv;
                ourW[i] = Dz * ourRestWorld[i];
            }
            // 反解局部旋转：r(i) = W(parent)⁻¹ · W(i)（按目标父链）
            for (std::size_t i = 0; i < m.joints.size(); ++i) {
                if (ourToUe[i] < 0 && !stabilizer[i]) continue;
                const int p = m.joints[i].parent;
                const glm::quat r =
                    (p >= 0 && p < static_cast<int>(m.joints.size()))
                        ? glm::inverse(ourW[static_cast<std::size_t>(p)]) *
                              ourW[i]
                        : ourW[i];
                outR[i].push_back(glm::normalize(r));
            }
        }

        for (std::size_t i = 0; i < m.joints.size(); ++i) {
            if (ourToUe[i] < 0 && !stabilizer[i]) continue;
            SourceTrack tr;
            tr.joint = static_cast<int>(i);
            tr.path = 1;
            tr.step = false;
            tr.times = axis;
            for (const glm::quat& q : outR[i])
                tr.values.push_back(glm::vec4(q.x, q.y, q.z, q.w));
            clip.tracks.push_back(std::move(tr));
            ++rep.adoptedTracks;
        }

        // ---- T 轨道：骨长语义，只保留 root / pelvis，用增量 ----
        // t_ours = restLocal.T + C·(t_track − t_rest_ue) × heightScale
        // 静止时 delta≈0（骨盆留在模型自己的位置），动画时按身高比缩放。
        for (const nlohmann::json& jt : jc.at("tracks")) {
            const std::string jointName = jt.at("joint").get<std::string>();
            const int path = jt.value("path", -1);
            if (path == 2) { ++rep.droppedTracks; continue; }
            if (path != 0) continue;
            const std::string low = asciiLower(jointName);
            const bool isRoot = low == "root" || low == "pelvis";
            if (!isRoot) { ++rep.droppedTracks; continue; }
            const auto it = byName.find(low);
            if (it == byName.end()) {
                ++rep.droppedTracks;
                missingBones.insert(jointName);
                continue;
            }
            const std::size_t oi = static_cast<std::size_t>(it->second);
            auto rtIt = ueByName.find(jointName);
            const bool haveRest = rtIt != ueByName.end();
            const glm::vec3 ueRestTv = haveRest
                ? ue[static_cast<std::size_t>(rtIt->second)].restT
                : glm::vec3(0.0f);
            SourceTrack tr;
            tr.joint = it->second;
            tr.path = 0;
            tr.step = jt.value("step", false);
            for (const auto& t : jt.at("times"))
                tr.times.push_back(t.get<float>());
            const auto& vals = jt.at("values");
            tr.values.reserve(vals.size() / 3);
            for (std::size_t i = 0; i + 3 <= vals.size(); i += 3) {
                const glm::vec3 tk(vals[i], vals[i + 1], vals[i + 2]);
                const glm::vec3 delta = haveRest
                    ? upSwap(tk - ueRestTv) * rep.heightScale
                    : upSwap(tk) * rep.heightScale;
                tr.values.push_back(glm::vec4(ourRestT[oi] + delta, 1.0f));
            }
            clip.tracks.push_back(std::move(tr));
            ++rep.adoptedTracks;
        }

        if (clip.tracks.empty()) {
            ++rep.skippedClips;
            continue;
        }
        m.clips.push_back(std::move(clip));
        ++rep.adoptedClips;
    }

    rep.missingTrackBones.assign(missingBones.begin(), missingBones.end());
    return rep.adoptedClips > 0;
}

// ============================================================
// 材质贴图接线
// ============================================================
bool adoptMaterialTextures(SourceModel& m, const std::string& fbxDir,
                           const std::string& assetRoot, IngestReport& rep) {
    namespace fs = std::filesystem;
    const fs::path matDir = fs::path(fbxDir) / "Materials";
    const fs::path texDir = fs::path(fbxDir) / "Textures";
    if (!fs::is_directory(matDir)) return true;   // 没有 JSON 目录 = 无事可做

    const std::string stem = m.name.empty() ? "character" : m.name;
    const fs::path destDir = fs::path(assetRoot) / "textures" /
                             "characters" / stem;
    std::error_code ec;
    fs::create_directories(destDir, ec);
    if (ec) {
        std::printf("ASSETC FAIL reason=texture_dir_create dir=%s\n",
                    destDir.string().c_str());
        return false;
    }

    // 贴图名 → 拷进资产后的相对路径（同一路径多个材质共享，只拷一次）。
    std::map<std::string, std::string> copied;   // 源绝对路径 → 相对资产根

    auto adoptSlot = [&](const nlohmann::json& texEnvs, const char* slot,
                         std::string& rawOut, std::string& pathOut) -> bool {
        auto slotIt = texEnvs.find(slot);
        if (slotIt == texEnvs.end()) return false;
        const nlohmann::json& t = slotIt->value("m_Texture",
                                                nlohmann::json::object());
        if (t.value("IsNull", true)) return false;
        const std::string texName = t.value("Name", "");
        if (texName.empty()) return false;
        // 在 Textures/ 里找这个贴图（UE 导出是 png；宽松起见多试几个后缀）。
        fs::path src;
        for (const char* ext : {".png", ".jpg", ".jpeg", ".tga"}) {
            fs::path cand = texDir / (texName + ext);
            if (fs::is_regular_file(cand)) { src = cand; break; }
        }
        if (src.empty()) return false;

        auto seen = copied.find(src.string());
        std::string rel;
        if (seen != copied.end()) {
            rel = seen->second;
        } else {
            fs::path dst = destDir / src.filename();
            fs::copy_file(src, dst, fs::copy_options::overwrite_existing, ec);
            if (ec) {
                std::printf("ASSETC FAIL reason=texture_copy src=%s err=%s\n",
                            src.string().c_str(), ec.message().c_str());
                return false;
            }
            rel = fs::relative(dst, fs::path(assetRoot), ec).generic_string();
            if (ec || rel.empty()) rel = dst.generic_string();
            copied.emplace(src.string(), rel);
            ++rep.texturesCopied;
        }
        rawOut = rel;
        pathOut = rel;
        return true;
    };

    for (SourceMaterial& mat : m.materials) {
        const fs::path jp = matDir / (mat.name + ".json");
        if (!fs::is_regular_file(jp)) continue;
        std::ifstream f(jp, std::ios::binary);
        if (!f) continue;
        try {
            nlohmann::json j = nlohmann::json::parse(
                f, nullptr, /*allow_exceptions=*/true);
            const nlohmann::json& texEnvs =
                j["m_SavedProperties"]["m_TexEnvs"];
            bool touched = false;
            // `_MainTex` = Diffuse/Albedo，照接。
            if (adoptSlot(texEnvs, "_MainTex", mat.albedoRaw, mat.albedoPath))
                touched = true;
            // `_LightTex` 是 **toon shader 的复合光照槽**，不是 PBR 的切线
            // 空间 normal map：anime-girl 的 `*_N.png` 蓝通道均值只有 ~120
            // （标准 normal 平坦区应 ≈255），`Female_Face_Lightmap` 更是
            // 绿底橙脸的阴影 LUT。若按 PBR `n = tex*2-1` 解码，法线会被
            // 压成近水平 → 全身过曝、彩色贴图被冲成"白底黑斑的玻璃"，
            // 反而丢掉角色细节。实测见 docs/character_ingest.md。
            // 所以：贴图照拷进资产（不丢文件）、原始引用记进 normalRaw
            // 备查，但 **normalPath 留空**，让引擎用几何法线着色。
            // 未来若遇到标准 PBR 资产（glTF 的 normalTexture / `_BumpMap`），
            // 走的是 FbxImport/glTF 自己的槽位，不受这条规则影响。
            {
                std::string raw, rel;
                if (adoptSlot(texEnvs, "_LightTex", raw, rel)) {
                    mat.normalRaw = raw;
                    touched = true;
                }
            }
            if (touched) ++rep.materialsUpdated;
        } catch (const std::exception&) {
            // 材质 JSON 坏了不拦整条管线 —— 该材质退回"无贴图"。
            continue;
        }
    }
    return true;
}

} // namespace assetio
