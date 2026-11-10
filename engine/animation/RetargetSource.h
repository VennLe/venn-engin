#pragma once
// ============================================================
// animation/RetargetSource —— 运行时「源动画包」读取与采样
//
// `assets/ue/mannequin/ue_clips.json`（9.6 MB，20 clip / 89 骨 restPose /
// 5340 条轨道）以前只有离线 `AssetC --ingest-character` 读。P1 让运行时
// 也能读它：**同一份 MM_Idle 不必为每个角色重烤**，换骨架只改 BoneMap。
//
// ------------------------------------------------------------
// 为什么单独一个类，而不是在图节点里就地解析
// ------------------------------------------------------------
// · 9.6 MB JSON 解析一次要几百毫秒，绝不能放在 `evaluate`（每帧每角色）。
//   `AnimatorSystem` 按「路径 + mtime」缓存一份 `RetargetSource`，只有文件
//   变了才重读（与 P0 的 `editClipFor` 同款）。
// · 轨道要按骨下标重排、按时间建索引，采样时 O(log n)。这层预处理与
//   「这一帧播哪段、播到几秒」无关，属于资产加载而不是求值。
// · 图节点只做纯数学：`RetargetSource::sample` 填 `RetargetFrame`，
//   `assetio::retargetFrame` 算结果。离线烘焙调的是同一个函数。
// ============================================================

#include "animation/Pose.h"
#include "animation/SkeletonContract.h"
#include "assetio/RetargetMath.h"

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <map>
#include <memory>
#include <string>
#include <vector>

namespace animation {

struct RetargetSourceStats {
    int bones = 0;
    int clips = 0;
    int tracks = 0;
    int keys = 0;
    float sourceHeight = 0.0f;
};

class RetargetSource {
public:
    // ⚠ 构造/析构都放 `.cpp`：成员 `unique_ptr<Impl>` 的 Impl 只在实现文件
    //    里完整。写成 `= default` 内联会让 `make_shared<RetargetSource>()`
    //    在调用方 TU 里实例化出对不完整类型的 sizeof —— 这是 pimpl 最
    //    常见的编译期坑，与功能无关但很容易反复踩。
    RetargetSource();
    ~RetargetSource();

    RetargetSource(const RetargetSource&) = delete;
    RetargetSource& operator=(const RetargetSource&) = delete;

    // 加载 UE 动画包。失败返回 false，`err` 写中文原因（不崩、不静默）。
    bool load(const std::string& path, std::string& err);
    bool valid() const { return ok_; }
    const std::string& error() const { return error_; }
    const std::string& path() const { return path_; }
    const RetargetSourceStats& stats() const { return stats_; }

    bool hasClip(const std::string& name) const;
    float clipDuration(const std::string& name) const;
    std::vector<std::string> clipNames() const;

    // 采样一帧：把 `clip` 在 `time` 处的姿势重定向到 `skel`，写进 `out`。
    //
    // `out` 会先被 setRest（没被源包覆盖的骨保持目标骨架自己的静止姿势），
    // 然后按 `rp` / `bm` 的策略覆盖 R 与（可选）root/pelvis 的 T。
    // 返回 false = clip 不存在 / 骨架不兼容 / 高度量不出来。
    bool sample(const std::string& clip, float time,
                const assets::Skeleton& skel, const BoneMap& bm,
                const RetargetProfile& rp, Pose& out,
                std::string* err = nullptr) const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
    bool ok_ = false;
    std::string path_;
    std::string error_;
    RetargetSourceStats stats_;
};

} // namespace animation
