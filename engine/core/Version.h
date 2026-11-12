#pragma once
// ============================================================
// core/Version —— 引擎版本号（唯一事实源 = CMakeLists.txt）
//
// 历史（2026-10-19 启动器 M1）：版本原本是 `editor/EditorApp.cpp` 里
// 一个 constexpr；启动器也要显示，于是提到这里，但注释明确写着
// 「与 CMakeLists.txt 的 project(Venn VERSION x.y.z) 对齐 —— 改版本时
// 两处一起改」。审计 §4 P1 把这条点名为「版本号单点」欠账：
// **"两处一起改" 不是单点，是两份事实源 + 一条靠人记的约定。**
//
// P1（2026-11-12）改法：CMake 在 configure 时把 `PROJECT_VERSION`
// 编成 `VENN_VERSION_STRING` / `*_MAJOR` / `*_MINOR` / `*_PATCH` 四个
// 编译定义，全局作用于所有 target（含 Editor / Runtime / Launcher /
// AssetC）。本头文件只做「取编译定义 + 补一段语义」，不再持有数字。
//
// ⚠ 没有编译定义时用 `0.0.0-unversioned` 而不是猜一个 "0.2.0"：
//    漏接 CMake 的 TU 会在 --version / 窗口标题 / 崩溃报告里立刻露出
//    `unversioned`，不会悄悄漂移成一个看起来正常的旧版本号。
//    `tools/verify_engine_p1.py` A 组会实跑 `Editor.exe --version`
//    与 CMakeLists.txt 的 project() 做字节比对。
// ============================================================

#ifndef VENN_VERSION_STRING
#define VENN_VERSION_STRING "0.0.0-unversioned"
#endif
#ifndef VENN_VERSION_MAJOR
#define VENN_VERSION_MAJOR 0
#endif
#ifndef VENN_VERSION_MINOR
#define VENN_VERSION_MINOR 0
#endif
#ifndef VENN_VERSION_PATCH
#define VENN_VERSION_PATCH 0
#endif

namespace core {

constexpr const char* kVennVersion = VENN_VERSION_STRING;
constexpr int kVennVersionMajor = VENN_VERSION_MAJOR;
constexpr int kVennVersionMinor = VENN_VERSION_MINOR;
constexpr int kVennVersionPatch = VENN_VERSION_PATCH;

// 供崩溃报告 / 日志 / `editor.state` 用的一行构建标识。
// `VENN_BUILD_COMMIT` 由 CMake 可选注入（CI 里写 git short hash）。
inline const char* vennBuildId() {
#ifdef VENN_BUILD_COMMIT
    // 两侧都必须是**字符串字面量**才能编译期拼接；`kVennVersion` 是
    // constexpr 指针变量，写 `kVennVersion "+" ...` 会报 expected ';'。
    return VENN_VERSION_STRING "+" VENN_BUILD_COMMIT;
#else
    return VENN_VERSION_STRING;
#endif
}

} // namespace core
