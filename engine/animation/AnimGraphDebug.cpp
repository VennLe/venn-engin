// animation/AnimGraphDebug.cpp —— P2 可观测性与 Rewind 录制实现。

#include "animation/AnimGraphDebug.h"
#include "animation/AnimGraph.h"   // ParamBlock（本头刻意只前向声明）

#include <algorithm>
#include <cstring>
#include <cstdio>

namespace animation {

namespace {
constexpr std::uint64_t kFnvOffset = 14695981039346656037ULL;
constexpr std::uint64_t kFnvPrime = 1099511628211ULL;

void hashBytes(std::uint64_t& h, const void* p, std::size_t n) {
    const auto* b = static_cast<const unsigned char*>(p);
    for (std::size_t i = 0; i < n; ++i) {
        h ^= static_cast<std::uint64_t>(b[i]);
        h *= kFnvPrime;
    }
}
} // namespace

std::uint64_t poseDigestOf(const Pose& p) {
    std::uint64_t h = kFnvOffset;
    // 先混进骨数：空姿势与「全零但长度不同」不能撞。
    const int n = p.count();
    hashBytes(h, &n, sizeof(n));
    for (const auto& v : p.translation)
        hashBytes(h, &v, sizeof(v));
    for (const auto& v : p.rotation)
        hashBytes(h, &v, sizeof(v));
    for (const auto& v : p.scale)
        hashBytes(h, &v, sizeof(v));
    return h;
}

void AnimGraphRecorder::configure(std::size_t capacity) {
    m_capacity = std::max<std::size_t>(1, capacity);
    m_frames.assign(m_capacity, RewindFrame{});
    m_head = 0;
    m_count = 0;
}

void AnimGraphRecorder::setEnabled(bool on) {
    m_enabled = on;
    if (on && m_frames.empty()) configure(m_capacity);
}

void AnimGraphRecorder::clear() {
    m_head = 0;
    m_count = 0;
    m_enabled = false;
}

void AnimGraphRecorder::record(std::uint64_t frame, const ParamBlock& params,
                               float dt, float hostTime, bool playing,
                               const AnimGraphDebug& debug,
                               const std::vector<RewindNodeState>& nodeStates,
                               const Pose& pose, bool exactReplay) {
    if (!m_enabled) return;
    if (m_frames.empty()) configure(m_capacity);

    RewindFrame f;
    f.frame = frame;
    f.dt = dt;
    f.hostTime = hostTime;
    f.playing = playing;
    for (const auto& kv : params.floats) f.floats.push_back(kv);
    for (const auto& kv : params.ints) f.ints.push_back(kv);
    for (const auto& kv : params.bools) f.bools.push_back(kv);
    for (const auto& kv : params.vec2s) f.vec2s.push_back(kv);
    for (const auto& kv : params.vec3s) f.vec3s.push_back(kv);
    for (const auto& s : params.triggers) f.triggers.push_back(s);
    f.nodes = nodeStates;
    f.traces = debug.nodes;
    f.poseDigest = debug.poseDigest ? debug.poseDigest : poseDigestOf(pose);
    f.snapshot = debug.snapshot;
    f.exactReplay = exactReplay;

    m_frames[m_head] = std::move(f);
    m_head = (m_head + 1) % m_capacity;
    m_count = std::min(m_count + 1, m_capacity);
}

const RewindFrame* AnimGraphRecorder::find(std::uint64_t frame) const {
    if (m_count == 0) return nullptr;
    const std::size_t start =
        (m_head + m_capacity - m_count) % m_capacity;
    for (std::size_t k = 0; k < m_count; ++k) {
        const RewindFrame& f = m_frames[(start + k) % m_capacity];
        if (f.frame == frame) return &f;
    }
    return nullptr;
}

const RewindFrame* AnimGraphRecorder::latest() const {
    if (m_count == 0) return nullptr;
    return &m_frames[(m_head + m_capacity - 1) % m_capacity];
}

std::uint64_t AnimGraphRecorder::lastFrame() const {
    const RewindFrame* f = latest();
    return f ? f->frame : 0;
}

void fillParamBlock(const RewindFrame& f, ParamBlock& out) {
    out.floats.clear();
    out.ints.clear();
    out.bools.clear();
    out.vec2s.clear();
    out.vec3s.clear();
    out.triggers.clear();
    for (const auto& kv : f.floats) out.floats[kv.first] = kv.second;
    for (const auto& kv : f.ints) out.ints[kv.first] = kv.second;
    for (const auto& kv : f.bools) out.bools[kv.first] = kv.second;
    for (const auto& kv : f.vec2s) out.vec2s[kv.first] = kv.second;
    for (const auto& kv : f.vec3s) out.vec3s[kv.first] = kv.second;
    for (const auto& s : f.triggers) out.triggers.insert(s);
}

std::string debugTraceLine(const AnimGraphDebug& d) {
    std::string s;
    char buf[96];
    for (const auto& n : d.nodes) {
        if (!s.empty()) s += ',';
        std::snprintf(buf, sizeof(buf), "%s:%.3f", n.name.c_str(), n.weight);
        s += buf;
    }
    if (s.empty()) s = "(none)";
    return s;
}

} // namespace animation
