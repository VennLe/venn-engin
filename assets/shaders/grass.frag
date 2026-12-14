#version 450
// ============================================================
// grass.frag —— 草叶片元着色器（#472 起草；2026-12-11 接光照）
//
// 【2026-12-11 的改动】
// 旧版只有 20 行：根→尖明度渐变 + 背面压暗，**零 uniform、零贴图**。
// 后果是草像一张自发光纸片 —— 正午和黄昏一个颜色，走进屋檐阴影不变暗，
// 也不吃上一轮刚做的 GI 探针体。这一版把它接到场景光照上：
//
//   直接光  = 太阳（ubo.lightDir/lightColor）× Lambert × CSM 可见度
//   环境光  = GI 探针体（网格外回退天空 irradianceMap）× ambientScale
//
// 【刻意保留的两条约束】
//   ① **不采样材质贴图、不碰 set 1..7**。草是几万片薄片，逐片元走完整
//      PBR 不划算，而且那会把草绑到前向的贴图 set 上 —— 正是当初刻意
//      避开的耦合。草的颜色仍然来自顶点阶段的 rootColor→tipColor 渐变。
//   ② **不接 clustered lighting**（set 0 的 binding 2/3 灯表）。局部光对
//      草的贡献远小于"草有没有被太阳照到"，省下每片元一次簇查询。
//
// 【为什么法线朝世界 +Z 而不是草叶面法线】
// 草叶是双面薄片（cullMode = NONE）。用面法线的话，一半的草叶背对太阳
// 会直接黑掉，逆光时整片草地发黑 —— 这正是 FoliageMesh.cpp 文件头第 2 条
// 说的"薄片法线统一朝上"（那里是 kUpCard）。本引擎是 Z-up，所以是 +Z。
// ⚠ 草叶几何本身沿 +Y 生长（grass.vert 的既有实现），这是另一处历史不
//   一致，本次不动（会改既有像素判据）。法线只影响受光方向，不动几何。
//
// 【CSM / GI 为什么走 include 而不是复制】
// venn_csm.glsl 有 140 行、venn_gi.glsl 有 27 行。复制一份进来等于把
// "阴影口径"变成两份：以后改了 pbr.frag 忘了改草，症状是"墙上的影子和
// 草上的影子对不齐"，而且不报错。共享头文件把不一致变成编译期只有一处。
// ============================================================

// 完整 FrameUBO（与 pbr.frag 逐字段一致）。草用其中：lightDir / lightColor /
// lightSpace / shadowParams / cascadeSplits / shadowBias / shadowFilter /
// lightParams / giParams / giGridMin / giGridInv / view。
layout(set = 0, binding = 0) uniform FrameUBO {
    mat4 view;
    mat4 proj;
    vec4 lightDir;         // xyz = 传播方向（指向被照物），w = 强度
    vec4 lightColor;       // rgb = 颜色
    vec4 camPos;
    mat4 lightSpace[4];
    vec4 cameraParams;
    vec4 clusterDims;
    vec4 screenSize;
    vec4 lightParams;      // x=灯数 y=环境光倍率
    mat4 invViewProj;
    vec4 envParams;        // x=IBL 开关
    vec4 shadowParams;     // x=级联数 y=最大阴影距离 z=淡出起点 w=总开关
    vec4 cascadeSplits;
    vec4 shadowBias;
    vec4 localShadowParams;
    vec4 fogParams;
    vec4 viewModeParams;
    vec4 shadowFilter;     // x=级联混合带宽 y=接触硬化
    vec4 vfogParams;
    vec4 sssParams;
    vec4 pomParams;
    vec4 decalParams;
    vec4 probeParams;
    vec4 charLightDir;
    vec4 charLightColor;
    vec4 giParams;         // x=总开关 y=强度 z=法线偏移 w=镜面遮挡
    vec4 giGridMin;
    vec4 giGridInv;
} ubo;

layout(set = 0, binding = 1) uniform sampler2DArrayShadow shadowMap;
layout(set = 0, binding = 7) uniform samplerCube irradianceMap;

#include "venn_gi.glsl"
#include "venn_csm.glsl"

layout(location = 0) in vec3 inColor;     // rootColor→tipColor 渐变 × 逐实例 tint
layout(location = 1) in float inH;        // 0 = 根部，1 = 尖部
layout(location = 2) in vec3 vWorldPos;
layout(location = 3) in vec3 vNormal;
layout(location = 0) out vec4 outColor;

void main() {
    // 法线朝世界 +Z（见文件头）。vNormal 已由顶点阶段归一化。
    const vec3 N = normalize(vNormal);

    // ---- 根尖渐变：根部暗、尖部亮 ----
    // 旧版把它乘在最终颜色上（0.58 + 0.42·h）；接了光照之后它更像是
    // **遮蔽**（根部被周围草叶挡住天光），所以保留同样的数值但只压环境光
    // —— 直接光那边已经有 CSM 负责遮挡了，压两遍会让草根发黑。
    const float ao = 0.58 + 0.42 * inH;

    // 双面草叶：背面略暗一点，近看有体积感，不会像一张纸。
    const float side = gl_FrontFacing ? 1.0 : 0.80;

    // ---------------- 直接光：太阳 ----------------
    const vec3 Ld = normalize(-ubo.lightDir.xyz);
    const vec3 radiance = ubo.lightColor.rgb * ubo.lightDir.w;
    const float NdotL = max(dot(N, Ld), 0.0);
    // 阴影只衰减直接光；环境光不受 CSM 影响（与 pbr.frag 同一口径）。
    const float shadow = shadowFactor(vWorldPos, NdotL);

    // Lambert：albedo/π × E。这里刻意不做镜面 —— 草叶的高光是噪声不是质感
    // （几万片各自朝向的薄片，逐片高光会闪成一片白点）。
    const vec3 albedo = inColor;
    const vec3 direct = albedo * (1.0 / 3.14159265359) * radiance *
                        NdotL * shadow;

    // ---------------- 环境光：GI 探针体 → 回退天空 IBL ----------------
    // 与 pbr.frag 同一套口径：探针体**已经包含**天空贡献，命中时是替换
    // 而不是叠加（叠加 = 把天光算两遍）。落在网格外时 vennGiIrradiance
    // 返回负值 → 退回 irradianceMap（它存的已经是 E/π）。
    vec3 irradiance;
    const bool giOn = ubo.giParams.x > 0.5;
    vec3 giIrr = vec3(-1.0);
    if (giOn) giIrr = vennGiIrradiance(vWorldPos, N);
    if (giOn && giIrr.x >= 0.0) {
        irradiance = giIrr;
    } else if (ubo.envParams.x > 0.5) {
        irradiance = texture(irradianceMap, N).rgb;
    } else {
        // IBL 关着（仅对照实验用）：给一个中性环境色，不让草纯黑。
        irradiance = vec3(0.18);
    }

    // lightParams.y = 环境光倍率，与 pbr.frag 共用同一个旋钮。
    const vec3 ambient = albedo * irradiance * ubo.lightParams.y * ao;

    outColor = vec4((direct + ambient) * side, 1.0);
}
