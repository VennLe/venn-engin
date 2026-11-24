#include "material/MaterialGraphEdit.h"

#include "material/MaterialGraphCompile.h"
#include "material/MaterialGraphVmatIo.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <queue>
#include <set>
#include <sstream>

namespace materialgraph {
namespace {

using json = nlohmann::json;

int  g_pass = 0;
int  g_fail = 0;

void check(bool ok, const char* what) {
    if (ok) {
        ++g_pass;
    } else {
        ++g_fail;
        std::printf("MGRAPH-P1-FAIL %s\n", what);
    }
}

MGNode* findNode(MaterialGraph& g, std::uint32_t id) {
    for (MGNode& n : g.nodes)
        if (n.id == id) return &n;
    return nullptr;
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

// 某个节点是否正在给某个输出槽供源（删除/断开保护）。
bool isBoundSource(const MaterialGraph& g, std::uint32_t id) {
    for (const MGOutputBinding& o : g.outputs)
        if (o.source.fromNode == id) return true;
    return false;
}

}  // namespace

// 只有这些常量节点允许在 P1 被创建 —— 保证 classify 的恒真不是假的。
bool isFoldableNodeType(const std::string& type) {
    return type == "ConstScalar" || type == "ConstVec3" ||
           type == "ConstColor"  || type == "ConstString" ||
           type == "ConstBool";
}

// ------------------------------------------------------------
// 分类 / 折叠
// ------------------------------------------------------------
const char* compilePathName(MGCompilePath p) {
    return p == MGCompilePath::FoldToParams ? "FoldToParams" : "EmitGLSL";
}

MGCompilePath classifyGraph(const MaterialGraph& g) {
    // P2（决策⓪a）：运算节点能力只由 MYVK_MATERIAL_GRAPH_P2=1 opt-in。
    // 默认路径一行不改，仍是 P1 的「零 shader 风险」契约 ——
    // P1 自检的两条断言与 verify_material_graph_p1.py B3 判据继续 PASS。
    if (materialGraphP2Enabled())
        return classifyGraphP2(g);
    return MGCompilePath::FoldToParams;
}

bool isFoldableGraph(const MaterialGraph& g) {
    if (!validateGraph(g).ok) return false;
    const std::uint32_t outId = outputNodeId(g);
    if (outId == 0) return false;
    for (const MGOutputBinding& o : g.outputs) {
        const MGNode* src = findNode(g, o.source.fromNode);
        if (!src || !isFoldableNodeType(src->type)) return false;
        if (std::string(slotNodeType(o.slot) ? slotNodeType(o.slot) : "") !=
            src->type)
            return false;
    }
    return true;
}

bool foldGraphToParams(const MaterialGraph& g, MaterialParamsView& out) {
    if (!isFoldableGraph(g)) return false;
    return paramsFromGraph(g, out);
}

const char* slotNodeType(MGSlot s) {
    switch (slotType(s)) {
        case MGType::Vec4:   return "ConstColor";
        case MGType::Vec3:   return "ConstVec3";
        case MGType::Float:  return "ConstScalar";
        case MGType::String: return "ConstString";
        case MGType::Bool:   return "ConstBool";
        default:             return nullptr;
    }
}

MGValue defaultNodeValue(const std::string& type) {
    if (type == "ConstColor")  return MGValue::vec4(glm::vec4(1.0f));
    if (type == "ConstVec3")   return MGValue::vec3(glm::vec3(0.0f));
    if (type == "ConstString") return MGValue::text(std::string());
    if (type == "ConstBool")   return MGValue::boolean(false);
    return MGValue::scalar(0.0f);
}

// ------------------------------------------------------------
// 编辑操作
// ------------------------------------------------------------
std::uint32_t nextNodeId(const MaterialGraph& g) {
    std::uint32_t maxId = 0;
    for (const MGNode& n : g.nodes) maxId = std::max(maxId, n.id);
    return maxId + 1;
}

std::uint32_t addNode(MaterialGraph& g, const std::string& type,
                      const glm::vec2& pos, const MGValue* value) {
    if (!isFoldableNodeType(type)) return 0;   // P2 节点在 P1 禁止添加
    if (!findNodeDesc(type)) return 0;
    if (g.nodes.size() >= kMaxNodes) return 0;

    MGNode n;
    n.id = nextNodeId(g);
    n.type = type;
    n.pos = pos;
    n.params.push_back(value ? *value : defaultNodeValue(type));
    g.nodes.push_back(std::move(n));
    return g.nodes.back().id;
}

bool removeNodes(MaterialGraph& g, const std::vector<std::uint32_t>& ids) {
    if (ids.empty()) return false;
    const std::uint32_t outId = outputNodeId(g);
    std::set<std::uint32_t> kill(ids.begin(), ids.end());
    for (std::uint32_t id : kill) {
        if (id == 0 || id == outId) return false;       // Output 不可删
        if (!findNode(g, id)) return false;
        if (isBoundSource(g, id)) return false;         // 已绑定槽的源不可删
    }
    g.nodes.erase(std::remove_if(g.nodes.begin(), g.nodes.end(),
                                 [&](const MGNode& n) {
                                     return kill.count(n.id) != 0;
                                 }),
                  g.nodes.end());
    g.edges.erase(std::remove_if(g.edges.begin(), g.edges.end(),
                                 [&](const MGEdge& e) {
                                     return kill.count(e.fromNode) ||
                                            kill.count(e.toNode);
                                 }),
                  g.edges.end());
    return true;
}

bool setNodeParam(MaterialGraph& g, std::uint32_t id, const MGValue& v) {
    MGNode* n = findNode(g, id);
    if (!n || !isFoldableNodeType(n->type)) return false;
    if (n->params.size() != 1) return false;
    n->params[0] = v;
    return true;
}

bool setNodePos(MaterialGraph& g, std::uint32_t id, const glm::vec2& p) {
    MGNode* n = findNode(g, id);
    if (!n) return false;
    n->pos = p;
    return true;
}

bool setNodeComment(MaterialGraph& g, std::uint32_t id,
                    const std::string& text) {
    MGNode* n = findNode(g, id);
    if (!n) return false;
    n->comment = text;
    return true;
}

bool connect(MaterialGraph& g, const MGEdge& e) {
    const std::uint32_t outId = outputNodeId(g);
    if (outId == 0 || e.toNode != outId) return false;
    if (e.toPort >= kMaterialSlotCount) return false;
    const MGSlot slot = static_cast<MGSlot>(e.toPort);
    const char* want = slotNodeType(slot);
    if (!want) return false;

    const MGNode* src = findNode(g, e.fromNode);
    if (!src || src->type != want) return false;       // 类型/节点族必须匹配
    if (src->params.size() != 1) return false;
    const MGNodeDesc* sd = findNodeDesc(src->type);
    if (!sd || e.fromPort >= sd->outputs.size()) return false;
    if (e.fromNode == e.toNode) return false;

    // 替换同一目标端口上的旧边（Output 每个槽恰好一条边）。
    g.edges.erase(std::remove_if(g.edges.begin(), g.edges.end(),
                                 [&](const MGEdge& old) {
                                     return old.toNode == e.toNode &&
                                            old.toPort == e.toPort;
                                 }),
                  g.edges.end());
    g.edges.push_back(e);
    for (MGOutputBinding& o : g.outputs)
        if (static_cast<unsigned>(o.slot) == e.toPort) o.source = e;
    return true;
}

bool disconnect(MaterialGraph& g, std::uint32_t toNode,
                std::uint32_t toPort) {
    const std::uint32_t outId = outputNodeId(g);
    if (toNode == outId) return false;   // 解绑输出槽会让图失效
    const std::size_t before = g.edges.size();
    g.edges.erase(std::remove_if(g.edges.begin(), g.edges.end(),
                                 [&](const MGEdge& e) {
                                     return e.toNode == toNode &&
                                            e.toPort == toPort;
                                 }),
                  g.edges.end());
    return g.edges.size() != before;
}

std::vector<std::uint32_t> duplicateNodes(
    MaterialGraph& g, const std::vector<std::uint32_t>& ids,
    const glm::vec2& offset) {
    std::vector<std::uint32_t> made;
    const std::uint32_t outId = outputNodeId(g);
    // 先算好全部新 id，避免 nextNodeId 在循环中重复。
    std::uint32_t next = nextNodeId(g);
    for (std::uint32_t id : ids) {
        const MGNode* src = findNode(g, id);
        if (!src || id == outId || !isFoldableNodeType(src->type)) continue;
        if (g.nodes.size() + made.size() >= kMaxNodes) break;
        MGNode n = *src;
        n.id = next++;
        n.pos = src->pos + offset;
        made.push_back(n.id);
        g.nodes.push_back(std::move(n));
    }
    // 复制出来的节点刻意不带边：常量节点无必填输入，孤立也合法；
    // 由用户显式 connect() 到某个槽才会影响参数。
    return made;
}

bool autoLayout(MaterialGraph& g, float layerGap, float rowGap) {
    const std::size_t n = g.nodes.size();
    if (n == 0) return false;
    std::map<std::uint32_t, int> index;
    for (std::size_t i = 0; i < n; ++i) index[g.nodes[i].id] = static_cast<int>(i);
    if (index.size() != n) return false;   // 重复 id 不排布

    std::vector<std::vector<int>> adj(n);
    std::vector<int> indeg(n, 0);
    for (const MGEdge& e : g.edges) {
        const auto a = index.find(e.fromNode);
        const auto b = index.find(e.toNode);
        if (a == index.end() || b == index.end()) return false;
        adj[a->second].push_back(b->second);
        ++indeg[b->second];
    }
    std::queue<int> q;
    for (std::size_t i = 0; i < n; ++i)
        if (indeg[i] == 0) q.push(static_cast<int>(i));
    std::vector<int> layer(n, 0), topo, deg = indeg;
    topo.reserve(n);
    while (!q.empty()) {
        const int u = q.front(); q.pop();
        topo.push_back(u);
        for (int v : adj[u]) {
            layer[v] = std::max(layer[v], layer[u] + 1);
            if (--deg[v] == 0) q.push(v);
        }
    }
    if (topo.size() != n) return false;   // 有环：原图逐位不动

    int maxLayer = 0;
    for (int l : layer) maxLayer = std::max(maxLayer, l);
    std::vector<float> x(maxLayer + 1, 0.0f);
    for (int l = 0; l <= maxLayer; ++l)
        x[l] = static_cast<float>(l) * layerGap;
    std::vector<int> row(maxLayer + 1, 0);
    for (int u : topo) {
        const int l = layer[u];
        g.nodes[u].pos = glm::vec2(x[l],
            static_cast<float>(row[l]) * (58.0f + rowGap));
        ++row[l];
    }
    return true;
}

// ------------------------------------------------------------
// 注释框（存在 meta 里，canonicalize 剥离 meta → 不进 digest）
// ------------------------------------------------------------
std::vector<MGCommentFrame> commentFrames(const MaterialGraph& g) {
    std::vector<MGCommentFrame> out;
    if (g.meta.empty() || g.meta.front() != '{') return out;
    const json j = json::parse(g.meta, nullptr, false);
    if (j.is_discarded() || !j.is_object() ||
        !j.contains("commentFrames") || !j["commentFrames"].is_array())
        return out;
    for (const json& f : j["commentFrames"]) {
        MGCommentFrame c;
        if (f.contains("x"))  c.pos.x  = f["x"].get<float>();
        if (f.contains("y"))  c.pos.y  = f["y"].get<float>();
        if (f.contains("w"))  c.size.x = f["w"].get<float>();
        if (f.contains("h"))  c.size.y = f["h"].get<float>();
        if (f.contains("text") && f["text"].is_string())
            c.text = f["text"].get<std::string>();
        out.push_back(std::move(c));
    }
    return out;
}

bool setCommentFrames(MaterialGraph& g,
                      const std::vector<MGCommentFrame>& frames) {
    json doc = json::object();
    // 保留 P0 生成时写在 meta 里的说明文字。
    if (!g.meta.empty() && g.meta.front() != '{') doc["note"] = g.meta;
    else {
        const json old = json::parse(g.meta, nullptr, false);
        if (!old.is_discarded() && old.is_object() && old.contains("note"))
            doc["note"] = old["note"];
    }
    json arr = json::array();
    for (const MGCommentFrame& c : frames) {
        json f = json::object();
        f["x"] = c.pos.x;  f["y"] = c.pos.y;
        f["w"] = c.size.x; f["h"] = c.size.y;
        f["text"] = c.text;
        arr.push_back(std::move(f));
    }
    doc["commentFrames"] = std::move(arr);
    g.meta = doc.dump();
    return true;
}

// ------------------------------------------------------------
// 纯 CPU 自检
// ------------------------------------------------------------
namespace {

MaterialGraph baseGraph() {
    MaterialParamsView p;
    p.metallic = 0.25f;
    p.roughness = 0.75f;
    p.baseColor = glm::vec4(0.2f, 0.4f, 0.6f, 1.0f);
    p.albedo = "textures/materials/x.jpg";
    return graphFromParams(p, "selftest");
}

std::string readFileText(const std::string& p) {
    std::ifstream f(p, std::ios::binary);
    std::ostringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

void testClassifyAndFold() {
    const MaterialGraph g = baseGraph();
    check(classifyGraph(g) == MGCompilePath::FoldToParams,
          "classify is always FoldToParams in P1");
    check(std::string(compilePathName(classifyGraph(g))) == "FoldToParams",
          "compile path name");
    check(isFoldableGraph(g), "generated graph is foldable");
    MaterialParamsView back;
    check(foldGraphToParams(g, back), "fold succeeds");
    check(paramsToCanonicalJson(back) ==
              paramsToCanonicalJson([]{ MaterialParamsView p;
                  p.metallic = 0.25f; p.roughness = 0.75f;
                  p.baseColor = glm::vec4(0.2f, 0.4f, 0.6f, 1.0f);
                  p.albedo = "textures/materials/x.jpg"; return p; }()),
          "fold reproduces params bit-exactly");
    MaterialGraph bad = g;
    (void)addNode(bad, "Add", glm::vec2(0.0f));   // P2 节点
    check(classifyGraph(bad) == MGCompilePath::FoldToParams,
          "classify still FoldToParams even for non-foldable input");
}

void testNodeEdits() {
    MaterialGraph g = baseGraph();
    const std::uint64_t d0 = graphDigest(g);

    // 纯视觉操作不改 digest。
    check(setNodePos(g, 1, glm::vec2(11.0f, 22.0f)), "setNodePos");
    check(setNodeComment(g, 1, "hello"), "setNodeComment");
    std::vector<MGCommentFrame> frames;
    MGCommentFrame c; c.text = "shore"; c.pos = glm::vec2(3.0f, 4.0f);
    frames.push_back(c);
    check(setCommentFrames(g, frames), "setCommentFrames");
    check(commentFrames(g).size() == 1 &&
              commentFrames(g)[0].text == "shore",
          "comment frames roundtrip");
    check(graphDigest(g) == d0,
          "visual edits do not change digest");
    check(autoLayout(g), "autoLayout succeeds");
    check(graphDigest(g) == d0,
          "autoLayout does not change digest");
    check(validateGraph(g).ok, "graph stays valid after visual edits");

    // 常量改动必改 digest，且折叠结果跟着变。
    MaterialGraph v = baseGraph();
    const std::uint64_t dv0 = graphDigest(v);
    check(setNodeParam(v, 2, MGValue::scalar(0.9f)), "setNodeParam");
    check(graphDigest(v) != dv0, "constant change changes digest");
    MaterialParamsView p;
    check(foldGraphToParams(v, p) && std::abs(p.metallic - 0.9f) < 1e-6f,
          "fold reflects edited constant");
    check(validateGraph(v).ok, "graph stays valid after constant edit");
}

void testTopologyEdits() {
    MaterialGraph g = baseGraph();

    // Output 不能删、已绑定槽的源不能删。
    const std::uint32_t outId = [&]{
        for (const MGNode& n : g.nodes) if (n.type == "Output") return n.id;
        return std::uint32_t(0);
    }();
    check(!removeNodes(g, {outId}), "cannot delete Output node");
    check(!removeNodes(g, {1}), "cannot delete bound slot source");
    check(!disconnect(g, outId, 0), "cannot unbind an Output slot");

    // P2 运算节点在 P1 禁止添加。
    check(addNode(g, "Add", glm::vec2(0.0f)) == 0,
          "P2 op nodes are refused in P1");

    // 新增常量 → 连到某个槽（替换旧源）→ 旧源现在可以删。
    const std::uint32_t id = addNode(g, "ConstScalar",
                                     glm::vec2(40.0f, 40.0f),
                                     nullptr);
    check(id != 0, "addNode ConstScalar");
    check(validateGraph(g).ok, "unconnected constant keeps graph valid");
    MGEdge e;
    e.fromNode = id; e.fromPort = 0; e.toNode = outId;
    e.toPort = static_cast<std::uint32_t>(MGSlot_Metallic);
    check(connect(g, e), "connect replaces the slot source");
    check(validateGraph(g).ok, "graph valid after reconnect");
    check(removeNodes(g, {2}), "old source can now be deleted");
    check(validateGraph(g).ok, "graph valid after deleting orphan");
    MaterialParamsView p;
    check(foldGraphToParams(g, p) && std::abs(p.metallic) < 1e-6f,
          "reconnected slot folds to the new constant");

    // 类型不匹配拒绝，且失败后图逐位不变。
    MaterialGraph h = baseGraph();
    const std::uint32_t cid = addNode(h, "ConstColor", glm::vec2(0.0f),
                                      nullptr);
    const std::string beforeFailedConnect = graphToJson(h);
    MGEdge bad;
    bad.fromNode = cid; bad.fromPort = 0; bad.toNode = outId;
    bad.toPort = static_cast<std::uint32_t>(MGSlot_Metallic);
    check(!connect(h, bad), "type mismatch is refused");
    check(graphToJson(h) == beforeFailedConnect,
          "failed connect leaves graph bit-exactly unchanged");
    check(validateGraph(h).ok, "failed connect left graph intact");

    // 复制：新 id、偏移 pos、不带边。
    MaterialGraph k = baseGraph();
    const std::size_t n0 = k.nodes.size();
    const std::vector<std::uint32_t> made =
        duplicateNodes(k, {3}, glm::vec2(30.0f, 30.0f));
    check(made.size() == 1 && made[0] != 3, "duplicate produces a new id");
    check(k.nodes.size() == n0 + 1, "duplicate adds exactly one node");
    check(validateGraph(k).ok, "duplicate keeps graph valid");
}

void testVmatWriteRoundtrip() {
    // 完整模拟「未知 key 必须原样保留」：写回只覆盖 13 槽。
    const std::string doc = R"({
  "type": "material",
  "version": 1,
  "id": "materials/p1_selftest",
  "baseColor": [ 0.1, 0.2, 0.3, 1.0 ],
  "metallic": 0.0,
  "roughness": 0.5,
  "ao": 1.0,
  "rampSteps": 3.0,
  "useCharacterLight": true,
  "library": { "label": "keep me", "tier": "1k" },
  "albedo": { "kind": "file", "name": "orig", "path": "a/b.jpg", "srgb": true }
})";
    MaterialParamsView v;
    v.metallic = 0.4375f;
    v.roughness = 0.8125f;
    v.albedo = "textures/new/diff.jpg";
    v.baseColor = glm::vec4(0.9f, 0.8f, 0.7f, 1.0f);
    std::string text;
    check(vmatTextFromParamsView(doc, v, text),
          "vmatTextFromParamsView parses a real vmat");
    check(text.find("\"version\": 1") != std::string::npos,
          "version stays 1 (v2 is P2)");
    check(text.find("\"rampSteps\": 3.0") != std::string::npos,
          "unknown scalar key preserved");
    check(text.find("\"useCharacterLight\": true") != std::string::npos,
          "unknown bool key preserved");
    check(text.find("\"label\": \"keep me\"") != std::string::npos,
          "library sub-object preserved");
    check(text.find("\"name\": \"orig\"") != std::string::npos &&
              text.find("\"srgb\": true") != std::string::npos,
          "texture slot keeps kind/name/srgb");
    check(text.find("\"path\": \"textures/new/diff.jpg\"") !=
              std::string::npos,
          "texture slot path overwritten");

    MaterialParamsView back;
    check(paramsFromVmatJson(text, back),
          "rewritten vmat still parses (type/metallic/roughness gates)");
    check(paramsToCanonicalJson(back) == paramsToCanonicalJson(v),
          "vmat write-back roundtrips params bit-exactly");

    // 拒绝非材质文档，不能把坏文件改得更坏。
    std::string ignored;
    check(!vmatTextFromParamsView("{\"hello\":1}", v, ignored),
          "non-material document is refused");

    // 真正落盘一次（临时目录，绝不碰 assets/materials 的 14 个资产）。
    namespace fs = std::filesystem;
    std::error_code ec;
    const fs::path dir = fs::temp_directory_path(ec) / "venn_p1_matgraph";
    if (ec) { check(false, "temp dir"); return; }
    fs::create_directories(dir, ec);
    const fs::path file = dir / "roundtrip.vmat";
    { std::ofstream f(file, std::ios::binary); f << doc; }
    std::string err;
    check(writeVmatFromParamsView(file.string(), v, &err),
          "writeVmatFromParamsView writes atomically");
    check(err.empty(), "no write error");
    MaterialParamsView disk;
    check(paramsFromVmatJson(readFileText(file.string()), disk) &&
              paramsToCanonicalJson(disk) == paramsToCanonicalJson(v),
          "on-disk vmat roundtrips");
    check(!fs::exists(file.string() + ".tmp", ec) &&
              !fs::exists(file.string() + ".p1bak", ec),
          "tmp/backup cleaned up");
    fs::remove_all(dir, ec);
}

}  // namespace

int runMaterialGraphEditSelfTest() {
    g_pass = 0;
    g_fail = 0;
    testClassifyAndFold();
    testNodeEdits();
    testTopologyEdits();
    testVmatWriteRoundtrip();
    // 刻意不用 "-TOTAL" 后缀：verify_engine_p2.py B/⑤ 与
    // verify_material_graph_p0.py A5 都硬断言 p2 恰好 10 行
    // ^[A-Z0-9]+-TOTAL。
    std::printf("MGRAPH-P1-SUMMARY pass=%d fail=%d\n", g_pass, g_fail);
    return g_fail;
}

}  // namespace materialgraph
