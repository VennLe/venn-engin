#include "material/MaterialGraph.h"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

namespace materialgraph {
namespace {

int g_pass = 0;
int g_fail = 0;

void check(bool ok, const char* what) {
    if (ok) ++g_pass;
    else {
        ++g_fail;
        std::printf("MGRAPH-FAIL %s\n", what);
    }
}

std::string readFile(const std::filesystem::path& p) {
    std::ifstream f(p, std::ios::binary);
    if (!f) return std::string();
    std::ostringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

// 一份带全部边界差异的参数：玻璃的半透、skin 着色模型、纯金属、
// 带三张贴图的 library 材质、非整的 alphaCutoff / 双面。
std::vector<MaterialParamsView> sampleParams() {
    std::vector<MaterialParamsView> v;
    v.push_back(MaterialParamsView{});                       // 全默认

    MaterialParamsView glass;
    glass.baseColor = glm::vec4(0.9f, 0.95f, 1.0f, 0.35f);
    glass.alphaMode = "blend";
    glass.roughness = 0.08f;
    v.push_back(glass);

    MaterialParamsView skin;
    skin.shadingModel = "skin";
    skin.baseColor = glm::vec4(0.98f, 0.81f, 0.74f, 1.0f);
    v.push_back(skin);

    MaterialParamsView metal;
    metal.metallic = 1.0f;
    metal.roughness = 0.22f;
    v.push_back(metal);

    MaterialParamsView lib;
    lib.ao = 0.995f;
    lib.roughness = 0.935f;
    lib.albedo = "textures/materials/concrete_moss/concrete_moss_diff.jpg";
    lib.normal = "textures/materials/concrete_moss/concrete_moss_nor_gl.jpg";
    lib.orm    = "textures/materials/concrete_moss/concrete_moss_arm.jpg";
    v.push_back(lib);

    MaterialParamsView odd;
    odd.alphaCutoff = 0.123456f;
    odd.doubleSided = true;
    odd.emissive = glm::vec3(0.25f, 0.5f, 1.75f);
    odd.alphaMode = "mask";
    odd.shadingModel = "toon";
    v.push_back(odd);
    return v;
}

void testRegistry() {
    check(kMaterialSlotCount == 13, "registry exposes exactly 13 output slots");
    check(nodeDescCount() == kNodeCount, "node descriptor count matches X-macro");
    for (std::size_t i = 0; i < kMaterialSlotCount; ++i) {
        const MGSlot s = static_cast<MGSlot>(i);
        MGSlot back = MGSlot_BaseColor;
        check(slotFromName(slotName(s), back) && back == s,
              "slot name roundtrips");
    }
    const MGNodeDesc& out = outputNodeDesc();
    check(out.inputs.size() == kMaterialSlotCount,
          "Output node has one input per whitelisted slot");
    bool typesMatch = true;
    for (std::size_t i = 0; i < kMaterialSlotCount; ++i)
        if (out.inputs[i].type != slotType(static_cast<MGSlot>(i)))
            typesMatch = false;
    check(typesMatch, "Output port types match the slot table");
    check(findNodeDesc("Output") != nullptr &&
          findNodeDesc("NoSuchNode") == nullptr,
          "findNodeDesc resolves known keys only");
    check(findNodeDesc("VertexOffset")->stage == MGStage::Vertex,
          "P4 sentinel vertex node is registered");
    check(kMaxNodes == 256 && kMaxTextureNodes == 11,
          "node/texture budget constants are pinned");
}

void testValidation(const MaterialGraph& base) {
    check(validateGraph(base).ok, "generated equivalent graph is valid");
    check(base.nodes.size() == kMaterialSlotCount + 1 &&
              base.edges.size() == kMaterialSlotCount &&
              base.outputs.size() == kMaterialSlotCount,
          "params -> graph produces 14 nodes / 13 edges / 13 bindings");
    check(graphCost(base) == static_cast<int>(kMaterialSlotCount),
          "graph cost is the sum of constant-node weights");

    MaterialGraph dup = base;
    dup.nodes.push_back(dup.nodes[0]);
    check(validateGraph(dup).has("duplicate_id"), "duplicate node id rejected");

    MaterialGraph unknown = base;
    unknown.nodes[0].type = "NoSuchNode";
    check(validateGraph(unknown).has("unknown_node"), "unknown node type rejected");

    MaterialGraph badPort = base;
    badPort.edges[0].toPort = 99;
    check(validateGraph(badPort).has("port_out_of_range"),
          "out-of-range port rejected");

    MaterialGraph conflict = base;
    conflict.edges.push_back(conflict.edges[0]);
    check(validateGraph(conflict).has("port_conflict"),
          "two edges into one port rejected");

    MaterialGraph wrongType = base;
    wrongType.nodes[0].type = "ConstString";
    check(validateGraph(wrongType).has("type_mismatch"),
          "String -> Vec4 connection rejected");

    MaterialGraph missing = base;
    missing.edges.erase(missing.edges.begin());
    check(validateGraph(missing).has("missing_input") &&
              validateGraph(missing).has("unbound_output"),
          "missing edge fails both input and output binding");

    MaterialGraph badSlot = base;
    badSlot.outputs[0].slot = static_cast<MGSlot>(99);
    check(validateGraph(badSlot).has("unknown_slot"),
          "custom output slot rejected");

    MaterialGraph badVersion = base;
    badVersion.version = 7;
    badVersion.generator = 0;
    const MGValidation bv = validateGraph(badVersion);
    check(bv.has("bad_version") && bv.has("bad_generator"),
          "version / generator drift rejected");

    MaterialGraph vertex = base;
    MGNode vn;
    vn.id = 900;
    vn.type = "VertexOffset";
    vertex.nodes.push_back(vn);
    check(validateGraph(vertex).has("vertex_stage"),
          "vertex-stage node rejected in P0~P2");

    MaterialGraph cyclic = base;
    MGNode a; a.id = 901; a.type = "Add";
    MGNode b; b.id = 902; b.type = "Add";
    cyclic.nodes.push_back(a);
    cyclic.nodes.push_back(b);
    cyclic.edges.push_back(MGEdge{901, 0, 902, 0});
    cyclic.edges.push_back(MGEdge{902, 0, 901, 0});
    check(validateGraph(cyclic).has("cycle"), "cycle rejected by Kahn check");
}

void testDigestAndJson(const MaterialGraph& base) {
    const std::uint64_t d0 = graphDigest(base);
    check(d0 != 0, "digest is non-trivial");

    MaterialGraph visual = base;
    for (MGNode& n : visual.nodes) {
        n.pos.x += 137.0f;
        n.pos.y -= 42.0f;
        n.comment = "just a note";
        n.collapsed = true;
    }
    visual.meta = "different author / tags";
    check(graphDigest(visual) == d0,
          "pos / comment / collapsed / meta do not change digest");
    check(canonicalJson(visual) == canonicalJson(base),
          "canonical JSON strips all visual fields");

    MaterialGraph constant = base;
    constant.nodes[0].params[0].f[0] += 0.25f;
    check(graphDigest(constant) != d0, "constant change changes digest");

    MaterialGraph edge = base;
    edge.edges.erase(edge.edges.begin());
    check(graphDigest(edge) != d0, "edge change changes digest");

    MaterialGraph extra = base;
    MGNode x; x.id = 800; x.type = "ConstScalar";
    x.params.push_back(MGValue::scalar(1.0f));
    extra.nodes.push_back(x);
    check(graphDigest(extra) != d0, "node addition changes digest");

    check(graphDigestHex(base).size() == 16, "digest hex is 16 lowercase chars");

    const std::string full = graphToJson(base);
    MaterialGraph rt;
    check(graphFromJson(full, rt), "graphFromJson accepts graphToJson output");
    check(graphToJson(rt) == full, "graph JSON roundtrip is byte-exact");
    check(validateGraph(rt).ok, "roundtripped graph stays valid");
    check(graphDigest(rt) == d0, "roundtrip preserves digest");

    MaterialGraph bad;
    check(!graphFromJson("{not json", bad), "graphFromJson rejects broken JSON");
}

void testMigration() {
    std::string legacy =
        "{\"id\":\"legacy\",\"nodes\":[],\"edges\":[],\"outputs\":[]}";
    check(migrateGraphJson(legacy, 0), "v0 -> v1 migration succeeds");
    MaterialGraph g;
    check(graphFromJson(legacy, g) && g.version == kMaterialGraphVersion &&
              g.generator == kGeneratorVersion && g.id == "legacy",
          "migrated JSON carries version / generator / id");

    std::string v1 = "{\"version\":1,\"generator\":1,\"nodes\":[]}";
    const std::string before = v1;
    check(migrateGraphJson(v1, 1) && v1 == before,
          "v1 migration is an identity");
    check(!migrateGraphJson(v1, 2), "unknown future version is refused");

    std::string broken = "{oops";
    check(!migrateGraphJson(broken, 0), "broken legacy JSON is refused");
}

void testParamsRoundtrip() {
    const std::vector<MaterialParamsView> samples = sampleParams();
    for (std::size_t i = 0; i < samples.size(); ++i) {
        const MaterialParamsView& p = samples[i];
        const MaterialGraph g = graphFromParams(p, "sample");
        MaterialParamsView back;
        const bool ok = validateGraph(g).ok && paramsFromGraph(g, back) &&
                        paramsToCanonicalJson(p) == paramsToCanonicalJson(back);
        check(ok, "params -> graph -> params is bit-exact");
    }

    // .vmat -> ParamsView 的可选字段回退与贴图槽读取。
    const char* kVmat =
        "{\"type\":\"material\",\"version\":1,\"id\":\"materials/crate\","
        "\"baseColor\":[0.52,0.36,0.2,1.0],\"metallic\":0.0,"
        "\"roughness\":0.75,\"emissive\":[0.0,0.0,0.0],"
        "\"normalScale\":1.0,\"ao\":1.0,\"alphaCutoff\":0.5,"
        "\"alphaMode\":\"opaque\",\"shadingModel\":\"default\","
        "\"doubleSided\":false,"
        "\"albedo\":{\"kind\":\"file\",\"path\":\"textures/a.png\"}}";
    MaterialParamsView p;
    check(paramsFromVmatJson(kVmat, p) &&
              p.baseColor.x == 0.52f && p.roughness == 0.75f &&
              p.albedo == "textures/a.png" && p.normal.empty(),
          "paramsFromVmatJson reads scalars / optional texture slots");
    check(!paramsFromVmatJson("{\"type\":\"mesh\"}", p),
          "paramsFromVmatJson rejects a non-material document");

    const MaterialGraph g = graphFromParams(p, "materials/crate");
    MaterialParamsView back;
    check(paramsFromGraph(g, back) &&
              paramsToCanonicalJson(p) == paramsToCanonicalJson(back),
          "vmat -> params -> graph -> params is bit-exact");
}

// ------------------------------------------------------------
// 真资产证据：扫 build/bin/assets/materials 下全部 .vmat。
// 每个文件都走一遍 file -> ParamsView -> graph -> ParamsView 并打印
// 一行，供 tools/verify_material_graph_p0.py 的 B 组核对文件集合。
//
// 目录不存在时**不判自检失败**（自检本身不该依赖构建产物布局），
// 只打一行 MGRAPH-VMAT-DIR missing=1；缺证据由 Python 侧判红。
// ------------------------------------------------------------
void testRealVmatAssets() {
    namespace fs = std::filesystem;
    const fs::path root = fs::path("assets") / "materials";
    if (!fs::is_directory(root)) {
        std::printf("MGRAPH-VMAT-DIR missing=1\n");
        return;
    }
    std::vector<fs::path> files;
    for (const auto& e : fs::recursive_directory_iterator(root)) {
        if (e.is_regular_file() && e.path().extension() == ".vmat")
            files.push_back(e.path());
    }
    std::sort(files.begin(), files.end());
    for (const fs::path& f : files) {
        const std::string text = readFile(f);
        MaterialParamsView p, back;
        bool ok = !text.empty() && paramsFromVmatJson(text, p);
        if (ok) {
            const MaterialGraph g = graphFromParams(p, f.stem().string());
            ok = validateGraph(g).ok && paramsFromGraph(g, back) &&
                 paramsToCanonicalJson(p) == paramsToCanonicalJson(back);
            std::printf("MGRAPH-VMAT rel=%s ok=%d digest=%s\n",
                        f.lexically_relative(root).generic_string().c_str(),
                        ok ? 1 : 0, graphDigestHex(g).c_str());
        } else {
            std::printf("MGRAPH-VMAT rel=%s ok=0 digest=none\n",
                        f.lexically_relative(root).generic_string().c_str());
        }
        check(ok, "real .vmat roundtrips bit-exactly");
    }
    std::printf("MGRAPH-VMAT-COUNT n=%zu\n", files.size());
}

}  // namespace

int runMaterialGraphSelfTest() {
    g_pass = 0;
    g_fail = 0;
    std::printf("MGRAPH selftest\n");

    MaterialParamsView base;
    base.baseColor = glm::vec4(0.52f, 0.36f, 0.2f, 1.0f);
    base.roughness = 0.75f;
    const MaterialGraph g = graphFromParams(base, "materials/crate");

    testRegistry();
    testValidation(g);
    testDigestAndJson(g);
    testMigration();
    testParamsRoundtrip();
    testRealVmatAssets();

    // 刻意不用 "-TOTAL" 后缀：verify_engine_p2.py B/⑤ 与
    // verify_water_flood.py A 组都硬断言 --selftest=p2 恰好 10 行
    // ^[A-Z0-9]+-TOTAL，新增一行 *-TOTAL 会直接判红。
    std::printf("MGRAPH-SUMMARY pass=%d fail=%d\n", g_pass, g_fail);
    return g_fail;
}

}  // namespace materialgraph
