#pragma once
// ============================================================
// animation/AnimGraphDebug —— P2 求值可观测性 + Rewind 回放
//
// 设计文档 §1.1 给「调试与可观测」打了 1 分：只有旋转 gizmo + 日志，
// 没有节点权重、没有姿势快照、没有回放。P1 已经在 `AnimGraph::evaluate`
// 留了 `AnimGraphDebug*` 输出端口但.release 下恒为 nullptr，且结构里只有
// 名字和权重。P2 把这条端口做实：
//
//   ① 节点权重 + 节点自定义读数（warp scale / IK 误差 / montage 进度）
//      来自**求值器本身**，不是面板另算一份 —— 判据「调试器读的权重与
//      求值器输出一致」由结构保证，不靠对拍。
//   ② 姿势摘要：FNV-1a(local TRS bytes)，一帧一个数，能跨进程比对。
//   ③ 姿势快照：poseSnapshot 节点按 trigger 命名捕获，面板可回看摘要。
//   ④ Rewind 录制：环形缓冲存参数 + 节点播放头 + 权重 + 摘要，按帧重放
//      evaluate 并比对摘要。
//
// ⚠ 老场景零新增：debug 指针为空时 `evaluate` 里只有一次 `if (debug)`，
//   和 P1 完全一样；recorder 只在 opt-in 的实体上创建。
// ============================================================

#include "animation/Pose.h"

#include <glm/glm.hpp>

#include <cstddef>
#include <cstdint>
#include <deque>
#include <string>
#include <utility>
#include <vector>

namespace animation {

struct ParamBlock;   // 定义在 AnimGraph.h；这里只收 const 引用

// ---- 每帧求值输出 ----
struct AnimGraphDebug {
    struct NodeTrace {
        std::string name;
        std::string kind;
        float weight = 0.0f;
        float detail = 0.0f;      // 节点自定义读数，语义看 kind
        std::string note;         // 短诊断（**不含空格**，便于日志正则）
        bool valid = false;
    };
    std::vector<NodeTrace> nodes;
    std::uint64_t poseDigest = 0;   // 终节点姿势摘要
    int poseJoints = 0;
    std::string snapshot;           // 本帧捕获的快照名，空 = 无
    int montages = 0;
    int warps = 0;
    int iks = 0;
};

// FNV-1a over translation / rotation / scale 的字节流。
// ⚠ 摘要不是哈希姿势的语义，只是「同一份字节 → 同一个数」；用于跨进程
//   比对 A/B 场景，不能当完整性校验。
std::uint64_t poseDigestOf(const Pose& p);

// ---- Rewind 帧 ----
// 节点播放头用 POD 存，避免把 `AnimNodeState`（定义在 AnimGraph.h）拖进
// 这个头造成循环包含。字段一一对应，转换在 AnimGraph.cpp 里做。
struct RewindNodeState {
    float time = 0.0f;
    float blendT = 1.0f;
    float blendDur = 0.15f;
    float montageTime = 0.0f;
    float montageBlend = 0.0f;
    float inertialElapsed = 0.0f;
    int curState = 0;
    int prevState = -1;
    int montageActive = 0;
    int inertialArmed = 0;
};

struct RewindFrame {
    std::uint64_t frame = 0;
    float dt = 0.0f;
    float hostTime = 0.0f;
    bool playing = true;
    std::vector<std::pair<std::string, float>> floats;
    std::vector<std::pair<std::string, int>> ints;
    std::vector<std::pair<std::string, bool>> bools;
    std::vector<std::pair<std::string, glm::vec2>> vec2s;
    std::vector<std::pair<std::string, glm::vec3>> vec3s;
    std::vector<std::string> triggers;
    std::vector<RewindNodeState> nodes;
    std::vector<AnimGraphDebug::NodeTrace> traces;
    std::uint64_t poseDigest = 0;
    std::string snapshot;
    bool exactReplay = true;   // 图里含带内部姿势状态的节点时置 false
};

// ---- 环形录制器（每实体一份，只在开调试时创建）----
class AnimGraphRecorder {
public:
    void configure(std::size_t capacity);
    void setEnabled(bool on);
    bool enabled() const { return m_enabled; }
    std::size_t capacity() const { return m_capacity; }
    // **有效帧数**，不是环形缓冲容量：写满之前两者不相等，面板与自检
    // 都该看到真正录了几帧。
    std::size_t size() const { return m_count; }
    void clear();

    void record(std::uint64_t frame, const ParamBlock& params, float dt,
                float hostTime, bool playing, const AnimGraphDebug& debug,
                const std::vector<RewindNodeState>& nodeStates,
                const Pose& pose, bool exactReplay);

    const std::vector<RewindFrame>& frames() const { return m_frames; }
    const RewindFrame* find(std::uint64_t frame) const;
    const RewindFrame* latest() const;
    std::uint64_t lastFrame() const;

private:
    // 用 vector + 头尾索引而不是 deque：面板要按帧号随机查、还要整体拷给
    // 日志，连续内存更省事。写满后覆盖最老一帧。
    std::vector<RewindFrame> m_frames;
    std::size_t m_capacity = 240;   // 60fps × 4s
    std::size_t m_head = 0;
    std::size_t m_count = 0;
    bool m_enabled = false;
};

// 回放时把帧里的参数灌回 ParamBlock（实现在 .cpp，那里 include AnimGraph.h）。
void fillParamBlock(const RewindFrame& f, ParamBlock& out);

// 日志/面板用的一行摘要：`nodes=3,Seq:1.000,Blend:0.400,...`
std::string debugTraceLine(const AnimGraphDebug& d);

} // namespace animation
