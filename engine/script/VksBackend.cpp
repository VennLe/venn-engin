#include "script/VksBackend.h"

#include "core/Logger.h"
#include "scene/Scene.h"

#include <algorithm>
#include <cctype>
#include <utility>

namespace vks {

namespace vksbackend {

// ============================================================
// VksCompiled
// ============================================================

VksCompiled::VksCompiled(std::string path) : m_path(std::move(path)) {}
VksCompiled::~VksCompiled() = default;

bool VksCompiled::build(const std::string& source, uint64_t versionIfOk) {
    // ⚠ `ScriptProgram` 的构造 / 析构必须在 .cpp 里（`Stmt` 只在这里完整）——
    //   头文件里已经只放了 `unique_ptr`，这里补上具体实现。
    m_prog = std::make_unique<ScriptProgram>();
    ScriptError err;
    // debugName = 资产路径。断点表按它匹配，见文件头 / `build` 的注释。
    m_ok = m_prog->compile(source, m_path, err);
    if (m_ok) {
        m_error.clear();
        m_version = versionIfOk;
    } else {
        // ⚠ 失败时版本号**保持 0**：`ScriptRuntime` 靠"版本号变了"解除熔断，
        //   一个编译失败的产物不该把熔断的实例放出来（它根本跑不了）。
        m_error = err.toString();
        m_version = 0;
    }
    return m_ok;
}

bool VksCompiled::hasHook(HookKind h) const {
    // ⚠ `HookKind::Call` 恒 false —— 具名钩子按名字查，走 `hasNamedHook`。
    //   契约里已经写死这一条；这里再挡一次是因为 `.vks` 的 `hooks()` 里
    //   **确实**有 `kind == Call` 的块，放过去会让宿主"按相位调具名钩子"，
    //   症状是"敌人每帧都在攻击"。
    if (h == HookKind::Call) return false;
    if (!m_prog || !m_ok) return false;
    for (const auto& hb : m_prog->hooks()) {
        if (hb && hb->kind == h) return true;
    }
    return false;
}

bool VksCompiled::hasNamedHook(const std::string& name) const {
    if (!m_prog || !m_ok) return false;
    return m_prog->hasCallHook(name);
}

const std::vector<int>* VksCompiled::executableLines() const {
    if (!m_prog || !m_ok) return nullptr;
    return &m_prog->executableLines();
}

// ============================================================
// VksInstance
// ============================================================

VksInstance::VksInstance(VksBackend* be, std::shared_ptr<VksCompiled> prog,
                         ecs::Entity e)
    : m_be(be), m_prog(std::move(prog)), m_entity(e) {
    // 协程是懒创建的（没写过 wait 的实例也有一份空栈，这样 `frame()` 里就
    // 没有"要不要建"的分支）。与 `ScriptRuntime::tick` 同一句注释。
    m_coro = makeScriptCoroutine();
}

VksInstance::~VksInstance() = default;

void VksInstance::fail(const std::string& msg, ErrKind kind) {
    // ⚠ 三类错误只有运行期错才熔断（见头文件 ErrKind 的注释）。
    m_compileErr = (kind == ErrKind::Compile);
    if (kind == ErrKind::Runtime) m_failed = true;
    // 内容没变就不再改写：宿主的错误 sink 靠 `lastError` 的变化去重，
    // 每帧覆盖同一个字符串会让"按内容去重"失效（日志被刷爆）。
    if (m_lastError == msg) return;
    m_lastError = msg;
}

void VksInstance::clearRuntimeState() {
    m_vars.clear();
    m_prints.clear();
    m_pending.clear();
    m_coro = makeScriptCoroutine();
    m_callCoro.reset();
    m_started = false;
    m_waiting = false;
    m_failed = false;
    m_compileErr = false;
    m_paused = false;
    m_pauseLine = 0;
    m_steps = 0;
    m_lastError.clear();
}

bool VksInstance::frame(ScriptHost& host, ScriptFrame& f) {
    // ★ 每帧清零预算（见文件头 ③）：`callNamed` 累加到这一份上。
    m_steps = 0;
    f.steps = 0;
    f.executed = false;
    f.paused = false;
    f.pauseLine = 0;

    if (m_failed) return false;

    ScriptProgram* prog = m_prog ? m_prog->program() : nullptr;
    if (!prog || !m_prog->ok()) {
        fail(m_prog ? m_prog->error() : std::string("script not compiled"),
             ErrKind::Compile);
        return false;
    }

    ScriptRunContext ctx;
    ctx.vars = &m_vars;
    ctx.prints = &m_prints;
    ctx.time = f.time;
    ctx.dt = f.dt;
    ctx.frame = f.frame;
    ctx.simFrame = f.simFrame;
    // C8：断点表。指针传下去 —— 空表时求值器那两行检查会短路。
    ctx.breakpoints = m_be ? m_be->breakpoints() : nullptr;

    ScriptFrameInput in;
    // ⚠ `runStart` 用 `&& !m_started` 再门控一次：宿主只要"新建后第一帧"
    //   置真即可，不必和后端状态同步（契约里写明了这一点）。
    in.runStart = f.runStart && !m_started;
    // 接触事件整体交出去（见文件头 ②）。⚠ 交出去之后**必须清空**：
    // `runFrame` 靠 `coro.contactIndex` 记住"跑到第几个"，下一帧再喂一遍
    // 同样的数组会把已经跑过的事件重跑。
    in.contacts = std::move(m_pending);
    m_pending.clear();

    if (!m_coro) m_coro = makeScriptCoroutine();

    ScriptError err;
    const bool ok = prog->runFrame(host, ctx, *m_coro, in, err);

    m_steps = ctx.steps;
    f.steps = ctx.steps;
    f.executed = ctx.executed;
    f.paused = ctx.paused;
    f.pauseLine = ctx.paused ? ctx.pauseLine : 0;
    m_paused = ctx.paused;
    m_pauseLine = f.pauseLine;

    // ⚠ `on start` 跑过就置位，**失败时也置位** —— 不然熔断解除后它会重跑
    //   start，而"重跑 start"= 把出生点 / 血量重置。
    // ⚠⚠ 唯一例外是**暂停时不能置位**：若断点落在 `on start` 里，置位之后
    //   `in.runStart` 变假，恢复时会整段跳过 —— "停在 start 第 3 行"于是
    //   变成"start 剩下几行再也不跑"，而且一条错都不报。
    if (!ctx.paused) m_started = true;

    if (!ok) {
        // 成功跑过就别留着上一帧的编译错。
        fail(err.toString(), ErrKind::Runtime);
        m_waiting = false;
        return false;
    }

    if (!m_lastError.empty()) {
        m_lastError.clear();
        m_compileErr = false;
    }
    // ★ 挂在 wait 里 = "看表"了一圈，不算执行（宿主据此统计 skipped）。
    m_waiting = !ctx.paused && !ctx.executed;
    return true;
}

// ---- 四个旧动词 ----
// ⚠ 全部"不跑 + 不报错"。理由见文件头 ①：`.vks` 的一帧是**一次** `runFrame`，
//   拆开调会把 `on update` / 顶层语句跑两遍。真要单跑请走 `frame()`。

bool VksInstance::beginPlay(ScriptHost&) { return true; }
bool VksInstance::tick(ScriptHost&, float) { return true; }
bool VksInstance::resume(ScriptHost&, float) { return true; }

bool VksInstance::fireHook(ScriptHost& host, HookKind h, ecs::Entity other) {
    if (m_failed) return false;
    // `runFrame` 只认三种接触相位；其它的一律丢弃（与
    // `ScriptRuntime::tick` 里 `in.contacts` 的构造同一条纪律）。
    if (h != HookKind::Collide && h != HookKind::Trigger && h != HookKind::Exit)
        return true;

    ScriptFrameInput::Contact c;
    c.kind = h;
    // ⚠ 名字是**显示缓存**：`Value::toStr()` 要给出 `Enemy#12` 而不是
    //   `entity#12`（引擎的 Entity 本身不存名字，而 `Value` 拿不到 Scene）。
    //   求值器内部会自己 `nameOf()` 再查一次，但绑定进 `on collide(other)`
    //   的就是这一份 —— 不填的话日志里全是 `entity#12`。
    std::string nm;
    if (host.scene && other.valid()) {
        const std::string* n = host.scene->world().name(other);
        if (n) nm = *n;
    }
    c.other = Value::makeEntity(other, std::move(nm));
    m_pending.push_back(std::move(c));
    return true;
}

bool VksInstance::callNamed(ScriptHost& host, const ScriptFrame& f,
                            const std::string& name) {
    if (m_failed) return false;
    ScriptProgram* prog = m_prog ? m_prog->program() : nullptr;
    if (!prog || !m_prog->ok()) {
        fail(m_prog ? m_prog->error() : std::string("script not compiled"),
             ErrKind::Compile);
        return false;
    }
    if (!prog->hasCallHook(name)) {
        // ⚠ 没这个名字必须**报错**而不是静默成功 —— 行为树叶子拼错函数名时，
        //   静默成功会让敌人"什么都做了"却什么都没发生，而日志一行都没有。
        fail("no 'on call " + name + "' hook in " + m_prog->path(), ErrKind::NoHook);
        VK_LOG_WARN("SCR-CALL entity=%u name=%s path=%s status=no_such_hook",
                    static_cast<unsigned>(m_entity.id), name.c_str(),
                    m_prog->path().c_str());
        return false;
    }

    // ★ 具名钩子用**自己的**协程（见文件头 ⑤）：共用一份的话，叶子里的
    //   `wait` 会和 `on update` 的帧栈互相踩，症状是"敌人卡在 wait 里再也不
    //   更新"，而且不报错。
    if (!m_callCoro) m_callCoro = makeScriptCoroutine();

    ScriptRunContext ctx;
    ctx.vars = &m_vars;
    ctx.prints = &m_prints;
    ctx.time = f.time;
    ctx.dt = f.dt;
    ctx.frame = f.frame;
    ctx.simFrame = f.simFrame;
    ctx.breakpoints = m_be ? m_be->breakpoints() : nullptr;

    ScriptError err;
    const bool ok = prog->callNamed(host, ctx, *m_callCoro, name, err);

    // ★ **累加**（见文件头 ③）：覆盖的话一个叶子就能绕过每帧预算记账。
    m_steps += ctx.steps;
    // ⚠ 具名钩子也可能被断点摁住。
    m_paused = ctx.paused;
    m_pauseLine = ctx.paused ? ctx.pauseLine : 0;

    if (!ok) {
        // 与 `frame()` 一样熔断（不重试到成功为止 —— 那会让坏叶子每帧再炸）。
        fail("on call " + name + ": " + err.message, ErrKind::Runtime);
        VK_LOG_WARN("SCR-CALL entity=%u name=%s path=%s status=error line=%d msg=%s",
                    static_cast<unsigned>(m_entity.id), name.c_str(),
                    m_prog->path().c_str(), err.line, err.message.c_str());
        return false;
    }
    return true;
}

bool VksInstance::reload(std::shared_ptr<ICompiledScript> next) {
    auto* np = dynamic_cast<VksCompiled*>(next.get());
    // ⚠ 不是本后端的产物 / 没编译成功 → **什么都不做**，实例继续用旧程序跑
    //   （与 `ScriptAsset::load()` "失败时保留上一次可用的程序" 同一语义）。
    if (!np || !np->ok()) return false;

    ScriptProgram* prog = np->program();

    // ★ 对账两份协程（见文件头 ⑤）。`reattach` 只读帧里的**数值**
    //   （ownerId / ip / kind），不 deref 旧指针 —— 那是整套设计成立的前提。
    const bool kept = !m_coro || prog->reattach(*m_coro);
    const bool keptCall = !m_callCoro || prog->reattach(*m_callCoro);

    if (!kept || !keptCall) {
        // 结构变了（增删语句 / 改了钩子）→ 整体重启。
        // ⚠ 变量清空是"重启"的一部分：不清的话，新脚本里新加的 `let` 会因为
        //   "已有值"被永久跳过。
        m_coro = makeScriptCoroutine();
        if (m_callCoro) m_callCoro = makeScriptCoroutine();
        m_vars.clear();
        m_prints.clear();
        m_started = false;
        ++m_restartCount;
        VK_LOG_INFO("VKS-RELOAD-RESTART entity=%u path=%s",
                    static_cast<unsigned>(m_entity.id), np->path().c_str());
    } else {
        VK_LOG_INFO("VKS-RELOAD-KEEP entity=%u path=%s vars=%zu",
                    static_cast<unsigned>(m_entity.id), np->path().c_str(),
                    m_vars.size());
    }

    m_prog = std::static_pointer_cast<VksCompiled>(next);
    // ★ 热重载成功 → 解除熔断（三个出口之一）。
    // ⚠ `m_started` **保持原值**：热重载最常见的用法是"调一个数字"，此时把
    //   出生点重置成"重载时所在的位置"就是错的。
    m_failed = false;
    m_compileErr = false;
    m_lastError.clear();
    m_waiting = false;
    m_paused = false;
    m_pauseLine = 0;
    return true;
}

std::vector<std::pair<std::string, std::string>>
VksInstance::snapshotVars() const {
    std::vector<std::pair<std::string, std::string>> out;
    out.reserve(m_vars.size());
    for (const auto& kv : m_vars) out.emplace_back(kv.first, kv.second.toStr());
    // 排序不只是"好看"：自动化断言读的是控制台里那几行，哈希序每次进程都不同。
    std::sort(out.begin(), out.end(),
              [](const std::pair<std::string, std::string>& a,
                 const std::pair<std::string, std::string>& b) {
                  return a.first < b.first;
              });
    return out;
}

bool VksInstance::resumePaused() {
    // ⚠ 协程的布局在 `ScriptEngine.cpp` 里才完整，所以放行只能走自由函数。
    if (!m_paused || !m_coro) return false;
    if (!resumeCoroutine(*m_coro)) return false;
    m_paused = false;
    m_pauseLine = 0;
    VK_LOG_INFO("SCR-RESUME entity=%u path=%s",
                static_cast<unsigned>(m_entity.id),
                m_prog ? m_prog->path().c_str() : "?");
    return true;
}

bool VksInstance::stepPaused() {
    if (!m_paused || !m_coro) return false;
    // 单步：放行当前行之后，在**下一条**语句前再停（见 drive() 的注释）。
    if (!stepCoroutine(*m_coro)) return false;
    m_paused = false;
    m_pauseLine = 0;
    VK_LOG_INFO("SCR-STEP entity=%u path=%s", static_cast<unsigned>(m_entity.id),
                m_prog ? m_prog->path().c_str() : "?");
    return true;
}

void VksInstance::drainPrints(std::vector<std::string>& out) {
    for (std::string& s : m_prints) out.push_back(std::move(s));
    m_prints.clear();
}

void VksInstance::resetRuntime() {
    // ⚠ 保留 `m_prog`（脚本路径是场景数据，Reset 不换脚本）。
    clearRuntimeState();
}

} // namespace vksbackend

// ============================================================
// VksBackend
// ============================================================

bool VksBackend::accepts(const std::string& path) const {
    // ⚠ 判据是**扩展名**（契约里写死）：一份写错的脚本不该靠猜决定谁来跑。
    //   大小写不敏感 —— Windows 上 `Door.VKS` 是同一个文件。
    const auto dot = path.rfind('.');
    if (dot == std::string::npos) return false;
    std::string ext = path.substr(dot);
    for (char& ch : ext)
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    return ext == ".vks";
}

std::shared_ptr<ICompiledScript> VksBackend::compile(const std::string& path,
                                                     const std::string& source) {
    auto c = std::make_shared<vksbackend::VksCompiled>(path);
    // ⚠ 版本号**只在编译成功时前进**（`build` 内部处理失败保持 0）。
    const uint64_t next = m_versionSeq + 1;
    if (c->build(source, next)) m_versionSeq = next;
    return c;
}

std::unique_ptr<IScriptInstance> VksBackend::createInstance(
    std::shared_ptr<ICompiledScript> prog, ecs::Entity e) {
    auto* vp = dynamic_cast<vksbackend::VksCompiled*>(prog.get());
    // ⚠ 传错后端的产物：返回**空实例**（而不是崩）。宿主拿到空指针就知道
    //   "分派错了"，而一个"什么都干的假实例"会让问题沉到运行时。
    if (!vp) {
        VK_LOG_ERROR("VKS-BACKEND createInstance got a non-vks compiled script "
                     "(path=%s)",
                     prog ? prog->path().c_str() : "<null>");
        return nullptr;
    }
    return std::make_unique<vksbackend::VksInstance>(
        this, std::static_pointer_cast<vksbackend::VksCompiled>(prog), e);
}

} // namespace vks
