#pragma once
// ============================================================
// animation/Pose —— 把采样拆成"姿态"和"关节矩阵"两步
//
// 为什么要有这一层（2026-10-18，角色链 A0-5）：
//   `assets::Skeleton::sample` 一次做完三件事 ——
//     ① 采轨道得到每根骨骼的局部 TRS
//     ② 沿 topoOrder 累乘出世界矩阵
//     ③ 乘 invMeshNode / invBind 得到 joint 矩阵
//   中间**没有任何可插入点**，而且它用两个 `static thread_local` 缓冲
//   存中间结果（`Skeleton.cpp:77/101`）。后果：
//     * 无法 crossfade（需要两份 local 姿态再混合）
//     * 无法分层（每层一份姿态）
//     * 无法 IK（要在"局部旋转"或"世界矩阵已算、invBind 未乘"上改）
//     * 嵌套调用会互相踩缓冲（A 层采样里调 B 层 → 缓冲被覆盖）
//
//   拆开之后：`samplePose` 只产出局部 TRS，`poseToJoints` 只做世界累乘 +
//   invBind。中间那一步（blend / mask / IK）就有了插入位置，而且全部
//   缓冲由调用方显式拥有 —— 嵌套多少层都不会互相污染。
//
// ⚠ 逐位一致是硬要求：`Skeleton::sample` 保留为兼容壳（= samplePose +
//   poseToJoints），`MYVK_ANIM_TEST=1` 会对比两者输出的关节矩阵
//   **memcmp 级相同**。所以这里的 decompose / compose 顺序与表达式必须
//   与拆分前的实现完全一致，别"顺手优化"。
//
// ⚠ 混合必须在 **local TRS 空间**：直接对 `mat4` 做 lerp 会插出缩放与
//   剪切，肉眼是"角色混合时变瘦"。见 blendPose。
// ============================================================

#include "assets/Skeleton.h"

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <vector>

namespace animation {

// 一具骨架的局部姿态，长度恒等于 skeleton.jointCount()。
// 三个数组而不是"struct{vec3,quat,vec3} 的数组"：blend / mask / IK 都是
// 逐分量的操作，分开存能让循环更短、也方便将来换成 SIMD 友好布局。
struct Pose {
    std::vector<glm::vec3> translation;
    std::vector<glm::quat> rotation;
    std::vector<glm::vec3> scale;

    int count() const { return static_cast<int>(rotation.size()); }
    void resize(int n);
    // 全部置为静止姿势（restLocal 分解出的 TRS）。
    void setRest(const assets::Skeleton& s);
};

// 采样：把 clip 在 time 处的轨道值覆盖到 out 上。
//   * out 会先被 setRest（轨道没覆盖的分量用静止姿势）
//   * clip == nullptr → 纯静止姿势
//   * time 超出轨道范围 → 取端点（与 sampleTrack 的语义一致）
void samplePose(const assets::Skeleton& skel, const assets::AnimationClip* clip,
                float time, Pose& out);

// 局部姿态 → joint 矩阵（invMeshNode * world * invBind）。
// 世界矩阵沿 skel.topoOrder 累乘（保证 parent 先于 child）。
// out 会被 resize 到 jointCount()。
void poseToJoints(const assets::Skeleton& skel, const Pose& pose,
                  std::vector<glm::mat4>& out);

// 局部姿态 → **每骨的世界矩阵**（不含 invMeshNode / invBind）。
//
// 为什么单拎出来（2026-10-25，L4 表演层）：
//   弹簧骨 / LookAt / IK 这三类"姿态后处理"都需要"每骨在世界里的位置和
//   旋转"，但它们改的是**局部旋转** —— 于是必须能"看世界、改局部"。
//   以前这份累乘只存在于 poseToJoints 内部，外部拿不到，逼得每个后处理
//   各写一份 FK。三份实现各错一点点的症状是"某根骨歪了 1 度"，几乎不可能查。
//
// `poseToJoints` 现在就是 `poseToWorld` + 乘 invBind 两段 —— 数学与表达式
// 顺序都没变，所以 A0-5 那条"与 Skeleton::sample 输出 memcmp 级相同"的
// 断言照样成立（`MYVK_ANIM_TEST` 的 refactor_identity 组会验）。
void poseToWorld(const assets::Skeleton& skel, const Pose& pose,
                 std::vector<glm::mat4>& out);

// 局部 TRS → 矩阵。
//
// 抽出来导出是因为 B3（根运动）要"只算某根骨的世界矩阵"，而世界矩阵的
// 乘法顺序必须与 `poseToWorld` **逐字符一致** —— 差一个顺序（比如把
// scale 提到 translate 前面）在静止姿势下看不出来，一旦骨骼带非均匀缩放
// 就会让"提取出来的位移"和"画面上的位移"差一个系数，症状是走一段之后
// 角色越走越偏，而每一帧的日志看着都对。
glm::mat4 composeLocalTRS(const glm::vec3& translation,
                          const glm::quat& orient, const glm::vec3& scale);

// 两个姿态按 w ∈ [0,1] 混合：w=0 → a，w=1 → b。
// ⚠ **端点必须短路**：`slerp(q,q,w)` 在浮点下不是恒等，
//   w=0 走一次 slerp 会引入 1e-7 的漂移，长跑后角色会"慢慢转歪"。
//   短路之后 w=0 的结果与纯 a **逐位相同**（A2 的断言 4 靠这个）。
// 长度不等时遍历较短的那一侧，多出来的骨骼从 a 原样拷贝。
void blendPose(const Pose& a, const Pose& b, float w, Pose& out);

// 淡入淡出的形状：smoothstep（`x²(3-2x)`）。
//
// 为什么要有**唯一一份**（2026-10-29，R9）：
//   这个三行式子原先只活在 `AnimatorSystem.cpp` 的匿名命名空间里（
//   `fadeWeight`，B1 的层淡入用）。NLA 的 strip 交叉淡入是**同一件事**
//   （"用一条从 0 到 1 的曲线把两份姿势推开"），再抄一份的下场是某天有人
//   把其中一处换成 `x²` 或 `1-(1-x)²`，然后"层的淡入和片段的淡入手感
//   不一样" —— 这种偏差没人会当成 bug 报，只会被当成"这功能就这德性"。
//
// 端点必须精确：x<=0 → 0、x>=1 → 1（连 `std::clamp` 都省了，直接比）。
// 否则"淡入时长 0 就是硬切"这条语义会退化成 1e-7 的软切。
float smoothFade(float x);

// ---- P3（2026-11-12）：并行采样前的静止 TRS 预热 -----------------------
//
// `assets::Skeleton::Joint` 的 `restT/restR/restS` 是 `mutable` 懒填充，
// 由 `Pose::setRest` 在**第一次采样**时写。`Skeleton.h` 那句「引擎目前
// 单线程渲染，没有并发采样同一具骨架的路径」正是它成立的唯一前提。
// 多个 worker 第一次同时采样同一具骨架时，会并发写同一块
// `restTRSReady` / `restR` —— 数据竞争，且症状是偶发的姿势跳变，
// 不是稳定可复现的错值。
//
// 解法不是在 `setRest` 里加锁（每根骨一次原子操作，等于把并行的收益
// 全交出去），而是**在启动 worker 之前、在主线程预热一次**：
// 预热走的就是 `Pose::setRest` 本身，与运行时用同一份
// `decomposeTRS()` 浮点路径，因此第一帧与第 N 帧逐位相同。
// 预热之后 `setRest` 只剩下拷贝，整个采样路径对骨架只读。
//
// ⚠ 调用契约：`AnimParallelBatch::sample()` 内部会自动对批次里出现的
//   每个唯一骨架调一次；手动并行采样前也必须先调它。
// ⚠ `restLocal` 一旦被就地修改（RigEdit 之外的路径），必须重新预热。
void prepareSkeletonRestCache(const assets::Skeleton& skel);

} // namespace animation
