// ============================================================
// editor/AgentCommands.cpp —— P0 第一批命令（核心：状态 / 实体 / 组件）
//
// 设计口径见 docs/engine_maturity_audit_2026-11-12.md §3：
//   「状态查询优先于状态变更」—— 先把感知闭环做出来，写操作才谈得上
//   「下指令 → 判成败 → 出错回滚」。
//
// ⚠ 所有写操作一律走 EditorContext::structuralEdit，因此自动获得
//   SceneSnapshotCommand 撤销；没有一条命令绕过既有事务栈。
// ⚠ 不支持的能力返回明确 NOT_SUPPORTED，绝不返回 ok=true 的假成功。
// ============================================================

#include "AgentCommands.h"
#include "EngineCommand.h"

#include "CommandRegistry.h"
#include "ConsolePanel.h"
#include "EditorApp.h"
#include "EditorContext.h"
#include "EditorLayoutIO.h"  // P0：命名工作区预设 IO
#include "SettingsRegistry.h" // P1：五层设置覆盖链 + 单一 profile
#include "assets/AssetBudget.h"
#include "core/JobSystem.h"       // P2：job.stats 观测面
#include "animation/LiveLink.h"   // P3：只读观测面的常量
#include "render/SkinningLod.h"   // P3：只读观测面的常量

#include "core/CrashHandler.h"
#include "core/Dpi.h"        // P0：逻辑/物理像素换算
#include "core/Logger.h"
#include "material/MaterialGraph.h"      // P1：材质图 IR
#include "material/MaterialGraphEdit.h"  // P1：classify / fold
#include "material/MaterialGraphCompile.h"  // P2 Unit-1：opt-in 分派 / GLSL 片段
#include "material/MaterialGraphProgram.h"  // P4：图 → GPU 指令流
#include "ui/DebugRects.h"   // P0：控件几何契约（widget.* 查询面）
#include "core/Version.h"
#include "rhi/DeviceLoss.h"
#include "rhi/MemoryAllocator.h"
#include "rhi/PipelineCache.h"
#include "ecs/Components.h"
#include "ecs/ComponentSchema.h"  // P1-①：组件/字段元数据表（SSOT）
#include "ecs/Entity.h"
#include "ecs/World.h"
#include "scene/Scene.h"
#include "scene/SceneSerializer.h"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include <imgui.h>

namespace editor {
namespace {

using Json = nlohmann::json;

// ---------------------------------------------------------------- 组件表
// P1-①（2026-11-17）：唯一清单已平移到 engine/ecs/ComponentSchema.h，
// 并扩列成「组件 / 分区 / 字段」三张元数据表。这里只做 **typed 展开**：
// has / add / list 三处派生，输出顺序与旧的 VENN_COMPONENT_TABLE 逐字一致。
// 第三列 ADD 的口径不变：只放开纯数据组件，其它必须从既有面板走
// （见 ComponentSchema.h 注释与审计 §2 断层 B）。
struct ComponentKind { const char* name; bool addable; };

const std::vector<ComponentKind>& componentKinds() {
    static const std::vector<ComponentKind> k = [] {
        std::vector<ComponentKind> out;
#define X(NAME, TYPE, ADD, SECTION, TAB, POD, JSONKEY, ANCHOR)              \
        out.push_back({NAME, ADD});
        VENN_COMPONENT_SCHEMA(X)
#undef X
        return out;
    }();
    return k;
}

bool hasComponent(const ecs::World& w, ecs::Entity e,
                  const std::string& n) {
#define X(NAME, TYPE, ADD, SECTION, TAB, POD, JSONKEY, ANCHOR)              \
    if (n == NAME) return w.has<TYPE>(e);
    VENN_COMPONENT_SCHEMA(X)
#undef X
    return false;
}

bool addComponent(ecs::World& w, ecs::Entity e, const std::string& n) {
#define X(NAME, TYPE, ADD, SECTION, TAB, POD, JSONKEY, ANCHOR)              \
    if (n == NAME) {                                                        \
        if (!ADD) return false;                                             \
        if (w.has<TYPE>(e)) return true;   /* 幂等：已有就不重复写 */       \
        w.add<TYPE>(e);                                                     \
        return true;                                                        \
    }
    VENN_COMPONENT_SCHEMA(X)
#undef X
    return false;
}

Json componentNamesOf(const ecs::World& w, ecs::Entity e) {
    Json arr = Json::array();
    for (const ComponentKind& k : componentKinds())
        if (hasComponent(w, e, k.name)) arr.push_back(k.name);
    return arr;
}

// ---------------------------------------------------------------- 参数helper

bool vec3FromJson(const Json& v, float out[3], std::string* err) {
    if (!v.is_array() || v.size() != 3) {
        *err = "expected [x, y, z] array of 3 numbers";
        return false;
    }
    for (size_t i = 0; i < 3; ++i) {
        if (!v[i].is_number()) {
            *err = "expected [x, y, z] array of 3 numbers";
            return false;
        }
        out[i] = v[i].get<float>();
    }
    return true;
}

Json vec3ToJson(const float v[3]) {
    return Json::array({v[0], v[1], v[2]});
}

// 实体解析：只认显式 entity(id) / guid(hex)。不做「没给就用选中项」的
// 隐式回退 —— 隐式回退会让 AI 以为自己改了 A 其实改了 B。
CmdErrorCode resolveEntity(const CmdContext& cx, const Json& p,
                           ecs::Entity* out, std::string* err) {
    if (!cx.ctx) {
        *err = "editor context unavailable";
        return CmdErrorCode::Unavailable;
    }
    const ecs::World& w = cx.ctx->editorScene().world();
    if (p.contains("entity") && p["entity"].is_number_integer()) {
        const auto id = static_cast<ecs::EntityId>(
            p["entity"].get<uint32_t>());
        ecs::Entity e = w.handle(id);
        if (!w.alive(e)) {
            *err = "no alive entity with id " + std::to_string(id);
            return CmdErrorCode::Unavailable;
        }
        *out = e;
        return CmdErrorCode::Ok;
    }
    if (p.contains("guid") && p["guid"].is_string()) {
        const std::string g = p["guid"].get<std::string>();
        ecs::Entity e = w.find(ecs::parseGuidHex(g));
        if (!w.alive(e)) {
            *err = "no alive entity with guid " + g;
            return CmdErrorCode::Unavailable;
        }
        *out = e;
        return CmdErrorCode::Ok;
    }
    *err = "provide either entity (integer id) or guid (16-char hex)";
    return CmdErrorCode::InvalidParams;
}

Json entityBrief(const ecs::World& w, ecs::Entity e) {
    Json j = Json::object();
    j["id"] = e.id;
    j["guid"] = w.guid(e) == ecs::kInvalidGuid
                    ? std::string() : ecs::guidToHex(w.guid(e));
    const std::string* n = w.name(e);
    j["name"] = n ? *n : std::string();
    j["components"] = componentNamesOf(w, e);
    return j;
}

Json entityDetail(const ecs::World& w, ecs::Entity e) {
    Json j = entityBrief(w, e);
    if (const auto* t = w.get<ecs::TransformComponent>(e)) {
        const float p[3] = {t->position.x, t->position.y, t->position.z};
        const float r[3] = {t->rotation.x, t->rotation.y, t->rotation.z};
        const float s[3] = {t->scale.x, t->scale.y, t->scale.z};
        j["transform"] = Json{{"position", vec3ToJson(p)},
                              {"rotation", vec3ToJson(r)},
                              {"scale", vec3ToJson(s)}};
    }
    if (const auto* v = w.get<ecs::VisibilityComponent>(e)) {
        j["visibility"] = Json{{"visible", v->visible},
                               {"castShadow", v->castShadow}};
    }
    return j;
}

// ---------------------------------------------------------------- 注册helper

void addCmd(EngineCommandRegistry& reg, EngineCommand c) {
    reg.add(std::move(c));
}

EngineCommand base(const std::string& id, const std::string& cat,
                   const std::string& doc) {
    EngineCommand c;
    c.id = id;
    c.label = id;
    c.category = cat;
    c.doc = doc;
    return c;
}

CmdParam param(const std::string& name, const std::string& type,
               bool required, const std::string& doc) {
    CmdParam p;
    p.name = name;
    p.type = type;
    p.required = required;
    p.doc = doc;
    return p;
}

}  // namespace

// ============================================================
// 注册
// ============================================================

void registerAgentCoreCommands() {
    auto& reg = EngineCommandRegistry::get();

    // ------------------------------------------------ agent.ping
    {
        auto c = base("agent.ping", "Agent",
                      "Liveness + protocol version. Always read-only.");
        c.run = [](const Json&, CmdContext&) -> CmdResult {
            CmdResult r = CmdResult::success("pong");
            r.data["protocol"] = "venn-agent/1";
            r.data["session"] = "persistent";
            return r;
        };
        addCmd(reg, std::move(c));
    }

    // ------------------------------------------------ command.list
    {
        auto c = base("command.list", "Agent",
                      "Enumerate the single source of truth command table "
                      "(id / params / permission / undo).");
        c.params.push_back(param("category", "string", false,
                                 "only return commands in this category"));
        c.run = [](const Json& p, CmdContext&) -> CmdResult {
            Json all = EngineCommandRegistry::get().describeAll();
            if (p.contains("category")) {
                Json filtered = Json::array();
                for (const auto& d : all["commands"])
                    if (d.value("category", "") ==
                        p["category"].get<std::string>())
                        filtered.push_back(d);
                all["commands"] = filtered;
                all["count"] = filtered.size();
            }
            CmdResult r = CmdResult::success("command table");
            r.data = all;
            return r;
        };
        addCmd(reg, std::move(c));
    }

    // ------------------------------------------------ command.describe
    {
        auto c = base("command.describe", "Agent",
                      "Full schema + undo/permission declaration for one command.");
        c.params.push_back(param("id", "string", true, "command id"));
        c.run = [](const Json& p, CmdContext&) -> CmdResult {
            const EngineCommand* d = EngineCommandRegistry::get().find(
                p["id"].get<std::string>());
            if (!d) return CmdResult::fail(CmdErrorCode::UnknownCommand,
                                           "no such command");
            CmdResult r = CmdResult::success("command schema");
            r.data = d->describe();
            return r;
        };
        addCmd(reg, std::move(c));
    }

    // ------------------------------------------------ command.undoCoverage
    {
        auto c = base("command.undoCoverage", "Agent",
                      "P0 acceptance: every command declares undo or is "
                      "explicitly marked not undoable.");
        c.run = [](const Json&, CmdContext&) -> CmdResult {
            CmdResult r = CmdResult::success("undo coverage");
            r.data = EngineCommandRegistry::get().undoCoverage();
            return r;
        };
        addCmd(reg, std::move(c));
    }

    // ------------------------------------------------ scene.dump
    {
        auto c = base("scene.dump", "Scene",
                      "Full editor-scene JSON (same serializer as Save/Undo).");
        c.params.push_back(param("includeJson", "bool", false,
                                 "embed the whole JSON text (default false)"));
        c.run = [](const Json& p, CmdContext& cx) -> CmdResult {
            if (!cx.ctx) return CmdResult::fail(CmdErrorCode::Unavailable,
                                                "no editor context");
            std::string text;
            const scene::SceneIoResult io =
                scene::sceneToJson(cx.ctx->editorScene(), text, true);
            if (!io.ok) return CmdResult::fail(CmdErrorCode::Failed, io.error);
            CmdResult r = CmdResult::success("scene dumped");
            r.data["format"] = "venn-scene/1";
            r.data["entities"] = io.entities;
            r.data["skipped"] = io.skipped;
            r.data["bytes"] = text.size();
            r.data["digest"] = sceneStateDigest(cx);
            if (p.contains("includeJson") &&
                p["includeJson"].get<bool>()) r.data["json"] = text;
            return r;
        };
        addCmd(reg, std::move(c));
    }

    // ------------------------------------------------ scene.digest
    {
        auto c = base("scene.digest", "Scene",
                      "FNV-1a digest of the scene JSON. Use it to prove "
                      "'no change' and 'undo restored byte-for-byte'.");
        c.run = [](const Json&, CmdContext& cx) -> CmdResult {
            CmdResult r = CmdResult::success("scene digest");
            r.data["digest"] = sceneStateDigest(cx);
            return r;
        };
        addCmd(reg, std::move(c));
    }

    // ------------------------------------------------ entity.list
    {
        auto c = base("entity.list", "Entity",
                      "List ALL alive entities (not just those with a Transform).");
        c.params.push_back(param("limit", "integer", false,
                                 "max rows; 0 or absent = unlimited"));
        c.run = [](const Json& p, CmdContext& cx) -> CmdResult {
            if (!cx.ctx) return CmdResult::fail(CmdErrorCode::Unavailable,
                                                "no editor context");
            const size_t limit = p.contains("limit")
                ? static_cast<size_t>(std::max<int64_t>(
                      0, p["limit"].get<int64_t>())) : 0;
            Json arr = Json::array();
            size_t total = 0;
            cx.ctx->editorScene().world().forEachAlive(
                [&](ecs::Entity e) {
                    ++total;
                    if (limit == 0 || arr.size() < limit)
                        arr.push_back(entityBrief(
                            cx.ctx->editorScene().world(), e));
                });
            CmdResult r = CmdResult::success("entity list");
            r.data["total"] = total;
            r.data["returned"] = arr.size();
            r.data["entities"] = std::move(arr);
            return r;
        };
        addCmd(reg, std::move(c));
    }

    // ------------------------------------------------ entity.get
    {
        auto c = base("entity.get", "Entity",
                      "Read one entity: name / guid / transform / component set.");
        c.params.push_back(param("entity", "integer", false, "entity id"));
        c.params.push_back(param("guid", "string", false, "16-char hex guid"));
        c.run = [](const Json& p, CmdContext& cx) -> CmdResult {
            ecs::Entity e;
            std::string err;
            const CmdErrorCode ec = resolveEntity(cx, p, &e, &err);
            if (ec != CmdErrorCode::Ok)
                return CmdResult::fail(ec, err);
            CmdResult r = CmdResult::success("entity");
            r.data["entity"] = entityDetail(cx.ctx->editorScene().world(), e);
            return r;
        };
        addCmd(reg, std::move(c));
    }

    // ------------------------------------------------ entity.create
    {
        auto c = base("entity.create", "Entity",
                      "Create an object (Name/Transform/Visibility) via "
                      "structuralEdit -> undoable.");
        c.permission = CmdPermission::Write;
        c.undo = CmdUndo::Snapshot;
        c.supportsDryRun = true;
        c.params.push_back(param("name", "string", false, "object name"));
        c.params.push_back(param("position", "array", false, "[x,y,z]"));
        c.run = [](const Json& p, CmdContext& cx) -> CmdResult {
            if (!cx.ctx) return CmdResult::fail(CmdErrorCode::Unavailable,
                                                "no editor context");
            if (cx.dryRun) return CmdResult::fail(CmdErrorCode::Internal,
                                                  "dry-run should be short-circuited");
            float pos[3] = {0.f, 0.f, 0.f};
            if (p.contains("position")) {
                std::string err;
                if (!vec3FromJson(p["position"], pos, &err))
                    return CmdResult::fail(CmdErrorCode::InvalidParams, err);
            }
            const std::string name = p.contains("name")
                ? p["name"].get<std::string>() : std::string("GameObject");
            ecs::Entity created;
            cx.ctx->structuralEdit("Agent: create " + name, [&]() {
                created = cx.ctx->editorScene().createObject(name);
                if (auto* t = cx.ctx->editorScene().world()
                                  .get<ecs::TransformComponent>(created)) {
                    t->position = {pos[0], pos[1], pos[2]};
                }
            });
            if (!cx.ctx->editorScene().world().alive(created))
                return CmdResult::fail(CmdErrorCode::Failed,
                                       "scene refused to create the entity");
            CmdResult r = CmdResult::success("entity created");
            r.data["entity"] = entityBrief(cx.ctx->editorScene().world(),
                                           created);
            const auto g = cx.ctx->editorScene().world().guid(created);
            r.affected.push_back(g == ecs::kInvalidGuid
                                     ? std::to_string(created.id)
                                     : ecs::guidToHex(g));
            return r;
        };
        addCmd(reg, std::move(c));
    }

    // ------------------------------------------------ entity.delete
    {
        auto c = base("entity.delete", "Entity",
                      "Destroy an entity via structuralEdit -> undoable.");
        c.permission = CmdPermission::Write;
        c.undo = CmdUndo::Snapshot;
        c.supportsDryRun = true;
        c.params.push_back(param("entity", "integer", false, "entity id"));
        c.params.push_back(param("guid", "string", false, "16-char hex guid"));
        c.run = [](const Json& p, CmdContext& cx) -> CmdResult {
            ecs::Entity e;
            std::string err;
            const CmdErrorCode ec = resolveEntity(cx, p, &e, &err);
            if (ec != CmdErrorCode::Ok) return CmdResult::fail(ec, err);
            const Json before = entityBrief(cx.ctx->editorScene().world(), e);
            cx.ctx->structuralEdit("Agent: delete", [&]() {
                cx.ctx->editorScene().world().destroy(e);
            });
            if (cx.ctx->editorScene().world().alive(e))
                return CmdResult::fail(CmdErrorCode::Failed,
                                       "scene refused to destroy the entity");
            CmdResult r = CmdResult::success("entity deleted");
            r.data["deleted"] = before;
            r.affected.push_back(before.value("guid", ""));
            return r;
        };
        addCmd(reg, std::move(c));
    }

    // ------------------------------------------------ component.list
    {
        auto c = base("component.list", "Component",
                      "Enumerate known component kinds; queryable=all, "
                      "addable=safe pure-data subset.");
        c.run = [](const Json&, CmdContext&) -> CmdResult {
            Json all = Json::array(), addable = Json::array();
            for (const ComponentKind& k : componentKinds()) {
                all.push_back(k.name);
                if (k.addable) addable.push_back(k.name);
            }
            CmdResult r = CmdResult::success("component kinds");
            r.data["total"] = all.size();
            r.data["queryable"] = all;
            r.data["addable"] = addable;
            r.data["note"] =
                "component.set covers transform/name/visibility fields; "
                "other kinds answer NOT_SUPPORTED instead of failing silently.";
            return r;
        };
        addCmd(reg, std::move(c));
    }

    // ------------------------------------------------ component.add
    {
        auto c = base("component.add", "Component",
                      "Attach a pure-data component. Unsupported kinds fail "
                      "with NOT_SUPPORTED.");
        c.permission = CmdPermission::Write;
        c.undo = CmdUndo::Snapshot;
        c.supportsDryRun = true;
        c.params.push_back(param("entity", "integer", false, "entity id"));
        c.params.push_back(param("guid", "string", false, "16-char hex guid"));
        c.params.push_back(param("type", "string", true,
                                 "component kind from component.list"));
        c.run = [](const Json& p, CmdContext& cx) -> CmdResult {
            ecs::Entity e;
            std::string err;
            const CmdErrorCode ec = resolveEntity(cx, p, &e, &err);
            if (ec != CmdErrorCode::Ok) return CmdResult::fail(ec, err);
            const std::string type = p["type"].get<std::string>();
            bool known = false, allowed = false;
            for (const ComponentKind& k : componentKinds()) {
                if (type == k.name) { known = true; allowed = k.addable; break; }
            }
            if (!known) return CmdResult::fail(CmdErrorCode::InvalidParams,
                                               "unknown component '" + type + "'");
            if (!allowed)
                return CmdResult::fail(CmdErrorCode::NotSupported,
                    "component '" + type + "' needs runtime/asset setup; "
                    "use the editor panel instead (no silent no-op)");
            bool done = false;
            cx.ctx->structuralEdit("Agent: add " + type, [&]() {
                done = addComponent(cx.ctx->editorScene().world(), e, type);
            });
            if (!done) return CmdResult::fail(CmdErrorCode::Failed,
                                              "component add did not apply");
            CmdResult r = CmdResult::success("component added");
            r.data["entity"] = entityBrief(cx.ctx->editorScene().world(), e);
            return r;
        };
        addCmd(reg, std::move(c));
    }

    // ------------------------------------------------ component.set
    {
        auto c = base("component.set", "Component",
                      "Set a supported field. Whitelist: transform.position/"
                      "rotation/scale, name.name, visibility.visible/castShadow.");
        c.permission = CmdPermission::Write;
        c.undo = CmdUndo::Snapshot;
        c.supportsDryRun = true;
        c.params.push_back(param("entity", "integer", false, "entity id"));
        c.params.push_back(param("guid", "string", false, "16-char hex guid"));
        c.params.push_back(param("component", "string", true,
                                 "transform | name | visibility"));
        c.params.push_back(param("field", "string", true, "field name"));
        c.params.push_back(param("value", "any", true, "new value"));
        c.run = [](const Json& p, CmdContext& cx) -> CmdResult {
            ecs::Entity e;
            std::string err;
            const CmdErrorCode ec = resolveEntity(cx, p, &e, &err);
            if (ec != CmdErrorCode::Ok) return CmdResult::fail(ec, err);
            const std::string comp = p["component"].get<std::string>();
            const std::string field = p["field"].get<std::string>();
            const Json& v = p["value"];
            auto& w = cx.ctx->editorScene().world();
            // P1-①：可写字段白名单改由 ComponentSchema 的字段表派生，
            // 不再在这里手写第二份 if-else 清单。校验分支仍按组件分开，
            // 是为了保持既有错误码 / 错误文案逐字不变。
            const vcs::FieldDesc* fd = vcs::findField(comp.c_str(),
                                                      field.c_str());
            if (!fd || !fd->undo) {
                if (comp == "transform")
                    return CmdResult::fail(CmdErrorCode::NotSupported,
                                           "transform." + field);
                if (comp == "name" || comp == "visibility")
                    return CmdResult::fail(CmdErrorCode::InvalidParams,
                        comp + "." + field + " is not a writable field");
                return CmdResult::fail(CmdErrorCode::NotSupported,
                    "component.set does not support '" + comp +
                    "'; no change was applied");
            }
            // 先在快照之外做完整校验，避免「改了一半才报错」。
            if (comp == "transform") {
                float f[3];
                if (!vec3FromJson(v, f, &err))
                    return CmdResult::fail(CmdErrorCode::InvalidParams, err);
                (void)f;
            } else if (comp == "name") {
                if (!v.is_string())
                    return CmdResult::fail(CmdErrorCode::InvalidParams,
                                           "name.name expects a string");
            } else if (comp == "visibility") {
                if (!v.is_boolean())
                    return CmdResult::fail(CmdErrorCode::InvalidParams,
                                           "visibility expects a bool");
            } else {
                return CmdResult::fail(CmdErrorCode::NotSupported,
                    "component.set does not support '" + comp +
                    "'; no change was applied");
            }
            if (!w.has<ecs::TransformComponent>(e) && comp == "transform")
                return CmdResult::fail(CmdErrorCode::Unavailable,
                                       "entity has no TransformComponent");
            cx.ctx->structuralEdit("Agent: set " + comp + "." + field, [&]() {
                if (comp == "transform") {
                    float f[3];
                    vec3FromJson(v, f, &err);
                    auto* t = w.get<ecs::TransformComponent>(e);
                    if (!t) return;
                    if (field == "position") t->position = {f[0],f[1],f[2]};
                    if (field == "rotation") t->rotation = {f[0],f[1],f[2]};
                    if (field == "scale")    t->scale    = {f[0],f[1],f[2]};
                } else if (comp == "name") {
                    w.setName(e, v.get<std::string>());
                } else if (comp == "visibility") {
                    if (!w.has<ecs::VisibilityComponent>(e))
                        w.add<ecs::VisibilityComponent>(e);
                    auto* vis = w.get<ecs::VisibilityComponent>(e);
                    if (field == "visible") vis->visible = v.get<bool>();
                    else vis->castShadow = v.get<bool>();
                }
            });
            CmdResult r = CmdResult::success("field set");
            r.data["entity"] = entityDetail(w, e);
            return r;
        };
        addCmd(reg, std::move(c));
    }

    // ------------------------------------------------ transform.set
    {
        auto c = base("transform.set", "Entity",
                      "Set position / rotation / scale in one undoable edit.");
        c.permission = CmdPermission::Write;
        c.undo = CmdUndo::Snapshot;
        c.supportsDryRun = true;
        c.params.push_back(param("entity", "integer", false, "entity id"));
        c.params.push_back(param("guid", "string", false, "16-char hex guid"));
        c.params.push_back(param("position", "array", false, "[x,y,z]"));
        c.params.push_back(param("rotation", "array", false,
                                 "[x,y,z] radians"));
        c.params.push_back(param("scale", "array", false, "[x,y,z]"));
        c.run = [](const Json& p, CmdContext& cx) -> CmdResult {
            ecs::Entity e;
            std::string err;
            const CmdErrorCode ec = resolveEntity(cx, p, &e, &err);
            if (ec != CmdErrorCode::Ok) return CmdResult::fail(ec, err);
            auto& w = cx.ctx->editorScene().world();
            if (!w.has<ecs::TransformComponent>(e))
                return CmdResult::fail(CmdErrorCode::Unavailable,
                                       "entity has no TransformComponent");
            float v[3][3] = {};
            const char* keys[3] = {"position", "rotation", "scale"};
            for (int i = 0; i < 3; ++i) {
                if (!p.contains(keys[i])) continue;
                if (!vec3FromJson(p[keys[i]], v[i], &err))
                    return CmdResult::fail(CmdErrorCode::InvalidParams,
                                           std::string(keys[i]) + ": " + err);
            }
            cx.ctx->structuralEdit("Agent: transform", [&]() {
                auto* t = w.get<ecs::TransformComponent>(e);
                if (!t) return;
                if (p.contains("position")) t->position = {v[0][0],v[0][1],v[0][2]};
                if (p.contains("rotation")) t->rotation = {v[1][0],v[1][1],v[1][2]};
                if (p.contains("scale"))    t->scale    = {v[2][0],v[2][1],v[2][2]};
            });
            CmdResult r = CmdResult::success("transform set");
            r.data["entity"] = entityDetail(w, e);
            return r;
        };
        addCmd(reg, std::move(c));
    }

    // ------------------------------------------------ editor.state
    {
        auto c = base("editor.state", "Editor",
                      "Structured editor state: play/selection/undo/snap/"
                      "entity count. Replaces the old 4-field EDITOR-STATE log.");
        c.run = [](const Json&, CmdContext& cx) -> CmdResult {
            if (!cx.ctx) return CmdResult::fail(CmdErrorCode::Unavailable,
                                                "no editor context");
            const auto& stack = cx.ctx->commands();
            CmdResult r = CmdResult::success("editor state");
            r.data["protocol"] = "venn-agent/1";
            r.data["playState"] = static_cast<int>(cx.ctx->playState());
            r.data["playing"] = cx.ctx->isPlaying();
            r.data["paused"] = cx.ctx->isPaused();
            r.data["editing"] = cx.ctx->isEditing();
            r.data["entityCount"] = cx.ctx->editorScene().world().entityCount();
            r.data["selectionId"] = cx.ctx->selection().valid()
                ? static_cast<int>(cx.ctx->selection().id) : -1;
            r.data["undo"] = Json{{"cursor", stack.cursor()},
                                  {"depth", stack.depth()},
                                  {"canUndo", stack.canUndo()},
                                  {"canRedo", stack.canRedo()}};
            r.data["snap"] = Json{{"move", cx.ctx->snapMove()},
                                  {"moveStep", cx.ctx->snapMoveStep()},
                                  {"rotate", cx.ctx->snapRotate()},
                                  {"rotateStep", cx.ctx->snapRotateStep()},
                                  {"scale", cx.ctx->snapScale()},
                                  {"scaleStep", cx.ctx->snapScaleStep()}};
            // P1：把工程健康状态并进唯一的编辑器状态查询，AI 一次调用
            // 就能知道「设备还在吗 / 崩溃兜底装了吗 / 管线缓存开了吗」。
            const auto& pc = rhi::PipelineCacheStore::get().stats();
            const auto vma = rhi::vmaSuballocator().stats();
            r.data["health"] = Json{
                {"version", core::kVennVersion},
                {"deviceLost", rhi::deviceLoss().lost()},
                {"deviceLossPhase",
                 rhi::deviceLossPhaseName(rhi::deviceLoss().phase())},
                {"crashHandler", core::crashHandlerInstalled()},
                {"pipelineCacheEnabled", pc.enabled},
                {"pipelineCachePipelines", pc.pipelinesCreated},
                {"pipelineCacheSavedBytes", pc.savedBytes},
                {"vmaEnabled", vma.enabled},
                {"vmaInitialized", vma.initialized},
                {"vmaAllocations", vma.allocations},
                {"vmaUsedBytes", vma.usedBytes}};
            return r;
        };
        addCmd(reg, std::move(c));
    }

    // ------------------------------------------------ editor.undo / redo
    for (bool isUndo : {true, false}) {
        auto c = base(isUndo ? "editor.undo" : "editor.redo", "Editor",
                      isUndo ? "Undo the last command (same stack as Ctrl+Z)."
                             : "Redo the last undone command (same stack as Ctrl+Y).");
        c.permission = CmdPermission::Write;
        c.undo = CmdUndo::Stack;
        c.run = [isUndo](const Json&, CmdContext& cx) -> CmdResult {
            if (!cx.ctx) return CmdResult::fail(CmdErrorCode::Unavailable,
                                                "no editor context");
            auto& stack = cx.ctx->commands();
            const bool can = isUndo ? stack.canUndo() : stack.canRedo();
            if (!can) return CmdResult::fail(CmdErrorCode::Unavailable,
                                             isUndo ? "nothing to undo"
                                                    : "nothing to redo");
            const size_t before = stack.cursor();
            if (isUndo) cx.ctx->undo(); else cx.ctx->redo();
            CmdResult r = CmdResult::success(isUndo ? "undone" : "redone");
            r.data["cursorBefore"] = before;
            r.data["cursorAfter"] = stack.cursor();
            r.data["applied"] = before != stack.cursor();
            if (before == stack.cursor())
                return CmdResult::fail(CmdErrorCode::Failed,
                                       "command stack did not move");
            return r;
        };
        addCmd(reg, std::move(c));
    }

    // ------------------------------------------------ editor.play / stop
    for (bool start : {true, false}) {
        auto c = base(start ? "editor.play" : "editor.stop", "Editor",
                      start ? "Enter Play (copies runtime scene). Not undoable; "
                              "requires force=true."
                            : "Leave Play and discard runtime scene. Requires force=true.");
        c.permission = CmdPermission::Write;
        c.undo = CmdUndo::NotUndoable;   // 显式声明不可撤销
        c.run = [start](const Json&, CmdContext& cx) -> CmdResult {
            if (!cx.ctx) return CmdResult::fail(CmdErrorCode::Unavailable,
                                                "no editor context");
            if (start && !cx.ctx->isEditing())
                return CmdResult::fail(CmdErrorCode::Unavailable,
                                       "already in Play/Paused; stop first");
            if (!start && cx.ctx->isEditing())
                return CmdResult::fail(CmdErrorCode::Unavailable,
                                       "already editing");
            if (start) cx.ctx->play(); else cx.ctx->stop();
            CmdResult r = CmdResult::success(start ? "playing" : "stopped");
            r.data["playState"] = static_cast<int>(cx.ctx->playState());
            return r;
        };
        addCmd(reg, std::move(c));
    }

    // ------------------------------------------------ diagnose.lastErrors
    {
        auto c = base("diagnose.lastErrors", "Diagnose",
                      "Structured recent WARN/ERROR lines from the in-editor "
                      "log buffer (no stdout scraping).");
        c.params.push_back(param("limit", "integer", false, "max lines (default 20)"));
        c.params.push_back(param("minLevel", "string", false,
                                 "debug|info|warn|error (default warn)"));
        c.run = [](const Json& p, CmdContext& cx) -> CmdResult {
            if (!cx.console) return CmdResult::fail(CmdErrorCode::Unavailable,
                                                    "console panel unavailable");
            const size_t limit = p.contains("limit")
                ? static_cast<size_t>(std::max<int64_t>(
                      1, std::min<int64_t>(200, p["limit"].get<int64_t>())))
                : 20;
            const std::string lvl = p.contains("minLevel")
                ? p["minLevel"].get<std::string>() : std::string("warn");
            core::LogLevel min = core::LogLevel::Warn;
            if (lvl == "debug") min = core::LogLevel::Debug;
            else if (lvl == "info") min = core::LogLevel::Info;
            else if (lvl == "warn") min = core::LogLevel::Warn;
            else if (lvl == "error") min = core::LogLevel::Error;
            else return CmdResult::fail(CmdErrorCode::InvalidParams,
                                        "minLevel must be debug|info|warn|error");
            const auto lines = cx.console->recentLines(limit, min);
            Json arr = Json::array();
            for (const auto& l : lines) {
                arr.push_back(Json{{"level", core::logLevelTag(l.level)},
                                   {"text", l.text}});
            }
            CmdResult r = CmdResult::success("recent log lines");
            r.data["count"] = arr.size();
            r.data["bufferLines"] = cx.console->lineCount();
            r.data["lines"] = std::move(arr);
            return r;
        };
        addCmd(reg, std::move(c));
    }

    // ------------------------------------------------ diagnose.deviceLoss
    {
        auto c = base("diagnose.deviceLoss", "Diagnose",
                      "P1 GPU device-loss state machine: phase, detections, "
                      "recovery attempts, crash-report path and restart marker. "
                      "Read-only; use MYVK_DEVICE_LOST_SIMULATE=<frame> to "
                      "exercise the full chain in a real process.");
        c.run = [](const Json&, CmdContext&) -> CmdResult {
            const auto s = rhi::deviceLoss().snapshot();
            const auto& ev = rhi::deviceLoss().lastEvent();
            CmdResult r = CmdResult::success("device-loss state");
            r.data["lost"] = s.lost;
            r.data["phase"] = s.phase;
            r.data["detections"] = s.detections;
            r.data["recoverAttempts"] = s.recoverAttempts;
            r.data["recoverSuccess"] = s.recoverSuccess;
            r.data["lastStage"] = s.lastStage;
            r.data["simulated"] = s.simulated;
            r.data["reportPath"] = s.reportPath;
            r.data["restartMarker"] = s.restartMarker;
            r.data["lastEvent"] = Json{{"stage", ev.stage},
                                       {"frame", ev.frame},
                                       {"result", ev.result},
                                       {"detail", ev.detail}};
            r.data["policy"] =
                "detect -> isolate -> diagnose -> restart marker -> "
                "ordered shutdown (VkDevice hot-rebuild is out of P1 scope)";
            return r;
        };
        addCmd(reg, std::move(c));
    }

    // ------------------------------------------------ console.execute
    {
        auto c = base("console.execute", "Console",
                      "Bridge to the existing 137 string console commands "
                      "(one fact source; legacy path kept intact).");
        c.permission = CmdPermission::Write;
        c.undo = CmdUndo::NotUndoable;
        c.params.push_back(param("line", "string", true, "console command line"));
        c.run = [](const Json& p, CmdContext& cx) -> CmdResult {
            if (!cx.console) return CmdResult::fail(CmdErrorCode::Unavailable,
                                                    "console panel unavailable");
            const std::string line = p["line"].get<std::string>();
            const size_t before = cx.console->lineCount();
            cx.console->execute(line);
            CmdResult r = CmdResult::success("console line executed");
            r.data["line"] = line;
            r.data["logLinesAdded"] = cx.console->lineCount() > before
                ? cx.console->lineCount() - before : 0;
            return r;
        };
        addCmd(reg, std::move(c));
    }

    // ------------------------------------------------ script.info
    // P0-8：把「.vks 还是 Lua」做成**可查询**的事实，而不是让人去读三份
    // 互相矛盾的文档。证据见 docs/script_language_contract.md：
    //   · 运行时持有 vks::ScriptRuntime（树遍历 VM），只认 .vks
    //   · engine/project/AssetScan.cpp::isScript() 也只认 .vks
    //   · LuaBackend 实现了 IScriptBackend，但只在 LuaSelfTest.cpp 实例化，
    //     全仓没有一处把它接进 ScriptRuntime；assets/ 下一个 .lua 都没有
    //   · docs/script_api.md 却从第一页就教 .lua + 106 个 Lua API
    // 所以这条命令返回的是**当前二进制的事实**，顺带把场景里所有
    // 挂了脚本的实体路径列出来，任何 .lua 路径都会进 nonVksPaths 报警。
    {
        auto c = base("script.info", "Diagnose",
                      "Which script language is actually wired into the running "
                      "engine, plus every script path used by this scene. "
                      "Resolves the .vks-vs-Lua ambiguity without reading docs.");
        c.run = [](const Json&, CmdContext& cx) -> CmdResult {
            if (!cx.ctx) return CmdResult::fail(CmdErrorCode::Unavailable,
                                                "no editor context");
            const auto& w = cx.ctx->editorScene().world();
            Json paths = Json::array();
            Json mismatched = Json::array();
            w.forEachAlive([&](ecs::Entity e) {
                const auto* s = w.get<ecs::ScriptComponent>(e);
                if (!s || s->path.empty()) return;
                paths.push_back(s->path);
                const std::string& p = s->path;
                std::string tail = p.size() >= 4 ? p.substr(p.size() - 4)
                                                 : p;
                std::transform(tail.begin(), tail.end(), tail.begin(),
                               [](unsigned char ch) {
                                   return static_cast<char>(
                                       std::tolower(ch));
                               });
                if (tail != ".vks") mismatched.push_back(p);
            });
            CmdResult r = CmdResult::success("script language contract");
            r.data["activeBackend"] = "vks";
            r.data["activeExtension"] = ".vks";
            r.data["luaBackend"] = "IMPLEMENTED_NOT_WIRED";
            r.data["luaBackendWired"] = false;
            r.data["authoritativeDoc"] =
                "docs/script_language_contract.md";
            r.data["targetApiDoc"] = "docs/script_api.md";
            r.data["targetApiDocStatus"] =
                "describes the Lua 5.4 target shape (106 API entries); "
                "not loadable by the running engine";
            r.data["scriptEntities"] = paths.size();
            r.data["scriptPaths"] = std::move(paths);
            r.data["nonVksPaths"] = std::move(mismatched);
            r.data["note"] =
                "ScriptComponent paths ending in .lua are NOT executed: "
                "LuaBackend is only instantiated in LuaSelfTest.cpp. "
                "See docs/script_language_contract.md for the migration plan.";
            return r;
        };
        addCmd(reg, std::move(c));
    }

    // ------------------------------------------------ asset.stats
    {
        auto c = base("asset.stats", "Asset",
                      "P1 asset budget: tracked assets, estimated VRAM/RAM, "
                      "limit, pinned count and how many are collectable. "
                      "Read-only; no GPU calls.");
        c.run = [](const Json&, CmdContext& cx) -> CmdResult {
            if (!cx.ctx) return CmdResult::fail(CmdErrorCode::Unavailable,
                                                "no editor context");
            const auto s = cx.ctx->assets().budget().stats();
            CmdResult r = CmdResult::success("asset budget");
            r.data["tracked"] = s.tracked;
            r.data["collectable"] = s.collectable;
            r.data["pinned"] = s.pinned;
            r.data["totalVram"] = s.totalVram;
            r.data["totalRam"] = s.totalRam;
            r.data["vramLimit"] = s.vramLimit;
            r.data["ramLimit"] = s.ramLimit;
            r.data["overBudget"] = s.overBudget;
            r.data["gcRuns"] = s.gcRuns;
            r.data["gcFreedAssets"] = s.gcFreedAssets;
            r.data["gcFreedVram"] = s.gcFreedVram;
            r.data["note"] =
                "refs=1 on load; only explicit releaseAsset() makes an "
                "asset collectable, so default GC is a no-op";
            return r;
        };
        addCmd(reg, std::move(c));
    }

    // ------------------------------------------------ asset.gc
    {
        auto c = base("asset.gc", "Asset",
                      "Release assets whose refcount reached zero. Dangerous "
                      "and not undoable: requires force=true. Default state "
                      "collects nothing (every loaded asset holds one ref).");
        c.permission = CmdPermission::Dangerous;
        c.undo = CmdUndo::NotUndoable;
        c.run = [](const Json&, CmdContext& cx) -> CmdResult {
            if (!cx.ctx) return CmdResult::fail(CmdErrorCode::Unavailable,
                                                "no editor context");
            auto& mgr = cx.ctx->assets();
            const size_t before = mgr.budget().stats().tracked;
            const size_t freed = mgr.collectGarbage(false);
            CmdResult r = CmdResult::success("garbage collected");
            r.data["freed"] = freed;
            r.data["trackedBefore"] = before;
            r.data["trackedAfter"] = mgr.budget().stats().tracked;
            return r;
        };
        addCmd(reg, std::move(c));
    }

    // ------------------------------------------------ agent.quit
    {
        auto c = base("agent.quit", "Agent",
                      "Ask the editor to close after this result. Requires force=true.");
        c.permission = CmdPermission::Dangerous;
        c.undo = CmdUndo::NotUndoable;
        c.run = [](const Json&, CmdContext& cx) -> CmdResult {
            if (!cx.ctx) return CmdResult::fail(CmdErrorCode::Unavailable,
                                                "no editor context");
            cx.ctx->quitRequested() = true;
            return CmdResult::success("quit requested");
        };
        addCmd(reg, std::move(c));
    }
    // ------------------------------------------------ job.stats（P2）
    // 通用 Job System 的观测面：threads=0 表示未启动（默认 —— 引擎主
    // 循环还没有并行 job 的调用方，启动它 = 白养线程）。
    {
        auto c = base("job.stats", "Engine",
                      "P2 job system: worker threads, submitted/executed "
                      "jobs, queue depth, dependents released. Read-only.");
        c.run = [](const Json&, CmdContext&) -> CmdResult {
            const auto s = core::jobs().stats();
            CmdResult r = CmdResult::success("job system");
            r.data["threads"] = s.threads;
            r.data["jobsSubmitted"] = s.jobsSubmitted;
            r.data["jobsExecuted"] = s.jobsExecuted;
            r.data["jobsInline"] = s.jobsInline;
            r.data["queueDepth"] = s.queueDepth;
            r.data["dependentsTriggered"] = s.dependentsTriggered;
            r.data["note"] =
                "threads=0 means not started (default); new parallel "
                "code paths call configure()/submit() explicitly";
            return r;
        };
        addCmd(reg, std::move(c));
    }

    // ------------------------------------------------ net.info（P2）
    // 网络层骨架的状态面。**不**报「谁连着」—— P2 交付的是传输层 +
    // 复制契约，session/匹配是后续阶段。这里回答的是「这层在不在、
    // 版本多少、包帧判据过没过」。
    {
        auto c = base("net.info", "Net",
                      "P2 net layer: packet framing version, UDP socket "
                      "support, replication contract. Read-only; does not "
                      "open sockets.");
        c.run = [](const Json&, CmdContext&) -> CmdResult {
            CmdResult r = CmdResult::success("net layer");
            r.data["packetMagic"] = "0x564E";
            r.data["packetVersion"] = 1;
            r.data["udp"] = "winsock2 nonblocking";
            r.data["loopbackSelfTest"] = "run MYVK_P2_SELFTEST=1";
            r.data["replication"] =
                "field contract: snapshot/delta/digest (net/Replication.h)";
            r.data["scope"] =
                "transport + replication contract only; session/reliability "
                "are deferred (see engine_p2_delivery doc)";
            return r;
        };
        addCmd(reg, std::move(c));
    }

    // ============================================================
    // P3 只读观测面（2026-11-13）
    //
    // 审计 §3 的核心结论是「能力没有被契约化」：AI 连问一句"引擎有
    // 没有这个能力、边界到哪"都只能靠读代码。下面 6 条命令全部
    // `CmdPermission::Read`、不碰运行时状态、不返回假成功；每项都
    // 如实写明 deferred 的部分，避免把"契约层"当成"功能已全通"。
    // ============================================================
    {
        auto c = base("p3.scope", "Engine",
                      "Maturity P3 capability surface: seven landed CPU "
                      "contracts and the explicitly deferred scope. "
                      "Read-only.");
        c.run = [](const Json&, CmdContext&) -> CmdResult {
            CmdResult r = CmdResult::success("P3 scope");
            r.data["delivered"] =
                "ColorVolume,Stereo,SkinningLod,MotionMatching,LiveLink,"
                "AnimGraphCanvas,Reimport";
            r.data["modules"] = 7;
            r.data["deferred"] =
                "pluginTemplateMarket,autoUpdate,OpenXRRuntime,"
                "Hdr10Swapchain,GpuWaterRendering";
            r.data["deferredReason"] =
                "engine_maturity_audit section 6 and launcher_roadmap "
                "section 9 explicitly exclude plugin/template market and "
                "auto-update; runtime wiring is recorded in "
                "docs/engine_p3_delivery_2026-11-13.md";
            r.data["selftest"] = "MYVK_P3_SELFTEST=1";
            r.data["optIn"] = true;
            return r;
        };
        addCmd(reg, std::move(c));
    }
    {
        auto c = base("render.color.info", "Render",
                      "P3 color volume contract: primaries, transfer curves, "
                      "HDR10 static metadata and output capability "
                      "negotiation. Read-only; does not touch the swapchain.");
        c.run = [](const Json&, CmdContext&) -> CmdResult {
            CmdResult r = CmdResult::success("color volume");
            r.data["primaries"] = "BT.709,BT.2020,Display-P3";
            r.data["transfers"] = "sRGB,PQ/ST2084,Linear";
            r.data["hdr10Metadata"] = "MaxCLL,MaxFALL,mastering primaries";
            r.data["hdr10Swapchain"] = "deferred";
            r.data["scope"] =
                "CPU color math + negotiation only; "
                "VK_EXT_hdr_metadata / HDR10 surface creation deferred";
            return r;
        };
        addCmd(reg, std::move(c));
    }
    {
        auto c = base("render.stereo.info", "Render",
                      "P3 stereo contract: eye views, off-axis projection, "
                      "viewport split, multiview index mapping and XR axis "
                      "conversion. Read-only; no HMD session is opened.");
        c.run = [](const Json&, CmdContext&) -> CmdResult {
            CmdResult r = CmdResult::success("stereo contract");
            r.data["layouts"] = "SideBySide,TopBottom,Multiview";
            r.data["ipdAxis"] = "head local +X";
            r.data["xrToEngine"] = "Y-up -> Z-up (rotate +90deg about X)";
            r.data["openXRRuntime"] = "deferred";
            r.data["scope"] =
                "geometry + viewport contract only; session/swapchain/"
                "VK_KHR_multiview device wiring deferred";
            return r;
        };
        addCmd(reg, std::move(c));
    }
    {
        auto c = base("render.skinninglod.info", "Render",
                      "P3 coarseBoneCap render-side upload clipping status. "
                      "Read-only; reports the default and the wiring point.");
        c.run = [](const Json&, CmdContext&) -> CmdResult {
            CmdResult r = CmdResult::success("skinning LOD");
            r.data["wiredInto"] = "Renderer::updateSkinning";
            r.data["defaultCap"] = 0;
            r.data["optIn"] = "Renderer::setSkinningBoneCap(int)";
            r.data["jointMatrixBytes"] =
                static_cast<int>(render::kJointMatrixBytes);
            r.data["scope"] =
                "partial SSBO upload of the active prefix; joint palette "
                "and vertex joint indices are NOT rewritten, palette "
                "compression is deferred";
            return r;
        };
        addCmd(reg, std::move(c));
    }
    {
        auto c = base("anim.motion.info", "Animation",
                      "P3 animation contracts: motion matching, Live Link "
                      "frames and the anim graph canvas. Read-only; no clip "
                      "is evaluated and no socket is opened.");
        c.run = [](const Json&, CmdContext&) -> CmdResult {
            CmdResult r = CmdResult::success("animation P3 contracts");
            r.data["motionMatching"] =
                "weighted feature cost + deterministic nearest frame + "
                "critically damped inertialization";
            r.data["liveLinkPacketVersion"] =
                static_cast<int>(animation::kLiveLinkVersion);
            r.data["liveLinkHeaderBytes"] =
                animation::kLiveLinkHeaderBytes;
            r.data["canvas"] =
                "validation (cycle/port/type) + layered auto-layout + JSON";
            r.data["scope"] =
                "CPU contracts only; runtime AnimatorSystem wiring, motion "
                "database baking and real LiveLink transport deferred";
            return r;
        };
        addCmd(reg, std::move(c));
    }
    {
        auto c = base("asset.reimport.info", "Asset",
                      "P3 incremental FBX reimport planning contract: "
                      "content fingerprint, reverse dependency propagation "
                      "and stable asset IDs. Read-only; never re-bakes.");
        c.run = [](const Json&, CmdContext&) -> CmdResult {
            CmdResult r = CmdResult::success("reimport planner");
            r.data["dryRunDefault"] = true;
            r.data["stableAssetId"] = "derived from normalized path only";
            r.data["preserves"] = ".vmeta overrides";
            r.data["hash"] = "FNV-1a 64";
            r.data["scope"] =
                "planning + filesystem scan adapter only; actual ufbx "
                "re-bake, AssetC command and editor hot reload deferred";
            return r;
        };
        addCmd(reg, std::move(c));
    }
}

// ============================================================
// P0（2026-11-17）：控件几何查询面 —— A2「坐标盲点」的根治
// ============================================================
// 为什么叫 widget.* 而不是方案里草拟的 ui.rect：EditorApp 里已经有一条
// **ui2 控制台命令** `ui.rect <x> <y> ...`（在 HUD 上画调试矩形）。
// 两者通道不同、语义完全不同，同名只会让后来人以为是一回事。
//
// 这一组全是 Read：不改场景、不写盘、不进撤销栈。ensureVisible 只排队一个
// 「下一帧滚动」的请求，真正的 SetScrollFromPosY 由 logRect 在目标控件被
// 绘制时就地执行 —— Agent 命令可能来自 stdin 线程，绝不能在那里碰 ImGui。
void registerWidgetGeometryCommands() {
    auto& reg = EngineCommandRegistry::get();

    // ------------------------------------------------ ui.dpi
    {
        auto c = base("ui.dpi", "UI",
                      "Current DPI scale and the logical<->physical pixel "
                      "convention used by widget rects. Read-only. Default "
                      "scale is 1.0 (legacy 100% pixel baseline); HiDPI is "
                      "opt-in via --dpi-aware / --dpi-scale.");
        c.run = [](const Json&, CmdContext&) -> CmdResult {
            const float s = core::dpiScale();
            CmdResult r = CmdResult::success("dpi convention");
            r.data["scale"] = s;
            r.data["autoDetect"] = core::dpiAutoDetect();
            r.data["baseFontPx"] = 18.0f;
            r.data["fontAtlasPx"] = 18.0f * s;
            r.data["logicalToPhysical"] = "physical = logical * scale";
            r.data["physicalToLogical"] = "logical = physical / scale";
            r.data["baseline"] = (s == 1.0f)
                ? "legacy 100% baseline: regression pixel coords unchanged"
                : "HiDPI: widget rects are LOGICAL pixels; multiply by scale "
                  "before ClientToScreen";
            return r;
        };
        addCmd(reg, std::move(c));
    }

    // ------------------------------------------------ widget.list
    {
        auto c = base("widget.list", "UI",
                      "Enumerate every registered ImGui widget anchor with its "
                      "clip-aware visibility. Read-only; stale entries are "
                      "marked with their last frame number.");
        c.params.push_back(param("prefix", "string", false,
                                 "only return ids starting with this prefix"));
        c.run = [](const Json& p, CmdContext&) -> CmdResult {
            const auto all = ui::widgetRegistry().snapshot();
            const std::string prefix = p.value("prefix", std::string(""));
            const std::uint64_t now =
                static_cast<std::uint64_t>(ImGui::GetFrameCount());
            Json arr = Json::array();
            for (const auto& kv : all) {
                if (!prefix.empty() &&
                    kv.first.compare(0, prefix.size(), prefix) != 0) continue;
                const ui::WidgetRect& w = kv.second;
                arr.push_back(Json{{"id", kv.first},
                                   {"visible", w.visible},
                                   {"fullyVisible", w.fullyVisible},
                                   {"rect", Json::array(
                                       {w.x0, w.y0, w.x1, w.y1})},
                                   {"window", w.window},
                                   {"frame", w.frame},
                                   {"stale", now > w.frame + 2}});
            }
            CmdResult r = CmdResult::success("widget inventory");
            r.data["widgets"] = std::move(arr);
            r.data["count"] = r.data["widgets"].size();
            r.data["frame"] = now;
            return r;
        };
        addCmd(reg, std::move(c));
    }

    // ------------------------------------------------ widget.rect
    {
        auto c = base("widget.rect", "UI",
                      "Resolve a stable anchor id to its rect, parent clip "
                      "rect, visibility and clipped offsets. Read-only.");
        c.params.push_back(param("id", "string", true,
                                 "anchor tag, e.g. INS-MESH-HEADER"));
        c.run = [](const Json& p, CmdContext&) -> CmdResult {
            const std::string id = p["id"].get<std::string>();
            ui::WidgetRect w;
            if (!ui::widgetRegistry().get(id, w)) {
                return CmdResult::fail(CmdErrorCode::Unavailable,
                    "anchor '" + id + "' is not registered in this session "
                    "(widget not drawn yet, or MYVK_LOG_RECTS-independent "
                    "registry not populated)");
            }
            CmdResult r = CmdResult::success("widget rect");
            r.data["id"] = id;
            r.data["rect"] = Json::array({w.x0, w.y0, w.x1, w.y1});
            r.data["clip"] = Json::array({w.cx0, w.cy0, w.cx1, w.cy1});
            r.data["visible"] = w.visible;
            r.data["fullyVisible"] = w.fullyVisible;
            r.data["clipped"] = Json::array({w.clippedX, w.clippedY});
            r.data["window"] = w.window;
            r.data["order"] = w.order;
            r.data["frame"] = w.frame;
            r.data["advice"] = w.visible
                ? "clickable: rect intersects the parent clip rect"
                : "NOT clickable: call widget.ensureVisible then re-query "
                  "before injecting a mouse click";
            return r;
        };
        addCmd(reg, std::move(c));
    }

    // ------------------------------------------------ widget.hitTest
    {
        auto c = base("widget.hitTest", "UI",
                      "Would a click at (x,y) actually reach this widget? "
                      "Checks the parent clip rect first, then the rect. "
                      "Read-only; never moves the cursor.");
        c.params.push_back(param("id", "string", true, "anchor tag"));
        c.params.push_back(param("x", "number", true, "client-area x"));
        c.params.push_back(param("y", "number", true, "client-area y"));
        c.run = [](const Json& p, CmdContext&) -> CmdResult {
            const std::string id = p["id"].get<std::string>();
            const float x = static_cast<float>(p["x"].get<double>());
            const float y = static_cast<float>(p["y"].get<double>());
            ui::WidgetRect w;
            if (!ui::widgetRegistry().get(id, w)) {
                return CmdResult::fail(CmdErrorCode::Unavailable,
                                       "unknown anchor '" + id + "'");
            }
            std::string reason;
            const bool hit = ui::WidgetRegistry::hit(w, x, y, reason);
            CmdResult r = CmdResult::success("hit test");
            r.data["id"] = id;
            r.data["x"] = x;
            r.data["y"] = y;
            r.data["hit"] = hit;
            r.data["reason"] = reason;
            r.data["visible"] = w.visible;
            r.data["clipped"] = Json::array({w.clippedX, w.clippedY});
            return r;
        };
        addCmd(reg, std::move(c));
    }

    // ------------------------------------------------ widget.ensureVisible
    {
        auto c = base("widget.ensureVisible", "UI",
                      "Schedule a scroll that brings the anchor into its "
                      "parent clip rect on the next drawn frame. The request "
                      "is consumed by logRect at draw time; re-query "
                      "widget.rect afterwards to confirm VISIBLE=1.");
        c.params.push_back(param("id", "string", true, "anchor tag"));
        c.run = [](const Json& p, CmdContext&) -> CmdResult {
            const std::string id = p["id"].get<std::string>();
            ui::WidgetRect w;
            const bool known = ui::widgetRegistry().get(id, w);
            if (!known) {
                return CmdResult::fail(CmdErrorCode::Unavailable,
                    "unknown anchor '" + id + "'; use widget.list to discover ids");
            }
            ui::widgetRegistry().requestEnsureVisible(id);
            CmdResult r = CmdResult::success("scroll scheduled");
            r.data["id"] = id;
            r.data["wasVisible"] = w.visible;
            r.data["wasFullyVisible"] = w.fullyVisible;
            r.data["clipped"] = Json::array({w.clippedX, w.clippedY});
            r.data["appliedOn"] = "next frame when this anchor is drawn";
            return r;
        };
        addCmd(reg, std::move(c));
    }
}

// ============================================================
// P0（2026-11-17）：命名工作区 + 可变分栏树
// ============================================================
// 六套出厂预设是编译期常量；用户预设是显式保存的已知良好基准，落
// config/workspaces/<name>.json，tree 拓扑一起存。这些命令只走 EditorApp
// 的薄封装，不碰 SplitLayout 内部，也不改 196 例回归的默认布局。
void registerLayoutCommands() {
    auto& reg = EngineCommandRegistry::get();

    {
        auto c = base("workspace.list", "Layout",
                      "List user-saved named workspace presets "
                      "(config/workspaces/*.json). Read-only.");
        c.run = [](const Json&, CmdContext& cx) -> CmdResult {
            CmdResult r = CmdResult::success("named workspaces");
            r.data["presets"] = cx.app ? Json(cx.app->namedWorkspaces())
                                       : Json::array();
            r.data["count"] = r.data["presets"].size();
            return r;
        };
        addCmd(reg, std::move(c));
    }
    {
        auto c = base("workspace.saveAs", "Layout",
                      "Save the current layout (panel visibility, split-tree "
                      "topology, ratios, viewport mode) as a named preset.");
        c.permission = CmdPermission::Write;
        c.params.push_back(param("name", "string", true,
                                 "preset name: letters, digits, _ or -"));
        c.run = [](const Json& p, CmdContext& cx) -> CmdResult {
            if (!cx.app) return CmdResult::fail(CmdErrorCode::Unavailable,
                                                "no editor app in this context");
            const std::string name = p["name"].get<std::string>();
            const bool ok = cx.app->saveNamedWorkspace(name);
            CmdResult r = ok ? CmdResult::success("workspace saved")
                             : CmdResult::fail(CmdErrorCode::Failed,
                                              "invalid name or write failed");
            r.data["name"] = name;
            return r;
        };
        addCmd(reg, std::move(c));
    }
    {
        auto c = base("workspace.apply", "Layout",
                      "Restore a named preset, including its split-tree "
                      "topology. Falls back to the legacy layout path when "
                      "the preset has no tree[] (v2 migration).");
        c.permission = CmdPermission::Write;
        c.params.push_back(param("name", "string", true, "preset name"));
        c.run = [](const Json& p, CmdContext& cx) -> CmdResult {
            if (!cx.app) return CmdResult::fail(CmdErrorCode::Unavailable,
                                                "no editor app in this context");
            const std::string name = p["name"].get<std::string>();
            const bool ok = cx.app->applyNamedWorkspace(name);
            CmdResult r = ok ? CmdResult::success("workspace applied")
                             : CmdResult::fail(CmdErrorCode::Unavailable,
                                              "preset not found or invalid");
            r.data["name"] = name;
            return r;
        };
        addCmd(reg, std::move(c));
    }
    {
        auto c = base("workspace.remove", "Layout",
                      "Delete a named workspace preset file.");
        c.permission = CmdPermission::Write;
        c.params.push_back(param("name", "string", true, "preset name"));
        c.run = [](const Json& p, CmdContext& cx) -> CmdResult {
            const std::string name = p["name"].get<std::string>();
            const bool ok = editor::removeWorkspacePreset(name);
            CmdResult r = ok ? CmdResult::success("workspace removed")
                             : CmdResult::fail(CmdErrorCode::Unavailable,
                                              "preset not found or invalid");
            r.data["name"] = name;
            return r;
        };
        addCmd(reg, std::move(c));
    }
    {
        auto c = base("layout.splitPane", "Layout",
                      "Split a leaf slot into two (the original panel stays "
                      "on side A, side B is left empty for movePanel). "
                      "This is the runtime 'split new pane' primitive; the "
                      "tree is persisted in tree[] on the next layout save.");
        c.permission = CmdPermission::Write;
        c.params.push_back(param("node", "integer", true, "tree node index"));
        c.params.push_back(param("side", "integer", true, "0 = A, 1 = B"));
        c.params.push_back(param("vertical", "bool", false,
                                 "true = top/bottom split, false = left/right"));
        c.run = [](const Json& p, CmdContext& cx) -> CmdResult {
            if (!cx.app) return CmdResult::fail(CmdErrorCode::Unavailable,
                                                "no editor app in this context");
            const int node = p["node"].get<int>();
            const int side = p["side"].get<int>();
            const bool vert = p.value("vertical", false);
            const int idx = cx.app->splitPane(node, side, vert);
            CmdResult r = (idx >= 0)
                ? CmdResult::success("pane split")
                : CmdResult::fail(CmdErrorCode::Failed,
                                  "node/side is not a non-empty leaf");
            r.data["newNode"] = idx;
            r.data["node"] = node;
            r.data["side"] = side;
            return r;
        };
        addCmd(reg, std::move(c));
    }
}

// ============================================================
// P1（2026-11-17）：元数据表 / 设置层的只读观测面
//
// 只新增命令，不改任何既有命令的 id、返回字段或错误码；AGENT-READY 的
// commands= 计数自然增加，verify_engine_p3.py 的「>= 270」是下界断言。
// ============================================================
void registerSchemaCommands() {
    auto& reg = EngineCommandRegistry::get();

    {
        auto c = base("component.schema", "Component",
                      "Read-only view of the component/section/field metadata "
                      "tables (P1 SSOT). Optional filters: component, field.");
        c.params.push_back(param("component", "string", false,
                                 "only this component id"));
        c.params.push_back(param("field", "string", false,
                                 "only this field id"));
        c.run = [](const Json& p, CmdContext&) -> CmdResult {
            const std::string comp = p.value("component", std::string());
            const std::string fld = p.value("field", std::string());
            Json comps = Json::array();
            for (const vcs::ComponentDesc& d : vcs::components()) {
                if (!comp.empty() && comp != d.name) continue;
                Json j = Json{{"name", d.name}, {"addable", d.addable},
                              {"section", d.section}, {"tab", d.tab},
                              {"pod", d.pod}, {"jsonKey", d.jsonKey},
                              {"anchor", d.anchor}};
                Json fs = Json::array();
                for (const vcs::FieldDesc& f : vcs::fields()) {
                    if (std::strcmp(f.component, d.name) != 0) continue;
                    if (!fld.empty() && fld != f.field) continue;
                    fs.push_back(Json{{"field", f.field}, {"kind", f.kind},
                                      {"lo", f.lo}, {"hi", f.hi},
                                      {"keywords", f.keywords},
                                      {"tooltip", f.tooltip},
                                      {"undo", f.undo}});
                }
                j["fields"] = fs;
                comps.push_back(j);
            }
            Json secs = Json::array();
            if (comp.empty()) {
                for (const vcs::SectionDesc& d : vcs::sections())
                    secs.push_back(Json{{"section", d.section},
                                        {"tab", d.tab}, {"pod", d.pod},
                                        {"anchor", d.anchor}});
            }
            CmdResult r = CmdResult::success("component schema");
            r.data["components"] = comps;
            r.data["sections"] = secs;
            r.data["componentCount"] = vcs::components().size();
            r.data["sectionCount"] = vcs::sections().size();
            r.data["fieldCount"] = vcs::fields().size();
            return r;
        };
        addCmd(reg, std::move(c));
    }
    {
        auto c = base("settings.list", "Settings",
                      "Read-only view of the five-layer settings registry "
                      "(P1). Shows the resolved value and its winning layer.");
        c.run = [](const Json&, CmdContext&) -> CmdResult {
            SettingsRegistry& reg = SettingsRegistry::get();
            Json entries = Json::array();
            for (const auto& kv : reg.resolved()) {
                const ResolvedSetting& v = kv.second;
                entries.push_back(Json{{"key", kv.first},
                                      {"value", v.value},
                                      {"layer", settingsLayerName(v.layer)},
                                      {"found", v.found}});
            }
            CmdResult r = CmdResult::success("settings layers");
            r.data["active"] = reg.active();
            r.data["profile"] = reg.profileDir();
            r.data["manifestVersion"] = reg.manifestVersion();
            r.data["entries"] = entries;
            r.data["count"] = entries.size();
            Json layerNames = Json::array();
            for (const char* n : {"default", "project", "user", "workspace",
                                  "commandLine"}) layerNames.push_back(n);
            r.data["layers"] = layerNames;
            return r;
        };
        addCmd(reg, std::move(c));
    }
    {
        auto c = base("settings.get", "Settings",
                      "Resolve one key through the five layers and report "
                      "which layer supplied it.");
        c.params.push_back(param("key", "string", true, "setting key"));
        c.run = [](const Json& p, CmdContext&) -> CmdResult {
            const std::string key = p["key"].get<std::string>();
            const ResolvedSetting v = SettingsRegistry::get().resolve(key);
            CmdResult r = CmdResult::success("setting resolved");
            r.data["key"] = key;
            r.data["found"] = v.found;
            r.data["value"] = v.value;
            r.data["layer"] = settingsLayerName(v.layer);
            return r;
        };
        addCmd(reg, std::move(c));
    }
}

// ============================================================
// P1 材质节点图：4 条 Agent 命令
//
// 权限按设计方案 §2.1：open / compile 为 Write，digest / list 为 Read。
// ⚠ P1 的 classify() 恒返回 FoldToParams，所以 compile 这一期**不会**
//   真的编译任何 .spv；它返回 needsCompile=false 与快回路 digest。
//   permission 仍写 Write，是因为 P2 接上稀疏编译后这条命令会真的
//   触发磁盘写入，契约提前留好，避免届时改权限造成调用方不兼容。
// ============================================================
namespace {

std::string readVmatText(const std::string& rel, std::string& used) {
    namespace fs = std::filesystem;
    const std::string candidates[] = {
        rel, "assets/" + rel, "../" + rel, "../assets/" + rel,
    };
    for (const std::string& p : candidates) {
        std::error_code ec;
        if (!fs::is_regular_file(p, ec)) continue;
        std::ifstream f(p, std::ios::binary);
        if (!f) continue;
        std::ostringstream ss;
        ss << f.rdbuf();
        used = p;
        return ss.str();
    }
    used.clear();
    return std::string();
}

}  // namespace

void registerMaterialGraphCommands() {
    auto& reg = EngineCommandRegistry::get();

    // ------------------------------------------------ material.graph.list (Read)
    {
        auto c = base("material.graph.list", "Material",
                      "List .vmat assets that can be opened in the graph editor.");
        c.supportsDryRun = true;
        c.run = [](const Json&, CmdContext&) -> CmdResult {
            namespace fs = std::filesystem;
            Json files = Json::array();
            std::error_code ec;
            const fs::path root("assets/materials");
            if (fs::is_directory(root, ec)) {
                std::vector<std::string> paths;
                for (const auto& e : fs::recursive_directory_iterator(root, ec))
                    if (e.is_regular_file() && e.path().extension() == ".vmat")
                        paths.push_back(
                            e.path().lexically_relative(root).generic_string());
                std::sort(paths.begin(), paths.end());
                for (const std::string& p : paths) files.push_back(p);
            }
            CmdResult r = CmdResult::success("material graph assets listed");
            r.data["count"] = static_cast<int>(files.size());
            r.data["files"] = std::move(files);
            return r;
        };
        addCmd(reg, std::move(c));
    }

    // ---------------------------------------------- material.graph.digest (Read)
    {
        auto c = base("material.graph.digest", "Material",
                      "Fold a .vmat into the P1 graph IR and report its digest.");
        c.params.push_back(param("path", "string", true,
                                 "path relative to assets/, e.g. materials/crate.vmat"));
        c.supportsDryRun = true;
        c.run = [](const Json& p, CmdContext&) -> CmdResult {
            if (!p.contains("path") || !p["path"].is_string())
                return CmdResult::fail(CmdErrorCode::InvalidParams,
                                       "path must be a string");
            const std::string rel = p["path"].get<std::string>();
            std::string used, text = readVmatText(rel, used);
            if (text.empty())
                return CmdResult::fail(CmdErrorCode::Unavailable,
                                       "vmat not found: " + rel);
            materialgraph::MaterialParamsView v;
            if (!materialgraph::paramsFromVmatJson(text, v))
                return CmdResult::fail(CmdErrorCode::Failed,
                                       "not a material document: " + rel);
            const materialgraph::MaterialGraph g =
                materialgraph::graphFromParams(v, rel);
            CmdResult r = CmdResult::success("digest computed");
            r.data["path"] = rel;
            r.data["digest"] = materialgraph::graphDigestHex(g);
            r.data["nodes"] = static_cast<int>(g.nodes.size());
            r.data["edges"] = static_cast<int>(g.edges.size());
            r.data["valid"] = materialgraph::validateGraph(g).ok;
            r.data["compilePath"] = materialgraph::compilePathName(
                materialgraph::classifyGraph(g));
            return r;
        };
        addCmd(reg, std::move(c));
    }

    // ------------------------------------------------ material.graph.open (Write)
    {
        auto c = base("material.graph.open", "Material",
                      "Open a .vmat in the graph editor (same path as ContentBrowser double-click).");
        c.permission = CmdPermission::Write;
        c.undo = CmdUndo::NotUndoable;
        c.supportsDryRun = true;
        c.params.push_back(param("path", "string", true,
                                 "path relative to assets/"));
        c.run = [](const Json& p, CmdContext& cx) -> CmdResult {
            if (!cx.ctx)
                return CmdResult::fail(CmdErrorCode::Unavailable,
                                       "no editor context");
            if (!p.contains("path") || !p["path"].is_string())
                return CmdResult::fail(CmdErrorCode::InvalidParams,
                                       "path must be a string");
            const std::string rel = p["path"].get<std::string>();
            cx.ctx->requestMaterialGraph(rel);
            CmdResult r = CmdResult::success("graph editor requested");
            r.data["path"] = rel;
            r.affected.push_back(rel);
            return r;
        };
        addCmd(reg, std::move(c));
    }

    // --------------------------------------------- material.graph.compile (Write)
    {
        auto c = base("material.graph.compile", "Material",
                      "P1 fast path stays unchanged; P2 opt-in reports the real "
                      "EmitGLSL decision (preview only, never writes .spv in Unit-1).");
        c.permission = CmdPermission::Write;   // P2 会真的写 DDC / spv（Unit-2）
        c.supportsDryRun = true;
        c.params.push_back(param("path", "string", true,
                                 "path relative to assets/"));
        c.run = [](const Json& p, CmdContext&) -> CmdResult {
            if (!p.contains("path") || !p["path"].is_string())
                return CmdResult::fail(CmdErrorCode::InvalidParams,
                                       "path must be a string");
            const std::string rel = p["path"].get<std::string>();
            std::string used, text = readVmatText(rel, used);
            if (text.empty())
                return CmdResult::fail(CmdErrorCode::Unavailable,
                                       "vmat not found: " + rel);
            materialgraph::MaterialParamsView v;
            if (!materialgraph::paramsFromVmatJson(text, v))
                return CmdResult::fail(CmdErrorCode::Failed,
                                       "not a material document: " + rel);
            const materialgraph::MaterialGraph g =
                materialgraph::graphFromParams(v, rel);

            // P1 默认路径：classifyGraph() 仍恒返回 FoldToParams，下面这段
            // 与旧实现逐字段等价（needsCompile=false / spv=false / foldable）。
            // P2 opt-in 时 classifyGraph() 才走 optimizeGraph + 分派。
            const materialgraph::MGCompilePath path =
                materialgraph::classifyGraph(g);
            materialgraph::MaterialParamsView folded;
            const bool ok = materialgraph::foldGraphToParams(g, folded);
            CmdResult r = CmdResult::success(
                ok ? "fast path: folded to params" : "graph not foldable");
            r.data["path"] = rel;
            r.data["compilePath"] = materialgraph::compilePathName(path);
            r.data["needsCompile"] =
                path == materialgraph::MGCompilePath::EmitGLSL;
            r.data["spv"] = false;   // Unit-1 只产片段文本，不落 .spv
            r.data["foldable"] = ok;
            r.data["digest"] = materialgraph::graphDigestHex(g);

            if (r.data["needsCompile"].get<bool>()) {
                materialgraph::MGEmittedFragment frag;
                std::string err;
                if (!materialgraph::emitGlslFragment(g, frag, &err))
                    return CmdResult::fail(CmdErrorCode::Failed,
                                           "glsl preview failed: " + err);
                r.data["fragmentDigest"] = frag.digestHex;
                r.data["fragmentLines"] = static_cast<int>(frag.lineMap.size());
                r.data["fragmentNodes"] = frag.nodeCount;
                r.data["cost"] = frag.cost;
                r.message = "P2 preview: GLSL fragment generated; "
                            "no .spv written in Unit-1";
            }
            return r;
        };
        addCmd(reg, std::move(c));
    }

    // --------------------------------------------- material.graph.apply (Write)
    // P4 最后一公里：把编辑器当前这张图编成 VM 指令并上传 SSBO，作为
    // 「没有专属 program 的材质」的默认程序。clear=true 恢复逐像素基线。
    // 全程不写 .spv：解释器在 pbr.frag 里，185 份 spv 是通用代码。
    {
        auto c = base("material.graph.apply", "Material",
                      "P4: compile a material graph into the GPU VM program and "
                      "bind it as the editor's active graph. clear=true unbinds "
                      "it (zero-change baseline). Never writes .spv.");
        c.permission = CmdPermission::Write;
        c.supportsDryRun = true;
        c.params.push_back(param("graph", "string", false,
                                 "full graph JSON (graphToJson format)"));
        c.params.push_back(param("path", "string", false,
                                 "relative .mg.json path under assets/"));
        c.params.push_back(param("clear", "bool", false,
                                 "unbind the active graph (back to baseline)"));
        c.run = [](const Json& p, CmdContext& cx) -> CmdResult {
            if (!cx.app)
                return CmdResult::fail(CmdErrorCode::Unavailable,
                                       "editor app unavailable");
            const bool clear = p.contains("clear") && p["clear"].is_boolean() &&
                               p["clear"].get<bool>();
            if (clear) {
                if (!cx.dryRun) cx.app->clearActiveMaterialGraph();
                CmdResult r = CmdResult::success("active material graph cleared");
                r.data["active"] = false;
                r.data["instructions"] = 0;
                r.data["spv"] = false;
                return r;
            }

            std::string text;
            if (p.contains("graph") && p["graph"].is_string()) {
                text = p["graph"].get<std::string>();
            } else if (p.contains("path") && p["path"].is_string()) {
                const std::string rel = p["path"].get<std::string>();
                std::string used;
                text = readVmatText(rel, used);
                if (text.empty())
                    return CmdResult::fail(CmdErrorCode::Unavailable,
                                           "graph file not found: " + rel);
            } else {
                return CmdResult::fail(CmdErrorCode::InvalidParams,
                                       "provide graph JSON, path, or clear=true");
            }

            materialgraph::MaterialGraph g;
            if (!materialgraph::graphFromJson(text, g))
                return CmdResult::fail(CmdErrorCode::Failed,
                                       "invalid material graph JSON");
            const std::string digest = materialgraph::graphDigestHex(g);
            if (cx.dryRun) {
                CmdResult r = CmdResult::success("dry-run: graph parses");
                r.data["digest"] = digest;
                r.data["nodes"] = static_cast<int>(g.nodes.size());
                r.data["active"] = false;
                return r;
            }

            const uint32_t slot = cx.app->applyActiveMaterialGraph(g, 0);
            if (slot == 0)
                return CmdResult::fail(CmdErrorCode::Failed,
                                       "failed to compile/upload graph program");
            materialgraph::MGProgram prog;
            materialgraph::compileGraphToProgram(g, prog, nullptr);
            CmdResult r = CmdResult::success("material graph applied to GPU");
            r.data["slot"] = static_cast<int>(slot);
            r.data["instructions"] = static_cast<int>(prog.instr.size());
            r.data["digest"] = digest;
            r.data["nodes"] = static_cast<int>(g.nodes.size());
            r.data["active"] = true;
            r.data["spv"] = false;
            return r;
        };
        addCmd(reg, std::move(c));
    }
}

void registerBuiltinEngineCommands() {
    registerAgentCoreCommands();
    registerAgentImportCommands();
    registerWidgetGeometryCommands();
    registerLayoutCommands();
    registerSchemaCommands();
    registerMaterialGraphCommands();
}

}  // namespace editor
