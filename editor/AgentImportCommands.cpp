// ============================================================
// editor/AgentImportCommands.cpp —— P0 第一批命令（导入 / 帧元数据）
//
// 这里修的是审计报告 §2 断层 B 里最典型的一条静默失败：
//   `ContentBrowser::importFiles()` 只是 fs::copy_file，坏文件也报
//   "Imported 1 file(s)"；编辑器全目录不调 AssetC，FBX 拖进来根本
//   没有 .vmesh，面板却显示成功。
//
// `asset.import` 的做法：
//   ① 先校验源文件存在 + 扩展名受支持（否则结构化失败，不碰盘）
//   ② 调与 Editor.exe 同目录的 AssetC.exe，把参数显式传下去
//   ③ **校验产物真的生成了且非空** —— 编译器退出码 0 也不算数
//   ④ 写一份 .vmeta 记录导入参数（向导的可复现落点）
//   ⑤ 任何一步失败都带 code + AssetC 的输出，不再有"假成功"
//
// ⚠ 为什么起子进程而不是在编辑器里直接调 assetio：AssetC 已经把
//   贴图相对化 / 骨架 / 动画 / 一键角色接入整条链封装好，编辑器内
//   复制一份必然出现「两套 FBX 管线行为不一致」（审计报告 §5）。
//   子进程是**同一个编译器**，不是第二次实现。
// ============================================================

#include "AgentCommands.h"
#include "EngineCommand.h"

#include "CommandRegistry.h"
#include "EditorApp.h"
#include "EditorContext.h"

#include "core/Logger.h"
#include "scene/Scene.h"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace editor {
namespace {

namespace fs = std::filesystem;
using Json = nlohmann::json;

std::string lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return s;
}

// 从正在运行的 exe 目录找 AssetC.exe。不依赖 CWD —— 编辑器可以从
// 任意工作目录被启动（双击、快捷方式、Agent 管道全都不一样）。
std::string assetCompilerPath() {
#if defined(_WIN32)
    char buf[MAX_PATH] = {};
    const DWORD n = ::GetModuleFileNameA(nullptr, buf, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) return std::string();
    fs::path exe(buf);
    return (exe.parent_path() / "AssetC.exe").string();
#else
    return std::string();
#endif
}

struct ProcResult {
    bool launched = false;
    long exitCode = -1;
    bool timedOut = false;
    std::string output;
    std::string error;
};

ProcResult runAssetCompiler(const std::string& compiler,
                            const std::string& args,
                            const std::string& logPath) {
    ProcResult r;
#if defined(_WIN32)
    // 用 cmd.exe /C 做 stdout 重定向，比手工建匿名管道短得多；
    // CREATE_NO_WINDOW 保证 GUI 进程下不闪黑框。
    std::string cl = "cmd.exe /C \"\"" + compiler + "\" " + args +
                     " > \"" + logPath + "\" 2>&1\"";
    std::vector<char> buf(cl.begin(), cl.end());
    buf.push_back('\0');

    STARTUPINFOA si = {};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi = {};
    if (!::CreateProcessA(nullptr, buf.data(), nullptr, nullptr, FALSE,
                          CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        r.error = "CreateProcessA failed, GetLastError=" +
                  std::to_string(static_cast<unsigned>(::GetLastError()));
        return r;
    }
    r.launched = true;
    const DWORD wait = ::WaitForSingleObject(pi.hProcess, 120000);
    if (wait == WAIT_TIMEOUT) {
        ::TerminateProcess(pi.hProcess, 1);
        r.timedOut = true;
    }
    DWORD code = 1;
    ::GetExitCodeProcess(pi.hProcess, &code);
    r.exitCode = static_cast<long>(code);
    ::CloseHandle(pi.hProcess);
    ::CloseHandle(pi.hThread);

    std::ifstream in(logPath, std::ios::binary);
    if (in) {
        std::string all((std::istreambuf_iterator<char>(in)),
                        std::istreambuf_iterator<char>());
        if (all.size() > 8192) all.resize(8192);   // 只回传前 8 KB 诊断
        r.output = std::move(all);
    }
#else
    (void)compiler; (void)args; (void)logPath;
    r.error = "asset.import requires Windows (AssetC.exe host process)";
#endif
    return r;
}

EngineCommand base(const std::string& id, const std::string& cat,
                   const std::string& doc) {
    EngineCommand c;
    c.id = id;
    c.label = id;
    c.category = cat;
    c.doc = doc;
    return c;
}

CmdParam param(const std::string& name, const std::string& type,
               bool required, const std::string& doc) {
    CmdParam p;
    p.name = name;
    p.type = type;
    p.required = required;
    p.doc = doc;
    return p;
}

}  // namespace

void registerAgentImportCommands() {
    auto& reg = EngineCommandRegistry::get();

    // ------------------------------------------------ asset.import
    {
        auto c = base("asset.import", "Asset",
                      "Import an FBX through AssetC.exe with real output "
                      "verification + .vmeta import settings. No silent success.");
        c.permission = CmdPermission::Dangerous;   // 写盘 + 起子进程
        c.undo = CmdUndo::NotUndoable;
        c.supportsDryRun = true;
        c.params.push_back(param("path", "string", true,
                                 "absolute path to source .fbx"));
        c.params.push_back(param("outputDir", "string", false,
                                 "where .vmesh/.vmeta go (default: source dir)"));
        c.params.push_back(param("assetRoot", "string", false,
                                 "asset root for texture relativization"));
        c.params.push_back(param("scale", "number", false, "import scale"));
        c.params.push_back(param("ingestCharacter", "bool", false,
                                 "AssetC --ingest-character (UE Mannequin rig)"));
        c.params.push_back(param("autorig", "bool", false,
                                 "AssetC --autorig (static humanoid)"));
        c.params.push_back(param("overwrite", "bool", false,
                                 "replace an existing .vmesh (default: refuse)"));
        c.run = [](const Json& p, CmdContext& cx) -> CmdResult {
            const std::string src = p["path"].get<std::string>();
            std::error_code ec;
            if (!fs::exists(src, ec) || !fs::is_regular_file(src, ec)) {
                return CmdResult::fail(CmdErrorCode::Failed,
                                       "source file does not exist: " + src);
            }
            const std::string ext = lower(fs::path(src).extension().string());
            if (ext != ".fbx") {
                return CmdResult::fail(CmdErrorCode::NotSupported,
                    "AssetC only compiles .fbx in this build; got '" + ext +
                    "'. No file was copied and no import was reported as success.");
            }
            const std::string compiler = assetCompilerPath();
            if (compiler.empty() || !fs::exists(compiler, ec)) {
                return CmdResult::fail(CmdErrorCode::Unavailable,
                    "AssetC.exe not found next to Editor.exe (build VennAssetC "
                    "first); expected: " + compiler);
            }

            const fs::path srcPath(src);
            const fs::path outDir = p.contains("outputDir")
                ? fs::path(p["outputDir"].get<std::string>())
                : srcPath.parent_path();
            if (!fs::exists(outDir, ec)) {
                fs::create_directories(outDir, ec);
                if (ec) return CmdResult::fail(CmdErrorCode::Failed,
                    "cannot create outputDir: " + ec.message());
            }
            const fs::path outMesh = outDir /
                (srcPath.stem().string() + ".vmesh");
            const fs::path outMeta = outDir /
                (srcPath.stem().string() + ".vmeta");
            const fs::path logPath = outDir /
                (srcPath.stem().string() + ".import.log");

            // P0-7：绝不静默覆盖用户已有资产。ContentBrowser 的老路径用
            // uniqueChildPath 自动加编号，新路径由调用方决定是否显式
            // overwrite:true。这是**显式失败**，不是"导入成功但换了名字"。
            if (fs::exists(outMesh, ec) &&
                !(p.contains("overwrite") && p["overwrite"].get<bool>())) {
                CmdResult r = CmdResult::fail(CmdErrorCode::Failed,
                    "target .vmesh already exists; pass overwrite:true to "
                    "replace it (no file was touched): " + outMesh.string());
                r.data["expected"] = outMesh.string();
                return r;
            }

            std::string root = p.contains("assetRoot")
                ? p["assetRoot"].get<std::string>() : std::string();
            if (root.empty()) {
                // 与 AssetC::guessAssetRoot 同一条规则：往上找最近的 assets 目录。
                fs::path q = fs::weakly_canonical(srcPath, ec).parent_path();
                for (; !q.empty(); q = q.parent_path()) {
                    if (q.filename() == "assets") { root = q.string(); break; }
                    if (q == q.root_path()) break;
                }
                if (root.empty()) root = outDir.string();
            }

            auto quote = [](const std::string& s) {
                return "\"" + s + "\"";
            };
            std::string args = "--quiet -o " + quote(outDir.string()) +
                               " --asset-root " + quote(root);
            if (p.contains("scale"))
                args += " --scale " + std::to_string(p["scale"].get<float>());
            if (p.contains("ingestCharacter") &&
                p["ingestCharacter"].get<bool>())
                args += " --ingest-character";
            if (p.contains("autorig") && p["autorig"].get<bool>())
                args += " --autorig";
            args += " " + quote(srcPath.string());

            const ProcResult pr = runAssetCompiler(compiler, args,
                                                   logPath.string());
            if (!pr.launched) {
                return CmdResult::fail(CmdErrorCode::Failed, pr.error);
            }
            // **产物校验**：退出码 0 也不等于成功 —— 这正是 ContentBrowser
            // 老路径踩的坑。必须真的有一个非空的 .vmesh 落在预期位置。
            const uintmax_t bytes = fs::exists(outMesh, ec)
                ? fs::file_size(outMesh, ec) : 0;
            if (pr.timedOut || pr.exitCode != 0 || bytes == 0) {
                CmdResult r = CmdResult::fail(CmdErrorCode::Failed,
                    "AssetC did not produce a usable .vmesh");
                r.data["exitCode"] = pr.exitCode;
                r.data["timedOut"] = pr.timedOut;
                r.data["compilerOutput"] = pr.output;
                r.data["expected"] = outMesh.string();
                return r;
            }

            // .vmeta：导入向导的参数落点。写失败要报出来，不吞。
            Json meta = Json::object();
            meta["version"] = 1;
            meta["source"] = srcPath.filename().string();
            meta["compiler"] = "AssetC";
            meta["import"]["scale"] = p.contains("scale")
                ? p["scale"].get<float>() : 1.0f;
            meta["import"]["assetRoot"] = root;
            meta["import"]["ingestCharacter"] =
                p.contains("ingestCharacter") &&
                p["ingestCharacter"].get<bool>();
            meta["import"]["autorig"] =
                p.contains("autorig") && p["autorig"].get<bool>();
            std::ofstream mf(outMeta);
            bool metaOk = false;
            if (mf) { mf << meta.dump(2) << "\n"; metaOk = mf.good(); }

            core::logMessage(core::LogLevel::Info,
                "ASSET-IMPORT src=%s out=%s bytes=%llu meta=%d",
                srcPath.filename().string().c_str(),
                outMesh.string().c_str(),
                static_cast<unsigned long long>(bytes), metaOk ? 1 : 0);

            CmdResult r = CmdResult::success("asset imported and verified");
            r.data["mesh"] = outMesh.string();
            r.data["bytes"] = bytes;
            r.data["meta"] = outMeta.string();
            r.data["metaWritten"] = metaOk;
            r.data["compilerExitCode"] = pr.exitCode;
            r.data["compilerOutput"] = pr.output;
            r.affected.push_back(outMesh.string());
            if (!metaOk) r.data["warning"] =
                ".vmeta could not be written; mesh is still valid";
            return r;
        };
        reg.add(std::move(c));
    }

    // ------------------------------------------------ capture.frame
    {
        auto c = base("capture.frame", "Diagnose",
                      "Frame metadata for the running editor. Pixel readback "
                      "is explicitly reported as unsupported in P0.");
        c.run = [](const Json&, CmdContext& cx) -> CmdResult {
            CmdResult r = CmdResult::success("frame metadata");
            r.data["frame"] = cx.app ? cx.app->editorFrameNumber() : 0;
            const glm::vec2 vp = cx.ctx ? cx.ctx->viewportSize()
                                        : glm::vec2(0.f);
            r.data["viewport"] = Json{{"width", vp.x}, {"height", vp.y}};
            r.data["image"] = Json();   // null，不是空字符串冒充图片
            r.data["imageStatus"] = "NOT_SUPPORTED";
            r.data["reason"] =
                "swapchain pixel readback is out of P0 scope; use "
                "editor.state / scene.dump / diagnose.lastErrors for the "
                "perception loop. Legacy window-capture verification is intact.";
            return r;
        };
        reg.add(std::move(c));
    }
}

}  // namespace editor
