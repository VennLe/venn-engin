#include "material/MaterialGraphScript.h"

#include <array>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace materialgraph {
namespace {

constexpr std::size_t kMaxCode   = 512;
constexpr std::size_t kMaxTokens = 192;
constexpr int         kMaxDepth  = 24;

using V = std::array<float, 4>;

enum class TK { End, Num, Ident, Op };
struct Token {
    TK          kind = TK::End;
    float       num  = 0.0f;
    std::string text;
};

bool isIdentStart(char c) { return std::isalpha(static_cast<unsigned char>(c)) || c == '_'; }
bool isIdentChar(char c)  { return std::isalnum(static_cast<unsigned char>(c)) || c == '_'; }

bool tokenize(const std::string& code, std::vector<Token>& out, std::string* err) {
    if (code.empty() || code.size() > kMaxCode) {
        if (err) *err = code.empty() ? "empty script" : "script too long";
        return false;
    }
    std::size_t i = 0;
    while (i < code.size()) {
        const char c = code[i];
        if (std::isspace(static_cast<unsigned char>(c))) { ++i; continue; }
        if (std::isdigit(static_cast<unsigned char>(c)) ||
            (c == '.' && i + 1 < code.size() &&
             std::isdigit(static_cast<unsigned char>(code[i + 1])))) {
            std::size_t j = i;
            while (j < code.size() &&
                   (std::isdigit(static_cast<unsigned char>(code[j])) ||
                    code[j] == '.')) ++j;
            if (j < code.size() && (code[j] == 'e' || code[j] == 'E')) {
                ++j;
                if (j < code.size() && (code[j] == '+' || code[j] == '-')) ++j;
                while (j < code.size() &&
                       std::isdigit(static_cast<unsigned char>(code[j]))) ++j;
            }
            Token t; t.kind = TK::Num;
            t.text = code.substr(i, j - i);
            t.num  = std::strtof(t.text.c_str(), nullptr);
            out.push_back(t);
            i = j;
            continue;
        }
        if (isIdentStart(c)) {
            std::size_t j = i + 1;
            while (j < code.size() && isIdentChar(code[j])) ++j;
            Token t; t.kind = TK::Ident; t.text = code.substr(i, j - i);
            out.push_back(t);
            i = j;
            continue;
        }
        static const char* kTwo[] = {"<=", ">=", "==", "!=", "&&", "||"};
        bool two = false;
        for (const char* op : kTwo) {
            if (i + 1 < code.size() && code[i] == op[0] && code[i + 1] == op[1]) {
                Token t; t.kind = TK::Op; t.text = op;
                out.push_back(t);
                i += 2;
                two = true;
                break;
            }
        }
        if (two) continue;
        if (std::string("+-*/%^<>!?:(),;=").find(c) == std::string::npos) {
            if (err) *err = std::string("illegal character: ") + c;
            return false;
        }
        Token t; t.kind = TK::Op; t.text = std::string(1, c);
        out.push_back(t);
        ++i;
    }
    Token e; e.kind = TK::End;
    out.push_back(e);
    if (out.size() > kMaxTokens) {
        if (err) *err = "too many tokens";
        return false;
    }
    return true;
}

// ------------------------------------------------------------
// 表达式 → VM 指令（边解析边发射，不建 AST、不执行用户代码）
// ------------------------------------------------------------
class Parser {
public:
    Parser(const std::vector<Token>& t, const MGScriptTarget& tg, std::string* err)
        : m_t(t), m_tg(tg), m_err(err) {}

    bool run(int& outReg) {
        // 允许可选的 "result = " 前缀；除此之外不接受任何赋值。
        if (m_t[m_pos].kind == TK::Ident && m_t[m_pos].text == "result" &&
            m_t[m_pos + 1].kind == TK::Op && m_t[m_pos + 1].text == "=")
            m_pos += 2;
        const int r = expr(0);
        if (!m_ok) return false;
        if (isOp(";")) ++m_pos;
        if (m_t[m_pos].kind != TK::End) return fail("trailing tokens / multiple statements");
        if (r < 0) return fail("expression produced no register");
        outReg = r;
        return true;
    }

private:
    const std::vector<Token>& m_t;
    const MGScriptTarget&     m_tg;
    std::string*              m_err;
    std::size_t               m_pos = 0;
    int                       m_depth = 0;
    bool                      m_ok = true;

    bool fail(const std::string& m) {
        if (m_ok) { m_ok = false; if (m_err) *m_err = m; }
        return false;
    }
    bool isOp(const char* s) const {
        return m_t[m_pos].kind == TK::Op && m_t[m_pos].text == s;
    }
    bool eatOp(const char* s) { if (!isOp(s)) return false; ++m_pos; return true; }

    int C(float v) { return m_tg.constant ? m_tg.constant(v) : -1; }
    int E(MGOp op, int a, int b, float i0 = 0, float i1 = 0,
          float i2 = 0, float i3 = 0) {
        if (!m_tg.emit) return -1;
        const float imm[4] = {i0, i1, i2, i3};
        return m_tg.emit(op, a, b, imm);
    }
    int U(MGFunc1 f, int a) {
        return E(MGOp::Unary, a, 0, static_cast<float>(f));
    }
    int B(MGFunc2 f, int a, int b) {
        return E(MGOp::Binary, a, b, static_cast<float>(f));
    }
    int T(MGFunc3 f, int a, int b, int c) {
        return E(MGOp::Ternary, a, b, static_cast<float>(f),
                 static_cast<float>(c));
    }

    int precedence(const std::string& op) const {
        if (op == "?") return 1;
        if (op == "||") return 2;
        if (op == "&&") return 3;
        if (op == "==" || op == "!=") return 4;
        if (op == "<" || op == ">" || op == "<=" || op == ">=") return 5;
        if (op == "+" || op == "-") return 6;
        if (op == "*" || op == "/" || op == "%") return 7;
        if (op == "^") return 8;
        return 0;
    }

    int expr(int minPrec) {
        if (++m_depth > kMaxDepth) { fail("expression nesting too deep"); return -1; }
        int lhs = unary();
        if (!m_ok || lhs < 0) { --m_depth; return -1; }
        while (m_ok && m_t[m_pos].kind == TK::Op) {
            const std::string op = m_t[m_pos].text;
            const int prec = precedence(op);
            if (prec == 0 || prec < minPrec) break;
            ++m_pos;
            if (op == "?") {
                const int yes = expr(0);
                if (!m_ok || !eatOp(":")) { fail("malformed ternary"); --m_depth; return -1; }
                const int no = expr(1);
                if (!m_ok || yes < 0 || no < 0) { --m_depth; return -1; }
                // mix(a,b,t)：t=0 取 a、t=1 取 b。要让 cond=1 取 yes、
                // cond=0 取 no，参数顺序必须是 (no, yes, cond)。
                lhs = T(MGFunc3::Mix, no, yes, lhs);
            } else {
                const int rhs = expr(op == "^" ? prec : prec + 1);
                if (!m_ok || rhs < 0) { --m_depth; return -1; }
                lhs = applyBinary(op, lhs, rhs);
            }
            if (lhs < 0) { fail("binary op emission failed"); --m_depth; return -1; }
        }
        --m_depth;
        return lhs;
    }

    int applyBinary(const std::string& op, int a, int b) {
        if (op == "+") return B(MGFunc2::Add, a, b);
        if (op == "-") return B(MGFunc2::Sub, a, b);
        if (op == "*") return B(MGFunc2::Mul, a, b);
        if (op == "/") return B(MGFunc2::Div, a, b);
        if (op == "%") return B(MGFunc2::Modulo, a, b);
        if (op == "^") return B(MGFunc2::Power, a, b);
        if (op == "<")  return B(MGFunc2::LessThan, a, b);
        if (op == ">")  return B(MGFunc2::GreaterThan, a, b);
        if (op == "==") return B(MGFunc2::Compare, a, b);
        if (op == "&&") return B(MGFunc2::BoolAnd, a, b);
        if (op == "||") return B(MGFunc2::BoolOr, a, b);
        if (op == "<=") { const int t = B(MGFunc2::GreaterThan, a, b);
                          return t < 0 ? -1 : U(MGFunc1::Invert, t); }
        if (op == ">=") { const int t = B(MGFunc2::LessThan, a, b);
                          return t < 0 ? -1 : U(MGFunc1::Invert, t); }
        if (op == "!=") { const int t = B(MGFunc2::Compare, a, b);
                          return t < 0 ? -1 : U(MGFunc1::Invert, t); }
        return -1;
    }

    int unary() {
        if (++m_depth > kMaxDepth) { fail("expression nesting too deep"); return -1; }
        int r = -1;
        if (isOp("-") || isOp("!") || isOp("+")) {
            const std::string op = m_t[m_pos].text;
            ++m_pos;
            const int v = unary();
            if (!m_ok || v < 0) { --m_depth; return -1; }
            if (op == "+") r = v;
            else if (op == "!") r = U(MGFunc1::Not, v);
            else { const int z = C(0.0f);
                   r = (z < 0 || v < 0) ? -1 : B(MGFunc2::Sub, z, v); }
        } else {
            r = primary();
        }
        --m_depth;
        return r;
    }

    int primary() {
        const Token& t = m_t[m_pos];
        if (t.kind == TK::Num) { ++m_pos; return C(t.num); }
        if (t.kind == TK::Ident) {
            const std::string name = t.text;
            ++m_pos;
            if (isOp("(")) return call(name);
            if (name == "pi") return C(3.14159265358979f);
            if (name == "e")  return C(2.71828182845904f);
            if (name == "true")  return C(1.0f);
            if (name == "false") return C(0.0f);
            if (m_tg.variable) {
                const int r = m_tg.variable(name);
                if (r >= 0) return r;
            }
            fail("unknown identifier: " + name);
            return -1;
        }
        if (isOp("(")) {
            ++m_pos;
            const int r = expr(0);
            if (!m_ok || !eatOp(")")) { fail("missing closing paren"); return -1; }
            return r;
        }
        fail("expected number, variable or '('");
        return -1;
    }

    int call(const std::string& name) {
        ++m_pos;  // '('
        std::vector<int> args;
        if (!isOp(")")) {
            while (m_ok) {
                const int a = expr(0);
                if (!m_ok || a < 0) { fail("bad function argument"); return -1; }
                args.push_back(a);
                if (eatOp(",")) continue;
                break;
            }
        }
        if (!eatOp(")")) { fail("missing ')' after " + name); return -1; }
        if (args.size() > 3) { fail("too many arguments for " + name); return -1; }

        static const std::map<std::string, MGFunc1> u1 = {
            {"sin", MGFunc1::Sin}, {"cos", MGFunc1::Cos},
            {"tan", MGFunc1::Tan}, {"abs", MGFunc1::Abs},
            {"sqrt", MGFunc1::Sqrt}, {"floor", MGFunc1::Floor},
            {"ceil", MGFunc1::Ceil}, {"fract", MGFunc1::Fract},
            {"sign", MGFunc1::Sign}, {"exp", MGFunc1::Exp},
            {"log", MGFunc1::Log}, {"not", MGFunc1::Not},
        };
        static const std::map<std::string, MGFunc3> t3 = {
            {"clamp", MGFunc3::Clamp}, {"mix", MGFunc3::Mix},
            {"lerp", MGFunc3::Mix}, {"smoothstep", MGFunc3::Smoothstep},
        };

        if (args.size() == 1) {
            auto it = u1.find(name);
            if (it != u1.end()) return U(it->second, args[0]);
            if (name == "length")    return E(MGOp::VecLength, args[0], 0);
            if (name == "normalize") return E(MGOp::Normalize, args[0], 0);
            fail("unknown unary function: " + name);
            return -1;
        }
        if (args.size() == 2) {
            if (name == "min")  return B(MGFunc2::Min, args[0], args[1]);
            if (name == "max")  return B(MGFunc2::Max, args[0], args[1]);
            if (name == "pow")  return B(MGFunc2::Power, args[0], args[1]);
            if (name == "mod")  return B(MGFunc2::Modulo, args[0], args[1]);
            if (name == "step") return T(MGFunc3::Step, args[0], args[1], C(1.0f));
            if (name == "dot")      return E(MGOp::Dot, args[0], args[1]);
            if (name == "cross")    return E(MGOp::Cross, args[0], args[1]);
            if (name == "distance") return E(MGOp::VecDistance, args[0], args[1]);
            if (name == "reflect")  return E(MGOp::Reflect, args[0], args[1]);
            fail("unknown binary function: " + name);
            return -1;
        }
        if (args.size() == 3) {
            auto it = t3.find(name);
            if (it != t3.end()) return T(it->second, args[0], args[1], args[2]);
            if (name == "vec3")
                return E(MGOp::CombineXyz, args[0], args[1], 0, 0,
                         static_cast<float>(args[2]));
            fail("unknown ternary function: " + name);
            return -1;
        }
        fail("function needs arguments: " + name);
        return -1;
    }
};

// ------------------------------------------------------------
// 自检用：VM 指令的 CPU 镜像（验证脚本编译出的数值真的对）
// ------------------------------------------------------------
struct CpuVm {
    std::vector<V> reg;
    std::vector<MGInstr> instr;

    int alloc(float v) { reg.push_back({v, v, v, v}); return (int)reg.size() - 1; }
    int emit(MGOp op, int a, int b, const float imm[4]) {
        MGInstr i; i.op = (std::uint32_t)op; i.dst = (int)reg.size();
        i.a = a; i.b = b;
        for (int k = 0; k < 4; ++k) i.imm[k] = imm[k];
        instr.push_back(i);
        reg.push_back({0, 0, 0, 0});
        return i.dst;
    }
    const V& R(int i) const {
        static const V zero{0, 0, 0, 0};
        return (i >= 0 && i < (int)reg.size()) ? reg[i] : zero;
    }
    V unary(std::uint32_t f, const V& v) const {
        const float x = v[0];
        float r = 0;
        switch (f) {
            case 0: r = std::sin(x); break;
            case 1: r = std::cos(x); break;
            case 2: r = std::tan(x); break;
            case 3: r = std::sqrt(std::max(0.0f, x)); break;
            case 4: r = std::abs(x); break;
            case 5: r = std::floor(x); break;
            case 6: r = std::ceil(x); break;
            case 7: r = std::floor(x + 0.5f); break;
            case 8: r = x - std::floor(x); break;
            case 9: r = x > 0 ? 1.0f : (x < 0 ? -1.0f : 0.0f); break;
            case 10: r = std::log(std::max(1e-6f, x)); break;
            case 11: r = std::exp(x); break;
            case 12: r = 1.0f - x; break;
            case 13: r = v[0] * 0.2126f + v[1] * 0.7152f + v[2] * 0.0722f; break;
            case 14: r = x > 0.5f ? 0.0f : 1.0f; break;
            default: r = 0; break;
        }
        return {r, r, r, r};
    }
    V binary(std::uint32_t f, const V& a, const V& b) const {
        V r{0, 0, 0, 0};
        const float x = a[0], y = b[0];
        switch (f) {
            case 0: case 13: for (int k=0;k<4;++k) r[k]=a[k]+b[k]; return r;
            case 1: case 14: for (int k=0;k<4;++k) r[k]=a[k]-b[k]; return r;
            case 2: case 15: for (int k=0;k<4;++k) r[k]=a[k]*b[k]; return r;
            case 3: r[0] = x / (std::abs(y) < 1e-6f ? 1e-6f : y); break;
            case 4: r[0] = std::pow(std::max(0.0f,x), std::max(0.0f,y)); break;
            case 5: for (int k=0;k<4;++k) r[k]=std::min(a[k],b[k]); return r;
            case 6: for (int k=0;k<4;++k) r[k]=std::max(a[k],b[k]); return r;
            case 7: r[0] = std::fmod(x, std::abs(y)<1e-6f?1e-6f:y); break;
            case 8: r[0] = x < y ? 1.0f : 0.0f; break;
            case 9: r[0] = x > y ? 1.0f : 0.0f; break;
            case 10: r[0] = std::abs(x-y) <= 0.001f ? 1.0f : 0.0f; break;
            case 11: r[0] = (x>0.5f && y>0.5f) ? 1.0f : 0.0f; break;
            case 12: r[0] = (x>0.5f || y>0.5f) ? 1.0f : 0.0f; break;
            case 16: for (int k=0;k<4;++k) r[k]=a[k]*y; return r;
            default: break;
        }
        return {r[0], r[0], r[0], r[0]};
    }
    V ternary(std::uint32_t f, const V& a, const V& b, const V& c) const {
        V r{0,0,0,0};
        const float t = std::max(0.0f, std::min(1.0f, c[0]));
        switch (f) {
            case 0: for(int k=0;k<4;++k) r[k]=std::max(b[k],std::min(a[k],c[k])); return r;
            case 1: r[0] = b[0] >= a[0] ? 1.0f : 0.0f; break;
            case 2: { const float s=std::max(0.f,std::min(1.f,
                          (c[0]-a[0])/(std::abs(b[0]-a[0])<1e-6f?1e-6f:b[0]-a[0])));
                      r[0]=s*s*(3.f-2.f*s); break; }
            case 3: case 5: for(int k=0;k<4;++k) r[k]=a[k]+(b[k]-a[k])*t; return r;
            default: for(int k=0;k<4;++k) r[k]=a[k]+(b[k]-a[k])*t; return r;
        }
        return {r[0],r[0],r[0],r[0]};
    }
    float run(int outReg) {
        for (const MGInstr& i : instr) {
            const V a = R(i.a), b = R(i.b);
            V r{0,0,0,0};
            switch (i.op) {
                case 1:  r = {i.imm[0],i.imm[1],i.imm[2],i.imm[3]}; break;
                case 9:  r = unary((std::uint32_t)i.imm[0], a); break;
                case 10: r = binary((std::uint32_t)i.imm[0], a, b); break;
                case 11: r = ternary((std::uint32_t)i.imm[0], a, b,
                                     R((int)i.imm[1])); break;
                case 12: r[0] = a[0]*b[0]+a[1]*b[1]+a[2]*b[2]; break;
                case 14: r[0] = std::sqrt(a[0]*a[0]+a[1]*a[1]+a[2]*a[2]); break;
                default: break;
            }
            if (i.dst < reg.size()) reg[i.dst] = r;
        }
        return R(outReg)[0];
    }
};

float evalScript(const std::string& code, float a, float b, float c,
                 bool& ok, std::string* err) {
    auto vm = std::make_shared<CpuVm>();
    const int ra = vm->alloc(a), rb = vm->alloc(b), rc = vm->alloc(c);
    MGScriptTarget tgt;
    tgt.constant = [vm](float v) { return vm->alloc(v); };
    tgt.emit = [vm](MGOp op, int x, int y, const float imm[4]) {
        return vm->emit(op, x, y, imm);
    };
    tgt.variable = [&](const std::string& n) -> int {
        if (n == "a") return ra;
        if (n == "b") return rb;
        if (n == "c") return rc;
        return -1;
    };
    int out = -1;
    ok = compileScriptExpression(code, tgt, out, err);
    return ok ? vm->run(out) : 0.0f;
}

// 只验证「语法/安全边界是否被接受」，不关心数值。
bool evalScriptChecked(const std::string& code, std::string& err) {
    auto vm = std::make_shared<CpuVm>();
    MGScriptTarget tgt;
    tgt.constant = [vm](float v) { return vm->alloc(v); };
    tgt.emit = [vm](MGOp op, int x, int y, const float imm[4]) {
        return vm->emit(op, x, y, imm);
    };
    tgt.variable = [](const std::string& n) -> int {
        if (n == "a" || n == "b" || n == "c") return 0;
        return -1;
    };
    int out = -1;
    return compileScriptExpression(code, tgt, out, &err);
}

}  // namespace

bool compileScriptExpression(const std::string& code,
                             const MGScriptTarget& target, int& outReg,
                             std::string* err) {
    outReg = -1;
    std::vector<Token> toks;
    if (!tokenize(code, toks, err)) return false;
    Parser p(toks, target, err);
    return p.run(outReg);
}

int runMaterialGraphScriptSelfTest() {
    int pass = 0, fail = 0;
    const auto check = [&](bool ok, const char* name) {
        if (ok) ++pass;
        else { ++fail; std::printf("MGRAPH-SCRIPT-FAIL %s\n", name); }
    };
    std::string err;
    bool ok = false;

    check(std::abs(evalScript("result = (a + b) * 0.5;", 0.2f, 0.6f, 0.f,
                              ok, &err) - 0.4f) < 1e-5f && ok,
          "(a+b)*0.5 evaluates to 0.4");
    check(std::abs(evalScript("clamp(mix(a, b, 0.5), 0.0, 1.0)", 0.2f, 0.6f,
                              0.f, ok, &err) - 0.4f) < 1e-5f && ok,
          "clamp(mix(...)) evaluates correctly");
    check(std::abs(evalScript("sin(0.0) + 1.0", 0.f, 0.f, 0.f,
                              ok, &err) - 1.0f) < 1e-5f && ok,
          "sin white-list function");
    check(std::abs(evalScript("a > b ? a : b", 0.2f, 0.6f, 0.f,
                              ok, &err) - 0.6f) < 1e-5f && ok,
          "ternary / comparison operators");
    check(std::abs(evalScript("-a + 2.0 ^ 2.0", 1.0f, 0.f, 0.f,
                              ok, &err) - 3.0f) < 1e-5f && ok,
          "unary minus and power");
    check(std::abs(evalScript("!false && (a <= b)", 0.2f, 0.6f, 0.f,
                              ok, &err) - 1.0f) < 1e-5f && ok,
          "logical not / and / <=");
    check(std::abs(evalScript("max(a, b) + min(a, c)", 0.2f, 0.6f, 0.4f,
                              ok, &err) - 0.8f) < 1e-5f && ok,
          "min/max functions");

    // 安全边界：一律拒绝，不产生指令
    check(!evalScriptChecked("while(1)", err), "loop keyword rejected");
    check(!evalScriptChecked("foo + 1", err), "unknown identifier rejected");
    check(!evalScriptChecked("a; b", err), "multiple statements rejected");
    check(!evalScriptChecked("", err), "empty script rejected");
    check(!evalScriptChecked(std::string(600, 'a'), err), "oversized script rejected");
    check(!evalScriptChecked("a = 3", err), "assignment rejected");
    check(!evalScriptChecked("1 + ", err), "truncated expression rejected");
    check(!evalScriptChecked("sin(a, b, c, a)", err), "too many args rejected");

    std::printf("MGRAPH-SCRIPT-SUMMARY pass=%d fail=%d\n", pass, fail);
    return fail;
}

}  // namespace materialgraph
