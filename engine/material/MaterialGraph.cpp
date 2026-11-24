#include "material/MaterialGraph.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <map>
#include <set>
#include <tuple>

namespace materialgraph {
namespace {

using json = nlohmann::json;

// ------------------------------------------------------------
// 固定格式的浮点与字符串：全部 JSON 输出都走这两个函数，保证
// 同一份数据在任何平台/任何编译器下都产出逐位一致的字节串。
// ------------------------------------------------------------
std::string fmtFloat(float v) {
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%.6f", static_cast<double>(v));
    return std::string(buf);
}

std::string jstr(const std::string& s) {
    return json(s).dump();
}

std::vector<std::string> split(const std::string& s, char sep) {
    std::vector<std::string> out;
    std::size_t start = 0;
    while (start <= s.size()) {
        const std::size_t p = s.find(sep, start);
        out.push_back(s.substr(start, p == std::string::npos
                                         ? std::string::npos : p - start));
        if (p == std::string::npos) break;
        start = p + 1;
    }
    return out;
}

float jf(const json& j, std::size_t i, float fallback = 0.0f) {
    if (!j.is_array() || j.size() <= i || !j[i].is_number()) return fallback;
    return j[i].get<float>();
}

std::string js(const json& j, const char* key, const std::string& fb = std::string()) {
    if (!j.contains(key) || !j[key].is_string()) return fb;
    return j[key].get<std::string>();
}
float jnum(const json& j, const char* key, float fallback) {
    if (!j.contains(key) || !j[key].is_number()) return fallback;
    return j[key].get<float>();
}
bool jboolVal(const json& j, const char* key, bool fb = false) {
    if (!j.contains(key) || !j[key].is_boolean()) return fb;
    return j[key].get<bool>();
}

// ------------------------------------------------------------
// 槽表 / 节点表：两份都从 X-macro 派生，运行期只读缓存一次。
// ------------------------------------------------------------
struct SlotDesc {
    const char* name;
    const char* type;
    const char* label;
};
const SlotDesc kSlotDescs[] = {
#define VENN_MG_SLOT(Name, Key, Type, Label) {Key, Type, Label},
    VENN_MATERIAL_SLOTS(VENN_MG_SLOT)
#undef VENN_MG_SLOT
};
static_assert(sizeof(kSlotDescs) / sizeof(kSlotDescs[0]) ==
                  kMaterialSlotCount,
              "VENN_MATERIAL_SLOTS must stay at 13 entries");

struct RawNodeDesc {
    const char* key;
    const char* label;
    MGStage     stage;
    int         cost;
    const char* inSig;
    const char* outSig;
};
const RawNodeDesc kRawNodeDescs[] = {
#define VENN_MG_NODE(Name, Label, Stage, Cost, In, Out)                        \
    {#Name, Label, MGStage::Stage, Cost, In, Out},
    VENN_MATERIAL_NODES(VENN_MG_NODE)
#undef VENN_MG_NODE
};
static_assert(sizeof(kRawNodeDescs) / sizeof(kRawNodeDescs[0]) ==
                  kNodeCount,
              "VENN_MATERIAL_NODES and kNodeCount are out of sync");

std::vector<MGPort> parsePortSig(const char* sig) {
    std::vector<MGPort> out;
    if (!sig || !*sig) return out;
    for (const std::string& part : split(std::string(sig), '|')) {
        const std::vector<std::string> f = split(part, ':');
        if (f.size() < 3) continue;
        MGPort p;
        p.name = f[0];
        if (!mgTypeFromName(f[1].c_str(), p.type)) p.type = MGType::Float;
        p.label = f[2];
        p.optional = (f.size() >= 4 && f[3] == "opt");
        out.push_back(p);
    }
    return out;
}

std::vector<MGNodeDesc> buildNodeDescs() {
    std::vector<MGNodeDesc> v;
    v.reserve(kNodeCount);
    for (const RawNodeDesc& r : kRawNodeDescs) {
        MGNodeDesc d;
        d.key   = r.key;
        d.label = r.label;
        d.stage = r.stage;
        d.cost  = r.cost;
        if (std::strcmp(r.inSig, "*") == 0) {
            // Output 的输入端口 = 13 个白名单槽，端口索引就是槽枚举值。
            for (std::uint32_t i = 0; i < kMaterialSlotCount; ++i) {
                MGPort p;
                p.name = kSlotDescs[i].name;
                MGType t = MGType::Float;
                mgTypeFromName(kSlotDescs[i].type, t);
                p.type = t;
                p.label = kSlotDescs[i].label;
                p.optional = false;
                d.inputs.push_back(p);
            }
        } else {
            d.inputs = parsePortSig(r.inSig);
        }
        d.outputs = parsePortSig(r.outSig);
        v.push_back(std::move(d));
    }
    return v;
}

const std::vector<MGNodeDesc>& nodeDescs() {
    static const std::vector<MGNodeDesc> kDescs = buildNodeDescs();
    return kDescs;
}

// ------------------------------------------------------------
// 类型系统：方案 §3.2 的转换表。类型不兼容是**校验错误**，不是
// 运行期静默转换 —— 生成代码里不该出现没人察觉的截断。
// ------------------------------------------------------------
bool mgTypeCompatible(MGType from, MGType to) {
    if (from == to) return true;
    if (from == MGType::Float) {
        return to == MGType::Vec2 || to == MGType::Vec3 ||
               to == MGType::Vec4;
    }
    if (from == MGType::Vec3 && to == MGType::Vec4) return true;  // 补 1
    if (from == MGType::Vec4 && to == MGType::Vec3) return true;  // 截断（警告级）
    return false;
}

// ------------------------------------------------------------
// JSON 写出：手写固定字段顺序，避免 nlohmann 的 key 排序/格式漂移
// 让「逐位往返」变成一句空话。解析仍用 nlohmann（容错、处理转义）。
// ------------------------------------------------------------
std::string valueJson(const MGValue& v) {
    std::string o = "{\"t\":";
    o += std::to_string(static_cast<int>(v.type));
    o += ",\"f\":[";
    for (int i = 0; i < 4; ++i) {
        if (i) o += ',';
        o += fmtFloat(v.f[i]);
    }
    o += "],\"s\":" + jstr(v.s);
    o += ",\"b\":";
    o += (v.b ? "1" : "0");
    o += "}";
    return o;
}

std::string vec2Json(const glm::vec2& v) {
    return "[" + fmtFloat(v.x) + "," + fmtFloat(v.y) + "]";
}

std::string edgeBody(const MGEdge& e) {
    return "\"from\":[" + std::to_string(e.fromNode) + "," +
           std::to_string(e.fromPort) + "],\"to\":[" +
           std::to_string(e.toNode) + "," + std::to_string(e.toPort) + "]";
}
std::string edgeJson(const MGEdge& e) {
    return "{" + edgeBody(e) + "}";
}

std::string nodeJson(const MGNode& n, bool visual) {
    std::string o = "{\"id\":" + std::to_string(n.id) +
                    ",\"type\":" + jstr(n.type) + ",\"params\":[";
    for (std::size_t i = 0; i < n.params.size(); ++i) {
        if (i) o += ',';
        o += valueJson(n.params[i]);
    }
    o += "]";
    if (visual) {
        o += ",\"pos\":" + vec2Json(n.pos);
        o += ",\"comment\":" + jstr(n.comment);
        o += ",\"collapsed\":";
        o += (n.collapsed ? "1" : "0");
    }
    o += "}";
    return o;
}

std::string graphJsonImpl(const MaterialGraph& g, bool visual) {
    std::vector<const MGNode*> nodes;
    nodes.reserve(g.nodes.size());
    for (const MGNode& n : g.nodes) nodes.push_back(&n);
    std::vector<const MGEdge*> edges;
    edges.reserve(g.edges.size());
    for (const MGEdge& e : g.edges) edges.push_back(&e);
    std::vector<const MGOutputBinding*> outs;
    outs.reserve(g.outputs.size());
    for (const MGOutputBinding& o : g.outputs) outs.push_back(&o);

    if (!visual) {
        // 规范化：节点按 id、边按 (from,to)、输出按槽排序。
        std::sort(nodes.begin(), nodes.end(),
                  [](const MGNode* a, const MGNode* b) { return a->id < b->id; });
        std::sort(edges.begin(), edges.end(),
                  [](const MGEdge* a, const MGEdge* b) {
                      return std::tie(a->fromNode, a->fromPort,
                                      a->toNode, a->toPort) <
                             std::tie(b->fromNode, b->fromPort,
                                      b->toNode, b->toPort);
                  });
        std::sort(outs.begin(), outs.end(),
                  [](const MGOutputBinding* a, const MGOutputBinding* b) {
                      return a->slot < b->slot;
                  });
    }

    std::string o = "{\"version\":" + std::to_string(g.version) +
                    ",\"generator\":" + std::to_string(g.generator) +
                    ",\"id\":" + jstr(g.id) +
                    ",\"parent\":" + jstr(g.parent) +
                    ",\"nodes\":[";
    for (std::size_t i = 0; i < nodes.size(); ++i) {
        if (i) o += ',';
        o += nodeJson(*nodes[i], visual);
    }
    o += "],\"edges\":[";
    for (std::size_t i = 0; i < edges.size(); ++i) {
        if (i) o += ',';
        o += edgeJson(*edges[i]);
    }
    o += "],\"outputs\":[";
    for (std::size_t i = 0; i < outs.size(); ++i) {
        if (i) o += ',';
        o += "{\"slot\":" + jstr(slotName(outs[i]->slot)) + "," +
             edgeBody(outs[i]->source) + "}";
    }
    o += "]";
    if (visual) o += ",\"meta\":" + jstr(g.meta);
    o += "}";
    return o;
}

}  // namespace

// ============================================================
// 公共 API
// ============================================================

const char* mgTypeName(MGType t) {
    switch (t) {
        case MGType::Float:    return "Float";
        case MGType::Vec2:     return "Vec2";
        case MGType::Vec3:     return "Vec3";
        case MGType::Vec4:     return "Vec4";
        case MGType::Texture:  return "Texture";
        case MGType::Bool:     return "Bool";
        case MGType::String:   return "String";
        case MGType::Material: return "Material";
    }
    return "Float";
}

bool mgTypeFromName(const char* name, MGType& out) {
    if (!name) return false;
    for (int i = 0; i <= static_cast<int>(MGType::Material); ++i) {
        const MGType t = static_cast<MGType>(i);
        if (std::strcmp(name, mgTypeName(t)) == 0) {
            out = t;
            return true;
        }
    }
    return false;
}

const char* slotName(MGSlot s) {
    const unsigned i = static_cast<unsigned>(s);
    if (i >= kMaterialSlotCount) return "";
    return kSlotDescs[i].name;
}
bool slotFromName(const char* name, MGSlot& out) {
    if (!name) return false;
    for (unsigned i = 0; i < kMaterialSlotCount; ++i) {
        if (std::strcmp(name, kSlotDescs[i].name) == 0) {
            out = static_cast<MGSlot>(i);
            return true;
        }
    }
    return false;
}
MGType slotType(MGSlot s) {
    const unsigned i = static_cast<unsigned>(s);
    MGType t = MGType::Float;
    if (i < kMaterialSlotCount) mgTypeFromName(kSlotDescs[i].type, t);
    return t;
}
const char* slotLabel(MGSlot s) {
    const unsigned i = static_cast<unsigned>(s);
    if (i >= kMaterialSlotCount) return "";
    return kSlotDescs[i].label;
}

MGValue MGValue::scalar(float v) {
    MGValue r;
    r.type = MGType::Float;
    r.f[0] = v;
    return r;
}
MGValue MGValue::vec3(const glm::vec3& v) {
    MGValue r;
    r.type = MGType::Vec3;
    r.f[0] = v.x; r.f[1] = v.y; r.f[2] = v.z;
    return r;
}
MGValue MGValue::vec4(const glm::vec4& v) {
    MGValue r;
    r.type = MGType::Vec4;
    r.f[0] = v.x; r.f[1] = v.y; r.f[2] = v.z; r.f[3] = v.w;
    return r;
}
MGValue MGValue::text(const std::string& v) {
    MGValue r;
    r.type = MGType::String;
    r.s = v;
    return r;
}
MGValue MGValue::boolean(bool v) {
    MGValue r;
    r.type = MGType::Bool;
    r.b = v;
    return r;
}

const MGNodeDesc& nodeDesc(std::size_t index) { return nodeDescs()[index]; }
std::size_t nodeDescCount() { return nodeDescs().size(); }
const MGNodeDesc* findNodeDesc(const std::string& key) {
    for (const MGNodeDesc& d : nodeDescs())
        if (key == d.key) return &d;
    return nullptr;
}
const MGNodeDesc& outputNodeDesc() {
    static const MGNodeDesc* kOut = findNodeDesc("Output");
    return *kOut;
}

bool MGValidation::has(const char* code) const {
    for (const MGIssue& i : issues)
        if (i.code == code) return true;
    return false;
}

MGValidation validateGraph(const MaterialGraph& g) {
    MGValidation v;
    auto add = [&](const char* code, const std::string& detail) {
        v.ok = false;
        v.issues.push_back(MGIssue{code, detail});
    };

    if (g.version != kMaterialGraphVersion)
        add("bad_version", "version=" + std::to_string(g.version));
    if (g.generator == 0 || g.generator > kGeneratorVersion)
        add("bad_generator", "generator=" + std::to_string(g.generator));
    if (g.nodes.size() > kMaxNodes)
        add("too_many_nodes", "nodes=" + std::to_string(g.nodes.size()));

    std::map<std::uint32_t, const MGNode*> byId;
    std::uint32_t outputId = 0;
    int outputCount = 0;
    int textureNodes = 0;
    for (const MGNode& n : g.nodes) {
        if (n.id == 0) add("zero_id", n.type);
        if (byId.count(n.id)) add("duplicate_id", std::to_string(n.id));
        const MGNodeDesc* d = findNodeDesc(n.type);
        if (!d) {
            add("unknown_node", n.type);
            byId[n.id] = &n;
            continue;
        }
        if (d->stage == MGStage::Vertex)
            add("vertex_stage", n.type);
        if (n.type == "TextureSample") ++textureNodes;
        if (n.type == "Output") { outputId = n.id; ++outputCount; }
        byId[n.id] = &n;
    }
    if (textureNodes > static_cast<int>(kMaxTextureNodes))
        add("too_many_textures", std::to_string(textureNodes));
    if (outputCount != 1)
        add("output_count", "outputs=" + std::to_string(outputCount));

    // 边：端点存在、端口在范围内、类型兼容、每个输入端口最多一条边。
    std::set<std::pair<std::uint32_t, std::uint32_t>> occupied;
    for (const MGEdge& e : g.edges) {
        const auto fi = byId.find(e.fromNode);
        const auto ti = byId.find(e.toNode);
        if (fi == byId.end() || ti == byId.end()) {
            add("unknown_node", "edge " + std::to_string(e.fromNode) + "->" +
                                    std::to_string(e.toNode));
            continue;
        }
        const MGNodeDesc* fd = findNodeDesc(fi->second->type);
        const MGNodeDesc* td = findNodeDesc(ti->second->type);
        if (!fd || !td) { add("unknown_node", "edge endpoint type"); continue; }
        if (e.fromPort >= fd->outputs.size() || e.toPort >= td->inputs.size()) {
            add("port_out_of_range", std::to_string(e.toPort));
            continue;
        }
        if (!occupied.insert({e.toNode, e.toPort}).second)
            add("port_conflict", std::to_string(e.toNode) + ":" +
                                     std::to_string(e.toPort));
        const MGType a = fd->outputs[e.fromPort].type;
        const MGType b = td->inputs[e.toPort].type;
        if (!mgTypeCompatible(a, b))
            add("type_mismatch", std::string(mgTypeName(a)) + " -> " +
                                     mgTypeName(b));
    }

    // 每个必填输入恰有一条边（Output 的 13 个槽全部是必填）。
    for (const auto& kv : byId) {
        const MGNodeDesc* d = findNodeDesc(kv.second->type);
        if (!d) continue;
        for (std::size_t p = 0; p < d->inputs.size(); ++p) {
            if (d->inputs[p].optional) continue;
            if (!occupied.count({kv.first, static_cast<std::uint32_t>(p)}))
                add("missing_input", std::string(d->key) + "." +
                                         d->inputs[p].name);
        }
    }

    // 输出槽：不许自定义、每个槽恰好一条边、且该边必须真的存在。
    std::set<unsigned> slots;
    for (const MGOutputBinding& o : g.outputs) {
        const unsigned s = static_cast<unsigned>(o.slot);
        if (s >= kMaterialSlotCount) { add("unknown_slot", std::to_string(s)); continue; }
        if (!slots.insert(s).second)
            add("duplicate_slot", slotName(o.slot));
        bool found = false;
        for (const MGEdge& e : g.edges) {
            if (e.fromNode == o.source.fromNode &&
                e.fromPort == o.source.fromPort &&
                e.toNode == o.source.toNode &&
                e.toPort == o.source.toPort) { found = true; break; }
        }
        if (!found) add("unbound_output", slotName(o.slot));
        if (o.source.toNode != outputId || o.source.toPort != s)
            add("slot_port_mismatch", slotName(o.slot));
    }
    if (slots.size() != kMaterialSlotCount)
        add("missing_output_slot", "bound=" + std::to_string(slots.size()));

    // 无环：Kahn 拓扑排序，节点数对不上就是有环。
    std::map<std::uint32_t, int> indeg;
    std::map<std::uint32_t, std::vector<std::uint32_t>> adj;
    for (const auto& kv : byId) indeg[kv.first] = 0;
    for (const MGEdge& e : g.edges) {
        if (byId.count(e.fromNode) && byId.count(e.toNode)) {
            adj[e.fromNode].push_back(e.toNode);
            ++indeg[e.toNode];
        }
    }
    std::vector<std::uint32_t> q;
    for (const auto& kv : indeg) if (kv.second == 0) q.push_back(kv.first);
    std::size_t visited = 0;
    while (!q.empty()) {
        const std::uint32_t u = q.back();
        q.pop_back();
        ++visited;
        for (const std::uint32_t w : adj[u])
            if (--indeg[w] == 0) q.push_back(w);
    }
    if (visited != byId.size()) add("cycle", "visited=" +
                                              std::to_string(visited));
    return v;
}

std::string canonicalJson(const MaterialGraph& g) {
    return graphJsonImpl(g, false);
}
std::string graphToJson(const MaterialGraph& g) {
    return graphJsonImpl(g, true);
}

std::uint64_t graphDigest(const MaterialGraph& g) {
    const std::string s = canonicalJson(g);
    std::uint64_t h = 14695981039346656037ULL;   // FNV-1a 64 offset basis
    for (unsigned char c : s) {
        h ^= static_cast<std::uint64_t>(c);
        h *= 1099511628211ULL;
    }
    return h;
}
std::string graphDigestHex(const MaterialGraph& g) {
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%016llx",
                  static_cast<unsigned long long>(graphDigest(g)));
    return std::string(buf);
}

int graphCost(const MaterialGraph& g) {
    int total = 0;
    for (const MGNode& n : g.nodes) {
        if (const MGNodeDesc* d = findNodeDesc(n.type)) total += d->cost;
    }
    return total;
}

bool graphFromJson(const std::string& text, MaterialGraph& out) {
    const json j = json::parse(text, nullptr, false);
    if (j.is_discarded() || !j.is_object()) return false;
    MaterialGraph g;
    g.version   = static_cast<std::uint32_t>(j.value("version", 1));
    g.generator = static_cast<std::uint32_t>(j.value("generator", 1));
    g.id        = js(j, "id");
    g.parent    = js(j, "parent");
    g.meta      = js(j, "meta");

    if (j.contains("nodes") && j["nodes"].is_array()) {
        for (const json& jn : j["nodes"]) {
            MGNode n;
            n.id       = static_cast<std::uint32_t>(jn.value("id", 0));
            n.type     = js(jn, "type");
            n.comment  = js(jn, "comment");
            n.collapsed = jboolVal(jn, "collapsed", false);
            if (jn.contains("pos") && jn["pos"].is_array()) {
                n.pos.x = jf(jn["pos"], 0);
                n.pos.y = jf(jn["pos"], 1);
            }
            if (jn.contains("params") && jn["params"].is_array()) {
                for (const json& jv : jn["params"]) {
                    MGValue v;
                    v.type = static_cast<MGType>(jv.value("t", 0));
                    if (jv.contains("f") && jv["f"].is_array())
                        for (int i = 0; i < 4; ++i) v.f[i] = jf(jv["f"], i);
                    v.s = js(jv, "s");
                    v.b = jboolVal(jv, "b", false);
                    n.params.push_back(std::move(v));
                }
            }
            g.nodes.push_back(std::move(n));
        }
    }
    const auto readEdge = [](const json& je) -> MGEdge {
        MGEdge e;
        if (je.contains("from") && je["from"].is_array()) {
            e.fromNode = static_cast<std::uint32_t>(jf(je["from"], 0));
            e.fromPort = static_cast<std::uint32_t>(jf(je["from"], 1));
        }
        if (je.contains("to") && je["to"].is_array()) {
            e.toNode = static_cast<std::uint32_t>(jf(je["to"], 0));
            e.toPort = static_cast<std::uint32_t>(jf(je["to"], 1));
        }
        return e;
    };
    if (j.contains("edges") && j["edges"].is_array())
        for (const json& je : j["edges"]) g.edges.push_back(readEdge(je));
    if (j.contains("outputs") && j["outputs"].is_array()) {
        for (const json& jo : j["outputs"]) {
            MGOutputBinding o;
            MGSlot s = MGSlot_BaseColor;
            if (!slotFromName(js(jo, "slot").c_str(), s)) return false;
            o.slot = s;
            o.source = readEdge(jo);
            g.outputs.push_back(o);
        }
    }
    out = std::move(g);
    return true;
}

bool migrateGraphJson(std::string& text, std::uint32_t fromVersion) {
    if (fromVersion == kMaterialGraphVersion) return true;   // v1 恒等
    if (fromVersion != 0) return false;                      // 未来版本不认
    json j = json::parse(text, nullptr, false);
    if (j.is_discarded() || !j.is_object()) return false;
    j["version"]   = kMaterialGraphVersion;
    j["generator"] = kGeneratorVersion;
    if (!j.contains("id")) j["id"] = "";
    if (!j.contains("parent")) j["parent"] = "";
    text = j.dump();
    return true;
}

// ------------------------------------------------------------
// .vmat ↔ ParamsView
// ------------------------------------------------------------
bool paramsFromVmatJson(const std::string& text, MaterialParamsView& out) {
    const json j = json::parse(text, nullptr, false);
    if (j.is_discarded() || !j.is_object()) return false;
    if (js(j, "type") != "material") return false;

    MaterialParamsView p;
    if (j.contains("baseColor") && j["baseColor"].is_array() &&
        j["baseColor"].size() >= 4) {
        p.baseColor = glm::vec4(jf(j["baseColor"], 0, 1.0f),
                                jf(j["baseColor"], 1, 1.0f),
                                jf(j["baseColor"], 2, 1.0f),
                                jf(j["baseColor"], 3, 1.0f));
    }
    if (!j.contains("metallic") || !j["metallic"].is_number()) return false;
    if (!j.contains("roughness") || !j["roughness"].is_number()) return false;
    p.metallic    = jnum(j, "metallic", 0.0f);
    p.roughness   = jnum(j, "roughness", 0.5f);
    p.normalScale = jnum(j, "normalScale", 1.0f);
    p.ao          = jnum(j, "ao", 1.0f);
    if (j.contains("emissive") && j["emissive"].is_array())
        p.emissive = glm::vec3(jf(j["emissive"], 0), jf(j["emissive"], 1),
                               jf(j["emissive"], 2));
    p.alphaCutoff   = jnum(j, "alphaCutoff", 0.5f);
    p.alphaMode     = js(j, "alphaMode", "opaque");
    p.shadingModel  = js(j, "shadingModel", "default");
    p.doubleSided   = jboolVal(j, "doubleSided", false);

    const auto slotPath = [&](const char* key) -> std::string {
        if (!j.contains(key) || !j[key].is_object()) return std::string();
        return js(j[key], "path");
    };
    p.albedo = slotPath("albedo");
    p.normal = slotPath("normal");
    p.orm    = slotPath("orm");
    out = p;
    return true;
}

std::string paramsToCanonicalJson(const MaterialParamsView& p) {
    std::string o = "{\"baseColor\":[";
    o += fmtFloat(p.baseColor.x) + "," + fmtFloat(p.baseColor.y) + "," +
         fmtFloat(p.baseColor.z) + "," + fmtFloat(p.baseColor.w) + "]";
    o += ",\"metallic\":" + fmtFloat(p.metallic);
    o += ",\"roughness\":" + fmtFloat(p.roughness);
    o += ",\"normalScale\":" + fmtFloat(p.normalScale);
    o += ",\"ao\":" + fmtFloat(p.ao);
    o += ",\"emissive\":[" + fmtFloat(p.emissive.x) + "," +
         fmtFloat(p.emissive.y) + "," + fmtFloat(p.emissive.z) + "]";
    o += ",\"alphaCutoff\":" + fmtFloat(p.alphaCutoff);
    o += ",\"alphaMode\":" + jstr(p.alphaMode);
    o += ",\"shadingModel\":" + jstr(p.shadingModel);
    o += ",\"doubleSided\":";
    o += (p.doubleSided ? "1" : "0");
    o += ",\"albedo\":" + jstr(p.albedo);
    o += ",\"normal\":" + jstr(p.normal);
    o += ",\"orm\":" + jstr(p.orm);
    o += "}";
    return o;
}

// ------------------------------------------------------------
// ParamsView ↔ 等价图
// ------------------------------------------------------------
MaterialGraph graphFromParams(const MaterialParamsView& p,
                              const std::string& id) {
    constexpr std::uint32_t kOutputId = kMaterialSlotCount + 1;  // 14
    MaterialGraph g;
    g.id = id;
    g.version = kMaterialGraphVersion;
    g.generator = kGeneratorVersion;
    g.meta = "generated from .vmat (P0 read-only)";

    for (std::uint32_t i = 0; i < kMaterialSlotCount; ++i) {
        const MGSlot s = static_cast<MGSlot>(i);
        MGNode n;
        n.id = i + 1;
        n.pos = glm::vec2(0.0f, static_cast<float>(i) * 88.0f);
        switch (s) {
            case MGSlot_BaseColor:
                n.type = "ConstColor"; n.params.push_back(MGValue::vec4(p.baseColor));
                break;
            case MGSlot_Metallic:
                n.type = "ConstScalar"; n.params.push_back(MGValue::scalar(p.metallic));
                break;
            case MGSlot_Roughness:
                n.type = "ConstScalar"; n.params.push_back(MGValue::scalar(p.roughness));
                break;
            case MGSlot_NormalScale:
                n.type = "ConstScalar"; n.params.push_back(MGValue::scalar(p.normalScale));
                break;
            case MGSlot_Ao:
                n.type = "ConstScalar"; n.params.push_back(MGValue::scalar(p.ao));
                break;
            case MGSlot_Emissive:
                n.type = "ConstVec3"; n.params.push_back(MGValue::vec3(p.emissive));
                break;
            case MGSlot_AlphaCutoff:
                n.type = "ConstScalar"; n.params.push_back(MGValue::scalar(p.alphaCutoff));
                break;
            case MGSlot_AlphaMode:
                n.type = "ConstString"; n.params.push_back(MGValue::text(p.alphaMode));
                break;
            case MGSlot_ShadingModel:
                n.type = "ConstString"; n.params.push_back(MGValue::text(p.shadingModel));
                break;
            case MGSlot_DoubleSided:
                n.type = "ConstBool"; n.params.push_back(MGValue::boolean(p.doubleSided));
                break;
            case MGSlot_Albedo:
                n.type = "ConstString"; n.params.push_back(MGValue::text(p.albedo));
                break;
            case MGSlot_Normal:
                n.type = "ConstString"; n.params.push_back(MGValue::text(p.normal));
                break;
            case MGSlot_Orm:
                n.type = "ConstString"; n.params.push_back(MGValue::text(p.orm));
                break;
            default:
                break;
        }
        MGEdge e;
        e.fromNode = n.id; e.fromPort = 0;
        e.toNode = kOutputId; e.toPort = i;
        g.nodes.push_back(std::move(n));
        g.edges.push_back(e);
        g.outputs.push_back(MGOutputBinding{s, e});
    }

    MGNode out;
    out.id = kOutputId;
    out.type = "Output";
    out.pos = glm::vec2(320.0f, 0.0f);
    g.nodes.push_back(std::move(out));
    return g;
}

bool paramsFromGraph(const MaterialGraph& g, MaterialParamsView& out) {
    std::uint32_t outputId = 0;
    for (const MGNode& n : g.nodes)
        if (n.type == "Output") { outputId = n.id; break; }
    if (outputId == 0) return false;

    std::map<std::uint32_t, const MGNode*> byId;
    for (const MGNode& n : g.nodes) byId[n.id] = &n;

    MaterialParamsView p;
    for (std::uint32_t i = 0; i < kMaterialSlotCount; ++i) {
        const MGEdge* e = nullptr;
        for (const MGEdge& cand : g.edges)
            if (cand.toNode == outputId && cand.toPort == i) { e = &cand; break; }
        if (!e) return false;
        const auto it = byId.find(e->fromNode);
        if (it == byId.end()) return false;
        const MGNode& n = *it->second;
        if (n.params.size() != 1) return false;
        const MGValue& v = n.params[0];
        const MGSlot s = static_cast<MGSlot>(i);
        switch (s) {
            case MGSlot_BaseColor:
                if (n.type != "ConstColor") return false;
                p.baseColor = glm::vec4(v.f[0], v.f[1], v.f[2], v.f[3]);
                break;
            case MGSlot_Emissive:
                if (n.type != "ConstVec3") return false;
                p.emissive = glm::vec3(v.f[0], v.f[1], v.f[2]);
                break;
            case MGSlot_Metallic:
            case MGSlot_Roughness:
            case MGSlot_NormalScale:
            case MGSlot_Ao:
            case MGSlot_AlphaCutoff: {
                if (n.type != "ConstScalar") return false;
                float* dst = nullptr;
                switch (s) {
                    case MGSlot_Metallic:    dst = &p.metallic; break;
                    case MGSlot_Roughness:   dst = &p.roughness; break;
                    case MGSlot_NormalScale: dst = &p.normalScale; break;
                    case MGSlot_Ao:          dst = &p.ao; break;
                    default:                 dst = &p.alphaCutoff; break;
                }
                *dst = v.f[0];
                break;
            }
            case MGSlot_AlphaMode:
            case MGSlot_ShadingModel:
            case MGSlot_Albedo:
            case MGSlot_Normal:
            case MGSlot_Orm: {
                if (n.type != "ConstString") return false;
                std::string* dst = nullptr;
                switch (s) {
                    case MGSlot_AlphaMode:    dst = &p.alphaMode; break;
                    case MGSlot_ShadingModel: dst = &p.shadingModel; break;
                    case MGSlot_Albedo:       dst = &p.albedo; break;
                    case MGSlot_Normal:       dst = &p.normal; break;
                    default:                  dst = &p.orm; break;
                }
                *dst = v.s;
                break;
            }
            case MGSlot_DoubleSided:
                if (n.type != "ConstBool") return false;
                p.doubleSided = v.b;
                break;
            default:
                return false;
        }
    }
    out = p;
    return true;
}

}  // namespace materialgraph
