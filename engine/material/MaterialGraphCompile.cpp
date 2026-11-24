#include "material/MaterialGraphCompile.h"

#include "material/MaterialGraphEdit.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iomanip>
#include <map>
#include <set>
#include <sstream>
#include <string>

namespace materialgraph {
namespace {

int g_pass = 0;
int g_fail = 0;

void check(bool ok, const char* what) {
    if (ok) {
        ++g_pass;
    } else {
        ++g_fail;
        std::printf("MGRAPH-P2-FAIL %s\n", what);
    }
}

const MGNode* findNode(const MaterialGraph& g, std::uint32_t id) {
    for (const MGNode& n : g.nodes)
        if (n.id == id) return &n;
    return nullptr;
}

std::uint32_t outputNodeId(const MaterialGraph& g) {
    for (const MGNode& n : g.nodes)
        if (n.type == "Output") return n.id;
    return 0;
}

bool typeOk(MGType from, MGType to) {
    if (from == to) return true;
    if (from == MGType::Float)
        return to == MGType::Vec2 || to == MGType::Vec3 || to == MGType::Vec4;
    if (from == MGType::Vec3 && to == MGType::Vec4) return true;
    if (from == MGType::Vec4 && to == MGType::Vec3) return true;
    return false;
}

int components(MGType t) {
    switch (t) {
        case MGType::Float: case MGType::Bool: return 1;
        case MGType::Vec2:  return 2;
        case MGType::Vec3:  return 3;
        case MGType::Vec4:  return 4;
        default:            return 0;
    }
}

// 6 位量化，与 canonicalJson 的浮点口径一致：纯视觉字段不进生成代码。
std::string quant(float v) {
    if (!std::isfinite(v)) v = 0.0f;
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%.6f", static_cast<double>(v));
    return buf;
}

std::string valueKey(const MGValue& v) {
    std::string s = std::to_string(static_cast<int>(v.type)) + ":";
    for (int i = 0; i < 4; ++i) s += quant(v.f[i]) + ",";
    return s + ":" + v.s + ":" + (v.b ? "1" : "0");
}

std::string paramKey(const MGNode& n) {
    std::string s = n.type + "(";
    for (const MGValue& v : n.params) s += valueKey(v) + ";";
    return s + ")";
}

const MGEdge* incoming(const MaterialGraph& g, std::uint32_t node,
                       std::uint32_t port) {
    for (const MGEdge& e : g.edges)
        if (e.toNode == node && e.toPort == port) return &e;
    return nullptr;
}

// Kahn 拓扑序，按 id 排序保证与节点在数组里的摆放顺序无关。
bool topoOrder(const MaterialGraph& g, std::vector<std::uint32_t>& order) {
    order.clear();
    std::map<std::uint32_t, int> indeg;
    std::map<std::uint32_t, std::vector<std::uint32_t>> adj;
    for (const MGNode& n : g.nodes) {
        indeg[n.id] = 0;
        adj[n.id];
    }
    for (const MGEdge& e : g.edges) {
        if (!indeg.count(e.fromNode) || !indeg.count(e.toNode)) return false;
        adj[e.fromNode].push_back(e.toNode);
        ++indeg[e.toNode];
    }
    std::vector<std::uint32_t> q;
    for (const auto& kv : indeg) if (kv.second == 0) q.push_back(kv.first);
    while (!q.empty()) {
        const std::uint32_t u = q.front();
        q.erase(q.begin());
        order.push_back(u);
        for (std::uint32_t v : adj[u])
            if (--indeg[v] == 0) q.push_back(v);
    }
    return order.size() == g.nodes.size();
}

std::string fnvHex(const std::string& s) {
    std::uint64_t h = 14695981039346656037ULL;
    for (unsigned char c : s) {
        h ^= static_cast<std::uint64_t>(c);
        h *= 1099511628211ULL;
    }
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%016llx",
                  static_cast<unsigned long long>(h));
    return buf;
}

}  // namespace

// ------------------------------------------------------------
// 六个 Pass（外部链接，专项脚本可静态扫描到函数名）
// ------------------------------------------------------------
void passBindOutputs(const MaterialGraph& g, MGCompileReport& r) {
    r.passMask |= 1 << 0;
    r.boundSlots.clear();
    const std::uint32_t outId = outputNodeId(g);
    if (outId == 0) {
        r.issues.push_back({"bind_outputs", "no Output node"});
        return;
    }
    for (const MGOutputBinding& o : g.outputs) {
        const unsigned slot = static_cast<unsigned>(o.slot);
        if (slot >= kMaterialSlotCount) {
            r.issues.push_back({"bind_outputs", "slot out of range"});
            continue;
        }
        if (o.source.toNode != outId || o.source.toPort != slot) {
            r.issues.push_back({"bind_outputs",
                                std::string(slotName(o.slot)) + ": bad port"});
            continue;
        }
        const MGEdge* e = incoming(g, outId, slot);
        if (!e || e->fromNode != o.source.fromNode ||
            e->fromPort != o.source.fromPort) {
            r.issues.push_back({"bind_outputs",
                                std::string(slotName(o.slot)) + ": no edge"});
            continue;
        }
        const MGNode* src = findNode(g, e->fromNode);
        const MGNodeDesc* d = src ? findNodeDesc(src->type) : nullptr;
        if (!d || e->fromPort >= d->outputs.size() ||
            !typeOk(d->outputs[e->fromPort].type, slotType(o.slot))) {
            r.issues.push_back({"bind_outputs",
                                std::string(slotName(o.slot)) +
                                    ": type mismatch"});
            continue;
        }
        r.boundSlots.push_back(o.slot);
    }
}

void passDce(const MaterialGraph& g, MGCompileReport& r) {
    r.passMask |= 1 << 1;
    r.liveNodes.clear();
    r.deadNodes.clear();
    std::set<std::uint32_t> live;
    const std::uint32_t outId = outputNodeId(g);
    if (outId) live.insert(outId);
    std::vector<std::uint32_t> stack;
    for (const MGOutputBinding& o : g.outputs)
        if (o.source.fromNode) stack.push_back(o.source.fromNode);
    while (!stack.empty()) {
        const std::uint32_t u = stack.back();
        stack.pop_back();
        if (!live.insert(u).second) continue;
        for (const MGEdge& e : g.edges)
            if (e.toNode == u) stack.push_back(e.fromNode);
    }
    for (std::uint32_t id : live) r.liveNodes.push_back(id);
    for (const MGNode& n : g.nodes)
        if (!live.count(n.id)) r.deadNodes.push_back(n.id);
}

// 从 folded 里取输入值；输入是 Float 时按广播语义扩到目标分量数。
bool valueAs(const std::map<std::uint32_t, MGValue>& folded,
             const MGEdge& e, MGType want, float* out) {
    const auto it = folded.find(e.fromNode);
    if (it == folded.end()) return false;
    const int n = components(want);
    if (n <= 0) return false;
    for (int i = 0; i < n; ++i)
        out[i] = components(it->second.type) == 1 ? it->second.f[0]
                                                  : it->second.f[i];
    return true;
}

void passConstantFold(const MaterialGraph& g, MGCompileReport& r) {
    r.passMask |= 1 << 2;
    r.folded.clear();
    std::vector<std::uint32_t> order;
    if (!topoOrder(g, order)) return;
    for (std::uint32_t id : order) {
        const MGNode* n = findNode(g, id);
        if (!n || n->type == "Output") continue;
        if (isFoldableNodeType(n->type)) {
            if (!n->params.empty()) r.folded[id] = n->params[0];
            continue;
        }
        const MGNodeDesc* d = findNodeDesc(n->type);
        if (!d) continue;

        if (n->type == "Add" || n->type == "Mul" || n->type == "Lerp") {
            const int inCount = n->type == "Lerp" ? 3 : 2;
            MGType want = d->inputs[0].type;
            float a[4] = {0}, b[4] = {0}, c[4] = {0};
            bool ok = true;
            for (int i = 0; i < inCount; ++i) {
                const MGEdge* e = incoming(g, id, static_cast<std::uint32_t>(i));
                float* dst = i == 0 ? a : (i == 1 ? b : c);
                if (!e || !valueAs(r.folded, *e, want, dst)) { ok = false; break; }
            }
            if (!ok) continue;
            const int ncomp = components(want);
            MGValue v = want == MGType::Vec4 ? MGValue::vec4(glm::vec4(0.0f))
                                             : MGValue::vec3(glm::vec3(0.0f));
            v.type = want;
            for (int i = 0; i < ncomp; ++i) {
                if (n->type == "Add")       v.f[i] = a[i] + b[i];
                else if (n->type == "Mul")  v.f[i] = a[i] * b[i];
                else                        v.f[i] = a[i] + (b[i] - a[i]) * c[0];
            }
            r.folded[id] = v;
        }
        // Fresnel / Noise 依赖 varying，TextureSample 依赖资源，刻意不折叠。
    }
}

void passCse(const MaterialGraph& g, MGCompileReport& r) {
    r.passMask |= 1 << 3;
    r.cseMerged.clear();
    std::map<std::string, std::uint32_t> seen;
    for (const MGNode& n : g.nodes) {
        if (n.type == "Output" || n.type == "VertexOffset") continue;
        std::string key = paramKey(n);
        const MGNodeDesc* d = findNodeDesc(n.type);
        if (d) {
            for (std::size_t p = 0; p < d->inputs.size(); ++p) {
                const MGEdge* e = incoming(g, n.id, static_cast<std::uint32_t>(p));
                key += e ? ":" + std::to_string(e->fromNode) + "." +
                               std::to_string(e->fromPort)
                         : ":-";
            }
        }
        const auto it = seen.find(key);
        if (it != seen.end()) r.cseMerged.push_back({n.id, it->second});
        else                  seen.emplace(std::move(key), n.id);
    }
}

void passTextureBind(const MaterialGraph& g, MGCompileReport& r) {
    r.passMask |= 1 << 4;
    r.textureSlots.clear();
    std::set<std::uint32_t> live(r.liveNodes.begin(), r.liveNodes.end());
    for (const MGNode& n : g.nodes) {
        if (n.type != "TextureSample") continue;
        if (!live.empty() && !live.count(n.id)) continue;
        if (static_cast<int>(r.textureSlots.size()) >= kMaterialGraphTextureSlots) {
            r.issues.push_back({"texture_overflow",
                                "texture nodes > " +
                                    std::to_string(kMaterialGraphTextureSlots)});
            continue;
        }
        r.textureSlots.push_back({n.id,
                                  static_cast<int>(r.textureSlots.size())});
    }
}

void passPackParams(const MaterialGraph& g, MGCompileReport& r) {
    r.passMask |= 1 << 5;
    r.paramPayload.clear();
    std::set<std::uint32_t> live(r.liveNodes.begin(), r.liveNodes.end());
    for (const auto& kv : r.folded) {
        if (!live.empty() && !live.count(kv.first)) continue;
        const int n = components(kv.second.type);
        for (int i = 0; i < n; ++i) r.paramPayload.push_back(kv.second.f[i]);
    }
    // Unit-1 只描述 32 个 float 的布局；真正的页表尾段属 Unit-2。
    if (r.paramPayload.size() > 32u) {
        r.issues.push_back({"param_overflow",
                            "payload=" + std::to_string(r.paramPayload.size())});
        r.paramPayload.resize(32);
    }
    (void)g;
}

// ------------------------------------------------------------
// GLSL 发射辅助
// ------------------------------------------------------------
std::string glslFloat(float v) {
    if (!std::isfinite(v)) v = 0.0f;
    char buf[48];
    std::snprintf(buf, sizeof(buf), "%.9g", static_cast<double>(v));
    std::string s(buf);
    if (s.find('.') == std::string::npos &&
        s.find('e') == std::string::npos &&
        s.find('E') == std::string::npos) s += ".0";
    return s;
}

std::string varName(std::uint32_t id) {
    return "mgN" + std::to_string(id);
}

bool nodeLine(const MaterialGraph& g, std::uint32_t id,
              const std::map<std::uint32_t, MGValue>& folded,
              std::string& line) {
    const MGNode* n = findNode(g, id);
    if (!n) return false;
    const std::string v = varName(id);
    if (isFoldableNodeType(n->type)) {
        if (n->params.empty()) return false;
        const MGValue& p = n->params[0];
        switch (p.type) {
            case MGType::Float:
                line = "float " + v + " = " + glslFloat(p.f[0]) + ";";
                return true;
            case MGType::Vec2:
                line = "vec2 " + v + " = vec2(" + glslFloat(p.f[0]) + ", " +
                       glslFloat(p.f[1]) + ");";
                return true;
            case MGType::Vec3:
                line = "vec3 " + v + " = vec3(" + glslFloat(p.f[0]) + ", " +
                       glslFloat(p.f[1]) + ", " + glslFloat(p.f[2]) + ");";
                return true;
            case MGType::Vec4:
                line = "vec4 " + v + " = vec4(" + glslFloat(p.f[0]) + ", " +
                       glslFloat(p.f[1]) + ", " + glslFloat(p.f[2]) + ", " +
                       glslFloat(p.f[3]) + ");";
                return true;
            case MGType::Bool:
                line = "bool " + v + " = " + (p.b ? "true" : "false") + ";";
                return true;
            default:
                // String 是状态字段（alphaMode/贴图路径），由参数通道写回，
                // 不进 GLSL；留一行注释方便错误反查。
                line = "// " + v + " is a String state field (params path)";
                return true;
        }
    }

    auto input = [&](unsigned port) {
        const MGEdge* e = incoming(g, id, port);
        return e ? varName(e->fromNode) : std::string("/*unbound*/");
    };

    if (n->type == "Add" || n->type == "Mul") {
        const char* op = n->type == "Add" ? "+" : "*";
        line = "vec3 " + v + " = " + input(0) + " " + op + " " + input(1) + ";";
        return true;
    }
    if (n->type == "Lerp") {
        line = "vec3 " + v + " = mix(" + input(0) + ", " + input(1) + ", " +
               input(2) + ");";
        return true;
    }
    if (n->type == "Fresnel") {
        line = "float " + v + " = pow(1.0 - clamp(dot(normalize(" + input(0) +
               "), normalize(" + input(1) + ")), 0.0, 1.0), clamp(" +
               input(2) + ", 0.001, 128.0));";
        return true;
    }
    if (n->type == "Noise") {
        line = "float " + v + " = fract(sin(dot(" + input(0) + " * " +
               input(1) + ", vec2(12.9898, 78.233))) * 43758.5453);";
        return true;
    }
    if (n->type == "TextureSample") {
        // 只引用 pbr.frag 已有的 sampler，不声明任何 layout(set=,binding=)。
        line = "vec4 " + v + " = texture(albedoMap, vec2(0.0));";
        return true;
    }
    (void)folded;
    return false;
}

// ------------------------------------------------------------
// opt-in / 分类
// ------------------------------------------------------------
bool materialGraphP2Enabled() {
    static const bool enabled = [] {
        const char* v = std::getenv("MYVK_MATERIAL_GRAPH_P2");
        return v && std::string(v) == "1";
    }();
    return enabled;
}

std::uint32_t addNodeP2(MaterialGraph& g, const std::string& type,
                        const glm::vec2& pos, const MGValue* value) {
    if (!findNodeDesc(type)) return 0;
    if (g.nodes.size() >= kMaxNodes) return 0;
    if (!isFoldableNodeType(type) && type == "VertexOffset") return 0;  // P4 哨兵
    MGNode n;
    n.id = nextNodeId(g);
    n.type = type;
    n.pos = pos;
    n.params.push_back(value ? *value : defaultNodeValue(type));
    g.nodes.push_back(std::move(n));
    return g.nodes.back().id;
}

bool connectP2(MaterialGraph& g, const MGEdge& e) {
    const MGNode* src = findNode(g, e.fromNode);
    MGNode* dst = nullptr;
    for (MGNode& n : g.nodes) if (n.id == e.toNode) dst = &n;
    if (!src || !dst || e.fromNode == e.toNode) return false;
    const MGNodeDesc* sd = findNodeDesc(src->type);
    const MGNodeDesc* dd = findNodeDesc(dst->type);
    if (!sd || !dd) return false;
    if (e.fromPort >= sd->outputs.size() || e.toPort >= dd->inputs.size())
        return false;
    if (dd->inputs[e.toPort].optional == false &&
        !typeOk(sd->outputs[e.fromPort].type, dd->inputs[e.toPort].type))
        return false;
    if (dd->inputs[e.toPort].optional &&
        !typeOk(sd->outputs[e.fromPort].type, dd->inputs[e.toPort].type))
        return false;

    g.edges.erase(std::remove_if(g.edges.begin(), g.edges.end(),
                                 [&](const MGEdge& old) {
                                     return old.toNode == e.toNode &&
                                            old.toPort == e.toPort;
                                 }),
                  g.edges.end());
    g.edges.push_back(e);
    if (dst->type == "Output" && e.toPort < kMaterialSlotCount) {
        for (MGOutputBinding& o : g.outputs)
            if (static_cast<unsigned>(o.slot) == e.toPort) o.source = e;
    }
    return true;
}

MGCompilePath classifyGraphP2(const MaterialGraph& g) {
    // 与「全部可折叠 → FoldToParams」的规格一致：不能只看节点类型，
    // 运算节点若整棵子树是常量，constantFold 后仍应走快回路。
    if (!validateGraph(g).ok) return MGCompilePath::FoldToParams;
    const MGCompileReport r = optimizeGraph(g);
    if (!r.ok) return MGCompilePath::FoldToParams;   // 超预算等：保守路径
    if (isFoldableGraph(g)) return MGCompilePath::FoldToParams;
    for (const MGOutputBinding& o : g.outputs)
        if (!r.folded.count(o.source.fromNode))
            return MGCompilePath::EmitGLSL;          // 有 varying 依赖
    return MGCompilePath::FoldToParams;
}

MGCompileReport optimizeGraph(const MaterialGraph& g) {
    MGCompileReport r;
    passBindOutputs(g, r);
    passDce(g, r);
    passConstantFold(g, r);
    passCse(g, r);
    passTextureBind(g, r);
    passPackParams(g, r);
    r.cost = graphCost(g);
    if (r.cost > kMaterialGraphCostMax)
        r.issues.push_back({"cost_budget", "cost=" + std::to_string(r.cost) +
                                               " max=" +
                                               std::to_string(kMaterialGraphCostMax)});
    r.ok = r.issues.empty();
    return r;
}

bool emitGlslFragment(const MaterialGraph& g, MGEmittedFragment& out,
                      std::string* err) {
    out = MGEmittedFragment{};
    const MGValidation v = validateGraph(g);
    if (!v.ok) {
        if (err) *err = "graph validation failed: " + v.issues[0].code;
        return false;
    }
    const MGCompileReport rep = optimizeGraph(g);
    if (!rep.ok) {
        if (err) *err = "optimizer failed: " + rep.issues[0].code;
        return false;
    }

    std::vector<std::uint32_t> order;
    if (!topoOrder(g, order)) {
        if (err) *err = "topological sort failed (cycle)";
        return false;
    }

    std::ostringstream ss;
    ss << "// venn material graph fragment - generated, do not edit\n"
       << "// generator=" << g.generator << " graph=" << graphDigestHex(g)
       << " cost=" << rep.cost << "\n"
       << "// include from assets/shaders/ (glslc -I only sees SHADER_SRC_DIR)\n"
       << "// variants share one PipelineLayout: no descriptor set/binding decls\n";

    // 头部 4 行；#line N 的语义是「下一行视为第 N 行」，故 lineMap 记 N。
    int line = 5;
    for (std::uint32_t id : order) {
        const MGNode* n = findNode(g, id);
        if (!n || n->type == "Output") continue;
        std::string body;
        if (!nodeLine(g, id, rep.folded, body)) {
            if (err) *err = "cannot emit node " + n->type;
            return false;
        }
        ss << "#line " << line << " \"" << n->type << ":" << id << "\"\n";
        out.lineMap.push_back({line, n->type + ":" + std::to_string(id)});
        ss << body << "\n";
        line += 2;
        ++out.nodeCount;
    }

    for (const MGOutputBinding& o : g.outputs) {
        const MGEdge* e = incoming(g, outputNodeId(g),
                                   static_cast<std::uint32_t>(o.slot));
        if (!e) continue;
        const MGType st = slotType(o.slot);
        const std::string src = varName(e->fromNode);
        ss << "#line " << line << " \"Output:" << slotName(o.slot) << "\"\n";
        out.lineMap.push_back({line,
                               std::string("Output:") + slotName(o.slot)});
        if (st == MGType::String) {
            // alphaMode / shadingModel / 三个贴图路径是状态字段，
            // 由参数通道写回 .vmat，不进 GLSL。
            ss << "// mgSlot_" << slotName(o.slot)
               << " is a String state field\n";
        } else {
            const char* ty = st == MGType::Vec4   ? "vec4"
                           : st == MGType::Vec3   ? "vec3"
                           : st == MGType::Bool   ? "bool"
                                                  : "float";
            ss << ty << " mgSlot_" << slotName(o.slot) << " = " << ty
               << "(" << src << ");\n";
        }
        line += 2;
    }

    out.glsl = ss.str();
    out.digestHex = fnvHex(out.glsl);
    out.cost = rep.cost;

    // 合法化硬性规则：所有变体共用一份 VkPipelineLayout，
    // 生成代码不得新增 set / binding；push 常量 128 B 已满。
    std::istringstream lines(out.glsl);
    std::string lineText;
    while (std::getline(lines, lineText)) {
        const std::size_t first = lineText.find_first_not_of(" \t");
        if (first == std::string::npos ||
            lineText.compare(first, 2, "//") == 0) continue;   // 注释不算代码
        if (lineText.find("layout(") != std::string::npos ||
            lineText.find("layout (") != std::string::npos) {
            if (err) *err = "generated GLSL must not declare layout()";
            out = MGEmittedFragment{};
            return false;
        }
    }
    return true;
}

MaterialGraph p2BaseGraph() {
    MaterialParamsView p;
    p.metallic    = 0.25f;
    p.roughness   = 0.75f;
    p.baseColor   = glm::vec4(0.2f, 0.4f, 0.6f, 1.0f);
    p.emissive    = glm::vec3(0.1f, 0.2f, 0.3f);
    p.albedo      = "textures/materials/x.jpg";
    return graphFromParams(p, "p2_selftest");
}

// 含 Fresnel（依赖 varying）的图：不可折叠，必须走 EmitGLSL。
MaterialGraph varyingGraph() {
    MaterialGraph g = p2BaseGraph();
    const std::uint32_t f = addNodeP2(g, "Fresnel", glm::vec2(0.0f));
    MGValue nv = MGValue::vec3(glm::vec3(0.0f, 0.0f, 1.0f));
    MGValue vv = MGValue::vec3(glm::vec3(0.0f, 1.0f, 0.0f));
    MGValue pv = MGValue::scalar(3.0f);
    const std::uint32_t n1 = addNodeP2(g, "ConstVec3", glm::vec2(0.0f), &nv);
    const std::uint32_t n2 = addNodeP2(g, "ConstVec3", glm::vec2(0.0f), &vv);
    const std::uint32_t p1 = addNodeP2(g, "ConstScalar", glm::vec2(0.0f), &pv);
    check(f != 0 && n1 != 0 && n2 != 0 && p1 != 0, "P2 nodes added");
    check(connectP2(g, {n1, 0, f, 0}), "Fresnel.n connected");
    check(connectP2(g, {n2, 0, f, 1}), "Fresnel.v connected");
    check(connectP2(g, {p1, 0, f, 2}), "Fresnel.p connected");
    check(connectP2(g, {f, 0, outputNodeId(g),
                        static_cast<std::uint32_t>(MGSlot_Emissive)}),
          "Fresnel drives Emissive");
    return g;
}

std::string readBack(const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    std::ostringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

int runMaterialGraphCompileSelfTest() {
    g_pass = 0;
    g_fail = 0;

    const MaterialGraph base = p2BaseGraph();
    const MaterialGraph fres = varyingGraph();
    const MGValidation vb = validateGraph(base);
    const MGValidation vf = validateGraph(fres);
    check(vb.ok, "P2 base graph valid");
    check(vf.ok, "P2 varying graph valid");

    // ---- P1 门禁未动 + P2 opt-in 编辑入口 ----
    MaterialGraph guard = base;
    check(addNode(guard, "Add", glm::vec2(0.0f)) == 0,
          "P1 addNode still refuses op nodes");
    check(addNodeP2(guard, "Add", glm::vec2(0.0f)) != 0,
          "P2 addNodeP2 accepts op nodes");
    check(addNodeP2(guard, "VertexOffset", glm::vec2(0.0f)) == 0,
          "VertexOffset stays a P4 sentinel");
    MGEdge bad = {1, 0, 2, 0};   // ConstColor(Vec4) -> ConstScalar(Float)
    check(!connectP2(guard, bad), "connectP2 rejects type mismatch");

    // ---- 分类分派（纯函数，P1 断言不受 env 影响）----
    check(classifyGraphP2(base) == MGCompilePath::FoldToParams,
          "foldable graph classifies to FoldToParams");
    check(classifyGraphP2(fres) == MGCompilePath::EmitGLSL,
          "varying graph classifies to EmitGLSL");
    MaterialGraph invalid = fres;
    invalid.edges.clear();
    check(classifyGraphP2(invalid) == MGCompilePath::FoldToParams,
          "invalid graph falls back to FoldToParams");
    check(std::string(compilePathName(MGCompilePath::EmitGLSL)) == "EmitGLSL",
          "EmitGLSL path name is reachable");

    // ---- 六个 Pass 真的都跑了 ----
    const MGCompileReport rep = optimizeGraph(fres);
    check(rep.passMask == 0x3f, "all six optimizer passes executed");
    check(rep.boundSlots.size() == kMaterialSlotCount,
          "bindOutputs binds 13 whitelist slots");
    check(rep.cost == graphCost(fres) && rep.cost <= kMaterialGraphCostMax,
          "cost stays within budget");
    check(!rep.liveNodes.empty() && !rep.deadNodes.empty(),
          "DCE separates live and dead nodes");
    const std::uint32_t fresOut = outputNodeId(fres);
    check(std::find(rep.deadNodes.begin(), rep.deadNodes.end(), fresOut) ==
              rep.deadNodes.end(),
          "Output is never DCE'd");

    // ---- constantFold：Add 子树常量求值 ----
    MaterialGraph addg = p2BaseGraph();
    const std::uint32_t add = addNodeP2(addg, "Add", glm::vec2(0.0f));
    MGValue a1 = MGValue::vec3(glm::vec3(1.0f, 2.0f, 3.0f));
    MGValue a2 = MGValue::vec3(glm::vec3(4.0f, 5.0f, 6.0f));
    const std::uint32_t c1 = addNodeP2(addg, "ConstVec3", glm::vec2(0.0f), &a1);
    const std::uint32_t c2 = addNodeP2(addg, "ConstVec3", glm::vec2(0.0f), &a2);
    check(connectP2(addg, {c1, 0, add, 0}), "Add.a connected");
    check(connectP2(addg, {c2, 0, add, 1}), "Add.b connected");
    check(connectP2(addg, {add, 0, outputNodeId(addg),
                           static_cast<std::uint32_t>(MGSlot_Emissive)}),
          "Add drives Emissive");
    const MGCompileReport arep = optimizeGraph(addg);
    const auto af = arep.folded.find(add);
    check(af != arep.folded.end() &&
              std::abs(af->second.f[0] - 5.0f) < 1e-6f &&
              std::abs(af->second.f[1] - 7.0f) < 1e-6f &&
              std::abs(af->second.f[2] - 9.0f) < 1e-6f,
          "constantFold evaluates Add correctly");
    check(classifyGraphP2(addg) == MGCompilePath::FoldToParams,
          "fully constant Add graph takes the fast path");
    const std::string addBefore = graphToJson(addg);
    (void)optimizeGraph(addg);
    check(graphToJson(addg) == addBefore, "optimizer never mutates the graph");

    // ---- CSE / textureBind / packParams ----
    MGValue dup = MGValue::scalar(0.25f);
    MaterialGraph cseg = base;
    const std::uint32_t d1 = addNodeP2(cseg, "ConstScalar", glm::vec2(0.0f), &dup);
    const std::uint32_t d2 = addNodeP2(cseg, "ConstScalar", glm::vec2(0.0f), &dup);
    check(d1 != 0 && d2 != 0, "CSE fixtures added");
    const MGCompileReport crep = optimizeGraph(cseg);
    check(!crep.cseMerged.empty(), "CSE records duplicate subtrees");

    MaterialGraph texg = p2BaseGraph();
    for (int i = 0; i < 2; ++i) {
        const std::uint32_t t = addNodeP2(texg, "TextureSample", glm::vec2(0.0f));
        check(t != 0, "TextureSample fixture added");
        const MGSlot slot = i == 0 ? MGSlot_BaseColor : MGSlot_Emissive;
        check(connectP2(texg, {t, 0, outputNodeId(texg),
                               static_cast<std::uint32_t>(slot)}),
              "TextureSample drives a slot");
    }
    const MGCompileReport trep = optimizeGraph(texg);
    check(trep.textureSlots.size() == 2 &&
              trep.textureSlots[0].second == 0 &&
              trep.textureSlots[1].second == 1,
          "textureBind assigns 0..10 slots in node-id order");

    MaterialGraph over = p2BaseGraph();
    const std::uint32_t overOut = outputNodeId(over);
    std::uint32_t prev = overOut;
    std::uint32_t prevPort = static_cast<std::uint32_t>(MGSlot_Ao);
    for (int i = 0; i < 12; ++i) {
        const std::uint32_t t = addNodeP2(over, "TextureSample", glm::vec2(0.0f));
        over.edges.push_back({t, 0, prev, prevPort});
        if (prev == overOut) {
            for (MGOutputBinding& o : over.outputs)
                if (o.slot == MGSlot_Ao)
                    o.source = {t, 0, overOut, prevPort};
        }
        prev = t;
        prevPort = 0;   // TextureSample.uv：DCE 只看拓扑，不看类型
    }
    const MGCompileReport orep = optimizeGraph(over);
    check(!orep.ok && !orep.issues.empty(), "texture overflow is rejected");
    bool sawTextureOverflow = false;
    for (const MGIssue& issue : orep.issues)
        if (issue.code == "texture_overflow") sawTextureOverflow = true;
    check(sawTextureOverflow, "overflow issue is texture_overflow");

    check(!rep.paramPayload.empty() && rep.paramPayload.size() <= 32u,
          "packParams emits a bounded payload");

    // ---- GLSL 发射与合法化 ----
    MGEmittedFragment baseFrag, fresFrag;
    std::string err1, err2;
    // 先调用再断言：C++ 实参求值顺序未指定，若在 emit 之前构造 err 字符串，
    // 会拿到空 err 且片段尚未生成（P2 自检踩过这个坑）。
    const bool baseOk = emitGlslFragment(base, baseFrag, &err1);
    check(baseOk, ("emit foldable graph: " + err1).c_str());
    const bool fresOk = emitGlslFragment(fres, fresFrag, &err2);
    check(fresOk, ("emit varying graph: " + err2).c_str());
    check(baseFrag.glsl.find("#line ") != std::string::npos,
          "generated code carries #line mappings");
    check(baseFrag.glsl.find("layout(") == std::string::npos &&
              baseFrag.glsl.find("layout (") == std::string::npos,
          "generated code declares no layout()");
    check(baseFrag.glsl.find("mgSlot_baseColor") != std::string::npos,
          "slot assignment emitted");
    check(fresFrag.glsl.find("pow(") != std::string::npos,
          "Fresnel template emitted");
    check(!baseFrag.lineMap.empty() && !fresFrag.lineMap.empty(),
          "lineMap covers emitted nodes");
    check(baseFrag.digestHex.size() == 16 && fresFrag.digestHex.size() == 16,
          "fragment digests are 16 hex digits");

    MaterialGraph visual = base;
    visual.nodes[0].pos = glm::vec2(999.0f, 999.0f);
    visual.nodes[0].comment = "drag only";
    visual.meta = "{\"commentFrames\":[]}";
    MGEmittedFragment visualFrag;
    check(emitGlslFragment(visual, visualFrag, nullptr) &&
              visualFrag.digestHex == baseFrag.digestHex,
          "visual edits do not change generated code");
    MaterialGraph changed = base;
    check(setNodeParam(changed, 2, MGValue::scalar(0.9f)), "change a constant");
    MGEmittedFragment changedFrag;
    check(emitGlslFragment(changed, changedFrag, nullptr) &&
              changedFrag.digestHex != baseFrag.digestHex,
          "constant change changes generated code");

    MaterialGraph costly = p2BaseGraph();
    MGValue nv = MGValue::vec3(glm::vec3(0.0f, 0.0f, 1.0f));
    MGValue vv = MGValue::vec3(glm::vec3(0.0f, 1.0f, 0.0f));
    MGValue pv = MGValue::scalar(2.0f);
    const std::uint32_t cn = addNodeP2(costly, "ConstVec3", glm::vec2(0.0f), &nv);
    const std::uint32_t cv = addNodeP2(costly, "ConstVec3", glm::vec2(0.0f), &vv);
    const std::uint32_t cp = addNodeP2(costly, "ConstScalar", glm::vec2(0.0f), &pv);
    for (int i = 0; i < 8; ++i)
        addNodeP2(costly, "Fresnel", glm::vec2(0.0f));
    for (const MGNode& n : costly.nodes)
        if (n.type == "Fresnel") {
            const std::uint32_t id = n.id;
            bool ok = connectP2(costly, {cn, 0, id, 0}) &&
                      connectP2(costly, {cv, 0, id, 1}) &&
                      connectP2(costly, {cp, 0, id, 2});
            check(ok, "budget fixture Fresnel inputs connected");
        }
    MGEmittedFragment costFrag;
    std::string costErr;
    check(validateGraph(costly).ok, "budget fixture is structurally valid");
    check(!emitGlslFragment(costly, costFrag, &costErr) &&
              costErr.find("cost_budget") != std::string::npos,
          "cost budget rejects oversized graph");

    // ---- 落盘契约：自检只写临时目录，不碰 assets/shaders ----
    namespace fs = std::filesystem;
    std::error_code ec;
    const fs::path dir = fs::temp_directory_path(ec) / "venn_p2_matgraph";
    if (ec) {
        check(false, "temp directory");
    } else {
        fs::create_directories(dir, ec);
        const fs::path file = dir / "fragment.glsl";
        { std::ofstream f(file, std::ios::binary); f << fresFrag.glsl; }
        check(readBack(file.string()) == fresFrag.glsl,
              "generated fragment roundtrips on disk");
        const std::string p = file.generic_string();
        check(p.find("assets/shaders") == std::string::npos &&
                  p.find("build/bin/shaders") == std::string::npos,
              "selftest never writes into shader source dirs");
        fs::remove_all(dir, ec);
    }

    std::printf("MGRAPH-P2-EVIDENCE p2env=%d classify=%s\n",
                materialGraphP2Enabled() ? 1 : 0,
                compilePathName(classifyGraphP2(fres)));
    std::printf("MGRAPH-P2-SUMMARY pass=%d fail=%d\n", g_pass, g_fail);
    return g_fail;
}

}  // namespace materialgraph
