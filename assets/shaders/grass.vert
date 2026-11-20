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

void main() {
    const float h     = clamp(inBlade.y, 0.0, 1.0);
    const float len   = max(inPosLength.w, 0.001);
    const float width = max(inRotPhase.w, 0.001);
    const float yaw   = inRotPhase.x;
    const float c = cos(yaw);
    const float s = sin(yaw);

    // 草叶是 X-Y 平面上的一片渐细薄片，绕 Y 轴旋到实例朝向。
    vec3 local = vec3(inBlade.x * width, h * len, 0.0);
    vec3 rotated = vec3(local.x * c, local.y, local.x * s);
    // 初始倾斜：strandAt 的 leanRad，让整片草不会齐刷刷朝上。
    rotated.xz += vec2(c, s) * (inRotPhase.y * h * len);

    vec3 world = inPosLength.xyz + rotated;

    // ---------------- 风场 ----------------
    // 全局方向风 + 相位错开的高频布朗抖动，阻尼越大越稳。
    // 按 h^1.6 加权：根部严格不动，尖端摆得最多。
    const float strength = max(gp.params.x, 0.0);
    if (strength > 0.0 && h > 0.0) {
        const vec3  dir   = normalize(gp.dirTime.xyz);
        const float t     = gp.dirTime.w;
        const float damp  = clamp(gp.params.z, 0.0, 1.0);
        const float brown = max(gp.params.y, 0.0);
        const float amp   = strength * (1.0 - damp * 0.5);
        const float spatial = (inPosLength.x * dir.x +
                               inPosLength.z * dir.z) * 0.35;
        const float slow = sin(inRotPhase.z + t * 2.3 + spatial);
        const float fast = sin(inRotPhase.z * 1.7 + t * 5.1);
        const float gust = 0.62 * slow + 0.38 * (1.0 - damp) * fast * brown;
        const float bend = pow(h, 1.6);
        world += dir * (amp * gust * bend * len);
    }

    gl_Position = ubo.proj * ubo.view * vec4(world, 1.0);
    outColor = mix(gp.rootColor.rgb, gp.tipColor.rgb, h) * inTint.rgb;
    outH = h;
}
