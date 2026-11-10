// animation/RetargetSource.cpp —— 运行时 UE 源包读取与重定向采样。
// 公式在 assetio/RetargetMath.cpp，离线烘焙调的是同一份 `retargetFrame`。

#include "animation/RetargetSource.h"

#include "assets/Skeleton.h"
#include "core/Logger.h"

#define GLM_ENABLE_EXPERIMENTAL
#include <glm/gtx/matrix_decompose.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <fstream>

namespace animation {

namespace {

// 四元数轨道采样器：线性时间轴 + 最短弧 slerp。
// 与 `Ingest.cpp` 里的 `RotTrack::at` 逐字符一致 —— 两份插值器漂移的话，
// 运行时重定向出来的姿势会和离线烘焙的差几度，且只在中间帧出现。
struct QuatTrack {
    std::vector<float> times;
    std::vector<glm::quat> quats;
    bool step = false;

    bool empty() const { return times.empty(); }
    glm::quat at(float t) const {
        const std::size_t n = times.size();
        if (n == 0) return glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
        if (t <= times.front()) return quats.front();
        if (t >= times.back() || n == 1) return quats.back();
        std::size_t lo = 0, hi = n - 1;
        while (lo + 1 < hi) {
            const std::size_t mid = (lo + hi) / 2;
            if (times[mid] <= t) lo = mid; else hi = mid;
        }
        if (step) return quats[lo];
        const float span = times[hi] - times[lo];
        const float f = (span > 0.0f) ? (t - times[lo]) / span : 0.0f;
        glm::quat b = quats[hi];
        if (glm::dot(quats[lo], b) < 0.0f)
            b = glm::quat(-b.w, -b.x, -b.y, -b.z);
        return glm::normalize(glm::slerp(quats[lo], b, f));
    }
};

struct Vec3Track {
    std::vector<float> times;
    std::vector<glm::vec3> vals;
    bool step = false;

    bool empty() const { return times.empty(); }
    glm::vec3 at(float t) const {
        const std::size_t n = times.size();
        if (n == 0) return glm::vec3(0.0f);
        if (t <= times.front()) return vals.front();
        if (t >= times.back() || n == 1) return vals.back();
        std::size_t lo = 0, hi = n - 1;
        while (lo + 1 < hi) {
            const std::size_t mid = (lo + hi) / 2;
            if (times[mid] <= t) lo = mid; else hi = mid;
        }
        if (step) return vals[lo];
        const float span = times[hi] - times[lo];
        const float f = (span > 0.0f) ? (t - times[lo]) / span : 0.0f;
        return vals[lo] * (1.0f - f) + vals[hi] * f;
    }
};

struct SrcBone {
    std::string name;
    int parent = -1;
    glm::quat restR{1.0f, 0.0f, 0.0f, 0.0f};
    glm::vec3 restT{0.0f};
};

struct SrcClip {
    std::string name;
    float duration = 0.0f;
    std::vector<QuatTrack> rot;              // 长度 = 源骨数
    std::vector<Vec3Track> trans;            // 长度 = 源骨数（只 root/pelvis 有）
};

std::string lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return s;
}

} // namespace

struct RetargetSource::Impl {
    std::vector<SrcBone> bones;
    std::map<std::string, int> byName;       // 精确骨名 → 源下标
    std::vector<SrcClip> clips;
    std::map<std::string, int> clipByName;
    glm::quat bridge = assetio::yUpToZUpBridge();
};

RetargetSource::RetargetSource() = default;
RetargetSource::~RetargetSource() = default;

bool RetargetSource::load(const std::string& path, std::string& err) {
    ok_ = false;
    path_ = path;
    error_.clear();
    impl_ = std::make_unique<Impl>();

    std::ifstream f(path, std::ios::binary);
    if (!f) {
        err = error_ = "文件不存在或不可读: " + path;
        return false;
    }
    nlohmann::json pkg;
    try {
        f >> pkg;
    } catch (const std::exception& e) {
        err = error_ = std::string("JSON 解析失败: ") + e.what();
        return false;
    }
    if (!pkg.is_object() || !pkg.contains("restPose") ||
        !pkg["restPose"].is_array()) {
        err = error_ = "缺少 restPose 数组";
        return false;
    }

    // ---- restPose：父是骨名，先收名字再统一转下标 ----
    std::vector<std::string> parentNames;
    for (const auto& e : pkg["restPose"]) {
        if (!e.is_object() || !e.contains("name") || !e.contains("r")) {
            err = error_ = "restPose 条目缺 name / r";
            return false;
        }
        SrcBone b;
        b.name = e["name"].get<std::string>();
        const auto& q = e["r"];
        if (q.size() >= 4)
            b.restR = glm::quat(static_cast<float>(q[3].get<double>()),
                                static_cast<float>(q[0].get<double>()),
                                static_cast<float>(q[1].get<double>()),
                                static_cast<float>(q[2].get<double>()));
        if (e.contains("t") && e["t"].is_array() && e["t"].size() >= 3)
            b.restT = glm::vec3(static_cast<float>(e["t"][0].get<double>()),
                                static_cast<float>(e["t"][1].get<double>()),
                                static_cast<float>(e["t"][2].get<double>()));
        parentNames.push_back(e.contains("parent") && e["parent"].is_string()
                                  ? e["parent"].get<std::string>()
                                  : std::string());
        impl_->byName[b.name] = static_cast<int>(impl_->bones.size());
        impl_->bones.push_back(std::move(b));
    }
    for (std::size_t i = 0; i < impl_->bones.size(); ++i) {
        auto it = impl_->byName.find(parentNames[i]);
        impl_->bones[i].parent = (parentNames[i].empty() ||
                                  it == impl_->byName.end())
                                     ? -1 : it->second;
    }

    // ---- clips：只保留 R 与 root/pelvis 的 T，S 全丢 ----
    const auto& jclips = pkg.value("clips", nlohmann::json::array());
    for (const auto& jc : jclips) {
        SrcClip c;
        c.name = jc.value("name", std::string());
        c.duration = jc.value("duration", 0.0f);
        c.rot.resize(impl_->bones.size());
        c.trans.resize(impl_->bones.size());
        for (const auto& jt : jc.value("tracks", nlohmann::json::array())) {
            const int pathId = jt.value("path", -1);
            if (pathId == 2) continue;   // S：三条铁律第 3 条
            const std::string bone = jt.value("joint", std::string());
            auto it = impl_->byName.find(bone);
            if (it == impl_->byName.end()) continue;
            const std::size_t bi = static_cast<std::size_t>(it->second);
            std::vector<float> times;
            for (const auto& t : jt.value("times", nlohmann::json::array()))
                times.push_back(t.get<float>());
            const auto& vals = jt.value("values", nlohmann::json::array());
            if (pathId == 1) {
                QuatTrack& tr = c.rot[bi];
                tr.times = times;
                tr.step = jt.value("step", false);
                for (std::size_t i = 0; i + 4 <= vals.size(); i += 4)
                    tr.quats.push_back(glm::quat(
                        static_cast<float>(vals[i + 3].get<double>()),
                        static_cast<float>(vals[i + 0].get<double>()),
                        static_cast<float>(vals[i + 1].get<double>()),
                        static_cast<float>(vals[i + 2].get<double>())));
                if (tr.quats.size() != tr.times.size()) {
                    err = error_ = c.name + "/" + bone +
                                   " R 轨道帧数与时间戳不一致";
                    return false;
                }
                ++stats_.keys;
                ++stats_.tracks;
            } else if (pathId == 0) {
                const std::string low = lower(bone);
                if (low != "root" && low != "pelvis") continue;
                Vec3Track& tr = c.trans[bi];
                tr.times = times;
                tr.step = jt.value("step", false);
                for (std::size_t i = 0; i + 3 <= vals.size(); i += 3)
                    tr.vals.push_back(glm::vec3(
                        static_cast<float>(vals[i].get<double>()),
                        static_cast<float>(vals[i + 1].get<double>()),
                        static_cast<float>(vals[i + 2].get<double>())));
                ++stats_.keys;
                ++stats_.tracks;
            }
        }
        impl_->clipByName[c.name] = static_cast<int>(impl_->clips.size());
        impl_->clips.push_back(std::move(c));
    }

    stats_.bones = static_cast<int>(impl_->bones.size());
    stats_.clips = static_cast<int>(impl_->clips.size());
    stats_.sourceHeight = pkg.value("sourceHeight", 1.8054f);
    ok_ = true;
    err.clear();
    VK_LOG_INFO("RETARGET-SRC path=%s ok=1 bones=%d clips=%d tracks=%d "
                "height=%.4f", path.c_str(), stats_.bones, stats_.clips,
                stats_.tracks, static_cast<double>(stats_.sourceHeight));
    return true;
}

bool RetargetSource::hasClip(const std::string& name) const {
    return ok_ && impl_ && impl_->clipByName.count(name) > 0;
}

float RetargetSource::clipDuration(const std::string& name) const {
    if (!ok_ || !impl_) return 0.0f;
    auto it = impl_->clipByName.find(name);
    return it == impl_->clipByName.end()
               ? 0.0f : impl_->clips[static_cast<std::size_t>(it->second)].duration;
}

std::vector<std::string> RetargetSource::clipNames() const {
    std::vector<std::string> out;
    if (!ok_ || !impl_) return out;
    for (const auto& c : impl_->clips) out.push_back(c.name);
    return out;
}

bool RetargetSource::sample(const std::string& clip, float time,
                            const assets::Skeleton& skel, const BoneMap& bm,
                            const RetargetProfile& rp, Pose& out,
                            std::string* err) const {
    if (!ok_ || !impl_) {
        if (err) *err = error_.empty() ? "源包未加载" : error_;
        return false;
    }
    auto cit = impl_->clipByName.find(clip);
    if (cit == impl_->clipByName.end()) {
        if (err) *err = "源包里没有 clip: " + clip;
        return false;
    }
    const SrcClip& c = impl_->clips[static_cast<std::size_t>(cit->second)];
    const std::size_t nt = static_cast<std::size_t>(skel.jointCount());
    if (nt == 0) {
        if (err) *err = "目标骨架没有骨骼";
        return false;
    }
    const float t = std::max(0.0f, time);

    // ---- 目标骨 → 源骨：先精确同名，再按 BoneMap 槽位回退 ----
    // 精确同名覆盖 UE 名骨架（Manny / rerig 的 UE 骨名）；槽位回退覆盖
    // 换过骨名的骨架（Mixamo / 3ds Max Biped）。这正是 BoneMap 的价值。
    std::vector<int> toSrc(nt, -1);
    for (std::size_t i = 0; i < nt; ++i) {
        auto it = impl_->byName.find(skel.joints[i].name);
        if (it != impl_->byName.end()) {
            toSrc[i] = it->second;
            continue;
        }
        for (int s = 0; s < kBoneSlotCount; ++s) {
            if (bm.resolved[s] != static_cast<int>(i)) continue;
            const std::string canon =
                SkeletonProfile::mannequin().canonical[s];
            auto jt = impl_->byName.find(canon);
            if (jt != impl_->byName.end()) { toSrc[i] = jt->second; break; }
        }
    }

    // ---- 构造帧描述 ----
    assetio::RetargetFrame frame;
    frame.srcParent.reserve(impl_->bones.size());
    frame.srcRestLocal.reserve(impl_->bones.size());
    frame.srcLocal.reserve(impl_->bones.size());
    for (std::size_t i = 0; i < impl_->bones.size(); ++i) {
        frame.srcParent.push_back(impl_->bones[i].parent);
        frame.srcRestLocal.push_back(impl_->bones[i].restR);
        frame.srcLocal.push_back(c.rot[i].empty()
                                     ? impl_->bones[i].restR
                                     : c.rot[i].at(t));
    }
    frame.dstParent.reserve(nt);
    frame.dstRestLocal.reserve(nt);
    for (std::size_t i = 0; i < nt; ++i) {
        frame.dstParent.push_back(skel.joints[i].parent);
        frame.dstRestLocal.push_back(
            glm::quat_cast(glm::mat3(skel.joints[i].restLocal)));
    }
    frame.dstToSrc = toSrc;
    frame.dstStabilizer.assign(nt, 0);
    for (const std::string& p : bm.propBones) {
        const int j = skel.findJoint(p);
        if (j >= 0 && j < static_cast<int>(nt))
            frame.dstStabilizer[static_cast<std::size_t>(j)] = 1;
    }
    // bridge 角度可配：默认 +90°X，与离线烘焙的 `qC` 一致。
    frame.bridge = (std::fabs(rp.bridgeDeg - 90.0f) < 1.0e-3f)
                       ? assetio::yUpToZUpBridge()
                       : glm::angleAxis(glm::radians(rp.bridgeDeg),
                                        glm::vec3(1.0f, 0.0f, 0.0f));

    const assetio::RetargetResult res = assetio::retargetFrame(frame);

    // ---- 写进 Pose：先 rest，再覆盖重定向过的骨 ----
    out.setRest(skel);
    for (std::size_t i = 0; i < nt; ++i) {
        if (res.valid[i])
            out.rotation[i] = res.local[i];
    }

    // ---- T：只保留 root / pelvis，按身高比缩放 ----
    if (rp.keepRootTranslation) {
        for (std::size_t i = 0; i < nt; ++i) {
            const std::string low = lower(skel.joints[i].name);
            if (low != "root" && low != "pelvis") continue;
            const int u = toSrc[i];
            if (u < 0 || static_cast<std::size_t>(u) >= c.trans.size() ||
                c.trans[static_cast<std::size_t>(u)].empty())
                continue;
            const glm::vec3 trackT =
                c.trans[static_cast<std::size_t>(u)].at(t);
            const glm::vec3 srcRestT = impl_->bones[static_cast<std::size_t>(u)].restT;
            const glm::vec3 dstRestT = glm::vec3(skel.joints[i].restLocal[3]);
            out.translation[i] = assetio::retargetTranslation(
                trackT, srcRestT, dstRestT, rp.heightScale, frame.bridge);
        }
    }
    return true;
}

} // namespace animation
