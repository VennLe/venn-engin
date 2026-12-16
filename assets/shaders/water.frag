#version 450
// ============================================================
// water.frag —— 水面片元着色器（2026-10-21）
//
// 这一份片元是"用户要的真实细腻感"的全部所在，四段依次是：
//
//   1) 法线：4 项涌浪的解析梯度 + 两层细波纹噪声（顺流向拉长）
//   2) 折射：采样**本帧已画完的场景颜色**（带偏移），并用深度做有效性
//      校验 —— 偏移把前景物体拉进水面是这类着色器最典型的穿帮
//   3) 吸收：Beer–Lambert，按"垂直水深"把场景色推向深水色。
//      clarity 越高的水吸收越弱 → 浅处能看见底
//   4) 反射 + 高光 + 泡沫：菲涅尔混合天空立方体，Blinn-Phong 高光，
//      岸边（水浅）与浪尖（波形高）加噪声调制的白沫
//
// ------------------------------------------------------------
// 为什么水的深度测试是**手写**的
// ------------------------------------------------------------
// 这条通道没有深度附件（原因见 WaterPass.h 的文件头），所以"水面被
// 前景物体挡住"必须在这里自己判：从深度图重建场景世界坐标，比较
// 它与水面片元到相机的距离，场景更近就 discard。这与硬件深度测试
// 等价，只是要多一次采样 —— 换来的是"能在同一条通道里采样颜色"。
//
// ------------------------------------------------------------
// MSAA 深度：编两份
// ------------------------------------------------------------
// 深度图在多采样时只能用 sampler2DMS + texelFetch（见 space.glsl 顶部）。
// CMakeLists 的 SHADER_MSAA_DEPTH_SHADERS 里列了 water.frag，于是
//   water.frag.spv       单采样
//   water.msaa.frag.spv  多采样
// 运行期由 WaterPass 按 HdrTarget::samples() 选。
// ============================================================

#include "space.glsl"
#include "water_common.glsl"

layout(set = 0, binding = 0) uniform FrameUBO {
    mat4 view;
    mat4 proj;
    vec4 lightDir;
    vec4 lightColor;
    vec4 camPos;
    mat4 lightSpace[4];
    vec4 cameraParams;  // x=zNear y=zFar
    vec4 clusterDims;
    vec4 screenSize;    // x=width y=height z=1/width w=1/height
    vec4 lightParams;
    mat4 invViewProj;
} ubo;

layout(set = 0, binding = 10) uniform samplerCube skyMap;

layout(set = 1, binding = 0) uniform WaterUbo {
    vec4 shallow;  // rgb = 浅水色, w = opacity
    vec4 deep;     // rgb = 深水色, w = clarity
    vec4 p0;       // x=level y=waveHeight z=waveLength w=flowSpeed
    vec4 p1;       // x=flowDir.x y=flowDir.y z=ripple w=foam
    vec4 p2;       // x=refraction y=ior z=roughness w=time
    vec4 p3;       // x=kind y=shape z=halfX w=halfZ
    vec4 p4;       // x=bedLevel y=skirtBottom(world z)
    vec4 screen;   // x=width y=height z=1/width w=1/height
    vec4 camera;   // x=zNear y=zFar
} wub;

// 本帧已画完的不透明 + 透明场景色（水面之前的一次拷贝）
layout(set = 1, binding = 1) uniform sampler2D sceneColor;

// 场景深度（多采样时是 sampler2DMS，见 space.glsl）
#if VENN_MSAA_DEPTH
layout(set = 1, binding = 2) uniform sampler2DMS sceneDepth;
#else
layout(set = 1, binding = 2) uniform sampler2D sceneDepth;
#endif

// #W-OPTICS：三层频谱纹理，与 water.vert 的 binding 3 是同一张。
// 顶点用它算位移，片元用它重算法线 / 曲率（挤压生沫 + 焦散）。
layout(set = 1, binding = 3) uniform sampler2D spectrumTex;

layout(location = 0) in vec3 vWorld;
layout(location = 1) in vec3 vNrm;
layout(location = 2) in float vPart;
layout(location = 3) in vec2 vLocal;
layout(location = 4) in float vFade;

layout(location = 0) out vec4 outColor;

vec3 worldPosFromDepth(vec2 uv, float depth) {
    vec4 w = ubo.invViewProj * vec4(uv * 2.0 - 1.0, depth, 1.0);
    return w.xyz / w.w;
}

// ------------------------------------------------------------
// 侧壁（水体的截面）
// ------------------------------------------------------------
// 用户最直接的抱怨是"水体只有一个平面"。平面之所以看起来像纸，是因为
// 它的边界没有厚度：从低角度看过去，水面边缘直接断在半空。
//
// 侧壁补的就是这层厚度。它不做折射（折射是"透过去看水底"的事，而侧壁
// 背后是土），做的是三件更朴素的事：
//   ① Beer–Lambert：这个像素离水面多深就有多暗 —— 这一条让水体读起来
//      是"一汪水"而不是"一块色卡"；
//   ② 菲涅尔 + 天空：垂直面的反射比水平面弱，但掠射时同样会亮起来；
//   ③ 水线附近一条被噪声打散的亮边 + 沿水深流动的细纹。
vec3 shadeSkirt(vec3 P, vec3 N, float t) {
    const vec3 V = normalize(ubo.camPos.xyz - P);
    const float depthBelow = max(wub.p0.x - P.z, 0.0);
    const float absorb =
        1.0 - exp(-depthBelow * 0.65 / max(wub.deep.w, 0.02));
    vec3 body = mix(wub.shallow.rgb, wub.deep.rgb,
                    smoothstep(0.0, 1.0, absorb));
    body *= 0.82;   // 截面比水面暗一档：它后面是土，不是天空

    const float ior = clamp(wub.p2.y, 1.0, 2.5);
    const float f0 = pow((ior - 1.0) / (ior + 1.0), 2.0);
    const float fres =
        f0 + (1.0 - f0) * pow(1.0 - clamp(dot(N, V), 0.0, 1.0), 5.0);
    const vec3 R = reflect(-V, N);
    const vec3 skyDir = normalize(vec3(R.x, R.y, max(R.z, 0.04)));
    const vec3 refl = texture(skyMap, skyDir).rgb;
    vec3 col = mix(body, refl, clamp(fres * 0.6, 0.0, 1.0));

    // 沿水深的细纹：一个轴顺水平走向、一个轴是深度 —— 像水下的纹理柱，
    // 让垂直截面不至于是一块纯色
    const float along = dot(P.xy, normalize(vec2(1.0, 0.35)));
    const float n =
        vennValueNoise(vec2(along * 1.7, depthBelow * 3.2 - t * 0.35));
    col *= 0.86 + 0.28 * n;

    // 水线：水面以下很短的一段提亮 + 泡沫，与水面上的岸边泡沫接得上
    const float band = 1.0 - smoothstep(0.0, 0.45, depthBelow);
    col = mix(col, vec3(0.86, 0.93, 0.96),
              band * 0.55 * clamp(wub.p1.w, 0.0, 1.0));
    return col;
}

void main() {
    const vec2 uv = gl_FragCoord.xy * wub.screen.zw;
    const vec3 camPos = ubo.camPos.xyz;

    // 屏幕足迹（米/像素）—— **解析**估算，刻意不用 dFdx / fwidth。
    //
    // ⚠ 两个理由，都不是洁癖：
    //  ① 导数在三角形边界上**不连续**。varying 是透视校正的有理函数，相邻
    //     三角形的导数不同 → footprint 跨网格边跳 → LOD 跳 → 差分步长与
    //     采样层级一起跳 → 法线跳。症状是水面上沿网格走向的一圈细暗线，
    //     而且间距正好是网格间距（换网格密度就换间距，很好认）。
    //  ② GLSL 规定导数在非一致控制流里未定义，而本着色器前面就有 discard
    //     和 early return。
    //
    // 像素张角 = 2 / (proj[1][1] · 屏幕高度) 弧度（proj[1][1] = 1/tan(fovY/2)）；
    // 沿视线投到倾斜水面上还要除以 cosθ = |V.z|（水面几何法线恒为 +Z）。
    // 这一项只依赖位置与相机，**跨三角形连续**。
    //
    // 取沿视线方向（较长的那个）而不是开各向异性采样：真正的解法是采样器
    // 开各向异性 + 隐式 LOD，但这里**必须用显式 LOD** —— 差分步长要跟着它
    // 走（见 vennSpectrumWaves）。代价是掠射角下远处水面偏糊；那一档的正解
    // 是把法线方差补偿进 roughness（P1），不是在这里硬撑。
    const vec3 toCam = camPos - vWorld;
    const float camDist = length(toCam);
    const float pixelAngle = 2.0 / (abs(ubo.proj[1][1]) * wub.screen.y);
    const float cosT = max(abs(toCam.z) / max(camDist, 1.0e-4), 0.05);
    const float footprint = camDist * pixelAngle / cosT;

    // ---- 0) 手写深度测试：场景里有东西挡在水面前面就整片丢掉 ----
    const float sceneRawDepth = vennSceneDepth(sceneDepth, uv);
    const vec3 sceneW = worldPosFromDepth(uv, sceneRawDepth);
    const float sceneDist = length(sceneW - camPos);
    const float waterDist = length(vWorld - camPos);
    // 0.03 m 的偏置：水面与地形在岸边**几乎共面**，不偏置会跟地形打架
    //（表现为沿水线一圈闪烁的麻点）。
    if (sceneDist < waterDist - 0.03) discard;

    // ---- 0b) #W-FLOOD：全域水位的逐像素裁剪 ------------------------
    // 水位是一个**绝对高度**；地形低于它才有水。sceneW 是这一像素的视线
    // 穿过水面后打到的不透明地形（本通道不写深度，sceneDepth 里没有水
    // 面自己），所以 `level - sceneW.z` 就是垂直水深 h —— 它已经等价于
    // UE 材质图里 D × |viewDir.z| 修正后的结果，斜视不会被拉长。
    const float waterDepth = max(wub.p0.x - sceneW.z, 0.0);

    // 模式开关编码在 `camera.z` 的符号上（见 WaterPass.cpp 与 water.vert）：
    //   camera.z < 0 → 全域模式，|camera.z| = ShoreFade，camera.w = minDepth
    //   camera.z > 0 → 旧模式，这两个保留位谁都不读（逐位不变）
    const bool floodMode = wub.camera.z < 0.0;
    float waterMask = 1.0;
    if (floodMode) {
        // ① 平地上绝不留薄薄一层水膜：D < 5 cm → discard
        if (waterDepth < wub.camera.w) discard;
        // ② WaterMask = Saturate((h − minDepth) / ShoreFade)
        //    D≈0（平地 / 高地）→ 0；深洼地 → 1
        waterMask = vennFloodMask(waterDepth, abs(wub.camera.z),
                                  wub.camera.w);
        if (waterMask <= 0.0) discard;
        // ③ 输出见文件末尾：alpha 接的就是 WaterMask。本通道 blend 为
        //    SRC_ALPHA / ONE_MINUS_SRC_ALPHA → Mask=0 的像素逐点不变，
        //    与 UE 材质里接 Translucent Opacity 完全同一回事。
    }

    // ---- 侧壁：走另一条更简单的着色路径（不折射、不做高光）----
    if (vPart > 0.5) {
        outColor = vec4(shadeSkirt(vWorld, normalize(vNrm), wub.p2.w), 1.0);
        return;
    }

    // ---- 1) 法线：三层频谱梯度 + 细波纹噪声 ----
    const float t = wub.p2.w;
    const vec2 xz = vWorld.xy;

    float h;
    vec2 grad;
    float lap = 0.0;
    if (wub.p4.w > 0.5) {
        // 与 water.vert **逐参数一致**（vLocal / vFade 就是它传过来的），
        // 这是几何起伏与法线反光不打架的唯一保证。
        //
        // ⚠ 第 8 个参数（几何间距）这里**刻意传 0 = 不裁剪**，与 vert 不同。
        //   裁剪是"网格采不出来"的问题，只属于**位移**；而片元里的 h 喂的
        //   是浪尖泡沫 / 逆光浪峰，是逐像素的，不受网格限制。若这里也跟着
        //   裁，泡沫量就会**随半径滑块（网格密度）变** —— 一个物理参数
        //   没动、泡沫却变了的现象，比几何欠采样更难查。
        //   传 0 时 vennGeomBandMask 精确返回全 1，h 与改动前**逐位相同**。
        //   屏幕足迹则传**真实值**：片元是逐像素的，该按 mip 走（远处一个
        //   像素盖住多个纹素时继续读 LOD0 就是走样 = 高光乱跳）。
        vennSpectrumWaves(spectrumTex, vLocal, t, wub.p0.y, wub.p4.z,
                          wub.p1.xy, vFade, 0.0, footprint, h, grad, lap);
    } else {
        vennWaterWaves(xz, t, wub.p0.y, wub.p0.z, 0.0, h, grad);
    }

    // 流向：归一化后的方向 + 垂直于它的分量。河水的条纹就是"沿流向
    // 把噪声坐标拉长"得到的 —— 不需要额外的贴图。
    vec2 fdir = wub.p1.xy;
    const float flen = length(fdir);
    fdir = (flen > 1e-4) ? (fdir / flen) : vec2(1.0, 0.0);
    const vec2 fperp = vec2(-fdir.y, fdir.x);
    const float flowSpeed = wub.p0.w;

    // #W-P2 双相位 flowmap：
    //  相位 A —— 低频噪声场随 t 缓慢滚动，把流向局部弯折一个角度。真实
    //    水流遇到深浅变化会分叉/汇合，单相位那种笔直匀速的条纹读起来像
    //    塑料。弯折量只作用于细波纹（不碰几何、不碰浪尖泡沫）。
    //  相位 B —— 偏转后的第二组坐标，用不同频率与漂移速度，叠出"主流
    //    上的细流"。两层相位差是随时间演化的，不会锁成一张静止的网。
    // ⚠ waves=0 时 rip=0 → 下面整段 ng*rip 归零 → 镜面判据不受影响。
    const float bend = vennGradientNoise(xz * 0.07 +
                                         vec2(t * 0.045, -t * 0.030));
    const vec2 dirA = normalize(fdir + fperp * bend * VENN_FLOW_BEND);
    const vec2 perpA = vec2(-dirA.y, dirA.x);
    vec2 sp = vec2(dot(xz, dirA) * 0.3, dot(xz, perpA));
    sp.x -= flowSpeed * t * VENN_FLOW_PHASE_A;
    // 相位 B：近似垂直于 A，反向、慢速漂移，坐标频率也错开
    vec2 sp2 = vec2(dot(xz, perpA) * 0.45, dot(xz, dirA) * 0.8);
    sp2.x += flowSpeed * t * VENN_FLOW_PHASE_B;

    const float rip = wub.p1.z;
    vec2 ng = vec2(0.0);
    // 三层：被相位 A 拉长的一层（主流向）+ 相位 B 的细流 + 各向同性高频
    // 细纹。第三层是"细腻感"的关键：只有两层时掠射角下水面会读成一块
    // 光滑的塑料，加一层高频就够让高光碎起来。
    ng += vennNoiseGrad(sp * 1.6, 0.06, 0.016);
    ng += vennNoiseGrad(sp2 * 2.4 + vec2(t * 0.11, -t * 0.07), 0.06, 0.011);
    ng += vennNoiseGrad(xz * 6.8 + vec2(-t * 0.19, t * 0.13), 0.05, 0.007);
    grad += ng * rip * 3.0;

    vec3 N = normalize(vec3(-grad.x, -grad.y, 1.0));

    // ---- 2) 折射：本帧场景色 + 偏移，并校验偏移后的样本是否合法 ----
    const vec3 V = normalize(camPos - vWorld);

    // `waterDepth` 在 0b 段已经算好（全域水位裁剪与折射共用**同一份**
    // 真实垂直水深，避免两处各算一遍导致岸线和水底图案对不上）。
    // 水面之上（天空 / 岸边高处）夹到 0，那时水是"薄薄一层"、几乎全透。

    // 偏移量随水深衰减：浅水处拧得厉害（能看到水底的砂石位移），
    // 深水处几乎没有可参照的东西，拧太多只会让画面抖。
    const float distort = wub.p2.x * 0.06 /
                          (1.0 + waterDepth * 0.55);
    vec2 refUv = uv + N.xy * distort;
    refUv = clamp(refUv, vec2(0.0015), vec2(0.9985));

    // 有效性校验：如果偏移后的位置采到的是**比水面更近**的几何，
    // 说明我们把前景物体的像素拖进了水面（典型穿帮：岸边石头被"吸"
    // 进水里的扭曲）。这时退回不偏移的样本。
    const float refRawDepth = vennSceneDepth(sceneDepth, refUv);
    const vec3 refSceneW = worldPosFromDepth(refUv, refRawDepth);
    if (length(refSceneW - camPos) < waterDist - 0.05) {
        refUv = uv;
    }
    // 水底图案**跟着波纹偏移**：refUv 已经带了 N.xy 的折射扭曲，
    // 上面的偏移有效性校验保证不会把前景物体拖进水里。
    vec3 refracted = texture(sceneColor, refUv).rgb;

    // ---- 3) 吸收：水越深，红光衰减越快（Beer–Lambert 逐通道）----
    // VENN_ABSORB = (0.62, 0.28, 0.16) / clarity —— 红光的消光系数最大，
    // 深水自然偏向青蓝，而不是靠一张色卡硬染上去。
    vec3 transmit = vennAbsorbRGB(waterDepth, wub.deep.w);
    if (wub.p4.w < 0.5) {
        const float a = 1.0 - exp(-waterDepth * 0.65 / max(wub.deep.w, 0.02));
        transmit = vec3(1.0 - a);   // 关闭频谱时保持旧吸收曲线
    }
    refracted *= transmit;

    // ---- 3b) 焦散：用简化波面估算光线聚拢，把明暗变化投到水底 ----
    // lap 来自随时间漂移的频谱采样 → 亮纹自然动起来。深水看不到底，
    // 按水深把强度收掉，免得整片水面泛白。
    if (wub.p4.w > 0.5 && wub.p0.y > 1e-4) {
        const float caustic = vennCaustic(lap);
        const float bedVis = 1.0 - 0.75 * smoothstep(0.0, 6.0, waterDepth);
        refracted *= 1.0 + caustic * 0.22 * bedVis;
        refracted += vec3(0.24, 0.42, 0.38) *
                     max(caustic, 0.0) * 0.10 * bedVis;
    }

    const float absorb = 1.0 - transmit.g;
    const vec3 body = mix(wub.shallow.rgb, wub.deep.rgb,
                          smoothstep(0.0, 1.0, absorb));
    // 混合权重：吸收（深度）+ 表观浑浊（opacity）。opacity 的系数压到 0.5 ——
    // 它原本是 1.0，等于"只要水体不是完全清透就直接糊成一块色卡"，
    // 2 m 深的湖看不到底（2026-10-21 实测：碗形池塘整片都是一块青蓝，
    // 一点水底都不透）。0.5 让它仍能表达"浑浊"，但不至于压掉折射。
    const float bodyMix = clamp(absorb * 0.92 + wub.shallow.w * 0.5, 0.0, 1.0);
    vec3 col = mix(refracted, body, bodyMix);

    // ---- 4) 菲涅尔反射 ----
    // F0 由折射率算，水 1.333 → 0.02。看水面越斜，反射越强（这就是
    // "远看整片水是天空的颜色、低头才看得见水底"的来源）。
    const float ior = clamp(wub.p2.y, 1.0, 2.5);
    const float f0 = pow((ior - 1.0) / (ior + 1.0), 2.0);
    const float fres = f0 + (1.0 - f0) * pow(1.0 - clamp(dot(N, V), 0.0, 1.0),
                                             5.0);
    const vec3 R = reflect(-V, N);
    // 只反射"水面以上"的方向；朝下的分量（不可能从天空来）夹到水平
    vec3 skyDir = vec3(R.x, R.y, max(R.z, 0.04));
    const vec3 refl = texture(skyMap, normalize(skyDir)).rgb;
    // 反射**带一点水色**：真实湖面反射天空时总被一层体色压过。纯镜面反射
    // 一片灰色天空会让整个水面读成"结冰"——2026-10-21 实测，掠射角下
    // 25 m 的池塘边缘是一大圈白，完全不像水。0.28 是"能看出来、又不假"的量。
    const vec3 reflTint = mix(vec3(1.0), wub.shallow.rgb * 1.8, 0.28);
    col = mix(col, refl * reflTint, clamp(fres, 0.0, 0.92));

    // ---- 5) 高光（GGX + 解析法线方差补偿）----
    // 旧版是 Blinn-Phong：shininess = mix(2400, 24, rough)，默认 rough=0.08
    // → ≈2210，波瓣比一个像素还窄，三层噪声法线上的亮点会帧间跳变。
    // GGX 的长尾本身就不容易"跳"，再把像素内被 mip 平均掉的法线方差折回
    // alpha²（LEAN）后，远处波瓣按屏幕足迹自然变宽 —— 这才是 P0 里"掠射角
    // 远处偏糊"那一档的正解，不是在足迹计算里硬撑。
    const vec3 L = normalize(-ubo.lightDir.xyz);
    const vec3 H = normalize(L + V);
    const float rough = clamp(wub.p2.z, 0.0, 1.0);
    const float NoH = max(dot(N, H), 0.0);
    const float NoV = max(dot(N, V), 1e-4);
    const float NoL = max(dot(L, N), 1e-4);
    // alpha 从 rough² 起（GGX 标准），叠加解析方差；夹到 [0.002, 1] 防止
    // 方差为 0 时退化成脉冲（0 粗糙度的镜面在光栅化下必然闪）。
    const float alpha = clamp(rough * rough +
                              vennNormalVariance(footprint, rough),
                              0.002, 1.0);
    const float D = vennDistributionGGX(NoH, alpha);
    const float G = vennGeometrySchlickGGX(NoV, rough) *
                    vennGeometrySchlickGGX(NoL, rough);
    // Schlick 菲涅尔复用上面算好的 f0（同一 ior，绝不重算第二份）
    const float vFres = f0 + (1.0 - f0) * pow(1.0 - max(dot(H, V), 0.0), 5.0);
    // 太阳的辐射强度在 lightDir.w 里（与 pbr.frag 的 radiance 同源）
    // 除以 4·NoV·NoL 是 microfacet 的归一化；保留原来的 (1.2 - 0.8·rough)
    // 作为水面的经验强度包络，避免完全照搬 PBR 后高光整体暗一档。
    col += ubo.lightColor.rgb * ubo.lightDir.w * (D * G * vFres) /
           max(4.0 * NoV * NoL, 1e-4) * (1.2 - rough * 0.8);

    // ---- 5b) 逆光的浪峰透出青绿色 ----
    // lightDir 是光的**传播方向**（指向被照物）。相机朝着光看时 V 与
    // lightDir 同向 → dot>0，即逆光。浪峰处水层最薄，透射光把那层
    // 青绿带出来；fres 越小（越正着看/越透）这一项越明显。
    const vec3 lightTravel = normalize(ubo.lightDir.xyz);
    const float back = pow(max(dot(V, lightTravel), 0.0), 3.0);
    const float crestN = smoothstep(
        0.30, 0.95, h / max(wub.p0.y * 0.85, 1e-4));
    col += back * crestN * vec3(0.05, 0.44, 0.38) *
           (0.45 + 0.55 * (1.0 - fres)) * 0.55;

    // ---- 6) 泡沫：岸边（水浅）+ 浪尖（陡到会破碎的浪），都用噪声打散 ----
    // 岸线泡沫的宽度要克制：1.5 m 的过渡带在缓坡池塘上会盖掉大半个水面
    // （碗形地形的边缘就是缓坡），看起来像结冰而不是水。0.25 m 只够勾出
    // 一条水线 —— 剩下的"浅水变亮"交给吸收去做，那才是物理的。
    const float shore = 1.0 - smoothstep(0.0, 0.10, waterDepth);
    // 白浪不是"浪有多高"，而是"浪有多陡" —— 深水重力波的破碎阈值是
    // 陡度 A/λ ≈ 1/7 ≈ 0.14（实际海面在 0.02~0.03 就开始起白沫）。
    // 只看相对波高的写法会让**平静的湖/池塘**也长出一片白斑（2026-10-21
    // 实测：湖面 preset 下四团白斑糊在中间，非常假）。
    const float steep = wub.p0.y / max(wub.p0.z, 0.05);
    const float whitecap = smoothstep(0.02, 0.075, steep);
    const float crest = smoothstep(0.55, 1.0,
                                   h / max(wub.p0.y * 0.85, 1e-4)) * whitecap;
    // 岸线泡沫要**斑驳**，不能是一条连续的白带：缓坡池塘上"水深 0~0.1 m"
    // 那圈范围有好几米宽，连成一片就是结了冰的边（2026-10-21 实测）。
    // 用一个阈值化的噪声把这条带打成碎块，只在噪声的高处留泡沫。
    const float lace = smoothstep(0.40, 0.72,
        vennValueNoise(xz * 2.6 + vec2(t * 0.22, -t * 0.15)));
    float foam = (shore * 0.30 * lace + crest * 0.50) *
                 clamp(wub.p1.w, 0.0, 1.0);
    // 噪声调制：没有它，岸边就是一条硬邦邦的白边
    foam *= 0.45 + 0.70 * vennValueNoise(xz * 2.2 + vec2(t * 0.25, t * 0.18));

    // ---- 6b) 挤压生沫：取主层海浪看局部面积比 ----
    // 波峰被压扁时 J < 0.85 → 白沫开始积累。P1 把"t 与 t-0.55 两个时刻"
    // 扩成 6 个回溯时刻（共 3.3 s）的指数加权最大值：浪从这点走过后，
    // 白沫留在原地按 exp(-0.85·Δ) 慢慢消散，而不是只亮在浪峰上。
    // 采样点始终是**同一 vLocal**、只回拨时间 —— 挪 local 会让泡沫跟浪走。
    // 近岸单独处理：vFade 由 3.2 m 估算水深给出，避免岸边糊成一片白。
    if (wub.p4.w > 0.5 && wub.p0.y > 1e-4) {
        vec2 wdir = wub.p1.xy;
        wdir = (length(wdir) > 1e-4) ? normalize(wdir) : vec2(1.0, 0.0);
        const float nowC = vennFoamCompression(lap);
        const float lod0 = vennSpecLod(footprint, VENN_SPAN.x);
        const float stepDecay = exp(-VENN_FOAM_DECAY * VENN_FOAM_HISTORY);
        // 第一步就是 P0 的 vennFoamAccum（保留这个落点）；后面 5 步用
        // 同一个 local、只回拨时间，按 e^{-decay·k·Δ} 递减权重取最大。
        float squeeze = vennFoamAccum(
            nowC, vennFoamCompression(vennPastLap(
                spectrumTex, vLocal, t, wub.p4.z, wdir, lod0,
                VENN_FOAM_HISTORY)));
        float decay = stepDecay;
        for (int k = 2; k <= VENN_FOAM_TAPS; ++k) {
            const float lapK = vennPastLap(
                spectrumTex, vLocal, t, wub.p4.z, wdir, lod0,
                float(k) * VENN_FOAM_HISTORY);
            squeeze = max(squeeze, vennFoamCompression(lapK) * decay);
            decay *= stepDecay;
        }
        foam += squeeze * 0.28 *
                clamp(wub.p1.w, 0.0, 1.0) * (0.45 + 0.55 * vFade);
    }
    foam = clamp(foam, 0.0, 0.9);
    col = mix(col, vec3(0.86, 0.92, 0.94), foam);

    // #W-FLOOD：WaterMask 接 Opacity（UE 材质图第⑤步）。旧模式恒为 1，
    // 与改动前逐位一致；全域模式下 0 的像素由 SRC_ALPHA 混合原样保留地形。
    outColor = vec4(col, waterMask);
}
