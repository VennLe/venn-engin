// ============================================================
// runtime/main.cpp —— 运行时（出货程序）入口
// ============================================================
// 与 editor/main.cpp **完全平行**：同一个 core::Application 主循环，
// 换一个子类。两个可执行文件共用 engine/，互相之间没有依赖。
//
// 这里只做四件事（顺序有意义）：
//   1. 读命令行 / 环境变量 / assets/game.json  → RuntimeConfig
//   2. 无窗口自检（--selftest / MYVK_RUNTIME_SELFTEST）→ 直接 return
//      ⚠ 必须在**创建窗口之前**：自检不该占用 GPU、也不该在无显示环境失败
//   3. 打开日志（落用户目录，见 runtime/RuntimeLog.h）
//   4. 起 RuntimeApp
//
// ------------------------------------------------------------
// 环境变量（全部带 MYVK_RUNTIME_ 前缀，除 MYVK_RUNTIME 本身）
// ------------------------------------------------------------
//   MYVK_RUNTIME=1                     每 60 帧一行 GAME-LOOP（verbose）
//   MYVK_RUNTIME_SCENE=<path>          起始场景
//   MYVK_RUNTIME_WIDTH / _HEIGHT       窗口尺寸
//   MYVK_RUNTIME_FULLSCREEN=0|1
//   MYVK_RUNTIME_MAXFPS / _UNFOCUSED_FPS
//   MYVK_RUNTIME_TIMESCALE=<f>
//   MYVK_RUNTIME_START_STATE=boot|mainmenu|playing
//   MYVK_RUNTIME_TRACE_STATES=1        每次迁移打一行 GAME-STATE
//   MYVK_RUNTIME_SELFTEST=states|determinism|input|character|contact|camera|player
//   MYVK_RUNTIME_GAME_JSON=<path>      覆盖 game.json 的位置
//   MYVK_FIXED_DT=<秒>                 把每帧 dt 钉成常量（确定性对照用）
//   MYVK_PHYS_DUMP=<N>                 每 N 个仿真帧一行 PHYS-BODY
//
// ⚠ `MYVK_*` 一律要过 tools/check_feature_surface.py：`MYVK_RUNTIME_*`
//   按前缀放行，`MYVK_RUNTIME` 与 `MYVK_FIXED_DT` 在 ALLOW_EXACT 里。
// ============================================================

#include "RuntimeApp.h"
#include "RuntimeConfig.h"
#include "RuntimeLog.h"

#include "core/Build.h"
#include "core/CrashHandler.h"
#include "core/Logger.h"

// ------------------------------------------------------------
// G30：下面这些头**只有 dev / QA 版**需要（自检夹具 + 出包子命令）。
// ------------------------------------------------------------
// shipping 版把它们一起 `#if` 掉，不是为了少编译几个文件 —— 而是因为
// 编译进来就会把自检的**输出字符串**（`GAME-STATE-TOTAL` 等）带进
// 二进制。判据 `tools/verify_shipping.py` 是按字节扫 exe 的，所以这里
// 一漏，那个断言就会红（这是有意的：它逼着人别再往 dev 区外面写钩子）。
#if !VENN_SHIPPING
#include "GameState.h"
#include "GameStateStack.h"
#include "GameLoop.h"

#include "ecs/GuidSelfTest.h"
// P2 玩法状态层（--selftest gameplay）：属性 / 状态 / 伤害 / 随机 / 回合。
// ⚠ 这一层**不碰 ECS 也不碰 Vulkan**，所以和上面那批一样能在建窗口之前跑。
#include "gameplay/GameplaySelfTest.h"
#include "i18n/LocaleFile.h"        // C2 自检（--selftest locale）
#include "nav/NavSelfTest.h"        // C8 导航自检（--selftest nav）
#include "ai/AiSelfTest.h"          // P0-2 行为树 + 感知自检（--selftest ai）
#include "interaction/Interaction.h"  // P0-4 交互纯函数层（--selftest interaction）
#include "scene/InteractionSelfTest.h" // P0-4 交互桥层无窗口端到端（同上）
#include "script/HostCaps.h"           // P0-5 宿主能力矩阵（--selftest hostcaps）
#include "animation/TransformClip.h"   // C5 自检（--selftest transformclip）
#include "animation/ExpressionDriver.h" // B6 自检（--selftest expression）
#include "physics/CharacterController.h"
#include "physics/ContactEvents.h"
#include "physics/IslandGround.h"       // 岛面圆盘自检（--selftest island）
#include "character/WingVariants.h"     // 翼两态自检（--selftest wings）
#include "physics/PhysicsWorld.h"

#include "core/InputMap.h"
#include "scene/CameraSystem.h"
#include "scene/CameraMove.h"   // 运镜算子自检（--selftest cameramove）
#include "scene/Prefab.h"
#include "scene/PersistenceSelfTest.h"
#include "scene/SceneIoSelfTest.h"
#include "ui/ThemeSelfTest.h"
#include "scene/SpringArm.h"
#include "sequence/SequencerSystem.h"
#include "dialogue/DialogueRunner.h"

#include "PlayerController.h"
#include "ui/HudSelfTest.h"

#include "audio/AudioSelfTest.h"
#include "assets/LodSelfTest.h"
#include "assets/RampSelfTest.h"
#include "assets/MaterialSelfTest.h"
#include "render/QualityPresets.h"
#include "assets/Pak.h"
#include "project/AssetScan.h"
#include "project/ProjectBuild.h"
#include "project/ProjectCreate.h"
#include "project/ProjectDisplay.h"
#include "project/ProjectFile.h"
#include "game/GameModule.h"
#include "project/RecentList.h"
#include "script/ScriptSelfTest.h"
#include "script/LuaSelfTest.h"
#include "terrain/TerrainSelfTest.h"
#endif

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#if !VENN_SHIPPING
namespace {

// ---------------------------------------------------------------- 自检工具

int g_selftestPass = 0;
int g_selftestFail = 0;

void check(const char* name, bool ok, const char* detail) {
    std::printf("  [%s] %s %s\n", ok ? "PASS" : "FAIL", name, detail);
    if (ok) ++g_selftestPass;
    else ++g_selftestFail;
}

// FNV-1a over the raw bytes of a float — 用来把"一串位置"压成一个可比较的数。
// 逐位比较必须是**位**比较，不能是"差值小于 eps"。
std::uint64_t hashFloat(std::uint64_t h, float v) {
    unsigned char buf[sizeof(float)];
    std::memcpy(buf, &v, sizeof(float));
    for (unsigned char b : buf) {
        h ^= static_cast<std::uint64_t>(b);
        h *= 1099511628211ull;
    }
    return h;
}

// ---------------------------------------------------------------- 自检：状态栈
//
// 断言两件事，都是 GameState.h 里那两条规矩的直接推论：
//   A 迁移序列与预期字符串逐字一致
//   B Paused 压住 Playing 时：Playing **不 update** 但**仍在 render**
int runStateSelftest() {
    std::printf("== selftest: states ==\n");

    // ---- A：迁移序列 ----
    {
        runtime::GameServices svc;
        runtime::GameStateStack stack;
        stack.setTrace(true);
        stack.push(runtime::makeBuiltinState(runtime::StateId::Boot), svc);
        stack.replace(runtime::makeBuiltinState(runtime::StateId::Loading), svc);
        stack.replace(runtime::makeBuiltinState(runtime::StateId::MainMenu), svc);
        stack.push(runtime::makeBuiltinState(runtime::StateId::Playing), svc);
        stack.push(runtime::makeBuiltinState(runtime::StateId::Paused), svc);
        stack.pop(svc);   // 暂停 → 恢复
        stack.pop(svc);   // 退出游戏 → 回主菜单

        const std::string seq = stack.topSequenceString();
        const std::string want =
            "Boot>Loading>MainMenu>Playing>Paused>Playing>MainMenu";
        char detail[512];
        std::snprintf(detail, sizeof(detail), "seq=%s", seq.c_str());
        check("A 迁移序列 Boot>Loading>MainMenu>Playing>Paused>Playing>"
              "MainMenu",
              seq == want, seq == want ? "" : detail);

        char out[512];
        std::snprintf(out, sizeof(out), "seq=%s expect=%s result=%s",
                      seq.c_str(), want.c_str(),
                      seq == want ? "PASS" : "FAIL");
        std::printf("GAME-STATE-TEST %s\n", out);
    }

    // ---- B：Paused 的阻断语义 ----
    {
        unsigned simulateCalls = 0;
        unsigned worldRenders = 0;
        runtime::GameServices svc;
        svc.simulate = [&](float) { ++simulateCalls; };
        svc.renderWorld = [&] { ++worldRenders; };

        runtime::GameStateStack stack;
        auto play = std::make_unique<runtime::BuiltinState>(
            runtime::StateId::Playing);
        auto* playRaw = play.get();
        stack.push(std::move(play), svc);

        auto paused = std::make_unique<runtime::BuiltinState>(
            runtime::StateId::Paused);
        auto* pausedRaw = paused.get();
        stack.push(std::move(paused), svc);

        for (int i = 0; i < 30; ++i) {
            stack.update(svc, 1.0f / 60.0f);
            stack.render(svc);
        }

        const bool okUpdates = (playRaw->updates == 0) && (pausedRaw->updates == 30);
        const bool okRenders = (playRaw->renders == 30) && (pausedRaw->renders == 30);
        const bool okSide = (simulateCalls == 0) && (worldRenders == 30);

        char detail[256];
        std::snprintf(detail, sizeof(detail),
                      "playingUpdates=%u playingRenders=%u pausedUpdates=%u "
                      "pausedRenders=%u worldRenders=%u simulate=%u",
                      playRaw->updates, playRaw->renders, pausedRaw->updates,
                      pausedRaw->renders, worldRenders, simulateCalls);
        check("B1 Paused 压住 Playing → Playing 的 update 被截断", okUpdates,
              detail);
        check("B2 Paused 不截断 render → 画面仍在出帧", okRenders, detail);
        check("B3 玩法仿真停住、世界仍被画 30 次", okSide, detail);

        std::printf("GAME-STATE-TEST paused %s result=%s\n", detail,
                    (okUpdates && okRenders && okSide) ? "PASS" : "FAIL");
    }

    // ---- C：栈空 → 宿主该退出 ----
    {
        runtime::GameServices svc;
        runtime::GameStateStack stack;
        stack.push(runtime::makeBuiltinState(runtime::StateId::MainMenu), svc);
        stack.pop(svc);
        check("C 栈空时 empty() 为真（宿主据此退出，不黑窗卡死）",
              stack.empty(), "");
    }

    std::printf("GAME-STATE-TOTAL pass=%d fail=%d\n", g_selftestPass,
                g_selftestFail);
    return g_selftestFail == 0 ? 0 : 1;
}

// ---------------------------------------------------------------- 自检：定步长
//
// 三条，全部是"确定性能不能成立"的直接前提：
//   A 同一个 dt 序列喂给 GameLoop 的累加器 → 固定步数**恰好**等于预期
//   B 走累加器的结果与直接 stepFixed 的结果**逐位相同**
//   C timeScale = 0 → 一步都不推进、位置零漂移
int runDeterminismSelftest() {
    std::printf("== selftest: determinism ==\n");

    const float kStep = 1.0f / 60.0f;
    const int kSteps = 300;

    // ---- 用一个自由下落的盒子当被测物（没有地面 → 没有接触 → 纯积分，
    //      这样两条驱动路径的差异只可能来自"步进调度"，不可能来自求解器）----
    auto makeWorld = [&]() {
        auto w = std::make_unique<physics::PhysicsWorld>();
        w->settings().fixedTimeStep = kStep;
        w->settings().maxSubSteps = 4;
        physics::RigidBody b;
        b.type = physics::BodyType::Dynamic;
        b.entity = 1;
        b.shape = physics::Shape::box(glm::vec3(0.5f));
        b.position = glm::vec3(0.0f, 0.0f, 1000.0f);
        b.rotation = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
        b.material.density = 500.0f;
        b.massProps = b.shape.massFromDensity(b.material.density);
        b.setFlag(physics::kBodyUseGravity, true);
        b.setFlag(physics::kBodyAllowSleep, true);
        w->addBody(std::move(b));
        return w;
    };

    auto hashPositions = [](const physics::PhysicsWorld& w) {
        std::uint64_t h = 1469598103934665603ull;
        for (const physics::RigidBody& b : w.bodies()) {
            h = hashFloat(h, b.position.x);
            h = hashFloat(h, b.position.y);
            h = hashFloat(h, b.position.z);
            h = hashFloat(h, b.linearVelocity.x);
            h = hashFloat(h, b.linearVelocity.y);
            h = hashFloat(h, b.linearVelocity.z);
        }
        return h;
    };

    // ---- A：GameLoop 的累加器恰好跑 kSteps 步 ----
    std::uint64_t accelSteps = 0;
    {
        runtime::GameLoop loop;
        loop.config().fixedTimeStep = kStep;
        loop.config().maxSubSteps = 4;
        loop.config().timeScale = 1.0f;
        loop.config().maxFps = 0;
        loop.config().unfocusedFps = 0;
        loop.setLogInterval(0);

        runtime::LoopCallbacks cb;
        cb.fixedUpdate = [&](float) { ++accelSteps; };
        for (int i = 0; i < kSteps; ++i) loop.tick(kStep, true, cb);
    }
    {
        char detail[128];
        std::snprintf(detail, sizeof(detail), "accel=%llu expect=%d",
                      static_cast<unsigned long long>(accelSteps), kSteps);
        check("A 累加器跑 300 帧 dt=1/60 → 恰好 300 步",
              accelSteps == static_cast<std::uint64_t>(kSteps), detail);
        std::printf("GAME-DET steps accel=%llu expect=%d result=%s\n",
                    static_cast<unsigned long long>(accelSteps), kSteps,
                    accelSteps == static_cast<std::uint64_t>(kSteps) ? "PASS"
                                                                   : "FAIL");
    }

    // ---- B：累加器路径 vs stepFixed 路径，逐位相同 ----
    std::uint64_t hAccel = 0;
    {
        auto w = makeWorld();
        runtime::GameLoop loop;
        loop.config().fixedTimeStep = kStep;
        loop.config().maxSubSteps = 4;
        loop.config().timeScale = 1.0f;
        loop.config().maxFps = 0;
        loop.config().unfocusedFps = 0;
        loop.setLogInterval(0);
        runtime::LoopCallbacks cb;
        cb.fixedUpdate = [&](float step) { w->step(step); };
        for (int i = 0; i < kSteps; ++i) loop.tick(kStep, true, cb);
        hAccel = hashPositions(*w);
    }
    std::uint64_t hRef = 0;
    {
        auto w = makeWorld();
        for (int i = 0; i < kSteps; ++i) w->stepFixed(kStep);
        hRef = hashPositions(*w);
    }
    {
        char detail[160];
        std::snprintf(detail, sizeof(detail), "accel=%016llx ref=%016llx",
                      static_cast<unsigned long long>(hAccel),
                      static_cast<unsigned long long>(hRef));
        check("B 累加器路径与 stepFixed 路径逐位相同", hAccel == hRef, detail);
        std::printf("GAME-DET accel_hash=%016llx ref_hash=%016llx result=%s\n",
                    static_cast<unsigned long long>(hAccel),
                    static_cast<unsigned long long>(hRef),
                    hAccel == hRef ? "PASS" : "FAIL");
    }

    // ---- C：timeScale = 0 → 完全停住 ----
    {
        auto w = makeWorld();
        for (int i = 0; i < 10; ++i) w->stepFixed(kStep);   // 先动 10 步
        const std::uint64_t before = hashPositions(*w);

        runtime::GameLoop loop;
        loop.config().fixedTimeStep = kStep;
        loop.config().timeScale = 0.0f;
        loop.config().maxFps = 0;
        loop.config().unfocusedFps = 0;
        loop.setLogInterval(0);
        std::uint64_t steps = 0;
        runtime::LoopCallbacks cb;
        cb.fixedUpdate = [&](float step) {
            ++steps;
            w->step(step);
        };
        for (int i = 0; i < 120; ++i) loop.tick(kStep, true, cb);

        const std::uint64_t after = hashPositions(*w);
        char detail[160];
        std::snprintf(detail, sizeof(detail), "steps=%llu moved=%s",
                      static_cast<unsigned long long>(steps),
                      before == after ? "0" : "non-zero");
        check("C timeScale=0 时物理完全停住（位置零漂移）",
              steps == 0 && before == after, detail);
        std::printf("GAME-DET frozen steps=%llu moved=%s result=%s\n",
                    static_cast<unsigned long long>(steps),
                    before == after ? "0" : "non-zero",
                    (steps == 0 && before == after) ? "PASS" : "FAIL");
    }

    std::printf("GAME-DET-TOTAL pass=%d fail=%d\n", g_selftestPass,
                g_selftestFail);
    return g_selftestFail == 0 ? 0 : 1;
}

} // namespace
#endif   // !VENN_SHIPPING（自检夹具区）

int main(int argc, char** argv) {
    // --help / --version 先拦掉：它们不该创建日志文件、也不该起窗口 / 出包。
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--help") == 0 ||
            std::strcmp(argv[i], "-h") == 0) {
            std::printf("%s", runtime::runtimeHelpText());
            return 0;
        }
        // G30：`--version` 是**出货版也保留**的（现场排查第一句话是
        // "你装的是哪个版本"，而玩家没有别的办法告诉你）。
        // 输出必须是单行、稳定格式：`venn 0.2.0 shipping git=xxx`。
        if (std::strcmp(argv[i], "--version") == 0 ||
            std::strcmp(argv[i], "-v") == 0) {
            std::printf("%s\n", core::buildStamp());
            return 0;
        }
    }

#if !VENN_SHIPPING
    // E28-1 出包：`--package <工程根> [--out <目录>] [--release-only]`
    //
    // 为什么出包是**运行时自己的子命令**，而不是一个新的 exe：
    //   · 出包要复制的"游戏 exe"就是运行时的二进制 —— 交给别的工具去读，
    //     就有"工具读到的 exe 和实际跑的不是同一个"的风险（两个 target、
    //     两种构建配置、两份时间戳）。这里直接用 `GetModuleFileNameA` 拿
    //     自己，**打的就是正在执行的那份字节**。
    //   · 也不用多养一条 CMake target / 一个图标 / 一份依赖清单。
    // 代价：`Game.exe` 多认识两个参数（`--help` 里已列出）。
    //
    // ⚠ G30：整段只在 dev/QA 版存在。shipping 的 Game.exe 里**没有**
    //   "给自己打包"这个能力 —— 出包是构建机上的事，玩家手上的 exe 不该
    //   带着一个能把自己的资产吐出来的工具。
    std::vector<std::string> args;
    args.reserve(argc > 1 ? static_cast<std::size_t>(argc - 1) : 0);
    std::string pkgRoot;
    std::string pkgOut;
    bool pkgReleaseOnly = false;
    // G29-a：闭包默认**开**（只打被引用到的资产）。`--no-closure` 退回整棵拷 —
    // 这是出包失败时的第一排查动作："是不是闭包漏了？"
    bool pkgNoClosure = false;
    // G29-b：`--pak` 把 `assets/` 收成单个 `assets.pak`。
    // 默认关 —— 见 ProjectBuild.h 里 BuildSpec::usePak 的说明（pak 必须
    // 单独验过"拷到别处能跑"才配当默认）。
    bool pkgPak = false;
    // G30：要打进包的 exe（空 = 自己这份）。`make` 出来后 bin/ 里同时躺着
    // dev 与 shipping 两份 Game.exe 时，用它可以"用 dev 版当工具、打 shipping 版进去"。
    std::string pkgEngine;
    // pdb 归档：-1 = 按风味自动（shipping 归档 / dev 不归档），0/1 = 显式。
    int pkgPdb = -1;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        // 支持 `--k v` 与 `--k=v`（与 parseRuntimeConfig 的取值方式一致）
        auto take = [&](std::string& dst) {
            const std::size_t eq = a.find('=');
            if (eq != std::string::npos) dst = a.substr(eq + 1);
            else if (i + 1 < argc) dst = argv[++i];
        };
        if (a == "--package") take(pkgRoot);
        else if (a.rfind("--package=", 0) == 0) take(pkgRoot);
        else if (a == "--out") take(pkgOut);
        else if (a.rfind("--out=", 0) == 0) take(pkgOut);
        else if (a == "--engine") take(pkgEngine);
        else if (a.rfind("--engine=", 0) == 0) take(pkgEngine);
        else if (a == "--release-only") pkgReleaseOnly = true;
        else if (a == "--no-closure") pkgNoClosure = true;
        else if (a == "--pak") pkgPak = true;
        else if (a == "--pdb") pkgPdb = 1;
        else if (a == "--no-pdb") pkgPdb = 0;
        else args.push_back(a);
    }
#else
    // shipping：没有出包子命令，命令行原样交给运行时配置去解析
    // （未识别的参数会被忽略 —— 玩家双击快捷方式时带什么都无害）。
    std::vector<std::string> args(argv + 1, argv + argc);
#endif

    try {
        VK_LOG_INFO("=== Venn Engine - Runtime (Game.exe) ===");

        // 日志先开：这样下面 parseRuntimeConfig 打出来的 GAME-CONFIG 也会
        // 落进文件里（排查"配错参数"时那几行最关键）。
        runtime::RuntimeLog log;
        const std::string logPath = log.open("venn");
        if (!logPath.empty()) VK_LOG_INFO("GAME-LOG path=%s", logPath.c_str());

        // G30：风味 / git 号 —— 玩家发来的日志里第一眼要看的就是这一行。
        // 单独一行（而不是塞进 GAME-CONFIG）是因为它**与配置无关**，
        // 配错参数时 GAME-CONFIG 可能压根打不出来。
        VK_LOG_INFO("GAME-BUILD %s", core::buildStamp());

        const runtime::RuntimeConfig cfg = runtime::parseRuntimeConfig(args);

#if !VENN_SHIPPING
        // ---- E28-1 出包：不建窗口、不碰 GPU，做完就退 ----
        if (!pkgRoot.empty()) {
            std::string root = pkgRoot;
            for (char& c : root) {
                if (c == '\\') c = '/';
            }
            while (root.size() > 1 && root.back() == '/') root.pop_back();

            project::BuildSpec bs;
            bs.projectRoot = root;
            bs.engineExe = pkgEngine.empty() ? project::engineExePath() : pkgEngine;
            bs.allowDebugEngine = !pkgReleaseOnly;
            bs.useClosure = !pkgNoClosure;
            bs.usePak = pkgPak;
            // pdb 归档默认**跟着打进包的那个 exe 走**：shipping 归档（崩溃
            // 要能还原栈），dev 不归档（Debug 的 pdb 上百 MB，且拿到包的
            // 那个人本来就有源码）。
            {
                std::string git;
                const std::string flavor =
                    project::probeExeFlavor(bs.engineExe, git);
                bs.copyPdb = (pkgPdb < 0) ? (flavor == "shipping") : (pkgPdb == 1);
                VK_LOG_INFO("PACKAGE-ENGINE exe=%s flavor=%s git=%s pdb=%d",
                            bs.engineExe.c_str(), flavor.c_str(),
                            git.empty() ? "-" : git.c_str(),
                            bs.copyPdb ? 1 : 0);
            }
            if (pkgOut.empty()) {
                // 默认落在工程自己的 `dist/` 下。**不设在工程外**：
                // 工程可能被移到别的盘，"包跟着工程走"最不容易丢。
                // ⚠ 只打包 `assets/` 与 `config/`，所以 `dist/` 不会被卷进
                //   下一次打包（不会自我膨胀）。
                project::ProjectFile pf;
                std::string perr;
                std::string name = "Game";
                if (project::loadProject(root, pf, &perr) && !pf.name.empty()) {
                    name = pf.name;
                }
                for (char& c : name) {
                    if (c == ' ' || c == '/' || c == '\\' || c == ':') c = '_';
                }
                bs.outDir = root + "/dist/" + name;
            } else {
                bs.outDir = pkgOut;
                for (char& c : bs.outDir) {
                    if (c == '\\') c = '/';
                }
            }

            const project::BuildResult br = project::buildProject(bs, nullptr);
            for (const auto& w : br.warnings) {
                VK_LOG_WARN("PACKAGE-WARN %s", w.c_str());
            }
            if (!br.ok) {
                VK_LOG_ERROR("PACKAGE-FAIL %s", br.error.c_str());
                std::printf("PACKAGE-FAIL\n%s\n", br.error.c_str());
                return 2;
            }
            VK_LOG_INFO("PACKAGE-OK out=%s files=%d bytes=%lld pruned=%d",
                        br.outDir.c_str(), br.files, br.bytes, br.pruned);
            std::printf("PACKAGE-OK out=%s files=%d bytes=%lld warnings=%zu "
                        "pruned=%d pak=%d pakEntries=%d pakRaw=%llu "
                        "pakPacked=%llu\n",
                        br.outDir.c_str(), br.files, br.bytes, br.warnings.size(),
                        br.pruned, br.pak ? 1 : 0, br.pakEntries,
                        br.pakRaw, br.pakPacked);
            return 0;
        }
#endif   // !VENN_SHIPPING（出包子命令）

#if !VENN_SHIPPING
        // ---- 无窗口自检：在 Vulkan / 窗口之前返回 ----
        // （与 editor/main.cpp 的 MYVK_PHYS_TEST 同一个位置、同一条理由：
        //   自检不依赖 GPU，就该能在任何机器上跑，且跑得飞快。）
        if (cfg.selftest == "states") return runStateSelftest();
        if (cfg.selftest == "determinism") return runDeterminismSelftest();

        // ---- G16 稳定身份（纯内存，无设备）----
        if (cfg.selftest == "guid") return ecs::runGuidSelfTest() == 0 ? 0 : 1;

        // ---- M2 的五个无窗口自检 ----
        // 每一个都是"跑完打印 TOTAL，失败数当退出码"，与上面两个同一条规矩：
        // 自动化脚本只看最后一行 GAME-*-TOTAL 与进程返回码。
        if (cfg.selftest == "input")
            return core::runInputSelfTest() == 0 ? 0 : 1;
        if (cfg.selftest == "character")
            return physics::runCharacterSelfTest() == 0 ? 0 : 1;
        // 岛面圆盘（星蚀浮岛）：纯数学查询，无窗口无设备，几毫秒。
        // 与 `--selftest character` 的 G 组互补 —— 那边钉"贴地竞争"，
        // 这里钉"圆盘查询本身"。
        if (cfg.selftest == "island")
            return physics::runIslandGroundSelfTest() == 0 ? 0 : 1;
        if (cfg.selftest == "contact")
            return physics::runContactSelfTest() == 0 ? 0 : 1;
        if (cfg.selftest == "camera")
            return scene::runCameraSelfTest() == 0 ? 0 : 1;
        // 运镜体系（2026-10-30）：九个动词是**增量算子**（推两次要能累加）、
        // 镜头光学是纯换算（focal ⇄ fov ⇄ f-stop 的离焦量）、
        // roll/shift 是**新加进老结构**的通道 —— 最后一组专门钉"默认 0 时
        // 老画面逐位不变"。无窗口、无设备，几毫秒。
        if (cfg.selftest == "cameramove")
            return scene::runCameraMoveSelfTest() == 0 ? 0 : 1;
        // C1 过场时间轴：解析 / 采样（含 yaw 最短弧 + step）/ 事件半开区间 /
        // 播放器（首帧 t=0、起点晚播不补发、夹步长、循环回绕、编辑态）。
        // 全部是纯数值 —— 不建 Vulkan 设备，几毫秒跑完。
        if (cfg.selftest == "sequence")
            return sequence::runSequencerSelfTest() == 0 ? 0 : 1;
        // C2 对话（数据层）：解析 / 校验（跳转缺失与 next+choices 并存都算
        // **加载失败**，不是警告）/ 打字机（`cps<=0` = 立刻全出）/ 播放器
        // （有选项时 advance 必须原地不动、越界选择不改状态、结束即撒手）。
        if (cfg.selftest == "dialogue")
            return dialogue::runDialogueSelfTest() == 0 ? 0 : 1;
        // C5：实体 TRS 轨道的运行时消费者（2026-10-31）。
        // 五组：采样（含"必须是 smoothstep 不是线性"）/ 推进（loop 的 fmod 与
        // duration=0 的兜底）/ **没推进就不许写 transform** / 进入时的状态
        // 同步 / 与编辑器同一套插值。纯数值，无窗口。
        if (cfg.selftest == "transformclip")
            return anim::runTransformClipSelfTest() == 0 ? 0 : 1;
        // B6 表情预设 + 眨眼/口型（2026-11-01）：解析/往返/rig 适配/驱动。
        // 全部是纯数值 + 一个空 Scene，不需要窗口或设备。核心是 E 组：
        // **驱动只许写自己拥有的通道**（否则推滑条下一帧就被抹掉）。
        if (cfg.selftest == "expression")
            return anim::runExpressionSelfTest() == 0 ? 0 : 1;
        // G16-5 序列化器三段拆分：parse（纯 CPU）/ instantiate（纯 CPU）/
        // resolve（唯一要 AssetManager）。验收就是**这两段能在没有设备时跑完**，
        // 以及"三段加起来 == 原来那个一把梭的 sceneFromJson"。
        // ⚠ 名字是 `sceneio` 不是 `save`：`save` 已被存档（G17）占了，
        //   两个功能抢一个子命令会让人以为"存档自检只要跑这个就行"。
        if (cfg.selftest == "sceneio")
            return scene::runSceneIoSelfTest() == 0 ? 0 : 1;
        // G17-1 存档**文件层**：结构指纹 / 格式逐字节往返 / v1→v2 迁移 /
        // 原子写（写两次、退 .bak、拒重复 guid）。无窗口无设备。
        // ⚠ diff 与应用（`applySaveGame`）是 G17-2，不在这里。
        if (cfg.selftest == "save")
            return scene::runPersistenceSelfTest() == 0 ? 0 : 1;
        // 主题系统（2026-10-27 二次元改造）：下标稳定 / 每套不同 / 明暗自洽 /
        // 度量 / 越界夹取。纯数值，**不建窗口也不需要 ImGui 上下文** ——
        // applyTheme 在没有 GImGui 时只更新数据（见 ImGuiTheme.cpp）。
        if (cfg.selftest == "theme") return ui::runThemeSelfTest() == 0 ? 0 : 1;
        if (cfg.selftest == "player")
            return runtime::runPlayerSelfTest() == 0 ? 0 : 1;
        // 星蚀浮岛阶段③：翼两态分组切换（按装配命名约定分组 / 幂等 /
        // 归属隔离）。纯 ECS —— 不建窗口、不需要资产。
        if (cfg.selftest == "wings")
            return character::runWingVariantsSelfTest() == 0 ? 0 : 1;
        // 第三人称弹簧臂（= UE SpringArmComponent 的球扫掠 + 穿透优先）。
        // 纯几何 —— 只喂一个 `cast` 回调，不建物理世界，所以也不需要设备。
        // 与 `player` 分开的理由：player 那一组要真的跑角色（物理 + 输入），
        // 慢一个量级；而"墙角漏检 / 贴脸穿透 / 地面钳制符号"这几条是**纯函数**
        // 的错，应该在几毫秒内就能定位。
        if (cfg.selftest == "springarm")
            return scene::runSpringArmSelfTest() == 0 ? 0 : 1;
        // G18：预制体（解析 / 实例化 / 改母版传播 / 覆盖挡传播 / Apply 写回 /
        // Revert / 场景往返 / 从子树导出 / 文件往返）。纯数据 + 空设备
        // AssetManager —— 不开窗口、不建 Vulkan。
        if (cfg.selftest == "prefab")
            return scene::runPrefabSelfTest() == 0 ? 0 : 1;
        // U8：HUD 的血量追随 / 伤害数字寿命 / 血条几何 / config/ui.json 往返。
        // 全是纯数值与文件 IO，不需要窗口也不需要 GPU。
        if (cfg.selftest == "hud") return runtime::runHudSelfTest();
        // E26：画质档位表（档数 / enable 清单单调 / 数值项在 UI 范围内 /
        // 平台映射 / 落盘键数）。纯数据 —— 没有绑定参数时也能跑，
        // 真实链路（apply -> 参数真的变了）由 GUI 用例覆盖。
        if (cfg.selftest == "quality")
            return render::runQualitySelfTest() == 0 ? 0 : 1;
        // G14：解码 / 混音 / 3D / 总线 / ducking / 池 / 流式 / 确定性。
        // ⚠ 全部**不需要声卡也不需要窗口** —— 这是整条音频路线图的地基
        //   （docs/audio_roadmap.md §3.1：混音必须在我们自己的 POD 里，
        //    否则"衰减对不对""ducking 降了几 dB"只能靠耳朵）。
        if (cfg.selftest == "audio")
            return audio::runAudioSelfTest() == 0 ? 0 : 1;
        // G14-5：只把**解析后**的音频配置打出来就退出（不开设备、不开窗口）。
        // 存在的理由：`AUDIO-CONFIG` 那行是 env / game.json 是否真的生效的
        // 唯一证据，而它必须在 `parseRuntimeConfig` 之后才有值。
        // 断言只读这一行 —— 因此这个自检是**纯文本**的，不需要声卡。
        if (cfg.selftest == "audio-config") return 0;
        // W1-5：材质实例语义（跟随 / 不跟随 / 位序 / 只存覆盖项）。
        // 纯数据断言 —— 没有 AssetManager（那要真设备），测的是
        // `Material::syncInstanceParams` 与位掩码工具。
        if (cfg.selftest == "material")
            return assets::runMaterialSelfTest() == 0 ? 0 : 1;
        // W2-3：蒙皮减面（按主 joint 分组 / 权重归一化 / joint 不被平均）。
        // 纯数据 —— `decimateClustered` 不碰 GPU，所以这个自检也不需要设备。
        if (cfg.selftest == "lod")
            return assets::runLodSelfTest() == 0 ? 0 : 1;
        // A6：Toon 色带（查找 / sRGB 编码 / 烘像素一致 / 数据自愈 / 往返）。
        // 纯数据 + 临时文件，不开窗口也不要 GPU。
        if (cfg.selftest == "ramp")
            return assets::runRampSelfTest() == 0 ? 0 : 1;
        // W4：地形资产格式 / 高度场双线性与射线 / 分块 LOD 与裙边 /
        // 角色在 30° 坡上不下滑。纯数值 + 文件 IO，不开窗口也不要 GPU。
        if (cfg.selftest == "terrain")
            return terrain::runTerrainSelfTest() == 0 ? 0 : 1;
        // S0：脚本内核。变量跨帧存活 / 两实例独立 / 熔断 / 本地时间 /
        // 固定步号 / 两个现成夹具逐位不变 / reset / 换脚本 / 回收。
        // 纯数值 + 临时文件 IO，不开窗口也不要 GPU。
        if (cfg.selftest == "script")
            return vks::runScriptSelfTest() == 0 ? 0 : 1;
        // S6 基准：200 实例 × 100 语句/帧的**帧时间**。与 script 分开是因为
        // 它是性能判据（比整套 A~E 组慢一个量级），混进去会让人不想跑自检。
        if (cfg.selftest == "scriptbench")
            return vks::runScriptBench() == 0 ? 0 : 1;
        // Lua 后端：白名单 / 编译 / 执行 / 协程 / 熔断 / 热重载。
        // 与 `script` 分开跑，理由同上 + 它验的是 **VM 层面**的事
        // （os 库在不在、hook 有没有打断死循环），与语言语义无关。
        if (cfg.selftest == "lua")
            return vks::runLuaSelfTest() == 0 ? 0 : 1;
        // `--selftest api`：把 ApiTable **原样**打成 markdown 到 **stdout**。
        // 存在的意义：文档不是手写的第二份真相。改 API → 重跑这条 →
        // `docs/script_api_reference.md` 自动跟上，不可能"文档里有、代码里没有"。
        //
        // ⚠ **落盘不要用这条**（`Game.exe --selftest api > docs/xxx.md`）：
        //   运行日志（`GAME-LOG` / `GAME-BUILD` / `GAME-CONFIG`）与 markdown
        //   都在 stdout，重定向会把日志一起写进文档头部 —— `docs/script_api_reference.md`
        //   前 6 行现在就是这个污染。落盘走下面的 `apidoc`。
        if (cfg.selftest == "api") {
            vks::dumpApiMarkdown();
            return 0;
        }
        // `--selftest apidoc`：把同一份 markdown **直接写进文件**（不经过 stdout）。
        // 与 `api` 共用同一份排版（`buildApiMarkdown`），所以两边不会漂移。
        if (cfg.selftest == "apidoc") {
            const std::string out = "docs/script_api_reference.md";
            std::string err;
            if (!vks::writeApiMarkdown(out, &err)) {
                VK_LOG_ERROR("APIDOC ok=0 path=%s err=%s", out.c_str(), err.c_str());
                return 1;
            }
            VK_LOG_INFO("APIDOC ok=1 path=%s", out.c_str());
            return 0;
        }
        // 启动器 M2：工程数据模型（路径规则 / 逃逸拒绝 / 序列化往返 /
        // 版本拒绝 / 名称消毒 / 目标目录冲突）。纯数值 + 临时目录 IO，
        // 不开窗口也不要 GPU —— 与上面全部同一条"Vulkan 之前返回"的路。
        //
        // ⚠ 四组一起跑（工程数据 / 最近列表 / 画面设置 / 模板创建）。
        //   **聚合写在 `project::runAllProjectSelfTests()` 里**，不在这个文件里：
        //   启动器（`Launcher.exe`）也要跑同一套，两处各写一份"四项相加"
        //   的话，将来加第五组必然漏掉一边 —— 而漏掉的表现是"某个 exe
        //   全绿、其实那一组从没跑过"。
        if (cfg.selftest == "project")
            return project::runAllProjectSelfTests() == 0 ? 0 : 1;

        // `--selftest game`：C++ 游戏模块（M5-c）的 ABI 表完整性 /
        // 注册窗口纪律。**不依赖磁盘上有没有 DLL** —— 真加载的用例要
        // 有工程才有意义（那部分在 `--selftest project` 的 GC 组里，
        // 会真生成一套并尝试 cmake）。
        if (cfg.selftest == "game")
            return game::runGameModuleSelfTest() == 0 ? 0 : 1;

        // E28-1 出包（P 组）：临时造一个工程 → 打包 → 清单对账 / 缺入口必须
        // 失败 / 目标非空必须拒绝 / Debug 引擎必须带 WARNING。纯文件 IO。
        //
        // ⚠ **不并进 `project` 那一组**：那一组测的是"建工程"（模板复制、
        //   占位符、目录联接），这一组测的是"出包"（拷贝、哈希、拒绝覆盖）。
        //   混在一起以后，红了要先把 40 条看完才知道是建错了还是打错了。
        if (cfg.selftest == "package") return project::runBuildSelfTest() == 0 ? 0 : 1;
        // G29-a 引用闭包（S 组）：索引 / 三种引用写法 / 环引用 / 坏 JSON /
        // 未解析必须失败。纯文件 IO，不开窗口。
        if (cfg.selftest == "scan") return project::runScanSelfTest() == 0 ? 0 : 1;
        // G29-b pak 容器（K 组）：编解码往返 / 容器往返 / 三种坏包必须拒绝。
        if (cfg.selftest == "pak") return assets::runPakSelfTest() == 0 ? 0 : 1;
        // C2 本地化编辑（L 组）：外部覆盖层只写"改过"的行 / 撤销回到内置值 /
        // 新增键能持久化。纯文件 IO。
        // ⚠ 它**必须**在中文语言状态下跑（`tr()` 的覆盖只在中文表里生效），
        //   自检内部自己 `setLanguage(1)` / 结束后恢复 0，不依赖外部环境。
        if (cfg.selftest == "locale")
            return i18n::runLocaleSelfTest() == 0 ? 0 : 1;

        // P2 玩法状态层（G~K 六组）：
        //   G 属性求值顺序 / Override / clamp 位置 / 两种百分比 / 三种摘除
        //   H 状态三条叠加规则 / 重建而不是增量 / 装备不被洗 / dot / 到期
        //   I 伤害五步明细 / 护甲曲线 / 穿透 / 易伤 / 护盾 / 真伤 / 过量 / 暴击
        //   J 随机可复现 / 三流不串 / 存档往返 / 边界不消耗 / 洗牌
        //   K 回合行动条 / tie-break / 插队 / 取消 / 阵亡 / 预读一致 / 存档
        // ⚠ 与 `script` / `theme` 同一位置：纯数值 + 内存字符串，不开窗口
        //   也不要 GPU。所以这套是"玩法逻辑能不能交付"的地基闸门。
        if (cfg.selftest == "gameplay")
            return gameplay::runGameplaySelfTest() == 0 ? 0 : 1;

        // C8 导航（A 网格 / B A* / C 视线 / D 吸附 / E 代理 / F 存盘 / G ASCII）：
        // 纯 CPU + 一个空 `scene::Scene`（不建设备、不上传资产）。
        if (cfg.selftest == "nav") return nav::runNavSelfTest() == 0 ? 0 : 1;

        // P0-2 行为树 + 感知（A 内核语义 / B Running 与中断收尾 / C 黑板 /
        // D 确定性 / E 校验 / F JSON / G 感知几何 / H 感知记忆）：
        // 纯数据 + 纯函数，不碰 ECS / Vulkan / 脚本 / 物理，几毫秒跑完。
        if (cfg.selftest == "ai") return ai::runAiSelfTest() == 0 ? 0 : 1;

        // P0-4 交互（V 体积几何 / D 占用差分 / C 条件 / R 规则 / T tween
        // + B 桥层无窗口端到端）：纯数据 + 纯函数 + 一个内存 Scene，
        // 不碰 Vulkan / 物理 / 脚本，几毫秒跑完。
        if (cfg.selftest == "interaction") {
            int passPure = 0;
            int passBridge = 0;
            const int f1 = interaction::runInteractionSelfTest(&passPure);
            const int f2 = scene::runInteractionBridgeSelfTest(&passBridge);
            // ⚠ 两组各写各的计数：让第二组覆盖第一组的 `passOut` 会把
            //   汇总打成"只有桥层那 19 条"，看起来像纯函数组没跑。
            VK_LOG_INFO("INTERACTION-ALL pass=%d fail=%d", passPure + passBridge,
                        f1 + f2);
            return (f1 + f2) == 0 ? 0 : 1;
        }

        // P0-5 宿主能力矩阵（H 表自检）：只校**表本身**（无重复 / 已排序 /
        // 默认宿主全 0 / 装一个只亮一个）。两个宿主的真实矩阵要各起一次进程
        // 打 `HOSTCAP` 行，由 `tools/verify_hostcaps.py` 逐行 diff。
        if (cfg.selftest == "hostcaps") return vks::runHostCapsSelfTest() == 0 ? 0 : 1;

        if (!cfg.selftest.empty()) {
            VK_LOG_WARN("未知自检项 '%s'（可用：states | determinism | input | "
                        "character | contact | camera | player | hud | audio |\n"
                        "                        audio-config | material | lod | "
                        "terrain | script | scriptbench | gameplay | nav | ai | "
                        "interaction | hostcaps | project | "
                        "package | scan | pak | locale）",
                        cfg.selftest.c_str());
        }
#endif   // !VENN_SHIPPING（无窗口自检区）

        // P1：出货程序是玩家真正跑的那份，崩溃现场比编辑器更重要。
        // 报告落在日志同目录，玩家报 bug 时两个文件一起打包即可。
        core::CrashHandlerOptions crashOpt;
        crashOpt.appName = "Game";
        const std::size_t slash = logPath.find_last_of("/\\");
        if (slash != std::string::npos)
            crashOpt.reportDir = logPath.substr(0, slash) + "/crash_reports";
        core::installCrashHandler(crashOpt);
        core::setCrashContext("phase", "game.startup");

        runtime::RuntimeApp app(cfg);
        const int rc = app.run(cfg.maxFrames);
        VK_LOG_INFO("GAME-EXIT code=%d log=%s", rc, logPath.c_str());
        core::flushLogSinks();
        core::uninstallCrashHandler();
        return rc;
    } catch (const std::exception& e) {
        VK_LOG_ERROR("GAME-EXIT fatal: %s", e.what());
        core::appendBreadcrumb("fatal=std::exception");
        core::writeCrashReport("std::exception escaped main", nullptr,
                               e.what());
        core::flushLogSinks();
        return 1;
    }
}
