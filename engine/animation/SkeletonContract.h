#pragma once
// ============================================================
// animation/SkeletonContract —— P1 骨架契约层
//
// 取代什么（见 docs/animation_platform_blueprint.md §3.4）：
//   · `assetio/MannequinMap.h` 的 35 骨硬编码表 → 降级为「一份内置 Profile」
//   · `MannequinBoneDef.from` 的候选骨名串       → `BoneMap` 资产，可编辑
//   · `Ingest.h` 文件头的「跨比例三条铁律」      → `RetargetProfile` 参数
//   · `weapon_` 前缀硬编码的稳定道具骨          → `BoneMap::propBones`
//
// ------------------------------------------------------------
// 三条硬约束（P0 验证过的工程纪律，P1 照抄）
// ------------------------------------------------------------
// ① **opt-in**：`AnimatorComponent::boneMapPath` / `graphPath` 为空时，
//    `AnimatorSystem::tick` 连加载函数都不调，老场景求值逐位不变。
// ② **一份数学**：运行时 `Retarget` 节点与离线 `adoptUeClips` 都调
//    `assetio::retargetFrame`，不允许第二份公式。
// ③ **不迁移资产**：`.vmesh` 内嵌 clip / `.vskel` / `.anim.json` v1 全部
//    继续可读。契约是「额外的一层描述」，不是替换格式。
// ============================================================

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace assets {
struct Skeleton;
}

namespace animation {

// ---- 角色槽位：与具体骨名解耦 ----
// UE / Mixamo / 3ds Max Biped / VRM 的骨名各不相同，但只要能映射到同一组
// 槽位，一份动画就能在任意兼容骨架上播。槽位只覆盖「动画真正需要」的骨，
// 手指 / twist / 面部不进契约（它们由 BoneMap 的可选附加映射处理）。
enum class BoneSlot : std::uint8_t {
    Root = 0,
    Pelvis,
    Spine,
    Chest,
    Neck,
    Head,
    ClavicleL, UpperArmL, LowerArmL, HandL,
    ClavicleR, UpperArmR, LowerArmR, HandR,
    ThighL, CalfL, FootL,
    ThighR, CalfR, FootR,
    Count
};

constexpr int kBoneSlotCount = static_cast<int>(BoneSlot::Count);
const char* boneSlotName(BoneSlot s);
bool boneSlotFromName(const std::string& n, BoneSlot& out);

// ---- SkeletonProfile：一份「标准人形」的槽位定义 ----
// 运行时不靠它求值，它是给编辑器 / 接入向导看的「这套骨架应该有哪些部位」。
struct SkeletonProfile {
    std::string name;
    // 每个槽位在**该 Profile 内**的规范骨名（UE5 Mannequin 口径）。
    std::array<std::string, kBoneSlotCount> canonical{};

    static SkeletonProfile mannequin();
    const std::string& canonicalOf(BoneSlot s) const {
        return canonical[static_cast<int>(s)];
    }
};

// ---- BoneMap：源骨名 → 槽位 ----
// 一个 BoneMap 资产描述「怎样把任意来源的骨架认成这套 Profile」。
// 候选名按数组顺序匹配（精确 → 不分大小写 → 包含），与
// `assets::Skeleton::findJoint` 同语义，不另造一套匹配规则。
struct BoneMap {
    // 附件重定位规则（关闭 `character_ingest.md` 的「retarget 不搬几何」边界）。
    // 声明在 BoneMap 里而不是写死在 AutoRig / Ingest 的 C++ 中，接入向导
    // 与 AssetC 装配期读同一份文件。
    struct AttachmentRule {
        std::string subMesh;       // 目标子网格名（子串匹配，不分大小写）
        std::string socket;        // 挂到哪个骨名（解析后是 Skeleton::sockets 名）
        glm::vec3 offset{0.0f};    // 相对挂点的平移
    };

    std::string name;
    std::string profile = "UE5_Mannequin";
    std::array<std::vector<std::string>, kBoneSlotCount> candidates{};
    // 稳定道具骨：世界旋转恒定、平移跟手。P0 靠 `weapon_` 前缀硬编码，
    // P1 起由这里**显式声明**，换名字不用改 C++。
    std::vector<std::string> propBones;
    std::vector<AttachmentRule> attachments;

    // 解析结果（不落盘）：槽位 → 目标骨架 joint 下标，-1 = 这具骨架缺这个部位。
    std::array<int, kBoneSlotCount> resolved{};
    bool resolvedOk = false;

    BoneMap() { resolved.fill(-1); }

    static BoneMap mannequin();   // 从 assetio::MannequinMap 派生的内置模板
};

struct BoneMapResolveReport {
    int slotsHit = 0;
    int slotsMissing = 0;
    int propBonesHit = 0;
    std::vector<std::string> missingSlots;
};

// 把 BoneMap 的候选名解析到具体骨架上。纯函数式（只写 `bm.resolved`），
// 骨架变了由调用方重新调一次；不缓存、不读文件。
BoneMapResolveReport resolveBoneMap(const assets::Skeleton& skel, BoneMap& bm,
                                    std::string* err = nullptr);

// ---- RetargetProfile：跨比例播放策略 ----
struct RetargetProfile {
    std::string name;
    std::string sourcePackage;     // UE 动画包（`ue_clips.json`，含 restPose）
    std::string boneMapPath;       // 相对资产根或绝对
    float heightScale = 1.0f;      // 0 = 自动按骨架量测
    bool keepRootTranslation = true;   // 只保留 root / pelvis 的 T 增量
    bool dropScale = true;             // S 轨道全丢
    float bridgeDeg = 90.0f;           // 绕 X 的坐标桥接角（Y-up → Z-up）
};

// ---- JSON 资产 I/O ----
// 加载失败返回 false、`err` 写中文原因；**不崩、不静默**（与
// `AnimController` / `ClipEdit` 的加载纪律一致）。
bool loadBoneMap(const std::string& path, BoneMap& out, std::string& err);
bool saveBoneMap(const std::string& path, const BoneMap& bm, std::string& err);
bool loadRetargetProfile(const std::string& path, RetargetProfile& out,
                         std::string& err);
bool saveRetargetProfile(const std::string& path, const RetargetProfile& rp,
                         std::string& err);

} // namespace animation
