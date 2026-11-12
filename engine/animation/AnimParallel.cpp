// ============================================================
// animation/AnimParallel.cpp —— P3 并行批量采样实现
// ============================================================

#include "animation/AnimParallel.h"
#include "animation/AnimGraphDebug.h"   // poseDigestOf：复用唯一一份摘要

#include <algorithm>
#include <chrono>
#include <unordered_set>

namespace animation {

namespace {

int defaultThreads() {
    const unsigned hc = std::thread::hardware_concurrency();
    if (hc == 0) return 2;
    return static_cast<int>(std::min<unsigned>(hc, 8u));
}

// FNV-1a 64 的折叠步。与 ClipEdit / AnimGraphDebug 同一套常数。
inline void foldU64(std::uint64_t& h, std::uint64_t v) {
    for (int b = 0; b < 8; ++b) {
        h ^= (v >> (b * 8)) & 0xffu;
        h *= 0x100000001b3ull;
    }
}

} // namespace

std::uint64_t AnimParallelBatch::digestOf(const std::vector<Pose>& poses) {
    std::uint64_t h = 0xcbf29ce484222325ull;
    for (const Pose& p : poses) foldU64(h, poseDigestOf(p));
    return h;
}

AnimParallelBatch::AnimParallelBatch(int threads) {
    int n = (threads <= 0) ? defaultThreads() : threads;
    if (n < 1) n = 1;
    m_threads = n;
    if (n > 1) start(n);
}

AnimParallelBatch::~AnimParallelBatch() { stop(); }

void AnimParallelBatch::stop() {
    {
        std::lock_guard<std::mutex> lk(m_mu);
        if (m_workers.empty()) return;
        m_stop = true;
        ++m_gen;
    }
    m_go.notify_all();
    for (std::thread& t : m_workers) {
        if (t.joinable()) t.join();
    }
    m_workers.clear();
    m_stop = false;
}

void AnimParallelBatch::start(int n) {
    m_workers.reserve(static_cast<std::size_t>(n));
    m_stop = false;
    for (int i = 0; i < n; ++i)
        m_workers.emplace_back([this, i] { workerLoop(i); });
}

void AnimParallelBatch::configure(int threads) {
    int n = (threads <= 0) ? defaultThreads() : threads;
    if (n < 1) n = 1;
    if (n == m_threads) return;
    stop();
    m_threads = n;
    if (n > 1) start(n);
}

void AnimParallelBatch::workerLoop(int idx) {
    std::uint64_t seen = 0;
    for (;;) {
        int active = 1;
        {
            std::unique_lock<std::mutex> lk(m_mu);
            // 帧栅栏：只有 generation 前进才开跑，m_stop 用于析构唤醒。
            m_go.wait(lk, [&] { return m_stop || m_gen != seen; });
            if (m_stop) return;
            seen = m_gen;
            active = m_active;
        }

        const std::vector<AnimSampleRequest>& reqs = *m_reqs;
        std::vector<Pose>& out = *m_out;
        const int n = static_cast<int>(reqs.size());
        // 交错分片：相邻实体通常共享同一具骨架，交错到不同 worker 上能让
        // 各 worker 的负载更均衡（同骨架 = 同骨数 = 同采样成本）。
        for (int i = idx; i < n; i += active) {
            const AnimSampleRequest& r = reqs[static_cast<std::size_t>(i)];
            samplePose(*r.skel, r.clip, r.time,
                       out[static_cast<std::size_t>(i)]);
        }

        {
            std::lock_guard<std::mutex> lk(m_mu);
            ++m_done;
            if (m_done >= active) m_doneCv.notify_one();
        }
    }
}

AnimParallelStats AnimParallelBatch::sample(
    const std::vector<AnimSampleRequest>& reqs, std::vector<Pose>& out) {
    AnimParallelStats st;
    st.jobs = static_cast<int>(reqs.size());
    st.threads = m_threads;
    st.configuredThreads = m_threads;
    st.ranThreads = 1;

    const auto t0 = std::chrono::steady_clock::now();

    // ① 主线程预热：同一具骨架只预热一次。必须在派发之前完成，否则
    //    worker 会并发写 `Joint::restTRSReady`（见 Pose.h 的说明）。
    std::unordered_set<const assets::Skeleton*> warmed;
    warmed.reserve(reqs.size());
    for (const AnimSampleRequest& r : reqs) {
        if (!r.skel || !warmed.insert(r.skel).second) continue;
        prepareSkeletonRestCache(*r.skel);
        ++st.prewarmedSkeletons;
    }

    // ② resize 也在主线程做完，worker 只写元素不碰容器结构。
    out.resize(reqs.size());

    const int active = m_threads;
    if (active <= 1 || reqs.size() < 2) {
        for (std::size_t i = 0; i < reqs.size(); ++i)
            samplePose(*reqs[i].skel, reqs[i].clip, reqs[i].time, out[i]);
        // ⚠ 不把 st.threads 改成 1：那是**配置值**，日志里要能看出
        //   「配了 4 个 worker，但这批只有 1 个请求所以退化为串行」。
        //   本批实际并行度单独放 ranThreads。
    } else {
        st.ranThreads = active;
        {
            std::lock_guard<std::mutex> lk(m_mu);
            m_reqs = &reqs;
            m_out = &out;
            m_active = active;
            m_done = 0;
            ++m_gen;                 // 帧栅栏：放行本代
        }
        m_go.notify_all();
        {
            std::unique_lock<std::mutex> lk(m_mu);
            m_doneCv.wait(lk, [&] { return m_done >= active; });
        }
    }

    st.digest = digestOf(out);
    st.elapsedUs = std::chrono::duration<double, std::micro>(
                       std::chrono::steady_clock::now() - t0).count();
    return st;
}

} // namespace animation
