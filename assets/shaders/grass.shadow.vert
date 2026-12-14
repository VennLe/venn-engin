#version 450
// ============================================================
// grass.shadow.vert —— 草的阴影深度图顶点着色器（P2，2026-12-13）
//
// 草进阴影通道之前，草只在前向 Pass 里画：草叶在地面上的影子**根本不存在**
// （地面不受草遮挡）。低角度阳光下"草地没有影子"是最容易露馅的一处。
//
// 与 shadow.vert 的关系：
//   · shadow.vert 走 assets::Vertex（普通网格）+ ShadowPushConstants(96B)，
//     由 ShadowCasterSet / BVH 驱动 —— 草实例不在那套快照里（它们是 GPU
//     实例化缓冲，不是一实体一网格），所以草只能在自己的 draw 里画。
//   · 本着色器与 grass.vert **共用 venn_grass_blade.glsl**（几何 + 风场），
//     差别只有最后一步投影：前向用 view/proj，这里用 ubo.lightSpace[级联]。
//
// push 常量布局与 grass.vert 的 GrassWind **逐字节相同**（128B），级联号借
// `reserved[0][0]` 传 —— 那是 GrassWind 里"前向的 model，草不用"的占位。
// 不新开一个 push 块的原因：GrassGpuPass 手里只有一份 GrassWind 结构，
// 两处 push 同一份内存最省事，也最不容易出现"两边推的东西不一致"。
//
// ⚠ 与 shadow.vert 一样**不对投影做 Y 翻转**：阴影图是自洽的，渲染与采样
//   用同一个矩阵，两边映射一致结果就正确。
// ============================================================

layout(set = 0, binding = 0) uniform FrameUBO {
    mat4 view;
    mat4 proj;
    vec4 lightDir;
    vec4 lightColor;
    vec4 camPos;
    mat4 lightSpace[4];   // 索引 = 级联号
    vec4 cameraParams;
    vec4 clusterDims;
    vec4 screenSize;
    vec4 lightParams;
    mat4 invViewProj;
    vec4 envParams;
    vec4 shadowParams;
    vec4 cascadeSplits;
    vec4 shadowBias;
    vec4 localShadowParams;
    vec4 fogParams;
} ubo;

layout(push_constant) uniform GrassShadowPush {
    mat4 reserved;    // [0][0] = 级联号（其余元素草不用）
    vec4 dirTime;     // xyz = 风向(单位), w = 时间(秒)
    vec4 params;      // x = 强度 y = 布朗 z = 阻尼 w = 根径
    vec4 rootColor;
    vec4 tipColor;
} gp;

// ⚠ 只声明真正读的属性。管线侧也只喂这三条 —— 多喂一条没被消费的顶点属性
//   会让校验层报 "Vertex attribute at location N not consumed by vertex
//   shader"。前向那份还读了 inTint（location 4），这里不需要。
layout(location = 0) in vec4 inBlade;      // x = ±0.5(半宽), y = h(0..1), w = h
layout(location = 2) in vec4 inPosLength;  // xyz = 根部世界坐标, w = 长度
layout(location = 3) in vec4 inRotPhase;   // yaw / lean / phase / 全宽

#include "venn_grass_blade.glsl"

void main() {
    float h;
    const vec3 world = vennGrassBladeWorld(inBlade, inPosLength, inRotPhase, h);

    const int cascade = int(gp.reserved[0][0] + 0.5);
    gl_Position = ubo.lightSpace[cascade] * vec4(world, 1.0);
}
