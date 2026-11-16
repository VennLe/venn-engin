#include "EditorLayoutIO.h"

#include "core/Logger.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <fstream>

namespace editor {

namespace {
using json = nlohmann::json;

constexpr const char* kDefaultPath = "config/editor_layout.json";
// 2026-10-21 v1 → v2：分栏树的**节点语义**换了（左栏从 Hierarchy/Content
// 变成模式栏；右栏变成 Hierarchy 上下 Inspector）。三个节点的 ratio 数组
// 长度没变，但 v1 存档里的数字放到新树上会得到一套四不像的布局（左栏 50%
// 宽、视口挤成一条）—— 所以版本不符直接当"没有存档"，回出厂布局。
// 代价只有一次：用户自己拖过的比例丢掉一次。
// 2026-11-17 v2 → v3：分栏树从「定长 3 节点」升级为「可运行时切分」，
// 落盘新增 tree[]（拓扑 + 全部节点的比例 / 分组）。
// ⚠ 与 v1→v2 不同，这次**不整份作废**：v2 文件没有 tree[] 就是出厂 3 节点
//   树，语义完全兼容，直接按老路径读。用户拖过的比例一次都不丢。
constexpr int kFormatVersion = 3;
constexpr int kMinCompatibleVersion = 2;

// 偏好存档**单独**的 schema 版本（布局继续用 kFormatVersion，互不牵连）。
// 为什么要它：`editor_prefs.json` 里的键会**逐键覆盖**出厂默认值，所以只要
// 出厂默认变过一次，老存档就会把新默认"顶掉" —— 用户看到的就是"你改了个
// 寂寞"（2026-10-17 实况：存档里 snap.move=0 / grid.extent=60 把"吸附默认
// 全开"和"栅格放大到 500m"两条改动全盖没了）。加一版 → 老存档不再认，
// 出厂默认生效一次；用户随后改的任何值照常落盘。
constexpr int kPrefsVersion = 2;
} // namespace

bool editorLayoutAutomationRun() {
    return std::getenv("MYVK_FRAMES") != nullptr ||
           std::getenv("MYVK_NO_WINDOW_SAVE") != nullptr;
}

// P1-③：折叠状态持久化是 opt-in。默认关闭时布局文件的形状与 v3 完全相同，
// 196 例回归和所有手写 layout 夹具都不受影响。
bool inspectorStatePersistEnabled() {
    const char* p = std::getenv("MYVK_EDITOR_INSP_PERSIST");
    return p != nullptr && p[0] == '1';
}

// MYVK_EDITOR_LAYOUT 是否被**显式**指定（非空）。
bool editorLayoutPathExplicit() {
    const char* p = std::getenv("MYVK_EDITOR_LAYOUT");
    return p != nullptr && p[0] != '\0';
}

std::string editorLayoutPath() {
    if (const char* p = std::getenv("MYVK_EDITOR_LAYOUT")) {
        if (p[0] != '\0') return p;
    }
    return kDefaultPath;
}

bool loadEditorLayoutFrom(const std::string& path, LayoutState& out) {
    std::error_code ec;
    if (!std::filesystem::exists(path, ec) || ec) return false;

    std::ifstream in(path, std::ios::binary);
    if (!in) return false;

    json j;
    try {
        in >> j;
    } catch (const std::exception& e) {
        VK_LOG_WARN("Editor layout: '%s' 解析失败（%s），改用出厂布局", path.c_str(),
                    e.what());
        return false;
    }
    if (!j.is_object()) return false;

    // v3 接受 v2（平滑迁移：v2 只是没有 tree[]，走默认 3 节点树即可）。
    // 更早的 v1 语义已换过一次，仍然整份作废（见 kFormatVersion 上方注释）。
    const int version = j.value("version", 0);
    if (version != kFormatVersion && version != kMinCompatibleVersion) {
        VK_LOG_INFO("Editor layout: '%s' 版本 %d 不兼容（支持 %d / %d），改用出厂布局",
                    path.c_str(), version, kMinCompatibleVersion, kFormatVersion);
        return false;
    }

    LayoutState s;

    // ---- panels ----
    if (j.contains("panels") && j["panels"].is_array()) {
        for (const auto& it : j["panels"]) {
            if (!it.is_object()) continue;
            const auto idIt = it.find("id");
            if (idIt == it.end() || !idIt->is_string()) continue;
            s.panels.emplace_back(idIt->get<std::string>(),
                                  it.value("open", true));
        }
    }

    // ---- workspace ----
    s.workspace = j.value("workspace", std::string("level"));

    // ---- split ----
    if (j.contains("split") && j["split"].is_array()) {
        const auto& arr = j["split"];
        const int n = static_cast<int>(arr.size());
        for (int i = 0; i < kLayoutSplitNodes && i < n; ++i) {
            const json& n0 = arr[static_cast<size_t>(i)];
            if (!n0.is_object()) continue;
            s.splitRatio[i] = n0.value("ratio", 0.0f);
            s.splitCollapsed[i] = n0.value("collapsed", false);
            s.splitSaved[i] = n0.value("saved", 0.30f);
        }
    }

    // ---- slots（E29-1：叶子 → 面板）----
    // 形状：{"slots": [{"a": ["modes"], "b": []}, ...]}，数组长度 = 节点数。
    // 缺这一段 = 老文件 = 保持默认树（**不覆盖**，所以读回来与改造前一致）。
    if (j.contains("slots") && j["slots"].is_array()) {
        const auto& arr = j["slots"];
        const int n = static_cast<int>(arr.size());
        for (int i = 0; i < kLayoutSplitNodes && i < n; ++i) {
            const json& n0 = arr[static_cast<size_t>(i)];
            if (!n0.is_object()) continue;
            for (int side = 0; side < 2; ++side) {
                const char* key = (side == 0) ? "a" : "b";
                if (!n0.contains(key) || !n0[key].is_array()) continue;
                for (const auto& it : n0[key]) {
                    if (it.is_string()) {
                        s.slotGroups[i][side].push_back(it.get<std::string>());
                    }
                }
            }
        }
    }
    s.viewportLayout = j.value("viewportLayout", 0);
    s.viewMode = j.value("viewMode", 0);
    s.maximized = j.value("maximized", std::string(""));
    s.inspTab = j.value("inspTab", std::string("object"));

    if (j.contains("recent") && j["recent"].is_array()) {
        for (const auto& it : j["recent"]) {
            if (it.is_string()) s.recent.push_back(it.get<std::string>());
        }
    }

    // P1-③：只在显式 opt-in 下读这两段，老文件没有它们就是空状态。
    if (inspectorStatePersistEnabled()) {
        if (j.contains("sectionOpen") && j["sectionOpen"].is_array()) {
            for (const auto& it : j["sectionOpen"]) {
                if (!it.is_object()) continue;
                const std::string key = it.value("key", std::string());
                if (key.empty()) continue;
                s.sectionOpen.emplace_back(key, it.value("open", false));
            }
        }
        if (j.contains("mruCommands") && j["mruCommands"].is_array()) {
            for (const auto& it : j["mruCommands"]) {
                if (it.is_string()) s.mruCommands.push_back(it.get<std::string>());
            }
        }
    }

    // 防御：比例非法（NaN / 负 / >1）时退回默认，不让坏文件把布局搞成 0 宽
    for (int i = 0; i < kLayoutSplitNodes; ++i) {
        const float r = s.splitRatio[i];
        if (!(r >= 0.0f && r <= 1.0f)) s.splitRatio[i] = 0.0f;
        const float v = s.splitSaved[i];
        if (!(v > 0.0f && v <= 1.0f)) s.splitSaved[i] = 0.30f;
    }

    // ---- tree（v3：完整树拓扑）----
    // 空 = v2 老文件 = 出厂 3 节点树。调用方（EditorApp）据此选择
    // importTree 还是老的 split[]/slots[] 路径。
    if (j.contains("tree") && j["tree"].is_array()) {
        for (const auto& jn : j["tree"]) {
            if (!jn.is_object()) continue;
            LayoutNodeState n;
            n.dir = jn.value("dir", 0);
            n.a = jn.value("a", -1);
            n.b = jn.value("b", -1);
            n.ratio = jn.value("ratio", 0.5f);
            n.minA = jn.value("minA", 0.0f);
            n.minB = jn.value("minB", 0.0f);
            n.collapsed = jn.value("collapsed", false);
            n.savedRatio = jn.value("saved", 0.30f);
            n.autoRatio = jn.value("autoRatio", true);
            n.activeA = jn.value("activeA", 0);
            n.activeB = jn.value("activeB", 0);
            if (jn.contains("groupsA") && jn["groupsA"].is_array())
                for (const auto& v : jn["groupsA"])
                    if (v.is_number_integer()) n.groupA.push_back(v.get<int>());
            if (jn.contains("groupsB") && jn["groupsB"].is_array())
                for (const auto& v : jn["groupsB"])
                    if (v.is_number_integer()) n.groupB.push_back(v.get<int>());
            s.tree.push_back(std::move(n));
        }
        s.rootNode = j.value("root", 0);
    }

    s.valid = true;
    out = std::move(s);
    VK_LOG_INFO("Editor layout: loaded '%s' (v%d workspace=%s panels=%zu tree=%zu)",
                path.c_str(), version, out.workspace.c_str(), out.panels.size(),
                out.tree.size());
    return true;
}

bool saveEditorLayoutTo(const std::string& path, const LayoutState& s) {
    json j;
    j["version"] = kFormatVersion;

    json panels = json::array();
    for (const auto& kv : s.panels) {
        panels.push_back(json{{"id", kv.first}, {"open", kv.second}});
    }
    j["panels"] = std::move(panels);

    j["workspace"] = s.workspace;

    json split = json::array();
    for (int i = 0; i < kLayoutSplitNodes; ++i) {
        split.push_back(json{{"ratio", s.splitRatio[i]},
                             {"collapsed", s.splitCollapsed[i]},
                             {"saved", s.splitSaved[i]}});
    }
    j["split"] = std::move(split);

    // 叶子映射（E29-1）。**只在非空时写** —— 默认树不落盘，这样"用户没动过
    // 布局"的文件与改造前逐字节相同，老读者的 diff 是零。
    {
        bool any = false;
        for (int i = 0; i < kLayoutSplitNodes && !any; ++i)
            any = !s.slotGroups[i][0].empty() || !s.slotGroups[i][1].empty();
        if (any) {
            json slots = json::array();
            for (int i = 0; i < kLayoutSplitNodes; ++i) {
                slots.push_back(json{{"a", s.slotGroups[i][0]},
                                     {"b", s.slotGroups[i][1]}});
            }
            j["slots"] = std::move(slots);
        }
    }
    j["viewportLayout"] = s.viewportLayout;
    j["viewMode"] = s.viewMode;
    j["maximized"] = s.maximized;
    j["inspTab"] = s.inspTab;
    j["recent"] = s.recent;

    // P1-③：opt-in 且状态非空时才追加这两段；默认路径下文件形状不变。
    if (inspectorStatePersistEnabled() && !s.sectionOpen.empty()) {
        json arr = json::array();
        for (const auto& kv : s.sectionOpen)
            arr.push_back(json{{"key", kv.first}, {"open", kv.second}});
        j["sectionOpen"] = arr;
    }
    if (inspectorStatePersistEnabled() && !s.mruCommands.empty())
        j["mruCommands"] = s.mruCommands;

    // v3：完整树拓扑。tree[] 为空时**不写这段**，文件与 v2 形状一致 ——
    // 老版本引擎读到新文件也不会把它当坏档。
    if (!s.tree.empty()) {
        json arr = json::array();
        for (const LayoutNodeState& n : s.tree) {
            arr.push_back(json{{"dir", n.dir}, {"a", n.a}, {"b", n.b},
                               {"ratio", n.ratio}, {"minA", n.minA},
                               {"minB", n.minB}, {"collapsed", n.collapsed},
                               {"saved", n.savedRatio},
                               {"autoRatio", n.autoRatio},
                               {"groupsA", n.groupA}, {"groupsB", n.groupB},
                               {"activeA", n.activeA},
                               {"activeB", n.activeB}});
        }
        j["tree"] = std::move(arr);
        j["root"] = s.rootNode;
    }

    std::error_code ec;

    const std::filesystem::path p(path);
    if (p.has_parent_path()) {
        std::filesystem::create_directories(p.parent_path(), ec);
        if (ec) {
            VK_LOG_WARN("Editor layout: 建目录失败 '%s': %s",
                        p.parent_path().string().c_str(), ec.message().c_str());
            return false;
        }
    }

    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) {
        VK_LOG_WARN("Editor layout: 打不开写入目标 '%s'", path.c_str());
        return false;
    }
    out << j.dump(2) << "\n";
    if (!out) {
        VK_LOG_WARN("Editor layout: 写入失败 '%s'", path.c_str());
        return false;
    }
    VK_LOG_INFO("Editor layout: saved '%s' (workspace=%s)", path.c_str(),
                s.workspace.c_str());
    return true;
}

// ============================================================
// E17：偏好落盘
// ============================================================

std::string editorPrefsPath() {
    if (const char* p = std::getenv("MYVK_EDITOR_PREFS_PATH")) {
        if (p[0] != '\0') return p;
    }
    return "config/editor_prefs.json";
}

bool saveEditorPrefs(
    const std::vector<std::pair<std::string, double>>& kv) {
    if (editorLayoutAutomationRun()) return false;   // 写全程禁止
    json j;
    j["version"] = kPrefsVersion;
    json prefs = json::object();
    for (const auto& it : kv) prefs[it.first] = it.second;
    j["prefs"] = prefs;

    const std::string path = editorPrefsPath();
    std::error_code ec;
    std::filesystem::create_directories(
        std::filesystem::path(path).parent_path(), ec);
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) {
        VK_LOG_WARN("Editor prefs: 打不开写入目标 '%s'", path.c_str());
        return false;
    }
    out << j.dump(2) << "\n";
    if (!out) {
        VK_LOG_WARN("Editor prefs: 写入失败 '%s'", path.c_str());
        return false;
    }
    VK_LOG_INFO("Editor prefs: saved '%s' (%zu keys)", path.c_str(),
                kv.size());
    return true;
}

bool loadEditorPrefs(std::vector<std::pair<std::string, double>>& out) {
    // 显式路径 → 读放行（与布局同一条规则）
    const bool explicitPath = std::getenv("MYVK_EDITOR_PREFS_PATH") != nullptr;
    if (editorLayoutAutomationRun() && !explicitPath) return false;

    const std::string path = editorPrefsPath();
    std::ifstream in(path, std::ios::binary);
    if (!in) return false;   // 没有存档 = 第一次启动，保持出厂值

    try {
        json j = json::parse(in);
        if (!j.is_object() || !j.contains("prefs") ||
            !j["prefs"].is_object())
            return false;
        // 老 schema（或无版本号）→ 整份作废，回到出厂默认（见 kPrefsVersion
        // 的注释）。**不能只删几个键** —— 出厂默认一变，旧值的语义就不可信了。
        if (!j.contains("version") || !j["version"].is_number() ||
            j["version"].get<int>() < kPrefsVersion) {
            const std::string seen =
                j.contains("version") ? j["version"].dump() : std::string("none");
            VK_LOG_INFO("Editor prefs: '%s' 是旧 schema（version=%s，需要 %d）"
                        "→ 作废，改用出厂偏好",
                        path.c_str(), seen.c_str(), kPrefsVersion);
            return false;
        }
        out.clear();
        for (auto it = j["prefs"].begin(); it != j["prefs"].end(); ++it) {
            if (it.value().is_number())
                out.emplace_back(it.key(), it.value().get<double>());
        }
        VK_LOG_INFO("Editor prefs: loaded '%s' (%zu keys)", path.c_str(),
                    out.size());
        return true;
    } catch (const std::exception& e) {
        VK_LOG_WARN("Editor prefs: '%s' 解析失败（%s），改用出厂偏好",
                    path.c_str(), e.what());
        return false;
    }
}

// ============================================================
// 默认路径入口（严格保留 E04/E05 的自动化守卫）
// ============================================================
// ⚠ 上面那两条 ...From / ...To 是**显式路径**版本，不带守卫，供用户主动
//   Save As / Apply 调用。默认路径的读写仍然守着「自动化运行不读不写」，
//   否则一次回归跑完就会把测试布局写成用户的布局，196 例像素基线全废。
bool loadEditorLayout(LayoutState& out) {
    if (editorLayoutAutomationRun() && !editorLayoutPathExplicit()) return false;
    return loadEditorLayoutFrom(editorLayoutPath(), out);
}

bool saveEditorLayout(const LayoutState& s) {
    if (editorLayoutAutomationRun()) return false;
    return saveEditorLayoutTo(editorLayoutPath(), s);
}

// ============================================================
// 命名工作区预设（P0 2026-11-17）
// ============================================================
// 与单份 config/editor_layout.json 分开：那一份是「上次会话」，会被每次
// 关机覆盖；命名预设是用户主动保存的已知良好基准，可以多份、可导入导出。
std::string workspacePresetDir() { return "config/workspaces"; }

bool validWorkspacePresetName(const std::string& name) {
    if (name.empty() || name.size() > 64) return false;
    for (const unsigned char c : name) {
        if (!(std::isalnum(c) || c == '_' || c == '-')) return false;
    }
    return true;
}

std::string workspacePresetPath(const std::string& name) {
    return workspacePresetDir() + "/" + name + ".json";
}

std::vector<std::string> listWorkspacePresets() {
    std::vector<std::string> out;
    std::error_code ec;
    const std::filesystem::path dir(workspacePresetDir());
    if (!std::filesystem::exists(dir, ec)) return out;
    for (const auto& e : std::filesystem::directory_iterator(dir, ec)) {
        if (ec) break;
        if (!e.is_regular_file()) continue;
        if (e.path().extension() != ".json") continue;
        const std::string stem = e.path().stem().string();
        if (validWorkspacePresetName(stem)) out.push_back(stem);
    }
    std::sort(out.begin(), out.end());
    return out;
}

bool saveWorkspacePreset(const std::string& name, const LayoutState& s) {
    if (!validWorkspacePresetName(name)) {
        VK_LOG_WARN("Workspace preset: 非法名字 '%s'（只允许字母数字 _ -）",
                    name.c_str());
        return false;
    }
    return saveEditorLayoutTo(workspacePresetPath(name), s);
}

bool loadWorkspacePreset(const std::string& name, LayoutState& out) {
    if (!validWorkspacePresetName(name)) return false;
    return loadEditorLayoutFrom(workspacePresetPath(name), out);
}

bool removeWorkspacePreset(const std::string& name) {
    if (!validWorkspacePresetName(name)) return false;
    std::error_code ec;
    const bool ok = std::filesystem::remove(workspacePresetPath(name), ec);
    if (ec || !ok) return false;
    VK_LOG_INFO("Workspace preset: removed '%s'", name.c_str());
    return true;
}

} // namespace editor
