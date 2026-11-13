#include "core/JobSystem.h"
#include "core/Logger.h"

#include <algorithm>
#include <chrono>
#include <cmath>

namespace core {

// ------------------------------------------------------------ 实现

void JobSystem::configure(int threads) {
    shutdown();
    if (threads <= 0) {
        const unsigned hw = std::thread::hardware_concurrency();
        threads = static_cast<int>(std::min(hw ? hw : 4u, 8u));
    }
    m_threads = threads;
    m_inline = (threads == 1);
    if (m_inline) return;   // 内联模式：不开池，submit 当场执行
    for (int i = 0; i < threads; ++i)
        m_workers.emplace_back([this] { workerLoop(); });
}

void JobSystem::shutdown() {
    if (m_threads == 0) return;
    // 纪律（头注释）：shutdown 只允许在「没有在途 job」的静默期调。
    // 这里的防御性清空只是兜底：把残留任务在调用线程串行跑完，
    // 保证 counter 不悬空 —— 不承诺并行语义。
    {
        std::lock_guard<std::mutex> lk(m_mutex);
        for (auto& t : m_ready) { runNow(t); }
        m_ready.clear();
        for (auto& t : m_blocked) {
            // 依赖未满足的任务在这里直接跑（静默期里它的依赖计数
            // 要么已归零，要么永远不会再归零 —— 两种都只能硬跑）。
            runNow(t);
        }
        m_blocked.clear();
        m_threads = 0;
    }
    m_cv.notify_all();
    for (auto& w : m_workers)
        if (w.joinable()) w.join();
    m_workers.clear();
    m_inline = false;
}

void JobSystem::runNow(Task& t) {
    t.fn();
    for (auto* c : t.notify) c->decrement();
    ++m_executed;
    ++m_inlineExec;
}

JobSystemStats JobSystem::stats() const {
    std::lock_guard<std::mutex> lk(m_mutex);
    JobSystemStats s;
    s.threads = m_threads;
    s.jobsSubmitted = m_submitted;
    s.jobsExecuted = m_executed;
    s.jobsInline = m_inlineExec;
    s.queueDepth = static_cast<int>(m_ready.size() + m_blocked.size());
    s.dependentsTriggered = m_dependents;
    return s;
}

bool JobSystem::submit(std::function<void()> fn,
                       const std::vector<JobCounter*>& deps,
                       const std::vector<JobCounter*>& notify) {
    if (m_threads == 0 || !fn) return false;
    Task t;
    t.fn = std::move(fn);
    t.waitOn = deps;
    t.notify = notify;

    if (m_inline) {
        // 内联模式：依赖也必须已满足（否则当场死锁 —— 拒绝并让调用方
        // 降级，比静默死锁好）。
        for (auto* c : t.waitOn)
            if (!c->isZero()) return false;
        std::lock_guard<std::mutex> lk(m_mutex);
        ++m_submitted;
        runNow(t);
        return true;
    }

    {
        std::lock_guard<std::mutex> lk(m_mutex);
        ++m_submitted;
        int unsat = 0;
        for (auto* c : t.waitOn)
            if (!c->isZero()) ++unsat;
        if (unsat == 0) m_ready.push_back(std::move(t));
        else m_blocked.push_back(std::move(t));
    }
    m_cv.notify_one();
    return true;
}

// 依赖放行：blocked 队列在每次任何 job 完成后重查一遍。
// 「批 → 汇总」形状（先 add(n)，等归零再跑汇总 job）零开销且正确；
// 更复杂的图形状请用多个 counter 组合表达。
void JobSystem::releaseUnlocked() {
    std::vector<Task> still;
    still.reserve(m_blocked.size());
    for (auto& b : m_blocked) {
        int unsat = 0;
        for (auto* c : b.waitOn)
            if (!c->isZero()) ++unsat;
        if (unsat == 0) {
            m_ready.push_back(std::move(b));
            ++m_dependents;
        } else {
            still.push_back(std::move(b));
        }
    }
    m_blocked = std::move(still);
}

void JobSystem::workerLoop() {
    for (;;) {
        Task t;
        {
            std::unique_lock<std::mutex> lk(m_mutex);
            m_cv.wait(lk, [this] { return !m_ready.empty() || m_threads == 0; });
            if (m_threads == 0 && m_ready.empty()) return;
            t = std::move(m_ready.front());
            m_ready.erase(m_ready.begin());
        }
        t.fn();
        for (auto* c : t.notify) c->decrement();
        {
            std::lock_guard<std::mutex> lk(m_mutex);
            ++m_executed;
            releaseUnlocked();
        }
        m_cv.notify_all();
    }
}

JobSystem& jobs() {
    static JobSystem inst;
    return inst;
}

// ------------------------------------------------------------ 自检

namespace {

int g_pass = 0, g_fail = 0;

void check(const char* name, bool ok, const char* detail = "") {
    ++(ok ? g_pass : g_fail);
    std::printf("JOB-TEST %s result=%s %s\n", name,
                ok ? "ok" : "fail", detail);
}

} // namespace

int runJobSystemSelfTest() {
    g_pass = g_fail = 0;

    // ① 基础：多线程并行执行 + 计数归零 + 结果逐位
    {
        JobSystem js;
        js.configure(4);
        constexpr int N = 256;
        std::vector<std::uint64_t> results(N, 0);
        js.parallelFor(N, [&](int i) {
            // 与顺序无关的确定性计算：Σk (k=1..64) + i
            std::uint64_t sum = 0;
            for (int k = 1; k <= 64; ++k) sum += static_cast<std::uint64_t>(k);
            results[i] = sum + static_cast<std::uint64_t>(i);
        });
        bool allOk = true;
        for (int i = 0; i < N; ++i)
            if (results[i] != 2080ull + static_cast<std::uint64_t>(i)) {
                allOk = false; break;
            }
        check("parallel_for_values", allOk);
        js.shutdown();
    }

    // ② 依赖：phase1 全部完成后 phase2 才开跑（值可见性证明）
    {
        JobSystem js;
        js.configure(3);
        constexpr int N = 8;
        std::vector<int> stage(N, -1);      // -1 = phase1 没跑完
        std::vector<int> saw(N, -1);        // phase2 观察到的 stage 值
        JobCounter phase1, phase2;
        phase1.add(N);
        phase2.add(N);
        for (int i = 0; i < N; ++i)
            js.submit([&, i] { stage[i] = i; }, {}, {&phase1});
        for (int i = 0; i < N; ++i)
            js.submit([&, i] { saw[i] = stage[i]; }, {&phase1}, {&phase2});
        // ⚠ 等 phase2 而不是 phase1：phase1 归零只证明「phase1 跑完了」，
        //   此刻 phase2 刚被放行、可能还没写 saw。没有第二道 fence 的话
        //   check 看到的是半成品，看起来像依赖失效，其实只是检查太早。
        phase2.wait();
        bool allOk = true;
        for (int i = 0; i < N; ++i)
            if (saw[i] != i) { allOk = false; break; }
        check("dependency_visibility", allOk);
        js.shutdown();
    }

    // ③ 内联模式：threads=1 时结果与并行逐位一致（对拍）
    {
        std::vector<std::uint64_t> a(64), b(64);
        {
            JobSystem js;
            js.configure(4);
            js.parallelFor(64, [&](int i) {
                b[i] = static_cast<std::uint64_t>(i) * 7ull + 3ull;
            });
            js.shutdown();
        }
        {
            JobSystem js;
            js.configure(1);
            js.parallelFor(64, [&](int i) {
                a[i] = static_cast<std::uint64_t>(i) * 7ull + 3ull;
            });
            js.shutdown();
        }
        check("inline_matches_parallel",
              std::equal(a.begin(), a.end(), b.begin()));
    }

    // ④ 统计口径：submitted == executed（收尾后）
    {
        JobSystem js;
        js.configure(2);
        js.parallelFor(16, [](int) {});
        JobSystemStats s = js.stats();
        check("stats_submitted_executed",
              s.jobsSubmitted == s.jobsExecuted && s.jobsSubmitted == 16);
        js.shutdown();
    }

    // ⑤ 未启动时 submit 返回 false（调用方降级路径可判定）
    {
        JobSystem js;   // 从未 configure
        bool ok = js.submit([] {});
        check("submit_when_stopped_rejects", !ok);
    }

    // ⑥ 内联模式下带未满足依赖的 submit 被拒绝（不静默死锁）
    {
        JobSystem js;
        js.configure(1);
        JobCounter c;
        c.add(1);
        bool ok = js.submit([] {}, {&c});
        check("inline_rejects_unsatisfied_dep", !ok);
        js.shutdown();
    }

    std::printf("JOB-TOTAL pass=%d fail=%d\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}

} // namespace core
