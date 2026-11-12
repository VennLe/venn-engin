// ============================================================
// editor/EngineCommand.cpp —— 契约层的实现（注册表 / 校验 / 执行器）
// ============================================================

#include "EngineCommand.h"

#include "CommandRegistry.h"      // syncFromUi
#include "EditorContext.h"        // sceneStateDigest 取编辑态场景
#include "ConsolePanel.h"

#include "core/Logger.h"
#include "scene/SceneSerializer.h"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <exception>

namespace editor {
namespace {

// correlationId 自动分配（请求没带 id 时用）。纯单调计数，不要求全局唯一，
// 只要求「同一个请求的结果里 id 与请求一致」和「本次会话内不重复」。
std::atomic<uint64_t> g_autoId{0};

const char* typeName(const Json& v) {
    if (v.is_null()) return "null";
    if (v.is_boolean()) return "bool";
    if (v.is_number_integer()) return "integer";
    if (v.is_number_float()) return "number";
    if (v.is_string()) return "string";
    if (v.is_array()) return "array";
    if (v.is_object()) return "object";
    return "unknown";
}

bool typeMatches(const std::string& want, const Json& v) {
    if (want == "any") return true;
    if (want == "string") return v.is_string();
    if (want == "bool") return v.is_boolean();
    if (want == "number") return v.is_number();
    if (want == "integer") return v.is_number_integer();
    if (want == "object") return v.is_object();
    if (want == "array") return v.is_array();
    return true;   // 未知 type 声明是表写错了，不该让调用方遭殃
}

Json validateParams(const EngineCommand& c, Json params,
                    std::string* err) {
    if (params.is_null()) params = Json::object();
    if (!params.is_object()) {
        *err = "params must be a JSON object";
        return Json();
    }
    for (const CmdParam& p : c.params) {
        auto it = params.find(p.name);
        if (it == params.end()) {
            if (p.required) {
                *err = "missing required param '" + p.name + "'";
                return Json();
            }
            if (!p.defaultValue.is_null()) params[p.name] = p.defaultValue;
            continue;
        }
        if (!typeMatches(p.type, *it)) {
            *err = "param '" + p.name + "' expects " + p.type +
                   ", got " + typeName(*it);
            return Json();
        }
    }
    // 未知参数一律拒绝：拼错参数名静默忽略是 AI 驱动里最贵的失败。
    for (auto it = params.begin(); it != params.end(); ++it) {
        bool known = false;
        for (const CmdParam& p : c.params) {
            if (p.name == it.key()) { known = true; break; }
        }
        if (!known) {
            *err = "unknown param '" + it.key() + "' for command '" +
                   c.id + "'";
            return Json();
        }
    }
    return params;
}

uint64_t fnv1a64(const std::string& s) {
    uint64_t h = 14695981039346656037ull;
    for (unsigned char ch : s) {
        h ^= static_cast<uint64_t>(ch);
        h *= 1099511628211ull;
    }
    return h;
}

std::string toHex16(uint64_t v) {
    static const char kHex[] = "0123456789abcdef";
    std::string out(16, '0');
    for (int i = 15; i >= 0; --i) {
        out[static_cast<size_t>(i)] = kHex[v & 0xF];
        v >>= 4;
    }
    return out;
}

}  // namespace

// ---------------------------------------------------------------- 错误码表

const char* cmdErrorCodeName(CmdErrorCode code) {
    switch (code) {
        case CmdErrorCode::Ok:             return "OK";
        case CmdErrorCode::UnknownCommand: return "UNKNOWN_COMMAND";
        case CmdErrorCode::InvalidParams:  return "INVALID_PARAMS";
        case CmdErrorCode::Unavailable:    return "UNAVAILABLE";
        case CmdErrorCode::Forbidden:      return "FORBIDDEN";
        case CmdErrorCode::NotSupported:   return "NOT_SUPPORTED";
        case CmdErrorCode::NotUndoable:    return "NOT_UNDOABLE";
        case CmdErrorCode::Failed:         return "FAILED";
        case CmdErrorCode::Internal:       return "INTERNAL";
    }
    return "INTERNAL";
}

const char* cmdErrorDefaultMessage(CmdErrorCode code) {
    switch (code) {
        case CmdErrorCode::Ok:             return "ok";
        case CmdErrorCode::UnknownCommand: return "command not found";
        case CmdErrorCode::InvalidParams:  return "invalid parameters";
        case CmdErrorCode::Unavailable:    return "command unavailable in current context";
        case CmdErrorCode::Forbidden:      return "permission denied";
        case CmdErrorCode::NotSupported:   return "capability not supported";
        case CmdErrorCode::NotUndoable:    return "command is not undoable";
        case CmdErrorCode::Failed:         return "command failed";
        case CmdErrorCode::Internal:       return "internal error";
    }
    return "internal error";
}

const char* cmdPermissionName(CmdPermission p) {
    switch (p) {
        case CmdPermission::Read:      return "read";
        case CmdPermission::Write:     return "write";
        case CmdPermission::Dangerous: return "dangerous";
    }
    return "read";
}

const char* cmdUndoName(CmdUndo u) {
    switch (u) {
        case CmdUndo::NotUndoable: return "none";
        case CmdUndo::Snapshot:    return "snapshot";
        case CmdUndo::Stack:       return "stack";
    }
    return "none";
}

// ---------------------------------------------------------------- CmdResult

Json CmdResult::toJson() const {
    Json j = Json::object();
    j["ok"] = ok;
    j["code"] = cmdErrorCodeName(code);
    j["message"] = message.empty()
                       ? std::string(cmdErrorDefaultMessage(code)) : message;
    j["correlationId"] = correlationId;
    j["data"] = data.is_null() ? Json::object() : data;
    j["affected"] = affected;
    j["undoToken"] = undoToken;
    j["stateDigest"] = stateDigest;
    return j;
}

CmdResult CmdResult::success(std::string msg) {
    CmdResult r;
    r.ok = true;
    r.code = CmdErrorCode::Ok;
    r.message = std::move(msg);
    return r;
}

CmdResult CmdResult::fail(CmdErrorCode code, std::string msg) {
    CmdResult r;
    r.ok = false;
    r.code = code;
    r.message = std::move(msg);
    return r;
}

// ---------------------------------------------------------------- describe

Json EngineCommand::describe() const {
    Json j = Json::object();
    j["id"] = id;
    j["label"] = label;
    j["category"] = category;
    j["doc"] = doc;
    j["permission"] = cmdPermissionName(permission);
    j["undo"] = cmdUndoName(undo);
    j["supportsDryRun"] = supportsDryRun;
    j["fromUi"] = fromUi;
    j["implemented"] = static_cast<bool>(run);
    Json ps = Json::array();
    for (const CmdParam& p : params) {
        Json q = Json::object();
        q["name"] = p.name;
        q["type"] = p.type;
        q["required"] = p.required;
        q["hasDefault"] = !p.defaultValue.is_null();
        q["doc"] = p.doc;
        ps.push_back(std::move(q));
    }
    j["params"] = std::move(ps);
    return j;
}

// ---------------------------------------------------------------- 注册表

EngineCommandRegistry& EngineCommandRegistry::get() {
    static EngineCommandRegistry inst;
    return inst;
}

void EngineCommandRegistry::add(EngineCommand c) {
    if (c.id.empty()) return;
    for (auto& e : m_cmds) {
        if (e.id == c.id) { e = std::move(c); return; }
    }
    m_cmds.push_back(std::move(c));
}

void EngineCommandRegistry::clear() { m_cmds.clear(); }

const EngineCommand* EngineCommandRegistry::find(const std::string& id) const {
    for (const auto& c : m_cmds) if (c.id == id) return &c;
    return nullptr;
}

Json EngineCommandRegistry::describeAll() const {
    Json j = Json::object();
    j["protocol"] = "venn-agent/1";
    j["count"] = m_cmds.size();
    Json arr = Json::array();
    for (const auto& c : m_cmds) arr.push_back(c.describe());
    j["commands"] = std::move(arr);
    return j;
}

Json EngineCommandRegistry::undoCoverage() const {
    Json j = Json::object();
    j["total"] = m_cmds.size();
    // 「声明覆盖率」= 100% 是**类型系统保证**的：CmdUndo 是必填枚举字段，
    // 没有「忘了写」这个状态（默认 NotUndoable 本身就是显式声明，执行器
    // 会对写命令额外要求 force）。所以这里真正值得暴露给审计的不是
    // 一个恒为 1 的比例，而是「哪些写命令不可撤销」这份可核对的清单，
    // 以及可撤销写命令的占比 —— 判据 4 关心的是「没有漏声明且不可撤销
    // 的都显式可见」，不是「所有东西都必须能撤销」。
    size_t writeCmds = 0, undoableWrites = 0;
    Json notUndoable = Json::array();
    Json missing = Json::array();
    for (const auto& c : m_cmds) {
        if (c.undo != CmdUndo::NotUndoable &&
            c.undo != CmdUndo::Snapshot && c.undo != CmdUndo::Stack) {
            missing.push_back(c.id);   // 枚举值越界（防御未来扩展）
        }
        if (c.permission == CmdPermission::Read) continue;
        ++writeCmds;
        if (c.undo == CmdUndo::Snapshot || c.undo == CmdUndo::Stack) {
            ++undoableWrites;
        } else {
            notUndoable.push_back(c.id);
        }
    }
    const size_t declared = m_cmds.size() - missing.size();
    j["declared"] = declared;
    j["coverage"] = m_cmds.empty() ? 1.0
        : static_cast<double>(declared) / static_cast<double>(m_cmds.size());
    j["missing"] = std::move(missing);
    j["writeCommands"] = writeCmds;
    j["undoableWriteCommands"] = undoableWrites;
    j["undoableWriteRatio"] = writeCmds == 0 ? 1.0
        : static_cast<double>(undoableWrites) / static_cast<double>(writeCmds);
    j["explicitlyNotUndoable"] = std::move(notUndoable);
    return j;
}

int EngineCommandRegistry::syncFromUi(CommandRegistry& reg) {
    int added = 0;
    for (const CommandDesc& d : reg.all()) {
        const std::string id = "ui." + d.id;
        if (find(id)) continue;       // 幂等
        EngineCommand c;
        c.id = id;
        c.label = d.label;
        c.category = d.category.empty() ? "UI" : d.category;
        c.doc = "Editor command palette entry (zero-argument)."
                " Original id: " + d.id;
        c.permission = CmdPermission::Write;
        c.undo = CmdUndo::NotUndoable;   // 显式声明：UI lambda 没有统一 undo
        c.supportsDryRun = false;
        c.fromUi = true;
        // ⚠ 捕获的是**原命令 id 字符串**，不是 CommandDesc 指针 ——
        //   reg.all() 返回引用，宿主后续 add() 可能让 vector 扩容失效。
        const std::string uiId = d.id;
        c.run = [uiId](const Json&, CmdContext& cx) -> CmdResult {
            if (!cx.uiCommands) {
                return CmdResult::fail(CmdErrorCode::Unavailable,
                                       "UI command registry not available");
            }
            // 与用户点菜单完全同一条路径：CommandRegistry::run 会做
            // when() 判定、MRU 记录、CMD-RUN 日志锚点。返回 false 必须
            // 变成结构化失败，不能像旧实现那样无条件当成功。
            const CommandDesc* desc = cx.uiCommands->find(uiId.c_str());
            if (!desc || !CommandRegistry::available(*desc)) {
                return CmdResult::fail(CmdErrorCode::Unavailable,
                                       "UI command unavailable: " + uiId);
            }
            if (!cx.uiCommands->run(uiId.c_str(), cx.via.c_str())) {
                return CmdResult::fail(CmdErrorCode::Failed,
                                       "UI command reported failure: " + uiId);
            }
            CmdResult r = CmdResult::success("ui command executed");
            r.data["uiCommandId"] = uiId;
            return r;
        };
        add(std::move(c));
        ++added;
    }
    return added;
}

// ---------------------------------------------------------------- 统一执行器

CmdResult EngineCommandRegistry::execute(const Json& request, CmdContext& cx) {
    // ---- ① correlationId：请求里给什么就原样带回什么 ----
    std::string corr;
    if (request.is_object() && request.contains("id") &&
        request["id"].is_string()) {
        corr = request["id"].get<std::string>();
    }
    if (corr.empty()) {
        corr = "auto-" + std::to_string(++g_autoId);
    }

    auto finish = [&](CmdResult r) -> CmdResult {
        r.correlationId = corr;
        if (r.stateDigest.empty()) {
            std::string d = sceneStateDigest(cx);
            if (!d.empty()) r.stateDigest = d;
        }
        core::logMessage(core::LogLevel::Info,
                         "AGENT-CMD id=%s cmd=%s ok=%d code=%s via=%s",
                         corr.c_str(),
                         (request.is_object() && request.contains("cmd") &&
                          request["cmd"].is_string())
                             ? request["cmd"].get<std::string>().c_str()
                             : "?",
                         r.ok ? 1 : 0, cmdErrorCodeName(r.code),
                         cx.via.c_str());
        return r;
    };

    if (!request.is_object()) {
        return finish(CmdResult::fail(CmdErrorCode::InvalidParams,
                                      "request must be a JSON object"));
    }
    if (!request.contains("cmd") || !request["cmd"].is_string()) {
        return finish(CmdResult::fail(CmdErrorCode::InvalidParams,
                                      "request.cmd must be a string"));
    }
    const std::string id = request["cmd"].get<std::string>();
    const EngineCommand* c = find(id);
    if (!c) {
        return finish(CmdResult::fail(CmdErrorCode::UnknownCommand,
                                      "unknown command '" + id +
                                      "'; see command.list"));
    }
    if (!c->run) {
        return finish(CmdResult::fail(CmdErrorCode::NotSupported,
                                      "command '" + id + "' has no handler"));
    }

    // ---- ② 参数校验：错参数必须在碰任何状态之前失败 ----
    Json params = Json::object();
    if (request.contains("params")) params = request["params"];
    std::string err;
    params = validateParams(*c, std::move(params), &err);
    if (!err.empty()) {
        CmdResult r = CmdResult::fail(CmdErrorCode::InvalidParams, err);
        r.data["command"] = id;
        return finish(r);
    }

    // ---- ③ 权限 / force ----
    // ⚠ 每轮**强制归零再读请求**：CmdContext 是在会话里复用的，若只在
    //   请求带了字段时才覆盖，上一条的 force / dryRun 会泄漏到下一条 ——
    //   表现是「Agent 只给第一条危险命令加了 force，后面所有危险命令
    //   都被静默放行」。自检 C2/C5 就是这么抓到的，不能靠调用方记得重置。
    cx.dryRun = false;
    cx.force = false;
    if (request.contains("dryRun") && request["dryRun"].is_boolean())
        cx.dryRun = request["dryRun"].get<bool>();
    if (request.contains("force") && request["force"].is_boolean())
        cx.force = request["force"].get<bool>();
    if (static_cast<int>(c->permission) > static_cast<int>(cx.maxPermission)) {
        return finish(CmdResult::fail(CmdErrorCode::Forbidden,
                                      "permission '" +
                                      std::string(cmdPermissionName(c->permission)) +
                                      "' exceeds channel limit"));
    }
    if (c->permission == CmdPermission::Dangerous && !cx.force) {
        return finish(CmdResult::fail(CmdErrorCode::Forbidden,
                                      "dangerous command requires force=true"));
    }
    if (c->undo == CmdUndo::NotUndoable &&
        c->permission != CmdPermission::Read && !cx.force) {
        return finish(CmdResult::fail(CmdErrorCode::NotUndoable,
                                      "command '" + id +
                                      "' is not undoable; pass force=true"));
    }

    // ---- ④ dry-run：写命令一律**不执行**，零改动是可证明的 ----
    if (cx.dryRun && c->permission != CmdPermission::Read) {
        CmdResult r = CmdResult::success("dry-run: no changes applied");
        r.data["dryRun"] = true;
        r.data["wouldExecute"] = id;
        r.data["supportsDryRun"] = c->supportsDryRun;
        return finish(r);
    }

    // ---- ⑤ 执行 ----
    CmdResult r;
    try {
        r = c->run(params, cx);
    } catch (const std::exception& ex) {
        r = CmdResult::fail(CmdErrorCode::Internal,
                            std::string("exception: ") + ex.what());
    } catch (...) {
        r = CmdResult::fail(CmdErrorCode::Internal,
                            "unknown exception in command handler");
    }
    if (r.message.empty()) r.message = cmdErrorDefaultMessage(r.code);

    // ---- ⑥ undoToken：有栈就记游标，Agent 之后能验证撤销生效 ----
    if (r.ok && c->permission != CmdPermission::Read && cx.ctx &&
        c->undo != CmdUndo::NotUndoable) {
        r.undoToken = "stack:" +
                      std::to_string(cx.ctx->commands().cursor());
    }
    return finish(r);
}

// ---------------------------------------------------------------- 场景摘要

std::string sceneStateDigest(const CmdContext& cx) {
    if (!cx.ctx) return std::string();
    try {
        std::string json;
        const scene::SceneIoResult r = scene::sceneToJson(cx.ctx->editorScene(),
                                                          json, true);
        if (!r.ok) return std::string();
        return toHex16(fnv1a64(json));
    } catch (...) {
        return std::string();
    }
}

}  // namespace editor
