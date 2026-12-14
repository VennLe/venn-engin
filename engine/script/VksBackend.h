#pragma once
// ============================================================
// script/VksBackend —— `.vks` 自研 VM 的**后端适配层**（S0-a）
//
// 一句话：把 `ScriptProgram` / `ScriptInstance` 适配到 `ScriptBackend.h` 的
// 语言无关契约上，让 `ScriptRuntime`（S0-b）可以对两种语言一视同仁。
//
// ------------------------------------------------------------
// 为什么需要它
// ------------------------------------------------------------
// `ScriptRuntime` 现在直接持有 `ScriptProgram`（`.vks` 的 AST），于是"换一种
// 脚本语言" = "重写 tick 内核"。S0-a 把 `.vks` 那一套收进一个 `IScriptBackend`
// 实现里，`ScriptRuntime` 就只剩"什么时候跑"（实例表 / 时间 / 事件派发 /
// 熔断记账），"怎么跑"归后端。
//
// ⚠ 这一层**是纯新增**：`ScriptRuntime` 还没被改动（S0-b 才改）。所以它现在
// 还没有任何运行时调用方 —— 唯一的用户是 `--selftest script` 的 V 组，
// 那一组的判据是"适配层与直连路径**行为逐位一致**"。**没有那条判据就别接
// 进运行时**：适配层写错的表现几乎全是"脚本少跑一遍 / 多跑一遍"，不崩不红。
//
// ------------------------------------------------------------
// 五条"看起来对实际错"（都是这次摸底 / 实现时确认的）
// ------------------------------------------------------------
// ① **`.vks` 是一帧一次 `runFrame`，不是四个独立动词**。
//    相位写死在 `ScriptProgram::runFrame` 里（声明区 → start → 接触 →
//    顶层 → update）。所以本层**覆盖 `frame()`**，而不是把
//    `beginPlay`/`tick` 各转一次 —— 后者会把 `on update` 跑两遍，
//    症状是"变量每帧多加一次"，一行错都不报。
//
// ② **接触事件必须缓冲**。`fireHook` 只把事件排队，由 `frame()` 一次性
//    交给 `runFrame`（`ScriptFrameInput::contacts`）。立刻执行会把接触
//    提到 `on update` 之前 —— 而 `.vks` 的相位规定接触在 update **之前**，
//    所以缓冲才是对的；立刻执行只是"顺序看起来差不多"。
//    ⚠ 顺带：`ScriptRuntime` 现在的行为**就是**缓冲（`m_contacts` 每帧
//    重建 `in.contacts`），所以这一条也是"与直连路径一致"的要求。
//
// ③ **`callNamed` 的步数是累加不是覆盖**。`runFrame` 开头会 `ctx.steps = 0`，
//    而 `callNamed` 是 `ctx.steps += ...`。本层两份 ctx 各自从 0 开始，
//    再由 `m_steps` 统一记账：`frame()` 清零、`callNamed()` 累加。
//    覆盖的话，一个行为树叶子就能绕过"每帧每实例一份"的诊断预算。
//
// ④ **`runFrame` 开头会 `ctx.prints->clear()`**。所以 `callNamed` 打的
//    print 必须在**下一次 `frame()` 之前**排空，否则整帧消失且不报错。
//    本层把 prints 存在实例上，由宿主 `drainPrints()` 取走。
//
// ⑤ **热重载要对账两份协程**（帧协程 + 具名钩子协程）。漏掉 `callCoro`
//    那一份 = 帧栈里全是悬垂的旧 AST 指针，症状是"改完脚本后敌人随机崩"。
// ============================================================

// ⚠ 这里**必须**包含 ScriptEngine.h（`Value` / `ScriptProgram` /
//   `ScriptFrameInput` 都是完整类型成员）。`LuaBackend.h` 刻意不包含它，
//   因为它对 Lua 侧只暴露 `lua_State*`；本层要直接持有 `.vks` 的变量表，
//   绕不过去。包含进来没有代价：所有使用者（VksBackend.cpp /
//   ScriptRuntime.cpp / ScriptSelfTest.cpp）本来就经由 ScriptRuntime.h 带着它。
#include "script/ScriptEngine.h"

#include <memory>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "script/ScriptBackend.h"

namespace vks {

class VksBackend;

namespace vksbackend {

// 编译产物：包一个 `ScriptProgram`。
class VksCompiled : public ICompiledScript {
public:
    VksCompiled(std::string path);
    ~VksCompiled() override;

    const std::string& path() const override { return m_path; }
    bool ok() const override { return m_ok; }
    const std::string& error() const override { return m_error; }
    bool hasHook(HookKind h) const override;
    uint64_t version() const override { return m_version; }
    bool hasNamedHook(const std::string& name) const override;
    const std::vector<int>* executableLines() const override;

    ScriptProgram* program() const { return m_prog.get(); }

    // 编译（由 `VksBackend::compile` 调）。`debugName` **必须**等于资产路径：
    // 断点表按 `debugName` 匹配（见 `Evaluator::setBreakpoints`），两者不一致
    // 的症状是"断点永远不命中"。
    // ⚠ 编译失败时版本号保持 0（与 `ScriptAsset::version()` 同一口径）。
    bool build(const std::string& source, uint64_t versionIfOk);

    std::string m_path;
    std::string m_error;
    bool m_ok = false;
    uint64_t m_version = 0;   // 0 = 没编译成功（见 ICompiledScript::version）

private:
    std::unique_ptr<ScriptProgram> m_prog;
};

// 运行实例：包 `.vks` 的跨帧状态（变量表 + 两份协程）。
class VksInstance : public IScriptInstance {
public:
    VksInstance(VksBackend* be, std::shared_ptr<VksCompiled> prog, ecs::Entity e);
    ~VksInstance() override;

    // ---- 主入口（见文件头 ①）----
    bool frame(ScriptHost& host, ScriptFrame& f) override;

    // ---- 四个旧动词：`.vks` 不用它们跑帧（见文件头 ①）----
    //   全部"不跑 + 不报错"：真要跑请走 `frame()`。
    bool beginPlay(ScriptHost& host) override;
    bool tick(ScriptHost& host, float dt) override;
    bool resume(ScriptHost& host, float dt) override;

    // 缓冲接触事件（见文件头 ②）
    bool fireHook(ScriptHost& host, HookKind h, ecs::Entity other) override;

    bool waiting() const override { return m_waiting; }
    bool failed() const override { return m_failed; }
    const std::string& lastError() const override { return m_lastError; }
    bool reload(std::shared_ptr<ICompiledScript> next) override;
    std::vector<std::pair<std::string, std::string>> snapshotVars() const override;

    bool callNamed(ScriptHost& host, const ScriptFrame& f,
                   const std::string& name) override;
    bool started() const override { return m_started; }
    bool paused() const override { return m_paused; }
    int pauseLine() const override { return m_pauseLine; }
    bool resumePaused() override;
    bool stepPaused() override;
    bool lastErrorIsCompile() const override { return m_compileErr; }
    uint64_t stepsThisFrame() const override { return m_steps; }
    uint32_t restartCount() const override { return m_restartCount; }
    void drainPrints(std::vector<std::string>& out) override;
    void resetRuntime() override;

    // 自检 / 面板要直接看 `.vks` 的变量表（`ScriptSelfTest` 的 5 个 helper
    // 就是这么读的）。**不**走契约 —— 契约要的是字符串快照。
    std::unordered_map<std::string, Value>& vars() { return m_vars; }
    const std::unordered_map<std::string, Value>& vars() const { return m_vars; }

private:
    // 三类错误，**只有运行期错才熔断**（与 `ScriptRuntime` 逐条对齐）：
    //   · Compile —— 脚本没编译成功。实例**不**熔断，下帧再试（编译错可能
    //     是热重载中途态）；`lastErrorIsCompile()` 为真。
    //   · NoHook —— 调了一个不存在的具名钩子。**报错但不熔断**：行为树叶子
    //     拼错名字不该让整个实例从此不再执行（`ScriptRuntime::callNamed`
    //     就是只 `reportError` 不置 `failed`）。
    //   · Runtime —— 脚本里出错。熔断，宿主后续帧不再调。
    enum class ErrKind { Compile, NoHook, Runtime };
    void fail(const std::string& msg, ErrKind kind);
    void clearRuntimeState();

    VksBackend* m_be = nullptr;
    std::shared_ptr<VksCompiled> m_prog;
    ecs::Entity m_entity{};

    std::unordered_map<std::string, Value> m_vars;
    std::vector<std::string> m_prints;
    std::shared_ptr<ScriptCoroutine> m_coro;      // 帧协程
    std::shared_ptr<ScriptCoroutine> m_callCoro;  // ★ 具名钩子专用（见文件头 ⑤）
    // 本帧缓冲的接触事件（`frame()` 时整体交给 `runFrame`）
    std::vector<ScriptFrameInput::Contact> m_pending;

    bool m_started = false;
    bool m_waiting = false;
    bool m_failed = false;
    bool m_compileErr = false;
    bool m_paused = false;
    int m_pauseLine = 0;
    uint64_t m_steps = 0;
    uint32_t m_restartCount = 0;
    std::string m_lastError;
};

} // namespace vksbackend

class VksBackend : public IScriptBackend {
public:
    const char* name() const override { return "vks"; }
    bool accepts(const std::string& path) const override;
    std::shared_ptr<ICompiledScript> compile(const std::string& path,
                                             const std::string& source) override;
    std::unique_ptr<IScriptInstance> createInstance(
        std::shared_ptr<ICompiledScript> prog, ecs::Entity e) override;
    bool supportsBreakpoints() const override { return true; }

    // 断点表**跨实例共享**（与 `ScriptRuntime::m_bps` 同一张）。可空 =
    // 没有断点，走原来那条路。宿主持有所有权。
    void setBreakpoints(const BreakpointSet* bps) { m_bps = bps; }
    const BreakpointSet* breakpoints() const { return m_bps; }

private:
    const BreakpointSet* m_bps = nullptr;
    // 版本号发号器：**后端内单调**。故意不用 `ScriptEngine` 的那个 ——
    // 适配层的产物生命周期归后端自己管，串到宿主的发号器上会让两边互相猜。
    uint64_t m_versionSeq = 0;
};

} // namespace vks
