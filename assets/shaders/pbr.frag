#version 450
// bindless 路径（-DVENN_BINDLESS=1，见下面 set 1 的说明）要用**运行时
// 大小数组 + 动态下标**访问采样器数组。glslang 对"非常量下标访问不透明
// 类型数组"一律要求先声明这个扩展，即便下标来自 push 常量（动态 uniform，
// 严格说是合法且不需要 nonuniformEXT 的）。
// 必须放在任何非预处理记号之前 —— 只有 #version 能排在它前面。
#if VENN_BINDLESS
#extension GL_EXT_nonuniform_qualifier : require
#endif
// ============================================================
// pbr.frag —— Cook-Torrance PBR 片元着色器（分簇前向 / clustered forward）
//
//   BRDF 三件套：
//     D 法线分布      GGX / Trowbridge-Reitz
//     G 几何遮蔽      Smith + Schlick-GGX
//     F 菲涅尔        Schlick 近似
//   直接光 = (kD * albedo/π + specular) * radiance * NdotL
//   环境光 = **真 IBL**（split-sum）：三条预计算通道
//      漫反射 ← irradianceMap（余弦卷积）
//      镜面   ← prefilterMap（GGX 预过滤，按粗糙度取 mip）
//              × brdfLut（(N·V, roughness) → (A, B)）
//    见 render/Environment.h 与 assets/shaders/common.glsl。
//    关掉（ubo.envParams.x = 0）时回退到旧的程序化天空梯度近似 ——
//    保留它是为了做"同一场景两条路径"的对照实验，不是备用方案。
//
//   法线贴图用屏幕空间导数构造 TBN（cotangent frame），
//   因此顶点数据无需切线属性。
//
// ---- 分簇光照（本文件的核心改动）----
//   本像素属于哪个簇：
//     XY = gl_FragCoord.xy / tileSize           → 屏幕瓦片
//     Z  = 线性化(gl_FragCoord.z) 取指数分层     → 深度层
//   然后从 clusters[] 拿到"本簇的灯列表区间"，遍历 lightIndices[] 里的
//   若干盏灯，各自做一次完整的 BRDF 求和。
//   灯列表由 cluster_build.comp 事先算好 —— 片元阶段不做任何"这盏灯
//   离我远不远"的判断，直接处理已经确定相关的灯。
//
//   簇的编址必须与 cluster_build.comp **完全一致**，否则会出现
//   "亮了不该亮的区域"这类极难定位的问题。
// ============================================================

// ------------------------------------------------------------
// Shader 关键字（编译期开关，见 render/ShaderKeywords.h）
//
// 这份 .frag 会被**编译多份**：构建期按关键字组合各编一份
// pbr.k<掩码>.frag.spv（掩码 = 位序拼出来的 0..31）。
// 下面是每个宏的默认值 —— 直接 glslc 编（不带任何 -D）时得到"全关"，
// 也就是 k0，行为与本文件引入关键字之前一致，便于对照。
//
//   VENN_DOUBLE_SIDED  双面材质：关背面剔除（管线状态，见
//                      VariantPipelines::applyKeywordState）+ 按
//                      gl_FrontFacing 翻转法线（下面"法线"那段）
//   VENN_ALPHA_BLEND   半透明：alpha 参与输出（管线那边同时不写深度）
//   VENN_NORMAL_MAP    材质挂了法线贴图：采样 + cotangent frame
//   VENN_ALPHA_MASK    alpha 裁切：alpha < push.skin.w 时丢弃片元，
//                      否则按不透明输出（管线侧写深度、不混合）。
//                      MSAA 下借用 alpha-to-coverage 得到边缘抗锯齿。
//                      R4-1；与 ALPHA_BLEND **互斥**（掩码由枚举保证）。
//   VENN_SHADING_SKIN  预积分皮肤散射（R4-2）：漫反射不再用 max(N·L,0)，
//                      而是按 (N·L, 曲率) 查一张预烘焙的散射 LUT —— 光按
//                      扩散核绕过明暗交界线，红通道散射最远 → 耳缘/鼻梁
//                      泛红透光。默认（未置位）代码整段编掉 → 逐像素不变。
//   VENN_PARALLAX      POM 视差遮挡贴图（R4-3）：采样 albedo/normal/orm/…
//                      之前先沿切线空间视向把 UV 推开（层步进 ray-march），
//                      平面上的凹陷会随视角"错位"。深度尺度走 push.skin.y
//                      （复用一个空闲分量），全局开关/层数/淡出距离走
//                      ubo.pomParams。默认（未置位）整段编掉 → 逐像素不变。
//
// ⚠ 位序与 CMakeLists.txt 的 SHADER_KEYWORDS 列表、以及
//   ShaderKeywords.cpp 的 kKeywords[] 必须逐字一致。
// ------------------------------------------------------------
#ifndef VENN_DOUBLE_SIDED
#define VENN_DOUBLE_SIDED 0
#endif
#ifndef VENN_ALPHA_BLEND
#define VENN_ALPHA_BLEND 0
#endif
#ifndef VENN_NORMAL_MAP
#define VENN_NORMAL_MAP 0
#endif
#ifndef VENN_ALPHA_MASK
#define VENN_ALPHA_MASK 0
#endif
// VENN_LEAF_MASK  叶卡裁切（P2，2026-12-13）：带卡内坐标（uv2 ≥ 1）的顶点
//                 按叶形裁掉四角。与 VENN_ALPHA_MASK **互斥**（CMake 的
//                 GROUP_alpha 保证两者不会同时出现），但行为上隐含裁切：
//                 走同一条"按阈值丢片元 + 写深度"的路径，只是阈值乘上
//                 叶形函数的结果。
#ifndef VENN_LEAF_MASK
#define VENN_LEAF_MASK 0
#endif
#ifndef VENN_SHADING_SKIN
#define VENN_SHADING_SKIN 0
#endif
// VENN_PARALLAX  POM 视差遮挡贴图（R4-3）：材质挂了高度图时，先沿切线空间
//                 视向把 UV 推开再采样其余贴图 —— 平面上的砖缝/凹槽会随视角
//                 错位，看起来真的有凹凸。没挂高度图时整段编掉 → 逐像素不变。
// ⚠ 与 VENN_NORMAL_MAP 是**互补**关系而不是替代：视差改的是"采到哪里"
//   （几何错觉），法线图改的是"那里的法线朝哪"（光照细节）。远处的
//   渐出会退回纯法线贴图 —— 那时这段 offset 已被距离淡出到 0。
#ifndef VENN_PARALLAX
#define VENN_PARALLAX 0
#endif
// VENN_SHADING_TOON  二次元赛璐璐（A1，2026-10-25）：与 VENN_SHADING_SKIN
//                  **互斥**（一个材质只能是一种着色模型），CMake 的白名单
//                  同时只会给其中一个。它把方向光/局部光的漫反射响应从
//                  "连续 N·L" 换成"半兰伯特 + 两档量化"，阴影色乘冷色调 ——
//                  即明暗交界是**一条线**而不是一段渐变。
#ifndef VENN_SHADING_TOON
#define VENN_SHADING_TOON 0
#endif
// VENN_BINDLESS 是**全局开关**（Renderer 按它选 set 布局与 .spv），
// 不是材质关键字位 —— 所以不参与掩码，只多编一族
// pbr.bindless.k<掩码>.frag.spv（见 CMakeLists.txt）。
#ifndef VENN_BINDLESS
#define VENN_BINDLESS 0
#endif

#include "common.glsl"

const float PI = 3.14159265359;

// 旧路径（envParams.x == 0）用的天空常数。与 Environment 的默认
// EnvSettings 一致 —— 两条路径用的是同一个天空模型，差别只在
// "预计算卷积"与"单次方向采样近似"。
const vec3 kFallbackZenith = vec3(0.55, 0.70, 0.95);
const vec3 kFallbackGround = vec3(0.10, 0.09, 0.09);

layout(set = 0, binding = 0) uniform FrameUBO {
    mat4 view;
    mat4 proj;
    vec4 lightDir;
    vec4 lightColor;
    vec4 camPos;
    mat4 lightSpace[4]; // 4 级级联的光源空间矩阵，索引 = 级联号
    vec4 cameraParams;  // x=zNear y=zFar z=切片最近深度 w=深度切片数
    vec4 clusterDims;   // x=gridX y=gridY z=depthSlices w=tileSize
    vec4 screenSize;    // x=width y=height z=1/width w=1/height
    vec4 lightParams;   // x=灯数 y=环境光倍率 z=是否启用剔除
                        // w=每簇槽位数上限（与 ClusteredLighting 的
                        //   maxLightsPerCluster 同源）
    mat4 invViewProj;
    vec4 envParams;     // x=IBL 开关 y=预过滤最大 mip
    vec4 shadowParams;  // x=级联数 y=最大阴影距离 z=淡出起点 w=总开关
    vec4 cascadeSplits; // x..w = 各级覆盖的远端世界距离
    vec4 shadowBias;    // x=常数偏移 y=斜率偏移 z=PCF 半径 w=远级联增长
    // ---- 局部光源阴影参数 ----
    // x=常数偏移 y=斜率偏移 z=PCF 半径(纹素) w=总开关
    // 与方向光分开一套：正交（级联）深度是线性的，透射（点光/聚光）
    // 深度在近处极度非线性，同一套 bias 不可能两边都合适。
    vec4 localShadowParams;
    // ---- 高度雾 ----
    // x=基础密度 y=高度衰减系数(1/米) z=雾总开关 w=保留
    // 雾色不从这里来 —— 下面直接采样天空立方体，保证雾到天际线
    // 的颜色与天空盒自动一致。
    vec4 fogParams;

    // ---- 调试视图模式（R0-2）----
    // x = 模式（0=Lit 原路径，见 Renderer::ViewMode）。y/z/w 保留。
    // 运行时 uniform 分支是刻意的：全局单值 + 随时切换，不值得为它
    // 翻倍 .spv 变体（UE 同款取舍）。
    vec4 viewModeParams;

    // ---- 阴影硬化三件套（R3-1）----
    // x = 级联间混合带宽（占本级覆盖跨度的比例，0 = 关闭）
    // y = 接触硬化强度（0 = 关闭）
    // z / w = 保留
    vec4 shadowFilter;

    // ---- Froxel 体积雾（R3-2）----
    // xyz = froxel 网格尺寸；w = 总开关
    vec4 vfogParams;

    // ---- 预积分皮肤散射（R4-2）----
    // x = 曲率缩放（把"屏幕空间法线导数"映射到 LUT 的 0..1 曲率轴；
    //     MYVK_SSS=0 时为 0 → 曲率恒 0 → LUT 退化成 Lambert，用作对照组）
    // y/z/w = 保留
    vec4 sssParams;

    // ---- 视差遮挡贴图（R4-3）----
    // x = 淡出起点（米） y = 淡出终点（米，超出即完全退回法线贴图）
    // z = 层数上限（步进的最大层数）
    // w = 全局倍率兼开关（乘在材质的 heightScale 上；= 0 → offset 恒 0）
    // 只被 VENN_PARALLAX 编译单元读取（见 render/RenderTypes.h 的说明）。
    vec4 pomParams;

    // ---- 延迟贴花（R4-4）----
    // x = 总开关（1 开 / 0 关）。0 时下面那一段贴花采样**整块跳过** ——
    //     此时 binding 20..22 绑的是 1×1 全透明图，采了也是 coverage 0，
    //     但跳过省掉三次纹理采样。这是"关 = 基线逐像素不变"的实现依据。
    // y/z/w = 保留。
    vec4 decalParams;

    // ---- 反射探针（R5-1）----
    // x = 总开关（1 开 / 0 关）。0 时下面 vennProbeReflection() 立刻返回，
    //     连 cubearray 采样都不发生 —— 与 binding 23 绑的缺省黑图一起
    //     构成"关 = 基线逐像素不变"的双保险。
    // y = 本帧探针数；z = 预过滤 cube array 的最大 mip；
    // w = 全局强度倍率。
    vec4 probeParams;

    // ---- 角色光通道（A5，2026-10-26）----
    // xyz = 世界空间"角色 → 光源"单位方向（**与 lightDir 差一个负号**：
    //       lightDir 是光的传播方向，这里是"指向光源"的方向）。
    // w = 总开关（1 开 / 0 关）。关着时下面整段短路。
    vec4 charLightDir;
    // rgb = 角色光颜色 × 强度（直射项辐射度）；w = 常量环境色强度。
    vec4 charLightColor;

    // ---- 间接光探针体（GI-P0，见 render/IrradianceVolume.h）----
    // x = 总开关 y = 强度 z = 法线偏移(米) w = 镜面遮挡强度
    vec4 giParams;
    // xyz = 网格最小角（世界坐标）
    vec4 giGridMin;
    // xyz = 1 / 网格间距
    vec4 giGridInv;
} ubo;

// 级联阴影贴图：一张 **2D array** 的深度图，第 i 层就是第 i 级级联。
// 用 sampler2DArrayShadow：采样时硬件直接做深度比较，texture() 返回
// 0/1（是否被遮挡），着色器里不需要手写 if。
// 第 3 个分量是**层号**（级联号），第 4 个分量才是比较用的参考深度。
layout(set = 0, binding = 1) uniform sampler2DArrayShadow shadowMap;

// 与 scene::LightInstance 严格对应（std430，4×vec4 = 64 字节）
struct Light {
    vec4 positionRange;      // xyz=世界坐标 w=影响半径
    vec4 colorIntensity;     // rgb=颜色  a=强度
    vec4 directionCosInner;  // xyz=传播方向 w=cos(内锥角)
    // x=cos(外锥角)
    // y=类型(0=点 1=射灯 2=方向光)
    // z=**阴影层基准号**（-1 = 不投影）。点光要 6 层，实际层号 =
    //   基准号 + vennCubeFaceIndex(片元方向)；射灯 1 层，直接就是基准号。
    // w=这盏灯是否投射阴影(0/1)。层基准号由 CPU 每帧分配（Renderer::
    //   prepareLocalShadows），着色器只管用，不知道分配策略。
    vec4 cosOuterType;
};

layout(std430, set = 0, binding = 2) readonly buffer LightBuffer {
    Light lights[];
};

layout(std430, set = 0, binding = 3) readonly buffer ClusterBuffer {
    uvec2 clusters[];  // x=灯索引槽位基址 y=本簇灯数
};

layout(std430, set = 0, binding = 4) readonly buffer LightIndexBuffer {
    uint lightIndices[];
};

// ---- R3-3：逐灯修饰记录（下标与 lights[] 严格对齐）----
// area: x=半宽(米) y=半高(米) z=是否面光源 w=保留
// tex : x=IES层号(-1=无) y=IES开关 z=cookie层号(-1=无) w=cookie开关
struct LightExt {
    vec4 area;
    vec4 tex;
};
layout(std430, set = 0, binding = 17) readonly buffer LightExtBuffer {
    LightExt lightExt[];
};

// 光源修饰纹理库（cookie + IES 共用一张数组）。第 0 层恒为全白：
// 任何"没配贴图"的灯都退化成乘 1。
layout(set = 0, binding = 18) uniform sampler2DArray lightTex;

// ---- 预积分皮肤散射 LUT（R4-2）----
// 256×256 二维表：u = N·L（-1..1 映射到 0..1），v = 曲率（0..1）。
// 表里存的是"已经按扩散核积分过"的漫反射响应（RGB 逐通道，红散射最远）。
// 只在 VENN_SHADING_SKIN 编译单元里被引用；不置位时这个 binding 在
// layout 里仍然存在（关时绑一张退化的缺省表），只是着色器不去读它。
#if VENN_SHADING_SKIN
layout(set = 0, binding = 19) uniform sampler2D sssLut;
#endif

#if VENN_BINDLESS
// ============================================================
// Bindless 路径（R2-3，-DVENN_BINDLESS=1 编出 pbr.bindless.k<N>.frag.spv）
//
// 七张贴图槽不再是七个 set，而是**同一个运行时大小数组**的元素。
// 下标来自材质"页表"（set 1 binding 1），页号由 CPU 逐 draw push 在
// push.emissive.w 里（见 render/Bindless.h 与 RenderTypes.h）。
//
// 下面这几条 #define 是整段改造的全部 —— 函数体里那些
// `texture(albedoMap, uv)` 一个字都不用改，宏展开后就是
//   texture(textures[gMat.tex0.x], uv)
// 之所以用宏而不是改调用点：让**非 bindless 的那份 .spv 与这份逐字
// 同源**，两边不可能因为"手抄时改错一次采样"而分叉。
//
// gMat 是文件级变量，在 main() 开头填一次（材质在一个 draw 内恒定，
// 不值得每个采样点都查一次页表）。
// ============================================================
// 布局必须与 C++ 端 render/Bindless.h 的 GpuMaterialPage **逐字节一致**：
// 7 × 16 B = 112 B，且每一块都从 16 的倍数开始（std430 的 vec4 对齐）。
// 少一个 spare、或者顺序挪错一块，症状都不是编译错误，而是"采到了
// 另一张贴图"——最难看懂的那类 bug。
//
// 前 32 B 的语义与 32 B 时代**完全没变**，这是"关 = 基线"能成立的前提。
// 扩容史：32 → 96（A1/A5/A6 的四个语义槽）→ 112（A3 眼睛，10-26）。
struct GpuMaterialPage {
    uvec4 tex0;    // 0  x=albedo y=normal z=ORM w=roughness
    uvec4 tex1;    // 16 x=metallic y=emissive z=height(R4-3) w=ramp
    uvec4 tex2;    // 32 x=matcap y=sdfShadow z=detail w=(预留)
    vec4  params;  // 48 x=rampMode y=matcapStrength z=sdfStrength w=detailStrength
    vec4  params2; // 64 x=detailTiling y=matcapRotate z=rampEdge w=rampSoftness
    // A 类语义位（2026-10-26 起不再是"预留"，改成 vec4 以便存 float）：
    //   x = 标志位（1 = 材质级 useCharacterLight）
    //   y = 面部 SDF 的采样偏移强度（sdfFaceShift）
    //   z = 头发各向异性强度（anisoStrength；0 = 硬关）
    //   w = 各向异性环位置（anisoShift）
    vec4  spare;   // 80
    // A3 眼睛（2026-10-26）：
    //   x = eyeStrength（Unlit 混合权重，0 = 硬关）
    //   y = eyeIrisDepth（虹膜 UV 视差强度）
    //   z = eyeCatchlight（程序化眼神光强度，0 = 关）
    //   w = 预留
    vec4  spare2;  // 96
    // P3/P4 材质图程序槽（2026-11-24）：x=指令起点 y=条数(0=无图)
    //   z=closure 掩码 w=保留。默认全 0 → 解释器整段跳过 → 基线。
    vec4  graph;   // 112
};
layout(set = 1, binding = 0) uniform sampler2D textures[];
layout(std430, set = 1, binding = 1) readonly buffer MaterialPages {
    GpuMaterialPage pages[];
};

GpuMaterialPage gMat;

#define albedoMap    textures[gMat.tex0.x]
#define normalMap    textures[gMat.tex0.y]
#define ormMap       textures[gMat.tex0.z]
#define roughnessMap textures[gMat.tex0.w]
#define metallicMap  textures[gMat.tex1.x]
#define emissiveMap  textures[gMat.tex1.y]
#define heightMap    textures[gMat.tex1.z]
// ---- A 类语义槽（2026-10-25）----
// 四个槽的缺省都是**纯白**。凡是用到它们的地方一律写成"乘法/加法恒等"
// 的形式，于是"没挂贴图"必然逐像素回到基线，不需要任何开关分支。
#define rampMap      textures[gMat.tex1.w]
#define matcapMap    textures[gMat.tex2.x]
#define sdfShadowMap textures[gMat.tex2.y]
#define detailMap    textures[gMat.tex2.z]
#else
layout(set = 1, binding = 0) uniform sampler2D albedoMap;
layout(set = 2, binding = 0) uniform sampler2D normalMap;
layout(set = 3, binding = 0) uniform sampler2D ormMap;  // R=AO G=Rough B=Metal

// 单因子贴图（UE5 风格：每个因子旁边可以再单独挂一张）。
// 与 ormMap 是**相乘**关系，未绑定时绑的是内置纯白 → 乘法恒等。
// 只读 R 通道（灰度），按线性采样（粗糙度/金属度是物理量，不是颜色）。
layout(set = 4, binding = 0) uniform sampler2D roughnessMap;
layout(set = 5, binding = 0) uniform sampler2D metallicMap;
// 自发光贴图：与因子**相加**，未绑定时绑内置纯黑 → 加法恒等。
layout(set = 6, binding = 0) uniform sampler2D emissiveMap;
// 高度图（R4-3 POM）。只在 VENN_PARALLAX 编译单元里被采样；未置位时
// 这个 set 仍然会被绑（绑内置纯黑），只是着色器不去读它。
layout(set = 7, binding = 0) uniform sampler2D heightMap;
#endif

// ---- IBL 三件套（见 render/Environment.h）----
// 都挂在 set 0：Vulkan 只保证至少 4 个 set 可同时绑定，而 set 1..6
// 已经被六张贴图占满，环境资源只能往 set 0 里塞 —— 语义上也正好，
// 它们本来就是"每帧全局"的。
//   · irradianceMap：32² 立方体，texture(irr, N) = 半球余弦积分 / π
//   · prefilterMap ：128² 立方体、5 级 mip，mip ↔ 粗糙度
//   · brdfLut      ：256² 二维表，(N·V, roughness) → (A, B)
layout(set = 0, binding = 7) uniform samplerCube irradianceMap;

// ---- GI-P0 间接光探针体（见 render/IrradianceVolume.h）----
// 2026-12-11 抽到 venn_gi.glsl，草与其共用同一份（声明 + vennGiIrradiance）。
#include "venn_gi.glsl"

layout(set = 0, binding = 8) uniform samplerCube prefilterMap;
layout(set = 0, binding = 9) uniform sampler2D brdfLut;
// 天空立方体（与 sky pass 同一张图）：高度雾用它取雾色 —— 远处物体
// 淡入的终点与背景天空严格一致。只在 fogParams.z > 0.5 时才采样，
// 关着时这条采样不发生，基线逐位不变。
layout(set = 0, binding = 10) uniform samplerCube skyMap;

// ---- 局部光源阴影（点光 / 聚光灯，见 render/LocalShadowPass.h）----
// 逐层的"世界 → 光源裁剪矩阵"。**同一块 buffer 被两处读**：
//   · shadow.vert —— 渲染对应层的深度图时用它变换顶点
//   · 本文件      —— 采样时把片元世界坐标投回同一空间求参考深度
// 只有一份数据源，所以不可能出现"渲染与采样用了不同矩阵"。
struct LightShadow {
    mat4 matrix;  // 世界 → 光源裁剪空间（*_RH_ZO，clip z ∈ [0,1]）
    // x = near（米） y = far（米） z = 所属光源下标（调试用） w = 该层是否有效
    // xy 是必需的：要把"世界单位的深度偏移"换算成 NDC（见
    // ndcBiasFromWorld）。透视投影的 NDC 深度是双曲的，少了它们只能拍
    // 一个拍不准的 NDC 常数，实测会把聚光灯的阴影整个推没。
    vec4 params;
};
layout(std430, set = 0, binding = 11) readonly buffer LightShadows {
    LightShadow records[];
} lightShadow;

// 局部光源阴影图：一张 2D array 深度图（采样器带硬件深度比较）。
//   · 聚光灯占 1 层（沿锥轴一次透视投影）
//   · 点光占 6 层（立方体 6 面，面号 = vennCubeFaceIndex）
// 层号不是固定的，由 CPU 每帧分配 → 从灯表的 cosOuterType.z 读。
layout(set = 0, binding = 12) uniform sampler2DArrayShadow localShadowMap;

// ---- SSAO 结果（见 render/SSAOPass.h 与 assets/shaders/ssao.frag）----
// R8 遮蔽图（1 = 无遮蔽），在深度预通道与前向之间算好。SSAO 关闭时
// 绑的是缺省纯白图 → 采样恒为 1.0，乘上去逐位不变 —— "关闭 = 基线"
// 的对照约定由此成立，不需要着色器里再开一个 if。
layout(set = 0, binding = 14) uniform sampler2D ssaoTex;

// ---- Froxel 体积雾 3D 结果图（R3-2，见 render/VolumetricFog.h）----
// 每 texel = (inscatter.rgb, transmittance)："进入该 froxel 时"从相机
// 累积的散射与透射率。关闭时绑 1×1×1 的透明图（rgb=0, a=1）→ 合成
// 退化成 out = lit，与基线逐位一致（与 ssaoTex 的缺省白图同理）。
layout(set = 0, binding = 16) uniform sampler3D vfogTex;

// ---- 延迟贴花的三张 DBuffer（R4-4，见 render/DecalBuffer.h）----
// 每张的 alpha 都是 **coverage**（0 = 这里没有贴花）。值由贴花 pass 在
// 深度预通道之后写进来，本文件只负责按 coverage 把它们混进材质。
//
// 关闭贴花时（ubo.decalParams.x = 0）绑的是 1×1 的 (0,0,0,0)，
// 同时下面整段被 uniform 分支跳过 —— 两条一起保证"关 = 基线逐像素不变"。
//   binding 20：反照率（**绝对色**，不是乘数）
//   binding 21：**世界空间**法线（编码到 0..1）
//   binding 22：x=粗糙度 y=金属度
layout(set = 0, binding = 20) uniform sampler2D decalAlbedoTex;
layout(set = 0, binding = 21) uniform sampler2D decalNormalTex;
layout(set = 0, binding = 22) uniform sampler2D decalRoughMetalTex;

// ---- 反射探针（R5-1，见 render/ReflectionProbe.h）----
//   binding 23：预过滤后的 cube **array** —— 第 i 个探针占第 6i..6i+5 层
//               （Vulkan 面序 +X -X +Y -Y +Z -Z），mip ↔ 粗糙度。
//               用 array 而不是"每探针一个 binding"：探针数是运行时变量，
//               而 binding 数一变就要重建管线布局 → 全管线重建。
//               一个 array 让描述符写一次就永远不用动。
//   binding 24：探针数据（盒体 / 世界矩阵 / 强度）。
// 关着时 x=0 让下面整段短路，23 也绑着一张 1×1 的黑 cube array
// —— 与 SSAO 的缺省白图 / 贴花的全透明图是同一条既有约定。
layout(set = 0, binding = 23) uniform samplerCubeArray probeMap;

// ⚠ 与 C++ 侧 render::ProbeGpu **逐字对齐**（std430）。
//   结构体必须声明在**块外**：GLSL 不允许在 interface block 里定义结构体。
struct Probe {
    mat4 worldToLocal;  // 世界 → 探针局部（旋转 + 平移）
    vec4 extents;       // xyz = 盒体半轴（探针局部，米）；w = 边界混合距离
    vec4 params;        // x = 强度 y = 启用 z = 盒投影 w = 保留
    vec4 worldPos;      // xyz = 探针世界坐标
};
layout(std430, set = 0, binding = 24) readonly buffer ProbeBuffer {
    Probe probes[];
};

layout(push_constant) uniform Push {
    mat4 model;
    vec4 baseColorFactor;
    vec4 pbr;
    // rgb = 自发光。**w 在 bindless 路径里是材质页号**（R2-3）：
    // 非 bindless 时 CPU 一律推 1.0，本文件的非 bindless 编译单元从不读
    // 这个 w —— 所以"借一个空闲分量"不会改变任何既有像素。
    // push 常量被硬件卡在 128 字节，而 pbr.frag 只声明到偏移 112，
    // 最后 16 字节（也就是这里的 w）是现成的空位；另开一个字段会直接
    // 越过 maxPushConstantsSize。见 render/Bindless.h 的说明。
    vec4 emissive;
    // 蒙皮定位（见 pbr.vert）。**w = alpha 裁切阈值**（R4-1）：
    // 只有 VENN_ALPHA_MASK 编译单元才读它，其它材质推什么值都无所谓。
    // 借 skin.w 是因为 push 已经被硬件卡死在 128 字节，这是最后一个空位。
    vec4 skin;
} push;

layout(location = 0) in vec3 vWorldPos;
layout(location = 1) in vec3 vNormal;
layout(location = 2) in vec2 vUV;
// 顶点色（Mesh Paint）。默认 (1,1,1,1) → 这一段乘上去是恒等变换，
// 所以没画过的网格与没有这个通道时逐像素一致。
layout(location = 3) in vec4 vColor;
// 世界空间切线（A4 各向异性头发）。xyz 长度 0 = 这个顶点**没有**切线
// （导入资产没带 TANGENT / LOD 层被刻意丢掉），frag 侧会回退到用
// 屏幕空间导数现建一个 —— 见 anisoTangent()。
layout(location = 4) in vec4 vTangent;
#if VENN_LEAF_MASK
// 叶卡的卡内坐标（见 pbr.vert 的 inUv2）。只有这一族变体声明它 ——
// 其余变体里 pbr.vert 照样输出 location 5，没被消费是合法的。
layout(location = 5) in vec2 vUv2;
#endif

layout(location = 0) out vec4 outColor;

#if VENN_LEAF_MASK
// ------------------------------------------------------------ 叶卡裁切（P2）
// 入参是**顶点插值出来的 uv2**（约定：卡内 UV + 1；0 = 不是卡）。
//
// 哨兵判据用 `uv2.x > 0.5`：一张卡的所有顶点 uv2 都在 [1,2]，插值出来也
// 必然 ≥1；非卡顶点是 0。0.5 落在两者正中间，两边都不会误判。
//
// 叶形：中脉在 u=0.5，最宽处在 v≈0.35，叶尖收成尖、叶基收窄；再叠一点
// 锯齿缘。返回值是**软边 alpha**（叶缘处连续变化），于是：
//   · 硬裁切（cutoff=0.5）→ 一条干净的叶缘；
//   · 抖动（ditherAlpha）→ 叶缘按 Bayer 阈值概率穿透，TAA 累积成柔和半透明。
float vennLeafMask(vec2 uv2) {
    if (uv2.x < 0.5) return 1.0;               // 不是叶卡 → 不裁
    const vec2 p = clamp(uv2 - 1.0, 0.0, 1.0);
    const float x = abs(p.x - 0.5) * 2.0;      // 0 = 中脉，1 = 叶缘
    const float w = sin(3.14159265 * pow(p.y, 0.75));   // 叶宽轮廓
    const float saw = 1.0 + 0.07 * sin(p.y * 42.0);     // 锯齿缘
    // 0.5 落在叶缘上：w*saw == x 处 alpha = 0.5（硬裁切的阈值正好压在这里）。
    return clamp((w * saw - x) * 6.0 + 0.5, 0.0, 1.0);
}
#endif

// 材质图 VM 只在 bindless 路径工作（gMat 页表只在那里存在）。
// 非 bindless 变体在 #else 里提供恒不生效的 stub，保证 main() 共用一份源码。
#if VENN_BINDLESS
// ============================================================
// P3/P4：材质图 VM（数据驱动的节点图解释器）
//
// 一张材质图被 CPU 编成定长指令流，放进 set0/binding28 的常驻 SSBO。
// gMat.graph.x/y 给出这条指令流的起点与长度；**graph.y == 0 时整段
// 解释器不执行**，逐像素回到没有材质图时的结果（关 = 基线）。
//
// 契约与 engine/material/MaterialGraphProgram.h / render/GraphProgramStore.h
// 逐字一致：每条指令 32 B = uvec4 h(op,dst,a,b) + vec4 imm。
// 寄存器文件 64 个 vec4。所有变体共用这一个 binding，不新增关键字。
// ============================================================
struct MGInstr { uvec4 h; vec4 imm; };
layout(std430, set = 0, binding = 28) readonly buffer GraphPrograms {
    MGInstr mgInstrs[];
};

// 图输出槽 —— 索引对应 MGOut（见 MaterialGraphProgram.h）。
// mgOutValid[i] 表示该槽被 WriteOut 写过；未写过的槽不参与覆盖。
// 用独立 bool 而不是靠数值哨兵：法线/颜色分量可能是负值，无法用 x<0 判空。
vec4 mgOut[7] = vec4[7](
    vec4(0.0), vec4(0.0), vec4(0.0), vec4(0.0),
    vec4(0.0), vec4(0.0), vec4(0.0));
bool mgOutValid[7] = bool[7](false, false, false, false, false, false, false);

float mgvmHash(vec2 p) {
    return fract(sin(dot(p, vec2(12.9898, 78.233))) * 43758.5453);
}
float mgvmNoise(vec2 p) {
    vec2 i = floor(p), f = fract(p);
    vec2 u = f * f * (3.0 - 2.0 * f);
    return mix(mix(mgvmHash(i), mgvmHash(i + vec2(1, 0)), u.x),
               mix(mgvmHash(i + vec2(0, 1)), mgvmHash(i + vec2(1)), u.x), u.y);
}
float mgvmFmod(float a, float b) {
    return abs(b) < 1e-6 ? 0.0 : a - b * trunc(a / b);
}
vec3 mgvmPalette(float t) {
    return 0.5 + 0.5 * cos(6.2831853 * (vec3(0.0, 0.33, 0.67) + t));
}
vec3 mgvmRgb2Hsv(vec3 c) {
    vec4 K = vec4(0.0, -1.0/3.0, 2.0/3.0, -1.0);
    vec4 p = mix(vec4(c.bg, K.wz), vec4(c.gb, K.xy), step(c.b, c.g));
    vec4 q = mix(vec4(p.xyw, c.r), vec4(c.r, p.yzx), step(p.x, c.r));
    float d = q.x - min(q.w, q.y);
    return vec3(abs(q.z + (q.w - q.y) / (6.0 * d + 1e-6)),
                d / (q.x + 1e-6), q.x);
}
vec3 mgvmHsv2Rgb(vec3 c) {
    vec3 p = abs(fract(c.xxx + vec3(0.0, 2.0/3.0, 1.0/3.0)) * 6.0 - 3.0);
    return c.z * mix(vec3(1.0), clamp(p - 1.0, 0.0, 1.0), c.y);
}

float mgvmUnary(uint fn, vec4 v) {
    switch (fn) {
        case 0u:  return sin(v.x);
        case 1u:  return cos(v.x);
        case 2u:  return tan(v.x);
        case 3u:  return sqrt(max(v.x, 0.0));
        case 4u:  return abs(v.x);
        case 5u:  return floor(v.x);
        case 6u:  return ceil(v.x);
        case 7u:  return floor(v.x + 0.5);
        case 8u:  return fract(v.x);
        case 9u:  return sign(v.x);
        case 10u: return log(max(v.x, 1e-6));
        case 11u: return exp(v.x);
        case 12u: return 1.0 - v.x;                 // Invert（Fresnel 用）
        case 13u: return dot(v.rgb, vec3(0.2126, 0.7152, 0.0722));
        case 14u: return v.x > 0.5 ? 0.0 : 1.0;    // BooleanNot / Script '!'
        default:  return v.x;
    }
}
vec4 mgvmBinary(uint fn, vec4 a, vec4 b) {
    switch (fn) {
        case 0u:  return a + b;                      // Add
        case 1u:  return a - b;                      // Sub
        case 2u:  return a * b;                      // Mul
        case 3u:  return vec4(a.x / (abs(b.x) < 1e-6 ? 1e-6 : b.x));
        case 4u:  return vec4(pow(max(a.x, 0.0), max(b.x, 0.0)));  // Power
        case 5u:  return min(a, b);
        case 6u:  return max(a, b);
        case 7u:  return vec4(mgvmFmod(a.x, b.x));   // Modulo
        case 8u:  return vec4(a.x < b.x ? 1.0 : 0.0);
        case 9u:  return vec4(a.x > b.x ? 1.0 : 0.0);
        case 10u: return vec4(abs(a.x - b.x) <= 0.001 ? 1.0 : 0.0);
        case 11u: return vec4((a.x > 0.5 && b.x > 0.5) ? 1.0 : 0.0);
        case 12u: return vec4((a.x > 0.5 || b.x > 0.5) ? 1.0 : 0.0);
        case 13u: return a + b;                      // VecAdd
        case 14u: return a - b;                      // VecSub
        case 15u: return a * b;                      // VecMul
        case 16u: return a * b.x;                    // VecScale
        default:  return a;
    }
}
vec4 mgvmTernary(uint fn, vec4 a, vec4 b, vec4 c) {
    switch (fn) {
        case 0u:  return clamp(a, b, c);
        case 1u:  return step(a, b);                 // Blender step(edge,value)
        case 2u:  return vec4(smoothstep(a.x, b.x, c.x));
        case 3u:  return mix(a, b, clamp(c.x, 0.0, 1.0));
        case 4u:  return vec4(mix(b.x, c.x, clamp((a.x - b.x) /
                       (abs(c.x - b.x) < 1e-6 ? 1e-6 : (c.x - b.x)), 0.0, 1.0)));
        case 5u:  return mix(a, b, clamp(c.x, 0.0, 1.0));  // ColorMix
        case 6u:  return (a - 0.5) * (1.0 + c) + 0.5 + b;  // Bright(a)/Contrast(b)
        case 7u:  return pow(max(a, 0.0), vec4(max(b.x, 0.001)));  // Gamma
        case 8u:  { vec3 hsv = mgvmRgb2Hsv(a.rgb);
                    hsv.x = fract(hsv.x + b.x);
                    hsv.y = clamp(hsv.y * c.x, 0.0, 1.0);
                    return vec4(mgvmHsv2Rgb(hsv), a.a); }
        case 9u:  return mix(b, c, clamp(a.x, 0.0, 1.0));  // ColorRamp(Fac,Low,High)
        default:  return a;
    }
}

// 采样页表里的第 slot 张贴图（slot 与 gMat 的 11 个槽同义）。
vec4 mgvmSample(uint slot, vec2 uv) {
    switch (slot) {
        case 0u:  return texture(albedoMap, uv);
        case 1u:  return texture(normalMap, uv);
        case 2u:  return texture(ormMap, uv);
        case 3u:  return texture(roughnessMap, uv);
        case 4u:  return texture(metallicMap, uv);
        case 5u:  return texture(emissiveMap, uv);
        case 6u:  return texture(heightMap, uv);
        case 7u:  return texture(rampMap, uv);
        case 8u:  return texture(matcapMap, uv);
        case 9u:  return texture(sdfShadowMap, uv);
        default:  return texture(detailMap, uv);
    }
}
// scale 由节点第二端口（Scale / Detail）驱动，不再写死 4.0。
vec4 mgvmProcedural(uint fn, vec2 uv, float scale) {
    const float s = scale > 0.001 ? scale : 1.0;
    const vec2 p = uv * s;
    float f = 0.0;
    switch (fn) {
        case 0u:  f = mgvmNoise(p * 4.0); break;                     // Noise
        case 1u:  f = (fract(p.x * 4.0) > 0.5) !=
                      (fract(p.y * 4.0) > 0.5) ? 1.0 : 0.0; break;  // Checker
        case 2u:  f = fract(p.x * 4.0); break;                       // Gradient
        case 3u:  f = 0.5 + 0.5 * sin(p.x * 25.13); break;           // Wave
        case 4u:  { vec2 g = fract(p * 4.0);
                    f = 1.0 - min(min(g.x, 1.0 - g.x),
                                  min(g.y, 1.0 - g.y)) * 2.0; break; } // Voronoi
        case 5u:  f = mgvmHash(p); break;                            // WhiteNoise
        case 6u:  f = fract(p.x * 4.0 + p.y); break;                 // Brick
        case 7u:  { // Environment：方向向量 → 等距柱状环境色
                    vec3 d = normalize(vec3(p - 0.5, 0.5));
                    return vec4(mgvmPalette(0.5 + 0.5 * d.y), 1.0); }
        case 8u:  { // IES：方向 → 角度衰减光强
                    float a = clamp(1.0 - length(p - 0.5) * 2.0, 0.0, 1.0);
                    return vec4(a, a, a, a); }
        case 9u:  { // Sky：天顶渐变
                    float h = clamp(0.5 + p.y, 0.0, 1.0);
                    return vec4(mix(vec3(0.35, 0.55, 0.85),
                                    vec3(0.85, 0.92, 1.0), h), h); }
        case 10u: f = 0.5 + 0.5 * sin(p.x * 6.2831 +
                                        sin(p.y * 6.2831) * 3.0); break; // Magic
        case 11u: { // Gabor：高斯包络 × 条纹
                    float g = exp(-dot(p - 0.5, p - 0.5) * 8.0);
                    f = g * (0.5 + 0.5 * sin(p.x * 25.13)); break; }
        default:  f = fract(p.x * 4.0); break;
    }
    return vec4(mgvmPalette(f), f);   // rgb=Color, a=Fac
}

// 闭包分派：把 BSDF 的语义折算成对输出槽的覆盖（在 mgOut 上累加/覆盖）。
void mgvmClosure(uint fn, vec4 base, vec4 prm) {
    if (fn == 5u) {                       // Holdout → 完全透明
        mgOut[6] = vec4(0.0); mgOutValid[6] = true;
        return;
    }
    mgOut[0] = base;       mgOutValid[0] = true;
    mgOut[1] = vec4(0.0);  mgOutValid[1] = true;
    mgOut[2] = vec4(0.5);  mgOutValid[2] = true;
    if (fn == 2u) {                       // Glossy：低粗糙、金属度 1
        mgOut[1] = vec4(1.0);
        mgOut[2] = vec4(clamp(prm.y, 0.02, 0.5));
    } else if (fn == 1u) {                // Glass：非金属、低粗糙、半透明
        mgOut[2] = vec4(clamp(prm.y, 0.02, 0.3));
        mgOut[6] = vec4(0.7);  mgOutValid[6] = true;
    } else if (fn == 3u) {                // Translucent：从背面透光
        mgOut[2] = vec4(0.85);
    } else if (fn == 4u) {                // Toon：交给 shadingModel 分支
        mgOut[2] = vec4(clamp(prm.y, 0.2, 1.0));
    } else if (fn == 8u) {                // Emission：纯自发光
        mgOut[3] = base * max(prm.x, 0.0);  mgOutValid[3] = true;
    } else if (fn == 9u) {                // Volume Absorption：Beer-Lambert 吸收
        float d = clamp(prm.x, 0.0, 4.0);
        mgOut[0] = vec4(base.rgb * exp(-d), base.a);
        mgOut[6] = vec4(clamp(1.0 - d * 0.15, 0.0, 1.0)); mgOutValid[6] = true;
    } else if (fn == 10u) {               // Volume Scatter：自发光 + 半透明
        mgOut[3] = vec4(base.rgb * max(prm.x, 0.0), 1.0); mgOutValid[3] = true;
        mgOut[6] = vec4(0.75); mgOutValid[6] = true;
    } else if (fn == 11u) {               // Principled Volume：吸收 + 散射
        float d = clamp(prm.x, 0.0, 4.0);
        mgOut[3] = vec4(base.rgb * 0.25 * d, 1.0); mgOutValid[3] = true;
        mgOut[6] = vec4(clamp(1.0 - d * 0.1, 0.0, 1.0)); mgOutValid[6] = true;
    } else {                              // Principled / Mix / Add
        mgOut[1] = vec4(clamp(prm.x, 0.0, 1.0));
        mgOut[2] = vec4(clamp(prm.y, 0.04, 1.0));
    }
}

void execMaterialGraph() {
    const int count = int(gMat.graph.y + 0.5);
    if (count <= 0) return;   // 关 = 基线：一个寄存器都不碰
    const int base = int(gMat.graph.x + 0.5);
    vec4 R[64];
    for (int i = 0; i < 64; ++i) R[i] = vec4(0.0);

    for (int pc = 0; pc < count; ++pc) {
        const MGInstr ins = mgInstrs[base + pc];
        const uint op = ins.h.x;
        const int dst = int(ins.h.y) & 63;
        const int ia  = int(ins.h.z) & 63;
        const int ib  = int(ins.h.w) & 63;
        vec4 result = vec4(0.0);
        switch (op) {
            case 1u:  result = ins.imm; break;                        // Const
            case 2u:  result = vec4(vUV, 0.0, 1.0); break;            // InUv
            case 3u:  result = vec4(0.0, 0.0, 0.0, 1.0); break;       // InUv2
            case 4u:  result = vColor; break;
            case 5u:  result = vec4(vWorldPos, 1.0); break;
            case 6u:  result = vec4(normalize(vNormal), 0.0); break;
            case 7u:  result = vec4(normalize(ubo.camPos.xyz - vWorldPos), 0.0); break;
            case 8u:  result = vTangent; break;
            case 9u:  result = vec4(mgvmUnary(uint(ins.imm.x), R[ia])); break;
            case 10u: result = mgvmBinary(uint(ins.imm.x), R[ia], R[ib]); break;
            case 11u: result = mgvmTernary(uint(ins.imm.x), R[ia], R[ib],
                                           R[int(ins.imm.y) & 63]); break;
            case 12u: result = vec4(dot(R[ia].xyz, R[ib].xyz),0,0,0); break;
            case 13u: result = vec4(cross(R[ia].xyz, R[ib].xyz),0); break;
            case 14u: result = vec4(length(R[ia].xyz),0,0,0); break;
            case 15u: result = vec4(distance(R[ia].xyz, R[ib].xyz),0,0,0); break;
            case 16u: result = vec4(normalize(R[ia].xyz + vec3(1e-6)),0); break;
            case 17u: result = vec4(reflect(-normalize(R[ia].xyz+vec3(1e-6)),
                                             normalize(R[ib].xyz+vec3(1e-6))),0); break;
            case 18u: result = vec4(R[ia].x, R[ib].x, R[int(ins.imm.z)&63].x, 1.0); break;
            case 19u: result = vec4(R[ia][int(ins.imm.x) & 3], 0, 0, 1.0); break;
            case 20u: result = mgvmSample(uint(ins.imm.x), R[ia].xy); break;
            case 21u: result = mgvmProcedural(uint(ins.imm.x), R[ia].xy,
                                              R[ib].x); break;
            case 22u: mgvmClosure(uint(ins.imm.x), R[ia], R[ib]); result = R[ia]; break;
            case 23u: { int slot = int(ins.imm.x) & 6;
                        mgOut[slot] = R[ia]; mgOutValid[slot] = true; } break;
            case 24u: { // Switch：4 选 1（b=cand0, imm.y/z/w=cand1/2/3）
                        int k = clamp(int(R[ia].x + 0.5), 0, 3);
                        result = k == 0 ? R[ib] :
                               ( k == 1 ? R[int(ins.imm.y) & 63] :
                               ( k == 2 ? R[int(ins.imm.z) & 63] :
                                          R[int(ins.imm.w) & 63] )); } break;
            case 25u: { // Curve：4 控制点分段线性插值
                        float x = clamp(R[ia].x, 0.0, 1.0) * 3.0;
                        int seg = clamp(int(floor(x)), 0, 2);
                        float t = (seg == 2) ? (x - 2.0) : fract(x);
                        float y0 = seg == 0 ? ins.imm.x :
                                  (seg == 1 ? ins.imm.y : ins.imm.z);
                        float y1 = seg == 0 ? ins.imm.y :
                                  (seg == 1 ? ins.imm.z : ins.imm.w);
                        result = vec4(mix(y0, y1, clamp(t, 0.0, 1.0))); } break;
            default:  result = vec4(0.0); break;
        }
        R[dst] = result;
    }
}
#else   // !VENN_BINDLESS —— 非 bindless 变体：材质图恒不生效
vec4 mgOut[7] = vec4[7](vec4(0.0), vec4(0.0), vec4(0.0), vec4(0.0),
                        vec4(0.0), vec4(0.0), vec4(0.0));
bool mgOutValid[7] = bool[7](false, false, false, false, false, false, false);
void execMaterialGraph() { /* 非 bindless 路径不支持材质图 */ }
#endif  // VENN_BINDLESS

// ---------------- BRDF 各项 ----------------

// GGX 法线分布：rough=0 时趋于镜面脉冲，rough=1 时非常平缓
float distributionGGX(vec3 N, vec3 H, float rough) {
    float a = rough * rough;
    float a2 = a * a;
    float NdotH = max(dot(N, H), 0.0);
    float d = NdotH * NdotH * (a2 - 1.0) + 1.0;
    return a2 / max(PI * d * d, 1e-6);
}

// Schlick-GGX 几何项（直接光用 k = (r+1)^2 / 8）
float geometrySchlickGGX(float NdotV, float rough) {
    float r = rough + 1.0;
    float k = (r * r) / 8.0;
    return NdotV / max(NdotV * (1.0 - k) + k, 1e-6);
}

float geometrySmith(vec3 N, vec3 V, vec3 L, float rough) {
    return geometrySchlickGGX(max(dot(N, V), 0.0), rough) *
           geometrySchlickGGX(max(dot(N, L), 0.0), rough);
}

vec3 fresnelSchlick(float cosTheta, vec3 F0) {
    return F0 + (1.0 - F0) * pow(clamp(1.0 - cosTheta, 0.0, 1.0), 5.0);
}

// ============================================================
// 二次元（赛璐璐）直接光响应 —— A1
//
// 与 PBR 的差别只有三条，但每一条都是"二次元 vs 写实"的分水岭：
//
//   ① **半兰伯特**：dot(N,L)*0.5+0.5。背光面不是死黑而是 0.5 附近，
//      所以暗部仍然有颜色。写实渲染里背光面靠环境光提亮，二次元不靠 ——
//      二次元的暗部有色是**画出来的**，不是环境照出来的。
//   ② **两档量化**：smoothstep(0.47,0.53) 把连续值压成 0/1 两档。
//      交界宽度 0.06 是"一条线"的量级 —— 越窄越硬，越宽越像写实。
//      这是"卡通感"最核心的一条：真实的明暗是渐变的，卡通的不是。
//   ③ **阴影乘冷色调**：阴影色 = albedo * vec3(0.52,0.56,0.68)。
//      不是"变暗"而是"变紫/变蓝"—— 人眼在阴影里看到的是被天光照亮的
//      冷色，美术把这件事直接写死。写实渲染里这是 IBL 算出来的，不可控。
//
// 高光：保留一个阈值化的亮点（pow 48 + smoothstep），不要 GGX 的宽衰减。
// 二次元的高光是"贴上去的一个形状"，不是物理反射。
//
// ⚠ 这个函数只返回**辐射度乘子**，乘以 radiance 由调用方做 ——
//   方向光与局部光两条路径共用它，避免"方向光是卡通、点光还是写实"。
//
// ⚠⚠ shadow 必须传进函数、只乘**受光档**，不能在调用处整项乘一次：
//   `shadowFactor()` 在 N·L <= 0 时直接返回 0（写实渲染里这是对的 ——
//   背光面确实收不到直接光）。但赛璐璐的暗部是**一笔颜料**
//   （albedo × 冷色调），不是"没有光"。整项乘 shadow 的结果是
//   `mix(shadowed, lit, band) * 0 == 0` —— 背光面被压成纯黑，
//   于是"阴影有颜色"这个 feature 在像素上等于不存在。
//   实测症状：球的下半部三通道全 0，与写实 PBR 的暗部**完全一样**。
//   修法：mix(shadowed, lit * shadow, band) —— band=0 时 shadow 不参与。
// ============================================================
#if VENN_SHADING_TOON
// ============================================================
// A 类：Toon 的明暗渐变带（ramp 贴图，2026-10-25）
//
// 返回值 = "这一像素属于亮面的程度"，喂给 toonDirect 与下面环境光的分档。
// **只读 R**，按半兰伯特的 NdotL 采样。
//
// ⚠⚠ 语义是**乘法调制**，不是**替换**。这一点是实测之后才定下来的，
//   踩过的坑值得写清楚：第一版写的是 `band = ramp 值`（替换），
//   全白 ramp 的结果是**整个背光半球变成纯黑**。
//   原因不在采样，在 toonDirect 的结构：band 同时是"走亮档"的开关，
//   而亮档是 `lit * shadow`、暗档是 `dark`（冷色调）。band 恒 1 就意味着
//   "处处走亮档"，于是所有阴影里的像素拿到 lit*0 = 0 ——
//   A1 花力气建立的"阴影是有颜色的颜料，不是没有光"当场被抹掉。
//   乘法调制则保持两者独立：band 决定**有没有越过交界**，ramp 决定
//   **越过之后的亮度**。白 ramp = ×1 = 与没有这个槽严格相等。
//
//   代价（诚实记下来）：乘法**只能压暗受光档，扩不宽受光区**。
//   想让贴图自己定义"哪一档是暗部色"，需要把暗部色的定义也交给贴图
//   （一张色带图或三通道 ramp），那是下一刀的事。
//
// ⚠ 关闭的判据是 `params.x < 0`，**不是**"贴图是不是空的"：
//   页表里空槽绑的是白图，着色器无法从下标反推"这张是不是缺省白"。
//   所以 CPU 侧统一约定（见 Bindless::materialPage）：
//       挂了 rampMap → params.x = max(rampSteps, 0)
//       没挂        → params.x = -1
//   两档都得有：只靠"白图 ×1"是不够的，因为采样一次仍要付纹理带宽，
//   而 -1 让没挂 ramp 的材质（也就是绝大多数）连采样都不做。
//
// ⚠ 量化后的采样点采**色带中心** `(floor(u*n)+0.5)/n`，不采边界：
//   边界正好落在两档交界上，线性过滤会插成半灰 —— 于是"每档都是平的"
//   变成"档与档之间是渐变"，量化就白做了。
// ============================================================
float toonGate(float u) {
#if VENN_BINDLESS
    if (gMat.params.x >= 0.0) {
        // 交界位置/宽度来自**材质**（params2.z/w），与资产烘进纹理的台阶
        // 是同一组数。两边不同步就会出现"双重明暗线"（一条来自纹理、
        // 一条来自闸门），在脸上一眼能看出来。
        // ⚠ params2.z <= 0 视为"没设过" → 0.5。CPU 侧会把 edge 钳到
        //   [0.02, 0.98]，所以 0 这个值不可能是一个有意设的 edge。
        const float e = (gMat.params2.z > 0.0) ? gMat.params2.z : 0.5;
        const float w = max(gMat.params2.w, 0.0) * 0.5;
        return (w > 0.0) ? smoothstep(e - w, e + w, u) : step(e, u);
    }
#endif
    return smoothstep(0.47, 0.53, u);
}

// ============================================================
// A6（2026-10-26）：色带从"亮度乘子"升级成"颜色"
//
// 上一版 ramp 只读 R 通道，且**乘在程序化两档之上**。它解决了"交界位置
// 能由美术定"的一半，另一半无解：**暗部的颜色仍然被引擎写死**成
// vec3(0.45, 0.49, 0.62)。于是黄昏的紫影、树荫的绿影、烛光的暖影都画
// 不出来 —— 而这几件事恰恰是"一眼看出是哪个游戏"的东西。
//
// 现在：ramp 的三个通道**就是**该档的乘子色。
//   白 = 不改 albedo（缺省 → 与没有这个槽逐位相同，仍是"关 = 基线"）；
//   0.45/0.49/0.62 = 暗部保留 45% R、蓝相对抬到 1.38 倍（冷影）。
//
// ⚠ rampSteps > 0 时的"等分重采样"语义保留：它不管资产里各档的 pos，
//   强行把 u 分成 N 等份再采样。用途是"拿一张手绘渐变当 N 档色带"，
//   与"色带自带位置"是两种不同工作流，默认（0）走后者。
// ============================================================
vec3 toonRampTint(float u) {
#if VENN_BINDLESS
    if (gMat.params.x >= 0.0) {
        float su = u;
        if (gMat.params.x >= 1.0) {
            const float n = floor(gMat.params.x + 0.5);
            su = (floor(su * n) + 0.5) / n;
        }
        // ⚠⚠ 采样点必须夹到**首末纹素的中心**，否则 u=0 会绕过一圈。
        //
        //   rampMap 走的是共享的 `textures[]`，那把采样器是 REPEAT ——
        //   这是必需的（法线图、贴花要能平铺），不可能为色带单独换一把。
        //   于是 su=0 的纹理坐标是 -0.5 纹素，回绕到 255.5，线性过滤把
        //   **最后一档和第一档各取一半**：整条色带的平均色。
        //
        //   为什么这个 bug 特别能藏（实测踩了一整轮）：
        //   ① 症状是"暗档不够暗"，看着像色带本身画得不对，不像采样错；
        //   ② 缺省色带的首末两档**都接近白**，所以缺省色带下这个 bug
        //      逐像素看不出来；
        //   ③ 只有在"整片被钉到 u=0"（面部 SDF 全遮）时才暴露，而那时
        //      人会先怀疑 SDF，不会怀疑色带坐标。
        //   钉死它的办法见 verify_toon_shading 第 6 组 ④：用一张
        //   纯红→纯蓝的两档色带，u=0 必须回**纯红**（B/R < 0.2）。
        //   ⚠ 宽度不能写死 256 —— 资产烘培宽度是 CPU 侧的实现细节，
        //     这里问纹理本身要，改宽度不会静默错位。
        const int texW = max(textureSize(rampMap, 0).x, 1);
        const float hw = 0.5 / float(texW);
        su = clamp(su, hw, 1.0 - hw);
        return texture(rampMap, vec2(su, 0.5)).rgb;
    }
#endif
    return vec3(1.0);
}

// ============================================================
// A1（2026-10-26）：面部 SDF 阴影
//
// 为什么脸上不能"用法线算阴影"：法线是几何量的插值，脸上那条明暗交界线
// 会跟着网格的凹凸抖成锯齿；而二次元要的是**美术画的一条干净曲线**。
// 所以离线把"脸在正光下的阴影形状"画成一张左右对称的 SDF/遮罩图，
// 运行时只做两件事：按光照方向决定**采样点**，再按采样值决定**用哪一档
// 颜色**。
//
// 采样点怎么算（这是"通道打通"与"真的能用"的分界线）：
//   脸的法线基本朝前，于是"脸的右方向" ≈ 世界 up × N。用光在该切平面
//   上的投影当 UV 偏移：
//       u' = u + dot(L, right)  · shift
//       v' = v - dot(L, faceUp) · shift
//   光从右边来 → 采样点右移 → 阴影在脸上往左落。左右脸共用一张图，
//   是因为**图本身左右对称**（美术按半张脸画再镜像）。
//
// ⚠ 这依赖"脸皮的 UV 就是正脸投影/展开"（角色管线的约定）。UV 不是脸部
//   展开时，SDF 会出现在任意位置 —— 这是**资产**问题，不是着色器能兜的。
// ⚠ 没有骨骼依赖：如果将来要做"按头部骨骼的真实投影"，把这里换成
//   "头部世界矩阵求逆 + 光源方向"即可，接口不用动。
// ============================================================
float faceSdfMask(vec3 N, vec3 L) {
#if VENN_BINDLESS
    // params.z 是"挂了 SDF 图且有强度"的标志（CPU 侧保证：没挂 → 0）。
    // 用 0 当闸门而不是"贴图是不是白的"，理由与 ramp 的 -1 相同：着色器
    // 无法从纹理下标反推"这张是不是缺省白"，而白图采样一次也要付带宽。
    if (gMat.params.z <= 0.0) return 1.0;
    const vec3 up = vec3(0.0, 0.0, 1.0);   // 世界是 Z-up
    vec3 right = cross(up, N);
    right = (dot(right, right) > 1.0e-6) ? normalize(right) : vec3(1.0, 0.0, 0.0);
    const vec3 faceUp = cross(N, right);
    const float shift = gMat.spare.y;
    const vec2 off = vec2(dot(L, right), -dot(L, faceUp)) * shift;
    const vec2 uv = clamp(vUV + off, vec2(0.0), vec2(1.0));
    // 取 R 通道：SDF 图是灰度遮罩（白 = 受光）。**线性采样**（srgb=false）
    // —— 它是"遮罩"不是"颜色"，做 gamma 解码会让中间调整体偏移。
    return texture(sdfShadowMap, uv).r;
#else
    return 1.0;
#endif
}

// 把 SDF 结果接到半兰伯特坐标上：阴影处的 u 被推向 0（暗档），
// 受光处原样。**连续**是关键 —— 用 min/max 会造出新的硬边，
// 而乘法让"交界软化"这件事仍然由色带自己决定。
float applyFaceSdf(float u, vec3 N, vec3 L) {
#if VENN_BINDLESS
    if (gMat.params.z <= 0.0) return u;
    const float s = faceSdfMask(N, L);
    return u * mix(1.0, s, clamp(gMat.params.z, 0.0, 1.0));
#else
    return u;
#endif
}

// 原型：实现在文件后半（紧接 cotangentFrame，因为"没有顶点切线"的回退
// 要用它）。GLSL 与 C 一样，先声明就可以先用。
vec3 hairAnisoSpec(vec3 N, vec3 V, vec3 L, float strength, float shift,
                   vec3 specColor);

vec3 toonDirect(vec3 albedo, vec3 N, vec3 L, vec3 V, vec3 H, float shadow) {
    const float ndl = max(dot(N, L), 0.0);
    // ① 半兰伯特 → ② 面部 SDF（只对挂了 SDF 的脸生效）
    const float u = applyFaceSdf(ndl * 0.5 + 0.5, N, L);
    // ③ 硬高光：只有朝向光源半球时才有，且只取峰值附近
    const float spec = smoothstep(0.88, 0.93, pow(max(dot(N, H), 0.0), 48.0));

    // ④ A4：头发各向异性高光（Kajiya-Kay 双环）。
    //    实现放在文件后半（要用 cotangentFrame 做"没有顶点切线"的回退），
    //    所以这里只留一条原型声明。
    //    ⚠ strength = 0 时函数**第一行就返回 0**，连切线都不算 ——
    //      这是"关 = 基线"逐像素成立的依据，别把它改成"算了再乘 0"：
    //      乘 0 虽然数学上也等价，但 anisoTangent 里的 normalize 在退化
    //      输入上会先产出 NaN，而 NaN*0 仍然是 NaN。
#if VENN_BINDLESS
    const vec3 aniso = hairAnisoSpec(N, V, L, gMat.spare.z, gMat.spare.w,
                                     mix(albedo, vec3(1.0), 0.55));
#else
    // 没有 bindless 就没有材质页 → 也没有 strength/shift 可读。
    // 与 ramp/SDF 一致：A 类槽只在 VENN_BINDLESS 编译单元里存在。
    const vec3 aniso = vec3(0.0);
#endif

#if VENN_BINDLESS
    if (gMat.params.x >= 0.0) {
        // 有色带：**颜色完全由色带决定**（暗部色也是美术画的，不再是
        // 引擎写死的冷蓝），闸门只决定"阴影衰减哪一档"。
        // 各向异性环**不乘 gate**：它是反射不是漫反射，赛璐璐里环本来
        // 就横跨明暗交界（只吃 shadow —— 阴影里没有高光）。
        const float gate = toonGate(u);
        const vec3 tint = toonRampTint(u);
        return albedo * tint * mix(1.0, shadow, gate) +
               vec3(spec * gate * shadow) * 0.6 + aniso * shadow;
    }
#endif
    // ⑤ 无色带：程序化两档（逐像素与引入色带之前一致）。
    //   **交界处必须看得见台阶**，否则量化没有意义 —— 实测踩过：
    //   lit = albedo*(0.55+0.45*ndl) 在交界处（ndl≈0）等于 0.55·albedo，
    //   而暗部色 R 也是 0.56·albedo，两者几乎相等 → 明暗交界线消失，
    //   整颗球看着像"均匀受光 + 稍微发蓝"，完全不是赛璐璐。
    const float band = smoothstep(0.47, 0.53, u);
    const vec3 lit = albedo * (0.80 + 0.20 * ndl);
    const vec3 dark = albedo * vec3(0.45, 0.49, 0.62);
    return mix(dark, lit * shadow, band) + vec3(spec * band * shadow) * 0.6 +
           aniso * shadow;
}
#endif

// 旧路径的近似环境色。天空模型本身在 common.glsl 的 vennSkyColor()，
// 与烘焙环境贴图用的是**同一个函数** —— 这条路径的意义是"用单次
// 方向采样代替卷积"，而不是"换一套天空"。
//
// 它为什么不够：方向采样只对"完全光滑的镜面"和对"完全均匀的环境"
// 才正确。粗糙表面应该对波瓣范围做积分，这里却只取一个点；反射方向
// 用 mix(R, N, rough²) 折中一下，粗糙度只让整体变暗，不会真的变糊。
vec3 envColor(vec3 dir) {
    return vennSkyColor(dir, kFallbackZenith, kFallbackGround);
}

// 用位置/UV 的屏幕空间导数构造切线基（无需顶点切线属性）
mat3 cotangentFrame(vec3 N, vec3 p, vec2 uv) {
    vec3 dp1 = dFdx(p);
    vec3 dp2 = dFdy(p);
    vec2 duv1 = dFdx(uv);
    vec2 duv2 = dFdy(uv);

    vec3 dp2perp = cross(dp2, N);
    vec3 dp1perp = cross(N, dp1);
    vec3 T = dp2perp * duv1.x + dp1perp * duv2.x;
    vec3 B = dp2perp * duv1.y + dp1perp * duv2.y;

    float m = max(dot(T, T), dot(B, B));
    if (m < 1e-12) return mat3(vec3(1, 0, 0), vec3(0, 1, 0), N);
    float inv = inversesqrt(m);
    return mat3(T * inv, B * inv, N);
}

// ============================================================
// A4（2026-10-26）：头发各向异性高光（Kajiya-Kay 天使环）
//
// 为什么头发不能用自己的高光：现在的 Toon 高光是 `pow(N·H, 48)` ——
// 各向同性。也就是说"球面法线朝向合适的地方亮一片"。而真头发是一根根
// **圆柱**，高光沿"垂直于发丝的方向"铺成一条环，绕着头顶走一圈
// （天使环 / angel ring）。两者在近景里差得不是量，是**形状**：
// 各向同性 = 一个圆点；各向异性 = 一条横贯的带子。
//
// 数学是 Kajiya-Kay 的化简版：
//   理想圆柱上的反射满足 `sin(T, H) = 0`（T = 发丝方向，H = 半角向量）。
//   于是高光强度取 `pow(sin(T,H), n)`，而不是 `pow(N·H, n)`。
//   这里 `sin = sqrt(1 - (T·H)²)`。
//
// ⚠ 必须做**背向衰减**：纯 `sin²` 是偶函数，T 与 H 反向（dot<0，
//   相当于光从发丝"背面"来）时同样亮 —— 高光会穿到头发内侧去。
//   用 smoothstep(-1, 0, dot(T,H)) 把它掐掉。
//
// ⚠ shift 的作用不是"调亮度"，是**把环沿法线推着走**：
//   `T' = T - N·(N·T)·shift` 把切线绕副切线轴倾一个角度，高光带就
//   沿"垂直于发丝"的方向上下移动。二次元头发通常要**两圈**：
//   主环（锐、贴着头顶）+ 副环（宽、淡、偏下发）。所以这里叠两层，
//   第二层用更大的偏移与更小的指数 —— 硬编码在函数里，因为
//   "两圈"是这类美术风格的约定，不是每个材质都要调的参数。
//
// ⚠⚠ 切线从哪来：`vTangent`（顶点属性 location 9，沿 UV.x）。
//   **导入资产多数没有 TANGENT，LOD 层更是刻意被丢掉**（Lod.cpp 里
//   写明"两个手性相反的切线平均出来是错的切线"）。所以必须有回退：
//   长度 0 时用 `cotangentFrame()` 从屏幕空间导数现建一个 —— 它算的
//   正好就是"沿 U 的切线"，与顶点切线语义一致，只是逐像素且会闪。
//   没有这条回退，LOD 角色的头发会**静默**退回各向同性（画面只是
//   "不那么好看"，没有任何报错）。
// ============================================================
vec3 anisoTangent(vec3 N) {
    vec3 T = vTangent.xyz;
    if (dot(T, T) < 1.0e-8) {
        // 没有顶点切线：拿屏幕空间导数建一个（POM 用的同一个函数）。
        T = cotangentFrame(N, vWorldPos, vUV)[0];
    }
    // 插值后的 T 与 N 未必严格正交（法线/切线各自线性插值），投影回去。
    T -= N * dot(N, T);
    if (dot(T, T) < 1.0e-8) {
        // 退化（球极、UV 接缝、三角形在某方向被压扁）：随便挑一条与 N
        // 正交的方向，保证不返回 NaN。宁可"环的方向不对"也不要整片消失。
        const vec3 alt = abs(N.z) < 0.99 ? vec3(0.0, 0.0, 1.0)
                                         : vec3(1.0, 0.0, 0.0);
        T = cross(alt, N);
    }
    return normalize(T);
}

// 单环 Kajiya-Kay 项。power 越大环越窄越锐。
float kajiyaKay(vec3 T, vec3 H, float power) {
    const float d = dot(T, H);
    const float sinT = sqrt(max(1.0 - d * d, 0.0));
    // 背向衰减（见上）：光从发丝背面来时不该有高光。
    const float atten = smoothstep(-1.0, 0.0, d);
    return pow(sinT, power) * atten;
}

// Kajiya-Kay 的 shiftTangent：把切线朝法线方向**倾斜**，再归一化。
//
// ⚠⚠ 这里踩过一个很隐蔽的坑，写下来防止回归：第一版写的是
//   `T' = normalize(T - N * dot(N,T) * shift)` —— 也就是"把切线在切平面
//   内的分量保留、把法向分量乘个系数"。看起来像"沿法线推"，实际
//   `anisoTangent()` 返回的 T **已经**被投影到切平面了（`dot(N,T) == 0`），
//   于是推的量恒为 0，`T' == T`，**shift 成了一个死参数**。
//   症状：三档 shift 渲出来的画面逐像素完全相同（实测质心 y 37.6/37.6/37.6），
//   而且亮度、形状全都一样 —— 看着像"UI 没接线"，实际是数学退化。
//   正确写法就是标准公式 `normalize(T + N*shift)`：直接加法向分量，
//   归一化之后 T 与 H 的夹角就变了（于是环移动）。T 也不再严格垂直于 N，
//   这正是有意的：高光带本来就该允许"绕出切平面"。
vec3 shiftTangent(vec3 T, vec3 N, float shift) {
    return normalize(T + N * shift);
}

// strength = 0 → 严格返回 0 且**不做任何计算**（"关 = 基线"的落点）。
vec3 hairAnisoSpec(vec3 N, vec3 V, vec3 L, float strength, float shift,
                   vec3 specColor) {
    if (strength <= 0.0) return vec3(0.0);
    const vec3 T0 = anisoTangent(N);
    const vec3 H = normalize(L + V);
    // 主环：换 shift；副环：再推 0.55（宽而淡）。两环一起移动、间距不变。
    const vec3 T1 = shiftTangent(T0, N, shift);
    const vec3 T2 = shiftTangent(T0, N, shift - 0.55);
    // 主环锐（power 128），副环宽而淡（40，权重 0.2）。
    // 这三个数是**量出来的**，不是拍的。`s > 0.058`（约等于 8/255 的
    // 可见阈值，经 specColor×radiance 折算）对应的经度半宽：
    //   power=48  → ±29°（横跨整颗球的可见宽度，看着像"半个球变亮"）
    //   power=96  → ±19°（还是一条 144 px 宽的扇形，不为过）
    //   power=128 → ±13.5°（约 88 px，一条真正的带子）
    // 副环 weight 从 0.35 降到 0.2 同理：0.35 时副环在 376 px 宽的范围
    // 内都超过可见阈值，把整条环的包围盒撑到"和球一样宽"，于是
    // "这条是不是竖直的"这个判据永远测不出来。
    const float s1 = kajiyaKay(T1, H, 128.0);
    const float s2 = kajiyaKay(T2, H, 40.0);
    return specColor * (s1 + 0.20 * s2) * strength;
}

#if VENN_PARALLAX
// ============================================================
// POM 视差遮挡贴图（R4-3）—— 层步进 ray-march（steep parallax + 两点细化）
//
// 思路：把表面看成一张高度场 h(u,v)。片元真正"看见"的不是 (u,v)，而是
// 从眼睛沿视线反向走、第一次撞到高度面的那个点。于是：
//
//   ① 在**切线空间**里表示视线方向 Vt（TBN 的转置把世界向量转进去）；
//   ② 从 h=1 的平面开始，沿 -Vt.xy 方向一层一层往下走（每层 Δdepth=1/N，
//      同时 Δuv = -Vt.xy/Vt.z · scale · Δdepth）；
//   ③ 走到"层深 >= 该处高度"就说明穿过去了，在最后两点之间线性插值
//      得到交点 → 这就是要采样的 UV。
//
// 三个必须讲清楚的取舍：
//
// · **层数随视角倾斜度变化**：正对（|Vt.z|≈1）时用最少层（8），掠射
//   （|Vt.z|→0）时用参数上限（ubo.pomParams.z）。掠射时 UV 位移最大、
//   最容易看出层状台阶，所以那里才值得多步几层。
// · **淡出（LOD）**：距离超过 pomParams.y 直接返回原 UV —— 此时纹理在
//   屏幕上已被缩小到"一个像素跨好几个纹素"，层间 UV 步长小于一个纹素，
//   继续 march 只会放大走样而看不出视差。另外用 fwidth(uv)（每像素跨了
//   多少 UV）做一道与距离无关的兜底：掠射远处同样会被淡出。
// · **早退**：scale ≤ 0 或淡出到 0 时立刻返回原 UV，一枪不发。这就是
//   "heightScale = 0 → 与没挂高度图逐像素相同"的实现依据。
//
// ⚠ TBN 用的是 **vUV**（未经视差位移的插值 UV）的屏幕空间导数 ——
//   位移后的 UV 在分支处不连续，拿它求导会得到错误的切线基。
// ⚠ 高度图的地址模式必须是 REPEAT：视差一旦生效，UV 必然被推出 [0,1]；
//   用 CLAMP 会在贴图边界拉出一条硬缝。
vec2 parallaxUv(vec3 N, vec3 worldPos, vec2 uv) {
    // 全局倍率兼开关（MYVK_POM，0 = 关闭）乘上材质的视差深度。
    float scale = push.skin.y * ubo.pomParams.w;
    if (scale <= 0.0) return uv;

    // ---- 距离淡出：远处退回普通法线贴图 ----
    const vec3 toEye = ubo.camPos.xyz - worldPos;
    const float dist = length(toEye);
    float fade = 1.0 - smoothstep(ubo.pomParams.x, ubo.pomParams.y, dist);
    if (fade <= 0.0) return uv;

    // ---- 纹素密度淡出：一个像素跨的 UV 太大时同样放弃 ----
    // 与距离无关的那道保险：正对时很远也还能看清，但掠射时近处就已经
    // 每像素跨好几个纹素了。0.02/0.08 是"每像素约 1/50 ~ 1/12 个 UV 单位"
    // 的量级（对 512² 的图即每像素 10~40 纹素）。
    const float texelStep = length(fwidth(uv));
    fade *= 1.0 - smoothstep(0.02, 0.08, texelStep);
    if (fade <= 0.0) return uv;
    scale *= fade;

    // ---- 切线空间视向 ----
    // TBN 的三列是 (T, B, N)（见 cotangentFrame），所以转置即"世界 → 切线"。
    const mat3 TBN = cotangentFrame(N, worldPos, uv);
    const vec3 Vt = normalize(transpose(TBN) * normalize(toEye));

    // ---- 层步进 ----
    // 层数随倾斜度插值；layerDepth 是每层的高度增量（h ∈ [0,1] 从底面起算，
    // 所以"从 h=1 的平面往下走"等价于层深从 0 往上累加）。
    const float maxLayers = float(max(int(ubo.pomParams.z), 4));
    const float numLayers = mix(maxLayers, 8.0, abs(Vt.z));
    const float layerDepth = 1.0 / numLayers;
    // |Vt.z| 在掠射时趋近 0，除它会爆掉 → 夹一个下限（此时位移本来就该很大，
    // 但让 stepUv 有限至少保证循环还能收敛）。
    const vec2 stepUv = (Vt.xy / max(abs(Vt.z), 0.08)) * scale * layerDepth;

    vec2 cur = uv;
    float depth = 0.0;                       // 已下探的层深
    float h = texture(heightMap, cur).r;     // 当前采样点的高度
    const int n = int(numLayers + 0.5);
    for (int i = 0; i < n; ++i) {
        if (depth >= h) break;               // 已经穿到高度面之下
        cur -= stepUv;                       // 沿视线投影方向后退
        depth += layerDepth;
        h = texture(heightMap, cur).r;
    }

    // ---- 两点线性细化 ----
    // 此刻 cur 在"层深 >= 高度"的一侧，cur+stepUv 是上一侧。用一个线性
    // 交点把量化台阶抹掉（不做这一步，掠射时能看到明显的分层条纹）。
    const vec2 prevUv = cur + stepUv;
    const float afterDepth = h - depth;                       // ≤ 0
    const float beforeDepth =
        texture(heightMap, prevUv).r - (depth - layerDepth);  // ≥ 0
    const float denom = afterDepth - beforeDepth;
    const float w = (abs(denom) > 1e-6) ? (afterDepth / denom) : 0.0;
    return mix(cur, prevUv, clamp(w, 0.0, 1.0));
}
#endif

// 级联阴影（CSM）—— 2026-12-11 抽到 venn_csm.glsl，草与其共用同一份。
#include "venn_csm.glsl"

// ---------------- 局部光源阴影（点光 / 聚光灯）----------------

// 3×3 PCF（局部光源版）。层号由调用方算好一起传进来。
float pcfLocal(vec2 uv, float refZ, float layer, float bias) {
    ivec3 size = textureSize(localShadowMap, 0);
    vec2 texel = 1.0 / vec2(size.xy);
    const float radius = ubo.localShadowParams.z;

    float sum = 0.0;
    for (int x = -1; x <= 1; ++x) {
        for (int y = -1; y <= 1; ++y) {
            sum += texture(localShadowMap,
                           vec4(uv + vec2(x, y) * texel * radius, layer,
                                refZ - bias));
        }
    }
    return sum / 9.0;
}

// 把"世界单位的深度偏移"换算成当前参考深度处的 NDC 偏移。
//
// 透视投影（*_RH_ZO）的 NDC 深度是双曲的：
//     z(d) = (f / (f - n)) · (1 - n / d)
// 对 d 求导得  dz/dd = (f - z·(f - n))² / (n·f·(f - n))。
// 在远平面附近这个值极小（range=32、near=1.6 时约 1.6e-3 每米），
// 意味着 **0.0016 的 NDC 偏移就等于 1 米** —— 上一版就是按 NDC 给的
// 常数偏移，结果把聚光灯的阴影整个推没了。反过来在近平面附近同样的
// NDC 偏移只有几毫米。所以偏移必须以米为单位给，在这里换算。
float ndcBiasFromWorld(float refZ, float nearP, float farP, float worldBias) {
    const float span = farP - nearP;
    if (span <= 1e-6) return 0.0;
    const float denom = farP - refZ * span;
    return worldBias * (denom * denom) /
           max(nearP * farP * span, 1e-9);
}

// 单盏局部光源对本像素的**可见度**：1 = 完全受光，0 = 完全在阴影里。
//
// 层号的推导是这里唯一容易错的地方，两步都从灯表读，不猜：
//   1. 基准层号 = L.cosOuterType.z（CPU 分配的；-1 表示没分到层）
//   2. 点光再按"从灯指向片元的方向"选立方体的面 → 基准号 + 面号
// 面号必须与 common.glsl 的 vennCubeDir 表一致 —— LocalShadowPass 的
// CPU 侧就是用那张表生成 6 个面的视图矩阵的。
float localShadowFactor(Light L, vec3 worldPos, float NdotL) {
    if (ubo.localShadowParams.w < 0.5) return 1.0;  // 总开关
    if (L.cosOuterType.w < 0.5) return 1.0;         // 这盏灯不投影
    const int base = int(L.cosOuterType.z + 0.5);
    if (base < 0) return 1.0;                       // 层预算用完了

    int layer = base;
    if (L.cosOuterType.y < 0.5) {  // 点光：6 个面里选一个
        vec3 d = worldPos - L.positionRange.xyz;
        if (dot(d, d) < 1e-8) return 1.0;
        layer = base + vennCubeFaceIndex(d);
    }

    const vec4 layerParams = lightShadow.records[layer].params;
    vec4 lp = lightShadow.records[layer].matrix * vec4(worldPos, 1.0);
    // 光源背后：透视除法会翻号，投影没有意义 → 视为无遮挡。
    // （正交的级联那边 w 恒为 1，永远不会走到这个分支。）
    if (lp.w <= 1e-5) return 1.0;

    vec3 proj = lp.xyz / lp.w;
    // 只有 xy 要映射到 [0,1]；z 已经是 Zero-to-One 的参考深度。
    proj.xy = proj.xy * 0.5 + 0.5;

    // 落在本层的光锥/光盒之外 → 无遮挡。刻意不做淡出：每一层的边界在
    // 屏幕上是任意形状，淡出会留下一圈假暗带（与级联那边同一条教训）。
    if (proj.z < 0.0 || proj.z > 1.0 || proj.x < 0.0 || proj.x > 1.0 ||
        proj.y < 0.0 || proj.y > 1.0) {
        return 1.0;
    }

    // 斜率相关的深度偏移：表面越趋近平行于光线，自阴影条纹越严重。
    // 参数是**米**，按本层的 near/far 换算成该深度处的 NDC 偏移。
    const float worldBias = max(ubo.localShadowParams.y * (1.0 - NdotL),
                                ubo.localShadowParams.x);
    const float bias =
        ndcBiasFromWorld(proj.z, layerParams.x, layerParams.y, worldBias);
    return pcfLocal(proj.xy, proj.z, float(layer), bias);
}

// ---------------- 分簇：定位本像素所属的簇 ----------------

// 视图空间深度 d ↔ NDC z 的互换（与 cluster_build.comp 用同一组公式）
float ndcToDepth(float z, float zn, float zf) {
    return (2.0 * zn * zf) / ((zn + zf) - z * (zf - zn));
}

uint clusterZIndex(float ndcZ) {
    const float zn = ubo.cameraParams.x;
    const float zf = ubo.cameraParams.y;
    const float clusterNear = ubo.cameraParams.z;
    const float slices = ubo.cameraParams.w;

    float d = ndcToDepth(ndcZ, zn, zf);
    d = clamp(d, clusterNear, zf);

    // 与 compute 侧 d(k) = clusterNear·(zf/clusterNear)^(k/slices) 互逆
    float k = log(d / clusterNear) / log(zf / clusterNear) * slices;
    return uint(clamp(k, 0.0, slices - 1.0));
}

uint clusterIndexOf(vec2 fragCoord, float ndcZ) {
    const uint gridX = uint(ubo.clusterDims.x);
    const uint gridY = uint(ubo.clusterDims.y);
    const uint slices = uint(ubo.clusterDims.z);
    const float tileSize = ubo.clusterDims.w;

    // gl_FragCoord 是像素中心坐标（从 0.5 开始），除以 tileSize 向下取整
    // 得到瓦片号；夹到网格内避免右/下边缘越界
    uvec2 tile = min(uvec2(fragCoord / tileSize), uvec2(gridX - 1u, gridY - 1u));
    uint z = min(clusterZIndex(ndcZ), slices - 1u);

    // 与 compute 侧的 (z*gridY + y)*gridX + x 完全一致
    return (z * gridY + tile.y) * gridX + tile.x;
}

// ---------------- 局部光源求值 ----------------

// 窗口化平方反比衰减：range 处严格归零。
// 朴素的 1/d² 在 range 边界处会留下一个突兀的硬边 —— 乘上一个
// "在 range 处恰好降到 0"的窗口函数才能让灯的影响范围自然消失。
float distanceAttenuation(float dist, float range) {
    float ratio = dist / max(range, 1e-4);
    float r4 = ratio * ratio * ratio * ratio;
    float window = clamp(1.0 - r4, 0.0, 1.0);
    return (window * window) / max(dist * dist, 1e-4);
}

// 锥形衰减：内锥内为 1，外锥外为 0，中间平滑过渡
float spotAttenuation(float cosAngle, float cosInner, float cosOuter) {
    return clamp((cosAngle - cosOuter) / max(cosInner - cosOuter, 1e-4),
                 0.0, 1.0);
}

// ============================================================
// 预积分皮肤散射辅助（R4-2）
//
// ⚠ 必须定义在 shadeLocalLight / shadeLocalLightMod **之前** —— 那两个
//   函数体里在 VENN_SHADING_SKIN 分支下会调用 skinDiffuse。
//
// 曲率与光源无关，所以 main() 只算一次塞进 gSkinCurvature，之后方向光与
// 局部光的着色函数直接读它 —— 免去顺着调用链改函数签名（那两个函数被
// 两处调用，改动面会扩散到本来与皮肤无关的代码）。
// ============================================================
#if VENN_SHADING_SKIN
float gSkinCurvature = 0.0;

// 屏幕空间法线导数 → LUT 的曲率轴（0..1）。
// **用几何法线**（插值后的顶点法线）而不是扰动后的 N：法线贴图的高频
// 细节会让 fwidth 爆表，整张脸变成噪点。
// ubo.sssParams.x 是尺度旋钮（MYVK_SSS 可覆盖），0 时曲率恒 0 → LUT 退化
// 成 Lambert，正好当"关掉 SSS"的对照组。
float skinCurvatureFrom(vec3 geomN) {
    return clamp(length(fwidth(geomN)) * ubo.sssParams.x, 0.0, 1.0);
}

// 漫反射乘子。Default 是 vec3(NdotL)；Skin 换成查表结果 —— 表里已经
// 含"散射核积分"与"逐通道泛红"（R 散射最远）。返回值恒 ≥ 0，所以在
// 明暗交界线外侧也会给出一点光（背阴面渗光）。
//
// 传**未截断**的 N·L：截断会把 LUT 左半轴（背面）整段压成 0，泛红
// 透光正是靠那一段。u = N·L*0.5+0.5 把 [-1,1] 映射到 [0,1]。
vec3 skinDiffuse(vec3 N, vec3 L) {
    float ndotl = dot(N, L);
    float u = ndotl * 0.5 + 0.5;
    // ⚠ 坐标必须落到**纹素中心**（(i+0.5)/N）而不是 0..1 直给。
    // 纹理采样器是 REPEAT 地址模式，而这两条轴的端点恰好会取到 u=1
    // （正对光）与 v=0（平面：fwidth(几何法线)=0 → 曲率恒 0）—— 边界上
    // 双线性会跟"绕到另一侧"的纹素各取一半：曲率 0 的行会掺进曲率 1 的
    // 红边（实测 v=0 读出 0.18，而表里其实是 0.098），皮肤上所有平坦
    // 区域都会无端泛红。(curv*255+0.5)/256 正好是第 curv*255 号纹素的
    // 中心，与 make_sss_lut.py 的 linspace 布点逐格对齐、永不跨界。
    const float kLutSize = 256.0;
    vec2 uv = (vec2(u, gSkinCurvature) * (kLutSize - 1.0) + 0.5) / kLutSize;
    // **必须 textureLod(...,0)**：隐式 LOD 会按导数选 mip，而这张表两条轴
    // 都是连续量，一混相邻 mip 整张响应就糊了。
    return textureLod(sssLut, uv, 0.0).rgb;
}
#endif

// 单盏局部光源的完整 BRDF 贡献。
// 类型：0 = 点光，1 = 射灯，2 = 方向光（实体级补光：无衰减、无阴影，
//       L 直接取 -direction；分簇剔除靠它 10⁵ 米的"影响球"保证全覆盖）。
// 注意：灯列表是 compute 侧"保守剔除"的结果，可能包含实际照不到
// 这里的灯（尤其是射灯 —— 只按 range 球剔除），所以这里每一步
// 都要老老实实判断并提前退出。
vec3 shadeLocalLight(Light L, vec3 N, vec3 V, vec3 worldPos, vec3 albedo,
                     vec3 F0, float roughness, float metallic) {
    vec3 Ld;
    float att;

    if (L.cosOuterType.y > 1.5) {
        // ---- 方向光 ----
        Ld = normalize(-L.directionCosInner.xyz);
        att = 1.0;
    } else {
        // ---- 点光 / 射灯 ----
        vec3 toLight = L.positionRange.xyz - worldPos;
        float dist = length(toLight);
        float range = L.positionRange.w;
        if (dist >= range) return vec3(0.0);

        Ld = toLight / max(dist, 1e-5);
        att = distanceAttenuation(dist, range);

        if (L.cosOuterType.y > 0.5) {  // 射灯
            float cosAngle = dot(-Ld, L.directionCosInner.xyz);
            float s = spotAttenuation(cosAngle, L.directionCosInner.w,
                                      L.cosOuterType.x);
            att *= s * s;  // 平方一下让边缘收得更利落
        }
    }

    float NdotL = dot(N, Ld);
    if (NdotL <= 0.0) return vec3(0.0);
    if (att <= 0.0) return vec3(0.0);

    // 阴影只衰减**直接光**（与方向光同一条约定）。方向光（type=2）的
    // cosOuterType.w 恒为 0，这里会直接短路返回 1。
    const float shadow = localShadowFactor(L, worldPos, NdotL);
    if (shadow <= 0.0) return vec3(0.0);

    vec3 H = normalize(V + Ld);
    float NdotV = max(dot(N, V), 1e-4);

    float NDF = distributionGGX(N, H, roughness);
    float G = geometrySmith(N, V, Ld, roughness);
    vec3 F = fresnelSchlick(max(dot(H, V), 0.0), F0);

    vec3 specular = (NDF * G * F) / max(4.0 * NdotV * NdotL, 1e-4);
    vec3 kS = F;
    vec3 kD = (vec3(1.0) - kS) * (1.0 - metallic);

    // 强度与颜色一起构成辐射亮度；HDR 下可以远大于 1
    vec3 radiance = L.colorIntensity.rgb * L.colorIntensity.a * att * shadow;
#if VENN_SHADING_SKIN
    // 局部光也吃曲率响应（交界线更柔、带一点泛红）。**不做背阴面渗光**：
    // 上面已按 NdotL<=0 提前退出，这里 N·L 必为正 —— 改动面最小，也不
    // 碰 GGX 分母（镜面仍用 NdotL）。
    return (kD * albedo / PI * skinDiffuse(N, Ld) + specular * NdotL) * radiance;
#else
    return (kD * albedo / PI + specular) * radiance * NdotL;
#endif
}

// ============================================================
// R3-3：带光源修饰的局部光照求值
//
//   ① IES：按"灯→片元"方向的角度采样柱面展开的光域网剖面（角度→强度）
//   ② light function：把片元方向投影到灯锥截面，采样投影贴图（cookie）
//   ③ 区域光：矩形发射体按"球光代表点"近似 —— 漫反射取最近点（软化
//      接触处过曝），高光沿反射光取球面最近点（把高光摊开变柔）
//
// 只有三个开关里至少一个为真时才走到这里；否则走原始 shadeLocalLight，
// 保证"修饰全关 = 基线逐位一致"。三个开关都是每灯常量，所以关了的时候
// 这个分支在 entire warp 上一致，没有发散代价。
// ============================================================
vec3 shadeLocalLightMod(Light L, LightExt E, vec3 N, vec3 V, vec3 worldPos,
                        vec3 albedo, vec3 F0, float roughness,
                        float metallic) {
    vec3 toLight = L.positionRange.xyz - worldPos;
    float dist = length(toLight);
    float range = L.positionRange.w;
    if (dist >= range) return vec3(0.0);

    vec3 Lc = toLight / max(dist, 1e-5);
    vec3 Ld = Lc;   // 漫反射方向
    vec3 Ls = Lc;   // 高光方向（区域光时才与 Ld 不同）
    float attD = distanceAttenuation(dist, range);
    float attS = attD;
    float mod = 1.0;  // IES × cookie 的乘性调制

    // 灯的局部正交基（由传播方向定义；与 CPU 侧的投影基同源约定）
    const vec3 D = normalize(L.directionCosInner.xyz);
    const vec3 upv = abs(D.z) > 0.99 ? vec3(0.0, 1.0, 0.0) : vec3(0.0, 0.0, 1.0);
    const vec3 T1 = normalize(cross(upv, D));
    const vec3 T2 = cross(D, T1);

    if (L.cosOuterType.y > 0.5) {  // 射灯：先算锥形衰减
        const float cosAngle = dot(-Lc, D);
        const float s = spotAttenuation(cosAngle, L.directionCosInner.w,
                                        L.cosOuterType.x);
        attD *= s * s;
        attS *= s * s;

        // ---- ② light function（投影贴图 / cookie）----
        if (E.tex.w > 0.5) {
            const vec3 rel = worldPos - L.positionRange.xyz;
            const float z = dot(rel, D);
            const float tanOuter =
                tan(acos(clamp(L.cosOuterType.x, -1.0, 1.0)));
            const vec2 uvc = vec2(dot(rel, T1), dot(rel, T2)) /
                                 max(z * tanOuter, 1e-5) * 0.5 + 0.5;
            const bool inside = (z > 0.0) &&
                                all(greaterThanEqual(uvc, vec2(0.0))) &&
                                all(lessThanEqual(uvc, vec2(1.0)));
            mod *= inside ? texture(lightTex, vec3(uvc, E.tex.z)).r : 0.0;
        }
    }

    // ---- ① IES 光域网（点光 / 射灯通用）----
    if (E.tex.y > 0.5) {
        const vec3 dir = -Lc;  // 灯 → 片元
        const float theta = acos(clamp(dot(dir, D), -1.0, 1.0));  // 0..π
        const float phi = atan(dot(dir, T2), dot(dir, T1)) / (2.0 * PI) + 0.5;
        mod *= texture(lightTex, vec3(phi, theta / PI, E.tex.x)).r;
    }

    // ---- ③ 区域光（矩形 → 球光代表点）----
    if (E.area.z > 0.5) {
        const float r = sqrt(max(E.area.x * E.area.y, 0.0));  // 等面积球半径
        if (r > 1e-4) {
            // 漫反射：用"离片元最近的球面"作代表点（软化接触过曝）
            attD = distanceAttenuation(max(dist - r, 1e-4), range);
            // 高光：UE4 式球光代表点 —— 反射光线上离球面最近的点
            const vec3 Rr = reflect(-V, N);
            const vec3 centerToRay = dot(toLight, Rr) * Rr - toLight;
            const float c2r = length(centerToRay);
            const vec3 closest =
                toLight + centerToRay * clamp(r / max(c2r, 1e-4), 0.0, 1.0);
            const float dS = max(length(closest), 1e-4);
            Ls = closest / dS;
            attS = distanceAttenuation(dS, range);
        }
    }

    const float NdotLd = max(dot(N, Ld), 0.0);
    const float NdotLs = max(dot(N, Ls), 0.0);
    if (NdotLd <= 0.0 && NdotLs <= 0.0) return vec3(0.0);

    const float shadow = localShadowFactor(L, worldPos, max(NdotLd, 1e-4));
    if (shadow <= 0.0) return vec3(0.0);

    const float NdotV = max(dot(N, V), 1e-4);
    const vec3 H = normalize(V + Ls);
    const float NDF = distributionGGX(N, H, roughness);
    const float G = geometrySmith(N, V, Ls, roughness);
    const vec3 F = fresnelSchlick(max(dot(H, V), 0.0), F0);
    const vec3 specular = (NDF * G * F) / max(4.0 * NdotV * NdotLs, 1e-4);
    const vec3 kS = F;
    const vec3 kD = (vec3(1.0) - kS) * (1.0 - metallic);

    const vec3 radiance =
        L.colorIntensity.rgb * L.colorIntensity.a * mod * shadow;
#if VENN_SHADING_TOON
    // A1：局部光与方向光必须用**同一个**响应函数，否则会出现"太阳是卡通、
    // 台灯还是写实"的割裂感。radiance 里已经含衰减与阴影，乘进去即可。
    // 注意这里不乘 attD/attS —— toonDirect 返回的是完整辐射度乘子，
    // 而 PBR 分支的 attD/attS 是"漫反射/镜面各自的角度项"。
    // shadow 传 1.0：radiance 里已经乘过 shadow，再传真的会**平方衰减**。
    // A4 起多传一个 V：各向异性高光需要视线方向（Kajiya-Kay 用 L 与 V
    // 的半角向量同切线求 sin）。
    const vec3 lit = toonDirect(albedo, N, Ls, V, H, 1.0);
    return lit * radiance;
#elif VENN_SHADING_SKIN
    // 面积光/IES/cookie 路径：漫反射同样换成曲率响应（含背阴面渗光，
    // 因为这里的提前退出是 "NdotLd<=0 且 NdotLs<=0"，单侧背阴仍会走到）。
    const vec3 diffuse = kD * albedo / PI * attD * skinDiffuse(N, Ld);
    const vec3 spec = specular * attS * NdotLs;
    return (diffuse + spec) * radiance;
#else
    const vec3 diffuse = kD * albedo / PI * attD * NdotLd;
    const vec3 spec = specular * attS * NdotLs;
    return (diffuse + spec) * radiance;
#endif
}

// ============================================================
// 反射探针（R5-1）
//
// 目的：SSR 只能在屏幕里真的照得到东西时才有反射，室内背对窗口的
// 那面墙 / 地板 / 金属球就是"屏幕里什么都没有"。探针填这个空 ——
// 它从盒体中心把周围烘成一张立方体贴图，与相机看哪儿无关。
//
// 三个细节决定了它像不像"真的在照这间屋子"：
//   ① 盒体归属：片元落在哪个探针的 AABB 里就用哪个（这里取**第一个**
//      命中的，多探针重叠时不做混合 —— v1 的取舍，见 ReflectionProbe.h）。
//   ② box projection：把反射方向修正成"从盒体内部朝那面墙看"的方向。
//      没有它，贴在墙上的探针会把整个房间的反射压成一个固定方向的
//      天空色 —— 这是"探针看起来只是换了个环境球"的根因。
//   ③ 边界淡出：靠近盒体边界时权重渐变到 0，避免相邻两个探针的
//      交界处出现硬边。
//
// 返回 rgb = 反射色（未乘菲涅尔），w = 覆盖权重（0 = 不在任何探针里）。
// 关着（probeParams.x = 0）时立即返回 0 —— 这一次 uniform 判断就是
// "关 = 基线逐像素不变"的实现。
// ============================================================
vec4 vennProbeReflection(vec3 P, vec3 R, float roughness) {
    if (ubo.probeParams.x < 0.5) return vec4(0.0);

    const int count = int(ubo.probeParams.y + 0.5);
    const float maxLod = ubo.probeParams.z;
    const float globalK = ubo.probeParams.w;

    for (int i = 0; i < count; ++i) {
        const Probe pr = probes[i];
        if (pr.params.y < 0.5) continue;  // 该探针被停用

        const vec3 lp = (pr.worldToLocal * vec4(P, 1.0)).xyz;
        const vec3 e = max(pr.extents.xyz, vec3(1e-4));
        // 盒体内测试：a 的三个分量都 <= 0 时在盒内。
        // -max(a) 就是"到最近那个面的距离"，正好当边界淡出的分子。
        const vec3 a = abs(lp) - e;
        const float inside = -max(max(a.x, a.y), a.z);
        if (inside < 0.0) continue;

        const float blend = max(pr.extents.w, 1e-4);
        const float w = clamp(inside / blend, 0.0, 1.0);

        // ---- 盒投影 ----
        // 把反射方向转到探针局部，求它与盒体表面的交点，再用"探针中心 →
        // 交点"当采样方向。这就是 UE 的 box projection：
        //   没有它 → 采样方向恒为 R，盒体各处的反射内容相同（贴图感）；
        //   有它   → 靠近某面墙的片元朝那个方向看，看到的是那面墙的内容。
        vec3 dir = R;
        if (pr.params.z > 0.5) {
            const vec3 rl = mat3(pr.worldToLocal) * R;
            const vec3 invR = 1.0 / max(abs(rl), vec3(1e-6));
            // 到三个方向上面板的最小 t（slab 法）
            const vec3 t = e * invR;
            const float tExit = min(min(t.x, t.y), t.z);
            const vec3 hitLocal = lp + rl * max(tExit, 1e-4);
            const vec3 hitDirLocal = normalize(hitLocal);
            // 局部方向 → 世界方向：worldToLocal 只含旋转 + 平移，
            // 所以逆的旋转部分是它的 3×3 转置。
            dir = normalize(transpose(mat3(pr.worldToLocal)) * hitDirLocal);
        }

        const vec3 c = textureLod(probeMap, vec4(dir, float(i)),
                                  roughness * maxLod).rgb;
        return vec4(c * pr.params.x * globalK, w);
    }
    return vec4(0.0);
}

void main() {
#if VENN_BINDLESS
    // 材质页查一次：页号在 push.emissive.w 里（+0.5 是为了把 float 稳妥地
    // 截回整数 —— 页号 ≤ 4096，float 能精确表示，不存在舍入问题）。
    gMat = pages[uint(push.emissive.w + 0.5)];
#endif
    // ---------------- 视差遮挡贴图（R4-3，可选）----------------
    // 必须在**所有材质采样之前**算出最终 UV：位移是"看到表面哪个点"，
    // albedo / normal / orm / 粗糙 / 金属 / 自发光必须看到**同一个点**，
    // 否则砖缝的凹槽里会出现"颜色对不上法线"的鬼影。
    // 没挂高度图时 matUV 就是 vUV —— 与引入 POM 之前逐像素相同。
    vec2 matUV = vUV;
#if VENN_PARALLAX
    {
        // 切线基要用**几何法线**（法线贴图扰动之前），所以这里重算一份
        // 与下面"法线"那段完全相同的 N（含双面翻转），而不是借用后面
        // 扰动过的 N —— 那会让视差方向随贴图高频细节抖动。
        vec3 geomN = normalize(vNormal);
#if VENN_DOUBLE_SIDED
        if (!gl_FrontFacing) geomN = -geomN;
#endif
        matUV = parallaxUv(geomN, vWorldPos, vUV);
    }
#endif

#if VENN_BINDLESS
    // ---------------- A3：虹膜视差（2026-10-26）----------------
    // 眼睛是**凹进眼窝的球冠**：正视时虹膜在正中，侧看时虹膜应该朝观察者
    // 那一侧偏 —— 那点"玻璃珠"的立体感全部来自这个位移。
    //
    // 与上面 POM（R4-3）的区别，别混：POM 是**逐层测深**（要高度图，能做
    // 自遮挡），这里只是沿切线平面对视线做一次**线性**投影 —— 要的是
    // "虹膜在深处"，不是砖缝的遮挡。所以它一张贴图都不需要。
    //
    // 偏移必须写进 **matUV**（所有材质采样共用同一个点），不能只改 albedo：
    // 虹膜 / 瞳孔 / 巩膜是同一张图上的三层，错开就会"瞳孔掉出虹膜"。
    // 这也是它放在这里的唯一理由 —— 在材质采样之前。
    //
    // ⚠ 两个条件都要判：x（eyeStrength）= 0 时整段不进（关 = 基线），
    //   y = 0 时也不必白算一次 cotangentFrame。
    if (gMat.spare2.x > 0.0 && gMat.spare2.y != 0.0) {
        vec3 eyeN = normalize(vNormal);
#if VENN_DOUBLE_SIDED
        if (!gl_FrontFacing) eyeN = -eyeN;
#endif
        // TBN 的列是 (T, B, N) → 转置即"世界 → 切线"（同 A1 的 SDF 那段）
        const vec3 vTan =
            transpose(cotangentFrame(eyeN, vWorldPos, vUV)) *
            normalize(ubo.camPos.xyz - vWorldPos);
        // 取 xy 是因为"横向看多少"由切平面的两个分量决定，z 是"扎进去多深"。
        // ⚠ 符号只决定虹膜往哪边偏（判据只要求"跟着相机单调移动"），
        //   不再赋予物理含义 —— 眼球半径/眼窝深度都是画风，不是几何。
        matUV -= vTan.xy * gMat.spare2.y;
    }
#endif

    // ---------------- 材质采样 ----------------
    vec4 albedoSample = texture(albedoMap, matUV);
    // 顶点色乘在**贴图与 baseColorFactor 之后**：Mesh Paint 画的是
    // "把这块表面染成什么颜色"，它应该能压过贴图（否则在深色贴图上
    // 永远画不出亮色）。alpha 不参与 —— 那是材质的不透明度，不是颜色。
    vec3 albedo = albedoSample.rgb * push.baseColorFactor.rgb * vColor.rgb;
#if VENN_BINDLESS
    // ---------------- 细节/贴花（A 类，2026-10-25）----------------
    // 腮红、纹身、衣服印花这类东西是"画在表面上的图案"，不是几何，
    // 所以走**相乘**调制 albedo（与顶点色、baseColorFactor 同一个位置）。
    //
    // 恒等性：缺省槽绑的是纯白 + detailStrength 缺省 1.0 →
    //   mix(1, 1, 1) = 1 → 乘法恒等，一个像素都不变。
    // 之所以用 mix(白, 贴图色, 强度) 而不是直接乘贴图：强度是个 0..1 的
    // "这个贴花有多显眼"旋钮，乘 0 会把它压成黑（= 变暗），mix 到 1 才是
    // "完全不显示"。贴花淡出必须走 mix。
    if (gMat.params.w != 1.0 || gMat.params2.x != 1.0) {
        const vec3 dtex = texture(detailMap, matUV * gMat.params2.x).rgb;
        albedo *= mix(vec3(1.0), dtex, gMat.params.w);
    }
#endif
#if VENN_ALPHA_BLEND
    // 只有半透明材质才让 albedo 的 alpha 参与输出 —— 管线侧同时开了混合、
    // 关了深度写（见 VariantPipelines::applyKeywordState），两边是一体的。
    float alpha = albedoSample.a * push.baseColorFactor.a;
#elif VENN_ALPHA_MASK || VENN_LEAF_MASK
    // alpha 裁切（R4-1）：alpha 低于阈值直接丢弃片元 —— 既不写颜色也不写
    // 深度，于是镂空处从背面能透光。
    // VENN_LEAF_MASK（P2）走的是同一条路径，只是阈值比较的对象先乘上
    // 叶形函数（见下面的 vennLeafMask）。
    //
    // 与 **alpha-to-coverage** 共存（管线在 MSAA 下开了 a2c，见
    // applyKeywordState）：把 alpha 预映射成
    //     alpha' = clamp((alpha - cutoff) * 2 + 0.5)
    // 让"alpha == cutoff"正好落在 a2c 硬编码的 0.5 阈值上，于是 cutoff
    // 滑条在 MSAA 下也生效（a2c 阈值本身 Vulkan 不允许配）。
    //
    // ⚠ 两种采样数**共用这一段**，不引入 VENN_MSAA 宏（否则变体数翻倍）：
    //   · samples > 1：alpha' 写进 outColor.a，硬件按覆盖掩码裁决；
    //     "discard 掉 alpha'<=0 的片元"与 a2c 的结果恰好相同（alpha'<=0
    //     ⟺ 覆盖掩码全 0），所以这次 discard 不改变画面，只省一个片元。
    //   · samples == 1：a2c 是空操作，outColor.a 被忽略 —— 这次 discard
    //     就是唯一的裁决手段，两者行为一致。
    float rawAlpha = albedoSample.a * push.baseColorFactor.a;
#if VENN_LEAF_MASK
    rawAlpha *= vennLeafMask(vUv2);
#endif
    // **抖动模式**（ditherAlpha，R4-1）：push.skin.w 的**符号**是开关
    // （负 → 抖动，绝对值仍是 cutoff）。借符号位是因为 push 已满 128 字节。
    // 抖动 = 用一个屏幕空间有序抖动阈值代替固定 cutoff —— 一个片元要么
    // 完全不透明、要么完全透明，只是"谁被留下"随位置变化，配合 TAA 多帧
    // 累积就得到柔和的半透明边缘（且**照样写深度**，不像 Blend 会排序崩）。
    // ⚠ 抖动模式刻意**不要**软边（alpha' 恒为 keep 的 0/1），否则 a2c 的
    //   软边会与时间抖动叠加成两重模糊。
    float cutoff = abs(push.skin.w);
    float keep, alpha;
    if (push.skin.w < 0.0) {
        // 4×4 Bayer 有序抖动（16 级）。有序抖动比哈希噪声在 MSAA 下更稳定
        // （格子与覆盖掩码对齐），也比 8×8 少一半分支代价。
        const float kBayer[16] = float[16](
            0.0, 8.0, 2.0, 10.0, 12.0, 4.0, 14.0, 6.0,
            3.0, 11.0, 1.0, 9.0, 15.0, 7.0, 13.0, 5.0);
        ivec2 p = ivec2(mod(gl_FragCoord.xy, 4.0));
        float threshold = (kBayer[p.y * 4 + p.x] + 0.5) / 16.0;
        keep = step(threshold, rawAlpha);
        alpha = keep;
    } else {
        keep = step(cutoff, rawAlpha);
        alpha = clamp((rawAlpha - cutoff) * 2.0 + 0.5, 0.0, 1.0);
    }
    if (keep < 0.5) discard;
#else
    // 不透明：直接输出 1。省掉这次乘法是小事，主要是别让 HDR 目标的
    // alpha 通道带着一堆没人看的值一路传到后处理。
    float alpha = 1.0;
#endif

    float metallic = push.pbr.x;
    float roughness = push.pbr.y;
#if VENN_NORMAL_MAP
    float normalScale = push.pbr.z;
#else
    // 没有法线贴图时 normalScale 用不到。留着会是未使用变量，
    // 干脆跟着一起编掉。
    const float normalScale = 0.0;
#endif
    float ao = push.pbr.w;

    vec3 orm = texture(ormMap, matUV).rgb;
    ao *= orm.r;
    roughness *= orm.g;
    metallic *= orm.b;

    // 单因子贴图再乘一层（未绑定时是纯白，等于没乘）。
    // 于是 glTF 那种打包 ORM 与"一张一张单独指定"两种用法可以共存：
    // 想单独换粗糙度，只需要在粗糙度槽里放一张图，不用去动 ORM。
    roughness *= texture(roughnessMap, matUV).r;
    metallic *= texture(metallicMap, matUV).r;

    roughness = clamp(roughness, 0.04, 1.0);
    metallic = clamp(metallic, 0.0, 1.0);

    // ---------------- 法线 ----------------
    vec3 N = normalize(vNormal);
#if VENN_SHADING_SKIN
    // 曲率趁**法线贴图扰动之前**取：这一刻的 N 就是几何法线。用扰动后的
    // 法线算 fwidth 会让贴图的高频细节整片爆掉（满脸噪点）。
    gSkinCurvature = skinCurvatureFrom(N);
#endif

#if VENN_DOUBLE_SIDED
    // 双面材质：背面看到的其实是几何背侧，法线要翻过来才"朝向观察者"。
    // 不翻的话背面 N·L < 0 → 直接光整片归零，看起来像一块纯黑的剪影。
    //
    // ⚠ 必须在采样法线贴图**之前**翻：下面 cotangent frame 是拿 N 当
    //   基准轴建的，先翻再建 TBN，扰动后的法线才与"看得见的那一面"
    //   一致。反过来（先建 TBN 再翻 N）会得到一个既不是 N 也不是 -N 的
    //   斜法线，背面光照会歪。
    if (!gl_FrontFacing) N = -N;
#endif

#if VENN_NORMAL_MAP
    // 有法线贴图才做这一整段。没有法线图的材质（normalMap == nullptr）
    // 在 C++ 侧就不会置这个位（见 keywordsOf），于是这次纹理采样与
    // 下面的 cotangent frame（两次叉乘 + 归一化）**整段被编掉**。
    //
    // 编掉之后画面对不对？对的，而且是逐像素相同：没挂法线图时绑的是
    // 内置平坦法线贴图 (0.5,0.5,1)，*2-1 得 (0,0,1)；xy 再乘 normalScale
    // 仍是 0，于是 TBN * (0,0,1) 恰好等于 TBN 的第三列 = N 本身。
    // 验证脚本 tools/verify_shader_variants.py 把这条当核心断言。
    // 采样坐标用**视差位移后**的 matUV（凹槽里的法线细节要跟着颜色一起
    // 挪），但切线基仍用未位移的 vUV —— 位移后的 UV 在淡出/早退的分支
    // 边界上不连续，拿它求 dFdx 会得到错的切线（法线整片歪掉）。
    vec3 nSample = texture(normalMap, matUV).xyz * 2.0 - 1.0;
    nSample.xy *= normalScale;
    if (dot(nSample.xy, nSample.xy) > 1e-8) {
        mat3 TBN = cotangentFrame(N, vWorldPos, vUV);
        N = normalize(TBN * normalize(nSample));
    }
#endif

    // ---------------- P3/P4 材质图 VM ----------------
    // 在所有基础材质量算完、F0 / 贴花 / 光照之前执行。graph.y==0 时
    // execMaterialGraph 直接返回，mgOutValid[] 全为 false，下面每段覆盖
    // 都不执行 → 一个像素都不变（关 = 基线的落点）。
    execMaterialGraph();
    if (mgOutValid[0]) albedo = mgOut[0].rgb;                   // BaseColor
    if (mgOutValid[1]) metallic = clamp(mgOut[1].x, 0.0, 1.0);
    if (mgOutValid[2]) roughness = clamp(mgOut[2].x, 0.04, 1.0);
    if (mgOutValid[4]) ao = clamp(mgOut[4].x, 0.0, 1.0);        // AO
    if (mgOutValid[5]) N = normalize(mgOut[5].xyz + vec3(1e-6));// Normal

    // ---------------- 延迟贴花（R4-4）----------------
    // 位置是关键：必须在 albedo / roughness / metallic / N **都算完之后、
    // F0 与 V 之前**。贴花要改的正是这四个量，而它们之后的每一段
    // （F0、直接光、IBL、阴影、雾）都该看到**贴过之后**的值 ——
    // 这正是"延迟贴花"相对"把贴花画成一块半透明几何"的优势：
    // 它真的参与了 BRDF，而不是在最终画面上蒙一层。
    //
    // uv 由 gl_FragCoord 换算（DBuffer 与场景同分辨率，见 DecalBuffer::
    // recreate 用的是 renderExtent()）。三张图共用同一个 uv。
    //
    // 用 textureLod(…, 0) 而不是 texture()：这两次采样在
    // "coverage > 0"的分支里（非一致控制流），隐式导数在 quad 内会
    // 因部分像素不进分支而变成垃圾 —— DBuffer 没有 mip，锁死 level 0
    // 就让这点彻底无关紧要。
    if (ubo.decalParams.x > 0.5) {
        const vec2 dbUv = gl_FragCoord.xy * ubo.screenSize.zw;
        const vec4 dbA = textureLod(decalAlbedoTex, dbUv, 0.0);
        // coverage = 0 → 这个像素上没有贴花（清屏值 / 贴花范围之外）。
        // 一次纹理采样就判掉，这是"开着但没有贴花 = 基线逐像素不变"
        // 的实现依据。
        if (dbA.a > 0.0) {
            const float dcov = dbA.a;
            // 反照率是**替换**语义（贴花 = 覆盖在表面上的另一层材质），
            // 按 coverage 插值而不是相乘。
            albedo = mix(albedo, dbA.rgb, dcov);
            // 法线存的是世界空间方向 → 直接方向插值再归一化。
            const vec3 dbN =
                normalize(textureLod(decalNormalTex, dbUv, 0.0).xyz * 2.0 - 1.0);
            N = normalize(mix(N, dbN, dcov));
            // 粗糙度 / 金属度：弹孔比墙面粗糙、油渍更"金属"，都走这里。
            const vec4 dbRM = textureLod(decalRoughMetalTex, dbUv, 0.0);
            roughness = mix(roughness, clamp(dbRM.r, 0.04, 1.0), dcov);
            metallic = mix(metallic, clamp(dbRM.g, 0.0, 1.0), dcov);
        }
    }

    vec3 V = normalize(ubo.camPos.xyz - vWorldPos);
    float NdotV = max(dot(N, V), 0.0);

    // 电介质基础反射率 0.04；金属的 F0 取 albedo
    vec3 F0 = mix(vec3(0.04), albedo, metallic);

    // ---------------- 方向光（唯一带阴影的灯）----------------
    vec3 Ld = normalize(-ubo.lightDir.xyz);
    vec3 radiance = ubo.lightColor.rgb * ubo.lightDir.w;

    // ---------------- 角色光通道（A5，2026-10-26）----------------
    // 二次元角色必须"独立打光"：只吃一盏专用主光 + 一个常量环境色。
    // 两件事同时发生，缺一不可：
    //   ① 主光换成角色光 —— 脸的明暗交界位置相对**观众**稳定，不随场景
    //      太阳的方位漂移；
    //   ② 环境项换成常量色 —— 这条才是"脸不脏"的真正原因。IBL 会把天光
    //      的蓝、草地的绿、黄昏的橙拌进肤色里，写实看着对，二次元看着脏。
    // 两个闸门**都要**开：全局开关（ubo.charLightDir.w）与材质勾选
    // （gMat.spare.x）。后者是关键 —— 它让"同一场景里角色走角色光、
    // 场景道具走真实光照"成为可能，也是"关 = 基线"的落点（默认材质
    // 不勾 → 一个像素都不变）。
    float charLit = 0.0;
#if VENN_BINDLESS
    charLit = (ubo.charLightDir.w > 0.5 && gMat.spare.x > 0.5) ? 1.0 : 0.0;
#endif
    if (charLit > 0.5) {
        Ld = normalize(ubo.charLightDir.xyz);
        radiance = ubo.charLightColor.rgb;
    }

    vec3 H = normalize(V + Ld);
    float NdotL = max(dot(N, Ld), 0.0);

    float NDF = distributionGGX(N, H, roughness);
    float G = geometrySmith(N, V, Ld, roughness);
    vec3 F = fresnelSchlick(max(dot(H, V), 0.0), F0);
    // 掠射软钳（与 terrain.frag 同一条）：远处水平面 NdotV → 0 时
    // 1/(4·NdotV·NdotL) 会发散，屏幕上是地平线附近一条刺眼的白带。
    // 只影响直接光高光的分母，IBL 那边仍用真实 NdotV。
    const float NdotV_s = max(NdotV, 0.08);
    vec3 specular = (NDF * G * F) / max(4.0 * NdotV_s * NdotL, 1e-4);

    vec3 kS = F;
    vec3 kD = (vec3(1.0) - kS) * (1.0 - metallic);

    // 阴影只衰减直接光；环境光不受遮挡影响（简化处理）
    // ⚠ 角色光材质**跳过 CSM**：级联阴影的 PCF 台阶（~8 px）在二次元
    //   脸上是可见的锯齿（审计 P1-13 / A8），而角色光本身就"不是场景里
    //   的那盏灯"，用它的阴影贴图本来就不自洽。想要场景投影（比如站在
    //   树下的斑驳光）就不该勾角色光 —— 这是一个二选一，写在文档里。
    float shadow = (charLit > 0.5) ? 1.0 : shadowFactor(vWorldPos, NdotL);
#if VENN_SHADING_TOON
    // A1：赛璐璐响应整体替换 PBR 的 (kD*kDiffuse + specular*NdotL) 两项。
    // kD/specular 在上面仍然算了 —— 无常量折叠之外的代价（编译器会把
    // 没人用的分支消掉），换来的是这里读起来不必倒推"哪个变量还有效"。
    // ⚠ shadow 传进函数、由函数只作用在受光档上；这里**不要**再乘一次，
    //   否则背光面会被整项清零（见 toonDirect 的注释）。
    vec3 direct = toonDirect(albedo, N, Ld, V, H, shadow) * radiance;
#elif VENN_SHADING_SKIN
    // R4-2：漫反射乘子换成预积分散射响应（明暗交界线外也渗光 + 泛红），
    // 镜面项仍用真实 NdotL —— 高光不该被次表面散射糊掉。
    vec3 direct = (kD * albedo / PI * skinDiffuse(N, Ld) + specular * NdotL) *
                  radiance * shadow;
#else
    vec3 direct = (kD * albedo / PI + specular) * radiance * NdotL * shadow;
#endif

    // ---------------- 分簇局部光源 ----------------
    // 只遍历"本簇灯列表"里的灯，数量由场景布置决定（室内小范围灯通常
    // 每簇几盏），与场景总灯数解耦 —— 这正是分簇的意义。
    vec3 localLights = vec3(0.0);
    const uint clusterIndex = clusterIndexOf(gl_FragCoord.xy, gl_FragCoord.z);
    const uvec2 cluster = clusters[clusterIndex];

    // 槽位上限从 UBO 读，与 compute 侧（push constant）同源。
    // clusters[].y 已被 compute clamp 过，这里只是防御性上界 ——
    // 首帧描述符内容未定时不至于读到越界的灯。
    const uint cap = uint(ubo.lightParams.w);
    const uint lightCount = min(cluster.y, cap);

    for (uint i = 0u; i < lightCount; ++i) {
        const uint li = lightIndices[cluster.x + i];
        const LightExt ex = lightExt[li];
        // 三个修饰开关全关 → 走**原样**的 shadeLocalLight，与基线逐位一致。
        if (ex.tex.y > 0.5 || ex.tex.w > 0.5 || ex.area.z > 0.5) {
            localLights += shadeLocalLightMod(lights[li], ex, N, V, vWorldPos,
                                              albedo, F0, roughness, metallic);
        } else {
            localLights += shadeLocalLight(lights[li], N, V, vWorldPos, albedo,
                                           F0, roughness, metallic);
        }
    }

    // ---------------- 环境光 ----------------
    // lightParams.y 是环境光倍率：室内场景把它压小，局部光源才有存在感。
    // 两条路径共用它，否则"开关 IBL"会顺带改变整体亮度，对照实验就废了。
    const float ambientScale = ubo.lightParams.y;

    // ---- 屏幕空间 AO ----
    // 只压环境光（含 IBL），不碰直接光 —— 直接光的遮挡归阴影图管，
    // 环境光的遮挡归 SSAO 管，两套系统各司其职。
    const vec2 ssuv = gl_FragCoord.xy * ubo.screenSize.zw;
    const float ssao = texture(ssaoTex, ssuv).r;

    vec3 ambient;
    float giSpecOcc = 1.0;
    if (ubo.envParams.x > 0.5) {
        // ---- 真 IBL（split-sum，Karis）----
        // 三项的来龙去脉见 render/Environment.h；这里只讲用法。

        // 漫反射：辐照度图存的已经是 E/π，直接乘 albedo 就是 Lambert 项
        // （(albedo/π)·E == albedo·(E/π)，卷积时那个 π 就是为此乘的）。
        vec3 irradiance = texture(irradianceMap, N).rgb;

        // ---- GI-P0：间接光探针体 ----
        // 探针体已经**包含**了天空的贡献（没被挡住的射线采到的就是天），
        // 所以在网格内是**替换**而不是叠加 —— 叠加等于把天光算两遍。
        // 镜面那边同理：按"探针辐照度 / 天空辐照度"估一个天空可见度去
        // 压预过滤图，否则屋里的地板会映出整片蓝天（室内发平、发光）。
        const bool giOn = ubo.giParams.x > 0.5;
        vec3 giIrr = vec3(-1.0);
        if (giOn) giIrr = vennGiIrradiance(vWorldPos, N);
        const bool giHit = giOn && giIrr.x >= 0.0;
        if (giHit) {
            const float skyLuma = max(dot(irradiance, vec3(0.2126, 0.7152, 0.0722)), 1e-4);
            const float giLuma = dot(giIrr, vec3(0.2126, 0.7152, 0.0722));
            // 天空可见度：开阔处 ≈ 1（探针几乎全是天），室内 ≈ 0。
            const float skyVis = clamp(giLuma / skyLuma, 0.0, 1.0);
            irradiance = giIrr;
            // 镜面遮挡只作用在**探针**这一路，不动反射探针的结果 ——
            // 探针图描述的本来就是"这间屋子"，再压一次就是双倍遮挡。
            giSpecOcc = mix(1.0, skyVis, ubo.giParams.w);
        }

        // 环境光的菲涅尔要先按粗糙度压一下：光滑表面掠射角几乎全反射，
        // 粗糙表面则没那么极端。用 kS 同时把能量分给镜面与漫反射。
        const vec3 kS_env = vennFresnelSchlickRoughness(NdotV, F0, roughness);
        const vec3 kD_env = (vec3(1.0) - kS_env) * (1.0 - metallic);

        // 镜面：按粗糙度取预过滤 mip。这一句就是"粗糙反射会变糊"的
        // 全部实现 —— 上一版这里只做了一次方向采样，所以怎么调都不像。
        const vec3 R = reflect(-V, N);
        const float maxLod = ubo.envParams.y;
        vec3 prefiltered =
            textureLod(prefilterMap, R, roughness * maxLod).rgb;

        // ---- R5-1：反射探针 ----
        // 片元落在某个探针盒体内时，用探针烘出来的立方体贴图**替换**
        // 这一路的环境镜面。替换（而不是相加）的理由：IBL 的预过滤图是
        // "无限远的天空"，探针图是"这间屋子"——两件事描述的是同一个物理量
        // （该方向的入射辐射），相加就是双倍计。
        //
        // 与 SSR 的关系（v1 的取舍，写在这里免得下次"顺手改成混合"）：
        // SSR 在 FrameGraph 里是**加色**的，它只在自己命中时加东西；探针
        // 提供的是"屏幕里没有的那部分"。两者在"SSR 也命中了"的像素上会
        // 叠加 —— 想做"按 roughness 权重混合"需要全屏 pass 拿到材质粗糙度，
        // 而现在的 SSR v1 本来就没有这个输入（见 fg_ssr.frag 文件头）。
        // 升级路径：把 roughness 写进场景色 alpha，或等 R7-1 的
        // 声明式 RenderGraph 把 SSR 改成延迟反射 pass。
        const vec4 probe = vennProbeReflection(vWorldPos, R, roughness);
        if (probe.w > 0.0) prefiltered = mix(prefiltered, probe.rgb, probe.w);

        // split-sum 的第二项：把菲涅尔折成 F0·A + B，于是 F0 不必进表。
        const vec2 ab = texture(brdfLut, vec2(max(NdotV, 1e-4), roughness)).rg;

        const vec3 diffuseIbl = kD_env * albedo * irradiance;
        // giSpecOcc 在反射探针**之后**乘：探针图自己就是"室内"，
        // 这里压的是"无限远的天空"那一路。
        const vec3 specularIbl =
            prefiltered * (kS_env * ab.x + ab.y) * giSpecOcc;

        ambient = (diffuseIbl + specularIbl) * ao * ambientScale * ssao;
    } else {
        // ---- 旧路径（近似，仅用于对照）----
        // 漫反射：朝 N 方向单次采样
        const vec3 irradiance = envColor(N) * ao * ambientScale;

        // 镜面：沿反射方向取环境色；用 R 与 N 的插值假装"模糊"，
        // 并让能量随粗糙度线性衰减
        const vec3 R = reflect(-V, N);
        const vec3 specDir = normalize(mix(R, N, roughness * roughness));
        const vec3 envSpec = envColor(specDir) * ao * ambientScale;
        const vec3 F_env = fresnelSchlick(NdotV, F0);
        const vec3 ambientSpecular =
            envSpec * F_env * (1.0 - roughness * 0.75);

        ambient = albedo * irradiance + ambientSpecular;
        ambient *= ssao;
    }

    // ---- 角色光：环境项换成常量色（不吃 IBL / 环境探针）----
    // 位置必须在 IBL/旧路径**之后**、Toon 的分档**之前**：
    // 放前面会被 IBL 赋值覆盖，放后面就吃不到 Toon 的冷暖分档了
    // （暗部偏蓝这条是二次元的硬规矩，角色光也得遵守）。
    // 也刻意**不乘 ao/ssao**：二次元的角色不做环境光遮蔽，脸上一块
    // 灰是 bug 不是效果。
    if (charLit > 0.5) {
        ambient = albedo * ubo.charLightColor.rgb * ubo.charLightColor.w;
    }

    // ---------------- A1：环境光也要跟着亮暗分档 ----------------
    // 只在 Toon 变体里做。理由：IBL 给的是**中性**天光（这里约 +0.14 线性值），
    // 它会把暗部的冷色调冲淡 —— 实测不改这里时暗部 B/R 只有 1.07
    // （线性理论值 1.38），肉眼完全看不出"阴影偏蓝"。
    // 写实路径不动：Default 的环境光本来就是物理量，压它反而错。
#if VENN_SHADING_TOON
    // 环境光必须与直接光**走同一条分档曲线**，否则直接光已经换成分档、
    // 环境光还在用程序化的 0.47/0.53 交界，两个交界错开就会出现一条
    // "双重明暗线"（实测能看见）。
    //
    // 有色带时：直接拿色带的颜色乘 —— 于是"暗部偏紫"这种画风在环境光里
    //   也成立（只有直射光变色、环境光还是蓝的 = 一眼假）。
    // 无色带时：原来的"暗侧压暗并偏蓝"（逐像素与引入色带之前一致）。
    const float uAmb = applyFaceSdf(max(dot(N, Ld), 0.0) * 0.5 + 0.5, N, Ld);
#if VENN_BINDLESS
    if (gMat.params.x >= 0.0) {
        ambient *= toonRampTint(uAmb);
    } else
#endif
    {
        const float bandAmb = smoothstep(0.47, 0.53, uAmb);
        ambient *= mix(vec3(0.66, 0.72, 0.90), vec3(1.0), bandAmb);
    }
#endif

    // 自发光 = 因子 + 贴图。贴图槽空着时绑的是内置纯黑，加法恒等；
    // 放一张图进去立刻发光（因子保留 0 也亮），不用两头调。
    vec3 emissive = push.emissive.rgb + texture(emissiveMap, matUV).rgb;
    // P3/P4：材质图的 Emission 闭包 / Emissive 输出槽覆盖自发光。
    if (mgOutValid[3]) emissive = mgOut[3].rgb;

    vec3 color = ambient + direct + localLights + emissive;

#if VENN_BINDLESS
    // ---------------- A3：眼睛 = Unlit 底 + 眼神光（2026-10-26）----------------
    // 二次元的眼睛**不是算出来的，是画出来的**：巩膜白、虹膜渐变、瞳孔全在
    // 一张贴图里，场景光不该动它 —— 一束逆光打过来，眼睛也不该变暗。
    // （真实眼会变暗，二次元不会；这是画风约定，不是物理。）
    //
    // 所以这里是**整体替换** ambient+direct+localLights，而不是往里加项：
    // 加法救不了"暗部眼睛被压黑"这件事 —— 压暗是乘出来的，只有替换能覆盖。
    //
    // 立体感只剩两件"贴上去"的东西：
    //   ① 下面这段的程序化眼神光，位置锁在**头的朝向**（视图空间法线），
    //      不随光源走 —— 与 matcap 同理，但不用美术再出一张图；
    //   ② 紧跟其后的 matcap 加法段（材质挂了高光片才有）。
    // 位置必须在**雾之前**：远处角色的眼睛要跟着雾一起被吞掉，否则会在雾里
    // 留一颗不合逻辑的亮点。
    if (gMat.spare2.x > 0.0) {
        // 底色 = albedo（已含 baseColorFactor、顶点色、detail 贴花）。
        // 留 ±4% 的法线朝向亮度差：完全没有方向性时圆眼珠会变成一张纯色
        // 贴纸；而 4% 远低于"换了场景光"的可辨阈值 —— 判据"转太阳眼睛不变"
        // 用的就是这条余量，别把它调大。
        const vec3 vsNe = normalize(mat3(ubo.view) * N);
        const float dome = 0.96 + 0.04 * clamp(vsNe.z, 0.0, 1.0);
        vec3 eyeColor = albedo * dome;

        // 程序化眼神光：视图空间法线上两个固定位置的高斯光斑
        // （左上大、右下小 —— 二次元眼睛的通行画法）。
        // 用 exp(-d²·k) 而不是 smoothstep：没有硬边，缩到几像素时不会成方块。
        const vec2 sp1 = vsNe.xy - vec2(-0.22, 0.30);
        const vec2 sp2 = vsNe.xy - vec2(0.30, -0.34);
        const float catch1 = exp(-dot(sp1, sp1) * 120.0);
        const float catch2 = exp(-dot(sp2, sp2) * 420.0) * 0.55;
        eyeColor += vec3(catch1 + catch2) * gMat.spare2.z;

        // mix 而不是 if：0 时与基线逐像素相同（0 已经在外面拦掉了，
        // 这里只是给美术留 0.8 这种"半透塑料眼"的中间档）。
        color = mix(color, eyeColor, clamp(gMat.spare2.x, 0.0, 1.0));
    }
#endif

#if VENN_BINDLESS
    // ---------------- MatCap 球面高光（A 类，2026-10-25）----------------
    // 用**视图空间法线**的 xy 当 UV 采样一张"球面光照贴图"。高光因此贴在
    // 物体自身的朝向上，不随光源方向变化 —— 这正是二次元要的：眼睛的
    // 那颗高光不该因为角色转身就消失（写实路径的 GGX 高光会）。
    //
    // 强度缺省 0 → 整段不进（`if` 在编译期之外，运行期一个分支，但
    // 默认材质走的就是这条不采样的路，逐像素与基线一致）。
    // 位置在雾之前：高光要跟着雾一起被吞掉，否则远处角色的眼睛会在
    // 雾里发出一颗不合逻辑的亮点。
    if (gMat.params.y > 0.0) {
        const vec3 vsN = normalize(mat3(ubo.view) * N);
        const float cs = cos(gMat.params2.y);
        const float sn = sin(gMat.params2.y);
        const vec2 ruv = vec2(vsN.x * cs - vsN.y * sn,
                              vsN.x * sn + vsN.y * cs);
        color += texture(matcapMap, ruv * 0.5 + 0.5).rgb * gMat.params.y;
    }
#endif

    // ---------------- 高度雾（指数雾 × 高度衰减，Z-up）----------------
    // f = 1 - exp(-距离 × 密度 × exp(-高度 × 衰减))：
    //   · 距离越远雾越厚（指数曲线，近处几乎透明 —— 场景主体不受影响）；
    //   · 高度越高雾越稀（地面附近最浓），Z-up 所以高度就是世界 z。
    // 雾色沿视线方向采**天空立方体**（binding 10，就是天空 pass 画的
    // 那张图）—— 远处物体淡入雾色的终点与背景天空颜色严格一致，
    // 地平线不会出现"雾色和天色对不上"的断层。IBL 关闭（走了近似
    // 天空路径）时用同一套 vennSkyColor 公式现算，两条路径共用模型。
    if (ubo.fogParams.z > 0.5) {
        const float dist = distance(ubo.camPos.xyz, vWorldPos);
        const float h = max(vWorldPos.z, 0.0);
        const float fogAmount = dist * ubo.fogParams.x *
                                exp(-ubo.fogParams.y * h);
        const float fogFactor = clamp(1.0 - exp(-fogAmount), 0.0, 1.0);
        const vec3 vdir = normalize(vWorldPos - ubo.camPos.xyz);
        const vec3 fogColor = (ubo.envParams.x > 0.5)
            ? texture(skyMap, vdir).rgb
            : envColor(vdir);
        color = mix(color, fogColor, fogFactor);
    }

    // ---------------- Froxel 体积雾（R3-2）----------------
    // 与上面的**高度雾**是独立路径（两条可以同时开，各自叠一次）。
    // 采样：像素所在的 froxel = (屏幕瓦片, 视图深度层)，直接取该格存好的
    // (inscatter, T)，做 out = color * T + inscatter。
    //
    // 视图深度 → 层号：与 fog_inject.comp 的指数分层公式完全一致
    // （d(k) = sliceNear ·(zf/sliceNear)^(k/slices)），反解 k。
    // 关（w<0.5）时整块跳过 —— 基线逐位不变。
    if (ubo.vfogParams.w > 0.5) {
        const float zf = ubo.cameraParams.y;
        const float sliceNear = ubo.cameraParams.z;
        const float slices = ubo.vfogParams.z;

        // 视图空间深度：从世界距离近似（沿视线），足够定位层号。
        const float viewDist = max(distance(ubo.camPos.xyz, vWorldPos),
                                   sliceNear * 1.0001);
        // d(k) = sliceNear · ratio^(k/slices) → k = slices · log(d/sliceNear)/log(ratio)
        const float logRatio = log(zf / sliceNear);
        float kf = slices * log(viewDist / sliceNear) / max(logRatio, 1e-4);
        // 归一化到 [0,1] 的纹理 z 坐标（3D 图是 CLAMP，越界自动夹边）
        const float tz = (kf + 0.5) / slices;

        const vec2 tile = gl_FragCoord.xy / ubo.vfogParams.xy;
        vec4 fog = texture(vfogTex, vec3(tile, tz));
        color = color * fog.a + fog.rgb;
    }

    // ---------------- 调试视图模式（R0-2）----------------
    // Lit（0）是原路径，下面一个字都不执行 —— 基线逐像素不变。
    // 其余模式覆盖输出：
    //   1 Unlit          纯反照率（无光照/阴影 —— 排查材质用）
    //   2 Normal         世界空间法线 * 0.5 + 0.5（蓝紫为主，法线朝向错一眼可见）
    //   3 Roughness      粗糙度灰度图
    //   4 Metallic       金属度灰度图
    //   5 Wireframe      固定绿（管线侧 polygonMode=LINE，全边线透视）
    //   6 Overdraw       固定低强度紫红（管线侧 additive 混合，重叠累加）
    //   7 LightComplexity 簇内灯数热度（蓝=0，绿=1..4，加红=>4）
    const int vmode = int(ubo.viewModeParams.x + 0.5);
    if (vmode != 0) {
        vec3 debug = color;
        if (vmode == 1) {
            debug = albedo;
        } else if (vmode == 2) {
            debug = N * 0.5 + 0.5;
        } else if (vmode == 3) {
            debug = vec3(roughness);
        } else if (vmode == 4) {
            debug = vec3(metallic);
        } else if (vmode == 5) {
            debug = vec3(0.20, 1.00, 0.45);
        } else if (vmode == 6) {
            // 品红（R>B）：additive 累加，重叠越多越亮；选 R 主导是为了
            // 与"天空的蓝"在直方图上区分开。
            debug = vec3(0.040, 0.010, 0.024);
        } else if (vmode == 7) {
            const float n = float(lightCount);
            // 0 灯 = 深蓝底；1..4 灯 = 绿随数增强；>4 再叠红
            debug = vec3(min(max(n - 4.0, 0.0), 8.0) * 0.12,
                         min(n, 4.0) * 0.22,
                         0.06);
        }
        outColor = vec4(debug, 1.0);
        return;
    }

    // alpha 参与混合：透明材质走 baseline blend 管线
    // P3/P4：材质图的 Alpha 输出槽 / Holdout 闭包覆盖 alpha。
    float finalAlpha = alpha;
    if (mgOutValid[6]) finalAlpha = clamp(mgOut[6].x, 0.0, 1.0);
    outColor = vec4(color, finalAlpha);
}
