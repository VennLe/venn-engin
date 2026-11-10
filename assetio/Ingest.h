#pragma once
// ============================================================
// assetio/Ingest —— 一键角色接入（`AssetC --ingest-character` 的核心）
//
// 目标（2026-11-07，用户需求原话）："从本地导入一个 FBX 人模型，做一套通用
// 的方案，支持一键智能自动绑定这个方案的骨骼，并生成对应的新方案的动画"，
// 且"支持既有原生骨骼、又没有任何骨骼的静态网格两种"。
//
// 一条命令里按模型形态自动分派：
//
//   自带骨骼 + 蒙皮权重（FAB/商城常态）
//       └→ retargetSourceToMannequin：重定向成 UE5 Mannequin 骨名。
//          机制与 engine/character 的装配路径**同一张骨表**
//          （`assetio/MannequinMap.h`，唯一一份）、同一条"下标不动"规则 ——
//          顶点权重与源动画轨道一个字节都不用改。
//
//   没有任何骨骼的静态网格
//       └→ AssetC 已有的 `--autorig`（assetio/AutoRig，解剖比例 + 段距离
//          权重，直接出 UE 骨名）。ingest 不重复实现，只是把"选哪条路"
//          的判断收进来。
//
//   两路都再走一次：
//       └→ adoptUeClips：把 UE 动画包（`assets/ue/mannequin/ue_clips.json`，
//          由 `tools/ue_export/clips_to_json.py` 从 UE 导出的 glb 提取）
//          按**骨名**合并进新模型的骨架 —— 于是 UE 的 20 段真 clip
//          （MM_Idle / MF_Unarmed_* / MM_Jump …）直接可播，状态机
//          `mannequin_unarmed.anim.json` 不用改一个字。
//
// ------------------------------------------------------------
// 跨比例播放的三条铁律（都是从数据里实测出来的，不是猜的）
// ------------------------------------------------------------
// UE 的 clip 是按 Manny 的比例（1.805 m）烘的。新模型比例不同时：
//   1) **旋转（R）跨比例有效** —— 关节角度是姿态语义，这正是骨架重定向
//      成立的前提。
//   2) **平移（T）是骨骼长度语义，绝对不能整条搬** —— 实测 UE 包里每根
//      骨都有 T 轨道且恒值（spine_01 T=(0.0247,0,0) 是骨长）。搬过来的话
//      新骨架的骨头会被拉成 UE 的长度，网格不跟着动 → 四肢变形。
//      所以：T 只保留 `pelvis`（骨盆的世界位置，含身高；随时间变化——
//      蹲/跳的位移都在这）和 `root`（恒 0，保留语义完整性），按
//      `heightScale = 新身高 / UE 身高` 缩放；**其余骨的 T 全部丢弃**，
//      让采样器用新骨架自己的 restLocal（`samplePose` 对没覆盖的分量
//      本来就是回落 rest —— 正好是这个语义）。
//   3) **缩放（S）直接丢** —— 实测 UE 包里 1780 条 S 轨道全部恒值 1。
// ============================================================

#include "SourceModel.h"
#include "MannequinMap.h"   // 骨表（report 里的 ueBones 语义依赖它）

#include <string>
#include <vector>

namespace assetio {

struct IngestReport {
    // ---- 骨架归一 ----
    enum class SkelAction : unsigned char {
        None = 0,           // 没动（无骨架且没开 autorig / 已经是 Mannequin）
        AutoRigged,         // 静态网格 → 自动绑骨（调用方执行，这里只记账）
        Retargeted,         // 原生骨架 → 重定向成 UE 骨名
        AlreadyMannequin,   // 35 根 UE 骨全在 → 跳过（幂等）
    };
    SkelAction skelAction = SkelAction::None;
    int sourceJoints = 0;       // 归一前的骨数
    int resultJoints = 0;       // 归一后的骨数（源骨 + 追加的 UE 骨）
    // 重定向指标（与 character::MannequinRetargetReport 同语义）
    int ueBones = 0;            // 35 根里真正出现的根数
    int copied = 0;             // 从源骨改名而来的
    int synthesized = 0;        // 追加合成的（Lerp/Follow/退化）
    int keptAux = 0;            // 源里 UE 没有的辅助骨（原样保留）
    int missing = 0;            // 源里找不到的 UE 骨（>0 = 源骨架缺料）
    std::vector<std::string> missingSources;

    // ---- UE 动画包合并 ----
    int pkgClips = 0;           // 包里的段数（应为 20）
    int adoptedClips = 0;       // 实际并入的段数
    int skippedClips = 0;       // 与模型已有 clip 重名被跳过的（源动画优先）
    int adoptedTracks = 0;      // 并入的轨道条数
    int droppedTracks = 0;      // 丢弃的轨道条数（S / 非根 T / 模型没有的骨）
    std::vector<std::string> missingTrackBones;   // 包引用但模型没有的骨（去重）

    // ---- 材质贴图（Unity 风格 Materials/*.json）----
    int materialsUpdated = 0;   // 接上了贴图的材质数
    int texturesCopied = 0;     // 拷进资产的贴图文件数

    // ---- 比例补偿 ----
    float modelHeight = 0.0f;   // 新模型**本体**身高（米，Z-up 主质量带；
                                // 全 AABB 会被举过头顶的道具撑爆）
    float ueHeight = 0.0f;      // 包里的 UE 基准身高（1.8054）
    float heightScale = 1.0f;   // = modelHeight / ueHeight（钳在 0.3..3）

    bool ok = false;
};

// 骨架归一：有原生骨架 → 重定向；35 根 UE 骨已全在 → 幂等跳过。
// （无骨架的静态网格走 AssetC 既有的 `--autorig`，不在这个函数里。）
bool retargetSourceToMannequin(SourceModel& m, IngestReport& rep);

// 合并 UE 动画包。`jsonPath` 一般是 `assets/ue/mannequin/ue_clips.json`
// （相对资产根或绝对路径都行）。
bool adoptUeClips(SourceModel& m, const std::string& jsonPath,
                  IngestReport& rep);

// 材质贴图接线（anime-girl 这类 UE/Unity 导出：FBX 里材质只有名字，贴图
// 引用住在旁边 `Materials/*.json` 的 `_MainTex` / `_LightTex` 槽里）。
//
//   fbxDir     = FBX 所在目录（往里找 Materials/ 与 Textures/）
//   assetRoot  = 资产根（贴图拷到 <assetRoot>/textures/characters/<stem>/，
//                材质写**相对资产根**的路径 —— 与 albedoPath 的落盘语义一致）
//
// 找不到 JSON / 槽位空的材质原样跳过（不报错 —— 有的材质本来就无贴图，
// 如 HairShadow）。拷贝失败（磁盘/权限）返回 false。
bool adoptMaterialTextures(SourceModel& m, const std::string& fbxDir,
                           const std::string& assetRoot, IngestReport& rep);

} // namespace assetio
