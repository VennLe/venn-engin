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

// #W-P2：双相位 flowmap。两层的漂移速度/方向刻意不同（0.90 vs 0.37），
// 让细波纹出现"主流 + 分叉细流"，而不是单相位那种笔直匀速的塑料条纹。
const float VENN_FLOW_PHASE_A = 0.90;
const float VENN_FLOW_PHASE_B = 0.37;
const float VENN_FLOW_BEND = 0.55;   // 低频噪声对流向的最大偏折（弧度增益）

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

// #W-P2：整数 hash（PCG 风格）。旧的 `fract(p*vec2(123.34,456.21))` 在
// 世界坐标大到几百上千米时，p*456.21 的单精度尾数已经丢掉小数部分 ——
// 相邻格点会被 hash 到同一个值，细波纹在大水面边缘退化成死板的重复纹路
// （实测 xz=5000 时均值/最大值都塌到 0.16/0.64）。整数 hash 对所有
// 32 位坐标一视同仁，且与 CPU 侧 waterspec::hashU32 同形。
uint vennHashU32(uint x) {
    x ^= x >> 16; x *= 0x7feb352dU;
    x ^= x >> 15; x *= 0x846ca68bU;
    x ^= x >> 16; return x;
}
float vennHash21(vec2 cell) {
    const uvec2 q = floatBitsToUint(cell);
    const uint h = vennHashU32(q.x ^ vennHashU32(q.y));
    return float(h & 0x00ffffffU) / 16777216.0;   // [0,1)
}

// 值噪声（双线性 + smoothstep 插值）。四角哈希 → 平滑混合。
// ⚠ **保留给泡沫阈值**：值域 [0,1]，岸线 lace 的 smoothstep(0.40,0.72)
//   和泡沫调制都吃这个范围。换成 gradient noise（值域 ≈[-0.7,0.7]）会让
//   lace 几乎恒 0 → 岸线白沫整片消失，且不报错。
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

// Gradient noise（Perlin 式）。角点存一个**梯度向量**而不是一个标量，
// 与到角点的位移点乘后再插值。值噪声的等值线在大尺度上偏"方块"，
// 拿它做中心差分得到的法线有网格状的各向异性；梯度噪声没有这个偏向，
// 细波纹更像自然涟漪。值域 ≈[-0.7,0.7]（**不能**拿去喂泡沫阈值）。
vec2 vennGrad2(vec2 cell) {
    const float a = vennHash21(cell) * VENN_TAU;
    return vec2(cos(a), sin(a));
}
float vennGradientNoise(vec2 p) {
    const vec2 i = floor(p);
    const vec2 f = fract(p);
    // quintic 插值：一阶、二阶导在格点处都连续，差分不会在格点跳一下
    const vec2 u = f * f * f * (f * (f * 6.0 - 15.0) + 10.0);
    const float a = dot(vennGrad2(i), f);
    const float b = dot(vennGrad2(i + vec2(1.0, 0.0)), f - vec2(1.0, 0.0));
    const float c = dot(vennGrad2(i + vec2(0.0, 1.0)), f - vec2(0.0, 1.0));
    const float d = dot(vennGrad2(i + vec2(1.0, 1.0)), f - vec2(1.0, 1.0));
    return mix(mix(a, b, u.x), mix(c, d, u.x), u.y);
}

// 噪声梯度（中心差分）。法线扰动专用 gradient noise：同样强度下比
// 值噪声的能量略低，把 strength 乘 1.4 补回来（梯度噪声典型 RMS ≈0.2，
// 值噪声 ≈0.29，比值 ≈1.4），保持改动前后细波纹的视觉强度接近。
vec2 vennNoiseGrad(vec2 p, float eps, float strength) {
    const float hx = vennGradientNoise(p + vec2(eps, 0.0)) -
                     vennGradientNoise(p - vec2(eps, 0.0));
    const float hy = vennGradientNoise(p + vec2(0.0, eps)) -
                     vennGradientNoise(p - vec2(0.0, eps));
    return vec2(hx, hy) * (strength * 1.4 / (2.0 * eps));
}

// ============================================================
// #W-OPTICS：三层频谱 + 挤压/吸收/焦散（vert 与 frag **共用这一份**）
//
// 常量与 engine/water/WaterSpectrum.h 逐项一致，
// tools/verify_water_optics.py 的 B 组会比对两边；改一边就会被抓到。
// ============================================================

const float VENN_TEX_SIZE     = 256.0;
// 256² 的 mip 链有 9 级 → 最大 LOD = 8。与 WaterPass.cpp 的
// spectrumMipLevels() 是同一个数；采样器的 maxLod 放开到 VK_LOD_CLAMP_NONE，
// 实际由 image view 的 levelCount 封顶。
const float VENN_MIP_MAX      = 8.0;
const float VENN_WIND_DEFAULT = 9.0;     // 主层风速（m/s）
const vec3  VENN_SPAN         = vec3(128.0, 32.0, 8.0);   // 三层覆盖跨度（米）
const vec3  VENN_LAYER_W      = vec3(0.62, 0.26, 0.12);   // 大浪主导
const vec3  VENN_LAYER_DRIFT  = vec3(0.25, 0.55, 0.90);   // 各层漂移系数

// ============================================================
// #W-GEOM-BAND：几何位移的频带裁剪
//
// 顶点网格能表达的最短波长 ≈ 4 × 顶点间距（4 采样/波长是下限）。低于它，
// 这一层的位移就只是"顶点按一个**采不出来的**波形乱跳" —— 症状是水面在
// **闪**而不是在**动**，而帧率完全正常（所以极易被误判成性能问题）。
//
// 改动前 `h` 把三层位移全部加到 world.z 上：细浪层 λ = 0.26~0.57 m 整体
// 落在 1 m 网格的奈奎斯特极限（2 m）之下；中浪层 λ = 2.5~5.7 m 也只有
// 2.5~5.7 个采样/波长。裁剪后这两层只贡献**法线**（法线是逐像素的，
// 不受网格限制），几何只保留网格采得出来的层。
//
// ⚠ 裁剪只作用于**位移 h**。`grad` / `lap` 必须保持全三层 —— 它们是逐
//   像素算的，网格分辨率管不着；把这两项也裁掉，远处水面会变成一面
//   镜子（高光波瓣全没了）。这是"几何欠采样"与"法线走样"两件不同的事。
// ============================================================

// 各层**最短波长**（米）。由 WaterSpectrum.h::layerAt 的频带推出来：
//   波矢分量 magX / magZ ∈ [lo, hi]（每 tile 的周期数），|k| = √(magX²+magZ²)，
//   最大 |k| = hi·√2；λ = span / |k|。
//   P0 频带 {1..3}/{4..9}/{10..22} → λ_min ≈ 30.2 / 2.51 / 0.257 m
//   P1 频带 {1..16}/{4..8}/{2..22} → λ_min ≈ 5.66 / 2.83 / 0.257 m
//     （补上 5.7–30 m 与 0.57–2.5 m 两段断档；层1 的 hi 从 9 收窄到 8，
//       λ_min 反而略升 → P0 的几何中浪层权重保持满值，收益不倒退。）
// ⚠ 改了 WaterSpectrum.h 的频带 / 跨度必须同步改这里。裁剪一旦用了错的
//   波长，症状是"该动的地方不动"或"不该闪的地方闪"，且不报任何错。
const vec3 VENN_LAYER_LAMBDA_MIN = vec3(5.66, 2.83, 0.257);

// 网格顶点间距（米）→ 各层进**几何位移**的权重（0..1）。
// λ_min ≥ 1.25 × need 满权重，≤ 0.75 × need 归零，中间 smoothstep ——
// 硬阈值在拖半径滑块（网格间距连续变化）时会出现"某一层突然消失"的跳变。
//
// spacing = 0 → need → 0 → 全部满权重 = **改动前的行为**。所以没拿到
// push constant（零初始化）时自动退回老样子，不会静默把水面压平。
vec3 vennGeomBandMask(float spacing) {
    const float need = 4.0 * max(spacing, 1.0e-4);
    vec3 w = clamp((VENN_LAYER_LAMBDA_MIN / need - 0.75) / 0.5, 0.0, 1.0);
    return w * w * (3.0 - 2.0 * w);
}

// 屏幕足迹（米/像素）→ 这一层该用第几级 mip。
// 该层 LOD0 的纹素边长 = span / VENN_TEX_SIZE 米；一个像素盖住
// footprint / 纹素边长 个纹素 → lod = log2(那个数)。
//
// 三层的跨度差 16 倍，所以**必须各算各的**：同一个像素在细浪层盖住的
// 纹素数是大浪层的 16 倍，用同一个 LOD 会让大浪层糊掉或细浪层继续闪。
//
// footprint = 0（顶点着色器没有导数）→ 夹到 0 级 = 改动前的行为，逐位不变。
float vennSpecLod(float footprint, float span) {
    const float texels = footprint * VENN_TEX_SIZE / span;
    return clamp(log2(max(texels, 1.0)), 0.0, VENN_MIP_MAX);
}

// ============================================================
// #W-SPEC：GGX 高光 + 解析法线方差补偿
//
// 为什么必须补偿：三层频谱梯度 + 三层噪声法线的高频部分在远处被 mip 平均，
// 留下来的 N 比"真实微面法线分布"更平。若还用原来的低粗糙度算高光，
// 波瓣会比一个像素窄 → 亮点在帧间跳（就是用户说的"局部细节卡顿"）。
// LEAN 映射：把像素内的法线方差折回 alpha²，波瓣随足迹变宽，能量守恒。
// ============================================================

// 像素内法线方差。用**解析足迹**估，不用 fwidth(N)：
// ① fwidth 在非一致控制流里未定义，而 water.frag 前面就有 discard /
//    early return；② 法线是逐像素解析算出来的，不是 varying，采样它的导数
//    会把"浪峰本身的斜率"误当方差。
// 高频源的最短波长 = VENN_LAYER_LAMBDA_MIN.z（细浪 0.257 m）。一个像素
// 覆盖 footprint / λ 个这样的波；>1 后开始被平均，方差随周期数增长。
// 0.06 是把"方差周期数"折算成 alpha² 的标定系数：默认 rough=0.08 →
// alpha²≈6.4e-3，10 个周期/像素时补偿到约 6.6e-2（宽度 ×3），够消闪又
// 不至于把整片水面糊成漫反射。
float vennNormalVariance(float footprint, float rough) {
    const float cycles = footprint / VENN_LAYER_LAMBDA_MIN.z;
    return clamp(cycles - 1.0, 0.0, 24.0) * 0.06 *
           (0.25 + 0.75 * (1.0 - rough));
}

// NDF 与 G 项与 pbr.frag 的 distributionGGX / geometrySchlickGGX 同形
// （那里用 VENN_PI；这里 water_common 被 water.frag 单独 include，自带常量）。
float vennDistributionGGX(float NoH, float alpha) {
    const float a2 = alpha * alpha;
    const float d = NoH * NoH * (a2 - 1.0) + 1.0;
    return a2 / max(3.14159265359 * d * d, 1e-6);
}

float vennGeometrySchlickGGX(float nd, float rough) {
    const float r = rough + 1.0;
    const float k = (r * r) / 8.0;
    return nd / max(nd * (1.0 - k) + k, 1e-6);
}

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
// 这是单步形式；vennFoamHistory 会按指数权重串起多步（见下）。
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
//
// `lod` 由调用方按同一份屏幕足迹算好传进来（见 vennSpecLod）。它**必须
// 与 vennSpectrumWaves 里主层用的是同一个 LOD**：两处的曲率是拿去取
// max 的， LOD 不一致就等于拿"远处平均过的浪"和"近处全分辨率的浪"比
// 压缩度，白沫会在明暗交界处出现一条不该有的边。
//
// `ago` = 回溯秒数。默认 VENN_FOAM_HISTORY（单步，P0 行为）；多步累积传
// k×VENN_FOAM_HISTORY。⚠ 采样点是 `local` 不动、只把**时间**往回拨 ——
// 泡沫留在原地（这点）消散；若改成把 local 沿流向挪回去，泡沫会跟着浪走。
float vennPastLap(sampler2D spec, vec2 local, float t,
                  float wind, vec2 dir, float lod, float ago) {
    vec2 p = (local + dir * wind * (t - ago) *
              VENN_LAYER_DRIFT.x) / VENN_SPAN.x;
    const float du = exp2(lod) / VENN_TEX_SIZE;
    float c = textureLod(spec, p, lod).r;
    float l = textureLod(spec, p - vec2(du, 0.0), lod).r;
    float r = textureLod(spec, p + vec2(du, 0.0), lod).r;
    float d = textureLod(spec, p - vec2(0.0, du), lod).r;
    float u = textureLod(spec, p + vec2(0.0, du), lod).r;
    return (l + r + d + u - 4.0 * c) * VENN_LAP_GAIN;
}

// 多时刻累积的回溯次数。0.55 s × 6 = 3.3 s，覆盖主浪周期的相当一段；
// 旧版只回溯一次 → max(now, past·d) 几乎等于 now，foam 只是"跟着浪峰亮"。
//
// ⚠ 为什么用解析多时刻而不是 GPU ping-pong R8 累积图：
//   ① 屏幕空间图在相机移动时必须重投影，否则泡沫粘在屏幕上；重投影矩阵要
//      进 push constant（water 已占 80 B，加 mat4 = 144 B > 128 B 上限）。
//   ② 世界空间图要对每个水体单独存一份（kMaxBodies=32 × framesInFlight）。
//   ③ 两者都要新增 render pass / binding，牵动 P0 钉死的 UBO 与判据。
//   解析式无状态、确定性、对任意水体数成立，采样落在**同一 local 位置**：
//   浪从这点走过时压缩量随时间变化，泡沫留在这点慢慢消散 —— 正是要的效果。
const int VENN_FOAM_TAPS = 6;

// 三层频谱 → 位移 / 梯度 / 曲率。
//
// 三层**贴图分辨率相同**（都是同一张 256² 纹理），区别只在覆盖跨度：
//   uv = local / span，span 越小 → 每米拿到的纹素越多 → 采样越细。
// 于是大浪（128 m 跨度、低频带）与细浪（8 m 跨度、高频带）天然分层。
//
// `fade` 由 vennShoreFade 给出：近岸只压低**大浪**层，中/细浪保留，
// 这样岸边仍有碎波但不会有一米高的涌浪拍到岸上。
//
// `geomSpacing` = 这块水体网格的顶点间距（米）。它**只**影响位移 `h`：
// 网格采不出来的层在几何里权重归零（见 vennGeomBandMask），但梯度与
// 曲率仍是全三层 —— 几何欠采样与法线走样是两件事，只该修前者。
//
// `footprint` = 屏幕足迹（米/像素），决定每层用第几级 mip。**顶点传 0**
// （没有导数）→ 夹到 0 级 → 位移与改动前逐位一致。
//
// ⚠ **vert 传真实 geomSpacing，frag 传 0**（不裁剪）。这不是"两边不一致"，
//   而是刻意的：裁剪是"网格采不出来"的问题，只属于位移。片元里的 `h` 喂的
//   是浪尖泡沫 / 逆光浪峰，那是逐像素的，不受网格限制 —— 让它跟着裁，泡沫
//   量就会**随半径滑块（网格密度）变**，而物理参数一个都没动。
//   传 0 时 mask 精确返回全 1，片元的 `h` 与改动前**逐位相同**。
void vennSpectrumWaves(sampler2D spec, vec2 local, float t,
                       float waveH, float wind, vec2 flowDir, float fade,
                       float geomSpacing, float footprint,
                       out float h, out vec2 grad, out float lap) {
    vec2 dir = (length(flowDir) > 1e-4) ? normalize(flowDir)
                                        : vec2(1.0, 0.0);
    vec2 p0 = (local + dir * wind * t * VENN_LAYER_DRIFT.x) / VENN_SPAN.x;
    vec2 p1 = (local + dir * wind * t * VENN_LAYER_DRIFT.y) / VENN_SPAN.y;
    vec2 p2 = (local + dir * wind * t * VENN_LAYER_DRIFT.z) / VENN_SPAN.z;

    // 三层各算各的 LOD（跨度差 16 倍 → 同一像素盖住的纹素数差 16 倍）。
    //
    // ⚠ 差分步长**必须跟着 LOD 走**（du = 2^lod / TEX_SIZE）。若还按 LOD0
    //   的 1/256 偏移，在高级 mip 上两个采样点会落进**同一个纹素**，差分
    //   恒为 0 → 远处法线被抹成一块平板，水面变成镜子。归一化里的 du 同步
    //   换成 du_i，物理间距才不变（否则梯度会被凭空放大 2^lod 倍）。
    const float lod0 = vennSpecLod(footprint, VENN_SPAN.x);
    const float lod1 = vennSpecLod(footprint, VENN_SPAN.y);
    const float lod2 = vennSpecLod(footprint, VENN_SPAN.z);
    const float du0 = exp2(lod0) / VENN_TEX_SIZE;
    const float du1 = exp2(lod1) / VENN_TEX_SIZE;
    const float du2 = exp2(lod2) / VENN_TEX_SIZE;

    float h0 = textureLod(spec, p0, lod0).r;
    float h1 = textureLod(spec, p1, lod1).g;
    float h2 = textureLod(spec, p2, lod2).b;

    // 主层中心差分：一次拿到梯度 + 曲率（挤压生沫 / 焦散共用）
    float hL = textureLod(spec, p0 - vec2(du0, 0.0), lod0).r;
    float hR = textureLod(spec, p0 + vec2(du0, 0.0), lod0).r;
    float hD = textureLod(spec, p0 - vec2(0.0, du0), lod0).r;
    float hU = textureLod(spec, p0 + vec2(0.0, du0), lod0).r;
    vec2 g0 = vec2(hR - hL, hU - hD) *
              (1.0 / (2.0 * du0 * VENN_SPAN.x));
    // ⚠ lap 用的就是这组差分，所以它**随 LOD 变小**（步长变大 → 同样的
    //   高度差摊在更长的距离上）。这正是想要的：远处的浪在一个像素里被
    //   平均掉，不该再凭亚像素曲率长白沫 / 焦散 —— 那才是"远处闪"的来源。
    //   近处 lod = 0，逐位不变。
    lap = (hL + hR + hD + hU - 4.0 * h0) * VENN_LAP_GAIN;

    // 中/细层用前向差分即可（它们只贡献法线的碎度，不参与挤压判定）
    float h1x = textureLod(spec, p1 + vec2(du1, 0.0), lod1).g;
    float h1z = textureLod(spec, p1 + vec2(0.0, du1), lod1).g;
    vec2 g1 = vec2(h1x - h1, h1z - h1) * (1.0 / (du1 * VENN_SPAN.y));
    float h2x = textureLod(spec, p2 + vec2(du2, 0.0), lod2).b;
    float h2z = textureLod(spec, p2 + vec2(0.0, du2), lod2).b;
    vec2 g2 = vec2(h2x - h2, h2z - h2) * (1.0 / (du2 * VENN_SPAN.z));

    const float fadeMid = 0.35 + 0.65 * fade;
    // 几何频带裁剪：只砍位移，不砍梯度 / 曲率（理由见函数头）。
    const vec3 band = vennGeomBandMask(geomSpacing);
    h = waveH * (VENN_LAYER_W.x * h0 * fade * band.x +
                 VENN_LAYER_W.y * h1 * fadeMid * band.y +
                 VENN_LAYER_W.z * h2 * band.z);
    // 0.45：频谱梯度表达的是**大尺度**倾斜，若让它满幅进法线，就会把
    // 片元里三层细波纹噪声整个淹掉 —— 实测水面变成一块纯色天空反射。
    // 压一档后，几何仍有起伏，而高光的碎度交还给细波纹（它们本来就
    // 是网格分辨率表达不了、只走法线的那一层）。
    //
    // ⚠ 这里**刻意不乘 band**：裁剪是几何的事。层 1/2 的梯度是"高光碎度"
    //   的主要来源，砍掉它们水面立刻读成一块抛光的塑料。
    grad = waveH * (VENN_LAYER_W.x * g0 * fade +
                    VENN_LAYER_W.y * g1 * fadeMid +
                    VENN_LAYER_W.z * g2) * 0.45;
}

#endif // VENN_WATER_GLSL
