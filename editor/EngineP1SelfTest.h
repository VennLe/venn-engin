#pragma once
// ============================================================
// editor/EngineP1SelfTest —— 成熟度审视 P1 的纯 CPU 自检聚合入口
//
// 用途：CTest / CI 一条命令跑完 P1 所有「不需要 GPU、不需要窗口」的
// 数值与状态机验证。各模块自己的 `run*SelfTest()` 仍是唯一实现，
// 本文件只负责按顺序调用 + 汇总，不复制任何判据。
//
// 触发：`MYVK_P1_SELFTEST=1 ./build/bin/Editor.exe`
// 输出：各模块 `*-CHECK` 行 + 末尾 `P1-TOTAL pass=N fail=0 modules=M`
// ============================================================

namespace editor {

int runEngineP1SelfTest();

} // namespace editor
