#pragma once
// ============================================================
// material/MaterialGraphProgram —— P3/P4：材质图 → GPU 指令流
//
// 为什么是指令流而不是"每图一份 spv"：
//   pbr.frag 被编成 60 掩码 × 2 族 = 120 份 + 65 常规 = 185 份 spv。
//   若每张材质图再编一份，组合数会是"图数 × 185"，构建期与缓存都爆炸，
//   而且所有变体必须共用一份 VkPipelineLayout。借鉴 UE 的材质字节码：
//   把图编译成**定长指令数组**放进一个 SSBO（set0/binding28），
//   pbr.frag 里只有一个通用解释器。不同材质只是 program 下标不同，
//   spv 数量恒定。program 为空（count=0）时解释器整段跳过 → 逐像素基线。
//
// ------------------------------------------------------------
// 严格契约（C++ 与 GLSL 两侧必须逐字对齐）：
//   struct MGInstr { uvec4 h; vec4 imm; }         // 32 B
//     h.x = opcode(uint)  h.y = dst  h.z = a  h.w = b
//     imm = 立即数（常量值 / 参数 / 辅助寄存器下标），寄存器是 vec4
//   寄存器文件 64 个 vec4，dst/a/b ∈ [0,64)，解释器按 &63 钳位。
//   页表 gMat.graph.x/y 给出本材质指令区间的起点与条数，y=0 即关闭。
// ============================================================

#include "material/MaterialGraph.h"

#include <cstdint>
#include <string>
#include <vector>

namespace materialgraph {

// GLSL 解释器 MGOp_* 常量必须与此逐值一致（自检 mgProgramOpcodeParity 断言）。
enum class MGOp : std::uint32_t {
    Nop = 0,
    // ---- 载入 ----
    Const,          // dst = imm
    InUv,           // dst = vec4(vUV, 0, 1)
    InUv2,          // dst = vec4(uv2, 0, 1)
    InColor,        // dst = vColor
    InWorldPos,     // dst = vec4(vWorldPos, 1)
    InNormal,       // dst = vec4(normalize(vNormal), 0)
    InView,         // dst = vec4(normalize(camPos - vWorldPos), 0)
    InTangent,      // dst = vTangent
    // ---- 一元（imm.x = MGFunc1）----
    Unary,
    // ---- 二元（imm.x = MGFunc2）----
    Binary,
    // ---- 混合/阶跃（imm.x = MGFunc3）----
    Ternary,
    // ---- 向量 ----
    Dot, Cross, VecLength, VecDistance, Normalize, Reflect,
    CombineXyz,     // dst = vec4(a.x, b.x, imm.x, 1)
    Separate,       // dst = vec4(a[imm.x], 0, 0, 1)
    // ---- 纹理（imm.x = 页表贴图槽 0..10, a = uv）----
    SampleTexture,
    // ---- 程序纹理（imm.x = MGProc, a = uv）----
    Procedural,
    // ---- 闭包：imm.x = MGClosure，a=base b=params ----
    Closure,
    // ---- 输出（imm.x = MGOut）----
    WriteOut,
    // ---- P4：Switch / 多控制点曲线（追加在尾部，旧 opcode 值恒定）----
    Switch,         // 24: dst = cand[clamp(int(R[a].x),0,3)]
                    //     b=cand0, imm.y/z/w = cand1/2/3 的寄存器下标
    Curve,          // 25: dst.x = 分段曲线(R[a].x, imm = 4 个控制点 y)
    Count
};

// Unary 的 imm.x
enum class MGFunc1 : std::uint32_t {
    Sin = 0, Cos, Tan, Sqrt, Abs, Floor, Ceil, Round, Fract, Sign, Log, Exp,
    Invert, RgbToBw, Not, Count
};

// Binary 的 imm.x
enum class MGFunc2 : std::uint32_t {
    Add = 0, Sub, Mul, Div, Power, Min, Max, Modulo, LessThan, GreaterThan,
    Compare, BoolAnd, BoolOr, VecAdd, VecSub, VecMul, VecScale, Count
};

// Ternary 的 imm.x
enum class MGFunc3 : std::uint32_t {
    Clamp = 0, Step, Smoothstep, Mix, MapRange, ColorMix, BrightContrast,
    Gamma, HueSaturation, ColorRamp, Count
};

// Procedural 的 imm.x
enum class MGProc : std::uint32_t {
    Noise = 0, Checker, Gradient, Wave, Voronoi, WhiteNoise, Brick,
    Environment, Ies, Sky, Magic, Gabor, Count
};

// Closure 的 imm.x —— 决定 BRDF 分派与参数调制
enum class MGClosure : std::uint32_t {
    Principled = 0, Glass, Glossy, Translucent, Toon, Holdout,
    Mix, Add, Emission, VolumeAbsorption, VolumeScatter, PrincipledVolume,
    Count
};

// WriteOut 的 imm.x —— 覆盖 pbr.frag 里已有的同名量
enum class MGOut : std::uint32_t {
    BaseColor = 0, Metallic, Roughness, Emissive, Ao, Normal, Alpha, Count
};

struct MGInstr {
    std::uint32_t op = 0, dst = 0, a = 0, b = 0;
    float imm[4] = {0, 0, 0, 0};
};

struct MGProgram {
    std::vector<MGInstr> instr;
    int registerCount = 0;
    int cost = 0;
};

// 图 → 指令流。返回 false 表示图含不可表达的节点（err 给出原因）。
// program 为空代表常量图（应走 foldP2GraphToParams 快回路）。
bool compileGraphToProgram(const MaterialGraph& g, MGProgram& out,
                           std::string* err = nullptr);

// 指令流的确定性与合法性自检（MGRAPH-P4-SUMMARY，不占 *-TOTAL 名额）。
int runMaterialGraphProgramSelfTest();

}  // namespace materialgraph
