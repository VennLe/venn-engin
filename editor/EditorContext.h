#pragma once
// ============================================================
// editor/EditorContext —— 编辑器的全局状态与服务
//
// 所有面板（Viewport / Hierarchy / Inspector / ContentBrowser /
// Toolbar）只依赖这一个类，彼此之间不互相引用 —— 面板是可以随便
// 增删的，状态只有一份。
//
// ============================================================
// 一、编辑态 / 运行态分离（本类最重要的职责）
// ============================================================
//
//   编辑器持有**两套** scene::Scene：
//
//     m_editorScene  —— 编辑态。你唯一真正在改的那一份。
//                       它上面**不跑任何游戏逻辑**（没有脚本、没有动画），
//                       所见即所得。
//
//     m_runtimeScene —— 运行态。按下 Play 的那一刻，把编辑态整份
//                       **复制**过来（走内存态 JSON 序列化，见
//                       scene::sceneFromJson）。脚本、动画全部只在这份
//                       副本上跑，并且**渲染在同一个视口里**。
//
//   于是：
//     · Play  → 复制 + 开跑（视口切到运行态，可全屏）
//     · Pause → 冻结运行态的每帧更新，但保留它的全部状态
//     · Stop  → 直接丢弃运行态。编辑态从头到尾**一个字节都没被改过**，
//               所以"停止后回到播放前"是天然成立的，不需要额外
//               做任何回滚 —— 这正是分离机制的价值。
//
//   为什么用"复制"而不是"编辑器里直接跑、停止时用快照还原"：
//     后者要求还原必须完美（组件、层级、句柄、资产指针全都要一致），
//     任何一处遗漏都会污染工程。复制法把风险挡在编辑态之外。
//
//   activeScene() 是唯一的分发点：渲染、拾取、gizmo、面板全都问它要
//   "现在该操作哪一份"，其余代码不需要知道 Play 状态。运行时切到
//   m_runtimeScene —— 于是视口里看到的直接就是游戏画面（同一个离屏
//   渲染链、同一套 ImGui 贴图，不需要第二个窗口）。
//
//   全屏（gameFullscreen）：Play 期间可以让视口**独占整个窗口**
//   （工具栏 / 层级 / 检查器全部不画），按 F 或点右上角按钮切换。
//   从 2026-10-09 起它还多一层含义：**编辑器窗口本身也切成真全屏**
//   （GLFW 显示器全屏，铺满主显示器），所以 70% 的窗口一按按钮就真的
//   铺满整屏。窗口那一侧由 EditorApp::syncWindowFullscreen 负责 ——
//   本类不认识 Window，只保存这个逻辑状态。
//
// ============================================================
// 二、其余职责
// ============================================================
//   · 选择（选中实体 + 选中名字；名字是跨"场景重建"的唯一稳定标识）
//   · 命令栈（撤销 / 重做）
//   · gizmo 的模式 / 坐标系；平移 / 旋转 / 缩放各自的**吸附开关与步长**
//   · 地平面栅格的显示开关（真正的绘制在 render/Renderer 里）
//   · 状态栏文字与瞬时提示
//   · 面板可见性
//   · **编辑态视口的导航灵敏度**（视口右上角 HUD 可编辑，右键 + 滚轮可调）
//
// ============================================================
// 三、视口相机：谁是"游戏视角"，谁是"编辑器视角"
// ============================================================
//   两者共用 scene::Camera 的自由飞行模式，但归属完全不同：
//
//     · 编辑态 → 编辑器视口的导航相机。**完全由编辑器驱动**：视口悬停时
//       按 UE 的习惯操作（按住右键转头 + WASD 飞行、中键平移、单独滚轮
//       推 / 拉，右键 + 滚轮调灵敏度）。它受上面的 navSensitivity 控制。
//
//     · Play 态 → 游戏自己的相机。编辑器**不碰它**：视口在 Play 期间
//       不响应任何键鼠导航，相机怎么动由游戏逻辑决定（脚本 / 播放器）。
//       编辑器只负责把它渲染到视口里，以及全屏切换。
//
//   分清这条界线很重要：上一版把导航做进了 Play 态，但用户的意图是
//   "运行前那个视口要好用，运行后归游戏"。
// ============================================================

#include "Command.h"
#include "EditModes.h"      // 编辑模式（左栏列表：地形 / 植被 / ...）
#include "PanelRegistry.h"  // 面板显隐的权威存储 + panelOpenRef
#include "SelectionModes.h" // 选择方式（Tab 径向菜单：点选 / 框选 / 套索 / 刷选）
#include "Workspace.h"      // WorkspaceManager / ViewportLayout

#include "material/MaterialGraph.h"  // P4：活动材质图回调需要完整类型
#include <cstdint>
#include <functional>
#include <utility>
#include "core/InputMap.h"
// P1：structuralEdit() 是模板，GCC 的 -Wtemplate-body 要求在**模板定义处**
// 就能看到 VK_LOG_* 的声明；以前靠 AssetManager.h 的传递包含偶然成立，
// 现在模板里真的打了日志，必须显式包含。
#include "core/Logger.h"
#include "script/ScriptRuntime.h"  // S5：实例表（只借不拥有）
#include "ecs/Entity.h"
// Scene 是本类的**按值成员**，前向声明不够，必须拿到完整定义
#include "scene/Scene.h"

#include <glm/glm.hpp>

#include "assets/MaterialLibrary.h"

#include <memory>
#include <cstdint>
#include <cstdlib>   // std::getenv（MYVK_UNDO_SNAPSHOT 旁路）
#include <string>
#include <vector>

namespace assets {
class AssetManager;
}
namespace editor {

// 手柄模式（W / E / R 切换，与主流编辑器一致）
//
// 2026-10-17 晚：新增 Select（Q）。用户要求视口工具条按 UE5 的样子给
// "选择 / 平移 / 旋转 / 缩放"四个工具，而"选择"不是一个手柄 —— 它
// 恰好是**没有手柄**的状态：鼠标左键只做点选，选中物体上不出现三轴。
// 把它做成枚举值而不是另一个 bool，是因为工具条是"四选一"的单选组：
// 两个平行状态（"哪个手柄" + "要不要手柄"）会立刻出现"选择模式下手柄
// 还亮着"这种自相矛盾的组合。
//
// ⚠ 所有 `switch (gizmoMode())` 都必须显式写上 Select —— 原来的
//   `default:` 分支是当 Scale 用的，放任 Select 落进去会让"选择模式"
//   画出一把缩放手柄（比没有更糟）。
enum class GizmoMode : int {
    Translate = 0,
    Rotate = 1,
    Scale = 2,
    Select = 3,
};
// 手柄坐标系
enum class GizmoSpace : int { World = 0, Local = 1 };
// 播放状态机
enum class PlayState : int { Stopped = 0, Playing = 1, Paused = 2 };

// 动画控制（编辑态脚本）的独立状态机。与 Run（PlayState）**互斥使用**：
//   Run = 把编辑场景复制成运行态副本跑游戏逻辑（EditorContext::play）；
//   Play/Pause/Stop = 直接在**编辑场景自身**上跑/冻结脚本（当动画用），
//   Stop 用 JSON 快照把场景恢复成按下动画 Play 时的样子。
// 两套状态机的按钮分开放：Run 在播放条绿色按钮，动画三键在它旁边。
enum class AnimState : int { Stopped = 0, Playing = 1, Paused = 2 };

// 面板矩形（像素，屏幕空间）。编辑器没有用 ImGui 的 docking 分支，
// 改成"每帧算一遍矩形、面板各自 FirstUseEver 落位"—— 效果接近，
// 且不依赖 imgui 的具体分支版本。
struct Rect {
    float x = 0.0f;
    float y = 0.0f;
    float w = 0.0f;
    float h = 0.0f;
};

struct LayoutRects {
    // transport = 视口正下方那一行播放条（Run / Play / Pause / Stop），
    // 高度从 viewport 里扣出来 —— 视口的 3D 画面在这行上方结束。
    //
    // ⚠ 2026-10-17 起 transport **不再绘制**（播放条的 UI 被移除，动画相关
    //   入口暂时只留快捷键 / 菜单）。字段保留，值恒为 0×0：EditorLayoutIO
    //   与几个回归脚本还在读它，删字段会让它们编译 / 解析失败。
    //
    // bottom = 状态栏正上方那条通栏（Content / 输出日志 / CMD 三个带图标的
    // 按钮 + 资源条目统计）。高度恒为 kBottomBarH（见 EditorApp）。
    // modes = 2026-10-21 起窗口最左侧那一栏（模式列表 + 当前模式参数）。
    // 它下面再切成两块：上半是 ModeRail 画的 9 行单选，下半是当前模式自己
    // 的 drawPanel()。两块矩形由 ModeRail.h 的 modeRailListRect /
    // modeRailBodyRect 从这一块推出来 —— LayoutRects 里只存整栏，
    // 免得"分栏树多一个叶子"。
    Rect menu, toolbar, hierarchy, content, inspector, viewport, status,
         transport, bottom, modes;
};

// 物理世界的**运行态只读快照**（R7-1）。
//
// 为什么不让 Inspector 直接摸 physics::PhysicsWorld：
//   · 那个对象归 EditorApp 所有，生命周期与 Play 严格绑定（Play 建 / Stop 丢）；
//   · 面板只需要"看一眼现在跑成什么样"，不需要改它 —— 拿一个指针反而
//     会诱导面板去写运行态（那会破坏"Play 期间编辑态零改动"的前提）。
// 所以 EditorApp 每帧把统计数灌进来，面板只读。world 为 false 时面板知道
// "物理没在跑"，可以显示原因而不是一片 0。
struct PhysicsRuntimeInfo {
    bool active = false;          // 物理世界当前存在（Play 中且总开关开着）
    int bodies = 0;
    int dynamic = 0;
    int sleeping = 0;
    int manifolds = 0;
    int contactPoints = 0;
    int broadphasePairs = 0;
    int joints = 0;
    float maxPenetration = 0.0f;
    float maxSpeed = 0.0f;
    unsigned long long steps = 0;
    float simTime = 0.0f;
};

class EditorContext {
public:
    // assets 由 Application 持有，编辑器只借用（与 Scene 共享同一份资源缓存）
    explicit EditorContext(assets::AssetManager& assets);

    assets::AssetManager& assets() { return m_assets; }

    // ---------------------------------------------------------- 材质仓库
    // `assets/materials/library.json`（由 tools/gen_material_library.py 生成）。
    //
    // 惰性加载：构造 / 启动阶段**不碰磁盘**。只有一个入口真的要用仓库时
    // （打开材质面板、地形笔刷要列材质、Inspector 要给网格体挑材质）才读
    // 一次；之后全程命中缓存。失败只打 WARN、返回空库 —— 仓库坏掉不该
    // 让编辑器起不来。
    assets::MaterialLibrary& materialLibrary();
    // 强制重扫（面板上的"刷新"按钮 / 用户手工丢了 .vmat 进来）
    void reloadMaterialLibrary();
    // 仓库"第几次重载"。缩略图缓存靠它失效 —— 换了档（1k → 2k）或
    // 从材质包目录新导入了材质之后，缓存里的图就是旧的了。
    int materialLibraryRevision() const { return m_materialLibraryRevision; }

    // ---------------------------------------------------------- 编辑态场景
    scene::Scene& editorScene() { return m_editorScene; }
    const scene::Scene& editorScene() const { return m_editorScene; }
    scene::Scene& runtimeScene() { return m_runtimeScene; }
    const scene::Scene& runtimeScene() const { return m_runtimeScene; }

    // 当前该渲染 / 该操作的那一份：Play 期间是运行态副本，否则是编辑态。
    // 渲染、拾取、gizmo、面板全都只依赖它 —— 视口因此能在 Play 时直接
    // 显示游戏画面，不需要第二个窗口。
    scene::Scene& activeScene();
    const scene::Scene& activeScene() const;
    bool usingRuntime() const { return m_play != PlayState::Stopped; }

    PlayState playState() const { return m_play; }
    bool isPlaying() const { return m_play == PlayState::Playing; }
    bool isPaused() const { return m_play == PlayState::Paused; }
    bool isEditing() const { return m_play == PlayState::Stopped; }

    void play();    // Stopped → Playing（复制场景）；Paused → Playing
    void pause();   // Playing → Paused
    void stop();    // 任意 → Stopped（丢弃运行态）
    void togglePlayPause();

    // ---- R7-1 物理：运行态只读快照（见 PhysicsRuntimeInfo 的说明）----
    const PhysicsRuntimeInfo& physicsRuntime() const { return m_physicsRuntime; }
    void setPhysicsRuntime(const PhysicsRuntimeInfo& info) {
        m_physicsRuntime = info;
    }

    // ---- 动画（编辑态脚本，见 AnimState 的说明）----
    AnimState animState() const { return m_anim; }
    // 动画是否正在走（只有 Playing；Paused 不走）
    bool animPlaying() const { return m_anim == AnimState::Playing; }
    // 动画是否被"占用"（Playing 或 Paused —— Stop 按钮/互斥判断用）
    bool animActive() const { return m_anim != AnimState::Stopped; }
    void animPlay();    // Stopped → Playing（先拍快照）；Paused → Playing
    void animPause();   // Playing → Paused
    void animStop();    // 任意 → Stopped（用快照恢复编辑场景）
    float animTime() const { return m_animTime; }
    void advanceAnimTime(float dt) { m_animTime += dt; }
    // 时间轴拖拽（scrub）：直接改写时钟读数。脚本读的就是这个值，
    // 所以往回拖 = 让下一帧的脚本看到更小的 time。
    void setAnimTime(float t) { m_animTime = t; }

    // 整个场景被替换（新建 / 打开文件）后调用：清选择、清历史
    void onSceneReplaced();

    // 运行态已经跑了多久（脚本的 time，也用于 HUD 显示）
    float playTime() const { return m_playTime; }
    void advancePlayTime(float dt) { m_playTime += dt; }
    void setPlayTime(float t) { m_playTime = t; }

    // ---------------------------------------------------------- 步幅匹配（A4）
    // Play 时的动画播放速率：`速度 ÷ clip 的自然步速`（见
    // `animation/StrideMatch.h`）。放在 EditorContext 里而不是 EditorHost：
    // 它不改任何引擎状态，只是"下次构造 LocomotionConfig 时填哪个数"，
    // 而角色面板要能当场 A/B 它 —— 这正是"滑 / 不滑"的对照组。
    bool strideMatch() const { return m_strideMatch; }
    void setStrideMatch(bool on) { m_strideMatch = on; }
    float strideMinRate() const { return m_strideMinRate; }
    float strideMaxRate() const { return m_strideMaxRate; }
    void setStrideRateRange(float lo, float hi) {
        m_strideMinRate = lo;
        m_strideMaxRate = hi;
    }
    // 相位速率曲线（A4b）：一圈之内按相位分配播放速度（接触锁定）。
    // 与上面那个开关是**两层**：这个只改"怎么分配"，不改平均速率。
    // 默认关（会改所有循环 clip 的播放头轨迹），面板上可当场 A/B。
    bool strideCurve() const { return m_strideCurve; }
    void setStrideCurve(bool on) { m_strideCurve = on; }

    // ---------------------------------------------------------- 游戏全屏
    // 只在 Play 期间有效：让视口独占整个编辑器窗口（F 键 / 右上角按钮切换），
    // 并且 EditorApp 会把 GLFW 顶层窗口一起切成真全屏。
    bool gameFullscreen() const { return m_gameFullscreen; }
    bool& gameFullscreenRef() { return m_gameFullscreen; }
    void toggleGameFullscreen() { m_gameFullscreen = !m_gameFullscreen; }

    // ---------------------------------------------------------- Play 鼠标捕获
    //
    // 用户要求（P8，2026-10-23）："游戏启动运行后，必须要鼠标左键在 3D 视口
    // 中点击后才能开始和角色交互操作，并且此时鼠标是隐藏不显示的。按下 Esc
    // 键，此时就正常显示鼠标。"
    //
    // 这就是**两态**，与运行时 Game.exe 里 `RuntimeApp::m_mouseCaptured`
    // 完全同一套语义（那边早就实现了，这边 Play 一直缺）：
    //   false = 未操作：光标可见可自由移动，玩家不响应键鼠（WASD / 跳跃 /
    //           视角全冻结），编辑器面板照常可点
    //   true  = 操作中：GLFW_CURSOR_DISABLED（隐藏 + 锁定 + 无限转视角），
    //           ImGui 鼠标被关掉（否则锁在中心的那个"幽灵光标"会去点面板）
    //
    // 为什么状态放在 Context 而不是 EditorApp：ViewportPanel 是**发现**
    // "玩家点了视口"的地方（只有它知道鼠标是否在自己这块矩形里），而
    // EditorApp 是**执行**的地方（它拿得到 Window，能改光标模式）。
    // 两边通过这三个接口对话，谁也不认识谁。
    bool playMouseCaptured() const { return m_playMouseCaptured; }
    void setPlayMouseCaptured(bool on) {
        if (on == m_playMouseCaptured) return;
        m_playMouseCaptured = on;
        m_playCursorDirty = true;   // 让 EditorApp 把光标模式同步下去
    }
    // ViewportPanel：Play 态下左键确实点在视口第一格里 → 请求接管
    void requestPlayMouseCapture() { m_playCaptureRequested = true; }
    bool takePlayMouseCaptureRequest() {
        const bool v = m_playCaptureRequested;
        m_playCaptureRequested = false;
        return v;
    }
    // EditorApp：捕获状态变了没（变了才去碰 GLFW / ImGui，避免每帧写光标模式）
    bool takePlayCursorDirty() {
        const bool v = m_playCursorDirty;
        m_playCursorDirty = false;
        return v;
    }

    // ---------------------------------------------------------- 视口导航灵敏度
    // **编辑态视口**的导航灵敏度：移动与旋转共用一个系数（UE 视口那套）。
    // 默认 1、必须 > 0；视口右上角 HUD 可直接填数字，**按住右键 + 滚轮**
    // 上滑变大 / 下滑变小（单独滚轮是推拉相机，不碰这个值）。
    //
    // 它**不作用于 Play 态** —— 游戏画面里的相机归游戏自己管。
    //
    // ⚠ 2026-10-23（P8）起 Play 态**会**吃键鼠，但只在"已接管"之后
    //   （见下面 playMouseCaptured）：转视角的灵敏度用角色自己的
    //   `PlayerComponent::lookSpeed`，与这个导航系数无关。
    static constexpr float kMinSensitivity = 0.05f;
    static constexpr float kMaxSensitivity = 20.0f;
    float navSensitivity() const { return m_navSensitivity; }
    float& navSensitivityRef() { return m_navSensitivity; }
    void addNavSensitivity(float delta) {
        m_navSensitivity = glm::clamp(m_navSensitivity + delta,
                                      kMinSensitivity, kMaxSensitivity);
    }

    // "基于距离的相机速度"（UE 的 Camera Speed scaled by distance）。
    // 打开后 WASD 的飞行速度随"相机到注视点的距离"线性放大 —— 远景下
    // 拖同样的鼠标不该只挪一厘米。
    //
    // **默认关**：打开它会改变同样一段按键走多远，这是行为变化，必须由
    // 用户显式选。关着时算子恒为 1，飞行速度与改动前逐位一致。
    bool navSpeedScalesWithDistance() const { return m_navSpeedByDistance; }
    bool& navSpeedScaleRef() { return m_navSpeedByDistance; }
    // 当前应乘的距离系数（1 = 不缩放）。夹在 [0.25, 8]，否则贴脸时飞不动、
    // 远景时一按就冲出场景。
    float navDistanceSpeedFactor(float distance) const {
        if (!m_navSpeedByDistance) return 1.0f;
        return glm::clamp(distance / 10.0f, 0.25f, 8.0f);
    }

    // 编辑态相机 = 显式输入（视口用 ImGui 驱动）+ 自由飞行（UE 视口手感）。
    // 相机状态是从 JSON 读回来的，所以**每次场景被重建都要再设一遍**：
    // 新建 / 打开（都走 onSceneReplaced）以及 undo / redo（整场景快照恢复）
    // 之后。漏掉的话表现为"视口导航突然变回老式轨道相机"。
    void applyEditorCameraMode();

    // ------------------------------------------------- 视口"以选中相机预览"
    //
    // 非 0 = 视口锁在这台相机上：机位、镜头（fov/焦距/shift/roll/裁剪面）、
    // 景深与快门都按这台相机来，自由飞行输入被关掉。0 = 自由相机（默认）。
    //
    // 为什么存 **guid** 而不是 `ecs::Entity`：进 Play 会把编辑场景整份复制成
    // 运行态副本（G16 之后 guid 是跨副本稳定的那个键）。存实体句柄的话，
    // "点 Play 时正好开着预览"会锁到运行态里另一个下标不同的实体上 ——
    // 而画面上看起来只是"镜头跳到别处了"。
    //
    // ⚠ 这**不是场景数据**：不进 `.scene.json`、不进存档、不进撤销栈。
    //   它是"我现在怎么看这个世界"，和布局一样属于视图状态。
    std::uint64_t previewCameraGuid() const { return m_previewCamGuid; }
    bool previewing() const { return m_previewCamGuid != 0; }
    void previewCamera(ecs::Entity e);   // 传无效实体 = 退出预览
    void clearPreviewCamera();

    // ---------------------------------------------------------- 选择
    ecs::Entity selection() const { return m_selection; }
    void select(ecs::Entity e);
    // "在 3D 视口里用左键点中的选中" —— 与 select() 的唯一区别是记下了出处。
    // 少数操作只认这种选中（目前是数字键 0 的"落地"，见
    // ViewportPanel::dropSelectionToGround），因为在层级树 / 内容浏览器里
    // 选中的东西并不一定在视口里看得见，"落地"对它没有意义。
    void selectFromViewport(ecs::Entity e);
    void clearSelection();
    bool hasSelection() const;
    bool selectionFromViewport() const { return m_selectionFromViewport; }

    // ---------------------------------------------------------- 选择集（多选，2026-10-27 #316）
    //
    // **`selection()` 的语义一个字没变：它仍然是"主选中项"。**
    // 手柄的坐标系 / Inspector 上半部分 / 状态栏都只认它；单选时集合里就它
    // 一个，于是"多选"这件事对那几处代码是**不可见的** —— 这是本次要的
    // "零破坏"：不改一行既有调用点，只往上加。
    //
    // 为什么主选中项要**单独存**，而不是"集合里的第一个"：
    //   Ctrl 点掉中间那一项之后，集合的顺序会变，"第一个"可能换人 ——
    //   用户没碰任何东西，手柄的本地坐标系却突然转了 90°。主选中项只由
    //   "最后一次点击"决定，这与单选时代完全一致。
    //
    // 不变式（由 .cpp 里那几个入口共同保证，`validateSelection()` 负责修补）：
    //   · 集合为空 ⇔ m_selection 无效
    //   · 集合非空 ⇒ m_selection 一定在集合里
    const std::vector<ecs::Entity>& selectionSet() const { return m_selectionSet; }
    std::size_t selectionCount() const { return m_selectionSet.size(); }
    bool isSelected(ecs::Entity e) const;
    bool multiSelected() const { return m_selectionSet.size() > 1; }

    // Ctrl+点：在集合里加 / 减一项。主选中项 = 刚点的那一项；
    // 取消选中时退回集合里最后一项（集合空了就彻底清空）。
    void selectToggle(ecs::Entity e);
    // Shift+点：把 order 里"上次点的那项 ↔ e"之间的一段全选上。
    // order 必须由**面板**传进来（层级树的可见行顺序）—— 场景里没有
    // "树的顺序"这种东西，只有 HierarchyComponent 的 children 顺序，
    // 而它受过滤 / 折叠影响。让 EditorContext 自己去猜顺序就会和屏幕上
    // 看到的行顺序不一致（Shift 选中的范围"跳过"了明明在中间的行）。
    void selectRange(ecs::Entity e, const std::vector<ecs::Entity>& order);
    // 框选 / 全选：整个集合被替换。主选中项沿用旧值（如果它还在新集合里），
    // 否则取第一个 —— 保证"拖了一次框，手柄不会莫名换坐标系"。
    void selectMany(const std::vector<ecs::Entity>& list);
    void selectAll();
    // 反选：集合 = 全部（同样跳过上锁的）\ 当前集合。
    // 与 selectAll 共用"什么算可选"这一条判据 —— 两处各写一份的话，
    // 迟早出现"全选含 A、反选不含 A"这种自相矛盾。
    void invertSelection();

    // 多选时手柄的支点（世界坐标）= 各成员**世界位置**的 AABB 中心。
    // 单选时就是那个实体的世界位置。
    glm::vec3 selectionPivot();

    // ---------------------------------------------------------- 碰撞体编辑
    // 当前 W/E/R 手柄作用在**哪儿**：
    //   false → 实体的 TransformComponent（常规）
    //   true  → 选中实体身上的 CollisionComponent（点视口里的碰撞框、
    //           或勾 Inspector 里的 "Edit collider" 都会切过来）
    //
    // 为什么放在这里而不是 CollisionComponent 上：它是**编辑器状态**。
    // 存进组件就会被 Play 的整场景复制带进运行态、还会写进场景文件 ——
    // 那两条路都不该关心"编辑器当前在编辑谁"。
    //
    // 选择一变就复位（见 select() / clearSelection()），语义是"这个开关
    // 永远只对当前选中项有效"。
    bool colliderEdit() const { return m_colliderEdit; }
    void setColliderEdit(bool on) { m_colliderEdit = on; }

    // ---------------------------------------------------------- 关节锚点视口拾取（J5-2）
    //
    // 关节的锚点是**刚体局部坐标**，在 Inspector 里手填数字基本等于盲填：
    // 用户看得见盒子的一个角，但那个角在局部坐标里是 (0.5,0.5,-0.5) 还是
    // (0.5,0.5,0.5) 得靠心算。所以给一条"在视口里点一下"的路。
    //
    // 状态为什么放 EditorContext 而不是 InspectorPanel：**发起者在 Inspector
    // （按钮），消费者在 Viewport**。两个面板之间只准通过 EditorContext 说话
    // （见 MEMORY 的"面板间只准依赖 EditorContext"）。放在 Inspector 里就得
    // 让 Viewport 反向去够它 —— 依赖方向反了。
    //
    // ⚠ 它**不是**组件、不进序列化：这是"我现在正在点哪个锚点"的瞬时交互
    //   状态，跟 colliderEdit 同类（那条注释说的理由这里同样成立）。
    enum class AnchorPick : int {
        None = 0,
        Self = 1,    // 正在点 A 端（挂关节的那个实体自己的局部坐标）
        Target = 2,  // 正在点 B 端（target 实体的局部坐标）
    };

    AnchorPick anchorPick() const { return m_anchorPick; }
    ecs::Entity anchorPickEntity() const { return m_anchorPickEntity; }

    // 进入拾取模式。`e` 必须是挂 JointComponent 的那个实体 —— 记下来是为了
    // 在视口里能确认"用户中途换了选中项"（那时拾取应当作废，而不是把锚点
    // 写到另一个实体身上）。
    void beginAnchorPick(AnchorPick which, ecs::Entity e) {
        m_anchorPick = which;
        m_anchorPickEntity = e;
    }
    // 实现放在 .cpp —— 它要打一行日志。**静默取消是最难查的一类**：
    // 拾取状态被"换选中项"顺手清掉时，用户看到的是"点了按钮、点了视口、
    // 什么都没发生"，而日志里一个字都没有。
    void cancelAnchorPick();
    // 拾取完一端后自动接着点另一端（"点两下"）。返回是否还有下一段。
    // 只有 Self 后面跟着 Target；Target 之后结束。**故意不循环回 Self**：
    // 三个来回之后用户就不知道自己在改哪一端了。
    bool advanceAnchorPick();

    // ---- 视口矩形（ViewportPanel 每帧写）----
    //
    // 运行态 Player 的鼠标视角就用"鼠标是否落在视口矩形内"门控。
    //
    // ⚠ 为什么不用 ImGui 的 hover（IsItemHovered / IsWindowHovered）：
    //   本编辑器开了 ImGuiConfigFlags_NavEnableKeyboard。用户一旦用过
    //   键盘，ImGui 会进入 nav 高亮状态，而 ItemHoverable() 里有这么一句
    //       if (g.NavHighlightItemUnderNav && ...) return false;
    //   —— 于是 IsItemHovered() 会**一直**返回 false，直到鼠标重新动过
    //   （NavHighlightItemUnderNav 只在 io.MouseDelta != 0 时才清除）。
    //   结果就是：在运行态按过 Space / WASD 之后，鼠标视角直接失效。
    //   游戏输入不该被 UI 的 nav 状态左右，所以这里改成自己判矩形。
    void setViewportRect(const glm::vec2& pos, const glm::vec2& size) {
        m_viewportPos = pos;
        m_viewportSize = size;
        m_viewportValid = true;
    }
    bool mouseInViewport(const glm::vec2& mouse) const {
        return m_viewportValid && mouse.x >= m_viewportPos.x &&
               mouse.y >= m_viewportPos.y &&
               mouse.x < m_viewportPos.x + m_viewportSize.x &&
               mouse.y < m_viewportPos.y + m_viewportSize.y;
    }
    // 视口像素尺寸。给"取景"类逻辑用（例如地形聚焦要按长宽比算视距）：
    // SplitLayout 下视口常常是竖窄的，同一个视距在 16:9 和 3:4 下装下的
    // 世界宽度差一倍多 —— 固定系数必然有一边是错的。
    glm::vec2 viewportSize() const { return m_viewportSize; }

    // 帧校验：句柄失效时按名字找回，找不回就清空。
    // （撤销删除、Play/Stop 之后都会依赖它把选择"接上"）
    void validateSelection();

    // ---------------------------------------------------------- 预制体（G18）
    //
    // 四个动作都自带"存盘 / 记撤销 / 通知"，面板只负责调用与刷新 ——
    // 否则 ContentBrowser、Hierarchy、Inspector 三处各写一遍，迟早不一致。
    //
    // ⚠ Apply 走的是 `PrefabApplyCommand`（**文件 + 场景**一起回滚），不是
    //   `structuralEdit`：后者管不了磁盘上的 `.vprefab.json`，撤销之后文件
    //   还是新的，下次重载就把改动"复活"了 —— 而屏幕上一切正常。
    bool prefabCreateFromSelection(const std::string& relPath);
    bool prefabApply(ecs::Entity member);
    bool prefabRevert(ecs::Entity member);
    bool prefabInstantiate(const std::string& relPath, const glm::vec3& at);

    const std::string& selectionName() const { return m_selectionName; }

    // ---------------------------------------------------------- 键位绑定（G06）
    // 编辑器**按值持有**一份 `core::InputMap`。
    //
    // 为什么不是"引擎全局单例"：绑定表是**这份工程的数据**（存成
    // `assets/input_map.json`，Game.exe 读同一份）。放进 EditorContext 让
    // 面板只依赖一个入口，也让"改 → 撤销 → 再改"有地方挂。
    //
    // ⚠ 编辑器**从不 poll() 它**。编辑器的键鼠归 core::Input 与各面板自己
    //   （视口导航、快捷键）；这里的实例只是"可编辑的表"，一旦让它开始
    //   采集，两套输入会在同一个窗口上互相抢。
    core::InputMap& inputMap() { return m_inputMap; }
    const core::InputMap& inputMap() const { return m_inputMap; }

    // 脚本实例表（S5）。只借不拥有 —— 真正的对象在 EditorApp 里。
    // ⚠ 允许为空（headless / 自检）：所有读它的地方都要判空。
    vks::ScriptRuntime* scriptRuntime() { return m_scriptRuntime; }
    const vks::ScriptRuntime* scriptRuntime() const { return m_scriptRuntime; }
    void setScriptRuntime(vks::ScriptRuntime* rt) { m_scriptRuntime = rt; }
    // 改过但还没落盘（面板顶部的 * 号）
    bool inputMapDirty() const { return m_inputMapDirty; }
    void setInputMapDirty(bool v) { m_inputMapDirty = v; }

    // 启动时读一次。**读不到 = 保持出厂绑定**（文件不存在是正常状态，
    // 第一次启动/从没改过键位就是这样），不是错误。
    void loadInputMap();
    bool saveInputMap();   // 落盘 + 清 dirty；失败只打 WARN

    // 改动的**唯一**入口：应用 + 入撤销栈（整表 JSON 文本的前后快照）。
    // 面板不许直接调 inputMap().setActionBinding(...) —— 那样改了撤不回。
    //
    // ⚠ 为什么整表快照而不是"精确改一条"：绑定表只有几十条、几百字节，
    //   操作频率是"人按一下键"。精确回滚要处理"这条是新加的/被替换的/
    //   多来源里哪一条"，而快照一行搞定且绝不出错 —— 与 SceneSnapshotCommand
    //   同一个取舍理由。
    bool rebindAction(const std::string& context, const std::string& action,
                      const core::InputBinding& binding);
    bool resetActionBinding(const std::string& context,
                            const std::string& action);
    bool clearActionBinding(const std::string& context,
                            const std::string& action);
    bool resetAllBindings();

    // ---- 键位捕获态（面板写、全局快捷键读）----
    // 捕获期间 `handleShortcuts` 必须整体闭嘴：玩家想把 Jump 绑到 Space，
    // 而 Space 是"运行/暂停" —— 不收手的话点一下 Rebind 就把场景跑起来了。
    bool inputCaptureActive() const { return !m_captureAction.empty(); }
    void beginInputCapture(std::string context, std::string action);
    void endInputCapture();
    const std::string& captureContext() const { return m_captureContext; }
    const std::string& captureAction() const { return m_captureAction; }

    // ---------------------------------------------------------- 撤销栈
    CommandStack& commands() { return m_commands; }
    void undo();
    void redo();

    // 抓一份当前编辑态场景的内存快照（JSON 文本）
    std::string snapshot() const;

    // 结构性编辑：抓 before → 执行 fn → 抓 after → 入栈（不重复执行）。
    // fn 里可以随便增删实体、改父子关系，回滚由整场景快照负责。
    //
    // 时序要点：fn() 当场就把改动生效了（不重建世界，句柄此时仍然有效），
    // 真正的"整场景重建"只发生在之后 undo/redo 触发快照恢复时 —— 那时
    // 旧句柄才会失效，由 undo()/redo() 里的 validateSelection 按名字接回。
    template <typename Fn>
    void structuralEdit(const std::string& name, Fn&& fn) {
        const std::string before = snapshot();
        fn();
        const std::string after = snapshot();
        if (before == after) return;  // 什么都没变，不进历史

        // ---- P1：默认走实体级增量撤销 ----
        // 以前这里无条件存两份整场景 JSON；一次「加一个空物体」也要把
        // 整张场景抄两遍。现在只存变化的实体 + 两份 key 顺序，且
        // SceneDeltaCommand 每次 apply 都用 digest 逐位校验。
        // compute 判定不可表达（顶层字段变化 / 缺 guid / 重复 guid）或
        // MYVK_UNDO_SNAPSHOT=1 时，回退到原来的 SceneSnapshotCommand ——
        // 正确性永远优先于省内存，也让 A/B 对照有一条明确旁路。
        const bool forceSnapshot =
            std::getenv("MYVK_UNDO_SNAPSHOT") != nullptr;
        std::string derr;
        const scene::SceneDelta delta = forceSnapshot
            ? scene::SceneDelta{}
            : scene::computeSceneDelta(before, after, derr);
        if (delta.ok) {
            const std::size_t snapshotBytes = before.size() + after.size();
            const std::size_t deltaBytes = delta.approxBytes();
            VK_LOG_INFO("DELTA-UNDO mode=delta name=%s changed=%zu "
                        "snapshotBytes=%zu deltaBytes=%zu",
                        name.c_str(),
                        delta.before.size() + delta.added.size(),
                        snapshotBytes, deltaBytes);
            m_commands.pushAlreadyApplied(std::make_unique<SceneDeltaCommand>(
                name, &m_editorScene, &m_assets, delta,
                scene::sceneTextDigest(before), scene::sceneTextDigest(after)));
        } else {
            VK_LOG_INFO("DELTA-UNDO mode=snapshot name=%s reason=%s",
                        name.c_str(),
                        forceSnapshot ? "forced_by_env" : derr.c_str());
            m_commands.pushAlreadyApplied(std::make_unique<SceneSnapshotCommand>(
                name, &m_editorScene, &m_assets, before, after));
        }
        setStatus(name);
        m_dirty = true;
    }

    // ---------------------------------------------------------- Gizmo
    GizmoMode gizmoMode() const { return m_gizmoMode; }
    void setGizmoMode(GizmoMode m) { m_gizmoMode = m; }
    GizmoSpace gizmoSpace() const { return m_gizmoSpace; }
    void setGizmoSpace(GizmoSpace s) { m_gizmoSpace = s; }

    // ---------------------------------------------------------- 编辑模式
    // 顶栏那颗下拉（2026-10-20 按用户给的 UE5 Selection Mode 截图重做）。
    //
    // 与 GizmoMode **分家**：GizmoMode 是"手柄画成什么样、左键拖什么"，
    // EditMode 是"整个编辑器换成哪套编辑工具"。两者会同时存在 ——
    // 比如地形模式下 GizmoMode 仍然记着上次是 Move，切回选择模式时手柄
    // 还是 Move（不该因为去过趟地形就把用户的手柄偏好重置）。
    //
    // 切换本身不打开/关闭任何面板：面板跟模式走这件事由 EditorApp 每帧
    // 按状态差做（它才知道面板表与焦点）。这里只存状态 + 打一行日志
    // （`EDITMODE <id>`，自动化断言用）。
    EditMode editMode() const { return m_editMode; }
    void setEditMode(EditMode m);

    // ---------------------------------------------------------- 选择方式（2026-11-04）
    //
    // 视口里左键"画什么"：点选 / 框选 / 套索 / 刷选。只在**没有专属工具**
    // 的常态下有意义（地形 / 植被 / 建模那几个模式各有自己的左键语义），
    // 但状态本身一直保留 —— 从地形模式切回来时用户上次的手感还在。
    //
    // 切换入口是**视口里按住 Tab 的径向菜单**（ViewportPanel::drawSelectionRadial），
    // 左栏"选择"面板里也能点（那是同一份状态的第二个入口，不是另一份）。
    // 之所以把"选择"从模式列表摘掉：它不是一套工具，是四个手感 —— 详见
    // SelectionModes.h 开头。
    SelectionMode selectionMode() const { return m_selectionMode; }
    void setSelectionMode(SelectionMode m);
    SelectionMode& selectionModeRef() { return m_selectionMode; }

    // ---------------------------------------------------------- 框选遮挡（2026-11-25）
    //
    // 用户原话：「在框选物体的时候，选择方式那里，框选那里加一个功能，
    // 可以设置，是否包含空间中被遮挡的其他物体」。
    //
    // 默认 true = **保持引入本功能之前的旧行为**：框选只看世界 AABB 的屏幕
    // 投影矩形与框是否相交，不看深度，于是墙后面的物体照样会被框进来
    // （相当于 Blender 的 X-Ray 开着）。关掉之后才启用 BVH 射线遮挡过滤。
    //
    // 与四种"手感"状态不同，这是**设置项**：要落盘（prefsTable 里的
    // `select.includeOccluded`），重启后仍然生效；四个选择方式入口共用它。
    bool boxIncludeOccluded() const { return m_boxIncludeOccluded; }
    bool& boxIncludeOccludedRef() { return m_boxIncludeOccluded; }
    void setBoxIncludeOccluded(bool v);

    // ---------------------------------------------------------- 吸附
    // 平移 / 旋转 / 缩放**各有一套独立的开关 + 步长** —— 这就是 UE5
    // 视口工具条上的模型（勾选框 + 数值 + 下拉预设，三种变换互不影响）。
    // 默认值也照 UE5 取，只是把单位换算到了本引擎（1 单位 = 1 米）：
    //     平移 10 uu = 10 cm → **0.1 m**
    //     旋转 → **10 度**
    //     缩放 → **0.1**（倍率）
    // 三个开关**默认全开**（2026-10-17 按用户要求改；UE5 原本是默认关）。
    // 步长仍是 UE5 那套：0.1 m / 10 度 / 0.1 倍 —— 所以默认状态下拖动
    // 手柄会稳定地落在 10 cm / 10 度 / 10% 的整数倍上。
    // 临时关掉：按 G（只影响当前手柄模式），或 Preferences ▸ Snapping。
    bool snapMove() const { return m_snapMove; }
    bool& snapMoveRef() { return m_snapMove; }
    float snapMoveStep() const { return m_snapMoveStep; }
    float& snapMoveStepRef() { return m_snapMoveStep; }

    bool snapRotate() const { return m_snapRotate; }
    bool& snapRotateRef() { return m_snapRotate; }
    float snapRotateStep() const { return m_snapRotateStep; }
    float& snapRotateStepRef() { return m_snapRotateStep; }

    bool snapScale() const { return m_snapScale; }
    bool& snapScaleRef() { return m_snapScale; }
    float snapScaleStep() const { return m_snapScaleStep; }
    float& snapScaleStepRef() { return m_snapScaleStep; }

    // 当前手柄模式对应的那一套（UI 与 gizmo 都只关心"当前模式"）
    bool snapForCurrentMode() const;
    float snapStepForCurrentMode() const;
    void toggleSnapForCurrentMode();

    // ---------------------------------------------------------- 地平面栅格
    // 视口里画在 y = 0 平面上的参考栅格（最小格 1 m、主格 10 m）。
    // 默认**开**；视口右上角浮层里的勾选框可以关掉（View 菜单里也有）。
    // 只在**编辑态**渲染 —— Play 期间视口里是游戏画面，参考网格不该混进去。
    // 想彻底禁掉（比如做像素回归对比）可以设 MYVK_GRID=0 再启动。
    bool showGrid() const { return m_showGrid; }
    bool& showGridRef() { return m_showGrid; }

    // 左栏模式列表折叠开关（见 m_modeRailCollapsed 的说明）。默认展开。
    // ModeRail 画表头上的箭头，modeRailListHeight() 按它算高度 ——
    // 高度一变，参数面板的矩形**自动**跟着变（同一个函数算出来的）。
    bool modeRailCollapsed() const { return m_modeRailCollapsed; }
    bool& modeRailCollapsedRef() { return m_modeRailCollapsed; }

    // ---------------------------------------------------------- 视口浮层（E14）
    // 视口里两块浮层，**各自独立显隐**（右键视口空白处的 "Viewport
    // Display" 菜单切换），状态经 Settings 落盘（config/editor_prefs.json）。
    //
    // 这样分的理由：两块信息的使用频率完全不同 —— 统计 HUD 只在调性能时看、
    // 导航球有个性偏好。绑成一个 "HUD" 总开关时，用户被迫"要么全看要么全不看"。
    //
    // ⚠ **左上角的"视图模式条"已删（2026-10-17 用户要求）**：Lit/Unl/Nrm/...
    //   八个按钮和右上角 Lighting 下拉里的视图模式是同一组东西，摆两遍纯属
    //   重复。视图模式现在只有两个入口：Lighting 下拉 + Shift+1..8。
    struct ViewportOverlay {
        // 右上：统计 HUD。**默认关** —— 它每帧都在变（FPS / 帧时间），
        // 是视口里最"吵"的一块；要调性能时从右键 Viewport Display 打开即可，
        // 打开后还能用标题行折叠成一颗小胶囊（见 ViewportPanel::m_statsCollapsed）。
        bool stats = false;
        bool navGizmo = true;   // 右下：导航 gizmo
    };
    // ⚠ **左下角的相机浮层已经删掉了**（原来叫 ov.camera）。
    //   原因：它和 Inspector → World → Camera 是**同一个相机对象的两个编辑
    //   入口**（FOV / 距离 / 朝向两边都能改），既重复又容易让人以为"两处
    //   数值不一致"。现在相机只有一个面板：Inspector 的 World 页。
    //   浮层里那些**只在那里才有**的功能（9 个相机书签、导航灵敏度、网格
    //   开关）已经搬进 Inspector，键鼠快捷键（Ctrl+Shift+N / Alt+Shift+N）
    //   完全没动。
    // 统计 HUD 的**逐项**开关。默认全开；关掉自己不看的那几行就能让
    // 一块 6 行的浮层缩成 2 行，盯画面时干扰小很多。
    struct StatsHudItems {
        bool fps = true;
        bool frameMs = true;
        bool drawCalls = true;
        bool triangles = true;
        bool vram = true;
        bool resolution = true;
        bool viewMode = true;
        bool entities = true;
        bool selection = true;
        // 手柄状态行（"EDIT gizmo: move / world"）与拖拽实时读数。
        // 它原来画在左上角的 drawOverlay 里，E14 左上角让给了视图模式条，
        // 于是并进统计 HUD —— 拖拽时"沿哪个轴走了多少"是最需要盯的一行。
        bool gizmo = true;
    };
    // 相机书签：Ctrl+Shift+数字 存当前视角，Alt+Shift+数字 跳回去。
    // （数字键本身被 Blender 那套视图方向键与 Alt 面板显隐占满了，见
    //   EditorApp::handleShortcuts 的说明，所以这里只能挂到 Shift 层。）
    struct CameraBookmark {
        bool set = false;
        glm::vec3 pos{0.0f};
        float yaw = 0.0f;
        float pitch = 0.0f;
    };
    static constexpr int kBookmarkCount = 9;

    ViewportOverlay& vpOverlayRef() { return m_vpOverlay; }
    const ViewportOverlay& vpOverlay() const { return m_vpOverlay; }
    StatsHudItems& statsHudRef() { return m_statsHud; }
    const StatsHudItems& statsHud() const { return m_statsHud; }
    CameraBookmark* bookmarksRef() { return m_bookmarks; }
    const CameraBookmark* bookmarks() const { return m_bookmarks; }

    // ---------------------------------------------------------- 状态 / 提示
    void setStatus(std::string s) { m_status = std::move(s); }
    const std::string& status() const { return m_status; }

    void notify(std::string msg);          // 显示 3 秒的瞬时提示
    const std::string& notification() const { return m_notification; }
    float notificationTimer() const { return m_notificationTimer; }
    void tickNotification(float dt);

    // ---------------------------------------------------------- 面板可见性
    // Stats / Scripts 是**浮动**调试面板（不走布局矩形），默认收起：
    // 打开时它们浮在固定布局之上，若默认可见会在首次启动就盖住
    // Hierarchy / Content，看起来像坏了。需要时从 View 菜单打开。
    // 视口左上角的 HUD 叠加层已经提供了 FPS / 实体数 / 灯光数，
    // 所以默认收起 Stats 并不损失常用信息。
    //
    // ⚠ E04 起这里**不再是存储**。权威存储是 PanelRegistry 里那份按表下标
    //   索引的持久 bool 数组（加一个面板只加一行表项）。本结构体只是一层
    //   **命名引用视图** —— 几个引用绑到那份数组上，于是所有既有调用点
    //   （`panels().viewport = true`、`&p.hierarchy`、`if (panels.stats)`）
    //   一行都不用改。默认值（defaultOpen）也搬到了表里。
    //
    //   为什么不做成"每帧从表拷一份 bool 回来"：`MenuItem(..., &p.stats)`
    //   是**直接写指针**的，拷贝出去的副本改了不会回写。引用才是对的。
    struct PanelVisibility {
        bool& hierarchy;
        bool& inspector;
        bool& content;
        bool& viewport;
        bool& stats;
        bool& scripts;
        bool& engine;
        bool& console;

        PanelVisibility()
            : hierarchy(panelOpenRef("hierarchy")),
              inspector(panelOpenRef("inspector")),
              content(panelOpenRef("content")),
              viewport(panelOpenRef("viewport")),
              stats(panelOpenRef("stats")),
              scripts(panelOpenRef("scripts")),
              engine(panelOpenRef("engine")),
              console(panelOpenRef("console")) {}
    };
    // 引用成员 → 本对象不可赋值，但可以整体拷贝构造（调用点只读它）
    PanelVisibility& panels() { return m_panels; }

    // ---------------------------------------------------------- 工作区（E05）
    // "当前是哪一套工作区"。真正的施加在 EditorApp::applyWorkspace ——
    // 它才拿得到 SplitLayout / Renderer。
    WorkspaceManager& workspace() { return m_workspace; }
    const WorkspaceManager& workspace() const { return m_workspace; }

    // 当前布局是否偏离了该工作区的出厂预设（标题栏 / 菜单上的 * 号）。
    // 由 EditorApp 逐帧比对后写进来 —— 比对要同时看 SplitLayout 与
    // Renderer，那两个本类都拿不到，所以只能"外面算、这里存"。
    bool workspaceModified() const { return m_wsModified; }
    void setWorkspaceModified(bool v) { m_wsModified = v; }

    // ---------------------------------------------------------- 多视口（E07）
    // 视口布局 + 哪个子视口是"活动的"（唯一接受键鼠输入的那个）。
    ViewportLayout viewportLayout() const { return m_viewportLayout; }
    void setViewportLayout(ViewportLayout l) { m_viewportLayout = l; }
    int activeSubview() const { return m_activeSubview; }
    void setActiveSubview(int i) {
        if (i >= 0 && i < 4) m_activeSubview = i;
    }

    // ---------------------------------------------------------- 最大化（E06）
    // Shift+Space 让鼠标所在的分栏面板临时占满工作区。
    // ⚠ 权威状态**只有一份**，在 SplitLayout（m_maximized）—— EditorContext
    //   不存第二份，因为两份状态必然会漂。Shift+Space 直接在
    //   EditorApp::handleShortcuts 里落到 SplitLayout 上（那里拿得到鼠标
    //   位置和各个面板矩形）。落盘时再由 EditorApp 把槽位翻译成面板 id。

    // ---------------------------------------------------------- 布局
    // 由 EditorApp 每帧填充；面板用 FirstUseEver 落位（用户拖动后不再覆盖）
    LayoutRects& layout() { return m_layout; }
    const LayoutRects& layout() const { return m_layout; }
    // 菜单里的"Reset Layout"：置位后各面板本帧用 Always，随后清除
    bool& relayout() { return m_relayout; }

    // ---------------------------------------------------------- 场景文件
    // 当前场景文件路径（供标题栏 / 保存使用）
    std::string& scenePath() { return m_scenePath; }
    bool& dirty() { return m_dirty; }

    // ---------------------------------------------------------- 最近打开（E08）
    // File ▸ Open Recent。**最新在前**，去重，最多 kMaxRecent 条。
    // 落盘进 config/editor_layout.json（见 EditorLayoutIO）——
    // 不然每次重启都清空，这个菜单就永远只有一行 "no recent scenes"。
    static constexpr size_t kMaxRecent = 10;
    const std::vector<std::string>& recentScenes() const { return m_recent; }
    std::vector<std::string>& recentScenesRef() { return m_recent; }
    void pushRecentScene(const std::string& relPath);

    // 菜单里的 "Quit"：置位后由 EditorApp 在下一帧关闭窗口
    bool& quitRequested() { return m_quit; }

    // View 菜单里的 "Toggle Fullscreen (F11)"：置位后由 EditorApp 处理。
    // 这里只放一个请求标志 —— 本类不认识 core::Window，真正的窗口切换
    // 属于 EditorApp 的职责（和 quitRequested / relayout 一个套路）。
    bool& windowFullscreenRequest() { return m_windowFsRequest; }

    // Content 工具栏里的 "Save All"：置位后由 EditorApp 处理。
    // 为什么不让 ContentBrowser 自己存：场景路径、InputMap、以及"存完要清
    // dirty"这三件事都在 EditorApp 手里；面板只认识文件名，复制一份保存
    // 逻辑过去必然两边漂移。
    bool& saveAllRequest() { return m_saveAllRequest; }

    // ---------------------------------------------------------- 界面设置
    // 字体缩放（全局，1.0 = 原始字号）。放在 EditorContext 里是为了让
    // Settings 弹窗、工具栏高度、分栏布局共用同一份状态。
    //
    // kDefaultFontScale：出厂比例。kLegacyFontScale 是**上一版**的出厂值，
    // 只用于偏好读盘时的一次性迁移（存档里恰好等于它的值几乎一定是"从没
    // 动过"，而不是"特意调到 1.0"）—— 不迁移的话，改默认值对老用户等于
    // 没改，因为他们盘里躺着 1.0。见 EditorApp::applyPrefsFromDisk。
    static constexpr float kDefaultFontScale = 1.2f;
    static constexpr float kLegacyFontScale = 1.0f;
    float& fontScale() { return m_fontScale; }
    float fontScale() const { return m_fontScale; }

    // 工具栏（播放控制条）高度（像素）。分栏布局与工具栏绘制都读它。
    float& toolbarHeight() { return m_toolbarH; }
    float toolbarHeight() const { return m_toolbarH; }

    // Settings 弹窗是否打开
    bool& showSettings() { return m_showSettings; }

    // ---------------------------------------------------------- 角色详情窗口
    // 创建第一/第三人称角色后，请求打开角色详情窗口（Persona 风格）。
    // 由 ViewportPanel 在创建玩家后置位，EditorApp 每帧检查并打开窗口，
    // 打开后即清空请求。实体句柄可能因撤销/重建失效，窗口打开时校验。
    void requestCharacterWindow(ecs::Entity player) {
        m_pendingCharacter = player;
    }
    ecs::Entity takeCharacterWindowRequest() {
        ecs::Entity e = m_pendingCharacter;
        m_pendingCharacter = ecs::Entity{};
        return e;
    }

    // ---------------------------------------------------------- 剧本编辑器
    // Inspector 的 dialogue 页签点 "Edit script…" 时置位，EditorApp 每帧取走
    // 并打开剧本编辑器窗口（`DialogueEditorWindow`）。
    // 与角色窗口同一个套路：本类不认识那个窗口（那要把整条对话依赖拖进来）。
    // ⚠ 存的是**路径**而不是实体：剧本是资产，跟哪个 NPC 挂的无关 ——
    //   两个 NPC 引用同一份剧本时，从哪点进来都是同一份文件。
    void requestDialogueEditor(const std::string& path) {
        m_dlgEditorPath = path;
        m_dlgEditorRequest = true;
    }
    bool takeDialogueEditorRequest(std::string& path) {
        if (!m_dlgEditorRequest) return false;
        m_dlgEditorRequest = false;
        path = m_dlgEditorPath;
        m_dlgEditorPath.clear();
        return true;
    }

    // ---------------------------------------------------------- 时间轴编辑器
    // Inspector 的 sequence 页签点 "Edit timeline…" 时置位（#311）。
    // 与剧本编辑器**完全同构**，而且刻意共用同一个套路：两个资产编辑器
    // 各发明一套请求机制的话，"从 Inspector 打开一个编辑器"这件事就有
    // 两种行为，而这种不一致没有任何好处。
    void requestTimelineEditor(const std::string& path) {
        m_tlEditorPath = path;
        m_tlEditorRequest = true;
    }
    bool takeTimelineEditorRequest(std::string& path) {
        if (!m_tlEditorRequest) return false;
        m_tlEditorRequest = false;
        path = m_tlEditorPath;
        m_tlEditorPath.clear();
        return true;
    }

    // ---------------------------------------------------------- 过场装配向导
    // View/Window 菜单以外，自动化可用 MYVK_EDITOR_CUTWIZ=<资产名> 预填并开窗。
    // 与上面两个资产编辑器同构：存字符串而非窗口指针，take 即清。
    void requestCutsceneWizard(const std::string& name) {
        m_cutWizardName = name;
        m_cutWizardRequest = true;
    }
    bool takeCutsceneWizardRequest(std::string& name) {
        if (!m_cutWizardRequest) return false;
        m_cutWizardRequest = false;
        name = m_cutWizardName;
        m_cutWizardName.clear();
        return true;
    }

    // ---------------------------------------------------------- 通用"打开某面板"
    //
    // Character Studio 的步骤条要能把人送到别的面板去（"曲线 → 打开
    // 骨骼曲线编辑器"）。它自己不认识那些窗口、也不该认识 —— 于是和上面
    // 三个请求同一个套路：置一个 id，EditorApp 每帧取走并 `setPanelOpen`。
    //
    // 用**面板 id 字符串**（与 `PanelDesc::id` 同一套），不用枚举：
    // 面板表是这层唯一的名字来源，多一份枚举就多一处会忘记同步的清单。
    //
    // 只保留**最后一个**请求：用户一帧里连点三个步骤是不可能的，
    // 而队列会让"点了但没反应"变成"过两帧突然连开三个窗口"。
    void requestPanelOpen(const std::string& id) { m_pendingPanelOpen = id; }
    std::string takePanelOpenRequest() {
        std::string id;
        id.swap(m_pendingPanelOpen);
        return id;
    }

    // ---------------------------------------------------------- UI 编辑器（#312）
    // ⚠ 它**没有 Inspector 入口**（UI 文档不是场景组件），但通道照样走
    //   `EditorContext`：`MYVK_EDITOR_UIED` 与"从菜单空手开窗"要落到同一个
    //   出口，否则自动化验的就不是用户那条路。三个资产编辑器共用一套模式
    //   的代价只有这六行，收益是"加第四个编辑器时不用重新想一遍"。
    void requestUiEditor(const std::string& path) {
        m_uiEditorPath = path;
        m_uiEditorRequest = true;
    }
    bool takeUiEditorRequest(std::string& path) {
        if (!m_uiEditorRequest) return false;
        m_uiEditorRequest = false;
        path = m_uiEditorPath;
        m_uiEditorPath.clear();
        return true;
    }

    // ---------------------------------------------------------- 材质节点图（P0）
    // 与 UI 编辑器同一套模式：ContentBrowser 双击 .vmat / env 注入 /
    // 菜单空手开窗都落到这一个出口，EditorApp 每帧取一次。刻意不新增
    // 第二条旁路，否则 GUI 验收验的就不是用户真正走的那条链。
    void requestMaterialGraph(const std::string& path) {
        m_matGraphPath = path;
        m_matGraphRequest = true;
    }
    bool takeMaterialGraphRequest(std::string& path) {
        if (!m_matGraphRequest) return false;
        m_matGraphRequest = false;
        path = m_matGraphPath;
        m_matGraphPath.clear();
        return true;
    }

    // ---- P4：材质图 → GPU 活动程序 ----------------------------------
    // EditorContext 刻意不认识 Renderer（见文件头「依赖方向保持单向」）。
    // 面板只发图，EditorApp 在构造时注入真正的上传回调。
    // 返回 program 槽号，0 = 未接线 / 编译上传失败。
    using MaterialGraphApplyFn =
        std::function<std::uint32_t(const materialgraph::MaterialGraph&)>;
    void setMaterialGraphApplyHook(MaterialGraphApplyFn fn) {
        m_matGraphApply = std::move(fn);
    }
    void setMaterialGraphClearHook(std::function<void()> fn) {
        m_matGraphClear = std::move(fn);
    }
    std::uint32_t applyMaterialGraph(
        const materialgraph::MaterialGraph& g) const {
        return m_matGraphApply ? m_matGraphApply(g) : 0u;
    }
    void clearMaterialGraph() const {
        if (m_matGraphClear) m_matGraphClear();
    }
    bool materialGraphApplyAvailable() const {
        return static_cast<bool>(m_matGraphApply);
    }

    // ---------------------------------------------------------- 反射探针（R5-1）
    // Inspector 的 "Capture" 按钮请求**立刻重捕一次**全部探针。
    // 与角色窗口同一个套路：本类不认识 Renderer（那要拖进整条渲染头
    // 依赖），所以只放一个请求标志，EditorApp 每帧取走并转给渲染器。
    void requestProbeCapture() { m_probeCaptureRequest = true; }
    bool takeProbeCaptureRequest() {
        const bool v = m_probeCaptureRequest;
        m_probeCaptureRequest = false;
        return v;
    }

    // ---------------------------------------------------------- 音频（G14-7）
    // 面板请求"放一声"（Inspector 的 ▶ / Content 双击 / 脚本预览）。
    // 与 `requestProbeCapture` 同一个套路：本类不认识 `audio::AudioSystem`
    //（那要拖进整条音频依赖），只放一个请求，EditorApp 每帧取走。
    //
    // ⚠ 只存**路径 + 音量**，不存"要播哪个 voice" —— 试听是一次性的，
    //   没有"停止试听"这种操作（再点一次就是再放一声）。
    void requestAudioPreview(const std::string& clip, float volume = 1.0f) {
        m_audioPreviewClip = clip;
        m_audioPreviewVolume = volume;
        m_audioPreviewRequest = true;
    }
    bool takeAudioPreview(std::string& clip, float& volume) {
        if (!m_audioPreviewRequest) return false;
        m_audioPreviewRequest = false;
        clip = m_audioPreviewClip;
        volume = m_audioPreviewVolume;
        return true;
    }
    // 停掉所有一次性试听（Content 面板"再双击一次同一个文件"走这里）。
    // ⚠ 与 requestAudioPreview 分开而不是"传空路径表示停止"：空路径是
    //   合法的坏输入，用一个魔法值当命令会让"路径为空"变成不可诊断。
    void requestAudioStop() { m_audioStopRequest = true; }
    bool takeAudioStop() {
        const bool v = m_audioStopRequest;
        m_audioStopRequest = false;
        return v;
    }

private:
    assets::AssetManager& m_assets;

    // 材质仓库：惰性加载（见 materialLibrary()）。放在 EditorContext 而不是
    // AssetManager 里，是因为它只服务编辑器 UI（面板 / 笔刷 / Inspector 下拉），
    // 运行期（Game.exe）一次都不需要 —— 放进去只会让出货包多一次无谓的文件扫描。
    assets::MaterialLibrary m_materialLibrary;
    bool m_materialLibraryTried = false;
    // 见 materialLibraryRevision()
    int m_materialLibraryRevision = 0;

    scene::Scene m_editorScene;
    scene::Scene m_runtimeScene;
    PlayState m_play = PlayState::Stopped;
    float m_playTime = 0.0f;

    // 步幅匹配（A4，见上面的 strideMatch()）。默认开着 —— 它是"对的"那个
    // 行为；关掉是为了对照（和运行时 game.json 的 strideMatch 同源语义）。
    bool m_strideMatch = true;
    float m_strideMinRate = 0.6f;
    float m_strideMaxRate = 1.7f;
    // A4b 相位速率曲线。默认**开**（它是"对的"那个行为：承重期脚掌钉住）。
    // 它改的是播放头轨迹（不只是速度），所以如果某些逐位基线因此飘了，
    // 就该把这里改回 false —— 那时曲线仍然由面板 / game.json 显式打开。
    bool m_strideCurve = true;

    // R7-1：物理世界的运行态统计（由 EditorApp 每帧灌入，面板只读）
    PhysicsRuntimeInfo m_physicsRuntime;

    // ---- 动画状态 ----
    AnimState m_anim = AnimState::Stopped;
    float m_animTime = 0.0f;
    std::string m_animSnapshot;  // 按下动画 Play 时的场景 JSON（Stop 恢复用）

    bool m_gameFullscreen = false;
    // Play 态鼠标捕获（见 playMouseCaptured 的注释）。三个成员各司其职：
    // 状态本身、ViewportPanel→EditorApp 的请求、EditorApp→Window 的脏标记。
    bool m_playMouseCaptured = false;
    bool m_playCaptureRequested = false;
    bool m_playCursorDirty = false;
    float m_navSensitivity = 1.0f;
    // 见 navSpeedScalesWithDistance()。默认关 = 行为与改动前完全一致。
    bool m_navSpeedByDistance = false;

    // 视口"以选中相机预览"（见 public 说明）。0 = 自由相机。
    std::uint64_t m_previewCamGuid = 0;

    // 选中项的两个参数版本（select / selectFromViewport 都转发到它）——
    // 只有它能改 m_selectionFromViewport，所以放在私有区。
    void select(ecs::Entity e, bool fromViewport);

    ecs::Entity m_selection{};
    std::string m_selectionName;
    // 主选中项的**稳定身份**（G16-4）。与 `m_selectionName` 同时抓、同时刷新。
    // 为什么还要 guid：名字在"两个同名实体"时指不准 —— 撤销一次就跳到另一个，
    // 而 `m_selectionName` 只在实体**活着**时才能刷新，句柄一失效就只剩名字可用。
    ecs::EntityGuid m_selectionGuid = ecs::kInvalidGuid;
    // 当前选中项是不是"在 3D 视口里用左键点中的"（见 selectionFromViewport）
    bool m_selectionFromViewport = false;
    // W/E/R 手柄作用在碰撞体上？（见 colliderEdit()）
    bool m_colliderEdit = false;
    // 正在视口里点哪个关节锚点（见 anchorPick()）
    AnchorPick m_anchorPick = AnchorPick::None;
    ecs::Entity m_anchorPickEntity{};

    // ---- 选择集（见上面的 public 说明）----
    // 与集合**同下标**的名字数组：句柄失效（撤销删除 / Play / Stop）之后
    // 只能靠名字逐个接回来，而名字是跨"场景重建"唯一的稳定标识。
    std::vector<ecs::Entity> m_selectionSet;
    std::vector<std::string> m_selectionNames;
    // 集合入口共用：把 m_selection 换成 e，并保证不变式（见 public 说明）。
    void setSelectionPrimary(ecs::Entity e);

    // 视口矩形（ImGui 屏幕坐标；Player 运行态鼠标门控，见 setViewportRect）
    glm::vec2 m_viewportPos{0.0f};
    glm::vec2 m_viewportSize{0.0f};
    bool m_viewportValid = false;

    CommandStack m_commands;

    // ---- 键位绑定（G06，见上方的说明）----
    core::InputMap m_inputMap;
    vks::ScriptRuntime* m_scriptRuntime = nullptr;
    bool m_inputMapDirty = false;
    std::string m_captureContext;
    std::string m_captureAction;

    // "改一处绑定"的公共外壳：抓 before → 执行 → 抓 after → 入栈。
    // 返回 false = 操作本身失败，或结果与改之前逐字节相同（绑了同一个键）。
    template <typename Fn>
    bool inputMapEdit(const std::string& name, Fn&& fn) {
        const std::string before = m_inputMap.toText();
        if (!fn()) return false;
        const std::string after = m_inputMap.toText();
        if (before == after) return false;
        // ⚠ 捕获 this 而不是 &m_inputMap：撤销之后**也要**把 dirty 立起来
        //   （文件此刻与内存不一致了）。只捕获指针就只能改数据、改不了脏标记。
        m_commands.pushAlreadyApplied(std::make_unique<LambdaCommand>(
            name,
            [this, before]() {
                m_inputMap.loadFromText(before);
                m_inputMapDirty = true;
            },
            [this, after]() {
                m_inputMap.loadFromText(after);
                m_inputMapDirty = true;
            }));
        m_inputMapDirty = true;
        setStatus(name);
        return true;
    }

    GizmoMode m_gizmoMode = GizmoMode::Translate;
    GizmoSpace m_gizmoSpace = GizmoSpace::World;
    // 当前编辑模式。默认 Select = 编辑器开门时的老行为（点选 + 手柄），
    // 所以"从没碰过这颗下拉"的会话与引入本功能前逐帧一致。
    EditMode m_editMode = EditMode::Select;

    // 选择方式。默认 Pick = 引入本功能之前的唯一行为（左键点选），
    // 所以"从没按过 Tab"的会话与上一版逐帧一致。
    SelectionMode m_selectionMode = SelectionMode::Pick;

    // 框选是否把被遮挡物体一起框进来。默认 true = 旧行为（AABB 投影相交，
    // 不看深度）。⚠ 若要改这里，**必须同步** prefsTable() 里
    // `select.includeOccluded` 的 `def` —— Reset All 会把人送回那个值。
    bool m_boxIncludeOccluded = true;

    // 吸附：三套独立（平移 / 旋转 / 缩放）。
    //
    // ⚠ 2026-10-17 按用户要求改成**默认全开**（原来是跟 UE5 一样默认关）。
    //   步长仍是 UE5 那套：0.1 m / 10 度 / 0.1 倍。想临时关掉按 G，
    //   或者去 Preferences ▸ Snapping 取消勾选。
    //   ⚠ 若要再改这里，**必须同步** prefsTable() 里 snap.* 的 `def`——
    //     那个 def 是"Reset All / 单项 R"的落点，两边不一致会让重置把
    //     默认值改回去（已踩过一次）。
    bool m_snapMove = true;
    float m_snapMoveStep = 0.1f;    // 米
    bool m_snapRotate = true;
    float m_snapRotateStep = 10.0f;  // 度
    bool m_snapScale = true;
    float m_snapScaleStep = 0.1f;    // 倍率

    // 地平面栅格（编辑态视口）
    bool m_showGrid = true;

    // 左栏模式列表是否折叠（2026-10-28）。
    // 折叠后只留表头那一行，把 ~310px 让给"当前模式的参数面板" ——
    // Landscape 的 8 个工具 + 4 条滑条一屏放不下，用户报的就是"太挤"。
    bool m_modeRailCollapsed = false;

    // 视口浮层 / 统计 HUD 逐项 / 相机书签（E14）
    ViewportOverlay m_vpOverlay;
    StatsHudItems m_statsHud;
    CameraBookmark m_bookmarks[kBookmarkCount];

    std::string m_status = "Ready";
    std::string m_notification;
    float m_notificationTimer = 0.0f;

    PanelVisibility m_panels;   // 命名引用视图（不持有存储）
    LayoutRects m_layout;
    bool m_relayout = false;

    // ---- 工作区 / 多视口 / 最大化（E04~E07）----
    WorkspaceManager m_workspace;
    ViewportLayout m_viewportLayout = ViewportLayout::Single;
    int m_activeSubview = 0;
    bool m_wsModified = false;

    // 当前场景文件路径（供标题栏 / 保存使用）。
    // 启动是空场景（不加载任何样例），所以这只是"Ctrl+S 会写到哪儿"。
    std::string m_scenePath = "assets/scenes/scene.json";
    bool m_dirty = false;
    bool m_quit = false;
    bool m_windowFsRequest = false;
    bool m_saveAllRequest = false;

    // 界面设置（默认值：字体 1.2、工具栏高 48 —— 比旧的 40 更宽松）
    //
    // 2026-11-04 用户第 1 条："面板中的文字大小和界面的面板之间的比例协调性
    // 需要加强，原本默认的参数值是 1，改成 1.2"。1.0 时 18px 的基础字号落在
    // 一大片 9px 内边距的面板里，字像是"贴"在角落；1.2 之后行高、控件高、
    // 图标间距才和面板尺度对得上（ImGui 的 GetFrameHeight 由字号推出来，
    // 所以调这一个数，行高会自己跟上）。
    float m_fontScale = kDefaultFontScale;
    float m_toolbarH = 48.0f;
    bool m_showSettings = false;

    // 待打开角色详情窗口的玩家实体（无效 = 无请求）
    ecs::Entity m_pendingCharacter{};

    // 待打开剧本编辑器的资产路径（见 requestDialogueEditor）
    bool m_dlgEditorRequest = false;
    std::string m_dlgEditorPath;

    // 待打开时间轴编辑器的资产路径（见 requestTimelineEditor）
    bool m_tlEditorRequest = false;
    std::string m_tlEditorPath;

    // 待打开过场装配向导的预填资产名（见 requestCutsceneWizard）
    bool m_cutWizardRequest = false;
    std::string m_cutWizardName;

    // Character Studio 的"打开某面板"请求（空 = 没有请求）。
    // 面板 id，不是枚举 —— 见 `requestPanelOpen()` 的说明。
    std::string m_pendingPanelOpen;

    // 待打开 UI 编辑器的资产路径（见 requestUiEditor）
    bool m_uiEditorRequest = false;
    std::string m_uiEditorPath;

    // 待打开材质节点图的 .vmat 路径（见 requestMaterialGraph）
    bool m_matGraphRequest = false;
    std::string m_matGraphPath;
    // P4：GPU 上传回调（EditorApp 注入，本类不拥有 Renderer）
    MaterialGraphApplyFn m_matGraphApply;
    std::function<void()> m_matGraphClear;

    // R5-1：待处理的"立刻重捕反射探针"请求（Inspector 的 Capture 按钮）
    bool m_probeCaptureRequest = false;

    // G14-7：待处理的试听请求（一次性，EditorApp 取走就清）
    bool m_audioPreviewRequest = false;
    std::string m_audioPreviewClip;
    float m_audioPreviewVolume = 1.0f;
    bool m_audioStopRequest = false;

    // 最近打开的场景（最新在前，见 pushRecentScene）
    std::vector<std::string> m_recent;
};

} // namespace editor
