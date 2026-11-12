#include "core/CrashHandler.h"

#include "core/Logger.h"
#include "core/Version.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <system_error>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <dbghelp.h>
#endif

namespace core {
namespace {

namespace fs = std::filesystem;

// ---------------------------------------------------------------- 状态
// ⚠ 全部是 POD / 原子量：SEH filter 跑在堆可能已损坏的上下文里，
//    不能在这里构造 std::string 或拿 std::mutex。
struct Breadcrumb {
    char text[kCrashBreadcrumbBytes] = {};
};

Breadcrumb g_breadcrumbs[kCrashBreadcrumbCount] = {};
std::atomic<int> g_bcHead{0};
std::atomic<int> g_bcCount{0};
std::atomic_flag g_bcLock = ATOMIC_FLAG_INIT;
std::atomic<bool> g_inHandler{false};
std::atomic<bool> g_installed{false};
CrashHandlerOptions g_options;
std::string g_reportDir;

#ifdef _WIN32
LPTOP_LEVEL_EXCEPTION_FILTER g_prevFilter = nullptr;
using MiniDumpFn = BOOL(WINAPI*)(HANDLE, DWORD, HANDLE, MINIDUMP_TYPE,
                                 PMINIDUMP_EXCEPTION_INFORMATION,
                                 PMINIDUMP_USER_STREAM_INFORMATION,
                                 PMINIDUMP_CALLBACK_INFORMATION);
#endif
std::terminate_handler g_prevTerminate = nullptr;

struct SpinGuard {
    SpinGuard() {
        while (g_bcLock.test_and_set(std::memory_order_acquire)) {}
    }
    ~SpinGuard() { g_bcLock.clear(std::memory_order_release); }
};

void rawCopy(char* dst, std::size_t cap, const char* src) {
    if (!src) src = "";
    std::size_t i = 0;
    for (; i + 1 < cap && src[i]; ++i) dst[i] = src[i];
    dst[i] = '\0';
}

void pushBreadcrumbRaw(const char* text) {
    SpinGuard guard;
    const int slot = g_bcHead.fetch_add(1, std::memory_order_relaxed) %
                     kCrashBreadcrumbCount;
    rawCopy(g_breadcrumbs[slot].text, kCrashBreadcrumbBytes, text);
    const int n = g_bcCount.load(std::memory_order_relaxed);
    if (n < kCrashBreadcrumbCount)
        g_bcCount.store(n + 1, std::memory_order_relaxed);
}

void formatBreadcrumb(char* out, std::size_t cap, const char* key,
                      const char* value) {
    // 不用 snprintf 拼接 std::string，固定缓冲足够（192B）。
    std::snprintf(out, cap, "%s=%s", key ? key : "?",
                  value ? value : "");
}

// ---------------------------------------------------------------- JSON 流式写
// 崩溃路径里逐字符 fputc，不拼整份字符串 —— 见文件头纪律①。
void jsonString(std::FILE* f, const char* s) {
    if (!f) return;
    std::fputc('"', f);
    for (const unsigned char* p = reinterpret_cast<const unsigned char*>(s ? s : "");
         *p; ++p) {
        switch (*p) {
            case '"':  std::fputs("\\\"", f); break;
            case '\\': std::fputs("\\\\", f); break;
            case '\n': std::fputs("\\n", f); break;
            case '\r': std::fputs("\\r", f); break;
            case '\t': std::fputs("\\t", f); break;
            default:
                if (*p < 0x20) std::fprintf(f, "\\u%04x", *p);
                else std::fputc(static_cast<int>(*p), f);
        }
    }
    std::fputc('"', f);
}

void jsonKey(std::FILE* f, const char* key, const char* value) {
    if (!f) return;
    jsonString(f, key);
    std::fputc(':', f);
    jsonString(f, value);
    std::fputc(',', f);
}

std::string timestampTag() {
    const std::time_t now = std::time(nullptr);
    std::tm tm{};
#ifdef _WIN32
    localtime_s(&tm, &now);
#else
    localtime_r(&now, &tm);
#endif
    char buf[32] = {};
    std::strftime(buf, sizeof(buf), "%Y%m%d_%H%M%S", &tm);
    return std::string(buf);
}

std::string isoTime() {
    const std::time_t now = std::time(nullptr);
    std::tm tm{};
#ifdef _WIN32
    gmtime_s(&tm, &now);
#else
    gmtime_r(&now, &tm);
#endif
    char buf[40] = {};
    std::strftime(buf, sizeof(buf), "%Y-%m-%dT%H:%M:%SZ", &tm);
    return std::string(buf);
}

unsigned long processId() {
#ifdef _WIN32
    return static_cast<unsigned long>(GetCurrentProcessId());
#else
    return 0;
#endif
}

std::string exceptionCodeText(const void* exceptionInfo, char* out,
                              std::size_t cap) {
    std::snprintf(out, cap, "none");
#ifdef _WIN32
    if (exceptionInfo) {
        const auto* ep = static_cast<const EXCEPTION_POINTERS*>(exceptionInfo);
        if (ep->ExceptionRecord) {
            std::snprintf(out, cap, "0x%08lx",
                          static_cast<unsigned long>(
                              ep->ExceptionRecord->ExceptionCode));
        }
    }
#else
    (void)exceptionInfo;
#endif
    return std::string(out);
}

#ifdef _WIN32
// dbghelp 用 LoadLibrary 动态取，避免「链了库但运行机上没有 dbghelp.dll」
// 直接让进程起不来（静态链接时 DLL 是启动期依赖）。
void writeMinidump(const std::string& jsonPath, const void* exceptionInfo) {
    const std::string dmp = jsonPath.substr(0, jsonPath.size() - 5) + ".dmp";
    HMODULE mod = ::LoadLibraryA("dbghelp.dll");
    if (!mod) return;
    auto fn = reinterpret_cast<MiniDumpFn>(
        reinterpret_cast<void*>(::GetProcAddress(mod, "MiniDumpWriteDump")));
    if (!fn) {
        ::FreeLibrary(mod);
        return;
    }
    HANDLE h = ::CreateFileA(dmp.c_str(), GENERIC_WRITE, 0, nullptr,
                             CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h != INVALID_HANDLE_VALUE) {
        MINIDUMP_EXCEPTION_INFORMATION mei{};
        mei.ThreadId = ::GetCurrentThreadId();
        mei.ExceptionPointers = const_cast<PEXCEPTION_POINTERS>(
            static_cast<const EXCEPTION_POINTERS*>(exceptionInfo));
        mei.ClientPointers = FALSE;
        const MINIDUMP_TYPE type = static_cast<MINIDUMP_TYPE>(
            MiniDumpWithDataSegs | MiniDumpWithHandleData |
            MiniDumpWithThreadInfo | MiniDumpWithUnloadedModules);
        fn(::GetCurrentProcess(), ::GetCurrentProcessId(), h, type,
           exceptionInfo ? &mei : nullptr, nullptr, nullptr);
        ::CloseHandle(h);
    }
    ::FreeLibrary(mod);
}
#endif

void terminateTrampoline() {
    if (!g_inHandler.exchange(true)) {
        writeCrashReport("std::terminate", nullptr,
                         "uncaught C++ exception or terminate() called");
        flushLogSinks();
        g_inHandler.store(false);
    }
    // 还原后 abort，避免 terminate handler 自己被再次触发形成死循环。
    if (g_prevTerminate) g_prevTerminate();
    std::abort();
}

#ifdef _WIN32
LONG WINAPI sehTrampoline(EXCEPTION_POINTERS* ep) {
    if (!g_inHandler.exchange(true)) {
        char code[64] = {};
        unsigned long c = ep && ep->ExceptionRecord
                              ? ep->ExceptionRecord->ExceptionCode : 0;
        std::snprintf(code, sizeof(code), "0x%08lx", c);
        // minidump 与 JSON 报告同名（只有后缀不同），由 writeCrashReport
        // 内部统一命名 —— 排查时两份文件一眼能配成对。
        writeCrashReport("unhandled SEH exception", ep, code);
        flushLogSinks();
        g_inHandler.store(false);
    }
    if (g_prevFilter) return g_prevFilter(ep);
    return EXCEPTION_EXECUTE_HANDLER;
}
#endif

} // namespace

// ---------------------------------------------------------------- 公共 API

std::string crashReportDir() { return g_reportDir; }

const CrashHandlerOptions& crashHandlerOptions() { return g_options; }

bool crashHandlerInstalled() {
    return g_installed.load(std::memory_order_acquire);
}

void appendBreadcrumb(const char* text) { pushBreadcrumbRaw(text); }

void setCrashContext(const char* key, const char* value) {
    char buf[kCrashBreadcrumbBytes] = {};
    formatBreadcrumb(buf, sizeof(buf), key, value);
    pushBreadcrumbRaw(buf);
}

std::vector<std::string> crashBreadcrumbs() {
    SpinGuard guard;
    std::vector<std::string> out;
    const int n = g_bcCount.load(std::memory_order_relaxed);
    const int head = g_bcHead.load(std::memory_order_relaxed);
    const int start = n < kCrashBreadcrumbCount
                          ? 0
                          : (head % kCrashBreadcrumbCount);
    for (int i = 0; i < n; ++i) {
        const int slot = (start + i) % kCrashBreadcrumbCount;
        out.emplace_back(g_breadcrumbs[slot].text);
    }
    return out;
}

std::string writeCrashReport(const char* reason, const void* exceptionInfo,
                             const char* extra) {
    std::error_code ec;
    if (g_reportDir.empty()) g_reportDir = "./crash_reports";
    fs::create_directories(g_reportDir, ec);
    if (ec) return {};

    static std::atomic<unsigned> seq{0};
    const std::string name =
        "crash_" + (g_options.appName.empty() ? std::string("Venn")
                                              : g_options.appName) +
        "_" + std::to_string(processId()) + "_" + timestampTag() + "_" +
        std::to_string(seq.fetch_add(1)) + ".json";
    const std::string path = (fs::path(g_reportDir) / name).string();

    std::FILE* f = nullptr;
#if defined(_MSC_VER)
    fopen_s(&f, path.c_str(), "wb");
#else
    f = std::fopen(path.c_str(), "wb");
#endif
    if (!f) return {};

    char code[64] = {};
    const std::string codeText = exceptionCodeText(exceptionInfo, code,
                                                   sizeof(code));
    const std::string now = isoTime();
    const std::string pid = std::to_string(processId());

    std::fputs("{", f);
    jsonKey(f, "schema", "venn.crash/1");
    jsonKey(f, "app", g_options.appName.c_str());
    jsonKey(f, "version", kVennVersion);
    jsonKey(f, "pid", pid.c_str());
    jsonKey(f, "time", now.c_str());
    jsonKey(f, "reason", reason ? reason : "unknown");
    jsonKey(f, "exceptionCode", codeText.c_str());
    jsonKey(f, "extra", extra ? extra : "");
    std::fputs("\"breadcrumbs\":[", f);
    {
        SpinGuard guard;
        const int n = g_bcCount.load(std::memory_order_relaxed);
        const int head = g_bcHead.load(std::memory_order_relaxed);
        const int start = n < kCrashBreadcrumbCount
                              ? 0 : (head % kCrashBreadcrumbCount);
        for (int i = 0; i < n; ++i) {
            if (i) std::fputc(',', f);
            const int slot = (start + i) % kCrashBreadcrumbCount;
            jsonString(f, g_breadcrumbs[slot].text);
        }
    }
    std::fputs("],", f);
#ifdef _WIN32
    // 先把 JSON 落盘，再按同一路径写 .dmp —— 即使 dbghelp 不可用，
    // 报告本身也已经在了（这正是不静态依赖 dbghelp 的理由）。
    std::fflush(f);
    if (g_options.writeMinidump && exceptionInfo)
        writeMinidump(path, exceptionInfo);
#endif
    jsonKey(f, "logFile", logFile().path.c_str());
    jsonKey(f, "reportDir", g_reportDir.c_str());
    jsonKey(f, "minidumpEnabled", g_options.writeMinidump ? "true" : "false");
    std::fputs("\"ok\":true}", f);
    std::fflush(f);
    std::fclose(f);
    return path;
}

std::size_t pruneCrashReports(int keep) {
    if (keep < 0) return 0;
    std::error_code ec;
    if (g_reportDir.empty() || !fs::exists(g_reportDir, ec)) return 0;
    struct Entry {
        std::string path;
        fs::file_time_type time;
    };
    std::vector<Entry> files;
    for (const auto& it : fs::directory_iterator(g_reportDir, ec)) {
        if (ec) break;
        if (!it.is_regular_file()) continue;
        const std::string ext = it.path().extension().string();
        if (ext != ".json" && ext != ".dmp") continue;
        Entry e;
        e.path = it.path().string();
        e.time = it.last_write_time(ec);
        files.push_back(std::move(e));
    }
    if (files.size() <= static_cast<std::size_t>(keep)) return 0;
    std::sort(files.begin(), files.end(),
              [](const Entry& a, const Entry& b) { return a.time > b.time; });
    std::size_t removed = 0;
    for (std::size_t i = static_cast<std::size_t>(keep); i < files.size(); ++i) {
        fs::remove(files[i].path, ec);
        if (!ec) ++removed;
    }
    return removed;
}

bool requestRestart(const char* reason) {
    std::error_code ec;
    if (g_reportDir.empty()) g_reportDir = "./crash_reports";
    fs::create_directories(g_reportDir, ec);
    if (ec) return false;
    const fs::path p = fs::path(g_reportDir) / "restart.request";
    std::ofstream out(p, std::ios::binary | std::ios::trunc);
    if (!out) return false;
    out << (reason ? reason : "unspecified") << "\n";
    return out.good();
}

void installCrashHandler(const CrashHandlerOptions& opt) {
    if (g_installed.load(std::memory_order_acquire)) uninstallCrashHandler();
    g_options = opt;
    g_reportDir = opt.reportDir.empty() ? "./crash_reports" : opt.reportDir;
    {
        std::error_code ec;
        fs::create_directories(g_reportDir, ec);
    }
    g_prevTerminate = std::set_terminate(&terminateTrampoline);
#ifdef _WIN32
    g_prevFilter = SetUnhandledExceptionFilter(&sehTrampoline);
#endif
    g_installed.store(true, std::memory_order_release);
    // 面包屑第一条：谁装的、版本多少。排查时一眼看出报告来自哪个构建。
    char bc[kCrashBreadcrumbBytes] = {};
    std::snprintf(bc, sizeof(bc), "crashHandler=installed version=%s",
                  kVennVersion);
    appendBreadcrumb(bc);
}

void uninstallCrashHandler() {
    if (!g_installed.load(std::memory_order_acquire)) return;
    if (g_prevTerminate) std::set_terminate(g_prevTerminate);
    g_prevTerminate = nullptr;
#ifdef _WIN32
    if (g_prevFilter) SetUnhandledExceptionFilter(g_prevFilter);
    g_prevFilter = nullptr;
#endif
    g_installed.store(false, std::memory_order_release);
}

bool reportAssertionFailure(const char* file, int line, const char* expr,
                            const char* msg) {
    VK_LOG_ERROR("ASSERT failed %s:%d expr=%s msg=%s",
                 file ? file : "?", line, expr ? expr : "?",
                 msg ? msg : "");
    char bc[kCrashBreadcrumbBytes] = {};
    std::snprintf(bc, sizeof(bc), "assert=%s:%d %s",
                  file ? file : "?", line, expr ? expr : "?");
    appendBreadcrumb(bc);
    return true;
}

// ---------------------------------------------------------------- 自检

int runCrashHandlerSelfTest() {
    int pass = 0, fail = 0;
    auto check = [&](const char* name, bool ok, const char* detail = "") {
        std::printf("CRASH-CHECK %s %s %s\n", ok ? "PASS" : "FAIL", name,
                    detail);
        ok ? ++pass : ++fail;
    };

    // 自检用一个隔离目录，绝不碰真实 crash_reports。
    CrashHandlerOptions opt;
    opt.appName = "SelfTest";
    opt.writeMinidump = false;
    const fs::path dir =
        fs::temp_directory_path() / "venn_crash_selftest";
    opt.reportDir = dir.string();
    std::error_code cleanupEc;
    fs::remove_all(dir, cleanupEc);
    installCrashHandler(opt);
    check("install_sets_flag", crashHandlerInstalled());
    check("install_creates_dir", fs::exists(dir, cleanupEc));

    appendBreadcrumb("phase=selftest step=1");
    setCrashContext("frame", "1234");
    appendBreadcrumb("quote=\" backslash=\\ newline=\n");
    const auto bc = crashBreadcrumbs();
    check("breadcrumbs_recorded", bc.size() >= 4,
          ("count=" + std::to_string(bc.size())).c_str());
    check("breadcrumb_context", bc.end() !=
          std::find(bc.begin(), bc.end(), "frame=1234"));

    const std::string report =
        writeCrashReport("selftest", nullptr, "unit-probe");
    check("report_written", !report.empty() && fs::exists(report, cleanupEc));
    std::string text;
    if (!report.empty()) {
        std::ifstream in(report, std::ios::binary);
        text.assign(std::istreambuf_iterator<char>(in),
                    std::istreambuf_iterator<char>());
    }
    check("report_schema", text.find("\"schema\":\"venn.crash/1\"") !=
          std::string::npos);
    check("report_reason", text.find("\"reason\":\"selftest\"") !=
          std::string::npos);
    check("report_extra", text.find("unit-probe") != std::string::npos);
    check("report_version", text.find(kVennVersion) != std::string::npos);
    check("report_breadcrumbs", text.find("frame=1234") != std::string::npos);
    check("report_json_escaped",
          text.find("\\\"") != std::string::npos &&
          text.find("\\\\") != std::string::npos &&
          text.find("\\n") != std::string::npos);

    // 造几份旧报告验证轮转清理（只删自检目录里的）。
    for (int i = 0; i < 6; ++i) {
        const auto p = dir / ("old_" + std::to_string(i) + ".json");
        std::ofstream(p) << "{}";
    }
    const std::size_t removed = pruneCrashReports(3);
    check("prune_removes_old", removed >= 4,
          ("removed=" + std::to_string(removed)).c_str());

    check("restart_marker", requestRestart("selftest-reason"));
    const auto marker = dir / "restart.request";
    std::ifstream mi(marker);
    std::string markerText;
    std::getline(mi, markerText);
    check("restart_marker_content", markerText == "selftest-reason");

    // 断言钩子不能崩，且要写进面包屑。
    const std::size_t before = crashBreadcrumbs().size();
    const bool asserted = reportAssertionFailure("selftest.cpp", 42,
                                                 "1 == 0", "probe");
    check("assert_hook_safe", asserted &&
          crashBreadcrumbs().size() == before + 1);

    uninstallCrashHandler();
    check("uninstall_clears_flag", !crashHandlerInstalled());
    installCrashHandler(opt);
    installCrashHandler(opt);  // 幂等
    check("install_idempotent", crashHandlerInstalled());
    uninstallCrashHandler();

    fs::remove_all(dir, cleanupEc);
    g_reportDir.clear();
    std::printf("CRASH-TOTAL pass=%d fail=%d\n", pass, fail);
    return fail;
}

} // namespace core
