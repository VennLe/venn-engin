// ============================================================
// venn_grass_blade.glsl —— 草叶顶点的世界坐标变换（**前向与阴影共用**）
//
// 为什么必须共用一份（2026-12-13）：
//   草进阴影通道之后，同一片草叶在两个 Pass 里各算一次世界坐标。这两处
//   只要有一处数学不同步，症状就是"草在摆、影子按另一套公式摆" —— 影子与
//   草叶错位、自阴影条纹刷满整片草地，**而且不报任何错**。
//   这与树/灌木那次（pbr.vert + shadow.vert 共用 venn_foliage_wind.glsl）
//   是同一条纪律：把"靠人记住两处一致"变成"编译期只有一处"。
//
// 调用方必须已经声明：
//   · FrameUBO `ubo`（含 lightSpace[4]；前向用 view/proj）
//   · push 常量块 `gp`，字段名与 grass.vert / grass.shadow.vert 的
//     GrassWind 完全一致（dirTime / params）
//   · 入参由调用方传进来（inBlade / inPosLength / inRotPhase）
//
// 数学与 engine/foliage/GrassField.h 的 CPU 版 windDisplacement 逐项一致
// （2.3 / 5.1 频率、0.62 / 0.38 混合、h^1.6 弯曲、0.35 空间相位）。
// ============================================================

// 返回草叶顶点的**世界坐标**（米）。`h`（0..1，叶片上的归一化高度）通过
// out 参数带回 —— 前向要用它做根/尖颜色渐变。
vec3 vennGrassBladeWorld(vec4 blade, vec4 posLength, vec4 rotPhase,
                         out float h) {
    h = clamp(blade.y, 0.0, 1.0);
    const float len   = max(posLength.w, 0.001);
    const float width = max(rotPhase.w, 0.001);
    const float yaw   = rotPhase.x;
    const float c = cos(yaw);
    const float s = sin(yaw);

    // 草叶是 X-Y 平面上的一片渐细薄片，绕 Y 轴旋到实例朝向。
    vec3 local = vec3(blade.x * width, h * len, 0.0);
    vec3 rotated = vec3(local.x * c, local.y, local.x * s);
    // 初始倾斜：strandAt 的 leanRad，让整片草不会齐刷刷朝上。
    rotated.xz += vec2(c, s) * (rotPhase.y * h * len);

    vec3 world = posLength.xyz + rotated;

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
        const float spatial = (posLength.x * dir.x +
                               posLength.z * dir.z) * 0.35;
        const float slow = sin(rotPhase.z + t * 2.3 + spatial);
        const float fast = sin(rotPhase.z * 1.7 + t * 5.1);
        const float gust = 0.62 * slow + 0.38 * (1.0 - damp) * fast * brown;
        const float bend = pow(h, 1.6);
        world += dir * (amp * gust * bend * len);
    }
    return world;
}
