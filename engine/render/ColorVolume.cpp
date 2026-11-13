#include "render/ColorVolume.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <string>

namespace render {
namespace {

constexpr float kEps = 1.0e-5f;

// D65 白点：所有三套原色共用，保证色域转换不引入白点漂移。
const glm::vec2 kD65{0.3127f, 0.3290f};

struct PrimarySet {
    glm::vec2 r, g, b;
};

PrimarySet primarySet(ColorPrimaries p) {
    switch (p) {
        case ColorPrimaries::Bt2020:
            return {{0.708f, 0.292f}, {0.170f, 0.797f}, {0.131f, 0.046f}};
        case ColorPrimaries::DisplayP3:
            return {{0.680f, 0.320f}, {0.265f, 0.690f}, {0.150f, 0.060f}};
        case ColorPrimaries::Bt709:
        default:
            return {{0.640f, 0.330f}, {0.300f, 0.600f}, {0.150f, 0.060f}};
    }
}

// 3x3 求逆（手写，不依赖 glm 的扩展头，MinGW / MSVC 一条路径）。
bool invert3(const glm::mat3& m, glm::mat3& out) {
    const float a = m[0][0], b = m[1][0], c = m[2][0];
    const float d = m[0][1], e = m[1][1], f = m[2][1];
    const float g = m[0][2], h = m[1][2], i = m[2][2];
    const float A = (e * i - f * h), B = -(d * i - f * g), C = (d * h - e * g);
    const float det = a * A + b * B + c * C;
    if (std::fabs(det) < 1.0e-12f) return false;
    const float s = 1.0f / det;
    // 伴随矩阵 adj(M) = cofactor(M)ᵀ 的数学行主序是
    //   [ A, ch-bi, bf-ce ]
    //   [ B, ai-cg, cd-af ]
    //   [ C, bg-ah, ae-bd ]
    // glm::mat3 以列为主：out[col][row] = adj[row][col]，这里必须**转置**
    // 着写。曾经直接按行填进去，得到的是 (M⁻¹)ᵀ，结果白点被映到
    // 一个莫名其妙的位置，且三套原色全错 —— 自检第一条就抓到了。
    out[0][0] = A * s;                out[1][0] = (c * h - b * i) * s; out[2][0] = (b * f - c * e) * s;
    out[0][1] = B * s;                out[1][1] = (a * i - c * g) * s; out[2][1] = (c * d - a * f) * s;
    out[0][2] = C * s;                out[1][2] = (b * g - a * h) * s; out[2][2] = (a * e - b * d) * s;
    return true;
}

float clamp01(float v) { return v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v); }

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

bool nearMat(const glm::mat3& a, const glm::mat3& b, float eps) {
    for (int c = 0; c < 3; ++c)
        for (int r = 0; r < 3; ++r)
            if (std::fabs(a[c][r] - b[c][r]) > eps) return false;
    return true;
}

}  // namespace

const char* colorPrimariesName(ColorPrimaries p) {
    switch (p) {
        case ColorPrimaries::Bt2020:   return "BT.2020";
        case ColorPrimaries::DisplayP3: return "Display-P3";
        default:                      return "BT.709";
    }
}

const char* colorTransferName(ColorTransfer t) {
    switch (t) {
        case ColorTransfer::Pq:     return "PQ/ST2084";
        case ColorTransfer::Linear: return "Linear";
        default:                   return "sRGB";
    }
}

glm::mat3 primariesToXyz(ColorPrimaries p) {
    const PrimarySet s = primarySet(p);
    // X 的三列 = R/G/B 的 (x, y, z)，z = 1 - x - y。
    glm::mat3 X;
    X[0] = glm::vec3(s.r.x, s.r.y, 1.0f - s.r.x - s.r.y);
    X[1] = glm::vec3(s.g.x, s.g.y, 1.0f - s.g.x - s.g.y);
    X[2] = glm::vec3(s.b.x, s.b.y, 1.0f - s.b.x - s.b.y);

    const glm::vec3 W(kD65.x / kD65.y, 1.0f,
                      (1.0f - kD65.x - kD65.y) / kD65.y);
    glm::mat3 inv;
    if (!invert3(X, inv)) return glm::mat3(1.0f);
    const glm::vec3 scale = inv * W;
    glm::mat3 m;
    m[0] = X[0] * scale.x;
    m[1] = X[1] * scale.y;
    m[2] = X[2] * scale.z;
    return m;
}

glm::mat3 xyzToPrimaries(ColorPrimaries p) {
    glm::mat3 inv;
    if (!invert3(primariesToXyz(p), inv)) return glm::mat3(1.0f);
    return inv;
}

glm::mat3 colorConversionMatrix(ColorPrimaries from, ColorPrimaries to) {
    if (from == to) return glm::mat3(1.0f);
    return xyzToPrimaries(to) * primariesToXyz(from);
}

float pqOetf(float linearNits) {
    const float L = clamp01(linearNits);
    constexpr float m1 = 0.1593017578125f;
    constexpr float m2 = 78.84375f;
    constexpr float c1 = 0.8359375f;
    constexpr float c2 = 18.8515625f;
    constexpr float c3 = 18.6875f;
    const float p = std::pow(L, m1);
    const float v = (c1 + c2 * p) / (1.0f + c3 * p);
    return clamp01(std::pow(v, m2));
}

float pqEotf(float code) {
    const float V = clamp01(code);
    constexpr float m1 = 0.1593017578125f;
    constexpr float m2 = 78.84375f;
    constexpr float c1 = 0.8359375f;
    constexpr float c2 = 18.8515625f;
    constexpr float c3 = 18.6875f;
    const float p = std::pow(V, 1.0f / m2);
    const float denom = c2 - c3 * p;
    if (denom <= 1.0e-6f) return 1.0f;
    return clamp01(std::pow(std::max(0.0f, p - c1) / denom, 1.0f / m1));
}

float srgbOetf(float linear) {
    const float L = clamp01(linear);
    return L <= 0.0031308f ? 12.92f * L
                           : 1.055f * std::pow(L, 1.0f / 2.4f) - 0.055f;
}

float srgbEotf(float code) {
    const float V = clamp01(code);
    return V <= 0.04045f ? V / 12.92f
                         : std::pow((V + 0.055f) / 1.055f, 2.4f);
}

float encodeTransfer(ColorTransfer t, float linear) {
    switch (t) {
        case ColorTransfer::Pq:     return pqOetf(linear);
        case ColorTransfer::Linear: return clamp01(linear);
        default:                   return srgbOetf(linear);
    }
}

float decodeTransfer(ColorTransfer t, float code) {
    switch (t) {
        case ColorTransfer::Pq:     return pqEotf(code);
        case ColorTransfer::Linear: return clamp01(code);
        default:                   return srgbEotf(code);
    }
}

bool Hdr10Metadata::valid() const {
    const auto in01 = [](float v) { return v >= 0.0f && v <= 1.0f; };
    if (!in01(redPrimary.x) || !in01(redPrimary.y)) return false;
    if (!in01(greenPrimary.x) || !in01(greenPrimary.y)) return false;
    if (!in01(bluePrimary.x) || !in01(bluePrimary.y)) return false;
    if (!in01(whitePoint.x) || !in01(whitePoint.y)) return false;
    if (!(maxLuminance > 0.0f) || !(minLuminance >= 0.0f)) return false;
    if (maxLuminance <= minLuminance) return false;
    if (maxContentLightLevel < 0.0f || maxFrameAverageLightLevel < 0.0f)
        return false;
    return true;
}

std::string serializeHdr10Metadata(const Hdr10Metadata& m) {
    char buf[512];
    std::snprintf(buf, sizeof(buf),
                  "rx=%.6f;ry=%.6f;gx=%.6f;gy=%.6f;bx=%.6f;by=%.6f;"
                  "wx=%.6f;wy=%.6f;maxL=%.6f;minL=%.6f;maxCLL=%.6f;maxFALL=%.6f",
                  m.redPrimary.x, m.redPrimary.y,
                  m.greenPrimary.x, m.greenPrimary.y,
                  m.bluePrimary.x, m.bluePrimary.y,
                  m.whitePoint.x, m.whitePoint.y,
                  m.maxLuminance, m.minLuminance,
                  m.maxContentLightLevel, m.maxFrameAverageLightLevel);
    return std::string(buf);
}

bool parseHdr10Metadata(const std::string& text, Hdr10Metadata& out) {
    std::map<std::string, float> kv;
    std::size_t pos = 0;
    while (pos < text.size()) {
        const std::size_t semi = text.find(';', pos);
        const std::string part = text.substr(
            pos, semi == std::string::npos ? std::string::npos : semi - pos);
        const std::size_t eq = part.find('=');
        if (eq == std::string::npos) return false;
        char* end = nullptr;
        const float v = std::strtof(part.c_str() + eq + 1, &end);
        if (end == part.c_str() + eq + 1) return false;
        kv[part.substr(0, eq)] = v;
        if (semi == std::string::npos) break;
        pos = semi + 1;
    }
    const char* keys[] = {"rx", "ry", "gx", "gy", "bx", "by", "wx", "wy",
                          "maxL", "minL", "maxCLL", "maxFALL"};
    for (const char* k : keys)
        if (kv.find(k) == kv.end()) return false;

    Hdr10Metadata m;
    m.redPrimary = {kv["rx"], kv["ry"]};
    m.greenPrimary = {kv["gx"], kv["gy"]};
    m.bluePrimary = {kv["bx"], kv["by"]};
    m.whitePoint = {kv["wx"], kv["wy"]};
    m.maxLuminance = kv["maxL"];
    m.minLuminance = kv["minL"];
    m.maxContentLightLevel = kv["maxCLL"];
    m.maxFrameAverageLightLevel = kv["maxFALL"];
    if (!m.valid()) return false;
    out = m;
    return true;
}

HdrOutputDecision negotiateHdrOutput(const HdrSurfaceCaps& caps,
                                     bool userWantsHdr) {
    HdrOutputDecision d;
    if (!userWantsHdr) {
        d.reason = "user disabled HDR output";
        return d;
    }
    if (caps.surfaceBits < 10) {
        d.reason = "8-bit surface: HDR10 requires 10-bit per channel";
        return d;
    }
    if (!caps.hdrColorSpaceAvailable) {
        d.reason = "no HDR10_ST2084 surface color space";
        return d;
    }
    if (!caps.displayIsHdr) {
        d.reason = "display reports SDR only";
        return d;
    }
    if (!caps.hdrMetadataExtAvailable) {
        d.reason = "VK_EXT_hdr_metadata unavailable; static metadata cannot "
                   "be reported";
        return d;
    }
    d.hdr10 = true;
    d.primaries = ColorPrimaries::Bt2020;
    d.transfer = ColorTransfer::Pq;
    d.reason = "10-bit HDR10_ST2084 surface with metadata extension";
    return d;
}

int runColorVolumeSelfTest() {
    int failures = 0;
    g_pass = 0;
    std::printf("COLOR-VOLUME selftest\n");

    // ① 白点归一：三套原色把 (1,1,1) 都映到 D65，且 Y 恰为 1。
    for (ColorPrimaries p : {ColorPrimaries::Bt709, ColorPrimaries::Bt2020,
                             ColorPrimaries::DisplayP3}) {
        const glm::vec3 w = primariesToXyz(p) * glm::vec3(1.0f);
        check(std::fabs(w.y - 1.0f) < 1.0e-4f &&
              std::fabs(w.x - 0.9504559f) < 1.0e-3f &&
              std::fabs(w.z - 1.0890578f) < 1.0e-3f,
              "primariesToXyz maps white to D65", failures);
    }

    // ② 正逆矩阵与自转换。
    const glm::mat3 I(1.0f);
    for (ColorPrimaries p : {ColorPrimaries::Bt709, ColorPrimaries::Bt2020,
                             ColorPrimaries::DisplayP3}) {
        check(nearMat(xyzToPrimaries(p) * primariesToXyz(p), I, 2.0e-4f),
              "xyzToPrimaries * primariesToXyz == I", failures);
        check(nearMat(colorConversionMatrix(p, p), I, 1.0e-6f),
              "identity conversion is exactly I", failures);
    }
    check(nearMat(colorConversionMatrix(ColorPrimaries::Bt2020,
                                        ColorPrimaries::Bt709) *
                      colorConversionMatrix(ColorPrimaries::Bt709,
                                            ColorPrimaries::Bt2020),
                  I, 5.0e-4f),
          "BT.709 -> BT.2020 -> BT.709 roundtrip", failures);

    // ③ 广色域确实更宽：709 的纯红在 2020 里不是 (1,0,0)。
    const glm::vec3 red709In2020 =
        colorConversionMatrix(ColorPrimaries::Bt709,
                              ColorPrimaries::Bt2020) * glm::vec3(1, 0, 0);
    check(std::fabs(red709In2020.y) > 1.0e-3f ||
          std::fabs(red709In2020.z) > 1.0e-3f,
          "gamut conversion is non-trivial", failures);

    // ④ PQ / sRGB 往返与单调性。
    for (float v : {0.0f, 0.1f, 0.25f, 0.5f, 0.75f, 1.0f}) {
        check(std::fabs(pqEotf(pqOetf(v)) - v) < 2.0e-5f,
              "PQ OETF/EOTF roundtrip", failures);
        check(std::fabs(srgbEotf(srgbOetf(v)) - v) < kEps,
              "sRGB OETF/EOTF roundtrip", failures);
    }
    check(pqOetf(0.2f) < pqOetf(0.5f) && pqOetf(0.5f) < pqOetf(0.9f),
          "PQ strictly increasing", failures);
    check(std::fabs(srgbOetf(0.0031308f - 1.0e-7f) -
                    srgbOetf(0.0031308f + 1.0e-7f)) < 1.0e-4f,
          "sRGB piecewise junction is continuous", failures);
    for (ColorTransfer t : {ColorTransfer::Srgb, ColorTransfer::Pq,
                            ColorTransfer::Linear}) {
        check(std::fabs(decodeTransfer(t, encodeTransfer(t, 0.37f)) - 0.37f) <
                  2.0e-5f,
              "encodeTransfer/decodeTransfer roundtrip", failures);
    }
    // 注意：ST 2084 在 L=0 的**理论码值**不是位级 0（c1^m2 ≈ 7e-7），
    // 量化时才当 0。所以夹取判据要比「等于定义域端点」，不能硬写 0/1。
    check(pqOetf(-1.0f) == pqOetf(0.0f) &&
              pqOetf(2.0f) == pqOetf(1.0f) &&
              std::fabs(pqOetf(1.0f) - 1.0f) < 1.0e-5f,
          "PQ clamps out-of-domain input to endpoint codes", failures);

    // ⑤ 元数据契约。
    Hdr10Metadata meta;
    meta.maxContentLightLevel = 1000.0f;
    meta.maxFrameAverageLightLevel = 400.0f;
    check(meta.valid(), "default HDR10 metadata valid", failures);
    const std::string text = serializeHdr10Metadata(meta);
    Hdr10Metadata parsed;
    check(parseHdr10Metadata(text, parsed) &&
              serializeHdr10Metadata(parsed) == text,
          "HDR10 metadata serialize/parse roundtrip is byte-exact", failures);
    check(!parseHdr10Metadata("rx=0.7;garbage", parsed),
          "malformed metadata rejected", failures);
    Hdr10Metadata bad = meta;
    bad.maxLuminance = 0.0f;
    check(!bad.valid(), "invalid mastering luminance rejected", failures);

    // ⑥ 能力协商：只有四项全齐才敢开 HDR10。
    HdrSurfaceCaps caps;
    caps.surfaceBits = 10;
    caps.hdrColorSpaceAvailable = true;
    caps.hdrMetadataExtAvailable = true;
    caps.displayIsHdr = true;
    check(negotiateHdrOutput(caps, true).hdr10 &&
              negotiateHdrOutput(caps, true).primaries ==
                  ColorPrimaries::Bt2020 &&
              negotiateHdrOutput(caps, true).transfer == ColorTransfer::Pq,
          "full HDR10 caps negotiate HDR10/BT.2020/PQ", failures);
    check(!negotiateHdrOutput(caps, false).hdr10,
          "user opt-out keeps SDR", failures);
    HdrSurfaceCaps b8 = caps; b8.surfaceBits = 8;
    check(!negotiateHdrOutput(b8, true).hdr10,
          "8-bit surface falls back to SDR", failures);
    HdrSurfaceCaps noExt = caps; noExt.hdrMetadataExtAvailable = false;
    check(!negotiateHdrOutput(noExt, true).hdr10,
          "missing hdr metadata extension falls back to SDR", failures);
    HdrSurfaceCaps sdr = caps; sdr.displayIsHdr = false;
    check(!negotiateHdrOutput(sdr, true).hdr10,
          "SDR display falls back to SDR", failures);
    const HdrOutputDecision a = negotiateHdrOutput(caps, true);
    const HdrOutputDecision b = negotiateHdrOutput(caps, true);
    check(a.hdr10 == b.hdr10 && a.reason == b.reason,
          "negotiation is deterministic", failures);

    std::printf("COLOR-TOTAL pass=%d fail=%d\n", g_pass, failures);
    return failures;
}

}  // namespace render
