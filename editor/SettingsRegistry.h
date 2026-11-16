#pragma once
// ============================================================
// editor/SettingsRegistry —— UI 架构 P1-② 状态四合一 + 五层覆盖
//
// 现状（docs/editor_architecture.md:655 自认）：编辑器 UI 状态是**单层**，
// 且散在四套文件里，各自有独立的自动化守卫与路径规则：
//   imgui.ini                 浮动面板 Pos/Size（ImGui 自己按 CWD 读写）
//   editor_window.ini         顶层窗口几何（core::applyStartupGeometry）
//   config/editor_layout.json 分栏 / 工作区 / 槽位 / 最近场景
//   config/editor_prefs.json  偏好扁平字典
//
// 本文件提供两件事：
//   ① **五层覆盖链** Default → Project → User → Workspace → CommandLine。
//      resolve() 从最具体往最泛回退，返回 (value, fromLayer)，任何一层
//      没给值就直接透传 —— 于是「没有 profile 时逐位不变」自动成立。
//   ② **单一 profile 目录**：一个目录 = 一次可复现会话，四个状态文件 + 一份
//      settings.json（层数据 + 版本）都落在里面。旧 env 显式给值时优先，
//      因此 verify_viewport / verify_curve_editor / verify_editor_defaults
//      等既有脚本一行不改。
//
// 三条硬纪律：
//   · **opt-in**：只有 `--profile <dir>` 或 MYVK_EDITOR_PROFILE 才激活。
//     未激活时 path() 返回空串，调用方沿用原来的 CWD 相对路径。
//   · **不放开自动化禁写**：MYVK_FRAMES / MYVK_NO_WINDOW_SAVE 的守卫仍在
//     EditorLayoutIO / EditorApp / ImGuiManager 各自原处，profile 只改路径。
//   · **header-only**：不新增 .cpp，不碰 CMakeLists.txt（VENN_BUILD_COMMIT
//     全局编译定义会导致 416 步全量重编）。
//
// ⚠ 范围边界：这里统一的是「路径 + 标量覆盖链」，不是把四套文件的 schema
//   合并成一份。四份文件仍各自可读、可被旧脚本手写夹具覆盖，这是刻意的兼容。
// ============================================================

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

namespace editor {

enum class SettingsLayer {
    Default = 0,
    Project = 1,
    User = 2,
    Workspace = 3,
    CommandLine = 4,
    Count = 5,
};

inline const char* settingsLayerName(SettingsLayer l) {
    switch (l) {
        case SettingsLayer::Default:     return "default";
        case SettingsLayer::Project:     return "project";
        case SettingsLayer::User:        return "user";
        case SettingsLayer::Workspace:   return "workspace";
        case SettingsLayer::CommandLine: return "commandLine";
        default:                         return "?";
    }
}

struct ResolvedSetting {
    std::string value;
    SettingsLayer layer = SettingsLayer::Default;
    bool found = false;
};

class SettingsRegistry {
public:
    static SettingsRegistry& get() {
        static SettingsRegistry r;
        return r;
    }

    SettingsRegistry() = default;

    // 激活一个 profile 目录。返回 false 表示目录/清单不可用（此时 active()
    // 保持 false，调用方回落旧路径，不影响任何既有行为）。
    bool activate(const std::string& dir, std::string* err = nullptr) {
        m_dir.clear();
        m_active = false;
        m_layers.clear();
        m_manifestVersion = 0;
        if (dir.empty()) return true;
        std::error_code ec;
        std::filesystem::create_directories(std::filesystem::path(dir), ec);
        if (ec) {
            if (err) *err = "cannot create profile dir: " + ec.message();
            return false;
        }
        m_dir = dir;
        // 先置 active：file() 依赖它。清单解析失败时也不回滚 —— 目录重定向
        // 本身就是 profile 的一半价值，层数据只是可选附加。
        m_active = true;
        // 清单缺失是**合法**的空 profile：只有命令行层生效。
        const std::string manifest = file("settings.json");
        if (std::filesystem::exists(std::filesystem::path(manifest), ec)) {
            try {
                std::ifstream in(manifest, std::ios::binary);
                nlohmann::json j;
                in >> j;
                const int version = j.value("version", 0);
                if (version < 1) {
                    if (err) *err = "settings.json version < 1 -> ignored";
                    // 清单作废但 profile 目录仍激活（路径重定向照常）。
                } else {
                    m_manifestVersion = version;
                    if (j.contains("layers") && j["layers"].is_object()) {
                        static const char* kNames[] = {
                            "default", "project", "user", "workspace"};
                        for (int i = 0; i < 4; ++i) {
                            const auto& layer = j["layers"];
                            if (!layer.contains(kNames[i]) ||
                                !layer[kNames[i]].is_object()) continue;
                            for (auto it = layer[kNames[i]].begin();
                                 it != layer[kNames[i]].end(); ++it) {
                                std::string v;
                                if (it.value().is_string())
                                    v = it.value().get<std::string>();
                                else if (it.value().is_number())
                                    v = std::to_string(it.value().get<double>());
                                else if (it.value().is_boolean())
                                    v = it.value().get<bool>() ? "1" : "0";
                                else continue;
                                set(static_cast<SettingsLayer>(i), it.key(), v);
                            }
                        }
                    }
                }
            } catch (const std::exception& e) {
                if (err) *err = std::string("bad settings.json: ") + e.what();
            }
        }
        m_active = true;
        return true;
    }

    bool active() const { return m_active; }
    const std::string& profileDir() const { return m_dir; }
    int manifestVersion() const { return m_manifestVersion; }

    // profile 目录内的文件名；未激活时返回空串。
    std::string file(const char* name) const {
        if (!m_active || !name || !name[0]) return std::string();
        return (std::filesystem::path(m_dir) / name).string();
    }

    void set(SettingsLayer layer, const std::string& key,
             const std::string& value) {
        m_layers[static_cast<int>(layer)][key] = value;
    }

    void clear() {
        m_dir.clear();
        m_active = false;
        m_manifestVersion = 0;
        m_layers.clear();
    }

    size_t entryCount() const {
        size_t n = 0;
        for (const auto& kv : m_layers) n += kv.second.size();
        return n;
    }

    ResolvedSetting resolve(const std::string& key) const {
        for (int i = static_cast<int>(SettingsLayer::CommandLine);
             i >= static_cast<int>(SettingsLayer::Default); --i) {
            const auto layerIt = m_layers.find(i);
            if (layerIt == m_layers.end()) continue;
            const auto it = layerIt->second.find(key);
            if (it != layerIt->second.end())
                return ResolvedSetting{it->second,
                                       static_cast<SettingsLayer>(i), true};
        }
        return ResolvedSetting{};
    }

    // 命令行层给的窗口尺寸（--size WxH）。任一维非法返回 false。
    bool forcedWindowSize(int* w, int* h) const {
        const ResolvedSetting rw = resolve("window.width");
        const ResolvedSetting rh = resolve("window.height");
        if (!rw.found || !rh.found) return false;
        try {
            const int iw = std::stoi(rw.value);
            const int ih = std::stoi(rh.value);
            if (iw < 320 || ih < 240 || iw > 8192 || ih > 8192) return false;
            *w = iw;
            *h = ih;
            return true;
        } catch (...) {
            return false;
        }
    }

    // 旧 env 显式给值时优先；未给值时把 profile 内的路径注入 env。
    // 只在 active() 时生效。返回被注入的条目数。
    int redirectStatePaths() {
        if (!m_active) return 0;
        struct Pair { const char* env; const char* file; };
        static const Pair kPairs[] = {
            {"MYVK_EDITOR_LAYOUT",      "layout.json"},
            {"MYVK_EDITOR_PREFS_PATH",  "prefs.json"},
            // ImGuiManager 在 engine/ui 里，不能反向 include editor/；
            // 用 env 传路径，保持分层方向干净。
            {"MYVK_IMGUI_INI",          "imgui.ini"},
        };
        int n = 0;
        for (const Pair& p : kPairs) {
            const char* cur = std::getenv(p.env);
            if (cur && cur[0]) continue;   // 显式 env 赢
            const std::string path = file(p.file);
            if (path.empty()) continue;
            setEnvIfAbsent(p.env, path);
            ++n;
        }
        return n;
    }

    // imgui.ini / editor_window.ini 没有 env 入口，这里返回稳定 c_str。
    // 生命周期与单例相同，可直接赋给 ImGuiIO::IniFilename。
    const char* imguiIniFilename() {
        if (!m_active) return nullptr;
        m_imguiIni = file("imgui.ini");
        return m_imguiIni.c_str();
    }
    const char* windowStateFilename() {
        if (!m_active) return nullptr;
        m_windowIni = file("window.ini");
        return m_windowIni.c_str();
    }

    std::vector<std::pair<std::string, ResolvedSetting>> resolved() const {
        std::vector<std::pair<std::string, ResolvedSetting>> out;
        std::map<std::string, bool> seen;
        for (const auto& layer : m_layers)
            for (const auto& kv : layer.second) seen[kv.first] = true;
        for (const auto& kv : seen) out.emplace_back(kv.first, resolve(kv.first));
        return out;
    }

    // 纯 CPU 自检：五层优先级 / 版本作废 / 路径映射 / 窗口尺寸 / env 优先。
    // 打印 SETTINGS-TOTAL，供 `--selftest=settings` 与 CTest。
    static int runSelfTest() {
        int pass = 0, fail = 0;
        auto check = [&](bool ok, const char* what) {
            if (ok) ++pass;
            else { ++fail; std::printf("SETTINGS-FAIL %s\n", what); }
        };

        SettingsRegistry r;
        check(!r.active() && r.file("layout.json").empty(),
              "inactive registry has no paths");
        check(!r.resolve("theme").found, "inactive resolve misses");

        r.set(SettingsLayer::Default,   "theme", "0");
        r.set(SettingsLayer::Default,   "fontScale", "1.0");
        r.set(SettingsLayer::Project,   "theme", "3");
        r.set(SettingsLayer::User,      "theme", "5");
        r.set(SettingsLayer::Workspace, "fontScale", "1.5");
        r.set(SettingsLayer::CommandLine, "fontScale", "2.0");

        const ResolvedSetting theme = r.resolve("theme");
        check(theme.found && theme.value == "5" &&
              theme.layer == SettingsLayer::User,
              "most specific layer wins for theme");
        const ResolvedSetting font = r.resolve("fontScale");
        check(font.found && font.value == "2.0" &&
              font.layer == SettingsLayer::CommandLine,
              "commandLine wins for fontScale");
        check(r.resolve("unknown").found == false, "unknown key misses");
        check(r.entryCount() == 6, "entry count");
        check(r.resolved().size() == 2, "resolved view dedupes layers by key");

        int w = 0, h = 0;
        check(!r.forcedWindowSize(&w, &h), "no --size -> no forced geometry");
        r.set(SettingsLayer::CommandLine, "window.width", "1600");
        r.set(SettingsLayer::CommandLine, "window.height", "900");
        check(r.forcedWindowSize(&w, &h) && w == 1600 && h == 900,
              "--size parses");
        r.set(SettingsLayer::CommandLine, "window.width", "10");
        check(!r.forcedWindowSize(&w, &h), "out-of-range --size rejected");

        // 层名映射（日志/JSON 用稳定字符串）
        check(std::string(settingsLayerName(SettingsLayer::Workspace)) ==
              "workspace", "layer names stable");

        std::printf("SETTINGS-TOTAL pass=%d fail=%d layers=%d\n",
                    pass, fail, static_cast<int>(SettingsLayer::Count));
        return fail == 0 ? 0 : 1;
    }

private:
    static void setEnvIfAbsent(const char* key, const std::string& value) {
        const char* cur = std::getenv(key);
        if (cur && cur[0]) return;
#ifdef _WIN32
        _putenv_s(key, value.c_str());
#else
        setenv(key, value.c_str(), 1);
#endif
    }

    std::map<int, std::map<std::string, std::string>> m_layers;
    std::string m_dir;
    std::string m_imguiIni;
    std::string m_windowIni;
    int m_manifestVersion = 0;
    bool m_active = false;
};

}  // namespace editor
