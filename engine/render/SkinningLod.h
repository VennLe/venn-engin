#pragma once
// ============================================================
// render/SkinningLod —— `coarseBoneCap` 的**渲染侧裁剪**（成熟度审视 P3）
//
// ------------------------------------------------------------
// 它补的是什么洞
// ------------------------------------------------------------
// 动画平台 P3 在 `animation/AnimLod.h` 里留下了 `coarseBoneCap`：
//     int coarseBoneCap = 0;   // 0 = 不裁剪（裁剪需要渲染侧配合，见 §7）
// 也就是说 LOD 决策早就算出了「远处角色只该保留 N 根骨」，但
// `Renderer::updateSkinning()` 一直无条件 `memcpy` 全量 n 个 mat4。
// CPU 省了、PCIe / 主机可见内存的写入一个字节没省 —— 这正是审计 §4
// P3 把这一项单列出来的原因。
//
// ------------------------------------------------------------
// 本轮的接线方式（关键：不改数据布局）
// ------------------------------------------------------------
// 不压缩 joint palette、不重映射顶点权重索引、不动 shader。
// 而是把上传改成**只覆盖活跃区间**：
//     memcpy(dst + offset + first, joints + first, (last-first)*sizeof(mat4))
// 未覆盖的那段留在 SSBO 里保持上一帧内容（远处角色本来就在用 URO
// 冻结姿势，尾段不再是活跃数据）。jointBase、数组长度、shader 采样
// 方式全部不变，所以 cap=0 时走的是**原来那一行 memcpy，逐位不变**。
//
// 为什么不压缩 palette：压缩要求同时改顶点 jointIndex，而那是资产
// 数据；改了就不再是"运行时 LOD"，且会让两个 LOD 层级共用同一份
// 网格时互相污染。这条边界写进交付文档 §5。
//
// 确定性：纯整数运算，无浮点、无全局状态。
// ============================================================

#include <cstdint>

namespace render {

// 活跃 joint 区间 [first, last)。cap <= 0 或 cap >= n 时装订为全量，
// 即调用方可以无条件使用返回值而不加分支。
void activeJointRange(int jointCount, int coarseBoneCap,
                      int& first, int& last);
int activeJointCount(int jointCount, int coarseBoneCap);

// 层级闭合的骨骼掩码（供将来做非前缀裁剪 / 调试可视化用）。
// `parents[i] < 0` 表示根。祖先未保留而自己保留，会导致父变换与
// 子变换不同步 —— 这里把祖先一并打开，保证结果集是骨架的**下闭集**。
// 返回被额外打开的骨骼数。
int ancestorClosedMask(int jointCount, int coarseBoneCap,
                       const int* parents, uint8_t* maskOut);

struct SkinningLodStats {
    uint32_t uploads = 0;          // 本帧处理的蒙皮网格数
    uint32_t clippedMeshes = 0;    // 其中真正发生裁剪的
    uint64_t jointsWritten = 0;
    uint64_t jointsSkipped = 0;
    uint64_t bytesSaved = 0;       // 相对全量 memcpy 少写的字节
};

void resetSkinningLodStats(SkinningLodStats& s);
void noteSkinningUpload(SkinningLodStats& s, int jointCount,
                        int first, int last);

// 一个 mat4 的字节数（与 sizeof(glm::mat4) 一致，但本模块不链 glm）。
constexpr uint64_t kJointMatrixBytes = 64;

int runSkinningLodSelfTest();

}  // namespace render
