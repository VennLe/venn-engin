#ifndef VENN_CSM_GLSL
#define VENN_CSM_GLSL
// ============================================================
// venn_csm.glsl —— 级联阴影（CSM）采样，pbr.frag 与 grass.frag 共用
//
// 2026-12-11 从 pbr.frag 原样抽出（**一行数学都没改**）。
//
// 为什么抽出来：草接光照时要采样同一张阴影图，而这份实现有 140 行
// （级联选择 + 3×3 PCF + 距离淡出 + 接触硬化 + 级联间混合带）。复制一份
// 进 grass.frag 等于把"阴影口径"变成两份 —— 以后改了 pbr.frag 忘了改
// 草，症状是"墙上的影子和草上的影子对不齐"，而且不报错。共享头文件
// 把这类不一致从"靠人记住"变成"编译期只有一处"，与 common.glsl /
// sky_model.glsl 是同一个套路。
//
// ⚠ 前置条件（两个 includer 都满足）：
//   · 声明了 `FrameUBO ubo`（含 shadowParams / cascadeSplits / shadowBias /
//     shadowFilter / lightSpace[4] / view）
//   · 声明了 `layout(set = 0, binding = 1) uniform sampler2DArrayShadow shadowMap`
//   · VENN_PI 若用到需自行提供（本文件不用）
// ============================================================

// 三层"距离分级"：
//   ① **级联划分**：近处一级小而密，远处一级大而疏。分割点由 CPU 按
//      log/uniform 混合算好放进 ubo.cascadeSplits。
//   ② **级联选择按视深度**（不是世界距离、也不是 gl_FragCoord.z）：用
//      ubo.view 把世界点变到视图空间取 -z，与 CPU 侧算分割点是同一把尺子。
//   ③ **最大阴影距离 + 淡出**：超出 ubo.shadowParams.y 彻底没有阴影，并在
//      最后一段距离里 smoothstep 淡出，避免阴影在地平线处"一刀切"。
//
// 级联盒的构造见 ShadowPass::updateCascades —— 关键点是每级用**视锥切片的
// 包围球**（与光方向无关 → 相机平移时半径稳定），并把球心在光空间里量化到
// 纹素网格（消除相机移动时的阴影边缘抖动）。

// 按视深度选级联，返回 [0, 级联数)
int selectCascade(float viewDepth) {
    int n = int(ubo.shadowParams.x);
    int last = max(n - 1, 0);
    int c = last;   // 视深度超过所有分割点时落到最后一级
    for (int i = 0; i < 4; ++i) {
        if (i >= n) break;
        if (viewDepth <= ubo.cascadeSplits[i]) {
            c = i;
            break;
        }
    }
    return c;
}

// 3×3 PCF。单点采样会得到锯齿状硬边，对邻域取平均后边缘自然柔和。
// 核半径（纹素）随级联变远而变大：远级联一个纹素覆盖的世界尺寸更大，
// 用同样的纹素半径会显得更硬、也更容易随相机移动而闪烁。
//
// radiusScale 是 R3-1 接触硬化引入的额外乘子（1.0 = 不缩放，即旧行为）。
float pcfCascade(vec3 proj, int cascade, float bias, float radiusScale) {
    ivec3 size = textureSize(shadowMap, 0);
    vec2 texel = 1.0 / vec2(size.xy);
    float radius = ubo.shadowBias.z * (1.0 + ubo.shadowBias.w * float(cascade))
                   * radiusScale;

    float sum = 0.0;
    for (int x = -1; x <= 1; ++x) {
        for (int y = -1; y <= 1; ++y) {
            sum += texture(shadowMap,
                           vec4(proj.xy + vec2(x, y) * texel * radius,
                                float(cascade), proj.z - bias));
        }
    }
    return sum / 9.0;
}

// 采样**单一级联**的可见度（不含距离淡出）。落在本级正交盒之外 → 1.0。
// radiusScale 透传给 PCF（接触硬化用）。
//
// 之所以把"选级联 + 距离淡出"留在 shadowFactor 里、把单级采样拆出来：
// R3-1 的混合带需要**同时**采样相邻两级再按 depth 混合，只有单级版本
// 才能被复用两次而不重复那段盒外判断。
float sampleCascade(vec3 worldPos, int cascade, float NdotL,
                    float radiusScale) {
    vec4 lsp = ubo.lightSpace[cascade] * vec4(worldPos, 1.0);
    vec3 proj = lsp.xyz / lsp.w;
    // 只有 xy 需要从 NDC [-1,1] 映射到纹理坐标 [0,1]。
    // ⚠ z **不能**再 *0.5+0.5：光源投影是 Zero-to-One 约定（近=0 远=1，
    // 见 ShadowPass::updateCascades），深度已经是 Vulkan 的 [0,1]。
    // 再压一次会把参考深度变成实际深度的一半，整片覆盖区都会被误判成阴影。
    proj.xy = proj.xy * 0.5 + 0.5;

    // 落在本级的正交盒之外 → 视为无遮挡。**不能在这里淡出**：级联盒边缘
    // 在屏幕上是任意形状的，做淡出会留下一圈假的暗带。真正的距离淡出
    // 由 shadowFactor 负责（它只依赖视深度，与级联盒无关）。
    if (proj.z > 1.0 || proj.z < 0.0 || proj.x < 0.0 || proj.x > 1.0 ||
        proj.y < 0.0 || proj.y > 1.0) {
        return 1.0;
    }

    // 斜率相关深度偏移：表面越趋近平行于光线，自阴影条纹越严重
    float bias = max(ubo.shadowBias.y * (1.0 - NdotL), ubo.shadowBias.x);
    return pcfCascade(proj, cascade, bias, radiusScale);
}

// 返回 [0,1] 的**可见度**：1 = 完全受光，0 = 完全在阴影里。
float shadowFactor(vec3 worldPos, float NdotL) {
    if (ubo.shadowParams.w < 0.5) return 1.0;

    // 视深度：与 CPU 侧算分割点用的是同一把尺子（沿相机视线的线性深度）
    float viewDepth = -(ubo.view * vec4(worldPos, 1.0)).z;

    // ---- 距离分级：超出最大阴影距离 → 完全没有阴影 ----
    float maxDist = ubo.shadowParams.y;
    if (viewDepth > maxDist) return 1.0;
    // 最后一段距离线性淡出：1（完整阴影）→ 0（无阴影）。
    // 两个端点都连续，所以不会出现一圈突兀的边界。
    float fade = 1.0 - smoothstep(maxDist * ubo.shadowParams.z, maxDist,
                                  viewDepth);

    // ---- 选级联 ----
    int cascade = selectCascade(viewDepth);
    const int n = int(ubo.shadowParams.x);

    // ---- 接触硬化（R3-1 之②）----
    // 用接收点在**本级覆盖跨度内的相对位置**当作"离接触区多远"的代理：
    //   近端（t→0，物体与地面接触的地方）→ radiusScale 收到 1（最锐利，
    //     不会因 PCF 模糊而在地面接缝处漏出亮边）；
    //   远端（t→1）→ radiusScale 放大到 1 + strength·k，阴影自然变软。
    // hardenK 取 4 是经验值：配合默认 PCF 半径 1.0 纹素，最多到 5 纹素，
    // 恰好是 3×3 核在纹素被放大后仍不至于跨过整个核的程度。
    // strength = 0 时 radiusScale 恒为 1 → 逐位回到旧路径。
    float radiusScale = 1.0;
    if (ubo.shadowFilter.y > 0.001) {
        float splitEnd = cascade < 3 ? ubo.cascadeSplits[cascade]
                                     : maxDist;
        float t = clamp(viewDepth / max(splitEnd, 1e-3), 0.0, 1.0);
        radiusScale = mix(1.0, 1.0 + ubo.shadowFilter.y * 4.0, t);
    }

    float sh = sampleCascade(worldPos, cascade, NdotL, radiusScale);

    // ---- 级联间混合带（R3-1 之①）----
    // 级联交界处"本级的最后几个纹素"与"下一级的头几个纹素"分辨率不同，
    // 直接切换会在屏幕上留下一条亮线（本级分辨率更细 → 交界处阴影突然
    // 变锐/变糊）。做法：接收点落在"本级远端最后 band 比例"内时，同时
    // 采样下一级并按深度线性混合 —— 交界处两级各占一半，亮线被抹平。
    //
    // band 用**本级覆盖跨度**的比例表示（不是世界距离常量）：近级的
    // 跨度只有几米、远级有几十米，写死米数会让近级几乎全被混合带吃掉。
    float band = ubo.shadowFilter.x;
    if (band > 0.001 && cascade + 1 < n) {
        float splitEnd = ubo.cascadeSplits[cascade];
        float splitPrev = cascade > 0 ? ubo.cascadeSplits[cascade - 1] : 0.0;
        float span = max(splitEnd - splitPrev, 1e-3);
        float bandLo = splitEnd - span * band;
        if (viewDepth > bandLo) {
            float t = clamp((viewDepth - bandLo) / (span * band), 0.0, 1.0);
            float shNext = sampleCascade(worldPos, cascade + 1, NdotL,
                                         radiusScale);
            sh = mix(sh, shNext, t);
        }
    }

    return mix(1.0, sh, fade);
}

#endif   // VENN_CSM_GLSL
