#pragma once
// ============================================================
// script/ScriptBackend —— 脚本后端的**语言无关契约**
//
// ------------------------------------------------------------
// 为什么需要这一层（一句话）
// ------------------------------------------------------------
// 现在 `ScriptRuntime` 直接持有 `ScriptProgram`（`.vks` 的 AST），于是
// "换一种脚本语言" = "重写 ScriptRuntime 605 行"。这层接口把
// **「什么时候跑」和「怎么跑」分开**：
//
//   ScriptRuntime（唯一 tick 内核）      后端（可插拔）
//     ├ 实例表 / 时间 / 事件派发           ├ VksBackend（现役，包 ScriptProgram）
//     ├ 预算 / 熔断记账                    └ LuaBackend（新增，包 lua_State）
//     └ 面板要读的状态
//
// 接完之后，新语言 = 新增一个 `IScriptBackend` 实现，**不改 ScriptRuntime**。
//
// ------------------------------------------------------------
// 三条纪律（写在这里为了不重复解释）
// ------------------------------------------------------------
// ① **编译产物按路径共享，运行状态按实体独立**（与 ScriptRuntime 同一条）。
//    `ICompiledScript` 是前者，`IScriptInstance` 是后者 —— 一个脚本被 50 个
//    实体挂上时，只编译一次、只占一份内存。
//
// ② **接口里不出现 `Value`**。`Value` 是 `.vks` 的值模型（在 ScriptEngine.h），
//    Lua 用的是 Lua 栈。接口只要"跑"和"报错"，值怎么表达是后端自己的事。
//
// ③ **`tick` 返回 false = 本实例已熔断**。后端负责**在内部**停下，不要抛异常
//    穿过这层 —— 熔断的语义是"这一个实例不再执行"，不是"整个宿主停摆"。
// ============================================================

#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "ecs/Entity.h"

namespace vks {

struct ScriptHost;

// 定义在 ScriptEngine.h（`enum class HookKind : uint8_t`）。这里只前向声明，
// 避免把 823 行的 ScriptEngine.h 拖进每一个包含本头文件的翻译单元。
enum class HookKind : uint8_t;

// ---------------------------------------------------------------- 一帧的输入
//
// ★ S0-a（2026-12-14）新增。**这是摸底时发现的第四个契约缺口**，前三个是
// 具名钩子 / 断点 / 指令预算（见文件末尾"补齐的三项"）。
//
// 缺口长什么样：契约原来只有 `beginPlay` / `tick` / `fireHook` / `resume`
// **四个独立动词**。这对 Lua（`BeginPlay` / `Tick` / `OnCollide` 三个真函数）
// 天然合适，但 `.vks` 是一帧**一次** `ScriptProgram::runFrame`，相位写死在
// 里面：① 声明区 → ② `on start` → ③ 接触事件 → ④ 顶层语句 → ⑤ `on update`。
//
// 于是"先调 beginPlay、再调 tick"在 `.vks` 上是**错的**：它会把 `on update`
// 跑两遍、把顶层语句跑两遍，而**一行错都不报** —— 症状是"变量每帧多加一次"。
// 所以适配层不能靠"把四个动词各转一次"来写，必须有一个"一帧"的入口。
//
// ⚠ 时间语义归**宿主**：`time` / `dt` / `frame` / `simFrame` 都是**入参**。
// 后端不自己累加（`ScriptRuntime` 的 `localTime` / 预览态 `simTime` 那套
// 时间语义是宿主级的，换语言不该换它）。
struct ScriptFrame {
    // ---- in ----
    double time = 0.0;        // 仿真时间（脚本里的 `time`）
    double dt = 0.0;          // 本步时长（已乘 timeScale）
    uint64_t frame = 0;       // 渲染帧号（脚本里的 `frame`）
    uint64_t simFrame = 0;    // 固定步号（脚本里的 `simFrame`）
    // "这是实例的第一帧"。⚠ 后端可以**再**用自己那份 `started` 门控一次
    // （`started()` 为真就忽略）—— 宿主只要"新建实例后第一帧"置真即可，
    // 不必和后端的状态保持同步。
    bool runStart = false;

    // ---- out ----
    uint64_t steps = 0;       // 本帧消耗的步数（诊断 / 熔断记账）
    bool executed = false;    // 这一帧**真的执行了**吗（挂在 wait 里 = false）
    bool paused = false;      // 被断点摁住了
    int pauseLine = 0;        // 停在哪一行（0 = 没停）
};

// ---------------------------------------------------------------- 编译产物
//
// 一个脚本文件编译一次，被 N 个实例共享。**热重载时换的是它**（version 变）。
class ICompiledScript {
public:
    virtual ~ICompiledScript() = default;

    // 相对资产根的路径（`scripts/enemy_patrol.lua`）。面板与日志用。
    virtual const std::string& path() const = 0;

    // 编译成功了吗。false 时 `error()` 是原因（带行号），
    // ⚠ 编译失败**不等于**运行失败：热重载失败时旧版本继续跑。
    virtual bool ok() const = 0;
    virtual const std::string& error() const = 0;

    // 这个脚本实现了哪个钩子。没实现的钩子，宿主**一次都不该调**
    // （等价 UE 的 BlueprintImplementableEvent 没实现 → 不触发）。
    //
    // ⚠ `HookKind::Call` 在这里恒为 **false** —— 具名钩子要按名字查，走
    // `hasNamedHook`。Lua 后端没有 `on call` 对应物（`hookIndexOf` 返回 -1），
    // 所以两边在这里的答案一致，只是原因不同。
    virtual bool hasHook(HookKind h) const = 0;

    // 每次成功编译 +1。热重载检测用**版本号**而不是指针 ——
    // 重编译可能落在同一地址，指针相等会漏判（`.vks` 踩过）。
    // ⚠ 约定：**没编译成功的产物版本号是 0**（与 `ScriptAsset::version()`
    //   同一口径 —— "改了但没编译过"不该让熔断的实例解除）。
    virtual uint64_t version() const = 0;

    // ---- S0-a 补齐 ----

    // ★ 这个脚本里有没有叫 `name` 的**具名钩子**（`.vks` 的 `on call <name>`，
    //   Lua 的真函数 `M.<name>`）。行为树在**加载期**用它把打错字的叶子标红。
    //
    // ⚠ 默认 false = "这个后端没有具名钩子"。P1-2 的断链检测靠它区分
    //   "钩子确定不存在"（照报 `missing-hook`）与"查不了"（闭嘴）——
    //   所以**后端接了具名钩子就必须覆盖它**，否则 Lua 侧会被报成一片红。
    virtual bool hasNamedHook(const std::string& name) const {
        (void)name;
        return false;
    }

    // 可打断点的行（升序去重）。nullptr = 这个后端不支持按行断点，
    // 或脚本没编译成功 —— 宿主据此拒绝"在空行上点断点"这种永不命中的操作。
    virtual const std::vector<int>* executableLines() const { return nullptr; }
};

// ---------------------------------------------------------------- 运行实例
//
// 一个实体挂一个脚本 = 一个实例。字段：身份 / 跨帧状态 / 执行状态，
// 由**后端自己**定义（`.vks` 用 `vars`，Lua 用环境表）。
class IScriptInstance {
public:
    virtual ~IScriptInstance() = default;

    // ---- 一帧（★ S0-a 的主入口）----
    //
    // 宿主每帧对每个实例**只调这一个**。默认实现是"Lua 形状"：
    // `beginPlay` → `tick` → `resume`；`.vks` 适配层**覆盖**它，一次
    // `runFrame` 跑完五个相位。
    //
    // 返回 false = 这一帧没跑成。⚠ **不一定等于熔断**：
    //   · `lastErrorIsCompile()` 为真 → 只是编译失败，实例未熔断、下帧再试；
    //   · 否则 → 已熔断（`failed()` 为真），宿主后续帧不再调。
    virtual bool frame(ScriptHost& host, ScriptFrame& f) {
        if (f.runStart && !beginPlay(host)) return false;
        if (!tick(host, static_cast<float>(f.dt))) return false;
        if (!resume(host, static_cast<float>(f.dt))) return false;
        f.executed = true;
        return true;
    }

    // 首次 tick 之前一次（`.vks` 的 `on start` / Lua 的 `BeginPlay`）。
    // 返回 false = 出错（已写进 lastError），宿主应把它当熔断处理。
    //
    // ⚠ 新代码**不要直接调它** —— 走 `frame()`。它留在接口里是因为
    //   `LuaInstance` 已经按这个形状写完了，而 `frame()` 的默认实现要转调它。
    virtual bool beginPlay(ScriptHost& host) = 0;

    // 每个固定步一次（`on update` / `Tick(dt)`）。同上，走 `frame()`。
    virtual bool tick(ScriptHost& host, float dt) = 0;

    // 接触事件（`on collide` / `OnCollide(o)`）。`other` 是对面那个实体。
    //
    // ⚠⚠ **宿主约定：本帧所有 `fireHook` 必须在 `frame()` 之前投完。**
    //   后端可以立刻执行（Lua 现状），也可以**缓冲到 `frame()` 里按相位派发**
    //   —— `.vks` 必须缓冲：它的相位顺序是 ①start → ②接触 → ③顶层 → ④update，
    //   立刻执行会把 `on update` 提前到接触之前跑，而症状只是"顺序不对"。
    //
    // ⚠ 已知缺口（S0-c 修）：`LuaInstance::fireHook` 现在是立刻执行，所以
    //   首帧的 `OnCollide` 会**早于** `BeginPlay`。接 Lua 进 tick 时必须
    //   把它改成缓冲。
    virtual bool fireHook(ScriptHost& host, HookKind h, ecs::Entity other) = 0;

    // 协程唤醒。宿主在 `tick` 之后、事件之前调一次。
    // 返回 true = 这一帧被唤醒并推进了（或本来就没事可做）。
    // ⚠ 新代码走 `frame()`（默认实现会调它）。
    virtual bool resume(ScriptHost& host, float dt) = 0;

    // 还在 wait 里等吗（面板显示 "Waiting"）。
    virtual bool waiting() const = 0;

    // 熔断了吗。true 之后宿主**不再调 tick/fireHook**，直到 reload 成功或 reset。
    virtual bool failed() const = 0;
    virtual const std::string& lastError() const = 0;

    // 热重载：把编译产物换掉。**跨帧状态必须保留**（`.vks` 靠 Stmt::id 对账，
    // Lua 靠"换 metatable 的 __index"）。
    //
    // ⚠ 返回值有两种含义，别混：
    //   · false = **什么都没做**（`next` 不是本后端的产物 / 没编译成功）——
    //     实例继续用**旧**程序跑（与 `ScriptAsset::load()` "失败时保留上
    //     一次可用的程序" 同一语义）。调用方应保留旧产物。
    //   · true  = 已跟上新版本。**可能整体重启过**（结构变了）——
    //     看 `restartCount()` 变了没有。
    virtual bool reload(std::shared_ptr<ICompiledScript> next) = 0;

    // 面板 / 控制台要看的变量。**按名字排序**（面板不能跳来跳去）。
    // 值转成字符串由后端决定（`.vks` 用 `Value::toStr()`，Lua 用 `tostring`）。
    virtual std::vector<std::pair<std::string, std::string>> snapshotVars() const = 0;

    // ---- S0-a 补齐（全部带默认实现，`LuaInstance` 不改一行也能编译）----

    // ★ 按名字触发具名钩子（行为树动作叶子的落点）。
    //
    // ⚠ 它**不在帧相位里**，必须由调用方在 `frame()` 之后显式调。
    // ⚠ 指令预算与 `frame()` **共用**：`frame()` 清零、`callNamed()` 累加，
    //   读 `stepsThisFrame()`。漏了累加 = 一个叶子就能绕过熔断记账。
    // ⚠ 返回 false = 没这个名字 / 钩子里出错（原因进 `lastError()`）。
    //   **没这个名字必须报错而不是静默成功** —— 行为树叶子拼错函数名时，
    //   静默成功会让敌人"什么都做了"却什么都没发生，而日志一行都没有。
    virtual bool callNamed(ScriptHost& host, const ScriptFrame& f,
                           const std::string& name) {
        (void)host;
        (void)f;
        (void)name;
        return false;
    }

    // `on start` 跑过了吗。宿主用它拼状态串（Idle / Running）。
    // ⚠ 暂停时**不能**置位 —— 否则恢复时 `on start` 的后半段会被整段跳过，
    //   症状是"停在 start 第 3 行"变成"start 剩下几行再也不跑"。
    virtual bool started() const { return true; }

    // ---- 断点 ----
    virtual bool paused() const { return false; }
    virtual int pauseLine() const { return 0; }
    // 继续 / 单步。返回 false = 它本来就没暂停（做统计用）。
    virtual bool resumePaused() { return false; }
    virtual bool stepPaused() { return false; }

    // 面板上"编译错"与"运行期错"要给不同颜色 —— 后端自己分。
    virtual bool lastErrorIsCompile() const { return false; }

    // 本帧累计步数（`frame()` 清零，`callNamed()` 累加）。
    virtual uint64_t stepsThisFrame() const { return 0; }

    // 因热重载结构变化而"整体重启"过几次（面板 / 自检看它）。
    virtual uint32_t restartCount() const { return 0; }

    // 取走并清空本帧的 print 输出。
    // ⚠ 宿主必须**在 `frame()` 与本帧所有 `callNamed()` 之后**排空；
    //   `.vks` 的 `runFrame` 开头会 `ctx.prints->clear()`（见
    //   `ScriptProgram::runFrame`），晚一步就整帧丢输出，而且不报错。
    // ⚠ 可以多次调用（第二次拿到空），所以 tick 与 AI tick 各排一次是安全的。
    virtual void drainPrints(std::vector<std::string>& out) { (void)out; }

    // 回到"从未执行过"的状态（面板 Reset 按钮 / 控制台 `script.reset`）。
    // ⚠ 只清**运行状态**，不改脚本路径（那是场景数据）。
    virtual void resetRuntime() {}
};

// ---------------------------------------------------------------- 后端
class IScriptBackend {
public:
    virtual ~IScriptBackend() = default;

    // "vks" / "lua" —— 日志与面板用。
    virtual const char* name() const = 0;

    // 这个后端接不接这个文件（按扩展名）。`.vks` → "vks"，`.lua` → "lua"。
    // ⚠ 判据是**扩展名**，不是内容嗅探：一份写错的脚本不该靠猜决定谁来跑。
    virtual bool accepts(const std::string& path) const = 0;

    // 编译。**不抛**：失败写进 `ok()/error()`。
    virtual std::shared_ptr<ICompiledScript> compile(const std::string& path,
                                                     const std::string& source) = 0;

    // 建实例。`prog->ok()` 必须为真（宿主负责检查）。
    virtual std::unique_ptr<IScriptInstance> createInstance(
        std::shared_ptr<ICompiledScript> prog, ecs::Entity e) = 0;

    // ★ 这个后端支持**按行断点**吗。`.vks` 支持；Lua 暂不支持（`lua_sethook`
    // 的行钩子没接）。宿主据此决定断点表要不要喂给它 —— 喂给一个不支持的
    // 后端不会出错，只会永远不命中，而"点了没反应"是最难自证的那种失败。
    virtual bool supportsBreakpoints() const { return false; }
};

} // namespace vks
