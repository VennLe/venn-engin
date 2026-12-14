#pragma once
// ============================================================
// script/HostCaps —— 宿主能力矩阵（P0-5，2026-12-14）
//
// ------------------------------------------------------------
// 为什么需要它
// ------------------------------------------------------------
// "编辑器 Play 与 Game.exe 不是同一台机器"是交互层方案 §1.2 第 6 条坑：
// 脚本动词在两个宿主里各装一遍，**装没装没有任何地方可查**。症状是剧本在
// 编辑器里跑到一半报 "not available in this host"，或者更糟 —— 某个动词
// 静默返回 0（"没反应"）。
//
// 这个模块把"装了哪些回调"变成**可查询、可 diff 的事实**：
//   · `hostCaps(host)`      → 每个 std::function 一行，顺序固定（名字字典序）；
//   · `hostCapsReport(...)` → 同样的内容打成文本（两个宿主的输出可以逐行比对）；
//   · `logHostCaps(...)`    → 打进日志（`HOSTCAP` / `HOSTCAP-SUMMARY` 锚点）。
//
// ------------------------------------------------------------
// ⚠ 维护纪律：**新增 std::function 必须同时在这里登记一行**
// ------------------------------------------------------------
// 这里没有反射，漏登记 = 这个能力在两个宿主里都"查不到"，而矩阵 diff 会
// 报"两边一致" —— 静默的洞。所以 `tools/verify_hostcaps.py` 的 A 组会
// **解析 `ScriptEngine.h` 的字段声明**与本文件的登记逐个比对，漏一个就红。
// ============================================================

#include "script/ScriptEngine.h"

#include <string>
#include <vector>

namespace vks {

struct ScriptServices;

struct HostCapEntry {
    std::string name;          // "act.player" / "act.joints.set" / "host.playSound"
    bool installed = false;
};

// 宿主能力矩阵。**顺序固定**（按 name 字典序），与宿主无关。
std::vector<HostCapEntry> hostCaps(const ScriptHost& host);

// 文本报告：每个能力一行 `HOSTCAP host=<tag> name=<name> installed=<0|1>`，
// 末尾一行 `HOSTCAP-SUMMARY host=<tag> total=<n> installed=<m>`。
std::string hostCapsReport(const ScriptHost& host, const char* hostTag);

// 逐行打进日志（与 `hostCapsReport` 逐字一致，验收脚本抓的就是这些行）。
void logHostCaps(const ScriptHost& host, const char* hostTag);

// 两个宿主手里拿的是 `ScriptServices`（`ScriptRuntime::tick` 每帧把它拷进
// `ScriptHost`）。这里拼一个等价的 `ScriptHost` 出来给矩阵用 —— ⚠ 新增
// `ScriptServices` 字段时**两边都要加**（`ScriptServices` 与 `ScriptHost`
// 本来就是两份结构，这也是它最容易漏的地方）。
ScriptHost hostFromServices(const ScriptServices& svc);

// 表自检（H 组）：名字非空 / 带 group 前缀 / 无重复 / 已排序 / 条数下限 /
// 默认宿主全 0 / 装一个只亮一个 / 报告行数对得上。
// 通过条数写进 `passOut`，返回失败条数。
int runHostCapsSelfTest(int* passOut = nullptr);

} // namespace vks
