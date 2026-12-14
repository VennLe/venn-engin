#ifndef VENN_FOLIAGE_WIND_GLSL
#define VENN_FOLIAGE_WIND_GLSL
// ============================================================
// venn_foliage_wind.glsl —— 树木 / 灌木的风场（2026-12-11）
//
// pbr.vert / shadow.vert **共用**。pbr.vert 本身被编成三份 .spv（默认 /
// VENN_INSTANCING / VENN_MDI），三条路径的 `modelMat` 来源不同但都在
// 同一个位置接风场，所以四处产物用的是同一份数学。
//
// 【为什么必须是共享头文件】
// 深度预通道与前向共用同一份顶点着色器，浮点差异会让 early-Z 闪烁；
// 阴影通道更严格 —— 顶点变换只要和主 Pass 有一处不一致，症状就是
// "树在摆、影子不摆"，而且**不报错**。这个仓库已经被同一类问题咬过
// 两次（morph 影子不跟着走 / 天空 push 范围 disturb set 0），所以这里
// 刻意做成"编译期只有一处"。
//
// 【权重语义：alpha = 锚定度，不是"摆动量"】
//   `Vertex::color` 默认全 1（含 alpha），所以 `1 - alpha` 默认是 0
//   → **老场景位移恒为 0，逐像素不变**。反过来定义的话，仓库里每一个
//   网格都会开始摆。
//   植被网格生成器按"离根越远越松"写 alpha 梯度（见 FoliageMesh.cpp）。
//
// 【与草的关系】
// 数学与 grass.vert / GrassField.h::windDisplacement 逐项一致
// （同样的 2.3 / 5.1 频率、0.62 / 0.38 混合、h^1.6 弯曲、0.35 空间相位），
// 这样同一片风里草和树是同一个节奏 —— 不同步的话比"完全不动"更假。
// 差异只有两处，都是**几何不同**逼出来的：
//   · 草的 h 来自草叶自身（0..1 沿叶长），树的 h 来自顶点色 alpha；
//   · 草的摆幅按叶长 len 缩放，树按世界高度缩放（树高 5m，草长 0.12m，
//     用同一个绝对幅度草会被甩飞）。
//
// ⚠ 前置条件：includer 必须声明了 `FrameUBO ubo`（含
//   foliageWindDir / foliageWindParams）并提供 inColor。
//
// ============================================================

// 返回**世界空间位移**（米）。调用方在 model 变换之后加到 world 上。
//
//   worldPos       顶点的世界坐标（已过 model / 蒙皮）。**当前不参与计算** ——
//                  预留给"叶片级抖动"（相位取顶点自己的位置）。现在刻意
//                  不用：树冠是 10×6 的团块而不是叶卡，逐顶点相位会让整团
//                  叶子像果冻一样颤，比整体平移更假。
//   anchor         顶点色 alpha：1 = 锚定（根部/树干），0 = 完全随风（树梢）
//   instanceOrigin 该实例的世界原点（model[3].xyz）—— 用来给每株一个
//                  **独立的相位**。⚠ 不能用顶点自己的 worldPos：同一棵树
//                  内部相位不一致会让树干被"剪"成几段（树干刚性摆动是
//                  树的物理直觉，叶片才各自抖）。
vec3 vennFoliageWind(vec3 worldPos, float anchor, vec3 instanceOrigin) {
    // 总开关关着 → 恒 0（老场景 / 关风时逐像素不变）。
    if (ubo.foliageWindParams.w < 0.5) return vec3(0.0);

    const float strength = max(ubo.foliageWindParams.x, 0.0);
    // h = 1 - alpha：默认 alpha=1 → h=0 → 位移严格为 0。
    const float h = clamp(1.0 - anchor, 0.0, 1.0);
    if (strength <= 0.0 || h <= 0.0) return vec3(0.0);

    // 风向在 CPU 上不保证归一（env 可以直接写三个任意数），这里现算。
    // ⚠ 必须先判长度：normalize(vec3(0)) 是 NaN，NaN 顶点会被光栅化器
    //   整个丢掉 —— 症状是"设了个 0,0,0 的风向，树全消失了"，且不报错。
    const vec3  rawDir = ubo.foliageWindDir.xyz;
    const float dirLen = length(rawDir);
    if (dirLen < 1.0e-5) return vec3(0.0);
    const vec3  dir   = rawDir / dirLen;
    const float t     = ubo.foliageWindDir.w;
    const float damp  = clamp(ubo.foliageWindParams.z, 0.0, 1.0);
    const float brown = max(ubo.foliageWindParams.y, 0.0);

    // ---- 以下六行与 grass.vert 逐项一致（改这里必须同步改那边）----
    const float amp     = strength * (1.0 - damp * 0.5);
    const float spatial = (instanceOrigin.x * dir.x +
                           instanceOrigin.z * dir.z) * 0.35;
    // 每株一个确定性的相位：同一棵树的所有顶点同相位，不同树之间错开。
    const float phase = dot(instanceOrigin.xz, vec2(0.37, 0.61));
    const float slow  = sin(phase + t * 2.3 + spatial);
    const float fast  = sin(phase * 1.7 + t * 5.1);
    const float gust  = 0.62 * slow + 0.38 * (1.0 - damp) * fast * brown;
    const float bend  = pow(h, 1.6);

    return dir * (amp * gust * bend);
}

#endif   // VENN_FOLIAGE_WIND_GLSL
