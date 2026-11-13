#pragma once
// ============================================================
// net/Replication —— 状态复制契约（成熟度审视 P2 · 2026-11-12）
//
// ------------------------------------------------------------
// 它补的是什么洞
// ------------------------------------------------------------
// P2 审计的另一半：网络不只是「能收发包」，还要有「复制什么、
// 怎么算变化」的**契约**。多人游戏的所有权判定、预测回滚、
// 存档快照，底层都是同一件事：把一份键值状态做成
//   · 快照（全量，带确定性摘要）
//   · 增量（只发 dirty 字段）
//   · 摘要（对拍两端是否一致）
// 本模块把这个「可复制状态」的形状一次定死，纯 CPU、零 socket ——
// 网络层（Net.h）与复制层可以分开测。
//
// ------------------------------------------------------------
// 为什么是「注册字段 + 字节级值」而不是反射/序列化整个组件
// ------------------------------------------------------------
// 反射整个组件 = 把引擎的内存布局当成网络协议（改一个成员顺序，
// 两端不兼容）。显式注册（`addField("hp", ...)`）才是协议：
// 字段名即契约，两端各自实现读写，引擎怎么改内存都不影响线上字节。
//
// 纪律
// ------------------------------------------------------------
// · 值统一为**字节 + 显式长度**（上层自己 pack float / int / vec）。
//   引擎不猜类型 —— 类型猜错是多人游戏最经典的静默失配。
// · digest = FNV-1a over (name, len, bytes) 序列：与 SceneDelta /
//   PipelineCache 同一条实现线，可跨进程对拍。
// · 同输入 → 同 digest，逐位（自检钉死）。
// ============================================================

#include <cstdint>
#include <string>
#include <vector>

namespace net {

class ReplicationState {
public:
    // 注册一个字段（建立契约；之后 set / delta 都按名字索引）。
    // 重复注册返回 false（拼写错误要炸出来，不是覆盖）。
    bool addField(const std::string& name);

    // 写值 + 标 dirty。字段不存在返回 false。
    // 值相同（逐字节）也标 dirty？**不** —— 没变化就不发，
    // 这条是「增量」的语义本体。返回 false = 字段不存在。
    bool set(const std::string& name, const void* data, std::uint32_t len);

    // 读当前值。返回 false = 字段不存在。lenOut 给出字节数。
    bool get(const std::string& name, std::vector<std::uint8_t>& out) const;

    // ---- 全量快照 ----
    // 编码：nFields × (nameLen, name, valLen, val)。确定性顺序 = 注册顺序。
    std::vector<std::uint8_t> encodeSnapshot() const;
    // 解码到本实例（清空后重建）。字段集合不一致返回 false。
    bool applySnapshot(const std::vector<std::uint8_t>& bytes);

    // ---- 增量 ----
    // 自上次 collectDelta() 以来 dirty 的字段。收走后 dirty 清零。
    std::vector<std::uint8_t> collectDelta();
    // 应用增量（只含 dirty 字段的同格式子集）。未知字段返回 false。
    bool applyDelta(const std::vector<std::uint8_t>& bytes);

    // ---- 摘要 ----
    // FNV-1a over (name, len, bytes) 序列（注册顺序）。
    // 两端 digest 相同 → 状态一致（概率意义上 —— 32 位 FNV 的
    // 碰撞率对本用途（一致性观测，不是安全）足够）。
    std::uint32_t digest() const;

    int fieldCount() const { return static_cast<int>(m_fields.size()); }
    int dirtyCount() const;

private:
    struct Field {
        std::string name;
        std::vector<std::uint8_t> value;
        bool dirty = false;
    };
    Field* find(const std::string& name);
    const Field* find(const std::string& name) const;

    std::vector<Field> m_fields;
};

// 纯 CPU 自检。锚点 REPL-TEST <name> result=ok/fail，
// 结尾 REPL-TOTAL pass=%d fail=%d。
int runReplicationSelfTest();

} // namespace net
