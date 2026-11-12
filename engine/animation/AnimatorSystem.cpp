// ============================================================
// animation/AnimatorSystem.cpp
//
// A1（2026-10-19）：多了一条"AnimatorComponent 接管"的路径。两条路径
// 共用同一段推进 / 采样代码，只在**取字段**与**镜像回写**两处分叉 ——
// 复制一份循环出来的话，A2 加 crossfade 时必然只改到其中一份。
// ============================================================

#include "animation/AnimatorSystem.h"

#include "animation/NlaTimeline.h"   // R9 NLA 求值器
#include "animation/Locomotion.h"    // P1：moveAngleDegFrom（8 向图输入）
#include "assets/AssetPath.h"        // P0：作者链资产路径
#include "assets/Model.h"
#include "core/Logger.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <system_error>

namespace animation {

namespace {

// P0 端到端验收锚点开关。**默认关**：不设这个环境变量时连 getenv 都只跑
// 一次（静态局部变量），tick 里多出来的只有一个 bool 判断，日志一行不多 ——
// 全量回归对日志条数的断言不受影响。
bool p0PoseDumpEnabled() {
    static const bool on = [] {
        const char* e = std::getenv("MYVK_ANIM_P0_DUMP");
        return e && e[0] && e[0] != '0';
    }();
    return on;
}

// FNV-1a，按字节吃 jointMatrices。目的不是加密，是让"两份资产求出来的
// 姿势"在日志里可逐位比较：缓动改一个分量，摘要就变；同一份资产跑两次，
// 摘要必须一模一样。
uint64_t poseDigest(const std::vector<glm::mat4>& joints) {
    uint64_t h = 0xcbf29ce484222325ull;
    for (const glm::mat4& m : joints) {
        const auto* p = reinterpret_cast<const unsigned char*>(&m);
        for (std::size_t i = 0; i < sizeof(glm::mat4); ++i) {
            h ^= static_cast<uint64_t>(p[i]);
            h *= 0x100000001b3ull;
        }
    }
    return h;
}

// 把 time 归一到 [0, dur)。负值也兜住（speed 可以被 Inspector 设成负数，
// 虽然滑块下限是 0，但组件是公开字段，别假定）。
float wrapTime(float t, float dur) {
    if (dur <= 0.0f) return 0.0f;
    float r = std::fmod(t, dur);
    if (r < 0.0f) r += dur;
    // fmod 在 t 恰好等于 dur 的整数倍时会给出 0，但浮点累积可能给出
    // dur - ε 或 dur 本身（后者会溢出一帧）。夹一下更稳。
    if (r >= dur) r = 0.0f;
    return r;
}

// 交叉淡入淡出的权重曲线：smoothstep。
//
// 为什么不用线性：线性权重下**角速度在两端是突变的**，过渡的两头各有一个
// 肉眼可见的"顿挫"（也就是做了过渡仍然显得僵硬）。smoothstep 的导数在
// 0 与 1 处为 0，与两侧的稳态播放衔接得上 —— 这才是"看着顺"的关键。
//
// 2026-10-29（R9）：实现搬到 `animation::smoothFade`（Pose.h）—— NLA 的
// strip 交叉淡入是同一件事，两处各写一个三行式子，迟早有人只改一边，
// 然后就变成"层的淡入和片段的淡入手感不一样"这种没人会报的偏差。
// 表达式一字未改，所以行为逐位不变。
float fadeWeight(float t) { return smoothFade(t); }

} // namespace

const AnimController* AnimatorSystem::controllerFor(const std::string& path) {
    if (path.empty()) return nullptr;
    auto it = m_ctlCache.find(path);
    if (it != m_ctlCache.end()) return it->second.get();

    std::shared_ptr<AnimController> ctl = loadAnimController(path);
    // 失败也缓存（见头文件里的说明）：配错路径的实体不该每帧 fopen 一次。
    // 日志只在这里打一次，因为这里是一次性的加载点。
    if (!ctl->valid()) {
        VK_LOG_ERROR("ANIM-CTL-BAD path=%s err=[%s] → 状态机不接管，"
                     "回落到单 clip 直放",
                     path.c_str(), ctl->error.c_str());
    } else {
        VK_LOG_INFO("ANIM-CTL-LOAD path=%s states=%d params=%d transitions=%d "
                    "default=%s",
                    path.c_str(), static_cast<int>(ctl->states.size()),
                    static_cast<int>(ctl->params.size()),
                    static_cast<int>(ctl->transitions.size()),
                    ctl->stateName(ctl->defaultState));
    }
    it = m_ctlCache.emplace(path, ctl).first;
    return it->second.get();
}

// ============================================================
// P0 作者链（2026-11-10）：把编辑器资产接进运行时求值器
//
// 这两个函数刻意做成「读文件 → 解析成纯函数能消费的对象 → 缓存」，
// 不碰组件、不碰 GPU、不写全局状态。于是同一份资产既能给编辑器预览
// （CharacterWindow 直调 resolveEditTracks / ConstraintStack::evaluate），
// 也能给 Play 里的 AnimatorSystem —— 判据③「预览 == 运行」不是靠
// 两边各写一遍相同逻辑，而是**调用同一个函数**。
// ============================================================

const std::vector<ResolvedTrack>* AnimatorSystem::editClipFor(
    const std::string& path, const assets::Skeleton& skel) {
    if (path.empty()) return nullptr;   // 老场景：连 stat 都不做
    // 场景里存的是相对资产根的路径；自检 / 外部工具允许给绝对路径
    // （`fs::path(root) / absolute` 在 Windows 上会丢掉 root，先短路更明确）。
    const std::string abs = std::filesystem::path(path).is_absolute()
                                ? path : assets::resolveAssetPath(path);
    EditFile& f = m_editFiles[path];

    if (f.checkedFrame != m_frames) {
        f.checkedFrame = m_frames;
        std::error_code ec;
        const auto stamp = std::filesystem::last_write_time(abs, ec);
        if (ec) {
            // **配错路径必须看得见**。以前这里静默 return，开发者只会看到
            // "打的帧没生效"而日志一行线索都没有。与成功/解析失败同用
            // `ANIM-EDIT-LOAD ok=0` 前缀，验收脚本只需认一个锚点。
            f.valid = false;
            m_editResolved.erase(path);
            if (!f.missLogged) {
                f.missLogged = true;
                VK_LOG_WARN("ANIM-EDIT-LOAD path=%s ok=0 tracks=0 keys=0 "
                            "eased=0 dur=0.000 err=[文件不存在或不可读]",
                            path.c_str());
            }
        } else if (!f.valid || stamp != f.stamp) {
            f.missLogged = false;
            f.stamp = stamp;
            EditClip c;
            std::string err;
            const bool ok = loadEditClip(abs, c, err);
            f.valid = ok;
            f.clip = ok ? std::move(c) : EditClip{};
            f.eased = 0;
            if (ok)
                for (const EditTrack& t : f.clip.tracks)
                    if (t.hasEasing()) ++f.eased;
            // 文件变了 → 所有骨架上的解析结果一起作废。
            m_editResolved.erase(path);
            VK_LOG_INFO("ANIM-EDIT-LOAD path=%s ok=%d tracks=%d keys=%d "
                        "eased=%d dur=%.3f err=[%s]",
                        path.c_str(), ok ? 1 : 0,
                        static_cast<int>(f.clip.tracks.size()),
                        f.clip.totalKeys(), f.eased,
                        static_cast<double>(f.clip.duration), err.c_str());
        }
    }
    if (!f.valid) return nullptr;

    auto& bySkel = m_editResolved[path];
    auto it = bySkel.find(&skel);
    if (it != bySkel.end()) return &it->second;
    // `resolveEditTracks` 内部会为带缓动的轨道烘出 `animation::Curve`，
    // 于是贝塞尔 / 手柄 / 缓动在这里就真的进了运行时采样（P0 判据②）。
    std::vector<ResolvedTrack> r;
    resolveEditTracks(skel, f.clip, r);
    return &bySkel.emplace(&skel, std::move(r)).first->second;
}

const ConstraintStack* AnimatorSystem::constraintsFor(
    const std::string& path, const assets::Skeleton& skel) {
    if (path.empty()) return nullptr;
    const std::string abs = std::filesystem::path(path).is_absolute()
                                ? path : assets::resolveAssetPath(path);
    ConFile& f = m_conFiles[path];

    if (f.checkedFrame != m_frames) {
        f.checkedFrame = m_frames;
        std::error_code ec;
        const auto stamp = std::filesystem::last_write_time(abs, ec);
        if (ec) {
            f.valid = false;
            m_conCache.erase(path);
            if (!f.missLogged) {
                f.missLogged = true;
                VK_LOG_WARN("CONSTRAINT-RT-LOAD path=%s ok=0 n=0 unresolved=0 "
                            "err=[文件不存在或不可读]", path.c_str());
            }
        } else if (!f.valid || stamp != f.stamp) {
            f.missLogged = false;
            f.stamp = stamp;
            m_conCache.erase(path);
            ConstraintStack st;
            std::string err;
            int unresolved = 0;
            const bool ok = loadConstraints(abs, skel, st, err, &unresolved);
            const int loaded = st.size();   // move 之前取，别打 0
            f.valid = ok;
            if (ok) m_conCache[path].emplace(&skel, std::move(st));
            VK_LOG_INFO("CONSTRAINT-RT-LOAD path=%s ok=%d n=%d unresolved=%d "
                        "err=[%s]",
                        path.c_str(), ok ? 1 : 0, ok ? loaded : 0,
                        unresolved, err.c_str());
        }
    }
    if (!f.valid) return nullptr;

    auto& bySkel = m_conCache[path];
    auto it = bySkel.find(&skel);
    if (it != bySkel.end()) return &it->second;
    ConstraintStack st;
    std::string err;
    int unresolved = 0;
    if (!loadConstraints(abs, skel, st, err, &unresolved)) return nullptr;
    return &bySkel.emplace(&skel, std::move(st)).first->second;
}

// ============================================================
// P1 可组合求值图：资产缓存 + 热重载
//
// 与 P0 的 `editClipFor` 同一套纪律（按路径缓存、mtime 热重载、失败也
// 缓存、空路径连 stat 都不做），额外处理三件事：
//   · BoneMap 与骨架绑定 → 按 `const Skeleton*` 各解析一次；
//   · RetargetProfile 可能在图里指另一个文件 → 单独加载；
//   · RetargetSource 是 9.6 MB 的 UE 包 → 按路径全局共享，只解析一次。
// ============================================================
AnimatorSystem::GraphFile* AnimatorSystem::graphFor(
    const std::string& graphPath, const std::string& boneMapPath,
    const assets::Skeleton& skel) {
    if (graphPath.empty()) return nullptr;   // 老场景：连 stat 都不做
    const auto abs = [](const std::string& p) {
        return std::filesystem::path(p).is_absolute()
                   ? p : assets::resolveAssetPath(p);
    };
    const std::string graphAbs = abs(graphPath);
    // 同一张图 + 不同 BoneMap = 不同的缓存项。否则在 Inspector 里换映射
    // 只会命中第一次解析出来的旧 `resolved`（判据④）。
    const std::string key = graphPath + '\n' + boneMapPath;
    GraphFile& f = m_graphFiles[key];

    if (f.checkedFrame != m_frames) {
        f.checkedFrame = m_frames;
        std::error_code ec;
        const auto stamp = std::filesystem::last_write_time(graphAbs, ec);
        // 图没动、只改了 RetargetProfile / BoneMap 也要重载。文件不存在
        // 记成 epoch，之后把文件补上会自动生效（与 P0 作者链同纪律）。
        const auto stampOf = [&abs](const std::string& p) {
            if (p.empty()) return std::filesystem::file_time_type{};
            std::error_code e;
            const auto s = std::filesystem::last_write_time(abs(p), e);
            return e ? std::filesystem::file_time_type{} : s;
        };
        const auto pstamp = stampOf(f.graph.retargetProfilePath);
        const auto bstamp = stampOf(boneMapPath);
        const bool profileChanged = pstamp != f.profileStamp;
        const bool boneMapChanged = bstamp != f.boneMapStamp;
        const bool graphChanged = !f.loadedOnce || stamp != f.stamp;
        if (ec) {
            f.valid = false;
            f.loadedOnce = false;   // 文件重新出现时（哪怕 mtime 相同）也重试
            if (!f.missLogged) {
                f.missLogged = true;
                VK_LOG_WARN("ANIM-GRAPH-LOAD path=%s ok=0 nodes=0 "
                            "err=[文件不存在或不可读]", graphPath.c_str());
            }
        } else if (graphChanged || profileChanged || boneMapChanged) {
            VK_LOG_INFO("ANIM-P1-RELOAD path=%s graph=%d profile=%d "
                        "bonemap=%d", graphPath.c_str(), graphChanged ? 1 : 0,
                        profileChanged ? 1 : 0, boneMapChanged ? 1 : 0);
            f.missLogged = false;
            f.stamp = stamp;
            f.profileStamp = pstamp;
            f.boneMapStamp = bstamp;
            AnimGraph g;
            std::string err;
            const bool ok = g.load(graphAbs, err);
            f.loadedOnce = true;
            if (ok) {
                f.graph = std::move(g);
                // 新图可能改了 `retargetProfilePath`：用**新路径**重记 stamp，
                // 否则下一帧会把「路径变了」误判成文件变化、每帧重载。
                f.profileStamp = stampOf(f.graph.retargetProfilePath);
                f.boneMapStamp = stampOf(boneMapPath);
                // 只改依赖文件不抬 revision：默认值不该被重灌，否则改
                // BoneMap 时正在跑的 Speed / Direction 会跳回默认。
                if (graphChanged) {
                    ++f.revision;
                    for (auto& kv : m_graphInstances)
                        kv.second.graphRevision = 0;
                }

                // ---- RetargetProfile：图里指定就加载，否则用默认内置 ----
                f.profile = RetargetProfile{};
                f.profile.name = "default";
                f.profile.sourcePackage = "ue/mannequin/ue_clips.json";
                if (!f.graph.retargetProfilePath.empty()) {
                    RetargetProfile rp;
                    if (loadRetargetProfile(
                            abs(f.graph.retargetProfilePath), rp, err))
                        f.profile = std::move(rp);
                    else
                        VK_LOG_WARN("ANIM-P1-PROFILE path=%s ok=0 "
                                    "err=[%s] → 用默认策略",
                                    f.graph.retargetProfilePath.c_str(),
                                    err.c_str());
                }

                // ---- BoneMap：组件指定就加载，否则内置 UE5 Mannequin ----
                BoneMap bm;
                if (boneMapPath.empty()) {
                    bm = BoneMap::mannequin();
                } else {
                    if (!loadBoneMap(abs(boneMapPath), bm, err)) {
                        VK_LOG_WARN("ANIM-P1-BONEMAP path=%s ok=0 err=[%s] "
                                    "→ 用内置模板", boneMapPath.c_str(),
                                    err.c_str());
                        bm = BoneMap::mannequin();
                    }
                }
                std::string bmErr;
                const BoneMapResolveReport rr =
                    resolveBoneMap(skel, bm, &bmErr);
                f.boneMap = std::move(bm);
                VK_LOG_INFO("ANIM-P1-BONEMAP slots=%d missing=%d props=%d "
                            "err=[%s]", rr.slotsHit, rr.slotsMissing,
                            rr.propBonesHit,
                            bmErr.empty() ? "(none)" : bmErr.c_str());

                // ---- RetargetSource：只在真的有 retarget 节点时加载 ----
                bool needSource = false;
                for (const auto& n : f.graph.nodes)
                    if (n.impl && std::string(n.impl->kindName()) == "retarget")
                        needSource = true;
                f.source.reset();
                if (needSource) {
                    const std::string srcPath = abs(f.profile.sourcePackage);
                    auto sit = m_retargetSources.find(srcPath);
                    if (sit == m_retargetSources.end()) {
                        auto src = std::make_shared<RetargetSource>();
                        std::string srcErr;
                        if (!src->load(srcPath, srcErr))
                            VK_LOG_WARN("RETARGET-SRC path=%s ok=0 err=[%s]",
                                        srcPath.c_str(), srcErr.c_str());
                        sit = m_retargetSources.emplace(srcPath, src).first;
                    }
                    if (sit->second->valid()) f.source = sit->second;
                }

                VK_LOG_INFO("ANIM-GRAPH-LOAD path=%s ok=%d nodes=%d "
                            "output=%d profile=%s source=%s err=[%s]",
                            graphPath.c_str(), 1, f.graph.nodeCount(),
                            f.graph.outputNode, f.profile.name.c_str(),
                            f.source ? "yes" : "no", err.c_str());
                f.valid = true;
            } else {
                f.valid = false;
                VK_LOG_WARN("ANIM-GRAPH-LOAD path=%s ok=0 nodes=0 err=[%s]",
                            graphPath.c_str(), err.c_str());
            }
        }
    }
    return f.valid ? &f : nullptr;
}

const StridePhaseCurve* AnimatorSystem::strideCurveFor(
    const assets::Skeleton& skel, const assets::AnimationClip& clip) {
    // key = 骨架地址 + clip 名 + 时长（毫秒）。见头文件里的说明：
    // 不带时长的话，"同一个 clip 名被重新烤过"会留着旧相位的曲线。
    std::string key = std::to_string(static_cast<unsigned long long>(
        reinterpret_cast<uintptr_t>(&skel)));
    key += '\x1f';
    key += clip.name;
    key += '\x1f';
    key += std::to_string(static_cast<int>(std::lround(clip.duration * 1000.0f)));

    const auto it = m_strideCurves.find(key);
    if (it != m_strideCurves.end())
        return it->second.valid() ? &it->second : nullptr;

    StridePhaseCurve cv;
    const StrideInfo si = measureClipStride(skel, clip, &cv);
    float gMin = 1.0f, gMax = 1.0f, gMean = 1.0f;
    cv.stats(gMin, gMax, gMean);
    if (si.ok && cv.valid()) {
        VK_LOG_INFO("ANIM-STRIDE-CURVE clip=%s nominal=%.3f bins=%d "
                    "gain=[%.3f, %.3f] mean=%.3f",
                    clip.name.c_str(), static_cast<double>(si.nominalSpeed),
                    cv.bins, static_cast<double>(gMin),
                    static_cast<double>(gMax), static_cast<double>(gMean));
    } else {
        // 量不出来不是错误（挥手 / idle / 非人形骨架）→ 存一条 invalid，
        // 这条路径上 `time += dt * speed` 逐位不变。
        VK_LOG_INFO("ANIM-STRIDE-CURVE-SKIP clip=%s reason='%s'",
                    clip.name.c_str(),
                    si.ok ? "曲线为空（承重 bin 太少）" : si.error.c_str());
        cv = StridePhaseCurve{};
    }
    // 失败也缓存（见头文件的说明）：不缓存的话这个实体每帧重量一次。
    const auto ins = m_strideCurves.emplace(std::move(key), std::move(cv));
    return ins.first->second.valid() ? &ins.first->second : nullptr;
}

const SpringRig& AnimatorSystem::rigFor(const assets::Skeleton& skel,
                                        const std::vector<std::string>& prefixes) {
    RigKey key;
    key.skel = &skel;
    // 前缀拼起来当 key 的一部分。分隔符用 \x1f（不会出现在骨骼名里），
    // 否则 {"hair_"} 与 {"hair"} + {"_"} 这类组合会撞同一个 key。
    for (const std::string& p : prefixes) {
        key.prefixes += p;
        key.prefixes += '\x1f';
    }

    const auto it = m_rigCache.find(key);
    if (it != m_rigCache.end()) return it->second;

    // ⚠ 用 std::map 而不是 unordered_map：这里返回的是**引用**，而
    //   unordered_map 在 rehash 时会让所有元素引用失效（拿回一份悬垂的
    //   SpringRig，症状是头发位置读成随机数）。std::map 的节点地址稳定。
    //
    // 另外不能塞进 `ecs::SpringBoneComponent` 里缓存：那是场景数据，
    // 会跟着撤销快照与序列化走，而 SpringRig 是派生数据。
    auto ins = m_rigCache.emplace(key, buildSpringRig(skel, prefixes));

    // 只在**新建**时打一条。这是"接上了但头发一动不动"这一类问题的
    // 唯一直接证据：识别到 0 根 = 前缀没命中（真实资产 alicia 的骨叫
    // `hair1_L`，第一版默认前缀 `hair_` 就在这里栽过）。
    // 一次构建一条，角色数量是个位数，不会刷屏。
    {
        std::string pfx;
        for (const std::string& p : prefixes) {
            if (!pfx.empty()) pfx += ",";
            pfx += p;
        }
        if (pfx.empty()) pfx = "<default>";
        VK_LOG_INFO("ANIM-SPRING-RIG bones=%d joints=%d prefixes=[%s]",
                    ins.first->second.count(), skel.jointCount(), pfx.c_str());
    }
    return ins.first->second;
}

const BoneMask& AnimatorSystem::maskFor(const assets::Skeleton& skel,
                                       const BoneMaskSpec& spec) {
    // key = 骨架地址 + spec 摘要。地址进 key 是必须的：同一份 spec
    // （"spine"）落到不同骨架上，解出来的 weights 长度都不一样。
    std::string key = std::to_string(
        static_cast<unsigned long long>(
            reinterpret_cast<uintptr_t>(&skel)));
    key += '\x1f';
    key += boneMaskKey(spec);

    const auto it = m_maskCache.find(key);
    if (it != m_maskCache.end()) return it->second;

    BoneMask m = buildBoneMask(skel, spec);
    // 只在**新建**时打一条（缓存命中不打了）。这是"配了层却一动不动"的
    // 唯一直接证据：`included=0` 一定是 root 名字没命中（真实资产的骨叫
    // `mixamorig:Spine1`，第一版默认 root 写 `spine_01` 就在这里栽过）。
    if (m.unresolved > 0 || m.empty()) {
        VK_LOG_WARN("ANIM-MASK-UNRESOLVED mode=%s roots=%d first=[%s] "
                    "joints=%d included=%d → 该 root 一根骨都没命中，"
                    "这一层等于不生效",
                    boneMaskModeName(spec.mode),
                    static_cast<int>(spec.roots.size()),
                    m.firstProblem.c_str(), skel.jointCount(), m.included);
    } else {
        VK_LOG_INFO("ANIM-MASK mode=%s roots=%d joints=%d included=%d",
                    boneMaskModeName(spec.mode),
                    static_cast<int>(spec.roots.size()), skel.jointCount(),
                    m.included);
    }
    return m_maskCache.emplace(std::move(key), std::move(m)).first->second;
}

int AnimatorSystem::applyLayers(const assets::Skeleton& skel, Pose& pose,
                                ecs::AnimatorComponent& an, float dt,
                                bool advance, uint32_t entityId) {
    int applied = 0;
    for (size_t li = 0; li < an.layers.size(); ++li) {
        ecs::AnimLayer& L = an.layers[li];

        // ---- 层关闭的三种形态，一律"什么都不做" ----
        // ① clip 空：配了一半的中间状态（见 Components.h 的约束 ③）
        // ② weight 0：用户把滑块拉到底 = 逐位回到没有这一层
        // ③ 遮罩一根骨都没命中：buildBoneMask 会给全 0，blend 直接短路
        if (L.clip.empty() || L.weight <= 0.0f) {
            // ⚠ 这里**不清** playingClip：清掉的话，用户把 weight 拉回 0.8
            //   会重新触发一次淡入（"拉滑块 → 动作从第一帧重来"）。
            continue;
        }

        const assets::AnimationClip* c = skel.findClip(L.clip);
        if (!c) {
            // 逐层只喊一次（用 playingClip 当"喊过了"的标记有点脏，所以
            // 这里改用 time < 0 的哨兵：不值得为此加一个字段，而每帧
            // fopen/刷日志的代价是整段日志没人看）。
            if (L.playingClip != L.clip) {
                VK_LOG_WARN("ANIM-LAYER-CLIP-MISSING layer=[%s] clip=[%s] "
                            "→ 该层跳过（findClip 是逐字比较）",
                            L.name.c_str(), L.clip.c_str());
                L.playingClip = L.clip;
            }
            continue;
        }

        // ---- 换 clip：重置播放头 + 重新开始淡入 ----
        if (L.playingClip != L.clip) {
            L.playingClip = L.clip;
            L.time = 0.0f;
            L.fadeT = L.fadeDur > 0.0f ? 0.0f : 1.0f;
            // ⚠ 事件的上一帧播放头也要归零（B2）。不归零的话，新 clip 的
            //   事件表会被"上一段停在哪"当起点 —— 第一个事件随机漏发。
            L.eventPrev = 0.0f;
        }

        // ---- 播放头 ----
        // 与底座同一个 wrapTime 语义（负 speed 也兜住、恰好整圈也归零）。
        const float dur = c->duration;
        const float evPrev = L.eventPrev;
        if (advance && L.playing) {
            L.time += dt * L.speed;
            if (dur > 0.0f) {
                if (L.loop) {
                    if (L.time >= dur || L.time < 0.0f)
                        L.time = wrapTime(L.time, dur);
                } else {
                    L.time = std::clamp(L.time, 0.0f, dur);
                }
            } else if (L.time < 0.0f) {
                L.time = 0.0f;
            }
        }
        // ⚠ 无论这一层最终有没有混进去，`eventPrev` 都要推进：权重被拉到 0
        //   的那段时间播放头仍在走（只是不参与混合），不推进的话下次把权重
        //   拉回来会一次性把中间整段的事件全吐出来（"凭空多出 40 次脚步声"）。
        L.eventPrev = L.time;

        // ---- 淡入 ----
        // ⚠ `!advance`（编辑器非 Play，dt=0）时**视为已经淡完**：
        //   否则用户刚配好一层、还没进 Play，在视口里看到的是 weight=0
        //   的姿态 —— 与"层没生效"完全一样，是这条功能最容易挨骂的地方。
        float fadeW = 1.0f;
        if (advance && L.fadeDur > 0.0f && L.fadeT < 1.0f) {
            L.fadeT = std::min(1.0f,
                               L.fadeT + dt / std::max(L.fadeDur, 1.0e-4f));
            fadeW = fadeWeight(L.fadeT);
        } else if (!advance) {
            L.fadeT = 1.0f;
        }

        const float w = L.weight * fadeW;
        if (w <= 0.0f) continue;

        // ---- 事件（B2）----
        // 只有"真的混进去了"的层才发事件：权重 0 的层在画面上不存在，
        // 它的脚步声也不该响（否则"关掉上层"变成"声音还在"）。
        if (!an.eventTracks.empty()) {
            const AnimEventTrack* tr = findAnimEventTrack(an.eventTracks, L.clip);
            if (tr) dispatchEvents(*tr, evPrev, L.time, dur, L.loop, entityId, L.name);
        }

        // ---- 采样 + 按遮罩混合 ----
        // ⚠ 采样进 `m_poseLayer` 而不是局部 Pose：见头文件的说明（分配）。
        samplePose(skel, c, L.time, m_poseLayer);
        const BoneMask& mask = maskFor(skel, L.mask);
        if (mask.empty()) continue;   // 一根骨都没命中，等价于没这一层
        blendPoseMasked(pose, m_poseLayer, mask, w, m_poseMix);
        // 就地接管：`m_poseMix` 与 `pose` 同址时这一步是自赋值（安全，
        // 见 blendPoseMasked 的约束 ③），不同址时是一次拷贝。
        pose = m_poseMix;
        ++applied;
    }
    return applied;
}

int AnimatorSystem::applyNla(const assets::Skeleton& skel, Pose& pose,
                             ecs::AnimatorComponent& an, float dt,
                             bool advance) {
    // 约定 ①：没有轨 = 什么都不做（`pose` 一个分量都不碰）
    if (an.nlaTracks.empty()) return 0;

    // ---- 播放头 ----
    //
    // 与底座同一个 `wrapTime` 语义（负 speed 也兜住、恰好整圈也归零）。
    // ⚠ `!advance`（编辑器非 Play）时**不推进**：那时候时间轴由面板的
    //   滑条 / 注入脚本控制，跟着 dt 走的话"拖到 3.2 s 松手就跳回去"。
    if (advance && an.nlaPlaying) {
        an.nlaTime += dt * an.nlaSpeed;
        const float dur = nlaTimelineDuration(an.nlaTracks);
        if (dur > 0.0f) {
            if (an.nlaLoop) {
                if (an.nlaTime >= dur || an.nlaTime < 0.0f)
                    an.nlaTime = wrapTime(an.nlaTime, dur);
            } else {
                an.nlaTime = std::clamp(an.nlaTime, 0.0f, dur);
            }
        } else if (an.nlaTime < 0.0f) {
            an.nlaTime = 0.0f;
        }
    }

    const NlaEvalStats st = applyNlaTimeline(skel, an.nlaTracks, an.nlaTime,
                                             pose, m_nlaScratch);
    ++m_lastNla;
    m_lastNlaStrips += st.strips;
    m_lastNlaApplied += st.applied;
    m_lastNlaSkipped += st.skipped;
    if (!st.firstProblem.empty() && m_lastNlaProblem.empty())
        m_lastNlaProblem = st.firstProblem;
    return st.applied;
}

void AnimatorSystem::dispatchEvents(const AnimEventTrack& track, float prevTime,
                                    float newTime, float duration, bool looped,
                                    uint32_t entityId, const std::string& layer) {
    collectAnimEvents(track, prevTime, newTime, duration, looped, m_eventScratch);
    if (m_eventScratch.empty()) return;

    const int total = static_cast<int>(m_eventScratch.size());
    const int n = std::min(total, kMaxEventsPerDispatch);
    for (int i = 0; i < n; ++i) {
        const AnimEvent& e =
            track.events[static_cast<size_t>(m_eventScratch[static_cast<size_t>(i)])];
        FiredAnimEvent f;
        f.entity = entityId;
        f.clip = track.clip;
        f.layer = layer;
        f.time = e.time;
        f.kind = e.kind;
        f.payload = e.payload;
        m_frameEvents.push_back(f);
        ++m_lastEvents;
        // 一帧一条、带**事件自身的时间**（不是播放头）。
        // ⚠ 这条是"序列不随帧率变"能被验证的原因：播放头在不同帧率下落在
        //   不同位置，而 `t=` 永远是作者填的那个数 → 两份日志可以逐条比对。
        VK_LOG_INFO("ANIM-EVENT entity=%u clip=%s layer=[%s] kind=%s t=%.4f "
                    "payload=[%s]",
                    static_cast<unsigned>(entityId), track.clip.c_str(),
                    layer.c_str(), e.kind.c_str(),
                    static_cast<double>(e.time), e.payload.c_str());
    }
    if (total > n) {
        VK_LOG_WARN("ANIM-EVENT-DROPPED n=%d cap=%d (一个 dt 跨过了太多事件："
                    "检查事件表时间是否挤在一起，或 dt 是否异常)",
                    total - n, kMaxEventsPerDispatch);
    }
}

bool AnimatorSystem::applyRootMotion(const assets::Skeleton& skel, Pose& pose,
                                     ecs::AnimatorComponent& an,
                                     ecs::TransformComponent* tf, bool wrapped,
                                     bool advance) {
    // 先清空：上一帧的 delta 不能漏到这一帧（消费方按"本帧有效"读）。
    an.rootDelta = RootMotionDelta{};

    const int root = resolveRootBone(skel, an.rootMotionBone);
    if (root < 0) {
        // 骨架一根骨都没有 / 名字没命中 → 整条链关掉，不报错（用户可能是
        // 刚把 mode 打开、骨名还没填）。
        // ⚠ 这里必须**清空** bone 名：不清的话锚点会报上一个实体的骨，
        //   而"填的名字找不到"看起来就像"填对了在跑"。
        m_lastRootBone.clear();
        m_rootBoneMissing = !an.rootMotionBone.empty();
        return false;
    }
    m_lastRootBone = skel.joints[static_cast<size_t>(root)].name;

    const glm::mat4 cur = boneWorldInSkeleton(skel, pose, root);
    const glm::vec3 curPos = boneWorldPosition(skel, pose, root);

    // ---- 第一帧：只记录基准，不提取 ----
    // ⚠ 人形骨架的骨盆离地约 1 m，把第一帧当成 `cur - 单位阵` 会让角色
    //   一进 Play 就往天上窜 1 米。这是根运动最经典的第一帧坑。
    if (!an.rootPrevValid) {
        an.rootPrevValid = true;
        an.rootPrevWorld = cur;
        an.rootBasePos = curPos;
        return false;
    }

    const bool horizontalOnly =
        an.rootMotion == ecs::AnimatorComponent::RootMotionMode::DeltaOnly;

    // ⚠ 两个"不要提取"的时刻，理由不同但后果一样（角色乱窜）：
    //   · `wrapped`：循环点根骨从"前方 1.5 m"瞬回原点 → 增量 -1.5 m，
    //     不丢就是"每走一步被拉回原地"（原地抽搐）
    //   · `!advance`：编辑器非 Play 拖时间轴 = 任意跳帧，每一跳都成了位移
    RootMotionDelta d;
    if (!wrapped && advance) {
        d = extractRootMotion(skel, an.rootPrevWorld, cur, horizontalOnly);
    }
    an.rootPrevWorld = cur;
    if (!d.valid) return false;
    an.rootDelta = d;

    // ---- "真的动了"的阈值 ----
    // ⚠ `RootMotionDelta::isZero()` 是**逐位**比较（它要保证 Off/端点那条
    //   逐位纪律），而浮点下"两帧之间零位移"几乎不会精确成立：实测原地
    //   动画的 dist 在 1e-6 量级抖动，于是 `n` 计数会在 0 和 1 之间来回跳
    //   （日志里 `n=1 dist=0.0000 yaw=0.00deg` —— 自相矛盾，看着像 bug）。
    //   这里用物理量级卡一道：0.1 毫米 / 0.01 度以下不算位移。
    //   （60 fps 下 0.1 mm/帧 = 0.006 m/s，比这慢的移动本来也看不出来。）
    constexpr float kMovedEps = 1.0e-4f;          // 米
    constexpr float kYawEps = 1.7453292e-4f;      // 0.01 度（弧度）
    const bool moved = glm::length(d.position) > kMovedEps ||
                       std::abs(d.yaw) > kYawEps;

    // ---- 钳回基准（in-place）----
    // ⚠ 无论哪种 mode 都要钳，而且**不是减本帧增量**（那是双倍位移，
    //   见 RootMotion.h）。钳完之后根相对实体恒为 0，位移全在实体上。
    // ⚠ 钳位用的是"当前相对基准的总偏移"，所以它会**累积**被扣的量；
    //   这也意味着跨圈那一帧虽然丢了增量，姿势该钳还是钳（根仍在基准）。
    const glm::vec3 stripped =
        stripRootMotion(skel, pose, root, curPos, an.rootBasePos, horizontalOnly);
    (void)stripped;

    if (!moved) return false;

    // ---- FromClip：引擎直接把位移写到实体上 ----
    // `DeltaOnly` 刻意**不写**：那是给"物理/CharacterController 自己算速度"
    // 的场景准备的，引擎替它移动会与物理打架（每帧两个写入点 = 抖动）。
    if (an.rootMotion == ecs::AnimatorComponent::RootMotionMode::FromClip &&
        tf) {
        tf->position += d.position;
        // 朝向写 `rotation.z`：TransformComponent 只存欧拉角，而引擎是
        // Z-up —— "绕竖轴转"就是绕 Z。写成 rotation.y 的话角色会绕
        // 前后轴翻跟头（第一次接上时踩过）。
        tf->rotation.z += d.yaw;
    }

    m_lastRootDist = glm::length(d.position);
    m_lastRootYaw = d.yaw;
    return true;
}

void AnimatorSystem::applyPerformance(const assets::Skeleton& skel, Pose& pose,
                                      uint32_t entityId, float dt,
                                      const ecs::LookAtComponent* la,
                                      const ecs::TwoBoneIKComponent* ik,
                                      const ecs::SpringBoneComponent* sb) {
    if (!la && !ik && !sb) return;

    // ① LookAt 先：头先转
    if (la && la->settings.enabled && la->settings.hasTarget) {
        const int bone = resolveLookAtBone(skel, la->settings.boneName);
        if (bone >= 0) {
            auto& st = m_lookAt[entityId];
            if (st.apply(skel, bone, dt, la->settings, pose) > 0) ++m_lastLookAt;
        }
    }

    // ② IK 中间：接触约束（脚落地 / 手握物）吃掉前面各层留下的位置误差。
    //
    // ⚠ 求解器是**无状态**的（见 TwoBoneIK.h），所以这里没有 `auto& st =
    //   m_ik[entityId]` 这种东西 —— 实体删了也不需要清理。
    // ⚠ `weight <= 0` 在 solver 里提前 return，`pose` 逐位不变。这条是
    //   "关掉 IK 逐像素回到基线"的唯一保证，**不要**在调用点再写一遍
    //   条件判断来"优化"（两处判断迟早不一致）。
    if (ik) {
        const TwoBoneIKResult r = solveTwoBoneIK(skel, ik->settings, pose);
        if (r.applied) {
            ++m_lastIK;
            // 2cm 是"肉眼看不出来"的阈值（roadmap A6 的验收线）。
            // 超出就记一次 —— 但**只记数**，不打日志：脚够不着地是常态
            // （角色站在台阶边缘），每帧一条会把别的锚点淹掉。
            if (r.errorAfter > 0.02f) ++m_lastIKMiss;
            // 留给 ANIM-IK 锚点（只报最后一个实体的账，够断言用）
            m_lastIKTarget = r.targetDist;
            m_lastIKActual = r.errorAfter;
            m_lastIKBend = r.bendAngleDeg;
            m_lastIKEndBone = skel.joints[static_cast<size_t>(r.end)].name;
        }
    }

    // ③ 弹簧骨后：头发跟着转过的头走。
    //    ⚠ 顺序不能反 —— 反过来时头发用的是"上一帧的头朝向"，
    //      快速转头会看到头发慢半拍（不细看很难发现，但会显得"怪"）。
    if (sb && sb->settings.enabled) {
        const SpringRig& rig = rigFor(skel, sb->prefixes);
        if (!rig.empty()) {
            auto& st = m_spring[entityId];
            // 第一帧 update 只初始化、返回 0 —— 所以"挂上组件的瞬间"
            // 与"没挂"逐像素相同（回归基线不会飘）。
            if (st.update(skel, rig, dt, sb->settings, pose) > 0) ++m_lastSpring;
        }
    }
}

void AnimatorSystem::cleanupStates(const std::vector<uint32_t>& seen) {
    if (m_spring.empty() && m_lookAt.empty()) return;
    // 角色数量是几十以内，线性查找比建 set 更快（也少一次分配）。
    auto alive = [&seen](uint32_t id) {
        return std::find(seen.begin(), seen.end(), id) != seen.end();
    };
    for (auto it = m_spring.begin(); it != m_spring.end();) {
        if (!alive(it->first)) it = m_spring.erase(it);
        else ++it;
    }
    for (auto it = m_lookAt.begin(); it != m_lookAt.end();) {
        if (!alive(it->first)) it = m_lookAt.erase(it);
        else ++it;
    }
}

LeaderPoseStats AnimatorSystem::applyLeaderPoses(scene::Scene& scene,
                                                 int followersPlanned,
                                                 int preMissed,
                                                 const std::string& preProblem) {
    LeaderPoseStats st;
    st.followers = followersPlanned;
    // 预扫描就没解析出来的（名字打错 / 目标不是蒙皮实体）在主遍历里按老行为
    // 自己采样了 —— 它们**也是**回退，必须计进 missing，否则
    // `followers=1 applied=0 missing=0` 读起来像"什么都没发生"。
    st.missingLeader = preMissed;
    st.firstProblem = preProblem;
    if (m_leaderOf.empty()) return st;

    ecs::World& w = scene.world();

    // 待解决队列。**链式**模块化角色（头发挂在帽子上那种嵌套）需要多轮：
    // 第一轮只有"leader 本身是普通蒙皮"的能解开，解开的 follower 又可能
    // 成为别人的 leader。上限 4 轮 —— 真有 5 层嵌套是资产结构出了问题，
    // 与其在这里转圈，不如让它回退自采样并把原因打出来。
    std::vector<uint32_t> pending;
    pending.reserve(m_leaderOf.size());
    for (const auto& kv : m_leaderOf) pending.push_back(kv.first);

    // 确定解决不了的（实体被删 / 骨架没加载）—— 不进下一轮，直接进回退。
    std::vector<uint32_t> unresolved;

    for (int round = 0; round < 4 && !pending.empty(); ++round) {
        std::vector<uint32_t> next;
        next.reserve(pending.size());
        bool progress = false;

        for (uint32_t fid : pending) {
            const auto lit = m_leaderOf.find(fid);
            if (lit == m_leaderOf.end()) continue;
            const uint32_t lid = lit->second;

            const ecs::Entity fe = w.handle(fid);
            const ecs::Entity le = w.handle(lid);
            auto* fsk = w.get<ecs::SkinnedMeshComponent>(fe);
            auto* lsk = w.get<ecs::SkinnedMeshComponent>(le);
            if (!fsk || !lsk || !fsk->model || !fsk->model->skeleton ||
                !lsk->model || !lsk->model->skeleton) {
                unresolved.push_back(fid);
                continue;
            }

            const auto pit = m_leaderPoses.find(lid);
            if (pit == m_leaderPoses.end()) {
                // leader 这一帧还没产出姿势（它自己也是 follower）→ 下一轮。
                next.push_back(fid);
                continue;
            }

            const assets::Skeleton& fSkel = *fsk->model->skeleton;
            const assets::Skeleton& lSkel = *lsk->model->skeleton;

            // 映射缓存：两侧骨架的**地址**变了才重建（换资产 / 重新导入）。
            if (fsk->leaderMapFollower != &fSkel || fsk->leaderMapLeader != &lSkel) {
                int miss = 0;
                buildLeaderBoneMap(fSkel, lSkel, fsk->leaderBoneMap, &miss);
                fsk->leaderMapFollower = &fSkel;
                fsk->leaderMapLeader = &lSkel;
                if (miss > 0) {
                    // 这一条**不是错误**：头发多几根发骨、衣服多几根裙摆骨
                    // 是正常的。但"全部对不上"（miss == follower 骨数）说明
                    // 两份资产根本不是同一套 rig，那才是错的 —— 两种都报出来，
                    // 让人一眼能分辨。
                    VK_LOG_INFO("ANIM-LEADER-MAP bone=[%s] joints=%d unmatched=%d "
                                "%s",
                                fsk->leaderName.c_str(), fSkel.jointCount(), miss,
                                (miss >= fSkel.jointCount())
                                    ? "→ **全部对不上**，两份资产不是同一套 rig"
                                    : "→ 这些骨按自己的静止姿势摆");
                }
            }

            // ⚠ `pit->second` 是 `m_leaderPoses` 里的引用，下面会往同一个
            //   容器里插元素（链式）→ 必须**先用完再插**。这里先 remap，
            //   之后才可能 rehash。
            remapPose(fSkel, pit->second, fsk->leaderBoneMap, m_pose);
            poseToJoints(fSkel, m_pose, fsk->jointMatrices);

            int missNow = 0;
            for (int v : fsk->leaderBoneMap)
                if (v < 0) ++missNow;
            st.missingBones += missNow;

            if (m_leadersWanted.find(fid) != m_leadersWanted.end()) {
                m_leaderPoses[fid] = m_pose;   // 链式：留给下一轮
            }
            ++st.applied;
            progress = true;
        }

        pending.swap(next);
        if (!progress) break;
    }

    unresolved.insert(unresolved.end(), pending.begin(), pending.end());

    // ---- 回退：leader 不可用 → 按自己的 clip 采样 ----
    //
    // 这里**只做采样**（不跑 NLA / 分层 / IK / 弹簧）：那几样都要读
    // `AnimatorComponent` 与运行时状态，而主遍历已经跳过了这个实体，
    // 在这里再补一套等于把主遍历复制一遍。回退的目的是"别定在上一帧"，
    // 不是"功能完整" —— 日志会说明它在回退。
    for (uint32_t fid : unresolved) {
        const ecs::Entity fe = w.handle(fid);
        auto* fsk = w.get<ecs::SkinnedMeshComponent>(fe);
        if (!fsk || !fsk->model || !fsk->model->skeleton) continue;
        const assets::Skeleton& fSkel = *fsk->model->skeleton;
        if (fSkel.jointCount() <= 0) continue;

        const assets::AnimationClip* clip =
            fsk->clipName.empty() ? nullptr : fSkel.findClip(fsk->clipName);
        samplePose(fSkel, clip, fsk->time, m_pose);
        poseToJoints(fSkel, m_pose, fsk->jointMatrices);

        ++st.missingLeader;
        if (st.firstProblem.empty())
            st.firstProblem = "no-leader:" + fsk->leaderName;
    }
    return st;
}

// ============================================================
// P2 调试采集 / Rewind 回放
// ============================================================

// ============================================================
// P3（2026-11-12）：规模化 —— 开关、预扫描、批量采样
// ============================================================

namespace {

bool p3EnvOn(const char* name) {
    // 与 P0/P2 的钩子同一条纪律：只解析一次，未设置时 tick 里多出来的
    // 只有一个 bool 判断，老场景一行日志都不多。
    static const std::map<std::string, bool> vals = [] {
        std::map<std::string, bool> m;
        for (const char* n : {"MYVK_ANIM_P3_PARALLEL",
                             "MYVK_ANIM_P3_LOD",
                             "MYVK_ANIM_P3_CACHE",
                             "MYVK_ANIM_P3_MEASURE"}) {
            const char* e = std::getenv(n);
            m[n] = (e && e[0] && e[0] != '0');
        }
        return m;
    }();
    const auto it = vals.find(name);
    return it != vals.end() && it->second;
}

int p3EnvThreads() {
    static const int n = [] {
        const char* e = std::getenv("MYVK_ANIM_P3_THREADS");
        return e ? std::atoi(e) : 0;
    }();
    return n;
}

} // namespace

void AnimatorSystem::setParallelSampling(bool on, int threads) {
    m_p3Parallel = on;
    if (on) m_parallel.configure(threads > 0 ? threads : 0);
}

bool AnimatorSystem::queueParallelSample(uint32_t entityId,
                                         ecs::AnimatorComponent* an,
                                         ecs::SkinnedMeshComponent& sk,
                                         float dt, bool advance) {
    // ⚠ 这一份筛选条件就是「主循环里 time 能被精确预测」的契约。
    //   任何会改 time / 叠加姿态 / 引入第二姿势源的分支都必须排除，
    //   否则并行预算出来的 time 与主循环推进后的 time 不同，
    //   命中校验会 miss 并回落老路径（安全但白算），更糟的是漏判。
    if (m_leaderOf.find(entityId) != m_leaderOf.end()) return false;
    assets::Model* model = (an && an->model) ? an->model : sk.model;
    if (!model || !model->skeleton) return false;
    const assets::Skeleton& skel = *model->skeleton;
    if (skel.jointCount() <= 0) return false;
    if (an) {
        // defaultClip 还没补过 → 主循环这一帧会改 clipName，预算必然错。
        if (!an->appliedDefaultClip ||
            !an->graphPath.empty() || !an->controllerPath.empty() ||
            !an->editClipPath.empty() || !an->constraintPath.empty() ||
            !an->layers.empty() || !an->nlaTracks.empty() ||
            !an->eventTracks.empty() ||
            an->rootMotion != ecs::AnimatorComponent::RootMotionMode::Off)
            return false;
    }
    if (sk.blending() || sk.fading() || m_strideCurveOn) return false;
    if (m_leadersWanted.find(entityId) != m_leadersWanted.end()) return false;

    const assets::AnimationClip* clip =
        sk.clipName.empty() ? nullptr : skel.findClip(sk.clipName);
    float t = an ? an->time : sk.time;
    const float speed = an ? an->speed : sk.speed;
    const bool playing = an ? an->playing : sk.playing;
    const bool loop = an ? an->loop : sk.loop;
    const float dur = clip ? clip->duration : 0.0f;
    // 与 tick 第 3 步的**同一串运算**，顺序都不改，保证浮点逐位相同。
    if (advance && playing) {
        t += dt * speed;
        if (dur > 0.0f) {
            if (loop) {
                if (t >= dur || t < 0.0f) t = wrapTime(t, dur);
            } else {
                t = std::clamp(t, 0.0f, dur);
            }
        } else if (t < 0.0f) {
            t = 0.0f;
        }
    }

    AnimSampleRequest r;
    r.skel = &skel;
    r.clip = clip;
    r.time = t;
    r.entityId = entityId;
    m_p3Index[entityId] = m_p3Requests.size();
    m_p3Requests.push_back(r);
    return true;
}

void AnimatorSystem::setDebugCapture(bool on) {
    m_debugCapture = on;
    for (auto& kv : m_recorders) kv.second->setEnabled(on);
    if (!on) {
        m_lastDebug.nodes.clear();
        m_lastDebug.poseDigest = 0;
        m_lastDebug.snapshot.clear();
    }
}

void AnimatorSystem::setGraphVec3(uint32_t entityId,
                                  const std::string& name,
                                  const glm::vec3& v) {
    m_graphInstances[entityId].params.vec3s[name] = v;
}

const AnimGraphRecorder* AnimatorSystem::recorder(uint32_t entityId) const {
    const auto it = m_recorders.find(entityId);
    return it == m_recorders.end() ? nullptr : it->second.get();
}

bool AnimatorSystem::replayRecordedFrame(uint32_t entityId, uint64_t frame,
                                         uint64_t& digestOut) {
    digestOut = 0;
    const auto rit = m_recorders.find(entityId);
    if (rit == m_recorders.end()) return false;
    const RewindFrame* f = rit->second->find(frame);
    if (!f) return false;

    const auto eit = m_graphEntityRefs.find(entityId);
    if (eit == m_graphEntityRefs.end() || !eit->second.skel) return false;
    const auto iit = m_graphInstances.find(entityId);
    if (iit == m_graphInstances.end()) return false;

    GraphFile* gf = graphFor(eit->second.graphPath,
                             eit->second.boneMapPath,
                             *eit->second.skel);
    if (!gf || !gf->graph.valid()) return false;

    BoneMap bm = gf->boneMap;
    std::string bmErr;
    resolveBoneMap(*eit->second.skel, bm, &bmErr);
    AnimGraphDeps deps;
    deps.source = gf->source.get();
    deps.boneMap = &bm;
    deps.retargetProfile = &gf->profile;

    // 拷贝实例：回放不能把实时播放头 / montage 状态改掉。
    AnimGraphInstance inst = iit->second;
    AnimNodeResult out;
    if (!gf->graph.replay(*f, *eit->second.skel, inst, out, &deps, nullptr))
        return false;
    digestOut = poseDigestOf(out.pose);
    return true;
}

int AnimatorSystem::tick(scene::Scene& scene, float dt) {
    ++m_frames;

    // ---- P3 自动化钩子（默认全关）----
    // 与 P2 的 DEBUG 钩子同一条纪律：环境变量只给自动化用，交互入口是
    // 三个 setter。未设置时下面三次查找是常量开销，求值路径一行不走。
    if (p3EnvOn("MYVK_ANIM_P3_PARALLEL") && !m_p3Parallel)
        setParallelSampling(true, p3EnvThreads());
    if (p3EnvOn("MYVK_ANIM_P3_LOD") && !m_p3Lod) m_p3Lod = true;
    if (p3EnvOn("MYVK_ANIM_P3_CACHE") && !m_p3Cache) m_p3Cache = true;
    if (p3EnvOn("MYVK_ANIM_P3_MEASURE") && !m_p3Measure) m_p3Measure = true;
    const bool p3Timed =
        m_p3Measure || m_p3Parallel || m_p3Lod || m_p3Cache;
    if (p3Timed) m_p3TickStart = std::chrono::steady_clock::now();
    m_p3Clock += (dt > 0.0f) ? dt : 0.0f;
    m_p3Hits = 0;
    m_p3Misses = 0;
    m_p3Skipped = 0;
    m_lastParallel = AnimParallelStats{};
    m_lod.beginFrame();
    m_poseCache.beginFrame();
    m_streamer.beginFrame();

    // ---- 物理用的时间步（2026-10-25，弹簧骨）----
    //
    // ⚠ 这里有一个**在编辑器里一定踩**的问题：
    //   编辑器非 Play 态调用 tick 时传的是 `dt = 0`（设计如此 —— "不推进
    //   动画时间，只按当前 time 重算姿势"，用户拖时间轴要立刻看到）。
    //   而弹簧骨是**时间相关**的物理：dt=0 那一帧等于时间静止，质点永远
    //   不动。症状是"加了弹簧骨组件、头发一动不动"，而日志里
    //   ANIM-SPRING-RIG bones=27 一切正常 —— 极难从日志反推。
    //
    //   所以物理**不复用**动画的 dt：
    //     dt > 0（Play / 运行时 / 自检）→ 用 dt，确定性优先
    //        （自检里 tick 是紧密循环，wall clock 会算出 ~0，必须走这条）
    //     dt == 0（编辑器非 Play）      → 用真实帧间隔，让用户看得见效果
    //
    //   这不是"给编辑器开后门"：Unity 的 DynamicBone / UE 的 AnimDynamics
    //   在编辑器里也是持续模拟的。动画时间暂停 ≠ 物理时间暂停。
    {
        const auto now = std::chrono::steady_clock::now();
        if (m_frames == 1) m_lastWall = now;
        const float raw =
            std::chrono::duration<float>(now - m_lastWall).count();
        m_lastWall = now;
        // 钳住：窗口拖动 / 断点恢复 / 首帧 会有几百毫秒到几秒的间隔，
        // 直接喂给 Verlet 会一步炸开（位置飞出画面，且再也不会回来）。
        m_wallDt = std::clamp(raw, 0.0f, 0.05f);
    }
    const float physDt = (dt > 0.0f) ? dt : m_wallDt;

    ecs::World& w = scene.world();
    int count = 0;
    int animators = 0;
    int mismatched = 0;
    int wrapped = 0;
    int fading = 0;   // 本帧处于过渡中的实体数（ANIM-FADE 用）
    // 本帧处于**混合空间**中的实体数（2026-11-06）。与 `fading` 分开计数：
    // 两者是不同机制，"混着"和"在过渡"不该共用一个数（排查时第一个问题
    // 就是"现在到底是哪一条在生效"）。
    int blending = 0;
    // `ANIM-BLEND begin` 只在**开始**混合那一帧打一条（不是每帧一条 ——
    // 走路时混合空间一直在跑，每帧一次 I/O 会把帧节奏拖出尖刺）。
    // 判据是"上一帧有没有在混"，所以先按上一帧的状态上膛，再复位计数。
    m_blendLogArmed = !m_blendedThisTick;
    m_blendedThisTick = false;
    int strideCurved = 0;   // 本帧按相位曲线推进了播放头的实体数（A4b）
    int layersConfigured = 0;   // 配了附加层的实体数（B1）
    int layersApplied = 0;      // 其中真的混进去至少一层的
    // NLA（R9）同理：这里清一次，`applyNla` 里面累加。
    // ⚠ 清在这里而不是汇总区 —— 汇总区在 `applyNla` 之后，会把刚累加出来
    //   的数抹成 0（`m_rootBoneMissing` 那条注释记着同一个坑）。
    m_lastNla = 0;
    m_lastNlaStrips = 0;
    m_lastNlaApplied = 0;
    m_lastNlaSkipped = 0;
    m_lastNlaProblem.clear();
    int rootMotions = 0;        // 本帧真的提到了非零根位移的实体数（B3）
    int rootMotionCfg = 0;      // 本帧配了 rootMotion != Off 的实体数（B3）
    // 本帧的事件队列（B2）。**必须在遍历前清空**：消费方约定"同一帧读完"，
    // 攒着会让音效晚一帧、伤害判定在死亡之后才结算。
    m_frameEvents.clear();
    m_lastEvents = 0;
    m_lastEditOverlays = 0;
    m_lastEditChannels = 0;
    m_lastConstraintsApplied = 0;
    m_lastRootMotion = 0;
    // P1 图路径：全部在 tick 开头清（与 NLA 同一条纪律 —— 汇总区在
    // 遍历之后，放那里会把这一帧刚累加的数抹成 0）。
    m_lastGraphs = 0;
    m_lastGraphsApplied = 0;
    m_lastGraphNodes = 0;
    m_lastGraphProblem.clear();
    m_lastP2Montages = 0;
    m_lastP2Warps = 0;
    m_lastP2IKs = 0;
    m_lastDebug.nodes.clear();
    m_lastDebug.poseDigest = 0;
    m_lastDebug.snapshot.clear();
    // P2 自动化钩子只解析一次。`MYVK_ANIM_P2_DEBUG=1` 打开采集与日志；
    // `MYVK_ANIM_P2_TRIGGER="Attack@30,Snapshot@60"` 在指定帧插 trigger。
    // 交互入口是 `AnimatorComponent::graphTriggers`，环境变量只给自动化用。
    static const bool kP2EnvDebug = [] {
        const char* e = std::getenv("MYVK_ANIM_P2_DEBUG");
        return e && e[0] && e[0] != '0';
    }();
    static const std::vector<std::pair<uint64_t, std::string>> kP2Triggers =
        [] {
            std::vector<std::pair<uint64_t, std::string>> v;
            const char* e = std::getenv("MYVK_ANIM_P2_TRIGGER");
            if (!e || !e[0]) return v;
            std::string s(e);
            std::size_t pos = 0;
            while (pos < s.size()) {
                const std::size_t comma = s.find(',', pos);
                std::string item = s.substr(
                    pos, comma == std::string::npos ? std::string::npos
                                                    : comma - pos);
                const std::size_t at = item.find('@');
                if (at != std::string::npos) {
                    const unsigned long long fr =
                        std::strtoull(item.c_str() + at + 1, nullptr, 10);
                    v.emplace_back(static_cast<uint64_t>(fr),
                                   item.substr(0, at));
                }
                if (comma == std::string::npos) break;
                pos = comma + 1;
            }
            return v;
        }();
    // `MYVK_ANIM_P2_PARAM="WarpTarget=0,0,1;WarpDistance=0.4;IKWeight=1"`
    // 给自动化一个不改资产就能驱动 vec3 / float 图参数的入口。
    static const std::vector<std::pair<std::string, glm::vec3>> kP2Vec3 =
        [] {
            std::vector<std::pair<std::string, glm::vec3>> v;
            const char* e = std::getenv("MYVK_ANIM_P2_PARAM");
            if (!e || !e[0]) return v;
            std::string s(e);
            std::size_t pos = 0;
            while (pos < s.size()) {
                const std::size_t semi = s.find(';', pos);
                const std::string item = s.substr(
                    pos, semi == std::string::npos ? std::string::npos
                                                   : semi - pos);
                const std::size_t eq = item.find('=');
                if (eq != std::string::npos) {
                    float a = 0, b = 0, c = 0;
                    const std::string val = item.substr(eq + 1);
                    if (std::sscanf(val.c_str(), "%f,%f,%f", &a, &b, &c) == 3)
                        v.emplace_back(item.substr(0, eq), glm::vec3(a, b, c));
                }
                if (semi == std::string::npos) break;
                pos = semi + 1;
            }
            return v;
        }();
    static const std::vector<std::pair<std::string, float>> kP2Float =
        [] {
            std::vector<std::pair<std::string, float>> v;
            const char* e = std::getenv("MYVK_ANIM_P2_PARAM");
            if (!e || !e[0]) return v;
            std::string s(e);
            std::size_t pos = 0;
            while (pos < s.size()) {
                const std::size_t semi = s.find(';', pos);
                const std::string item = s.substr(
                    pos, semi == std::string::npos ? std::string::npos
                                                   : semi - pos);
                const std::size_t eq = item.find('=');
                if (eq != std::string::npos) {
                    const std::string val = item.substr(eq + 1);
                    if (val.find(',') == std::string::npos)
                        v.emplace_back(item.substr(0, eq),
                                       static_cast<float>(std::atof(val.c_str())));
                }
                if (semi == std::string::npos) break;
                pos = semi + 1;
            }
            return v;
        }();
    if (kP2EnvDebug && !m_debugCapture) setDebugCapture(true);
    if (!m_scriptedTriggersLoaded) {
        m_scriptedTriggers = kP2Triggers;
        m_scriptedTriggersLoaded = true;
    }
    // ⚠ 必须在这里（tick 开头）清，不能放在遍历之后的汇总区 —— 那个位置
    //   在 `applyRootMotion` **之后**，会把这一帧刚设上的 true 立刻抹掉，
    //   于是 BONE-MISS 永远不打（第一版就是这么写的，端到端 ② 直接红）。
    m_rootBoneMissing = false;
    m_lastRootDist = 0.0f;
    m_lastRootYaw = 0.0f;
    m_lastSpring = 0;
    m_lastLookAt = 0;
    m_lastIK = 0;
    m_lastIKMiss = 0;
    m_lastIKTarget = 0.0f;
    m_lastIKActual = 0.0f;
    m_lastIKBend = 0.0f;
    m_lastIKEndBone.clear();
    m_lastControllers = 0;
    m_lastTransitions = 0;
    // 本帧见过的蒙皮实体。帧尾据此清掉"已经被删掉的角色"的物理状态，
    // 否则长时间编辑会一直涨（每个状态是几条 vec3，但会无界累积）。
    std::vector<uint32_t> seen;
    seen.reserve(16);
    // 日志用副本而不是 c_str()：组件里的 clipName 随时可能被 Inspector
    // 改掉，存指针有悬垂风险。（只报最后一个跨圈 / 最后一个 animator，
    // 够断言用。）
    std::string wrapClip;
    float wrapT = 0.0f;
    float wrapDur = 0.0f;
    std::string lastAnimClip;
    float lastAnimTime = 0.0f;
    float lastAnimSpeed = 1.0f;
    bool lastAnimPlaying = true;
    bool lastAnimLoop = true;
    // 本帧"名字填了但骨架里找不到"的实体数。`samplePose(nullptr)` 会**静默
    // 退回 rest 姿势**，所以这个数不为 0 时画面上看到的是 T-pose 而不是
    // 报错 —— 极难从截图反推。ANIM-CLIP-MISSING 就是为了把这件事变成日志。
    int missing = 0;
    std::string missingName;
    std::string availNames;

    const bool advance = dt > 0.0f;

    // ---- 主姿势（Leader pose）预扫描 ----
    //
    // 必须在主遍历**之前**跑完，理由有两条，都不是洁癖：
    //   ① follower 要在主遍历里就"让位"（跳过整套采样/分层/IK）。不预扫描
    //      的话只能在遍历中现查 —— 而"leader 排在这个 follower 后面"时，
    //      同一帧里 leader 的姿势还没算出来；
    //   ② ECS 的遍历顺序不是用户能控制的。把顺序问题变成"两趟"是唯一
    //      不依赖运气解法。
    //
    // 解析失败的 follower **不进** `m_leaderOf` → 它留在主遍历里按老行为
    // 自己采样（改个名字就整撮头发定住不动，比不生效难查得多）。
    m_leaderOf.clear();
    m_leadersWanted.clear();
    m_leaderPoses.clear();
    int followersPlanned = 0;
    int preMissed = 0;              // 预扫描阶段就解析不出来的（会计进 missing）
    std::string preProblem;
    w.each<ecs::SkinnedMeshComponent>(
        [&](ecs::Entity e, ecs::SkinnedMeshComponent& sk) {
            if (sk.leaderName.empty()) return;
            ++followersPlanned;
            // 自指 = 配置错误，按"没有 leader"处理（不当成环）。
            const ecs::Entity led = scene.find(sk.leaderName);
            if (!led.valid() || led.id == e.id) {
                ++preMissed;
                if (preProblem.empty())
                    preProblem = "no-leader:" + sk.leaderName;
                return;
            }
            const auto* lsk = w.get<ecs::SkinnedMeshComponent>(led);
            if (!lsk || !lsk->model || !lsk->model->skeleton) {
                ++preMissed;
                if (preProblem.empty())
                    preProblem = "leader-not-skinned:" + sk.leaderName;
                return;
            }
            m_leaderOf[e.id] = led.id;
            m_leadersWanted.insert(led.id);
        });

    // ---- P3 并行预采样（主线程收集请求，worker 池算底座姿势）----
    // 位置：leader 预扫描之后（要用 m_leaderOf / m_leadersWanted 排除
    // follower 与 leader）、主遍历之前（主循环推进完 time 后要能命中）。
    // ⚠ 预扫描全程只读，不写任何组件；time 预算是主循环第 3 步的同一串
    //   运算的纯函数版，命中校验在主循环里按 (skel, clip, time) 逐位比对，
    //   对不上就回落原采样路径 —— 猜错只会变慢，不会算错。
    m_p3Requests.clear();
    m_p3Index.clear();
    if (m_p3Parallel) {
        w.each<ecs::SkinnedMeshComponent>(
            [&](ecs::Entity ent, ecs::SkinnedMeshComponent& sk) {
                queueParallelSample(ent.id,
                                    w.get<ecs::AnimatorComponent>(ent),
                                    sk, dt, advance);
            });
        m_lastParallel = m_parallel.sample(m_p3Requests, m_p3Poses);
    }

    w.each<ecs::SkinnedMeshComponent>(
        [&](ecs::Entity ent, ecs::SkinnedMeshComponent& sk) {
            ecs::AnimatorComponent* an = w.get<ecs::AnimatorComponent>(ent);

            // ---- 0) 骨架来源 ----
            // 契约（`AnimatorComponent::model` 的注释）：给了就用它，空则回退
            // 用蒙皮组件那一份。
            // ⚠ 两者都给**且不是同一份** = 采样用的骨架与网格绑的骨架不同 →
            //   姿势会"对不上但不报错"（关节数一样时连越界都没有）。自动改不
            //   了，只能数出来喊一声。
            assets::Model* model = (an && an->model) ? an->model : sk.model;
            if (an && an->model && sk.model && an->model != sk.model) ++mismatched;
            if (!sk.model && model) sk.model = model;  // 让渲染侧也拿得到
            if (!model || !model->skeleton) return;
            const assets::Skeleton& skel = *model->skeleton;
            const int n = skel.jointCount();
            if (n <= 0) return;
            ++count;

            // ---- 主姿势的 follower：这一帧的整套采样都跳过 ----
            //
            // 它的姿势源是 leader，自己采样出来的东西**一定会被覆盖** ——
            // 白算一遍采样 + NLA + 分层 + IK + 弹簧，而且弹簧还会把质点
            // 状态推进两次（第一次是假的），下次真用的时候已经漂了。
            // 所以不是"算完再覆盖"，是**不开始**。
            // 缺席的回退（leader 中途被删 / 改名）在 `applyLeaderPoses` 里。
            if (m_leaderOf.find(ent.id) != m_leaderOf.end()) return;

            // ---- 表演层后处理（L2 LookAt / L1 IK / L4 弹簧骨）----
            // 三个组件都是**可选**的：没挂 → applyPerformance 直接 return，
            // 与加这些功能之前逐位一致。
            seen.push_back(ent.id);
            const ecs::LookAtComponent* laComp = w.get<ecs::LookAtComponent>(ent);
            const ecs::TwoBoneIKComponent* ikComp =
                w.get<ecs::TwoBoneIKComponent>(ent);
            const ecs::SpringBoneComponent* sbComp =
                w.get<ecs::SpringBoneComponent>(ent);

            // ---- P3：动画 LOD（URO 降频） / 纯 clip 实体判定 ----
            //
            // `p3Simple` 是 pose 缓存的准入条件：弹簧骨 / LookAt / IK 都
            // **自带状态**，即使 clip 与 time 没变它们也在演化，把它们整帧
            // 冻住会得到「头发停在半空」这种不报错的错。图 / 层 / NLA /
            // 约束 / 状态机 / 混合 / 过渡同理：任一存在都可能有独立播放头。
            const bool p3Simple =
                !laComp && !ikComp && !sbComp &&
                (!an || (an->graphPath.empty() &&
                         an->controllerPath.empty() &&
                         an->editClipPath.empty() &&
                         an->constraintPath.empty() &&
                         an->layers.empty() && an->nlaTracks.empty() &&
                         an->eventTracks.empty() &&
                         an->rootMotion ==
                             ecs::AnimatorComponent::RootMotionMode::Off)) &&
                !sk.blending() && !sk.fading() && !m_strideCurveOn;
            if (m_p3Lod &&
                m_leadersWanted.find(ent.id) == m_leadersWanted.end()) {
                const ecs::TransformComponent* tf =
                    w.get<ecs::TransformComponent>(ent);
                const glm::vec3 p =
                    tf ? tf->position : glm::vec3(0.0f);
                const float dist = glm::length(p - m_lodCamera);
                const AnimLodLevel lv =
                    AnimLodController::levelFor(dist, m_lod.config());
                const bool dueNow = m_lod.due(ent.id, lv, m_p3Clock);
                m_lod.note(lv, dueNow);
                if (!dueNow) {
                    // URO：这一帧不更新姿势，`sk.jointMatrices` 保持上一帧。
                    // 不做插值、不做半帧采样，因此不存在「第三种姿势」。
                    ++m_p3Skipped;
                    return;
                }
            }

            // ---- 1) Animator：defaultClip 补一次 ----
            // 只在**第一次见到这个实体**时补，且只在 clipName 空着时补。
            // 补过之后用户再把 clipName 清空 = 真的要看静止姿势，系统不许
            // 每帧把它填回去（否则 Inspector 上 "empty = rest pose" 是谎话）。
            if (an) {
                ++animators;
                if (!an->appliedDefaultClip) {
                    an->appliedDefaultClip = true;
                    if (sk.clipName.empty() && !an->defaultClip.empty()) {
                        sk.clipName = an->defaultClip;
                        VK_LOG_INFO("ANIM-CLIP-FROM-DEFAULT entity=%u clip=%s",
                                    static_cast<unsigned>(ent.id),
                                    sk.clipName.c_str());
                    }
                }
            }

            // ---- 1.5) 状态机（A2b）----
            //
            // ⚠ 必须在这里，**在"取 clip 指针"之前**：状态机会改
            //   `sk.clipName`，而下面第 2 步就要用 clipName 去 findClip。
            //   放到后面的话，状态机切了 clip、这一帧却还在采旧的那段，
            //   症状是"切状态慢了整整一帧" —— 而且只在 FADE 锚点上看得出来。
            //
            // 只在 `controllerPath` 非空时接管。空 = 单 clip 直放模式，
            // 与加状态机之前**逐位一致**（老场景 / 角色预览窗口都走这条）。
            if (an && !an->controllerPath.empty()) {
                const AnimController* ctl = controllerFor(an->controllerPath);
                if (ctl && ctl->valid()) {
                    ++m_lastControllers;
                    m_lastTransitions += stepAnimController(
                        *ctl, *an, sk, skel, advance ? dt : 0.0f, "ANIM");
                }
            }

            // ---- 2) 选权威字段 ----
            // 有 animator → 它的四项；没有 → 蒙皮组件那四项（A0 老路径，
            // 逐位不变）。三元表达式在这里是 **lvalue**，所以 `time` 是引用，
            // 推进直接落在权威字段上。
            float& time = an ? an->time : sk.time;
            const float speed = an ? an->speed : sk.speed;
            const bool playing = an ? an->playing : sk.playing;
            const bool loop = an ? an->loop : sk.loop;

            // clipName 空 → 静止姿势（skel.findClip 会返回 nullptr）
            const assets::AnimationClip* clip =
                sk.clipName.empty() ? nullptr : skel.findClip(sk.clipName);
            const float dur = clip ? clip->duration : 0.0f;
            // clipName 非空但没找到 → 下面 samplePose 会静默退回 rest。
            // 数出来（带一份可用名单，省得再去翻 PLAYER-DEFAULT）。
            if (!clip && !sk.clipName.empty()) {
                if (missing == 0) {
                    missingName = sk.clipName;
                    for (const auto& c : skel.clips) {
                        if (!availNames.empty()) availNames += ",";
                        availNames += c.name;
                    }
                }
                ++missing;
            }
            // 先按"老路径"收一份，后面 156 行处如果有 animator 会用它的四项
            // 覆盖。两条路径都收**是必须的**：默认角色没有 AnimatorComponent，
            // 而 ANIM-ANIMATOR 只在 `animators > 0` 时才打 —— 只在这里收，
            // ANIM-TICK 才能报出"没有 animator 的实体到底在放哪个 clip"。
            lastAnimClip = sk.clipName;
            lastAnimTime = time;

            // ---- 3) 推进时间 ----
            //
            // 事件（B2）需要**推进前**的播放头。这里存一份，且必须处理
            // "这一帧换了 clip"：状态机改 `sk.clipName` 时通常也会把 time
            // 重置成 0，但单 clip 路径下换 clip 是用户直接改字段 —— time
            // 会留着上一段的位置。`eventClip` 就是判据（见 AnimEvent.h ③）。
            const bool clipChanged = an && an->eventClip != sk.clipName;
            const float evPrev = clipChanged ? 0.0f : (an ? an->eventPrev : time);
            // B3：本帧播放头有没有回绕过（根运动增量要据此丢弃）
            bool wrappedThisFrame = false;

            // ---- A4b 相位速率曲线（接触锁定 / 时间重映射）----
            //
            // 只对**循环** clip 生效：曲线描述的是"一圈之内怎么分配速度"，
            // 不循环的 clip 没有"下一圈"可对齐，硬套会让末帧永远到不了
            // （时间被折回 [0, dur)，is 单次动作就播不完了）。
            // 量不出曲线（不是步态 / 非人形）→ pc 为空 → 下面走原路径，
            // **逐位不变**。
            const StridePhaseCurve* pc = nullptr;
            if (advance && playing && m_strideCurveOn && clip && dur > 0.0f &&
                loop) {
                pc = strideCurveFor(skel, *clip);
                if (pc) ++strideCurved;
            }

            if (advance && playing && pc) {
                // 相位域推进：`dt × speed / dur` 是"按基准速率走了多少圈"，
                // `advance` 在内部按相位对 gain 做 4~32 个子步积分。
                // ⚠ 不能写成"每帧查一次 gain 再乘 dt"：那等于把曲线量化
                //   到帧率，帧率一变实际播放速度就变。
                const float phase = time / dur;
                const float next = pc->advance(phase, dt * speed / dur);
                time = next * dur;
                // 相位跳过端点 = 这一帧跨过了循环点（`advance` 已折回
                // [0,1)）。负 speed 时方向相反，按同一件事判。
                const bool crossed =
                    (speed >= 0.0f) ? (next < phase) : (next > phase);
                if (crossed) {
                    ++wrapped;
                    wrappedThisFrame = true;
                    wrapClip = sk.clipName;
                    wrapT = time;
                    wrapDur = dur;
                }
            } else if (advance && playing) {
                time += dt * speed;

                if (dur > 0.0f) {
                    if (loop) {
                        // 只在真的跨圈时打日志（每帧刷会淹掉别的锚点）
                        if (time >= dur || time < 0.0f) {
                            time = wrapTime(time, dur);
                            ++wrapped;
                            // B3：这一帧的根运动增量必须丢弃 —— 根骨刚从
                            // "前方 N 米"瞬回原点，那个负增量不是位移。
                            wrappedThisFrame = true;
                            wrapClip = sk.clipName;
                            wrapT = time;
                            wrapDur = dur;
                        }
                    } else {
                        // 不循环：停在末帧（拆前 sampleTrack 也是钳到端点）
                        time = std::clamp(time, 0.0f, dur);
                    }
                } else if (time < 0.0f) {
                    time = 0.0f;
                }
            }

            // ---- 3.4) 从属段的播放头（混合空间，2026-11-06）----
            //
            // 与主段**用同一个 `speed`**推进：两段是同一个角色的两条腿，
            // 播快播慢必须一致，否则相位会漂（`blendSyncPhase` 每帧还会
            // 再按相位对齐一次，但那只在换主导段时兜底 —— 常态靠这里）。
            //
            // 绕圈语义固定为"绕"：参与混合的段一定是循环步态。真要不循环
            // 的一段，调用方应当走 fade（一次性过渡），不该进混合。
            //
            // ⚠ 放在推进主段**之后**、采样**之前**，与 `time` 同一段时序。
            if (sk.blending()) {
                const assets::AnimationClip* bc = skel.findClip(sk.blendClip);
                const float bdur = bc ? bc->duration : 0.0f;
                // 上层（相位同步）这一帧写过 → 别再加一次 dt：加了就是从属
                // 段比主段快一帧，混出来的两条腿永远差半步。
                if (!sk.blendTimeLocked) {
                    if (advance && playing) sk.blendTime += dt * speed;
                    if (bdur > 0.0f) {
                        if (sk.blendTime >= bdur || sk.blendTime < 0.0f)
                            sk.blendTime = wrapTime(sk.blendTime, bdur);
                    } else if (sk.blendTime < 0.0f) {
                        sk.blendTime = 0.0f;
                    }
                }
                sk.blendTimeLocked = false;
            }

            // ---- 3.4b) 额外混合槽的播放头（N 段混合，2026-11-07）----
            //
            // 与从属段同一条纪律：没人锁就自己推进，否则"第三段冻在第一帧"，
            // 混出来的姿势是"两条腿在走、第三条腿站着"。
            // 每段**各自**的 time 而不是共用 `blendTime`：二维混合里三段
            // 不一定是同一个步态（Idle 没有步态相位）。
            for (int s = 0;
                 s < sk.blendExtraCount &&
                 s < ecs::SkinnedMeshComponent::kMaxBlendExtra;
                 ++s) {
                ecs::SkinnedMeshComponent::BlendExtraSlot& sl = sk.blendExtra[s];
                const assets::AnimationClip* ec = skel.findClip(sl.clip);
                if (!ec || ec->duration <= 0.0f) continue;
                if (!sl.timeLocked && advance && playing) sl.time += dt * speed;
                if (sl.time >= ec->duration || sl.time < 0.0f)
                    sl.time = wrapTime(sl.time, ec->duration);
                sl.timeLocked = false;
            }

            // ---- 3.5) 底座 clip 的事件（B2）----
            //
            // 位置在"推进时间之后、采样之前"。采样要在事件**之后**也无所谓
            // （事件只读时间），但必须在推进之后 —— 跨过的边界只在这一帧
            // 存在过一次。
            //
            // ⚠ 只有挂了 AnimatorComponent 的实体才有事件表（表就存在组件
            //   上）。老路径（只有 SkinnedMeshComponent）**逐位不变**。
            if (an) {
                if (!an->eventTracks.empty() && clip) {
                    const AnimEventTrack* tr =
                        findAnimEventTrack(an->eventTracks, sk.clipName);
                    if (tr) {
                        dispatchEvents(*tr, evPrev, time, dur, loop, ent.id, "");
                    }
                }
                // 无论有没有事件表都推进：否则"先播了几圈再加事件表"的第一帧
                // 会把 prev 当成 0，而 time 已经在 3.7 s —— 一次性吐 3.7 秒
                // 内所有事件。
                an->eventClip = sk.clipName;
                an->eventPrev = time;
            }

            // ---- 4) 镜像回 SkinnedMeshComponent（animator 路径）----
            // 四项一起镜像，不只 time：任何还读 sk.* 的地方（Renderer 兜底、
            // 控制台、日志、断言）看到的必须是同一份真相。写入点只有这一处。
            if (an) {
                sk.time = an->time;
                sk.speed = an->speed;
                sk.playing = an->playing;
                sk.loop = an->loop;
                lastAnimClip = sk.clipName;
                lastAnimTime = an->time;
                lastAnimSpeed = an->speed;
                lastAnimPlaying = an->playing;
                lastAnimLoop = an->loop;
            }

            // ---- P3：静止 / 参数未变时的 pose 缓存 ----
            // 签名必须覆盖所有会影响姿势的输入。p3Simple 已经把带独立
            // 播放头与自带状态的组件全排除了，所以这里只需这一段。
            // ⚠ 命中时整帧求值跳过（jointMatrices 保持上一帧），
            //   与 LOD 的 URO 是同一种「少算」，不是另一种求值。
            if (m_p3Cache && p3Simple) {
                PoseCacheKey key;
                key.skel = &skel;
                key.clip = clip;
                key.time = time;
                std::uint32_t sig = 0x811c9dc5u;
                PoseCache::foldFloat(sig, speed);
                PoseCache::foldU32(sig, playing ? 1u : 0u);
                PoseCache::foldU32(sig, loop ? 1u : 0u);
                for (unsigned char c : sk.clipName)
                    PoseCache::foldU32(sig, c);
                PoseCache::foldFloat(sig, sk.blendWeight);
                PoseCache::foldFloat(sig, sk.fadeT);
                key.signature = sig;
                if (m_poseCache.shouldReuse(ent.id, key)) {
                    ++m_p3Skipped;
                    return;
                }
            }
            // 流式热度：只统计**本帧真的求值了**的实体。被 URO 或 pose
            // 缓存跳过的实体不该把冷 clip 顶成热的。
            if (m_p3Lod || m_p3Cache || m_p3Parallel)
                m_streamer.touch(sk.clipName);

            // ---- 5) 采样 → 底座姿势 ----
            //
            // P5（2026-10-22）：状态切换时走**双采样 + 混合**。见
            // `SkinnedMeshComponent::fadeFromClip` 的字段注释。
            // ⚠ 过渡推进用 `dt`（真实步长）而不是 `dt * speed`：过渡时长
            //   是**时间**语义（0.2 s），不该被角色的播放速度缩放。
            //
            // B1（2026-10-26）：这里只负责产出**底座**姿势（`base` 指向
            // `m_pose` 或过渡时的 `m_poseMix`），附加层与表演层在下面统一
            // 处理。三条分支收敛到一处输出是刻意的：以前"表演层 + 关节
            // 矩阵"在两个分支里各写一遍，加第三件事（附加层）时必然只改
            // 到其中一条 —— 症状是"只有过渡的时候层不生效"。
            Pose* base = &m_pose;

            // ---- P3：并行预采样命中 → 直接取用 worker 算好的底座 ----
            // ⚠ 命中校验按 (骨架, clip, time) **逐位**比对。预算的 time
            //   与主循环推进后的 time 只要差 1 ulp 就判 miss 回落老路径：
            //   猜错的代价是白算一次采样，绝不会拿错姿势上屏。
            bool p3BaseFromParallel = false;
            if (m_p3Parallel) {
                const auto pit = m_p3Index.find(ent.id);
                if (pit != m_p3Index.end()) {
                    const std::size_t ix = pit->second;
                    if (ix < m_p3Requests.size() && ix < m_p3Poses.size() &&
                        m_p3Requests[ix].skel == &skel &&
                        m_p3Requests[ix].clip == clip &&
                        m_p3Requests[ix].time == time) {
                        m_pose = m_p3Poses[ix];
                        base = &m_pose;
                        p3BaseFromParallel = true;
                        ++m_p3Hits;
                    } else {
                        ++m_p3Misses;
                    }
                }
            }

            // ---- 5.0g) P1 可组合求值图（2026-11-10）----
            //
            // 位置：**底座采样之前**。图有效时由它产出 `m_pose`，下面
            // 5.0 / fade / 5.0d 四条老采样分支全部短路（见各自条件里的
            // `!graphApplied`）；之后的 EditClip / NLA / layers / 表演层 /
            // 约束 / 根运动**照常叠加** —— 逐段迁移，不一次性重写求值器。
            //
            // ⚠ 空 `graphPath` 时连 `graphFor()` 都不调，老场景多出来的
            //   只有一个 bool 判断，逐位不变（判据①由结构保证）。
            bool graphApplied = false;
            // P3：命中并行预采样时整段底座采样短路。下面这段刻意**不整体
            // 缩进**——200 行的纯缩进 diff 会让「改了什么」完全读不出来，
            // 而这里只是加一层 if，语义边界由这两行括号说清。
            // `graphApplied` 留在外层作用域：5.0d 额外混合槽要读它。
            if (!p3BaseFromParallel) {
            if (an && !an->graphPath.empty()) {
                ++m_lastGraphs;
                GraphFile* gf =
                    graphFor(an->graphPath, an->boneMapPath, skel);
                if (gf && gf->graph.valid()) {
                    AnimGraphInstance& inst = m_graphInstances[ent.id];
                    // 图热重载后重灌一次参数默认值；之后每帧只从组件黑板
                    // 同步，运行时代码改过的参数不会被默认值冲掉。
                    if (inst.graphRevision != gf->revision) {
                        inst.graphRevision = gf->revision;
                        gf->graph.fillDefaults(inst.params);
                    }
                    // P2：先把上一帧节点写出的 `pending` 合并进参数
                    // （Stride Warping 的播放速率 / Distance Matching 的
                    // 播放头跨一帧生效），再灌本帧的静态值。
                    consumePending(inst);
                    for (const auto& kv : an->graphParams)
                        inst.params.floats[kv.first] = kv.second;
                    // 自动化注入的 vec3 / float 参数盖过场景静态值。
                    for (const auto& kv : kP2Vec3)
                        inst.params.vec3s[kv.first] = kv.second;
                    for (const auto& kv : kP2Float)
                        inst.params.floats[kv.first] = kv.second;

                    // P2：一次性 trigger。组件里的是脚本 / 游戏逻辑 push
                    // 进来的，消费后立刻清空；环境变量钩子给自动化用。
                    for (const auto& t : an->graphTriggers)
                        inst.params.triggers.insert(t);
                    an->graphTriggers.clear();
                    for (const auto& kv : m_scriptedTriggers)
                        if (kv.first == m_frames)
                            inst.params.triggers.insert(kv.second);

                    // P1：把本帧**真实**的移动输入灌进图 —— 这是
                    // `character_ingest.md` §6「8 向只接 _Fwd」闭环的最后一环。
                    // 图资产里 17 个样本摆好了，没人喂 Direction 就永远只用
                    // 正前方。只在图路径上做、且要求实体带角色控制器；
                    // 老场景（graphPath 空）与纯预览实体完全不进这一段。
                    // 运行时值盖过静态 `graphParams`，但**不写回组件** ——
                    // 否则编辑器存盘会把播放中的速度固化进场景。
                    if (const auto* cc =
                            w.get<ecs::CharacterControllerComponent>(ent)) {
                        inst.params.floats["Speed"] =
                            glm::length(glm::vec2(cc->velocity.x,
                                                  cc->velocity.y));
                        inst.params.floats["Direction"] =
                            moveAngleDegFrom(cc->velocity, cc->bodyYaw);
                    }

                    // BoneMap 的 `resolved` 绑具体骨架，不能直接用按路径
                    // 缓存的那份（两个不同骨架引用同一张图会串）。本地
                    // 拷贝重解析一次，开销是 20 次骨名查找。
                    BoneMap bm = gf->boneMap;
                    std::string bmErr;
                    resolveBoneMap(skel, bm, &bmErr);

                    AnimGraphDeps deps;
                    deps.source = gf->source.get();
                    deps.boneMap = &bm;
                    deps.retargetProfile = &gf->profile;
                    // ⚠ 不注入 `constraints`：图里的 Constraint 节点在
                    //   没注入时是纯透传，而 6.2 的 P0 约束栈照常跑 ——
                    //   两处都应用等于把约束做两遍。

                    AnimNodeResult gres;
                    AnimGraphDebug dbg;
                    AnimGraphDebug* dbgPtr = m_debugCapture ? &dbg : nullptr;
                    const bool ok = gf->graph.evaluate(
                        skel, inst.params, advance ? dt : 0.0f, time, playing,
                        inst, gres, &deps, dbgPtr);
                    if (m_debugCapture) {
                        m_lastDebug = std::move(dbg);
                        m_lastP2Montages += m_lastDebug.montages;
                        m_lastP2Warps += m_lastDebug.warps;
                        m_lastP2IKs += m_lastDebug.iks;
                        auto& rec = m_recorders[ent.id];
                        if (!rec) {
                            rec = std::make_shared<AnimGraphRecorder>();
                            rec->configure(240);
                        }
                        rec->setEnabled(true);
                        rec->record(m_frames, inst.params,
                                    advance ? dt : 0.0f, time, playing,
                                    m_lastDebug, captureNodeStates(inst),
                                    gres.pose, !gf->graph.hasPoseState());
                        GraphEntityRef ref;
                        ref.skel = &skel;
                        ref.graphPath = an->graphPath;
                        ref.boneMapPath = an->boneMapPath;
                        m_graphEntityRefs[ent.id] = std::move(ref);
                    }
                    // trigger 是一次性事件：不管图这一帧成没成功都要清，
                    // 否则下一帧会再触发一次 Montage。
                    inst.params.triggers.clear();
                    if (ok && gres.valid) {
                        m_pose = std::move(gres.pose);
                        base = &m_pose;
                        graphApplied = true;
                        ++m_lastGraphsApplied;
                        m_lastGraphNodes += gf->graph.nodeCount();
                        VK_LOG_INFO("ANIM-P1-GRAPH f=%llu ent=%u path=%s "
                                    "nodes=%d applied=1",
                                    static_cast<unsigned long long>(m_frames),
                                    static_cast<unsigned>(ent.id),
                                    an->graphPath.c_str(),
                                    gf->graph.nodeCount());
                    } else if (m_lastGraphProblem.empty()) {
                        m_lastGraphProblem = "graph_eval_failed:" +
                                             an->graphPath;
                    }
                } else if (m_lastGraphProblem.empty()) {
                    m_lastGraphProblem = "graph_load_failed:" + an->graphPath;
                }
            }

            // ---- 5.0) 混合空间（BlendSpace，2026-11-06）----
            //
            // 优先于 fade（理由见 `SkinnedMeshComponent::blendClip` 的注释：
            // 同时做等于三段混合，不值得）。这一支是 `BS_Locomotion` 的
            // 落地处：权重来自速度，不是时间。
            //
            // ⚠ 与 fade 一样，混合发生在**局部 TRS**（`blendPose` 内部走
            //   slerp + lerp），不是对 mat4 插值 —— 后者会插出缩放与剪切，
            //   肉眼是"角色混合时变瘦"。
            // P1：`!graphApplied` 让图路径跳过整条老采样链。老场景该值
            //     恒为 false，条件逐字等价于改动前。
            if (!graphApplied && sk.blending()) {
                const assets::AnimationClip* other = skel.findClip(sk.blendClip);
                if (other && other != clip) {
                    // 只在"从纯单段变成两段"的那一帧打一条，且两次之间至少
                    // 隔 30 帧（0.5 s）。速度在混合区边缘抖动时开关会每几帧
                    // 翻一次，不节流的话日志本身会把帧拖出尖刺（实测尖刺
                    // 间隔 = 日志间隔）。
                    if (m_blendLogArmed &&
                        (m_frames - m_lastBlendLogFrame) >= 30) {
                        VK_LOG_INFO("ANIM-BLEND begin main=%s other=%s w=%.2f "
                                    "speed=%.2f",
                                    sk.clipName.c_str(), sk.blendClip.c_str(),
                                    static_cast<double>(sk.blendWeight),
                                    static_cast<double>(speed));
                        m_lastBlendLogFrame = m_frames;
                        m_blendLogArmed = false;
                    }
                    m_blendedThisTick = true;
                    samplePose(skel, clip, time, m_pose);
                    samplePose(skel, other, sk.blendTime, m_poseFrom);
                    // w=1 → 纯主段（`blendPose(a,b,w)` 的 w 是朝 b 的权重，
                    // 这里 b = 主段）。
                    blendPose(m_poseFrom, m_pose, sk.blendWeight, m_poseMix);
                    base = &m_poseMix;
                    ++blending;
                } else {
                    // 从属段被删了 / 与主段同名 → 退回单段，并且把权重
                    // 复位，免得下一帧再进这条分支白采一次。
                    sk.blendClip.clear();
                    sk.blendWeight = 1.0f;
                    samplePose(skel, clip, time, m_pose);
                }
            } else if (!graphApplied && sk.fading()) {
                // 过渡的**第一帧**（fadeT 还是 0）打一条锚点。
                // ⚠ 不要靠 `ANIM-TICK ... fading=` 来断言"真的在混"：
                //   ANIM-TICK 每 60 帧才打一行，而一次过渡只有 0.2 s（12 帧）
                //   —— 采样点几乎必然落在过渡之外（实测 fading_seen=0，
                //   功能是好的、判据是瞎的）。这里一帧一条，机器可判。
                if (sk.fadeT <= 0.0f) {
                    VK_LOG_INFO("ANIM-FADE begin from=%s to=%s dur=%.2fs",
                                sk.fadeFromClip.c_str(), sk.clipName.c_str(),
                                static_cast<double>(sk.fadeDur));
                }
                sk.fadeT += (advance ? dt : 0.0f) /
                            std::max(sk.fadeDur, 1.0e-4f);
                // 旧 clip 的播放头也要往前走：它仍在过自己的相位，冻住会让
                // 混合出来的姿势"腿在半空中不动"（比硬切更怪）。
                if (advance && playing) sk.fadeFromTime += dt * speed;

                const assets::AnimationClip* fromClip =
                    skel.findClip(sk.fadeFromClip);
                if (sk.fadeT >= 1.0f || !fromClip) {
                    // 过渡结束（或旧 clip 被删了）：回到单 clip 直采。
                    // 这一帧就按纯新 clip 采，不留半混合的尾巴。
                    sk.fadeT = 0.0f;
                    sk.fadeDur = 0.0f;
                    sk.fadeFromClip.clear();
                    samplePose(skel, clip, time, m_pose);
                } else {
                    const float w = fadeWeight(sk.fadeT);
                    samplePose(skel, fromClip, sk.fadeFromTime, m_poseFrom);
                    samplePose(skel, clip, time, m_pose);
                    blendPose(m_poseFrom, m_pose, w, m_poseMix);
                    base = &m_poseMix;
                    ++fading;
                }
            } else if (!graphApplied) {
                samplePose(skel, clip, time, m_pose);
            }   // graphApplied：m_pose 已由图求值写好，不再二次采样
            }   // P3：!p3BaseFromParallel

            // ---- 5.0d) 额外混合槽：第 3 段起（N 段混合，2026-11-07）----
            //
            // 二维混合空间（Speed × Direction）的一个查询点落在"三角形"里，
            // 三个顶点各占一份权重 —— `clipName + blendClip` 只装得下两个。
            // 这里按顺序把第 3..N 段**增量**混进 `base`：
            //
            //     acc = 1 - Σextra            // 前两段合起来的份额
            //     每段 t = w / (acc + w)       // 相对"当前已累计"的比例
            //     acc += w
            //
            // 为什么写成增量而不是"采全部再按权重加权平均"：加权平均需要
            // N 份姿势同时在场（内存 ×N + 一遍额外遍历），而增量只需要
            // **一份**临时姿势；顺序混的结果与加权平均等价（凸组合的结合
            // 律），差别只在浮点误差。
            //
            // ⚠ 复用 `m_poseFrom` 当临时姿势 —— 它在上面两条分支里刚用完
            //   （fade / 混合空间的另一段），之后到函数结束没人再读。**不要**
            //   在这段后面再加"还要用 m_poseFrom"的逻辑，那会读到第 N 段的
            //   采样结果。
            // ⚠ 只在 `blending()` 成立时生效：额外槽的份额是
            //   `1 - Σextra`，没有"前两段"就没有这个基准。
            if (!graphApplied && sk.blending() && sk.blendExtraCount > 0) {
                const int maxSlots = ecs::SkinnedMeshComponent::kMaxBlendExtra;
                if (sk.blendExtraCount > maxSlots && !sk.blendExtraWarned) {
                    VK_LOG_WARN("ANIM-BLEND extra slots %d > %d, 多余的槽被忽略",
                                sk.blendExtraCount, maxSlots);
                    sk.blendExtraWarned = true;
                }
                const int n = std::min(sk.blendExtraCount, maxSlots);
                float extraSum = 0.0f;
                for (int s = 0; s < n; ++s)
                    extraSum += std::clamp(sk.blendExtra[s].weight, 0.0f, 1.0f);
                // 前两段的份额。夹一个下限：权重写歪（Σextra 接近 1）时
                // 不要让主段被压成 0 —— "人完全不动"比"比例不太对"难查。
                float acc = std::clamp(1.0f - extraSum, 1.0e-3f, 1.0f);
                int mixed = 0;
                for (int s = 0; s < n; ++s) {
                    const ecs::SkinnedMeshComponent::BlendExtraSlot& sl =
                        sk.blendExtra[s];
                    const float w = std::clamp(sl.weight, 0.0f, 1.0f);
                    if (w <= 1.0e-4f || sl.clip.empty()) continue;
                    const assets::AnimationClip* ec = skel.findClip(sl.clip);
                    if (!ec) continue;
                    samplePose(skel, ec, sl.time, m_poseFrom);
                    const float t = w / (acc + w);
                    blendPose(*base, m_poseFrom, t, m_poseMix);
                    base = &m_poseMix;
                    acc += w;
                    ++mixed;
                }
                if (mixed > 0) {
                    m_blendedThisTick = true;
                    ++blending;
                }
            }

            // ---- 5.2) P0 作者链：EditClip 叠加层 ----
            //
            // 位置：**所有底座采样分支收敛之后、NLA / layers 之前**。
            //   · 放在收敛后：fade / 混合空间 / 第 3..N 段混合不管走哪条
            //     分支，编辑轨道都盖在最终底座上，不会出现"过渡的那 0.2 秒
            //     里打过的帧忽然失效"；
            //   · 放在 NLA / layers 之前：它们仍是更上层的姿态源，语义与
            //     `ClipEdit.h` 约定②「叠加层，只覆盖自己打过帧的通道」一致。
            //
            // ⚠ 空路径直接跳过（连函数都不调）——老场景逐位不变。
            // ⚠ 用 `time`（当前播放头）采样，不另起播放头：EditClip 是叠在
            //   导入 clip 上的一层，不是独立的第二段动画。
            if (an && !an->editClipPath.empty()) {
                const std::vector<ResolvedTrack>* rt =
                    editClipFor(an->editClipPath, skel);
                if (rt && !rt->empty()) {
                    const int wrote = overlayEditPose(*rt, time, *base);
                    if (wrote > 0) {
                        ++m_lastEditOverlays;
                        m_lastEditChannels += wrote;
                    }
                }
            }

            // ---- 5.4) NLA（R9）----
            //
            // 就地叠在底座上：推进时间轴播放头 → 逐轨逐 strip 混合。
            // ⚠ 位置是硬约束：**底座之后、`layers` 之前**（见头文件里
            //   applyNla 的说明：三层从下往上的优先级）。
            // ⚠ 空 `nlaTracks` 时 `applyNla` 立刻返回，`base` 一个分量
            //   都不碰 —— 老场景与加了 NLA 之前逐位相同。
            if (an && !an->nlaTracks.empty()) {
                applyNla(skel, *base, *an, advance ? dt : 0.0f, advance);
            }

            // ---- 5.5) 附加动画层（B1）----
            //
            // 就地叠在底座上：逐层采样 → 按骨骼遮罩混合。
            // ⚠ 位置是硬约束：**在 applyPerformance 之前**。弹簧骨/LookAt/
            //   IK 都必须吃最终姿势 —— 放在后面的话，头发会跟着底座的头部
            //   运动、脚部 IK 会把上层动画的腿拉回去，症状是"挥手时头发
            //   在飘但手不动"这种一半对一半错的样子。
            if (an && !an->layers.empty()) {
                ++layersConfigured;
                if (applyLayers(skel, *base, *an, advance ? dt : 0.0f,
                                advance, ent.id) > 0) {
                    ++layersApplied;
                }
            }

            // ---- 6) 表演层后处理 → 关节矩阵 ----
            // 表演层作用在**混合之后**：作用在混合前会被过渡抹平，
            // 表现为"切 clip 的那 0.2 秒头发停止摆动"。
            applyPerformance(skel, *base, ent.id, physDt, laComp, ikComp,
                             sbComp);

            // ---- 6.2) P0 作者链：约束栈 ----
            //
            // 与 CharacterWindow::samplePoseInto 的预览链**同一个函数、同一个
            // 位置**：约束盖在所有姿态源之上（底座 → EditClip → NLA → layers
            // → 表演层 → 约束）。这是判据③「预览 == 运行」的结构保证。
            //
            // ⚠ 不塞进 applyPerformance：那里三段写死的顺序是老回归的锚点，
            //   P0 不改求值顺序，只在外面追加一层。
            // ⚠ 排在 rootMotion 之前：约束可能改根骨，根运动必须读最终姿势。
            // ⚠ 空栈 / 全禁用时 `evaluate` 一条都不写（见 Constraint.h 约定①）。
            if (an && !an->constraintPath.empty()) {
                const ConstraintStack* cs =
                    constraintsFor(an->constraintPath, skel);
                if (cs && !cs->empty()) {
                    const ConstraintEvalResult r = cs->evaluate(skel, *base);
                    m_lastConstraintsApplied += r.applied;
                }
            }

            // ---- 6.5) 根运动（B3）----
            // 位置是硬约束：**表演层之后、poseToJoints 之前**。
            // 取的是"最终姿势"里根骨的世界矩阵；挪到前面的话 IK / 弹簧骨
            // 算完之后根骨位置会跟渲染出来的差一点点，位移会缓慢打滑。
            if (an && an->rootMotion !=
                          ecs::AnimatorComponent::RootMotionMode::Off) {
                ++rootMotionCfg;
                if (applyRootMotion(skel, *base, *an,
                                    w.get<ecs::TransformComponent>(ent),
                                    wrappedThisFrame, advance)) {
                    ++rootMotions;
                }
            }

            poseToJoints(skel, *base, sk.jointMatrices);

            // ---- 6.8) P0 验收锚点（只在 MYVK_ANIM_P0_DUMP=1 时）----
            // 位置：poseToJoints 之后 = 作者链全部生效之后的**最终姿势**。
            // `verify_p0_authoring.py` 用同一场景跑「无缓动 / 有缓动 / 老场景」
            // 三程，比对这条摘要，证明关键帧与贝塞尔不是在预览里好看、
            // 而是真的改了 Play 里的关节矩阵。不设 env 时零开销、零日志。
            if (p0PoseDumpEnabled() && (m_frames % 60) == 1) {
                VK_LOG_INFO("ANIM-P0-POSE f=%llu joints=%d digest=%016llx",
                            static_cast<unsigned long long>(m_frames),
                            static_cast<int>(sk.jointMatrices.size()),
                            static_cast<unsigned long long>(
                                poseDigest(sk.jointMatrices)));
            }

            // ---- 6.9) 给 follower 留一份局部姿态（主姿势）----
            //
            // 留**局部**而不是 jointMatrices：jointMatrices 里已经乘过
            // 本资产的 `invMeshNode` / `invBind`，直接抄给另一份资产的话，
            // 两份绑定姿势不同时整只角色会歪（而骨骼名字、层级完全一样，
            // 从日志上看不出任何异常）。局部姿态是**与资产无关**的量。
            //
            // ⚠ 只有真被 follower 指到的实体才留副本：老场景零开销。
            if (m_leadersWanted.find(ent.id) != m_leadersWanted.end()) {
                m_leaderPoses[ent.id] = *base;
            }
        });

    m_lastEntities = count;
    m_lastAnimators = animators;
    m_lastLayers = layersConfigured;
    m_lastLayersApplied = layersApplied;
    m_lastRootMotion = rootMotions;
    m_lastStrideCurve = strideCurved;
    // 必须在遍历**之后**：seen 是这一帧真正处理过的实体。
    cleanupStates(seen);

    // ---- 主姿势：把 leader 的姿态搬到 follower 上 ----
    // 位置是硬约束：**主遍历之后、骨骼挂点之前**（见头文件里那条注释）。
    m_lastLeader = applyLeaderPoses(scene, followersPlanned, preMissed,
                                    preProblem);

    // ---- 骨骼挂点（第八刀）----
    //
    // 放在**遍历之后**：挂点要读的 `jointMatrices` 是上面刚写好的。
    // 放在遍历内部会让"挂点宿主排在挂点后面"这种顺序问题变成隐性依赖
    // （ECS 的遍历顺序不是用户能控制的）。
    m_lastAttach = updateBoneAttachments(scene);
    // 解析失败数**只在变化时**打：每帧一条会把真正的错误淹掉，而完全不报
    // 的话"挂点不动"只能靠肉眼在视口里找。
    if (m_lastAttach.unresolved != m_lastAttachUnresolvedSeen) {
        if (m_lastAttach.unresolved > 0) {
            VK_LOG_WARN("ANIM-ATTACH-UNRESOLVED n=%d first=[%s] → 该挂点保持原位",
                        m_lastAttach.unresolved,
                        m_lastAttach.firstProblem.c_str());
        } else {
            VK_LOG_INFO("ANIM-ATTACH-UNRESOLVED n=0 （全部解析成功）");
        }
        m_lastAttachUnresolvedSeen = m_lastAttach.unresolved;
    }

    // P3：累计整帧 tick 墙钟。放在自检锚点之前，让汇总日志读到的
    // 是**含本帧**的累计值；日志本身那点格式化开销不计入（可忽略）。
    // ⚠ 对照组 `MYVK_ANIM_P3_MEASURE=1` 也走这里，两边量法完全一致。
    if (m_p3Measure || m_p3Parallel || m_p3Lod || m_p3Cache) {
        m_p3TickUs += std::chrono::duration<double, std::micro>(
                          std::chrono::steady_clock::now() -
                          m_p3TickStart).count();
        ++m_p3TickFrames;
    }

    // ---- 自检锚点 ----
    // 每 60 帧一条：证明"系统真的在跑"（而不是每帧都要看到它）。
    if ((m_frames % 60) == 1) {
        VK_LOG_INFO("ANIM-TICK f=%llu entities=%d animators=%d dt=%.5f "
                    "fading=%d blending=%d lastclip=[%s] lasttime=%.3f",
                    static_cast<unsigned long long>(m_frames), count, animators,
                    static_cast<double>(dt), fading, blending,
                    lastAnimClip.c_str(),
                    static_cast<double>(lastAnimTime));
        // P0 作者链锚点。**只在真的接线时打**：老场景三个计数全是 0，
        // 一行新日志都不多 —— 回归脚本对日志条数的断言不受影响。
        if (m_lastEditOverlays > 0 || m_lastConstraintsApplied > 0) {
            VK_LOG_INFO("ANIM-P0 f=%llu edit=%d channels=%d constraints=%d",
                        static_cast<unsigned long long>(m_frames),
                        m_lastEditOverlays, m_lastEditChannels,
                        m_lastConstraintsApplied);
        }
        // P1 图路径锚点：同样**只在真的接线时打**，老场景零新增日志。
        // `problem` 非空 = 配了图但没生效，是可观测性的关键一条。
        if (m_lastGraphs > 0) {
            VK_LOG_INFO("ANIM-P1 f=%llu graphs=%d applied=%d nodes=%d "
                        "problem=%s",
                        static_cast<unsigned long long>(m_frames),
                        m_lastGraphs, m_lastGraphsApplied, m_lastGraphNodes,
                        m_lastGraphProblem.empty()
                            ? "(none)" : m_lastGraphProblem.c_str());
        }
        // P2 锚点：只在显式打开调试采集 + 真的走了图路径时打。
        // 老场景 / P1 场景不设这个开关 → 一行都不多。
        if (m_debugCapture && m_lastGraphs > 0) {
            VK_LOG_INFO("ANIM-P2 f=%llu graphs=%d montages=%d warps=%d "
                        "iks=%d digest=%016llx joints=%d snapshot=%s "
                        "traces=%s",
                        static_cast<unsigned long long>(m_frames),
                        m_lastGraphs, m_lastP2Montages, m_lastP2Warps,
                        m_lastP2IKs,
                        static_cast<unsigned long long>(
                            m_lastDebug.poseDigest),
                        m_lastDebug.poseJoints,
                        m_lastDebug.snapshot.empty()
                            ? "(none)" : m_lastDebug.snapshot.c_str(),
                        debugTraceLine(m_lastDebug).c_str());
        }
        // P3 锚点：只在任一规模化开关打开时打，老场景零新增日志。
        // `digest` 是并行批按输入顺序算出的姿势摘要，与 threads=1 对拍。
        if (m_p3Parallel || m_p3Lod || m_p3Cache || m_p3Measure) {
            const AnimLodStats& ls = m_lod.stats();
            const PoseCacheStats& cs = m_poseCache.stats();
            const ClipStreamStats& ss = m_streamer.stats();
            VK_LOG_INFO("ANIM-P3 f=%llu par=%d thr=%d ran=%d "
                        "queued=%d hits=%d misses=%d digest=%016llx "
                        "us=%.1f tickus=%.1f frames=%d "
                        "lod=%d full=%d reduced=%d coarse=%d frozen=%d "
                        "lskip=%d cache=%d chits=%d cmiss=%d "
                        "clips=%llu unique=%llu resident=%llu skip=%d",
                        static_cast<unsigned long long>(m_frames),
                        m_p3Parallel ? 1 : 0,
                        m_lastParallel.configuredThreads,
                        m_lastParallel.ranThreads,
                        m_lastParallel.jobs, m_p3Hits, m_p3Misses,
                        static_cast<unsigned long long>(
                            m_lastParallel.digest),
                        m_lastParallel.elapsedUs, m_p3TickUs,
                        m_p3TickFrames,
                        m_p3Lod ? 1 : 0, ls.full, ls.reduced, ls.coarse,
                        ls.frozen, ls.skipped,
                        m_p3Cache ? 1 : 0, cs.hits, cs.misses,
                        static_cast<unsigned long long>(ss.touchedClips),
                        static_cast<unsigned long long>(ss.uniqueClips),
                        static_cast<unsigned long long>(ss.residentClips),
                        m_p3Skipped);
        }
        // 走 Animator 路径的那一份（time 每帧都在变，只按 60 帧的节奏报）。
        if (animators > 0) {
            VK_LOG_INFO("ANIM-ANIMATOR clip=%s time=%.3f speed=%.2f "
                        "playing=%d loop=%d n=%d",
                        lastAnimClip.c_str(),
                        static_cast<double>(lastAnimTime),
                        static_cast<double>(lastAnimSpeed),
                        lastAnimPlaying ? 1 : 0, lastAnimLoop ? 1 : 0,
                        animators);
        }
        if (mismatched > 0) {
            VK_LOG_WARN("ANIM-MODEL-MISMATCH n=%d (animator->model 与 "
                        "skinned.model 不是同一份 → 姿势会对不上但不报错)",
                        mismatched);
        }
        // 相位速率曲线（A4b）：开关开着就报，**哪怕 n=0**。
        // `on=1 n=0` 是"开了但一段都量不出曲线"（不是步态 clip / 非人形），
        // 那与"没接线"是两件事，必须能分开。
        if (m_strideCurveOn) {
            VK_LOG_INFO("ANIM-STRIDE-CURVE-TICK on=1 curved=%d curves=%d",
                        strideCurved, static_cast<int>(m_strideCurves.size()));
        }
        if (missing > 0) {
            VK_LOG_WARN("ANIM-CLIP-MISSING n=%d clipName=[%s] available=[%s] "
                        "→ 已静默退回 rest（findClip 是逐字比较）",
                        missing, missingName.c_str(), availNames.c_str());
        }
        // 表演层：只在真有人挂了组件时打，否则每 60 帧一行噪音。
        // ⚠ spring 的计数是"本帧真的跑了物理"，第一帧只初始化 → 会是 0，
        //   这是刻意的（挂上组件的瞬间姿态不变）。
        if (m_lastSpring > 0 || m_lastLookAt > 0) {
            VK_LOG_INFO("ANIM-PERF spring=%d lookat=%d", m_lastSpring,
                        m_lastLookAt);
        }
        // IK：只在真有人解算时打。`target` 是"要够多远"（root→目标），
        // `actual` 是"够完之后末端离目标还有多远"（**实测**，二次 FK），
        // `miss` 是误差 > 2cm 的实体数。判"脚有没有落地"只能看 actual。
        if (m_lastIK > 0) {
            VK_LOG_INFO("ANIM-IK n=%d miss=%d bone=%s target=%.4f "
                        "actual=%.4f bend=%.1fdeg",
                        m_lastIK, m_lastIKMiss, m_lastIKEndBone.c_str(),
                        static_cast<double>(m_lastIKTarget),
                        static_cast<double>(m_lastIKActual),
                        static_cast<double>(m_lastIKBend));
        }
        if (m_lastAttach.placed > 0) {
            VK_LOG_INFO("ANIM-ATTACH placed=%d", m_lastAttach.placed);
        }
        // 主姿势：只在有人配了 leaderName 时打（老场景零噪音）。
        // 三个数的关系就是判据，**恒等式是 followers = applied + missing**：
        //   followers = 配了的实体数
        //   applied   = 真的按 leader 摆好的
        //   missing   = 回退成自己采样的（名字打错 / 目标不是蒙皮 / 链断了）
        // 出现 `followers > applied + missing` 说明有实体在预扫描之后才消失
        // （同一帧里删实体），这是允许的，但不该出现在稳态。
        if (m_lastLeader.followers > 0) {
            VK_LOG_INFO("ANIM-LEADER followers=%d applied=%d missing=%d "
                        "unmatched_bones=%d first=[%s]",
                        m_lastLeader.followers, m_lastLeader.applied,
                        m_lastLeader.missingLeader,
                        m_lastLeader.missingBones,
                        m_lastLeader.firstProblem.c_str());
        }
        // 状态机：只在真有人配了控制器时打。`trans` 是**本帧**采纳的转移数，
        // 60 帧一条 → 稳态下几乎恒为 0（那是正常的，不是没生效）：
        // 判"到底在不在跑"要看 `active`，"切换有没有发生"看 ANIM-STATE。
        if (m_lastControllers > 0) {
            VK_LOG_INFO("ANIM-CTL active=%d trans=%d", m_lastControllers,
                        m_lastTransitions);
        }
        // 附加层（B1）：`configured` 与 `applied` 之差就是"配了但没生效"。
        // 稳态下几乎恒为 0/0（没人配层），所以只在真有人配时才打。
        if (m_lastLayers > 0) {
            VK_LOG_INFO("ANIM-LAYER configured=%d applied=%d", m_lastLayers,
                        m_lastLayersApplied);
        }
        // NLA（R9）：`strips` = 配了几条、`applied` = 本帧几条真的生效。
        // ⚠ 两者**同时**报。只有 `applied` 的话，"一条都没摆"和"摆了但
        //   全不生效"在日志上长得一样，而这两种情况的下一步动作完全不同
        //   （去摆 strip / 去查 clip 名与遮罩）。
        // `problem` 只报第一个：20 条 strip 全配错时，逐条打印会把日志读成
        // "20 个不同的问题"，而它们往往是同一个（clip 名拼错 / 骨名片段错）。
        if (m_lastNla > 0) {
            VK_LOG_INFO("ANIM-NLA configured=%d strips=%d applied=%d "
                        "skipped=%d problem=%s",
                        m_lastNla, m_lastNlaStrips, m_lastNlaApplied,
                        m_lastNlaSkipped,
                        m_lastNlaProblem.empty() ? "(none)"
                                                 : m_lastNlaProblem.c_str());
        }
        // 根运动（B3）：`cfg` = 配了的人，`n` = 本帧真的走动了的人。
        // ⚠ **`cfg > 0` 就打**，哪怕 `n == 0`。这是刻意的：最常见的两种
        //   失败（骨选错 / 这段动画是原地做的）都表现为"n 一直是 0"，
        //   而"没有日志"和"日志说 0"对排查是天壤之别 —— 前者让人以为
        //   功能没接线（引擎里根本没有这条路径），后者指向资产或配置。
        if (rootMotionCfg > 0) {
            // ⚠ yaw 用**角度**并且两位小数：走路时骨盆本来就左右摆
            //   （实测 0.5° 上下），用弧度三位小数它永远是 0.000 —— 于是
            //   "n=1 但 dist=0.0000 yaw=0.000" 看起来像自相矛盾。
            VK_LOG_INFO("ANIM-ROOTMOTION cfg=%d n=%d bone=%s dist=%.4f "
                        "yaw=%.2fdeg",
                        rootMotionCfg, m_lastRootMotion,
                        m_lastRootBone.empty() ? "(none)" : m_lastRootBone.c_str(),
                        static_cast<double>(m_lastRootDist),
                        static_cast<double>(glm::degrees(m_lastRootYaw)));
        }
        if (m_rootBoneMissing) {
            VK_LOG_WARN("ANIM-ROOTMOTION-BONE-MISS rootMotionBone 填了名字但"
                        "骨架里找不到 → 该实体的根运动整条关闭（保持原样，"
                        "不会退化成\"用根骨\"）");
        }
    }
    // 跨圈单独一条：fmod 的正确性靠它断（只报最后一次，避免高频刷屏）
    if (wrapped > 0) {
        VK_LOG_INFO("ANIM-WRAP clip=%s t=%.4f dur=%.4f n=%d", wrapClip.c_str(),
                    static_cast<double>(wrapT), static_cast<double>(wrapDur),
                    wrapped);
    }
    return count;
}

} // namespace animation
