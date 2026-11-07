#pragma once
// ============================================================
// animation/BlendSpace2D —— 二维混合空间（UE `BS_Idle_Walk_Run` 的等价物）
//
// 横轴 = 速度（m/s），纵轴 = **方向**（相对身体正前方的角度，正 = 左）。
// 样本是 `Anims/Unarmed/{Walk,Jog}` 那 8 个方向段 + 中心一个 Idle：
//
//          speed ↑
//        runAt │  Run_Fwd_Left ... Run_Fwd_Right   （8 个环上样本）
//       walkAt │  Walk_Fwd_Left ... Walk_Fwd_Right （8 个环上样本）
//            0 │             Idle                 （中心，无方向）
//              └────────────────────────────────→ direction
//
// ------------------------------------------------------------
// 为什么不用通用三角剖分
// ------------------------------------------------------------
// UE 的 `UBlendSpace` 对任意样本集做 Delaunay 三角剖分，查询点落在哪个
// 三角形里就取三个顶点的重心坐标。那是因为**样本位置是作者拖的**，可以是
// 任意点集。
//
// 本工程的样本恰好是"一个中心 + 两层各 8 个、等角 45° 的环" —— 这个点集的
// 三角剖分退化成"按角度插相邻两段 + 按速度插相邻两层"，也就是下面这段
// 代码。写成通用剖分要多几百行、还要维护一张三角形表，换不来任何精度：
// 极坐标网格上的重心坐标与"角度 lerp + 速度 lerp"在等角样本下**是同一个
// 双线性函数**（唯一的差别是剖分对角线，而它只影响 4 点区域内的插值路径，
// 中心点权重一致）。
//
// ⚠ 这话的前提是"等角"。要支持不等角（比如只放前/后/左/右 4 个），得改成
//   查相邻样本的**实际角度**再来插 —— 下面 `ringPair()` 用的是固定 45° 网格，
//   改样本集时先改那里。
//
// ------------------------------------------------------------
// 为什么最多 4 个权重
// ------------------------------------------------------------
// 速度区间里最多两层（walk + run）× 方向最多两侧 = 4 个样本。而运行时的
// 混合槽是 `clipName + blendClip + 3 个额外槽` = 5 段，装得下。
// 结果里 `count <= 4` 是硬保证（`kMaxSamples`），调用方可以按这个开数组。
// ============================================================

#include "animation/BlendSpace.h"   // 语义槽 BlendSlot（日志措辞与 1D 共享）

#include <string>
#include <vector>

namespace animation {

// 方向槽：顺序固定，与 `assetio/ProcAnim` 生成的后缀一一对应。
// 名字里带下划线是为了让"后缀表"和"槽表"能一眼对上：
//   kDirFwd→"_Fwd"、kDirFwdLeft→"_Fwd_Left"、…、kDirFwdRight→"_Fwd_Right"
enum DirSlot {
    kDirFwd = 0,
    kDirFwdLeft = 1,
    kDirLeft = 2,
    kDirBwdLeft = 3,
    kDirBwd = 4,
    kDirBwdRight = 5,
    kDirRight = 6,
    kDirFwdRight = 7,
    kDirCount = 8,
};

// 第 i 个方向槽的角度（度，正 = 左）。与上面的枚举同序。
inline float dirSlotDeg(int i) {
    static const float kDeg[kDirCount] = {0.0f,   45.0f,  90.0f,  135.0f,
                                          180.0f, -135.0f, -90.0f, -45.0f};
    if (i < 0 || i >= kDirCount) return 0.0f;
    return kDeg[i];
}

// 第 i 个方向槽的 clip 名后缀（不含前缀 "Walk"/"Run"）。
inline const char* dirSlotSuffix(int i) {
    static const char* kSuf[kDirCount] = {
        "_Fwd",       "_Fwd_Left", "_Left", "_Bwd_Left",
        "_Bwd",       "_Bwd_Right", "_Right", "_Fwd_Right"};
    if (i < 0 || i >= kDirCount) return "";
    return kSuf[i];
}

struct Space2DSample {
    std::string clip;   // 空 = 这个位置没有样本
    float weight = 0.0f;
};

struct Space2DResult {
    static constexpr int kMaxSamples = 4;
    int count = 0;
    Space2DSample samples[kMaxSamples];
    // 主导段（权重最大的那个），日志与状态机用。
    std::string mainClip;
    int slot = kSlotIdle;   // 主导段的语义槽（0 idle / 1 walk / 2 run）
    float mainWeight = 1.0f;
    // 钳制之后的查询值（报日志用）
    float speed = 0.0f;
    float angleDeg = 0.0f;
    bool clampedSpeed = false;
};

class BlendSpace2D {
public:
    // walkRing / runRing 必须长 kDirCount（空字符串 = 该方向缺样本）。
    // **缺样本的兜底在 `ringClip()` 里**：先找该环的 `_Fwd`，再找 `_Fwd`
    // 别名（"Walk" 本身），都没有就返回空、这个方向的权重被丢掉。
    //
    // `idleClip` 空 = 没有中心样本（速度 0 时落到走环上）。
    void setSamples(std::string idleClip, std::vector<std::string> walkRing,
                    std::vector<std::string> runRing, float walkAt,
                    float runAt, std::string walkFwdAlias = std::string(),
                    std::string runFwdAlias = std::string());

    bool empty() const { return m_empty; }
    int ringCount() const { return m_ringCount; }   // 有几层环（0/1/2）

    // 求值。`angleDeg` 会先归一到 [-180,180]；`speed < 0` 当 0。
    Space2DResult evaluate(float speed, float angleDeg) const;

private:
    std::string ringClip(int tier, int slot) const;   // tier 0 = walk, 1 = run

    std::string m_idle;
    std::vector<std::string> m_ring[2];
    std::string m_alias[2];   // 该环 `_Fwd` 缺的时候用的历史别名
    float m_walkAt = 0.0f;
    float m_runAt = 0.0f;
    int m_ringCount = 0;
    bool m_empty = true;
};

// 按 `BS_Idle_Walk_Run` 的形状建表。
//
// `walkPrefix` / `runPrefix` 是**不含方向后缀**的前缀（本工程 = "Walk" /
// "Run"）。函数内部去 `clips` 里查 `prefix + suffix`，一个都找不到就返回
// 一张空表（调用方据此退回一维混合空间）。
//
// ⚠ `_Fwd` 缺的时候用前缀本身当别名：`--procanim` 会同时生成 `Walk` 与
//   `Walk_Fwd`（前者是历史别名，逐位相同），但老资产只有 `Walk`。
BlendSpace2D makeLocomotionSpace2D(const std::vector<std::string>& clipNames,
                                   const std::string& idleClip,
                                   const std::string& walkPrefix,
                                   const std::string& runPrefix, float walkAt,
                                   float runAt);

} // namespace animation
