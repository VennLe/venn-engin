#include "rhi/DeviceLoss.h"

#include "core/CrashHandler.h"
#include "core/Logger.h"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>

namespace rhi {
namespace {

namespace fs = std::filesystem;

std::string eventDetail(const DeviceLossEvent& ev) {
    char buf[320] = {};
    std::snprintf(buf, sizeof(buf),
                  "stage=%s frame=%llu result=%d simulated=%d detail=%s",
                  ev.stage.c_str(),
                  static_cast<unsigned long long>(ev.frame), ev.result,
                  ev.simulated ? 1 : 0,
                  ev.detail.empty() ? "-" : ev.detail.c_str());
    return std::string(buf);
}

} // namespace

const char* deviceLossPhaseName(DeviceLossPhase p) {
    switch (p) {
        case DeviceLossPhase::None: return "none";
        case DeviceLossPhase::Detected: return "detected";
        case DeviceLossPhase::Isolated: return "isolated";
        case DeviceLossPhase::Reported: return "reported";
        case DeviceLossPhase::RestartRequested: return "restart_requested";
        case DeviceLossPhase::Recovered: return "recovered";
        case DeviceLossPhase::Unrecoverable: return "unrecoverable";
    }
    return "unknown";
}

DeviceLossController& DeviceLossController::get() {
    static DeviceLossController s;
    return s;
}

void DeviceLossController::setRecoveryCallback(
    std::function<bool(const DeviceLossEvent&)> fn) {
    m_recovery = std::move(fn);
}

void DeviceLossController::setReportDirForTest(const std::string& dir) {
    m_reportDirOverride = dir;
}

bool DeviceLossController::shouldSkipFrame() const {
    return m_lost && m_phase != DeviceLossPhase::Recovered;
}

bool DeviceLossController::beginLoss(const DeviceLossEvent& ev) {
    m_lost = true;
    m_phase = DeviceLossPhase::Detected;
    m_last = ev;
    ++m_stats.detections;
    m_stats.lastStage = ev.stage;
    m_stats.simulated = ev.simulated;

    // ① 隔离：从这一帧起 drawFrame 整帧跳过，不再往已死的 device 上提交。
    m_phase = DeviceLossPhase::Isolated;

    // ② 诊断：与崩溃报告同一格式，报告里带面包屑 / 版本 / 日志文件路径。
    if (!m_reportDirOverride.empty()) {
        core::CrashHandlerOptions o;
        o.appName = "DeviceLoss";
        o.reportDir = m_reportDirOverride;
        o.writeMinidump = false;
        core::installCrashHandler(o);
    }
    const std::string detail = eventDetail(ev);
    core::appendBreadcrumb(("deviceLost " + detail).c_str());
    m_reportPath = core::writeCrashReport("device_lost", nullptr,
                                          detail.c_str());
    m_phase = DeviceLossPhase::Reported;

    // ③ 可编排重启：写 marker，Launcher / CI / 宿主轮询到就重新拉起。
    if (core::requestRestart("device_lost")) {
        std::error_code ec;
        const std::string dir = m_reportDirOverride.empty()
                                   ? core::crashReportDir()
                                   : m_reportDirOverride;
        m_restartMarker = (fs::path(dir) / "restart.request").string();
    }
    m_phase = DeviceLossPhase::RestartRequested;
    m_reported = true;

    VK_LOG_ERROR("DEVICE-LOST stage=%s frame=%llu result=%d simulated=%d "
                 "report=%s restart=%d",
                 ev.stage.c_str(),
                 static_cast<unsigned long long>(ev.frame), ev.result,
                 ev.simulated ? 1 : 0,
                 m_reportPath.empty() ? "-" : m_reportPath.c_str(),
                 m_restartMarker.empty() ? 0 : 1);
    core::flushLogSinks();
    return true;
}

bool DeviceLossController::report(VkResult result, const char* stage,
                                  std::uint64_t frame, const char* detail) {
    if (result != VK_ERROR_DEVICE_LOST) return false;
    if (m_reported) {
        ++m_stats.detections;   // 同一轮里的连锁报告只计数，不重复落盘
        return true;
    }
    DeviceLossEvent ev;
    ev.result = static_cast<int>(result);
    ev.stage = stage ? stage : "?";
    ev.frame = frame;
    ev.detail = detail ? detail : "";
    return beginLoss(ev);
}

void DeviceLossController::simulate(const char* stage, std::uint64_t frame) {
    if (m_reported) {
        ++m_stats.detections;
        return;
    }
    DeviceLossEvent ev;
    ev.result = static_cast<int>(VK_ERROR_DEVICE_LOST);
    ev.stage = stage ? stage : "simulate";
    ev.frame = frame;
    ev.detail = "injected by MYVK_DEVICE_LOST_SIMULATE";
    ev.simulated = true;
    beginLoss(ev);
}

bool DeviceLossController::tryRecover() {
    if (!m_lost) return true;
    ++m_stats.recoverAttempts;
    if (m_recovery && m_recovery(m_last)) {
        ++m_stats.recoverSuccess;
        m_lost = false;
        m_reported = false;
        m_phase = DeviceLossPhase::Recovered;
        VK_LOG_INFO("DEVICE-LOST recovered=1 phase=recovered");
        return true;
    }
    m_phase = DeviceLossPhase::Unrecoverable;
    VK_LOG_ERROR("DEVICE-LOST recovered=0 action=ordered-shutdown "
                 "hint=restart_marker");
    core::flushLogSinks();
    return false;
}

DeviceLossStats DeviceLossController::snapshot() const {
    DeviceLossStats s = m_stats;
    s.lost = m_lost;
    s.phase = deviceLossPhaseName(m_phase);
    s.lastStage = m_last.stage;
    s.reportPath = m_reportPath;
    s.restartMarker = m_restartMarker;
    s.simulated = m_last.simulated;
    return s;
}

void DeviceLossController::resetForTest() {
    m_lost = false;
    m_phase = DeviceLossPhase::None;
    m_last = DeviceLossEvent{};
    m_stats = DeviceLossStats{};
    m_stats.phase = "none";
    m_reportPath.clear();
    m_restartMarker.clear();
    m_reported = false;
    m_recovery = nullptr;
}

// ---------------------------------------------------------------- 自检

int runDeviceLossSelfTest() {
    int pass = 0, fail = 0;
    auto check = [&](const char* name, bool ok, const std::string& detail = "") {
        std::printf("DLOSS-CHECK %s %s %s\n", ok ? "PASS" : "FAIL", name,
                    detail.c_str());
        ok ? ++pass : ++fail;
    };

    auto& d = DeviceLossController::get();
    std::error_code ec;
    const fs::path dir = fs::temp_directory_path() / "venn_deviceloss_selftest";
    fs::remove_all(dir, ec);
    d.resetForTest();
    d.setReportDirForTest(dir.string());

    check("initial_none", !d.lost() && d.phase() == DeviceLossPhase::None);
    check("ignore_success_result",
          !d.report(VK_SUCCESS, "submit", 1) && !d.lost());
    check("ignore_out_of_date",
          !d.report(VK_ERROR_OUT_OF_DATE_KHR, "acquire", 1) && !d.lost());

    check("detect_device_lost",
          d.report(VK_ERROR_DEVICE_LOST, "submit", 42, "probe"), "");
    check("state_isolated_or_later", d.lost() && d.shouldSkipFrame());
    auto s = d.snapshot();
    check("stats_detection", s.detections == 1 && s.lastStage == "submit",
          std::to_string(s.detections));
    check("phase_restart_requested",
          s.phase == "restart_requested", s.phase);
    check("diag_report_written",
          !s.reportPath.empty() && fs::exists(s.reportPath, ec),
          s.reportPath);
    check("restart_marker_written",
          !s.restartMarker.empty() && fs::exists(s.restartMarker, ec));
    {
        std::ifstream in(s.reportPath, std::ios::binary);
        const std::string text((std::istreambuf_iterator<char>(in)),
                               std::istreambuf_iterator<char>());
        check("diag_reason_in_report",
              text.find("device_lost") != std::string::npos);
        check("diag_stage_in_report",
              text.find("stage=submit") != std::string::npos);
    }

    const std::string firstReport = s.reportPath;
    check("repeat_is_idempotent",
          d.report(VK_ERROR_DEVICE_LOST, "present", 43));
    s = d.snapshot();
    check("repeat_counts_only",
          s.detections == 2 && s.reportPath == firstReport,
          std::to_string(s.detections));

    // 没有恢复回调 = 明确失败 → 主循环有序停机（不是假装恢复）
    check("recover_without_callback_fails", !d.tryRecover());
    s = d.snapshot();
    check("phase_unrecoverable", s.phase == "unrecoverable", s.phase);
    check("attempts_counted", s.recoverAttempts == 1);

    // 注入一个成功的恢复回调：状态机必须真的清干净
    d.resetForTest();
    d.setReportDirForTest(dir.string());
    d.setRecoveryCallback([](const DeviceLossEvent& ev) {
        return ev.stage == "simulate";
    });
    d.simulate("simulate", 7);
    s = d.snapshot();
    check("simulate_marks_event", s.simulated && s.lastStage == "simulate");
    check("recover_with_callback", d.tryRecover());
    s = d.snapshot();
    check("recover_clears_lost", !s.lost && !d.shouldSkipFrame());
    check("recover_counted", s.recoverSuccess == 1);
    check("phase_recovered", s.phase == "recovered", s.phase);

    // 恢复失败的路径（回调返回 false）
    d.resetForTest();
    d.setReportDirForTest(dir.string());
    d.setRecoveryCallback([](const DeviceLossEvent&) { return false; });
    d.simulate("simulate", 8);
    check("callback_false_keeps_lost", !d.tryRecover() && d.lost());

    d.resetForTest();
    d.setReportDirForTest("");
    check("reset_clears_all", !d.lost() && d.snapshot().detections == 0);

    // 把 CrashHandler 全局目录恢复成默认值，别让自检污染后续进程内报告。
    core::installCrashHandler(core::CrashHandlerOptions{});
    core::uninstallCrashHandler();
    fs::remove_all(dir, ec);
    std::printf("DLOSS-TOTAL pass=%d fail=%d\n", pass, fail);
    return fail;
}

} // namespace rhi
