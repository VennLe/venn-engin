#include "material/MaterialGraphGroup.h"

#include "material/MaterialGraphCompile.h"
#include "material/MaterialGraphProgram.h"

#include <algorithm>
#include <cstdio>
#include <map>
#include <set>
#include <vector>

namespace materialgraph {
namespace {

constexpr int         kMaxGroupDepth = 8;
constexpr std::size_t kMaxFlatNodes  = kMaxNodes;

struct Src {
    std::uint32_t node = 0;
    std::uint32_t port = 0;
};

const MGEdge* edgeInto(const MaterialGraph& g, std::uint32_t node,
                       std::uint32_t port) {
    for (const MGEdge& e : g.edges)
        if (e.toNode == node && e.toPort == port) return &e;
    return nullptr;
}

std::uint32_t maxNodeId(const MaterialGraph& g) {
    std::uint32_t m = 0;
    for (const MGNode& n : g.nodes) m = std::max(m, n.id);
    return m;
}

class Expander {
public:
    Expander(std::string* err, MGExpandStats* stats, MGSubgraphResolver res)
        : m_err(err), m_stats(stats), m_resolver(std::move(res)) {}

    bool run(const MaterialGraph& in, MaterialGraph& out) {
        std::vector<std::string> stack;
        return flatten(in, out, 0, stack);
    }

private:
    std::string*           m_err;
    MGExpandStats*         m_stats;
    MGSubgraphResolver     m_resolver;
    std::map<std::string, MaterialGraph> m_cache;

    bool fail(const std::string& m) {
        if (m_err) *m_err = m;
        return false;
    }

    bool resolveJson(const std::string& ref, std::string& json) {
        if (ref.size() > 1 && ref[0] == '{') { json = ref; return true; }
        if (m_resolver) return m_resolver(ref, json);
        return false;
    }

    // 把一个子图展开成「无 GroupNode、仍带 GroupInput/GroupOutput 接口」的平坦图。
    bool flatten(const MaterialGraph& in, MaterialGraph& out, int depth,
                 std::vector<std::string>& stack) {
        if (depth > kMaxGroupDepth) return fail("group nesting exceeds 8 levels");
        if (m_stats) m_stats->maxDepth = std::max(m_stats->maxDepth, depth);

        const std::string digest = graphDigestHex(in);
        if (std::find(stack.begin(), stack.end(), digest) != stack.end())
            return fail("recursive group reference detected");
        stack.push_back(digest);

        auto cached = m_cache.find(digest);
        if (cached != m_cache.end()) {
            out = cached->second;
            if (m_stats) ++m_stats->cacheHits;
            stack.pop_back();
            return true;
        }

        out = MaterialGraph{};
        out.version = in.version;
        out.generator = in.generator;
        out.id = in.id;
        out.parent = in.parent;
        out.meta = in.meta;
        out.outputs = in.outputs;

        std::vector<const MGNode*> groups;
        for (const MGNode& n : in.nodes) {
            if (n.type == "GroupNode") groups.push_back(&n);
            else out.nodes.push_back(n);
        }
        out.edges = in.edges;

        std::uint32_t idAlloc = maxNodeId(in) + 1 + 4096u * (depth + 1);
        for (const MGNode* gn : groups) {
            if (!inlineGroup(*gn, out, idAlloc, depth, stack)) {
                stack.pop_back();
                return false;
            }
        }

        if (out.nodes.size() > kMaxFlatNodes) {
            stack.pop_back();
            return fail("expanded graph exceeds kMaxNodes");
        }
        m_cache[digest] = out;
        stack.pop_back();
        return true;
    }

    bool inlineGroup(const MGNode& gn, MaterialGraph& out,
                     std::uint32_t& idAlloc, int depth,
                     std::vector<std::string>& stack) {
        const std::string ref = gn.params.empty() ? std::string()
                                                  : gn.params[0].s;
        std::string json;
        if (!resolveJson(ref, json)) return fail("cannot resolve group: " + ref);
        MaterialGraph sub;
        if (!graphFromJson(json, sub)) return fail("invalid group json: " + ref);

        MaterialGraph subFlat;
        if (!flatten(sub, subFlat, depth + 1, stack)) return false;

        const MGNode* gi = nullptr;
        const MGNode* go = nullptr;
        for (const MGNode& n : subFlat.nodes) {
            if (n.type == "GroupInput")  gi = &n;
            if (n.type == "GroupOutput") go = &n;
        }

        // 子图内部节点重新编号（接口节点与 Output 不进最终图）。
        std::map<std::uint32_t, std::uint32_t> idmap;
        for (const MGNode& n : subFlat.nodes) {
            if (n.type == "GroupInput" || n.type == "GroupOutput" ||
                n.type == "Output" || n.type == "GroupNode") continue;
            idmap[n.id] = idAlloc++;
        }

        // 组输入：外部连到 gn 端口 p+1 的边；未连线则落一个内联常量节点。
        std::map<std::uint32_t, Src> inSrc;
        for (std::uint32_t p = 0; p < 4; ++p) {
            const MGEdge* e = edgeInto(out, gn.id, p + 1);
            if (e) { inSrc[p] = {e->fromNode, e->fromPort}; continue; }
            MGNode c;
            c.id = idAlloc++;
            c.type = "ConstColor";     // Vec4 常量，携带任意分量数
            MGValue v = MGValue::vec4(glm::vec4(0.0f));
            if (p + 1 < gn.params.size()) v = gn.params[p + 1];
            c.params.push_back(v);
            out.nodes.push_back(c);
            inSrc[p] = {c.id, 0};
        }

        // 组输出：GroupOutput 输入端口 p 的源；回退到子图 outputs[p]。
        std::map<std::uint32_t, Src> outSrc;
        for (std::uint32_t p = 0; p < 4; ++p) {
            if (go) {
                const MGEdge* e = edgeInto(subFlat, go->id, p);
                if (e && idmap.count(e->fromNode))
                    outSrc[p] = {idmap[e->fromNode], e->fromPort};
            }
            if (!outSrc.count(p) && p < subFlat.outputs.size()) {
                const MGEdge& s = subFlat.outputs[p].source;
                if (idmap.count(s.fromNode))
                    outSrc[p] = {idmap[s.fromNode], s.fromPort};
            }
            if (!outSrc.count(p)) {
                MGNode c;
                c.id = idAlloc++;
                c.type = "ConstColor";
                c.params.push_back(MGValue::vec4(glm::vec4(0.0f)));
                out.nodes.push_back(c);
                outSrc[p] = {c.id, 0};
            }
        }

        // 复制子图内部边：把 GroupInput 输出换成外部源，丢弃 GroupOutput 汇边。
        for (const MGEdge& e : subFlat.edges) {
            if (gi && e.fromNode == gi->id) {
                auto is = inSrc.find(e.fromPort);
                auto dm = idmap.find(e.toNode);
                if (is == inSrc.end() || dm == idmap.end()) continue;
                out.edges.push_back({is->second.node, is->second.port,
                                     dm->second, e.toPort});
                continue;
            }
            if (go && e.toNode == go->id) continue;
            auto a = idmap.find(e.fromNode);
            auto b = idmap.find(e.toNode);
            if (a == idmap.end() || b == idmap.end()) continue;
            out.edges.push_back({a->second, e.fromPort, b->second, e.toPort});
        }

        // 重写外部边：删掉指向 gn 的输入边，把从 gn 出发的边接到内部源。
        std::vector<MGEdge> rewritten;
        rewritten.reserve(out.edges.size());
        for (const MGEdge& e : out.edges) {
            if (e.toNode == gn.id) continue;
            if (e.fromNode == gn.id) {
                auto os = outSrc.find(e.fromPort);
                if (os == outSrc.end()) continue;
                rewritten.push_back({os->second.node, os->second.port,
                                     e.toNode, e.toPort});
                continue;
            }
            rewritten.push_back(e);
        }
        out.edges = std::move(rewritten);

        // 输出槽绑定同样要重定向。
        for (MGOutputBinding& o : out.outputs) {
            if (o.source.fromNode != gn.id) continue;
            auto os = outSrc.find(o.source.fromPort);
            if (os != outSrc.end()) {
                o.source.fromNode = os->second.node;
                o.source.fromPort = os->second.port;
            }
        }

        for (const MGNode& n : subFlat.nodes) {
            auto dm = idmap.find(n.id);
            if (dm == idmap.end()) continue;
            MGNode c = n;
            c.id = dm->second;
            out.nodes.push_back(c);
        }

        if (m_stats) {
            ++m_stats->groupsExpanded;
            m_stats->nodesInlined += static_cast<int>(idmap.size());
        }
        return true;
    }
};

// ---- 自检用的子图构造（用 IR 生成 JSON，不手写格式）----
MaterialGraph makeMulGroup() {
    MaterialGraph s;
    s.id = "grp_mul";
    MGNode gi; gi.id = 1; gi.type = "GroupInput";
    MGNode mul; mul.id = 2; mul.type = "MathMultiply";
    mul.params = {MGValue::scalar(2.0f), MGValue::scalar(1.0f)};
    MGNode go; go.id = 3; go.type = "GroupOutput";
    go.params = {MGValue::scalar(0), MGValue::scalar(0),
                 MGValue::scalar(0), MGValue::scalar(0)};
    MGNode out; out.id = 4; out.type = "Output";
    s.nodes = {gi, mul, go, out};
    s.edges = {{1, 0, 2, 0}, {2, 0, 3, 0}};
    return s;
}

void setGroupRef(MaterialGraph& g, std::uint32_t id, const std::string& ref) {
    for (MGNode& n : g.nodes) {
        if (n.id != id) continue;
        if (n.params.empty()) n.params.push_back(MGValue::text(ref));
        else { n.params[0] = MGValue::text(ref); }
        return;
    }
}

bool hasNodeType(const MaterialGraph& g, const char* t) {
    for (const MGNode& n : g.nodes) if (n.type == t) return true;
    return false;
}

std::uint32_t outId(const MaterialGraph& g) {
    for (const MGNode& n : g.nodes) if (n.type == "Output") return n.id;
    return 0;
}

}  // namespace

bool expandMaterialGraphGroups(const MaterialGraph& g, MaterialGraph& flat,
                               std::string* err, MGExpandStats* stats,
                               MGSubgraphResolver resolver) {
    Expander e(err, stats, std::move(resolver));
    if (!e.run(g, flat)) { flat = MaterialGraph{}; return false; }
    return true;
}

int runMaterialGraphGroupSelfTest() {
    int pass = 0, fail = 0;
    const auto check = [&](bool ok, const char* name) {
        if (ok) ++pass;
        else { ++fail; std::printf("MGRAPH-GROUP-FAIL %s\n", name); }
    };

    const std::string subJson = graphToJson(makeMulGroup());

    // 1) 无 Group 的图是恒等展开
    MaterialParamsView p;
    p.roughness = 0.5f;
    MaterialGraph plain = graphFromParams(p, "grp_plain");
    MaterialGraph flat0;
    std::string err;
    check(expandMaterialGraphGroups(plain, flat0, &err) &&
              flat0.nodes.size() == plain.nodes.size(),
          "graph without groups expands identically");

    // 2) 带 Group 的图：接口消除、内部节点内联、边重定向
    MaterialGraph g = graphFromParams(p, "grp_main");
    const std::uint32_t gn = addNodeP2(g, "GroupNode", glm::vec2(0));
    setGroupRef(g, gn, subJson);
    MGValue q = MGValue::scalar(0.25f);
    const std::uint32_t c = addNodeP2(g, "ConstScalar", glm::vec2(0), &q);
    check(connectP2(g, {c, 0, gn, 1}), "const -> group input 0");
    // GroupNode 输出是 Vec4，连到同类型的 BaseColor 槽（typeOk 保持严格，
    // P1 的「Vec4 → Float 必须拒绝」断言不受影响）。
    check(connectP2(g, {gn, 0, outId(g),
                        static_cast<std::uint32_t>(MGSlot_BaseColor)}),
          "group output 0 -> baseColor");

    MGExpandStats st;
    MaterialGraph flat;
    const bool ok = expandMaterialGraphGroups(g, flat, &err, &st);
    check(ok, ("group expands: " + err).c_str());
    if (ok) {
        check(!hasNodeType(flat, "GroupNode") &&
                  !hasNodeType(flat, "GroupInput") &&
                  !hasNodeType(flat, "GroupOutput"),
              "all interface/group nodes eliminated");
        check(hasNodeType(flat, "MathMultiply"), "inner node inlined");
        check(st.groupsExpanded == 1 && st.nodesInlined >= 1,
              "expand stats populated");
        // 内联后的图能编成 GPU program，且含乘法指令
        MGProgram prog;
        std::string perr;
        const bool cok = compileGraphToProgram(flat, prog, &perr);
        check(cok, ("expanded graph compiles: " + perr).c_str());
        if (cok) {
            bool hasMul = false;
            for (const MGInstr& i : prog.instr)
                if (i.op == static_cast<std::uint32_t>(MGOp::Binary) &&
                    i.imm[0] == static_cast<float>(MGFunc2::Mul))
                    hasMul = true;
            check(hasMul, "inlined multiply becomes a VM binary op");
        }
    }

    // 3) 真正的自引用：子图 S 内含一个引用 "self" 的 GroupNode，
    //    resolver("self") 又返回 S 自己 → digest 栈必须在第二层拦下。
    MaterialGraph selfSub = makeMulGroup();
    const std::uint32_t inner = addNodeP2(selfSub, "GroupNode", glm::vec2(0));
    setGroupRef(selfSub, inner, "self");
    const std::string selfJson = graphToJson(selfSub);
    MaterialGraph cyc = graphFromParams(p, "grp_cycle");
    const std::uint32_t cg = addNodeP2(cyc, "GroupNode", glm::vec2(0));
    setGroupRef(cyc, cg, "self");
    MaterialGraph cycFlat;
    std::string cerr;
    const bool cycleOk = expandMaterialGraphGroups(
        cyc, cycFlat, &cerr, nullptr,
        [&](const std::string&, std::string& json) {
            json = selfJson;
            return true;
        });
    check(!cycleOk && cerr.find("recursive") != std::string::npos,
          "recursive group reference rejected");

    // 4) 未解析引用必须报错，不静默吞掉
    MaterialGraph bad = graphFromParams(p, "grp_bad");
    const std::uint32_t bg = addNodeP2(bad, "GroupNode", glm::vec2(0));
    setGroupRef(bad, bg, "assets/groups/missing.mg.json");
    MaterialGraph badFlat;
    std::string berr;
    check(!expandMaterialGraphGroups(bad, badFlat, &berr) &&
              berr.find("cannot resolve") != std::string::npos,
          "unresolvable group reference fails loudly");

    // 5) 同一子图被引用两次走缓存
    MaterialGraph twice = graphFromParams(p, "grp_twice");
    const std::uint32_t a1 = addNodeP2(twice, "GroupNode", glm::vec2(0));
    const std::uint32_t a2 = addNodeP2(twice, "GroupNode", glm::vec2(1));
    setGroupRef(twice, a1, subJson);
    setGroupRef(twice, a2, subJson);
    MGExpandStats st2;
    MaterialGraph twiceFlat;
    const bool tok = expandMaterialGraphGroups(twice, twiceFlat, &err, &st2);
    check(tok && st2.groupsExpanded == 2, "two group instances both expanded");
    check(tok && st2.cacheHits >= 1, "subgraph digest cache hit");

    std::printf("MGRAPH-GROUP-SUMMARY pass=%d fail=%d\n", pass, fail);
    return fail;
}

}  // namespace materialgraph
