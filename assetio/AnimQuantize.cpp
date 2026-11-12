// ============================================================
// assetio/AnimQuantize.cpp —— P3 量化实现
// ============================================================

#include "assetio/AnimQuantize.h"
#include "assetio/AnimOps.h"        // quatAngleDeg：唯一一份四元数夹角

#include <algorithm>
#include <cmath>

#include <glm/gtc/quaternion.hpp>

namespace assetio {

namespace {

constexpr float kInvSqrt2 = 0.70710678118654752f;
constexpr float kU16Max = 65535.0f;
constexpr float kU10Max = 1023.0f;

float clamp01(float v) { return std::min(1.0f, std::max(0.0f, v)); }

std::uint16_t pack16(float unit) {
    return static_cast<std::uint16_t>(
        std::lround(clamp01(unit) * kU16Max));
}
float unpack16(std::uint16_t v) {
    return static_cast<float>(v) / kU16Max;
}

// 分量值域 [-1/sqrt2, +1/sqrt2] → [0,1]
std::uint16_t packComponent16(float c) {
    return pack16(c * kInvSqrt2 + 0.5f);
}
float unpackComponent16(std::uint16_t v) {
    return (unpack16(v) - 0.5f) / kInvSqrt2;
}
std::uint32_t packComponent10(float c) {
    return static_cast<std::uint32_t>(
               std::lround(clamp01(c * kInvSqrt2 + 0.5f) * kU10Max)) &
           0x3ffu;
}
float unpackComponent10(std::uint32_t v) {
    return (static_cast<float>(v & 0x3ffu) / kU10Max - 0.5f) / kInvSqrt2;
}

// 与运行时 `assets::sampleTrack` 同语义的离线采样（误差评估要用它，
// 不能用「抽帧器自己的那份近似」—— 那是 AnimOps.cpp 里踩过的坑）。
glm::vec4 sampleAt(const SourceTrack& t, float time) {
    if (t.times.empty()) return glm::vec4(0.0f);
    if (time <= t.times.front()) return t.values.front();
    if (time >= t.times.back()) return t.values.back();
    const auto it = std::upper_bound(t.times.begin(), t.times.end(), time);
    const std::size_t i = static_cast<std::size_t>(it - t.times.begin());
    const float t0 = t.times[i - 1], t1 = t.times[i];
    const float span = t1 - t0;
    float u = span > 1e-9f ? (time - t0) / span : 0.0f;
    if (t.step) u = 0.0f;
    const glm::vec4& a = t.values[i - 1];
    const glm::vec4& b = t.values[i];
    if (t.path == 1) {
        const glm::quat q = glm::slerp(glm::quat(a.w, a.x, a.y, a.z),
                                       glm::quat(b.w, b.x, b.y, b.z), u);
        return glm::vec4(q.x, q.y, q.z, q.w);
    }
    return a + (b - a) * u;
}

bool isConstant(const SourceTrack& t, const QuantizeOptions& opt) {
    if (!opt.constantFold || t.values.empty()) return false;
    const glm::vec4& first = t.values.front();
    for (std::size_t i = 1; i < t.values.size(); ++i) {
        if (t.path == 1) {
            if (quatAngleDeg(first, t.values[i]) > opt.constantRotDeg)
                return false;
        } else {
            if (glm::length(glm::vec3(t.values[i] - first)) >
                opt.constantVecEps)
                return false;
        }
    }
    return true;
}

// smallest-three：返回 (omit 下标, 其余三分量按原下标升序)。
int smallestThree(const glm::vec4& raw, float out[3]) {
    glm::vec4 q = glm::normalize(raw);
    int omit = 0;
    for (int i = 1; i < 4; ++i)
        if (std::fabs(q[i]) > std::fabs(q[omit])) omit = i;
    // q 与 -q 是同一个旋转：统一让被省掉的分量为非负。
    if (q[omit] < 0.0f) q = -q;
    int k = 0;
    for (int i = 0; i < 4; ++i)
        if (i != omit) out[k++] = q[i];
    return omit;
}

glm::vec4 rebuildQuat(int omit, const float c[3]) {
    const float sum = c[0] * c[0] + c[1] * c[1] + c[2] * c[2];
    glm::vec4 q(0.0f);
    q[omit] = std::sqrt(std::max(0.0f, 1.0f - sum));
    int k = 0;
    for (int i = 0; i < 4; ++i)
        if (i != omit) q[i] = c[k++];
    return glm::normalize(q);
}

} // namespace

std::size_t bytesOf(const SourceClip& c) {
    std::size_t n = 0;
    for (const SourceTrack& t : c.tracks)
        n += t.times.size() * sizeof(float) +
             t.values.size() * sizeof(glm::vec4);
    return n;
}

std::size_t bytesOf(const QuantizedClip& c) {
    std::size_t n = 0;
    for (const QuantizedTrack& t : c.tracks) n += t.byteSize();
    return n;
}

float maxRotationErrorDeg(const SourceTrack& a, const SourceTrack& b) {
    float worst = 0.0f;
    for (float t : a.times)
        worst = std::max(worst, quatAngleDeg(sampleAt(a, t), sampleAt(b, t)));
    return worst;
}

float maxVectorError(const SourceTrack& a, const SourceTrack& b) {
    float worst = 0.0f;
    for (float t : a.times)
        worst = std::max(worst,
                         glm::length(glm::vec3(sampleAt(a, t) -
                                               sampleAt(b, t))));
    return worst;
}

QuantizeStats quantizeTrack(const SourceTrack& src, QuantizedTrack& dst,
                            const QuantizeOptions& opt) {
    QuantizeStats st;
    st.tracksIn = 1;
    st.keysIn = src.times.size();
    st.bytesIn = src.times.size() * sizeof(float) +
                 src.values.size() * sizeof(glm::vec4);

    dst = QuantizedTrack{};
    dst.joint = src.joint;
    dst.path = src.path;
    dst.step = src.step;
    dst.rotationBits = (opt.rotationBits == 32) ? 32 : 48;

    if (isConstant(src, opt)) {
        dst.constant = true;
        dst.constantValue = src.values.front();
        st.constantTracks = 1;
        st.keysOut = 0;
        st.bytesOut = dst.byteSize();
        return st;   // 常量轨直接存原始值，误差严格 0
    }

    const std::size_t keys = std::min(src.times.size(), src.values.size());
    dst.times.assign(src.times.begin(), src.times.begin() + keys);
    st.keysOut = keys;

    if (src.path == 1) {   // ---- Rotation ----
        ++st.rotationTracks;
        dst.wordsPerKey = (dst.rotationBits == 32) ? 1 : 2;
        dst.words.assign(keys * static_cast<std::size_t>(dst.wordsPerKey), 0u);
        for (std::size_t i = 0; i < keys; ++i) {
            float c[3] = {0, 0, 0};
            const int omit = smallestThree(src.values[i], c);
            if (dst.rotationBits == 32) {
                dst.words[i] = packComponent10(c[0]) |
                               (packComponent10(c[1]) << 10) |
                               (packComponent10(c[2]) << 20) |
                               (static_cast<std::uint32_t>(omit) << 30);
            } else {
                const std::size_t w = i * 2;
                dst.words[w] = static_cast<std::uint32_t>(packComponent16(c[0])) |
                               (static_cast<std::uint32_t>(packComponent16(c[1]))
                                << 16);
                dst.words[w + 1] =
                    static_cast<std::uint32_t>(packComponent16(c[2])) |
                    (static_cast<std::uint32_t>(omit) << 16);
            }
        }
    } else {               // ---- Translation / Scale ----
        ++st.vectorTracks;
        dst.wordsPerKey = 2;
        dst.words.assign(keys * 2, 0u);
        glm::vec3 lo(1e30f), hi(-1e30f);
        for (std::size_t i = 0; i < keys; ++i) {
            const glm::vec3 v(src.values[i]);
            lo = glm::min(lo, v);
            hi = glm::max(hi, v);
        }
        dst.rangeMin = lo;
        dst.rangeMax = hi;
        const glm::vec3 span = hi - lo;
        for (std::size_t i = 0; i < keys; ++i) {
            const glm::vec3 v(src.values[i]);
            std::uint16_t q[3];
            for (int k = 0; k < 3; ++k)
                q[k] = pack16(span[k] > 0.0f ? (v[k] - lo[k]) / span[k]
                                             : 0.0f);
            const std::size_t w = i * 2;
            dst.words[w] = static_cast<std::uint32_t>(q[0]) |
                           (static_cast<std::uint32_t>(q[1]) << 16);
            dst.words[w + 1] = static_cast<std::uint32_t>(q[2]);
        }
    }

    st.bytesOut = dst.byteSize();

    // 实测往返误差（不是理论上界）：解回 SourceTrack 后用与运行时同语义
    // 的插值逐时刻比较。逐键算子 + 凸组合 ⇒ 这也是任意时刻的误差上界。
    SourceTrack back;
    dequantizeTrack(dst, back);
    if (src.path == 1) st.maxRotErrDeg = maxRotationErrorDeg(src, back);
    else if (src.path == 0) st.maxPosErr = maxVectorError(src, back);
    else st.maxScaleErr = maxVectorError(src, back);
    return st;
}

void dequantizeTrack(const QuantizedTrack& src, SourceTrack& dst) {
    dst = SourceTrack{};
    dst.joint = src.joint;
    dst.path = src.path;
    dst.step = src.step;
    if (src.constant) {
        dst.times.push_back(0.0f);
        dst.values.push_back(src.constantValue);
        return;
    }
    const std::size_t keys = src.times.size();
    dst.times = src.times;
    dst.values.assign(keys, glm::vec4(0.0f));
    const int wpk = std::max(1, src.wordsPerKey);
    for (std::size_t i = 0; i < keys; ++i) {
        const std::size_t w = i * static_cast<std::size_t>(wpk);
        if (w >= src.words.size()) break;
        if (src.path == 1) {
            float c[3];
            int omit;
            if (src.rotationBits == 32) {
                const std::uint32_t v = src.words[w];
                c[0] = unpackComponent10(v);
                c[1] = unpackComponent10(v >> 10);
                c[2] = unpackComponent10(v >> 20);
                omit = static_cast<int>(v >> 30) & 3;
            } else {
                const std::uint32_t a = (w + 1 < src.words.size())
                                            ? src.words[w + 1] : 0u;
                c[0] = unpackComponent16(
                    static_cast<std::uint16_t>(src.words[w] & 0xffffu));
                c[1] = unpackComponent16(
                    static_cast<std::uint16_t>(src.words[w] >> 16));
                c[2] = unpackComponent16(
                    static_cast<std::uint16_t>(a & 0xffffu));
                omit = static_cast<int>((a >> 16) & 3u);
            }
            dst.values[i] = rebuildQuat(omit, c);
        } else {
            const std::uint32_t a = src.words[w];
            const std::uint32_t b = (w + 1 < src.words.size())
                                        ? src.words[w + 1] : 0u;
            const std::uint16_t q[3] = {
                static_cast<std::uint16_t>(a & 0xffffu),
                static_cast<std::uint16_t>(a >> 16),
                static_cast<std::uint16_t>(b & 0xffffu)};
            const glm::vec3 span = src.rangeMax - src.rangeMin;
            glm::vec4 v(0.0f, 0.0f, 0.0f, src.path == 2 ? 1.0f : 0.0f);
            for (int k = 0; k < 3; ++k)
                v[k] = src.rangeMin[k] + unpack16(q[k]) * span[k];
            dst.values[i] = v;
        }
    }
}

QuantizeStats quantizeClip(const SourceClip& src, QuantizedClip& dst,
                           const QuantizeOptions& opt) {
    QuantizeStats total;
    dst = QuantizedClip{};
    dst.name = src.name;
    dst.duration = src.duration;   // ⚠ 压缩不缩时长
    dst.tracks.resize(src.tracks.size());
    for (std::size_t i = 0; i < src.tracks.size(); ++i) {
        const QuantizeStats one =
            quantizeTrack(src.tracks[i], dst.tracks[i], opt);
        total.keysIn += one.keysIn;
        total.keysOut += one.keysOut;
        total.tracksIn += one.tracksIn;
        total.constantTracks += one.constantTracks;
        total.rotationTracks += one.rotationTracks;
        total.vectorTracks += one.vectorTracks;
        total.maxRotErrDeg = std::max(total.maxRotErrDeg, one.maxRotErrDeg);
        total.maxPosErr = std::max(total.maxPosErr, one.maxPosErr);
        total.maxScaleErr = std::max(total.maxScaleErr, one.maxScaleErr);
    }
    total.bytesIn = bytesOf(src);
    total.bytesOut = bytesOf(dst);
    return total;
}

void dequantizeClip(const QuantizedClip& src, SourceClip& dst) {
    dst = SourceClip{};
    dst.name = src.name;
    dst.duration = src.duration;
    dst.tracks.resize(src.tracks.size());
    for (std::size_t i = 0; i < src.tracks.size(); ++i)
        dequantizeTrack(src.tracks[i], dst.tracks[i]);
}

} // namespace assetio
