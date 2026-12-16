#version 450
// ============================================================
// water.vert —— 水面 / 侧壁顶点着色器（2026-10-21 第六轮）
//
//   set 0 / binding 0 : FrameUBO（相机矩阵，与 pbr.vert 同一块）
//   set 1 / binding 0 : WaterUbo（这块水体的全部参数）
//   push constant     : model（只含平移 + 绕 z 旋转，缩放烘进网格）
//
// ------------------------------------------------------------
// 一块水体有两种几何，靠顶点里的 `part` 区分
// ------------------------------------------------------------
//   part = 0  水面：平坦网格 + 顶点着色器里加波浪
//   part = 1  侧壁顶：贴在水面高度上
//   part = 2  侧壁底：z 由 UBO 的 p4.y（池底以下）给出
//
// 为什么侧壁的高度不在 CPU 烘进顶点：水位是一个可以实时拖的滑块。
// 把"水面到池底"这段距离放进 UBO，拖水位就只是写 16 字节的事；
// 烘进顶点的话每拖一格都要重建顶点缓冲。
//
// 侧壁的存在解决了"水体是一张悬空的纸"——从任何角度看，水的边界都有
// 厚度，而且下沿沉在地形里（见 p4.y 的取值）。
//
// ⚠ 水面位移加在**世界 z** 上（先乘 model 再加），不是本地 z。
//   本地 z 加完再旋转的话，矩形水体一旦有 rotation，波峰就会朝侧面
//   倒过去 —— 而重力永远朝下，水面永远是水平的。
// ============================================================

#include "water_common.glsl"

layout(set = 0, binding = 0) uniform FrameUBO {
    mat4 view;
    mat4 proj;
    vec4 lightDir;
    vec4 lightColor;
    vec4 camPos;
} ubo;

layout(set = 1, binding = 0) uniform WaterUbo {
    vec4 shallow;  // rgb = 浅水色, w = opacity
    vec4 deep;     // rgb = 深水色, w = clarity
    vec4 p0;       // x=level y=waveHeight z=waveLength w=flowSpeed
    vec4 p1;       // x=flowDir.x y=flowDir.y z=ripple w=foam
    vec4 p2;       // x=refraction y=ior z=roughness w=time
    vec4 p3;       // x=kind y=shape z=halfX w=halfZ
    vec4 p4;       // x=bedLevel y=skirtBottom(world z) z/w reserved
    vec4 screen;   // x=width y=height z=1/width w=1/height
    vec4 camera;   // x=zNear y=zFar
} wub;

// #W-OPTICS：三层频谱纹理（R/G/B = 大浪 / 中浪 / 细浪）。
// 三层分辨率相同，靠 uv = local / span 的不同跨度实现分层采样。
// 顶点阶段用 textureLod（显式 LOD），片元阶段也调同一份函数。
layout(set = 1, binding = 3) uniform sampler2D spectrumTex;

layout(push_constant) uniform Push {
    mat4 model;
    // x = 这块网格的代表性顶点间距（米），由 WaterPass 按**生成网格的
    // 同一个函数**算出来（见 MeshData::spacing）。几何位移的频带裁剪靠它
    //（water_common.glsl 的 vennGeomBandMask）。0 = 不裁剪 = 改动前行为。
    // yzw 保留。
    vec4 meshInfo;
} push;

// 局部坐标。z 一律 0 —— 水面在 z=0，侧壁底由 part 决定。
layout(location = 0) in vec3 inPos;
layout(location = 1) in vec3 inNrm;
layout(location = 2) in float inPart;

layout(location = 0) out vec3 vWorld;
layout(location = 1) out vec3 vNrm;
layout(location = 2) out float vPart;
// 传给片元：局部坐标与近岸衰减。frag 用**同一组输入**重算波形，
// 保证"网格起伏"与"法线反光"严格同源（见 water_common.glsl 文件头）。
layout(location = 3) out vec2 vLocal;
layout(location = 4) out float vFade;

void main() {
    // 侧壁底：世界 z 是 wub.p4.y，模型已经把水面摆到 p0.x 了，所以本地 z
    // 就是两者之差。
    float localZ = (inPart > 1.5) ? (wub.p4.y - wub.p0.x) : 0.0;
    vec4 world = push.model * vec4(inPos.xy, localZ, 1.0);

    vNrm = normalize(mat3(push.model) * inNrm);
    vPart = inPart;

    // model 只含平移 + 绕 z 旋转（缩放烘在网格里），其 3×3 正交 →
    // transpose 就是逆。拿到局部 xy 才能按 footprint 估算水深。
    // GLSL 里 mat3 只能乘 vec3，所以补一个 0 的 z 分量再取 xy。
    mat3 invRot = transpose(mat3(push.model));
    vec2 local = (invRot * vec3(world.xy - push.model[3].xy, 0.0)).xy;

    // #W-FLOOD 模式开关编码在 `camera.z` 的符号上（见 WaterPass.cpp）：
    //   旧模式   camera.z = +3.2   近岸大浪阈值，按 footprint 解析估算水深
    //   全域模式 camera.z = -fade  WaterMask 过渡宽度，水深交给片元用
    //                             真实 sceneDepth 判
    // 用符号而不是新字段，是为了让 UBO 保持 144 B、旧模式逐位不变。
    const bool floodMode = wub.camera.z < 0.0;

    // ⚠ 全域模式下 **fade 恒为 1**：顶点阶段没有可采样的场景深度（要
    //   绑 MSAA 深度变体，见 docs/water_optics_2026-11-20.md §6）。而
    //   vert 与 frag 必须把同一个 fade 喂给 vennSpectrumWaves，否则几何
    //   起伏与法线反光会分家。所以近岸压低大浪这一项只在旧模式生效；
    //   全域模式改用片元的 WaterMask 淡出岸线（那才是地形真正说了算）。
    float fade = 1.0;
    if (!floodMode) {
        const float maxDepth = max(wub.p0.x - wub.p4.x, 0.0);
        const float shoreDepth = vennShoreDepthAt(
            local, wub.p3.zw, wub.p3.y, maxDepth);
        fade = vennShoreFade(shoreDepth);
    }
    vLocal = local;
    vFade = fade;

    // 水面和侧壁**顶圈**都加波浪：顶圈必须跟水面边界逐顶点重合，否则
    // 水面一波动就会从侧壁上沿脱开一条缝（尤其水高于地形的地方很明显）。
    // 侧壁底不动 —— 那是插在土里的，动它没意义。
    if (inPart < 1.5) {
        float h;
        vec2 grad;
        float lap;
        if (wub.p4.w > 0.5) {
            // 三层频谱 → 位移。主层风速默认 9 m/s（wub.p4.z）。
            // push.meshInfo.x = 网格间距：采不出来的层不进几何（否则顶点
            // 每帧按一个采不出来的波形乱跳 = 水面在闪）。
            // 屏幕足迹传 0：顶点阶段没有导数，夹到 mip 0（= 改动前逐位一致）。
            // 顶点采样**必须**用 LOD 0 —— 位移是逐顶点的，mip 平均会把浪压平。
            vennSpectrumWaves(spectrumTex, local, wub.p2.w, wub.p0.y,
                              wub.p4.z, wub.p1.xy, fade, push.meshInfo.x,
                              0.0, h, grad, lap);
        } else {
            // 关闭频谱时退回旧线性波（A/B 对比与老场景兜底）。
            vennWaterWaves(world.xy, wub.p2.w, wub.p0.y, wub.p0.z,
                           0.0, h, grad);
        }
        world.z += h;
    }

    vWorld = world.xyz;
    gl_Position = ubo.proj * ubo.view * world;
}
