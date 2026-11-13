#include "animation/LiveLink.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace animation {
namespace {

int g_pass = 0;

int check(bool ok, const char* name, int& failures) {
    if (ok) {
        ++g_pass;
    } else {
        ++failures;
        std::printf("  [FAIL] %s\n", name);
    }
    return ok ? 0 : 1;
}

void putU16(std::vector<uint8_t>& v, uint16_t x) {
    v.push_back(static_cast<uint8_t>(x & 0xFFu));
    v.push_back(static_cast<uint8_t>((x >> 8) & 0xFFu));
}
void putU32(std::vector<uint8_t>& v, uint32_t x) {
    for (int i = 0; i < 4; ++i)
        v.push_back(static_cast<uint8_t>((x >> (8 * i)) & 0xFFu));
}
void putU64(std::vector<uint8_t>& v, uint64_t x) {
    for (int i = 0; i < 8; ++i)
        v.push_back(static_cast<uint8_t>((x >> (8 * i)) & 0xFFu));
}
void putF32(std::vector<uint8_t>& v, float f) {
    uint32_t bits = 0;
    std::memcpy(&bits, &f, 4);
    putU32(v, bits);
}
void putU32At(std::vector<uint8_t>& v, std::size_t at, uint32_t x) {
    for (int i = 0; i < 4 && at + i < v.size(); ++i)
        v[at + i] = static_cast<uint8_t>((x >> (8 * i)) & 0xFFu);
}

struct Reader {
    const uint8_t* p = nullptr;
    std::size_t n = 0;
    std::size_t i = 0;

    bool u16(uint16_t& out) {
        if (i + 2 > n) return false;
        out = static_cast<uint16_t>(p[i]) |
              (static_cast<uint16_t>(p[i + 1]) << 8);
        i += 2;
        return true;
    }
    bool u32(uint32_t& out) {
        if (i + 4 > n) return false;
        out = 0;
        for (int k = 0; k < 4; ++k)
            out |= static_cast<uint32_t>(p[i + k]) << (8 * k);
        i += 4;
        return true;
    }
    bool u64(uint64_t& out) {
        if (i + 8 > n) return false;
        out = 0;
        for (int k = 0; k < 8; ++k)
            out |= static_cast<uint64_t>(p[i + k]) << (8 * k);
        i += 8;
        return true;
    }
    bool f32(float& out) {
        uint32_t bits = 0;
        if (!u32(bits)) return false;
        std::memcpy(&out, &bits, 4);
        return true;
    }
    bool str(std::string& out, uint16_t len) {
        if (i + len > n) return false;
        out.assign(reinterpret_cast<const char*>(p + i), len);
        i += len;
        return true;
    }
};

}  // namespace

const char* liveLinkDecodeErrorName(LiveLinkDecodeError e) {
    switch (e) {
        case LiveLinkDecodeError::Ok:         return "Ok";
        case LiveLinkDecodeError::Truncated:  return "Truncated";
        case LiveLinkDecodeError::BadMagic:   return "BadMagic";
        case LiveLinkDecodeError::BadVersion: return "BadVersion";
        case LiveLinkDecodeError::BadCrc:     return "BadCrc";
        case LiveLinkDecodeError::BadPayload: return "BadPayload";
    }
    return "Unknown";
}

uint32_t liveLinkCrc32(const uint8_t* data, std::size_t bytes) {
    static uint32_t table[256] = {0};
    static bool ready = false;
    if (!ready) {
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t c = i;
            for (int k = 0; k < 8; ++k)
                c = (c & 1u) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
            table[i] = c;
        }
        ready = true;
    }
    uint32_t crc = 0xFFFFFFFFu;
    for (std::size_t i = 0; i < bytes; ++i)
        crc = table[(crc ^ data[i]) & 0xFFu] ^ (crc >> 8);
    return crc ^ 0xFFFFFFFFu;
}

std::vector<uint8_t> encodeLiveLinkPacket(const LiveLinkFrame& frame) {
    std::vector<uint8_t> payload;
    putU64(payload, frame.frameNumber);
    uint64_t timeBits = 0;
    std::memcpy(&timeBits, &frame.timestamp, 8);
    putU64(payload, timeBits);
    const uint16_t subjLen = static_cast<uint16_t>(
        std::min<std::size_t>(frame.subject.size(), 65535u));
    putU16(payload, subjLen);
    payload.insert(payload.end(), frame.subject.begin(),
                   frame.subject.begin() + subjLen);

    const uint16_t boneCount = static_cast<uint16_t>(
        std::min<std::size_t>(frame.bones.size(), 65535u));
    for (uint16_t b = 0; b < boneCount; ++b) {
        const LiveLinkBone& bone = frame.bones[b];
        const uint16_t nameLen = static_cast<uint16_t>(
            std::min<std::size_t>(bone.name.size(), 65535u));
        putU16(payload, nameLen);
        payload.insert(payload.end(), bone.name.begin(),
                       bone.name.begin() + nameLen);
        putF32(payload, bone.translation.x);
        putF32(payload, bone.translation.y);
        putF32(payload, bone.translation.z);
        putF32(payload, bone.rotation.x);
        putF32(payload, bone.rotation.y);
        putF32(payload, bone.rotation.z);
        putF32(payload, bone.rotation.w);
    }

    std::vector<uint8_t> packet;
    packet.reserve(kLiveLinkHeaderBytes + payload.size());
    putU32(packet, kLiveLinkMagic);
    packet.push_back(kLiveLinkVersion);
    packet.push_back(0);                       // flags
    putU16(packet, boneCount);
    putU32(packet, static_cast<uint32_t>(payload.size()));
    putU32(packet, payload.empty()
                       ? 0u
                       : liveLinkCrc32(payload.data(), payload.size()));
    packet.insert(packet.end(), payload.begin(), payload.end());
    return packet;
}

LiveLinkDecodeError decodeLiveLinkPacket(const uint8_t* data,
                                         std::size_t bytes,
                                         LiveLinkFrame& out) {
    if (data == nullptr || bytes < static_cast<std::size_t>(kLiveLinkHeaderBytes))
        return LiveLinkDecodeError::Truncated;
    Reader h{data, kLiveLinkHeaderBytes, 0};
    uint32_t magic = 0;
    h.u32(magic);
    if (magic != kLiveLinkMagic) return LiveLinkDecodeError::BadMagic;
    const uint8_t version = data[4];
    if (version != kLiveLinkVersion) return LiveLinkDecodeError::BadVersion;
    uint16_t boneCount = 0;
    uint32_t payloadLen = 0, crc = 0;
    h.i = 6;
    h.u16(boneCount);
    h.u32(payloadLen);
    h.u32(crc);
    if (payloadLen != bytes - kLiveLinkHeaderBytes)
        return LiveLinkDecodeError::Truncated;
    const uint8_t* payload = data + kLiveLinkHeaderBytes;
    const uint32_t actual = payloadLen
                                ? liveLinkCrc32(payload, payloadLen)
                                : 0u;
    if (actual != crc) return LiveLinkDecodeError::BadCrc;

    Reader r{payload, payloadLen, 0};
    LiveLinkFrame f;
    uint64_t frameNumber = 0, timeBits = 0;
    uint16_t subjLen = 0;
    if (!r.u64(frameNumber) || !r.u64(timeBits) || !r.u16(subjLen) ||
        !r.str(f.subject, subjLen))
        return LiveLinkDecodeError::BadPayload;
    f.frameNumber = frameNumber;
    std::memcpy(&f.timestamp, &timeBits, 8);

    for (uint16_t b = 0; b < boneCount; ++b) {
        LiveLinkBone bone;
        uint16_t nameLen = 0;
        if (!r.u16(nameLen) || !r.str(bone.name, nameLen) ||
            !r.f32(bone.translation.x) || !r.f32(bone.translation.y) ||
            !r.f32(bone.translation.z) || !r.f32(bone.rotation.x) ||
            !r.f32(bone.rotation.y) || !r.f32(bone.rotation.z) ||
            !r.f32(bone.rotation.w))
            return LiveLinkDecodeError::BadPayload;
        f.bones.push_back(std::move(bone));
    }
    if (r.i != r.n) return LiveLinkDecodeError::BadPayload;  // 尾部多余字节
    out = std::move(f);
    return LiveLinkDecodeError::Ok;
}

std::string BoneNameMap::resolve(const std::string& from) const {
    const auto it = m_map.find(from);
    if (it != m_map.end()) return it->second;
    return m_passThrough ? from : std::string();
}

LiveLinkFrame applyBoneNameMap(const LiveLinkFrame& in,
                               const BoneNameMap& names) {
    LiveLinkFrame out;
    out.frameNumber = in.frameNumber;
    out.timestamp = in.timestamp;
    out.subject = in.subject;
    out.bones.reserve(in.bones.size());
    for (const LiveLinkBone& b : in.bones) {
        const std::string resolved = names.resolve(b.name);
        if (resolved.empty()) continue;   // 不直通 = 丢弃未登记骨
        LiveLinkBone nb = b;
        nb.name = resolved;
        out.bones.push_back(std::move(nb));
    }
    return out;
}

void LiveLinkRingBuffer::reset(std::size_t capacity) {
    m_frames.assign(capacity > 0 ? capacity : 1, LiveLinkFrame{});
    m_head = 0;
    m_count = 0;
}

void LiveLinkRingBuffer::push(const LiveLinkFrame& frame) {
    if (m_frames.empty()) reset(1);
    m_frames[m_head] = frame;
    m_head = (m_head + 1) % m_frames.size();
    if (m_count < m_frames.size()) ++m_count;
}

std::vector<LiveLinkFrame> LiveLinkRingBuffer::ordered() const {
    std::vector<LiveLinkFrame> v;
    v.reserve(m_count);
    const std::size_t start =
        (m_head + m_frames.size() - m_count) % m_frames.size();
    for (std::size_t i = 0; i < m_count; ++i)
        v.push_back(m_frames[(start + i) % m_frames.size()]);
    return v;
}

bool LiveLinkRingBuffer::latest(LiveLinkFrame& out) const {
    if (m_count == 0) return false;
    out = m_frames[(m_head + m_frames.size() - 1) % m_frames.size()];
    return true;
}

bool LiveLinkRingBuffer::sampleAt(double t, LiveLinkFrame& outA,
                                  LiveLinkFrame& outB, float& alpha) const {
    alpha = 0.0f;
    if (m_count == 0) return false;
    const std::vector<LiveLinkFrame> v = ordered();
    if (v.size() == 1 || t <= v.front().timestamp) {
        outA = outB = v.front();
        return true;                       // 下界 clamp，不外推
    }
    if (t >= v.back().timestamp) {
        outA = outB = v.back();
        return true;                       // 上界 clamp，不外推
    }
    for (std::size_t i = 0; i + 1 < v.size(); ++i) {
        if (t >= v[i].timestamp && t <= v[i + 1].timestamp) {
            outA = v[i];
            outB = v[i + 1];
            const double span = v[i + 1].timestamp - v[i].timestamp;
            alpha = span > 0.0
                        ? static_cast<float>((t - v[i].timestamp) / span)
                        : 0.0f;
            return true;
        }
    }
    outA = outB = v.back();
    return true;
}

int runLiveLinkSelfTest() {
    int failures = 0;
    g_pass = 0;
    std::printf("LIVE-LINK selftest\n");

    // ① CRC：已知向量 + 确定性。
    const char* hello = "123456789";
    check(liveLinkCrc32(reinterpret_cast<const uint8_t*>(hello), 9) ==
              0xCBF43926u,
          "CRC32 matches standard check value", failures);
    check(liveLinkCrc32(reinterpret_cast<const uint8_t*>(hello), 9) ==
              liveLinkCrc32(reinterpret_cast<const uint8_t*>(hello), 9),
          "CRC32 deterministic", failures);

    // ② 包帧往返：多骨 / 中文骨名 / 非整数时间戳 / subject。
    LiveLinkFrame f;
    f.frameNumber = 1234567890123ull;
    f.timestamp = 12.3456789;
    f.subject = "actor/vega";
    f.bones.push_back({"mixamorig:Hips", glm::vec3(1, 2, 3),
                       glm::quat(0.9f, 0.1f, 0.2f, 0.3f)});
    f.bones.push_back({"骨盆", glm::vec3(-0.5f, 0, 7.25f),
                       glm::quat(1, 0, 0, 0)});
    const std::vector<uint8_t> pkt = encodeLiveLinkPacket(f);
    check(pkt.size() > static_cast<std::size_t>(kLiveLinkHeaderBytes),
          "packet has header + payload", failures);
    LiveLinkFrame decoded;
    const LiveLinkDecodeError e =
        decodeLiveLinkPacket(pkt.data(), pkt.size(), decoded);
    check(e == LiveLinkDecodeError::Ok, "packet decodes Ok", failures);
    check(decoded.frameNumber == f.frameNumber &&
              decoded.timestamp == f.timestamp &&
              decoded.subject == f.subject &&
              decoded.bones.size() == f.bones.size() &&
              decoded.bones[1].name == "骨盆" &&
              decoded.bones[0].translation == f.bones[0].translation &&
              decoded.bones[0].rotation == f.bones[0].rotation,
          "packet roundtrip preserves every field bit-exactly", failures);
    check(encodeLiveLinkPacket(decoded) == pkt,
          "re-encoding decoded frame is byte-identical", failures);

    // ③ 坏包分类：截断 / magic / version / crc / payload。
    std::vector<uint8_t> shortPkt(pkt.begin(), pkt.begin() + 8);
    check(decodeLiveLinkPacket(shortPkt.data(), shortPkt.size(), decoded) ==
              LiveLinkDecodeError::Truncated,
          "short header -> Truncated", failures);
    check(decodeLiveLinkPacket(nullptr, 0, decoded) ==
              LiveLinkDecodeError::Truncated,
          "null buffer -> Truncated", failures);
    std::vector<uint8_t> badMagic = pkt; badMagic[0] ^= 0xFF;
    check(decodeLiveLinkPacket(badMagic.data(), badMagic.size(), decoded) ==
              LiveLinkDecodeError::BadMagic,
          "bad magic -> BadMagic", failures);
    std::vector<uint8_t> badVer = pkt; badVer[4] = 99;
    check(decodeLiveLinkPacket(badVer.data(), badVer.size(), decoded) ==
              LiveLinkDecodeError::BadVersion,
          "bad version -> BadVersion", failures);
    std::vector<uint8_t> badCrc = pkt; badCrc[12] ^= 0x01;
    check(decodeLiveLinkPacket(badCrc.data(), badCrc.size(), decoded) ==
              LiveLinkDecodeError::BadCrc,
          "flipped payload bit -> BadCrc", failures);
    std::vector<uint8_t> badLen = pkt;
    putU32At(badLen, 8, 999999u);
    check(decodeLiveLinkPacket(badLen.data(), badLen.size(), decoded) ==
              LiveLinkDecodeError::Truncated,
          "inconsistent payloadLen -> Truncated", failures);
    std::vector<uint8_t> extra = pkt; extra.push_back(0);
    // 尾部多一字节会让 payloadLen 对不上，仍是 Truncated 而不是越界读。
    check(decodeLiveLinkPacket(extra.data(), extra.size(), decoded) ==
              LiveLinkDecodeError::Truncated,
          "trailing byte does not over-read", failures);

    // 空骨帧也能往返（设备刚连上、还没收到骨骼表）。
    LiveLinkFrame empty;
    empty.frameNumber = 7;
    empty.timestamp = 0.5;
    empty.subject = "no-bones";
    const std::vector<uint8_t> ep = encodeLiveLinkPacket(empty);
    LiveLinkFrame emptyOut;
    check(decodeLiveLinkPacket(ep.data(), ep.size(), emptyOut) ==
              LiveLinkDecodeError::Ok &&
              emptyOut.bones.empty() && emptyOut.subject == "no-bones",
          "zero-bone frame roundtrip", failures);

    // ④ 骨名映射：显式表 + 直通 / 丢弃两种策略。
    BoneNameMap pass(true);
    pass.add("mixamorig:Hips", "pelvis");
    check(pass.has("mixamorig:Hips") &&
              pass.resolve("mixamorig:Hips") == "pelvis" &&
              pass.resolve("unknown") == "unknown" && pass.size() == 1,
          "explicit mapping with pass-through", failures);
    BoneNameMap strict(false);
    strict.add("mixamorig:Hips", "pelvis");
    check(strict.resolve("unknown").empty(),
          "strict map rejects unmapped bone", failures);
    const LiveLinkFrame remapped = applyBoneNameMap(f, pass);
    check(remapped.bones.size() == 2 &&
              remapped.bones[0].name == "pelvis" &&
              remapped.bones[1].name == "骨盆" &&
              remapped.timestamp == f.timestamp &&
              remapped.frameNumber == f.frameNumber,
          "applyBoneNameMap preserves transforms and timing", failures);
    const LiveLinkFrame strictOut = applyBoneNameMap(f, strict);
    check(strictOut.bones.size() == 1 && strictOut.bones[0].name == "pelvis",
          "strict map drops unregistered bones", failures);

    // ⑤ 环形缓冲：容量、覆盖最旧、时间序、插值与 clamp。
    LiveLinkRingBuffer rb(3);
    check(rb.capacity() == 3 && rb.empty() && rb.size() == 0,
          "ring buffer starts empty", failures);
    for (uint64_t i = 0; i < 5; ++i) {
        LiveLinkFrame t;
        t.frameNumber = i;
        t.timestamp = static_cast<double>(i) * 0.5;
        rb.push(t);
    }
    check(rb.size() == 3, "ring buffer caps at capacity", failures);
    const std::vector<LiveLinkFrame> ord = rb.ordered();
    check(ord.size() == 3 && ord[0].frameNumber == 2 &&
              ord[1].frameNumber == 3 && ord[2].frameNumber == 4,
          "oldest frame is evicted, order is chronological", failures);
    LiveLinkFrame latest;
    check(rb.latest(latest) && latest.frameNumber == 4,
          "latest() returns newest frame", failures);
    LiveLinkFrame a, b;
    float alpha = -1.0f;
    check(rb.sampleAt(1.25, a, b, alpha) && a.frameNumber == 2 &&
              b.frameNumber == 3 && std::fabs(alpha - 0.5f) < 1.0e-6f,
          "sampleAt interpolates with correct alpha", failures);
    check(rb.sampleAt(-100.0, a, b, alpha) && a.frameNumber == 2 &&
              alpha == 0.0f,
          "sampleAt clamps below oldest (no extrapolation)", failures);
    check(rb.sampleAt(100.0, a, b, alpha) && a.frameNumber == 4 &&
              alpha == 0.0f,
          "sampleAt clamps above newest (no extrapolation)", failures);
    LiveLinkRingBuffer rb2(3);
    for (uint64_t i = 0; i < 5; ++i) {
        LiveLinkFrame t;
        t.frameNumber = i;
        t.timestamp = static_cast<double>(i) * 0.5;
        rb2.push(t);
    }
    check(rb.ordered()[0].frameNumber == rb2.ordered()[0].frameNumber &&
              rb.latest(latest) && latest.timestamp == 2.0,
          "ring buffer behavior is bit-deterministic", failures);

    std::printf("LIVELINK-TOTAL pass=%d fail=%d\n", g_pass, failures);
    return failures;
}

}  // namespace animation
