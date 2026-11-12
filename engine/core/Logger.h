#pragma once
// ============================================================
// Logger.h —— 极简日志（header-only）
// 用法：VK_LOG_INFO("x = %d", x);
// 输出到 stdout，带级别前缀；另有两个**互相独立**的观察者：
//   · sink（E16）—— Console 面板用它把日志汇进内存环形缓冲，
//     让用户在编辑器里看见自己的 WARN。
//   · hook（E21）—— 通知中心用它把 Warn/Error 升级成可见的 toast。
//
// ------------------------------------------------------------
// P1（2026-11-12）加的四件事，**默认行为逐位不变**
// ------------------------------------------------------------
// ① 线程安全：改成 recursive_mutex 包住「格式化 → stdout → sink →
//    hook → 文件」整段。原来注释写「所有 VK_LOG_* 都在主线程」，但
//    P3 的动画 worker、P1 的异步加载线程都会打日志 —— 未同步的
//    printf 交错 + 非原子的 sink 回调是真实的 UB。用 recursive_mutex
//    是因为 ConsolePanel 的 sink 里可能再打一条日志（自观察），普通
//    mutex 会自锁死。
// ② 级别过滤：`setLogMinLevel()`；默认 Debug = 全放行，绝不吞掉
//    211 个 verify_*.py 依赖的日志锚点。要过滤必须显式设置。
// ③ 文件落盘 + 轮转：`configureLogFile()`；默认关闭。超过 maxBytes
//    换文件（.1/.2/…），最多留 maxFiles 份，避免长跑把盘写满。
// ④ 崩溃时 flush：`flushLogSinks()` 由 CrashHandler 在 SEH / terminate
//    里调用。原来 stdout 每行都 flush，但文件 sink 是缓冲的 —— 崩溃时
//    最后几十行会丢，那几十行恰好是最有用的。
// ============================================================

#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>

namespace core {

enum class LogLevel : int { Debug = 0, Info, Warn, Error };

inline const char* logLevelTag(LogLevel level) {
    switch (level) {
        case LogLevel::Debug: return "DEBUG";
        case LogLevel::Info:  return "INFO ";
        case LogLevel::Warn:  return "WARN ";
        case LogLevel::Error: return "ERROR";
    }
    return "?????";
}

// 递归锁：sink / hook 里再打日志不会自锁死。
inline std::recursive_mutex& logMutex() {
    static std::recursive_mutex m;
    return m;
}

// ---- E16：日志 sink（Console 面板是唯一挂载者）----
using LogSinkFn = void (*)(LogLevel level, const char* msg);
inline LogSinkFn g_logSink = nullptr;
inline void setLogSink(LogSinkFn s) {
    std::lock_guard<std::recursive_mutex> lk(logMutex());
    g_logSink = s;
}

// ---- E21：日志 hook（通知中心挂它）----
using LogHookFn = void (*)(LogLevel level, const char* msg);
inline LogHookFn g_logHook = nullptr;
inline void setLogHook(LogHookFn h) {
    std::lock_guard<std::recursive_mutex> lk(logMutex());
    g_logHook = h;
}

// ---- P1 ②：级别过滤 ----
inline LogLevel& logMinLevelRef() {
    static LogLevel lvl = LogLevel::Debug;  // 默认全放行
    return lvl;
}
inline void setLogMinLevel(LogLevel lvl) {
    std::lock_guard<std::recursive_mutex> lk(logMutex());
    logMinLevelRef() = lvl;
}
inline LogLevel logMinLevel() {
    std::lock_guard<std::recursive_mutex> lk(logMutex());
    return logMinLevelRef();
}

// ---- P1 ③：文件 sink + 轮转 ----
struct LogFileState {
    std::string path;
    std::FILE* fp = nullptr;
    std::size_t maxBytes = 8u * 1024u * 1024u;
    int maxFiles = 3;
    std::size_t written = 0;
};
inline LogFileState& logFileState() {
    static LogFileState s;
    return s;
}

// 把 path.N → path.N+1，path → path.1；失败不致命（只影响轮转）。
inline void rotateLogFile(LogFileState& st) {
    if (st.path.empty() || st.maxFiles <= 0) return;
    for (int i = st.maxFiles - 1; i >= 1; --i) {
        const std::string from = st.path + "." + std::to_string(i);
        const std::string to = st.path + "." + std::to_string(i + 1);
        std::remove(from.c_str());
        std::rename(from.c_str(), to.c_str());
    }
    std::rename(st.path.c_str(), (st.path + ".1").c_str());
}

inline void configureLogFile(const std::string& path,
                             std::size_t maxBytes = 8u * 1024u * 1024u,
                             int maxFiles = 3) {
    std::lock_guard<std::recursive_mutex> lk(logMutex());
    LogFileState& st = logFileState();
    if (st.fp) {
        std::fclose(st.fp);
        st.fp = nullptr;
    }
    st.path = path;
    st.maxBytes = maxBytes ? maxBytes : 1;
    st.maxFiles = maxFiles;
    st.written = 0;
    if (path.empty()) return;
#if defined(_MSC_VER)
    FILE* fp = nullptr;
    fopen_s(&fp, path.c_str(), "a");
    st.fp = fp;
#else
    st.fp = std::fopen(path.c_str(), "a");
#endif
    if (st.fp) {
        std::fseek(st.fp, 0, SEEK_END);
        const long pos = std::ftell(st.fp);
        st.written = pos > 0 ? static_cast<std::size_t>(pos) : 0;
    }
}

inline const LogFileState& logFile() { return logFileState(); }

// ---- P1 ④：崩溃 / 正常退出时把三个出口全部冲干净 ----
inline void flushLogSinks() {
    std::lock_guard<std::recursive_mutex> lk(logMutex());
    std::fflush(stdout);
    std::fflush(stderr);
    if (logFileState().fp) std::fflush(logFileState().fp);
}

// 变参函数（由宏转发，保证 va_start 合法）
#if defined(__GNUC__) || defined(__clang__)
__attribute__((format(printf, 2, 3)))
#endif
inline void logMessage(LogLevel level, const char* fmt, ...) {
    if (static_cast<int>(level) < static_cast<int>(logMinLevelRef()))
        return;  // 无锁快路径：级别过滤不改变任何默认行为

    char buf[2048];
    va_list args;
    va_start(args, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, args);
    va_end(args);

    std::lock_guard<std::recursive_mutex> lk(logMutex());
    // stdout 格式与 P1 之前逐字节相同（`[TAG] msg\n` + fflush）
    std::printf("[%s] %s\n", logLevelTag(level), buf);
    std::fflush(stdout);

    LogFileState& st = logFileState();
    if (st.fp) {
        if (st.written >= st.maxBytes) {
            std::fclose(st.fp);
            st.fp = nullptr;
            rotateLogFile(st);
#if defined(_MSC_VER)
            FILE* fp = nullptr;
            fopen_s(&fp, st.path.c_str(), "a");
            st.fp = fp;
#else
            st.fp = std::fopen(st.path.c_str(), "a");
#endif
            st.written = 0;
        }
        if (st.fp) {
            const int n = std::fprintf(st.fp, "[%s] %s\n",
                                       logLevelTag(level), buf);
            if (n > 0) st.written += static_cast<std::size_t>(n);
            std::fflush(st.fp);
        }
    }

    if (g_logSink) g_logSink(level, buf);
    if (g_logHook) g_logHook(level, buf);
}

// ---- P1：运行时断言（不是 abort，是可诊断的失败）----
// 返回 true 表示「这条断言被记录了」，调用方决定是否中断。
// ⚠ 刻意不用 assert()：Release 下被 NDEBUG 吃掉，且它只打印到 stderr，
//   崩溃报告里看不到。这里走日志 + 面包屑（CrashHandler 会读）。
bool reportAssertionFailure(const char* file, int line, const char* expr,
                            const char* msg);

} // namespace core

#define VK_LOG_DEBUG(...) core::logMessage(core::LogLevel::Debug, __VA_ARGS__)
#define VK_LOG_INFO(...)  core::logMessage(core::LogLevel::Info, __VA_ARGS__)
#define VK_LOG_WARN(...)  core::logMessage(core::LogLevel::Warn, __VA_ARGS__)
#define VK_LOG_ERROR(...) core::logMessage(core::LogLevel::Error, __VA_ARGS__)

// 用法：VENN_ASSERT(ptr, "mesh must exist");  失败会记日志 + 面包屑，
// 但**不主动 abort** —— 让上层有机会走降级路径（引擎不该因为一根骨
// 名字没对上就把整个编辑器带走）。
#define VENN_ASSERT(expr, msg)                                                \
    do {                                                                      \
        if (!(expr))                                                          \
            core::reportAssertionFailure(__FILE__, __LINE__, #expr, (msg));  \
    } while (0)
