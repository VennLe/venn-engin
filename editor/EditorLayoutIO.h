#pragma once
// ============================================================
// editor/EditorLayoutIO —— 编辑器布局落盘 / 读回（E04 + E05 的持久化面）
//
// 落盘内容（一个 json，够小、够稳）：
//   panels[]        面板显隐（id → bool，与 PanelRegistry 的 kPanels 对账）
//   workspace       当前工作区 id（level / rendering / …）
//   split[]         分栏树每个节点的比例 + 折叠态
//   viewportLayout  视口布局（single / 2v / 2h / quad）
//   viewMode        渲染视图模式（lit / unlit / normal / …）
//   maximized       被最大化的面板 id（"" = 没有）
//   slots[]         叶子 → 面板（E29-1；缺省 = 默认树）
//
// ------------------------------------------------------------
// 两条硬规则（和 core/WindowGeometry 同一套）
// ------------------------------------------------------------
// 1) **自动化运行绝不读、绝不写**。跑回归时命令行会设 MYVK_FRAMES 或
//    MYVK_NO_WINDOW_SAVE；只要看到这两个之一，load 直接返回 false、
//    save 直接空转。理由：面板矩形的像素位置进截图断言，任何"上次会话
//    留下的布局"都会让同一份二进制两次跑出不同的图。
// 2) 默认路径 `config/editor_layout.json` 落在**当前工作目录**（`make run`
//    会把 cwd 设到 build/bin，双击 exe 时就是 exe 目录）—— 与
//    editor_window.ini / imgui.ini 保持一致，别分三处。
//    想指定别处：MYVK_EDITOR_LAYOUT=<路径>。
// ============================================================

#include <string>
#include <utility>
#include <vector>

namespace editor {

// 分栏树**默认**节点数（与 SplitLayout::buildDefault 对应：0=根 1=左栏 2=右区）。
// ⚠ P0（2026-11-17）之后它只是「出厂树的长度 / 旧 split[] 数组的长度」，
//   不再是树节点数的上限 —— 树可以多节点，多出来的部分走 tree[] 段。
constexpr int kLayoutSplitNodes = 3;

// ---------------------------------------------------------------- 树拓扑快照
// v3 新增：以前落盘只存「每格的面板」，树结构（谁切谁、方向、比例）是
// buildDefault() 写死的常量。一旦允许运行时切分新格，读盘就必须把拓扑一起
// 带走，否则新增节点会落回 3 节点默认树、面板全错位。
//
// 为什么 groups 存**槽位 int** 而不是面板 id 字符串：这是 SplitLayout 内部
// 状态的逐字快照，槽位值是 PanelRegistry.h 的 LayoutSlot 枚举常量（往面板表
// 中间插一项不会改变已有常量值）。旧 slots[] 段仍按字符串存，两条通道互不
// 影响 —— v2 老文件没有 tree[]，照旧走字符串路径。
struct LayoutNodeState {
    int dir = 0;              // 0 = Horizontal（左右切），1 = Vertical（上下切）
    int a = -1, b = -1;       // 子节点下标，-1 = 叶子
    float ratio = 0.5f;
    float minA = 0.0f, minB = 0.0f;
    bool collapsed = false;
    float savedRatio = 0.3f;
    bool autoRatio = true;
    std::vector<int> groupA, groupB;
    int activeA = 0, activeB = 0;
};

struct LayoutState {
    // 面板显隐（id → 开）。顺序无关，加载时按 id 匹配。
    std::vector<std::pair<std::string, bool>> panels;

    std::string workspace = "level";

    // 每个分栏节点的比例与折叠态（旧 split[] 段，只覆盖前 3 个节点）
    float splitRatio[kLayoutSplitNodes] = {0.0f, 0.0f, 0.0f};
    bool splitCollapsed[kLayoutSplitNodes] = {false, false, false};
    float splitSaved[kLayoutSplitNodes] = {0.30f, 0.50f, 0.60f};

    // v3：完整树拓扑 + 全部节点的比例 / 分组。空 = v2 老文件 = 出厂 3 节点树。
    std::vector<LayoutNodeState> tree;
    int rootNode = 0;

    // 叶子 → 面板 的映射（E29-1）。slots[node][side]，side: 0=A 1=B。
    // **存面板 id 字符串，不存槽位下标** —— 与 inspTab 同一条理由：下标会
    // 随着"往表中间插一个面板"整体漂移，老配置读回来就落到别的面板上。
    // 空 = 用默认树（老文件没有这一段，读回来行为与改造前完全一致）。
    std::vector<std::string> slotGroups[kLayoutSplitNodes][2];
    int viewportLayout = 0;   // 0=single 1=2v 2=2h 3=quad
    int viewMode = 0;         // Renderer::ViewMode 的整数值
    std::string maximized;    // 被最大化的面板 id（"" = 无）

    // Inspector 当前选中的页签。**存的是 id 字符串**（"object" / "material" …），
    // 不是下标 —— 下标会随着"往中间插一个页签"整体漂移，那样老配置读回来
    // 会静默跳到另一个页签上。id 由 InspectorPanel::tabId / tabIndexById 提供，
    // 本文件因此**不需要**认识 InspectorPanel（两边只共享字符串）。
    std::string inspTab = "object";

    // File ▸ Open Recent（最新在前）。落在这里而不是场景文件里，因为它是
    // **编辑器状态**：换台机器打开同一个工程，看见的应该是各自的最近列表。
    std::vector<std::string> recent;

    // ---- P1-③（2026-11-17）：密度与导航的可选持久化状态 ----
    // opt-in：只有 MYVK_EDITOR_INSP_PERSIST=1 时才读写这两段。
    // 不开启时文件形状与 v3 逐字节一致（老脚本手写夹具不受影响）。
    // sectionOpen 按 key 排序落盘，mruCommands 是命令面板最近使用 id。
    std::vector<std::pair<std::string, bool>> sectionOpen;
    std::vector<std::string> mruCommands;

    // 文件里至少出现过一项有效内容（避免"空文件被当成一次合法加载"）
    bool valid = false;
};

// 是否处于自动化运行（读了就破坏确定性）
bool editorLayoutAutomationRun();

// P1-③：折叠状态 / 命令 MRU 落盘是否开启（MYVK_EDITOR_INSP_PERSIST=1）。
// 默认 false —— 布局文件形状与 v3 逐字节一致。
bool inspectorStatePersistEnabled();

// 布局文件绝对/相对路径（可用 MYVK_EDITOR_LAYOUT 覆盖）
std::string editorLayoutPath();

// 读。**文件不存在 / 解析失败** → 返回 false 且完全不改动 out 之外的任何
// 东西（调用方据此保持"出厂默认"）。
//
// ⚠ 自动化运行（MYVK_FRAMES / MYVK_NO_WINDOW_SAVE）下**默认路径不读** ——
//   上一次手动会话留下的布局会把自动化跑出的画面改掉，像素级对照就废了。
//   但显式给了 MYVK_EDITOR_LAYOUT 时**照读**：那是脚本自己指定的文件，
//   不是残留状态；没有这条，"落盘往返"就只能靠人开窗口手验。
bool loadEditorLayout(LayoutState& out);

// 写。失败只打一条 WARN，不抛。
// ⚠ 自动化运行下一律拒写（免得把测试跑出来的布局存成"用户的"）。
bool saveEditorLayout(const LayoutState& s);

// ---- P0（2026-11-17）：显式路径读写 + 命名工作区预设 ----
// 与 loadEditorLayout / saveEditorLayout 的差别：这两条**不带自动化守卫**，
// 因为调用方是「用户主动 Save As / Apply」，不是「一次回归跑完顺手落盘」。
// 默认路径的两个入口仍然严格守着规则 1，196 例回归的确定性不受影响。
bool loadEditorLayoutFrom(const std::string& path, LayoutState& out);
bool saveEditorLayoutTo(const std::string& path, const LayoutState& s);

// 命名预设落在 config/workspaces/<name>.json（与单份 editor_layout.json 分开）。
// name 只接受 [A-Za-z0-9_-]，防止路径穿越。
std::string workspacePresetDir();
std::string workspacePresetPath(const std::string& name);
bool validWorkspacePresetName(const std::string& name);
std::vector<std::string> listWorkspacePresets();
bool saveWorkspacePreset(const std::string& name, const LayoutState& s);
bool loadWorkspacePreset(const std::string& name, LayoutState& out);
bool removeWorkspacePreset(const std::string& name);

// ---- E17：偏好（Preferences）落盘 ----
// 键值对形式（键 = EditorApp 偏好表的稳定 id，如 "fontScale"），
// 落在 config/editor_prefs.json。自动化守卫与布局同一条规则：
// 默认路径在自动化运行下**不读不写**；显式 MYVK_EDITOR_PREFS_PATH
// 时读放行（那是脚本指定的文件，不是残留状态）、写仍禁止。
std::string editorPrefsPath();
bool saveEditorPrefs(const std::vector<std::pair<std::string, double>>& kv);
// 读回全部键值对；文件不存在 / 解析失败 / 自动化运行 → false。
bool loadEditorPrefs(std::vector<std::pair<std::string, double>>& out);

} // namespace editor
