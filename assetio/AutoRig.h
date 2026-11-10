#pragma once
// ============================================================
// assetio/AutoRig —— 静态人形网格 → 骨架 + 蒙皮权重（**一键自动绑骨**）
//
// 目标（对标 UE5 的 Auto-Rig 流程：`IK Rig` + `SK_Mannequin` 共享骨架）：
// 给一个**没有骨骼**的人形网格，自动生成一副 UE5 Mannequin 骨架与权重，
// 让"下载一个 FBX 就能当角色用"这件事不再需要 Blender + 手刷权重。
//
// ------------------------------------------------------------
// 这是"够用且可解释"的那一档，不是论文级的骨架提取
// ------------------------------------------------------------
// 学术界（Pinocchio / 网格收缩 + 内接球）能处理任意姿势与拓扑，代价是
// 重重叠叠的优化步骤 —— 出了问题没法解释，也没法在回归里断言。这里走的
// 是**量测 + 解剖比例表**这条线：
//
//   1) 量：世界 AABB 给身高 H、臂展；水平两轴里更长的那个是**手臂轴**
//      （T/A-pose 都成立）；脚部的质心相对身体质心的偏移方向是**朝向**
//      —— 脚趾一定朝前，这一条比"猜 +Y"可靠。
//   2) 定位：先按人体解剖比例表给每个关节一个初值，再用**沿高度切薄层
//      的顶点质心**把它拉到网格实际的位置上。于是 2.05 m 的壮汉和
//      1.55 m 的少女得到的是各自的骨架，而不是同一副被整体缩放的骨架。
//   3) 蒙皮：顶点到**骨段**（父关节→本关节的线段）的距离反比，
//      4 次幂衰减 + 左右分区闸门 + 取前 4 个归一化。
//      闸门是必须的：没有它，垂在手边的左手会抢走右腿的权重（T-pose 下
//      两手的球面距离很小），表现为"抬手时大腿跟着动"。
//   4) 出骨：`restLocal` **只有平移**（旋转全为单位阵），
//      `invBind = 反世界矩阵`。纯平移层级是刻意的 —— 程序化动画
//      （ProcAnim）只需要"绕某轴转多少度"，不必反解欧拉角，也就不会
//      出现"旋转顺序和导出器不一致导致姿势歪掉"这类经典事故。
//
// ------------------------------------------------------------
// 空间约定（这是最容易搞错的一步）
// ------------------------------------------------------------
// 引擎世界 = 米、右手系、**Z 轴朝上**。自动绑骨前会把每个子网格的
// `transform` **烘进顶点**（并把 transform 置为单位阵），于是：
//   顶点坐标 == 模型世界坐标 == 骨架所在的空间
// 这样 `jointMat = invMeshNode · world(joint) · invBind` 里
// `invMeshNode = I`，静止时 jointMat = I，与 FBX/glTF 路径同一条公式。
// 不烘的话，带非单位变换的子网格会"骨骼一套空间、顶点另一套空间"，
// 症状是姿势对但整体偏移一个平移量，极难查。
//
// ------------------------------------------------------------
// 命名：直接用 UE5 Mannequin 那套
// ------------------------------------------------------------
// 关节名 = `SK_Mannequin.uasset` 里的骨名（`pelvis` / `spine_01..03` /
// `clavicle_l` … `ball_r`，共 23 根 + 一根辅助骨 `head_top`）。
// 这样 `--autorig` 的产物**本身**就是 Mannequin 骨架，装进引擎不用改名；
// 换成别家的命名（`Hips` / `LeftUpLeg`），每次装配都得整体重定向一次，
// 而且一旦某根没对上，症状是"姿势歪一格"，从日志里根本看不出是命名问题。
// **左右按解剖学定**：`left = normalize(cross(up, forward))`，
// 不靠 +X 或 -X 的约定 —— 不同导出器朝 +Y / -Y 的都有。
// ============================================================

#include "assetio/SourceModel.h"

#include <string>
#include <vector>

namespace assetio {

struct AutoRigOptions {
    // 先把子网格变换烘进顶点（见文件头的"空间约定"）。默认开。
    // 关掉只在"调用方自己已经烘过"时有意义。
    bool bakeTransforms = true;

    // 每个顶点最多几根骨影响（渲染管线固定 4 槽，改这个要一起改 shader）
    int maxInfluences = 4;

    // 距离反比的指数。4 足够"近的骨头压倒性占优"，2 会糊成一片。
    float weightFalloff = 4.0f;

    // 已有骨架时是否覆盖。默认 false（保护厂商绑定）。
    bool overwriteExisting = false;

    // UE 动画包路径（ue_clips.json）。非空时读包里的 restPose + Armature，
    // 生成的骨架 **rest 旋转逐骨照抄 UE Mannequin**（根骨复合 up 轴修正
    // 前缀）—— 这样 UE 包的 R 轨道（绝对局部旋转）直抄才语义正确。
    // 空串 / 读不到 → 回落"局部 X 沿骨方向"的自造约定（旧行为），
    // 该约定下 UE 包 R 轨道直抄是**错位**的，只适合不套 UE 动画的场景。
    std::string ueClipsPath;
};

struct AutoRigReport {
    // ---- 量测 ----
    float height = 0.0f;      // H：**主质量带**的 Z 向高度（米）——骨架比例的基准。
                              // 道具（举过头顶的伞、横展开的翅膀）不算进来：
                              // 拿全 AABB 当身高，Q 版角色会被撑成 3.4 m 的巨人骨架。
    float fullHeight = 0.0f;  // 全顶点 AABB 的 Z 向高度（含道具）。与 height 的差
                              // 就是"被排除的离群件"占了多少——回归里用它断言
                              // "伞被排除"而不是"模型本身就这么高"。
    float armSpan = 0.0f;     // 臂展（手臂轴上的跨度，主质量带内）
    int armAxis = 0;          // 0 = X，1 = Y
    int fwdAxis = 1;
    float fwdSign = 1.0f;     // 朝向 = fwdSign × 正 fwdAxis
    float halfSpan = 0.0f;    // 单侧臂长（中轴到指尖，主质量带内）

    // ---- 结果 ----
    int jointCount = 0;
    int vertices = 0;
    int measuredVerts = 0;    // 参与骨架量测的顶点数（主质量带内）
    int propSubmeshes = 0;    // 被识别为"道具"整网格绑定的子网格数
    int propsRelocated = 0;   // 长柄道具重定位到手（整组平移+改绑 hand_r）的子网格数
                              // （悬浮伞 → head_top / 手持武器 → hand 的那类）
    int verticesRigged = 0;   // 真正拿到 ≥1 根骨权重的顶点数
    float maxWeightError = 0.0f;  // 归一化残差的最大值（应 < 1e-4）
    float maxInfluences = 0.0f;   // 实际出现的最大影响数（≤ 4）

    // 关节位置（按 joints 顺序），给"和厂商骨架对比"用
    std::vector<std::string> jointNames;
    std::vector<glm::vec3> jointPositions;
};

// ------------------------------------------------------------
// 主质量带量测（导出，Ingest 的动画位移缩放也用它）
// ------------------------------------------------------------
// 沿轴 1D 密度扩展：128 bin 直方图，从最密 bin 向两侧走，遇到
// "连续 4 个密度 < 峰值 2%"的 bin 就停。人体本体是一团连续分布，
// 道具（悬浮伞 / 翅膀）与本体之间有一段真空隙 —— 在缝隙处截断，
// 得到的就是"角色本体"的范围。为什么必须这么做：Q 版角色（本体
// 1.56 m）举一把伞到 3.25 m，全 AABB 3.41 m 拿去当身高，自动绑骨
// 会造出 3.4 m 的骨架（脸绑到小腿），动画位移缩放会把每一步跨成
// 1.89 倍 —— 两种症状在日志里都与"正常"不可区分。
struct MassBand {
    float lo = 0.0f;
    float hi = 0.0f;
    int inside = 0;   // 带内的值个数
};

MassBand dominantBand(const std::vector<float>& vals, float vLo, float vHi);

// 对 model **就地**生成骨架与权重。
//   · 已有骨架且 `overwriteExisting=false` → 返回 false，error 说明原因；
//   · 找不到可用的人形量测（高度过小 / 顶点太少）→ 返回 false。
// 不抛异常：失败靠返回值 + error，与 importFbx 同一风格。
bool autoRigHumanoid(SourceModel& model, const AutoRigOptions& opt,
                     AutoRigReport* report, std::string* error);

} // namespace assetio
