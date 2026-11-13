#pragma once
// ============================================================
// editor/EngineP3SelfTest —— 成熟度审视 P3 的纯 CPU 自检聚合
// （与 P1 / P2 同一条链路：MYVK_P3_SELFTEST=1，无窗口、无 GPU、
//   不建 Vulkan，在 EditorApp 构造之前 return。）
// 七个模块：ColorVolume / Stereo / SkinningLod / MotionMatching /
// LiveLink / AnimGraphCanvas / assetio::Reimport。
// 结尾锚点：P3-TOTAL fail=%d modules=%d
// ============================================================

namespace editor {

int runEngineP3SelfTest();

}  // namespace editor
