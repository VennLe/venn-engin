#include "assetio/MannequinMap.h"

namespace assetio {

namespace {

// ------------------------------------------------------------
// UE5 Mannequin 骨骼表（35 根）
//
// 骨名来自 `SK_Mannequin.uasset` 的可读串（不是凭记忆）。`parent` 是**表内
// 下标**，不是存储下标 —— 存储顺序由重定向决定（"下标不动"机制）。
//
// 三组"合成骨"：
//   · spine_04 / spine_05 —— 插在 spine_03 与 neck_01 之间的过渡骨。
//     Mixamo 只有 3 节脊柱，UE 有 5 节；放在原骨链的直线上，所以**世界
//     变换不变**，只是多了两个能单独旋转的关节。
//   · neck_02 —— 同理，插在 neck_01 与 head 之间。
//   · ik_* / weapon_* —— UE 的**非形变骨**（bDeform=false）：IK 目标与挂点，
//     不参与蒙皮，位置与 foot_* / hand_* 重合。
// ------------------------------------------------------------
const MannequinBoneDef kBones[] = {
    // name          parent  origin                        from                                 to            t      follow deform
    {"root",         -1, MannequinOrigin::AtOrigin,       "",                                  "",           0.0f,  -1, false},
    {"pelvis",        0, MannequinOrigin::Copy,           "Hips,pelvis,Hip",                   "",           0.0f,  -1, true },
    {"spine_01",      1, MannequinOrigin::Copy,           "Spine,spine_01",                    "",           0.0f,  -1, true },
    {"spine_02",      2, MannequinOrigin::Copy,           "Spine1,spine_02",                   "",           0.0f,  -1, true },
    {"spine_03",      3, MannequinOrigin::Copy,           "Spine2,spine_03",                   "",           0.0f,  -1, true },
    {"spine_04",      4, MannequinOrigin::Lerp,           "Spine2,spine_03",                   "Neck,neck_01", 1.0f / 3.0f, -1, true },
    {"spine_05",      5, MannequinOrigin::Lerp,           "Spine2,spine_03",                   "Neck,neck_01", 2.0f / 3.0f, -1, true },
    {"neck_01",       6, MannequinOrigin::Copy,           "Neck,neck_01",                      "",           0.0f,  -1, true },
    {"neck_02",       7, MannequinOrigin::Lerp,           "Neck,neck_01",                      "Head,head",  0.5f,  -1, true },
    {"head",          8, MannequinOrigin::Copy,           "Head,head",                         "",           0.0f,  -1, true },

    {"clavicle_l",    6, MannequinOrigin::Copy,           "LeftShoulder,clavicle_l,shoulder.L,Bip001 L Clavicle", "",         0.0f,  -1, true },
    {"upperarm_l",   10, MannequinOrigin::Copy,           "LeftArm,upperarm_l,upper_arm.L,Bip001 L UpperArm",    "",           0.0f,  -1, true },
    {"lowerarm_l",   11, MannequinOrigin::Copy,           "LeftForeArm,lowerarm_l,forearm.L,Bip001 L Forearm",  "",           0.0f,  -1, true },
    {"hand_l",       12, MannequinOrigin::Copy,           "LeftHand,hand_l,hand.L,Bip001 L Hand",            "",           0.0f,  -1, true },
    {"clavicle_r",    6, MannequinOrigin::Copy,           "RightShoulder,clavicle_r,shoulder.R,Bip001 R Clavicle", "",       0.0f,  -1, true },
    {"upperarm_r",   14, MannequinOrigin::Copy,           "RightArm,upperarm_r,upper_arm.R,Bip001 R UpperArm",   "",           0.0f,  -1, true },
    {"lowerarm_r",   15, MannequinOrigin::Copy,           "RightForeArm,lowerarm_r,forearm.R,Bip001 R Forearm", "",           0.0f,  -1, true },
    {"hand_r",       16, MannequinOrigin::Copy,           "RightHand,hand_r,hand.R,Bip001 R Hand",           "",           0.0f,  -1, true },

    {"thigh_l",       1, MannequinOrigin::Copy,           "LeftUpLeg,thigh_l,thigh.L,Bip001 L Thigh",         "",           0.0f,  -1, true },
    {"calf_l",       18, MannequinOrigin::Copy,           "LeftLeg,calf_l,shin.L,Bip001 L Calf",             "",           0.0f,  -1, true },
    {"foot_l",       19, MannequinOrigin::Copy,           "LeftFoot,foot_l,Bip001 L Foot",                   "",           0.0f,  -1, true },
    {"ball_l",       20, MannequinOrigin::Copy,           "LeftToeBase,ball_l,toe.L,Bip001 L Toe0",          "",           0.0f,  -1, true },
    {"thigh_r",       1, MannequinOrigin::Copy,           "RightUpLeg,thigh_r,thigh.R,Bip001 R Thigh",        "",           0.0f,  -1, true },
    {"calf_r",       22, MannequinOrigin::Copy,           "RightLeg,calf_r,shin.R,Bip001 R Calf",            "",           0.0f,  -1, true },
    {"foot_r",       23, MannequinOrigin::Copy,           "RightFoot,foot_r,Bip001 R Foot",                  "",           0.0f,  -1, true },
    {"ball_r",       24, MannequinOrigin::Copy,           "RightToeBase,ball_r,toe.R,Bip001 R Toe0",         "",           0.0f,  -1, true },

    {"ik_foot_root",  0, MannequinOrigin::AtOrigin,       "",                                  "",           0.0f,  -1, false},
    {"ik_foot_l",    26, MannequinOrigin::Follow,         "",                                  "",           0.0f,  20, false},  // = foot_l
    {"ik_foot_r",    26, MannequinOrigin::Follow,         "",                                  "",           0.0f,  24, false},  // = foot_r
    {"ik_hand_root",  0, MannequinOrigin::AtOrigin,       "",                                  "",           0.0f,  -1, false},
    {"ik_hand_gun",  29, MannequinOrigin::Follow,         "",                                  "",           0.0f,  17, false},  // = hand_r
    {"ik_hand_l",    29, MannequinOrigin::Follow,         "",                                  "",           0.0f,  13, false},  // = hand_l
    {"ik_hand_r",    29, MannequinOrigin::Follow,         "",                                  "",           0.0f,  17, false},  // = hand_r
    {"weapon_l",     13, MannequinOrigin::Follow,         "",                                  "",           0.0f,  13, false},  // = hand_l
    {"weapon_r",     17, MannequinOrigin::Follow,         "",                                  "",           0.0f,  17, false},  // = hand_r
};

constexpr int kCount = static_cast<int>(sizeof(kBones) / sizeof(kBones[0]));

} // namespace

const MannequinBoneDef* mannequinBones() { return kBones; }

int mannequinBoneCount() { return kCount; }

int mannequinBoneIndex(const std::string& name) {
    for (int i = 0; i < kCount; ++i) {
        if (name == kBones[i].name) return i;
    }
    return -1;
}

bool mannequinBoneDeforms(int index) {
    if (index < 0 || index >= kCount) return false;
    return kBones[index].deform;
}

} // namespace assetio
