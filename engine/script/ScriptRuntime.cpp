#include "ScriptRuntime.h"

#include "core/Logger.h"

#include <algorithm>
#include <cctype>
#include "ecs/Components.h"
#include "scene/Scene.h"

#include <utility>

namespace vks {

namespace {

// 热重载轮询间隔。
// ⚠ 为什么在 tick 里节流而不是每步都调：`ScriptAsset::poll()` 本身
//   "时间戳没变就 return false"很便宜，但 `last_write_time` 是**系统调用**，
//   而 tick 是每个固定步一次（60 Hz × 每步几次）—— 一百个脚本就是每秒
//   上万次 stat。0.5 s 与 `ScriptAsset` 时代的观感一致（改完半秒内生效）。
constexpr double kReloadInterval = 0.5;

// 状态变化才打一行（S5）。
//
// ⚠⚠ 这个函数必须被**四条**路径共用：① 实例表同步后（新建 / 换脚本）、
//    ② 熔断跳过（`inst.failed` 帧）、③ 本帧执行失败置熔断、④ 正常跑完。
//    原来只在 ④ 里内联着打，于是 `state=Failed` **一行都不会出现** ——
//    两条失败路径都在 `continue` 之前把 `failed` 置位，日志块根本走不到。
//    F5 第一次跑就是这么红的（面板上红字明明画出来了，日志里查无此行）。
void noteState(const ScriptRuntime& rt, ScriptInstance& inst, ecs::World& w) {
    const char* ns = rt.stateOf(inst);
    if (inst.stateLogged == ns) return;
    inst.stateLogged = ns;
    const std::string* nm = w.name(inst.entity);
    VK_LOG_INFO("SCR-STATE entity=%u name=%s state=%s vars=%zu", inst.entity.id,
                nm ? nm->c_str() : "?", ns, inst.vars.size());
}

// P1：把「脚本语言二义」从**文档声明**升级成**运行时可判定**。
//
// 事实（docs/script_language_contract.md）：本运行时只持有 .vks 的树遍历
// VM；LuaBackend 实现了 IScriptBackend，但只在 LuaSelfTest.cpp 里实例化，
// 全仓没有一处把它接进 ScriptRuntime。以前给 ScriptComponent 填一个 .lua
// 路径，症状是「脚本没跑」—— 解析器按 .vks 语法报错，用户却不知道自己
// 踩的是语言选型问题，还会去翻那份教 106 个 Lua API 的 docs/script_api.md。
//
// 这里只加一条**明确、可判定**的告警，不改执行行为：现有全部 .vks 场景
// 一行日志都不会多（命中 .vks 直接 return），因此不触碰既有回归基线。
// 真正的双后端接线属于 P2（要先给 ScriptRuntime 抽出后端分派层，断点 /
// 热重载 / 实例状态 / 统计四条链都得各做一遍），不在 P1 硬化范围内。
void warnUnsupportedScript(const char* stage, ecs::Entity e,
                           const std::string& path) {
    const auto dot = path.rfind('.');
    std::string ext = dot == std::string::npos ? std::string()
                                               : path.substr(dot);
    for (char& ch : ext)
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    if (ext == ".vks") return;
    VK_LOG_WARN("SCR-LANG stage=%s entity=%u path=%s ext=%s active=vks "
                "status=not_executed doc=docs/script_language_contract.md",
                stage, e.id, path.c_str(), ext.c_str());
}

} // namespace

// ---------------------------------------------------------------- 生命周期

void ScriptRuntime::reset() {
    m_instances.clear();
    m_index.clear();
    m_scene = nullptr;
    m_stats = Stats{};
    // 接触事件跟着场景走：换场景/停止时不能把上一局的碰撞带过来
    m_contacts.clear();
    m_contactCount = 0;
    m_reloadAccum = 0.0;
    m_syncedOnce = false;
}

bool ScriptRuntime::resetInstance(ecs::Entity e) {
    ScriptInstance* inst = find(e);
    if (!inst) return false;
    // 保留 path / enabled / timeScale（那是场景数据），只清**运行状态**。
    inst->vars.clear();
    inst->localTime = 0.0;
    inst->simFrames = 0;
    inst->failed = false;
    inst->started = false;
    inst->runCount = 0;
    inst->stepsLastFrame = 0;
    inst->lastError.clear();
    inst->progVersion = 0;
    inst->prints.clear();
    // ★ S4：协程也必须清 —— 否则 Reset 之后实例**还停在旧的 wait 里**
    //   （wakeAt 是 100 秒后），界面显示"重置成功"但脚本一动不动。
    //   换一个空协程就等于"回到从未执行过的状态"。
    inst->coro = m_engine.makeCoroutine();
    // ★ P0-2：具名钩子协程一并清 —— 与上面同一条理由（Reset 之后不能还停
    //   在旧的 wait 里）。
    inst->callCoro = m_engine.makeCoroutine();
    inst->waitingNow = false;
    // C8：新协程的 pause 位是干净的，镜像也要清 —— 否则面板上"停在第 5 行"
    // 会留在一个已经重置过的实例上，而它其实早就不在那行了。
    inst->paused = false;
    inst->pauseLine = 0;
    // ⚠ stateLogged 故意**不清**：Reset 后状态若仍是 Running，就没必要再打
    //   一行；若从 Failed 变回 Running，变化本身会让 next tick 打印出来。
    return true;
}

ScriptInstance* ScriptRuntime::find(ecs::Entity e) {
    auto it = m_index.find(e.id);
    if (it == m_index.end()) return nullptr;
    ScriptInstance* inst = m_instances[it->second].get();
    // generation 对不上 = 句柄被复用（老实体删了，新实体拿了同一个 id）。
    // ⚠ 必须在这里挡住：否则"删掉 Boss 再建个小怪"会让小怪继承 Boss 的
    //   血量 —— 这类 bug 从日志上完全看不出来。
    if (inst->entity.generation != e.generation) return nullptr;
    return inst;
}

const ScriptInstance* ScriptRuntime::find(ecs::Entity e) const {
    return const_cast<ScriptRuntime*>(this)->find(e);
}

// ---------------------------------------------------------------- 具名钩子（P0-2）
//
// 行为树的动作叶子通过这里调脚本。`.vks` 刻意没有函数（见 ScriptEngine.h
// 的 HookKind 注释），所以形态是 `on call <name> { ... }` 具名钩子。

bool ScriptRuntime::hasCallHook(ecs::Entity e, const std::string& name) const {
    const ScriptInstance* inst = find(e);
    if (!inst) return false;
    ScriptAsset* a = const_cast<ScriptEngine&>(m_engine).get(inst->path);
    ScriptProgram* prog = a ? a->program() : nullptr;
    if (!prog || !prog->valid()) return false;
    return prog->hasCallHook(name);
}

bool ScriptRuntime::callNamed(scene::Scene& sc, ecs::Entity e, const std::string& name,
                              float dt, uint64_t renderFrame) {
    ScriptInstance* inst = find(e);
    if (!inst) return false;
    if (inst->failed) return false;   // 已熔断：与 tick 同一条，不再执行
    if (!inst->enabled) return false;

    ScriptAsset* a = m_engine.get(inst->path);
    ScriptProgram* prog = a ? a->program() : nullptr;
    if (!prog || !prog->valid()) {
        reportError(*inst, "script not compiled: " + inst->path,
                    ScriptInstance::ErrorKind::Compile);
        return false;
    }
    if (!prog->hasCallHook(name)) {
        // ⚠ 没这个名字要**报错**（走 reportError 的去重路径）而不是静默成功 ——
        // 行为树叶子拼错函数名时，静默成功会让敌人"什么都做了"却什么都没
        // 发生，而日志一行都没有。
        reportError(*inst, "no 'on call " + name + "' hook in " + inst->path,
                    ScriptInstance::ErrorKind::Runtime);
        VK_LOG_WARN("SCR-CALL entity=%u name=%s path=%s status=no_such_hook",
                    static_cast<unsigned>(e.id), name.c_str(), inst->path.c_str());
        return false;
    }

    // 具名钩子用**自己的**协程（见 ScriptInstance::callCoro 的注释）。
    if (!inst->callCoro) inst->callCoro = m_engine.makeCoroutine();

    const float ts = inst->timeScale;
    ScriptHost host;
    host.scene = &sc;
    host.entity = inst->entity;
    host.setHealth = m_services.setHealth;
    host.damage = m_services.damage;
    host.popup = m_services.popup;
    host.playSound = m_services.playSound;
    host.stopAllSounds = m_services.stopAllSounds;
    host.setBusVolume = m_services.setBusVolume;
    host.act = m_services.act;

    ScriptRunContext ctx;
    ctx.vars = &inst->vars;
    ctx.prints = &inst->prints;
    ctx.time = inst->localTime;
    ctx.dt = static_cast<double>(dt) * ts;
    ctx.frame = renderFrame;
    ctx.simFrame = inst->simFrames;
    ctx.breakpoints = &m_bps;

    ScriptError err;
    // 告诉宿主"现在轮到谁"（`svc.act.setFlag` 靠它记 writer）。
    m_current = inst;
    const bool ok = prog->callNamed(host, ctx, *inst->callCoro, name, err);
    m_current = nullptr;

    // ⚠ 具名钩子必须**自己**排空 print —— 与 tick 里的 `flushPrints` 同一条
    //   纪律，而且这里更容易漏：
    //   ① `runFrame` 开头会 `ctx.prints->clear()`（ScriptEngine.cpp）；
    //   ② 行为树 tick 排在脚本 tick **之后**（AI 设的 goal 要被同一帧 nav 推进）。
    //   两条合起来 = 钩子里打的 print 在**下一帧开头就被清掉**，永远进不了
    //   `m_printSink`。症状是"钩子明明调到了、脚本也跑完了，日志里一行都没有"
    //   —— 而 `SCR-CALL` 也不会报（`callNamed` 是成功的）。
    //   ⚠ 成功与失败两条路都要排空：报错那条早退的话，"先 print 再炸"的现场
    //   就没有了（与 tick 里那条注释同一个理由）。
    if (m_printSink) {
        for (const std::string& line : inst->prints) m_printSink(*inst, line);
    }
    inst->prints.clear();

    // ⚠ 预算**累加**到 `stepsLastFrame`（而不是覆盖）：具名钩子与 `tick`
    //   共用"每帧每实例一份"的预算，覆盖的话一个叶子就能绕过熔断。
    inst->stepsLastFrame += ctx.steps;

    if (!ok) {
        // 与 tick 一样熔断（不重试到成功为止 —— 那会让坏叶子每帧再炸一次）。
        // ⚠ `reportError` 自己设 `errorKind` + 按内容去重，不要在它之前
        //   手动写 `lastError`（否则去重判据被绕过，同一条错每帧刷一行）。
        inst->failed = true;
        reportError(*inst, "on call " + name + ": " + err.message,
                    ScriptInstance::ErrorKind::Runtime);
        VK_LOG_WARN("SCR-CALL entity=%u name=%s path=%s status=error line=%d msg=%s",
                    static_cast<unsigned>(e.id), name.c_str(), inst->path.c_str(),
                    err.line, err.message.c_str());
        return false;
    }
    return true;
}

// ---------------------------------------------------------------- 断点（C8）

bool ScriptRuntime::addBreakpoint(const std::string& path, int line,
                                  std::string* err) {
    auto bad = [&](const std::string& m) {
        if (err) *err = m;
        return false;
    };
    if (path.empty()) return bad("empty script path");
    if (line <= 0) return bad("line must be >= 1");
    const std::vector<int>* lines = executableLines(path);
    if (!lines || lines->empty())
        return bad("script '" + path + "' has no executable statement (not "
                   "loaded, or it failed to compile)");
    // ⚠ 校验行号真的落在一条语句上：在空行/注释行上点断点**永远不会命中**，
    //   而"点了没反应"是最难自证的那种失败（症状是"断点功能坏了"）。
    if (std::find(lines->begin(), lines->end(), line) == lines->end()) {
        return bad("line " + std::to_string(line) + " has no statement in '" +
                   path + "'");
    }
    m_bps.add(path, line);
    VK_LOG_INFO("SCR-BP add path=%s line=%d total=%zu", path.c_str(), line,
                m_bps.size());
    return true;
}

int ScriptRuntime::removeBreakpoint(const std::string& path, int line) {
    if (!m_bps.has(path, line)) return 0;
    m_bps.remove(path, line);
    VK_LOG_INFO("SCR-BP remove path=%s line=%d total=%zu", path.c_str(), line,
                m_bps.size());
    return 1;
}

int ScriptRuntime::clearBreakpoints() {
    const int n = static_cast<int>(m_bps.size());
    m_bps.clear();
    if (n > 0) VK_LOG_INFO("SCR-BP clear removed=%d", n);
    return n;
}

const std::vector<int>* ScriptRuntime::executableLines(const std::string& path) {
    if (path.empty()) return nullptr;
    // ⚠ 用 `get()` 会把脚本加载进来；面板的选择列表来自 `loadedPaths()`，
    //   所以这里不会"点一下面板就多加载一堆脚本"。`get()` 返回的资产
    //   不搬（map 里的 unique_ptr），指针下一次 pollHotReload 之后仍有效。
    ScriptAsset* a = m_engine.get(path);
    if (!a) return nullptr;
    ScriptProgram* prog = a->program();
    if (!prog || !prog->valid()) return nullptr;
    return &prog->executableLines();
}

int ScriptRuntime::resumeAll() {
    int n = 0;
    for (auto& up : m_instances) {
        ScriptInstance& inst = *up;
        // ⚠ 协程的布局在 `ScriptEngine.cpp` 里才完整，所以放行只能走
        //   `resumeCoroutine()`（自由函数，见 ScriptEngine.h 的注释）。
        if (!inst.paused || !inst.coro) continue;
        if (!resumeCoroutine(*inst.coro)) continue;
        inst.paused = false;
        inst.pauseLine = 0;
        ++n;
        VK_LOG_INFO("SCR-RESUME entity=%u path=%s", inst.entity.id,
                    inst.path.c_str());
    }
    return n;
}

int ScriptRuntime::stepAll() {
    int n = 0;
    for (auto& up : m_instances) {
        ScriptInstance& inst = *up;
        if (!inst.paused || !inst.coro) continue;
        // 单步：放行当前行之后，在**下一条**语句前再停（见 drive() 的注释）。
        if (!stepCoroutine(*inst.coro)) continue;
        inst.paused = false;
        inst.pauseLine = 0;
        ++n;
        VK_LOG_INFO("SCR-STEP entity=%u path=%s", inst.entity.id,
                    inst.path.c_str());
    }
    return n;
}

std::vector<const ScriptInstance*> ScriptRuntime::pausedInstances() const {
    std::vector<const ScriptInstance*> out;
    for (const auto& up : m_instances)
        if (up->paused) out.push_back(up.get());
    // m_instances 的追加顺序就是场景遍历顺序（不稳定）；按实体 id 排一下
    // 让控制台输出与面板顺序一致，自动化断言才不会随机红。
    std::sort(out.begin(), out.end(),
              [](const ScriptInstance* a, const ScriptInstance* b) {
                  return a->entity.id < b->entity.id;
              });
    return out;
}

void ScriptRuntime::reportError(ScriptInstance& inst, const std::string& msg,
                                ScriptInstance::ErrorKind kind) {
    inst.errorKind = kind;
    // ★ P4 的另一半：内容没变就不再报。原实现每帧打一条一模一样的 WARN，
    //   日志被刷爆之后真正的错误反而看不见。
    if (inst.lastError == msg) return;
    inst.lastError = msg;
    if (m_errorSink) {
        m_errorSink(inst, msg);
    } else {
        VK_LOG_WARN("VKS-ERROR entity=%u path=%s %s", inst.entity.id,
                    inst.path.c_str(), msg.c_str());
    }
}

// ---------------------------------------------------------------- 实例表同步

void ScriptRuntime::syncInstances(scene::Scene& sc) {
    // 场景身份变了（编辑态 ↔ 运行态副本 / 换关卡）→ 整体重建。
    // ⚠ 不重建的话，两个场景里 id 相同的实体会互相串状态。
    if (&sc != m_scene) {
        m_instances.clear();
        m_index.clear();
        m_scene = &sc;
    }

    std::vector<char> seen(m_instances.size(), 0);
    ecs::World& w = sc.world();

    // 遍历顺序 = ECS dense 顺序（S-D11 的确定性要求：脚本执行顺序必须
    // 可复现，否则回归脚本逐行比日志的策略直接失效）。
    w.each<ecs::ScriptComponent>(
        [&](ecs::Entity e, ecs::ScriptComponent& scomp) {
            auto it = m_index.find(e.id);
            if (it != m_index.end()) {
                ScriptInstance& inst = *m_instances[it->second];
                if (inst.entity.generation != e.generation) {
                    // 句柄被复用 → 当成一个**新**实体，从头来
                    inst.entity = e;
                    inst.vars.clear();
                    inst.localTime = 0.0;
                    inst.simFrames = 0;
                    inst.failed = false;
                    inst.started = false;
                    inst.runCount = 0;
                    inst.lastError.clear();
                    inst.progVersion = 0;
                }
                seen[it->second] = 1;

                // 换脚本 = 换逻辑，运行状态必须清零（S0 语义）。
                // ⚠ 与"热重载"不同：热重载是**同一个** path 换了 AST，
                //   那边保状态（S-D7），这边换的是另一个文件。
                if (inst.path != scomp.path) {
                    inst.path = scomp.path;
                    warnUnsupportedScript("path_changed", e, inst.path);
                    inst.vars.clear();
                    inst.localTime = 0.0;
                    inst.simFrames = 0;
                    inst.failed = false;
                    inst.started = false;
                    inst.runCount = 0;
                    inst.lastError.clear();
                    inst.progVersion = 0;
                }
                inst.enabled = scomp.enabled;
                inst.timeScale = scomp.timeScale;
                return;
            }

            auto inst = std::make_unique<ScriptInstance>();
            inst->entity = e;
            inst->path = scomp.path;
            warnUnsupportedScript("instance_created", e, inst->path);
            inst->enabled = scomp.enabled;
            inst->timeScale = scomp.timeScale;
            m_index[e.id] = m_instances.size();
            m_instances.push_back(std::move(inst));
            seen.push_back(1);
        });

    // 回收消失的实体。用"整体压缩 + 重建索引"而不是逐个 erase：
    // 后者要么 O(n²)，要么得手工修所有受影响的下标——那种代码改一次错一次。
    bool anyGone = false;
    for (std::size_t i = 0; i < m_instances.size(); ++i) {
        if (!seen[i]) { anyGone = true; break; }
    }
    if (anyGone) {
        std::vector<std::unique_ptr<ScriptInstance>> keep;
        keep.reserve(m_instances.size());
        for (std::size_t i = 0; i < m_instances.size(); ++i) {
            if (seen[i]) keep.push_back(std::move(m_instances[i]));
        }
        m_instances = std::move(keep);
        m_index.clear();
        for (std::size_t i = 0; i < m_instances.size(); ++i) {
            m_index[m_instances[i]->entity.id] = i;
        }
    }

    // ★ S5：同步完把"新出现的 / 状态变了的"实例各报一行。
    //   ⚠ 编辑态**也必须**报 —— 那时 tick 一次都不跑（S-D10：编辑态不许执行
    //     脚本），如果只在 tick 里打，Instances 面板在日志里就是一片空白，
    //     F2 的"Idle → Running"只能靠 Play 之后那条 Running 猜（假绿）。
    for (auto& up : m_instances) noteState(*this, *up, w);
}

// 实体名（找不到返回空）—— 只给接触事件的 Value 缓存名字用
std::string nameOfIn(scene::Scene& sc, ecs::Entity e) {
    const std::string* n = sc.world().name(e);
    return n ? *n : std::string();
}

// ---------------------------------------------------------------- 状态（S5）

const char* ScriptRuntime::stateOf(const ScriptInstance& inst) const {
    if (inst.failed) return "Failed";
    // ⚠ Waiting 必须在 Running 之前判 —— 挂起的实例"跑过"，但这一刻它在等。
    if (inst.waitingNow) return "Waiting";
    // C8：Paused 在 Idle 之前判。停在 `on start` 里的实例 `started` 仍是
    // false（见 tick 里的注释），若按 Idle 报，面板会显示"没跑过"，
    // 而它其实正停在第一行上。
    if (inst.paused) return "Paused";
    if (!inst.started) return "Idle";
    return "Running";
}

std::vector<std::pair<std::string, std::string>>
ScriptRuntime::sortedVars(const ScriptInstance& inst) const {
    std::vector<std::pair<std::string, std::string>> out;
    out.reserve(inst.vars.size());
    for (const auto& kv : inst.vars) out.emplace_back(kv.first, kv.second.toStr());
    // 排序不只是"好看"：自动化断言读的是控制台里那几行，哈希序每次进程都不同。
    std::sort(out.begin(), out.end(),
              [](const std::pair<std::string, std::string>& a,
                 const std::pair<std::string, std::string>& b) {
                  return a.first < b.first;
              });
    return out;
}

// ---------------------------------------------------------------- tick

void ScriptRuntime::tick(scene::Scene& sc, double simTime, float dt,
                         uint64_t renderFrame) {
    syncInstances(sc);

    // ---- 热重载（路径级，与实例表无关）----
    m_reloadAccum += static_cast<double>(dt);
    if (!m_syncedOnce || m_reloadAccum >= kReloadInterval) {
        m_reloadAccum = 0.0;
        m_engine.pollHotReload();
    }
    m_syncedOnce = true;

    Stats st;
    st.total = static_cast<uint32_t>(m_instances.size());

    for (auto& up : m_instances) {
        ScriptInstance& inst = *up;
        if (!inst.enabled || inst.path.empty()) {
            ++st.skipped;
            continue;
        }

        ScriptAsset* asset = m_engine.get(inst.path);
        ScriptProgram* prog = asset ? asset->program() : nullptr;

        // ---- 热重载成功 → 解除熔断（S-D8 的三个出口之一）----
        // ⚠ 用**版本号**而不是指针（见 ScriptAsset::version() 的注释）：
        //   `clear()` 释放旧 Program 之后，allocator 完全可能把新对象放在
        //   同一个地址 → 指针相等 → 误判"没变" → 熔断永不解除。
        //   版本号只在成功编译后才前进，"改了但没编译过"不会解熔断。
        const uint64_t ver = asset ? asset->version() : 0;
        if (ver != inst.progVersion) {
            if (inst.progVersion != 0) {
                // ★ S4 / S-D7 第 3 条：先把"挂在哪条语句上"翻译到新 AST。
                //   ⚠ 此刻旧 Program 已经析构、栈里的 `list` 指针全悬垂，
                //   但 reattach 只读帧里的**数值**（ownerId / ip / kind），
                //   不 deref 旧指针 —— 这是整套设计能成立的前提。
                //   prog 为空（新版本编译失败）时 kept=true：什么都别动，
                //   等它编译好了再做一次对账。
                const bool kept = !prog || prog->reattach(*inst.coro);
                // ★ P0-2：具名钩子的协程也要对账。⚠ 漏了这一条，热重载之后
                //   `callCoro` 的帧栈里全是**悬垂的旧 AST 指针**，下次行为树
                //   叶子触发时直接踩内存 —— 而症状是"改完脚本后敌人随机崩"。
                const bool keptCall =
                    !prog || !inst.callCoro || prog->reattach(*inst.callCoro);
                // 对账成功也留一行（F3）：`vars` 是"变量没被清"的数字证据，
                // 而"变量没清"正是 S-D7 第 1 条要保的东西。
                if (kept && keptCall && prog) {
                    VK_LOG_INFO("VKS-RELOAD-KEEP entity=%u path=%s vars=%zu",
                                inst.entity.id, inst.path.c_str(),
                                inst.vars.size());
                }
                if (!kept || !keptCall) {
                    // 结构变了（增删语句 / 改了钩子）→ 整体重启。
                    // ⚠ 变量清空是"重启"的一部分：不清的话，新脚本里新加的
                    //   `let` 会因为"已有值"被永久跳过。
                    VK_LOG_INFO("VKS-RELOAD-RESTART entity=%u path=%s",
                                inst.entity.id, inst.path.c_str());
                    // 换一个全新的空协程就是"清空"—— 不必看见它的布局
                    inst.coro = m_engine.makeCoroutine();
                    // ★ P0-2：具名钩子协程同样换新（对账失败的那一份）。
                    if (inst.callCoro) inst.callCoro = m_engine.makeCoroutine();
                    inst.vars.clear();
                    inst.started = false;
                    inst.localTime = 0.0;
                    ++inst.restartCount;
                }
                inst.failed = false;
                // ⚠ S-D7 第 2 条写在这里是**刻意**的：`on start` **不重跑**。
                //   `started` 保持原值不动 —— 热重载最常见的用法是"调一个
                //   数字"，此时把出生点重置成"重载时所在的位置"就是错的。
                inst.lastError.clear();
                inst.errorKind = ScriptInstance::ErrorKind::None;
            }
            inst.progVersion = ver;
            // 编译失败时 prog 是 nullptr —— 下面会走"跑不了"分支报错。
        }

        // ---- 熔断：后续帧一律不执行（P4）----
        if (inst.failed) {
            ++st.failed;
            noteState(*this, inst, sc.world());
            continue;
        }

        // ---- 编译没过 / 文件不存在 ----
        if (!prog || !prog->valid()) {
            const std::string msg =
                asset ? asset->lastError().toString()
                      : std::string("script asset unavailable");
            reportError(inst, msg, ScriptInstance::ErrorKind::Compile);
            ++st.failed;
            continue;
        }

        // ---- 时间（P3）----
        const double ts = static_cast<double>(inst.timeScale);
        const double stepDt = static_cast<double>(dt) * ts;
        double time = 0.0;
        if (simTime == kSelfTimed) {
            inst.localTime += stepDt;
            time = inst.localTime;
        } else {
            // 预览态：跟随外部时间轴（编辑器动画要能拖、能回放）
            time = simTime * ts;
            inst.localTime = time;
        }
        ++inst.simFrames;  // P7：固定步号，严格 +1

        // 协程是懒创建的：没写过 wait 的实例也有一份（空栈，几字节），
        // 但这样 tick 里就没有分支判断"要不要建"了。
        if (!inst.coro) inst.coro = m_engine.makeCoroutine();

        // ---- 宿主（唯一接缝）----
        ScriptHost host;
        host.scene = &sc;
        host.entity = inst.entity;
        host.setHealth = m_services.setHealth;
        host.damage = m_services.damage;
        host.popup = m_services.popup;
        host.playSound = m_services.playSound;
        host.stopAllSounds = m_services.stopAllSounds;
        host.setBusVolume = m_services.setBusVolume;
        host.act = m_services.act;   // S2：玩家 / 物理 / 输入，整块拷

        ScriptRunContext ctx;
        ctx.vars = &inst.vars;
        ctx.prints = &inst.prints;
        ctx.time = time;
        ctx.dt = stepDt;
        ctx.frame = renderFrame;
        ctx.simFrame = inst.simFrames;
        // C8：断点表。指针传下去 —— 空表时求值器那两行检查会短路。
        ctx.breakpoints = &m_bps;

        // ---- 本帧要喂给这个实例的东西（S3）----
        ScriptFrameInput in;
        in.runStart = !inst.started;
        // 接触事件：本实体是 a 就把 b 当"对方"，反之亦然。
        // ⚠ 双方都要收到 —— 否则"撞人的一方有反应、被撞的一方没有"，
        //   而这种不对称在双人场景里才会暴露。
        for (const ScriptContact& c : m_contacts) {
            ecs::Entity other;
            bool mine = false;
            if (c.a.id == inst.entity.id && c.a.generation == inst.entity.generation) {
                other = c.b;
                mine = true;
            } else if (c.b.id == inst.entity.id &&
                       c.b.generation == inst.entity.generation) {
                other = c.a;
                mine = true;
            }
            if (!mine) continue;

            ScriptFrameInput::Contact ce;
            ce.other = Value::makeEntity(other, other.valid() ? nameOfIn(sc, other)
                                                              : std::string());
            switch (c.kind) {
                case ScriptContact::Kind::Enter:
                    ce.kind = c.trigger ? HookKind::Trigger : HookKind::Collide;
                    break;
                case ScriptContact::Kind::Stay:
                    // 触发体只管"进去那一下"，Stay 不再派发（否则站在门口
                    // 每步都开一次门）；硬碰撞的 Stay 要派发（持续伤害）。
                    if (c.trigger) continue;
                    ce.kind = HookKind::Collide;
                    break;
                case ScriptContact::Kind::Exit:
                    ce.kind = HookKind::Exit;
                    break;
            }
            in.contacts.push_back(std::move(ce));
        }

        ScriptError err;
        // ⚠ print 的排空必须抽成一个**两处都调**的小函数：报错那条
        //   `continue` 会跳过循环末尾的排空，于是"同一帧里先 print 再报错"
        //   的那句 print 直接消失 —— 而那恰恰是排查现场时最想要的一行
        //   （`print("到了第 5 行")`，第 6 行炸了）。
        //   `verify_director_api.py` 的 ⑨ 就是被这个吞掉的。
        auto flushPrints = [&]() {
            if (!m_printSink) return;
            for (const std::string& line : inst.prints) m_printSink(inst, line);
        };
        // C8：告诉宿主"现在轮到谁"。`svc.act.setFlag` 靠它记 writer ——
        // 那是只能在写入这一刻拿到的信息（见 `currentScriptPath()`）。
        m_current = &inst;
        const bool ok = prog->runFrame(host, ctx, *inst.coro, in, err);
        m_current = nullptr;
        inst.stepsLastFrame = ctx.steps;
        st.steps += ctx.steps;
        // ⚠ 先记住"上一帧是不是已经停着"：暂停中的实例下一帧会在
        //   `runFrame` 开头直接早退并**照样**把 `ctx.paused` 置真，不区分
        //   "刚停住"与"还停着"的话，日志会每帧刷一条（而这条日志正是
        //   自动化唯一能读到行号的地方）。
        const bool wasPaused = inst.paused;
        inst.paused = ctx.paused;
        inst.pauseLine = ctx.paused ? ctx.pauseLine : 0;

        // `on start` 跑过就置位。⚠ 失败时也置位：不然熔断解除后它会重跑
        // start，而"重跑 start"= 把出生点/血量重置 —— S-D7 明确禁止。
        //
        // ⚠⚠ C8 的唯一例外：**暂停时不能置位**。若断点落在 `on start` 里，
        //   置位之后 `in.runStart` 变假，恢复时 `case 1` 会整段跳过 ——
        //   "停在 start 第 3 行"于是变成"start 剩下几行再也不跑"，而且
        //   一条错都不报。保持 false 才能让恢复时从协程栈原处继续。
        if (!ctx.paused) inst.started = true;

        if (ok && ctx.paused) {
            // 被摁住了：不算执行、不算等待，单独计一档。
            ++st.paused;
            inst.waitingNow = false;
            // ⚠ 单独打一行带行号的日志：`SCR-STATE` 只说"Paused"，而调试
            //   时**唯一**真正要读的是"停在第几行"。一帧至多一行
            //   （暂停的实例下一帧直接早退，不会重复打）。
            if (!wasPaused)
                VK_LOG_INFO("SCR-PAUSE entity=%u path=%s line=%d steps=%llu",
                            inst.entity.id, inst.path.c_str(), inst.pauseLine,
                            static_cast<unsigned long long>(ctx.steps));
            noteState(*this, inst, sc.world());
            flushPrints();
            continue;
        }

        if (!ok) {
            inst.failed = true;  // ★ 熔断
            reportError(inst, err.toString(), ScriptInstance::ErrorKind::Runtime);
            ++st.failed;
            // ⚠ Failed 这一行必须在这里打：下一个 `continue` 一走，
            //   循环末尾那段日志就永远到不了。
            noteState(*this, inst, sc.world());
            // 报错前已经 `print` 过的东西也要吐出去（见 flushPrints 的注释）。
            flushPrints();
            continue;
        }

        if (!inst.lastError.empty()) {
            inst.lastError.clear();
            inst.errorKind = ScriptInstance::ErrorKind::None;
        }
        ++inst.runCount;
        // ★ S4：`wait` 还没到点的实例只是"看表"了一圈，不算执行。
        //   E4 的 O(活跃) 全靠这个判据 —— 1000 个实例在等时，每帧
        //   只做一次时间比较，不碰任何语句。
        if (ctx.executed) {
            ++st.executed;
            inst.waitingNow = false;
        } else {
            ++st.skipped;
            inst.waitingNow = true;   // 本帧没动 = 挂在 wait 里
        }

        // 状态变化才打一行（S5）：`Idle → Running → Waiting` 这一串是
        // 自动化唯一能"文本双证"的东西（另一证是面板像素）。
        noteState(*this, inst, sc.world());

        flushPrints();
    }

    m_stats = st;

    // 本步的事件派发完了。⚠ 放在**末尾**而不是开头：开头清会让"先 tick
    // 再投递"的宿主顺序静默丢事件，而那种丢法是逐帧的、看不出规律。
    m_contacts.clear();

    // ④ 统计行（只在 trace 下）—— 默认关，因为它每帧一行。
    if (m_trace) {
        VK_LOG_INFO("GAME-SCRIPT stats total=%u exec=%u failed=%u skipped=%u "
                    "steps=%llu contacts=%zu",
                    st.total, st.executed, st.failed, st.skipped,
                    static_cast<unsigned long long>(st.steps), m_contactCount);
    }
    m_contactCount = 0;
}

} // namespace vks
