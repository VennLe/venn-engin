#version 450
// ============================================================
// grass.frag —— #472 草叶片元着色器
//
// 刻意不采样任何贴图、不接 clustered lighting：草是几万片薄片，逐片元
// 走完整 PBR 不划算，而且会要求 set 1..7 的贴图绑定 —— 那正是我想避免的
// 耦合。这里只做根→尖的明度渐变 + 背面压暗，输出进 HDR 前向附件，
// 后续的 Bloom / 色调映射照常作用。
// ============================================================

layout(location = 0) in vec3 inColor;
layout(location = 1) in float inH;
layout(location = 0) out vec4 outColor;

void main() {
    // 双面草叶：背面略暗一点，近看有体积感，不会像一张纸。
    const float side = gl_FrontFacing ? 1.0 : 0.80;
    const float shade = 0.58 + 0.42 * inH;
    outColor = vec4(inColor * shade * side, 1.0);
}
