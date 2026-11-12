#pragma once
// ============================================================
// editor/EngineCommand —— P0 能力契约层（引擎成熟度审视 §3 的落地）
//
// 这一层解决的是 `docs/engine_maturity_audit_2026-11-12.md` 的三个断层：
//   A 能力没有契约 → 每条命令显式声明 params / returns / undo / permission
//   B 反馈不可预期 → 每条结果都是 CmdResult：ok + code + message + digest
//   C 没有在线会话 → AgentChannel 把这张表挂到常驻 stdio 会话上
//
// ---- 五条硬纪律（与动画平台 P0~P3 同一套 opt-in 纪律）----
//
// ① **不重写既有热路径**。菜单 / 快捷键 / 控制台 lambda 一行不动；
//    `syncFromUi()` 把 CommandRegistry 的命令自动包成零参数 EngineCommand，
//    因此「命令表可枚举 / 每个菜单项映射恰好一条命令」不需要人工搬表。
// ② **默认关闭**。`--agent` 或 `MYVK_EDITOR_AGENT=1` 才起通道；
//    不打开时本层零 IO、零线程、零每帧开销（连 poll 都不调）。
// ③ **锚点兼容旁路**。只新增 `AGENT-CMD` 一条日志，绝不改既有
//    `TAG k=v` 锚点；211 个 verify_*.py 不改一行仍能跑。
// ④ **写操作必声明 undo 或显式不可撤销**。`CmdUndo` 不是注释而是字段，
//    `describe()` 会把它输出给 Agent，`command.list` 能据此自检覆盖率。
// ⑤ **结构化而非字符串**。params 用 JSON schema 子集（name/type/required/
//    default/doc），result 统一 JSON，带 correlationId 与 stateDigest。
//    stateDigest 是 FNV-1a(场景 JSON)，让「零改动 / undo 逐位还原」可判定。
// ============================================================

#include <functional>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

namespace editor {

class EditorContext;
class ConsolePanel;
class CommandRegistry;
class EditorApp;

using Json = nlohmann::json;

// ---------------------------------------------------------------- 错误码
// 统一错误码表。字符串是**协议的一部分**，Agent 靠 code 分支而不是靠
// 解析 message —— message 可以随时改文案给人看，code 不许漂。
enum class CmdErrorCode {
    Ok = 0,
    UnknownCommand,      // 表里没有这条命令
    InvalidParams,       // 缺必填 / 类型不符 / 未知参数 / 请求体不是 JSON
    Unavailable,         // 上下文不具备（无场景、无选中、Play 态不允许等）
    Forbidden,           // 权限不足，或危险命令没给 force
    NotSupported,        // 命令存在但该具体能力未实现（显式失败，不静默）
    NotUndoable,         // 要求 undo 但该命令不可撤销
    Failed,              // 命令执行了但业务判定失败（附 message 说明）
    Internal,            // 抛异常 / 内部不变量被破坏
};

const char* cmdErrorCodeName(CmdErrorCode code);
const char* cmdErrorDefaultMessage(CmdErrorCode code);

// ---------------------------------------------------------------- 声明元数据
enum class CmdPermission {
    Read = 0,       // 纯查询，不改任何状态
    Write = 1,      // 改内存态场景 / 编辑器状态，可撤销
    Dangerous = 2,  // 直写盘 / 起子进程 / 切 Play 态，要求显式 force
};

enum class CmdUndo {
    NotUndoable = 0,  // 显式声明不可撤销（Agent 通道默认拒绝或要求 force）
    Snapshot = 1,     // 走 EditorContext::structuralEdit 整场景快照
    Stack = 2,        // 已有 CommandStack 命令（undo/redo 自身）
};

const char* cmdPermissionName(CmdPermission p);
const char* cmdUndoName(CmdUndo u);

// 参数 schema 的最小子集。type 取 "string"/"number"/"bool"/"object"/
// "array"/"integer"/"any"。未知参数一律报错 —— 拼错参数名静默忽略是
// AI 驱动里最贵的错误（它会以为自己改成功了）。
struct CmdParam {
    std::string name;
    std::string type = "any";
    bool required = false;
    Json defaultValue = Json();   // null = 没有默认值（仅 optional 有意义）
    std::string doc;
};

// ---------------------------------------------------------------- 结构化结果
// 字段与审计报告 §3 的 Result 一一对应，额外补一个 data 承载命令自己的返回体。
struct CmdResult {
    bool ok = false;
    CmdErrorCode code = CmdErrorCode::Internal;
    std::string message;
    std::string correlationId;
    Json data = Json::object();
    std::vector<std::string> affected;  // 受影响的实体 guid / 文件 / 命令 id
    std::string undoToken;              // "stack:<cursor>"，空 = 无
    std::string stateDigest;            // 执行后场景摘要（FNV-1a hex）

    Json toJson() const;
    std::string dump() const { return toJson().dump(); }

    static CmdResult success(std::string msg = "ok");
    static CmdResult fail(CmdErrorCode code, std::string msg);
};

// ---------------------------------------------------------------- 执行上下文
// 全部是**借来的指针**，不拥有。由 EditorApp 每帧组装，AgentChannel
// 只在主线程 onUpdate 里用它，所以不存在跨线程访问 ImGui / 场景的问题。
struct CmdContext {
    EditorContext* ctx = nullptr;
    ConsolePanel* console = nullptr;
    CommandRegistry* uiCommands = nullptr;
    EditorApp* app = nullptr;
    std::string via = "agent";           // "agent" / "cli" / "ui" / "selftest"
    bool dryRun = false;
    CmdPermission maxPermission = CmdPermission::Dangerous;
    bool force = false;
};

// ---------------------------------------------------------------- 命令描述
struct EngineCommand {
    std::string id;
    std::string label;
    std::string category;
    std::string doc;
    std::vector<CmdParam> params;
    CmdPermission permission = CmdPermission::Read;
    CmdUndo undo = CmdUndo::NotUndoable;
    bool supportsDryRun = false;
    // UI 命令表同步过来的命令没有参数校验需求，但仍然是同一张表里的成员。
    bool fromUi = false;
    std::function<CmdResult(const Json&, CmdContext&)> run;

    Json describe() const;   // 给 command.list / command.describe 用
};

// ---------------------------------------------------------------- 唯一事实源
class EngineCommandRegistry {
public:
    static EngineCommandRegistry& get();

    // 重复 id 覆盖前者（与 CommandRegistry 一致，允许宿主热替换实现）。
    void add(EngineCommand c);
    void clear();

    const std::vector<EngineCommand>& all() const { return m_cmds; }
    size_t size() const { return m_cmds.size(); }
    const EngineCommand* find(const std::string& id) const;

    Json describeAll() const;   // 可枚举的命令表（判据 6）

    // 把 E18 的 UI 命令表同步为零参数命令：id 加 "ui." 前缀避免与内建
    // 命令撞名，同时把原 id 记进 data.uiCommandId。返回新增条数。
    // ⚠ 只同步一次（幂等），重复调用不会产生重复项。
    int syncFromUi(CommandRegistry& reg);

    // 统一执行器：解析 → 校验 → 权限 → dry-run → 执行 → 摘要 → 日志。
    // 请求体：{ "id": "任意字符串", "cmd": "entity.list",
    //           "params": {...}, "dryRun": false, "force": false }
    // 返回体永远带同一个 correlationId（id 缺失时自动分配 "auto-N"）。
    CmdResult execute(const Json& request, CmdContext& cx);

    // 自检用：命令表是否 100% 声明了 undo 或显式不可撤销（判据 4）。
    // 返回 {declared, total, missing[]}。
    Json undoCoverage() const;

private:
    std::vector<EngineCommand> m_cmds;
};

// 场景摘要：FNV-1a 64-bit over `sceneToJson(ctx->editorScene())`。
// 用编辑态而不是 activeScene()：Play 态下 activeScene 是运行态副本，
// 摘要会随物理/动画每帧变化，判据「零改动 / undo 逐位还原」就失效了。
std::string sceneStateDigest(const CmdContext& cx);

// 注册 P0 第一批内建命令（见 AgentCommands.cpp）。幂等。
void registerBuiltinEngineCommands();

}  // namespace editor
