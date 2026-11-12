// ============================================================
// editor/EngineCommandSelfTest.cpp —— P0 契约层数值/协议自检
//
// 与 AnimationSelfTest / PhysicsSelfTest 同一条纪律：纯 CPU、Vulkan 之前
// 返回、不依赖窗口，所以能在没有 GPU 的环境里秒级验证协议不变量。
// 端到端（真 Editor 进程 + stdio 会话）由 tools/verify_engine_p0.py 负责。
// ============================================================

#include "EngineCommandSelfTest.h"

#include "AgentCommands.h"
#include "CommandRegistry.h"
#include "EngineCommand.h"

#include <cstdio>
#include <string>

namespace editor {
namespace {

int g_pass = 0;
int g_fail = 0;

void check(const char* name, bool ok, const std::string& detail = {}) {
    if (ok) {
        ++g_pass;
        std::printf("CMD-CHECK PASS %s\n", name);
    } else {
        ++g_fail;
        std::printf("CMD-CHECK FAIL %s %s\n", name, detail.c_str());
    }
}

Json req(const std::string& id, const std::string& cmd,
         Json params = Json::object()) {
    Json j = Json::object();
    j["id"] = id;
    j["cmd"] = cmd;
    j["params"] = std::move(params);
    return j;
}

}  // namespace

int runEngineCommandSelfTest() {
    g_pass = 0;
    g_fail = 0;
    auto& reg = EngineCommandRegistry::get();
    reg.clear();
    registerBuiltinEngineCommands();

    // ---- A · 命令表可枚举、每条都有契约声明（判据 6 / P0-2）----
    check("A1_minimum_command_count", reg.size() >= 20,
          "size=" + std::to_string(reg.size()));
    const Json desc = reg.describeAll();
    bool allDeclared = true;
    for (const auto& d : desc["commands"]) {
        if (!d.contains("id") || !d.contains("permission") ||
            !d.contains("undo") || !d.contains("params") ||
            !d.contains("implemented") || !d["implemented"].get<bool>()) {
            allDeclared = false;
            break;
        }
    }
    check("A2_every_command_has_full_contract", allDeclared);
    check("A3_describeAll_count_matches",
          desc["count"].get<size_t>() == reg.size());
    const Json cov = reg.undoCoverage();
    check("A4_undo_coverage_100pct",
          cov["coverage"].get<double>() == 1.0 &&
          cov["missing"].empty(),
          "coverage=" + std::to_string(cov["coverage"].get<double>()));
    check("A5_not_undoable_commands_are_visible",
          !cov["explicitlyNotUndoable"].empty() &&
          cov["writeCommands"].get<size_t>() > 0,
          "notUndoable=" +
          std::to_string(cov["explicitlyNotUndoable"].size()));

    // ---- B · correlationId 与统一错误码（判据 2 / P0-5）----
    CmdContext cx;             // ctx/console/app 全空：只读命令仍可跑
    cx.via = "selftest";
    {
        Json r = reg.execute(req("B-1", "agent.ping"), cx).toJson();
        check("B1_ping_ok", r["ok"].get<bool>() &&
              r["code"] == "OK" && r["protocol"].is_null());
        check("B2_correlationId_roundtrip",
              r["correlationId"] == "B-1");
        check("B3_result_fields_complete",
              r.contains("ok") && r.contains("code") &&
              r.contains("message") && r.contains("correlationId") &&
              r.contains("data") && r.contains("affected") &&
              r.contains("undoToken") && r.contains("stateDigest"));
    }
    {
        Json r = reg.execute(req("B-4", "does.not.exist"), cx).toJson();
        check("B4_unknown_command_code",
              !r["ok"].get<bool>() && r["code"] == "UNKNOWN_COMMAND");
        check("B5_unknown_command_keeps_id", r["correlationId"] == "B-4");
    }
    {
        Json r = reg.execute(req("B-6", "command.describe"), cx).toJson();
        check("B6_missing_required_param",
              !r["ok"].get<bool>() && r["code"] == "INVALID_PARAMS");
        check("B7_invalid_params_keeps_id", r["correlationId"] == "B-6");
    }
    {
        Json p = Json::object(); p["id"] = 123;   // 应为 string
        Json r = reg.execute(req("B-8", "command.describe", p), cx).toJson();
        check("B8_wrong_param_type", r["code"] == "INVALID_PARAMS");
    }
    {
        Json p = Json::object(); p["id"] = "agent.ping"; p["typo"] = 1;
        Json r = reg.execute(req("B-9", "command.describe", p), cx).toJson();
        check("B9_unknown_param_rejected", r["code"] == "INVALID_PARAMS");
    }
    {
        Json q = Json::array({1, 2});   // 请求体不是 object
        Json r = reg.execute(q, cx).toJson();
        check("B10_non_object_request", r["code"] == "INVALID_PARAMS" &&
              !r["correlationId"].get<std::string>().empty());
    }
    {
        Json r = reg.execute(req("B-11", "entity.list"), cx).toJson();
        check("B11_no_context_is_explicit_UNAVAILABLE",
              !r["ok"].get<bool>() && r["code"] == "UNAVAILABLE");
    }

    // ---- C · dry-run / 权限 / force（判据 3 的前半）----
    int executions = 0;
    {
        EngineCommand c;
        c.id = "selftest.write";
        c.label = c.id;
        c.category = "SelfTest";
        c.permission = CmdPermission::Write;
        c.undo = CmdUndo::Snapshot;
        c.supportsDryRun = true;
        c.run = [&](const Json&, CmdContext&) -> CmdResult {
            ++executions;
            return CmdResult::success("did write");
        };
        reg.add(std::move(c));
    }
    {
        Json q = req("C-1", "selftest.write");
        q["dryRun"] = true;
        Json r = reg.execute(q, cx).toJson();
        check("C1_dryrun_does_not_execute",
              r["ok"].get<bool>() && executions == 0 &&
              r["data"]["dryRun"].get<bool>());
    }
    {
        Json r = reg.execute(req("C-2", "selftest.write"), cx).toJson();
        check("C2_normal_write_executes",
              r["ok"].get<bool>() && executions == 1);
    }
    {
        EngineCommand c;
        c.id = "selftest.noundo";
        c.label = c.id;
        c.category = "SelfTest";
        c.permission = CmdPermission::Write;
        c.undo = CmdUndo::NotUndoable;
        c.run = [](const Json&, CmdContext&) {
            return CmdResult::success("should not run");
        };
        reg.add(std::move(c));
        Json r = reg.execute(req("C-3", "selftest.noundo"), cx).toJson();
        check("C3_not_undoable_requires_force",
              !r["ok"].get<bool>() && r["code"] == "NOT_UNDOABLE");
        Json q = req("C-4", "selftest.noundo"); q["force"] = true;
        Json r2 = reg.execute(q, cx).toJson();
        check("C4_force_allows_explicit_noundo", r2["ok"].get<bool>());
    }
    {
        Json r = reg.execute(req("C-5", "agent.quit"), cx).toJson();
        check("C5_dangerous_requires_force",
              !r["ok"].get<bool>() && r["code"] == "FORBIDDEN");
    }
    {
        CmdContext ro = cx;
        ro.maxPermission = CmdPermission::Read;
        Json r = reg.execute(req("C-6", "selftest.write"), ro).toJson();
        check("C6_readonly_channel_denies_write",
              !r["ok"].get<bool>() && r["code"] == "FORBIDDEN");
        Json r2 = reg.execute(req("C-7", "agent.ping"), ro).toJson();
        check("C7_readonly_channel_allows_read", r2["ok"].get<bool>());
    }

    // ---- D · UI 命令表同步 = 唯一事实源（判据 6）----
    {
        CommandRegistry ui;
        CommandDesc a;
        a.id = "selftest.menu.a";
        a.label = "Menu A";
        a.category = "File";
        a.run = []() {};
        CommandDesc b = a;
        b.id = "selftest.menu.b";
        b.label = "Menu B";
        ui.add(a);
        ui.add(b);
        const int first = reg.syncFromUi(ui);
        const int second = reg.syncFromUi(ui);
        check("D1_syncFromUi_adds_all", first == 2,
              "first=" + std::to_string(first));
        check("D2_syncFromUi_idempotent", second == 0);
        check("D3_ui_commands_enumerable",
              reg.find("ui.selftest.menu.a") != nullptr &&
              reg.find("ui.selftest.menu.b") != nullptr);
        const Json d = reg.find("ui.selftest.menu.a")->describe();
        check("D4_ui_command_has_zero_params",
              d["params"].empty() && d["fromUi"].get<bool>());
    }

    // ---- E · 命令 schema 自描述 ----
    {
        Json r = reg.execute(
            req("E-1", "command.describe",
                Json{{"id", "transform.set"}}), cx).toJson();
        check("E1_describe_returns_schema",
              r["ok"].get<bool>() && r["data"]["id"] == "transform.set" &&
              r["data"]["params"].size() >= 5);
        Json r2 = reg.execute(req("E-2", "command.list"), cx).toJson();
        check("E2_command_list_enumerable",
              r2["ok"].get<bool>() &&
              r2["data"]["count"].get<size_t>() == reg.size());
    }

    std::printf("CMD-TOTAL pass=%d fail=%d\n", g_pass, g_fail);
    return g_fail;
}

}  // namespace editor
