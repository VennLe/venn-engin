#pragma once
// ============================================================
// editor/EngineP2SelfTest —— 成熟度审视 P2 的纯 CPU 自检聚合
// （与 EngineP1SelfTest 同一条链路：MYVK_P2_SELFTEST=1，无窗口、
//   无 GPU、不建 Vulkan。网络自检只在 127.0.0.1 上收发一个 UDP 包。）
// 结尾锚点：P2-TOTAL fail=%d modules=%d
// ============================================================

namespace editor {

int runEngineP2SelfTest();

}  // namespace editor
