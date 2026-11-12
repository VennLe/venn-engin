#pragma once
// ============================================================
// editor/EditorArgs —— P0-9：Editor.exe 的 argv 契约
//
// 修的是 `editor/main.cpp:61-63` 的 `(void)argc; (void)argv;`：
// 以前传 `--frames 20` 会照常渲染到超时且零提示，用户以为程序坏了。
//
// 纪律：
//   · **env 全部保留**，argv 只是显式覆盖，211 个 verify_*.py 不改一行；
//   · 未知参数明确报错 + 列 --help，返回退出码 2；
//   · 全局单例承载解析结果（EditorApp 的构造签名一个字不动）。
// ============================================================

#include <cstdint>
#include <string>

namespace editor {

struct EditorArgs {
    uint64_t frames = 0;
    bool agent = false;
    bool help = false;
    bool version = false;
    std::string batch;    // --batch <file>：每行一条 JSON 请求
    std::string cmd;      // --cmd <json>：单条请求
    std::string project;  // --project <dir|venn.project.json>
    std::string scene;    // --scene <path>
    bool ok = true;
    std::string error;

    static EditorArgs& get();
};

// envFrames = 已有的 MYVK_FRAMES 值；argv 的 --frames 覆盖它。
EditorArgs parseEditorArgs(int argc, char** argv, uint64_t envFrames);
void printEditorHelp();

}  // namespace editor
