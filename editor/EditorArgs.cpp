// ============================================================
// editor/EditorArgs.cpp
// ============================================================

#include "EditorArgs.h"
#include "SettingsRegistry.h"   // P1-②：五层设置覆盖链

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <string>

#if defined(_WIN32)
#include <cstdlib>   // _putenv_s
#include <windows.h> // P0 DPI：SetProcessDpiAwarenessContext（动态取，兼容旧 SDK）
#endif

namespace editor {
namespace {

#if defined(_WIN32)
// 进程级 DPI awareness 必须在**任何窗口创建之前**声明，所以放在 argv
// 解析阶段而不是 ImGuiManager::init。用 GetProcAddress 而不是直接链接：
// MinGW 的 winuser.h 不一定有 PER_MONITOR_AWARE_V2 的宏定义，且老系统上
// 该导出不存在时应安静降级（不致命，只是退回 unaware）。
bool setPerMonitorDpiAwarenessV2() {
    static bool tried = false;
    static bool ok = false;
    if (tried) return ok;
    tried = true;
    HMODULE user32 = ::LoadLibraryW(L"user32.dll");
    if (!user32) return false;
    using Fn = BOOL(WINAPI*)(HANDLE);
    auto fn = reinterpret_cast<Fn>(
        ::GetProcAddress(user32, "SetProcessDpiAwarenessContext"));
    if (!fn) return false;
    // DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2 == (HANDLE)-4
    ok = fn(reinterpret_cast<HANDLE>(static_cast<INT_PTR>(-4))) != FALSE;
    if (!ok) {
        std::fprintf(stderr,
                     "Editor: SetProcessDpiAwarenessContext failed; "
                     "staying at the legacy DPI mode\n");
    }
    return ok;
}
#else
bool setPerMonitorDpiAwarenessV2() { return false; }
#endif

void setEnvVar(const char* key, const std::string& value) {
#if defined(_WIN32)
    _putenv_s(key, value.c_str());
#else
    setenv(key, value.c_str(), 1);
#endif
}

bool envFlag(const char* key) {
    const char* v = std::getenv(key);
    return v && v[0] && std::strcmp(v, "0") != 0;
}

}  // namespace

EditorArgs& EditorArgs::get() {
    static EditorArgs a;
    return a;
}

void printEditorHelp() {
    std::printf(
        "Venn Engine - Editor\n"
        "\n"
        "Usage: Editor.exe [options]\n"
        "\n"
        "Startup:\n"
        "  --project <path>    project root or venn.project.json\n"
        "  --scene <path>      open this scene instead of the default\n"
        "  --frames <N>        quit after N frames (smoke tests)\n"
        "\n"
        "Settings / profile (P1; opt-in, default keeps the old CWD paths):\n"
        "  --profile <dir>     one reproducible session: layout.json / prefs.json\n"
        "                     / window.ini / imgui.ini + settings.json layers\n"
        "  --set <key>=<val>   command-line layer override (repeatable)\n"
        "  --size <WxH>        force startup window size\n"
        "\n"
        "Display / HiDPI (opt-in; default keeps the 100%% pixel baseline):\n"
        "  --dpi-aware         declare per-monitor DPI aware v2, then take\n"
        "                     the scale from glfwGetWindowContentScale\n"
        "  --dpi-scale <f>     override the scale explicitly (0.5 .. 4.0)\n"
        "\n"
        "Agent / automation (P0 contract layer):\n"
        "  --agent             persistent JSON-line session on stdin/stdout\n"
        "                     request : {\"id\":\"1\",\"cmd\":\"entity.list\","
        "\"params\":{}}\n"
        "                     response: VK-AGENT {json}  (same correlationId)\n"
        "  --batch <file>      execute JSON requests, one per line, then exit\n"
        "  --cmd <json>        execute one JSON request\n"
        "  --readonly          deny all write commands (maxPermission=read)\n"
        "\n"
        "Headless self-test (pure CPU: no Vulkan device, no window):\n"
        "  --selftest[=<suite>] run one suite; no value = 'anim'\n"
        "  --selftest=all       run all suites, print EDITOR-SELFTEST-TOTAL\n"
        "  --list-selftests     list suites and their equivalent MYVK_* env\n"
        "\n"
        "Info:\n"
        "  -h, --help          this help\n"
        "  --version           print version and exit\n"
        "\n"
        "Environment variables (MYVK_*) remain fully supported; argv wins.\n"
        "  MYVK_EDITOR_AGENT=1   equivalent to --agent\n"
        "  MYVK_FRAMES=N         equivalent to --frames N\n"
        "  MYVK_EDITOR_PROJECT / MYVK_EDITOR_SCENE   startup project/scene\n"
        "\n"
        "Unknown arguments are an error (exit code 2), never silently ignored.\n");
}

EditorArgs parseEditorArgs(int argc, char** argv, uint64_t envFrames) {
    EditorArgs a;
    a.frames = envFrames;
    a.agent = envFlag("MYVK_EDITOR_AGENT");

    auto needValue = [&](int& i, const char* name, std::string* out) {
        if (i + 1 >= argc) {
            a.ok = false;
            a.error = std::string("missing value for ") + name;
            return false;
        }
        *out = argv[++i];
        return true;
    };

    for (int i = 1; i < argc && a.ok; ++i) {
        const std::string s = argv[i];
        if (s == "-h" || s == "--help") {
            a.help = true;
        } else if (s == "--version") {
            a.version = true;
        } else if (s == "--agent") {
            a.agent = true;
        } else if (s == "--readonly") {
            // 由 EditorApp 在组装 CmdContext 时读这个 env。
            setEnvVar("MYVK_EDITOR_AGENT_READONLY", "1");
        } else if (s == "--dpi-aware") {
            // 进程级声明，必须早于 GLFW 建窗；失败只降级、不致命。
            a.dpiAware = setPerMonitorDpiAwarenessV2();
        } else if (s == "--dpi-scale") {
            std::string v;
            if (!needValue(i, "--dpi-scale", &v)) break;
            try {
                a.dpiScale = std::stof(v);
                a.dpiScaleExplicit = true;
                if (!(a.dpiScale >= 0.5f && a.dpiScale <= 4.0f)) {
                    a.ok = false;
                    a.error = "--dpi-scale expects 0.5..4.0, got '" + v + "'";
                }
            } catch (...) {
                a.ok = false;
                a.error = "--dpi-scale expects a number, got '" + v + "'";
            }
        } else if (s == "--profile") {
            std::string v;
            if (!needValue(i, "--profile", &v)) break;
            if (v.empty()) {
                a.ok = false;
                a.error = "--profile needs a non-empty directory";
            } else {
                a.profile = v;
            }
        } else if (s == "--set") {
            std::string v;
            if (!needValue(i, "--set", &v)) break;
            const std::size_t eq = v.find('=');
            if (eq == std::string::npos || eq == 0 || eq + 1 == v.size()) {
                a.ok = false;
                a.error = "--set expects key=value, got '" + v + "'";
            } else {
                a.cliSettings.emplace_back(v.substr(0, eq), v.substr(eq + 1));
            }
        } else if (s == "--size") {
            std::string v;
            if (!needValue(i, "--size", &v)) break;
            const std::size_t x = v.find_first_of("xX");
            try {
                if (x == std::string::npos) throw std::exception();
                a.forceW = std::stoi(v.substr(0, x));
                a.forceH = std::stoi(v.substr(x + 1));
                if (a.forceW < 320 || a.forceH < 240 ||
                    a.forceW > 8192 || a.forceH > 8192) {
                    a.ok = false;
                    a.error = "--size expects 320x240 .. 8192x8192, got '" + v + "'";
                }
            } catch (...) {
                a.ok = false;
                a.error = "--size expects WxH (e.g. 1600x900), got '" + v + "'";
            }
        } else if (s == "--list-selftests") {
            a.listSelftests = true;
        } else if (s == "--selftest") {
            // P-08 兼容入口：4 个动画验收脚本传的是**不带值**的
            // `[EDITOR, "--selftest"]`，等价于 `--selftest=anim`。
            // 也接受空格分隔的套件名，但只在下一个 token 明显不是开关时
            // 才吃它，免得 `--selftest --frames 20` 把 --frames 当套件名。
            a.selftest = "anim";
            if (i + 1 < argc && argv[i + 1][0] != '-') {
                a.selftest = argv[++i];
            }
        } else if (s.compare(0, 11, "--selftest=") == 0) {
            a.selftest = s.substr(11);
            if (a.selftest.empty()) {
                a.ok = false;
                a.error = "--selftest= needs a suite name";
            }
        } else if (s == "--frames") {
            std::string v;
            if (!needValue(i, "--frames", &v)) break;
            try {
                a.frames = static_cast<uint64_t>(std::stoull(v));
            } catch (...) {
                a.ok = false;
                a.error = "--frames expects a non-negative integer, got '" + v + "'";
            }
        } else if (s == "--project" || s == "--scene" ||
                   s == "--batch" || s == "--cmd") {
            std::string v;
            if (!needValue(i, s.c_str(), &v)) break;
            if (s == "--project") {
                a.project = v;
                setEnvVar("MYVK_EDITOR_PROJECT", v);
            } else if (s == "--scene") {
                a.scene = v;
                setEnvVar("MYVK_EDITOR_SCENE", v);
            } else if (s == "--batch") {
                a.batch = v;
            } else {
                a.cmd = v;
            }
        } else {
            a.ok = false;
            a.error = "unknown argument '" + s + "'";
        }
    }

    // ---- P1-②：设置注册表激活（opt-in） ----
    // 没给 --profile / MYVK_EDITOR_PROFILE 时整层关闭，四套旧状态文件照旧
    // 走各自的 CWD 相对路径；--set / --size 仍可作为纯命令行层生效。
    const char* envProfile = std::getenv("MYVK_EDITOR_PROFILE");
    const std::string profile = a.profile.empty() && envProfile
        ? std::string(envProfile) : a.profile;
    SettingsRegistry& sr = SettingsRegistry::get();
    if (!profile.empty()) {
        std::string err;
        sr.activate(profile, &err);
        sr.redirectStatePaths();
    }
    for (const auto& kv : a.cliSettings)
        sr.set(SettingsLayer::CommandLine, kv.first, kv.second);
    if (a.forceW > 0 && a.forceH > 0) {
        sr.set(SettingsLayer::CommandLine, "window.width",
               std::to_string(a.forceW));
        sr.set(SettingsLayer::CommandLine, "window.height",
               std::to_string(a.forceH));
    }

    // --batch / --cmd 隐含开启批处理输出，但**不**起 stdin 线程：
    // 命令行批处理的输入是文件 / 参数，不该等一个永远不会来的 stdin。
    EditorArgs::get() = a;
    return a;
}

}  // namespace editor
