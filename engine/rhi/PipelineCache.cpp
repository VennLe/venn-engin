#include "rhi/PipelineCache.h"

#include "core/Logger.h"
#include "rhi/Device.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>

namespace rhi {
namespace {

namespace fs = std::filesystem;

constexpr std::size_t kHeaderBytes = 48;  // 6*u32 + 16B uuid + u64 checksum

void putU32(std::vector<std::uint8_t>& v, std::uint32_t x) {
    for (int i = 0; i < 4; ++i) v.push_back(static_cast<std::uint8_t>(x >> (8 * i)));
}
void putU64(std::vector<std::uint8_t>& v, std::uint64_t x) {
    for (int i = 0; i < 8; ++i) v.push_back(static_cast<std::uint8_t>(x >> (8 * i)));
}
std::uint32_t getU32(const std::uint8_t* p) {
    return static_cast<std::uint32_t>(p[0]) |
           (static_cast<std::uint32_t>(p[1]) << 8) |
           (static_cast<std::uint32_t>(p[2]) << 16) |
           (static_cast<std::uint32_t>(p[3]) << 24);
}
std::uint64_t getU64(const std::uint8_t* p) {
    std::uint64_t x = 0;
    for (int i = 7; i >= 0; --i) x = (x << 8) | p[i];
    return x;
}

bool identityMatches(const CacheFile& f,
                     const VkPhysicalDeviceProperties& props) {
    if (f.vendorID != props.vendorID || f.deviceID != props.deviceID ||
        f.driverVersion != props.driverVersion)
        return false;
    return std::memcmp(f.uuid, props.pipelineCacheUUID, VK_UUID_SIZE) == 0;
}

void fillIdentity(CacheFile& f, const VkPhysicalDeviceProperties& props) {
    f.vendorID = props.vendorID;
    f.deviceID = props.deviceID;
    f.driverVersion = props.driverVersion;
    std::memcpy(f.uuid, props.pipelineCacheUUID, VK_UUID_SIZE);
}

} // namespace

std::uint64_t cacheChecksum(const std::uint8_t* data, std::size_t size) {
    // FNV-1a 64：实现简单、无表、跨平台逐位一致。这里要的是"文件被截断
    // 或改过一个字节就能发现"，不是密码学强度。
    std::uint64_t h = 14695981039346656037ull;
    for (std::size_t i = 0; i < size; ++i) {
        h ^= static_cast<std::uint64_t>(data[i]);
        h *= 1099511628211ull;
    }
    return h;
}

std::vector<std::uint8_t> encodeCacheFile(const CacheFile& f) {
    std::vector<std::uint8_t> out;
    out.reserve(kHeaderBytes + f.payload.size());
    putU32(out, kPipelineCacheMagic);
    putU32(out, f.version);
    putU32(out, f.vendorID);
    putU32(out, f.deviceID);
    putU32(out, f.driverVersion);
    out.insert(out.end(), f.uuid, f.uuid + VK_UUID_SIZE);
    putU32(out, static_cast<std::uint32_t>(f.payload.size()));
    putU64(out, cacheChecksum(f.payload.data(), f.payload.size()));
    out.insert(out.end(), f.payload.begin(), f.payload.end());
    return out;
}

bool decodeCacheFile(const std::uint8_t* data, std::size_t size, CacheFile& out,
                     std::string& err) {
    out = CacheFile{};
    if (!data || size < kHeaderBytes) { err = "truncated"; return false; }
    if (getU32(data) != kPipelineCacheMagic) { err = "bad_magic"; return false; }
    out.version = getU32(data + 4);
    if (out.version != kPipelineCacheVersion) {
        err = "bad_version";
        return false;
    }
    out.vendorID = getU32(data + 8);
    out.deviceID = getU32(data + 12);
    out.driverVersion = getU32(data + 16);
    std::memcpy(out.uuid, data + 20, VK_UUID_SIZE);
    const std::uint32_t payloadSize = getU32(data + 36);
    const std::uint64_t checksum = getU64(data + 40);
    if (static_cast<std::size_t>(payloadSize) != size - kHeaderBytes) {
        err = "truncated";
        return false;
    }
    const std::uint8_t* payload = data + kHeaderBytes;
    if (cacheChecksum(payload, payloadSize) != checksum) {
        err = "checksum";
        return false;
    }
    out.payload.assign(payload, payload + payloadSize);
    err.clear();
    return true;
}

bool loadCachePayload(const std::string& path,
                      const VkPhysicalDeviceProperties& props,
                      std::vector<std::uint8_t>& payload, std::string& reason,
                      std::size_t* fileBytes) {
    payload.clear();
    if (fileBytes) *fileBytes = 0;
    std::error_code ec;
    if (path.empty() || !fs::exists(path, ec)) { reason = "no_file"; return false; }
    std::ifstream in(path, std::ios::binary);
    if (!in) { reason = "read_error"; return false; }
    std::vector<std::uint8_t> raw((std::istreambuf_iterator<char>(in)),
                                  std::istreambuf_iterator<char>());
    if (fileBytes) *fileBytes = raw.size();
    CacheFile f;
    if (!decodeCacheFile(raw.data(), raw.size(), f, reason)) return false;
    if (!identityMatches(f, props)) { reason = "identity"; return false; }
    payload = std::move(f.payload);
    reason = "ok";
    return true;
}

std::size_t saveCachePayload(const std::string& path,
                             const VkPhysicalDeviceProperties& props,
                             const std::vector<std::uint8_t>& payload) {
    if (path.empty()) return 0;
    std::error_code ec;
    const fs::file_status parentStatus = fs::status(fs::path(path).parent_path(), ec);
    (void)parentStatus;
    fs::create_directories(fs::path(path).parent_path(), ec);
    if (ec) return 0;
    CacheFile f;
    fillIdentity(f, props);
    f.payload = payload;
    const std::vector<std::uint8_t> bytes = encodeCacheFile(f);

    // 原子写：先 .tmp，再 rename。写一半断电 / 被杀进程时，上一份好缓存
    // 仍在 path 上，下一次启动照常命中。
    const std::string tmp = path + ".tmp";
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        if (!out) return 0;
        out.write(reinterpret_cast<const char*>(bytes.data()),
                  static_cast<std::streamsize>(bytes.size()));
        if (!out.good()) {
            out.close();
            fs::remove(tmp, ec);
            return 0;
        }
    }
    fs::remove(path, ec);
    fs::rename(tmp, path, ec);
    if (ec) {
        fs::remove(tmp, ec);
        return 0;
    }
    return bytes.size();
}

// ---------------------------------------------------------------- Store

PipelineCacheStore::PipelineCacheStore() = default;

PipelineCacheStore& PipelineCacheStore::get() {
    static PipelineCacheStore s;
    return s;
}

std::string PipelineCacheStore::defaultPath() const {
    if (!m_pathOverride.empty()) return m_pathOverride;
    std::error_code ec;
    const fs::path cwd = fs::current_path(ec);
    return (cwd / "cache" / "pipeline.cache").string();
}

void PipelineCacheStore::readEnvOnce() {
    if (m_envRead) return;
    m_envRead = true;
    if (const char* off = std::getenv("MYVK_PIPELINE_CACHE")) {
        if (off[0] == '0') m_enabled = false;
    }
    if (const char* p = std::getenv("MYVK_PIPELINE_CACHE_PATH")) {
        if (p[0]) m_pathOverride = p;
    }
    m_stats.enabled = m_enabled;
    m_stats.path = defaultPath();
    VK_LOG_INFO("PIPELINE-CACHE enabled=%d path=%s", m_enabled ? 1 : 0,
                m_stats.path.c_str());
}

VkPipelineCache PipelineCacheStore::acquire(Device& device) {
    readEnvOnce();
    if (!m_enabled) return VK_NULL_HANDLE;
    const VkDevice dev = device.get();
    if (dev == VK_NULL_HANDLE) return VK_NULL_HANDLE;
    for (const Entry& e : m_entries) {
        if (e.device == dev) return e.handle;
    }

    Entry e;
    e.device = dev;
    e.props = device.properties();
    e.path = defaultPath();

    std::vector<std::uint8_t> payload;
    std::string reason;
    std::size_t fileBytes = 0;
    loadCachePayload(e.path, e.props, payload, reason, &fileBytes);

    VkPipelineCacheCreateInfo ci{};
    ci.sType = VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO;
    ci.initialDataSize = payload.size();
    ci.pInitialData = payload.empty() ? nullptr : payload.data();
    const VkResult r = vkCreatePipelineCache(dev, &ci, nullptr, &e.handle);
    if (r != VK_SUCCESS) {
        reason = "create_failed";
        e.handle = VK_NULL_HANDLE;
    }

    const bool hit = !payload.empty() && e.handle != VK_NULL_HANDLE;
    if (hit) {
        ++m_stats.loadHit;
        m_stats.loadedBytes = payload.size();
    } else {
        ++m_stats.loadMiss;
    }
    m_stats.lastReason = reason;
    VK_LOG_INFO("PIPELINE-CACHE load=%s bytes=%zu file=%zu reason=%s",
                hit ? "hit" : "miss", payload.size(), fileBytes,
                reason.c_str());
    m_entries.push_back(std::move(e));
    return m_entries.back().handle;
}

void PipelineCacheStore::notePipelineCreated(VkDevice device) {
    ++m_stats.pipelinesCreated;
    for (Entry& e : m_entries) {
        if (e.device == device) { e.dirty = true; return; }
    }
}

void PipelineCacheStore::flushAll() {
    for (Entry& e : m_entries) {
        if (!e.dirty || e.handle == VK_NULL_HANDLE ||
            e.device == VK_NULL_HANDLE)
            continue;
        std::size_t size = 0;
        VkResult r = vkGetPipelineCacheData(e.device, e.handle, &size, nullptr);
        if (r != VK_SUCCESS || size == 0) continue;
        std::vector<std::uint8_t> data(size);
        r = vkGetPipelineCacheData(e.device, e.handle, &size, data.data());
        if (r != VK_SUCCESS) continue;
        data.resize(size);
        const std::size_t written = saveCachePayload(e.path, e.props, data);
        if (written > 0) {
            ++m_stats.saveCount;
            m_stats.savedBytes = written;
            e.dirty = false;
            VK_LOG_INFO("PIPELINE-CACHE save bytes=%zu path=%s", written,
                        e.path.c_str());
        }
    }
}

void PipelineCacheStore::shutdown(VkDevice device) {
    for (auto it = m_entries.begin(); it != m_entries.end(); ++it) {
        if (it->device != device) continue;
        if (it->dirty && it->handle != VK_NULL_HANDLE) {
            std::size_t size = 0;
            if (vkGetPipelineCacheData(device, it->handle, &size, nullptr) ==
                    VK_SUCCESS && size > 0) {
                std::vector<std::uint8_t> data(size);
                if (vkGetPipelineCacheData(device, it->handle, &size,
                                           data.data()) == VK_SUCCESS) {
                    data.resize(size);
                    const std::size_t written =
                        saveCachePayload(it->path, it->props, data);
                    if (written > 0) {
                        ++m_stats.saveCount;
                        m_stats.savedBytes = written;
                        VK_LOG_INFO("PIPELINE-CACHE shutdown-save bytes=%zu",
                                    written);
                    }
                }
            }
        }
        if (it->handle != VK_NULL_HANDLE)
            vkDestroyPipelineCache(device, it->handle, nullptr);
        m_entries.erase(it);
        return;
    }
}

VkPipelineCache pipelineCacheFor(Device& device) {
    return PipelineCacheStore::get().acquire(device);
}

// ---------------------------------------------------------------- 自检

int runPipelineCacheSelfTest() {
    int pass = 0, fail = 0;
    auto check = [&](const char* name, bool ok, const std::string& detail = "") {
        std::printf("PCACHE-CHECK %s %s %s\n", ok ? "PASS" : "FAIL", name,
                    detail.c_str());
        ok ? ++pass : ++fail;
    };

    VkPhysicalDeviceProperties props{};
    props.vendorID = 0x10DE;
    props.deviceID = 0x2484;
    props.driverVersion = 0x8C0000;
    for (int i = 0; i < VK_UUID_SIZE; ++i)
        props.pipelineCacheUUID[i] = static_cast<std::uint8_t>(0xA0 + i);

    CacheFile f;
    fillIdentity(f, props);
    f.payload.assign(512, 0);
    for (std::size_t i = 0; i < f.payload.size(); ++i)
        f.payload[i] = static_cast<std::uint8_t>((i * 37 + 11) & 0xFF);

    const auto bytes = encodeCacheFile(f);
    check("encode_header_size", bytes.size() == kHeaderBytes + f.payload.size(),
          std::to_string(bytes.size()));
    CacheFile back;
    std::string err;
    check("decode_roundtrip",
          decodeCacheFile(bytes.data(), bytes.size(), back, err) &&
          back.payload == f.payload && back.vendorID == props.vendorID &&
          std::memcmp(back.uuid, props.pipelineCacheUUID, VK_UUID_SIZE) == 0,
          err);

    auto truncated = bytes;
    truncated.resize(bytes.size() - 3);
    check("reject_truncated",
          !decodeCacheFile(truncated.data(), truncated.size(), back, err) &&
          err == "truncated", err);

    auto badMagic = bytes;
    badMagic[0] ^= 0xFF;
    check("reject_bad_magic",
          !decodeCacheFile(badMagic.data(), badMagic.size(), back, err) &&
          err == "bad_magic", err);

    auto badVersion = bytes;
    badVersion[4] = 99;
    check("reject_bad_version",
          !decodeCacheFile(badVersion.data(), badVersion.size(), back, err) &&
          err == "bad_version", err);

    auto corrupt = bytes;
    corrupt[kHeaderBytes + 100] ^= 0x5A;
    check("reject_checksum",
          !decodeCacheFile(corrupt.data(), corrupt.size(), back, err) &&
          err == "checksum", err);

    // ⚠ decode 失败时会把 out 清空（避免调用方拿到半份数据），上面几组
    //    reject_* 已经把 back.payload 清掉了 —— 这里必须重新 decode 一次
    //    再比，否则测的是「空 vector 的 checksum」而不是往返一致性。
    CacheFile stable{};
    std::string stableErr;
    check("checksum_stable",
          decodeCacheFile(bytes.data(), bytes.size(), stable, stableErr) &&
          stable.payload == f.payload &&
          cacheChecksum(f.payload.data(), f.payload.size()) ==
          cacheChecksum(stable.payload.data(), stable.payload.size()));

    // 磁盘往返 + 身份绑定 + 损坏回退
    std::error_code ec;
    const fs::path dir = fs::temp_directory_path() / "venn_pcache_selftest";
    fs::remove_all(dir, ec);
    const std::string path = (dir / "pipeline.cache").string();
    const std::size_t written = saveCachePayload(path, props, f.payload);
    check("save_atomic_written", written == bytes.size(),
          std::to_string(written));
    check("no_tmp_left", !fs::exists(path + ".tmp", ec));

    std::vector<std::uint8_t> loaded;
    std::string reason;
    check("load_identity_hit",
          loadCachePayload(path, props, loaded, reason) &&
          loaded == f.payload && reason == "ok", reason);

    VkPhysicalDeviceProperties other = props;
    other.pipelineCacheUUID[0] ^= 0x01;
    check("load_identity_mismatch",
          !loadCachePayload(path, other, loaded, reason) &&
          reason == "identity", reason);

    check("load_no_file",
          !loadCachePayload((dir / "nope.cache").string(), props, loaded,
                            reason) && reason == "no_file", reason);

    {
        std::ofstream bad(path, std::ios::binary | std::ios::trunc);
        bad.write("VPKC", 4);
    }
    check("load_corrupt_fallback",
          !loadCachePayload(path, props, loaded, reason) &&
          reason == "truncated", reason);

    // 空 payload 是合法的（第一次启动还没编译过任何管线）
    CacheFile empty;
    fillIdentity(empty, props);
    const auto emptyBytes = encodeCacheFile(empty);
    check("empty_payload_valid",
          decodeCacheFile(emptyBytes.data(), emptyBytes.size(), back, err) &&
          back.payload.empty(), err);

    fs::remove_all(dir, ec);
    std::printf("PCACHE-TOTAL pass=%d fail=%d\n", pass, fail);
    return fail;
}

} // namespace rhi
