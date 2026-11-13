#pragma once
// ============================================================
// core/JobSystem —— 通用 job 系统（成熟度审视 P2 · 2026-11-12）
//
// ------------------------------------------------------------ 
// 它补的是什么洞
// ------------------------------------------------------------
// P2 审计（docs/engine_maturity_audit_2026-11-12.md §4）：
// 「并发只有音频线程、动画采样 worker 池、主线程分帧纹理流；
//   `JobSystem` 零命中」。三条各自为政的专用并发，每加一个新的
// 「可以并行算的东西」都要再手写一遍 worker 池 + 栅栏 + 确定性。
// 本模块把这条公共底座一次做对，之后新功能只面对 `submit`。
//
// 为什么不改造 AnimParallel / 音频线程 / 纹交流（三条纪律）
// ------------------------------------------------------------
// ① 它们已经过逐位回归（ANIM-P3 的 digest 对拍、音频的设备测试），
//    换底座 = 全部重验，收益是「代码好看」，不是「数值更对」。
// ② 每条专用层有自己的语义（帧栅栏 / 回调线程 / 分帧预算），
//    硬套通用模型会丢掉这些精确契约。
// ③ JobSystem 是**给新代码用的**：谁下一次要「并行算一批互不依赖
//    的纯函数」，直接用它，不再手写第四个池。
//
// 设计口径（与 AnimParallel 同源，但通用化）
// ------------------------------------------------------------
// · Job = 一个 `std::function<void()>`，无返回值、无隐式顺序。
// · **依赖**：`submit(fn, deps)` —— deps 里的 Counter 全部归零后
//   该 job 才可执行。不支持更复杂的图（循环 / 条件分支）：
//   有环 = 死锁，调用方自己保证 DAG。
// · **Counter**：一次 `add(n)` + 多次 `decrement()`（job 完成时）。
//   主线程用 `wait()` 阻塞等归零 —— 这是最常用的 fence 语义。
// · **确定性**：和 AnimParallel 一样，只保证「每个 job 算的东西
//    一样」，**不保证 job 完成顺序**。要顺序就上依赖，要对拍就
//    把结果写进按下标分好的槽（worker 只写自己的槽）。
// · worker 池常驻；`threads<=0` → min(hw, 8)；`1` → 内联执行模式
//   （提交线程当场跑，不开池 —— 对拍与调试用）。
//
// ⚠ 红线（谁违反谁修 selftest）
// · job 里**不许**碰 Vulkan / 窗口 / 场景写操作 —— 本系统不知道
//   任何引擎对象，只搬运 `std::function`。
// · `wait()` 只能在主线程（或不在池里的线程）调 —— 在 job 里
//   wait 自己的依赖 = 死锁。
// · JobSystem 是进程级单例（`core::jobs()`），但 `configure()`
//   只允许在「没有在途 job」时调（配置期）。
// ============================================================

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>

namespace core {

// ---- 依赖计数器（fence） -------------------------------------
// `add(n)` 后有 n 次 `decrement()`（job 完成时自动调）才归零。
// `wait()` 阻塞到归零。归零后 add() 复用是用法错误（等它的人已走）。
//
// ⚠ 2026-11-13 修过一个真 bug（gdb 抓到 `shutdown()` 里 mutex 变成
//   0x2）：`m_zero` 初值是 true，而早期 `add()` 只 `fetch_add` 不复位
//   `m_zero`。结果 `wait()` / `isZero()` 恒真 —— 主线程在 worker 还没
//   跑完就往下走并销毁栈上的 JobSystem，worker 回头访问已失效内存，
//   症状是 JOB-TEST 4 条 fail + 随机 `std::system_error` / SIGSEGV。
//   现在 count / zero / cv **全部收进同一把锁**：add 必须显式把
//   `m_zero` 置 false，语义一眼可判，不留 atomic + mutex 两套时序。
class JobCounter {
public:
    void add(int n) {
        if (n <= 0) return;
        std::lock_guard<std::mutex> lk(m_mutex);
        m_count += n;
        m_zero = false;      // ← 少了这行，整个 fence 形同虚设
    }
    void decrement() {
        std::lock_guard<std::mutex> lk(m_mutex);
        if (m_count <= 0) return;          // 防御：多减不许把 zero 弄乱
        if (--m_count == 0) {
            m_zero = true;
            m_cv.notify_all();
        }
    }
    // 只能在非 worker 线程调（见头注释红线）。
    void wait() const {
        std::unique_lock<std::mutex> lk(m_mutex);
        m_cv.wait(lk, [this] { return m_zero; });
    }
    bool isZero() const {
        std::lock_guard<std::mutex> lk(m_mutex);
        return m_zero;
    }
    int value() const {
        std::lock_guard<std::mutex> lk(m_mutex);
        return m_count;
    }

private:
    mutable std::mutex m_mutex;
    mutable std::condition_variable m_cv;
    int m_count = 0;
    bool m_zero = true;
};

// ---- 统计（给 `job.stats` 命令 / 自检用，全部 POD） ----------
struct JobSystemStats {
    int threads = 0;              // 配置的 worker 数（0 = 未启动）
    int jobsSubmitted = 0;        // 累计提交数
    int jobsExecuted = 0;         // 累计执行数（内联 + worker）
    int jobsInline = 0;           // 其中在提交线程当场执行的
    int queueDepth = 0;           // 当前待执行（含未满足依赖）
    int dependentsTriggered = 0;  // 依赖满足后放行的 job 数
    double lastBatchUs = 0.0;     // 最近一次 wait() 批的墙钟
};

// ---- job 系统 ------------------------------------------------
class JobSystem {
public:
    // threads<=0 → min(hardware_concurrency, 8)；1 → 内联模式（不开池）。
    // 重复 configure 只在没有在途 job 时允许。
    void configure(int threads);
    void shutdown();

    int threads() const { return m_threads; }
    bool inlineMode() const { return m_threads == 1; }
    JobSystemStats stats() const;

    // 提交一个 job。
    //   deps   —— 本 job 要**等**的计数器：全部归零才可执行。
    //   notify —— 本 job 完成后要 decrement 的计数器（批量完成的信号）。
    // 返回 false = 系统未启动 / fn 为空 / 内联模式下依赖未满足
    // （调用方自行降级串行，绝不静默死锁）。
    // ⚠ fn 生命周期由内部 task 队列持有，提交后调用方不可再碰 fn。
    bool submit(std::function<void()> fn,
                const std::vector<JobCounter*>& deps = {},
                const std::vector<JobCounter*>& notify = {});

    // 便捷：submit 一批「互不依赖、各自写槽 i」的任务并阻塞等待完成。
    // 与 AnimParallel::sample 同一条确定性契约：结果按输入顺序落位。
    template <typename Fn>
    bool parallelFor(int count, Fn&& fn) {
        if (count <= 0) return true;
        JobCounter done;
        done.add(count);
        int rejected = 0;
        for (int i = 0; i < count; ++i) {
            // submit 失败时**必须**自己补跑并 decrement：否则 done 永远
            // 归不了零，wait() 会死等（未启动 / 内联依赖未满足两条路都是）。
            if (!submit([&, i] { fn(i); }, {}, {&done})) {
                fn(i);
                done.decrement();
                ++rejected;
            }
        }
        done.wait();
        return rejected == 0;
    }

private:
    struct Task {
        std::function<void()> fn;
        std::vector<JobCounter*> waitOn;    // 等这些归零
        std::vector<JobCounter*> notify;    // 完成后 decrement 这些
    };

    void workerLoop();
    void releaseUnlocked();                 // 依赖放行（须持锁）
    void runNow(Task& t);                   // 静默期兜底串行执行（须持锁）

    int m_threads = 0;
    bool m_inline = false;
    std::vector<std::thread> m_workers;

    mutable std::mutex m_mutex;
    std::condition_variable m_cv;
    std::vector<Task> m_ready;               // 依赖已满足，待执行
    std::vector<Task> m_blocked;             // 依赖未满足

    // 统计（submit/wait 都在主线程，锁不争用；worker 只读自己的路径）
    int m_submitted = 0;
    int m_executed = 0;
    int m_inlineExec = 0;
    int m_dependents = 0;
};

// 进程级单例。main 里 configure 一次；纯 CPU 自检里独享一个局部实例。
JobSystem& jobs();

// 纯 CPU 自检（无窗口、无 GPU、不碰单例）。
// 锚点：JOB-TEST <name> actual=.. expected=.. result=ok/fail
// 结尾：JOB-TOTAL pass=%d fail=%d
int runJobSystemSelfTest();

} // namespace core
