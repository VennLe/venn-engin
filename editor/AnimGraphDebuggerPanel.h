#pragma once
// ============================================================
// editor/AnimGraphDebuggerPanel —— P2 AnimGraph Debugger
//
// 设计文档 §1.1 给「调试与可观测」打 1 分时的原话：只有 Pose Mode 旋转
// gizmo + 日志，无节点权重、无姿势快照、无回放。P2 把求值器的输出端口做实
// 之后，这张面板是它的**唯一 GUI 出口**：
//
//   · 节点权重条形图：读 `AnimatorSystem::lastGraphDebug()`，与求值器
//     写进 `AnimNodeResult` 的是同一份数据，面板不另算权重；
//   · 姿势摘要 / 快照名：跨进程可比对的一个数；
//   · Rewind：从环形录制缓冲挑一帧，调 `replayRecordedFrame()` 真重跑
//     求值器，显示「重放摘要 == 录制摘要」是否成立；
//   · IK / warp 目标点：直接写当前实体的 vec3 图参数，不落盘。
//
// ⚠ 面板不拥有任何动画状态：`AnimatorSystem&` 是引用，关掉面板不会
//   销毁录制缓冲，也不会改播放头。
// ============================================================

#include <cstdint>

namespace animation { class AnimatorSystem; }

namespace editor {

class AnimGraphDebuggerPanel {
public:
    void setOpen(bool on) { m_open = on; }
    bool isOpen() const { return m_open; }

    // `entityId` = 当前选中实体；没有选中时传 0，面板只显示全局摘要。
    void draw(animation::AnimatorSystem& sys, std::uint32_t entityId);

private:
    bool m_open = false;
    bool m_wasOpen = false;
    bool m_capture = false;
    int m_rewindIndex = 0;
    float m_ikTarget[3] = {0.0f, 0.9f, 0.0f};
    std::uint64_t m_lastReplayDigest = 0;
    bool m_lastReplayOk = false;
    bool m_lastReplayMatch = false;
};

} // namespace editor
