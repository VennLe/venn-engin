#version 450
// ============================================================
// sky.frag —— 天空盒背景（片元实时求值）
//
// 本文件现在只做一件事：把视线方向交给 sky_model.glsl 的
// `vennSkyRadiance()`。所有参数（颜色 / 云 / 星 / 太阳）都从
// push constant 来，由 Sky & Atmosphere 面板在运行时写。
//
// ---- 为什么从"采样立方体贴图"改成"实时算" ----
//   以前这里是 `texture(skyMap, dir)`，天空由 sky_cube.comp 烘一张
//   128² 立方体。改成实时算之后：
//     · 面板拖动滑条**立刻**见效，不需要重烘 IBL（重烘要几十毫秒，
//       拖动时是一卡一卡的）；
//     · 云边与星点按像素中心求值，没有立方体分辨率的台阶；
//     · 与烘焙路径读**同一个函数、同一份参数**，一致性由"只有一处
//       公式"保证 —— 这比"只有一份数据"更强（数据会过期，代码不会）。
//   立方体仍然要烘，但它只服务 IBL / 反射，不再服务背景。
//
// ---- 为什么不是"背景用一套、烘焙用另一套" ----
//   那样一改天顶色，背景变了而球面反射没变（或反过来），
//   是最难查的那类不一致。共享 sky_model.glsl 把这类漂移从
//   "靠人记住"变成"编译期只有一处"。
// ============================================================

layout(location = 0) in vec3 vDir;
layout(location = 0) out vec4 outColor;

#include "sky_model.glsl"

// ---- 大气散射参数（2026-12-11）----
// 背景 pass 不能把第 9 个 vec4 塞进 push constant：它与主前向共用
// 同一条 set 0 绑定，push 范围必须与主前向逐字段一致（128 字节），
// 范围一旦不同，验证层会把前向绑好的 set 0 判成"被 disturb"。
// 所以这四个数走 FrameUBO（set 0 / binding 0，本来就绑着）。
//
// ⚠ 这个块必须与 render/RenderTypes.h 的 FrameUBO **逐字段对应**
//   （std140，偏移由前面的字段决定）。它只声明到 skyAtmo —— 后面
//   没有字段了，所以这里就是完整声明。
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
    vec4 viewModeParams;
    vec4 shadowFilter;
    vec4 vfogParams;
    vec4 sssParams;
    vec4 pomParams;
    vec4 decalParams;
    vec4 probeParams;
    vec4 charLightDir;
    vec4 charLightColor;
    vec4 giParams;
    vec4 giGridMin;
    vec4 giGridInv;
    vec4 skyAtmo;
} ubo;

void main() {
    // 已经是 HDR 线性值，直接写进 HDR 目标，交给后处理做 tonemap。
    // 不做 clamp —— 太阳盘亮度 > 1 正是 bloom 的来源。
    outColor = vec4(vennSkyRadiance(vDir, ubo.skyAtmo), 1.0);
}
