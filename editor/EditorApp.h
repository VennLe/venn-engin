#pragma once
// ============================================================
// editor/EditorApp —— 编辑器应用（继承 core::Application）
//
// 这是把整个编辑器接到引擎主循环上的地方，关键只有两个接缝：
//
//   1) activeScene() override
//      Application::run() 里"更新哪个场景、渲染哪个场景"全部改问它。
//      编辑器在这里返回 EditorContext::activeScene() —— 编辑态或运行态，
//      由 Play 状态决定。引擎其余部分一行都不用改。
//
//   2) renderer().setViewportSize(w, h)
//      由 ViewportPanel 每帧按面板大小设置 → 3D 场景不再直接写交换链，
//      而是写进一张离屏图，再由 ImGui::Image 贴进面板。
//
// 编辑器的职责边界：
//   · onUpdate 里**只有在 Play 态**才跑脚本 —— 而且跑在"运行态副本"上。
//     渲染则通过 activeScene() 直接落到同一个视口，不需要第二个窗口。
//   · 视口导航是**编辑器独有的**：编辑态按 UE 的习惯驾驶相机
//     （按住右键转头 + WASD 飞行、中键平移、滚轮推拉，见 ViewportPanel）。
//     Play 态视口不抢任何键鼠输入 —— 那时相机归游戏自己管。
//   · 全屏：Play 态按 F（或点按钮）会把**编辑器窗口本身**切成真全屏
//     （GLFW 显示器全屏），同时让视口独占整屏；退出时恢复原窗口几何。
//     另有 F11 = 只切窗口全屏（面板照旧），编辑态也能用。
//   · 窗口几何：第一次启动主显示器居中占 70%，之后按上次关闭时的存档恢复
//     （见 core/WindowGeometry）。
//   · 所有面板的绘制顺序、布局矩形、快捷键都在这里统一编排
//
// 快捷键有一条容易踩的交叉线：W / E / R 既是手柄模式切换，又是飞行键。
// 规则是"按住右键（= 正在驾驶相机）时飞行优先"，见 handleShortcuts。
//
// 编辑器是 venn 引擎唯一的应用层产物（曾经还有一个 game/SandboxGame
// 独立示例程序，2026-10-09 按用户要求删除）。engine/ 依然不认识 editor/，
// 依赖方向保持单向。
// ============================================================

#include "core/Application.h"
#include "material/MaterialGraph.h"   // P4：活动材质图桥接需要完整类型
#include <cstdint>
#include "animation/AnimatorSystem.h"
#include "character/ViewRig.h"      // m_playEyeDamp / m_playViewBlend（成员需要完整类型）
// 四态 locomotion（P4）：编辑器 Play 与运行时共用同一份实现
#include "animation/Locomotion.h"
#include "flight/FlightModel.h"     // m_playerFlight：编辑器 Play 的滑翔艇跨帧状态
#include "audio/AudioSystem.h"
#include "script/ScriptRuntime.h"
// A4：`scene::GameFlags m_flags;` 是**按值成员** → 需要完整类型
// （不是 unique_ptr，前向声明不够）。
#include "scene/GameFlags.h"
// P1：特效调度是**按值成员**（`fx::EffectService m_fx;`）→ 需要完整类型。
#include "fx/EffectService.h"
// G19：`scene::LevelStreamer m_levels;` 同上（按值成员）。
#include "scene/LevelStreamer.h"
// C8 导航：`nav::NavSystem m_nav;` 按值成员 → 需要完整类型。
#include "nav/NavSystem.h"
// P0-2 行为树桥层 + 面板（按值成员 / unique_ptr 成员 → 需要完整类型）。
#include "scene/AiRuntime.h"
#include "scene/RealtimeRuntime.h"   // P0-3 冷却 / 秒级状态 / 判定框
#include "scene/InteractionRuntime.h" // P0-4 交互（占用差分 / 规则 / tween）
#include "editor/BehaviorTreePanel.h"
#include "editor/InteractionPanel.h"
// P2：`scene::GameplayRuntime m_gameplay;` 同上（按值成员）。
// ⚠ 这个头会把 `gameplay/Stats.h` / `TurnQueue.h` 带进来 —— 它们只依赖
//   `<string>` / `<vector>`，所以编辑器这边没有额外的编译代价。
#include "scene/GameplayRuntime.h"

#include "ConsolePanel.h"    // E16：m_console 成员需要完整类型（unique_ptr 析构）
#include "NotificationCenter.h"  // E21：m_notifications（同上，unique_ptr 析构）
#include "GpuTimelinePanel.h"    // E25：m_gpuTimeline（同上）
#include "PanelRegistry.h"   // PanelDesc（面板表是 EditorApp 的静态成员）
// 2026-11-05：底部动画坞（摄影表 / 曲线 / 骨骼曲线 / NLA / 时间轴 / 运镜）。
// 头文件刻意不含 imgui.h，所以按值持有它不会把 imgui 拖进每个 TU。
#include "AnimationDock.h"
// E29-2：面板拖拽换位。只放**纯数据**结构（DragInput / PanelDragState），
// 这个头文件仍然不 include imgui.h —— 拖拽的 ImGui 读取全在 .cpp 里。
#include "PanelDragDrop.h"
#include "Toolbar.h"         // EditorHost（菜单里那些"要动引擎"的动作走它）

#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

// 物理世界（R7-1）。只前向声明 —— 完整类型只在本类的 .cpp 里需要，头文件
// 不必把整个 physics 模块拖给每一个 include 它的翻译单元。
//
// ⚠ 必须声明在 `namespace editor` **外面**。写在里面的话就成了嵌套的
//   `editor::physics`，它会把名字查找里外层的 `::physics` 遮住 —— 后果是
//   .cpp 里所有 `physics::xxx` 全部找不到（编译器报的是
//   `"resolveBodyOverlaps" 不是 "editor::physics" 的成员`，看起来像少
//   include，其实是这里多了一层命名空间）。
namespace physics {
class PhysicsWorld;
}

// 脚本引擎（G02 之后住在 engine/script/，namespace 也从 editor 改成 vks）。
// ⚠ 与上面 physics 完全同一条理由：必须声明在 `namespace editor` **外面**，
//   否则会变成嵌套的 `editor::vks`，把外层的 `::vks` 遮住。
namespace vks {
class ScriptEngine;
}

namespace editor {

class EditorContext;
class AgentChannel;      // P0 契约层：常驻 stdio 会话（默认关闭）
class Toolbar;
class ViewportPanel;
class SceneHierarchy;
class InspectorPanel;
class ContentBrowser;
class SplitLayout;
class CharacterWindow;
class PhysicsPanel;
class CinematographyPanel;
class ParticlesPanel;
class QualitySettingsPanel;   // E26
class EnvironmentPanel;       // 2026-11-01：Sky & Atmosphere
class PostVolumePanel;        // 2026-11-02：后处理体积（能力早就有了，缺的是入口）
class AudioMixerPanel;         // 2026-11-02：音频混音台（同上：Mixer 全在，零入口）
class ProjectSettingsPanel;    // 2026-11-02：`game.json` → UI（B3）
class DataTablePanel;          // 2026-11-02：配表（C1）
class LocalizationPanel;       // 2026-11-02：本地化编辑（C2）
class FlagTablePanel;          // 2026-11-02：剧情旗标（A4）
class FxPanel;                 // 2026-11-02：特效面板（P1）
class ScriptDebugPanel;        // 2026-11-02：脚本断点调试（C8）
class LevelPanel;              // 2026-11-02：关卡流送（G19）
class GameplayPanel;           // 2026-11-03：玩法面板（P2，回合队列）
class CardsPanel;              // 2026-11-03：牌堆操作台（P3-3）
class NavPanel;                // 2026-11-04：导航操作台（C8）
// ⚠ 必须是 `struct`（与定义一致）：`class`/`struct` 不一致在 MSVC 上是
//   C4099 警告 + 某些 TU 里直接 LNK2019 —— 本仓踩过。
struct AudioMixerIO;
// 底层类型必须与定义一致（`enum class AudioKnob : int`）。
enum class AudioKnob : int;
class MaterialLibraryPanel;   // 2026-10-24：材质仓库
class DialogueEditorWindow;   // 2026-10-27：剧本编辑器（#310）
class TimelineEditorWindow;   // 2026-10-27：时间轴轨道编辑器（#311）
class CutsceneWizardWindow;   // 2026-11-18：过场一键装配向导
class UiEditorWindow;         // 2026-10-27：UI 编辑器（#312）
class CurveEditorPanel;       // 2026-10-28（R6）：曲线编辑器（Graph Editor）
class DopeSheetWindow;        // 2026-10-28（R8）：动画摄影表（Dope Sheet）
class BoneCurvePanel;         // 2026-10-29（S-D）：骨骼曲线编辑器
class NlaPanel;               // 2026-10-29（R9）：NLA 时间轴
class SaveSlotsPanel;         // 2026-10-31（G17-3 尾巴）：存档槽位面板
class AnimatorGraphPanel;     // 2026-11-01：动画状态机图编辑器
class AnimGraphDebuggerPanel; // 2026-11-11：P2 动画图调试器
class CharacterStudioPanel;   // 2026-11-01：角色制作流程壳
class AssetEditorHost;        // 2026-11-23：材质节点图 P0 的资产编辑器外壳
class LandscapeEditor;        // 2026-10-20：地形编辑模式
class FoliageEditor;          // 2026-10-20：植被编辑模式
// 2026-10-20 晚：下拉里其余 6 个模式（ToolkitEditors.h / .cpp）
class MeshPaintEditor;
class ModelingEditor;
class FractureEditor;
class BrushEditor;
class AnimationEditor;
class PCGEditor;
class WaterEditor;            // 2026-10-21：水体编辑模式
class ParamEditCommand;

// EditorApp 同时实现 EditorHost —— 菜单里那些"要动引擎"的动作
// （切工作区 / 换视图模式 / 读 GPU 型号）都在这里落地。Toolbar 只知道
// "我要切工作区"，不知道它是怎么实现的（见 Toolbar.h 的说明）。
class EditorApp : public core::Application, public EditorHost {
public:
    EditorApp();
    ~EditorApp() override;

    // P4 材质图：把当前编辑器图编译并上传为 GPU 活动程序。
    // core::Application::renderer() 是 protected，AgentCommands / 面板
    // 拿不到，所以在这里开一个最小 public 桥（返回 program 槽，0=失败）。
    std::uint32_t applyActiveMaterialGraph(
        const materialgraph::MaterialGraph& graph, std::uint32_t mask = 0);
    void clearActiveMaterialGraph();

    // ---------------------------------------------------------- EditorHost
    void applyWorkspace(int index) override;
    void saveWorkspace() override;
    void resetWorkspace() override;
    void applyViewportLayout(int layout) override;
    int currentViewportLayout() override;
    void applyViewMode(int mode) override;
    int currentViewMode() override;
    void reloadShaders() override;
    void reloadAssets() override;
    const char* gpuName() override;
    const char* engineVersion() override;

    // ---- P0（2026-11-17）：命名工作区 / 可变布局的命令面 ----
    // 六套出厂预设是编译期常量表、用户只有一份「上次会话」布局；这四条把
    // 「保存成命名基准 / 随时切回去」补齐，tree 拓扑随之一起落盘。
    std::vector<std::string> namedWorkspaces() const;
    bool saveNamedWorkspace(const std::string& name);
    bool applyNamedWorkspace(const std::string& name);
    bool removeNamedWorkspace(const std::string& name);
    // 把某个叶子再切一刀（splitLeaf 的薄封装）。返回新节点下标，-1 = 失败。
    int splitPane(int node, int side, bool vertical);

    // P0 契约层：capture.frame 的帧元数据来源。只读，不改主循环。
    uint64_t editorFrameNumber() const { return m_editorFrames; }

    // ---- 顶栏播放条：前进一帧 ----
    // 语义是"进入暂停（有运行态）后推进一个固定步长"。真正的一帧要走
    // 脚本 → 玩家 → 物理 → 碰撞这条链，全在本类手里，Toolbar 只发意图。
    void stepOneFrame() override;

    // ---- E18 命令面板 ----
    // Help ▸ Command Palette… 与 Ctrl+Shift+P 都落到这里（Toolbar 拿不到
    // 面板状态，所以走 EditorHost 这条窄接口，与 applyWorkspace 一个套路）。
    void showCommandPalette() override;

    // ---- E21 通知历史（Help 菜单入口）----
    // 与 showCommandPalette 同一个理由：Toolbar 拿不到窗口状态位。
    void showNotificationHistory() override;

    // ---- Edit ▸ Duplicate ----
    // 真正的复制在 `SceneHierarchy::duplicateSelection()`（它才知道
    // uniqueName / 一批一次 structuralEdit 那套约定）。Toolbar 只认
    // EditorContext，拿不到 Hierarchy 对象 —— 所以走这条窄接口。
    void duplicateSelection() override;

    // ---- File ▸ Import ▸ Import assets... ----
    // 原生文件对话框在 ContentBrowser 里（`OPENFILENAMEW` + 不覆盖同名
    // 的 uniqueChildPath）。这里只转发"请打开它"这个意图 —— 实际弹窗必须
    // 等本帧 ImGui 数据提交完（ContentBrowser 用 m_importRequest 延后一帧）。
    void requestImportDialog() override;

    // ---------------------------------------------------------- E04 面板表
    // 表本体在 EditorApp.cpp（表项里的 draw 指针要指向本类的私有绘制函数）。
    // 为什么是**静态成员**而不是"自由函数 + friend"：自由函数要拿私有成员
    // 就得 friend，而 friend 声明必须和 PanelRegistry.h 里的声明逐字一致 ——
    // 那种"两处同步"是编译期查不出来的坑。静态成员天然有访问权。
    static const std::vector<PanelDesc>& panelTableVec();
    static std::vector<PanelDesc> buildPanelTable();

    // ---------------------------------------------------------- 底部动画坞
    // 2026-11-05（用户要求）：动画 / 骨骼 / 运镜六张面板合并成编辑器底部
    // 的一条通栏（UE5 Sequencer / Blender Graph Editor 那种摆法），3D 视口
    // 始终完整可见 —— "对着场景调动画"在布局上本来就该成立。
    //
    // 由 `AnimationDock::draw` 调：把第 `tab` 页（AnimationDock 的下标）的
    // 面板画进坞的内容矩形。矩形走 `pushDockHint`（见 PanelDock.h），
    // 所以六张面板自己的代码一行都没改。
    //
    // 为什么是公有：AnimationDock 是"壳"，它认识面板表但不认识本类的成员
    // 对象（m_dopeSheet / m_cinePanel …）。把派发放在这里，壳就不用 friend。
    void drawAnimationDockContent(int tab);

protected:
    void onInit() override;
    void onUpdate(float dt) override;
    void onImGui() override;
    // 窗口还活着时保存窗口几何，供下次启动恢复
    void onShutdown() override;

    // 引擎问"现在该更新/渲染哪一份场景" —— 编辑器的核心接缝
    scene::Scene& activeScene() override;

private:
    void computeLayout();
    void handleShortcuts();

    // Play 态的鼠标捕获同步（P8，2026-10-23）。
    //
    // 三件事，按顺序：
    //   ① ViewportPanel 报告"左键点了视口" → 进入操作态（隐藏 + 锁定光标）
    //   ② 不在 Playing 了 → 强制交还（暂停 / Stop / 崩溃恢复都走这条）
    //   ③ 状态真的变了才去碰 GLFW 与 ImGui（每帧写光标模式会让 GLFW 反复
    //     warp 光标，还会把 discardNextMouseDelta 用光）
    //
    // Esc 的**按键判定不在这里**：它和"退出全屏"抢同一个键，必须和
    // `handleShortcuts` 里那段放在一起用 if/else 分流，否则一帧会既交还
    // 鼠标又退出全屏。
    void updatePlayMouse();

    // 每帧把所有"浮在分栏之上"的窗口矩形喂给分栏器（见 SplitLayout::addOccluder）。
    // 必须排在**所有窗口都画完**之后、handleSplitters 之前调用。
    void collectSplitOccluders();

    // ---------------------------------------------------------- E04 面板表
    // 表项里的 draw 入口（静态薄壳 → 转调到成员函数；表的定义见
    // EditorApp.cpp 的 buildPanelTable）
    static void panelDrawHierarchy(EditorApp& a);
    static void panelDrawContent(EditorApp& a);
    static void panelDrawInspector(EditorApp& a);
    static void panelDrawViewport(EditorApp& a);
    static void panelDrawStats(EditorApp& a);
    static void panelDrawScripts(EditorApp& a);
    static void panelDrawEngine(EditorApp& a);
    static void panelDrawConsole(EditorApp& a);
    static void panelDrawGpuTimeline(EditorApp& a);
    // 2026-10-17 晚新增的三张（底栏托盘可勾选）
    static void panelDrawCharacter(EditorApp& a);
    static void panelDrawPhysics(EditorApp& a);
    static void panelDrawParticles(EditorApp& a);
    // E26：画质档位面板
    static void panelDrawQuality(EditorApp& a);
    // 2026-10-30：运镜面板（Cinematography）
    static void panelDrawCinematography(EditorApp& a);
    // 2026-10-20：编辑模式自带的两张面板（地形 / 植被）
    static void panelDrawLandscape(EditorApp& a);
    static void panelDrawFoliage(EditorApp& a);
    static void panelDrawMeshPaint(EditorApp& a);
    static void panelDrawModeling(EditorApp& a);
    static void panelDrawFracture(EditorApp& a);
    static void panelDrawBrushEdit(EditorApp& a);
    static void panelDrawAnimation(EditorApp& a);
    static void panelDrawPCG(EditorApp& a);
    static void panelDrawWater(EditorApp& a);
    static void panelDrawMaterialLibrary(EditorApp& a);
    // 剧本编辑器：和 Character 一样，窗口对象自己管 open/close，表项只做
    // 显隐同步（真正的 draw 在 drawDialogueEditorWindow 里，每帧无条件跑）
    static void panelDrawDialogueEditor(EditorApp& a);
    // 时间轴编辑器（#311）：与 Script editor 完全同构（窗口对象自己管
    // open/close，表项只做显隐同步），真正的 draw 在 drawTimelineEditorWindow。
    static void panelDrawTimelineEditor(EditorApp& a);
    static void panelDrawCutsceneWizard(EditorApp& a);
    // UI 编辑器（#312）：与上面两个完全同构（窗口对象自己管 open/close，
    // 表项只做显隐同步），真正的 draw 在 drawUiEditorWindow。
    static void panelDrawUiEditor(EditorApp& a);
    static void panelDrawMaterialGraph(EditorApp& a);
    // 曲线编辑器（R6）：同上（窗口对象自己管 open/close），真正的 draw 在
    // drawCurveEditorWindow。
    static void panelDrawCurveEditor(EditorApp& a);
    // 动画摄影表（R8）：与上面四格完全同构，真正的 draw 在
    // drawDopeSheetWindow。
    static void panelDrawDopeSheet(EditorApp& a);
    // 骨骼曲线（S-D）：与上面几格同构，真正的 draw 在 drawBoneCurveWindow。
    static void panelDrawBoneCurve(EditorApp& a);
    // NLA 时间轴（R9）：同样同构，真正的 draw 在 drawNlaWindow。
    static void panelDrawNla(EditorApp& a);
    // 存档槽位（G17-3 尾巴）：同构，draw 在 SaveSlotsPanel 里。
    static void panelDrawSaveSlots(EditorApp& a);
    // 2026-11-01：Sky & Atmosphere（天空 / 云 / 星空）。
    // 与 Quality / Physics 同款：浮动窗口、无快捷键、偶尔打开一次就要看全。
    static void panelDrawEnvironment(EditorApp& a);
    // 2026-11-02：后处理体积。同款浮动面板；相机位置从视口相机取
    // （权重是"相机在不在盒子里"，不是"选中实体"）。
    static void panelDrawPostVolume(EditorApp& a);
    // 2026-11-02：音频混音台。面板不认识 AudioSystem —— EditorApp 每帧
    // 填一份快照进去，面板把"想改哪个旋钮"压回来，这里落到引擎。
    static void panelDrawAudioMixer(EditorApp& a);
    static void panelDrawProjectSettings(EditorApp& a);
    static void panelDrawDataTable(EditorApp& a);
    static void panelDrawLocalization(EditorApp& a);
    // 2026-11-02：剧情旗标（A4）。数据**不住面板里** —— `scene::GameFlags`
    // 是 `m_flags`（与 Game.exe 同一个类），面板只 attach 一个指针。
    static void panelDrawFlags(EditorApp& a);
    static void panelDrawFx(EditorApp& a);
    static void panelDrawGameplay(EditorApp& a);
    static void panelDrawCards(EditorApp& a);
    // 玩法运行时的"拿到就是最新的"入口：attach + 换场景时重建队列。
    scene::GameplayRuntime& gp();
    // 2026-11-02：脚本断点调试（C8）。断点表住在 `ScriptRuntime`，
    // 暂停态住在实例上 —— 面板只显示与转发。
    static void panelDrawScriptDebug(EditorApp& a);
    // 2026-11-02：关卡流送（G19）。流送器住在 EditorApp（它要按 Play 的
    // **运行态副本**加载/卸载），面板只读它的 slot 表。
    static void panelDrawLevels(EditorApp& a);
    // 2026-11-04：导航（C8 · remaining_work §2.3）。网格与代理都住在
    // `m_nav`，面板只读写它；烘网格要射线，所以走 `bakeNav()` 注入 ——
    // 按钮与 `nav.bake` 命令落到**同一个**函数。
    static void panelDrawNavigation(EditorApp& a);
    // 2026-11-01：动画状态机图编辑器（`.anim.json` 的唯一 GUI 入口）。
    static void panelDrawAnimGraph(EditorApp& a);
    static void panelDrawAnimDebugger(EditorApp& a);   // P2
    // 2026-11-01：角色流程壳（步骤条 + 各步状态 + 就地跳转）。
    static void panelDrawCharacterStudio(EditorApp& a);

    // 表驱动派发：遍历表，画所有"开着 + 该画"的面板
    void drawPanels();
    // 画一块"待建设"的占位（表里 draw == nullptr 的非视口面板）
    void drawPlaceholderPanel(int panelIndex);

    // ---------------------------------------------------------- E05 工作区
    // 施加某套工作区：面板显隐 + 分栏比例 + 视口布局 + 视图模式。
    // 只有本类同时拿得到 SplitLayout / Renderer / 面板状态，所以放在这儿。
    // （applyWorkspace / saveWorkspace / resetWorkspace 是 EditorHost 的
    //   实现，声明在上面。）
    // 当前实际布局是否偏离了该工作区的出厂预设（标题栏的 * 号）
    bool workspaceModified();
    // 视图模式名（菜单用）
    static const char* viewModeLabel(int mode);

    // ---------------------------------------------------------- 布局持久化
    // pathOverride 非空时读写命名预设（config/workspaces/<name>.json），
    // 走不带自动化守卫的显式路径 IO；空 = 默认 editor_layout.json。
    bool loadEditorLayoutFromDisk(const char* pathOverride = nullptr);  // onInit
    bool saveEditorLayoutToDisk(const char* pathOverride = nullptr);    // onShutdown
    // 把"视口布局"同步给渲染器（子视口数量）+ 记录日志
    void syncViewportLayout();
    // 让 GLFW 顶层窗口的全屏状态跟上"游戏全屏"逻辑状态。
    // **只在状态发生变化的那一帧动窗口** —— 每帧无条件同步会把 F11
    // （纯窗口全屏）立刻覆盖掉。
    void syncWindowFullscreen();
    // G14-7/8：每帧喂音频 —— 取走试听请求、同步 Play 态声源、推进设备侧。
    void syncEditorAudio(float dt);
    // 2026-11-02（混音台）：
    //   fillAudioMixerIO —— 从 `m_audio` 现取一份快照（增益 / 总线电平 /
    //                       声部数 / 语音串号 / 在播声源），不留状态
    //   applyAudioKnob   —— 把一条"旋钮意图"落到 AudioSystem。**面板与
    //                       控制台命令共用这一个**：分开写两套的后果是
    //                       "命令能改、推子改不动"，而判据只覆盖其中一条
    void fillAudioMixerIO(editor::AudioMixerIO& io);
    void applyAudioKnob(editor::AudioKnob knob, float value);
    // F11：只切窗口全屏（面板照旧），编辑态也能用
    void toggleWindowFullscreen();
    // 把编辑场景立刻落盘到当前场景路径（Ctrl+S 与 Content 工具栏的
    // "Save All" 共用这一条路径 —— 两处各写一遍必然漂移）
    void saveSceneNow();
    // H2（2026-10-31）：崩溃 / 断电自动保存。见 .cpp 里的取舍说明。
    // ⚠ 它**不**覆盖用户的场景文件，只写同目录的 `.autosave.json`。
    void tickAutoSave(float dt);
    void detectStaleAutoSave();
    // 视口"以选中相机预览"（Cinematography ▸ Look through）。
    // 每帧把 `EditorContext::previewCameraGuid()` 指的相机装到视口相机上，
    // 并把它的景深 / 快门写进渲染设置。退出预览时**恢复**进入前的渲染设置。
    // 见 .cpp 里的"为什么必须恢复"。
    void applyPreviewCamera();
    // 把编辑态场景引用到的脚本全部加载 + 编译一遍（只为在面板上暴露错误；
    // 真正执行它们的地方在下面的 runScriptsOn）
    void preloadScripts();
    // 脚本 tick 内核：Run（运行态副本）与动画（编辑场景）共用。
    // `simTime < 0` → 实例自己累加本地时间（仿真态）；否则跟随外部时间轴
    // （动画预览要能拖、能回放）。语义见 `ScriptRuntime.h` 的文件头。
    void tickScripts(scene::Scene& sc, double simTime, float dt, const char* tag,
                     uint64_t& summaryFrame);
    // 每帧在**运行态副本**上执行一遍脚本（只在 Run 态调用）
    void runRuntimeScripts(float dt);
    // 每帧驱动**运行态副本**上的玩家（只在 Run 态、脚本之后 / 碰撞之前调用）：
    // WASD 移动 + 鼠标转视角（第一人称）或环绕轨道相机（第三人称），
    // 并把运行态相机摆到玩家视野 / 轨道位上。第三人称顺带驱动 walk 摆腿。
    void runPlayers(float dt);
    // 编辑器 Play 态的"脚下地面高度"（米）：
    //   · 运行态副本里有可见地形 → 地形高度场（与出包后是同一份算法）；
    //   · 没有地形 → 0（编辑器里那块 0 高度的参考地面）。
    // 只用**竖直方向**（抬脚 / 落地），水平方向仍由碰撞求解负责。
    // ⚠ `radius`：角色足迹半径（默认 0.35 = 胶囊出厂半径）。贴地高度取
    //   **足迹内最高点**（中心 + 前后左右 4 点取 max）—— 只取中心一点时，
    //   斜坡上"前脚"那半边比中心高，模型的脚会插进坡面里（2026-10-23）。
    float editorGroundHeight(float x, float y, float radius = 0.35f) const;
    // 玩家状态探针的分帧计数（PLAYER-STATE 每 30 帧一条，防刷屏）
    int m_playerLogTick = 0;
    // 上一帧的 Play 时间。**只用来判"这是不是新一轮 Play"**（时间倒流
    // = 重新开始），见 runPlayers 开头那段的理由。
    float m_lastPlayTime = 0.0f;
    // Play 态第三人称的平滑臂长（缩短立刻、伸长限速）。跨帧状态，
    // 所以要挂成员而不是局部变量 —— 见 runPlayers 的相机段。
    float m_playArmLen = 0.0f;
    // ---- 视角（2026-11-06）----
    // 眼位阻尼（第一人称跟头骨，压掉动画抖动）与换视角的镜头过渡。
    // 两者都是"这一帧正在发生的事"，只活在内存里。
    character::EyeDamp m_playEyeDamp;
    character::ViewTransition m_playViewBlend;
    // 每帧在**运行态副本**上做碰撞求解（只在 Run 态、脚本之后调用）：
    //   1) 带碰撞体的实体两两分离 —— "不能互相穿过"
    //   2) 相机当成一个球推出碰撞体 —— "相机视角也不允许穿过"
    void runCollision(float dt);
    // 每帧在**编辑场景**上执行脚本（动画 Play 态调用；Pause 不调）
    void runAnimScripts(float dt);
    // 游戏全屏：视口独占整窗，其余面板一律不画。返回是否处于该状态。
    bool drawFullscreenGame();

    void drawStatsPanel();
    void drawScriptPanel();
    void drawEnginePanel();
    // E09 特殊块：生成器表达不了的四小块（动作型控件 / 只读信息），
    // 各自独立成函数，保持 drawEnginePanel 本体是个薄驱动。
    void drawEngineCameras();
    void drawEngineViewMode();
    void drawEngineMsaa();
    void drawEngineClusterStats();
    // E03：设置层级 —— 覆盖链概览 + Export / Reload。
    // 这里只画"层"这一级；每个参数自己的控件仍在各特性块里。
    void drawEngineSettingsIO();
    // E03：把"当前非默认值"写成 config/render.json。
    // `explicitExport=false` = 用户改过参数后的自动保存；true = 面板上的
    // Export 按钮（全默认时也照写，因为那是用户明确要求的）。
    void saveRenderSettings(bool explicitExport);
    // E16：Console 面板（日志汇入 + 表驱动命令）。
    void drawConsolePanel();
    void registerConsoleCommands();
    // E25：GPU 时戳时间轴（甘特图 + 60 帧历史 + 点段联动 Console）。
    void drawGpuTimelinePanel();
    // E21：通知 / 进度 —— 状态栏计数与 toast 的接线（见 NotificationCenter.h）。
    //   ① 打开 Console 并滚到某条日志（点 toast / 历史项的落地）
    void serviceNotificationFocus();
    //   ② 自动化钩子：MYVK_EDITOR_TOAST / MYVK_EDITOR_ASYNC_TASK（第 40 帧起）
    void driveNotificationHooks();
    //   ②b MYVK_EDITOR_TOAST_CLICK=<idx>：第 60 帧"点"那条 toast
    void driveToastClickHook();
    //   ③ 进度条打开时把任务数喂给状态栏锚点
    void logNotificationStatus();
    // E18：把"动作"登记进命令注册表（命令面板 / 快捷键表 / 总览共用一张表）。
    void registerEditorCommands();
    bool& commandPaletteRef() { return m_showCommandPalette; }
    // E17：偏好表驱动（单项重置 / 搜索 / Reset All / 落盘）。
    // ⚠ PrefItem::ptr 返回 void*（指向 float 或 bool，看 isBool）——
    //   设置项的存储分散在 EditorContext / Renderer，地址走访问器拿。
    //
    // 另有一条"选项型"支路（Theme / Language 这类枚举）：`isChoice` 为真时
    // ptr 不再使用，改走 getChoice / setChoice，落盘存的是**下标**。
    struct PrefItem {
        const char* id;        // 稳定键（落盘 + ImGui ID + 搜索文本）
        const char* label;
        const char* category;  // 页名 / 搜索结果分组
        bool isBool;
        float def;             // 出厂默认（重置用；选项型是默认下标）
        float lo, hi;          // Float 档的 UI 范围
        std::function<void*(EditorApp&)> ptr;

        // ---- 选项型（下拉框）----
        // optionCount > 0 时这一项画成下拉：显示 options[i]（过 TR），
        // 取值是下标。两个 lambda 直接操作真正的存储。
        std::function<int()> getChoice;
        std::function<void(int)> setChoice;
        // 改完之后的副作用（换主题要立刻 applyTheme）。可空。
        std::function<void(int)> onChoiceChanged;
        std::vector<const char*> options;   // 英文选项名（语言层负责翻译）
    };
    static const std::vector<PrefItem>& prefsTable();
    void drawPrefRow(const PrefItem& it);
    void applyPrefsFromDisk();
    void savePrefsToDisk();
    // 把当前主题 / 语言真正应用下去（启动读盘后、以及下拉框改动后都要调）
    void applyAppearance();
    bool m_confirmResetAll = false;   // Reset All 的二次确认状态
    // 界面语言是**谁定的**（"system" / "prefs" / "env" / "automation"）。
    // 只给 `EDITOR-LANG lang=… src=…` 那行日志用：没有它，"为什么是中文"
    // 与"为什么是英文"在日志里长得一模一样，而这两个结论的排查方向相反。
    const char* m_langSrc = "system";
    // FeatureUIGen 的参数变更钩子（FTR-UI 日志 + 个别参数的副作用）。
    void onFeatureParamChanged(const char* paramId);
    // E03：用户改过渲染参数 → 需要落盘（"首次改参数时才写文件"）。
    // 用**计数**而不是 bool：拖动滑条时每帧都会回调，用计数才能在
    // 落盘后清干净（bool 会被"落盘那一刻又来一次改动"吃掉）。
    int m_renderSettingsDirty = 0;
    // E19：参数编辑结束 → 推一条可撤销的 ParamEditCommand（500ms 内同一
    // 参数连续编辑合并成一条）。是 FeatureUIGen 的 undo 钩子的落地实现。
    void onFeatureParamUndo(const char* paramId, const void* before,
                            const void* after, std::size_t size);
    void drawStatusBar();
    void drawSettingsPanel();
    // 角色详情窗口（创建第一/第三人称角色时弹出）
    void drawCharacterWindow();
    // 剧本编辑器（#310）：接管 Inspector dialogue 页签的 "Edit script…"
    // 与 View 菜单里的入口，并负责面板勾选 ↔ 窗口 × 的双向同步。
    void drawDialogueEditorWindow();
    // 时间轴编辑器（#311）：同上，入口是 sequence 页签的 "Edit timeline…"。
    void drawTimelineEditorWindow();
    // 过场一键装配向导（2026-11-18）：View/Window 菜单 + 托盘入口。
    void drawCutsceneWizardWindow();
    // UI 编辑器（#312）：入口是 View 菜单 / 托盘 / `MYVK_EDITOR_UIED`。
    // 与另两个资产编辑器不同，它**没有** Inspector 入口 —— UI 文档不是
    // 场景里的组件，没有哪一行能挂一个 "Edit…" 按钮。
    void drawUiEditorWindow();
    // 材质节点图 P0：ContentBrowser 双击 .vmat / View 菜单 / 托盘 /
    // MYVK_MATGRAPH_OPEN 四个入口都汇到这一处，与 drawUiEditorWindow 同构。
    void drawAssetEditorHostWindow();
    // 曲线编辑器（R6）：入口是 View 菜单 / 底栏托盘 / `MYVK_EDITOR_CURVED`。
    // 它**没有** Inspector 入口 —— 曲线是"段的属性"，而 Inspector 的
    // sequence 页签是按组件给的，挂不上"编辑第 2 段的手柄"这种粒度。
    void drawCurveEditorWindow();
    // 动画摄影表（R8）：入口是 View 菜单 / 底栏托盘 / `MYVK_EDITOR_DOPE`，
    // 以及 Character 窗口 Pose 页的 "Dope sheet" 按钮。
    //
    // ⚠ 它比前几个资产编辑器多一个"绑定"形态：Pose Mode 打开时编辑的是
    //   CharacterWindow 内存里那份 `EditClip`（见 DopeSheetWindow.h ⚠⑤），
    //   这时面板表只是显隐开关，数据源由 CharacterWindow 每帧推过来。
    void drawDopeSheetWindow();
    // 骨骼曲线（S-D）：入口是 View 菜单 / 底栏托盘 / `MYVK_EDITOR_BONEC`。
    // 与相机曲线编辑器**不是同一个窗口**（见 BoneCurvePanel.h 开头那段：
    // 手柄归属的根本差别）。
    void drawBoneCurveWindow();
    // NLA 时间轴（R9）：与上面同构。
    void drawNlaWindow();
    // 视口正下方那一行播放条（Run = 运行游戏；Play/Pause/Stop = 动画）。
    //
    // ⚠ 2026-10-17：UI 被用户要求移除，**这个函数不再被调用**（保留实现
    //   是为了将来恢复时不用从 git 里翻）。computeLayout 里 transport 矩形
    //   恒为 0×0，即使误调也画不出来。
    void drawTransportBar();

    // 画底部动画坞。显隐 = 六张面板里有没有一张开着（见 AnimationDock.h），
    // 所以这里没有独立的开关位：面板表的 open 位就是唯一真源。
    void drawAnimationDock();
    // 消费"打开某张动画面板"的一次性请求（Inspector 的 Edit timeline… /
    // `MYVK_EDITOR_TLED`）。**必须排在 computeLayout 之前**：坞的高度是布局
    // 输入，晚一帧就"开了但看不见"；而且坞只画当前那一页，请求留在面板自己
    // 的 draw 里就永远没人取（"此刻没翻到那一页"时）。
    void serviceAnimationDockRequests();

    // ---- 选中轮廓高光（2026-11-05）----
    // 每帧把"当前该描边的实体"写进渲染器。只有**普通选择**方式下才写，
    // 框选 / 套索 / 刷选过程中写空 —— 那三种手势每拖一下都会改选中集合，
    // 描边会跟着闪成一片；而且它们本来就有矩形/套索/刷痕作为可视反馈。
    // 判据与 `editor::isSelectableObject` 无关：这里只回答"描哪些"，
    // 圈得到谁由选择路径负责（见 SelectionModes.h）。
    void syncSelectionOutline();

    // ---- 底部通栏 + Content 抽屉（2026-10-17 布局改造）----
    // 底栏：左侧三个带图标的按钮（内容 / 输出日志 / CMD），右侧资源统计。
    void drawBottomBar();
    // 一个"Logo + 文字"的底栏按钮。active = 对应面板当前是否打开（高亮）。
    bool barButton(const char* id, const char* label, int icon,
                   bool active, const char* tip);

    // ---- 编辑模式（2026-10-20）----
    // 顶栏那颗下拉改的、视口笔刷用的都是它。这里每帧做两件事：
    //   ① 模式变了 → 开关对应的编辑器面板 + 把上一个模式的未落盘改动写完；
    //   ② 未实现的模式（网格体绘制 / 建模 / ...）保持"不假装切过去"。
    void serviceEditMode();
    // 上一帧的编辑模式（差量用）。初值与 EditorContext 一致。
    EditMode m_lastEditMode = EditMode::Select;
    // 自动化：MYVK_EDITMODE=landscape / foliage 启动即进对应模式；
    // MYVK_LANDSCAPE_AUTOCREATE=1 在新场景里自动建一片地形（脚本不必
    // 依赖"点面板按钮"这条含 UI 坐标的路径）。
    bool m_autoCreateTerrain = false;
    bool m_autoCreateDone = false;

    // ---- 底栏面板托盘（2026-10-17 晚）----
    // "CMD 右边一个 +，点开往上弹一列勾选；勾上的面板在 + 右侧出现一个
    //  带 Logo 的按钮，点按开关，按钮右上角的 × 把它移掉"。
    //
    // 托盘按钮的三种结果。用一个枚举而不是三个 bool：调用点的 switch
    // 逼着把"点了按钮"和"点了叉号"分开处理，漏一个编译器就报。
    enum class TrayHit { None = 0, Toggle, Remove };
    TrayHit trayButton(const char* id, const char* label, int icon, bool active,
                       const char* tip);
    // "+" 弹出的勾选列表（向上弹）。每帧无条件提交。
    void drawPanelPicker();
    // 托盘面板的"最小化"状态上报：ImGui 的折叠箭头 / 双击标题栏都会改这个
    // 状态，而它**不产生任何 ImGui 调用**可以挂钩。所以每帧读一次窗口对象，
    // 变了就打一行 PANEL-STATE（自动化据此断言"最小化真的生效了"）。
    void servicePanelTrayState();

    // 浮动面板标题栏右上角的"最小化"按钮（2026-10-17 第四轮）。
    //
    // 用户原话："在 Content 面板这里通过点击 + 打开的所有面板，右上角都要有
    // 可以最小化的按钮，点击最小化即把面板窗口最小化放到 + 按钮右侧原来的
    // 位置上。" —— 也就是收回成底栏那个托盘按钮。
    //
    // 为什么是手工命中 + 手工绘制，而不是塞一个 ImGui 控件：标题栏是 ImGui
    // 在 `Begin()` 内部画完的，面板各自的 `Begin/End` 之外**没有**官方入口
    // 往标题栏里加控件（想加只能整窗换成 NoTitleBar + 自绘标题栏，那会连带
    // 丢掉拖拽 / 折叠 / 双击最大化）。所以这里在**所有面板画完之后**，按窗口
    // 对象算出"关闭 X 左边那一格"，用该窗口自己的 DrawList 画、再手动判命中。
    // 命中前要求 `HoveredWindow == 该窗口`，所以被别的窗口盖住时点不到。
    void drawPanelMinimizeButtons();
    // E29-2：面板标题栏拖拽换位。**必须排在最后**（所有窗口画完之后）——
    // 它要读这一帧真实的 LayoutRects 与鼠标位置，早一帧拿到的是旧矩形，
    // 表现是"拖到一半落点闪一下旧位置"。
    void drawPanelDragLayer();

    // 把某个面板弄到"真的看得见"：清掉托盘的临时收起 + 打开 + 请求焦点。
    // 底栏的 Output Log / CMD 按钮走这条路 —— 上一版直接 `open = !open`，
    // 一旦面板处于"勾着但被收起"的状态，点一下只是把勾取了，屏幕上什么都
    // 不会变，用户看到的就是"点了没反应"。
    void focusPanel(const char* id);
    // 下一帧要 `SetWindowFocus` 的面板 id（空 = 不请求）。窗口还没建起来的
    // 那一帧调 SetWindowFocus 是无效的，所以延后一帧。
    const char* m_focusPanelWant = nullptr;
    // E29-2：拖拽换位的跨帧状态（armed → active → 落下）。
    PanelDragState m_panelDrag;
    // E29-5：角落抓手（两条分隔条的交点）的拖拽态。与 m_panelDrag 并列而
    // 不合并 —— 两者抓的东西不一样（一个抓标题栏、一个抓交点），同一帧
    // 只可能有一个 active，但状态各自独立更不容易互相污染。
    CornerDragState m_cornerDrag;
    // Character 窗口"上一帧是不是开着"。它自己管 `m_open`，点 × 时只改自己
    // 的成员，面板注册表那边还是勾着的 —— 于是下一帧同步逻辑又把它打开，
    // 表现就是"叉号关不掉"。靠这个字段把"用户关的"和"刚被勾上"区分开。
    bool m_characterWasOpen = false;
    // "+" 按钮的屏幕位置（列表要开在它正上方 —— 底栏贴着屏幕底边，
    // 往下弹会直接出屏）。每次画 + 时更新。
    // ⚠ 用 4 个 float 而不是 ImVec2：这个头文件不 include imgui.h（和
    //   SplitLayout::setOccluder 同一条理由）。
    float m_trayPlusX = 0.0f;
    float m_trayPlusY = 0.0f;
    float m_trayBtnH = 24.0f;
    // 上一次上报的（开 / 折叠）状态，按面板表下标。只用来"变化时才打日志"。
    bool m_trayStateOpen[kMaxPanels] = {};
    int m_trayStateMin[kMaxPanels] = {};
    // 抽屉（浮层或停靠，取决于 m_contentDock）。
    void drawContentDrawer();
    // 未停靠时点外部关闭（在所有窗口画完之后调用）。
    void serviceContentDrawerDismiss();

    std::unique_ptr<EditorContext> m_ctx;
    std::unique_ptr<Toolbar> m_toolbar;
    std::unique_ptr<ViewportPanel> m_viewport;
    std::unique_ptr<SceneHierarchy> m_hierarchy;
    std::unique_ptr<InspectorPanel> m_inspector;
    std::unique_ptr<ContentBrowser> m_content;
    // ---- 脚本（S0）----
    // ⚠ **只留一个 tick 内核**：Play（运行态副本）与动画预览（编辑场景）走
    //   同一条 `ScriptRuntime::tick`，区别只在场景与时间源。S0 之前这里是
    //   两份复制粘贴后各自演化的循环 —— 编辑器那份漏接了 HUD/音频，
    //   于是"同一个脚本在编辑器 Play 和 Game.exe 里能力不一样"（P2）。
    std::unique_ptr<vks::ScriptRuntime> m_scriptRuntime;
    // 面板与 preloadScripts 要的资产列表/热重载（按路径共享的那一半）。
    // 裸指针指向 m_scriptRuntime 内部的引擎：生命周期由 runtime 保证。
    vks::ScriptEngine* m_scripts = nullptr;

    // 编辑器里没有 runtime 的 HudModel。但 S0 的"能力一致"要求脚本调
    // setHealth 时**不能静默不响** —— 记一份数值镜像，Scripts 面板显示它。
    // ⚠ 这不是"编辑器也要画血条"：血条是 runtime 的 UI，编辑器只需要
    //   能看见"脚本确实调到了 HUD"。
    struct HudMirror {
        float health = 100.0f;
        int popups = 0;
        float lastPopup = 0.0f;
    };
    HudMirror m_hudMirror;
    std::unique_ptr<SplitLayout> m_split;
    // 2026-10-21：视口顶部那条标签条（浏览器式标签页，见 ViewportTabs.h）。
    // 矩形由 computeLayout 在最后一步从 L.viewport 顶部切出来 —— 于是
    // L.viewport 本身就是"标签条以下的 3D 画面区"，ViewportPanel 一行都不用改。
    // 单独存一份是给 collectSplitOccluders 用的：标签条是独立窗口，
    // 不记进"布局面板"名单就会被当成浮层，把左边的分隔条裁掉一截。
    Rect m_tabBarRect;
    std::unique_ptr<CharacterWindow> m_characterWindow;
    // 2026-10-27：剧本编辑器。它的位置在 CharacterWindow 之后 —— 生命周期
    // 与它同构（构造在 init 里、draw 在 onImGui 末尾）。
    std::unique_ptr<DialogueEditorWindow> m_dlgEditor;
    // 2026-10-27（#311）：时间轴编辑器。生命周期与上面那个同构。
    std::unique_ptr<TimelineEditorWindow> m_tlEditor;
    // 2026-11-18：过场一键装配向导。与上面两个同构。
    std::unique_ptr<CutsceneWizardWindow> m_cutWizard;
    // 2026-10-27（#312）：UI 编辑器。同样与上面两个同构。
    std::unique_ptr<UiEditorWindow> m_uiEditor;
    // 材质编辑器 P0：只读节点图。生命周期与上面几个窗口同构，
    // 显隐由面板表 "matgraph" 那一格唯一驱动（见 drawAssetEditorHostWindow）。
    std::unique_ptr<AssetEditorHost> m_assetHost;
    // 2026-10-28（R6）：曲线编辑器。同样与上面三个同构。
    std::unique_ptr<CurveEditorPanel> m_curveEditor;
    // 2026-10-28（R8）：动画摄影表。生命周期与上面四个同构 —— 但**销毁次序
    // 有要求**：绑定形态下它持有 CharacterWindow 的 `EditClip*`，
    // 而 unique_ptr 成员按"声明的逆序"析构。所以它必须在 m_characterWindow
    // **之后**声明（= 先析构），否则关窗口时 dope sheet 会拿着悬空指针。
    std::unique_ptr<DopeSheetWindow> m_dopeSheet;
    // 2026-10-29（S-D）：骨骼曲线编辑器。与上面几格同构，但它**不**持有
    // CharacterWindow 的指针 —— 它自己从 `.anim.json` 读一份 `EditClip`
    // （"一个文件一个写者"：Pose Mode 打开时两个窗口各自持副本，靠
    //  存盘前的磁盘时间戳比对来避免静默互相覆盖）。
    std::unique_ptr<BoneCurvePanel> m_boneCurve;
    // 2026-10-29（R9）：NLA 时间轴面板。与上面几格最大的不同：它**不持有
    // 数据** —— strip 住在选中实体的 `AnimatorComponent::nlaTracks` 上
    // （跟场景一起落盘），面板每次 draw 都从场景里取，直接改字段。
    std::unique_ptr<NlaPanel> m_nla;
    // 2026-10-17 晚：底栏"+"托盘里的两张功能面板（Physics / Particles）
    std::unique_ptr<PhysicsPanel> m_physicsPanel;
    std::unique_ptr<ParticlesPanel> m_particlesPanel;
    std::unique_ptr<QualitySettingsPanel> m_qualityPanel;   // E26
    // 2026-11-01：天空 / 云 / 星空。构造无副作用，draw 时才读 Renderer。
    std::unique_ptr<EnvironmentPanel> m_envPanel;
    // 2026-11-02：后处理体积。构造无副作用（不读写场景）。
    std::unique_ptr<PostVolumePanel> m_pvPanel;
    // 2026-11-02：音频混音台。构造无副作用（不碰设备）。
    std::unique_ptr<AudioMixerPanel> m_audioPanel;
    // 2026-11-02：项目设置（`assets/game.json`）。构造零 IO ——
    // 读盘发生在第一次 draw（`loadIfNeeded`）或第一条命令里。
    std::unique_ptr<ProjectSettingsPanel> m_projectSettings;
    std::unique_ptr<DataTablePanel> m_dataTablePanel;
    std::unique_ptr<LocalizationPanel> m_localizationPanel;
    // 2026-11-02：旗标表（A4）与脚本断点调试（C8）。构造无副作用 ——
    // 两个面板都是"attach 一个指针"，真正的数据住在下面 m_flags 与
    // m_scriptRuntime 里。
    std::unique_ptr<FlagTablePanel> m_flagPanel;
    std::unique_ptr<FxPanel> m_fxPanel;
    std::unique_ptr<ScriptDebugPanel> m_scriptDbg;
    // 2026-11-02：关卡流送（G19）。面板不拥有流送器 —— 流送要写进"运行态
    // 副本"，而玩家位置只有 EditorApp 知道，所以动词走 `applyLevelAction()`。
    std::unique_ptr<LevelPanel> m_levelPanel;
    // 2026-11-03：玩法面板（P2）。面板不持有场景，只拿 `&m_gameplay`；
    // 队列的 gauge 回填走组件，所以"读档后出手顺序不变"能成立。
    std::unique_ptr<GameplayPanel> m_gpPanel;
    // 2026-11-03：牌堆操作台（P3-3）。与 `m_gpPanel` 同一套路：不持有
    // 场景，只拿 `&m_gameplay`（随机流住在那里 —— 抽牌必须走 gameplay 流，
    // 否则多放一个粒子就会改变下一张抽到的牌）。
    std::unique_ptr<CardsPanel> m_cardsPanel;

    // ---- 剧情旗标（A4）----
    //
    // ⚠ 它与 Game.exe 里的 `m_flags` 是**同一个类**（`scene::GameFlags`），
    //   但在编辑器里是**独立的一份**：编辑器的 Play 是一局临时游戏，
    //   不该与出包后的存档有任何牵连。
    // ⚠ 进入 Play 时清空（= 新开一局），停止后**保留**（可以事后翻看
    //   "刚才那一局到底设了哪些旗标"）。这条规则写在 `verify_flags.py`
    //   B/C 组里，改动要同步。
    scene::GameFlags m_flags;
    // ---- 关卡流送（G19）----
    //
    // 按值成员（与 `m_flags` 同一条理由：它是"这一局"的状态，不是外部服务）。
    // ⚠ 它**只**在 Play 时驱动（`updateLevelStreaming`），编辑态调用
    //   `update()` 会把副关卡的实体加进**编辑场景** —— 而编辑场景一旦加了
    //   东西，`scene.save` 就会把它们写进主场景文件（副关卡从此粘在主场景里）。
    //   所以编辑态只允许"手动 Load/Unload"（那也是加到运行态副本上）。
    scene::LevelStreamer m_levels;
    // 最近一次 `level.manifest` 读的那份清单（面板的 Reload 用它）。
    // 空 = 还没加载过（Reload 按钮点了等于加载默认路径）。
    std::string m_levelManifestPath = "levels/world.vlevels";
    glm::vec3 levelViewerPosition() const;
    void updateLevelStreaming();
    // 动词统一入口（面板按钮与 `level.*` 命令都走它）。
    void applyLevelAction(const char* verb, const std::string& name);
    void reloadLevelManifest(const std::string& path);
    // ---- 导航（C8 · NPC 寻路）----
    //
    // 网格与代理状态都在这里（按值成员，与 `m_levels` 同一条理由：它是
    // "这一局/这一次编辑"的状态，不是外部服务）。
    // ⚠ 编辑态烘网格用的是**当前编辑场景临时建的物理世界**（`bakeNav`），
    //   不是 `m_physics` —— 后者只在 Play 里存在，而"烘一张网格看看形状"
    //   恰恰是编辑时最需要的事。所以编辑态烘焙每次都会建一次世界（几十
    //   毫秒，按钮/命令触发，不在每帧路径上）。
    nav::NavSystem m_nav;
    std::unique_ptr<NavPanel> m_navPanel;
    // ---- P0-2 行为树（2026-12-14）----
    // ⚠ 只在 **Play** 里 tick：编辑态推进行为树会改编辑场景的 Transform
    //   并进 undo 栈（与 `m_nav` 同一条理由）。
    scene::AiRuntime m_ai;
    std::unique_ptr<BehaviorTreePanel> m_aiPanel;
    uint64_t m_aiFrame = 0;   // 编辑器没有渲染帧号，AI 自己数一个（只给脚本的 `frame`）
    void preloadBehaviorTrees();
    void tickAi(float dt);
    std::string behaviorTreeIo(bool save, const std::string& rel, ai::BtTree& tree);
    std::string attachBehaviorTree(scene::Scene& sc, ecs::Entity e, const std::string& rel);
    static void panelDrawBehaviorTree(EditorApp& a);
    // ---- P1-2 交互清单（2026-12-14）----
    // ⚠ 面板**不持有** `m_ia`（与 BehaviorTreePanel 同一条边界）：数据通过
    //   回调注入，按钮与 `interaction.*` 命令因此走**同一个**函数。
    std::unique_ptr<InteractionPanel> m_iaPanel;
    static void panelDrawInteraction(EditorApp& a);
    // 断链查询（Inspector 与清单面板**共用同一个**回调 —— 两边红得不一样
    // 才是最难查的那种错）。
    std::vector<interaction::LinkIssue> linkIssuesOf(ecs::Entity e);
    std::vector<editor::InteractionPanel::Wire> interactionWires();
    // 编辑态的只读接线（`tickInteraction` 只在 Play 里跑 —— 见 .cpp）。
    void ensureInteractionAttached();
    scene::Scene* m_iaLinkScene = nullptr;   // 名字表是为哪个场景建的
    // ---- P0-3 实时玩法（2026-12-14）----
    // ⚠ 同样只在 **Play** 里 tick（编辑态推进会改血量并进 undo 栈）。
    scene::RealtimeRuntime m_rt;
    void tickRealtime(float dt);
    // ---- P0-4 交互（2026-12-14）----
    // ⚠ 同样只在 **Play** 里 tick（编辑态推进会改状态 / 变换并进 undo 栈）。
    scene::InteractionRuntime m_ia;
    void tickInteraction(float dt);
    // 烘一张网格并装进 `sys`。返回一行 `NAV-BAKE …`（面板状态栏与命令回显共用）。
    std::string bakeNav(const nav::NavGridDesc& d, nav::NavSystem& sys);
    // 网格资产存/取（`assets/<rel>`）。返回一行 `NAV-GRID …`。
    std::string navGridIo(bool save, const std::string& rel, nav::NavSystem& sys);
    // 2026-11-01：状态机图编辑器。构造无副作用（不读盘）——
    // 只有 `open(路径)` 才会触发一次加载。
    std::unique_ptr<AnimatorGraphPanel> m_animGraph;
    // P2：动画图调试器（节点权重 / 姿势摘要 / 快照 / Rewind 回放）。
    std::unique_ptr<AnimGraphDebuggerPanel> m_animDebugger;
    std::unique_ptr<CharacterStudioPanel> m_charStudio;
    // 2026-10-31（G17-3 尾巴）：存档槽位面板。只拿 EditorContext。
    std::unique_ptr<SaveSlotsPanel> m_saveSlotsPanel;
    // 2026-10-30：运镜面板。只拿 EditorContext（与 PhysicsPanel 同一条纪律）。
    std::unique_ptr<CinematographyPanel> m_cinePanel;
    // 2026-10-24：材质仓库面板。它要能"把材质设成地形笔刷"，
    // 所以持有一个 LandscapeEditor 裸指针（在构造之后 attach）。
    std::unique_ptr<MaterialLibraryPanel> m_materialLib;
    // 2026-10-20：地形 / 植被编辑模式。它们**不是**普通面板：
    //   · 面板只是它们的 UI，真正干活的是视口里的笔刷；
    //   · 显隐跟顶栏的 EditMode 走（见 serviceEditMode）。
    // 所以由 EditorApp 持有，ViewportPanel 只拿裸指针转发输入。
    std::unique_ptr<LandscapeEditor> m_landscape;
    std::unique_ptr<FoliageEditor> m_foliage;
    // 2026-10-20 晚：下拉里其余 6 个模式的编辑器（见 ToolkitEditors.h）。
    // 与上面两个同一套管理：显隐跟 EditMode 走，视口输入按模式转发。
    std::unique_ptr<MeshPaintEditor> m_meshPaint;
    std::unique_ptr<ModelingEditor> m_modeling;
    std::unique_ptr<FractureEditor> m_fracture;
    std::unique_ptr<BrushEditor> m_brushEdit;
    std::unique_ptr<AnimationEditor> m_animation;
    std::unique_ptr<PCGEditor> m_pcg;
    // 2026-10-21：水体编辑模式（拖出水体 + 水质参数面板）。
    // 与地形/植被同一套管理：显隐跟 EditMode 走，视口输入按模式转发。
    std::unique_ptr<WaterEditor> m_water;
    std::unique_ptr<ConsolePanel> m_console;
    // ---- P0 能力契约层：常驻在线会话（默认 nullptr / 关闭）----
    // ⚠ 只在 --agent / --batch / --cmd / MYVK_EDITOR_AGENT 下构造。
    //   不打开时 onUpdate 里连 tickAgentChannel 的判断都不成立，
    //   既有 211 个 verify_*.py 的启动路径逐位不变。
    std::unique_ptr<AgentChannel> m_agentChannel;
    void tickAgentChannel();
    // E16：MYVK_EDITOR_CONSOLE_CMD 注入命令只执行一次的哨兵。
    // 控制台命令队列的游标（C8 起支持 `@帧号` 分批；见 .cpp 的注释）。
    // ⚠ 以前的 `m_consoleCmdDone`（一次性布尔）已经承载不了"加断点"与
    //   "继续"必须跨帧这件事，换成一个下标。
    std::size_t m_consoleCmdNext = 0;
    bool m_panelsOpenedOnce = false;
    bool m_scriptTabForced = false;
    // E18：命令面板开合位（Ctrl+Shift+P / Help 菜单）
    bool m_showCommandPalette = false;

    // ---- 底栏 / Content 抽屉状态（2026-10-17）----
    // 抽屉高度（像素）。浮层与停靠共用同一个值 —— 勾上 "Dock in layout"
    // 时不该跳一下高度。
    float m_contentDrawerH = 320.0f;
    // "Dock in layout"：勾上 = 抽屉占布局（视口变矮）、点外部不关；
    // 不勾 = 浮层、点外部即关。默认不勾（用户要求）。
    bool m_contentDock = false;
    // 拖拽抽屉上边缘用的活动标志（ImGui 的 InvisibleButton 已经帮我们
    // 处理"按下/拖出/松开"，这里只记起始高度，避免累加漂移）。
    bool m_contentDragging = false;
    float m_contentDragStartH = 0.0f;
    float m_contentDragStartY = 0.0f;
    // 本帧鼠标是否落在抽屉 / 底栏上（点外部关闭要用）。
    bool m_contentDrawerHovered = false;
    bool m_bottomBarHovered = false;
    // 上一帧抽屉里有没有弹层（右键菜单 / 排序菜单）。
    // 用来把"关弹层的那一下点击"和"点面板外部"区分开 —— ImGui 在
    // NewFrame 里就把弹层关掉了，帧末只能靠这个"上帧快照"判断。
    bool m_contentPopupWasOpen = false;

    // ---- E21：通知 / 进度 ----
    std::unique_ptr<NotificationCenter> m_notifications;
    bool m_showNotificationHistory = false;
    // 自动化钩子（MYVK_EDITOR_TOAST / MYVK_EDITOR_ASYNC_TASK）的一次性哨兵
    bool m_notifHookDone = false;
    bool m_toastClickDone = false;
    bool m_taskDemoActive = false;
    bool m_taskDemoCancelled = false;

    // ---- E25：GPU 时戳时间轴 ----
    // 面板自己按帧采样 60 帧历史（GpuTimer 只存最近一帧）。
    std::unique_ptr<GpuTimelinePanel> m_gpuTimeline;
    // MYVK_EDITOR_GPUTIMELINE=1 开面板只做一次
    bool m_gpuTimelineOpenDone = false;

    // ---- E19：设置类改动的撤销（合并窗口）----
    // 同一个参数、500ms 内的连续编辑合并成一条历史。
    // ⚠ m_lastParamCmd 是指向**命令栈持有的对象**的裸指针，用来判断"栈顶
    //   是不是我刚记的那一条"。栈自己负责它的生命周期；这里只在
    //   `topCommand() == m_lastParamCmd` 时才 deref，且还要 id 与时间窗
    //   都对得上 —— 三重条件同时误判的概率可以忽略。
    ParamEditCommand* m_lastParamCmd = nullptr;
    std::string m_lastParamId;
    double m_lastParamTime = 0.0;

    // 热重载扫描节流（每 0.5s 扫一次脚本文件时间戳）
    float m_hotReloadTimer = 0.0f;
    // 上一次同步给 ScriptEngine 的脚本路径集合（变了才重建缓存）
    std::vector<std::string> m_scriptPaths;

    // 运行态已经跑了多少帧（第一帧打一条脚本执行汇总日志，供冒烟测试确认链路）
    uint64_t m_runtimeFrames = 0;
    // 脚本实例表是否已经在"非运行态"里丢过了。
    //
    // 以前这里是"只要不在 Play 就每帧 reset()"，后果有两个，都很隐蔽：
    //   ① **暂停**也会 reset → 恢复时所有脚本从头再来（`wait` 挂在哪全丢）；
    //   ② 编辑态实例表永远是空的 → Instances 面板一帧都画不出行（S5 F1 红）。
    // 现在改成"进非运行态丢一次，然后按**编辑场景**同步一张 Idle 表"：
    // 面板在编辑态就有东西可看，按下 Play 才真正执行（S-D10）。
    bool m_scriptTableDropped = false;
    // C5：实体 TRS 轨道的"本段 Play 已经对齐过播放状态"标记。
    // ⚠ 不能用 `m_runtimeFrames == 0` 代替：那个计数在 **Pause 时也会归零**
    //   （else 分支无条件清），于是"暂停 → 恢复"会被当成新的一段 Play，
    //   机关的播放头被重置回 0 —— 表现是"暂停一下，电梯回到一楼"。
    //   这里的判据是 `usingRuntime()` 的下降沿（真正 Stop 才清）。
    bool m_clipPlaySynced = false;
    // 工程的起始场景（`venn.project.json` 的 `startScene`，资产相对路径）。
    //
    // 启动器 M1/D7：`MYVK_EDITOR_PROJECT` 只告诉我们"打开哪个工程"，工程里
    // 声明了它该打开哪份文档。真正加载仍走既有的 `MYVK_EDITOR_SCENE` 钩子，
    // 这里只是给它一个**默认值**（显式 env 优先）。
    std::string m_projectScene;
    // 动画（编辑场景脚本）的帧计数 —— 与运行态分开，互不干扰。
    // ⚠ 错误去重**不在这里**了：S0 把它搬进了 `ScriptRuntime`
    //   （一份实现，编辑器与 Game.exe 共用），这里只留帧计数打汇总日志。
    uint64_t m_animFrames = 0;
    // 脚本 print() 的滚动日志
    std::vector<std::string> m_printLog;

    // 碰撞求解的详细日志预算。每帧都打的话长时间 Play 会把日志刷爆 ——
    // 但自动化测试又需要看到"到底推开了谁"。折中：前 N 帧逐条打，
    // 之后只每 60 帧打一条汇总。
    //
    // 初值必须是 240 而不是 0：`MYVK_EDITOR_PLAY=1` 是**在启动时**就进
    // Play 的，走不到"回到编辑态"那条复位分支（复位写在那儿）。预算若从
    // 0 起步，第一次 Play 的碰撞会一条日志都不留 —— 求解明明做对了，却
    // 因为"没到每 60 帧的汇总点"而被 `pairs==0` 提前 return 掉。
    // 每次新 Play 开始也会重新灌满（见 EditorApp::onUpdate）。
    int m_collisionLogBudget = 240;
    uint64_t m_collisionFrames = 0;

    // ---- R7-1 物理世界 ----
    // Play 开始时按运行态场景里的 RigidBodyComponent 建一次，之后每帧步进；
    // Stop 时直接丢掉（运行态本来就会被 clear，物理世界跟它同生共死）。
    //
    // 为什么是"Play 才建"而不是常驻：物理世界持有的是**运行态**实体的
    // entity id，编辑态的 id 在每次 Play 时会全部换掉（运行态是重新读一遍
    // 内存 JSON 建出来的）。常驻就得每帧对 id，反而更容易出错。
    std::unique_ptr<physics::PhysicsWorld> m_physics;
    // entity.id → BodyId。写回变换时按它找体；同时保证同帧内不会重复建。
    std::unordered_map<unsigned, unsigned> m_physicsEntityToBody;
    // 一帧最多打几条物理日志（与碰撞日志同一套节流思路）
    int m_physicsLogBudget = 60;
    uint64_t m_physicsFrames = 0;
    // MYVK_PHYS_DUMP=<N>：每 N 帧把每个刚体的名字/位置/速度打一行
    // （`PHYS-BODY ...`）。0 = 关。物理是"结果不对但看不出哪不对"的典型，
    // 有这行才能把数值期望写成断言（见 tools/verify_physics_editor.py）。
    int m_physicsDumpEvery = 0;
    // 按 PhysicsSettings 建世界并把场景里的刚体塞进去（只在 Play 首帧调用）。
    void buildPhysicsWorld();
    // 推进物理并把解算结果写回运行态 TransformComponent。
    void stepPhysics(float dt);
    // 丢掉物理世界（Stop / 退出 Play 时）。
    void destroyPhysicsWorld();
    // P0-5：脚本 / 交互 tween 改了实体变换 → 同一帧把刚体摆过去。
    // 返回 false = 这个实体没有刚体（不是错误）。
    bool syncBodyFromScene(ecs::Entity e);
    // `PHYS-BODY-SYNC` / `PHYS-STATIC-MOVED` 的去重集合（每实体只打一行；
    // tween 每帧都同步，不去重会刷屏）。建 / 毁物理世界时清空。
    std::unordered_set<ecs::EntityId> m_bodySynced;
    std::unordered_set<ecs::EntityId> m_bodyStaticWarned;

    // ---- 骨骼动画（角色链 A0-3）----
    // 推进 `SkinnedMeshComponent::time` 并重算关节矩阵。
    // 在 Play 分支里排在 physics **之前**（A4 的根运动要成为物理的输入）；
    // 非 Play 态传 dt=0 调一次 —— 只刷新姿势、不推进时间，这样拖时间轴
    // 或改 clip 时视口立刻跟着变。
    animation::AnimatorSystem m_animator;

    // ---- 玩家四态动画（P4：编辑器 Play 也要有走路动画）----
    // 每条 PlayerComponent 实体一份游标（entity.id → 状态机）。
    // 放在编辑器而不是组件里：它是**运行态**（不进场景 JSON，Stop 就丢），
    // 塞进 PlayerComponent 会让存档多出一堆"这次 Play 走到第几步"的垃圾。
    //
    // 判据仍然是"真的在动"：速度取本帧位移 / dt，撞墙时位移为 0 → 播 idle。
    std::unordered_map<unsigned, animation::LocomotionRuntime> m_playerLoco;

    // ---- 滑翔艇飞行（星蚀浮岛）：编辑器 Play 侧的跨帧状态 ----
    // 编辑器没有 PlayerController（那是 runtime 的概念），但 Play 必须能
    // 演示"收集星晶 → 解锁滑翔 → 飞去更高的岛"。和 m_playerLoco 同理：
    // 运行态、不进场景 JSON、Stop 就丢；物理走 engine/flight 的同一份纯
    // 函数，避免两宿主各写一套重力/升力而手感漂开。
    std::unordered_map<unsigned, flight::FlightState> m_playerFlight;
    int m_flightLogTick = 0;    // EDIT-FLIGHT 遥测节流（每 30 帧一条）

    // ---- 音频（G14-7/8）----
    // 编辑器自己也要一份：Inspector 的 ▶ 试听、Content 面板双击试听、
    // Play 态的场景音源 —— 三者都走这里。
    //
    // ⚠ 与运行时**不是同一个实例**（没做成单例，见 audio_roadmap §4.2）：
    //   编辑器里"Play 的那份音频"和"编辑器自己的试听"本来就该互不影响
    //   （试听不该被暂停菜单 duck 掉）。
    // ⚠ 设备打不开是正常工况：进 Failed，所有 API 变空操作，按钮点了没声
    //   不是崩溃。
    audio::AudioSystem m_audio;
    std::vector<audio::SourceUpdate> m_audioSrcs;

    // ---- E08：播放倍速（Transport 的 0.25x / 1x / 2x）----
    // 乘在 dt 上（等价于 Unity 的 Time.timeScale / UE 的 Global Time
    // Dilation）。默认 1.0 —— 不碰它时逐帧行为与本功能引入前完全一致。
    float m_timeScale = 1.0f;

    // ---- 底部动画坞（2026-11-05）----
    AnimationDock m_animDock;
    // 坞的高度（**引用**传给 AnimationDock::draw，拖动上边缘会就地改它）。
    // computeLayout 要用它把主体整体让上去 —— 所以它是"布局输入"，
    // 每帧在 computeLayout 里被夹到"主体至少还剩 kMinViewport"。
    float m_animDockH = 300.0f;
    // 坞的矩形（computeLayout 算出，drawAnimationDock 使用）
    Rect m_animDockRect{0.0f, 0.0f, 0.0f, 0.0f};

    // ---- 选中轮廓（2026-11-05）----
    // 上一帧真的喂给渲染器的 id 集合。只用来"变化时打一行日志"
    // （每帧打 SEL-OUTLINE 会把日志刷爆，而自动化脚本只需要知道"变了"）。
    std::vector<std::uint32_t> m_outlineIdsLogged;

    // ---- P1：特效调度 + 打击感（2026-11-02）----
    //
    // `m_fx` 是**唯一**的特效入口：动画事件、脚本动词、面板按钮三者都走它。
    // 宿主实体由它自己建（带 `FxHostComponent`，不进场景文件）。
    fx::EffectService m_fx;

    // ---- P2：玩法状态（2026-11-03）----
    //
    // 与 `m_fx` 同一条纪律：**唯一**入口。Inspector 的 Gameplay 页签改的是
    // 组件字段（真值），这个对象负责"组件 ↔ 数值视图"的往返与回合队列。
    //
    // ⚠ 它**不缓存**任何算好的数值（见 GameplayRuntime.h 文件头）：属性
    //   每帧现算，代价是个位数次乘法，换来的是"面板显示的数"永远等于
    //   "伤害真正用的数"。
    scene::GameplayRuntime m_gameplay;
    // attach 过的场景指针。换场景（进/出 Play、File ▸ Open）时队列要从
    // 新场景的组件重建 —— 不重建的话队列里全是上一个世界的实体 id。
    scene::Scene* m_gpScene = nullptr;

    // P3-1：配表里的卡牌定义（**内容**，不进场景文件）。`gp()` 在换场景时
    // 把它们灌进新场景的所有牌堆。⚠ 它只解析一次 CSV：配表在进程内不变，
    // 而换场景是高频动作（撤销 / 进出 Play）。
    std::vector<gameplay::CardDef> m_cardDefs;
    bool m_cardDefsLoaded = false;

    // 顿帧剩余（**真实秒**）。⚠ 必须用真实 dt 递减 —— 用 `dt * timeScale`
    // 的话自己把倍速压低之后计时器跟着变慢，0.09 秒的停顿会拖到 1.8 秒；
    // 更糟的是写成 `timeScale = 0` 就永远走不完（游戏卡死但渲染正常）。
    float m_hitstopLeft = 0.0f;
    // 顿帧的**可观测状态**（P1-5 的判据全靠这几个数）。
    //
    // ⚠ 为什么必须留这几个计数器：顿帧的三个失败形态在画面上都**长得像正常**
    //   —— ①用 `dt*timeScale` 递减（0.09 秒拖成 1.5 秒）、②写成
    //   `timeScale=0`（永远走不完 = 卡死但渲染正常）、③连击累加（5 连击
    //   = 0.45 秒的卡）。这三种只有"打了多久 / 几帧结束 / 累计请求几次"
    //   这三个数能区分，日志里没有它们就只能靠肉眼感觉"好像有点卡"。
    float m_hitstopTotal = 0.0f;    // 本次顿帧的**请求时长**（取 max，不累加）
    float m_hitstopElapsed = 0.0f;  // 真实累计秒（与 total 比 → 抓 16 倍拖长）
    int m_hitstopFrames = 0;        // 真实帧数（与 90 比 → 抓死锁）
    int m_hitstopReqs = 0;          // 本次窗口内收到几次请求（抓累加）
    // 闪白（强度 0..1 / 剩余 / 总时长 / 颜色）。走 ImGui 背景层叠加，
    // 不新开渲染 pass（见 drawFxOverlay 的注释）。
    float m_flashStrength = 0.0f;
    float m_flashLeft = 0.0f;
    float m_flashTotal = 0.0f;
    glm::vec3 m_flashColor{1.0f, 1.0f, 1.0f};
    // 闪白的真实累计秒（判据用：`end elapsed=` 与 `begin=` 应该对得上）。
    float m_flashElapsed = 0.0f;

    void setupFxSinks();
    // 每帧：同步场景 / 推进回收 / 递减顿帧与闪白。用**真实** dt。
    void tickFx(float realDt);
    // Play 中：把本帧动画事件分派成特效/音效/震屏/顿帧。
    // ⚠ 全仓**只有这一处**消费 `eventsThisFrame()` —— 两处会双重播放。
    void dispatchAnimEventsThisFrame();
    // 闪白叠加（在 3D 之上、ImGui 窗口之下）。
    void drawFxOverlay();

    // ---- 视口"以选中相机预览"：进入前的那份镜头效果 ----
    //
    // ⚠⚠ **必须存一份并还原**。预览会往全局 `CameraEffectSettings` 里写
    //   景深 / 快门，而那是渲染器**唯一**的一份设置：不复原的话，退出预览
    //   之后编辑器视口会永远带着那台相机的浅景深 —— 用户的感受是"关掉预览
    //   之后整个编辑器变模糊了"，且重启才恢复（因为设置还可能被落盘）。
    //   只存**自己写过的**那六个字段，别的（色差 / 暗角 / 体积）一律不碰：
    //   顺手清掉会让"退出预览 = 画面回暖"变成一个谜。
    struct PreviewFxSaved {
        bool valid = false;
        bool dof = false;
        float dofFocus = 6.0f;
        float dofAperture = 1.2f;
        bool motionBlur = false;
        float motionBlurStrength = 1.0f;
        float shutterPosition = 0.0f;
    };
    PreviewFxSaved m_previewFx;
    // 镜头效果日志的签名（只在变化时打一条，与 RuntimeApp 的 `CAM-LENS` 同规矩）
    std::string m_previewLensSig;

    // ---- E05：自动化用"按帧切工作区"序列 ----
    // MYVK_EDITOR_WORKSPACE 只能定"启动时是哪一套"；而 E05 的验收要求
    // "切过去 → 断言 → 切回来 → 复原"，那就得在**同一个会话内**切两次。
    // 所以另有一个序列钩子：
    //     MYVK_EDITOR_WORKSPACE_SEQ="30:debug 60:level"
    // = 第 30 帧切到 debug、第 60 帧切回 level（帧号从 1 起，空格/逗号都能分隔）。
    // 这条钩子只在自动化里用；界面上切工作区走菜单 / Ctrl+Alt+数字。
    struct WsSwitch {
        uint64_t frame = 0;
        int index = 0;
    };
    std::vector<WsSwitch> m_wsSwitch;
    uint64_t m_editorFrames = 0;
    // 解析上面那个序列（坏格式 / 未知工作区 → WARN 后跳过该条，不整体失败：
    // 一个笔误不该让整轮自动化跑不起来）。
    void parseWorkspaceSequence(const char* spec);

    // 已经同步给 GLFW 窗口的全屏状态（边沿检测用，见 syncWindowFullscreen）
    bool m_appliedWindowFullscreen = false;

    // ---- H2 自动保存（2026-10-31）----
    // `m_autoSaveSec` 从 `MYVK_EDITOR_AUTOSAVE_SEC` 读，**0 = 关**。
    // 默认 120 秒：比"一次想事情的停顿"长，比"一下午的编辑"短得多。
    float m_autoSaveSec = 120.0f;
    float m_autoSaveAccum = 0.0f;
    // `MYVK_EDITOR_AUTOSAVE_FORCE=1`：无视 `dirty()` 强制写。
    // ⚠ 这是**只为自动化存在的假钩子**（与 `MYVK_DLG_VOICE_FAKE` 同一条思路）：
    //   无人值守的回归没法"真的去改一下场景"，而不判脏的话自动保存这条
    //   路径就永远走不到 —— "接错了"测不出来。
    bool m_autoSaveForce = false;
};

} // namespace editor
