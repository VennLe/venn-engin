#include "animation/AnimGraphCanvas.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstdio>
#include <map>
#include <queue>
#include <set>

namespace animation {
namespace {

using Json = nlohmann::json;

int g_pass = 0;

int check(bool ok, const char* name, int& failures) {
    if (ok) {
        ++g_pass;
    } else {
        ++failures;
        std::printf("  [FAIL] %s\n", name);
    }
    return ok ? 0 : 1;
}

void issue(CanvasValidation& v, const char* code, const std::string& detail) {
    v.ok = false;
    v.issues.push_back({code, detail});
}

CanvasNode makeNode(const std::string& id, const std::string& type,
                    int inputs = 1, const std::string& out = "pose") {
    CanvasNode n;
    n.id = id;
    n.type = type;
    n.inputCount = inputs;
    n.outputType = out;
    return n;
}

bool hasIssue(const CanvasValidation& v, const char* code) {
    return std::any_of(v.issues.begin(), v.issues.end(),
                       [code](const CanvasIssue& i) { return i.code == code; });
}

}  // namespace

const char* canvasInputType(const CanvasNode& n, int port) {
    (void)port;
    // clip / param 是纯源节点，没有输入；output 有 pose 输入但没有输出。
    if (n.type == "clip" || n.type == "param" || n.inputCount <= 0)
        return nullptr;
    return "pose";
}

bool canvasTypeCompatible(const CanvasNode& from, const CanvasNode& to,
                          int toPort) {
    const char* want = canvasInputType(to, toPort);
    if (want == nullptr) return false;
    return from.outputType == want;
}

CanvasValidation validateCanvas(const CanvasGraph& g) {
    CanvasValidation v;
    std::map<std::string, int> index;
    for (std::size_t i = 0; i < g.nodes.size(); ++i) {
        const CanvasNode& n = g.nodes[i];
        if (n.id.empty()) issue(v, "empty_id", "node #" + std::to_string(i));
        if (index.count(n.id)) issue(v, "duplicate_id", n.id);
        else index[n.id] = static_cast<int>(i);
        if (n.inputCount < 0 || n.w <= 0.0f || n.h <= 0.0f)
            issue(v, "bad_node_geometry", n.id);
    }

    // 三色 DFS 用的邻接表，按数组序插入 → 遍历确定。
    std::vector<std::vector<int>> adj(g.nodes.size());
    std::set<std::pair<std::string, int>> occupied;
    for (const CanvasEdge& e : g.edges) {
        const auto fromIt = index.find(e.from);
        const auto toIt = index.find(e.to);
        if (fromIt == index.end() || toIt == index.end()) {
            issue(v, "unknown_node", e.from + " -> " + e.to);
            continue;
        }
        const CanvasNode& from = g.nodes[fromIt->second];
        const CanvasNode& to = g.nodes[toIt->second];
        if (e.from == e.to) issue(v, "self_loop", e.from);
        if (e.toPort < 0 || e.toPort >= to.inputCount)
            issue(v, "port_out_of_range", e.to + "#" + std::to_string(e.toPort));
        const auto key = std::make_pair(e.to, e.toPort);
        if (occupied.count(key))
            issue(v, "port_conflict", e.to + "#" + std::to_string(e.toPort));
        occupied.insert(key);
        if (!canvasTypeCompatible(from, to, e.toPort))
            issue(v, "type_mismatch", e.from + " -> " + e.to);
        adj[fromIt->second].push_back(toIt->second);
    }

    // 环检测：0 = 未访问，1 = 在栈上，2 = 完成。
    std::vector<int> color(g.nodes.size(), 0);
    bool cyclic = false;
    // 不用递归 lambda（C++17 下要 std::function，额外开销且不好读），
    // 用显式栈保留 (node, nextChildIndex)。
    for (std::size_t s = 0; s < g.nodes.size() && !cyclic; ++s) {
        if (color[s] != 0) continue;
        std::vector<std::pair<int, std::size_t>> stack;
        stack.push_back({static_cast<int>(s), 0});
        color[s] = 1;
        while (!stack.empty() && !cyclic) {
            auto& top = stack.back();
            if (top.second < adj[top.first].size()) {
                const int next = adj[top.first][top.second++];
                if (color[next] == 1) { cyclic = true; break; }
                if (color[next] == 0) {
                    color[next] = 1;
                    stack.push_back({next, 0});
                }
            } else {
                color[top.first] = 2;
                stack.pop_back();
            }
        }
    }
    if (cyclic) issue(v, "cycle", "canvas graph contains a cycle");
    return v;
}

bool autoLayoutCanvas(CanvasGraph& g, float layerGap, float nodeGap) {
    if (g.nodes.empty()) return false;
    const std::size_t n = g.nodes.size();
    std::map<std::string, int> index;
    for (std::size_t i = 0; i < n; ++i) index[g.nodes[i].id] = static_cast<int>(i);
    if (index.size() != n) return false;   // 重复 id 不排布

    std::vector<std::vector<int>> adj(n);
    std::vector<int> indeg(n, 0);
    for (const CanvasEdge& e : g.edges) {
        const auto a = index.find(e.from);
        const auto b = index.find(e.to);
        if (a == index.end() || b == index.end()) return false;
        adj[a->second].push_back(b->second);
        ++indeg[b->second];
    }

    // Kahn 拓扑序 + 最长路径分层。
    std::queue<int> q;
    for (std::size_t i = 0; i < n; ++i)
        if (indeg[i] == 0) q.push(static_cast<int>(i));
    std::vector<int> layer(n, 0);
    std::vector<int> topo;
    topo.reserve(n);
    std::vector<int> deg = indeg;
    while (!q.empty()) {
        const int u = q.front(); q.pop();
        topo.push_back(u);
        for (int v : adj[u]) {
            layer[v] = std::max(layer[v], layer[u] + 1);
            if (--deg[v] == 0) q.push(v);
        }
    }
    if (topo.size() != n) return false;   // 有环：不改原图

    int maxLayer = 0;
    for (int l : layer) maxLayer = std::max(maxLayer, l);
    std::vector<float> layerWidth(maxLayer + 1, 0.0f);
    for (std::size_t i = 0; i < n; ++i)
        layerWidth[layer[i]] = std::max(layerWidth[layer[i]], g.nodes[i].w);

    // x 前缀和：每层宽度 + 间隙。
    std::vector<float> layerX(maxLayer + 1, 0.0f);
    float cursor = 0.0f;
    for (int l = 0; l <= maxLayer; ++l) {
        layerX[l] = cursor;
        cursor += layerWidth[l] + layerGap;
    }
    std::vector<int> row(maxLayer + 1, 0);
    for (int u : topo) {   // 同层按数组序（Kahn 队列按 index 递增入队）
        const int l = layer[u];
        g.nodes[u].x = layerX[l];
        g.nodes[u].y = static_cast<float>(row[l]) *
                       (g.nodes[u].h + nodeGap);
        ++row[l];
    }
    return true;
}

std::string canvasToJson(const CanvasGraph& g) {
    Json root = Json::object();
    root["nodes"] = Json::array();
    for (const CanvasNode& n : g.nodes) {
        Json j = Json::object();
        j["id"] = n.id;
        j["type"] = n.type;
        j["x"] = n.x;
        j["y"] = n.y;
        j["w"] = n.w;
        j["h"] = n.h;
        j["inputs"] = n.inputCount;
        j["outputType"] = n.outputType;
        root["nodes"].push_back(j);
    }
    root["edges"] = Json::array();
    for (const CanvasEdge& e : g.edges) {
        Json j = Json::object();
        j["from"] = e.from;
        j["to"] = e.to;
        j["port"] = e.toPort;
        root["edges"].push_back(j);
    }
    return root.dump();
}

bool canvasFromJson(const std::string& text, CanvasGraph& out) {
    try {
        const Json root = Json::parse(text);
        if (!root.is_object() || !root.contains("nodes") ||
            !root.contains("edges") || !root["nodes"].is_array() ||
            !root["edges"].is_array())
            return false;
        CanvasGraph g;
        for (const Json& j : root["nodes"]) {
            CanvasNode n;
            n.id = j.at("id").get<std::string>();
            n.type = j.at("type").get<std::string>();
            n.x = j.at("x").get<float>();
            n.y = j.at("y").get<float>();
            n.w = j.at("w").get<float>();
            n.h = j.at("h").get<float>();
            n.inputCount = j.at("inputs").get<int>();
            n.outputType = j.at("outputType").get<std::string>();
            g.nodes.push_back(std::move(n));
        }
        for (const Json& j : root["edges"]) {
            CanvasEdge e;
            e.from = j.at("from").get<std::string>();
            e.to = j.at("to").get<std::string>();
            e.toPort = j.at("port").get<int>();
            g.edges.push_back(std::move(e));
        }
        out = std::move(g);
        return true;
    } catch (const std::exception&) {
        return false;
    }
}

int runAnimGraphCanvasSelfTest() {
    int failures = 0;
    g_pass = 0;
    std::printf("ANIMGRAPH-CANVAS selftest\n");

    // ① 合法图：clip → blend → output，另有一路 param 不参与。
    CanvasGraph g;
    g.nodes.push_back(makeNode("idle", "clip", 0));
    g.nodes.push_back(makeNode("walk", "clip", 0));
    g.nodes.push_back(makeNode("blend", "blend", 2));
    g.nodes.push_back(makeNode("out", "output", 1));
    g.edges.push_back({"idle", "blend", 0});
    g.edges.push_back({"walk", "blend", 1});
    g.edges.push_back({"blend", "out", 0});
    check(validateCanvas(g).ok, "valid canvas passes validation", failures);

    // ② 各类非法结构分别给出对应 code。
    CanvasGraph dup = g;
    dup.nodes.push_back(makeNode("idle", "clip", 0));
    check(hasIssue(validateCanvas(dup), "duplicate_id"),
          "duplicate node id rejected", failures);
    CanvasGraph unknown = g;
    unknown.edges.push_back({"ghost", "out", 0});
    check(hasIssue(validateCanvas(unknown), "unknown_node"),
          "edge to unknown node rejected", failures);
    CanvasGraph selfLoop = g;
    selfLoop.edges.push_back({"blend", "blend", 0});
    check(hasIssue(validateCanvas(selfLoop), "self_loop") &&
              hasIssue(validateCanvas(selfLoop), "cycle"),
          "self loop rejected as both self_loop and cycle", failures);
    CanvasGraph cycle;
    cycle.nodes.push_back(makeNode("a", "blend", 1));
    cycle.nodes.push_back(makeNode("b", "blend", 1));
    cycle.edges.push_back({"a", "b", 0});
    cycle.edges.push_back({"b", "a", 0});
    check(hasIssue(validateCanvas(cycle), "cycle"),
          "two-node cycle rejected", failures);
    CanvasGraph badPort = g;
    badPort.edges[0].toPort = 7;
    check(hasIssue(validateCanvas(badPort), "port_out_of_range"),
          "port index out of range rejected", failures);
    CanvasGraph conflict = g;
    conflict.edges.push_back({"walk", "blend", 0});
    check(hasIssue(validateCanvas(conflict), "port_conflict"),
          "two edges into one port rejected", failures);
    CanvasGraph wrongType = g;
    wrongType.nodes.push_back(makeNode("speed", "param", 0, "float"));
    wrongType.edges.push_back({"speed", "out", 0});
    check(hasIssue(validateCanvas(wrongType), "type_mismatch"),
          "float -> pose connection rejected", failures);
    CanvasGraph noInput = g;
    noInput.edges.push_back({"out", "idle", 0});
    check(hasIssue(validateCanvas(noInput), "type_mismatch") ||
              hasIssue(validateCanvas(noInput), "port_out_of_range"),
          "connection into a clip node rejected", failures);
    CanvasGraph empty;
    check(validateCanvas(empty).ok, "empty canvas is valid", failures);

    // ③ 自动排布：三层、同层不重叠、确定性、有环不修改原图。
    CanvasGraph laid = g;
    check(autoLayoutCanvas(laid), "autoLayout succeeds on DAG", failures);
    const auto findNode = [&laid](const char* id) -> const CanvasNode* {
        for (const CanvasNode& n : laid.nodes)
            if (n.id == id) return &n;
        return nullptr;
    };
    const CanvasNode* idle = findNode("idle");
    const CanvasNode* walk = findNode("walk");
    const CanvasNode* blend = findNode("blend");
    const CanvasNode* out = findNode("out");
    check(idle && walk && blend && out &&
              idle->x == walk->x && idle->y != walk->y &&
              blend->x > idle->x && out->x > blend->x,
          "autoLayout puts sources / blend / output on increasing layers",
          failures);
    // 同层矩形不重叠。
    bool overlap = false;
    for (std::size_t i = 0; i < laid.nodes.size(); ++i)
        for (std::size_t j = i + 1; j < laid.nodes.size(); ++j) {
            const CanvasNode& a = laid.nodes[i];
            const CanvasNode& b = laid.nodes[j];
            if (a.x == b.x && a.y == b.y) overlap = true;
        }
    check(!overlap, "autoLayout never puts two nodes at the same spot",
          failures);
    CanvasGraph laid2 = g;
    autoLayoutCanvas(laid2);
    check(canvasToJson(laid) == canvasToJson(laid2),
          "autoLayout is bit-deterministic", failures);
    CanvasGraph cyc = cycle;
    const std::string before = canvasToJson(cyc);
    check(!autoLayoutCanvas(cyc) && canvasToJson(cyc) == before,
          "cyclic graph returns false and leaves the graph untouched",
          failures);
    CanvasGraph blank;
    check(!autoLayoutCanvas(blank), "empty graph cannot be laid out", failures);

    // ④ JSON 往返逐位一致 + 坏输入。
    CanvasGraph rt;
    check(canvasFromJson(canvasToJson(laid), rt) &&
              canvasToJson(rt) == canvasToJson(laid),
          "canvas JSON roundtrip is byte-exact", failures);
    check(validateCanvas(rt).ok,
          "roundtripped canvas stays valid", failures);
    CanvasGraph ignored;
    check(!canvasFromJson("not json", ignored) &&
              !canvasFromJson("{\"nodes\":[]}", ignored) &&
              !canvasFromJson("{}", ignored),
          "malformed / incomplete JSON rejected", failures);

    std::printf("CANVAS-TOTAL pass=%d fail=%d\n", g_pass, failures);
    return failures;
}

}  // namespace animation
