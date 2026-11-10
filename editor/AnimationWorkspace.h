#pragma once
// ============================================================
// editor/AnimationWorkspace —— 底部动画坞的共享作者态（P0，2026-11-10）
//
// ------------------------------------------------------------
// 它补的是哪一段
// ------------------------------------------------------------
// `AnimationDock` 把六张面板搬到了同一条通栏里，但**只搬了布局**：
//   · CharacterWindow::m_edit        = Pose Mode 的权威副本
//   · DopeSheetWindow                = 绑定形态下持 `m_edit` 的指针（已共用）
//   · BoneCurvePanel::m_clip         = 自己从 `.anim.json` 读**另一份**副本
//     （EditorApp.h:695 原话："一个文件一个写者，靠磁盘时间戳避免互相覆盖"）
// 于是"在曲线里改一个手柄，摄影表要等存盘+重载才看得到"，而坞看起来明明
// 是同一个工作台。
//
// 本结构让三张**数据面板**共用同一份 `EditClip`：
//   CharacterWindow::m_edit 是唯一拥有者，DopeSheet 与 BoneCurve 只持指针。
// 另外三张（相机曲线 / NLA / 时间轴 / 运镜）本来就不持有 EditClip，
// 它们与工作台共享的是 `EditorContext::animTime()` 这条时间轴 —— 由坞的
// 标尺统一驱动，不需要再塞一个 clip 指针。
//
// ------------------------------------------------------------
// 三条设计约定
// ------------------------------------------------------------
// ① **绑定是条件性的**：只有 Pose Mode 开着时 `clip` 才非空。关闭时
//    CharacterWindow 把指针清空，BoneCurve 自动回到独立模式 —— 这样
//    `verify_bone_curves.py`（不开 Pose Mode）走的是 P0 之前逐位相同的
//    老路径，全量回归不受影响。
//
// ② **revision 单向递增**：任何面板改完数据都 `touch()`，宿主每帧比较
//    自己记住的 revision，变了就 `revalidateEdit()` 重新解析轨道。不做
//    "每帧全量拷贝 clip" —— 那会让"谁改了谁没改"变成猜谜。
//
// ③ **一个写盘出口**：坞的状态条上只有一次 Save，写的是 `path`，成功后
//    清 `dirty`。面板各自也能存（老验收脚本要用），但写的是同一份数据、
//    同一个路径，不再有"两个写者"问题。
//
// ⚠ 本文件不 include <imgui.h>：AnimationDock.h 刻意避开 imgui 依赖，
//   拖进来会让每个认识 EditorApp 的编译单元多一份 imgui。
// ============================================================

#include <cstdint>
#include <string>

namespace animation { struct EditClip; }
namespace assets { struct Skeleton; }

namespace editor {

struct AnimationWorkspace {
    // 唯一权威副本。非空 = 绑定态（Pose Mode 开着）。
    animation::EditClip* clip = nullptr;
    const assets::Skeleton* skel = nullptr;
    // 共享播放头（CharacterWindow::m_animTime）。坞的标尺与三张面板
    // 最终都读这一份时间，不再各自维护一条"当前第几秒"。
    float* head = nullptr;

    // 这份 clip 落盘的位置（相对资产根）。空 = 还没存过，状态条会提示。
    std::string path;
    // 显示用的来源名（"Pose Mode" / clip 名 / 文件名）。
    std::string source;

    uint64_t revision = 0;   // 单向递增，只增不减
    bool dirty = false;

    bool bound() const { return clip != nullptr; }
    void touch() {
        ++revision;
        dirty = true;
    }
    // Pose Mode 关闭：解绑但**不**重置 revision，宿主下次绑定时仍能
    // 靠 revision 差判断"解绑期间有没有人改过"。
    void unbind() {
        clip = nullptr;
        skel = nullptr;
        head = nullptr;
        source.clear();
    }
};

} // namespace editor
