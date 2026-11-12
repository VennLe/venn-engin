#pragma once
// ============================================================
// core/CrashHandler —— 顶层异常兜底 / minidump / 崩溃报告 / 面包屑
//
// 审计报告 §4 P1 的原话：`SetUnhandledExceptionFilter` 唯一命中在
// `LuaSelfTest.cpp:270`（那是测试桩），`MiniDumpWriteDump` 全库零命中。
// 也就是说：引擎崩溃时用户只看到进程消失，**没有 dmp、没有现场、
// 没有最后几十行日志**。这不是"高级功能"，是成熟引擎的准入门槛。
//
// ------------------------------------------------------------
// 四条设计纪律
// ------------------------------------------------------------
// ① **崩溃处理器里不许用可能再崩的东西**。SEH filter 跑在堆可能已损坏
//    的上下文：不 new std::string 大对象、不调 VK_LOG_*（它会走 mutex +
//    sink + 格式化）、不调 Lua / ImGui。只做：写文件（fopen/fwrite）、
//    MiniDumpWriteDump、flushLogSinks、fprintf(stderr)。
//    所以面包屑用**固定大小 POD 环形缓冲 + 预格式化 char 数组**。
// ② **异常 / terminate / assert 三条路都进同一份报告格式**，排查时不用
//    猜这次是哪种死法。报告名统一 `crash_<app>_<pid>_<time>.json`。
// ③ **不接管别人的过滤器**。`install()` 记下前一个 SEH filter 与
//    terminate_handler，`uninstall()` 还原；链式调用前一个过滤器，
//    免得把 CRT / 启动器装的那个吃掉。
// ④ **默认零副作用**。`installCrashHandler()` 必须在 main 里显式调；
//    纯 CPU 自检只测「报告生成 + 面包屑序列化 + 轮转清理」，绝不真崩。
//
// 报告字段（UTF-8 JSON，手写转义，不依赖 nlohmann —— 崩溃路径要少依赖）：
//   schema / app / version / pid / time / reason / exceptionCode /
//   extra / breadcrumbs[] / logFile / crashReportsDir
// ============================================================

#include <cstddef>
#include <string>
#include <vector>

namespace core {

constexpr int kCrashBreadcrumbCount = 32;
constexpr std::size_t kCrashBreadcrumbBytes = 192;

struct CrashHandlerOptions {
    std::string appName = "Venn";          // 报告文件名前缀
    std::string reportDir;                 // 空 = <cwd>/crash_reports
    bool writeMinidump = true;             // Windows 且能加载 dbghelp 时生效
    int keepReports = 20;                  // 只留最近 N 份（含 .dmp）
};

// 安装 / 卸载。重复 install 是幂等的（先 uninstall）。
void installCrashHandler(const CrashHandlerOptions& opt = {});
void uninstallCrashHandler();
bool crashHandlerInstalled();
const CrashHandlerOptions& crashHandlerOptions();

// ---- 面包屑 ----
// 记录「崩溃前最后做了什么」：`phase=play frame=1234` 这类。
// 线程安全（自旋锁，不用 std::mutex —— 见纪律①）。
void appendBreadcrumb(const char* text);
void setCrashContext(const char* key, const char* value);
// 快照（给自检 / `diagnose.lastErrors` 用），按时间从旧到新。
std::vector<std::string> crashBreadcrumbs();

// ---- 报告 ----
// 写一份 JSON 报告并返回其绝对路径；失败返回空串。
// `exceptionInfo` 在 Windows 上传 `EXCEPTION_POINTERS*`，其它平台传 nullptr。
// 自检直接调它（传 nullptr），所以**不需要真的崩溃**就能验证格式。
std::string writeCrashReport(const char* reason, const void* exceptionInfo,
                             const char* extra);
std::size_t pruneCrashReports(int keep);
std::string crashReportDir();

// ---- 可编排重启 ----
// 写 `<reportDir>/restart.request`（内容为 reason）。宿主 / Launcher /
// CI 轮询到就重新拉起进程。返回是否写成功。
bool requestRestart(const char* reason);

// ---- 断言 ----
// 定义在 CrashHandler.cpp；声明在 Logger.h（避免循环包含）。
// 返回 true 表示「已记录」；调用方据此决定降级还是终止。
// `core::reportAssertionFailure` 的声明见 Logger.h。

// ---- 纯 CPU 自检 ----
// 输出 `CRASH-CHECK PASS/FAIL ...` 与 `CRASH-TOTAL pass=N fail=0`。
// 不安装 SEH、不触发异常、不产生 minidump；只验证报告格式 / 面包屑 /
// 轮转清理 / 重启标记。可安全放进 CTest。
int runCrashHandlerSelfTest();

} // namespace core
