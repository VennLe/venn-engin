// ============================================================
// editor/EditorArgs.cpp
// ============================================================

#include "EditorArgs.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>

#if defined(_WIN32)
#include <cstdlib>   // _putenv_s
#endif

namespace editor {
namespace {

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
        "Agent / automation (P0 contract layer):\n"
        "  --agent             persistent JSON-line session on stdin/stdout\n"
        "                     request : {\"id\":\"1\",\"cmd\":\"entity.list\","
        "\"params\":{}}\n"
        "                     response: VK-AGENT {json}  (same correlationId)\n"
        "  --batch <file>      execute JSON requests, one per line, then exit\n"
        "  --cmd <json>        execute one JSON request\n"
        "  --readonly          deny all write commands (maxPermission=read)\n"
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

    // --batch / --cmd 隐含开启批处理输出，但**不**起 stdin 线程：
    // 命令行批处理的输入是文件 / 参数，不该等一个永远不会来的 stdin。
    EditorArgs::get() = a;
    return a;
}

}  // namespace editor
