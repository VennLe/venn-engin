// ============================================================
// water_common.glsl —— 水面的波形场（顶点与片元**共用同一份**）
//
// 为什么必须共用：顶点着色器拿它做几何位移，片元着色器拿它的解析
// 梯度算法线。两处各写一遍的话，只要有一处改了常数，"水面的形状"
// 与"水面的反光"就会开始打架 —— 表现是高光乱飘，但几何看起来正常，
// 非常难查。
//
// 波形 = 4 个方向不同的**深水重力波**叠加（Gerstner 的线性化版本）：
//
//     h(p) = Σ Aᵢ · sin(kᵢ·(dᵢ·p) + ωᵢ·t + φᵢ)
//     ∇h   = Σ Aᵢ·kᵢ · cos(…) · dᵢ
//
// 每一项的振幅 ×0.55、波长 ×0.62 —— 高频分量衰减得快，叠出来是
// "有主涌浪 + 表面碎浪"的自然谱，而不是四条等幅正弦叠出的棋盘格。
// ω 用深水色散关系 ω = √(g·k) 的 0.35 倍：真正的 √(g·k) 在 k 大时
// 频率高到会闪（编辑器里 60 fps 下混叠），压慢以后是"缓缓推过来"的观感。
// ============================================================

#ifndef VENN_WATER_GLSL
#define VENN_WATER_GLSL

const float VENN_TAU = 6.28318530718;

// 4 项叠加后的总振幅系数（1 + 0.55 + 0.3025 + 0.166 ≈ 2.02）。
// 除以它，`waveHeight` 才是**真实的峰谷半高**（米）。
const float VENN_WAVE_NORM = 1.0 / 2.02;

// 波形场。p = 世界 xz（米），t = 秒。
// 输出 h（米）与 ∇h（无量纲，每米）。
void vennWaterWaves(vec2 p, float t, float waveH, float waveLen,
                    float flowPhase, out float h, out vec2 grad) {
    // 四个方向：主波沿 +x 略偏，其余三个散开，避免"同一方向的纹路"
    vec2 dirs[4] = vec2[4](vec2(1.00, 0.35), vec2(0.72, -0.69),
                           vec2(-0.42, 0.91), vec2(-0.96, -0.28));

    h = 0.0;
    grad = vec2(0.0);

    float amp = 1.0;
    float lambda = max(waveLen, 0.05);
    float phase = flowPhase;

    for (int i = 0; i < 4; ++i) {
        vec2 d = normalize(dirs[i]);
        const float k = VENN_TAU / lambda;
        const float omega = sqrt(9.81 * k) * 0.35;
        const float ph = k * dot(p, d) + omega * t + phase;
        h += amp * sin(ph);
        grad += amp * k * cos(ph) * d;
        amp *= 0.55;
        lambda *= 0.62;
        phase += 1.7;
    }

    h *= waveH * VENN_WAVE_NORM;
    grad *= waveH * VENN_WAVE_NORM;
}

// ---- 细波纹（毛细波 / 涟漪）----
// 纯噪声，不参与几何位移（波长只有几厘米，网格分辨率根本表达不了），
// 只贡献法线扰动 —— 这也正是"涟漪让水面亮起来"的物理来源。

float vennHash21(vec2 p) {
    p = fract(p * vec2(123.34, 456.21));
    p += dot(p, p + 45.32);
    return fract(p.x * p.y);
}

// 值噪声（双线性 + smoothstep 插值）。四角哈希 → 平滑混合。
float vennValueNoise(vec2 p) {
    vec2 i = floor(p);
    vec2 f = fract(p);
    vec2 u = f * f * (3.0 - 2.0 * f);
    float a = vennHash21(i);
    float b = vennHash21(i + vec2(1.0, 0.0));
    float c = vennHash21(i + vec2(0.0, 1.0));
    float d = vennHash21(i + vec2(1.0, 1.0));
    return mix(mix(a, b, u.x), mix(c, d, u.x), u.y);
}

// 噪声梯度（中心差分）。strength 把"噪声值域 0..1"放大成法线扰动。
vec2 vennNoiseGrad(vec2 p, float eps, float strength) {
    float hx = vennValueNoise(p + vec2(eps, 0.0)) -
               vennValueNoise(p - vec2(eps, 0.0));
    float hy = vennValueNoise(p + vec2(0.0, eps)) -
               vennValueNoise(p - vec2(0.0, eps));
    return vec2(hx, hy) * (strength / (2.0 * eps));
}

// ============================================================
// #W-OPTICS：三层频谱 + 挤压/吸收/焦散（vert 与 frag **共用这一份**）
//
// 常量与 engine/water/WaterSpectrum.h 逐项一致，
// tools/verify_water_optics.py 的 B 组会比对两边；改一边就会被抓到。
// ============================================================

const float VENN_TEX_SIZE     = 256.0;
const float VENN_WIND_DEFAULT = 9.0;     // 主层风速（m/s）
const vec3  VENN_SPAN         = vec3(128.0, 32.0, 8.0);   // 三层覆盖跨度（米）
const vec3  VENN_LAYER_W      = vec3(0.62, 0.26, 0.12);   // 大浪主导
const vec3  VENN_LAYER_DRIFT  = vec3(0.25, 0.55, 0.90);   // 各层漂移系数
const float VENN_SHORE_DEPTH  = 3.2;     // 近岸压低大浪的阈值（米）
const float VENN_FOAM_AREA    = 0.85;    // 面积比低于此值开始积沫
const float VENN_FOAM_DECAY   = 0.85;    // 白沫消散速率（1/s）
const float VENN_FOAM_HISTORY = 0.55;    // 回溯时长（秒）
const vec3  VENN_ABSORB       = vec3(0.62, 0.28, 0.16);   // 红光衰减最快
const float VENN_CAUSTIC_GAIN = 2.6;     // 波面曲率 → 聚光
const float VENN_LAP_GAIN     = 6.0;     // 纹素拉普拉斯 → 归一化曲率
const float VENN_AREA_GAIN    = 1.15;    // 曲率 → 局部面积比

// 估算水深：footprint 内由边缘 0 平滑增长到最深水深。
// 用解析近似而不是采 MSAA 深度纹理 —— 否则 water.vert 也要出 MSAA 变体，
// 而且顶点阶段采深度在部分驱动上不稳。vert / frag 都调这一份。
float vennShoreDepthAt(vec2 local, vec2 halfExtent, float shape,
                       float maxDepth) {
    float hx = max(halfExtent.x, 0.001);
    float hz = max(halfExtent.y, 0.001);
    float e = (shape < 0.5)
        ? length(local) / hx
        : max(abs(local.x) / hx, abs(local.y) / hz);
    return max(maxDepth, 0.0) *
           (1.0 - clamp((e - 0.55) / 0.45, 0.0, 1.0));
}

// 3.2 m 以内压低大浪位移，0 m 处完全压平 —— 浪不会穿过岸边。
float vennShoreFade(float depth) {
    float t = clamp(depth / VENN_SHORE_DEPTH, 0.0, 1.0);
    return t * t * (3.0 - 2.0 * t);
}

// ---- #W-FLOOD：全域水位的逐像素 WaterMask --------------------------
// 与 engine/water/WaterFlood.h::floodMask() **逐项一致**，改一处必须
// 两边同步（verify_water_flood.py B 组会逐常量核对）。
const float VENN_FLOOD_MIN_DEPTH  = 0.05;   // 5 cm：低于它就 discard
const float VENN_FLOOD_SHORE_FADE = 0.35;   // WaterMask 过渡宽度（米）

// UE 材质图的第④⑤步：WaterMask = Saturate((h - minDepth)/ShoreFade)。
// 传入的 h 必须是**垂直**水深。本通道从 invViewProj 重建了 sceneW，
// 所以 h = waterLevel - sceneW.z 天生就是垂直量，斜看不会被拉长；
// 这也是本引擎比"只能拿深度值的 UE 材质"省掉一步的地方。
float vennFloodMask(float vDepth, float shoreFade, float minDepth) {
    if (vDepth < minDepth) return 0.0;
    return clamp((vDepth - minDepth) / max(shoreFade, 1e-4), 0.0, 1.0);
}

// 给拿不到 invViewProj 的其它通道保留的斜视修正对照实现：
//   h = D · |viewDir.z|，D = SceneDepth − PixelDepth。
float vennVerticalDepthFromView(float viewDepth, float viewDirZ) {
    return max(viewDepth * abs(viewDirZ), 0.0);
}

// 局部面积比：波峰压缩（曲率 < 0）→ J < 1。
float vennAreaRatio(float lap) {
    return clamp(1.0 + lap * VENN_AREA_GAIN, 0.10, 1.45);
}

// 压缩强度：面积比低于 0.85 才开始，越低越强。
float vennFoamCompression(float lap) {
    return clamp((VENN_FOAM_AREA - vennAreaRatio(lap)) / 0.50, 0.0, 1.0);
}

// 白沫 = 当前压缩 与 稍早压缩（浪已移走）取大者，历史项按 exp 消散。
float vennFoamAccum(float nowC, float pastC) {
    return max(nowC,
               pastC * exp(-VENN_FOAM_DECAY * VENN_FOAM_HISTORY));
}

// Beer–Lambert：红光衰减最快，clarity 越大整体越透。
vec3 vennAbsorbRGB(float depth, float clarity) {
    vec3 sigma = VENN_ABSORB / max(clarity, 0.02);
    return exp(-depth * sigma);
}

// 焦散：波面把光聚起来的地方（曲率 > 0，波谷）亮，随 t 漂移自然动起来。
// 限幅很重要：曲率尖峰不夹住会把水底拉出纯白粗条（2026-11-20 实测）。
float vennCaustic(float lap) {
    float focus = clamp(1.0 + lap * VENN_CAUSTIC_GAIN, 0.0, 2.5);
    return clamp(pow(focus, 3.0) - 1.0, -0.7, 1.0);
}

// 主层在 t-Δ 时刻的曲率（用于白沫的历史采样，只需 5 次纹理读取）。
float vennPastLap(sampler2D spec, vec2 local, float t,
                  float wind, vec2 dir) {
    vec2 p = (local + dir * wind * (t - VENN_FOAM_HISTORY) *
              VENN_LAYER_DRIFT.x) / VENN_SPAN.x;
    const float du = 1.0 / VENN_TEX_SIZE;
    float c = textureLod(spec, p, 0.0).r;
    float l = textureLod(spec, p - vec2(du, 0.0), 0.0).r;
    float r = textureLod(spec, p + vec2(du, 0.0), 0.0).r;
    float d = textureLod(spec, p - vec2(0.0, du), 0.0).r;
    float u = textureLod(spec, p + vec2(0.0, du), 0.0).r;
    return (l + r + d + u - 4.0 * c) * VENN_LAP_GAIN;
}

// 三层频谱 → 位移 / 梯度 / 曲率。
//
// 三层**贴图分辨率相同**（都是同一张 256² 纹理），区别只在覆盖跨度：
//   uv = local / span，span 越小 → 每米拿到的纹素越多 → 采样越细。
// 于是大浪（128 m 跨度、低频带）与细浪（8 m 跨度、高频带）天然分层。
//
// `fade` 由 vennShoreFade 给出：近岸只压低**大浪**层，中/细浪保留，
// 这样岸边仍有碎波但不会有一米高的涌浪拍到岸上。
void vennSpectrumWaves(sampler2D spec, vec2 local, float t,
                       float waveH, float wind, vec2 flowDir, float fade,
                       out float h, out vec2 grad, out float lap) {
    vec2 dir = (length(flowDir) > 1e-4) ? normalize(flowDir)
                                        : vec2(1.0, 0.0);
    vec2 p0 = (local + dir * wind * t * VENN_LAYER_DRIFT.x) / VENN_SPAN.x;
    vec2 p1 = (local + dir * wind * t * VENN_LAYER_DRIFT.y) / VENN_SPAN.y;
    vec2 p2 = (local + dir * wind * t * VENN_LAYER_DRIFT.z) / VENN_SPAN.z;

    float h0 = textureLod(spec, p0, 0.0).r;
    float h1 = textureLod(spec, p1, 0.0).g;
    float h2 = textureLod(spec, p2, 0.0).b;

    const float du = 1.0 / VENN_TEX_SIZE;
    // 主层中心差分：一次拿到梯度 + 曲率（挤压生沫 / 焦散共用）
    float hL = textureLod(spec, p0 - vec2(du, 0.0), 0.0).r;
    float hR = textureLod(spec, p0 + vec2(du, 0.0), 0.0).r;
    float hD = textureLod(spec, p0 - vec2(0.0, du), 0.0).r;
    float hU = textureLod(spec, p0 + vec2(0.0, du), 0.0).r;
    vec2 g0 = vec2(hR - hL, hU - hD) *
              (1.0 / (2.0 * du * VENN_SPAN.x));
    lap = (hL + hR + hD + hU - 4.0 * h0) * VENN_LAP_GAIN;

    // 中/细层用前向差分即可（它们只贡献法线的碎度，不参与挤压判定）
    float h1x = textureLod(spec, p1 + vec2(du, 0.0), 0.0).g;
    float h1z = textureLod(spec, p1 + vec2(0.0, du), 0.0).g;
    vec2 g1 = vec2(h1x - h1, h1z - h1) * (1.0 / (du * VENN_SPAN.y));
    float h2x = textureLod(spec, p2 + vec2(du, 0.0), 0.0).b;
    float h2z = textureLod(spec, p2 + vec2(0.0, du), 0.0).b;
    vec2 g2 = vec2(h2x - h2, h2z - h2) * (1.0 / (du * VENN_SPAN.z));

    const float fadeMid = 0.35 + 0.65 * fade;
    h = waveH * (VENN_LAYER_W.x * h0 * fade +
                 VENN_LAYER_W.y * h1 * fadeMid +
                 VENN_LAYER_W.z * h2);
    // 0.45：频谱梯度表达的是**大尺度**倾斜，若让它满幅进法线，就会把
    // 片元里三层细波纹噪声整个淹掉 —— 实测水面变成一块纯色天空反射。
    // 压一档后，几何仍有起伏，而高光的碎度交还给细波纹（它们本来就
    // 是网格分辨率表达不了、只走法线的那一层）。
    grad = waveH * (VENN_LAYER_W.x * g0 * fade +
                    VENN_LAYER_W.y * g1 * fadeMid +
                    VENN_LAYER_W.z * g2) * 0.45;
}

#endif // VENN_WATER_GLSL
