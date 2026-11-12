#pragma once
// ============================================================
// rhi/DeviceLoss —— VK_ERROR_DEVICE_LOST 的检测 / 隔离 / 诊断 / 可编排重启
//
// 审计 §4 P1 原话：「recreateSwapchain() 只处理 OUT_OF_DATE / SUBOPTIMAL；
// DEVICE_LOST 全是事故注释」。确实：`Renderer.cpp` 里 6 处 DEVICE_LOST
// 全部是「当年踩过坑」的注释，代码路径上它只会变成
// `throw std::runtime_error("vkQueueSubmit failed")` —— 而 outer catch
// 打一行 Fatal 就退出，**不写现场、不告诉 AI、不阻止下一帧继续提交**。
//
// ------------------------------------------------------------
// Vulkan 语义先说清楚（决定本模块能做什么、不能做什么）
// ------------------------------------------------------------
// `VK_ERROR_DEVICE_LOST` 之后，同一个 VkDevice 上的所有对象都不可再用；
// 唯一合法的"恢复"是销毁 VkDevice 并重建**全部** GPU 资源。本工程的
// `Renderer::init()` 会创建 swapchain / descriptor / 上百条管线 / 贴图，
// 且 AssetManager 持有 textureContext() 的引用、48 个面板持有 Renderer
// 引用 —— 进程内热重建会让这些引用集体悬空，比崩溃更难查。
// 所以 P1 落地的是**成熟引擎在设备丢失时的标准做法**：
//
//   检测 → 立即隔离（停止后续提交） → 落诊断 + minidump 上下文 →
//   写 restart.request → 有序停机 → 由 Launcher / CI / 宿主重新拉起进程
//
// 这不是"假装恢复"：每一步都有真实副作用和日志锚点，且可用
// `MYVK_DEVICE_LOST_SIMULATE=<frame>` 在真进程里端到端验证。
// 进程内热重建列为后续阶段（需要资源层可重入），见交付文档 §6。
// ============================================================

#include "rhi/VulkanCommon.h"

#include <cstdint>
#include <functional>
#include <string>

namespace rhi {

enum class DeviceLossPhase {
    None = 0,
    Detected,
    Isolated,
    Reported,
    RestartRequested,
    Recovered,
    Unrecoverable,
};

const char* deviceLossPhaseName(DeviceLossPhase p);

struct DeviceLossEvent {
    int result = 0;
    std::string stage;      // acquire / submit / present / simulate
    std::uint64_t frame = 0;
    std::string detail;
    bool simulated = false;
};

struct DeviceLossStats {
    bool lost = false;
    int detections = 0;
    int recoverAttempts = 0;
    int recoverSuccess = 0;
    std::string phase = "none";
    std::string lastStage;
    std::string reportPath;
    std::string restartMarker;
    bool simulated = false;
};

class DeviceLossController {
public:
    static DeviceLossController& get();

    // 在一个 Vulkan 调用点上报告结果。**只有 DEVICE_LOST 才进状态机**；
    // 返回 true = 调用方必须立刻停止本帧后续 GPU 工作。
    bool report(VkResult result, const char* stage, std::uint64_t frame,
                const char* detail = "");

    // 测试 / 演示注入：等价于一次真实 DEVICE_LOST，但 event.simulated=true。
    void simulate(const char* stage, std::uint64_t frame);

    bool lost() const { return m_lost; }
    // drawFrame 开头问一句：true 就整帧跳过，避免连锁的验证层刷屏。
    bool shouldSkipFrame() const;

    // 帧末调：有宿主注入的恢复回调就试一次；没有就返回 false，
    // 主循环据此有序停机（不是 abort，不丢日志）。
    bool tryRecover();
    void setRecoveryCallback(std::function<bool(const DeviceLossEvent&)> fn);

    DeviceLossStats snapshot() const;
    const DeviceLossEvent& lastEvent() const { return m_last; }
    DeviceLossPhase phase() const { return m_phase; }

    // 只给自检用：清空全部状态（不删磁盘报告）。
    void resetForTest();
    void setReportDirForTest(const std::string& dir);

private:
    DeviceLossController() = default;
    DeviceLossController(const DeviceLossController&) = delete;
    DeviceLossController& operator=(const DeviceLossController&) = delete;

    bool beginLoss(const DeviceLossEvent& ev);

    bool m_lost = false;
    DeviceLossPhase m_phase = DeviceLossPhase::None;
    DeviceLossEvent m_last;
    DeviceLossStats m_stats;
    std::string m_reportPath;
    std::string m_restartMarker;
    bool m_reported = false;
    std::string m_reportDirOverride;
    std::function<bool(const DeviceLossEvent&)> m_recovery;
};

inline DeviceLossController& deviceLoss() {
    return DeviceLossController::get();
}

// ---- 纯 CPU 自检 ----
// 输出 `DLOSS-CHECK PASS/FAIL` 与 `DLOSS-TOTAL pass=N fail=0`。
// 不建 VkDevice、不触发真故障，用 report(VK_ERROR_DEVICE_LOST, …) 走
// 与真故障完全相同的状态机分支。
int runDeviceLossSelfTest();

} // namespace rhi
