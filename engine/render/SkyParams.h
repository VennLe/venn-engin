#pragma once
// ============================================================
// render/SkyParams —— 程序化天空的全部可调参数
//
// ---- 这份结构存在的原因 ----
//   天空以前是两粒颜色（天顶 / 地面）写死在 `EnvSettings` 里，
//   面板上没有任何入口，改一次要重新编译。现在它是一份**可序列化**
//   的参数：编辑器里拖滑条 → 立刻见效 → 跟场景一起落盘。
//
// ---- 与着色器的契约 ----
//   `toGpu()` 产出的 `Gpu`（8 个 vec4 = 128 字节）就是
//   `assets/shaders/sky_model.glsl` 里 `VennSkyPush` uniform block 的
//   逐字段镜像。两边的**字段顺序与含义必须完全一致** —— 错位不会
//   编译报错，只会让"云的厚度"悄悄变成"星星的数量"，症状是面板上
//   的滑条互相串台，极难定位。
//   下面每个字段后面的注释都标了它落在哪个 vec4 的哪个通道。
//
// ---- 为什么只有 8 个 vec4 ----
//   本引擎的管线布局给 push constant 的额度是 128 字节
//   （见 Renderer 里 `desc.pushConstant.size = sizeof(PushConstants)`）。
//   想加参数要先合并同类项（比如太阳颜色是从地平线色推出来的，
//   没有独立参数），不要直接往后追加。
// ============================================================

#include <glm/glm.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace render {

struct SkyParams {
    // ------------------------------------------------------------
    // 1) 底色：三段渐变（天顶 / 地平线 / 地面）
    // ------------------------------------------------------------
    // ⚠ 线性 HDR，不是 sRGB。面板上的取色器要自己做 sRGB→线性。
    glm::vec3 zenith{0.55f, 0.70f, 0.95f};   // → zenith.rgb
    float     exposure = 1.0f;               // → zenith.a    整体亮度倍率

    // 地平线那一圈的颜色。二次元天空最标志性的特征是"地平线偏白、
    // 天顶饱和"——三段渐变的中间段就是为它留的。
    glm::vec3 horizon{0.21f, 0.24f, 0.31f};  // → horizon.rgb
    float     sunAngularRadius = 0.018f;     // → horizon.a   太阳视半径（弧度，≈1°）

    // 地平线以下（仰视时看到的那一层）。压暗一档写在 shader 里，
    // 这里给的是"地平线正下方"的色。
    glm::vec3 ground{0.10f, 0.09f, 0.09f};   // → ground.rgb
    float     cloudCoverage = 0.0f;          // → ground.a    云覆盖度 0..1（0 = 无云）

    // ------------------------------------------------------------
    // 2) 云层
    // ------------------------------------------------------------
    glm::vec3 cloudColor{1.0f, 1.0f, 1.0f};  // → cloudColor.rgb  云亮部
    float     cloudThickness = 0.85f;        // → cloudColor.a    不透明度 0..1

    // x = 云块尺度（1 左右正常；<0.5 是大片连天，>2 是碎云）
    // y = 云层高度（世界单位，只影响天穹投影的压缩比）
    // z = 风速（每秒推进多少，0 = 静止）
    // w = 云阴影强度 0..1（背光侧压多暗）
    float cloudScale = 1.4f;                 // → cloudParams.x
    float cloudHeight = 900.0f;              // → cloudParams.y
    float cloudSpeed = 0.0f;                 // → cloudParams.z
    float cloudShadow = 0.55f;               // → cloudParams.w

    // ------------------------------------------------------------
    // 3) 星空
    // ------------------------------------------------------------
    glm::vec3 starColor{0.90f, 0.93f, 1.0f}; // → starParams.rgb
    float     starAmount = 0.0f;             // → starParams.a   星星数量 0..1

    // ------------------------------------------------------------
    // 4) 太阳 / 月亮
    // ------------------------------------------------------------
    // 存笛卡尔方向而不是角度：shader 里要拿来点乘，面板上转成
    // "高度角 / 方位角"两个滑条（见 SkyParams.h 末尾的角度辅助函数）。
    glm::vec3 sunDirection{0.0f, 0.0f, 1.0f};// → sunParams.xyz   归一化后使用
    float     sunIntensity = 0.0f;           // → sunParams.a     0 = 不画（旧观感）

    // ------------------------------------------------------------
    // 5) 杂项
    // ------------------------------------------------------------
    float starBrightness = 0.0f;             // → misc.x   星空整体亮度 0..1
    float time = 0.0f;                       // → misc.y   动画时间（秒），驱动闪烁与风
    float cloudEdgeSharpness = 0.55f;        // → misc.z   云边锐度 0=柔雾 1=剪纸
    float horizonGlow = 0.35f;               // → misc.w   太阳光晕强度

    // ------------------------------------------------------------
    // 6) 大气散射（2026-12-11）
    // ------------------------------------------------------------
    // 0 = 纯美术三段渐变（老行为，逐像素不变）；
    // 1 = 解析大气散射（Rayleigh + Mie 单次散射近似，无 ray-march）。
    // 中间值是线性混合 —— 调参时能同时看到两套结果。
    float atmosphere = 0.0f;                 // → atmo.x
    // Mie 散射强度倍率（浊度）。1 = 干净空气；越大越"雾蒙蒙"，
    // 太阳周围的光晕越大。
    float mieScale = 1.0f;                   // → atmo.y
    // Rayleigh 散射强度倍率。1 = 地球大气；越大天越蓝、越暗（消光也越强）。
    float rayleighScale = 1.0f;              // → atmo.z
    // 散射整体强度。22 是"晴天正午看起来对"的经验值（与美术预设同量级）。
    float atmosphereIntensity = 22.0f;       // → atmo.w

    // ------------------------------------------------------------
    // GPU 镜像：与 sky_model.glsl 的 VennSkyPush 逐字段一致
    // ------------------------------------------------------------
    struct Gpu {
        glm::vec4 zenith;
        glm::vec4 horizon;
        glm::vec4 ground;
        glm::vec4 cloudColor;
        glm::vec4 cloudParams;
        glm::vec4 starParams;
        glm::vec4 sunParams;
        glm::vec4 misc;
        // 第 9 个 vec4 —— 大气散射。**128 字节的额度到此用完**：
        // 天空管线的 push 范围因此是 144 字节（它有自己独立的管线布局，
        // 见 Renderer 里 m_pipelineSky 的创建），而主前向管线仍然是 128。
        glm::vec4 atmo;
    };

    Gpu toGpu() const {
        Gpu g;
        g.zenith     = glm::vec4(zenith, exposure);
        g.horizon    = glm::vec4(horizon, sunAngularRadius);
        g.ground     = glm::vec4(ground, cloudCoverage);
        g.cloudColor = glm::vec4(cloudColor, cloudThickness);
        g.cloudParams = glm::vec4(cloudScale, cloudHeight, cloudSpeed, cloudShadow);
        g.starParams = glm::vec4(starColor, starAmount);

        // 方向必须归一化：面板可能给出 (0,0,0)（滑条拖到一半）或者
        // 长度不为 1 的值，shader 里直接点乘会得到错误的太阳盘大小。
        glm::vec3 sd = sunDirection;
        const float len2 = sd.x * sd.x + sd.y * sd.y + sd.z * sd.z;
        if (len2 < 1e-8f) sd = glm::vec3(0.0f, 0.0f, 1.0f);
        else sd /= std::sqrt(len2);
        g.sunParams = glm::vec4(sd, sunIntensity);

        g.misc = glm::vec4(starBrightness, time, cloudEdgeSharpness, horizonGlow);
        g.atmo = glm::vec4(atmosphere, mieScale, rayleighScale,
                           atmosphereIntensity);
        return g;
    }

    // ------------------------------------------------------------
    // 预设：四套常用天气。面板上的四个按钮就是这四个函数。
    //
    // ⚠ 这里的数值都是**线性 HDR**，会经过后处理的 tonemap 才上屏。
    //   从截图里吸一个颜色填进来会偏亮 —— 取色器要做 sRGB→线性。
    // ------------------------------------------------------------

    // 晴天：蓝天白云。太阳 52° 高、偏西南。
    static SkyParams clearDay() {
        SkyParams p;
        p.zenith  = {0.16f, 0.36f, 0.82f};
        p.horizon = {0.66f, 0.80f, 0.96f};
        p.ground  = {0.42f, 0.46f, 0.42f};
        p.exposure = 1.0f;
        p.cloudColor = {1.0f, 1.0f, 1.0f};
        p.cloudCoverage = 0.42f;
        p.cloudThickness = 0.92f;
        p.cloudScale = 1.35f;
        p.cloudHeight = 900.0f;
        p.cloudSpeed = 0.015f;
        p.cloudShadow = 0.55f;
        p.cloudEdgeSharpness = 0.58f;
        p.starAmount = 0.0f;
        p.starBrightness = 0.0f;
        p.sunDirection = directionFromAngles(212.0f, 52.0f);
        p.sunIntensity = 1.0f;
        p.sunAngularRadius = 0.017f;
        p.horizonGlow = 0.30f;
        return p;
    }

    // 阴雨：满天灰云、太阳被挡掉大半、整体降曝。
    static SkyParams overcast() {
        SkyParams p;
        p.zenith  = {0.30f, 0.33f, 0.38f};
        p.horizon = {0.44f, 0.46f, 0.49f};
        p.ground  = {0.18f, 0.18f, 0.19f};
        p.exposure = 0.88f;
        p.cloudColor = {0.58f, 0.60f, 0.64f};
        p.cloudCoverage = 0.94f;     // 几乎满覆盖
        p.cloudThickness = 1.0f;
        p.cloudScale = 0.62f;        // 大片连天，不是一朵一朵
        p.cloudHeight = 700.0f;
        p.cloudSpeed = 0.05f;
        p.cloudShadow = 0.80f;
        p.cloudEdgeSharpness = 0.16f;// 软边 —— 雨天没有"云的轮廓"
        p.starAmount = 0.0f;
        p.starBrightness = 0.0f;
        p.sunDirection = directionFromAngles(200.0f, 38.0f);
        p.sunIntensity = 0.14f;
        p.sunAngularRadius = 0.02f;
        p.horizonGlow = 0.20f;
        return p;
    }

    // 夜晚：深蓝渐变 + 星场 + 一轮冷月。
    //
    // ⚠ 三处刻意的"暗"（2026-11-05）：旧值天顶 (0.012,0.022,0.070) 的
    //   B/R ≈ 5.8、地平线 (0.055,0.080,0.145) 亮度也偏高，上屏后是
    //   一片**饱和的宝蓝**，看着像"蓝调摄影"而不是夜。现在：
    //     · 天顶 / 地平线的 B/R 收到 ≈2.8 / 2.0（去饱和），绝对值各降一半；
    //     · 云色 0.16→0.08 量级：夜里的云是被月光照亮的灰，不该比天还亮两档；
    //     · 月亮盘与光晕**不吃 exposure**（sky_model.glsl 里太阳项在曝光
    //       之后相加），所以压亮度只能调 sunIntensity / horizonGlow ——
    //       0.55/0.55 会让月亮周围一大片天被"洗"亮，现在是 0.42/0.22。
    //   星空的量两个不动：天暗下去之后星星的对比反而更好。
    static SkyParams night() {
        SkyParams p;
        p.zenith  = {0.010f, 0.013f, 0.028f};
        p.horizon = {0.024f, 0.030f, 0.048f};
        p.ground  = {0.007f, 0.008f, 0.011f};
        p.exposure = 0.90f;
        p.cloudColor = {0.075f, 0.085f, 0.110f};
        p.cloudCoverage = 0.24f;
        p.cloudThickness = 0.66f;
        p.cloudScale = 1.1f;
        p.cloudHeight = 800.0f;
        p.cloudSpeed = 0.008f;
        p.cloudShadow = 0.65f;
        p.cloudEdgeSharpness = 0.62f;
        p.starColor = {0.90f, 0.93f, 1.0f};
        p.starAmount = 0.85f;
        p.starBrightness = 1.0f;
        p.sunDirection = directionFromAngles(120.0f, 42.0f);   // 月亮
        p.sunIntensity = 0.42f;
        p.sunAngularRadius = 0.013f;
        p.horizonGlow = 0.22f;
        return p;
    }

    // 黄昏：地平线烧起来、天顶还很深、云被镶了金边、刚冒出几颗星。
    static SkyParams dusk() {
        SkyParams p;
        p.zenith  = {0.075f, 0.105f, 0.28f};
        p.horizon = {0.92f, 0.44f, 0.20f};
        p.ground  = {0.10f, 0.075f, 0.065f};
        p.exposure = 1.05f;
        p.cloudColor = {1.0f, 0.70f, 0.46f};
        p.cloudCoverage = 0.56f;
        p.cloudThickness = 0.88f;
        p.cloudScale = 1.15f;
        p.cloudHeight = 850.0f;
        p.cloudSpeed = 0.012f;
        p.cloudShadow = 0.62f;
        p.cloudEdgeSharpness = 0.48f;
        p.starColor = {0.95f, 0.90f, 0.92f};
        p.starAmount = 0.18f;
        p.starBrightness = 0.35f;
        p.sunDirection = directionFromAngles(248.0f, 6.0f);
        p.sunIntensity = 1.5f;
        p.sunAngularRadius = 0.026f;
        p.horizonGlow = 0.70f;
        return p;
    }

    // ------------------------------------------------------------
    // 昼夜循环（2026-12-11）：按"几点钟"生成一整套参数
    //
    // 关键帧 = 四套预设按一天里的时刻排开，段间**线性插值**。
    // 为什么不用物理模型算颜色：预设是美术调过的，插值出来的中间态
    // 至少两端都"对"；自己推一套颜色公式的结果是两端都不对。
    // 太阳方向则**不插值** —— 它按时刻解析计算（6 点日出、18 点日落），
    // 否则插值出来的太阳会在天上"抄近路"。
    //
    // ⚠ 返回值会覆盖调用方手里的**全部**字段。面板上"用户手调过"的
    // 天空参数在开启昼夜后会被冲掉 —— 这是刻意的：昼夜本身就是"用时间
    // 驱动天空"，两者不能同时成立。
    // ------------------------------------------------------------
    static SkyParams fromTimeOfDay(float hours) {
        struct Key {
            float hour;
            SkyParams p;
        };
        static const Key kKeys[] = {
            {0.0f, night()},
            {4.5f, night()},
            {6.0f, dusk()},     // 日出：与黄昏同色（地平线烧起来）
            {8.5f, clearDay()},
            {15.5f, clearDay()},
            {18.0f, dusk()},    // 日落
            {19.5f, night()},
            {24.0f, night()},
        };
        const int n = static_cast<int>(sizeof(kKeys) / sizeof(kKeys[0]));
        float h = hours;
        if (!(h >= 0.0f)) h = 0.0f;          // 顺手吃掉 NaN
        h = std::fmod(h, 24.0f);
        if (h < 0.0f) h += 24.0f;

        int i = 0;
        while (i + 2 < n && kKeys[i + 1].hour <= h) ++i;
        const Key& a = kKeys[i];
        const Key& b = kKeys[i + 1];
        const float span = std::max(b.hour - a.hour, 1e-4f);
        const float t = std::clamp((h - a.hour) / span, 0.0f, 1.0f);

        const SkyParams& p0 = a.p;
        const SkyParams& p1 = b.p;
        SkyParams r = p0;
        r.zenith = glm::mix(p0.zenith, p1.zenith, t);
        r.horizon = glm::mix(p0.horizon, p1.horizon, t);
        r.ground = glm::mix(p0.ground, p1.ground, t);
        r.exposure = p0.exposure + (p1.exposure - p0.exposure) * t;
        r.cloudColor = glm::mix(p0.cloudColor, p1.cloudColor, t);
        r.cloudThickness = p0.cloudThickness +
                           (p1.cloudThickness - p0.cloudThickness) * t;
        r.cloudCoverage = p0.cloudCoverage +
                          (p1.cloudCoverage - p0.cloudCoverage) * t;
        r.cloudScale = p0.cloudScale + (p1.cloudScale - p0.cloudScale) * t;
        r.cloudHeight = p0.cloudHeight +
                        (p1.cloudHeight - p0.cloudHeight) * t;
        r.cloudSpeed = p0.cloudSpeed + (p1.cloudSpeed - p0.cloudSpeed) * t;
        r.cloudShadow = p0.cloudShadow + (p1.cloudShadow - p0.cloudShadow) * t;
        r.starColor = glm::mix(p0.starColor, p1.starColor, t);
        r.starAmount = p0.starAmount + (p1.starAmount - p0.starAmount) * t;
        r.starBrightness = p0.starBrightness +
                           (p1.starBrightness - p0.starBrightness) * t;
        r.sunIntensity = p0.sunIntensity +
                         (p1.sunIntensity - p0.sunIntensity) * t;
        r.sunAngularRadius = p0.sunAngularRadius +
                             (p1.sunAngularRadius - p0.sunAngularRadius) * t;
        r.cloudEdgeSharpness = p0.cloudEdgeSharpness +
                               (p1.cloudEdgeSharpness -
                                p0.cloudEdgeSharpness) * t;
        r.horizonGlow = p0.horizonGlow +
                        (p1.horizonGlow - p0.horizonGlow) * t;
        // 大气散射三件套照抄**当前关键帧**（不插值）—— 它们是"这套预设
        // 长什么样"的一部分，逐项插值会把两套预设的观感搅成第三种。
        r.atmosphere = p0.atmosphere;
        r.mieScale = p0.mieScale;
        r.rayleighScale = p0.rayleighScale;
        r.atmosphereIntensity = p0.atmosphereIntensity;

        // ---- 太阳方向：解析计算 ----
        // 6 点在正东地平线、12 点最高（65°）、18 点在正西地平线。
        // 夜间太阳在地平线下 → 场景里那盏"方向光"改由月亮接管（见
        // Renderer::tickTimeOfDay），天空里的 sunParams 仍然给一个
        // 月亮方向，画出月盘。
        const float dayFrac = (h - 6.0f) / 12.0f;      // 0..1 覆盖 6→18 点
        if (dayFrac >= 0.0f && dayFrac <= 1.0f) {
            const float elev = 65.0f * std::sin(dayFrac * 3.14159265f);
            const float az = 90.0f + 180.0f * dayFrac;  // 东(90°) → 西(270°)
            r.sunDirection = directionFromAngles(az, elev);
        } else {
            // 夜间：月亮与太阳相对（午夜最高）
            float nh = h < 6.0f ? h + 24.0f : h;        // 18..30
            const float nightFrac = (nh - 18.0f) / 12.0f;
            const float elev = 50.0f * std::sin(nightFrac * 3.14159265f);
            const float az = 90.0f + 180.0f * nightFrac;
            r.sunDirection = directionFromAngles(az, elev);
        }
        return r;
    }

    // ------------------------------------------------------------
    // 角度 ↔ 方向的换算（面板用高度角/方位角，shader 用笛卡尔）
    //
    // 约定：方位角 0° 指向 +X，逆时针（俯视）增大；高度角 0° 在地平线，
    // 90° 在天顶。与"太阳从东边升"这类直觉对得上，比让用户拖一个
    // 三维方向容易得多。
    // ------------------------------------------------------------
    static glm::vec3 directionFromAngles(float azimuthDeg, float elevationDeg) {
        const float az = azimuthDeg * 3.14159265358979f / 180.0f;
        const float el = elevationDeg * 3.14159265358979f / 180.0f;
        const float ce = std::cos(el);
        return glm::vec3(ce * std::cos(az), ce * std::sin(az), std::sin(el));
    }

    static void anglesFromDirection(const glm::vec3& dir, float& azimuthDeg,
                                    float& elevationDeg) {
        glm::vec3 d = dir;
        const float len2 = d.x * d.x + d.y * d.y + d.z * d.z;
        if (len2 < 1e-8f) d = glm::vec3(0.0f, 0.0f, 1.0f);
        else d /= std::sqrt(len2);
        elevationDeg = std::asin(std::max(-1.0f, std::min(1.0f, d.z)))
                     * 180.0f / 3.14159265358979f;
        azimuthDeg = std::atan2(d.y, d.x) * 180.0f / 3.14159265358979f;
        if (azimuthDeg < 0.0f) azimuthDeg += 360.0f;
    }
};

// 编译期守住"8 个 vec4 = 128 字节"这条契约 —— 改了结构体却忘了
// 同步 shader 的 uniform block，就是在这里红的。
static_assert(sizeof(SkyParams::Gpu) == 144,
              "SkyParams::Gpu 必须正好 144 字节（9 × vec4，与 sky_model.glsl "
              "的 VennSkyPush 逐字段对应；天空管线按这个尺寸声明 push 范围）");

} // namespace render
