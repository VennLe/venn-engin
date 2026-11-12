#include "assets/AsyncLoader.h"

#include "core/Logger.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

namespace assets {

struct AsyncTextLoader::Shared {
    struct Job {
        std::string path;
        std::size_t maxBytes;
    };
    struct Done {
        std::string path;
        std::string text;
        bool ok;
    };

    std::mutex mu;
    std::condition_variable cv;
    std::deque<Job> jobs;
    std::vector<Done> done;
    std::map<std::string, std::string> readyMap;
    std::set<std::string> failedSet;
    std::set<std::string> inflight;   // jobs + worker 正在读
    bool stop = false;
    std::thread worker;
    AsyncLoaderStats stats;
};

AsyncTextLoader& AsyncTextLoader::get() {
    static AsyncTextLoader s;
    return s;
}

AsyncTextLoader::~AsyncTextLoader() { shutdown(); }

void AsyncTextLoader::ensureWorker() {
    if (m_shared) return;
    m_shared = new Shared();
    Shared* st = m_shared;
    st->worker = std::thread([st]() {
        for (;;) {
            Shared::Job job;
            {
                std::unique_lock<std::mutex> lk(st->mu);
                st->cv.wait(lk, [st] { return st->stop || !st->jobs.empty(); });
                if (st->stop && st->jobs.empty()) break;
                job = st->jobs.front();
                st->jobs.pop_front();
            }
            std::string text;
            bool ok = false;
            {
                std::ifstream in(job.path, std::ios::binary);
                if (in) {
                    text.assign(std::istreambuf_iterator<char>(in),
                                std::istreambuf_iterator<char>());
                    ok = text.size() <= job.maxBytes;
                    if (!ok) text.clear();
                }
            }
            {
                std::lock_guard<std::mutex> lk(st->mu);
                st->done.push_back(Shared::Done{job.path, std::move(text), ok});
                st->inflight.erase(job.path);
                ++st->stats.completed;
                if (!ok) ++st->stats.failed;
            }
        }
    });
}

void AsyncTextLoader::trimCache() {
    if (!m_shared || m_maxCached == 0) return;
    Shared& st = *m_shared;
    while (st.readyMap.size() > m_maxCached) {
        st.readyMap.erase(st.readyMap.begin());  // map 按 path 排序，确定性淘汰
    }
}

bool AsyncTextLoader::request(const std::string& path, std::size_t maxBytes) {
    ensureWorker();
    Shared& st = *m_shared;
    std::lock_guard<std::mutex> lk(st.mu);
    if (st.inflight.count(path) || st.readyMap.count(path) ||
        st.failedSet.count(path)) {
        ++st.stats.duplicated;
        return false;
    }
    st.jobs.push_back(Shared::Job{path, maxBytes});
    st.inflight.insert(path);
    ++st.stats.requested;
    st.stats.maxCached = m_maxCached;
    st.cv.notify_one();
    return true;
}

bool AsyncTextLoader::pendingOrReady(const std::string& path) const {
    if (!m_shared) return false;
    Shared& st = *m_shared;
    std::lock_guard<std::mutex> lk(st.mu);
    return st.inflight.count(path) || st.readyMap.count(path) ||
           st.failedSet.count(path);
}

bool AsyncTextLoader::ready(const std::string& path) const {
    if (!m_shared) return false;
    Shared& st = *m_shared;
    std::lock_guard<std::mutex> lk(st.mu);
    return st.readyMap.count(path) != 0;
}

bool AsyncTextLoader::failed(const std::string& path) const {
    if (!m_shared) return false;
    Shared& st = *m_shared;
    std::lock_guard<std::mutex> lk(st.mu);
    return st.failedSet.count(path) != 0;
}

void AsyncTextLoader::poll(int maxCompletions) {
    if (!m_shared || maxCompletions <= 0) return;
    Shared& st = *m_shared;
    std::lock_guard<std::mutex> lk(st.mu);
    int moved = 0;
    while (!st.done.empty() && moved < maxCompletions) {
        Shared::Done d = std::move(st.done.front());
        st.done.erase(st.done.begin());
        if (d.ok) st.readyMap[d.path] = std::move(d.text);
        else st.failedSet.insert(d.path);
        ++moved;
    }
    trimCache();
    st.stats.ready = static_cast<int>(st.readyMap.size());
    st.stats.pending = static_cast<int>(st.jobs.size() + st.inflight.size());
}

bool AsyncTextLoader::take(const std::string& path, std::string& out) {
    if (!m_shared) return false;
    Shared& st = *m_shared;
    std::lock_guard<std::mutex> lk(st.mu);
    auto it = st.readyMap.find(path);
    if (it == st.readyMap.end()) return false;
    out = std::move(it->second);
    st.readyMap.erase(it);
    st.failedSet.erase(path);
    ++st.stats.cacheHits;
    st.stats.ready = static_cast<int>(st.readyMap.size());
    return true;
}

AsyncLoaderStats AsyncTextLoader::stats() const {
    if (!m_shared) return AsyncLoaderStats{};
    Shared& st = *m_shared;
    std::lock_guard<std::mutex> lk(st.mu);
    AsyncLoaderStats s = st.stats;
    s.ready = static_cast<int>(st.readyMap.size());
    s.pending = static_cast<int>(st.jobs.size() + st.inflight.size());
    s.maxCached = m_maxCached;
    return s;
}

void AsyncTextLoader::shutdown() {
    if (!m_shared) return;
    Shared* st = m_shared;
    m_shared = nullptr;
    {
        std::lock_guard<std::mutex> lk(st->mu);
        st->stop = true;
    }
    st->cv.notify_all();
    if (st->worker.joinable()) st->worker.join();
    delete st;
}

void AsyncTextLoader::resetForTest() {
    shutdown();
    // 下一次 request 会重新起 worker。统计归零，缓存清空。
    m_maxCached = 0;
}

// ---------------------------------------------------------------- 自检

int runAsyncLoaderSelfTest() {
    int pass = 0, fail = 0;
    auto check = [&](const char* name, bool ok, const std::string& d = "") {
        std::printf("ASYNC-CHECK %s %s %s\n", ok ? "PASS" : "FAIL", name,
                    d.c_str());
        ok ? ++pass : ++fail;
    };

    namespace fs = std::filesystem;
    std::error_code ec;
    const fs::path dir = fs::temp_directory_path() / "venn_async_selftest";
    fs::remove_all(dir, ec);
    fs::create_directories(dir, ec);

    std::vector<std::string> paths;
    for (int i = 0; i < 3; ++i) {
        const std::string p = (dir / ("level_" + std::to_string(i) + ".json"))
                                  .string();
        std::ofstream(p) << "{\"level\":" << i << "}";
        paths.push_back(p);
    }

    auto& loader = AsyncTextLoader::get();
    loader.shutdown();
    check("worker_not_started_eagerly", loader.stats().requested == 0);

    check("request_three", loader.request(paths[0]) &&
          loader.request(paths[1]) && loader.request(paths[2]));
    check("dedupe_inflight", !loader.request(paths[0]) &&
          loader.stats().duplicated >= 1);

    // 等 worker 读完（真并发，用有上界的轮询而不是固定 sleep）。
    for (int i = 0; i < 400 && loader.stats().completed < 3; ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    check("worker_completed_all", loader.stats().completed == 3,
          std::to_string(loader.stats().completed));

    loader.poll(1);
    check("poll_respects_frame_budget", loader.stats().ready == 1,
          std::to_string(loader.stats().ready));
    loader.poll(10);
    check("poll_drains_rest", loader.stats().ready == 3,
          std::to_string(loader.stats().ready));

    std::string text;
    check("take_returns_content", loader.take(paths[1], text) &&
          text == "{\"level\":1}", text);
    check("take_is_consuming", !loader.take(paths[1], text));
    check("cache_hits_counted", loader.stats().cacheHits == 1);

    const std::string missing = (dir / "nope.json").string();
    check("request_missing", loader.request(missing));
    for (int i = 0; i < 400 && loader.stats().completed < 4; ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    loader.poll(10);
    check("failed_tracked", loader.failed(missing) &&
          loader.stats().failed == 1);

    // 缓存上限：三个新文件，只留 2 份。
    loader.setMaxCached(2);
    for (int i = 0; i < 3; ++i) {
        const std::string p = (dir / ("extra_" + std::to_string(i) + ".json"))
                                  .string();
        std::ofstream(p) << "{}";
        loader.request(p);
    }
    for (int i = 0; i < 400 && loader.stats().completed < 7; ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    loader.poll(100);
    check("cache_cap_enforced", loader.stats().ready <= 2,
          std::to_string(loader.stats().ready));

    loader.shutdown();
    loader.shutdown();
    check("shutdown_idempotent", true);
    loader.resetForTest();
    check("reset_clears_stats", loader.stats().requested == 0);

    fs::remove_all(dir, ec);
    std::printf("ASYNC-TOTAL pass=%d fail=%d\n", pass, fail);
    return fail;
}

} // namespace assets
