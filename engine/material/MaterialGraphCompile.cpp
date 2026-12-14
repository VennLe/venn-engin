#include "material/MaterialGraphCompile.h"

#include "material/MaterialGraphEdit.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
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
    // P3/P4：闭包 / Shader / Volume 用 Material 类型表达，允许它驱动
    // 任意输出槽（Output 节点据此在 GPU program 里发 Closure 指令）。
    if (from == MGType::Material) return true;
    // Bool 与 Float 在 shader 里都是标量，允许互通。
    if ((from == MGType::Bool && to == MGType::Float) ||
        (from == MGType::Float && to == MGType::Bool)) return true;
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

// ------------------------------------------------------------
// Blender 对齐节点：未连线输入直接取节点上的数值参数。
// 这是「不用单独建 Value 节点」的核心：params[i] 与 inputs[i] 一一对应，
// 属性面板写 params[i]，常量折叠与 GLSL 发射都读同一份数据。
// ------------------------------------------------------------
bool valueToFloats(const MGValue& v, MGType want, float* out) {
    if (want == MGType::String || want == MGType::Texture ||
        want == MGType::Material) return false;
    const int n = components(want);
    if (n <= 0) return false;
    if (want == MGType::Bool) {
        out[0] = v.type == MGType::Bool ? (v.b ? 1.0f : 0.0f) : v.f[0];
        return true;
    }
    const int have = components(v.type);
    if (have <= 0) return false;
    for (int i = 0; i < n; ++i)
        out[i] = have == 1 ? v.f[0] : v.f[std::min(i, have - 1)];
    return true;
}

MGValue floatsToValue(MGType t, const float* f, bool boolean = false) {
    MGValue v;
    v.type = t;
    for (int i = 0; i < 4; ++i) v.f[i] = f[i];
    v.b = boolean;
    return v;
}

bool inlineInput(const MGNode& n, std::size_t port, MGType want, float* out) {
    const int count = components(want);
    for (int i = 0; i < count; ++i) out[i] = 0.0f;
    if (port >= n.params.size()) return true;
    return valueToFloats(n.params[port], want, out);
}

bool evalInput(const MaterialGraph& g,
               const std::map<std::uint32_t, MGValue>& folded,
               const MGNode& n, std::size_t port, MGType want, float* out) {
    const MGEdge* e = incoming(g, n.id, static_cast<std::uint32_t>(port));
    if (e) {
        const auto it = folded.find(e->fromNode);
        if (it == folded.end()) return false;
        return valueToFloats(it->second, want, out);
    }
    return inlineInput(n, port, want, out);
}

float fractf(float x) { return x - std::floor(x); }

float mgHash21(float x, float y) {
    return fractf(std::sin(x * 12.9898f + y * 78.233f) * 43758.5453f);
}

float mgNoise2(float x, float y) {
    const float ix = std::floor(x), iy = std::floor(y);
    const float fx = fractf(x), fy = fractf(y);
    const float ux = fx * fx * (3.0f - 2.0f * fx);
    const float uy = fy * fy * (3.0f - 2.0f * fy);
    const float a = mgHash21(ix, iy);
    const float b = mgHash21(ix + 1.0f, iy);
    const float c = mgHash21(ix, iy + 1.0f);
    const float d = mgHash21(ix + 1.0f, iy + 1.0f);
    return (a + (b - a) * ux) * (1.0f - uy) +
           (c + (d - c) * ux) * uy;
}

void rgbToHsv(float r, float g, float b, float& h, float& s, float& v) {
    const float mx = std::max(r, std::max(g, b));
    const float mn = std::min(r, std::min(g, b));
    const float d = mx - mn;
    v = mx;
    s = mx > 0.0f ? d / mx : 0.0f;
    if (d <= 1e-6f) { h = 0.0f; return; }
    if (mx == r)       h = std::fmod((g - b) / d + 6.0f, 6.0f);
    else if (mx == g)  h = (b - r) / d + 2.0f;
    else               h = (r - g) / d + 4.0f;
    h /= 6.0f;
}

void hsvToRgb(float h, float s, float v, float& r, float& g, float& b) {
    h = fractf(h);
    const float k = [&]{
        const float names[6] = {0.0f, 1.0f, 2.0f, 3.0f, 4.0f, 5.0f};
        for (int i = 0; i < 6; ++i)
            if (h < (i + 1) / 6.0f) return names[i];
        return 0.0f;
    }();
    const float p = v * (1.0f - s);
    const float q = v * (1.0f - s * fractf(k + h * 6.0f - 1.0f));
    const float t = v * (1.0f - s * (1.0f - fractf(k + h * 6.0f)));
    if (k < 1.0f)      { r = v; g = t; b = p; }
    else if (k < 2.0f) { r = q; g = v; b = p; }
    else if (k < 3.0f) { r = p; g = v; b = t; }
    else if (k < 4.0f) { r = p; g = q; b = v; }
    else if (k < 5.0f) { r = t; g = p; b = v; }
    else               { r = v; g = p; b = q; }
}

// 返回 false = 这类节点永远不折叠（多输出 / varying / 资源节点）。
bool foldParityNode(const MaterialGraph& g,
                    const std::map<std::uint32_t, MGValue>& folded,
                    const MGNode& n, MGValue& out) {
    const MGNodeDesc* d = findNodeDesc(n.type);
    if (!d || d->outputs.empty()) return false;
    const MGType want = d->outputs[0].type;

    if (n.type == "ConstVec2") {
        if (n.params.empty()) return false;
        out = n.params[0];
        out.type = MGType::Vec2;
        return true;
    }

    const auto ev = [&](std::size_t p, MGType t, float* dst) {
        return evalInput(g, folded, n, p, t, dst);
    };
    float a[4] = {0, 0, 0, 0}, b[4] = {0, 0, 0, 0}, c[4] = {0, 0, 0, 0};

    if (n.type == "BooleanAnd" || n.type == "BooleanOr" ||
        n.type == "BooleanNot") {
        if (n.type == "BooleanNot") {
            if (!ev(0, MGType::Bool, a)) return false;
            out = MGValue::boolean(a[0] < 0.5f);
        } else {
            if (!ev(0, MGType::Bool, a) || !ev(1, MGType::Bool, b))
                return false;
            out = MGValue::boolean(n.type == "BooleanAnd"
                                       ? (a[0] > 0.5f && b[0] > 0.5f)
                                       : (a[0] > 0.5f || b[0] > 0.5f));
        }
        return true;
    }

    if (want == MGType::Bool) return false;

    const bool isFloat = want == MGType::Float;
    const int count = isFloat ? 1 : components(want);
    if (count <= 0) return false;

    if (n.type == "MathAdd" || n.type == "MathSubtract" ||
        n.type == "MathMultiply" || n.type == "MathDivide" ||
        n.type == "MathPower" || n.type == "MathMin" ||
        n.type == "MathMax" || n.type == "MathStep") {
        if (!ev(0, MGType::Float, a) || !ev(1, MGType::Float, b))
            return false;
        float r = 0.0f;
        if (n.type == "MathAdd")            r = a[0] + b[0];
        else if (n.type == "MathSubtract")  r = a[0] - b[0];
        else if (n.type == "MathMultiply")  r = a[0] * b[0];
        else if (n.type == "MathDivide")    r = std::abs(b[0]) < 1e-8f ? 0.0f : a[0] / b[0];
        else if (n.type == "MathPower")     r = std::pow(std::max(0.0f, a[0]), b[0]);
        else if (n.type == "MathMin")       r = std::min(a[0], b[0]);
        else if (n.type == "MathMax")       r = std::max(a[0], b[0]);
        else                                r = b[0] >= a[0] ? 1.0f : 0.0f;
        out = floatsToValue(want, &r);
        return true;
    }
    if (n.type == "MathSqrt" || n.type == "MathAbs" ||
        n.type == "MathFloor" || n.type == "MathCeil" ||
        n.type == "MathRound" || n.type == "MathSine" ||
        n.type == "MathCosine" || n.type == "MathTangent" ||
        n.type == "MathLog" || n.type == "MathExp" ||
        n.type == "MathSign" || n.type == "RgbToBw" ||
        n.type == "VectorLength") {
        const MGType src = n.type == "RgbToBw" || n.type == "VectorLength"
                               ? MGType::Vec3 : MGType::Float;
        if (!ev(0, src, a)) return false;
        float r = 0.0f;
        if (n.type == "MathSqrt")       r = std::sqrt(std::max(0.0f, a[0]));
        else if (n.type == "MathAbs")   r = std::abs(a[0]);
        else if (n.type == "MathFloor") r = std::floor(a[0]);
        else if (n.type == "MathCeil")  r = std::ceil(a[0]);
        else if (n.type == "MathRound") r = std::round(a[0]);
        else if (n.type == "MathSine")  r = std::sin(a[0]);
        else if (n.type == "MathCosine")r = std::cos(a[0]);
        else if (n.type == "MathTangent")r = std::tan(a[0]);
        else if (n.type == "MathLog")   r = std::log(std::max(1e-6f, a[0]));
        else if (n.type == "MathExp")   r = std::exp(a[0]);
        else if (n.type == "MathSign")  r = a[0] > 0.0f ? 1.0f : (a[0] < 0.0f ? -1.0f : 0.0f);
        else if (n.type == "VectorLength") r = std::sqrt(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]);
        else r = 0.2126f * a[0] + 0.7152f * a[1] + 0.0722f * a[2];
        out = floatsToValue(want, &r);
        return true;
    }
    if (n.type == "MathModulo") {
        if (!ev(0, MGType::Float, a) || !ev(1, MGType::Float, b)) return false;
        float r = std::abs(b[0]) < 1e-8f ? 0.0f : std::fmod(a[0], b[0]);
        out = floatsToValue(want, &r);
        return true;
    }
    if (n.type == "MathClamp" || n.type == "MathSmoothstep" ||
        n.type == "MathMix") {
        if (!ev(0, MGType::Float, a) || !ev(1, MGType::Float, b) ||
            !ev(2, MGType::Float, c)) return false;
        float r = 0.0f;
        if (n.type == "MathClamp") {
            r = std::max(b[0], std::min(c[0], a[0]));
        } else if (n.type == "MathSmoothstep") {
            // ports: a=Edge0, b=Edge1, c=Value. Keep CPU fold in sync
            // with GLSL smoothstep(edge0, edge1, value).
            const float t = std::abs(b[0] - a[0]) < 1e-8f
                                ? 0.0f : (c[0] - a[0]) / (b[0] - a[0]);
            const float s = std::max(0.0f, std::min(1.0f, t));
            r = s * s * (3.0f - 2.0f * s);
        } else {
            r = a[0] + (b[0] - a[0]) * c[0];
        }
        out = floatsToValue(want, &r);
        return true;
    }
    if (n.type == "MathMapRange") {
        float d[4] = {0, 0, 0, 0}, e[4] = {0, 0, 0, 0};
        if (!ev(0, MGType::Float, a) || !ev(1, MGType::Float, b) ||
            !ev(2, MGType::Float, c) || !ev(3, MGType::Float, d) ||
            !ev(4, MGType::Float, e)) return false;
        const float den = c[0] - b[0];
        const float t = std::abs(den) < 1e-8f ? 0.0f : (a[0] - b[0]) / den;
        float r = d[0] + (e[0] - d[0]) * t;
        out = floatsToValue(want, &r);
        return true;
    }
    if (n.type == "MathLessThan" || n.type == "MathGreaterThan") {
        if (!ev(0, MGType::Float, a) || !ev(1, MGType::Float, b))
            return false;
        const float r = n.type == "MathLessThan"
                            ? (a[0] < b[0] ? 1.0f : 0.0f)
                            : (a[0] > b[0] ? 1.0f : 0.0f);
        out = floatsToValue(want, &r);
        return true;
    }
    if (n.type == "MathCompare") {
        if (!ev(0, MGType::Float, a) || !ev(1, MGType::Float, b) ||
            !ev(2, MGType::Float, c)) return false;
        const float r = std::abs(a[0] - b[0]) <= std::max(0.0f, c[0])
                            ? 1.0f : 0.0f;
        out = floatsToValue(want, &r);
        return true;
    }

    if (n.type == "ColorRamp") {
        if (!ev(0, MGType::Float, a) || !ev(1, MGType::Vec3, b) ||
            !ev(2, MGType::Vec3, c)) return false;
        const float t = std::max(0.0f, std::min(1.0f, a[0]));
        float r[4] = {0, 0, 0, 0};
        for (int i = 0; i < 3; ++i) r[i] = b[i] + (c[i] - b[i]) * t;
        out = floatsToValue(want, r);
        return true;
    }
    if (n.type == "VectorAdd" || n.type == "VectorSubtract" ||
        n.type == "VectorMultiply" || n.type == "VectorMix" ||
        n.type == "ColorMix") {
        if (!ev(0, MGType::Vec3, a) || !ev(1, MGType::Vec3, b))
            return false;
        float t = 0.5f;
        const bool hasT = n.type == "VectorMix" || n.type == "ColorMix";
        if (hasT && !ev(2, MGType::Float, &t)) return false;
        t = std::max(0.0f, std::min(1.0f, t));
        float r[4] = {0, 0, 0, 0};
        for (int i = 0; i < 3; ++i) {
            if (n.type == "VectorAdd")          r[i] = a[i] + b[i];
            else if (n.type == "VectorSubtract") r[i] = a[i] - b[i];
            else if (n.type == "VectorMultiply") r[i] = a[i] * b[i];
            else                                 r[i] = a[i] + (b[i] - a[i]) * t;
        }
        out = floatsToValue(want, r);
        return true;
    }
    if (n.type == "VectorScale") {
        if (!ev(0, MGType::Vec3, a) || !ev(1, MGType::Float, b)) return false;
        float r[4] = {a[0] * b[0], a[1] * b[0], a[2] * b[0], 0};
        out = floatsToValue(want, r);
        return true;
    }
    if (n.type == "VectorDot" || n.type == "VectorCross" ||
        n.type == "VectorDistance") {
        if (!ev(0, MGType::Vec3, a) || !ev(1, MGType::Vec3, b)) return false;
        float r[4] = {0, 0, 0, 0};
        if (n.type == "VectorDot") {
            r[0] = a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
        } else if (n.type == "VectorDistance") {
            const float dx = a[0] - b[0], dy = a[1] - b[1], dz = a[2] - b[2];
            r[0] = std::sqrt(dx * dx + dy * dy + dz * dz);
        } else {
            r[0] = a[1] * b[2] - a[2] * b[1];
            r[1] = a[2] * b[0] - a[0] * b[2];
            r[2] = a[0] * b[1] - a[1] * b[0];
        }
        out = floatsToValue(want, r);
        return true;
    }
    if (n.type == "VectorNormalize" || n.type == "VectorReflect") {
        if (!ev(0, MGType::Vec3, a)) return false;
        float r[4] = {a[0], a[1], a[2], 0};
        if (n.type == "VectorNormalize") {
            const float len = std::sqrt(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]);
            const float s = len < 1e-6f ? 0.0f : 1.0f / len;
            r[0] *= s; r[1] *= s; r[2] *= s;
        } else {
            if (!ev(1, MGType::Vec3, b)) return false;
            const float d = 2.0f * (a[0] * b[0] + a[1] * b[1] + a[2] * b[2]);
            r[0] -= d * b[0]; r[1] -= d * b[1]; r[2] -= d * b[2];
        }
        out = floatsToValue(want, r);
        return true;
    }
    if (n.type == "CombineXYZ") {
        if (!ev(0, MGType::Float, a) || !ev(1, MGType::Float, b) ||
            !ev(2, MGType::Float, c)) return false;
        float r[4] = {a[0], b[0], c[0], 0};
        out = floatsToValue(want, r);
        return true;
    }
    if (n.type == "BrightContrast" || n.type == "Gamma" ||
        n.type == "InvertColor") {
        if (!ev(0, MGType::Vec3, a)) return false;
        float k[4] = {0, 0, 0, 0};
        float k2[4] = {0, 0, 0, 0};
        if (!ev(1, MGType::Float, k)) return false;
        if (n.type == "BrightContrast" && !ev(2, MGType::Float, k2))
            return false;
        float r[4] = {0, 0, 0, 0};
        for (int i = 0; i < 3; ++i) {
            if (n.type == "BrightContrast")
                // ports: c, k=Bright (additive), k2=Contrast (scale).
                r[i] = (a[i] - 0.5f) * (1.0f + k2[0]) + 0.5f + k[0];
            else if (n.type == "Gamma")
                r[i] = std::pow(std::max(0.0f, a[i]),
                                1.0f / std::max(0.001f, k[0]));
            else {
                const float f = std::max(0.0f, std::min(1.0f, k[0]));
                r[i] = a[i] + ((1.0f - a[i]) - a[i]) * f;
            }
        }
        out = floatsToValue(want, r);
        return true;
    }
    if (n.type == "HueSaturation") {
        float d[4] = {0, 0, 0, 0};
        if (!ev(0, MGType::Vec3, a) || !ev(1, MGType::Float, b) ||
            !ev(2, MGType::Float, c) || !ev(3, MGType::Float, d))
            return false;
        float h = 0.0f, s = 0.0f, v = 0.0f;
        rgbToHsv(a[0], a[1], a[2], h, s, v);
        h = fractf(h + b[0]);
        s = std::max(0.0f, std::min(1.0f, s * c[0]));
        v = std::max(0.0f, v * d[0]);
        float r[4] = {0, 0, 0, 0};
        hsvToRgb(h, s, v, r[0], r[1], r[2]);
        out = floatsToValue(want, r);
        return true;
    }

    if (n.type == "ColorRampMulti") {
        if (n.params.size() < 8) return false;
        float x[4] = {0, 0, 0, 0};
        if (!ev(0, MGType::Float, x)) return false;
        const float t = std::max(0.0f, std::min(1.0f, x[0]));
        float p1 = std::max(0.0f, std::min(1.0f, n.params[2].f[0]));
        float p2 = std::max(p1 + 1e-3f,
                            std::min(1.0f, n.params[4].f[0]));
        float p3 = std::max(p2 + 1e-3f,
                            std::min(1.0f, n.params[6].f[0]));
        p2 = std::min(p2, 1.0f);
        p3 = std::min(p3, 1.0f);
        float r[4] = {0, 0, 0, 0};
        for (int i = 0; i < 3; ++i) {
            const float c0 = n.params[1].f[i], c1 = n.params[3].f[i];
            const float c2 = n.params[5].f[i], c3 = n.params[7].f[i];
            float v = c0 + (c1 - c0) * std::max(0.0f, std::min(1.0f,
                      t / std::max(p1, 1e-3f)));
            v += (c2 - v) * std::max(0.0f, std::min(1.0f,
                 (t - p1) / std::max(p2 - p1, 1e-3f)));
            v += (c3 - v) * std::max(0.0f, std::min(1.0f,
                 (t - p2) / std::max(p3 - p2, 1e-3f)));
            r[i] = v;
        }
        out = floatsToValue(want, r);
        return true;
    }
    if (n.type == "FloatCurve" || n.type == "RgbCurve") {
        if (n.params.size() < 5) return false;
        float x[4] = {0, 0, 0, 0};
        if (!ev(0, MGType::Float, x)) return false;
        const float u = std::max(0.0f, std::min(1.0f, x[0])) * 3.0f;
        const int seg = std::min(2, static_cast<int>(u));
        const float f = u - static_cast<float>(seg);
        float r[4] = {0, 0, 0, 0};
        const int count = n.type == "FloatCurve" ? 1 : 3;
        for (int i = 0; i < count; ++i) {
            const float a = n.params[static_cast<std::size_t>(seg + 1)].f[i];
            const float b = n.params[static_cast<std::size_t>(seg + 2)].f[i];
            r[i] = a + (b - a) * f;
        }
        out = floatsToValue(want, r);
        return true;
    }
    if (n.type == "MenuSwitchFloat" || n.type == "IndexSwitchFloat") {
        float sel[4] = {0, 0, 0, 0};
        if (!ev(4, MGType::Float, sel)) return false;
        const int idx = std::max(0, std::min(3,
                           static_cast<int>(std::floor(sel[0]))));
        float v[4] = {0, 0, 0, 0};
        if (!ev(static_cast<std::size_t>(idx), MGType::Float, v)) return false;
        out = floatsToValue(want, v);
        return true;
    }
    return false;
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
        } else {
            MGValue parity;
            if (foldParityNode(g, r.folded, *n, parity))
                r.folded[id] = std::move(parity);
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

std::string glslLiteral(const MGValue& v, MGType want) {
    if (want == MGType::Bool)
        return (v.type == MGType::Bool ? v.b : v.f[0] > 0.5f) ? "true"
                                                             : "false";
    if (want == MGType::Float)
        return glslFloat(v.type == MGType::Bool ? (v.b ? 1.0f : 0.0f)
                                                : v.f[0]);
    const int n = components(want);
    const char* ty = want == MGType::Vec2 ? "vec2"
                   : want == MGType::Vec3 ? "vec3"
                                          : "vec4";
    const int have = components(v.type);
    const float seed[4] = {v.f[0], v.f[1], v.f[2], v.f[3]};
    std::ostringstream ss;
    ss << ty << "(";
    for (int i = 0; i < n; ++i) {
        if (i) ss << ", ";
        ss << glslFloat(have == 1 ? seed[0] : seed[std::min(i, have - 1)]);
    }
    ss << ")";
    return ss.str();
}

std::string zeroLiteral(MGType want) {
    MGValue zero;
    zero.type = want;
    return glslLiteral(zero, want);
}

std::string glslCast(const std::string& expr, MGType want) {
    if (want == MGType::Bool) return "bool(" + expr + ")";
    if (want == MGType::Float) return "float(" + expr + ")";
    if (want == MGType::Vec2)  return "vec2(" + expr + ")";
    if (want == MGType::Vec3)  return "vec3(" + expr + ")";
    if (want == MGType::Vec4)  return "vec4(" + expr + ")";
    return expr;
}

// 多输出节点的第 N 个端口要有独立变量名，否则 Color / Fac 会互相踩。
std::string outputVar(const MGNode& n, std::uint32_t port) {
    const std::string v = varName(n.id);
    const std::string& t = n.type;
    if (t == "TextureSample")
        return v + (port == 1 ? "_r" : "_rgba");
    if (t == "SeparateXYZ") {
        const char* names[3] = {"_x", "_y", "_z"};
        return v + names[std::min<std::uint32_t>(port, 2)];
    }
    if (t == "TextureCoordinate") {
        const char* names[3] = {"_uv", "_position", "_normal"};
        return v + names[std::min<std::uint32_t>(port, 2)];
    }
    if (t == "Geometry") {
        const char* names[3] = {"_position", "_normal", "_view"};
        return v + names[std::min<std::uint32_t>(port, 2)];
    }
    if (t == "UvMap") return v + "_uv";
    if (t == "LightFalloff") {
        const char* names[3] = {"_constant", "_linear", "_quadratic"};
        return v + names[std::min<std::uint32_t>(port, 2)];
    }
    if (t == "NoiseTexture" || t == "CheckerTexture" ||
        t == "GradientTexture" || t == "WaveTexture" ||
        t == "VoronoiTexture" || t == "WhiteNoiseTexture" ||
        t == "BrickTexture")
        return v + (port == 1 ? "_fac" : "_color");
    return v;
}

bool hasInlineParams(const std::string& type) {
    if (isFoldableNodeType(type) || type == "Output") return false;
    const MGNodeDesc* d = findNodeDesc(type);
    return d && !d->inputs.empty();
}

// Blender 风格：输入端口没连线时直接读节点上的内联数值。
std::string portExpr(const MaterialGraph& g, const MGNode& n,
                     std::uint32_t port, MGType want) {
    const MGEdge* e = incoming(g, n.id, port);
    if (e) {
        const MGNode* src = findNode(g, e->fromNode);
        if (src) return glslCast(outputVar(*src, e->fromPort), want);
    }
    if (port < n.params.size()) return glslLiteral(n.params[port], want);
    return zeroLiteral(want);
}

bool needsHelper(const std::string& type) {
    return type == "NoiseTexture" || type == "CheckerTexture" ||
           type == "GradientTexture" || type == "WaveTexture" ||
           type == "VoronoiTexture" || type == "WhiteNoiseTexture" ||
           type == "BrickTexture" || type == "HueSaturation" ||
           type == "RgbToBw" || type == "ColorRamp" ||
           type == "MathModulo";
}

// 只声明函数，不声明任何 set / binding / 资源，符合 Unit-1 合法化规则。
const char* kBlenderHelpers = R"MGHELP(
float mgFract(float x) { return x - floor(x); }
float mgFmod(float a, float b) {
    return abs(b) < 1e-6 ? 0.0 : a - b * trunc(a / b);
}
float mgHash21(vec2 p) {
    return mgFract(sin(dot(p, vec2(12.9898, 78.233))) * 43758.5453);
}
float mgNoise2(vec2 p) {
    vec2 i = floor(p), f = mgFract(p);
    vec2 u = f * f * (3.0 - 2.0 * f);
    return mix(mix(mgHash21(i), mgHash21(i + vec2(1.0, 0.0)), u.x),
               mix(mgHash21(i + vec2(0.0, 1.0)),
                   mgHash21(i + vec2(1.0)), u.x), u.y);
}
vec3 mgPalette(float t) {
    return 0.5 + 0.5 * cos(6.2831853 * (vec3(0.0, 0.33, 0.67) + t));
}
vec3 mgRgb2Hsv(vec3 c) {
    vec4 K = vec4(0.0, -1.0 / 3.0, 2.0 / 3.0, -1.0);
    vec4 p = mix(vec4(c.bg, K.wz), vec4(c.gb, K.xy), step(c.b, c.g));
    vec4 q = mix(vec4(p.xyw, c.r), vec4(c.r, p.yzx), step(p.x, c.r));
    float d = q.x - min(q.w, q.y);
    return vec3(abs(q.z + (q.w - q.y) / (6.0 * d + 1e-6)),
                d / (q.x + 1e-6), q.x);
}
vec3 mgHsv2Rgb(vec3 c) {
    vec3 p = abs(mgFract(c.xxx + vec3(0.0, 2.0 / 3.0, 1.0 / 3.0)) * 6.0 - 3.0);
    return c.z * mix(vec3(1.0), clamp(p - 1.0, 0.0, 1.0), c.y);
}
)MGHELP";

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

    const auto input = [&](unsigned port, MGType t) {
        return portExpr(g, *n, port, t);
    };
    const auto f = [&](unsigned port) { return input(port, MGType::Float); };
    const auto v2 = [&](unsigned port) { return input(port, MGType::Vec2); };
    const auto v3 = [&](unsigned port) { return input(port, MGType::Vec3); };

    if (n->type == "Add" || n->type == "Mul") {
        const char* op = n->type == "Add" ? "+" : "*";
        line = "vec3 " + v + " = " + v3(0) + " " + op + " " + v3(1) + ";";
        return true;
    }
    if (n->type == "Lerp") {
        line = "vec3 " + v + " = mix(" + v3(0) + ", " + v3(1) + ", " +
               f(2) + ");";
        return true;
    }
    if (n->type == "Fresnel") {
        line = "float " + v + " = pow(1.0 - clamp(dot(normalize(" + v3(0) +
               "), normalize(" + v3(1) + ")), 0.0, 1.0), clamp(" +
               f(2) + ", 0.001, 128.0));";
        return true;
    }
    if (n->type == "Noise") {
        line = "float " + v + " = fract(sin(dot(" + v2(0) + " * " +
               f(1) + ", vec2(12.9898, 78.233))) * 43758.5453);";
        return true;
    }
    if (n->type == "TextureSample") {
        // 只引用 pbr.frag 已有的 sampler，不声明任何 layout(set=,binding=)。
        line = "vec4 " + v + "_rgba = texture(albedoMap, " + v2(0) + ");\n" +
               "float " + v + "_r = " + v + "_rgba.r;";
        return true;
    }

    if (n->type == "ConstVec2") {
        line = "vec2 " + v + " = " + v2(0) + ";";
        return true;
    }
    if (n->type == "TextureCoordinate") {
        line = "vec2 " + v + "_uv = vUV;\n" +
               "vec3 " + v + "_position = vWorldPos;\n" +
               "vec3 " + v + "_normal = normalize(vNormal);";
        return true;
    }
    if (n->type == "Geometry") {
        line = "vec3 " + v + "_position = vWorldPos;\n" +
               "vec3 " + v + "_normal = normalize(vNormal);\n" +
               "vec3 " + v + "_view = normalize(ubo.camPos.xyz - vWorldPos);";
        return true;
    }

    const char* mathOp = nullptr;
    if (n->type == "MathAdd")       mathOp = "+";
    if (n->type == "MathSubtract")  mathOp = "-";
    if (n->type == "MathMultiply")  mathOp = "*";
    if (n->type == "MathDivide")    mathOp = "/";
    if (mathOp) {
        line = "float " + v + " = " + f(0) + " " + mathOp + " " + f(1) + ";";
        return true;
    }
    const char* mathFn = nullptr;
    if (n->type == "MathPower")        mathFn = "pow";
    else if (n->type == "MathAbs")     mathFn = "abs";
    else if (n->type == "MathSqrt")    mathFn = "sqrt";
    else if (n->type == "MathFloor")   mathFn = "floor";
    else if (n->type == "MathCeil")    mathFn = "ceil";
    else if (n->type == "MathRound")   mathFn = "round";
    else if (n->type == "MathSine")    mathFn = "sin";
    else if (n->type == "MathCosine")  mathFn = "cos";
    else if (n->type == "MathTangent") mathFn = "tan";
    else if (n->type == "MathLog")     mathFn = "log";
    else if (n->type == "MathExp")     mathFn = "exp";
    else if (n->type == "MathSign")    mathFn = "sign";
    if (mathFn) {
        if (std::string(mathFn) == "pow")
            line = "float " + v + " = pow(max(" + f(0) + ", 0.0), " + f(1) + ");";
        else if (std::string(mathFn) == "log")
            line = "float " + v + " = log(max(" + f(0) + ", 1e-6));";
        else if (std::string(mathFn) == "sqrt")
            line = "float " + v + " = sqrt(max(" + f(0) + ", 0.0));";
        else
            line = "float " + v + " = " + mathFn + "(" + f(0) + ");";
        return true;
    }
    if (n->type == "MathMin" || n->type == "MathMax" ||
        n->type == "MathModulo" || n->type == "MathStep" ||
        n->type == "MathSmoothstep" || n->type == "MathMix") {
        const char* fn = n->type == "MathMin"       ? "min"
                       : n->type == "MathMax"       ? "max"
                       : n->type == "MathModulo"    ? "mgFmod"
                       : n->type == "MathStep"      ? "step"
                       : n->type == "MathSmoothstep" ? "smoothstep"
                                                    : "mix";
        line = "float " + v + " = " + fn + "(";
        if (n->type == "MathStep")
            // Blender Step has two ports: Edge, Value.
            line += f(0) + ", " + f(1);
        else if (n->type == "MathSmoothstep" || n->type == "MathMix")
            line += f(0) + ", " + f(1) + ", " + f(2);
        else
            line += f(0) + ", " + f(1);
        line += ");";
        return true;
    }
    if (n->type == "MathClamp") {
        line = "float " + v + " = clamp(" + f(0) + ", " + f(1) + ", " + f(2) + ");";
        return true;
    }
    if (n->type == "MathMapRange") {
        line = "float " + v + "_t = (" + f(0) + " - " + f(1) + ") / max(" +
               f(2) + " - " + f(1) + ", 1e-6);\n" +
               "float " + v + " = mix(" + f(3) + ", " + f(4) + ", " + v + "_t);";
        return true;
    }
    if (n->type == "MathLessThan" || n->type == "MathGreaterThan") {
        const char* op = n->type == "MathLessThan" ? "<" : ">";
        line = "float " + v + " = (" + f(0) + " " + op + " " + f(1) + ") ? 1.0 : 0.0;";
        return true;
    }
    if (n->type == "MathCompare") {
        line = "float " + v + " = (abs(" + f(0) + " - " + f(1) + ") <= max(" +
               f(2) + ", 0.0)) ? 1.0 : 0.0;";
        return true;
    }
    if (n->type == "BooleanAnd" || n->type == "BooleanOr" ||
        n->type == "BooleanNot") {
        const std::string a = "bool(" + input(0, MGType::Bool) + ")";
        const std::string b = "bool(" + input(1, MGType::Bool) + ")";
        line = std::string("bool ") + v + " = " +
               (n->type == "BooleanAnd"   ? a + " && " + b
              : n->type == "BooleanOr"    ? a + " || " + b
                                          : "!" + a) + ";";
        return true;
    }

    const char* vecOp = nullptr;
    if (n->type == "VectorAdd")      vecOp = "+";
    if (n->type == "VectorSubtract") vecOp = "-";
    if (n->type == "VectorMultiply") vecOp = "*";
    if (vecOp) {
        line = "vec3 " + v + " = " + v3(0) + " " + vecOp + " " + v3(1) + ";";
        return true;
    }
    if (n->type == "VectorScale") {
        line = "vec3 " + v + " = " + v3(0) + " * " + f(1) + ";";
        return true;
    }
    if (n->type == "VectorDot" || n->type == "VectorDistance") {
        const char* fn = n->type == "VectorDot" ? "dot" : "distance";
        line = "float " + v + " = " + fn + "(" + v3(0) + ", " + v3(1) + ");";
        return true;
    }
    if (n->type == "VectorCross") {
        line = "vec3 " + v + " = cross(" + v3(0) + ", " + v3(1) + ");";
        return true;
    }
    if (n->type == "VectorLength" || n->type == "VectorNormalize") {
        const char* fn = n->type == "VectorLength" ? "length" : "normalize";
        const char* ty = n->type == "VectorLength" ? "float " : "vec3 ";
        line = std::string(ty) + v + " = " + fn + "(" + v3(0) + ");";
        return true;
    }
    if (n->type == "VectorReflect") {
        line = "vec3 " + v + " = reflect(" + v3(0) + ", " + v3(1) + ");";
        return true;
    }
    if (n->type == "CombineXYZ") {
        line = "vec3 " + v + " = vec3(" + f(0) + ", " + f(1) + ", " + f(2) + ");";
        return true;
    }
    if (n->type == "SeparateXYZ") {
        const std::string src = v3(0);
        line = "vec3 " + v + "_src = " + src + ";\n" +
               "float " + v + "_x = " + v + "_src.x;\n" +
               "float " + v + "_y = " + v + "_src.y;\n" +
               "float " + v + "_z = " + v + "_src.z;";
        return true;
    }
    if (n->type == "VectorMix" || n->type == "ColorMix") {
        line = "vec3 " + v + " = mix(" + v3(0) + ", " + v3(1) + ", " + f(2) + ");";
        return true;
    }
    if (n->type == "ColorRamp") {
        line = "vec3 " + v + " = mix(" + v3(1) + ", " + v3(2) + ", clamp(" +
               f(0) + ", 0.0, 1.0));";
        return true;
    }
    if (n->type == "BrightContrast") {
        line = "vec3 " + v + " = (" + v3(0) + " - 0.5) * (1.0 + " + f(1) +
               ") + 0.5 + " + f(2) + ";";
        return true;
    }
    if (n->type == "Gamma") {
        line = "vec3 " + v + " = pow(max(" + v3(0) + ", 0.0), vec3(1.0 / max(" +
               f(1) + ", 0.001)));";
        return true;
    }
    if (n->type == "InvertColor") {
        line = "vec3 " + v + " = mix(" + v3(0) + ", 1.0 - " + v3(0) + ", clamp(" +
               f(1) + ", 0.0, 1.0));";
        return true;
    }
    if (n->type == "HueSaturation") {
        line = "vec3 " + v + "_hsv = mgRgb2Hsv(" + v3(0) + ");\n" +
               "vec3 " + v + " = mgHsv2Rgb(vec3(mgFract(" + v + "_hsv.x + " +
               f(1) + "), clamp(" + v + "_hsv.y * " + f(2) +
               ", 0.0, 1.0), max(" + v + "_hsv.z * " + f(3) + ", 0.0)));";
        return true;
    }
    if (n->type == "RgbToBw") {
        line = "float " + v + " = dot(" + v3(0) + ", vec3(0.2126, 0.7152, 0.0722));";
        return true;
    }

    const std::string uv = v2(0);
    const std::string scale = f(1);
    if (n->type == "NoiseTexture") {
        // Detail is an octave blend, not a dead knob. The two-octave term
        // stays inside the existing helper set; no new binding is declared.
        line = "vec2 " + v + "_p = " + uv + " * max(" + scale + ", 0.001);\n" +
               "float " + v + "_fac = mix(mgNoise2(" + v + "_p), " +
               "0.5 * mgNoise2(" + v + "_p) + 0.25 * mgNoise2(" + v +
               "_p * 2.0 + vec2(17.0)), clamp(" + f(2) +
               " * 0.25, 0.0, 1.0));\n" +
               "vec3 " + v + "_color = mgPalette(" + v + "_fac);";
        return true;
    }
    if (n->type == "CheckerTexture") {
        line = "vec2 " + v + "_p = floor(" + uv + " * max(" + scale +
               ", 0.001));\n" +
               "float " + v + "_fac = mod(" + v + "_p.x + " + v +
               "_p.y, 2.0);\n" +
               "vec3 " + v + "_color = vec3(" + v + "_fac);";
        return true;
    }
    if (n->type == "GradientTexture") {
        line = "float " + v + "_fac = mgFract(" + uv + ".x * max(" + scale +
               ", 0.001));\n" +
               "vec3 " + v + "_color = vec3(" + v + "_fac);";
        return true;
    }
    if (n->type == "WaveTexture") {
        line = "vec2 " + v + "_p = " + uv + " * max(" + scale + ", 0.001);\n" +
               "float " + v + "_w = sin(" + v + "_p.x + " + f(2) + " * " +
               v + "_p.y);\n" +
               "float " + v + "_fac = 0.5 + 0.5 * " + v + "_w;\n" +
               "vec3 " + v + "_color = vec3(" + v + "_fac);";
        return true;
    }
    if (n->type == "VoronoiTexture") {
        line = "vec2 " + v + "_p = " + uv + " * max(" + scale + ", 0.001);\n" +
               "vec2 " + v + "_i = floor(" + v + "_p);\n" +
               "vec2 " + v + "_f = mgFract(" + v + "_p);\n" +
               "float " + v + "_fac = length(" + v + "_f - vec2(0.5));\n" +
               "vec3 " + v + "_color = mgPalette(" + v + "_fac + mgHash21(" +
               v + "_i));";
        return true;
    }
    if (n->type == "WhiteNoiseTexture") {
        line = "float " + v + "_fac = mgHash21(floor(" + uv + "));\n" +
               "vec3 " + v + "_color = vec3(" + v + "_fac);";
        return true;
    }
    if (n->type == "BrickTexture") {
        line = "vec2 " + v + "_p = " + uv + " * max(" + scale + ", 0.001);\n" +
               "vec2 " + v + "_g = fract(vec2(" + v + "_p.x * 0.5, " + v +
               "_p.y));\n" +
               "vec2 " + v + "_d = min(" + v + "_g, 1.0 - " + v + "_g);\n" +
               "float " + v + "_fac = step(max(" + f(2) + ", 0.0), min(" + v +
               "_d.x, " + v + "_d.y));\n" +
               "vec3 " + v + "_color = mgPalette(" + v + "_p.x * 0.05);";
        return true;
    }

    if (n->type == "UvMap") {
        line = "vec2 " + v + "_uv = vUV;";
        return true;
    }
    if (n->type == "VertexColor") {
        line = "vec4 " + v + " = vColor;";
        return true;
    }
    if (n->type == "LightFalloff") {
        const std::string c = v3(0), s = f(1), d = f(2);
        line = "vec3 " + v + "_constant = " + c + " * " + s + ";\n" +
               "vec3 " + v + "_linear = " + c + " * (" + s + " / max(" +
               d + ", 1e-3));\n" +
               "vec3 " + v + "_quadratic = " + c + " * (" + s +
               " / max(" + d + " * " + d + ", 1e-3));";
        return true;
    }
    if (n->type == "ColorRampMulti") {
        if (n->params.size() < 8) return false;
        const auto lit = [&](std::size_t i, MGType t) {
            return glslLiteral(n->params[i], t);
        };
        line = "float " + v + "_t = clamp(" + f(0) + ", 0.0, 1.0);\n" +
               "float " + v + "_p1 = clamp(" + lit(2, MGType::Float) +
               ", 0.0, 1.0);\n" +
               "float " + v + "_p2 = clamp(max(" + lit(4, MGType::Float) +
               ", " + v + "_p1 + 0.001), 0.0, 1.0);\n" +
               "float " + v + "_p3 = clamp(max(" + lit(6, MGType::Float) +
               ", " + v + "_p2 + 0.001), 0.0, 1.0);\n" +
               "vec3 " + v + "_acc = mix(" + lit(1, MGType::Vec3) + ", " +
               lit(3, MGType::Vec3) + ", clamp(" + v + "_t / max(" + v +
               "_p1, 0.001), 0.0, 1.0));\n" +
               v + "_acc = mix(" + v + "_acc, " + lit(5, MGType::Vec3) +
               ", clamp((" + v + "_t - " + v + "_p1) / max(" + v + "_p2 - " +
               v + "_p1, 0.001), 0.0, 1.0));\n" +
               "vec3 " + v + " = mix(" + v + "_acc, " +
               lit(7, MGType::Vec3) + ", clamp((" + v + "_t - " + v +
               "_p2) / max(" + v + "_p3 - " + v + "_p2, 0.001), 0.0, 1.0));";
        return true;
    }
    if (n->type == "FloatCurve" || n->type == "RgbCurve") {
        if (n->params.size() < 5) return false;
        const bool rgb = n->type == "RgbCurve";
        const MGType pt = rgb ? MGType::Vec3 : MGType::Float;
        const char* ty = rgb ? "vec3 " : "float ";
        const auto lit = [&](std::size_t i) { return glslLiteral(n->params[i], pt); };
        const std::string u = v + "_u";
        line = std::string("float ") + u + " = clamp(" + f(0) +
               ", 0.0, 1.0) * 3.0;\n" + ty + v + " = mix(" + lit(1) + ", " +
               lit(2) + ", clamp(" + u + ", 0.0, 1.0));\n" + v + " = mix(" +
               v + ", " + lit(3) + ", clamp(" + u + " - 1.0, 0.0, 1.0));\n" +
               v + " = mix(" + v + ", " + lit(4) + ", clamp(" + u +
               " - 2.0, 0.0, 1.0));";
        return true;
    }
    if (n->type == "MenuSwitchFloat" || n->type == "IndexSwitchFloat") {
        line = "int " + v + "_i = int(clamp(" + f(4) + ", 0.0, 3.0));\n" +
               "float " + v + " = " + v + "_i == 0 ? " + f(0) + " : (" +
               v + "_i == 1 ? " + f(1) + " : (" + v + "_i == 2 ? " +
               f(2) + " : " + f(3) + "));";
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
    n.params = defaultNodeParams(type);
    if (value) {
        if (n.params.empty()) n.params.push_back(*value);
        else n.params[0] = *value;
    }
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

bool foldP2GraphToParams(const MaterialGraph& g, MaterialParamsView& out) {
    if (!validateGraph(g).ok) return false;
    const MGCompileReport r = optimizeGraph(g);
    if (!r.ok) return false;
    const MGNode* outNode = nullptr;
    for (const MGNode& n : g.nodes)
        if (n.type == "Output") { outNode = &n; break; }
    if (!outNode) return false;

    MaterialParamsView p;
    for (std::uint32_t i = 0; i < kMaterialSlotCount; ++i) {
        const MGEdge* e = incoming(g, outNode->id, i);
        if (!e) return false;
        const auto it = r.folded.find(e->fromNode);
        if (it == r.folded.end()) return false;
        const MGValue& v = it->second;
        const MGSlot s = static_cast<MGSlot>(i);
        switch (s) {
            case MGSlot_BaseColor:
                p.baseColor = glm::vec4(v.f[0], v.f[1], v.f[2],
                                        components(v.type) >= 4 ? v.f[3] : 1.0f);
                break;
            case MGSlot_Emissive:
                p.emissive = glm::vec3(v.f[0], v.f[1], v.f[2]);
                break;
            case MGSlot_Metallic:
                p.metallic = v.type == MGType::Bool ? (v.b ? 1.0f : 0.0f) : v.f[0];
                break;
            case MGSlot_Roughness:
                p.roughness = v.f[0];
                break;
            case MGSlot_NormalScale:
                p.normalScale = v.f[0];
                break;
            case MGSlot_Ao:
                p.ao = v.f[0];
                break;
            case MGSlot_AlphaCutoff:
                p.alphaCutoff = v.f[0];
                break;
            case MGSlot_AlphaMode:
                if (v.type != MGType::String) return false;
                p.alphaMode = v.s;
                break;
            case MGSlot_ShadingModel:
                if (v.type != MGType::String) return false;
                p.shadingModel = v.s;
                break;
            case MGSlot_DoubleSided:
                p.doubleSided = v.type == MGType::Bool ? v.b : v.f[0] > 0.5f;
                break;
            case MGSlot_Albedo:
                if (v.type != MGType::String) return false;
                p.albedo = v.s;
                break;
            case MGSlot_Normal:
                if (v.type != MGType::String) return false;
                p.normal = v.s;
                break;
            case MGSlot_Orm:
                if (v.type != MGType::String) return false;
                p.orm = v.s;
                break;
            default:
                return false;
        }
    }
    out = p;
    return true;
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

    bool wantHelpers = false;
    for (const MGNode& n : g.nodes)
        if (needsHelper(n.type)) wantHelpers = true;
    if (wantHelpers) {
        ss << kBlenderHelpers << "\n";
        // 空首行 + 帮助函数正文 + 收尾空行；后续 #line 必须同步偏移。
        line += static_cast<int>(std::count(kBlenderHelpers,
                                            kBlenderHelpers +
                                                std::strlen(kBlenderHelpers),
                                            '\n')) + 2;
    }

    // 头部 4 行；#line N 的语义是「下一行视为第 N 行」，故 lineMap 记 N。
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
        line += static_cast<int>(std::count(body.begin(), body.end(), '\n')) + 2;
        ++out.nodeCount;
    }

    for (const MGOutputBinding& o : g.outputs) {
        const MGEdge* e = incoming(g, outputNodeId(g),
                                   static_cast<std::uint32_t>(o.slot));
        if (!e) continue;
        const MGType st = slotType(o.slot);
        const MGNode* srcNode = findNode(g, e->fromNode);
        const std::string src = srcNode ? outputVar(*srcNode, e->fromPort)
                                        : varName(e->fromNode);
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
            ss << ty << " mgSlot_" << slotName(o.slot) << " = "
               << glslCast(src, st) << ";\n";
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

// 对全部新增节点做一次机械审计：端口/默认参数数量一致、能生成 GLSL、
// 单输出且非 varying 的节点能折叠回 .vmat。自检不编译 spv，也不碰 shader。
void auditParityNodeTypes() {
#define VENN_MG_AUDIT_KEY(Name, Label, Stage, Cost, In, Out) #Name,
    const char* keys[] = {
        VENN_MATERIAL_NODES(VENN_MG_AUDIT_KEY)
    };
#undef VENN_MG_AUDIT_KEY
    const std::size_t total = sizeof(keys) / sizeof(keys[0]);
    // 13 (P0/P1) + 68 (Unit-1 parity) + 28 (P3/P4 渲染节点)
    // + 2 (P4 子图接口节点 GroupInput / GroupOutput) = 111。
    // 本审计只覆盖前 81 个：P3/P4 节点走 MaterialGraphProgram 的
    // 指令流自检（它们不生成 Unit-1 的 GLSL 片段/折叠，另有一套判据）。
    check(total == 111, "node registry has 111 entries");
    constexpr std::size_t kParityEnd = 81;

    int emitted = 0;
    int folded = 0;
    for (std::size_t i = 13; i < kParityEnd; ++i) {
        const char* key = keys[i];
        const std::string name(key);
        const MGNodeDesc* d = findNodeDesc(key);
        check(d != nullptr, ("audit descriptor: " + name).c_str());
        if (!d || d->outputs.empty()) continue;

        std::size_t extra = 0;
        if (name == "ConstVec2") extra = 1;
        else if (name == "ColorRampMulti") extra = 7;
        else if (name == "FloatCurve" || name == "RgbCurve") extra = 4;
        const std::vector<MGValue> def = defaultNodeParams(key);
        check(def.size() == d->inputs.size() + extra,
              ("audit default param count: " + name).c_str());

        MaterialGraph g = p2BaseGraph();
        const std::uint32_t nid = addNodeP2(g, key, glm::vec2(0.0f));
        check(nid != 0, ("audit add node: " + name).c_str());
        if (!nid) continue;

        const MGType ot = d->outputs[0].type;
        MGSlot slot = MGSlot_Metallic;
        bool needSink = false;
        if (ot == MGType::Vec2)      needSink = true;
        else if (ot == MGType::Vec3) slot = MGSlot_Emissive;
        else if (ot == MGType::Vec4) slot = MGSlot_BaseColor;
        else if (ot == MGType::Bool) slot = MGSlot_DoubleSided;
        else if (ot == MGType::String) slot = MGSlot_AlphaMode;

        bool linked = false;
        if (needSink) {
            const std::uint32_t sink = addNodeP2(g, "NoiseTexture",
                                                 glm::vec2(0.0f));
            linked = connectP2(g, {nid, 0, sink, 0}) &&
                     connectP2(g, {sink, 1, outputNodeId(g),
                                   static_cast<std::uint32_t>(MGSlot_Ao)});
        } else {
            linked = connectP2(g, {nid, 0, outputNodeId(g),
                                   static_cast<std::uint32_t>(slot)});
        }
        check(linked, ("audit output connect: " + name).c_str());

        MGEmittedFragment frag;
        std::string err;
        const bool ok = emitGlslFragment(g, frag, &err);
        check(ok, ("audit GLSL emit: " + name + " " + err).c_str());
        if (ok) ++emitted;

        const bool multi = d->outputs.size() > 1;
        const bool varying =
            name == "TextureCoordinate" || name == "Geometry" ||
            name == "UvMap" || name == "VertexColor" ||
            name == "NoiseTexture" || name == "CheckerTexture" ||
            name == "GradientTexture" || name == "WaveTexture" ||
            name == "VoronoiTexture" || name == "WhiteNoiseTexture" ||
            name == "BrickTexture";
        if (!multi && !varying && !needSink) {
            MaterialParamsView p;
            const bool f = foldP2GraphToParams(g, p);
            check(f, ("audit fold to params: " + name).c_str());
            if (f) ++folded;
        }
    }
    check(emitted == 68, "all 68 added nodes emit GLSL");
    check(folded == 54, "54 single-output inline nodes fold to params");
}

void testBlenderParityNodes() {
    check(nodeDescCount() >= 70, "Blender parity node registry is expanded");
    const char* samples[] = {"MathDivide", "MathSmoothstep", "VectorCross",
                             "SeparateXYZ", "HueSaturation", "NoiseTexture",
                             "BrickTexture", "TextureCoordinate"};
    for (const char* key : samples)
        check(findNodeDesc(key) != nullptr,
              (std::string("registry has ") + key).c_str());

    MaterialGraph g = p2BaseGraph();
    const std::uint32_t mul = addNodeP2(g, "MathMultiply", glm::vec2(0.0f));
    check(mul != 0, "inline MathMultiply added");
    const MGNode* mn = findNode(g, mul);
    check(mn && mn->params.size() == 2, "MathMultiply has two inline params");
    check(mn && std::abs(mn->params[1].f[0] - 1.0f) < 1e-6f,
          "MathMultiply default B is one");
    check(setNodeParamAt(g, mul, 0, MGValue::scalar(0.25f)) &&
              setNodeParamAt(g, mul, 1, MGValue::scalar(0.5f)),
          "inline params can be edited without Value nodes");
    check(connectP2(g, {mul, 0, outputNodeId(g),
                        static_cast<std::uint32_t>(MGSlot_Metallic)}),
          "inline MathMultiply drives Metallic");
    const MGCompileReport rep = optimizeGraph(g);
    const auto fit = rep.folded.find(mul);
    check(fit != rep.folded.end() &&
              std::abs(fit->second.f[0] - 0.125f) < 1e-6f,
          "inline values fold to 0.125");
    MaterialParamsView folded;
    check(foldP2GraphToParams(g, folded) &&
              std::abs(folded.metallic - 0.125f) < 1e-6f,
          "P2 fold writes inline result into .vmat params");
    check(classifyGraphP2(g) == MGCompilePath::FoldToParams,
          "constant inline graph stays on fast path");

    MaterialGraph ramp = p2BaseGraph();
    const std::uint32_t cr = addNodeP2(ramp, "ColorRamp", glm::vec2(0.0f));
    check(cr != 0, "inline ColorRamp added");
    check(connectP2(ramp, {cr, 0, outputNodeId(ramp),
                           static_cast<std::uint32_t>(MGSlot_Emissive)}),
          "inline ColorRamp drives Emissive");
    MaterialParamsView rampParams;
    check(foldP2GraphToParams(ramp, rampParams) &&
              std::abs(rampParams.emissive.r - 0.5f) < 1e-6f,
          "ColorRamp folds Low/High/Fac ports independently");

    MaterialGraph tex = p2BaseGraph();
    const std::uint32_t nz = addNodeP2(tex, "NoiseTexture", glm::vec2(0.0f));
    check(nz != 0, "NoiseTexture added");
    check(connectP2(tex, {nz, 1, outputNodeId(tex),
                          static_cast<std::uint32_t>(MGSlot_Ao)}),
          "Noise Fac drives AO");
    MGEmittedFragment frag;
    std::string err;
    const bool emitted = emitGlslFragment(tex, frag, &err);
    check(emitted, ("NoiseTexture emits GLSL: " + err).c_str());
    check(emitted && frag.glsl.find("mgNoise2") != std::string::npos &&
              frag.glsl.find("mgSlot_ao") != std::string::npos,
          "procedural helpers and Fac slot emitted");
    check(emitted && frag.glsl.find("layout(") == std::string::npos,
          "expanded nodes add no resource bindings");

    MaterialGraph sep = p2BaseGraph();
    const std::uint32_t sxyz = addNodeP2(sep, "SeparateXYZ", glm::vec2(0.0f));
    const MGNode* sn = findNode(sep, sxyz);
    check(sn && sn->params.size() == 1 &&
              sn->params[0].type == MGType::Vec3,
          "SeparateXYZ owns one inline vector");
    check(connectP2(sep, {sxyz, 0, outputNodeId(sep),
                          static_cast<std::uint32_t>(MGSlot_Ao)}),
          "SeparateXYZ.X drives AO");
    MGEmittedFragment sepFrag;
    const bool sepOk = emitGlslFragment(sep, sepFrag, nullptr);
    check(sepOk && sepFrag.glsl.find("_x") != std::string::npos,
          "multi-output node exposes independent ports");

    // ---- 语义回归：CPU 折叠与 GLSL 预览口径必须一致 ----
    const std::uint32_t metallicSlot =
        static_cast<std::uint32_t>(MGSlot_Metallic);
    const std::uint32_t emissiveSlot =
        static_cast<std::uint32_t>(MGSlot_Emissive);

    MaterialGraph stepG = p2BaseGraph();
    const std::uint32_t stepN = addNodeP2(stepG, "MathStep", glm::vec2(0.0f));
    connectP2(stepG, {stepN, 0, outputNodeId(stepG), metallicSlot});
    MGEmittedFragment stepFrag;
    const bool stepOk = emitGlslFragment(stepG, stepFrag, nullptr);
    check(stepOk && stepFrag.glsl.find("= step(") != std::string::npos &&
              stepFrag.glsl.find(", 0.0, 0.0)") == std::string::npos,
          "MathStep emits the two-port GLSL step() call");

    MaterialGraph smG = p2BaseGraph();
    const std::uint32_t smN = addNodeP2(smG, "MathSmoothstep",
                                        glm::vec2(0.0f));
    connectP2(smG, {smN, 0, outputNodeId(smG), metallicSlot});
    MaterialParamsView smP;
    check(foldP2GraphToParams(smG, smP) &&
              std::abs(smP.metallic - 0.5f) < 1e-6f,
          "default MathSmoothstep folds to 0.5 (edge0/edge1/value order)");

    MaterialGraph bcG = p2BaseGraph();
    const std::uint32_t bcN = addNodeP2(bcG, "BrightContrast",
                                        glm::vec2(0.0f));
    const bool bcS0 = setNodeParamAt(bcG, bcN, 0,
                                     MGValue::vec3(glm::vec3(0.3f)));
    const bool bcS1 = setNodeParamAt(bcG, bcN, 1, MGValue::scalar(0.2f));
    const bool bcS2 = setNodeParamAt(bcG, bcN, 2, MGValue::scalar(2.0f));
    check(bcS0 && bcS1 && bcS2, "BrightContrast inline params accepted");
    connectP2(bcG, {bcN, 0, outputNodeId(bcG), emissiveSlot});
    MaterialParamsView bcP;
    const bool bcFold = foldP2GraphToParams(bcG, bcP);
    const MGNode* bcNode = findNode(bcG, bcN);
    char bcDbg[220];
    std::snprintf(bcDbg, sizeof(bcDbg),
                  "Bright/Contrast ports match CPU fold and GLSL "
                  "id=%u set=%d%d%d params=%.3f/%.3f/%.3f fold=%d r=%.6f",
                  bcN, bcS0 ? 1 : 0, bcS1 ? 1 : 0, bcS2 ? 1 : 0,
                  bcNode && bcNode->params.size() > 0
                      ? static_cast<double>(bcNode->params[0].f[0]) : -1.0,
                  bcNode && bcNode->params.size() > 1
                      ? static_cast<double>(bcNode->params[1].f[0]) : -1.0,
                  bcNode && bcNode->params.size() > 2
                      ? static_cast<double>(bcNode->params[2].f[0]) : -1.0,
                  bcFold ? 1 : 0, static_cast<double>(bcP.emissive.r));
    check(bcFold && std::abs(bcP.emissive.r - 0.1f) < 1e-6f, bcDbg);

    MaterialGraph pwG = p2BaseGraph();
    const std::uint32_t pwN = addNodeP2(pwG, "MathPower", glm::vec2(0.0f));
    setNodeParamAt(pwG, pwN, 0, MGValue::scalar(-2.0f));
    setNodeParamAt(pwG, pwN, 1, MGValue::scalar(2.0f));
    connectP2(pwG, {pwN, 0, outputNodeId(pwG), metallicSlot});
    MaterialParamsView pwP;
    check(foldP2GraphToParams(pwG, pwP) &&
              std::abs(pwP.metallic) < 1e-6f,
          "MathPower fold clamps negative base like GLSL");

    MaterialGraph mdG = p2BaseGraph();
    const std::uint32_t mdN = addNodeP2(mdG, "MathModulo", glm::vec2(0.0f));
    setNodeParamAt(mdG, mdN, 0, MGValue::scalar(-3.0f));
    setNodeParamAt(mdG, mdN, 1, MGValue::scalar(2.0f));
    connectP2(mdG, {mdN, 0, outputNodeId(mdG), metallicSlot});
    MaterialParamsView mdP;
    check(foldP2GraphToParams(mdG, mdP) &&
              std::abs(mdP.metallic + 1.0f) < 1e-6f,
          "MathModulo fold uses fmod semantics shared with mgFmod()");

    MaterialGraph geoG = p2BaseGraph();
    const std::uint32_t geoN = addNodeP2(geoG, "Geometry", glm::vec2(0.0f));
    connectP2(geoG, {geoN, 2, outputNodeId(geoG), emissiveSlot});
    MGEmittedFragment geoFrag;
    const bool geoOk = emitGlslFragment(geoG, geoFrag, nullptr);
    check(geoOk && geoFrag.glsl.find("ubo.camPos.xyz") != std::string::npos,
          "Geometry.View resolves through the existing frame UBO");

    check(emitted && frag.glsl.find("_p * 2.0 + vec2(17.0)") !=
                         std::string::npos,
          "NoiseTexture Detail drives the second octave");

    auditParityNodeTypes();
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

    testBlenderParityNodes();

    std::printf("MGRAPH-P2-EVIDENCE p2env=%d classify=%s\n",
                materialGraphP2Enabled() ? 1 : 0,
                compilePathName(classifyGraphP2(fres)));
    std::printf("MGRAPH-P2-SUMMARY pass=%d fail=%d\n", g_pass, g_fail);
    return g_fail;
}

}  // namespace materialgraph
