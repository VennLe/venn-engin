// animation/AnimGraph.cpp —— P1 可组合求值图实现。
// 节点契约与三条设计决定见头文件。

#include "animation/AnimGraph.h"

#include "animation/Constraint.h"
#include "animation/RetargetSource.h"
#include "assets/Skeleton.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <fstream>
#include <limits>

namespace animation {

// ============================================================
// ParamBlock / AnimNodeContext / IAnimNode
// ============================================================

float ParamBlock::getFloat(const std::string& n, float def) const {
    auto it = floats.find(n);
    return it == floats.end() ? def : it->second;
}
int ParamBlock::getInt(const std::string& n, int def) const {
    auto it = ints.find(n);
    return it == ints.end() ? def : it->second;
}
bool ParamBlock::getBool(const std::string& n, bool def) const {
    auto it = bools.find(n);
    return it == bools.end() ? def : it->second;
}
glm::vec2 ParamBlock::getVec2(const std::string& n,
                              const glm::vec2& def) const {
    auto it = vec2s.find(n);
    return it == vec2s.end() ? def : it->second;
}
bool ParamBlock::hasTrigger(const std::string& n) const {
    return triggers.count(n) > 0;
}

const Pose& AnimNodeContext::input(int port) const {
    static const Pose kEmpty;
    if (!upstream || port < 0 ||
        static_cast<std::size_t>(port) >= upstream->size())
        return kEmpty;
    return (*upstream)[static_cast<std::size_t>(port)];
}
bool AnimNodeContext::hasInput(int port) const {
    return upstream && port >= 0 &&
           static_cast<std::size_t>(port) < upstream->size();
}

void IAnimNode::advance(AnimNodeState&, float, const ParamBlock&) const {}

// ============================================================
// 节点实现
// ============================================================
namespace {

// ---- SequencePlayer：一段 clip ----
class SequencePlayerNode final : public IAnimNode {
public:
    std::string clip;
    bool loop = true;
    float speed = 1.0f;
    std::string speedParam;
    std::string timeParam;   // 非空 = 播放头由参数直接给（编辑器拖时间轴）

    const char* kindName() const override { return "sequence"; }

    void advance(AnimNodeState& st, float dt,
                 const ParamBlock& params) const override {
        // timeParam 生效时播放头完全由外部决定，不推进。
        if (!timeParam.empty()) return;
        const float sp = speedParam.empty()
                             ? speed : params.getFloat(speedParam, speed);
        // 这里拿不到 skeleton（advance 的契约刻意只有 params），时长在
        // evaluate 里用 `st.time` 的回绕兜住：evaluate 会按 clip duration
        // 再夹一次。推进只做累加，语义仍是「时间」。
        st.time += dt * sp;
    }

    bool evaluate(const AnimNodeContext& ctx, AnimNodeState& st,
                  AnimNodeResult& res) const override {
        const std::string useClip = clip;
        const assets::AnimationClip* c = ctx.skeleton.findClip(useClip);
        if (!c) return false;
        const float dur = c->duration;
        if (loop && dur > 0.0f) {
            while (st.time > dur) st.time -= dur;
            if (st.time < 0.0f) st.time = 0.0f;
        } else if (dur > 0.0f) {
            st.time = std::min(st.time, dur);
        }
        float t = timeParam.empty()
                      ? st.time : ctx.params.getFloat(timeParam, st.time);
        if (loop && dur > 0.0f && timeParam.empty() && !ctx.playing)
            t = ctx.hostTime;   // 非 Play 态：宿主拖到哪帧就看哪帧
        samplePose(ctx.skeleton, c, t, res.pose);
        res.valid = true;
        res.weight = 1.0f;
        return true;
    }
};

// ---- BlendSpace2D：可编辑样本点 + 反距离权重 ----
//
// 与 `BlendSpace2D.h` 的等角 8 向环不同，这里的样本点是**资产数据**，
// 位置和 clip 都能在编辑器里拖 / 改。查询用反距离加权（取最近 N 个），
// 不依赖等角假设 —— 这正是设计文档 §6 要把硬编码环换成通用样本点的原因。
struct GraphSample {
    glm::vec2 pos{0.0f};   // x = 第一轴（默认 direction°），y = 第二轴（默认 speed）
    std::string clip;
};

class BlendSpaceNode final : public IAnimNode {
public:
    std::vector<GraphSample> samples;
    std::string xParam = "Direction";
    std::string yParam = "Speed";
    std::string timeParam;
    bool wrapX = true;      // 方向轴按角度环绕到 [-180,180)
    float falloff = 2.0f;   // 反距离指数
    int maxSamples = 4;

    const char* kindName() const override { return "blendSpace2D"; }

    static float wrapDeg(float d) {
        d = std::fmod(d + 180.0f, 360.0f);
        if (d < 0.0f) d += 360.0f;
        return d - 180.0f;
    }

    bool evaluate(const AnimNodeContext& ctx, AnimNodeState& st,
                  AnimNodeResult& res) const override {
        if (samples.empty()) return false;
        const glm::vec2 q(ctx.params.getFloat(xParam, 0.0f),
                          ctx.params.getFloat(yParam, 0.0f));

        // 按距离排序取前 N 个有效样本（clip 必须在骨架上存在）。
        struct Cand { int idx; float d; };
        std::vector<Cand> cand;
        for (std::size_t i = 0; i < samples.size(); ++i) {
            const auto& s = samples[i];
            if (ctx.skeleton.findClip(s.clip) == nullptr) continue;
            float dx = q.x - s.pos.x;
            if (wrapX) dx = wrapDeg(dx);
            const float dy = q.y - s.pos.y;
            cand.push_back({static_cast<int>(i),
                            std::sqrt(dx * dx + dy * dy)});
        }
        if (cand.empty()) return false;
        std::sort(cand.begin(), cand.end(),
                  [](const Cand& a, const Cand& b) { return a.d < b.d; });
        const int n = std::min(static_cast<int>(cand.size()),
                               std::max(1, maxSamples));
        // 距离 0 = 精确命中，直接单段输出（避免 1/eps 把权重压成 NaN）。
        if (cand[0].d < 1.0e-4f) {
            samplePose(ctx.skeleton,
                       ctx.skeleton.findClip(samples[static_cast<std::size_t>(
                           cand[0].idx)].clip),
                       timeParam.empty() ? st.time
                                         : ctx.params.getFloat(timeParam, 0.0f),
                       res.pose);
            res.valid = true;
            res.weight = 1.0f;
            return true;
        }

        // 反距离权重 → 归一化；逐段增量混合（凸组合结合律，与运行时
        // `blendExtra` 那套同语义，只要一份临时姿势）。
        std::vector<float> w(n);
        float sum = 0.0f;
        for (int i = 0; i < n; ++i) {
            w[static_cast<std::size_t>(i)] =
                1.0f / std::pow(std::max(cand[static_cast<std::size_t>(i)].d,
                                         1.0e-3f),
                                std::max(0.5f, falloff));
            sum += w[static_cast<std::size_t>(i)];
        }
        if (sum <= 0.0f) return false;
        Pose acc, tmp;
        bool first = true;
        float accW = 0.0f;
        for (int i = 0; i < n; ++i) {
            const float wi = w[static_cast<std::size_t>(i)] / sum;
            const auto& s = samples[static_cast<std::size_t>(
                cand[static_cast<std::size_t>(i)].idx)];
            samplePose(ctx.skeleton, ctx.skeleton.findClip(s.clip),
                       timeParam.empty() ? st.time
                                         : ctx.params.getFloat(timeParam, 0.0f),
                       tmp);
            if (first) {
                acc = tmp;
                accW = wi;
                first = false;
            } else {
                const float t = wi / (accW + wi);
                Pose mixed;
                blendPose(acc, tmp, t, mixed);
                acc = std::move(mixed);
                accW += wi;
            }
        }
        res.pose = std::move(acc);
        res.valid = true;
        res.weight = 1.0f;
        return true;
    }

    void advance(AnimNodeState& st, float dt,
                 const ParamBlock& params) const override {
        if (!timeParam.empty()) return;
        st.time += dt;   // 播放头由宿主统一按 clip 时长回绕
    }
};

// ---- Retarget：从 UE 源包重定向到本骨架（不重烤 clip）----
class RetargetNode final : public IAnimNode {
public:
    std::string clip;
    std::string clipParam;
    std::string timeParam;   // 与 Sequence 一致：非空时播放头由参数决定
    bool loop = true;

    const char* kindName() const override { return "retarget"; }

    bool evaluate(const AnimNodeContext& ctx, AnimNodeState& st,
                  AnimNodeResult& res) const override {
        if (!ctx.source || !ctx.source->valid() || !ctx.boneMap ||
            !ctx.retargetProfile)
            return false;
        // `clipParam` 保留给 P2 的「按参数切源 clip」；P1 只支持固定一段，
        // 这里不假装能切（早期草稿写了个两分支都返回 clip 的三元式）。
        (void)clipParam;
        const std::string& useClip = clip;
        float t = timeParam.empty()
                      ? st.time : ctx.params.getFloat(timeParam, st.time);
        const float dur = ctx.source->clipDuration(useClip);
        // 非 Play 态宿主拖时间轴：与 SequencePlayerNode 同一语义，否则
        // 编辑器里运行时重定向的角色永远定格在第 0 帧。
        if (loop && dur > 0.0f && timeParam.empty() && !ctx.playing)
            t = ctx.hostTime;
        if (loop && dur > 0.0f) {
            while (t > dur) t -= dur;
            if (t < 0.0f) t = 0.0f;
        }
        return ctx.source->sample(useClip, t, ctx.skeleton, *ctx.boneMap,
                                  *ctx.retargetProfile, res.pose) &&
               (res.valid = true);
    }

    void advance(AnimNodeState& st, float dt,
                 const ParamBlock&) const override {
        if (!timeParam.empty()) return;   // 外部给时间，不推进播放头
        st.time += dt;
    }
};

// ---- StateMachine：HSM（状态 → 子节点，条件转移 + crossfade）----
struct GraphState {
    std::string name;
    int node = -1;      // 该状态对应的节点下标（必须小于状态机自身下标）
};
struct GraphTransition {
    std::string from;
    std::string to;
    float duration = 0.15f;
    std::string param;
    std::string op = ">";
    float value = 0.0f;
    bool isTrigger = false;
};

class StateMachineNode final : public IAnimNode {
public:
    std::vector<GraphState> states;
    std::vector<GraphTransition> transitions;
    int defaultState = 0;

    const char* kindName() const override { return "stateMachine"; }

    static bool condMet(const GraphTransition& tr, const ParamBlock& p) {
        if (tr.isTrigger) return p.hasTrigger(tr.param);
        const float v = p.getFloat(tr.param, 0.0f);
        if (tr.op == ">") return v > tr.value;
        if (tr.op == ">=") return v >= tr.value;
        if (tr.op == "<") return v < tr.value;
        if (tr.op == "<=") return v <= tr.value;
        if (tr.op == "==") return std::fabs(v - tr.value) < 1.0e-4f;
        if (tr.op == "!=") return std::fabs(v - tr.value) >= 1.0e-4f;
        return false;
    }
    int stateIndex(const std::string& n) const {
        for (std::size_t i = 0; i < states.size(); ++i)
            if (states[i].name == n) return static_cast<int>(i);
        return -1;
    }

    void advance(AnimNodeState& st, float dt,
                 const ParamBlock& params) const override {
        if (dt <= 0.0f || states.empty()) return;
        if (st.blendT < 1.0f) {
            st.blendT = std::min(1.0f, st.blendT +
                                 dt / std::max(st.blendDur, 1.0e-4f));
            if (st.blendT >= 1.0f) st.prevState = -1;
        }
        // 每帧最多采纳一条转移（与 AnimController 的语义一致）。
        if (st.blendT < 1.0f) return;
        const std::string cur = st.curState >= 0 &&
                                st.curState < static_cast<int>(states.size())
                                    ? states[static_cast<std::size_t>(
                                          st.curState)].name
                                    : std::string();
        for (const auto& tr : transitions) {
            if (tr.from != cur && tr.from != "Any") continue;
            if (!condMet(tr, params)) continue;
            const int to = stateIndex(tr.to);
            if (to < 0 || to == st.curState) continue;
            st.prevState = st.curState;
            st.curState = to;
            st.blendDur = tr.duration;
            st.blendT = (tr.duration <= 0.0f) ? 1.0f : 0.0f;
            if (tr.duration <= 0.0f) st.prevState = -1;
            st.curStateName = states[static_cast<std::size_t>(to)].name;
            break;
        }
    }

    bool evaluate(const AnimNodeContext& ctx, AnimNodeState& st,
                  AnimNodeResult& res) const override {
        if (states.empty()) return false;
        if (st.curState < 0 || st.curState >= static_cast<int>(states.size()))
            st.curState = defaultState;
        const int cur = st.curState;
        // `inputs` 顺序 = `states` 顺序，直接按 port 取。
        if (!ctx.hasInput(cur)) return false;
        const Pose& curPose = ctx.input(cur);
        if (st.prevState >= 0 && st.blendT < 1.0f &&
            ctx.hasInput(st.prevState)) {
            blendPose(ctx.input(st.prevState), curPose,
                      smoothFade(st.blendT), res.pose);
        } else {
            res.pose = curPose;
        }
        res.valid = true;
        res.weight = 1.0f;
        res.root.valid = false;
        return true;
    }
};

// ---- LayeredBlend：两输入按骨遮罩混合 ----
class LayeredBlendNode final : public IAnimNode {
public:
    float weight = 1.0f;
    std::string weightParam;
    std::vector<std::string> bonePrefixes;   // 只对这些骨生效（空 = 全身）

    const char* kindName() const override { return "layeredBlend"; }

    bool evaluate(const AnimNodeContext& ctx, AnimNodeState&,
                  AnimNodeResult& res) const override {
        if (!ctx.hasInput(0) || !ctx.hasInput(1)) return false;
        const float w = std::clamp(weightParam.empty()
                                       ? weight
                                       : ctx.params.getFloat(weightParam, weight),
                                   0.0f, 1.0f);
        if (w <= 0.0f) { res.pose = ctx.input(0); res.valid = true; return true; }
        res.pose = ctx.input(0);
        const Pose& layer = ctx.input(1);
        const int n = std::min(res.pose.count(), layer.count());
        for (int i = 0; i < n; ++i) {
            if (!bonePrefixes.empty()) {
                const std::string low = [&] {
                    std::string s = ctx.skeleton.joints[static_cast<std::size_t>(i)].name;
                    std::transform(s.begin(), s.end(), s.begin(),
                                   [](unsigned char c) {
                                       return static_cast<char>(std::tolower(c));
                                   });
                    return s;
                }();
                bool hit = false;
                for (const auto& p : bonePrefixes)
                    if (low.compare(0, p.size(), p) == 0) { hit = true; break; }
                if (!hit) continue;
            }
            const float wi = w;
            res.pose.translation[static_cast<std::size_t>(i)] =
                glm::mix(res.pose.translation[static_cast<std::size_t>(i)],
                         layer.translation[static_cast<std::size_t>(i)], wi);
            res.pose.rotation[static_cast<std::size_t>(i)] =
                glm::slerp(res.pose.rotation[static_cast<std::size_t>(i)],
                           layer.rotation[static_cast<std::size_t>(i)], wi);
            res.pose.scale[static_cast<std::size_t>(i)] =
                glm::mix(res.pose.scale[static_cast<std::size_t>(i)],
                         layer.scale[static_cast<std::size_t>(i)], wi);
        }
        res.valid = true;
        return true;
    }
};

// ---- Constraint：接 P0 的 ConstraintStack ----
class ConstraintNode final : public IAnimNode {
public:
    const char* kindName() const override { return "constraint"; }
    bool evaluate(const AnimNodeContext& ctx, AnimNodeState&,
                  AnimNodeResult& res) const override {
        if (!ctx.hasInput(0)) return false;
        res.pose = ctx.input(0);
        if (ctx.constraints && !ctx.constraints->empty())
            (void)ctx.constraints->evaluate(ctx.skeleton, res.pose);
        res.valid = true;
        return true;
    }
};

// ---- RootMotion：只读提取根骨位移 ----
class RootMotionNode final : public IAnimNode {
public:
    int rootJoint = 0;
    const char* kindName() const override { return "rootMotion"; }
    bool evaluate(const AnimNodeContext& ctx, AnimNodeState&,
                  AnimNodeResult& res) const override {
        if (!ctx.hasInput(0)) return false;
        res.pose = ctx.input(0);
        if (rootJoint >= 0 && rootJoint < res.pose.count()) {
            const glm::vec3 restT =
                (rootJoint < ctx.skeleton.jointCount())
                    ? glm::vec3(ctx.skeleton.joints[
                          static_cast<std::size_t>(rootJoint)].restLocal[3])
                    : glm::vec3(0.0f);
            res.root.translation =
                res.pose.translation[static_cast<std::size_t>(rootJoint)] - restT;
            res.root.valid = true;
        }
        res.valid = true;
        return true;
    }
};

// ---- Output：终节点 ----
class OutputNode final : public IAnimNode {
public:
    const char* kindName() const override { return "output"; }
    bool evaluate(const AnimNodeContext& ctx, AnimNodeState&,
                  AnimNodeResult& res) const override {
        if (!ctx.hasInput(0)) return false;
        res.pose = ctx.input(0);
        res.valid = true;
        return true;
    }
};

// ---- 从 JSON 的 node 对象造一个节点 ----
std::unique_ptr<IAnimNode> makeNode(const nlohmann::json& j,
                                    std::string& err) {
    const std::string type = j.value("type", std::string());
    if (type == "sequence") {
        auto n = std::make_unique<SequencePlayerNode>();
        n->clip = j.value("clip", std::string());
        n->loop = j.value("loop", true);
        n->speed = j.value("speed", 1.0f);
        n->speedParam = j.value("speedParam", std::string());
        n->timeParam = j.value("timeParam", std::string());
        if (n->clip.empty()) { err = "sequence 节点缺 clip"; return nullptr; }
        return n;
    }
    if (type == "blendSpace2D") {
        auto n = std::make_unique<BlendSpaceNode>();
        n->xParam = j.value("xParam", std::string("Direction"));
        n->yParam = j.value("yParam", std::string("Speed"));
        n->timeParam = j.value("timeParam", std::string());
        n->wrapX = j.value("wrapX", true);
        n->falloff = j.value("falloff", 2.0f);
        n->maxSamples = j.value("maxSamples", 4);
        if (j.contains("samples") && j["samples"].is_array()) {
            for (const auto& s : j["samples"]) {
                GraphSample gs;
                gs.clip = s.value("clip", std::string());
                if (s.contains("pos") && s["pos"].is_array() &&
                    s["pos"].size() >= 2)
                    gs.pos = glm::vec2(s["pos"][0].get<float>(),
                                       s["pos"][1].get<float>());
                else
                    gs.pos = glm::vec2(s.value("x", 0.0f),
                                       s.value("y", 0.0f));
                if (!gs.clip.empty()) n->samples.push_back(std::move(gs));
            }
        }
        if (n->samples.empty()) {
            err = "blendSpace2D 节点缺 samples";
            return nullptr;
        }
        return n;
    }
    if (type == "retarget") {
        auto n = std::make_unique<RetargetNode>();
        n->clip = j.value("clip", std::string());
        n->clipParam = j.value("clipParam", std::string());
        n->timeParam = j.value("timeParam", std::string());
        n->loop = j.value("loop", true);
        if (n->clip.empty()) { err = "retarget 节点缺 clip"; return nullptr; }
        return n;
    }
    if (type == "stateMachine") {
        auto n = std::make_unique<StateMachineNode>();
        if (j.contains("states") && j["states"].is_array()) {
            for (const auto& s : j["states"]) {
                GraphState gs;
                gs.name = s.value("name", std::string());
                gs.node = s.value("node", -1);
                n->states.push_back(std::move(gs));
            }
        }
        if (j.contains("transitions") && j["transitions"].is_array()) {
            for (const auto& t : j["transitions"]) {
                GraphTransition gt;
                gt.from = t.value("from", std::string());
                gt.to = t.value("to", std::string());
                gt.duration = t.value("duration", 0.15f);
                gt.param = t.value("param", std::string());
                gt.op = t.value("op", std::string(">"));
                gt.value = t.value("value", 0.0f);
                gt.isTrigger = (gt.op == "trigger");
                n->transitions.push_back(std::move(gt));
            }
        }
        n->defaultState = j.value("defaultState", 0);
        if (n->states.empty()) {
            err = "stateMachine 节点缺 states";
            return nullptr;
        }
        return n;
    }
    if (type == "layeredBlend") {
        auto n = std::make_unique<LayeredBlendNode>();
        n->weight = j.value("weight", 1.0f);
        n->weightParam = j.value("weightParam", std::string());
        if (j.contains("bonePrefixes") && j["bonePrefixes"].is_array())
            for (const auto& p : j["bonePrefixes"])
                if (p.is_string()) n->bonePrefixes.push_back(p.get<std::string>());
        return n;
    }
    if (type == "constraint") return std::make_unique<ConstraintNode>();
    if (type == "rootMotion") {
        auto n = std::make_unique<RootMotionNode>();
        n->rootJoint = j.value("rootJoint", 0);
        return n;
    }
    if (type == "output") return std::make_unique<OutputNode>();
    err = "未知节点类型: " + type;
    return nullptr;
}

// ---- 节点 → JSON ----
nlohmann::json nodeToJson(const AnimGraph::Node& n) {
    nlohmann::json j;
    j["name"] = n.name;
    j["type"] = n.impl ? n.impl->kindName() : "?";
    j["inputs"] = n.inputs;
    j["x"] = n.x;
    j["y"] = n.y;
    const std::string k = j["type"].get<std::string>();
    if (k == "sequence") {
        const auto* p = static_cast<const SequencePlayerNode*>(n.impl.get());
        j["clip"] = p->clip; j["loop"] = p->loop; j["speed"] = p->speed;
        if (!p->speedParam.empty()) j["speedParam"] = p->speedParam;
        if (!p->timeParam.empty()) j["timeParam"] = p->timeParam;
    } else if (k == "blendSpace2D") {
        const auto* p = static_cast<const BlendSpaceNode*>(n.impl.get());
        j["xParam"] = p->xParam; j["yParam"] = p->yParam;
        j["wrapX"] = p->wrapX; j["falloff"] = p->falloff;
        j["maxSamples"] = p->maxSamples;
        if (!p->timeParam.empty()) j["timeParam"] = p->timeParam;
        j["samples"] = nlohmann::json::array();
        for (const auto& s : p->samples) {
            nlohmann::json o;
            o["clip"] = s.clip;
            o["pos"] = {s.pos.x, s.pos.y};
            j["samples"].push_back(std::move(o));
        }
    } else if (k == "retarget") {
        const auto* p = static_cast<const RetargetNode*>(n.impl.get());
        j["clip"] = p->clip; j["loop"] = p->loop;
        if (!p->clipParam.empty()) j["clipParam"] = p->clipParam;
        if (!p->timeParam.empty()) j["timeParam"] = p->timeParam;
    } else if (k == "stateMachine") {
        const auto* p = static_cast<const StateMachineNode*>(n.impl.get());
        j["defaultState"] = p->defaultState;
        j["states"] = nlohmann::json::array();
        for (const auto& s : p->states) {
            nlohmann::json o;
            o["name"] = s.name; o["node"] = s.node;
            j["states"].push_back(std::move(o));
        }
        j["transitions"] = nlohmann::json::array();
        for (const auto& t : p->transitions) {
            nlohmann::json o;
            o["from"] = t.from; o["to"] = t.to; o["duration"] = t.duration;
            o["param"] = t.param; o["op"] = t.op; o["value"] = t.value;
            j["transitions"].push_back(std::move(o));
        }
    } else if (k == "layeredBlend") {
        const auto* p = static_cast<const LayeredBlendNode*>(n.impl.get());
        j["weight"] = p->weight;
        if (!p->weightParam.empty()) j["weightParam"] = p->weightParam;
        j["bonePrefixes"] = p->bonePrefixes;
    } else if (k == "rootMotion") {
        const auto* p = static_cast<const RootMotionNode*>(n.impl.get());
        j["rootJoint"] = p->rootJoint;
    }
    return j;
}

} // namespace

// ============================================================
// AnimGraph
// ============================================================

int AnimGraph::findNode(const std::string& name) const {
    for (std::size_t i = 0; i < nodes.size(); ++i)
        if (nodes[i].name == name) return static_cast<int>(i);
    return -1;
}

void AnimGraph::fillDefaults(ParamBlock& out) const {
    for (const auto& p : paramDefaults) {
        if (p.type == "float") out.floats[p.name] = p.f;
        else if (p.type == "int") out.ints[p.name] = p.i;
        else if (p.type == "bool") out.bools[p.name] = p.b;
        else if (p.type == "vec2") out.vec2s[p.name] = p.v;
    }
}

bool AnimGraph::evaluate(const assets::Skeleton& skel,
                         const ParamBlock& params, float dt, float hostTime,
                         bool playing, AnimGraphInstance& inst,
                         AnimNodeResult& out, const AnimGraphDeps* deps,
                         AnimGraphDebug* debug) const {
    if (!valid()) return false;
    if (inst.states.size() < nodes.size()) inst.states.resize(nodes.size());
    if (debug) debug->nodes.clear();

    AnimNodeContext ctx(skel, params);
    ctx.dt = dt;
    ctx.hostTime = hostTime;
    ctx.playing = playing;
    ctx.debug = debug;
    if (deps) {
        ctx.source = deps->source;
        ctx.boneMap = deps->boneMap;
        ctx.retargetProfile = deps->retargetProfile;
        ctx.constraints = deps->constraints;
    }
    std::vector<AnimNodeResult> results(nodes.size());
    std::vector<Pose> upstream;

    for (std::size_t i = 0; i < nodes.size(); ++i) {
        const Node& n = nodes[i];
        if (!n.impl) continue;
        AnimNodeState& st = inst.states[i];
        n.impl->advance(st, dt, params);

        upstream.clear();
        upstream.reserve(n.inputs.size());
        bool inputsOk = true;
        for (int src : n.inputs) {
            if (src < 0 || static_cast<std::size_t>(src) >= i ||
                !results[static_cast<std::size_t>(src)].valid) {
                inputsOk = false;
                break;
            }
            upstream.push_back(results[static_cast<std::size_t>(src)].pose);
        }
        // 源节点没有 inputs，inputsOk 恒 true；汇合节点缺上游就跳过，
        // 不静默塞一份静止姿势（那会让「连线写错了」看起来像「动作没动」）。
        if (!inputsOk) continue;
        ctx.upstream = &upstream;
        AnimNodeResult r;
        const bool ok = n.impl->evaluate(ctx, st, r);
        results[i] = std::move(r);
        if (debug) {
            AnimGraphDebug::NodeTrace tr;
            tr.name = n.name;
            tr.kind = n.impl->kindName();
            tr.weight = results[i].weight;
            tr.valid = ok && results[i].valid;
            debug->nodes.push_back(std::move(tr));
        }
    }

    if (outputNode < 0 ||
        static_cast<std::size_t>(outputNode) >= results.size() ||
        !results[static_cast<std::size_t>(outputNode)].valid)
        return false;
    out = results[static_cast<std::size_t>(outputNode)];
    return true;
}

bool AnimGraph::load(const std::string& path, std::string& err) {
    std::ifstream f(path, std::ios::binary);
    if (!f) {
        err = "文件不存在或不可读: " + path;
        return false;
    }
    std::string text((std::istreambuf_iterator<char>(f)),
                     std::istreambuf_iterator<char>());
    if (!parseAnimGraphJson(text, *this, err)) {
        error = err;
        return false;
    }
    error.clear();
    return true;
}

bool AnimGraph::save(const std::string& path, std::string& err) const {
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    if (!f) { err = "无法写入: " + path; return false; }
    f << animGraphToJson(*this) << '\n';
    return static_cast<bool>(f);
}

// ---- JSON 解析 / 序列化 ----
bool parseAnimGraphJson(const std::string& text, AnimGraph& out,
                        std::string& err) {
    nlohmann::json j;
    try {
        j = nlohmann::json::parse(text);
    } catch (const std::exception& e) {
        err = std::string("JSON 解析失败: ") + e.what();
        return false;
    }
    if (!j.is_object()) { err = "根节点必须是对象"; return false; }
    if (j.value("version", 0) != 1) {
        err = "不支持的 version（只支持 1）";
        return false;
    }
    AnimGraph g;
    g.name = j.value("name", std::string());
    g.retargetProfilePath = j.value("retargetProfile", std::string());
    if (j.contains("parameters") && j["parameters"].is_array()) {
        for (const auto& p : j["parameters"]) {
            AnimGraph::ParamDefault d;
            d.name = p.value("name", std::string());
            d.type = p.value("type", std::string("float"));
            d.f = p.value("default", 0.0f);
            d.i = p.value("defaultInt", 0);
            d.b = p.value("defaultBool", false);
            if (p.contains("defaultVec2") && p["defaultVec2"].is_array() &&
                p["defaultVec2"].size() >= 2)
                d.v = glm::vec2(p["defaultVec2"][0].get<float>(),
                                p["defaultVec2"][1].get<float>());
            if (!d.name.empty()) g.paramDefaults.push_back(std::move(d));
        }
    }
    const auto& jn = j.value("nodes", nlohmann::json::array());
    if (!jn.is_array() || jn.empty()) {
        err = "缺少 nodes 数组";
        return false;
    }
    for (const auto& jd : jn) {
        AnimGraph::Node n;
        n.name = jd.value("name", std::string());
        n.x = jd.value("x", 0.0f);
        n.y = jd.value("y", 0.0f);
        if (jd.contains("inputs") && jd["inputs"].is_array())
            for (const auto& v : jd["inputs"])
                if (v.is_number_integer()) n.inputs.push_back(v.get<int>());
        n.impl = makeNode(jd, err);
        if (!n.impl) return false;
        if (n.name.empty()) { err = "节点缺 name"; return false; }
        // `stateMachine` 的端口顺序 = `states` 顺序（evaluate 里按 curState
        // 取 port）。以 states[].node 为唯一真值重建 inputs，免得资产里
        // 手写的 inputs 与状态表漂移 —— 这种错的症状是「切到 Air 状态
        // 却播着 Ground 的姿势」。
        if (n.impl->kindName() == std::string("stateMachine")) {
            const auto* sm = static_cast<const StateMachineNode*>(n.impl.get());
            n.inputs.clear();
            for (const auto& s : sm->states) n.inputs.push_back(s.node);
        }
        // 拓扑校验：输入下标必须小于自己 —— 数组序即拓扑序（文件头决定②）。
        for (int src : n.inputs)
            if (src < 0 || src >= static_cast<int>(g.nodes.size())) {
                err = n.name + " 的输入下标 " + std::to_string(src) +
                      " 越界或不是上游节点（nodes 必须按依赖顺序排列）";
                return false;
            }
        g.nodes.push_back(std::move(n));
    }
    // stateMachine 的 states[].node 也必须指向上游。
    for (std::size_t i = 0; i < g.nodes.size(); ++i) {
        if (g.nodes[i].impl->kindName() != std::string("stateMachine")) continue;
        const auto* sm = static_cast<const StateMachineNode*>(
            g.nodes[i].impl.get());
        for (const auto& s : sm->states)
            if (s.node >= static_cast<int>(i)) {
                err = g.nodes[i].name + " 的状态 " + s.name +
                      " 指向了非上游节点";
                return false;
            }
    }
    const std::string outputName = j.value("output", std::string());
    g.outputNode = outputName.empty() ? g.nodeCount() - 1
                                      : g.findNode(outputName);
    if (g.outputNode < 0) {
        err = "output 指向不存在的节点: " + outputName;
        return false;
    }
    g.error.clear();
    out = std::move(g);
    err.clear();
    return true;
}

std::string animGraphToJson(const AnimGraph& g) {
    nlohmann::json j;
    j["version"] = 1;
    j["name"] = g.name;
    if (!g.retargetProfilePath.empty())
        j["retargetProfile"] = g.retargetProfilePath;
    j["parameters"] = nlohmann::json::array();
    for (const auto& p : g.paramDefaults) {
        nlohmann::json o;
        o["name"] = p.name;
        o["type"] = p.type;
        if (p.type == "float") o["default"] = p.f;
        else if (p.type == "int") o["defaultInt"] = p.i;
        else if (p.type == "bool") o["defaultBool"] = p.b;
        else if (p.type == "vec2") o["defaultVec2"] = {p.v.x, p.v.y};
        j["parameters"].push_back(std::move(o));
    }
    j["nodes"] = nlohmann::json::array();
    for (const auto& n : g.nodes) j["nodes"].push_back(nodeToJson(n));
    if (g.outputNode >= 0 && g.outputNode < g.nodeCount())
        j["output"] = g.nodes[static_cast<std::size_t>(g.outputNode)].name;
    return j.dump(2);
}

AnimGraph AnimGraph::makeDefault() {
    // 把现有九段顺序的**骨架**表达成一张可编辑的图。它不是老场景的默认
    // 路径（老场景走九段，逐位不变），而是「新建图」的模板与迁移对照：
    //   sequence(底座) → constraint(约束) → rootMotion → output
    AnimGraph g;
    g.name = "DefaultAnimGraph";
    g.paramDefaults.push_back({"Time", "float", 0.0f, 0, false, {}});
    {
        AnimGraph::Node n;
        n.name = "Base";
        auto p = std::make_unique<SequencePlayerNode>();
        p->clip = "Idle";
        p->timeParam = "Time";
        n.impl = std::move(p);
        n.x = 40.0f; n.y = 80.0f;
        g.nodes.push_back(std::move(n));
    }
    {
        AnimGraph::Node n;
        n.name = "Constraints";
        n.inputs = {0};
        n.impl = std::make_unique<ConstraintNode>();
        n.x = 220.0f; n.y = 80.0f;
        g.nodes.push_back(std::move(n));
    }
    {
        AnimGraph::Node n;
        n.name = "Output";
        n.inputs = {1};
        n.impl = std::make_unique<OutputNode>();
        n.x = 400.0f; n.y = 80.0f;
        g.nodes.push_back(std::move(n));
    }
    g.outputNode = 2;
    return g;
}

} // namespace animation
