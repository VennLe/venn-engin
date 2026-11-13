#pragma once
// ============================================================
// render/ColorVolume —— HDR10 / 广色域的**色彩契约层**（成熟度审视 P3）
//
// ------------------------------------------------------------
// 它补的是什么洞
// ------------------------------------------------------------
// 审计 §4 P3「HDR10 输出与广色域」在库里零命中。引擎今天只有一条
// 8-bit sRGB / BT.709 的隐含约定：后处理一路写到 swapchain，谁也没
// 显式说过「这一帧的数字到底是什么意思」。结果就是三处各写一半：
//   · 曝光把线性光变成"某个范围"
//   · tonemap 把它压进 [0,1]
//   · swapchain 按 sRGB 解释
// 只要想换 BT.2020 + PQ，三处都得改，而且没有一处能回答"这台显示器
// 到底支持不支持"。本模块把这些**常数、变换与协商规则**收成单点。
//
// ------------------------------------------------------------
// 边界（不撒谎）
// ------------------------------------------------------------
// 本轮交付的是**纯 CPU 色彩数学 + 能力协商 + HDR10 静态元数据契约**。
// 真实 HDR10 输出还差两步：创建 `VK_COLOR_SPACE_HDR10_ST2084_A` 的
// swapchain 并用 `vkSetHdrMetadataEXT` 上报元数据、以及后处理输出改为
// 不做 sRGB OETF 的 PQ 编码值。这两步要动 GPU 链且必须接真 HDR 屏才
// 验收得了，本轮不碰，交付文档 §5 明确顺延。opt-in：不调用本模块时
// 现有渲染路径逐位不变。
//
// 数值口径
// ------------------------------------------------------------
// · 色域矩阵走 CIE XYZ 中转：M(from→to) = XYZ⁻¹(to) · XYZ(from)。
//   三原色 xy 与 D65 白点取 IEC 61966 / ITU-R 标准值。
// · PQ = SMPTE ST 2084（m1/m2/c1/c2/c3 为规范常量），输入为归一化
//   绝对亮度 L∈[0,1]（1 = 10000 nits），输出为非线性码值。
// · 所有函数纯函数、无全局状态；同输入 → 同输出，逐位确定。
// ============================================================

#include <glm/glm.hpp>

#include <cstdint>
#include <string>

namespace render {

enum class ColorPrimaries : int {
    Bt709 = 0,   // HDTV / sRGB / SDR 默认
    Bt2020 = 1,  // UHDTV / HDR10
    DisplayP3 = 2,
};

enum class ColorTransfer : int {
    Srgb = 0,   // IEC 61966-2-1，SDR
    Pq = 1,     // SMPTE ST 2084，HDR10
    Linear = 2, // 仅中间计算，不可直接上屏
};

const char* colorPrimariesName(ColorPrimaries p);
const char* colorTransferName(ColorTransfer t);

// RGB→XYZ 三列分别是 R/G/B 原色在 XYZ 空间的向量（带白点归一化）。
glm::mat3 primariesToXyz(ColorPrimaries p);
glm::mat3 xyzToPrimaries(ColorPrimaries p);
glm::mat3 colorConversionMatrix(ColorPrimaries from, ColorPrimaries to);

// 传输函数。pqOetf 的输入是线性归一化亮度，srgbOetf 的输入是线性
// [0,1] 反射率；两者都 clamp 到 [0,1]，负输入按 0 处理（HDR 里负
// 值来自滤波过冲，不该把 PQ 定义域炸成 NaN）。
float pqOetf(float linearNits);
float pqEotf(float code);
float srgbOetf(float linear);
float srgbEotf(float code);
float encodeTransfer(ColorTransfer t, float linear);
float decodeTransfer(ColorTransfer t, float code);

// ------------------------------------------------------------
// HDR10 静态元数据（CTA-861.3 / VkHdrMetadataEXT 的字段子集）
// ------------------------------------------------------------
// mastering display 三原色 xy + 白点 xy（单位：0.00002 的定点原值
// 存进 uint16，与 Vulkan 结构一致，避免来回浮点换算丢精度）。
struct Hdr10Metadata {
    glm::vec2 redPrimary{0.708f, 0.292f};
    glm::vec2 greenPrimary{0.170f, 0.797f};
    glm::vec2 bluePrimary{0.131f, 0.046f};
    glm::vec2 whitePoint{0.3127f, 0.3290f};
    float maxLuminance = 1000.0f;        // mastering display max (nits)
    float minLuminance = 0.001f;         // mastering display min (nits)
    float maxContentLightLevel = 0.0f;   // MaxCLL (nits), 0 = 未知
    float maxFrameAverageLightLevel = 0.0f; // MaxFALL (nits), 0 = 未知

    bool valid() const;
};

// 可打印、可比对、可存盘的规范字符串；`parseHdr10Metadata` 是它的逆。
// 用 `;` 分隔的 key=value，固定顺序 + 固定小数位，保证逐位可复现。
std::string serializeHdr10Metadata(const Hdr10Metadata& m);
bool parseHdr10Metadata(const std::string& text, Hdr10Metadata& out);

// ------------------------------------------------------------
// 输出能力协商
// ------------------------------------------------------------
// `surfaceBits` 是 swapchain surface format 的每通道位深（如 8 / 10），
// `hdrColorSpaceAvailable` 表示系统是否报告了 HDR10_ST2084 色彩空间，
// `hdrMetadataExtAvailable` 表示 vkSetHdrMetadataEXT 是否可用。
struct HdrSurfaceCaps {
    int surfaceBits = 8;
    bool hdrColorSpaceAvailable = false;
    bool hdrMetadataExtAvailable = false;
    bool displayIsHdr = false;
};

struct HdrOutputDecision {
    bool hdr10 = false;
    ColorPrimaries primaries = ColorPrimaries::Bt709;
    ColorTransfer transfer = ColorTransfer::Srgb;
    std::string reason;   // 给人看，也给日志/命令表看
};

HdrOutputDecision negotiateHdrOutput(const HdrSurfaceCaps& caps,
                                     bool userWantsHdr);

// 纯 CPU 自检，返回失败条数（0 = 全绿）。
int runColorVolumeSelfTest();

}  // namespace render
