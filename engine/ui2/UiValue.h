#pragma once
// ============================================================
// ui2/UiValue —— 值控件的语义层（成熟度审视 P2 · 2026-11-12）
//
// ------------------------------------------------------------
// 它补的是什么洞
// ------------------------------------------------------------
// P2 审计：运行时 UI「list / scroll / slider / toggle 仍在待办；
// 无事件回调体系」。Scroll / Grid 容器在 P3-2 已交付；缺的是
// **取值控件** —— 现有控件都是「点一下触发动作」，没有「持续取
// 一个值」的控件（音量条、开关、列表选中）。
//
// ------------------------------------------------------------
// 为什么仍然没有回调（与 UiAction.h 同一条设计判断）
// ------------------------------------------------------------
// P2 交付的不是回调体系，而是**值语义走既有动作模型**：
//   · Slider 拖动结束 → 发 `flag:<key>=<0..100>`（整数，缩放自
//     0..1 的比例位置 —— 0..1 的小数没法进 `flag:` 语法）
//   · Toggle 点击     → 发 `toggle:<key>`（既有动词，原样复用）
//   · List 选中行     → 该行的 action 自己写 `flag:<sel>=<index>`
//     （行是普通 Button，**零新派发逻辑**）
// 状态回流走既有 `bind` 键：Slider 的 fill、Toggle 的勾、List 的
// 选中高亮全部 = `bindings.number(bindKey)`。于是「UI 改值 → 脚本
// 轮询旗标 → 旗标回灌绑定」这条闭环**一个回调都没有**，和
// UiAction.h 头注释里的推理同源（回调会把 UI 点击变成主线程重入）。
//
// 本文件是纯 CPU 语义层：指针位置 ↔ 值的换算、控件状态读法。
// 输入层（UiDocInput）与绘制层（drawDocument）都只调这里 ——
// 「值怎么算」只有一份实现，两边不可能算出两个不同的值。
// ============================================================

#include "ui2/UiDocument.h"

#include <cstdint>
#include <string>
#include <vector>

namespace ui2 {

// ---- Slider ---------------------------------------------------

// 输出像素 x → 0..1（clamp 到槽内）。rect 用 placed 的输出矩形。
float sliderFraction(float px, const UiRect& trackOutRect);

// 0..1 → 整数 0..100（round，clamp）。
int sliderPercent(float fraction);

// `flag:<key>=<nn>` 的动作串拼装（key 来自 Slider 的 action 字段，
// 形如 `flag:volume` —— **不带** `=值`，值由本层填）。
// ⚠ action 解析（UiAction.h）里 `flag:key` 省略值等价 `=1`；
//   Slider 的 action 写 `flag:volume`，拖完发的是 `flag:volume=37`。
//   两者语法同源，宿主执行路径零改动。
std::string sliderActionValue(const std::string& sliderAction, int percent);

// Slider 的当前值（0..1）：bind 非空 → 绑定值（键缺失按 0，与
// Progress 的「数据没来 ≠ 满值」同一条）；否则静态 value。
float sliderValue(const UiWidget& w, const UiBindings& b);

// ---- Toggle ---------------------------------------------------

// Toggle 开关态：bind 非空 → 绑定值 != 0；否则静态 value != 0。
bool toggleState(const UiWidget& w, const UiBindings& b);

// ---- List -----------------------------------------------------

// List 的选中行下标：bind 非空 → (int)绑定值；否则 -1（无选中）。
// ⚠ 用 round 而不是截断：负数 / 小数绑定值是数据错误，round 后
//   越界由调用方判（不命中任何行 = 无选中，比崩溃好）。
int listSelectedIndex(const UiWidget& w, const UiBindings& b);

// List 第 index 行的输出矩形（行 = children[index]，参考像素
// 相对父矩形）。返回 false = index 越界。
// ⚠ 只做平移 + 缩放，不做行内再布局 —— 行的位置由作者摆（或包
//   在 Grid 里自动排）；List 的职责只是「高亮哪一行」。
bool listRowRect(const UiWidget& list, int index, const UiRect& listOutRect,
                 float scale, UiRect& outRow);

// ---- 自检 -----------------------------------------------------

// 纯 CPU 自检（无窗口 / 无 GPU / 无字体）。锚点
// UIVAL-TEST <name> result=ok/fail，结尾 UIVAL-TOTAL pass=%d fail=%d。
int runUiValueSelfTest();

} // namespace ui2
