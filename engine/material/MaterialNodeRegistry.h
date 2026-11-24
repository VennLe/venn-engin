#pragma once
// ============================================================
// material/MaterialNodeRegistry —— 材质节点库的单一事实源（SSOT）
//
// ------------------------------------------------------------
// 为什么是一张 X-macro 表
// ------------------------------------------------------------
// 节点库 UI、默认参数、端口签名、校验时的类型表、成本权重、中文词条
// 如果各写一份，加一个节点要改五处，漏一处就出现「画布上能摆、校验
// 不认」这种最难查的错。这里让一份声明派生全部：
//
//   X(枚举名, 展示名, 阶段, ALU 成本, 输入签名, 输出签名)
//
// 端口签名格式：name:Type:Label[:opt]，多条用 '|' 分隔。
// Type 必须是 MGType 的短名（Float/Vec2/Vec3/Vec4/Texture/Bool/
// String/Material），由 MaterialGraph.cpp 的 parsePortSig() 解析。
//
// ------------------------------------------------------------
// P0 的边界
// ------------------------------------------------------------
// P0 是**只读可视化**：graphFromParams() 只会生成 Const* 与 Output
// 两种形态。运算节点（Add/Mul/Lerp/Fresnel/Noise）在这一期只登记签名
// 与成本，不生成 GLSL、不参与求值、不产生任何 .spv。把它们先登记是
// 为了让 P1 接编辑时不必再改数据模型；`VertexOffset` 是 P4 边界的
// 哨兵节点，存在即为了让 validateGraph() 有一条可断言的拒绝路径。
//
// ⚠ 本文件是纯数据，不 include ImGui、不 include Vulkan。
// ============================================================

namespace materialgraph {

// 与 MaterialGraph.h 的 MGStage 保持一致；这里提前声明一个 POD 枚举，
// 避免两个头文件互相 include（注册表被 IR 头文件 X-macro 展开）。
enum class MGNodeStage : unsigned char { Fragment = 0, Vertex = 1, Both = 2 };

// ------------------------------------------------------------
// 输出槽白名单：一一对应 `Material::Params` / `.vmat` 的既有字段。
// 这是「图不取代参数化材质」的兑现点 —— **不允许自定义输出槽**。
// 13 个槽 = 14 个现有 .vmat 全部共有的 13 个公共字段；
// 三个贴图槽（albedo/normal/orm）是可选字段，缺省为空串。
// ------------------------------------------------------------
#define VENN_MATERIAL_SLOTS(X)                                                  \
    X(BaseColor,    "baseColor",    "Vec4",   "Base Color")                    \
    X(Metallic,     "metallic",     "Float",  "Metallic")                      \
    X(Roughness,    "roughness",    "Float",  "Roughness")                     \
    X(NormalScale,  "normalScale",  "Float",  "Normal Scale")                  \
    X(Ao,           "ao",           "Float",  "AO")                           \
    X(Emissive,     "emissive",     "Vec3",   "Emissive")                     \
    X(AlphaCutoff,  "alphaCutoff",  "Float",  "Alpha Cutoff")                 \
    X(AlphaMode,    "alphaMode",    "String", "Alpha Mode")                   \
    X(ShadingModel, "shadingModel", "String", "Shading Model")                 \
    X(DoubleSided,  "doubleSided",  "Bool",   "Double Sided")                 \
    X(Albedo,       "albedo",       "String", "Albedo Map")                   \
    X(Normal,       "normal",       "String", "Normal Map")                   \
    X(Orm,          "orm",          "String", "ORM Map")

// ------------------------------------------------------------
// 节点表。Output 的输入端口由 VENN_MATERIAL_SLOTS 派生（不在表里重复）。
// ------------------------------------------------------------
#define VENN_MATERIAL_NODES(X)                                                  \
    X(ConstScalar,   "Constant",        Fragment, 1,                           \
      "",                                                                     \
      "out:Float:Value")                                                       \
    X(ConstVec3,     "Vector 3",        Fragment, 1,                           \
      "",                                                                     \
      "out:Vec3:Value")                                                        \
    X(ConstColor,    "Color",           Fragment, 1,                           \
      "",                                                                     \
      "out:Vec4:Color")                                                        \
    X(ConstString,   "String",          Fragment, 1,                           \
      "",                                                                     \
      "out:String:Value")                                                      \
    X(ConstBool,     "Boolean",         Fragment, 1,                           \
      "",                                                                     \
      "out:Bool:Value")                                                        \
    X(TextureSample, "Texture",         Fragment, 4,                           \
      "uv:Vec2:UV:opt|tex:Texture:Texture",                                   \
      "rgba:Vec4:RGBA|r:Float:Red")                                            \
    X(Add,           "Add",             Fragment, 2,                           \
      "a:Vec3:A|b:Vec3:B",                                                     \
      "out:Vec3:Result")                                                       \
    X(Mul,           "Multiply",        Fragment, 2,                           \
      "a:Vec3:A|b:Vec3:B",                                                     \
      "out:Vec3:Result")                                                       \
    X(Lerp,          "Lerp",            Fragment, 3,                           \
      "a:Vec3:A|b:Vec3:B|t:Float:T",                                          \
      "out:Vec3:Result")                                                       \
    X(Fresnel,       "Fresnel",         Fragment, 8,                           \
      "n:Vec3:Normal|v:Vec3:View|p:Float:Power",                              \
      "out:Float:Result")                                                      \
    X(Noise,         "Noise",           Fragment, 12,                          \
      "uv:Vec2:UV|scale:Float:Scale",                                          \
      "out:Float:Result")                                                      \
    X(VertexOffset,  "Vertex Offset",   Vertex,   8,                           \
      "amount:Float:Amount",                                                   \
      "out:Vec3:Offset")                                                       \
    X(Output,        "Output",          Fragment, 0,                           \
      "*",                                                                     \
      "")

// 由 X-macro 派生的节点键枚举（自检用来断言表项数量）。
#define VENN_MG_ENUM(Name, Label, Stage, Cost, InSig, OutSig)  kNode##Name,
enum MGNodeKey : unsigned int {
    VENN_MATERIAL_NODES(VENN_MG_ENUM)
    kNodeCount
};
#undef VENN_MG_ENUM

// 槽枚举与数量（Output 的输入端口索引就是这个枚举值）。
#define VENN_MG_SLOT_ENUM(Name, Key, Type, Label)  MGSlot_##Name,
enum MGSlotIndex : unsigned int {
    VENN_MATERIAL_SLOTS(VENN_MG_SLOT_ENUM)
    kMaterialSlotCount = 13
};
#undef VENN_MG_SLOT_ENUM

}  // namespace materialgraph
