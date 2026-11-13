#pragma once
// ============================================================
// animation/LiveLink —— 外部动捕帧的缓冲 / 骨名重映射 / 包帧契约（P3）
//
// ------------------------------------------------------------
// 它补的是什么洞
// ------------------------------------------------------------
// 审计 §4 P3「Live Link」在库里零命中。引擎现在的动画只能来自磁盘上
// 的 clip：外部动捕、面捕、虚拟制片推流进来的一帧帧骨骼数据既没有
// 落脚点，也没有「这帧属于哪个 subject、骨名对不对得上、时间戳怎么
// 对齐」的约定。本模块先把**数据契约**钉死，让接 UDP / OpenXR / 厂商
// SDK 变成"填一个 LiveLinkFrame"，而不是在 AnimatorSystem 里散一堆
// 临时 map。
//
// ------------------------------------------------------------
// 边界（不撒谎）
// ------------------------------------------------------------
// 本轮交付**纯 CPU 的帧缓冲 + 骨名重映射 + 二进制包帧编解码**。
// 不接真实 socket、不接 Unreal LiveLink 协议、不接运行时求值链、
// 不做时间外推（超界一律 clamp，避免预测出抖动的假姿势）。这几项
// 在交付文档 §5 明确顺延。opt-in：不调用时现有动画链逐位不变。
//
// 包帧格式（小端，kLiveLinkHeaderBytes = 16）
// ------------------------------------------------------------
//   [0..3]  magic 'VNLK' (0x564E4C4B)
//   [4]     version
//   [5]     flags（保留）
//   [6..7]  boneCount
//   [8..11] payloadLen
//   [12..15] crc32(payload)
//   payload: frameNumber(u64) | timestampBits(u64) | subjectLen(u16)
//            | subject | 每骨 nameLen(u16) | name | t(3×f32) | q(4×f32)
// 逐字节读写，不依赖结构体对齐 / 宿主字节序；double 按位搬运。
// ============================================================

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace animation {

constexpr uint32_t kLiveLinkMagic = 0x564E4C4Bu;  // 'VNLK'
constexpr uint8_t kLiveLinkVersion = 1;
constexpr int kLiveLinkHeaderBytes = 16;

struct LiveLinkBone {
    std::string name;
    glm::vec3 translation{0.0f};
    glm::quat rotation{1.0f, 0.0f, 0.0f, 0.0f};
};

struct LiveLinkFrame {
    uint64_t frameNumber = 0;
    double timestamp = 0.0;
    std::string subject;
    std::vector<LiveLinkBone> bones;
};

enum class LiveLinkDecodeError : int {
    Ok = 0,
    Truncated,
    BadMagic,
    BadVersion,
    BadCrc,
    BadPayload,
};

const char* liveLinkDecodeErrorName(LiveLinkDecodeError e);

uint32_t liveLinkCrc32(const uint8_t* data, std::size_t bytes);

std::vector<uint8_t> encodeLiveLinkPacket(const LiveLinkFrame& frame);
LiveLinkDecodeError decodeLiveLinkPacket(const uint8_t* data,
                                         std::size_t bytes,
                                         LiveLinkFrame& out);

// ------------------------------------------------------------
// 骨名重映射
// ------------------------------------------------------------
// 外部 DCC 的骨名（"mixamorig:Hips" / "root"）与引擎骨架（"pelvis"）
// 对不上是 Live Link 落地的第一道坎。显式表驱动，禁止模糊匹配：
// 猜错骨名的后果是"角色忽然劈叉"，比直接不认这一帧更难查。
class BoneNameMap {
public:
    // 未映射的骨名：passThrough=true 原样保留，false 则丢弃。
    explicit BoneNameMap(bool passThrough = true)
        : m_passThrough(passThrough) {}

    void add(const std::string& from, const std::string& to) {
        m_map[from] = to;
    }
    bool has(const std::string& from) const {
        return m_map.find(from) != m_map.end();
    }
    // 未命中且不允许直通时返回空串。
    std::string resolve(const std::string& from) const;
    std::size_t size() const { return m_map.size(); }
    bool passThrough() const { return m_passThrough; }

private:
    std::map<std::string, std::string> m_map;
    bool m_passThrough = true;
};

LiveLinkFrame applyBoneNameMap(const LiveLinkFrame& in,
                               const BoneNameMap& names);

// ------------------------------------------------------------
// 环形帧缓冲
// ------------------------------------------------------------
// 固定容量，满了覆盖最旧帧（动捕掉包 / 卡顿时不能无限吃内存）。
// sampleAt() 给出 [a, b] 两帧与插值系数，时间超界时 **clamp** 到
// 首 / 尾并把 alpha 置 0 —— 明确不做外推。
class LiveLinkRingBuffer {
public:
    explicit LiveLinkRingBuffer(std::size_t capacity = 4) { reset(capacity); }

    void reset(std::size_t capacity);
    void push(const LiveLinkFrame& frame);
    std::size_t size() const { return m_count; }
    std::size_t capacity() const { return m_frames.size(); }
    bool empty() const { return m_count == 0; }

    // 按时间升序导出（0 = 最旧）。
    std::vector<LiveLinkFrame> ordered() const;
    bool latest(LiveLinkFrame& out) const;
    bool sampleAt(double t, LiveLinkFrame& outA, LiveLinkFrame& outB,
                  float& alpha) const;

private:
    std::vector<LiveLinkFrame> m_frames;
    std::size_t m_head = 0;   // 下一个写入位置
    std::size_t m_count = 0;
};

int runLiveLinkSelfTest();

}  // namespace animation
