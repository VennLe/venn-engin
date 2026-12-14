#pragma once
// ============================================================
// script/LuaSelfTest —— Lua 后端的无窗口自检
//
// 为什么单独一个文件（而不是塞进 ScriptSelfTest.cpp）：
//   `.vks` 的自检用的是 MockHost + 真 Scene；Lua 后端额外要验证
//   **VM 层面的四件事**（白名单库、协程、指令预算、句柄打包），
//   它们和语言语义无关，混在一起会让"改了一条 `.vks` 断言"和
//   "Lua 的 hook 没生效"在同一个红灯里分不开。
//
// 运行：`Game.exe --selftest lua`（不开窗口、不需要 GPU）
// 输出：`LUA-T pass <名字> <细节>` / `LUA-TOTAL pass= fail=`
// ============================================================

#include <string>

namespace vks {

// 返回失败项数（0 = 全过）。
int runLuaSelfTest();

// 把 `ApiTable` 原样打成 markdown，写到 stdout（`Game.exe --selftest api`）。
// 文档的唯一来源是那张表 —— 这个函数只是"表 → 人读的形式"。
void dumpApiMarkdown();

// ⚠ **落盘要走这个**，不要用 `Game.exe --selftest api > docs/xxx.md`：
//   运行日志（`[INFO] GAME-LOG …` / `GAME-BUILD` / `GAME-CONFIG`）与 markdown
//   **都在 stdout**，shell 重定向会把日志一起写进文档头部。
//   这不是假设 —— `docs/script_api_reference.md` 前 6 行现在就是这种污染，
//   而且它已经混进版本库了（谁重跑一次谁再踩一次）。
//
// 返回 false = 写失败（路径不可写 / 磁盘满），原因在 `err`。
bool writeApiMarkdown(const std::string& path, std::string* err);

} // namespace vks
