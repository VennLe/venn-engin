#include "net/Net.h"
#include "core/Logger.h"

#include <cstdio>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#pragma comment(lib, "ws2_32.lib")
#endif

namespace net {

// ------------------------------------------------------------ 帧编解码

std::uint32_t fnv1a32(const void* data, std::size_t bytes,
                      std::uint32_t seed) {
    const auto* p = static_cast<const std::uint8_t*>(data);
    std::uint32_t h = seed;
    for (std::size_t i = 0; i < bytes; ++i) {
        h ^= p[i];
        h *= 0x01000193u;
    }
    return h;
}

std::vector<std::uint8_t> encodePacket(const PacketHeader& h,
                                       const void* payload,
                                       std::uint32_t payloadLen) {
    if (payload == nullptr && payloadLen > 0) return {};
    if (payloadLen > 64u * 1024u) return {};   // 超过 UDP 常规 MTU 上限
    PacketHeader hd = h;
    hd.magic = kPacketMagic;
    hd.version = kPacketVersion;
    hd.payloadLen = payloadLen;
    hd.crc = payloadLen > 0
                 ? fnv1a32(payload, payloadLen)
                 : fnv1a32("", 0);
    std::vector<std::uint8_t> out(16 + payloadLen);
    auto* o = out.data();
    // 小端序列化（双方同为 x86/ARM-LE；字节序谈判是 session 层的事）
    std::memcpy(o + 0, &hd.magic, 2);
    o[2] = hd.version;
    o[3] = hd.channel;
    std::memcpy(o + 4, &hd.seq, 4);
    std::memcpy(o + 8, &hd.payloadLen, 4);
    std::memcpy(o + 12, &hd.crc, 4);
    if (payloadLen > 0)
        std::memcpy(o + 16, payload, payloadLen);
    return out;
}

DecodeError decodePacket(const std::uint8_t* data, std::size_t bytes,
                         PacketHeader& outHeader,
                         std::vector<std::uint8_t>& outPayload) {
    // ⚠ 语义：Empty 只表示「根本没有数据」。给了几个字节但连 16B 头
    //   都不够，这是**截断帧**，不是空包 —— AI 排障时两者的处置完全不同
    //   （空包 = 对端没发；截断 = 发到一半 / 粘包拆错）。早期把两者
    //   合并成 Empty，`frame_short_cut` 自检因此红。
    if (data == nullptr || bytes == 0) return DecodeError::Empty;
    if (bytes < 16) return DecodeError::Truncated;
    std::uint16_t magic = 0;
    std::memcpy(&magic, data + 0, 2);
    if (magic != kPacketMagic) return DecodeError::BadMagic;
    if (data[2] != kPacketVersion) return DecodeError::BadMagic;
    std::uint32_t len = 0, crc = 0, seq = 0;
    std::memcpy(&seq, data + 4, 4);
    std::memcpy(&len, data + 8, 4);
    std::memcpy(&crc, data + 12, 4);
    if (len > 64u * 1024u) return DecodeError::Truncated;
    if (bytes < 16u + len) return DecodeError::Truncated;
    const std::uint32_t actual =
        len > 0 ? fnv1a32(data + 16, len) : fnv1a32("", 0);
    if (actual != crc) return DecodeError::BadCrc;
    outHeader.magic = magic;
    outHeader.version = data[2];
    outHeader.channel = data[3];
    outHeader.seq = seq;
    outHeader.payloadLen = len;
    outHeader.crc = crc;
    outPayload.assign(data + 16, data + 16 + len);
    return DecodeError::Ok;
}

const char* decodeErrorName(DecodeError e) {
    switch (e) {
        case DecodeError::Ok: return "ok";
        case DecodeError::Truncated: return "truncated";
        case DecodeError::BadMagic: return "bad_magic";
        case DecodeError::BadCrc: return "bad_crc";
        case DecodeError::Empty: return "empty";
    }
    return "?";
}

// ------------------------------------------------------------ UDP socket

UdpSocket::~UdpSocket() { close(); }

bool UdpSocket::open(unsigned short bindPort) {
#ifdef _WIN32
    WSADATA wsa{};
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return false;
    SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == INVALID_SOCKET) { WSACleanup(); return false; }
    // 非阻塞
    u_long nb = 1;
    ioctlsocket(s, FIONBIO, &nb);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons(bindPort);
    if (bind(s, reinterpret_cast<sockaddr*>(&addr), sizeof addr) ==
        SOCKET_ERROR) {
        closesocket(s);
        WSACleanup();
        return false;
    }
    sockaddr_in bound{};
    int blen = sizeof bound;
    if (getsockname(s, reinterpret_cast<sockaddr*>(&bound), &blen) == 0)
        m_localPort = ntohs(bound.sin_port);
    m_fd = static_cast<unsigned long long>(s);
    return true;
#else
    (void)bindPort;
    return false;   // P2 范围 = Windows；多平台是审计的收口项
#endif
}

void UdpSocket::close() {
#ifdef _WIN32
    if (m_fd != kInvalidFd) {
        closesocket(static_cast<SOCKET>(m_fd));
        m_fd = kInvalidFd;
        WSACleanup();
    }
#endif
}

int UdpSocket::sendTo(const char* ip, unsigned short port,
                      const void* data, int bytes) {
#ifdef _WIN32
    if (m_fd == kInvalidFd || !ip || !data || bytes <= 0) return -1;
    sockaddr_in to{};
    to.sin_family = AF_INET;
    to.sin_port = htons(port);
    if (inet_pton(AF_INET, ip, &to.sin_addr.s_addr) != 1) return -1;
    const int r = sendto(static_cast<SOCKET>(m_fd),
                         static_cast<const char*>(data), bytes, 0,
                         reinterpret_cast<sockaddr*>(&to), sizeof to);
    if (r == SOCKET_ERROR) { ++m_stats.sendErrors; return -1; }
    ++m_stats.packetsSent;
    return r;
#else
    (void)ip; (void)port; (void)data; (void)bytes;
    return -1;
#endif
}

int UdpSocket::recv(char* buf, int bufCap, char* outIp, int ipCap,
                    unsigned short* outPort) {
#ifdef _WIN32
    if (m_fd == kInvalidFd || !buf || bufCap <= 0) return -1;
    sockaddr_in from{};
    int flen = sizeof from;
    const int r = recvfrom(static_cast<SOCKET>(m_fd), buf, bufCap, 0,
                           reinterpret_cast<sockaddr*>(&from), &flen);
    if (r == SOCKET_ERROR) {
        const int err = WSAGetLastError();
        if (err == WSAEWOULDBLOCK) { ++m_stats.recvWouldBlock; return 0; }
        return -1;
    }
    ++m_stats.packetsReceived;
    if (outIp && ipCap > 0)
        inet_ntop(AF_INET, &from.sin_addr, outIp, ipCap);
    if (outPort) *outPort = ntohs(from.sin_port);
    return r;
#else
    (void)buf; (void)bufCap; (void)outIp; (void)ipCap; (void)outPort;
    return -1;
#endif
}

// ------------------------------------------------------------ 自检

namespace {

int g_pass = 0, g_fail = 0;

void check(const char* name, bool ok, const char* detail = "") {
    ++(ok ? g_pass : g_fail);
    std::printf("NET-TEST %s result=%s %s\n", name,
                ok ? "ok" : "fail", detail);
}

} // namespace

int runNetSelfTest() {
    g_pass = g_fail = 0;

    // ---- 帧编解码（纯 CPU）----
    // ① roundtrip：header 字段 + payload 逐位还原
    {
        const char payload[] = "venn-net-p2-roundtrip";
        PacketHeader h;
        h.seq = 42;
        h.channel = 3;
        const auto pkt = encodePacket(h, payload,
                                      sizeof payload);
        PacketHeader h2;
        std::vector<std::uint8_t> pl2;
        const DecodeError e = decodePacket(pkt.data(), pkt.size(), h2, pl2);
        check("frame_roundtrip",
              e == DecodeError::Ok && h2.seq == 42 && h2.channel == 3 &&
                  pl2.size() == sizeof payload &&
                  std::memcmp(pl2.data(), payload, sizeof payload) == 0,
              decodeErrorName(e));
    }
    // ② 空 payload 合法（心跳包就是它）
    {
        PacketHeader h;
        h.seq = 1;
        const auto pkt = encodePacket(h, nullptr, 0);
        PacketHeader h2;
        std::vector<std::uint8_t> pl2;
        check("frame_empty_payload",
              decodePacket(pkt.data(), pkt.size(), h2, pl2) ==
                  DecodeError::Ok && pl2.empty());
    }
    // ③ 篡改一个字节 → BadCrc
    {
        const char payload[] = "corrupt-me";
        const auto pkt = encodePacket(PacketHeader{}, payload, sizeof payload);
        std::vector<std::uint8_t> bad = pkt;
        bad[bad.size() - 1] ^= 0x01;
        PacketHeader h2;
        std::vector<std::uint8_t> pl2;
        check("frame_corruption_detected",
              decodePacket(bad.data(), bad.size(), h2, pl2) ==
                  DecodeError::BadCrc);
    }
    // ④ 截断 → Truncated；空输入 → Empty
    {
        PacketHeader h;
        std::vector<std::uint8_t> pl;
        check("frame_truncated",
              decodePacket(nullptr, 0, h, pl) == DecodeError::Empty);
        const auto pkt = encodePacket(PacketHeader{}, "12345678", 8);
        check("frame_short_cut",
              decodePacket(pkt.data(), 10, h, pl) == DecodeError::Truncated);
    }
    // ⑤ 大小端敏感字段稳定（seq=0xDEADBEEF roundtrip）
    {
        PacketHeader h;
        h.seq = 0xDEADBEEFu;
        const auto pkt = encodePacket(h, "x", 1);
        PacketHeader h2;
        std::vector<std::uint8_t> pl2;
        decodePacket(pkt.data(), pkt.size(), h2, pl2);
        check("frame_seq_u32_roundtrip", h2.seq == 0xDEADBEEFu);
    }

    // ---- loopback（真 socket，127.0.0.1）----
    // 失败只红 loopback 判据，帧判据不受影响。
    {
        UdpSocket a, b;
        if (a.open(0) && b.open(0)) {
            const char msg[] = "venn-loopback";
            const auto pkt = encodePacket(PacketHeader{}, msg, sizeof msg);
            const int sent = a.sendTo("127.0.0.1", b.localPort(),
                                      pkt.data(),
                                      static_cast<int>(pkt.size()));
            char buf[512];
            char fromIp[64] = {0};
            unsigned short fromPort = 0;
            int got = 0;
            for (int spin = 0; spin < 200 && got == 0; ++spin) {
                got = b.recv(buf, sizeof buf, fromIp, sizeof fromIp,
                             &fromPort);
            }
            PacketHeader h2;
            std::vector<std::uint8_t> pl2;
            const DecodeError e =
                got > 0 ? decodePacket(reinterpret_cast<std::uint8_t*>(buf),
                                       got, h2, pl2)
                        : DecodeError::Empty;
            check("loopback_roundtrip",
                  sent > 0 && e == DecodeError::Ok &&
                      pl2.size() == sizeof msg &&
                      std::memcmp(pl2.data(), msg, sizeof msg) == 0,
                  got > 0 ? decodeErrorName(e) : "no_packet");
            check("loopback_stats_counted",
                  b.stats().packetsReceived >= 1);
        } else {
            // loopback 不可用（沙箱 / 防火墙）：显式红 + detail，
            // 不抛异常不崩溃 —— 环境差异要可判定，不是不可测。
            check("loopback_roundtrip", false, "socket_open_failed");
            check("loopback_stats_counted", false, "socket_open_failed");
        }
    }

    std::printf("NET-TOTAL pass=%d fail=%d\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}

} // namespace net
