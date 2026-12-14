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
      "")                                                                      \
    /* ---- Blender Shader Editor parity pack (P2 opt-in, Fragment only) ---- */ \
    X(ConstVec2,          "Vector 2",            Fragment, 1,                  \
      "",                                                                      \
      "out:Vec2:Value")                                                        \
    X(TextureCoordinate,  "Texture Coordinate",  Fragment, 2,                  \
      "",                                                                      \
      "uv:Vec2:UV|position:Vec3:Position|normal:Vec3:Normal")                  \
    X(Geometry,           "Geometry",            Fragment, 2,                  \
      "",                                                                      \
      "position:Vec3:Position|normal:Vec3:Normal|view:Vec3:View")               \
    X(MathAdd,            "Math: Add",           Fragment, 2,                  \
      "a:Float:A:opt|b:Float:B:opt",                                           \
      "out:Float:Result")                                                      \
    X(MathSubtract,       "Math: Subtract",      Fragment, 2,                  \
      "a:Float:A:opt|b:Float:B:opt",                                           \
      "out:Float:Result")                                                      \
    X(MathMultiply,       "Math: Multiply",      Fragment, 2,                  \
      "a:Float:A:opt|b:Float:B:opt",                                           \
      "out:Float:Result")                                                      \
    X(MathDivide,         "Math: Divide",        Fragment, 2,                  \
      "a:Float:A:opt|b:Float:B:opt",                                           \
      "out:Float:Result")                                                      \
    X(MathPower,          "Math: Power",         Fragment, 4,                  \
      "a:Float:Base:opt|b:Float:Exponent:opt",                                 \
      "out:Float:Result")                                                      \
    X(MathSqrt,           "Math: Square Root",   Fragment, 3,                  \
      "a:Float:Value:opt",                                                     \
      "out:Float:Result")                                                      \
    X(MathAbs,            "Math: Absolute",      Fragment, 2,                  \
      "a:Float:Value:opt",                                                     \
      "out:Float:Result")                                                      \
    X(MathMin,            "Math: Minimum",       Fragment, 2,                  \
      "a:Float:A:opt|b:Float:B:opt",                                           \
      "out:Float:Result")                                                      \
    X(MathMax,            "Math: Maximum",       Fragment, 2,                  \
      "a:Float:A:opt|b:Float:B:opt",                                           \
      "out:Float:Result")                                                      \
    X(MathClamp,          "Math: Clamp",         Fragment, 2,                  \
      "a:Float:Value:opt|b:Float:Min:opt|c:Float:Max:opt",                     \
      "out:Float:Result")                                                      \
    X(MathFloor,          "Math: Floor",         Fragment, 2,                  \
      "a:Float:Value:opt",                                                     \
      "out:Float:Result")                                                      \
    X(MathCeil,           "Math: Ceil",          Fragment, 2,                  \
      "a:Float:Value:opt",                                                     \
      "out:Float:Result")                                                      \
    X(MathRound,          "Math: Round",         Fragment, 2,                  \
      "a:Float:Value:opt",                                                     \
      "out:Float:Result")                                                      \
    X(MathModulo,         "Math: Modulo",        Fragment, 3,                  \
      "a:Float:Value:opt|b:Float:Divisor:opt",                                 \
      "out:Float:Result")                                                      \
    X(MathSine,           "Math: Sine",          Fragment, 3,                  \
      "a:Float:Value:opt",                                                     \
      "out:Float:Result")                                                      \
    X(MathCosine,         "Math: Cosine",        Fragment, 3,                  \
      "a:Float:Value:opt",                                                     \
      "out:Float:Result")                                                      \
    X(MathTangent,        "Math: Tangent",       Fragment, 3,                  \
      "a:Float:Value:opt",                                                     \
      "out:Float:Result")                                                      \
    X(MathLog,            "Math: Logarithm",     Fragment, 3,                  \
      "a:Float:Value:opt",                                                     \
      "out:Float:Result")                                                      \
    X(MathExp,            "Math: Exponential",   Fragment, 3,                  \
      "a:Float:Value:opt",                                                     \
      "out:Float:Result")                                                      \
    X(MathSign,           "Math: Sign",          Fragment, 2,                  \
      "a:Float:Value:opt",                                                     \
      "out:Float:Result")                                                      \
    X(MathStep,           "Math: Step",          Fragment, 2,                  \
      "a:Float:Edge:opt|b:Float:Value:opt",                                    \
      "out:Float:Result")                                                      \
    X(MathSmoothstep,     "Math: Smoothstep",    Fragment, 6,                  \
      "a:Float:Edge 0:opt|b:Float:Edge 1:opt|c:Float:Value:opt",               \
      "out:Float:Result")                                                      \
    X(MathMix,            "Math: Mix",           Fragment, 3,                  \
      "a:Float:A:opt|b:Float:B:opt|t:Float:Factor:opt",                        \
      "out:Float:Result")                                                      \
    X(MathMapRange,       "Math: Map Range",     Fragment, 6,                  \
      "a:Float:Value:opt|b:Float:From Min:opt|c:Float:From Max:opt|"           \
      "d:Float:To Min:opt|e:Float:To Max:opt",                                 \
      "out:Float:Result")                                                      \
    X(MathLessThan,       "Math: Less Than",     Fragment, 2,                  \
      "a:Float:A:opt|b:Float:B:opt",                                           \
      "out:Float:Result")                                                      \
    X(MathGreaterThan,    "Math: Greater Than",  Fragment, 2,                  \
      "a:Float:A:opt|b:Float:B:opt",                                           \
      "out:Float:Result")                                                      \
    X(MathCompare,        "Math: Compare",       Fragment, 3,                  \
      "a:Float:A:opt|b:Float:B:opt|eps:Float:Epsilon:opt",                     \
      "out:Float:Result")                                                      \
    X(BooleanAnd,         "Boolean AND",         Fragment, 1,                  \
      "a:Bool:A:opt|b:Bool:B:opt",                                             \
      "out:Bool:Result")                                                       \
    X(BooleanOr,          "Boolean OR",          Fragment, 1,                  \
      "a:Bool:A:opt|b:Bool:B:opt",                                             \
      "out:Bool:Result")                                                       \
    X(BooleanNot,         "Boolean NOT",         Fragment, 1,                  \
      "a:Bool:Value:opt",                                                      \
      "out:Bool:Result")                                                       \
    X(VectorAdd,          "Vector: Add",         Fragment, 3,                  \
      "a:Vec3:A:opt|b:Vec3:B:opt",                                             \
      "out:Vec3:Result")                                                       \
    X(VectorSubtract,     "Vector: Subtract",    Fragment, 3,                  \
      "a:Vec3:A:opt|b:Vec3:B:opt",                                             \
      "out:Vec3:Result")                                                       \
    X(VectorMultiply,     "Vector: Multiply",    Fragment, 3,                  \
      "a:Vec3:A:opt|b:Vec3:B:opt",                                             \
      "out:Vec3:Result")                                                       \
    X(VectorScale,        "Vector: Scale",       Fragment, 2,                  \
      "a:Vec3:Vector:opt|s:Float:Scale:opt",                                   \
      "out:Vec3:Result")                                                       \
    X(VectorDot,          "Vector: Dot Product", Fragment, 4,                  \
      "a:Vec3:A:opt|b:Vec3:B:opt",                                             \
      "out:Float:Result")                                                      \
    X(VectorCross,        "Vector: Cross Product", Fragment, 6,                \
      "a:Vec3:A:opt|b:Vec3:B:opt",                                             \
      "out:Vec3:Result")                                                       \
    X(VectorLength,       "Vector: Length",      Fragment, 3,                  \
      "a:Vec3:Vector:opt",                                                     \
      "out:Float:Result")                                                      \
    X(VectorDistance,     "Vector: Distance",    Fragment, 4,                  \
      "a:Vec3:A:opt|b:Vec3:B:opt",                                             \
      "out:Float:Result")                                                      \
    X(VectorNormalize,    "Vector: Normalize",   Fragment, 4,                  \
      "a:Vec3:Vector:opt",                                                     \
      "out:Vec3:Result")                                                       \
    X(VectorReflect,      "Vector: Reflect",     Fragment, 5,                  \
      "a:Vec3:Incident:opt|b:Vec3:Normal:opt",                                 \
      "out:Vec3:Result")                                                       \
    X(CombineXYZ,         "Combine XYZ",         Fragment, 2,                  \
      "x:Float:X:opt|y:Float:Y:opt|z:Float:Z:opt",                             \
      "out:Vec3:Vector")                                                       \
    X(SeparateXYZ,        "Separate XYZ",        Fragment, 2,                  \
      "a:Vec3:Vector:opt",                                                     \
      "x:Float:X|y:Float:Y|z:Float:Z")                                         \
    X(VectorMix,          "Vector: Mix",         Fragment, 4,                  \
      "a:Vec3:A:opt|b:Vec3:B:opt|t:Float:Factor:opt",                          \
      "out:Vec3:Result")                                                       \
    X(ColorMix,           "Mix Color",           Fragment, 4,                  \
      "a:Vec3:A:opt|b:Vec3:B:opt|t:Float:Factor:opt",                          \
      "out:Vec3:Result")                                                       \
    X(ColorRamp,          "Color Ramp",          Fragment, 5,                  \
      "t:Float:Fac:opt|lo:Vec3:Low:opt|hi:Vec3:High:opt",                      \
      "out:Vec3:Color")                                                        \
    X(BrightContrast,     "Brightness / Contrast", Fragment, 5,                \
      "c:Vec3:Color:opt|b:Float:Bright:opt|k:Float:Contrast:opt",              \
      "out:Vec3:Color")                                                        \
    X(Gamma,              "Gamma",               Fragment, 4,                  \
      "c:Vec3:Color:opt|g:Float:Gamma:opt",                                    \
      "out:Vec3:Color")                                                        \
    X(InvertColor,        "Invert Color",        Fragment, 3,                  \
      "c:Vec3:Color:opt|f:Float:Fac:opt",                                      \
      "out:Vec3:Color")                                                        \
    X(HueSaturation,      "Hue / Saturation / Value", Fragment, 10,            \
      "c:Vec3:Color:opt|h:Float:Hue:opt|s:Float:Saturation:opt|"               \
      "v:Float:Value:opt",                                                     \
      "out:Vec3:Color")                                                        \
    X(RgbToBw,            "RGB to BW",           Fragment, 2,                  \
      "c:Vec3:Color:opt",                                                      \
      "out:Float:Value")                                                       \
    X(NoiseTexture,       "Noise Texture",       Fragment, 14,                 \
      "uv:Vec2:UV:opt|scale:Float:Scale:opt|detail:Float:Detail:opt",          \
      "color:Vec3:Color|fac:Float:Fac")                                        \
    X(CheckerTexture,     "Checker Texture",     Fragment, 5,                  \
      "uv:Vec2:UV:opt|scale:Float:Scale:opt",                                  \
      "color:Vec3:Color|fac:Float:Fac")                                        \
    X(GradientTexture,    "Gradient Texture",    Fragment, 5,                  \
      "uv:Vec2:UV:opt|scale:Float:Scale:opt",                                  \
      "color:Vec3:Color|fac:Float:Fac")                                        \
    X(WaveTexture,        "Wave Texture",        Fragment, 9,                  \
      "uv:Vec2:UV:opt|scale:Float:Scale:opt|distortion:Float:Distortion:opt",  \
      "color:Vec3:Color|fac:Float:Fac")                                        \
    X(VoronoiTexture,     "Voronoi Texture",     Fragment, 18,                 \
      "uv:Vec2:UV:opt|scale:Float:Scale:opt",                                  \
      "color:Vec3:Color|fac:Float:Fac")                                        \
    X(WhiteNoiseTexture,  "White Noise Texture", Fragment, 5,                  \
      "uv:Vec2:UV:opt",                                                        \
      "color:Vec3:Color|fac:Float:Fac")                                        \
    X(BrickTexture,       "Brick Texture",       Fragment, 10,                 \
      "uv:Vec2:UV:opt|scale:Float:Scale:opt|mortar:Float:Mortar:opt",          \
      "color:Vec3:Color|fac:Float:Fac")                                       \
    /* ---- Unit-1-safe additions from the "deferred" Blender list ---- */    \
    X(UvMap,              "UV Map",             Fragment, 2,                  \
      "",                                                                     \
      "uv:Vec2:UV")                                                           \
    X(VertexColor,        "Vertex Color",        Fragment, 2,                  \
      "",                                                                     \
      "color:Vec4:Color")                                                     \
    X(LightFalloff,       "Light Falloff",       Fragment, 5,                  \
      "color:Vec3:Color:opt|strength:Float:Strength:opt|"                      \
      "distance:Float:Distance:opt",                                           \
      "constant:Vec3:Constant|linear:Vec3:Linear|"                             \
      "quadratic:Vec3:Quadratic")                                              \
    X(ColorRampMulti,     "Color Ramp (4 stops)", Fragment, 8,                 \
      "fac:Float:Fac:opt",                                                     \
      "color:Vec3:Color")                                                     \
    X(FloatCurve,         "Float Curve",         Fragment, 6,                  \
      "value:Float:Value:opt",                                                 \
      "out:Float:Result")                                                     \
    X(RgbCurve,           "RGB Curve",           Fragment, 8,                  \
      "value:Float:Value:opt",                                                 \
      "out:Vec3:Color")                                                       \
    X(MenuSwitchFloat,    "Menu Switch (Float)", Fragment, 3,                  \
      "a:Float:A:opt|b:Float:B:opt|c:Float:C:opt|d:Float:D:opt|"               \
      "sel:Float:Switch:opt",                                                  \
      "out:Float:Result")                                                     \
    X(IndexSwitchFloat,   "Index Switch (Float)", Fragment, 3,                 \
      "a:Float:Index 0:opt|b:Float:Index 1:opt|"                               \
      "c:Float:Index 2:opt|d:Float:Index 3:opt|"                               \
      "sel:Float:Index:opt",                                                   \
      "out:Float:Result")                                                     \
    /* ---- P3/P4 closure / volume / world / attribute / assets ---- */       \
    X(Attribute,          "Attribute",           Fragment, 3,                  \
      "name:String:Name:opt",                                                  \
      "value:Vec4:Value")                                                     \
    X(PrincipledBsdf,     "Principled BSDF",     Fragment, 24,                 \
      "base:Vec4:Base Color:opt|metallic:Float:Metallic:opt|"                  \
      "roughness:Float:Roughness:opt|normal:Vec3:Normal:opt|"                  \
      "emission:Vec3:Emission:opt|alpha:Float:Alpha:opt",                      \
      "bsdf:Material:BSDF")                                                   \
    X(GlossyBsdf,         "Glossy BSDF",         Fragment, 16,                 \
      "color:Vec4:Color:opt|roughness:Float:Roughness:opt",                    \
      "bsdf:Material:BSDF")                                                   \
    X(GlassBsdf,          "Glass BSDF",          Fragment, 18,                 \
      "color:Vec4:Color:opt|roughness:Float:Roughness:opt|"                    \
      "ior:Float:IOR:opt",                                                    \
      "bsdf:Material:BSDF")                                                   \
    X(TranslucentBsdf,    "Translucent BSDF",    Fragment, 12,                 \
      "color:Vec4:Color:opt",                                                  \
      "bsdf:Material:BSDF")                                                   \
    X(ToonBsdf,           "Toon BSDF",           Fragment, 12,                 \
      "color:Vec4:Color:opt|size:Float:Size:opt|smooth:Float:Smooth:opt",      \
      "bsdf:Material:BSDF")                                                   \
    X(EmissionBsdf,       "Emission",            Fragment, 8,                  \
      "color:Vec4:Color:opt|strength:Float:Strength:opt",                      \
      "bsdf:Material:BSDF")                                                   \
    X(HoldoutBsdf,        "Holdout",             Fragment, 4,                  \
      "",                                                                     \
      "bsdf:Material:BSDF")                                                   \
    X(MixShader,          "Mix Shader",          Fragment, 10,                 \
      "a:Material:Shader A:opt|b:Material:Shader B:opt|fac:Float:Fac:opt",     \
      "shader:Material:Shader")                                               \
    X(AddShader,          "Add Shader",          Fragment, 8,                  \
      "a:Material:Shader A:opt|b:Material:Shader B:opt",                       \
      "shader:Material:Shader")                                               \
    X(VolumeAbsorption,   "Volume Absorption",   Fragment, 14,                 \
      "color:Vec4:Color:opt|density:Float:Density:opt",                        \
      "volume:Material:Volume")                                               \
    X(VolumeScatter,      "Volume Scatter",      Fragment, 14,                 \
      "color:Vec4:Color:opt|density:Float:Density:opt|"                        \
      "anisotropy:Float:Anisotropy:opt",                                       \
      "volume:Material:Volume")                                               \
    X(PrincipledVolume,   "Principled Volume",   Fragment, 20,                 \
      "color:Vec4:Color:opt|density:Float:Density:opt|"                        \
      "absorption:Float:Absorption:opt|emission:Vec4:Emission Color:opt",      \
      "volume:Material:Volume")                                               \
    X(Background,         "Background",          Fragment, 6,                  \
      "color:Vec4:Color:opt|strength:Float:Strength:opt",                      \
      "background:Material:Background")                                       \
    X(LightPath,          "Light Path",          Fragment, 3,                  \
      "",                                                                     \
      "isCamera:Float:Is Camera Ray|isShadow:Float:Is Shadow Ray|"             \
      "isDiffuse:Float:Is Diffuse Ray|isGlossy:Float:Is Glossy Ray")           \
    X(Aov,                "AOV",                 Fragment, 2,                  \
      "name:String:Name:opt",                                                  \
      "value:Vec4:Value")                                                     \
    X(CurveAsset,         "Curve (asset)",       Fragment, 8,                  \
      "path:String:Path:opt|value:Float:Value:opt",                            \
      "out:Float:Result")                                                     \
    X(RgbCurveAsset,      "RGB Curve (asset)",   Fragment, 10,                 \
      "path:String:Path:opt|value:Float:Value:opt",                            \
      "out:Vec3:Color")                                                       \
    X(ColorRampAsset,     "Color Ramp (asset)",  Fragment, 10,                 \
      "path:String:Path:opt|fac:Float:Fac:opt",                                \
      "color:Vec3:Color|alpha:Float:Alpha")                                   \
    X(MenuSwitchVec3,     "Menu Switch (Vector)", Fragment, 3,                 \
      "a:Vec3:A:opt|b:Vec3:B:opt|c:Vec3:C:opt|d:Vec3:D:opt|"                   \
      "sel:Float:Switch:opt",                                                  \
      "out:Vec3:Result")                                                      \
    X(IndexSwitchColor,   "Index Switch (Color)", Fragment, 3,                 \
      "a:Vec4:Index 0:opt|b:Vec4:Index 1:opt|"                                 \
      "c:Vec4:Index 2:opt|d:Vec4:Index 3:opt|"                                 \
      "sel:Float:Index:opt",                                                   \
      "out:Vec4:Result")                                                      \
    X(EnvironmentTexture, "Environment Texture",  Fragment, 12,                \
      "direction:Vec3:Direction:opt",                                          \
      "color:Vec3:Color")                                                     \
    X(IesTexture,         "IES Texture",         Fragment, 10,                 \
      "direction:Vec3:Direction:opt",                                          \
      "strength:Float:Strength")                                              \
    X(SkyTexture,         "Sky Texture",         Fragment, 12,                 \
      "direction:Vec3:Direction:opt",                                          \
      "color:Vec3:Color")                                                     \
    X(MagicTexture,       "Magic Texture",       Fragment, 12,                 \
      "uv:Vec2:UV:opt|scale:Float:Scale:opt|depth:Float:Depth:opt",            \
      "color:Vec3:Color|fac:Float:Fac")                                       \
    X(GaborTexture,       "Gabor Texture",       Fragment, 16,                 \
      "uv:Vec2:UV:opt|scale:Float:Scale:opt|"                                  \
      "detail:Float:Detail:opt",                                               \
      "color:Vec3:Color")                                                     \
    X(GroupNode,          "Group",               Fragment, 4,                  \
      "path:String:Group:opt|in0:Vec4:In 0:opt|in1:Vec4:In 1:opt|"              \
      "in2:Vec4:In 2:opt|in3:Vec4:In 3:opt",                                   \
      "out:Vec4:Result|out1:Vec4:Out 1|out2:Vec4:Out 2|out3:Vec4:Out 3")       \
    X(ScriptNode,         "Script (OSL-like)",   Fragment, 8,                  \
      "code:String:Code:opt|a:Float:A:opt|b:Float:B:opt|c:Float:C:opt",        \
      "out:Float:Result")                                                      \
    /* P4 子图接口：只在子图内部出现，展开时被消除，不进节点创建菜单。 */      \
    X(GroupInput,         "Group Input",         Fragment, 0,                  \
      "",                                                                     \
      "in0:Vec4:In 0|in1:Vec4:In 1|in2:Vec4:In 2|in3:Vec4:In 3")               \
    X(GroupOutput,        "Group Output",        Fragment, 0,                  \
      "out0:Vec4:Out 0:opt|out1:Vec4:Out 1:opt|"                               \
      "out2:Vec4:Out 2:opt|out3:Vec4:Out 3:opt",                               \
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
