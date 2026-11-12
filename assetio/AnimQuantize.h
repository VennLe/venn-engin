#pragma once
// ============================================================
// assetio/AnimQuantize —— P3 动画关键帧量化（误差有界）+ 常量轨折叠
//
// 与 AnimOps 的分工：
//   `AnimOps::reduceTrack` = **删冗余键**（时间轴上的重复帧），
//   `AnimQuantize`         = **压每个键的位宽**（值本身）。
//   两者正交、可叠加，顺序固定为「先抽帧、再量化」：抽帧后键少了，
//   量化的绝对收益按剩余键算，误差评估也不被大量重复键稀释。
//
// 为什么现在能做而 `AnimOps.h` 当年说「不做量化」：
//   那句话的前提是「运行时 `assets::AnimTrack` 是 float，采样器直接
//   slerp/lerp，量化会变成格式变了、运行时没变」。本模块**不改变
//   `.vmesh` 格式，也不改运行时采样器**：量化产物是独立的
//   `QuantizedClip`（离线/流式用的紧凑表示），要用时由
//   `dequantizeClip()` 还原成原来的 `SourceClip` → `AnimTrack`。
//   也就是说压缩发生在**存储与传输层**，采样层一行不动，
//   老资产继续可读（设计文档 §7「保持读取兼容」）。
//
// 三种编码（每个键）：
//   · Rotation 48-bit：smallest-three，省掉绝对值最大的那个分量，
//     其余三个各 16 bit；省掉的分量由单位四元数约束反解。
//   · Rotation 32-bit：同上但各 10 bit，2 bit 存 omit 下标，塞进 u32。
//   · Translation / Scale 48-bit：每分量 16 bit + 每轨 min/max 范围。
//   · 常量轨：整条轨只存一个值，连时间轴都不存。
//
// ⚠ 误差有界：量化是**逐键**算子，而 slerp / lerp 对端点误差不放大
//   （凸组合），所以逐键最大误差就是整条轨在任意采样时刻的误差上界。
//   `maxRotationErrorDeg()` / `maxVectorError()` 提供可断言的实测值。
// ⚠ q 与 -q 同一个旋转：编码前统一符号（省掉的分量取非负），否则
//   相邻键会在 ±q 之间跳，反解出完全相反的旋转。
// ============================================================

#include "assetio/SourceModel.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace assetio {

struct QuantizeOptions {
    int rotationBits = 48;   // 48 或 32；其它值退化为 48
    int positionBits = 16;   // 目前只实现 16
    bool constantFold = true;
    // 常量轨判定：旋转角 < 0.01°、向量差 < 1e-6。
    float constantRotDeg = 0.01f;
    float constantVecEps = 1.0e-6f;
};

struct QuantizedTrack {
    int joint = -1;
    int path = 0;            // 与 SourceTrack::path 同值
    bool step = false;
    bool constant = false;   // 整条轨只有一个值
    int wordsPerKey = 0;     // 0 = 常量轨
    int rotationBits = 48;

    std::vector<float> times;
    std::vector<std::uint32_t> words;  // 打包后的键，长度 = keys*wordsPerKey
    glm::vec4 constantValue{0.0f};    // 常量轨的唯一值（未量化，直接保真）
    glm::vec3 rangeMin{0.0f};         // T/S 的每轨范围
    glm::vec3 rangeMax{0.0f};

    // 头 = joint/path/step/constant/wordsPerKey/rotationBits 共 20 字节。
    // ⚠ 常量轨只存一个 vec4；T/S 才需要 rangeMin/Max。把这两项算进
    //   「每轨固定 48 字节」会让短轨的统计变成「压完反而更胖」——
    //   那是统计口径的假象，会误导压缩率判断。
    static constexpr std::size_t kHeaderBytes = 20;
    std::size_t byteSize() const {
        if (constant) return kHeaderBytes + sizeof(glm::vec4);
        return kHeaderBytes + (path == 1 ? 0 : 24) +
               times.size() * sizeof(float) +
               words.size() * sizeof(std::uint32_t);
    }
};

struct QuantizedClip {
    std::string name;
    float duration = 0.0f;   // ⚠ 与 AnimOps 同一条纪律：压缩不缩时长
    std::vector<QuantizedTrack> tracks;
};

struct QuantizeStats {
    std::size_t keysIn = 0;
    std::size_t keysOut = 0;          // 常量轨折叠后实际要存的键数
    std::size_t tracksIn = 0;
    std::size_t constantTracks = 0;
    std::size_t rotationTracks = 0;
    std::size_t vectorTracks = 0;
    std::size_t bytesIn = 0;
    std::size_t bytesOut = 0;
    float maxRotErrDeg = 0.0f;
    float maxPosErr = 0.0f;
    float maxScaleErr = 0.0f;
    float compressionRatio() const {
        return bytesIn == 0 ? 1.0f :
               static_cast<float>(bytesOut) / static_cast<float>(bytesIn);
    }
};

QuantizeStats quantizeTrack(const SourceTrack& src, QuantizedTrack& dst,
                            const QuantizeOptions& opt = {});
void dequantizeTrack(const QuantizedTrack& src, SourceTrack& dst);

QuantizeStats quantizeClip(const SourceClip& src, QuantizedClip& dst,
                           const QuantizeOptions& opt = {});
void dequantizeClip(const QuantizedClip& src, SourceClip& dst);

std::size_t bytesOf(const SourceClip& c);
std::size_t bytesOf(const QuantizedClip& c);

// 往返误差实测：两条轨 times 长度相同，逐键比较（旋转取最短弧角度）。
float maxRotationErrorDeg(const SourceTrack& a, const SourceTrack& b);
float maxVectorError(const SourceTrack& a, const SourceTrack& b);

} // namespace assetio
