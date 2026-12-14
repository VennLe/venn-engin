#version 450
// ============================================================
// grass.vert —— #472 草实例化顶点着色器
//
// 与 pbr.inst.vert 的区别：实例数据不走 set0/binding13 的 SSBO，而走
// **逐实例顶点属性**（VK_VERTEX_INPUT_RATE_INSTANCE）。这样草完全不碰
// 前向合批的 instance buffer / firstInstance / DRAW-BATCH 统计 —— 老场景
// 以及 verify_instancing 的像素等价判据都不受影响。
//
//   binding 0 (per-vertex)   location 0 : vec4  草叶局部坐标
//   binding 1 (per-instance) location 2 : vec4  posLength
//                            location 3 : vec4  rotPhase
//                            location 4 : vec4  tint
//   set 0 binding 0         : FrameUBO  （只取 view / proj）
//   push constant           : GrassWind（128 B，与前向 range 对齐）
//
// 风摆动数学必须与 engine/foliage/GrassField.h 的 windDisplacement
// **逐项一致** —— 那边保留了 CPU 版供自检验证有界性/阻尼/根部固定。
// ============================================================

// 完整复制 FrameUBO 前缀布局（与 pbr.vert 一致）。set 0 的 UBO 允许
// shader 声明比实际 buffer 短，但完整声明能避开跨阶段布局检查的歧义。
layout(set = 0, binding = 0) uniform FrameUBO {
    mat4 view;
    mat4 proj;
    vec4 lightDir;
    vec4 lightColor;
    vec4 camPos;
    mat4 lightSpace[4];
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

layout(push_constant) uniform GrassPush {
    mat4 reserved;    // 与 render::PushConstants::model 对齐，草不用
    vec4 dirTime;     // xyz = 风向(单位), w = 时间(秒)
    vec4 params;      // x = 强度 y = 布朗 z = 阻尼 w = 根径
    vec4 rootColor;
    vec4 tipColor;
} gp;

layout(location = 0) in vec4 inBlade;      // x = ±0.5(半宽), y = h(0..1), w = h
layout(location = 2) in vec4 inPosLength;  // xyz = 根部世界坐标, w = 长度
layout(location = 3) in vec4 inRotPhase;   // yaw / lean / phase / 全宽
layout(location = 4) in vec4 inTint;       // rgb = 颜色变体

layout(location = 0) out vec3 outColor;
layout(location = 1) out float outH;
// 2026-12-11：世界坐标与法线，供 grass.frag 采 CSM / GI。
layout(location = 2) out vec3 vWorldPos;
layout(location = 3) out vec3 vNormal;

// 草叶的世界坐标变换（几何 + 风场），与 grass.shadow.vert 共用同一份。
#include "venn_grass_blade.glsl"

void main() {
    // 草叶的世界坐标变换（几何 + 风场）抽在 venn_grass_blade.glsl 里，
    // grass.shadow.vert 共用同一份 —— 两处各写一遍的话，影子与草叶会按
    // 两套公式摆，自阴影条纹刷满草地且不报错。
    float h;
    const vec3 world = vennGrassBladeWorld(inBlade, inPosLength, inRotPhase, h);

    gl_Position = ubo.proj * ubo.view * vec4(world, 1.0);
    outColor = mix(gp.rootColor.rgb, gp.tipColor.rgb, h) * inTint.rgb;
    outH = h;

    // ---------------- 2026-12-11：接光照要的世界坐标与法线 ----------------
    vWorldPos = world;
    // 法线**朝世界 +Z**（引擎 Z-up），不是草叶的面法线。
    // 草叶是双面薄片（cullMode = NONE）：用面法线的话，一半草叶背对太阳
    // 会直接黑掉，逆光时整片草地发黑。这与 FoliageMesh.cpp 的 kUpCard
    // （"薄片法线统一朝上"）是同一条约定。
    // ⚠ 草叶几何本身沿 +Y 生长（上面那段是既有实现），那是一处历史不一致，
    //   本次不动 —— 改了会动到 verify_grass_gpu 的既有像素判据。法线只
    //   影响受光方向，不改几何。
    vNormal = vec3(0.0, 0.0, 1.0);
}
