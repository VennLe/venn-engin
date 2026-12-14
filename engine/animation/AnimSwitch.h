#pragma once
// ============================================================
// animation/AnimSwitch —— 脚本 `playAnim(e, clip)` 的引擎侧实现
//
// P0-5（2026-12-14）：这段逻辑原来住在 `runtime/RuntimeApp.cpp` 的匿名
// namespace 里，只有运行时一个消费者。编辑器 Play 也要 `playAnim`，
// 而**抄一份**的代价是"两个宿主各改一份"—— 症状是"编辑器里切动画正常、
// 出包后不动"（或反过来），而且日志两边都干净。
//
// 所以提到引擎，两个宿主共用同一份。`logTag` 只影响日志前缀：
//   运行时传 "RUNTIME" → `RUNTIME-SWITCH-ANIM ...`（既有锚点逐字不变）；
//   编辑器传 "EDITOR"   → `EDITOR-SWITCH-ANIM ...`。
//
// ⚠ 三种失败必须分开报（没 Animator / 没骨架 / 没这段 clip）。合并成一句
//   的后果是：开发者拼错一个 clip 名，看到的提示是"has no Animator"，
//   于是去查组件挂没挂 —— 方向从一开始就是错的。可用 clip 列表直接打出来。
// ============================================================

#include "ecs/Entity.h"

#include <string>

namespace scene {
class Scene;
}

namespace animation {

// 换当前 clip。返回 false = 切不了（没 Animator / 没骨架 / 骨架里没有这段）。
//
// ⚠ 走 crossfade（0.2 s）而不是硬切：硬切在腿/手臂上是同一帧内的跳变。
bool playAnimOnEntity(scene::Scene& scene, ecs::Entity e, const std::string& clip,
                      const char* logTag);

} // namespace animation
