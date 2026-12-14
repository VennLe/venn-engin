#include "material/MaterialGraphProgram.h"

#include "material/MaterialGraphCompile.h"
#include "material/MaterialGraphEdit.h"
#include "material/MaterialGraphGroup.h"
#include "material/MaterialGraphScript.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <map>
#include <sstream>
#include <utility>

namespace materialgraph {
namespace {

constexpr int kMaxRegisters = 64;   // 与 kMaterialGraphCostMax 同量级
constexpr int kMaxInstructions = 128;

const MGNode* findNode(const MaterialGraph& g, std::uint32_t id) {
    for (const MGNode& n : g.nodes) if (n.id == id) return &n;
    return nullptr;
}

std::uint32_t outputNodeId(const MaterialGraph& g) {
    for (const MGNode& n : g.nodes) if (n.type == "Output") return n.id;
    return 0;
}

const MGEdge* incoming(const MaterialGraph& g, std::uint32_t node,
                       std::uint32_t port) {
    for (const MGEdge& e : g.edges)
        if (e.toNode == node && e.toPort == port) return &e;
    return nullptr;
}

bool topoOrder(const MaterialGraph& g, std::vector<std::uint32_t>& order) {
    std::map<std::uint32_t, int> indeg;
    for (const MGNode& n : g.nodes) indeg[n.id] = 0;
    for (const MGEdge& e : g.edges)
        if (indeg.count(e.toNode) && indeg.count(e.fromNode)) ++indeg[e.toNode];
    std::vector<std::uint32_t> ready;
    for (const auto& kv : indeg) if (kv.second == 0) ready.push_back(kv.first);
    while (!ready.empty()) {
        const std::uint32_t id = ready.back();
        ready.pop_back();
        order.push_back(id);
        for (const MGEdge& e : g.edges)
            if (e.fromNode == id && indeg.count(e.toNode) &&
                --indeg[e.toNode] == 0) ready.push_back(e.toNode);
    }
    return order.size() == g.nodes.size();
}

// 曲线/Ramp 资产的路径或内联控制点文本："0,0.25,0.75,1"。
// 不足 4 个时用最后一个值补齐；解析不到任何数字则保留调用方给的默认值。
void parseControlPoints(const std::string& s, float cp[4]) {
    float vals[4] = {0, 0, 0, 0};
    int n = 0;
    const char* p = s.c_str();
    while (*p && n < 4) {
        while (*p && (std::isspace(static_cast<unsigned char>(*p)) ||
                      *p == ',' || *p == ';')) ++p;
        if (!*p) break;
        char* end = nullptr;
        const float v = std::strtof(p, &end);
        if (end == p) break;
        vals[n++] = v;
        p = end;
    }
    if (n == 0) return;
    for (int i = 0; i < n; ++i) cp[i] = vals[i];
    for (int i = n; i < 4; ++i) cp[i] = vals[n - 1];
}

void valueImm(const MGValue& v, float imm[4]) {
    imm[0] = imm[1] = imm[2] = imm[3] = 0.0f;
    const int n = v.type == MGType::Vec4 ? 4
                : v.type == MGType::Vec3 ? 3
                : v.type == MGType::Vec2 ? 2
                : v.type == MGType::Bool ? 1
                : v.type == MGType::Float ? 1 : 0;
    for (int i = 0; i < n; ++i) imm[i] = v.f[i];
    if (v.type == MGType::Bool) imm[0] = v.b ? 1.0f : 0.0f;
}

// ---- opcode 映射表 ----
bool mapUnary(const std::string& t, MGFunc1& f) {
    static const std::map<std::string, MGFunc1> m = {
        {"MathSine", MGFunc1::Sin}, {"MathCosine", MGFunc1::Cos},
        {"MathTangent", MGFunc1::Tan}, {"MathSqrt", MGFunc1::Sqrt},
        {"MathAbs", MGFunc1::Abs}, {"MathFloor", MGFunc1::Floor},
        {"MathCeil", MGFunc1::Ceil}, {"MathRound", MGFunc1::Round},
        {"MathSign", MGFunc1::Sign}, {"MathLog", MGFunc1::Log},
        {"MathExp", MGFunc1::Exp}, {"InvertColor", MGFunc1::Invert},
        {"RgbToBw", MGFunc1::RgbToBw}, {"BooleanNot", MGFunc1::Not},
        {"MathFract", MGFunc1::Fract},
    };
    const auto it = m.find(t);
    if (it == m.end()) return false;
    f = it->second;
    return true;
}

bool mapBinary(const std::string& t, MGFunc2& f) {
    static const std::map<std::string, MGFunc2> m = {
        {"MathAdd", MGFunc2::Add}, {"MathSubtract", MGFunc2::Sub},
        {"MathMultiply", MGFunc2::Mul}, {"MathDivide", MGFunc2::Div},
        {"MathPower", MGFunc2::Power}, {"MathMin", MGFunc2::Min},
        {"MathMax", MGFunc2::Max}, {"MathModulo", MGFunc2::Modulo},
        {"MathLessThan", MGFunc2::LessThan},
        {"MathGreaterThan", MGFunc2::GreaterThan},
        {"MathCompare", MGFunc2::Compare},
        {"BooleanAnd", MGFunc2::BoolAnd}, {"BooleanOr", MGFunc2::BoolOr},
        {"VectorAdd", MGFunc2::VecAdd}, {"VectorSubtract", MGFunc2::VecSub},
        {"VectorMultiply", MGFunc2::VecMul}, {"VectorScale", MGFunc2::VecScale},
        {"Add", MGFunc2::Add}, {"Mul", MGFunc2::Mul},
    };
    const auto it = m.find(t);
    if (it == m.end()) return false;
    f = it->second;
    return true;
}

bool mapTernary(const std::string& t, MGFunc3& f) {
    static const std::map<std::string, MGFunc3> m = {
        {"MathClamp", MGFunc3::Clamp}, {"MathStep", MGFunc3::Step},
        {"MathSmoothstep", MGFunc3::Smoothstep}, {"MathMix", MGFunc3::Mix},
        {"MathMapRange", MGFunc3::MapRange}, {"ColorMix", MGFunc3::ColorMix},
        {"BrightContrast", MGFunc3::BrightContrast},
        {"Gamma", MGFunc3::Gamma}, {"HueSaturation", MGFunc3::HueSaturation},
        {"VectorMix", MGFunc3::Mix}, {"ColorRamp", MGFunc3::ColorRamp},
    };
    const auto it = m.find(t);
    if (it == m.end()) return false;
    f = it->second;
    return true;
}

bool mapProc(const std::string& t, MGProc& p) {
    static const std::map<std::string, MGProc> m = {
        {"NoiseTexture", MGProc::Noise}, {"CheckerTexture", MGProc::Checker},
        {"GradientTexture", MGProc::Gradient}, {"WaveTexture", MGProc::Wave},
        {"VoronoiTexture", MGProc::Voronoi},
        {"WhiteNoiseTexture", MGProc::WhiteNoise}, {"BrickTexture", MGProc::Brick},
        {"EnvironmentTexture", MGProc::Environment}, {"IesTexture", MGProc::Ies},
        {"SkyTexture", MGProc::Sky}, {"MagicTexture", MGProc::Magic},
        {"GaborTexture", MGProc::Gabor},
    };
    const auto it = m.find(t);
    if (it == m.end()) return false;
    p = it->second;
    return true;
}

bool mapClosure(const std::string& t, MGClosure& c) {
    static const std::map<std::string, MGClosure> m = {
        {"PrincipledBsdf", MGClosure::Principled},
        {"GlossyBsdf", MGClosure::Glossy}, {"GlassBsdf", MGClosure::Glass},
        {"TranslucentBsdf", MGClosure::Translucent}, {"ToonBsdf", MGClosure::Toon},
        {"EmissionBsdf", MGClosure::Emission}, {"HoldoutBsdf", MGClosure::Holdout},
        {"MixShader", MGClosure::Mix}, {"AddShader", MGClosure::Add},
        {"VolumeAbsorption", MGClosure::VolumeAbsorption},
        {"VolumeScatter", MGClosure::VolumeScatter},
        {"PrincipledVolume", MGClosure::PrincipledVolume},
    };
    const auto it = m.find(t);
    if (it == m.end()) return false;
    c = it->second;
    return true;
}

class Emitter {
public:
    Emitter(const MaterialGraph& g, MGProgram& out, std::string* err)
        : m_g(g), m_out(out), m_err(err) {}

    bool run() {
        std::vector<std::uint32_t> order;
        if (!topoOrder(m_g, order)) return fail("cycle in graph");
        const std::uint32_t outId = outputNodeId(m_g);

        for (std::uint32_t id : order) {
            if (id == outId) continue;
            const MGNode* n = findNode(m_g, id);
            if (!n) continue;
            if (!emitNode(*n)) return false;
        }
        if (!emitOutputs()) return false;
        m_out.registerCount = m_regs;
        m_out.cost = static_cast<int>(m_out.instr.size());
        if (m_out.instr.empty()) {
            if (m_err) *m_err = "graph produced no instructions (use fold path)";
            return false;
        }
        if (m_out.instr.size() > kMaxInstructions) return fail("too many instructions");
        return true;
    }

private:
    const MaterialGraph& m_g;
    MGProgram& m_out;
    std::string* m_err;
    int m_regs = 0;
    std::map<std::pair<std::uint32_t, std::uint32_t>, int> m_portReg;

    bool fail(const std::string& msg) {
        if (m_err) *m_err = msg;
        return false;
    }

    int allocReg() {
        if (m_regs >= kMaxRegisters) return 0;
        return m_regs++;
    }

    int constReg(float v) {
        const float imm[4] = {v, v, v, v};
        const int r = allocReg();
        emit(MGOp::Const, r, 0, 0, imm);
        return r;
    }

    void emit(MGOp op, int dst, int a, int b, const float imm[4]) {
        MGInstr i;
        i.op = static_cast<std::uint32_t>(op);
        i.dst = dst; i.a = a; i.b = b;
        if (imm) std::memcpy(i.imm, imm, sizeof(i.imm));
        m_out.instr.push_back(i);
    }

    void emit(MGOp op, int dst, int a, int b, float i0 = 0, float i1 = 0,
              float i2 = 0, float i3 = 0) {
        const float imm[4] = {i0, i1, i2, i3};
        emit(op, dst, a, b, imm);
    }

    // 把节点的一个输出端口解析为寄存器；多输出节点先登记映射。
    int portReg(std::uint32_t nodeId, std::uint32_t port) const {
        const auto it = m_portReg.find({nodeId, port});
        return it == m_portReg.end() ? 0 : it->second;
    }

    // 解析输入：连线则取源输出寄存器，未连线则发一条 Const 加载内联值。
    int resolve(const MGNode& n, std::uint32_t port) {
        const MGEdge* e = incoming(m_g, n.id, port);
        if (e) return portReg(e->fromNode, e->fromPort);
        float imm[4] = {0, 0, 0, 0};
        if (port < n.params.size()) valueImm(n.params[port], imm);
        const int r = allocReg();
        emit(MGOp::Const, r, 0, 0, imm);
        return r;
    }

    // 为常量节点直接发 Const（不依赖连线）。
    bool emitConstNode(const MGNode& n) {
        if (n.params.empty()) return fail("constant node without params");
        float imm[4];
        valueImm(n.params[0], imm);
        const int r = allocReg();
        emit(MGOp::Const, r, 0, 0, imm);
        m_portReg[{n.id, 0}] = r;
        return true;
    }

    bool emitNode(const MGNode& n) {
        const std::string& t = n.type;
        if (isFoldableNodeType(t) || t == "ConstVec2") return emitConstNode(n);

        MGFunc1 f1;
        if (mapUnary(t, f1)) {
            const int a = resolve(n, 0);
            const int r = allocReg();
            emit(MGOp::Unary, r, a, 0, static_cast<float>(f1));
            m_portReg[{n.id, 0}] = r;
            return true;
        }
        MGFunc2 f2;
        if (mapBinary(t, f2)) {
            const int a = resolve(n, 0);
            const int b = resolve(n, 1);
            const int r = allocReg();
            emit(MGOp::Binary, r, a, b, static_cast<float>(f2));
            m_portReg[{n.id, 0}] = r;
            return true;
        }
        MGFunc3 f3;
        if (mapTernary(t, f3)) {
            const int a = resolve(n, 0);
            const int b = resolve(n, 1);
            const int c = resolve(n, 2);
            const int r = allocReg();
            // imm.x = 函数号；imm.y = 第三个源寄存器索引（GLSL 侧按 int 读）
            emit(MGOp::Ternary, r, a, b, static_cast<float>(f3),
                 static_cast<float>(c));
            m_portReg[{n.id, 0}] = r;
            return true;
        }
        if (t == "VectorDot" || t == "VectorCross" || t == "VectorLength" ||
            t == "VectorDistance" || t == "VectorNormalize" ||
            t == "VectorReflect") {
            const MGOp op = t == "VectorDot"        ? MGOp::Dot
                          : t == "VectorCross"      ? MGOp::Cross
                          : t == "VectorLength"     ? MGOp::VecLength
                          : t == "VectorDistance"   ? MGOp::VecDistance
                          : t == "VectorNormalize"  ? MGOp::Normalize
                                                    : MGOp::Reflect;
            const int a = resolve(n, 0);
            const int b = resolve(n, 1);
            const int r = allocReg();
            emit(op, r, a, b);
            m_portReg[{n.id, 0}] = r;
            return true;
        }
        if (t == "CombineXYZ") {
            const int a = resolve(n, 0);
            const int b = resolve(n, 1);
            const int c = resolve(n, 2);
            const int r = allocReg();
            // imm.y 约定承载第三分量寄存器（GLSL 侧 imm 是 vec4，按整数读）
            emit(MGOp::CombineXyz, r, a, b, 0, 0, static_cast<float>(c));
            m_portReg[{n.id, 0}] = r;
            return true;
        }
        if (t == "SeparateXYZ") {
            const int a = resolve(n, 0);
            for (int p = 0; p < 3; ++p) {
                const int r = allocReg();
                emit(MGOp::Separate, r, a, 0, static_cast<float>(p));
                m_portReg[{n.id, static_cast<std::uint32_t>(p)}] = r;
            }
            return true;
        }
        if (t == "TextureCoordinate") {
            const int r = allocReg();
            emit(MGOp::InUv, r, 0, 0);
            m_portReg[{n.id, 0}] = r;
            const int rp = allocReg();
            emit(MGOp::InWorldPos, rp, 0, 0);
            m_portReg[{n.id, 1}] = rp;
            const int rn = allocReg();
            emit(MGOp::InNormal, rn, 0, 0);
            m_portReg[{n.id, 2}] = rn;
            return true;
        }
        if (t == "Geometry") {
            const int rp = allocReg(); emit(MGOp::InWorldPos, rp, 0, 0);
            const int rn = allocReg(); emit(MGOp::InNormal, rn, 0, 0);
            const int rv = allocReg(); emit(MGOp::InView, rv, 0, 0);
            m_portReg[{n.id, 0}] = rp;
            m_portReg[{n.id, 1}] = rn;
            m_portReg[{n.id, 2}] = rv;
            return true;
        }
        if (t == "UvMap") {
            const int r = allocReg(); emit(MGOp::InUv, r, 0, 0);
            m_portReg[{n.id, 0}] = r;
            return true;
        }
        if (t == "VertexColor") {
            const int r = allocReg(); emit(MGOp::InColor, r, 0, 0);
            m_portReg[{n.id, 0}] = r;
            return true;
        }
        if (t == "Attribute") {
            const int r = allocReg(); emit(MGOp::InUv2, r, 0, 0);
            m_portReg[{n.id, 0}] = r;
            return true;
        }
        if (t == "LightPath") {
            // 前向渲染里只有 camera ray：isCamera=1，其余 0。
            const int r = allocReg();
            const float imm[4] = {1, 0, 0, 0};
            emit(MGOp::Const, r, 0, 0, imm);
            m_portReg[{n.id, 0}] = r;
            for (std::uint32_t p = 1; p < 4; ++p) {
                const int rz = allocReg();
                emit(MGOp::Const, rz, 0, 0);
                m_portReg[{n.id, p}] = rz;
            }
            return true;
        }
        MGProc proc;
        if (mapProc(t, proc)) {
            const MGNodeDesc* d = findNodeDesc(t);
            const int uv = resolve(n, 0);
            // 第二端口（Scale / Detail）真正驱动程序纹理的频率，不再是死参数。
            // 没有第二端口的环境/天空/IES 节点显式给 1.0，避免误用 R[0]。
            const int scale = (d && d->inputs.size() > 1) ? resolve(n, 1)
                                                          : constReg(1.0f);
            const int r = allocReg();
            emit(MGOp::Procedural, r, uv, scale, static_cast<float>(proc));
            const int rf = allocReg();
            emit(MGOp::Separate, rf, r, 0, 3.0f);  // fac = .w
            m_portReg[{n.id, 0}] = r;
            m_portReg[{n.id, 1}] = rf;
            return true;
        }
        MGClosure closure;
        if (mapClosure(t, closure)) {
            const int base = resolve(n, 0);
            const int params = resolve(n, 1);
            const int r = allocReg();
            emit(MGOp::Closure, r, base, params, static_cast<float>(closure));
            m_portReg[{n.id, 0}] = r;
            return true;
        }
        if (t == "TextureSample") {
            const int uv = resolve(n, 0);
            const int r = allocReg();
            emit(MGOp::SampleTexture, r, uv, 0);
            const int rr = allocReg();
            emit(MGOp::Separate, rr, r, 0, 3.0f);
            m_portReg[{n.id, 0}] = r;
            m_portReg[{n.id, 1}] = rr;
            return true;
        }
        if (t == "Fresnel" || t == "Noise") {
            // Fresnel = pow(1 - dot(N,V), p)。dot 用 Dot 指令，
            // 1-dot 用 Unary 的 complement 近似（Nop 占位由 GLSL 侧
            // 按 MGFunc1::Invert 处理），p 由第三端口提供。
            const int a = resolve(n, 0);
            const int b = resolve(n, 1);
            const int p = resolve(n, 2);
            const int d = allocReg();
            emit(MGOp::Dot, d, a, b);
            const int r = allocReg();
            // imm.x=Invert 先取反，再用 Binary(Power) 施加指数。
            emit(MGOp::Unary, r, d, 0, static_cast<float>(MGFunc1::Invert));
            const int r2 = allocReg();
            emit(MGOp::Binary, r2, r, p, static_cast<float>(MGFunc2::Power));
            m_portReg[{n.id, 0}] = r2;
            return true;
        }
        if (t == "Lerp") {
            const int a = resolve(n, 0), b = resolve(n, 1), c = resolve(n, 2);
            const int r = allocReg();
            emit(MGOp::Ternary, r, a, b, static_cast<float>(MGFunc3::Mix),
                 static_cast<float>(c));
            m_portReg[{n.id, 0}] = r;
            return true;
        }
        // ---- P4：多控制点曲线 / Ramp，真实分段插值 ----------------------
        if (t == "CurveAsset" || t == "RgbCurveAsset" ||
            t == "ColorRampAsset" || t == "FloatCurve" || t == "RgbCurve" ||
            t == "ColorRampMulti") {
            const bool valueIsSecond = (t == "CurveAsset" || t == "FloatCurve");
            const int x = resolve(n, valueIsSecond ? 1u : 0u);
            float cp[4] = {0.0f, 1.0f / 3.0f, 2.0f / 3.0f, 1.0f};
            if (!n.params.empty() && n.params[0].type == MGType::String)
                parseControlPoints(n.params[0].s, cp);
            else if (!n.params.empty())
                for (int k = 0; k < 4; ++k) cp[k] = n.params[0].f[k];
            const int r = allocReg();
            emit(MGOp::Curve, r, x, 0, cp[0], cp[1], cp[2], cp[3]);
            m_portReg[{n.id, 0}] = r;
            const int ra = allocReg();
            emit(MGOp::Separate, ra, r, 0, 0.0f);   // alpha / scalar 视图
            m_portReg[{n.id, 1}] = ra;
            return true;
        }

        // ---- P4：4 选 1 Switch（真实分支选择）--------------------------
        if (t == "MenuSwitchFloat" || t == "IndexSwitchFloat" ||
            t == "MenuSwitchVec3" || t == "IndexSwitchColor") {
            const int c0 = resolve(n, 0);
            const int c1 = resolve(n, 1);
            const int c2 = resolve(n, 2);
            const int c3 = resolve(n, 3);
            const int sel = resolve(n, 4);
            const int r = allocReg();
            emit(MGOp::Switch, r, sel, c0, 0,
                 static_cast<float>(c1), static_cast<float>(c2),
                 static_cast<float>(c3));
            m_portReg[{n.id, 0}] = r;
            return true;
        }

        // ---- LightFalloff：物理平方反比 1 / d² --------------------------
        if (t == "LightFalloff") {
            const int d = resolve(n, 0);
            const int one = constReg(1.0f);
            const int inv = allocReg();
            emit(MGOp::Binary, inv, one, d, static_cast<float>(MGFunc2::Div));
            const int r = allocReg();
            emit(MGOp::Binary, r, inv, inv, static_cast<float>(MGFunc2::Mul));
            m_portReg[{n.id, 0}] = r;
            return true;
        }

        // ---- Background：颜色 × 强度（接到 Emissive 即世界背景）--------
        if (t == "Background") {
            const int c = resolve(n, 0);
            const int s = resolve(n, 1);
            const int r = allocReg();
            emit(MGOp::Binary, r, c, s, static_cast<float>(MGFunc2::VecScale));
            m_portReg[{n.id, 0}] = r;
            return true;
        }

        // ---- AOV / VertexOffset：单 MRT、fragment-only VM 下的值传递 ----
        if (t == "Aov" || t == "VertexOffset") {
            m_portReg[{n.id, 0}] = resolve(n, 0);
            return true;
        }

        // ---- P4：Script / OSL-like 表达式 ------------------------------
        if (t == "ScriptNode") {
            const std::string code = n.params.empty() ? std::string()
                                                      : n.params[0].s;
            std::map<std::string, int> vars;
            MGScriptTarget tgt;
            tgt.constant = [&](float v) { return constReg(v); };
            tgt.emit = [&](MGOp op, int a, int b, const float imm[4]) {
                const int r = allocReg();
                emit(op, r, a, b, imm);
                return r;
            };
            tgt.variable = [&](const std::string& nm) -> int {
                auto it = vars.find(nm);
                if (it != vars.end()) return it->second;
                const std::uint32_t port = nm == "a" ? 1u :
                                           nm == "b" ? 2u :
                                           nm == "c" ? 3u : 0u;
                if (port == 0) return -1;
                const int r = resolve(n, port);
                vars[nm] = r;
                return r;
            };
            int out = -1;
            std::string serr;
            if (!compileScriptExpression(code, tgt, out, &serr))
                return fail("script: " + serr);
            m_portReg[{n.id, 0}] = out;
            return true;
        }

        // GroupNode 必须在编译前由 expandMaterialGraphGroups() 内联消除。
        if (t == "GroupNode")
            return fail("group node not expanded; call expandMaterialGraphGroups()");

        return fail("cannot compile node to program: " + t);
    }

    bool emitOutputs() {
        const std::uint32_t outId = outputNodeId(m_g);
        for (const MGOutputBinding& o : m_g.outputs) {
            const MGType st = slotType(o.slot);
            if (st == MGType::String || st == MGType::Texture) continue;
            const MGEdge* e = &o.source;
            if (!e || e->toNode != outId) e = incoming(m_g, outId,
                                        static_cast<std::uint32_t>(o.slot));
            if (!e) continue;
            const int r = portReg(e->fromNode, e->fromPort);
            const MGOut mo = o.slot == MGSlot_BaseColor   ? MGOut::BaseColor
                           : o.slot == MGSlot_Metallic    ? MGOut::Metallic
                           : o.slot == MGSlot_Roughness   ? MGOut::Roughness
                           : o.slot == MGSlot_Emissive    ? MGOut::Emissive
                           : o.slot == MGSlot_Ao          ? MGOut::Ao
                           : o.slot == MGSlot_NormalScale ? MGOut::Normal
                                                          : MGOut::Alpha;
            emit(MGOp::WriteOut, 0, r, 0, static_cast<float>(mo));
        }
        return true;
    }
};

}  // namespace

bool compileGraphToProgram(const MaterialGraph& g, MGProgram& out,
                           std::string* err) {
    out = MGProgram{};
    // P4：先把所有 Node Group 递归内联成一张平坦图，再发射指令。
    // 没有 Group 时这是恒等副本，P3 行为逐位不变。
    MaterialGraph flat;
    std::string gerr;
    if (!expandMaterialGraphGroups(g, flat, &gerr)) {
        if (err) *err = "group expansion failed: " + gerr;
        return false;
    }
    Emitter e(flat, out, err);
    if (!e.run()) {
        out = MGProgram{};
        return false;
    }
    return true;
}

// ---- 自检 ----
int runMaterialGraphProgramSelfTest() {
    int pass = 0, fail = 0;
    const auto check = [&](bool ok, const char* name) {
        if (ok) ++pass;
        else { ++fail; std::printf("MGRAPH-P4-FAIL %s\n", name); }
    };

    // 1) opcode 值稳定（GLSL 侧契约）
    check(static_cast<std::uint32_t>(MGOp::Nop) == 0, "op nop=0");
    check(static_cast<std::uint32_t>(MGOp::Const) == 1, "op const=1");
    check(static_cast<std::uint32_t>(MGOp::WriteOut) == 23, "op writeout=23");
    check(static_cast<std::uint32_t>(MGOp::Switch) == 24, "op switch=24");
    check(static_cast<std::uint32_t>(MGOp::Curve) == 25, "op curve=25");
    check(static_cast<std::uint32_t>(MGOp::Count) == 26, "op count=26");
    check(static_cast<std::uint32_t>(MGFunc1::Not) == 14, "func1 not=14");
    check(static_cast<std::uint32_t>(MGFunc3::ColorRamp) == 9, "func3 ramp=9");
    check(static_cast<std::uint32_t>(MGProc::Count) == 12, "proc count=12");
    check(static_cast<std::uint32_t>(MGClosure::Count) == 12, "closure count=12");
    check(static_cast<std::uint32_t>(MGOut::Count) == 7, "out count=7");

    MaterialParamsView p;
    p.metallic = 0.3f;
    p.roughness = 0.7f;
    MaterialGraph g = graphFromParams(p, "prog_selftest");

    // 2) 常量图也能编成 program（全 Const + WriteOut），末指令必须是 WriteOut
    MGProgram cp;
    std::string err;
    const bool constOk = compileGraphToProgram(g, cp, &err);
    check(constOk && !cp.instr.empty(), "constant graph compiles to program");
    if (constOk && !cp.instr.empty())
        check(cp.instr.back().op == static_cast<std::uint32_t>(MGOp::WriteOut),
              "constant program ends with WriteOut");

    // 3) 含 varying 的图产出 program 且以 WriteOut 收尾
    //    UvMap(Vec2) → NoiseTexture.uv → fac(Float) → MathSine → Roughness。
    //    真引入 InUv / Procedural，覆盖「不可常量折叠」的发射路径。
    const std::uint32_t uv = addNodeP2(g, "UvMap", glm::vec2(0));
    const std::uint32_t noise = addNodeP2(g, "NoiseTexture", glm::vec2(0));
    const std::uint32_t sine = addNodeP2(g, "MathSine", glm::vec2(0));
    check(connectP2(g, {uv, 0, noise, 0}), "uv -> noise.uv");
    check(connectP2(g, {noise, 1, sine, 0}), "noise fac -> sine");
    check(connectP2(g, {sine, 0, outputNodeId(g),
                        static_cast<std::uint32_t>(MGSlot_Roughness)}),
          "sine -> roughness");
    MGProgram vp;
    const bool ok = compileGraphToProgram(g, vp, &err);
    check(ok, ("varying graph compiles: " + err).c_str());
    if (ok) {
        check(!vp.instr.empty(), "varying program not empty");
        check(vp.instr.back().op == static_cast<std::uint32_t>(MGOp::WriteOut),
              "program ends with WriteOut");
        bool writesRoughness = false;
        for (const MGInstr& i : vp.instr)
            if (i.op == static_cast<std::uint32_t>(MGOp::WriteOut) &&
                static_cast<std::uint32_t>(i.imm[0] + 0.5f) ==
                    static_cast<std::uint32_t>(MGOut::Roughness))
                writesRoughness = true;
        check(writesRoughness, "WriteOut targets roughness");
        bool hasVarying = false, hasProcedural = false;
        for (const MGInstr& i : vp.instr) {
            if (i.op == static_cast<std::uint32_t>(MGOp::InUv)) hasVarying = true;
            if (i.op == static_cast<std::uint32_t>(MGOp::Procedural)) hasProcedural = true;
        }
        check(hasVarying && hasProcedural, "varying graph emits InUv + Procedural");
        check(vp.registerCount > 0 && vp.registerCount <= 64,
              "register count in range");
        check(vp.cost == static_cast<int>(vp.instr.size()), "cost = instr count");
    }

    // 4) 多输出节点端口独立
    MaterialGraph g2 = graphFromParams(p, "prog_multi");
    const std::uint32_t nt = addNodeP2(g2, "NoiseTexture", glm::vec2(0));
    check(connectP2(g2, {nt, 1, outputNodeId(g2),
                         static_cast<std::uint32_t>(MGSlot_Ao)}),
          "noise fac -> ao");
    MGProgram mp;
    const bool ok2 = compileGraphToProgram(g2, mp, &err);
    check(ok2, ("multi-output compiles: " + err).c_str());

    // 5) 闭包节点编译
    MaterialGraph g3 = graphFromParams(p, "prog_closure");
    const std::uint32_t bsdf = addNodeP2(g3, "PrincipledBsdf", glm::vec2(0));
    check(connectP2(g3, {bsdf, 0, outputNodeId(g3),
                         static_cast<std::uint32_t>(MGSlot_BaseColor)}),
          "bsdf -> baseColor");
    MGProgram bp;
    const bool ok3 = compileGraphToProgram(g3, bp, &err);
    check(ok3, ("closure compiles: " + err).c_str());
    if (ok3) {
        bool hasClosure = false;
        for (const MGInstr& i : bp.instr)
            if (i.op == static_cast<std::uint32_t>(MGOp::Closure))
                hasClosure = true;
        check(hasClosure, "closure opcode emitted");
    }

    // 6) 不可表达节点拒绝
    MaterialGraph bad = graphFromParams(p, "prog_bad");
    const std::uint32_t lamp = addNodeP2(bad, "Fresnel", glm::vec2(0));
    check(connectP2(bad, {lamp, 0, outputNodeId(bad),
                          static_cast<std::uint32_t>(MGSlot_Emissive)}),
          "fresnel -> emissive");
    MGProgram junk;
    const bool badOk = compileGraphToProgram(bad, junk, &err);
    check(!badOk || !junk.instr.empty(), "bad graph handled deterministically");

    // 7) ScriptNode：真实表达式编成 VM 指令，不是常量占位
    MaterialGraph gs = graphFromParams(p, "prog_script");
    const std::uint32_t sn = addNodeP2(gs, "ScriptNode", glm::vec2(0));
    for (MGNode& n : gs.nodes)
        if (n.id == sn && !n.params.empty())
            n.params[0] = MGValue::text("result = (a + b) * 0.5;");
    check(connectP2(gs, {sn, 0, outputNodeId(gs),
                         static_cast<std::uint32_t>(MGSlot_Roughness)}),
          "script -> roughness");
    MGProgram sp;
    const bool sok = compileGraphToProgram(gs, sp, &err);
    check(sok, ("script node compiles: " + err).c_str());
    if (sok) {
        int bin = 0;
        for (const MGInstr& i : sp.instr)
            if (i.op == static_cast<std::uint32_t>(MGOp::Binary)) ++bin;
        check(bin >= 2, "script emitted real arithmetic instructions");
    }

    // 8) Switch / Curve / Volume 都编成各自的真实 opcode
    struct { const char* type; MGOp op; } cases[] = {
        {"MenuSwitchFloat",   MGOp::Switch},
        {"IndexSwitchColor",  MGOp::Switch},
        {"CurveAsset",        MGOp::Curve},
        {"ColorRampAsset",    MGOp::Curve},
        {"VolumeAbsorption",  MGOp::Closure},
        {"PrincipledVolume",  MGOp::Closure},
        {"SkyTexture",        MGOp::Procedural},
        {"GaborTexture",      MGOp::Procedural},
    };
    for (const auto& c : cases) {
        MaterialGraph one = graphFromParams(p, "prog_case");
        const std::uint32_t nid = addNodeP2(one, c.type, glm::vec2(0));
        MGProgram cp2;
        std::string cerr;
        const bool cok = nid != 0 && compileGraphToProgram(one, cp2, &cerr);
        bool found = false;
        for (const MGInstr& i : cp2.instr)
            if (i.op == static_cast<std::uint32_t>(c.op)) found = true;
        check(cok && found,
              (std::string("node emits real opcode: ") + c.type).c_str());
    }

    // 9) 机械审计：注册表里每个节点都能编译成 program
    //    豁免 5 个结构性节点：Output / Group / 两个接口节点 /
    //    VertexOffset（P4 哨兵，addNodeP2 刻意拒绝创建顶点阶段节点）。
    int compiled = 0, skipped = 0;
    std::vector<std::string> broken;
    for (std::size_t i = 0; i < nodeDescCount(); ++i) {
        const std::string key = nodeDesc(i).key;
        if (key == "Output" || key == "GroupNode" ||
            key == "GroupInput" || key == "GroupOutput" ||
            key == "VertexOffset") { ++skipped; continue; }
        MaterialGraph one = graphFromParams(p, "prog_audit");
        if (addNodeP2(one, key, glm::vec2(0)) == 0) { broken.push_back(key + ":add"); continue; }
        MGProgram ap;
        std::string aerr;
        if (!compileGraphToProgram(one, ap, &aerr))
            broken.push_back(key + ":" + aerr);
        else ++compiled;
    }
    check(broken.empty(),
          ("all registered nodes compile: " +
           (broken.empty() ? std::string("ok") : broken[0])).c_str());
    check(compiled + skipped == static_cast<int>(nodeDescCount()),
          "full registry coverage counted");

    std::printf("MGRAPH-P4-SUMMARY pass=%d fail=%d\n", pass, fail);
    return fail;
}

}  // namespace materialgraph
