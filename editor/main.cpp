// ============================================================
// editor/main.cpp —— 编辑器入口
// ============================================================
// 与 game/main.cpp 完全平行：同一个 core::Application 主循环，
// 换一个子类而已。两个可执行目标共用 engine/，互相之间没有依赖。
//
// 项目的主入口就是它：`make run` 直接打开编辑器界面。游戏画面不用
// 另开窗口 —— 在编辑器里点工具条的 Play，场景会在**原视口**里跑起来
// （见 editor/EditorContext.h 的"编辑态 / 运行态分离"），按 F 还能让
// 视口占满整个窗口。
//
// ------------------------------------------------------------
// 环境变量
// ------------------------------------------------------------
//   MYVK_FRAMES=N        跑满 N 帧自动退出（无人值守冒烟测试用）
//   MYVK_EDITOR_PLAY=1   启动即进入 Play（配合 MYVK_FRAMES 验证播放链路）
//   MYVK_VALIDATION=0    关闭 Vulkan 验证层
//   MYVK_SHADER_DIR      覆盖着色器目录
//   MYVK_PHYS_TEST=1     **只跑物理自检然后退出**（不初始化 Vulkan、不开窗）
//                        —— 见 physics/PhysicsSelfTest.h 与 tools/verify_physics.py
//   MYVK_RENDER_SETTINGS_TEST=1
//                        **只跑渲染设置层级自检然后退出**（不初始化 Vulkan、不开窗）
//                        —— 见 render/RenderSettingsIO.h 与
//                        tools/verify_settings_layers.py
// ============================================================

#include "EditorApp.h"

#include "EditorArgs.h"              // P0-9：argv 契约（原来 argc/argv 被丢弃）
#include "EngineCommandSelfTest.h"   // P0：纯 CPU 协议自检
#include "EngineP1SelfTest.h"        // P1：成熟度自检聚合
#include "EngineP2SelfTest.h"        // P2：功能大块自检聚合
#include "EngineP3SelfTest.h"        // P3：高级能力自检聚合
#include "LayoutSelfTest.h"
#include "MultiSelectSelfTest.h"

#include "core/CrashHandler.h"
#include "core/Dpi.h"     // P0：逻辑/物理像素换算（默认 1.0，显式 opt-in）
#include "core/Logger.h"
#include "ecs/ComponentSchema.h"  // P1-①：元数据表纯 CPU 自检
#include "SettingsRegistry.h"     // P1-②：五层设置覆盖链自检
#include "core/Version.h"
#include "animation/AnimationSelfTest.h"
#include "character/MannequinSkeleton.h"
#include "character/MannequinSelfTest.h"
#include "character/ViewRigSelfTest.h"
#include "assets/AssetSelfTest.h"
#include "physics/PhysicsSelfTest.h"
#include "project/ProjectFile.h"
#include "render/RenderSettingsIO.h"
#include "sequence/CutsceneRecipe.h"  // 过场一键装配：配方数据层自检
#include "foliage/HairFurSettings.h"  // 毛发/草坪参数数据层自检
#include "foliage/GrassField.h"       // #472 草实例数据层自检（并入 hairfur 套件）
#include "assets/Mesh.h"             // P1 植被 LOD 数据层自检（同上）
#include "editor/GestureFeel.h"       // #471：Blender 式操作手感判定自检
#include "ui2/Ui2SelfTest.h"

#include <cstdio>
#include <cstdlib>
#include <exception>
#include <string>

namespace {

uint64_t envFrames(const char* name) {
    if (const char* env = std::getenv(name)) {
        try {
            return static_cast<uint64_t>(std::stoull(env));
        } catch (...) {
            return 0;
        }
    }
    return 0;
}

// ------------------------------------------------------------
// P-08：无窗口自检注册表（让 --selftest 成为一等公民入口）
// ------------------------------------------------------------
// 历史形态是「一个 env 变量 + 一个 if 早退」散在 main() 里，一共 15 处；
// `Game.exe --selftest <suite>` 早就有统一分派，Editor 却没有。P0-9 把
// 未知参数改成明确报错之后，四个动画验收脚本里那条老的 `--selftest` 被
// argv 校验挡在门外（rc=2 早退），39 条数值自检长期空转而无人察觉
// （见 docs/full_regression_report_2026-11-13.md §10.3）。
//
// 这里把入口收敛成一张表：可枚举、可单独调用、可 `all` 汇总并给出
// 统一 TOTAL 行；**env 钩子一个都不动**，既有脚本继续照旧。
using SelftestFn = int (*)();   // 统一返回「退出码」：0 = 通过

int stCrash()       { return core::runCrashHandlerSelfTest() == 0 ? 0 : 1; }
int stP1()          { return editor::runEngineP1SelfTest(); }
int stP2()          { return editor::runEngineP2SelfTest(); }
int stP3()          { return editor::runEngineP3SelfTest(); }
int stPhysics()     { return physics::runPhysicsSelfTest() == 0 ? 0 : 1; }
int stRenderCfg()   { return render::runSettingsSelfTest() == 0 ? 0 : 1; }
int stAnim()        { return animation::runAnimationSelfTest() == 0 ? 0 : 1; }
int stViewRig()     { return character::runViewRigSelfTest() == 0 ? 0 : 1; }
int stMannequin()   { return character::runMannequinSelfTest() == 0 ? 0 : 1; }
int stAsset()       {
    // 浮空岛原语自检（星蚀浮岛）：纯 CPU，与资产链自检合并进 asset 套件 ——
    // 不新增套件（verify_p1_ui_arch.py 把 suite 数钉死在 20）。
    const int island = assets::runFloatingIslandSelfTest();
    const int asset = assets::runAssetSelfTest();
    return (island == 0 && asset == 0) ? 0 : 1;
}
int stUi2()         { return ui2::runUi2SelfTest() == 0 ? 0 : 1; }
int stProject()     { return project::runProjectSelfTest() == 0 ? 0 : 1; }
int stMultiSelect() { return editor::runMultiSelectSelfTest() == 0 ? 0 : 1; }
int stLayout()      { return editor::runLayoutSelfTest() == 0 ? 0 : 1; }
int stCommands()    { return editor::runEngineCommandSelfTest() == 0 ? 0 : 1; }
int stSchema()      { return vcs::runSelfTest(); }
int stSettings()    { return editor::SettingsRegistry::runSelfTest(); }
int stCutRecipe()   { return recipe::runCutsceneRecipeSelfTest() == 0 ? 0 : 1; }
// #472：草实例数据层与毛发参数层是同一条工作流的上下游，合并在
// hairfur 套件里跑 —— 刻意**不新增套件**：verify_p1_ui_arch.py 与
// verify_blender_gestures.py 都把套件总数写进了判据，动它会误报回归。
int stHairFur()     {
    const int a = fur::runHairFurSelfTest();
    const int b = grassfield::runGrassFieldSelfTest();
    // P1：植被 LOD 链的数据层（三角形递减 / 锚定度跨级一致）—— 与草同属
    // 一条工作流，同样并进来而不是新开套件。
    const int c = assets::runFoliageLodSelfTest();
    return (a == 0 && b == 0 && c == 0) ? 0 : 1;
}
int stGesture()     { return editor::gesture::runGestureFeelSelfTest() == 0 ? 0 : 1; }

struct SelftestSuite {
    const char* name;
    const char* env;      // 保留的等价 env 钩子，仅供枚举展示
    SelftestFn  run;
};

const SelftestSuite kSelftestSuites[] = {
    {"crash",          "MYVK_CRASH_TEST",            stCrash},
    {"p1",             "MYVK_P1_SELFTEST",           stP1},
    {"p2",             "MYVK_P2_SELFTEST",           stP2},
    {"p3",             "MYVK_P3_SELFTEST",           stP3},
    {"physics",        "MYVK_PHYS_TEST",             stPhysics},
    {"render-config",  "MYVK_RENDER_SETTINGS_TEST",  stRenderCfg},
    {"anim",           "MYVK_ANIM_TEST",             stAnim},
    {"viewrig",        "MYVK_VIEWRIG_TEST",          stViewRig},
    {"mannequin",      "MYVK_MANNEQUIN_TEST",        stMannequin},
    {"asset",          "MYVK_ASSET_TEST",            stAsset},
    {"ui2",            "MYVK_UI2_TEST",              stUi2},
    {"project",        "MYVK_PROJECT_TEST",          stProject},
    {"multiselect",    "MYVK_MULTISELECT_TEST",      stMultiSelect},
    {"layout",         "MYVK_LAYOUT_TEST",           stLayout},
    {"commands",       "MYVK_ENGINE_CMD_TEST",       stCommands},
    {"componentschema","MYVK_COMPONENT_SCHEMA_TEST", stSchema},
    {"settings",       "MYVK_SETTINGS_TEST",         stSettings},
    {"cutrecipe",      "MYVK_CUT_RECIPE_TEST",       stCutRecipe},
    {"hairfur",        "MYVK_HAIR_FUR_TEST",         stHairFur},
    {"gesture",        "MYVK_GESTURE_TEST",          stGesture},
};
const size_t kSelftestSuiteCount =
    sizeof(kSelftestSuites) / sizeof(kSelftestSuites[0]);

void printSelftestSuites() {
    std::printf("Editor headless selftest suites (%zu):\n",
                kSelftestSuiteCount);
    for (const auto& s : kSelftestSuites) {
        std::printf("EDITOR-SELFTEST-SUITE %-16s %s\n", s.name, s.env);
    }
    std::printf("EDITOR-SELFTEST-TOTAL suites=%zu\n", kSelftestSuiteCount);
    std::printf("Usage: Editor.exe --selftest[=<suite>]"
                "   (default: anim; 'all' runs every suite)\n");
}

int listSelftestSuites() {
    printSelftestSuites();
    return 0;
}

int runSelftestSuite(const std::string& suite) {
    if (suite == "all") {
        int failed = 0;
        for (const auto& s : kSelftestSuites) {
            std::printf("== selftest: %s ==\n", s.name);
            std::fflush(stdout);
            const int rc = s.run();
            std::fflush(stdout);   // 各套件自己的 *-TOTAL 行必须先生出来
            if (rc != 0) {
                ++failed;
                std::printf("EDITOR-SELFTEST-FAIL %s rc=%d\n", s.name, rc);
            }
        }
        std::printf("EDITOR-SELFTEST-TOTAL suites=%zu pass=%zu fail=%d\n",
                    kSelftestSuiteCount,
                    kSelftestSuiteCount - static_cast<size_t>(failed), failed);
        return failed ? 1 : 0;
    }
    for (const auto& s : kSelftestSuites) {
        if (suite == s.name) return s.run();
    }
    std::fprintf(stderr, "Editor: unknown selftest suite '%s'\n",
                 suite.c_str());
    printSelftestSuites();
    return 2;
}

} // namespace

int main(int argc, char** argv) {
    // ---- P0-9：argv 契约（必须最先解析） ----
    // 以前这里是 `(void)argc; (void)argv;`：传 `--frames 20` 会照常渲染
    // 到超时且零提示。现在未知参数明确报错 + 列 --help（退出码 2）。
    // env 全部保留，argv 只是显式覆盖。
    // ⚠ 2026-11-17：把解析从下面四个 env 早退分支之后提到最前面。
    //    否则 `MYVK_P1_SELFTEST=1 Editor.exe --selftest=anim` 会先被 env
    //    分支截胡，argv 名义上是「显式覆盖」实际却不生效 —— 这与 P-08
    //    「入口契约不一致」是同一个病根。
    const editor::EditorArgs args =
        editor::parseEditorArgs(argc, argv, envFrames("MYVK_FRAMES"));
    if (args.help) {
        editor::printEditorHelp();
        return 0;
    }
    if (args.version) {
        std::printf("Venn Engine Editor %s\n", core::kVennVersion);
        return 0;
    }
    if (!args.ok) {
        std::fprintf(stderr, "Editor: %s\n\n", args.error.c_str());
        editor::printEditorHelp();
        return 2;
    }
    // P1-②：profile 激活只在显式 opt-in 时打一行，默认零日志。
    if (editor::SettingsRegistry::get().active()) {
        VK_LOG_INFO("SETTINGS-INIT profile=%s version=%d entries=%zu",
                    editor::SettingsRegistry::get().profileDir().c_str(),
                    editor::SettingsRegistry::get().manifestVersion(),
                    editor::SettingsRegistry::get().entryCount());
    }
    // ---- P-08：无窗口自检（argv 一等公民，纯 CPU、不建 Vulkan、不开窗） ----
    // `--selftest` 不带值时默认 anim，正是四个动画验收脚本的历史形态；
    // 带值时按注册表分派，`all` 依次跑完并输出统一 TOTAL。
    if (args.listSelftests) return listSelftestSuites();
    if (!args.selftest.empty()) return runSelftestSuite(args.selftest);

    // ---- P0：DPI 归一（显式 opt-in） ----
    // 纯 CPU 自检走不到这里，所以 --selftest=all 的输出一字不变。
    // --dpi-aware 的进程级声明已经在 parseEditorArgs 里完成（必须早于建窗）；
    // 这里只是把 scale 交给 core，真正的 GLFW content-scale 检测在
    // ImGuiManager::init 拿到窗口句柄之后做。
    core::setDpiAutoDetect(args.dpiAware && !args.dpiScaleExplicit);
    core::setDpiScale(args.dpiScale);
    VK_LOG_INFO("DPI-INIT aware=%d autoDetect=%d scale=%.2f explicit=%d",
                args.dpiAware ? 1 : 0, core::dpiAutoDetect() ? 1 : 0,
                core::dpiScale(), args.dpiScaleExplicit ? 1 : 0);

    // ---- P1 纯 CPU 自检钩子（env 形态，保留给既有脚本 / CTest） ----
    // ⚠ 必须早于 installCrashHandler()：自检自己会 install/uninstall，
    //    装在外面的处理器会被它当作"前一个"还原掉，顺序反了就丢钩子。
    //    这条路径不建 Vulkan、不开窗，CTest 直接跑（见 CMakeLists 末尾）。
    if (std::getenv("MYVK_CRASH_TEST") != nullptr) {
        return core::runCrashHandlerSelfTest() == 0 ? 0 : 1;
    }
    // P1 聚合自检：CTest 的 `engine.p1_selftest` 就是这一条。
    if (std::getenv("MYVK_P1_SELFTEST") != nullptr) {
        return editor::runEngineP1SelfTest();
    }
    // P2 聚合自检：JobSystem / RVO / 复数 / DSP / 值控件 / 波面 /
    // 网络（loopback）/ 复制契约。CTest 的 `engine.p2_selftest`。
    if (std::getenv("MYVK_P2_SELFTEST") != nullptr) {
        return editor::runEngineP2SelfTest();
    }
    // P3 聚合自检：色彩体积 / 立体 / 蒙皮 LOD / Motion Matching /
    // LiveLink / 动画画布 / 增量重导入。CTest 的 `engine.p3_selftest`。
    if (std::getenv("MYVK_P3_SELFTEST") != nullptr) {
        return editor::runEngineP3SelfTest();
    }

    try {
        const uint64_t maxFrames = args.frames;
        VK_LOG_INFO("=== Venn Engine - Editor ===");

        // 物理自检：**在 Vulkan / 窗口之前**返回。物理模块不依赖渲染，
        // 所以这条路径能在没有 GPU、没有显示器、跑得飞快的情况下验证
        // 数值正确性（见 physics/PhysicsSelfTest.h 的说明）。
        if (std::getenv("MYVK_PHYS_TEST") != nullptr) {
            const int failures = physics::runPhysicsSelfTest();
            return failures == 0 ? 0 : 1;
        }

        // E03 渲染设置层级自检：同一条"在 Vulkan / 窗口之前返回"的路径。
        // 覆盖链 / 解析 / 落盘都是纯数据逻辑，不需要设备 —— 也正因为如此
        // 它能在 CI 里秒级跑完（见 render/RenderSettingsIO.h）。
        if (std::getenv("MYVK_RENDER_SETTINGS_TEST") != nullptr) {
            const int failures = render::runSettingsSelfTest();
            return failures == 0 ? 0 : 1;
        }

        // 骨骼动画自检（角色链 A0-3/A0-5）：同样在 Vulkan 之前返回。
        // 覆盖"时间推进 / 循环回绕 / 逐位重构不变性 / 混合端点 / 层次顺序"，
        // 全部是纯数值 —— 这条链过去一个用例都没有，正是因为采样埋在
        // Renderer 里、必须开 GUI 才能验证。见 animation/AnimationSelfTest.h。
        if (std::getenv("MYVK_ANIM_TEST") != nullptr) {
            const int failures = animation::runAnimationSelfTest();
            return failures == 0 ? 0 : 1;
        }

        // 第一 / 第三人称装配自检（2026-11-06）：同一条"Vulkan 之前返回"
        // 的路。盖眼位（骨架头骨）/ 帧率无关的阻尼 / 换视角过渡 / 可见性。
        // 这三类问题在截图里只表现成"看着有点怪"，必须用数值钉住。
        if (std::getenv("MYVK_VIEWRIG_TEST") != nullptr) {
            const int failures = character::runViewRigSelfTest();
            return failures == 0 ? 0 : 1;
        }

        // UE5 Mannequin 骨架自检（2026-11-06）：骨表（35 根）/ 重定向后
        // **世界姿势逐位不变** / ik_* 与 weapon_* 是非形变骨 / 动画轨道
        // 下标重映射 / 对 UE 骨架再跑一遍的幂等性。
        // 这个用例存在的理由：重定向错了不会报错，只会"人歪了一点、动画扭
        // 错一根骨"，截图里全是"看着还行"。
        if (std::getenv("MYVK_MANNEQUIN_TEST") != nullptr) {
            const int failures = character::runMannequinSelfTest();
            return failures == 0 ? 0 : 1;
        }

        // `MYVK_MANNEQUIN_EMIT=<path>`：把 UE 标准骨表导出成独立骨架资产
        // `.vskel`（`assets/characters/mannequin/Rigs/SK_Mannequin.vskel`）。
        //
        // 为什么是 env 而不是 AssetC 的子命令：骨表在 **engine/character**
        // （`MannequinBoneDef`），而 `assetio` 按设计不认识 engine/ ——
        // 把表抄一份到 assetc 就是"两份骨表"，改了漏一处那种。所以让唯一
        // 能看到两边的那一层（Editor 的启动钩子）做这一次性导出，
        // 产物落在 assets 里之后，AssetC 只负责读它。
        if (const char* emitPath = std::getenv("MYVK_MANNEQUIN_EMIT")) {
            if (emitPath[0] == '\0') {
                std::fprintf(stderr, "MYVK_MANNEQUIN_EMIT needs a path\n");
                return 2;
            }
            std::string err;
            if (!character::writeMannequinSkeletonAsset(emitPath, &err)) {
                std::fprintf(stderr, "MANNEQUIN-SKEL FAIL %s (%s)\n", emitPath,
                             err.c_str());
                return 1;
            }
            return 0;
        }

        // 离线资产链自检（.vmesh）：FBX 导入 → 几何修正 → 写盘 → 读盘
        // → 语义等价，外加"坏文件必须被拒"。同样是纯 CPU、不建设备。
        // 为什么挂在 Editor 上而不是 AssetC 上：AssetC 是**工具**，
        // 工具自己的自检不该成为回归入口（它可能根本没被构建）；
        // 而这条链的正确性直接影响渲染，应该跟着应用一起被验证。
        if (std::getenv("MYVK_ASSET_TEST") != nullptr) {
            const int failures = assets::runAssetSelfTest();
            return failures == 0 ? 0 : 1;
        }

        // 游戏 UI 自检（U0~U6）：同样在 Vulkan 之前返回。覆盖缩放公式 /
        // 默认值 / 字体度量 / 文本换行 / 布局比例 / 焦点导航 —— 全是纯 CPU
        // 数值，不需要设备。见 ui2/Ui2SelfTest.h。
        if (std::getenv("MYVK_UI2_TEST") != nullptr) {
            const int failures = ui2::runUi2SelfTest();
            return failures == 0 ? 0 : 1;
        }

        // 工程数据模型自检（启动器 M0/M2）：与上面四条同一条"Vulkan 之前
        // 返回"的路。⚠ 走 **env** 而不是 argv —— `Editor.exe` 丢弃命令行
        // （见文件头 P1：`Editor.exe --frames` 会照常渲染到超时且零提示）。
        if (std::getenv("MYVK_PROJECT_TEST") != nullptr) {
            const int failures = project::runProjectSelfTest();
            return failures == 0 ? 0 : 1;
        }

        // 多选自检（#316）：选择集语义 / 支点 / 多目标撤销。纯 CPU，
        // 同样在 Vulkan 与窗口之前返回。见 editor/MultiSelectSelfTest.h。
        if (std::getenv("MYVK_MULTISELECT_TEST") != nullptr) {
            const int failures = editor::runMultiSelectSelfTest();
            return failures == 0 ? 0 : 1;
        }

        // E29-1 分栏槽位映射（`--selftest` 的等价物，走 env）：老位置 / 搬家 /
        // 交换 / 矩形跟随。⚠ 走 env 而不是 argv —— 本文件头 P1：`Editor.exe`
        // 丢弃命令行，`--frames` 会照常渲染到超时且零提示。
    if (std::getenv("MYVK_LAYOUT_TEST") != nullptr) {
        const int failures = editor::runLayoutSelfTest();
        return failures == 0 ? 0 : 1;
    }

    // P0 能力契约层自检：命令表 / schema / 错误码 / correlationId /
    // dry-run / 权限 / UI 同步。纯 CPU，同样在 Vulkan 之前返回。
    if (std::getenv("MYVK_ENGINE_CMD_TEST") != nullptr) {
        const int failures = editor::runEngineCommandSelfTest();
        return failures == 0 ? 0 : 1;
    }
    // ---- P1：崩溃兜底 / 日志落盘 / 启动面包屑 ----
    // 装在**所有纯 CPU 自检之后**：自检路径在 Vulkan 之前就 return，
    // 不该产生 crash_reports 目录，也不该改动 211 个 verify 脚本的输出。
    core::CrashHandlerOptions crashOpt;
    crashOpt.appName = "Editor";
    if (const char* dir = std::getenv("MYVK_CRASH_DIR"))
        crashOpt.reportDir = dir;
    core::installCrashHandler(crashOpt);
    // P1：先设级别、再开文件 sink —— 顺序有意为之：`LOG-FILE path=` 那行
    // 锚点自身是 INFO，先设级别（例如 ERROR）可以让文件里连这一行都不落，
    // 「级别过滤」的语义才是完整的（先开文件会漏进一行启动期 INFO）。
    if (const char* lvl = std::getenv("MYVK_LOG_LEVEL")) {
        const std::string s(lvl);
        core::LogLevel min = core::LogLevel::Debug;   // 默认全放行
        if (s == "warn" || s == "WARN") min = core::LogLevel::Warn;
        else if (s == "error" || s == "ERROR") min = core::LogLevel::Error;
        else if (s == "info" || s == "INFO") min = core::LogLevel::Info;
        core::setLogMinLevel(min);
    }
    if (const char* logPath = std::getenv("MYVK_LOG_FILE")) {
        core::configureLogFile(logPath);
        VK_LOG_INFO("LOG-FILE path=%s", logPath);
    }
    core::setCrashContext("phase", "editor.startup");

    editor::EditorApp app;
    const int rc = app.run(maxFrames);
    core::setCrashContext("phase", "editor.shutdown");
    core::flushLogSinks();
    core::uninstallCrashHandler();
    return rc;
    } catch (const std::exception& e) {
        VK_LOG_ERROR("Fatal: %s", e.what());
        core::appendBreadcrumb("fatal=std::exception");
        core::writeCrashReport("std::exception escaped main", nullptr,
                               e.what());
        core::flushLogSinks();
        return 1;
    } catch (...) {
        VK_LOG_ERROR("Fatal: non-std exception escaped main");
        core::appendBreadcrumb("fatal=unknown-exception");
        core::writeCrashReport("non-std exception escaped main", nullptr, "");
        core::flushLogSinks();
        return 1;
    }
}
