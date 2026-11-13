#pragma once
// ============================================================
// net/Net —— UDP 传输层与包帧（成熟度审视 P2 · 2026-11-12）
//
// ------------------------------------------------------------
// 它补的是什么洞
// ------------------------------------------------------------
// P2 审计：`winsock / ENet / asio / replication` 全零命中 —— 引擎
// 里没有任何「两个进程通过网络说话」的通道。本模块交付**最小可用
// 的传输层骨架**，不是完整多人游戏栈：
//   · UdpSocket —— winsock2 非阻塞 UDP（open / sendTo / recv /
//     close），127.0.0.1 loopback 自测不打扰任何外部网络；
//   · Packet 帧格式 —— magic / version / seq / payload 长度 /
//     FNV 校验，encode/decode 纯函数（不碰 socket，纯 CPU 可测）；
//   · **不做**：可靠重传 / 排序 / 分片 / 加密 —— 那是上一层
//     （session 协议）的事，等复制层真正跑起来再按需加。
//
// ------------------------------------------------------------
// 纪律
// ------------------------------------------------------------
// · **默认零初始化**：不开 winsock、不占端口 —— Editor/Game 的
//   启动路径一个字节都不变。只有显式 `openUdpSocket()` 才
//   WSAStartup。自检走 127.0.0.1。
// · 单向依赖：net 不认识 engine 的任何东西（无 scene / ecs / rhi），
//   上层（将来的 session / replication 服务）单向依赖它。
// · 纯函数帧编解码与 socket 层分离 —— 帧正确性不依赖网络可用。
// ============================================================

#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace net {

// ---- 包帧（纯函数层） ----------------------------------------

constexpr std::uint16_t kPacketMagic = 0x564E;   // "VN"
constexpr std::uint8_t kPacketVersion = 1;
constexpr int kPacketHeaderBytes = 12;           // magic(2)+ver(1)+pad(1)+seq(4)+len(4)... +crc(4) 在尾部? 统一前置：

struct PacketHeader {
    std::uint16_t magic = kPacketMagic;
    std::uint8_t version = kPacketVersion;
    std::uint8_t channel = 0;      // 预留（心跳 / 快照 / 事件分流）
    std::uint32_t seq = 0;         // 发送方递增序号（丢包诊断，不重排）
    std::uint32_t payloadLen = 0;
    std::uint32_t crc = 0;         // payload 的 FNV-1a
};

// 编码：header + payload → 一个连续缓冲。返回空 vector = 参数非法。
std::vector<std::uint8_t> encodePacket(const PacketHeader& h,
                                       const void* payload,
                                       std::uint32_t payloadLen);
// 解码。返回 false 的三种原因（错误码给调用方分级日志）：
//   截断 / magic 版本不符 / crc 不符。
enum class DecodeError : int { Ok = 0, Truncated, BadMagic, BadCrc, Empty };
DecodeError decodePacket(const std::uint8_t* data, std::size_t bytes,
                         PacketHeader& outHeader,
                         std::vector<std::uint8_t>& outPayload);

const char* decodeErrorName(DecodeError e);

// FNV-1a（与 PipelineCache / SceneDelta 同一条实现线）
std::uint32_t fnv1a32(const void* data, std::size_t bytes,
                      std::uint32_t seed = 0x811C9DC5u);

// ---- UDP socket（Windows winsock2，非阻塞） ------------------

struct UdpStats {
    int packetsSent = 0;
    int packetsReceived = 0;
    int sendErrors = 0;
    int recvWouldBlock = 0;     // 非阻塞空轮询次数（心跳节奏的观测量）
    int crcRejected = 0;
};

class UdpSocket {
public:
    UdpSocket() = default;
    ~UdpSocket();   // 自动 close

    UdpSocket(const UdpSocket&) = delete;
    UdpSocket& operator=(const UdpSocket&) = delete;

    // bindPort=0 → 系统分配（客户端用法）；返回 false = winsock 失败。
    // 只在显式调用时才 WSAStartup（见文件头纪律）。
    bool open(unsigned short bindPort = 0);
    void close();
    bool isOpen() const { return m_fd != kInvalidFd; }
    unsigned short localPort() const { return m_localPort; }

    // 非阻塞发送。返回 -1 = socket 未开 / 发送失败。
    int sendTo(const char* ip, unsigned short port,
               const void* data, int bytes);

    // 非阻塞接收。返回值：>0 = 收到字节数；0 = 暂无数据（would-block）；
    // -1 = 错误。远程地址写入 outIp / outPort（可空）。
    int recv(char* buf, int bufCap, char* outIp = nullptr,
             int ipCap = 0, unsigned short* outPort = nullptr);

    const UdpStats& stats() const { return m_stats; }

private:
    static constexpr unsigned long long kInvalidFd = ~0ull;
    unsigned long long m_fd = kInvalidFd;   // SOCKET 句柄（不引 winsock 头）
    unsigned short m_localPort = 0;
    UdpStats m_stats;
};

// ---- 自检 ----------------------------------------------------

// 纯 CPU + loopback 自检。锚点 NET-TEST <name> result=ok/fail，
// 结尾 NET-TOTAL pass=%d fail=%d。
// loopback 失败（防火墙拦 127.0.0.1）单独计 fail 并带 detail ——
// 不会让纯 CPU 帧判据跟着红。
int runNetSelfTest();

} // namespace net
