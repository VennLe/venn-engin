#include "net/Replication.h"
#include "net/Net.h"   // fnv1a32

#include <cstdio>
#include <cstring>

namespace net {

bool ReplicationState::addField(const std::string& name) {
    if (name.empty() || find(name) != nullptr) return false;
    m_fields.push_back(Field{name, {}, false});
    return true;
}

ReplicationState::Field* ReplicationState::find(const std::string& name) {
    for (auto& f : m_fields)
        if (f.name == name) return &f;
    return nullptr;
}

const ReplicationState::Field* ReplicationState::find(
    const std::string& name) const {
    for (const auto& f : m_fields)
        if (f.name == name) return &f;
    return nullptr;
}

bool ReplicationState::set(const std::string& name, const void* data,
                           std::uint32_t len) {
    Field* f = find(name);
    if (!f) return false;
    // 值逐位相同 → 不标 dirty（「增量」的语义本体：没变化就不发）
    if (f->value.size() == len &&
        (len == 0 || std::memcmp(f->value.data(), data, len) == 0))
        return true;
    f->value.assign(static_cast<const std::uint8_t*>(data),
                    static_cast<const std::uint8_t*>(data) + len);
    f->dirty = true;
    return true;
}

bool ReplicationState::get(const std::string& name,
                           std::vector<std::uint8_t>& out) const {
    const Field* f = find(name);
    if (!f) return false;
    out = f->value;
    return true;
}

std::vector<std::uint8_t> ReplicationState::encodeSnapshot() const {
    // 帧格式：u32 nFields, 然后 nFields × (u32 nameLen, name,
    // u32 valLen, val)。小端；字段顺序 = 注册顺序（确定性红线）。
    std::vector<std::uint8_t> out;
    auto putU32 = [&out](std::uint32_t v) {
        for (int i = 0; i < 4; ++i)
            out.push_back(static_cast<std::uint8_t>(v >> (8 * i)));
    };
    putU32(static_cast<std::uint32_t>(m_fields.size()));
    for (const auto& f : m_fields) {
        putU32(static_cast<std::uint32_t>(f.name.size()));
        out.insert(out.end(), f.name.begin(), f.name.end());
        putU32(static_cast<std::uint32_t>(f.value.size()));
        out.insert(out.end(), f.value.begin(), f.value.end());
    }
    return out;
}

bool ReplicationState::applySnapshot(
    const std::vector<std::uint8_t>& bytes) {
    if (bytes.size() < 4) return false;
    auto getU32 = [&bytes](std::size_t& at, std::uint32_t& out) -> bool {
        if (at + 4 > bytes.size()) return false;
        out = 0;
        for (int i = 0; i < 4; ++i)
            out |= static_cast<std::uint32_t>(bytes[at + i]) << (8 * i);
        at += 4;
        return true;
    };
    std::size_t at = 0;
    std::uint32_t n = 0;
    if (!getU32(at, n) || n > 4096) return false;
    m_fields.clear();
    for (std::uint32_t i = 0; i < n; ++i) {
        std::uint32_t nameLen = 0, valLen = 0;
        if (!getU32(at, nameLen) || nameLen > 256) return false;
        if (at + nameLen > bytes.size()) return false;
        std::string name(reinterpret_cast<const char*>(&bytes[at]),
                         nameLen);
        at += nameLen;
        if (!getU32(at, valLen) || valLen > 64u * 1024u) return false;
        if (at + valLen > bytes.size()) return false;
        Field f;
        f.name = std::move(name);
        f.value.assign(bytes.begin() + at, bytes.begin() + at + valLen);
        at += valLen;
        m_fields.push_back(std::move(f));
    }
    return true;
}

std::vector<std::uint8_t> ReplicationState::collectDelta() {
    // 子集帧：u32 nDirty × 同快照条目（只含 dirty 字段）。
    std::vector<std::uint8_t> out;
    auto putU32 = [&out](std::uint32_t v) {
        for (int i = 0; i < 4; ++i)
            out.push_back(static_cast<std::uint8_t>(v >> (8 * i)));
    };
    std::uint32_t n = 0;
    for (const auto& f : m_fields)
        if (f.dirty) ++n;
    putU32(n);
    for (auto& f : m_fields) {
        if (!f.dirty) continue;
        putU32(static_cast<std::uint32_t>(f.name.size()));
        out.insert(out.end(), f.name.begin(), f.name.end());
        putU32(static_cast<std::uint32_t>(f.value.size()));
        out.insert(out.end(), f.value.begin(), f.value.end());
        f.dirty = false;   // 收走即清零（「自上次收走以来」的语义）
    }
    return out;
}

bool ReplicationState::applyDelta(const std::vector<std::uint8_t>& bytes) {
    if (bytes.size() < 4) return false;
    std::size_t at = 0;
    auto getU32 = [&bytes](std::size_t& a, std::uint32_t& v) -> bool {
        if (a + 4 > bytes.size()) return false;
        v = 0;
        for (int i = 0; i < 4; ++i)
            v |= static_cast<std::uint32_t>(bytes[a + i]) << (8 * i);
        a += 4;
        return true;
    };
    std::uint32_t n = 0;
    if (!getU32(at, n) || n > 4096) return false;
    for (std::uint32_t i = 0; i < n; ++i) {
        std::uint32_t nameLen = 0, valLen = 0;
        if (!getU32(at, nameLen) || nameLen > 256) return false;
        if (at + nameLen > bytes.size()) return false;
        std::string name(reinterpret_cast<const char*>(&bytes[at]),
                         nameLen);
        at += nameLen;
        if (!getU32(at, valLen) || valLen > 64u * 1024u) return false;
        if (at + valLen > bytes.size()) return false;
        Field* f = find(name);
        if (!f) return false;   // 未知字段 = 两端契约失配，炸出来
        f->value.assign(bytes.begin() + at, bytes.begin() + at + valLen);
        at += valLen;
    }
    return true;
}

std::uint32_t ReplicationState::digest() const {
    std::uint32_t h = 0x811C9DC5u;
    for (const auto& f : m_fields) {
        h = fnv1a32(f.name.data(), f.name.size(), h);
        const std::uint32_t len = static_cast<std::uint32_t>(f.value.size());
        h = fnv1a32(&len, 4, h);
        h = fnv1a32(f.value.data(), f.value.size(), h);
    }
    return h;
}

int ReplicationState::dirtyCount() const {
    int n = 0;
    for (const auto& f : m_fields)
        if (f.dirty) ++n;
    return n;
}

// ------------------------------------------------------------ 自检

namespace {

int g_pass = 0, g_fail = 0;

void check(const char* name, bool ok, const char* detail = "") {
    ++(ok ? g_pass : g_fail);
    std::printf("REPL-TEST %s result=%s %s\n", name,
                ok ? "ok" : "fail", detail);
}

} // namespace

int runReplicationSelfTest() {
    g_pass = g_fail = 0;

    // ① 快照 roundtrip：两实例 digest 逐位一致
    {
        ReplicationState a, b;
        a.addField("hp");
        a.addField("pos");
        const float pos[3] = {1.5f, 2.5f, 3.5f};
        const int hp = 87;
        a.set("hp", &hp, 4);
        a.set("pos", pos, 12);
        b.applySnapshot(a.encodeSnapshot());
        char d[48];
        std::snprintf(d, sizeof d, "a=%08x b=%08x", a.digest(), b.digest());
        check("snapshot_roundtrip_digest",
              a.digest() == b.digest() && b.fieldCount() == 2, d);
    }
    // ② 增量：只改 hp → delta 只含 hp，应用后 digest 一致
    {
        ReplicationState a, b;
        a.addField("hp"); a.addField("pos"); a.addField("vel");
        b.addField("hp"); b.addField("pos"); b.addField("vel");
        const int hp = 100;
        const float pos[3] = {1, 2, 3};
        a.set("hp", &hp, 4);
        a.set("pos", pos, 12);
        // 先把两端同步到基线
        b.applySnapshot(a.encodeSnapshot());
        a.collectDelta();   // 清掉基线的 dirty
        // 改一个字段
        const int hp2 = 42;
        a.set("hp", &hp2, 4);
        check("delta_one_field_dirty", a.dirtyCount() == 1);
        const auto delta = a.collectDelta();
        check("delta_collected_clears", a.dirtyCount() == 0);
        b.applyDelta(delta);
        char d[48];
        std::snprintf(d, sizeof d, "a=%08x b=%08x", a.digest(), b.digest());
        check("delta_apply_matches", a.digest() == b.digest(), d);
    }
    // ③ 相同值重写不标 dirty（「没变化就不发」的语义本体）
    {
        ReplicationState a;
        a.addField("hp");
        const int hp = 50;
        a.set("hp", &hp, 4);
        a.collectDelta();
        a.set("hp", &hp, 4);   // 同值重写
        check("same_value_not_dirty", a.dirtyCount() == 0);
    }
    // ④ 未知字段 / 重复注册 → 显式失败
    {
        ReplicationState a;
        check("dup_field_rejected", a.addField("x") && !a.addField("x"));
        std::vector<std::uint8_t> out;
        check("unknown_field_get_fails", !a.get("nope", out));
        // 手造带未知字段的 delta
        std::vector<std::uint8_t> fake{0, 0, 0, 1, 3, 0, 0, 0, 'b', 'a',
                                       'd', 0, 0, 0};
        check("unknown_delta_field_fails", !a.applyDelta(fake));
    }
    // ⑤ 确定性：同操作序列两实例 digest 逐位一致
    {
        auto build = [] {
            ReplicationState s;
            s.addField("a"); s.addField("b"); s.addField("c");
            const std::uint64_t v = 0x1122334455667788ull;
            s.set("b", &v, 8);
            const char str[] = "hello";
            s.set("c", str, sizeof str);
            return s;
        };
        ReplicationState x = build(), y = build();
        check("deterministic_digest",
              x.digest() == y.digest() && x.digest() != 0x811C9DC5u);
    }
    // ⑥ 脏数据快照 → 拒绝（截断 / 垃圾头）
    {
        ReplicationState a;
        check("garbage_snapshot_rejected",
              !a.applySnapshot({0xFF, 0xFF, 0xFF, 0xFF, 0x00}));
        check("short_snapshot_rejected", !a.applySnapshot({1, 2, 3}));
    }

    std::printf("REPL-TOTAL pass=%d fail=%d\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}

} // namespace net
