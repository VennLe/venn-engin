#ifndef VENN_GI_GLSL
#define VENN_GI_GLSL
// ============================================================
// venn_gi.glsl —— 间接光探针体（GI-P0）采样，pbr.frag 与 grass.frag 共用
//
// 2026-12-11 从 pbr.frag 原样抽出（**一行数学都没改**）。
//
// 为什么抽出来：草接光照时要采同一份探针体。SH L1 的换算（半纹素偏移、
// E/π = L0 + (2/3)·(L1·N)、网格外返回负值）只要两边有一处不一致，症状就是
// "草比地面亮一档 / 草在探针体边缘出现一条暗带"，而且不报错。
//
// ⚠ 前置条件（两个 includer 都满足）：
//   · 声明了 `FrameUBO ubo`（含 giParams / giGridMin / giGridInv）
//   · 声明了下面这三个 sampler3D（binding 29/30/31）
// ============================================================

// 三张 3D 图分别是 R / G / B 通道的 SH L1：每 texel = vec4(L1.xyz, L0)。
// 分三张而不是打包成一张，是因为一张 RGBA 只有 4 个通道，装不下
// 4 系数 × 3 颜色通道 = 12 个分量。
layout(set = 0, binding = 29) uniform sampler3D giSHr;
layout(set = 0, binding = 30) uniform sampler3D giSHg;
layout(set = 0, binding = 31) uniform sampler3D giSHb;
// 间接光探针体：返回该世界坐标处的 E/π（与 irradianceMap 同一口径）。
// 落在网格外时返回**负值** —— 调用方据此退回天空 IBL（探针体只覆盖
// 场景包围盒，盒子外没有数据，硬用会把边缘拉出一条暗带）。
//
// uvw 的换算在 CPU 侧已经折好了半纹素偏移：
//   texcoord = (p - (min - 0.5·cell)) / (cell · dims)
// 于是探针 i 正好落在第 i 个纹素的**中心**，三线性插值与 CPU 侧的
// sampleIrradiance() 逐式对应（验证脚本靠这一点对拍）。
vec3 vennGiIrradiance(vec3 worldPos, vec3 n) {
    const vec3 p = worldPos + n * ubo.giParams.z;
    const vec3 uvw = (p - ubo.giGridMin.xyz) * ubo.giGridInv.xyz;
    if (uvw.x < 0.0 || uvw.y < 0.0 || uvw.z < 0.0 ||
        uvw.x > 1.0 || uvw.y > 1.0 || uvw.z > 1.0) {
        return vec3(-1.0);
    }
    const vec4 r = texture(giSHr, uvw);
    const vec4 g = texture(giSHg, uvw);
    const vec4 b = texture(giSHb, uvw);
    // E/π = L0 + (2/3)·(L1·N)。推导见 IrradianceVolume.cpp 的 projectSh。
    const vec3 e = vec3(r.w + 0.6666667 * dot(r.xyz, n),
                        g.w + 0.6666667 * dot(g.xyz, n),
                        b.w + 0.6666667 * dot(b.xyz, n));
    return max(e, vec3(0.0)) * ubo.giParams.y;
}

#endif   // VENN_GI_GLSL
