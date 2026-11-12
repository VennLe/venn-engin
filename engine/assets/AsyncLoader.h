#pragma once
// ============================================================
// assets/AsyncLoader —— 异步文件读取 + 分帧交付
//
// 审计 §4 P1 点名两处：`AssetManager.h:633-643` 同步 `fromFile` + 立即
// `upload()`；`LevelStreamer.h:12-15` 自承「走到某条线上就卡」。后者的
// 根因在文件头注释里已经写清楚了：加载盒 / 卸载盒用同一尺寸会抖动，
// 每次跨越边界都要**同步打开 + 解析一遍场景 JSON**。
//
// 本模块只解决其中确定性的那一半：**磁盘 IO 不占主线程**。
//   worker 线程：读文件 → 放进完成队列
//   主线程 poll(N)：每帧最多搬 N 个到就绪表（分帧，不集中卡顿）
//   take(path)：拿到文本，交给上层解析
//
// ⚠ 不做什么：不碰 VkDevice / 不上传 GPU / 不解析 JSON。Vulkan 资源
//   必须在主线程创建，这条边界不动（与动画 P3「并行只做纯采样」同纪律）。
// ============================================================

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace assets {

struct AsyncLoaderStats {
    int requested = 0;
    int completed = 0;
    int failed = 0;
    int duplicated = 0;
    int ready = 0;
    int pending = 0;
    int cacheHits = 0;
    std::size_t maxCached = 0;
};

class AsyncTextLoader {
public:
    static AsyncTextLoader& get();
    ~AsyncTextLoader();

    AsyncTextLoader(const AsyncTextLoader&) = delete;
    AsyncTextLoader& operator=(const AsyncTextLoader&) = delete;

    // 同一个 path 处于「排队 / 在途 / 就绪 / 失败」时都返回 false，
    // 不会重复读盘。超过 maxBytes 的文件直接拒绝（防止一个巨大的关卡
    // 把内存吃光）。
    bool request(const std::string& path, std::size_t maxBytes =
                     32ull * 1024 * 1024);
    bool pendingOrReady(const std::string& path) const;
    bool ready(const std::string& path) const;
    bool failed(const std::string& path) const;

    // 从就绪表取出并删除。成功时 out 是文件全文。
    bool take(const std::string& path, std::string& out);

    // 每帧调一次；maxCompletions 限制本帧搬多少个（分帧交付的核心）。
    void poll(int maxCompletions = 4);

    void setMaxCached(std::size_t n) { m_maxCached = n; }
    AsyncLoaderStats stats() const;
    void shutdown();

    // 只给自检用：清掉全部状态（不 join worker，调用前先 shutdown）。
    void resetForTest();

private:
    AsyncTextLoader() = default;
    void ensureWorker();
    void trimCache();

    struct Shared;
    Shared* m_shared = nullptr;   // 延迟构造，避免静态初始化期起线程
    std::size_t m_maxCached = 0;  // 0 = 不限制（由 LevelStreamer 设成 64）
};

inline AsyncTextLoader& asyncTextLoader() {
    return AsyncTextLoader::get();
}

// ---- 自检 ----
// 真起 worker 线程读临时文件，验证并发 / 分帧 / 去重 / 失败 / 缓存上限。
// 输出 `ASYNC-CHECK PASS/FAIL` 与 `ASYNC-TOTAL pass=N fail=0`。
int runAsyncLoaderSelfTest();

} // namespace assets
