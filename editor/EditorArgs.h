#pragma once
// ============================================================
// editor/EditorArgs —— P0-9：Editor.exe 的 argv 契约
//
// 修的是 `editor/main.cpp:61-63` 的 `(void)argc; (void)argv;`：
// 以前传 `--frames 20` 会照常渲染到超时且零提示，用户以为程序坏了。
//
// 纪律：
//   · **env 全部保留**，argv 只是显式覆盖，既有 verify_*.py 不改一行；
//   · 未知参数明确报错 + 列 --help，返回退出码 2；
//   · 全局单例承载解析结果（EditorApp 的构造签名一个字不动）。
//
// ⚠ 2026-11-17 更正：上面「不改一行」当年漏了 4 个动画验收脚本 ——
//   它们传的是 `[EDITOR, "--selftest"]`，而本文件从没接受过这个开关。
//   P0-9 把未知参数改成报错后，这 4 例的 A 组 39 条数值自检长期空转
//   （docs/full_regression_report_2026-11-13.md §10.3）。现在补上兼容入口，
//   并由 CTest 的 `engine.selftest_anim` 把这条契约钉死。
// ============================================================

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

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
    // P-08：无窗口自检入口。`--selftest` 不带值时为 "anim"（历史形态），
    // 带值时为套件名；"all" 由 main 的注册表依次跑完 15 个套件。
    std::string selftest;
    bool listSelftests = false;   // --list-selftests：枚举全部套件
    // P0 DPI 归一：**默认全关**，保持 196 例回归标定的 100% 像素口径。
    bool dpiAware = false;         // --dpi-aware：声明 per-monitor aware v2
    float dpiScale = 1.0f;         // --dpi-scale：显式缩放（1.0 = 逐位不变）
    bool dpiScaleExplicit = false; // 显式给了就不做 GLFW 自动检测
    // P1-② 设置层：单一 profile 目录 + 命令行覆盖 + 显式窗口尺寸。
    // 三者默认全空 = 注册表不激活，四套旧状态文件的路径逐位不变。
    std::string profile;
    std::vector<std::pair<std::string, std::string>> cliSettings;
    int forceW = 0, forceH = 0;
    bool ok = true;
    std::string error;

    static EditorArgs& get();
};

// envFrames = 已有的 MYVK_FRAMES 值；argv 的 --frames 覆盖它。
EditorArgs parseEditorArgs(int argc, char** argv, uint64_t envFrames);
void printEditorHelp();

}  // namespace editor
