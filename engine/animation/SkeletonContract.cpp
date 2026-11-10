// animation/SkeletonContract.cpp —— P1 骨架契约层实现。
// 设计说明见头文件；JSON 解析用 nlohmann_json（VennEngine 已链）。

#include "animation/SkeletonContract.h"

#include "assets/Skeleton.h"
#include "assetio/MannequinMap.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <fstream>

namespace animation {

namespace {

std::string lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return s;
}

// 候选串按逗号切；空白去掉。`MannequinMap` 的 `from` 就是这个格式，
// BoneMap 资产里也用同一种写法，避免两套解析器。
std::vector<std::string> splitCandidates(const std::string& s) {
    std::vector<std::string> out;
    std::string cur;
    for (char c : s) {
        if (c == ',') {
            if (!cur.empty()) out.push_back(cur);
            cur.clear();
        } else if (!std::isspace(static_cast<unsigned char>(c))) {
            cur.push_back(c);
        }
    }
    if (!cur.empty()) out.push_back(cur);
    return out;
}

nlohmann::json loadJsonOrError(const std::string& path, std::string& err) {
    std::ifstream f(path, std::ios::binary);
    if (!f) {
        err = "文件不存在或不可读: " + path;
        return {};
    }
    try {
        nlohmann::json j;
        f >> j;
        return j;
    } catch (const std::exception& e) {
        err = std::string("JSON 解析失败: ") + e.what();
        return {};
    }
}

bool writeJson(const std::string& path, const nlohmann::json& j,
               std::string& err) {
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    if (!f) {
        err = "无法写入: " + path;
        return false;
    }
    f << j.dump(2) << '\n';
    return static_cast<bool>(f);
}

} // namespace

const char* boneSlotName(BoneSlot s) {
    static const char* kNames[kBoneSlotCount] = {
        "root", "pelvis", "spine", "chest", "neck", "head",
        "clavicle_l", "upperarm_l", "lowerarm_l", "hand_l",
        "clavicle_r", "upperarm_r", "lowerarm_r", "hand_r",
        "thigh_l", "calf_l", "foot_l",
        "thigh_r", "calf_r", "foot_r",
    };
    const int i = static_cast<int>(s);
    return (i >= 0 && i < kBoneSlotCount) ? kNames[i] : "?";
}

bool boneSlotFromName(const std::string& n, BoneSlot& out) {
    const std::string l = lower(n);
    for (int i = 0; i < kBoneSlotCount; ++i)
        if (l == boneSlotName(static_cast<BoneSlot>(i))) {
            out = static_cast<BoneSlot>(i);
            return true;
        }
    return false;
}

SkeletonProfile SkeletonProfile::mannequin() {
    SkeletonProfile p;
    p.name = "UE5_Mannequin";
    // 槽位 → UE 规范骨名。与 assetio/MannequinMap.cpp 的骨表同源；
    // spine/chest 取 UE 的 spine_01 / spine_03（中间骨不进契约）。
    static const char* kCanon[kBoneSlotCount] = {
        "root", "pelvis", "spine_01", "spine_03", "neck_01", "head",
        "clavicle_l", "upperarm_l", "lowerarm_l", "hand_l",
        "clavicle_r", "upperarm_r", "lowerarm_r", "hand_r",
        "thigh_l", "calf_l", "foot_l",
        "thigh_r", "calf_r", "foot_r",
    };
    for (int i = 0; i < kBoneSlotCount; ++i) p.canonical[i] = kCanon[i];
    return p;
}

BoneMap BoneMap::mannequin() {
    BoneMap bm;
    bm.name = "UE5_Mannequin";
    bm.profile = "UE5_Mannequin";
    // 从**唯一一份** 35 骨表派生候选名：UE 骨名 + `from` 里那份
    // 3ds Max Biped / Mixamo 候选串。这里不再抄第二份骨名表。
    const assetio::MannequinBoneDef* bones = assetio::mannequinBones();
    const int n = assetio::mannequinBoneCount();
    const SkeletonProfile prof = SkeletonProfile::mannequin();
    for (int s = 0; s < kBoneSlotCount; ++s) {
        auto& cands = bm.candidates[s];
        cands.push_back(prof.canonical[s]);
        for (int i = 0; i < n; ++i) {
            if (prof.canonical[s] != bones[i].name) continue;
            for (const std::string& c :
                 splitCandidates(bones[i].from ? bones[i].from : ""))
                if (std::find(cands.begin(), cands.end(), c) == cands.end())
                    cands.push_back(c);
            break;
        }
    }
    // 显式声明稳定道具骨 —— P0 的 `weapon_` 前缀硬编码由这里取代。
    bm.propBones = {"weapon_r", "weapon_l"};
    return bm;
}

BoneMapResolveReport resolveBoneMap(const assets::Skeleton& skel, BoneMap& bm,
                                    std::string* err) {
    BoneMapResolveReport rep;
    bm.resolved.fill(-1);
    for (int s = 0; s < kBoneSlotCount; ++s) {
        int hit = -1;
        for (const std::string& cand : bm.candidates[s]) {
            hit = skel.findJoint(cand);
            if (hit >= 0) break;
        }
        bm.resolved[s] = hit;
        if (hit >= 0) {
            ++rep.slotsHit;
        } else {
            ++rep.slotsMissing;
            rep.missingSlots.push_back(boneSlotName(static_cast<BoneSlot>(s)));
        }
    }
    for (const std::string& p : bm.propBones)
        if (skel.findJoint(p) >= 0) ++rep.propBonesHit;
    // 缺槽位不判失败：一具 24 骨 rerig 骨架本来就没有手指 / twist，
    // 契约只要求「有的部位能认出来」。全缺（0 命中）才是配错了。
    bm.resolvedOk = rep.slotsHit > 0;
    if (!bm.resolvedOk && err)
        *err = "BoneMap 未命中任何槽位（骨名与骨架完全不匹配）";
    return rep;
}

bool loadBoneMap(const std::string& path, BoneMap& out, std::string& err) {
    const nlohmann::json j = loadJsonOrError(path, err);
    if (j.is_null()) return false;
    if (!j.is_object()) { err = "根节点必须是对象"; return false; }
    const int ver = j.value("version", 0);
    if (ver != 1) { err = "不支持的 version（只支持 1）"; return false; }

    BoneMap bm;
    bm.name = j.value("name", std::string());
    bm.profile = j.value("profile", std::string("UE5_Mannequin"));
    if (j.contains("slots") && j["slots"].is_object()) {
        for (auto it = j["slots"].begin(); it != j["slots"].end(); ++it) {
            BoneSlot slot;
            if (!boneSlotFromName(it.key(), slot)) {
                err = "未知槽位: " + it.key();
                return false;
            }
            if (it.value().is_string()) {
                bm.candidates[static_cast<int>(slot)] =
                    splitCandidates(it.value().get<std::string>());
            } else if (it.value().is_array()) {
                for (const auto& v : it.value())
                    if (v.is_string())
                        bm.candidates[static_cast<int>(slot)].push_back(
                            v.get<std::string>());
            } else {
                err = "slots." + it.key() + " 必须是字符串或数组";
                return false;
            }
        }
    }
    if (j.contains("propBones") && j["propBones"].is_array())
        for (const auto& v : j["propBones"])
            if (v.is_string()) bm.propBones.push_back(v.get<std::string>());
    if (j.contains("attachments") && j["attachments"].is_array()) {
        for (const auto& a : j["attachments"]) {
            if (!a.is_object()) continue;
            BoneMap::AttachmentRule r;
            r.subMesh = a.value("subMesh", std::string());
            r.socket = a.value("socket", std::string());
            if (a.contains("offset") && a["offset"].is_array() &&
                a["offset"].size() >= 3)
                r.offset = glm::vec3(a["offset"][0].get<float>(),
                                     a["offset"][1].get<float>(),
                                     a["offset"][2].get<float>());
            bm.attachments.push_back(std::move(r));
        }
    }
    if (bm.name.empty()) { err = "缺少 name"; return false; }
    out = std::move(bm);
    err.clear();
    return true;
}

bool saveBoneMap(const std::string& path, const BoneMap& bm, std::string& err) {
    nlohmann::json j;
    j["version"] = 1;
    j["name"] = bm.name;
    j["profile"] = bm.profile;
    j["slots"] = nlohmann::json::object();
    for (int s = 0; s < kBoneSlotCount; ++s) {
        if (bm.candidates[s].empty()) continue;
        j["slots"][boneSlotName(static_cast<BoneSlot>(s))] = bm.candidates[s];
    }
    j["propBones"] = bm.propBones;
    j["attachments"] = nlohmann::json::array();
    for (const auto& a : bm.attachments) {
        nlohmann::json o;
        o["subMesh"] = a.subMesh;
        o["socket"] = a.socket;
        o["offset"] = {a.offset.x, a.offset.y, a.offset.z};
        j["attachments"].push_back(std::move(o));
    }
    return writeJson(path, j, err);
}

bool loadRetargetProfile(const std::string& path, RetargetProfile& out,
                         std::string& err) {
    const nlohmann::json j = loadJsonOrError(path, err);
    if (j.is_null()) return false;
    if (!j.is_object()) { err = "根节点必须是对象"; return false; }
    if (j.value("version", 0) != 1) {
        err = "不支持的 version（只支持 1）";
        return false;
    }
    RetargetProfile rp;
    rp.name = j.value("name", std::string());
    rp.sourcePackage = j.value("sourcePackage", std::string());
    rp.boneMapPath = j.value("boneMapPath", std::string());
    rp.heightScale = j.value("heightScale", 1.0f);
    rp.keepRootTranslation = j.value("keepRootTranslation", true);
    rp.dropScale = j.value("dropScale", true);
    rp.bridgeDeg = j.value("bridgeDeg", 90.0f);
    if (rp.sourcePackage.empty()) {
        err = "缺少 sourcePackage";
        return false;
    }
    out = std::move(rp);
    err.clear();
    return true;
}

bool saveRetargetProfile(const std::string& path, const RetargetProfile& rp,
                         std::string& err) {
    nlohmann::json j;
    j["version"] = 1;
    j["name"] = rp.name;
    j["sourcePackage"] = rp.sourcePackage;
    j["boneMapPath"] = rp.boneMapPath;
    j["heightScale"] = rp.heightScale;
    j["keepRootTranslation"] = rp.keepRootTranslation;
    j["dropScale"] = rp.dropScale;
    j["bridgeDeg"] = rp.bridgeDeg;
    return writeJson(path, j, err);
}

} // namespace animation
