// ============================================================
// animation/AnimSwitch.cpp —— 脚本 `playAnim` 的引擎侧实现（P0-5）
//
// 逐字搬自 `runtime/RuntimeApp.cpp` 的 `switchAnimClip`（C6），只把日志前缀
// 换成 `logTag`。运行时传 "RUNTIME"，所以既有的 `RUNTIME-SWITCH-ANIM`
// 锚点与 `tools/verify_director_api.py` 的判据**逐字不变**。
// ============================================================

#include "animation/AnimSwitch.h"

#include "assets/Model.h"
#include "core/Logger.h"
#include "ecs/Components.h"
#include "scene/Scene.h"

namespace animation {

bool playAnimOnEntity(scene::Scene& scene, ecs::Entity e, const std::string& clip,
                      const char* logTag) {
    const char* tag = (logTag && logTag[0]) ? logTag : "HOST";
    ecs::World& w = scene.world();
    auto* sk = w.get<ecs::SkinnedMeshComponent>(e);
    auto* an = w.get<ecs::AnimatorComponent>(e);
    // ⚠ 三种失败必须分开报（见头文件）。
    if (!sk || !an) {
        VK_LOG_WARN("%s-SWITCH-ANIM-MISS entity=%u clip=%s "
                    "reason=no-animator (needs SkinnedMesh + Animator)",
                    tag, static_cast<unsigned>(e.id), clip.c_str());
        return false;
    }
    if (!sk->model || !sk->model->skeleton) {
        VK_LOG_WARN("%s-SWITCH-ANIM-MISS entity=%u clip=%s reason=no-skeleton",
                    tag, static_cast<unsigned>(e.id), clip.c_str());
        return false;
    }
    if (clip.empty()) {
        VK_LOG_WARN("%s-SWITCH-ANIM-MISS entity=%u clip=<empty> reason=empty-clip",
                    tag, static_cast<unsigned>(e.id));
        return false;
    }

    const assets::Skeleton& skel = *sk->model->skeleton;
    // 骨架里没有这段 clip 就不切 —— 切了会让采样回落到 rest pose（T-pose），
    // 而"角色突然摆成 T 字"看起来像渲染 bug，实际是名字拼错了。
    if (!skel.findClip(clip)) {
        std::string avail;
        for (const auto& c : skel.clips) {
            if (!avail.empty()) avail += "|";
            avail += c.name;
        }
        VK_LOG_WARN("%s-SWITCH-ANIM-MISS entity=%u clip=%s "
                    "reason=no-such-clip available=[%s]",
                    tag, static_cast<unsigned>(e.id), clip.c_str(), avail.c_str());
        return false;
    }

    if (!sk->clipName.empty() && sk->clipName != clip) {
        sk->fadeFromClip = sk->clipName;
        sk->fadeFromTime = sk->time;
        sk->fadeDur = 0.2f;
        sk->fadeT = 0.0f;
    }
    const std::string from = sk->clipName;
    sk->clipName = clip;
    sk->time = 0.0f;
    sk->playing = true;

    an->defaultClip = clip;
    // 标成"已经补过"：否则下一次 AnimatorSystem 会拿 defaultClip 再覆盖一遍
    // （值相同、无害，但会在切到别的 clip 后又把它改回去）。
    an->appliedDefaultClip = true;
    an->time = 0.0f;
    an->playing = true;

    // 锚点：**这一行是"脚本说切、宿主真切了"的唯一直接证据**。
    // 没有它，端到端只能看到 `ANIM-FADE`（那是采样层的反应，切错对象时
    // 一样可能出现）—— 而 `playAnim` 最典型的失败模式正是"改了个没人读
    // 的字段，日志全绿、画面不动"。
    VK_LOG_INFO("%s-SWITCH-ANIM entity=%u from=[%s] to=%s", tag,
                static_cast<unsigned>(e.id), from.c_str(), clip.c_str());
    return true;
}

} // namespace animation
