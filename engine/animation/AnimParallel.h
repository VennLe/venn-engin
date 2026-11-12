#pragma once
// ============================================================
// animation/AnimParallel —— P3 并行批量采样（worker 池 + 帧栅栏）
//
// 为什么是"批量采样层"而不是"把 tick 整体改成多线程"：
//   `AnimatorSystem::tick` 里除了采样还有大量**有副作用**的动作 ——
//   时间推进写回组件、镜像 `sk.time`、事件落库、根运动写 Transform、
//   Leader pose 二次遍历、骨骼挂点、mtime 缓存、日志。把这些一起并行
//   等于把「求值顺序是语义」这条老契约（见 AnimatorSystem.h 的
//   applyPerformance 注释）整个推翻，而收益只来自其中最纯的一段。
//
//   所以本模块只做一件事：对**一批互不依赖的 (骨架, clip, time)** 并行
//   调 `samplePose`，把结果按**输入顺序**确定性写回。调用方（tick）在
//   主循环之前把可精确复现的实体收成一批，主循环命中缓存直接取用；
//   有副作用的后半条链仍然串行，顺序语义一帧不变。
//
// 线程安全契约（三条，缺一不可）：
//   ① `assets::sampleTrack` 是纯函数；`Pose::setRest` 是唯一会写骨架的
//      地方（`Joint::restTRSReady` 懒填充）。`sample()` 在派发前由主线程
//      对批次里每个唯一骨架调 `prepareSkeletonRestCache()` 预热，之后
//      worker 对骨架只读。
//   ② `out` 由主线程在派发前 resize 完，每个 worker 只写自己的下标，
//      不同 `std::vector<Pose>` 元素是独立对象，没有数据竞争。
//   ③ worker 池常驻，`m_gen` 是帧栅栏的 generation；主线程必须等到
//      `m_done == threads` 才读 `out`。没有跨帧的在途写。
//
// ⚠ 确定性：结果与串行逐位相同。分片只改变**谁算哪一条**，不改变每条
//   的计算本身；`digestOf()` 提供跨配置的逐位对拍手段。
// ============================================================

#include "animation/Pose.h"

#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <thread>
#include <vector>

namespace animation {

// 不可变请求快照。指针在批次存活期间必须有效（tick 里指向场景资产）。
struct AnimSampleRequest {
    const assets::Skeleton* skel = nullptr;
    const assets::AnimationClip* clip = nullptr;
    float time = 0.0f;
    std::uint32_t entityId = 0;   // 只用于诊断，不参与求值
};

struct AnimParallelStats {
    int jobs = 0;
    int threads = 1;              // 配置的 worker 数
    int configuredThreads = 1;    // 同上；单独留一列避免被「本批实际并行度」覆盖
    int ranThreads = 1;           // 本批真用了几个（单请求时退化为 1）
    std::uint64_t digest = 0;     // 按输入顺序的姿势摘要，用于逐位对拍
    double elapsedUs = 0.0;       // 本批墙钟（含栅栏等待）
    int prewarmedSkeletons = 0;
};

class AnimParallelBatch {
public:
    // threads <= 0 → min(hardware_concurrency, 8)；1 → 纯串行（对拍用）。
    explicit AnimParallelBatch(int threads = 0);
    ~AnimParallelBatch();

    AnimParallelBatch(const AnimParallelBatch&) = delete;
    AnimParallelBatch& operator=(const AnimParallelBatch&) = delete;

    // 重建 worker 池。运行中调用会先停掉旧池再起新的（只在配置期用）。
    void configure(int threads);
    int threads() const { return m_threads; }

    // 采样一批。`out` 会被 resize 到 reqs.size()，结果按输入顺序写回。
    AnimParallelStats sample(const std::vector<AnimSampleRequest>& reqs,
                             std::vector<Pose>& out);

    // FNV-1a over per-pose digests。`threads=1` 与 `threads=N` 必须相等。
    static std::uint64_t digestOf(const std::vector<Pose>& poses);

private:
    void start(int n);
    void stop();
    void workerLoop(int idx);

    int m_threads = 1;
    std::vector<std::thread> m_workers;

    std::mutex m_mu;
    std::condition_variable m_go;
    std::condition_variable m_doneCv;
    std::uint64_t m_gen = 0;
    int m_done = 0;
    bool m_stop = false;

    // 只在 sample() 持锁期间设置，worker 在解锁后只读，下一帧才可能变。
    const std::vector<AnimSampleRequest>* m_reqs = nullptr;
    std::vector<Pose>* m_out = nullptr;
    int m_active = 1;
};

} // namespace animation
