#pragma once
// ============================================================
// assetio/RetargetMath —— 世界增量重定向的**唯一一份数学**
//
// 背景（2026-11-10 · P1）：这套公式原先只活在 `assetio/Ingest.cpp` 的
// `adoptUeClips` 里，是「导入期把 UE clip 烘焙进目标骨架」的专用代码。
// P1 要把它提升成运行时 `Retarget` 图节点 —— 若各写一份，离线产物与
// 运行时姿势迟早漂移，而且漂移只体现在「某个动作在某根骨上差几度」，
// 几乎不可查。所以抽到这里，两边都调 `retargetFrame`。
//
//   ⚠ 放在 `assetio/` 而不是 `engine/animation/`：assetio 不能依赖 engine
//     （离线编译器必须能在没有 Vulkan 的机器上跑）。反向可以 ——
//     `VennEngine` PUBLIC 链 `VennAssetIO`，运行时节点能 include 本文件。
//
// ------------------------------------------------------------
// 公式（与 Ingest.cpp 头部注释、docs/character_ingest.md 同源）
// ------------------------------------------------------------
//   D_src(i,t)  = W_src(i,t) · W_src_rest(i)⁻¹        源世界系下的姿态增量
//   D_dst(i,t)  = C · D_src · C⁻¹                      共轭到目标坐标系
//   W_dst(i,t)  = D_dst(i,t) · W_dst_rest(i)
//   r_dst(i,t)  = W_dst(parent,t)⁻¹ · W_dst(i,t)        按目标父链反解局部 R
//
// 为什么用「世界增量」而不是直抄局部 R：源骨架可能有目标没有的中间骨
// （UE 89 骨 vs rerig 24 骨），直抄会把这些骨的旋转整段丢掉。W_src 是
// 全链 FK，中间骨的旋转已经累积在下游同名骨的 W_src 里，跳骨不丢信息。
//
// T 另走增量语义（骨长语义，只保留 root / pelvis），S 全丢 —— 见
// `Ingest.h` 文件头的「跨比例播放三条铁律」。
// ============================================================

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <cstdint>
#include <vector>

namespace assetio {

// 一帧的输入。所有 vector 的长度必须与各自骨架的骨数一致。
// `srcParent` / `dstParent` 用 -1 表示根；**不要求**父下标排在子前面
// （内部按拓扑循环累乘，与 Ingest 对 UE restPose 的处理一致）。
struct RetargetFrame {
    // ---- 源骨架（如 UE Manny 89 骨）----
    std::vector<int> srcParent;
    std::vector<glm::quat> srcRestLocal;   // rest 局部旋转
    std::vector<glm::quat> srcLocal;       // **当前帧**局部旋转（轨道采样结果）

    // ---- 目标骨架（如 rerig 24 骨）----
    std::vector<int> dstParent;
    std::vector<glm::quat> dstRestLocal;
    // 目标骨 → 源骨下标；-1 = 源骨架没有这根骨，保持目标 rest 世界旋转。
    std::vector<int> dstToSrc;
    // 1 = 稳定骨（手持道具）：令其**世界旋转恒等于 rest 世界旋转**，
    // 于是平移跟手、旋转不跟手（伞不会被甩成斜举）。长度 0 = 全 0。
    std::vector<std::uint8_t> dstStabilizer;

    // 坐标系桥接四元数 C。默认 +90°X（Y-up → Z-up，向量 (x,y,z)→(x,-z,y)）。
    glm::quat bridge{1.0f, 0.0f, 0.0f, 0.0f};
};

struct RetargetResult {
    // 长度 = 目标骨数。`valid[i] == 1` 的项才是调用方该写进轨道/Pose 的；
    // 未映射且非稳定骨的项保持目标 rest（调用方走 setRest 的回落即可）。
    std::vector<glm::quat> local;
    std::vector<std::uint8_t> valid;
};

// 求一帧。纯函数：不读文件、不碰全局、不缓存，可并行、可重入。
// 输入非法（长度不齐 / 映射越界）时返回全 invalid，不抛异常。
RetargetResult retargetFrame(const RetargetFrame& f);

// 沿父链累乘出世界旋转：world[i] = world[parent] · local[i]。
// 带拓扑容错：父下标排在子后面也能算完（一遍遍扫到无进展为止）。
std::vector<glm::quat> worldRotations(const std::vector<int>& parent,
                                      const std::vector<glm::quat>& local);

// Y-up → Z-up 的桥接四元数（绕 X +90°）与其对向量的作用。
glm::quat yUpToZUpBridge();
glm::vec3 bridgeVector(const glm::quat& c, const glm::vec3& v);

// 单条 T 轨道的增量换算：
//   out = dstRestT + C·(trackT − srcRestT) · heightScale
// 静止帧 delta≈0 → 骨盆留在目标骨架自己的位置；动画帧按身高比缩放。
glm::vec3 retargetTranslation(const glm::vec3& trackT,
                              const glm::vec3& srcRestT,
                              const glm::vec3& dstRestT,
                              float heightScale,
                              const glm::quat& bridge);

} // namespace assetio
