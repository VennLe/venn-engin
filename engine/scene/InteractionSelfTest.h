#pragma once
// ============================================================
// scene/InteractionSelfTest —— 交互桥层的**无窗口端到端**自检（P0-4）
//
// 为什么要有这一份（而不是只靠 GUI 验收脚本）
// ------------------------------------------------------------
// 纯函数层（`--selftest interaction` 的 V/D/C/R/T 五组）证明的是"规则与
// 几何算得对"，证明不了"桥层把世界接对了" —— 而桥层恰恰是错得最阴的地方：
// 占用表没规范化（门反复开关）、事件同步递归派发（死循环）、tween 写了
// 弧度却按度配置（门转 57.3 度）。
//
// 这一份**不开窗口、不建设备**：造一个内存 `scene::Scene`（一个角色 + 几扇
// 门），直接驱动 `InteractionRuntime::tick`。它验的是：
//   B1 初始在体积外 → 零事件
//   B2 进入体积 → Enter；没有 enter 规则时 `IA-NORULE` 必须计数（不能静默）
//   B3 按键 → Interact → 规则命中 → 状态 / 旗标 / tween 三件都发生
//   B4 tween 跑完 → 门的旋转**真的**到 -90°（度 ↔ 弧度换算的落点）
//   B5 离开体积 → Exit
//   B6 事件总线：emit 的事件**下一帧**才派发（不是当帧，也不是丢）
//   B7 autoTrigger 只在**进入**时触发一次（站在里面不刷屏）
//   B8 冷却：连续按键只触发一次
//   B9 关掉交互体 → 不产出事件，且占用表被清空
//   B10 存盘：`sceneToJson` 必须写出 `interactable` 块与当前状态
//
// ⚠ 读端（`sceneFromJson`）需要 AssetManager，留给 `tools/verify_interaction.py`
//   在编辑器里验（判据是 `SCENE-INTERACT … ok=1` 那一行）。
// ============================================================

namespace scene {

// 返回失败条数；通过条数写进 `passOut`。
int runInteractionBridgeSelfTest(int* passOut = nullptr);

} // namespace scene
